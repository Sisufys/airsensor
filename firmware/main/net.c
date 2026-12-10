#include "net.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mdns.h"
#include "mqtt_client.h"

#include "app_state.h"
#include "online.h"
#include "sensors.h"
#include "settings.h"

static const char *TAG = "net";

#define TOPIC_LEN 96

static esp_mqtt_client_handle_t s_mqtt;
static bool s_mqtt_started;

static char s_base[48];              // airmon/<id>
static char s_topic_state[TOPIC_LEN];
static char s_topic_avail[TOPIC_LEN];
static char s_topic_weather[TOPIC_LEN];
static char s_topic_forecast[TOPIC_LEN];
static char s_topic_settings[TOPIC_LEN];
static char s_topic_diag[TOPIC_LEN];
static char s_topic_cmd_prefix[TOPIC_LEN]; // <base>/cmd/
static char s_topic_cmd_all[TOPIC_LEN];

// Command topic for a command name, e.g. "graph_scale" -> airmon/<id>/cmd/graph_scale
static const char *cmd_topic(const char *name)
{
    static char buf[TOPIC_LEN];
    snprintf(buf, sizeof(buf), "%s%s", s_topic_cmd_prefix, name);
    return buf;
}

// ---------------------------------------------------------------------------
// Home Assistant MQTT discovery
// ---------------------------------------------------------------------------

static void publish_discovery(const char *component, const char *object_id, const char *body)
{
    char topic[TOPIC_LEN];
    snprintf(topic, sizeof(topic), "homeassistant/%s/%s/%s/config", component, CONFIG_AIRMON_DEVICE_ID, object_id);

    char payload[1024];
    snprintf(payload, sizeof(payload),
             "{%s,"
             "\"unique_id\":\"%s_%s\","
             "\"availability_topic\":\"%s\","
             "\"device\":{\"identifiers\":[\"%s\"],\"name\":\"Air Monitor\","
             "\"manufacturer\":\"DIY\",\"model\":\"ESP32-C6 SCD30 SPS30 e-paper\","
             "\"sw_version\":\"%s\"}}",
             body, CONFIG_AIRMON_DEVICE_ID, object_id, s_topic_avail, CONFIG_AIRMON_DEVICE_ID,
             esp_app_get_description()->version);
    esp_mqtt_client_enqueue(s_mqtt, topic, payload, 0, 1, 1, true);
}

// Optional JSON attributes: "entity_category" and "icon"
static int add_category_icon(char *buf, size_t len, const char *category, const char *icon)
{
    int n = 0;
    if (category) {
        n += snprintf(buf + n, len - n, ",\"entity_category\":\"%s\"", category);
    }
    if (icon) {
        n += snprintf(buf + n, len - n, ",\"icon\":\"%s\"", icon);
    }
    return n;
}

// Sensor reading `json_key` from `state_topic`. device_class / unit / category / icon may be NULL.
static void publish_discovery_sensor(const char *object_id, const char *name, const char *state_topic,
                                     const char *json_key, const char *device_class, const char *unit,
                                     const char *category, const char *icon)
{
    char body[640];
    int n = snprintf(body, sizeof(body),
                     "\"name\":\"%s\",\"state_topic\":\"%s\",\"value_template\":\"{{ value_json.%s }}\"",
                     name, state_topic, json_key);
    if (device_class) {
        n += snprintf(body + n, sizeof(body) - n, ",\"device_class\":\"%s\"", device_class);
    }
    if (unit) {
        n += snprintf(body + n, sizeof(body) - n, ",\"unit_of_measurement\":\"%s\",\"state_class\":\"measurement\"", unit);
    }
    add_category_icon(body + n, sizeof(body) - n, category, icon);
    publish_discovery("sensor", object_id, body);
}

// Switch whose state is the boolean `json_key` of the settings topic
static void publish_discovery_switch(const char *object_id, const char *name, const char *json_key, const char *icon)
{
    char body[640];
    int n = snprintf(body, sizeof(body),
                     "\"name\":\"%s\",\"command_topic\":\"%s\",\"state_topic\":\"%s\","
                     "\"value_template\":\"{{ 'ON' if value_json.%s else 'OFF' }}\"",
                     name, cmd_topic(object_id), s_topic_settings, json_key);
    add_category_icon(body + n, sizeof(body) - n, "config", icon);
    publish_discovery("switch", object_id, body);
}

// Number whose state is `json_key` of the settings topic
static void publish_discovery_number(const char *object_id, const char *name, float min, float max, float step,
                                     const char *unit, const char *icon)
{
    char body[640];
    int n = snprintf(body, sizeof(body),
                     "\"name\":\"%s\",\"command_topic\":\"%s\",\"state_topic\":\"%s\","
                     "\"value_template\":\"{{ value_json.%s }}\",\"min\":%g,\"max\":%g,\"step\":%g,"
                     "\"mode\":\"box\"",
                     name, cmd_topic(object_id), s_topic_settings, object_id, min, max, step);
    if (unit) {
        n += snprintf(body + n, sizeof(body) - n, ",\"unit_of_measurement\":\"%s\"", unit);
    }
    add_category_icon(body + n, sizeof(body) - n, "config", icon);
    publish_discovery("number", object_id, body);
}

