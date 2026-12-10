#pragma once

#include "app_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start Wi-Fi (STA, best of up to 3 networks), SNTP, the time zone / Open-Meteo weather task (online.h)
 * and the MQTT client (Home Assistant discovery, state, weather, commands) when a broker is configured.
 * Never blocks waiting for the network. Requires NVS and app_state_init() first.
 */
void net_start(void);

/** Publish current measurements + graph scale to <base>/state (no-op when MQTT is not connected). */
void net_publish_state(void);

/** Publish the settings (SCD30 calibration, night mode, screen) to <base>/settings (retained). */
void net_publish_settings(void);

/**
 * Apply a command by name, as received from Home Assistant on <base>/cmd/<name> or from the local
 * web page, e.g. ("night_start", "22"), ("dark", "ON"), ("refresh", "PRESS"). Invalid values are ignored.
 */
void net_command(const char *cmd, const char *arg);

/** Settings as JSON (same as <base>/settings); caller deletes it. */
struct cJSON *net_settings_json(const app_state_t *st);

/**
 * Add read-only diagnostics to a JSON object: uptime, reset reason, memory, error counters, Wi-Fi,
 * location, time zone, weather source, sensor status and firmware (same keys as <base>/diag).
 */
void net_add_diag_info(struct cJSON *obj, const app_state_t *st);

/** Add a number, or null when not valid. */
void net_json_add_num(struct cJSON *obj, const char *key, bool valid, double value);

/** Number of configured Wi-Fi networks. */
int net_wifi_count(void);

/** Host part of the MQTT broker URI, "" when MQTT is not configured. */
const char *net_mqtt_host(void);

/** Reason for the last reset, e.g. "power on", "task watchdog". */
const char *net_reset_reason(void);

/** Publish health diagnostics (uptime, reset reason, heap, I2C errors, ...) to <base>/diag. */
void net_publish_diag(void);

#ifdef __cplusplus
}
#endif
