#include "gfx.h"

#include <stddef.h>
#include <stdlib.h>

void gfx_init(gfx_canvas_t *canvas, epd_2in9_bwr_handle_t epd, gfx_rotation_t rotation)
{
    if (!canvas) {
        return;
    }
    canvas->epd = epd;
    canvas->rotation = rotation;
}

static bool s_dark;

void gfx_set_dark(bool dark)
{
    s_dark = dark;
}

// Dark mode: black and white swap places, red stays red
static inline epd_color_t map_color(epd_color_t color)
{
    if (!s_dark || color == EPD_COLOR_RED) {
        return color;
    }
    return color == EPD_COLOR_BLACK ? EPD_COLOR_WHITE : EPD_COLOR_BLACK;
}

void gfx_clear(gfx_canvas_t *canvas, epd_color_t color)
{
    if (!canvas || !canvas->epd) {
        return;
    }
    color = map_color(color);
    epd_2in9_bwr_clear_buffer(canvas->epd, color);
}

void gfx_draw_pixel(gfx_canvas_t *canvas, int x, int y, epd_color_t color)
{
    if (!canvas || !canvas->epd || x < 0 || x >= GFX_WIDTH || y < 0 || y >= GFX_HEIGHT) {
        return;
    }
    color = map_color(color);

    int px = 0;
    int py = 0;
    if (canvas->rotation == GFX_ROTATION_90_CW) {
        px = y;
        py = (EPD_2IN9_HEIGHT - 1) - x;
    } else {
        px = (EPD_2IN9_WIDTH - 1) - y;
        py = x;
    }

    epd_2in9_bwr_set_pixel(canvas->epd, px, py, color);
}

void gfx_draw_hline(gfx_canvas_t *canvas, int x, int y, int w, epd_color_t color)
{
    for (int i = 0; i < w; i++) {
        gfx_draw_pixel(canvas, x + i, y, color);
    }
}

void gfx_draw_vline(gfx_canvas_t *canvas, int x, int y, int h, epd_color_t color)
{
    for (int i = 0; i < h; i++) {
        gfx_draw_pixel(canvas, x, y + i, color);
    }
}

void gfx_draw_rect(gfx_canvas_t *canvas, int x, int y, int w, int h, epd_color_t color)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    gfx_draw_hline(canvas, x, y, w, color);
    gfx_draw_hline(canvas, x, y + h - 1, w, color);
    gfx_draw_vline(canvas, x, y, h, color);
    gfx_draw_vline(canvas, x + w - 1, y, h, color);
}

void gfx_fill_rect(gfx_canvas_t *canvas, int x, int y, int w, int h, epd_color_t color)
{
    for (int row = 0; row < h; row++) {
        gfx_draw_hline(canvas, x, y + row, w, color);
    }
}

static uint16_t next_utf8_codepoint(const char **p_str)
{
    const uint8_t *s = (const uint8_t *)(*p_str);
    if (*s == '\0') {
        return 0;
    }

    if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        uint16_t cp = (uint16_t)(((s[0] & 0x1F) << 6) | (s[1] & 0x3F));
        *p_str += 2;
        return cp;
    }

    uint16_t cp = s[0];
    *p_str += 1;
    return cp;
}

static const gfx_glyph_t *find_glyph(const gfx_font_t *font, uint16_t codepoint)
{
    if (!font || !font->glyphs || font->glyph_count == 0) {
        return NULL;
    }

    int lo = 0;
    int hi = (int)font->glyph_count - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        uint16_t mid_cp = font->glyphs[mid].codepoint;
        if (mid_cp == codepoint) {
            return &font->glyphs[mid];
        }
        if (mid_cp < codepoint) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }

    if (codepoint != '?') {
        return find_glyph(font, '?');
    }
    return NULL;
}

void gfx_draw_text(gfx_canvas_t *canvas, int x, int y, const char *str, const gfx_font_t *font, epd_color_t fg)
{
    if (!canvas || !str || !font) {
        return;
    }

    int cursor_x = x;
    while (*str != '\0') {
        uint16_t cp = next_utf8_codepoint(&str);
        const gfx_glyph_t *g = find_glyph(font, cp);
        if (!g) {
            continue;
        }

        if (g->width > 0 && g->height > 0) {
            int row_bytes = (g->width + 7) / 8;
            const uint8_t *bm = &font->bitmap[g->offset];
            for (int ry = 0; ry < g->height; ry++) {
                const uint8_t *row = &bm[ry * row_bytes];
                int py = y + g->y_offset + ry;
                for (int rx = 0; rx < g->width; rx++) {
                    if (row[rx / 8] & (0x80U >> (rx % 8))) {
                        gfx_draw_pixel(canvas, cursor_x + g->x_offset + rx, py, fg);
                    }
                }
            }
        }

        cursor_x += g->x_advance;
    }
}

int gfx_measure_text_width(const char *str, const gfx_font_t *font)
{
    if (!str || *str == '\0' || !font) {
        return 0;
    }

    int total = 0;
    const gfx_glyph_t *last_g = NULL;
    while (*str != '\0') {
        uint16_t cp = next_utf8_codepoint(&str);
        const gfx_glyph_t *g = find_glyph(font, cp);
        if (g) {
            total += g->x_advance;
            last_g = g;
        }
    }

    if (last_g && last_g->width > 0) {
        total = total - last_g->x_advance + last_g->x_offset + last_g->width;
    }
    return total;
}

void gfx_draw_text_right(gfx_canvas_t *canvas, int right_x, int y, const char *str, const gfx_font_t *font, epd_color_t fg)
{
    gfx_draw_text(canvas, right_x - gfx_measure_text_width(str, font), y, str, font, fg);
}

void gfx_draw_text_centered(gfx_canvas_t *canvas, int center_x, int y, const char *str, const gfx_font_t *font, epd_color_t fg)
{
    gfx_draw_text(canvas, center_x - gfx_measure_text_width(str, font) / 2, y, str, font, fg);
}

void gfx_draw_line(gfx_canvas_t *canvas, int x0, int y0, int x1, int y1, epd_color_t color)
{
    int dx = abs(x1 - x0);
    int dy = -abs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (1) {
        gfx_draw_pixel(canvas, x0, y0, color);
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