static void publish_discovery_button(const char *object_id, const char *name, const char *category, const char *icon)
{
    char body[512];
    int n = snprintf(body, sizeof(body), "\"name\":\"%s\",\"command_topic\":\"%s\",\"payload_press\":\"PRESS\"",
                     name, cmd_topic(object_id));
    add_category_icon(body + n, sizeof(body) - n, category, icon);
    publish_discovery("button", object_id, body);
}

// JSON array of the names, e.g. ["24h","12h"], for a select entity's options
static void options_json(char *buf, size_t len, const char *(*name)(int), int count)
{
    int n = snprintf(buf, len, "[");
    for (int i = 0; i < count && n < (int)len; i++) {
        n += snprintf(buf + n, len - n, "%s\"%s\"", i ? "," : "", name(i));
    }
    if (n < (int)len) {
        snprintf(buf + n, len - n, "]");
    }
}

static const char *scale_option(int i)
{
    return graph_scale_name((graph_scale_t)i);
}

static const char *screen_option(int i)
{
    return screen_name((screen_t)i);
}

static void publish_all_discovery(void)
{
    // Measurements
    publish_discovery_sensor("co2", "CO2", s_topic_state, "co2", "carbon_dioxide", "ppm", NULL, NULL);
    publish_discovery_sensor("temperature", "Temperature", s_topic_state, "temperature", "temperature", "°C", NULL, NULL);
    publish_discovery_sensor("humidity", "Humidity", s_topic_state, "humidity", "humidity", "%", NULL, NULL);
    publish_discovery_sensor("pm1_0", "PM1.0", s_topic_state, "pm1_0", "pm1", "µg/m³", NULL, NULL);
    publish_discovery_sensor("pm2_5", "PM2.5", s_topic_state, "pm2_5", "pm25", "µg/m³", NULL, NULL);
    publish_discovery_sensor("pm4_0", "PM4.0", s_topic_state, "pm4_0", "pm25", "µg/m³", NULL, NULL);
    publish_discovery_sensor("pm10", "PM10", s_topic_state, "pm10", "pm10", "µg/m³", NULL, NULL);

    // Diagnostics
    publish_discovery_sensor("rssi", "Wi-Fi signal", s_topic_diag, "rssi", "signal_strength", "dBm", "diagnostic", NULL);
    publish_discovery_sensor("uptime", "Uptime", s_topic_diag, "uptime", "duration", "s", "diagnostic", NULL);
    publish_discovery_sensor("reset_reason", "Last reset reason", s_topic_diag, "reset_reason", NULL, NULL,
                             "diagnostic", "mdi:restart-alert");
    publish_discovery_sensor("heap_free", "Free memory", s_topic_diag, "heap_free", "data_size", "B", "diagnostic", NULL);
    publish_discovery_sensor("heap_min", "Lowest free memory", s_topic_diag, "heap_min", "data_size", "B", "diagnostic", NULL);
    publish_discovery_sensor("i2c_errors", "I2C errors", s_topic_diag, "i2c_errors", NULL, NULL, "diagnostic", "mdi:alert-circle-outline");
    publish_discovery_sensor("wifi_reconnects", "Wi-Fi reconnects", s_topic_diag, "wifi_reconnects", NULL, NULL,
                             "diagnostic", "mdi:wifi-refresh");
    publish_discovery_sensor("sps30_status", "SPS30 status", s_topic_diag, "sps30_status", NULL, NULL, "diagnostic",
                             "mdi:fan");
    publish_discovery_sensor("wifi_ssid", "Wi-Fi network", s_topic_diag, "ssid", NULL, NULL, "diagnostic", "mdi:wifi");
    publish_discovery_sensor("ip", "IP address", s_topic_diag, "ip", NULL, NULL, "diagnostic", "mdi:ip-network");
    publish_discovery_sensor("address", "Network name", s_topic_diag, "address", NULL, NULL, "diagnostic", "mdi:web");
    publish_discovery_sensor("time_zone", "Time zone", s_topic_diag, "tz", NULL, NULL, "diagnostic", "mdi:map-clock");
    publish_discovery_sensor("time_zone_mode", "Time zone source", s_topic_diag, "tz_mode", NULL, NULL, "diagnostic",
                             "mdi:map-clock");
    publish_discovery_sensor("location", "Location", s_topic_diag, "location", NULL, NULL, "diagnostic",
                             "mdi:map-marker");
    publish_discovery_sensor("location_mode", "Location source", s_topic_diag, "location_mode", NULL, NULL,
                             "diagnostic", "mdi:map-marker-question");
    publish_discovery_sensor("weather_source", "Weather source", s_topic_diag, "weather_source", NULL, NULL,
                             "diagnostic", "mdi:weather-partly-cloudy");
    publish_discovery_sensor("weather_updated", "Weather updated", s_topic_diag, "weather_updated", "timestamp", NULL,
                             "diagnostic", NULL);
    publish_discovery_sensor("scd30_fw", "SCD30 firmware", s_topic_diag, "scd30_fw", NULL, NULL, "diagnostic",
                             "mdi:chip");
    publish_discovery_sensor("sps30_fw", "SPS30 firmware", s_topic_diag, "sps30_fw", NULL, NULL, "diagnostic",
                             "mdi:chip");
    publish_discovery_sensor("sps30_serial", "SPS30 serial number", s_topic_diag, "sps30_serial", NULL, NULL,
                             "diagnostic", "mdi:barcode");

    char body[512];
    snprintf(body, sizeof(body),
             "\"name\":\"Night mode active\",\"state_topic\":\"%s\","
             "\"value_template\":\"{{ 'ON' if value_json.night_active else 'OFF' }}\","
             "\"entity_category\":\"diagnostic\",\"icon\":\"mdi:weather-night\"",
             s_topic_settings);
    publish_discovery("binary_sensor", "night_active", body);

    // Display
    char options[128];
    options_json(options, sizeof(options), scale_option, GRAPH_SCALE_COUNT);
    snprintf(body, sizeof(body),
             "\"name\":\"Graph scale\",\"icon\":\"mdi:chart-bar\","
             "\"command_topic\":\"%s\",\"state_topic\":\"%s\","
             "\"value_template\":\"{{ value_json.graph_scale }}\",\"options\":%s",
             cmd_topic("graph_scale"), s_topic_state, options);
    publish_discovery("select", "graph_scale", body);

    options_json(options, sizeof(options), screen_option, SCREEN_COUNT);
    snprintf(body, sizeof(body),
             "\"name\":\"Display screen\",\"icon\":\"mdi:monitor\","
             "\"command_topic\":\"%s\",\"state_topic\":\"%s\","
             "\"value_template\":\"{{ value_json.screen }}\",\"options\":%s",
             cmd_topic("screen"), s_topic_settings, options);
    publish_discovery("select", "screen", body);

    publish_discovery_button("refresh", "Refresh display", NULL, "mdi:refresh");

    // Dark mode: off / on / auto (sunset to sunrise). Replaces the earlier on/off switch entity.
    char old_topic[TOPIC_LEN];
    snprintf(old_topic, sizeof(old_topic), "homeassistant/switch/%s/dark/config", CONFIG_AIRMON_DEVICE_ID);
    esp_mqtt_client_enqueue(s_mqtt, old_topic, "", 0, 1, 1, true);
    snprintf(body, sizeof(body),
             "\"name\":\"Dark mode\",\"icon\":\"mdi:theme-light-dark\",\"entity_category\":\"config\","
             "\"command_topic\":\"%s\",\"state_topic\":\"%s\","
             "\"value_template\":\"{{ value_json.dark }}\",\"options\":[\"off\",\"on\",\"auto\"]",
             cmd_topic("dark"), s_topic_settings);
    publish_discovery("select", "dark", body);
    snprintf(body, sizeof(body),
             "\"name\":\"Dark mode active\",\"state_topic\":\"%s\","
             "\"value_template\":\"{{ 'ON' if value_json.dark_active else 'OFF' }}\","
             "\"entity_category\":\"diagnostic\",\"icon\":\"mdi:theme-light-dark\"",
             s_topic_settings);
    publish_discovery("binary_sensor", "dark_active", body);

    // Night mode
    publish_discovery_switch("night", "Night mode", "night", "mdi:weather-night");
    publish_discovery_number("night_start", "Night mode start hour", 0, 23, 1, "h", "mdi:clock-start");
    publish_discovery_number("night_end", "Night mode end hour", 0, 23, 1, "h", "mdi:clock-end");
    publish_discovery_number("night_rise", "Night mode wake-up CO2 rise", 50, 500, 10, "ppm", "mdi:trending-up");

    // SCD30 calibration
    publish_discovery_switch("asc", "CO2 auto-calibration", "asc", "mdi:auto-fix");
    publish_discovery_number("frc_ref", "CO2 calibration reference", 400, 2000, 1, "ppm", "mdi:target");
    publish_discovery_button("calibrate", "Calibrate CO2 now (2+ min in reference air)", "config", "mdi:tune");
    publish_discovery_number("temp_offset", "Temperature offset", 0, 10, 0.1, "°C", "mdi:thermometer-minus");
    publish_discovery_number("altitude", "Altitude", 0, 3000, 10, "m", "mdi:altimeter");

    // SPS30
    publish_discovery_switch("pm_fan", "Particle sensor fan", "pm_fan", "mdi:fan");
    publish_discovery_button("fan_clean", "Clean SPS30 fan", "config", "mdi:fan-alert");
}

