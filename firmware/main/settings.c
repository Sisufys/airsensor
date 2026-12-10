#include "settings.h"

#include <string.h>
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "settings";

#define SETTINGS_NAMESPACE "airmon"
#define SETTINGS_KEY       "settings"
#define SETTINGS_VERSION   2
#define SCREEN_KEY         "screen" // u16: screen | home << 8
#define SPS30_ON_KEY       "sps_on" // u8: 0 = particle sensor fan stopped by the user

typedef struct {
    uint32_t version;
    settings_t s;
} settings_blob_t;

// Version 1 (before dark mode), migrated on load
typedef struct {
    bool night_enabled;
    uint8_t night_start;
    uint8_t night_end;
    uint16_t night_wake_rise_ppm;
    uint16_t frc_ref_ppm;
} settings_v1_t;

typedef struct {
    uint32_t version;
    settings_v1_t s;
} settings_blob_v1_t;

static const settings_t s_defaults = {
    .night_enabled = true,
    .night_start = 1,
    .night_end = 9,
    .night_wake_rise_ppm = 150,
    .frc_ref_ppm = 420,
};

static bool valid(const settings_t *s)
{
    return s->night_start < 24 && s->night_end < 24 &&
           s->night_wake_rise_ppm >= 50 && s->night_wake_rise_ppm <= 500 &&
           s->frc_ref_ppm >= 400 && s->frc_ref_ppm <= 2000 && s->dark_mode <= DARK_MODE_AUTO;
}

void settings_init(void)
{
    settings_t loaded = s_defaults;
    bool sps30_enabled = true;
    nvs_handle_t nvs;
    if (nvs_open(SETTINGS_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
        settings_blob_t blob;
        size_t len = sizeof(blob);
        esp_err_t err = nvs_get_blob(nvs, SETTINGS_KEY, &blob, &len);
        if (err == ESP_OK && len == sizeof(blob) && blob.version == SETTINGS_VERSION && valid(&blob.s)) {
            loaded = blob.s;
        } else if (err == ESP_OK && len == sizeof(settings_blob_v1_t)) {
            settings_blob_v1_t v1;
            memcpy(&v1, &blob, sizeof(v1));
            settings_t s = {
                .night_enabled = v1.s.night_enabled,
                .night_start = v1.s.night_start,
                .night_end = v1.s.night_end,
                .night_wake_rise_ppm = v1.s.night_wake_rise_ppm,
                .frc_ref_ppm = v1.s.frc_ref_ppm,
            };
            if (v1.version == 1 && valid(&s)) {
                loaded = s;
                ESP_LOGI(TAG, "settings migrated from version 1");
            }
        }
        uint8_t on;
        if (nvs_get_u8(nvs, SPS30_ON_KEY, &on) == ESP_OK) {
            sps30_enabled = on != 0;
        }
        nvs_close(nvs);
    }
    screen_t screen, home;
    settings_load_screen(&screen, &home);
    app_state_lock();
    app_state()->settings = loaded;
    app_state()->screen = screen; // the screen shown before the last power off
    app_state()->sps30_enabled = sps30_enabled;
    app_state_unlock();
    if (!sps30_enabled) {
        ESP_LOGI(TAG, "particle sensor fan is switched off");
    }
    ESP_LOGI(TAG, "night mode %s %02u-%02u, wake rise %u ppm, FRC reference %u ppm, dark mode %s",
             loaded.night_enabled ? "on" : "off", loaded.night_start, loaded.night_end,
             loaded.night_wake_rise_ppm, loaded.frc_ref_ppm, loaded.dark_mode == DARK_MODE_AUTO ? "auto (sun)" : loaded.dark_mode ? "on" : "off");
}

void settings_save(void)
{
    settings_blob_t blob = {.version = SETTINGS_VERSION};
    app_state_lock();
    blob.s = app_state()->settings;
    app_state_unlock();

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_blob(nvs, SETTINGS_KEY, &blob, sizeof(blob));
        if (err == ESP_OK) {
            err = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "saving settings failed: %s", esp_err_to_name(err));
    }
}

void settings_load_screen(screen_t *screen, screen_t *home)
{
    *screen = SCREEN_OVERVIEW;
    *home = SCREEN_OVERVIEW;
    nvs_handle_t nvs;
    if (nvs_open(SETTINGS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    uint16_t v;
    if (nvs_get_u16(nvs, SCREEN_KEY, &v) == ESP_OK) {
        screen_t s = (screen_t)(v & 0xFF), h = (screen_t)(v >> 8);
        if (s < SCREEN_COUNT) {
            *screen = s;
        }
        if (h == SCREEN_OVERVIEW || h == SCREEN_DASHBOARD) {
            *home = h;
        }
    }
    nvs_close(nvs);
}

void settings_save_screen(screen_t screen, screen_t home)
{
    uint16_t v = (uint16_t)((unsigned)screen | ((unsigned)home << 8));
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        uint16_t old;
        if (nvs_get_u16(nvs, SCREEN_KEY, &old) != ESP_OK || old != v) { // spare the flash
            err = nvs_set_u16(nvs, SCREEN_KEY, v);
            if (err == ESP_OK) {
                err = nvs_commit(nvs);
            }
        }
        nvs_close(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "saving screen failed: %s", esp_err_to_name(err));
    }
}

void settings_save_sps30_enabled(void)
{
    app_state_lock();
    uint8_t on = app_state()->sps30_enabled ? 1 : 0;
    app_state_unlock();

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_u8(nvs, SPS30_ON_KEY, on);
        if (err == ESP_OK) {
            err = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "saving particle sensor fan setting failed: %s", esp_err_to_name(err));
    }
}
