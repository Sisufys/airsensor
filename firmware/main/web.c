#include "web.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "mdns.h"
#include "sdkconfig.h"

#include "app_state.h"
#include "history.h"
#include "net.h"

static const char *TAG = "web";

#define CHECK_INTERVAL_MS   5000
#define HA_DOWN_BEFORE_US   (60LL * 1000000)  // serve after Home Assistant has been unreachable this long
#define ADMIN_ENABLED       (CONFIG_AIRMON_ADMIN_PASSWORD[0] != '\0')

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char config_html_start[] asm("_binary_config_html_start");
extern const char app_css_start[] asm("_binary_app_css_start");
extern const char app_js_start[] asm("_binary_app_js_start");

static httpd_handle_t s_server;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static esp_err_t send_text(httpd_req_t *req, const char *type, const char *text)
{
    httpd_resp_set_type(req, type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);
}

// HTTP basic auth with the admin password (any user name). Sends 401 and returns false otherwise.
static bool check_admin(httpd_req_t *req)
{
    if (!ADMIN_ENABLED) {
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_send(req, "The config page is disabled: set the admin password in menuconfig.",
                        HTTPD_RESP_USE_STRLEN);
        return false;
    }
    char hdr[160];
    bool ok = false;
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) == ESP_OK &&
        strncmp(hdr, "Basic ", 6) == 0) {
        unsigned char dec[120];
        size_t n = 0;
        if (mbedtls_base64_decode(dec, sizeof(dec) - 1, &n, (const unsigned char *)hdr + 6, strlen(hdr + 6)) == 0) {
            dec[n] = '\0';
            const char *colon = strchr((const char *)dec, ':');
            if (colon) {
                const char *pass = colon + 1;
                const char *want = CONFIG_AIRMON_ADMIN_PASSWORD;
                size_t lp = strlen(pass), lw = strlen(want);
                unsigned diff = (unsigned)(lp ^ lw);
                for (size_t i = 0; i < lw; i++) { // constant time over the real password
                    diff |= (unsigned)(want[i] ^ (i < lp ? pass[i] : 0));
                }
                ok = diff == 0;
            }
        }
    }
    if (!ok) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"Air monitor config\"");
        httpd_resp_send(req, "Password required", HTTPD_RESP_USE_STRLEN);
    }
    return ok;
}

// Chunked JSON writer
typedef struct {
    httpd_req_t *req;
    char buf[1024];
    size_t len;
} jw_t;

static void jw_flush(jw_t *w)
{
    if (w->len) {
        httpd_resp_send_chunk(w->req, w->buf, w->len);
        w->len = 0;
    }
}

