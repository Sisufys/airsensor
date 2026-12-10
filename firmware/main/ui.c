#include "ui.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "history.h"

// ---------------------------------------------------------------------------
// Layout (logical landscape 296 x 128)
// ---------------------------------------------------------------------------
#define MID_TOP         16
#define ROW_DIV_Y       43
#define GRAPH_LINE_Y    71

#define X_CO2_DIV       101 // | CO2 cell | temp/PM2.5 | hum/PM10 | outdoor |
#define X_COL2_DIV      166
#define X_OUT_DIV       231

#define CO2_CX          50
#define COL1_CX         134
#define COL2_CX         199
#define OUT_CX          264
#define CELL_W          62
#define OUT_W           62

#define GAUGE_X         5
#define GAUGE_W         91
#define GAUGE_Y         63
#define GAUGE_H         6
#define GAUGE_MIN       400
#define GAUGE_MAX       2000

#define GRAPH_X         34 // first bar x (temperature scale on the right)
#define GRAPH_BAR_PITCH 4
#define GRAPH_BAR_W     3
#define GRAPH_TOP       85
#define GRAPH_BASE      117 // axis line row; bars end at GRAPH_BASE-1
#define GRAPH_H         (GRAPH_BASE - GRAPH_TOP)
#define GRAPH_W         (HISTORY_BARS * GRAPH_BAR_PITCH)


static const char *const s_axis_labels[GRAPH_SCALE_COUNT][2] = {
    {"-24h", "-12h"},
    {"-12h", "-6h"},
    {"-6h", "-3h"},
    {"-3h", "-90m"},
    {"-60m", "-30m"},
};

// 1-bit icons ('#' = black), 15 px tall to match the cell_20 digits
static const char *const s_icon_thermo[] = {
    ".......",
    "..###..",
    ".#...#.",
    ".#...#.",
    ".#.#.#.",
    ".#.#.#.",
    ".#.#.#.",
    ".#.#.#.",
    ".#.#.#.",
    "#.###.#",
    "#.###.#",
    "#.###.#",
    "#.###.#",
    ".#...#.",
    "..###..",
};

const char *const ui_icon_drop[] = {
    "....#....",
    "....#....",
    "...###...",
    "...###...",
    "..#####..",
    "..#####..",
    ".#######.",
    ".#######.",
    "##.######",
    "#.#######",
    "#.#######",
    "#..######",
    "##..#####",
    ".#######.",
    "..#####..",
};

// Hand-drawn characters missing from the font, sized for g_font_xs_10 (cap 7, x-height 5)
static const char *const s_glyph_micro[] = { // µ: x-height rows + 2-row descender
    "#...#",
    "#...#",
    "#...#",
    "#...#",
    "#..##",
    "###.#",
    "#....",
    "#....",
};
static const char *const s_glyph_sup3[] = { // superscript 3
    "###",
    "..#",
    ".##",
    "..#",
    "###",
};


int ui_icon_width(const char *const *icon)
{
    return (int)strlen(icon[0]);
}

void ui_draw_bitmap(gfx_canvas_t *c, int x, int y, const char *const *rows, int n_rows, epd_color_t color)
{
    for (int r = 0; r < n_rows; r++) {
        for (const char *p = rows[r]; *p; p++) {
            if (*p == '#') {
                gfx_draw_pixel(c, x + (int)(p - rows[r]), y + r, color);
            }
        }
    }
}

void ui_draw_icon(gfx_canvas_t *c, int x, int y, const char *const *icon, epd_color_t color)
{
    ui_draw_bitmap(c, x, y, icon, ICON_H, color);
}

void ui_draw_marker(gfx_canvas_t *c, int x, int tip_y)
{
    for (int row = 0; row < 4; row++) {
        int half = 3 - row;
        gfx_draw_hline(c, x - half, tip_y - 3 + row, 2 * half + 1, EPD_COLOR_BLACK);
    }
}

void ui_co2_axis(int vmin, int vmax, int *lo, int *hi)
{
    *lo = (vmin / 100) * 100;
    *hi = ((vmax + 99) / 100) * 100;
    if (*hi - *lo < 200) {
        *hi = *lo + 200;
    }
}

// Copy str into buf, shortening it until it fits max_w pixels.
const char *ui_fit_text(char *buf, size_t buf_len, const char *str, const gfx_font_t *font, int max_w)
{
    snprintf(buf, buf_len, "%s", str);
    size_t len = strlen(buf);
    while (len > 0 && gfx_measure_text_width(buf, font) > max_w) {
        buf[--len] = '\0';
    }
    return buf;
}

int ui_link_state(const app_state_t *st)
{
    return (st->wifi_connected ? UI_LINK_WIFI : 0) | (app_ha_reachable(st) ? UI_LINK_HA : 0);
}

