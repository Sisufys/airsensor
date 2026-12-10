// Extra screens (BOOT long press): 24 h climate, week of CO2, weather forecast, device info.
// All black only, so switching to them works with a fast partial refresh.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include "history.h"
#include "net.h"
#include "online.h"
#include "ui.h"
#include "ui_internal.h"

#define BODY_TOP           (UI_HEADER_LINE_Y + 1)
#define FORECAST_MAX_AGE_US (12LL * 3600 * 1000000)

static void dotted_vline(gfx_canvas_t *c, int x, int y0, int y1, int step)
{
    for (int y = y0; y <= y1; y += step) {
        gfx_draw_pixel(c, x, y, EPD_COLOR_BLACK);
    }
}

static void dotted_hline(gfx_canvas_t *c, int x0, int x1, int y, int step)
{
    for (int x = x0; x <= x1; x += step) {
        gfx_draw_pixel(c, x, y, EPD_COLOR_BLACK);
    }
}

static void screen_title_none(gfx_canvas_t *c, const char *msg)
{
    gfx_draw_text_centered(c, GFX_WIDTH / 2, 66, msg, &g_font_sm_12, EPD_COLOR_BLACK);
}

// ---------------------------------------------------------------------------
// Week of CO2
// ---------------------------------------------------------------------------

#define WEEK_DAYS      7
#define WEEK_COL_W     36
#define WEEK_X0        (GFX_WIDTH - 4 - WEEK_DAYS * WEEK_COL_W) // 40: room for labels on the left
#define WEEK_BARS_DAY  12                                       // 2 h per bar
#define WEEK_BAR_PITCH (WEEK_COL_W / WEEK_BARS_DAY)             // 3
#define WEEK_GRAPH_TOP 54
#define WEEK_GRAPH_BASE 117

static int week_y(int v, int lo, int hi)
{
    int h = WEEK_GRAPH_BASE - WEEK_GRAPH_TOP - 1;
    int y = WEEK_GRAPH_BASE - 1 - (v - lo) * h / (hi - lo);
    return y < WEEK_GRAPH_TOP ? WEEK_GRAPH_TOP : (y > WEEK_GRAPH_BASE - 1 ? WEEK_GRAPH_BASE - 1 : y);
}

