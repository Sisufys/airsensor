#pragma once

#include "gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start the display task and the BOOT button.
 * BOOT short press: next graph scale (dashboard) / back to the dashboard (other screens).
 * BOOT long press (>= 0.8 s): next screen.
 */
void display_start(gfx_canvas_t *canvas);

#ifdef __cplusplus
}
#endif