// Thick red X over a header icon, half_w px either side of cx
static void draw_red_x(gfx_canvas_t *c, int cx, int base_y, int half_w)
{
    for (int t = -1; t <= 1; t++) {
        gfx_draw_line(c, cx - half_w + t, base_y - 12, cx + half_w + t, base_y + 1, EPD_COLOR_RED);
        gfx_draw_line(c, cx + half_w + t, base_y - 12, cx - half_w + t, base_y + 1, EPD_COLOR_RED);
    }
}

static void draw_wifi_icon(gfx_canvas_t *c, int cx, int base_y, bool ok)
{
    static const int radii[] = {9, 8, 6, 5};
    for (size_t i = 0; i < sizeof(radii) / sizeof(radii[0]); i++) {
        int r = radii[i];
        for (int dx = -r; dx <= r; dx++) {
            int dy = (int)lroundf(sqrtf((float)(r * r - dx * dx)));
            if (abs(dx) <= dy) {
                gfx_draw_pixel(c, cx + dx, base_y - dy, EPD_COLOR_BLACK);
            }
        }
    }
    gfx_fill_rect(c, cx - 1, base_y - 2, 3, 3, EPD_COLOR_BLACK);
    if (!ok) {
        draw_red_x(c, cx, base_y, 8);
    }
}

// Home Assistant: house outline about 15 x 13 px, bottom at base_y; red X when unreachable
static void draw_ha_icon(gfx_canvas_t *c, int cx, int base_y, bool ok)
{
    const int top = base_y - 12, eave = base_y - 6;
    gfx_draw_line(c, cx - 7, eave, cx, top, EPD_COLOR_BLACK); // roof
    gfx_draw_line(c, cx, top, cx + 7, eave, EPD_COLOR_BLACK);
    gfx_draw_vline(c, cx - 5, eave - 1, base_y - eave + 2, EPD_COLOR_BLACK); // walls
    gfx_draw_vline(c, cx + 5, eave - 1, base_y - eave + 2, EPD_COLOR_BLACK);
    gfx_draw_hline(c, cx - 5, base_y, 11, EPD_COLOR_BLACK);                  // floor
    gfx_fill_rect(c, cx - 1, base_y - 4, 3, 4, EPD_COLOR_BLACK);             // door
    if (!ok) {
        draw_red_x(c, cx, base_y, 7);
    }
}

// Filled crescent moon (night mode), about 11 x 11 px, top-left at (x, y)
static void draw_moon(gfx_canvas_t *c, int x, int y)
{
    const int cx = x + 5, cy = y + 5;
    for (int py = y; py <= y + 10; py++) {
        for (int px = x; px <= x + 10; px++) {
            int dx = px - cx, dy = py - cy;
            int ex = px - (cx + 4), ey = py - (cy - 3); // the "shadow" disc
            if (dx * dx + dy * dy <= 30 && ex * ex + ey * ey > 22) {
                gfx_draw_pixel(c, px, py, EPD_COLOR_BLACK);
            }
        }
    }
}

// "HH:MM" centred at cx in the value font, with 1 px extra space around the colon.
// y = -1 puts the 14 px digits in rows 0..13, just above the header line.
static void draw_clock(gfx_canvas_t *c, int cx, const char *hh, const char *mm)
{
    const gfx_font_t *f = &g_font_cell_20;
    const int gap = 1;
    int wh = gfx_measure_text_width(hh, f);
    int wc = gfx_measure_text_width(":", f);
    int x = cx - (wh + gap + wc + gap + gfx_measure_text_width(mm, f)) / 2;
    gfx_draw_text(c, x, -1, hh, f, EPD_COLOR_BLACK);
    gfx_draw_text(c, x + wh + gap, -1, ":", f, EPD_COLOR_BLACK);
    gfx_draw_text(c, x + wh + gap + wc + gap, -1, mm, f, EPD_COLOR_BLACK);
}

void ui_draw_header(gfx_canvas_t *c, const app_state_t *st)
{
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    bool time_valid = app_clock_valid(now);

    char buf[32];
    if (time_valid) {
        strftime(buf, sizeof(buf), "%a %d.%m.%Y", &tm_now);
        gfx_draw_text(c, 3, 3, buf, &g_font_sm_12, EPD_COLOR_BLACK);
        char hh[4], mm[4];
        snprintf(hh, sizeof(hh), "%02d", tm_now.tm_hour);
        snprintf(mm, sizeof(mm), "%02d", tm_now.tm_min);
        draw_clock(c, GFX_WIDTH / 2, hh, mm);
    } else {
        gfx_draw_text(c, 3, 3, "--.--.----", &g_font_sm_12, EPD_COLOR_BLACK);
        draw_clock(c, GFX_WIDTH / 2, "--", "--");
    }

    if (st->night_active) {
        draw_moon(c, GFX_WIDTH / 2 - 44, 2); // night mode: the clock may be up to 15 min old
    }

    int link = ui_link_state(st);
    draw_wifi_icon(c, GFX_WIDTH - 12, 13, link & UI_LINK_WIFI);
    if (APP_MQTT_ENABLED) {
        draw_ha_icon(c, GFX_WIDTH - 33, 13, link & UI_LINK_HA);
    }

    gfx_draw_hline(c, 0, UI_HEADER_LINE_Y, GFX_WIDTH, EPD_COLOR_BLACK);
}