// ---------------------------------------------------------------------------
// State publishing
// ---------------------------------------------------------------------------

void net_json_add_num(cJSON *obj, const char *key, bool valid, double value)
{
    if (valid) {
        cJSON_AddNumberToObject(obj, key, value);
    } else {
        cJSON_AddNullToObject(obj, key);
    }
}

static void publish_json(cJSON *root, const char *topic, bool retain)
{
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json) {
        esp_mqtt_client_enqueue(s_mqtt, topic, json, 0, 1, retain, true);
        cJSON_free(json);
    }
}

void net_publish_state(void)
{
    app_state_t st;
    app_state_snapshot(&st);
    if (!s_mqtt || !st.mqtt_connected) {
        return;
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return;
    }
    net_json_add_num(root, "co2", st.co2_valid, round(st.co2_ppm));
    net_json_add_num(root, "temperature", st.co2_valid, round(st.temperature_c * 10.0) / 10.0);
    net_json_add_num(root, "humidity", st.co2_valid, round(st.humidity_rh * 10.0) / 10.0);
    net_json_add_num(root, "pm1_0", st.pm_valid, round(st.pm1_0 * 10.0) / 10.0);
    net_json_add_num(root, "pm2_5", st.pm_valid, round(st.pm2_5 * 10.0) / 10.0);
    net_json_add_num(root, "pm4_0", st.pm_valid, round(st.pm4_0 * 10.0) / 10.0);
    net_json_add_num(root, "pm10", st.pm_valid, round(st.pm10 * 10.0) / 10.0);
    cJSON_AddStringToObject(root, "graph_scale", graph_scale_name(st.graph_scale));
    publish_json(root, s_topic_state, false);
}