static void jw(jw_t *w, const char *fmt, ...)
{
    if (w->len > sizeof(w->buf) - 64) {
        jw_flush(w);
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(w->buf + w->len, sizeof(w->buf) - w->len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        w->len += (size_t)n < sizeof(w->buf) - w->len ? (size_t)n : sizeof(w->buf) - w->len - 1;
    }
}

typedef enum { F_CO2, F_TEMP, F_RH, F_PM } field_t;

static void jw_field(jw_t *w, const char *name, const history_point_t *p, int n, size_t stride, field_t f)
{
    jw(w, ",\"%s\":[", name);
    for (int i = 0; i < n; i++) {
        const history_point_t *q = (const history_point_t *)((const char *)p + i * stride);
        const char *sep = i ? "," : "";
        switch (f) {
        case F_CO2:
            q->co2 ? jw(w, "%s%u", sep, q->co2) : jw(w, "%snull", sep);
            break;
        case F_TEMP:
            q->temp != HISTORY_TEMP_NONE ? jw(w, "%s%.2f", sep, q->temp / 100.0) : jw(w, "%snull", sep);
            break;
        case F_RH:
            q->rh != HISTORY_RH_NONE ? jw(w, "%s%.1f", sep, q->rh / 2.0) : jw(w, "%snull", sep);
            break;
        case F_PM:
            q->pm25 != HISTORY_PM_NONE ? jw(w, "%s%.1f", sep, q->pm25 / 10.0) : jw(w, "%snull", sep);
            break;
        }
    }
    jw(w, "]");
}

// ---------------------------------------------------------------------------
// Handlers
// ---------------------------------------------------------------------------

static esp_err_t h_index(httpd_req_t *req)
{
    return send_text(req, "text/html; charset=utf-8", index_html_start);
}

static esp_err_t h_config(httpd_req_t *req)
{
    if (!check_admin(req)) {
        return ESP_OK;
    }
    return send_text(req, "text/html; charset=utf-8", config_html_start);
}

static esp_err_t h_css(httpd_req_t *req)
{
    return send_text(req, "text/css", app_css_start);
}

static esp_err_t h_js(httpd_req_t *req)
{
    return send_text(req, "application/javascript", app_js_start);
}

static esp_err_t h_state(httpd_req_t *req)
{
    app_state_t *st = malloc(sizeof(*st));
    if (!st) {
        return httpd_resp_send_500(req);
    }
    app_state_snapshot(st);
    time_t now = time(NULL);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "time", app_clock_valid(now) ? (double)now : 0);
    net_json_add_num(root, "co2", st->co2_valid, round(st->co2_ppm));
    net_json_add_num(root, "temp", st->co2_valid, round(st->temperature_c * 10) / 10);
    net_json_add_num(root, "rh", st->co2_valid, round(st->humidity_rh * 10) / 10);
    net_json_add_num(root, "pm1", st->pm_valid, round(st->pm1_0 * 10) / 10);
    net_json_add_num(root, "pm25", st->pm_valid, round(st->pm2_5 * 10) / 10);
    net_json_add_num(root, "pm4", st->pm_valid, round(st->pm4_0 * 10) / 10);
    net_json_add_num(root, "pm10", st->pm_valid, round(st->pm10 * 10) / 10);
    cJSON_AddStringToObject(root, "graph_scale", graph_scale_name(st->graph_scale));

    bool wx = app_weather_valid(st);
    cJSON *out = cJSON_AddObjectToObject(root, "out");
    net_json_add_num(out, "temp", wx, round(st->out_temp_c * 10) / 10);
    net_json_add_num(out, "rh", wx && st->out_has_rh, round(st->out_rh));
    net_json_add_num(out, "low", wx && st->out_has_low_high, st->out_low_c);
    net_json_add_num(out, "high", wx && st->out_has_low_high, st->out_high_c);
    cJSON_AddStringToObject(out, "cond", wx ? st->out_cond : "");
    cJSON_AddStringToObject(out, "loc", st->out_loc);

    cJSON *settings = net_settings_json(st);
    if (settings) {
        cJSON_AddItemToObject(root, "settings", settings);
    }

    cJSON *diag = cJSON_AddObjectToObject(root, "diag");
    cJSON_AddStringToObject(diag, "fw", esp_app_get_description()->version);
    cJSON_AddBoolToObject(diag, "mqtt", st->mqtt_connected);
    net_add_diag_info(diag, st);
    cJSON_AddBoolToObject(root, "admin", ADMIN_ENABLED);
    free(st);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        return httpd_resp_send_500(req);
    }
    esp_err_t err = send_text(req, "application/json", json);
    cJSON_free(json);
    return err;
}

