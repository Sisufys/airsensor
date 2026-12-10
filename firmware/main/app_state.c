#include "app_state.h"

#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define WEATHER_MAX_AGE_US (3LL * 3600 * 1000000)
#define HA_ACK_MAX_AGE_US  (120LL * 1000000)

static app_state_t s_state;
static SemaphoreHandle_t s_mutex;

static const char *const s_scale_names[GRAPH_SCALE_COUNT] = {"24h", "12h", "6h", "3h", "1h"};
static const char *const s_screen_names[SCREEN_COUNT] = {"overview", "dashboard", "climate", "week", "forecast", "info", "settings"};

void app_state_init(void)
{
    memset(&s_state, 0, sizeof(s_state));
    s_state.graph_scale = GRAPH_SCALE_12H;
    s_state.sps30_enabled = true;
    s_mutex = xSemaphoreCreateMutex();
    configASSERT(s_mutex);
}

void app_state_lock(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
}

void app_state_unlock(void)
{
    xSemaphoreGive(s_mutex);
}

app_state_t *app_state(void)
{
    return &s_state;
}

void app_state_snapshot(app_state_t *out)
{
    app_state_lock();
    *out = s_state;
    app_state_unlock();
}

const char *graph_scale_name(graph_scale_t scale)
{
    return (scale < GRAPH_SCALE_COUNT) ? s_scale_names[scale] : "?";
}

bool graph_scale_from_name(const char *name, graph_scale_t *out)
{
    for (int i = 0; i < GRAPH_SCALE_COUNT; i++) {
        if (strcmp(name, s_scale_names[i]) == 0) {
            *out = (graph_scale_t)i;
            return true;
        }
    }
    return false;
}

const char *sps30_status_name(sps30_status_t status)
{
    static const char *const names[SPS30_STATUS_COUNT] = {"absent", "starting", "ok", "off"};
    return (status < SPS30_STATUS_COUNT) ? names[status] : "?";
}

const char *dark_mode_name(uint8_t mode)
{
    static const char *const names[] = {"off", "on", "auto"};
    return names[mode <= DARK_MODE_AUTO ? mode : DARK_MODE_OFF];
}

bool app_weather_valid(const app_state_t *st)
{
    return st->weather_valid && esp_timer_get_time() - st->weather_rx_us < WEATHER_MAX_AGE_US;
}

bool app_ha_reachable(const app_state_t *st)
{
    return APP_MQTT_ENABLED && st->wifi_connected && st->mqtt_connected && st->mqtt_last_ack_us > 0 &&
           esp_timer_get_time() - st->mqtt_last_ack_us < HA_ACK_MAX_AGE_US;
}

const char *screen_name(screen_t screen)
{
    return (screen < SCREEN_COUNT) ? s_screen_names[screen] : "?";
}

bool screen_from_name(const char *name, screen_t *out)
{
    for (int i = 0; i < SCREEN_COUNT; i++) {
        if (strcmp(name, s_screen_names[i]) == 0) {
            *out = (screen_t)i;
            return true;
        }
    }
    return false;
}