static void draw_co2_cell(gfx_canvas_t *c, const app_state_t *st)
{
    gfx_draw_text(c, 3, 17, "CO2", &g_font_xs_10, EPD_COLOR_BLACK);
    gfx_draw_text_right(c, X_CO2_DIV - 3, 17, "ppm", &g_font_xs_10, EPD_COLOR_BLACK);

    // Red is only used for content that rarely changes (badge, gauge zone): a fast partial
    // refresh cannot remove red, so changing values are always drawn in black.
    if (st->co2_valid && st->co2_ppm >= APP_CO2_HIGH_PPM) {
        const int bw = gfx_measure_text_width("HIGH", &g_font_xs_10) + 8;
        gfx_fill_rect(c, CO2_CX - bw / 2, 16, bw, 11, EPD_COLOR_RED);
        gfx_draw_text_centered(c, CO2_CX, 17, "HIGH", &g_font_xs_10, EPD_COLOR_WHITE);
    }

    char buf[16];
    if (st->co2_valid) {
        snprintf(buf, sizeof(buf), "%d", (int)lroundf(st->co2_ppm));
    } else {
        snprintf(buf, sizeof(buf), "----");
    }
    gfx_draw_text_centered(c, CO2_CX, 28, buf, &g_font_co2_38, EPD_COLOR_BLACK);

    // Gauge: white 400-800, dithered 800-1200, red 1200-2000
    const int x800 = GAUGE_X + (800 - GAUGE_MIN) * GAUGE_W / (GAUGE_MAX - GAUGE_MIN);
    const int x1200 = GAUGE_X + (1200 - GAUGE_MIN) * GAUGE_W / (GAUGE_MAX - GAUGE_MIN);
    for (int y = GAUGE_Y; y < GAUGE_Y + GAUGE_H; y++) {
        for (int x = x800; x < x1200; x++) {
            if (((x + y) & 1) == 0) {
                gfx_draw_pixel(c, x, y, EPD_COLOR_BLACK);
            }
        }
    }
    gfx_fill_rect(c, x1200, GAUGE_Y, GAUGE_X + GAUGE_W - x1200, GAUGE_H, EPD_COLOR_RED);
    gfx_draw_rect(c, GAUGE_X, GAUGE_Y, GAUGE_W, GAUGE_H, EPD_COLOR_BLACK);

    if (st->co2_valid) {
        int v = (int)st->co2_ppm;
        if (v < GAUGE_MIN) {
            v = GAUGE_MIN;
        }
        if (v > GAUGE_MAX) {
            v = GAUGE_MAX;
        }
        ui_draw_marker(c, GAUGE_X + (v - GAUGE_MIN) * (GAUGE_W - 1) / (GAUGE_MAX - GAUGE_MIN), GAUGE_Y - 2);
    }
}

typedef enum {
    UNIT_NONE,
    UNIT_PERCENT, // "%"
    UNIT_UGM3,    // "µg/m³"
} value_unit_t;

#define VALUE_BASELINE 15 // g_font_cell_20: text y -> baseline (top 1 + cap 14)
#define UNIT_BASELINE  8  // g_font_xs_10: text y -> baseline (top 0 + cap 8)

// Draw (c != NULL) or just measure the small unit text. y = g_font_xs_10 text y. Returns width.
static int draw_unit(gfx_canvas_t *c, int x, int y, value_unit_t unit)
{
    switch (unit) {
    case UNIT_PERCENT:
        if (c) {
            gfx_draw_text(c, x, y, "%", &g_font_xs_10, EPD_COLOR_BLACK);
        }
        return gfx_measure_text_width("%", &g_font_xs_10);
    case UNIT_UGM3: {
        int w = 0;
        if (c) {
            ui_draw_bitmap(c, x, y + 2, s_glyph_micro, 8, EPD_COLOR_BLACK); // x-height starts 2 rows below text y
        }
        w += 6;
        if (c) {
            gfx_draw_text(c, x + w, y, "g/m", &g_font_xs_10, EPD_COLOR_BLACK);
        }
        w += gfx_measure_text_width("g/m", &g_font_xs_10) + 1;
        if (c) {
            ui_draw_bitmap(c, x + w, y, s_glyph_sup3, 5, EPD_COLOR_BLACK); // top aligned with the caps
        }
        return w + 3;
    }
    default:
        return 0;
    }
}

/*
 * [icon] value [unit], centered as a group. The unit is drawn in the small font on the same
 * baseline as the digits. Falls back to value_short, then drops the unit, if it does not fit.
 */