cJSON *net_settings_json(const app_state_t *st)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    if (st->scd30_info_valid) {
        cJSON_AddBoolToObject(root, "asc", st->asc_enabled);
        cJSON_AddNumberToObject(root, "temp_offset", round(st->temp_offset_c * 100.0) / 100.0);
        cJSON_AddNumberToObject(root, "altitude", st->altitude_m);
    }
    cJSON_AddNumberToObject(root, "frc_ref", st->settings.frc_ref_ppm);
    cJSON_AddBoolToObject(root, "night", st->settings.night_enabled);
    cJSON_AddNumberToObject(root, "night_start", st->settings.night_start);
    cJSON_AddNumberToObject(root, "night_end", st->settings.night_end);
    cJSON_AddNumberToObject(root, "night_rise", st->settings.night_wake_rise_ppm);
    cJSON_AddBoolToObject(root, "night_active", st->night_active);
    cJSON_AddStringToObject(root, "screen", screen_name(st->screen));
    cJSON_AddStringToObject(root, "dark", dark_mode_name(st->settings.dark_mode));
    cJSON_AddBoolToObject(root, "dark_active", st->dark_active);
    cJSON_AddBoolToObject(root, "pm_fan", st->sps30_enabled);
    return root;
}

void net_publish_settings(void)
{
    if (!s_mqtt) {
        return;
    }
    app_state_t *st = malloc(sizeof(*st));
    if (!st) {
        return;
    }
    app_state_snapshot(st);
    cJSON *root = st->mqtt_connected ? net_settings_json(st) : NULL;
    free(st);
    if (root) {
        publish_json(root, s_topic_settings, true);
    }
}

static const char *reset_reason_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_EXT: return "external reset";
    case ESP_RST_USB: return "USB reset";
    case ESP_RST_JTAG: return "JTAG reset";
    default: return "unknown";
    }
}

const char *net_reset_reason(void)
{
    return reset_reason_name(esp_reset_reason());
}

void net_publish_diag(void)
{
    app_state_t st;
    app_state_snapshot(&st);
    if (!s_mqtt || !st.mqtt_connected) {
        return;
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return;
    }
    net_add_diag_info(root, &st);
    publish_json(root, s_topic_diag, false);
}

const char *net_mqtt_host(void)
{
    static char host[64];
    const char *uri = CONFIG_AIRMON_MQTT_URI;
    const char *p = strstr(uri, "://");
    p = p ? p + 3 : uri;
    size_t n = strcspn(p, ":/");
    if (n >= sizeof(host)) {
        n = sizeof(host) - 1;
    }
    memcpy(host, p, n);
    host[n] = '\0';
    return host;
}

void net_add_diag_info(cJSON *o, const app_state_t *st)
{
    char buf[80];
    cJSON_AddNumberToObject(o, "uptime", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddStringToObject(o, "reset_reason", net_reset_reason());
    cJSON_AddNumberToObject(o, "heap_free", esp_get_free_heap_size());
    cJSON_AddNumberToObject(o, "heap_min", esp_get_minimum_free_heap_size());
    cJSON_AddNumberToObject(o, "i2c_errors", st->i2c_errors);
    cJSON_AddNumberToObject(o, "wifi_reconnects", st->wifi_reconnects);
    cJSON_AddStringToObject(o, "sps30_status", sps30_status_name(st->sps30_status));
    wifi_ap_record_t ap;
    net_json_add_num(o, "rssi", esp_wifi_sta_get_ap_info(&ap) == ESP_OK, ap.rssi);
    cJSON_AddStringToObject(o, "ssid", st->wifi_connected ? st->ssid : "");
    cJSON_AddStringToObject(o, "ip", st->wifi_connected ? st->ip : "");
    snprintf(buf, sizeof(buf), "%s.local", CONFIG_AIRMON_HOSTNAME);
    cJSON_AddStringToObject(o, "address", buf);
    cJSON_AddNumberToObject(o, "wifi_networks", net_wifi_count());

    online_info_t info;
    online_get_info(&info);
    const char *tz = getenv("TZ");
    cJSON_AddStringToObject(o, "tz", tz ? tz : "UTC0");
    cJSON_AddStringToObject(o, "tz_mode", info.tz_auto ? "auto (IP address)" : "fixed (menuconfig)");
    if (info.have_coords) {
        snprintf(buf, sizeof(buf), "%s%s%.2f, %.2f", info.name, info.name[0] ? " " : "", info.lat, info.lon);
    } else {
        strlcpy(buf, info.name[0] ? info.name : "unknown", sizeof(buf));
    }
    cJSON_AddStringToObject(o, "location", buf);
    cJSON_AddStringToObject(o, "location_mode", info.coords_manual ? "menuconfig" : "IP address");
    cJSON_AddStringToObject(o, "weather_source", online_weather_source());
    if (app_clock_valid((time_t)st->forecast_rx_time)) {
        time_t t = (time_t)st->forecast_rx_time;
        struct tm tm;
        gmtime_r(&t, &tm);
        strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S+00:00", &tm);
        cJSON_AddStringToObject(o, "weather_updated", buf);
    } else {
        cJSON_AddNullToObject(o, "weather_updated");
    }
    if (st->scd30_info_valid) {
        snprintf(buf, sizeof(buf), "%u.%u", st->scd30_fw_major, st->scd30_fw_minor);
        cJSON_AddStringToObject(o, "scd30_fw", buf);
    } else {
        cJSON_AddNullToObject(o, "scd30_fw");
    }
    if (st->sps30_serial[0]) {
        snprintf(buf, sizeof(buf), "%u.%u", st->sps30_fw_major, st->sps30_fw_minor);
        cJSON_AddStringToObject(o, "sps30_fw", buf);
        cJSON_AddStringToObject(o, "sps30_serial", st->sps30_serial);
    } else {
        cJSON_AddNullToObject(o, "sps30_fw");
        cJSON_AddNullToObject(o, "sps30_serial");
    }
}

// ---------------------------------------------------------------------------
// Incoming messages
// ---------------------------------------------------------------------------

static bool topic_is(const esp_mqtt_event_handle_t ev, const char *topic)
{
    size_t len = strlen(topic);
    return ev->topic_len == (int)len && memcmp(ev->topic, topic, len) == 0;
}

static bool json_get_number(const cJSON *obj, const char *key, float *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(item)) {
        *out = (float)item->valuedouble;
        return true;
    }
    if (cJSON_IsString(item) && item->valuestring) {
        char *end = NULL;
        float v = strtof(item->valuestring, &end);
        if (end != item->valuestring) {
            *out = v;
            return true;
        }
    }
    return false;
}

