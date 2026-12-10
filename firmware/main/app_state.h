#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GRAPH_SCALE_24H = 0,
    GRAPH_SCALE_12H,
    GRAPH_SCALE_6H,
    GRAPH_SCALE_3H,
    GRAPH_SCALE_1H,
    GRAPH_SCALE_COUNT,
} graph_scale_t;

typedef enum {
    SENSOR_STATUS_STARTING = 0,
    SENSOR_STATUS_ERROR,
    SENSOR_STATUS_OK,
} sensor_status_t;

typedef enum {
    SPS30_STATUS_ABSENT = 0, // not detected (probed every 30 s)
    SPS30_STATUS_STARTING,   // first measurement running, no reading yet
    SPS30_STATUS_OK,         // readings valid (fan off between measurements)
    SPS30_STATUS_OFF,        // stopped by the user (sps30_enabled false)
    SPS30_STATUS_COUNT,
} sps30_status_t;

typedef enum {
    SCREEN_OVERVIEW = 0, // large current values, no graph
    SCREEN_DASHBOARD,    // all values + CO2/temperature graph
    SCREEN_CLIMATE,
    SCREEN_WEEK,
    SCREEN_FORECAST,
    SCREEN_INFO,
    SCREEN_SETTINGS,
    SCREEN_COUNT,
} screen_t;

#define APP_TIME_VALID_EPOCH 1735689600 // 2025-01-01: an earlier clock has not been set by SNTP yet
#define APP_CO2_HIGH_PPM     1000       // red "HIGH" badge, graph threshold line, CO2 status LED
#define APP_MQTT_ENABLED     (CONFIG_AIRMON_MQTT_URI[0] != '\0')

#define FORECAST_DAYS 5
#define OUT_HIST_HOURS 26 // hourly outdoor history: last 24 h plus the hours around them

typedef struct {
    char day[4];   // "Mon"
    char cond[16]; // Home Assistant condition key, e.g. "partlycloudy"
    float hi;
    float lo;
    bool has_lo;
    int pop;       // precipitation probability %, -1 = unknown
} forecast_day_t;

// User settings, saved in NVS by settings.c
typedef struct {
    bool night_enabled;
    uint8_t night_start;          // local hour, night mode from night_start:00 ...
    uint8_t night_end;            // ... to night_end:00 (may cross midnight)
    uint16_t night_wake_rise_ppm; // CO2 rise within 15 min that ends night mode for the night
    uint16_t frc_ref_ppm;         // reference for "Calibrate CO2 now"
    uint8_t dark_mode;            // DARK_MODE_*: e-paper inverted (white on black) and dark web page
} settings_t;

#define DARK_MODE_OFF  0
#define DARK_MODE_ON   1
#define DARK_MODE_AUTO 2 // dark from sunset to sunrise (needs the location and the clock)

typedef struct {
    // SCD30
    sensor_status_t scd30_status;
    bool co2_valid;
    float co2_ppm;
    float temperature_c;
    float humidity_rh;

    // SCD30 settings (read back from the sensor)
    bool scd30_info_valid;
    uint8_t scd30_fw_major, scd30_fw_minor;
    float temp_offset_c;
    bool asc_enabled;
    uint16_t altitude_m;

    // SPS30 (10 s average, taken every 5 min; the fan is off in between)
    bool sps30_enabled; // false = fan stopped by the user (saved in NVS by settings.c)
    sps30_status_t sps30_status;
    bool sps30_measuring; // fan running, measurement in progress
    char sps30_serial[33];
    uint8_t sps30_fw_major, sps30_fw_minor;
    bool pm_valid;
    float pm1_0;
    float pm2_5;
    float pm4_0;
    float pm10;

    // Outdoor weather (Open-Meteo or pushed by Home Assistant)
    bool weather_valid;
    float out_temp_c;
    bool out_has_low_high;
    float out_low_c;
    float out_high_c;
    char out_cond[32];     // text, e.g. "Partly cloudy"
    char out_cond_key[16]; // Home Assistant condition key for the icon, e.g. "partlycloudy"
    char out_loc[24];
    bool out_has_rh;
    float out_rh;
    int64_t weather_rx_us;

    // Hourly outdoor history (Open-Meteo): entry i is at out_hist_start + i * 3600 s
    int64_t out_hist_start; // unix time, 0 = none
    int out_hist_n;
    int16_t out_hist_temp[OUT_HIST_HOURS]; // 0.1 C, INT16_MIN = no data
    uint8_t out_hist_rh[OUT_HIST_HOURS];   // %, 0xFF = no data

    // Weather forecast (Open-Meteo or pushed by Home Assistant)
    int forecast_days; // 0 = none received
    forecast_day_t forecast[FORECAST_DAYS];
    char forecast_loc[24];
    int64_t forecast_rx_us;
    int64_t forecast_rx_time; // wall clock (s) of reception, 0 = unknown

    // Display
    graph_scale_t graph_scale;
    screen_t screen;
    bool night_active; // set by the display task
    bool dark_active;  // dark mode in effect now (set by the display task)
    bool epd_error;    // the last e-paper update failed

    // Settings (see settings.h)
    settings_t settings;

    // Health
    uint32_t i2c_errors;
    uint32_t wifi_reconnects;
    char ip[16];
    char ssid[33]; // Wi-Fi network in use
    bool web_active; // local web page served (Home Assistant not reachable)

    // Connectivity
    bool wifi_connected;
    bool mqtt_connected;
    int64_t mqtt_last_ack_us; // last broker PUBACK (esp_timer time), 0 = never
} app_state_t;

void app_state_init(void);
void app_state_lock(void);
void app_state_unlock(void);
/** Direct access; hold app_state_lock() while reading/writing. */
app_state_t *app_state(void);
/** Copy of the whole state taken under the lock. */
void app_state_snapshot(app_state_t *out);

const char *graph_scale_name(graph_scale_t scale);
/** Returns true and sets *out if name matches one of "24h","12h","6h","3h","1h". */
bool graph_scale_from_name(const char *name, graph_scale_t *out);

/** "absent", "starting", "ok" or "off". */
const char *sps30_status_name(sps30_status_t status);

/** "off", "on" or "auto". */
const char *dark_mode_name(uint8_t mode);

const char *screen_name(screen_t screen);
/** Returns true and sets *out if name is one of "overview","dashboard","climate","week","forecast","info","settings". */
bool screen_from_name(const char *name, screen_t *out);

/** True once the wall clock has been set (SNTP). */
static inline bool app_clock_valid(time_t t)
{
    return t >= APP_TIME_VALID_EPOCH;
}

/** Outdoor weather received and not older than 3 h. */
bool app_weather_valid(const app_state_t *st);

/** Home Assistant reachable: Wi-Fi and MQTT up, and the broker acknowledged a publish recently. */
bool app_ha_reachable(const app_state_t *st);

// Display task notification bits (implemented in main.c)
#define APP_DISP_BIT_BUTTON  (1U << 0)
#define APP_DISP_BIT_REFRESH (1U << 1) // redraw now (partial refresh)
#define APP_DISP_BIT_FULL    (1U << 2) // redraw now with a full refresh
#define APP_DISP_BIT_DATA    (1U << 3) // new sensor data: redraw if values changed notably
void app_notify_display(uint32_t bits);

#ifdef __cplusplus
}
#endif