static void draw_value_group(gfx_canvas_t *c, int cx, int y, const char *const *icon,
                             const char *value, const char *value_short, value_unit_t unit)
{
    const int icon_gap = 3;
    const int unit_gap = 1;
    int iw = icon ? ui_icon_width(icon) + icon_gap : 0;
    int uw = unit != UNIT_NONE ? draw_unit(NULL, 0, 0, unit) + unit_gap : 0;
    const char *v = value;
    int tw = gfx_measure_text_width(v, &g_font_cell_20);
    if (value_short && iw + tw + uw > CELL_W) {
        v = value_short;
        tw = gfx_measure_text_width(v, &g_font_cell_20);
    }
    if (iw + tw + uw > CELL_W) {
        uw = 0;
        unit = UNIT_NONE;
    }
    int x = cx - (iw + tw + uw) / 2;
    if (icon) {
        ui_draw_icon(c, x, y + 1, icon, EPD_COLOR_BLACK);
    }
    gfx_draw_text(c, x + iw, y, v, &g_font_cell_20, EPD_COLOR_BLACK);
    if (unit != UNIT_NONE) {
        draw_unit(c, x + iw + tw + unit_gap, y + VALUE_BASELINE - UNIT_BASELINE, unit);
    }
}

/*
 * PM value (ug/m3): one decimal below 10, whole numbers above. 9.95 and up already rounds to
 * "10.0", so it is shown as "10".
 */
static void format_pm(char *buf, size_t size, const char *prefix, float v)
{
    snprintf(buf, size, v < 9.95f ? "%s%.1f" : "%s%.0f", prefix, v);
}

static void draw_climate_cells(gfx_canvas_t *c, const app_state_t *st)
{
    char v[16];
    char vs[16];

    if (st->co2_valid) {
        snprintf(v, sizeof(v), "%.1f°", st->temperature_c);
        snprintf(vs, sizeof(vs), "%.0f°", st->temperature_c);
    } else {
        snprintf(v, sizeof(v), "--");
        snprintf(vs, sizeof(vs), "--");
    }
    draw_value_group(c, COL1_CX, 21, s_icon_thermo, v, vs, UNIT_NONE);

    if (st->co2_valid) {
        snprintf(v, sizeof(v), "%.1f", st->humidity_rh);
        snprintf(vs, sizeof(vs), "%.0f", st->humidity_rh);
    } else {
        snprintf(v, sizeof(v), "--");
        snprintf(vs, sizeof(vs), "--");
    }
    draw_value_group(c, COL2_CX, 21, ui_icon_drop, v, vs, UNIT_PERCENT);

    if (st->pm_valid) {
        format_pm(v, sizeof(v), "", st->pm2_5);
    } else {
        snprintf(v, sizeof(v), "--");
    }
    gfx_draw_text_centered(c, COL1_CX, 45, "PM2.5", &g_font_xs_10, EPD_COLOR_BLACK);
    draw_value_group(c, COL1_CX, 53, NULL, v, NULL, UNIT_UGM3);

    if (st->pm_valid) {
        format_pm(v, sizeof(v), "", st->pm10);
    } else {
        snprintf(v, sizeof(v), "--");
    }
    gfx_draw_text_centered(c, COL2_CX, 45, "PM10", &g_font_xs_10, EPD_COLOR_BLACK);
    draw_value_group(c, COL2_CX, 53, NULL, v, NULL, UNIT_UGM3);
}

static void draw_outdoor(gfx_canvas_t *c, const app_state_t *st)
{
    char buf[40];
    bool valid = app_weather_valid(st);

    // Weather symbol on top; the condition text only if there is no symbol for it
    if (!valid) {
        gfx_draw_text_centered(c, OUT_CX, 17, "Outdoor", &g_font_xs_10, EPD_COLOR_BLACK);
        gfx_draw_text_centered(c, OUT_CX, 40, "--", &g_font_cell_20, EPD_COLOR_BLACK);
        return;
    }
    if (!ui_draw_weather_icon(c, OUT_CX, 29, st->out_cond_key)) {
        const char *cond = st->out_cond[0] ? st->out_cond : "Outdoor";
        gfx_draw_text_centered(c, OUT_CX, 23, ui_fit_text(buf, sizeof(buf), cond, &g_font_xs_10, OUT_W),
                               &g_font_xs_10, EPD_COLOR_BLACK);
    }

    float t = roundf(st->out_temp_c);
    snprintf(buf, sizeof(buf), "%+.0f°", t == 0.0f ? 0.0f : t);
    gfx_draw_text_centered(c, OUT_CX, 40, buf, &g_font_cell_20, EPD_COLOR_BLACK);

    if (st->out_has_low_high) {
        float lo = roundf(st->out_low_c);
        float hi = roundf(st->out_high_c);
        snprintf(buf, sizeof(buf), "%+.0f/%+.0f", lo == 0.0f ? 0.0f : lo, hi == 0.0f ? 0.0f : hi);
        gfx_draw_text_centered(c, OUT_CX, 57, buf, &g_font_sm_12, EPD_COLOR_BLACK);
    }
}