// Copy a JSON string keeping only characters the display fonts can draw (printable ASCII).
static void json_get_ascii(const cJSON *obj, const char *key, char *out, size_t out_len)
{
    out[0] = '\0';
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsString(item) || !item->valuestring) {
        return;
    }
    size_t n = 0;
    for (const char *p = item->valuestring; *p && n + 1 < out_len; p++) {
        if (*p >= 0x20 && *p < 0x7F) {
            out[n++] = *p;
        }
    }
    out[n] = '\0';
}

static void handle_weather(const char *data, int len)
{
    cJSON *root = cJSON_ParseWithLength(data, len);
    if (!root) {
        ESP_LOGW(TAG, "weather: invalid JSON");
        return;
    }

    float temp = 0, lo = 0, hi = 0;
    if (!json_get_number(root, "temp", &temp)) {
        ESP_LOGW(TAG, "weather: missing \"temp\"");
        cJSON_Delete(root);
        return;
    }
    bool has_lo = json_get_number(root, "low", &lo);
    bool has_hi = json_get_number(root, "high", &hi);
    float rh = 0;
    bool has_rh = json_get_number(root, "humidity", &rh);

    app_state_lock();
    app_state_t *st = app_state();
    st->weather_valid = true;
    st->out_temp_c = temp;
    st->out_has_low_high = has_lo && has_hi;
    st->out_low_c = lo;
    st->out_high_c = hi;
    st->out_has_rh = has_rh;
    st->out_rh = rh;
    json_get_ascii(root, "cond", st->out_cond, sizeof(st->out_cond));
    strlcpy(st->out_cond_key, st->out_cond, sizeof(st->out_cond_key)); // HA sends the condition key
    json_get_ascii(root, "loc", st->out_loc, sizeof(st->out_loc));
    st->weather_rx_us = esp_timer_get_time();
    app_state_unlock();

    cJSON_Delete(root);
    ESP_LOGI(TAG, "weather updated: %.1f C", temp);
}

static void handle_forecast(const char *data, int len)
{
    cJSON *root = cJSON_ParseWithLength(data, len);
    const cJSON *days = root ? cJSON_GetObjectItemCaseSensitive(root, "days") : NULL;
    if (!cJSON_IsArray(days)) {
        ESP_LOGW(TAG, "forecast: expected {\"days\":[...]}");
        cJSON_Delete(root);
        return;
    }

    forecast_day_t fc[FORECAST_DAYS];
    int n = 0;
    const cJSON *d;
    cJSON_ArrayForEach(d, days) {
        if (n >= FORECAST_DAYS) {
            break;
        }
        forecast_day_t *f = &fc[n];
        memset(f, 0, sizeof(*f));
        if (!json_get_number(d, "hi", &f->hi)) {
            continue;
        }
        f->has_lo = json_get_number(d, "lo", &f->lo);
        float pop = -1;
        f->pop = json_get_number(d, "pop", &pop) ? (int)lroundf(pop) : -1;
        json_get_ascii(d, "cond", f->cond, sizeof(f->cond));
        json_get_ascii(d, "day", f->day, sizeof(f->day));
        if (!f->day[0]) {
            // Weekday from an ISO date "YYYY-MM-DD..."
            char date[16];
            int y, m, dd;
            json_get_ascii(d, "date", date, sizeof(date));
            if (sscanf(date, "%d-%d-%d", &y, &m, &dd) == 3) {
                struct tm tm = {.tm_year = y - 1900, .tm_mon = m - 1, .tm_mday = dd, .tm_hour = 12};
                mktime(&tm);
                strftime(f->day, sizeof(f->day), "%a", &tm);
            }
        }
        n++;
    }

    app_state_lock();
    app_state_t *st = app_state();
    memcpy(st->forecast, fc, sizeof(fc));
    st->forecast_days = n;
    json_get_ascii(root, "loc", st->forecast_loc, sizeof(st->forecast_loc));
    st->forecast_rx_us = esp_timer_get_time();
    st->forecast_rx_time = (int64_t)time(NULL);
    app_state_unlock();
    cJSON_Delete(root);
    ESP_LOGI(TAG, "forecast updated: %d days", n);
    app_notify_display(APP_DISP_BIT_DATA);
}

