#pragma once

#include "app_state.h"
#include "gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Draw the full dashboard (header, CO2, climate/PM cells, outdoor weather, CO2 + temperature graph).
 * full_refresh: the frame is for a full refresh. The graph (with its red temperature line) is
 * only recomputed then; partial frames repeat it unchanged, except after a graph scale change,
 * which draws new data with a black line until the next full refresh.
 */
void ui_render_dashboard(gfx_canvas_t *canvas, const app_state_t *st, bool full_refresh);

/**
 * Overview screen (first screen): CO2, indoor temperature, humidity, PM2.5 and outdoor
 * temperature in large digits, no graph. Red only for the CO2 HIGH badge.
 */
void ui_render_overview(gfx_canvas_t *canvas, const app_state_t *st);

/**
 * Climate screen: indoor vs outdoor temperature and relative humidity for the last 24 h, with
 * current values, indoor dew point and absolute humidity. Black only.
 */
void ui_render_climate(gfx_canvas_t *canvas, const app_state_t *st);
/** Week screen: CO2 for the last 7 calendar days (hourly history). Black only. */
void ui_render_week(gfx_canvas_t *canvas, const app_state_t *st);

/** Forecast screen: up to 5 days pushed by Home Assistant. Black only. */
void ui_render_forecast(gfx_canvas_t *canvas, const app_state_t *st);

/** Device / health information screen. Black only. */
void ui_render_info(gfx_canvas_t *canvas, const app_state_t *st);
/** Settings / configuration screen (night, dark mode, weather, time zone, location, network). Black only. */
void ui_render_settings(gfx_canvas_t *canvas, const app_state_t *st);

/** True when the graph was redrawn on a partial refresh and needs a full refresh to show red. */
bool ui_graph_needs_full_refresh(void);

#define UI_LINK_WIFI (1 << 0) // Wi-Fi connected
#define UI_LINK_HA   (1 << 1) // Home Assistant reachable (MQTT up, broker ACK recent)

/** Header connection icons state: UI_LINK_* bits (a set bit = icon shown without the red X). */
int ui_link_state(const app_state_t *st);

/** Draw a simple error screen. */
void ui_render_error(gfx_canvas_t *canvas, const char *title, const char *detail);

#ifdef __cplusplus
}
#endif