static int graph_y(int v, int lo, int hi)
{
    return (GRAPH_BASE - 1) - (v - lo) * (GRAPH_H - 1) / (hi - lo);
}

/*
 * Graph data as drawn on screen. The temperature line is red, and a fast partial refresh cannot
 * draw red, so the graph is redrawn from live data only on full refreshes (every 15 min) and is
 * otherwise repeated exactly from this cache. A graph scale change on a partial refresh draws
 * live data with a black line; the next full refresh makes it red again.
 */
typedef struct {
    bool valid;
    graph_scale_t scale;
    bool line_red;
    bool empty; // no bar has data
    uint16_t co2[HISTORY_BARS];
    int16_t temp[HISTORY_BARS];
} graph_data_t;

static graph_data_t s_graph;

static void draw_temperature_line(gfx_canvas_t *c, const int16_t temp[HISTORY_BARS], epd_color_t color)
{
    int tmin = INT32_MAX, tmax = INT32_MIN, n = 0;
    for (int i = 0; i < HISTORY_BARS; i++) {
        if (temp[i] != HISTORY_TEMP_NONE) {
            tmin = temp[i] < tmin ? temp[i] : tmin;
            tmax = temp[i] > tmax ? temp[i] : tmax;
            n++;
        }
    }
    if (n == 0) {
        return;
    }
    // Whole degrees, at least 2 C range
    int tlo = (int)floorf(tmin / 100.0f);
    int thi = (int)ceilf(tmax / 100.0f);
    if (thi - tlo < 2) {
        int mid = (tlo + thi + 1) / 2;
        tlo = mid - 1;
        thi = mid + 1;
    }
    const int span = (thi - tlo) * 100;

    char buf[16];
    const int lx = GRAPH_X + GRAPH_W + 3;
    snprintf(buf, sizeof(buf), "%d°", thi);
    gfx_draw_text(c, lx, GRAPH_TOP - 1, buf, &g_font_xs_10, color);
    snprintf(buf, sizeof(buf), "%d°", tlo);
    gfx_draw_text(c, lx, GRAPH_BASE - 8, buf, &g_font_xs_10, color);

    int px = -1, py = 0;
    for (int i = 0; i < HISTORY_BARS; i++) {
        if (temp[i] == HISTORY_TEMP_NONE) {
            px = -1;
            continue;
        }
        int x = GRAPH_X + i * GRAPH_BAR_PITCH + GRAPH_BAR_W / 2;
        int y = (GRAPH_BASE - 2) - (temp[i] - tlo * 100) * (GRAPH_H - 3) / span;
        if (px >= 0) {
            gfx_draw_line(c, px, py, x, y, color); // 2 px thick
            gfx_draw_line(c, px, py + 1, x, y + 1, color);
        } else {
            gfx_draw_vline(c, x, y, 2, color);
        }
        px = x;
        py = y;
    }
}

