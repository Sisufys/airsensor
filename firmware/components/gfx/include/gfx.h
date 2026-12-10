#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "epd_2in9_bwr.h"
#include "fonts.h"

#ifdef __cplusplus
extern "C" {
#endif

// Logical landscape dimensions (296 x 128)
#define GFX_WIDTH  EPD_2IN9_HEIGHT
#define GFX_HEIGHT EPD_2IN9_WIDTH

typedef enum {
    GFX_ROTATION_90_CW = 0,
    GFX_ROTATION_90_CCW = 1,
} gfx_rotation_t;

typedef struct {
    epd_2in9_bwr_handle_t epd;
    gfx_rotation_t rotation;
} gfx_canvas_t;

void gfx_init(gfx_canvas_t *canvas, epd_2in9_bwr_handle_t epd, gfx_rotation_t rotation);
/** Dark mode: everything drawn afterwards has black and white swapped (red unchanged). */
void gfx_set_dark(bool dark);
void gfx_clear(gfx_canvas_t *canvas, epd_color_t color);
void gfx_draw_pixel(gfx_canvas_t *canvas, int x, int y, epd_color_t color);
void gfx_draw_hline(gfx_canvas_t *canvas, int x, int y, int w, epd_color_t color);
void gfx_draw_vline(gfx_canvas_t *canvas, int x, int y, int h, epd_color_t color);
void gfx_draw_rect(gfx_canvas_t *canvas, int x, int y, int w, int h, epd_color_t color);
void gfx_fill_rect(gfx_canvas_t *canvas, int x, int y, int w, int h, epd_color_t color);
void gfx_draw_text(gfx_canvas_t *canvas, int x, int y, const char *str, const gfx_font_t *font, epd_color_t fg);
int gfx_measure_text_width(const char *str, const gfx_font_t *font);
void gfx_draw_text_right(gfx_canvas_t *canvas, int right_x, int y, const char *str, const gfx_font_t *font, epd_color_t fg);
void gfx_draw_text_centered(gfx_canvas_t *canvas, int center_x, int y, const char *str, const gfx_font_t *font, epd_color_t fg);
void gfx_draw_line(gfx_canvas_t *canvas, int x0, int y0, int x1, int y1, epd_color_t color);

#ifdef __cplusplus
}
#endif
