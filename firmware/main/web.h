#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Local web page (graphs, controls, password-protected /config page).
 * Served only while Wi-Fi is up and Home Assistant is not reachable (no MQTT broker configured,
 * or no broker acknowledgement for a minute); stopped again when Home Assistant comes back.
 * Starts a small supervisor task; call once after net_start().
 */
void web_start(void);

#ifdef __cplusplus
}
#endif