// GET /api/history?range=24h|7d|30d|1y
static esp_err_t h_history(httpd_req_t *req)
{
    char query[32] = "", range[8] = "24h";
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "range", range, sizeof(range));
    }
    time_t now = time(NULL);
    bool clock_ok = app_clock_valid(now);

    jw_t *w = calloc(1, sizeof(*w));
    if (!w) {
        return httpd_resp_send_500(req);
    }
    w->req = req;
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");

    if (strcmp(range, "1y") == 0) {
        const int n = 365;
        history_day_t *d = malloc(n * sizeof(*d));
        if (!d) {
            free(w);
            return httpd_resp_send_500(req);
        }
        int count = 0;
        int32_t first = 0;
        if (clock_ok) {
            first = history_local_day(now) - (n - 1);
            history_export_days(first, n, d);
            count = n;
        }
        // Days: t0 is the first local day number (days since 1970-01-01), step 1 day
        jw(w, "{\"range\":\"1y\",\"daily\":true,\"t0\":%ld,\"step\":86400", (long)first * 86400L);
        jw_field(w, "co2", &d[0].avg, count, sizeof(*d), F_CO2);
        jw_field(w, "temp", &d[0].avg, count, sizeof(*d), F_TEMP);
        jw_field(w, "rh", &d[0].avg, count, sizeof(*d), F_RH);
        jw_field(w, "pm25", &d[0].avg, count, sizeof(*d), F_PM);
        jw(w, ",\"co2_max\":[");
        for (int i = 0; i < count; i++) {
            d[i].co2_max ? jw(w, "%s%u", i ? "," : "", d[i].co2_max) : jw(w, "%snull", i ? "," : "");
        }
        jw(w, "],\"temp_min\":[");
        for (int i = 0; i < count; i++) {
            d[i].temp_min != HISTORY_TEMP_NONE ? jw(w, "%s%.2f", i ? "," : "", d[i].temp_min / 100.0)
                                               : jw(w, "%snull", i ? "," : "");
        }
        jw(w, "],\"temp_max\":[");
        for (int i = 0; i < count; i++) {
            d[i].temp_max != HISTORY_TEMP_NONE ? jw(w, "%s%.2f", i ? "," : "", d[i].temp_max / 100.0)
                                               : jw(w, "%snull", i ? "," : "");
        }
        jw(w, "]}");
        free(d);
    } else if (strcmp(range, "7d") == 0 || strcmp(range, "30d") == 0) {
        const int n = range[0] == '7' ? 168 : 720;
        history_point_t *p = malloc(n * sizeof(*p));
        if (!p) {
            free(w);
            return httpd_resp_send_500(req);
        }
        int count = 0;
        int64_t first = 0;
        if (clock_ok) {
            first = (int64_t)now / 3600 - (n - 1);
            history_export_hours(first, n, p);
            count = n;
        }
        jw(w, "{\"range\":\"%s\",\"t0\":%lld,\"step\":3600", range, (long long)(first * 3600));
        jw_field(w, "co2", p, count, sizeof(*p), F_CO2);
        jw_field(w, "temp", p, count, sizeof(*p), F_TEMP);
        jw_field(w, "rh", p, count, sizeof(*p), F_RH);
        jw_field(w, "pm25", p, count, sizeof(*p), F_PM);
        jw(w, "}");
        free(p);
    } else {
        // 24 h: 2-minute points from the 30 s slots, last point = now
        const int per = 4, n = HISTORY_SLOTS / per;
        history_point_t *p = malloc(n * sizeof(*p));
        if (!p) {
            free(w);
            return httpd_resp_send_500(req);
        }
        int count = history_export_recent(per, p, n);
        int step = per * HISTORY_SLOT_SECONDS;
        // Without a wall clock, times are relative to now (t0 negative, "relative": true)
        long long t0 = (clock_ok ? (long long)now : 0) - (long long)(count - 1) * step;
        jw(w, "{\"range\":\"24h\",\"relative\":%s,\"t0\":%lld,\"step\":%d", clock_ok ? "false" : "true", t0, step);
        jw_field(w, "co2", p, count, sizeof(*p), F_CO2);
        jw_field(w, "temp", p, count, sizeof(*p), F_TEMP);
        jw_field(w, "rh", p, count, sizeof(*p), F_RH);
        jw_field(w, "pm25", p, count, sizeof(*p), F_PM);
        free(p);

        // Outdoor hourly (Open-Meteo)
        app_state_t *st = malloc(sizeof(*st));
        if (st) {
            app_state_snapshot(st);
            jw(w, ",\"out_t0\":%lld,\"out_temp\":[", (long long)st->out_hist_start);
            for (int i = 0; i < st->out_hist_n; i++) {
                st->out_hist_temp[i] != INT16_MIN ? jw(w, "%s%.1f", i ? "," : "", st->out_hist_temp[i] / 10.0)
                                                   : jw(w, "%snull", i ? "," : "");
            }
            jw(w, "],\"out_rh\":[");
            for (int i = 0; i < st->out_hist_n; i++) {
                st->out_hist_rh[i] != 0xFF ? jw(w, "%s%u", i ? "," : "", st->out_hist_rh[i])
                                           : jw(w, "%snull", i ? "," : "");
            }
            jw(w, "]");
            free(st);
        }
        jw(w, "}");
    }
    jw_flush(w);
    free(w);
    return httpd_resp_send_chunk(req, NULL, 0);
}

static bool in_list(const char *cmd, const char *const *list)
{
    for (; *list; list++) {
        if (strcmp(cmd, *list) == 0) {
            return true;
        }
    }
    return false;
}

