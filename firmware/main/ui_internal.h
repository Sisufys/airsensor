#pragma once

// Helpers shared by ui.c (dashboard) and ui_screens.c (week, forecast, info screens).

#include <stddef.h>
#include "app_state.h"
#include "fonts.h"
#include "gfx.h"

#define UI_HEADER_LINE_Y 15 // header (date, clock, Wi-Fi) ends with a line at this row
#define ICON_H           15 // height of the 1-bit icons below

extern const char *const ui_icon_drop[]; // humidity drop, 9 x 15

int ui_icon_width(const char *const *icon);
void ui_draw_icon(gfx_canvas_t *c, int x, int y, const char *const *icon, epd_color_t color);

/** 1-bit bitmap, one string per row ('#' = pixel), top-left at (x, y). */
void ui_draw_bitmap(gfx_canvas_t *c, int x, int y, const char *const *rows, int n_rows, epd_color_t color);

/** Small downward-pointing triangle (7 x 4 px) with its tip at (x, tip_y). */
void ui_draw_marker(gfx_canvas_t *c, int x, int tip_y);

/** CO2 graph axis: whole hundreds around [vmin, vmax], at least 200 ppm. */
void ui_co2_axis(int vmin, int vmax, int *lo, int *hi);

/**
 * Weather icon (about 24 x 22 px) centred at (cx, cy) for a Home Assistant condition key
 * ("sunny", "partlycloudy", ...). Returns false, drawing nothing, for an unknown key.
 */
bool ui_draw_weather_icon(gfx_canvas_t *c, int cx, int cy, const char *cond_key);

/** Copy str into buf, shortening it until it fits max_w pixels. */
const char *ui_fit_text(char *buf, size_t buf_len, const char *str, const gfx_font_t *font, int max_w);

/** Date, clock, night-mode moon, Wi-Fi status and the header line. */
void ui_draw_header(gfx_canvas_t *c, const app_state_t *st);
