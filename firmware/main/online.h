#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Internet services that do not need Home Assistant:
 *  - location + time zone from the public IP address (ip-api.com), when not set in menuconfig
 *  - outdoor weather and 5-day forecast from Open-Meteo (CONFIG_AIRMON_WEATHER_OPENMETEO)
 *
 * online_init() applies the time zone (configured, or the one remembered in NVS) and starts the
 * worker task. Call it once from net_start() before Wi-Fi starts. Requires NVS and app_state.
 */
void online_init(void);

/**
 * Location for sun-based features: the menuconfig coordinates, or the one found from the IP address
 * (remembered across reboots). Returns false when unknown.
 */
bool online_location(float *lat, float *lon);

typedef struct {
    char name[24];      // location name shown on the display ("" = unknown)
    float lat, lon;
    bool have_coords;
    bool coords_manual; // from menuconfig (else from the IP address)
    bool tz_auto;       // time zone from the IP address (else from menuconfig)
} online_info_t;

/** Location and time zone details for diagnostics. */
void online_get_info(online_info_t *out);

/** "Open-Meteo" or "Home Assistant". */
const char *online_weather_source(void);

/** Wi-Fi got an IP address: refresh location/weather now. Safe to call from the event loop. */
void online_notify_connected(void);

#ifdef __cplusplus
}
#endif
