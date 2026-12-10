#include "online.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"

#include "app_state.h"
#include "tz_db.h"

static const char *TAG = "online";

#define NVS_NAMESPACE    "airmon"
#define NVS_KEY_GEO      "geo"
#define GEO_VERSION      1
#define HTTP_MAX_BODY    8192
#define RETRY_MS         (2 * 60 * 1000)      // after a failed request
#define GEO_REFRESH_US   (6LL * 3600 * 1000000) // re-locate at most this often (also on every new connection)

#define TZ_AUTO        (CONFIG_AIRMON_TZ[0] == '\0')
#if CONFIG_AIRMON_WEATHER_OPENMETEO
#define WEATHER_ONLINE 1
#define COORDS_MANUAL  (CONFIG_AIRMON_LATITUDE[0] != '\0' && CONFIG_AIRMON_LONGITUDE[0] != '\0')
#define LOCATION_NAME  CONFIG_AIRMON_LOCATION_NAME
#else
#define WEATHER_ONLINE 0
#define COORDS_MANUAL  0
#define LOCATION_NAME  ""
#endif

// Location from the public IP address, remembered in NVS for offline boots
typedef struct {
    uint32_t version;
    float lat, lon;
    char city[24];
    char tz[64]; // POSIX TZ string
} geo_t;

static geo_t s_geo;
static bool s_geo_valid;
static int64_t s_geo_time_us; // last successful lookup this boot, 0 = none
static TaskHandle_t s_task;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// UTF-8 -> printable ASCII the display fonts can draw; Latin-1 letters lose their accents (ä -> a).
static void to_ascii(const char *in, char *out, size_t out_len)
{
    static const char latin1[] = "AAAAAAACEEEEIIIIDNOOOOO\0OUUUUYTsaaaaaaaceeeeiiiidnooooo\0ouuuuyty";
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p && n + 1 < out_len) {
        if (*p >= 0x20 && *p < 0x7F) {
            out[n++] = (char)*p++;
        } else if ((p[0] == 0xC3) && p[1] >= 0x80 && p[1] <= 0xBF) {
            char c = latin1[p[1] - 0x80];
            if (c) {
                out[n++] = c;
            }
            p += 2;
        } else {
            p++;
            while ((*p & 0xC0) == 0x80) { // skip the rest of a multi-byte character
                p++;
            }
        }
    }
    out[n] = '\0';
}

// GET a URL; returns a malloc'd NUL-terminated body (caller frees) or NULL.
static char *http_get(const char *url)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 15000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = "airmon-esp32",
        .buffer_size = 1024,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        return NULL;
    }
    char *body = NULL;
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "GET %.40s...: %s", url, esp_err_to_name(err));
        goto out;
    }
    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGW(TAG, "GET %.40s...: HTTP %d", url, status);
        goto out;
    }
    body = malloc(HTTP_MAX_BODY);
    if (!body) {
        goto out;
    }
    int len = 0;
    for (;;) {
        int r = esp_http_client_read(client, body + len, HTTP_MAX_BODY - 1 - len);
        if (r <= 0) {
            break;
        }
        len += r;
        if (len >= HTTP_MAX_BODY - 1) {
            ESP_LOGW(TAG, "response too large");
            free(body);
            body = NULL;
            goto out;
        }
    }
    body[len] = '\0';
out:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return body;
}

static const char *tz_lookup(const char *iana)
{
    size_t lo = 0, hi = g_tz_db_count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = strcmp(iana, g_tz_db[mid].name);
        if (c == 0) {
            return g_tz_db[mid].posix;
        }
        if (c < 0) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return NULL;
}

static void apply_tz(const char *posix)
{
    const char *cur = getenv("TZ");
    if (cur && strcmp(cur, posix) == 0) {
        return;
    }
    setenv("TZ", posix, 1);
    tzset();
    ESP_LOGI(TAG, "time zone %s", posix);
    app_notify_display(APP_DISP_BIT_REFRESH);
}