static void draw_graph(gfx_canvas_t *c, const app_state_t *st, bool full_refresh)
{
    char buf[32];
    graph_scale_t scale = st->graph_scale < GRAPH_SCALE_COUNT ? st->graph_scale : GRAPH_SCALE_24H;

    // An empty graph is re-read on every redraw so the first data shows without a full refresh
    if (full_refresh || !s_graph.valid || s_graph.scale != scale || s_graph.empty) {
        s_graph.valid = true;
        s_graph.scale = scale;
        s_graph.line_red = full_refresh;
        history_get_bars(scale, s_graph.co2, s_graph.temp, NULL);
        s_graph.empty = true;
        for (int i = 0; i < HISTORY_BARS; i++) {
            if (s_graph.co2[i]) {
                s_graph.empty = false;
                break;
            }
        }
    }
    const uint16_t *bars = s_graph.co2;
    const epd_color_t line_color = s_graph.line_red ? EPD_COLOR_RED : EPD_COLOR_BLACK;

    snprintf(buf, sizeof(buf), "CO2 [%s]", graph_scale_name(scale));
    gfx_draw_text(c, 3, 73, buf, &g_font_xs_10, EPD_COLOR_BLACK);
    // "Temp" sits above its own scale on the right, so it never moves
    gfx_draw_text_right(c, GFX_WIDTH - 1, 73, "Temp", &g_font_xs_10, line_color);

    int vmin = 0, vmax = 0;
    uint32_t sum = 0, n = 0;
    for (int i = 0; i < HISTORY_BARS; i++) {
        if (!bars[i]) {
            continue;
        }
        if (n == 0 || bars[i] < vmin) {
            vmin = bars[i];
        }
        if (n == 0 || bars[i] > vmax) {
            vmax = bars[i];
        }
        sum += bars[i];
        n++;
    }

    // Axes
    gfx_draw_hline(c, GRAPH_X - 2, GRAPH_BASE, GRAPH_W + 2, EPD_COLOR_BLACK);
    gfx_draw_vline(c, GRAPH_X - 2, GRAPH_TOP, GRAPH_H + 1, EPD_COLOR_BLACK);
    gfx_draw_vline(c, GRAPH_X + GRAPH_W, GRAPH_TOP, GRAPH_H + 1, EPD_COLOR_BLACK);
    gfx_draw_text(c, GRAPH_X, 119, s_axis_labels[scale][0], &g_font_xs_10, EPD_COLOR_BLACK);
    gfx_draw_text_centered(c, GRAPH_X + GRAPH_W / 2, 119, s_axis_labels[scale][1], &g_font_xs_10, EPD_COLOR_BLACK);
    gfx_draw_text_right(c, GRAPH_X + GRAPH_W, 119, "now", &g_font_xs_10, EPD_COLOR_BLACK);

    if (n == 0) {
        gfx_draw_text_centered(c, GRAPH_X + GRAPH_W / 2, 97, "collecting data...", &g_font_xs_10, EPD_COLOR_BLACK);
        return;
    }

    snprintf(buf, sizeof(buf), "avg %lu  max %d", (unsigned long)(sum / n), vmax);
    gfx_draw_text_centered(c, GRAPH_X + GRAPH_W / 2, 73, buf, &g_font_xs_10, EPD_COLOR_BLACK);

    int lo, hi;
    ui_co2_axis(vmin, vmax, &lo, &hi);

    snprintf(buf, sizeof(buf), "%d", hi);
    gfx_draw_text_right(c, GRAPH_X - 4, GRAPH_TOP - 1, buf, &g_font_xs_10, EPD_COLOR_BLACK);
    snprintf(buf, sizeof(buf), "%d", lo);
    gfx_draw_text_right(c, GRAPH_X - 4, GRAPH_BASE - 8, buf, &g_font_xs_10, EPD_COLOR_BLACK);

    // Faint gridlines every 100 ppm (wider steps if lines would be closer than 4 px).
    // Dots sit in the 1 px gaps between bars, every other gap, so they read as behind the bars.
    int grid_step = 100;
    while (grid_step * (GRAPH_H - 1) / (hi - lo) < 4) {
        grid_step = (grid_step == 100) ? 200 : (grid_step == 200) ? 500 : grid_step * 2;
    }
    for (int v = lo + grid_step; v < hi; v += grid_step) {
        if (v == APP_CO2_HIGH_PPM) {
            continue; // drawn below as the stronger threshold line
        }
        int gy = graph_y(v, lo, hi);
        for (int x = GRAPH_X + GRAPH_BAR_W; x < GRAPH_X + GRAPH_W; x += 2 * GRAPH_BAR_PITCH) {
            gfx_draw_pixel(c, x, gy, EPD_COLOR_BLACK);
        }
    }

    // Dotted threshold line
    if (APP_CO2_HIGH_PPM > lo && APP_CO2_HIGH_PPM < hi) {
        int ty = graph_y(APP_CO2_HIGH_PPM, lo, hi);
        for (int x = GRAPH_X; x < GRAPH_X + GRAPH_W; x += 3) {
            gfx_draw_pixel(c, x, ty, EPD_COLOR_BLACK);
        }
    }

    for (int i = 0; i < HISTORY_BARS; i++) {
        if (!bars[i]) {
            continue;
        }
        int top = graph_y(bars[i], lo, hi);
        int h = GRAPH_BASE - top;
        gfx_fill_rect(c, GRAPH_X + i * GRAPH_BAR_PITCH, top, GRAPH_BAR_W, h, EPD_COLOR_BLACK);
    }

    draw_temperature_line(c, s_graph.temp, line_color);
}

bool ui_graph_needs_full_refresh(void)
{
    return s_graph.valid && !s_graph.line_red;
}

void ui_render_dashboard(gfx_canvas_t *canvas, const app_state_t *st, bool full_refresh)
{
    gfx_clear(canvas, EPD_COLOR_WHITE);

    ui_draw_header(canvas, st);

    // Grid lines
    gfx_draw_vline(canvas, X_CO2_DIV, MID_TOP, GRAPH_LINE_Y - MID_TOP, EPD_COLOR_BLACK);
    gfx_draw_vline(canvas, X_COL2_DIV, MID_TOP, GRAPH_LINE_Y - MID_TOP, EPD_COLOR_BLACK);
    gfx_draw_vline(canvas, X_OUT_DIV, MID_TOP, GRAPH_LINE_Y - MID_TOP, EPD_COLOR_BLACK);
    gfx_draw_hline(canvas, X_CO2_DIV, ROW_DIV_Y, X_OUT_DIV - X_CO2_DIV, EPD_COLOR_BLACK);
    gfx_draw_hline(canvas, 0, GRAPH_LINE_Y, GFX_WIDTH, EPD_COLOR_BLACK);

    draw_co2_cell(canvas, st);
    draw_climate_cells(canvas, st);
    draw_outdoor(canvas, st);
    draw_graph(canvas, st, full_refresh);
}