// Copy a (short) payload into a NUL-terminated string.
static void payload_str(const esp_mqtt_event_handle_t ev, char *out, size_t out_len)
{
    size_t n = (size_t)ev->data_len < out_len - 1 ? (size_t)ev->data_len : out_len - 1;
    memcpy(out, ev->data, n);
    out[n] = '\0';
}

static bool parse_number(const char *s, float min, float max, float *out)
{
    char *end = NULL;
    float v = strtof(s, &end);
    if (end == s || v < min || v > max) {
        ESP_LOGW(TAG, "HA: value '%s' outside %g..%g", s, min, max);
        return false;
    }
    *out = v;
    return true;
}

static void settings_changed(void)
{
    settings_save();
    net_publish_settings();
    app_notify_display(APP_DISP_BIT_REFRESH);
}

void net_command(const char *cmd, const char *arg)
{
    float v;
    ESP_LOGI(TAG, "command: %s = %s", cmd, arg);

    if (strcmp(cmd, "dark") == 0) {
        // "off" / "on" / "auto" (also ON/OFF from a switch)
        uint8_t mode = strcasecmp(arg, "auto") == 0 ? DARK_MODE_AUTO
                       : strcasecmp(arg, "on") == 0 ? DARK_MODE_ON
                       : strcasecmp(arg, "off") == 0 ? DARK_MODE_OFF
                                                     : 0xFF;
        if (mode == 0xFF) {
            return;
        }
        app_state_lock();
        app_state()->settings.dark_mode = mode;
        app_state_unlock();
        settings_save();
        net_publish_settings();
        app_notify_display(APP_DISP_BIT_FULL);
    } else if (strcmp(cmd, "refresh") == 0) {
        app_notify_display(APP_DISP_BIT_FULL);
    } else if (strcmp(cmd, "graph_scale") == 0) {
        graph_scale_t scale;
        if (graph_scale_from_name(arg, &scale)) {
            app_state_lock();
            app_state()->graph_scale = scale;
            app_state_unlock();
            net_publish_state();
            app_notify_display(APP_DISP_BIT_REFRESH);
        }
    } else if (strcmp(cmd, "screen") == 0) {
        screen_t screen;
        if (screen_from_name(arg, &screen)) {
            app_state_lock();
            app_state()->screen = screen;
            app_state_unlock();
            net_publish_settings();
            app_notify_display(APP_DISP_BIT_REFRESH);
        }
    } else if (strcmp(cmd, "night") == 0) {
        app_state_lock();
        app_state()->settings.night_enabled = strcmp(arg, "ON") == 0;
        app_state_unlock();
        settings_changed();
    } else if ((strcmp(cmd, "night_start") == 0 || strcmp(cmd, "night_end") == 0) && parse_number(arg, 0, 23, &v)) {
        app_state_lock();
        if (cmd[6] == 's') {
            app_state()->settings.night_start = (uint8_t)lroundf(v);
        } else {
            app_state()->settings.night_end = (uint8_t)lroundf(v);
        }
        app_state_unlock();
        settings_changed();
    } else if (strcmp(cmd, "night_rise") == 0 && parse_number(arg, 50, 500, &v)) {
        app_state_lock();
        app_state()->settings.night_wake_rise_ppm = (uint16_t)lroundf(v);
        app_state_unlock();
        settings_changed();
    } else if (strcmp(cmd, "frc_ref") == 0 && parse_number(arg, 400, 2000, &v)) {
        app_state_lock();
        app_state()->settings.frc_ref_ppm = (uint16_t)lroundf(v);
        app_state_unlock();
        settings_save();
        net_publish_settings();
    } else if (strcmp(cmd, "asc") == 0) {
        sensors_send_cmd(SENSOR_CMD_SET_ASC, strcmp(arg, "ON") == 0);
    } else if (strcmp(cmd, "calibrate") == 0) {
        sensors_send_cmd(SENSOR_CMD_CALIBRATE, 0);
    } else if (strcmp(cmd, "temp_offset") == 0 && parse_number(arg, 0, 10, &v)) {
        sensors_send_cmd(SENSOR_CMD_SET_TEMP_OFFSET, (int)lroundf(v * 100.0f));
    } else if (strcmp(cmd, "altitude") == 0 && parse_number(arg, 0, 3000, &v)) {
        sensors_send_cmd(SENSOR_CMD_SET_ALTITUDE, (int)lroundf(v));
    } else if (strcmp(cmd, "pm_fan") == 0) {
        // The sensor task sees the flag at its next poll and stops / starts the SPS30
        app_state_lock();
        app_state()->sps30_enabled = strcasecmp(arg, "ON") == 0;
        app_state_unlock();
        settings_save_sps30_enabled();
        net_publish_settings();
    } else if (strcmp(cmd, "fan_clean") == 0) {
        sensors_send_cmd(SENSOR_CMD_FAN_CLEAN, 0);
    }
}