static void geo_load(void)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    geo_t g;
    size_t len = sizeof(g);
    if (nvs_get_blob(nvs, NVS_KEY_GEO, &g, &len) == ESP_OK && len == sizeof(g) && g.version == GEO_VERSION) {
        g.city[sizeof(g.city) - 1] = '\0';
        g.tz[sizeof(g.tz) - 1] = '\0';
        s_geo = g;
        s_geo_valid = true;
    }
    nvs_close(nvs);
}

static void geo_save(void)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    if (nvs_set_blob(nvs, NVS_KEY_GEO, &s_geo, sizeof(s_geo)) == ESP_OK) {
        nvs_commit(nvs);
    }
    nvs_close(nvs);
}

// ---------------------------------------------------------------------------
// Location + time zone from the public IP (ip-api.com, free, HTTP only)
// ---------------------------------------------------------------------------

static bool geolocate(void)
{
    char *body = http_get("http://ip-api.com/json/?fields=status,city,lat,lon,timezone,offset");
    if (!body) {
        return false;
    }
    cJSON *root = cJSON_Parse(body);
    free(body);
    const cJSON *status = cJSON_GetObjectItemCaseSensitive(root, "status");
    const cJSON *lat = cJSON_GetObjectItemCaseSensitive(root, "lat");
    const cJSON *lon = cJSON_GetObjectItemCaseSensitive(root, "lon");
    if (!cJSON_IsString(status) || strcmp(status->valuestring, "success") != 0 || !cJSON_IsNumber(lat) ||
        !cJSON_IsNumber(lon)) {
        ESP_LOGW(TAG, "geolocation failed");
        cJSON_Delete(root);
        return false;
    }

    geo_t g = {.version = GEO_VERSION, .lat = (float)lat->valuedouble, .lon = (float)lon->valuedouble};
    const cJSON *city = cJSON_GetObjectItemCaseSensitive(root, "city");
    if (cJSON_IsString(city)) {
        to_ascii(city->valuestring, g.city, sizeof(g.city));
    }

    // Time zone: IANA name -> POSIX rules; unknown name -> fixed current UTC offset
    const cJSON *tz = cJSON_GetObjectItemCaseSensitive(root, "timezone");
    const cJSON *offset = cJSON_GetObjectItemCaseSensitive(root, "offset");
    const char *posix = cJSON_IsString(tz) ? tz_lookup(tz->valuestring) : NULL;
    if (posix) {
        strlcpy(g.tz, posix, sizeof(g.tz));
    } else if (cJSON_IsNumber(offset)) {
        int off = offset->valueint, a = abs(off);
        // POSIX offsets are west-positive: UTC+2 is "<+0200>-2:00"
        snprintf(g.tz, sizeof(g.tz), "<%c%02d%02d>%c%d:%02d", off < 0 ? '-' : '+', a / 3600, a % 3600 / 60,
                 off < 0 ? '+' : '-', a / 3600, a % 3600 / 60);
    } else if (s_geo_valid) {
        strlcpy(g.tz, s_geo.tz, sizeof(g.tz));
    }
    ESP_LOGI(TAG, "located: %s (%.2f, %.2f), %s -> %s", g.city, g.lat, g.lon,
             cJSON_IsString(tz) ? tz->valuestring : "?", g.tz[0] ? g.tz : "?");
    cJSON_Delete(root);

    if (!s_geo_valid || memcmp(&g, &s_geo, sizeof(g)) != 0) {
        s_geo = g;
        s_geo_valid = true;
        geo_save();
    }
    if (TZ_AUTO && s_geo.tz[0]) {
        apply_tz(s_geo.tz);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Weather from Open-Meteo (free, no key)
// ---------------------------------------------------------------------------

#if WEATHER_ONLINE

// WMO weather code -> Home Assistant condition key (used by the forecast icons) and a label
static const struct {
    uint8_t code;
    const char *cond;
    const char *label;
} s_wmo[] = {
    {0, "sunny", "Clear"},
    {1, "partlycloudy", "Mainly clear"},
    {2, "partlycloudy", "Partly cloudy"},
    {3, "cloudy", "Overcast"},
    {45, "fog", "Fog"},
    {48, "fog", "Rime fog"},
    {51, "rainy", "Light drizzle"},
    {53, "rainy", "Drizzle"},
    {55, "rainy", "Heavy drizzle"},
    {56, "snowy-rainy", "Freezing drizzle"},
    {57, "snowy-rainy", "Freezing drizzle"},
    {61, "rainy", "Light rain"},
    {63, "rainy", "Rain"},
    {65, "pouring", "Heavy rain"},
    {66, "snowy-rainy", "Freezing rain"},
    {67, "snowy-rainy", "Freezing rain"},
    {71, "snowy", "Light snow"},
    {73, "snowy", "Snow"},
    {75, "snowy", "Heavy snow"},
    {77, "snowy", "Snow grains"},
    {80, "rainy", "Showers"},
    {81, "rainy", "Showers"},
    {82, "pouring", "Heavy showers"},
    {85, "snowy", "Snow showers"},
    {86, "snowy", "Snow showers"},
    {95, "lightning-rainy", "Thunderstorm"},
    {96, "hail", "Thunder, hail"},
    {99, "hail", "Thunder, hail"},
};

static int wmo_index(int code)
{
    for (size_t i = 0; i < sizeof(s_wmo) / sizeof(s_wmo[0]); i++) {
        if (s_wmo[i].code == code) {
            return (int)i;
        }
    }
    return -1;
}

static bool arr_num(const cJSON *daily, const char *key, int i, float *out)
{
    const cJSON *item = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(daily, key), i);
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    *out = (float)item->valuedouble;
    return true;
}

// Hourly temperature + humidity of the last 24 h, ending at the current hour
static void parse_hourly(const cJSON *hourly, int64_t now, app_state_t *st)
{
    const cJSON *times = cJSON_GetObjectItemCaseSensitive(hourly, "time");
    st->out_hist_start = 0;
    st->out_hist_n = 0;
    int count = cJSON_GetArraySize(times);
    for (int i = 0; i < count && st->out_hist_n < OUT_HIST_HOURS; i++) {
        const cJSON *t = cJSON_GetArrayItem(times, i);
        if (!cJSON_IsNumber(t)) {
            continue;
        }
        int64_t ts = (int64_t)t->valuedouble;
        if (ts < now - 25 * 3600 || ts > now + 3600) {
            continue;
        }
        if (st->out_hist_n == 0) {
            st->out_hist_start = ts;
        } else if (ts != st->out_hist_start + (int64_t)st->out_hist_n * 3600) {
            break; // not hourly: keep what is contiguous
        }
        float v;
        int k = st->out_hist_n++;
        st->out_hist_temp[k] = arr_num(hourly, "temperature_2m", i, &v) ? (int16_t)lroundf(v * 10.0f) : INT16_MIN;
        st->out_hist_rh[k] = arr_num(hourly, "relative_humidity_2m", i, &v) && v >= 0 && v <= 100
                                 ? (uint8_t)lroundf(v)
                                 : 0xFF;
    }
}

static bool fetch_weather(float lat, float lon, const char *loc)
{
    static const char *const wdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    char url[512];
    snprintf(url, sizeof(url),
             "https://api.open-meteo.com/v1/forecast?latitude=%.3f&longitude=%.3f"
             "&current=temperature_2m,relative_humidity_2m,weather_code,is_day"
             "&hourly=temperature_2m,relative_humidity_2m&past_hours=25&forecast_hours=1"
             "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"
             "&timezone=auto&timeformat=unixtime&forecast_days=%d",
             lat, lon, FORECAST_DAYS);
    char *body = http_get(url);
    if (!body) {
        return false;
    }
    cJSON *root = cJSON_Parse(body);
    free(body);
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(root, "current");
    const cJSON *daily = cJSON_GetObjectItemCaseSensitive(root, "daily");
    const cJSON *temp = cJSON_GetObjectItemCaseSensitive(cur, "temperature_2m");
    const cJSON *dates = cJSON_GetObjectItemCaseSensitive(daily, "time");
    if (!cJSON_IsNumber(temp) || !cJSON_IsArray(dates)) {
        ESP_LOGW(TAG, "weather: unexpected response");
        cJSON_Delete(root);
        return false;
    }

    // Current conditions
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(cur, "weather_code");
    const cJSON *is_day = cJSON_GetObjectItemCaseSensitive(cur, "is_day");
    const cJSON *cur_rh = cJSON_GetObjectItemCaseSensitive(cur, "relative_humidity_2m");
    const cJSON *cur_time = cJSON_GetObjectItemCaseSensitive(cur, "time");
    const cJSON *utc_off = cJSON_GetObjectItemCaseSensitive(root, "utc_offset_seconds");
    int64_t now = cJSON_IsNumber(cur_time) ? (int64_t)cur_time->valuedouble : (int64_t)time(NULL);
    int64_t off = cJSON_IsNumber(utc_off) ? (int64_t)utc_off->valuedouble : 0;
    int wi = cJSON_IsNumber(code) ? wmo_index(code->valueint) : -1;
    const char *label = wi < 0 ? "" : s_wmo[wi].label;
    const char *cond_key = wi < 0 ? "" : s_wmo[wi].cond;
    if (wi == 0 && cJSON_IsNumber(is_day)) {
        label = is_day->valueint ? "Sunny" : "Clear";
        cond_key = is_day->valueint ? "sunny" : "clear-night";
    }

    // Forecast
    forecast_day_t fc[FORECAST_DAYS];
    int n = 0;
    for (int i = 0; i < cJSON_GetArraySize(dates) && n < FORECAST_DAYS; i++) {
        forecast_day_t *f = &fc[n];
        memset(f, 0, sizeof(*f));
        if (!arr_num(daily, "temperature_2m_max", i, &f->hi)) {
            continue;
        }
        f->has_lo = arr_num(daily, "temperature_2m_min", i, &f->lo);
        float v;
        f->pop = arr_num(daily, "precipitation_probability_max", i, &v) ? (int)lroundf(v) : -1;
        int ci = arr_num(daily, "weather_code", i, &v) ? wmo_index((int)v) : -1;
        strlcpy(f->cond, ci < 0 ? "exceptional" : s_wmo[ci].cond, sizeof(f->cond));
        const cJSON *date = cJSON_GetArrayItem(dates, i); // local midnight as unix time
        if (cJSON_IsNumber(date)) {
            int64_t days = ((int64_t)date->valuedouble + off + 43200) / 86400; // +12 h: mid-day
            strlcpy(f->day, wdays[(days + 4) % 7], sizeof(f->day));        // 1970-01-01 was a Thursday
        }
        n++;
    }

    app_state_lock();
    app_state_t *st = app_state();
    st->weather_valid = true;
    st->out_temp_c = (float)temp->valuedouble;
    st->out_has_low_high = n > 0 && fc[0].has_lo;
    st->out_low_c = n > 0 ? fc[0].lo : 0;
    st->out_high_c = n > 0 ? fc[0].hi : 0;
    strlcpy(st->out_cond, label, sizeof(st->out_cond));
    strlcpy(st->out_cond_key, cond_key, sizeof(st->out_cond_key));
    strlcpy(st->out_loc, loc, sizeof(st->out_loc));
    st->out_has_rh = cJSON_IsNumber(cur_rh);
    st->out_rh = st->out_has_rh ? (float)cur_rh->valuedouble : 0;
    parse_hourly(cJSON_GetObjectItemCaseSensitive(root, "hourly"), now, st);
    st->weather_rx_us = esp_timer_get_time();
    memcpy(st->forecast, fc, sizeof(fc));
    st->forecast_days = n;
    strlcpy(st->forecast_loc, loc, sizeof(st->forecast_loc));
    st->forecast_rx_us = st->weather_rx_us;
    st->forecast_rx_time = (int64_t)time(NULL);
    app_state_unlock();

    cJSON_Delete(root);
    ESP_LOGI(TAG, "weather: %.1f C %s, %d forecast days", temp->valuedouble, label, n);
    app_notify_display(APP_DISP_BIT_DATA);
    return true;
}

#endif // WEATHER_ONLINE

// ---------------------------------------------------------------------------
// Worker task
// ---------------------------------------------------------------------------

static bool wifi_up(void)
{
    app_state_lock();
    bool up = app_state()->wifi_connected;
    app_state_unlock();
    return up;
}

static void online_task(void *arg)
{
    const bool need_geo = TZ_AUTO || (WEATHER_ONLINE && !COORDS_MANUAL);
    TickType_t wait = portMAX_DELAY;

    for (;;) {
        bool new_connection = ulTaskNotifyTake(pdTRUE, wait) > 0;
        if (!wifi_up()) {
            wait = portMAX_DELAY; // woken again on the next connection
            continue;
        }
        bool ok = true;

        // Re-locate on each new connection (another SSID may be elsewhere), at most every few hours
        if (need_geo && (s_geo_time_us == 0 ||
                         (new_connection && esp_timer_get_time() - s_geo_time_us > GEO_REFRESH_US))) {
            if (geolocate()) {
                s_geo_time_us = esp_timer_get_time();
            } else {
                ok = false;
            }
        }

#if WEATHER_ONLINE
        float lat, lon;
        bool have_coords = true;
        if (COORDS_MANUAL) {
            lat = strtof(CONFIG_AIRMON_LATITUDE, NULL);
            lon = strtof(CONFIG_AIRMON_LONGITUDE, NULL);
        } else if (s_geo_valid) {
            lat = s_geo.lat;
            lon = s_geo.lon;
        } else {
            have_coords = false;
        }
        const char *loc = LOCATION_NAME[0] ? LOCATION_NAME : (s_geo_valid ? s_geo.city : "");
        if (have_coords) {
            ok = fetch_weather(lat, lon, loc) && ok;
        } else {
            ok = false;
        }
        wait = pdMS_TO_TICKS(ok ? CONFIG_AIRMON_WEATHER_INTERVAL_MIN * 60 * 1000 : RETRY_MS);
#else
        wait = ok ? portMAX_DELAY : pdMS_TO_TICKS(RETRY_MS);
#endif
    }
}

void online_init(void)
{
    geo_load();
    if (!TZ_AUTO) {
        setenv("TZ", CONFIG_AIRMON_TZ, 1);
    } else {
        setenv("TZ", s_geo_valid && s_geo.tz[0] ? s_geo.tz : "UTC0", 1);
        ESP_LOGI(TAG, "automatic time zone, %s %s", s_geo_valid ? "remembered" : "default",
                 getenv("TZ"));
    }
    tzset();

    if (TZ_AUTO || WEATHER_ONLINE) {
        xTaskCreate(online_task, "online", 8192, NULL, 3, &s_task);
    }
}

void online_get_info(online_info_t *out)
{
    *out = (online_info_t){.coords_manual = COORDS_MANUAL, .tz_auto = TZ_AUTO};
    out->have_coords = online_location(&out->lat, &out->lon);
    strlcpy(out->name, LOCATION_NAME[0] ? LOCATION_NAME : (s_geo_valid ? s_geo.city : ""), sizeof(out->name));
}

const char *online_weather_source(void)
{
    return WEATHER_ONLINE ? "Open-Meteo" : "Home Assistant";
}

bool online_location(float *lat, float *lon)
{
    if (COORDS_MANUAL) {
#if CONFIG_AIRMON_WEATHER_OPENMETEO
        *lat = strtof(CONFIG_AIRMON_LATITUDE, NULL);
        *lon = strtof(CONFIG_AIRMON_LONGITUDE, NULL);
#endif
        return true;
    }
    if (!s_geo_valid) {
        return false;
    }
    *lat = s_geo.lat;
    *lon = s_geo.lon;
    return true;
}

void online_notify_connected(void)
{
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}