void ui_render_week(gfx_canvas_t *c, const app_state_t *st)
{
    gfx_clear(c, EPD_COLOR_WHITE);
    ui_draw_header(c, st);

    time_t now = time(NULL);
    if (!app_clock_valid(now)) {
        screen_title_none(c, "Waiting for the clock...");
        return;
    }

    // Local midnight of each of the last 7 days (mktime handles DST)
    uint16_t bars[WEEK_DAYS][WEEK_BARS_DAY];
    int day_avg[WEEK_DAYS], day_max[WEEK_DAYS];
    char day_name[WEEK_DAYS][4];
    int vmin = 0, vmax = 0;
    bool any = false;
    struct tm today;
    localtime_r(&now, &today);
    for (int d = 0; d < WEEK_DAYS; d++) {
        struct tm tm = today;
        tm.tm_mday -= (WEEK_DAYS - 1) - d;
        tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
        tm.tm_isdst = -1;
        time_t start = mktime(&tm);
        strftime(day_name[d], sizeof(day_name[d]), "%a", &tm);

        history_point_t hours[24];
        history_export_hours((int64_t)start / 3600, 24, hours);
        uint32_t sum = 0, n = 0;
        int max = 0;
        for (int b = 0; b < WEEK_BARS_DAY; b++) {
            uint32_t bs = 0, bn = 0;
            for (int k = 0; k < 2; k++) {
                uint16_t v = hours[b * 2 + k].co2;
                if (v) {
                    bs += v;
                    bn++;
                    sum += v;
                    n++;
                    max = v > max ? v : max;
                }
            }
            bars[d][b] = bn ? (uint16_t)(bs / bn) : 0;
            if (bars[d][b]) {
                if (!any || bars[d][b] < vmin) {
                    vmin = bars[d][b];
                }
                if (!any || bars[d][b] > vmax) {
                    vmax = bars[d][b];
                }
                any = true;
            }
        }
        day_avg[d] = n ? (int)(sum / n) : 0;
        day_max[d] = max;
    }

    // Table: weekday, average, maximum per day
    gfx_draw_text(c, 2, 18, "CO2", &g_font_xs_10, EPD_COLOR_BLACK);
    gfx_draw_text(c, 2, 29, "avg", &g_font_xs_10, EPD_COLOR_BLACK);
    gfx_draw_text(c, 2, 40, "max", &g_font_xs_10, EPD_COLOR_BLACK);
    char buf[16];
    for (int d = 0; d < WEEK_DAYS; d++) {
        int cx = WEEK_X0 + d * WEEK_COL_W + WEEK_COL_W / 2;
        gfx_draw_text_centered(c, cx, 18, d == WEEK_DAYS - 1 ? "Today" : day_name[d], &g_font_xs_10,
                               EPD_COLOR_BLACK);
        if (day_avg[d]) {
            snprintf(buf, sizeof(buf), "%d", day_avg[d]);
            gfx_draw_text_centered(c, cx, 29, buf, &g_font_xs_10, EPD_COLOR_BLACK);
            snprintf(buf, sizeof(buf), "%d", day_max[d]);
            gfx_draw_text_centered(c, cx, 40, buf, &g_font_xs_10, EPD_COLOR_BLACK);
        } else {
            gfx_draw_text_centered(c, cx, 29, "-", &g_font_xs_10, EPD_COLOR_BLACK);
        }
        if (d > 0) {
            dotted_vline(c, WEEK_X0 + d * WEEK_COL_W - 1, 17, WEEK_GRAPH_BASE, 2);
        }
    }

    // Graph
    gfx_draw_hline(c, WEEK_X0 - 2, WEEK_GRAPH_BASE, WEEK_DAYS * WEEK_COL_W + 2, EPD_COLOR_BLACK);
    gfx_draw_vline(c, WEEK_X0 - 2, WEEK_GRAPH_TOP, WEEK_GRAPH_BASE - WEEK_GRAPH_TOP, EPD_COLOR_BLACK);
    if (!any) {
        gfx_draw_text_centered(c, WEEK_X0 + WEEK_DAYS * WEEK_COL_W / 2, 82, "collecting data...",
                               &g_font_xs_10, EPD_COLOR_BLACK);
        return;
    }
    int lo, hi;
    ui_co2_axis(vmin, vmax, &lo, &hi);
    snprintf(buf, sizeof(buf), "%d", hi);
    gfx_draw_text_right(c, WEEK_X0 - 4, WEEK_GRAPH_TOP - 1, buf, &g_font_xs_10, EPD_COLOR_BLACK);
    snprintf(buf, sizeof(buf), "%d", lo);
    gfx_draw_text_right(c, WEEK_X0 - 4, WEEK_GRAPH_BASE - 8, buf, &g_font_xs_10, EPD_COLOR_BLACK);
    if (APP_CO2_HIGH_PPM > lo && APP_CO2_HIGH_PPM < hi) {
        dotted_hline(c, WEEK_X0, WEEK_X0 + WEEK_DAYS * WEEK_COL_W - 1, week_y(APP_CO2_HIGH_PPM, lo, hi), 3);
    }
    for (int d = 0; d < WEEK_DAYS; d++) {
        for (int b = 0; b < WEEK_BARS_DAY; b++) {
            if (bars[d][b]) {
                int top = week_y(bars[d][b], lo, hi);
                gfx_fill_rect(c, WEEK_X0 + d * WEEK_COL_W + b * WEEK_BAR_PITCH, top, WEEK_BAR_PITCH - 1,
                              WEEK_GRAPH_BASE - top, EPD_COLOR_BLACK);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Climate, last 24 h: one chart with indoor temperature, outdoor temperature (left axis, C)
// and indoor relative humidity (right axis, %), so e.g. indoor humidity falling with the
// outdoor temperature shows at a glance.
// Indoor temperature = thick solid, outdoor temperature = dashed, indoor RH = thin solid.
// ---------------------------------------------------------------------------

#define CL_X0        20                       // chart left edge (temperature labels to the left)
#define CL_W         (HISTORY_BARS * 3)       // 180 px, 3 px per 24 min bar
#define CL_COL_X     (CL_X0 + CL_W + 27)      // right column (RH labels in between)
#define CL_TOP       19
#define CL_BASE      112
#define CL_GRID      4                        // the axes share 4 grid steps
#define CL_SPAN_S    (24 * 3600)

typedef enum { LINE_IN, LINE_OUT, LINE_THIN } line_style_t;

// Line with a style; *phase keeps the dash pattern continuous across segments.
static void styled_line(gfx_canvas_t *c, int x0, int y0, int x1, int y1, line_style_t style, int *phase)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if (style == LINE_IN) {
            gfx_draw_pixel(c, x0, y0, EPD_COLOR_BLACK);
            gfx_draw_pixel(c, x0, y0 + 1, EPD_COLOR_BLACK);
        } else if (style == LINE_THIN || (*phase)++ % 5 < 3) { // dashed: 3 on, 2 off
            gfx_draw_pixel(c, x0, y0, EPD_COLOR_BLACK);
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

static int cl_y(float v, float lo, float hi)
{
    int y = CL_BASE - 1 - (int)lroundf((v - lo) * (CL_BASE - CL_TOP - 2) / (hi - lo));
    return y < CL_TOP ? CL_TOP : (y > CL_BASE - 2 ? CL_BASE - 2 : y);
}

// Polyline through points; NAN values break the line.
static void plot_series(gfx_canvas_t *c, const int *xs, const float *vs, int n, float lo, float hi,
                        line_style_t style)
{
    int phase = 0, px = 0, py = 0;
    bool have_prev = false;
    for (int i = 0; i < n; i++) {
        if (isnan(vs[i])) {
            have_prev = false;
            continue;
        }
        int y = cl_y(vs[i], lo, hi);
        if (have_prev) {
            styled_line(c, px, py, xs[i], y, style, &phase);
        } else {
            styled_line(c, xs[i], y, xs[i], y, style, &phase);
        }
        px = xs[i];
        py = y;
        have_prev = true;
    }
}

static void legend(gfx_canvas_t *c, int y, line_style_t style, const char *text)
{
    int phase = 0;
    styled_line(c, CL_COL_X, y + 4, CL_COL_X + 8, y + 4, style, &phase);
    char buf[24];
    gfx_draw_text(c, CL_COL_X + 11, y, ui_fit_text(buf, sizeof(buf), text, &g_font_xs_10, GFX_WIDTH - CL_COL_X - 12),
                  &g_font_xs_10, EPD_COLOR_BLACK);
}

// Magnus formula: saturation vapour pressure (hPa) at t (C)
static float svp_hpa(float t)
{
    return 6.112f * expf(17.62f * t / (243.12f + t));
}

static float dew_point(float t, float rh)
{
    float g = logf(fmaxf(rh, 1.0f) / 100.0f) + 17.62f * t / (243.12f + t);
    return 243.12f * g / (17.62f - g);
}

static float abs_humidity(float t, float rh) // g/m3
{
    return 216.7f * (rh / 100.0f) * svp_hpa(t) / (273.15f + t);
}

void ui_render_climate(gfx_canvas_t *c, const app_state_t *st)
{
    gfx_clear(c, EPD_COLOR_WHITE);
    ui_draw_header(c, st);

    // Indoor: 60 bars of 24 min, oldest first
    uint16_t co2[HISTORY_BARS];
    int16_t temp[HISTORY_BARS];
    uint8_t rh[HISTORY_BARS];
    history_get_bars(GRAPH_SCALE_24H, co2, temp, rh);
    int in_x[HISTORY_BARS];
    float in_t[HISTORY_BARS], in_h[HISTORY_BARS];
    for (int i = 0; i < HISTORY_BARS; i++) {
        in_x[i] = CL_X0 + i * 3 + 1;
        in_t[i] = temp[i] == HISTORY_TEMP_NONE ? NAN : temp[i] / 100.0f;
        in_h[i] = rh[i] == HISTORY_RH_NONE ? NAN : (float)rh[i];
    }

    // Outdoor temperature: hourly points inside the 24 h window, then the current value at "now"
    bool out_now = app_weather_valid(st);
    int out_x[OUT_HIST_HOURS + 1];
    float out_t[OUT_HIST_HOURS + 1];
    int on = 0;
    time_t now = time(NULL);
    if (app_clock_valid(now) && out_now) {
        int64_t start = (int64_t)now - CL_SPAN_S;
        for (int i = 0; i < st->out_hist_n; i++) {
            int64_t t = st->out_hist_start + (int64_t)i * 3600;
            if (t < start || t >= now) {
                continue;
            }
            out_x[on] = CL_X0 + (int)((t - start) * CL_W / CL_SPAN_S);
            out_t[on] = st->out_hist_temp[i] == INT16_MIN ? NAN : st->out_hist_temp[i] / 10.0f;
            on++;
        }
        out_x[on] = CL_X0 + CL_W - 1;
        out_t[on] = st->out_temp_c;
        on++;
    }

    // Temperature range over indoor and outdoor: CL_GRID equal steps of 2, 5, 10, 15 or 20 C,
    // so the temperature and humidity (0-100 %, 25 % steps) axes share the grid lines.
    float tmin = INFINITY, tmax = -INFINITY;
    for (int i = 0; i < HISTORY_BARS; i++) {
        if (!isnan(in_t[i])) {
            tmin = fminf(tmin, in_t[i]);
            tmax = fmaxf(tmax, in_t[i]);
        }
    }
    for (int i = 0; i < on; i++) {
        if (!isnan(out_t[i])) {
            tmin = fminf(tmin, out_t[i]);
            tmax = fmaxf(tmax, out_t[i]);
        }
    }
    if (st->co2_valid) {
        tmin = fminf(tmin, st->temperature_c);
        tmax = fmaxf(tmax, st->temperature_c);
    }
    if (tmin > tmax) {
        tmin = 15;
        tmax = 25;
    }
    static const float steps[] = {2, 5, 10, 15, 20};
    float tstep = 20, tlo = floorf(tmin / 20) * 20;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        float lo = floorf(tmin / steps[i]) * steps[i];
        if (lo + CL_GRID * steps[i] >= tmax) {
            tstep = steps[i];
            tlo = lo;
            break;
        }
    }
    float thi = tlo + CL_GRID * tstep;

    // Frame, shared grid, 0 C line, axis labels
    char buf[32];
    gfx_draw_hline(c, CL_X0 - 2, CL_BASE, CL_W + 2, EPD_COLOR_BLACK);
    gfx_draw_vline(c, CL_X0 - 2, CL_TOP, CL_BASE - CL_TOP, EPD_COLOR_BLACK);
    gfx_draw_vline(c, CL_X0 + CL_W, CL_TOP, CL_BASE - CL_TOP, EPD_COLOR_BLACK);
    for (int g = 1; g < CL_GRID; g++) {
        dotted_hline(c, CL_X0, CL_X0 + CL_W - 1, cl_y(tlo + g * tstep, tlo, thi), 4);
    }
    if (tlo < 0 && thi > 0) {
        dotted_hline(c, CL_X0, CL_X0 + CL_W - 1, cl_y(0, tlo, thi), 2); // freezing point, denser
    }
    for (int g = 0; g <= CL_GRID; g += CL_GRID / 2) { // bottom, middle, top
        int y = cl_y(tlo + g * tstep, tlo, thi) - 4;
        y = y < CL_TOP - 1 ? CL_TOP - 1 : (y > CL_BASE - 8 ? CL_BASE - 8 : y);
        snprintf(buf, sizeof(buf), "%.0f", tlo + g * tstep);
        gfx_draw_text_right(c, CL_X0 - 4, y, buf, &g_font_xs_10, EPD_COLOR_BLACK);
        snprintf(buf, sizeof(buf), "%d", g * 100 / CL_GRID);
        gfx_draw_text(c, CL_X0 + CL_W + 3, y, buf, &g_font_xs_10, EPD_COLOR_BLACK);
    }

    plot_series(c, in_x, in_h, HISTORY_BARS, 0, 100, LINE_THIN);
    plot_series(c, out_x, out_t, on, tlo, thi, LINE_OUT);
    plot_series(c, in_x, in_t, HISTORY_BARS, tlo, thi, LINE_IN); // on top

    gfx_draw_text(c, CL_X0, 115, "-24h", &g_font_xs_10, EPD_COLOR_BLACK);
    gfx_draw_text_centered(c, CL_X0 + CL_W / 2, 115, "-12h", &g_font_xs_10, EPD_COLOR_BLACK);
    gfx_draw_text_right(c, CL_X0 + CL_W, 115, "now", &g_font_xs_10, EPD_COLOR_BLACK);

    // Right column: legend with current values
    gfx_draw_vline(c, CL_COL_X - 3, BODY_TOP + 2, GFX_HEIGHT - BODY_TOP - 4, EPD_COLOR_BLACK);
    gfx_draw_text(c, CL_COL_X, 18, "Temp °C", &g_font_xs_10, EPD_COLOR_BLACK);
    if (st->co2_valid) {
        snprintf(buf, sizeof(buf), "in %.1f", st->temperature_c);
    } else {
        strlcpy(buf, "in --", sizeof(buf));
    }
    legend(c, 29, LINE_IN, buf);
    if (out_now) {
        float t = roundf(st->out_temp_c * 10.0f) / 10.0f;
        snprintf(buf, sizeof(buf), "out %.1f", t == 0.0f ? 0.0f : t);
    } else {
        strlcpy(buf, "out --", sizeof(buf));
    }
    legend(c, 40, LINE_OUT, buf);
    if (st->co2_valid) {
        // Window glass colder than this gets condensation
        float dp = roundf(dew_point(st->temperature_c, st->humidity_rh) * 10.0f) / 10.0f;
        snprintf(buf, sizeof(buf), "dew %.1f", dp == 0.0f ? 0.0f : dp);
        gfx_draw_text(c, CL_COL_X + 11, 51, buf, &g_font_xs_10, EPD_COLOR_BLACK);
    }

    gfx_draw_hline(c, CL_COL_X - 3, 64, GFX_WIDTH - CL_COL_X + 3, EPD_COLOR_BLACK);
    gfx_draw_text(c, CL_COL_X, 67, "RH %", &g_font_xs_10, EPD_COLOR_BLACK);
    if (st->co2_valid) {
        snprintf(buf, sizeof(buf), "in %.0f", st->humidity_rh);
    } else {
        strlcpy(buf, "in --", sizeof(buf));
    }
    legend(c, 78, LINE_THIN, buf);

    // Water content of the air: indoor RH heads towards the outdoor value when ventilating
    // (outdoor RH itself says little about indoor air, so it is not plotted)
    gfx_draw_text(c, CL_COL_X, 92, "Water g/m3", &g_font_xs_10, EPD_COLOR_BLACK);
    if (st->co2_valid) {
        snprintf(buf, sizeof(buf), "in %.1f", abs_humidity(st->temperature_c, st->humidity_rh));
    } else {
        strlcpy(buf, "in --", sizeof(buf));
    }
    gfx_draw_text(c, CL_COL_X + 11, 103, buf, &g_font_xs_10, EPD_COLOR_BLACK);
    if (out_now && st->out_has_rh) {
        snprintf(buf, sizeof(buf), "out %.1f", abs_humidity(st->out_temp_c, st->out_rh));
    } else {
        strlcpy(buf, "out --", sizeof(buf));
    }
    gfx_draw_text(c, CL_COL_X + 11, 114, buf, &g_font_xs_10, EPD_COLOR_BLACK);
}

// ---------------------------------------------------------------------------
// Weather forecast
// ---------------------------------------------------------------------------

typedef enum { ICON_SUN, ICON_NIGHT, ICON_PARTLY, ICON_CLOUD, ICON_RAIN, ICON_SNOW, ICON_STORM, ICON_FOG } wx_icon_t;

static const struct {
    const char *key; // Home Assistant condition
    wx_icon_t icon;
    const char *label;
} s_conditions[] = {
    {"sunny", ICON_SUN, "Sunny"},
    {"clear-night", ICON_NIGHT, "Clear"},
    {"partlycloudy", ICON_PARTLY, "Partly cl."},
    {"cloudy", ICON_CLOUD, "Cloudy"},
    {"rainy", ICON_RAIN, "Rain"},
    {"pouring", ICON_RAIN, "Pouring"},
    {"snowy", ICON_SNOW, "Snow"},
    {"snowy-rainy", ICON_SNOW, "Sleet"},
    {"hail", ICON_SNOW, "Hail"},
    {"lightning", ICON_STORM, "Storm"},
    {"lightning-rainy", ICON_STORM, "Storm"},
    {"fog", ICON_FOG, "Fog"},
    {"windy", ICON_CLOUD, "Windy"},
    {"windy-variant", ICON_CLOUD, "Windy"},
    {"exceptional", ICON_CLOUD, "Exceptional"},
};

static bool in_disc(int x, int y, int cx, int cy, int r)
{
    return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
}

// Cloud shape (three discs on a flat base) around (cx, cy), roughly 22 x 12 px
static bool in_cloud(int x, int y, int cx, int cy)
{
    return in_disc(x, y, cx - 6, cy + 1, 4) || in_disc(x, y, cx, cy - 2, 6) || in_disc(x, y, cx + 6, cy + 1, 4) ||
           (x >= cx - 6 && x <= cx + 6 && y >= cy + 1 && y <= cy + 5);
}

static void draw_cloud(gfx_canvas_t *c, int cx, int cy)
{
    for (int y = cy - 9; y <= cy + 6; y++) {
        for (int x = cx - 11; x <= cx + 11; x++) {
            if (!in_cloud(x, y, cx, cy)) {
                continue;
            }
            bool edge = !in_cloud(x - 1, y, cx, cy) || !in_cloud(x + 1, y, cx, cy) ||
                        !in_cloud(x, y - 1, cx, cy) || !in_cloud(x, y + 1, cx, cy);
            gfx_draw_pixel(c, x, y, edge ? EPD_COLOR_BLACK : EPD_COLOR_WHITE);
        }
    }
}

static void draw_sun(gfx_canvas_t *c, int cx, int cy, int r)
{
    for (int y = cy - r; y <= cy + r; y++) {
        for (int x = cx - r; x <= cx + r; x++) {
            if (in_disc(x, y, cx, cy, r) && !in_disc(x, y, cx, cy, r - 2)) {
                gfx_draw_pixel(c, x, y, EPD_COLOR_BLACK);
            }
        }
    }
    for (int i = 0; i < 8; i++) {
        float a = i * (float)M_PI / 4;
        int x0 = cx + (int)lroundf(cosf(a) * (r + 2)), y0 = cy + (int)lroundf(sinf(a) * (r + 2));
        int x1 = cx + (int)lroundf(cosf(a) * (r + 4)), y1 = cy + (int)lroundf(sinf(a) * (r + 4));
        gfx_draw_line(c, x0, y0, x1, y1, EPD_COLOR_BLACK);
    }
}

// Weather icon centred at (cx, cy), about 24 x 18 px
static void draw_wx_icon(gfx_canvas_t *c, int cx, int cy, wx_icon_t icon)
{
    switch (icon) {
    case ICON_SUN:
        draw_sun(c, cx, cy, 5);
        break;
    case ICON_NIGHT:
        for (int y = cy - 7; y <= cy + 7; y++) {
            for (int x = cx - 7; x <= cx + 7; x++) {
                if (in_disc(x, y, cx, cy, 7) && !in_disc(x, y, cx + 4, cy - 3, 6)) {
                    gfx_draw_pixel(c, x, y, EPD_COLOR_BLACK);
                }
            }
        }
        break;
    case ICON_PARTLY:
        draw_sun(c, cx - 4, cy - 3, 4);
        draw_cloud(c, cx + 2, cy + 2);
        break;
    case ICON_CLOUD:
        draw_cloud(c, cx, cy);
        break;
    case ICON_RAIN:
        draw_cloud(c, cx, cy - 3);
        for (int i = -1; i <= 1; i++) {
            gfx_draw_line(c, cx + i * 6 + 1, cy + 4, cx + i * 6 - 1, cy + 8, EPD_COLOR_BLACK);
        }
        break;
    case ICON_SNOW:
        draw_cloud(c, cx, cy - 3);
        for (int i = -1; i <= 1; i++) {
            int x = cx + i * 6, y = cy + 6 + (i == 0 ? 1 : 0);
            gfx_draw_pixel(c, x, y, EPD_COLOR_BLACK);
            gfx_draw_pixel(c, x - 1, y, EPD_COLOR_BLACK);
            gfx_draw_pixel(c, x + 1, y, EPD_COLOR_BLACK);
            gfx_draw_pixel(c, x, y - 1, EPD_COLOR_BLACK);
            gfx_draw_pixel(c, x, y + 1, EPD_COLOR_BLACK);
        }
        break;
    case ICON_STORM:
        draw_cloud(c, cx, cy - 3);
        gfx_draw_line(c, cx + 1, cy + 3, cx - 2, cy + 6, EPD_COLOR_BLACK);
        gfx_draw_line(c, cx - 2, cy + 6, cx + 2, cy + 6, EPD_COLOR_BLACK);
        gfx_draw_line(c, cx + 2, cy + 6, cx - 1, cy + 9, EPD_COLOR_BLACK);
        break;
    case ICON_FOG:
        for (int i = 0; i < 4; i++) {
            int y = cy - 6 + i * 4;
            int ofs = (i % 2) ? 2 : 0;
            gfx_draw_hline(c, cx - 9 + ofs, y, 16, EPD_COLOR_BLACK);
        }
        break;
    }
}

// Index into s_conditions, -1 for an unknown key
static int find_condition(const char *key)
{
    for (size_t k = 0; k < sizeof(s_conditions) / sizeof(s_conditions[0]); k++) {
        if (strcmp(key, s_conditions[k].key) == 0) {
            return (int)k;
        }
    }
    return -1;
}

bool ui_draw_weather_icon(gfx_canvas_t *c, int cx, int cy, const char *cond_key)
{
    int k = find_condition(cond_key);
    if (k >= 0) {
        draw_wx_icon(c, cx, cy, s_conditions[k].icon);
    }
    return k >= 0;
}

#define FC_COL_W (GFX_WIDTH / FORECAST_DAYS) // 59

void ui_render_forecast(gfx_canvas_t *c, const app_state_t *st)
{
    gfx_clear(c, EPD_COLOR_WHITE);
    ui_draw_header(c, st);

    if (st->forecast_days == 0 || esp_timer_get_time() - st->forecast_rx_us > FORECAST_MAX_AGE_US) {
#if CONFIG_AIRMON_WEATHER_OPENMETEO
        screen_title_none(c, "No forecast yet");
        gfx_draw_text_centered(c, GFX_WIDTH / 2, 84, st->wifi_connected ? "fetching from Open-Meteo..." : "no Wi-Fi",
                               &g_font_xs_10, EPD_COLOR_BLACK);
#else
        screen_title_none(c, "No forecast - see HA setup");
        gfx_draw_text_centered(c, GFX_WIDTH / 2, 84, "topic: airmon/<id>/forecast", &g_font_xs_10, EPD_COLOR_BLACK);
#endif
        return;
    }

    char buf[24];
    for (int i = 0; i < st->forecast_days; i++) {
        const forecast_day_t *f = &st->forecast[i];
        int x0 = i * FC_COL_W, cx = x0 + FC_COL_W / 2;
        if (i > 0) {
            gfx_draw_vline(c, x0, BODY_TOP + 2, 96, EPD_COLOR_BLACK);
        }
        gfx_draw_text_centered(c, cx, 18, i == 0 ? "Today" : (f->day[0] ? f->day : "?"), &g_font_sm_12,
                               EPD_COLOR_BLACK);

        int k = find_condition(f->cond);
        const char *label = k >= 0 ? s_conditions[k].label : f->cond;
        draw_wx_icon(c, cx, 40, k >= 0 ? s_conditions[k].icon : ICON_CLOUD);
        gfx_draw_text_centered(c, cx, 53, ui_fit_text(buf, sizeof(buf), label, &g_font_xs_10, FC_COL_W - 3),
                               &g_font_xs_10, EPD_COLOR_BLACK);

        snprintf(buf, sizeof(buf), "%.0f°", f->hi);
        gfx_draw_text_centered(c, cx, 64, buf, &g_font_cell_20, EPD_COLOR_BLACK);
        if (f->has_lo) {
            snprintf(buf, sizeof(buf), "%.0f°", f->lo);
            gfx_draw_text_centered(c, cx, 83, buf, &g_font_sm_12, EPD_COLOR_BLACK);
        }
        if (f->pop >= 0) {
            snprintf(buf, sizeof(buf), "rain %d%%", f->pop);
            gfx_draw_text_centered(c, cx, 99, buf, &g_font_xs_10, EPD_COLOR_BLACK);
        }
    }

    // Footer: location and time of the last update
    char when[8] = "";
    if (app_clock_valid((time_t)st->forecast_rx_time)) {
        time_t t = (time_t)st->forecast_rx_time;
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(when, sizeof(when), "%H:%M", &tm);
    }
    char footer[48];
    snprintf(footer, sizeof(footer), "%s%supdated %s", st->forecast_loc, st->forecast_loc[0] ? "  " : "", when);
    gfx_draw_hline(c, 0, 114, GFX_WIDTH, EPD_COLOR_BLACK);
    gfx_draw_text_centered(c, GFX_WIDTH / 2, 117, footer, &g_font_xs_10, EPD_COLOR_BLACK);
}

// ---------------------------------------------------------------------------
// Device info
// ---------------------------------------------------------------------------

#define INFO_ROW_H   10
#define INFO_TOP     19
#define INFO_COL2_X  152

static void info_line(gfx_canvas_t *c, int col, int row, const char *text)
{
    char buf[40];
    int x = col ? INFO_COL2_X : 3;
    int max_w = col ? GFX_WIDTH - INFO_COL2_X - 2 : INFO_COL2_X - 8;
    gfx_draw_text(c, x, INFO_TOP + row * INFO_ROW_H, ui_fit_text(buf, sizeof(buf), text, &g_font_xs_10, max_w),
                  &g_font_xs_10, EPD_COLOR_BLACK);
}

void ui_render_info(gfx_canvas_t *c, const app_state_t *st)
{
    gfx_clear(c, EPD_COLOR_WHITE);
    ui_draw_header(c, st);
    gfx_draw_vline(c, INFO_COL2_X - 5, BODY_TOP + 2, GFX_HEIGHT - BODY_TOP - 4, EPD_COLOR_BLACK);

    char buf[48];
    const esp_app_desc_t *app = esp_app_get_description();
    int64_t up = esp_timer_get_time() / 1000000;
    int64_t now_us = esp_timer_get_time();
    int row = 0;

    snprintf(buf, sizeof(buf), "FW %s", app->version);
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "Built %s", app->date);
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "Up %lldd %02lld:%02lld", up / 86400, (up / 3600) % 24, (up / 60) % 60);
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "Reset: %s", net_reset_reason());
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "IP %s", st->wifi_connected ? st->ip : "-");
    info_line(c, 0, row++, buf);
    if (st->web_active) {
        snprintf(buf, sizeof(buf), "Web %s.local", CONFIG_AIRMON_HOSTNAME);
    } else if (st->mqtt_connected && st->mqtt_last_ack_us) {
        snprintf(buf, sizeof(buf), "MQTT ok, ack %llds ago", (now_us - st->mqtt_last_ack_us) / 1000000);
    } else {
        snprintf(buf, sizeof(buf), "MQTT %s", st->mqtt_connected ? "connected" : "offline");
    }
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "Wi-Fi %.24s (%lu drops)", st->wifi_connected ? st->ssid : "-",
             (unsigned long)st->wifi_reconnects);
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "Heap %luk min %luk", (unsigned long)(esp_get_free_heap_size() / 1024),
             (unsigned long)(esp_get_minimum_free_heap_size() / 1024));
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "I2C errors %lu", (unsigned long)st->i2c_errors);
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "Night %02u-%02u %s", st->settings.night_start, st->settings.night_end,
             !st->settings.night_enabled ? "off" : st->night_active ? "active" : "on");
    info_line(c, 0, row++, buf);

    row = 0;
    if (st->scd30_info_valid) {
        snprintf(buf, sizeof(buf), "SCD30 fw %u.%u", st->scd30_fw_major, st->scd30_fw_minor);
        info_line(c, 1, row++, buf);
        snprintf(buf, sizeof(buf), "Temp offset %.2f C", st->temp_offset_c);
        info_line(c, 1, row++, buf);
        snprintf(buf, sizeof(buf), "Auto-calib %s", st->asc_enabled ? "on" : "off");
        info_line(c, 1, row++, buf);
        snprintf(buf, sizeof(buf), "Altitude %u m", st->altitude_m);
        info_line(c, 1, row++, buf);
    } else {
        info_line(c, 1, row++, st->scd30_status == SENSOR_STATUS_ERROR ? "SCD30 not found" : "SCD30 starting");
        row += 3;
    }
    snprintf(buf, sizeof(buf), "Calib ref %u ppm", st->settings.frc_ref_ppm);
    info_line(c, 1, row++, buf);
    row++;
    snprintf(buf, sizeof(buf), "SPS30 %s", sps30_status_name(st->sps30_status));
    info_line(c, 1, row++, buf);
    if (st->sps30_status != SPS30_STATUS_ABSENT || st->sps30_serial[0]) {
        snprintf(buf, sizeof(buf), "SPS30 fw %u.%u", st->sps30_fw_major, st->sps30_fw_minor);
        info_line(c, 1, row++, buf);
        snprintf(buf, sizeof(buf), "SN %s", st->sps30_serial);
        info_line(c, 1, row++, buf);
    }
}