static void handle_data(esp_mqtt_event_handle_t ev)
{
    // Ignore fragmented (large) messages; all expected payloads are small.
    if (ev->current_data_offset != 0 || ev->data_len != ev->total_data_len) {
        return;
    }

    if (topic_is(ev, s_topic_weather)) {
        handle_weather(ev->data, ev->data_len);
    } else if (topic_is(ev, s_topic_forecast)) {
        handle_forecast(ev->data, ev->data_len);
    } else {
        size_t plen = strlen(s_topic_cmd_prefix);
        if (ev->topic_len > (int)plen && ev->topic_len - (int)plen < 24 &&
            memcmp(ev->topic, s_topic_cmd_prefix, plen) == 0) {
            char cmd[24], arg[24];
            memcpy(cmd, ev->topic + plen, ev->topic_len - plen);
            cmd[ev->topic_len - plen] = '\0';
            payload_str(ev, arg, sizeof(arg));
            net_command(cmd, arg);
        }
    }
}

static void mqtt_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t ev = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "MQTT connected");
        app_state_lock();
        app_state()->mqtt_connected = true;
        app_state_unlock();
        esp_mqtt_client_enqueue(s_mqtt, s_topic_avail, "online", 0, 1, 1, true);
        publish_all_discovery();
        esp_mqtt_client_subscribe(s_mqtt, s_topic_cmd_all, 1);
#if CONFIG_AIRMON_WEATHER_HA
        esp_mqtt_client_subscribe(s_mqtt, s_topic_weather, 1);
        esp_mqtt_client_subscribe(s_mqtt, s_topic_forecast, 1);
        ESP_LOGI(TAG, "Listening for weather on '%s', forecast on '%s'", s_topic_weather, s_topic_forecast);
#endif
        ESP_LOGI(TAG, "Listening for commands on '%s'", s_topic_cmd_all);
        net_publish_state();
        net_publish_settings();
        net_publish_diag();
        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "MQTT disconnected");
        app_state_lock();
        app_state()->mqtt_connected = false;
        app_state_unlock();
        break;
    case MQTT_EVENT_PUBLISHED:
        // Broker acknowledged a QoS 1 publish
        app_state_lock();
        app_state()->mqtt_last_ack_us = esp_timer_get_time();
        app_state_unlock();
        break;
    case MQTT_EVENT_DATA:
        handle_data(ev);
        break;
    case MQTT_EVENT_ERROR:
        ESP_LOGW(TAG, "MQTT error");
        break;
    default:
        break;
    }
}

static void mqtt_start(void)
{
    if (s_mqtt_started || !APP_MQTT_ENABLED) {
        return;
    }
    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = CONFIG_AIRMON_MQTT_URI,
        .credentials.client_id = CONFIG_AIRMON_DEVICE_ID,
        .credentials.username = CONFIG_AIRMON_MQTT_USER[0] ? CONFIG_AIRMON_MQTT_USER : NULL,
        .credentials.authentication.password = CONFIG_AIRMON_MQTT_PASS[0] ? CONFIG_AIRMON_MQTT_PASS : NULL,
        .session.last_will = {
            .topic = s_topic_avail,
            .msg = "offline",
            .qos = 1,
            .retain = 1,
        },
        .session.keepalive = 60,
        .buffer.size = 1536,
    };
    s_mqtt = esp_mqtt_client_init(&cfg);
    if (!s_mqtt) {
        ESP_LOGE(TAG, "MQTT client init failed");
        return;
    }
    esp_mqtt_client_register_event(s_mqtt, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    if (esp_mqtt_client_start(s_mqtt) == ESP_OK) {
        s_mqtt_started = true;
        ESP_LOGI(TAG, "MQTT client started (%s)", CONFIG_AIRMON_MQTT_URI);
    }
}

// ---------------------------------------------------------------------------
// Wi-Fi (up to 3 networks) + SNTP
// ---------------------------------------------------------------------------

typedef struct {
    const char *ssid;
    const char *pass;
} wifi_net_t;

static const wifi_net_t s_all_nets[] = {
    {CONFIG_AIRMON_WIFI_SSID, CONFIG_AIRMON_WIFI_PASSWORD},
    {CONFIG_AIRMON_WIFI_SSID2, CONFIG_AIRMON_WIFI_PASSWORD2},
    {CONFIG_AIRMON_WIFI_SSID3, CONFIG_AIRMON_WIFI_PASSWORD3},
};
#define MAX_NETS (sizeof(s_all_nets) / sizeof(s_all_nets[0]))
#define CONNECT_TRIES   3    // failed connects to one network before scanning again
#define RESCAN_DELAY_US (10LL * 1000000)
#define SCAN_MAX_APS    20

static wifi_net_t s_nets[MAX_NETS]; // configured (non-empty) networks
static int s_net_count;
static int s_cur = -1;      // index into s_nets being used
static int s_fails;         // consecutive failed connects to s_cur
static esp_timer_handle_t s_rescan_timer;

static void wifi_scan(void)
{
    // Blocking scans are not allowed here; SCAN_DONE continues in wifi_event_handler.
    esp_err_t err = esp_wifi_scan_start(NULL, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi scan failed to start: %s", esp_err_to_name(err));
        esp_timer_start_once(s_rescan_timer, RESCAN_DELAY_US);
    }
}

static void rescan_timer_cb(void *arg)
{
    wifi_scan();
}