static const char *const s_public_cmds[] = {"dark", "screen", "graph_scale", "refresh", "pm_fan", NULL};
static const char *const s_admin_cmds[] = {"night",       "night_start", "night_end", "night_rise",
                                           "asc",         "frc_ref",     "calibrate", "temp_offset",
                                           "altitude",    "fan_clean",   NULL};

// POST body "cmd=<name>&value=<value>"; the X-Airmon header blocks cross-site form posts.
static esp_err_t do_cmd(httpd_req_t *req, bool admin)
{
    char hdr[4];
    if (httpd_req_get_hdr_value_str(req, "X-Airmon", hdr, sizeof(hdr)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing X-Airmon header");
        return ESP_OK;
    }
    char body[96];
    int len = req->content_len < sizeof(body) - 1 ? (int)req->content_len : (int)sizeof(body) - 1;
    int got = 0;
    while (got < len) {
        int r = httpd_req_recv(req, body + got, len - got);
        if (r <= 0) {
            return ESP_FAIL;
        }
        got += r;
    }
    body[got] = '\0';
    char cmd[24] = "", value[24] = "";
    httpd_query_key_value(body, "cmd", cmd, sizeof(cmd));
    httpd_query_key_value(body, "value", value, sizeof(value));

    bool allowed = in_list(cmd, s_public_cmds) || (admin && in_list(cmd, s_admin_cmds));
    if (!allowed) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, admin ? "unknown command" : "use the config page");
        return ESP_OK;
    }
    net_command(cmd, value[0] ? value : "PRESS");
    return send_text(req, "application/json", "{\"ok\":true}");
}

static esp_err_t h_cmd(httpd_req_t *req)
{
    return do_cmd(req, false);
}

static esp_err_t h_admin_cmd(httpd_req_t *req)
{
    if (!check_admin(req)) {
        return ESP_OK;
    }
    return do_cmd(req, true);
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

static void server_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.max_uri_handlers = 10;
    cfg.lru_purge_enable = true;
    if (httpd_start(&s_server, &cfg) != ESP_OK) {
        ESP_LOGW(TAG, "web server failed to start");
        s_server = NULL;
        return;
    }
    const httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = h_index},
        {.uri = "/config", .method = HTTP_GET, .handler = h_config},
        {.uri = "/app.css", .method = HTTP_GET, .handler = h_css},
        {.uri = "/app.js", .method = HTTP_GET, .handler = h_js},
        {.uri = "/api/state", .method = HTTP_GET, .handler = h_state},
        {.uri = "/api/history", .method = HTTP_GET, .handler = h_history},
        {.uri = "/api/cmd", .method = HTTP_POST, .handler = h_cmd},
        {.uri = "/api/admin/cmd", .method = HTTP_POST, .handler = h_admin_cmd},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(s_server, &uris[i]);
    }
    mdns_service_add("Air monitor", "_http", "_tcp", 80, NULL, 0);
}

static void set_active(bool active, const char *ip)
{
    app_state_lock();
    bool changed = app_state()->web_active != active;
    app_state()->web_active = active;
    app_state_unlock();
    if (changed) {
        if (active) {
            ESP_LOGI(TAG, "Home Assistant not reachable: web page at http://%s.local/ (http://%s/)",
                     CONFIG_AIRMON_HOSTNAME, ip);
        } else {
            ESP_LOGI(TAG, "web page stopped");
        }
        app_notify_display(APP_DISP_BIT_DATA);
    }
}

static void web_task(void *arg)
{
    int64_t ha_down_since = esp_timer_get_time();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(CHECK_INTERVAL_MS));
        int64_t now_us = esp_timer_get_time();
        char ip[16];
        app_state_lock();
        const app_state_t *st = app_state();
        bool wifi = st->wifi_connected;
        bool ha = app_ha_reachable(st);
        strlcpy(ip, st->ip, sizeof(ip));
        app_state_unlock();

        if (ha) {
            ha_down_since = now_us;
        }
        bool want = wifi && !ha && (!APP_MQTT_ENABLED || now_us - ha_down_since >= HA_DOWN_BEFORE_US);
        if (want && !s_server) {
            server_start();
        } else if (!want && s_server) {
            mdns_service_remove("_http", "_tcp");
            httpd_stop(s_server);
            s_server = NULL;
        }
        set_active(s_server != NULL, ip);
    }
}

void web_start(void)
{
    xTaskCreate(web_task, "web", 3072, NULL, 2, NULL);
}