// ---------------------------------------------------------------------------
// Overview screen: current values only. Size follows importance: CO2 largest, then PM2.5 and
// PM10 (with health-zone gauges, like CO2); temperature, humidity, PM1 and PM4 in a small
// text strip at the bottom.
// ---------------------------------------------------------------------------

#define OV_SPLIT_X     156 // | CO2 | PM2.5 + PM10 |
#define OV_STRIP_Y     105 // line above the bottom strip of small values
#define OV_STRIP_TEXT_Y 111 // g_font_sm_12 text y in the strip
#define OV_GAUGE_X     6
#define OV_GAUGE_W     (OV_SPLIT_X - 2 * OV_GAUGE_X)
#define OV_GAUGE_H     7
#define OV_CO2_Y       34  // g_font_co2_54 text y (digits 38 px tall)
#define OV_CO2_GAUGE_Y 86
#define OV_PM_Y0       31  // PM2.5 row, g_font_pm_28 text y (digits 20 px tall)
#define OV_PM_Y1       70  // PM10 row
#define OV_PM_GAUGE_DY 27  // gauge below the digits
#define OV_PM_GAUGE_H  5

typedef enum {
    ZONE_GOOD,  // white
    ZONE_FAIR,  // light dots
    ZONE_POOR,  // checkerboard
    ZONE_BAD,   // red
} zone_t;

typedef struct {
    int upto; // zone ends at this value
    zone_t zone;
} gauge_zone_t;

#define N_ZONES(z) ((int)(sizeof(z) / sizeof((z)[0])))

// CO2 (ppm): < 800 good, 800-1000 fair, 1000-1400 poor (ventilate), > 1400 bad
// (EN 16798 / ASHRAE-style indoor classes; drowsiness and headaches become common above ~1400-2000).
static const gauge_zone_t s_co2_zones[] = {
    {800, ZONE_GOOD}, {1000, ZONE_FAIR}, {1400, ZONE_POOR}, {2000, ZONE_BAD},
};
// PM2.5 / PM10 (ug/m3), WHO 2021 air quality guidelines (24 h): guideline value, then interim
// targets. PM1 and PM4 have no health guideline, so they get no gauge (and small text).
static const gauge_zone_t s_pm25_zones[] = {
    {15, ZONE_GOOD}, {25, ZONE_FAIR}, {50, ZONE_POOR}, {75, ZONE_BAD},
};
static const gauge_zone_t s_pm10_zones[] = {
    {45, ZONE_GOOD}, {75, ZONE_FAIR}, {100, ZONE_POOR}, {150, ZONE_BAD},
};

static void draw_zone_gauge(gfx_canvas_t *c, int x0, int y, int w, int h, const gauge_zone_t *zones,
                            int n_zones, int vmin, bool valid, float value)
{
    const int vmax = zones[n_zones - 1].upto;
    int from = vmin;
    for (int z = 0; z < n_zones; z++) {
        int xa = x0 + (from - vmin) * w / (vmax - vmin);
        int xb = x0 + (zones[z].upto - vmin) * w / (vmax - vmin);
        for (int py = y; py < y + h; py++) {
            for (int px = xa; px < xb; px++) {
                bool on = false;
                switch (zones[z].zone) {
                case ZONE_FAIR:
                    on = (py & 1) == 0 && ((px + py / 2) & 1) == 0;
                    break;
                case ZONE_POOR:
                    on = ((px + py) & 1) == 0;
                    break;
                case ZONE_BAD:
                    gfx_draw_pixel(c, px, py, EPD_COLOR_RED);
                    break;
                default:
                    break;
                }
                if (on) {
                    gfx_draw_pixel(c, px, py, EPD_COLOR_BLACK);
                }
            }
        }
        from = zones[z].upto;
    }
    gfx_draw_rect(c, x0, y, w, h, EPD_COLOR_BLACK);

    if (valid) {
        float v = fminf(fmaxf(value, (float)vmin), (float)vmax);
        ui_draw_marker(c, x0 + (int)lroundf((v - vmin) * (w - 1) / (vmax - vmin)), y - 1);
    }
}

