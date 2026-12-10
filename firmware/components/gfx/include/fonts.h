#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t codepoint;
    uint8_t width;
    uint8_t height;
    int8_t x_offset;
    int8_t y_offset;
    uint8_t x_advance;
    uint32_t offset;
} gfx_glyph_t;

typedef struct {
    uint8_t line_height;
    uint16_t glyph_count;
    const gfx_glyph_t *glyphs;
    const uint8_t *bitmap;
} gfx_font_t;

extern const gfx_font_t g_font_xs_10;
extern const gfx_font_t g_font_sm_12;
extern const gfx_font_t g_font_cell_20;
extern const gfx_font_t g_font_co2_38;
extern const gfx_font_t g_font_pm_28;
extern const gfx_font_t g_font_co2_54;

#ifdef __cplusplus
}
#endif