// ---------------------------------------------------------------------------
// Settings (second diagnostics screen)
// ---------------------------------------------------------------------------

void ui_render_settings(gfx_canvas_t *c, const app_state_t *st)
{
    gfx_clear(c, EPD_COLOR_WHITE);
    ui_draw_header(c, st);
    gfx_draw_vline(c, INFO_COL2_X - 5, BODY_TOP + 2, GFX_HEIGHT - BODY_TOP - 4, EPD_COLOR_BLACK);

    char buf[64];
    int row = 0;
    online_info_t info;
    online_get_info(&info);

    // Left: behaviour, time and weather
    if (st->settings.night_enabled) {
        snprintf(buf, sizeof(buf), "Night %02u-%02u, wake +%u", st->settings.night_start, st->settings.night_end,
                 st->settings.night_wake_rise_ppm);
    } else {
        strlcpy(buf, "Night mode off", sizeof(buf));
    }
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "Dark %s%s", dark_mode_name(st->settings.dark_mode),
             st->settings.dark_mode == DARK_MODE_AUTO ? (st->dark_active ? " (dark now)" : " (light now)") : "");
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "Graph %s, calib %u ppm", graph_scale_name(st->graph_scale), st->settings.frc_ref_ppm);
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "Weather %s", online_weather_source());
    info_line(c, 0, row++, buf);
    if (app_clock_valid((time_t)st->forecast_rx_time)) {
        time_t t = (time_t)st->forecast_rx_time;
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(buf, sizeof(buf), " updated %d.%m. %H:%M", &tm);
    } else {
        strlcpy(buf, " not updated yet", sizeof(buf));
    }
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "Location %s", info.name[0] ? info.name : "?");
    info_line(c, 0, row++, buf);
    if (info.have_coords) {
        snprintf(buf, sizeof(buf), " %.2f, %.2f (%s)", info.lat, info.lon, info.coords_manual ? "config" : "IP");
    } else {
        strlcpy(buf, " unknown", sizeof(buf));
    }
    info_line(c, 0, row++, buf);
    snprintf(buf, sizeof(buf), "Time zone %s", info.tz_auto ? "auto (IP)" : "fixed");
    info_line(c, 0, row++, buf);
    const char *tz = getenv("TZ");
    snprintf(buf, sizeof(buf), " %s", tz ? tz : "UTC0");
    info_line(c, 0, row++, buf);

    // Right: network
    row = 0;
    snprintf(buf, sizeof(buf), "%s.local", CONFIG_AIRMON_HOSTNAME);
    info_line(c, 1, row++, buf);
    snprintf(buf, sizeof(buf), "Wi-Fi %s", st->wifi_connected ? st->ssid : "-");
    info_line(c, 1, row++, buf);
    snprintf(buf, sizeof(buf), "%d network%s set", net_wifi_count(), net_wifi_count() == 1 ? "" : "s");
    info_line(c, 1, row++, buf);
    snprintf(buf, sizeof(buf), "IP %s", st->wifi_connected ? st->ip : "-");
    info_line(c, 1, row++, buf);
    row++;
    if (net_mqtt_host()[0]) {
        snprintf(buf, sizeof(buf), "MQTT %s", net_mqtt_host());
        info_line(c, 1, row++, buf);
        info_line(c, 1, row++, st->mqtt_connected ? "HA connected" : "HA not connected");
    } else {
        info_line(c, 1, row++, "MQTT not configured");
        row++;
    }
    info_line(c, 1, row++, st->web_active ? "Web page on" : st->mqtt_connected ? "Web page off (HA up)" : "Web page off");
    info_line(c, 1, row++, CONFIG_AIRMON_ADMIN_PASSWORD[0] != '\0' ? "Config page: password" : "Config page disabled");
}