void ui_render_overview(gfx_canvas_t *canvas, const app_state_t *st)
{
    char buf[24], buf2[24];
    gfx_clear(canvas, EPD_COLOR_WHITE);
    ui_draw_header(canvas, st);

    gfx_draw_vline(canvas, OV_SPLIT_X, MID_TOP, OV_STRIP_Y - MID_TOP, EPD_COLOR_BLACK);
    gfx_draw_hline(canvas, 0, OV_STRIP_Y, GFX_WIDTH, EPD_COLOR_BLACK);

    // CO2: largest
    const int co2_cx = OV_SPLIT_X / 2;
    gfx_draw_text(canvas, 4, 17, "CO2", &g_font_sm_12, EPD_COLOR_BLACK);
    gfx_draw_text_right(canvas, OV_SPLIT_X - 4, 17, "ppm", &g_font_sm_12, EPD_COLOR_BLACK);
    if (st->co2_valid && st->co2_ppm >= APP_CO2_HIGH_PPM) {
        const int bw = gfx_measure_text_width("HIGH", &g_font_sm_12) + 10;
        gfx_fill_rect(canvas, co2_cx - bw / 2, MID_TOP + 1, bw, 12, EPD_COLOR_RED);
        gfx_draw_text_centered(canvas, co2_cx, 17, "HIGH", &g_font_sm_12, EPD_COLOR_WHITE);
    }
    if (st->co2_valid) {
        snprintf(buf, sizeof(buf), "%ld", lroundf(st->co2_ppm));
    } else {
        snprintf(buf, sizeof(buf), "----");
    }
    gfx_draw_text_centered(canvas, co2_cx, OV_CO2_Y, buf, &g_font_co2_54, EPD_COLOR_BLACK);
    draw_zone_gauge(canvas, OV_GAUGE_X, OV_CO2_GAUGE_Y, OV_GAUGE_W, OV_GAUGE_H, s_co2_zones,
                    N_ZONES(s_co2_zones), GAUGE_MIN, st->co2_valid, st->co2_ppm);

    // PM2.5 and PM10: second largest, each with a full-width gauge
    const int lx = OV_SPLIT_X + 5, rx = GFX_WIDTH - 5;
    gfx_draw_text(canvas, lx, 17, "PM", &g_font_sm_12, EPD_COLOR_BLACK);
    draw_unit(canvas, rx - draw_unit(NULL, 0, 0, UNIT_UGM3), 17, UNIT_UGM3);
    static const struct {
        const char *label;
        int y;
        const gauge_zone_t *zones;
        int n_zones;
    } rows[] = {
        {"PM2.5", OV_PM_Y0, s_pm25_zones, N_ZONES(s_pm25_zones)},
        {"PM10", OV_PM_Y1, s_pm10_zones, N_ZONES(s_pm10_zones)},
    };
    const float values[] = {st->pm2_5, st->pm10};
    for (int i = 0; i < 2; i++) {
        int y = rows[i].y;
        gfx_draw_text(canvas, lx, y + 4, rows[i].label, &g_font_sm_12, EPD_COLOR_BLACK); // caps centred on the digits
        if (st->pm_valid) {
            format_pm(buf, sizeof(buf), "", values[i]);
        } else {
            snprintf(buf, sizeof(buf), "--");
        }
        gfx_draw_text_right(canvas, rx, y, buf, &g_font_pm_28, EPD_COLOR_BLACK);
        draw_zone_gauge(canvas, lx, y + OV_PM_GAUGE_DY, rx - lx, OV_PM_GAUGE_H, rows[i].zones, rows[i].n_zones,
                        0, st->pm_valid, values[i]);
    }

    // Bottom strip, small: temperature, humidity | PM1, PM4
    if (st->co2_valid) {
        snprintf(buf, sizeof(buf), "%.1f°C", st->temperature_c);
        snprintf(buf2, sizeof(buf2), "RH %.0f%%", st->humidity_rh);
    } else {
        snprintf(buf, sizeof(buf), "--°C");
        snprintf(buf2, sizeof(buf2), "RH --");
    }
    gfx_draw_text(canvas, OV_GAUGE_X, OV_STRIP_TEXT_Y, buf, &g_font_sm_12, EPD_COLOR_BLACK);
    gfx_draw_text_right(canvas, OV_GAUGE_X + OV_GAUGE_W, OV_STRIP_TEXT_Y, buf2, &g_font_sm_12, EPD_COLOR_BLACK);
    gfx_draw_vline(canvas, OV_SPLIT_X, OV_STRIP_Y, GFX_HEIGHT - OV_STRIP_Y, EPD_COLOR_BLACK);
    if (st->pm_valid) {
        format_pm(buf, sizeof(buf), "PM1 ", st->pm1_0);
        format_pm(buf2, sizeof(buf2), "PM4 ", st->pm4_0);
    } else {
        snprintf(buf, sizeof(buf), "PM1 --");
        snprintf(buf2, sizeof(buf2), "PM4 --");
    }
    gfx_draw_text(canvas, lx, OV_STRIP_TEXT_Y, buf, &g_font_sm_12, EPD_COLOR_BLACK);
    gfx_draw_text_right(canvas, rx, OV_STRIP_TEXT_Y, buf2, &g_font_sm_12, EPD_COLOR_BLACK);
}

void ui_render_error(gfx_canvas_t *canvas, const char *title, const char *detail)
{
    gfx_clear(canvas, EPD_COLOR_WHITE);
    gfx_draw_text(canvas, 10, 36, title, &g_font_cell_20, EPD_COLOR_RED);
    gfx_draw_text(canvas, 10, 72, detail, &g_font_sm_12, EPD_COLOR_BLACK);
}