static void wifi_connect_to(int idx)
{
    const wifi_net_t *net = &s_nets[idx];
    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, net->ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, net->pass, sizeof(cfg.sta.password));
    cfg.sta.threshold.authmode = net->pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    // Several access points with this SSID (mesh): join the strongest
    cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

    if (idx != s_cur) {
        s_fails = 0;
    }
    s_cur = idx;
    esp_wifi_set_config(WIFI_IF_STA, &cfg);
    ESP_LOGI(TAG, "Wi-Fi connecting to '%s'", net->ssid);
    esp_wifi_connect();
}

// Scan finished: join the strongest configured network in range.
static void wifi_scan_done(void)
{
    uint16_t n = SCAN_MAX_APS;
    wifi_ap_record_t *aps = calloc(n, sizeof(*aps));
    if (!aps || esp_wifi_scan_get_ap_records(&n, aps) != ESP_OK) {
        n = 0;
    }
    esp_wifi_clear_ap_list(); // free the driver's list when fewer records were read

    int best = -1, best_rssi = -1000;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < s_net_count; k++) {
            if (strcmp((const char *)aps[i].ssid, s_nets[k].ssid) == 0 && aps[i].rssi > best_rssi) {
                best = k;
                best_rssi = aps[i].rssi;
            }
        }
    }
    free(aps);

    if (best >= 0) {
        ESP_LOGI(TAG, "Wi-Fi scan: '%s' strongest (%d dBm)", s_nets[best].ssid, best_rssi);
        wifi_connect_to(best);
    } else {
        // None visible (or hidden SSIDs): try the next network blindly
        int next = (s_cur + 1) % s_net_count;
        ESP_LOGW(TAG, "Wi-Fi scan: no configured network in range");
        s_fails = CONNECT_TRIES - 1; // one try, then scan again
        s_cur = next;
        wifi_connect_to(next);
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        wifi_scan();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        wifi_scan_done();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        app_state_lock();
        bool was_connected = app_state()->wifi_connected;
        app_state()->wifi_connected = false;
        if (was_connected) {
            app_state()->wifi_reconnects++;
        }
        app_state_unlock();
        if (was_connected) {
            ESP_LOGW(TAG, "Wi-Fi disconnected, reconnecting...");
            s_fails = 0;
            esp_wifi_connect();
        } else if (++s_fails < CONNECT_TRIES) {
            esp_wifi_connect();
        } else {
            // This network is gone: look for the others after a pause
            s_fails = 0;
            esp_timer_start_once(s_rescan_timer, RESCAN_DELAY_US);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = data;
        ESP_LOGI(TAG, "Wi-Fi connected to '%s', IP " IPSTR, s_nets[s_cur].ssid, IP2STR(&ev->ip_info.ip));
        s_fails = 0;
        app_state_lock();
        app_state()->wifi_connected = true;
        snprintf(app_state()->ip, sizeof(app_state()->ip), IPSTR, IP2STR(&ev->ip_info.ip));
        strlcpy(app_state()->ssid, s_nets[s_cur].ssid, sizeof(app_state()->ssid));
        app_state_unlock();
        mqtt_start();
        online_notify_connected();
    }
}

int net_wifi_count(void)
{
    return s_net_count;
}

void net_start(void)
{
    snprintf(s_base, sizeof(s_base), "airmon/%s", CONFIG_AIRMON_DEVICE_ID);
    snprintf(s_topic_state, sizeof(s_topic_state), "%s/state", s_base);
    snprintf(s_topic_avail, sizeof(s_topic_avail), "%s/availability", s_base);
    snprintf(s_topic_weather, sizeof(s_topic_weather), "%s/weather", s_base);
    snprintf(s_topic_forecast, sizeof(s_topic_forecast), "%s/forecast", s_base);
    snprintf(s_topic_settings, sizeof(s_topic_settings), "%s/settings", s_base);
    snprintf(s_topic_diag, sizeof(s_topic_diag), "%s/diag", s_base);
    snprintf(s_topic_cmd_prefix, sizeof(s_topic_cmd_prefix), "%s/cmd/", s_base);
    snprintf(s_topic_cmd_all, sizeof(s_topic_cmd_all), "%s/cmd/#", s_base);

    online_init(); // time zone (configured or remembered) + weather task

    for (size_t i = 0; i < MAX_NETS; i++) {
        if (s_all_nets[i].ssid[0]) {
            s_nets[s_net_count++] = s_all_nets[i];
        }
    }
    if (s_net_count == 0) {
        ESP_LOGW(TAG, "No Wi-Fi SSID configured (idf.py menuconfig -> Air monitor); running offline");
        return;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(sta, CONFIG_AIRMON_HOSTNAME); // DHCP host name

    // mDNS: <hostname>.local (the web page announces its _http service while it is served)
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(CONFIG_AIRMON_HOSTNAME);
        mdns_instance_name_set("Air monitor");
    } else {
        ESP_LOGW(TAG, "mDNS init failed");
    }

    const esp_timer_create_args_t timer_args = {.callback = rescan_timer_cb, .name = "wifi_rescan"};
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_rescan_timer));

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM)); // networks come from menuconfig, not NVS
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);

    // Fallback servers: used when the first does not answer
    esp_sntp_config_t sntp_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        3, ESP_SNTP_SERVER_LIST("pool.ntp.org", "time.google.com", "time.cloudflare.com"));
    esp_netif_sntp_init(&sntp_cfg);

    ESP_LOGI(TAG, "Wi-Fi started, %d network(s) configured", s_net_count);
}
