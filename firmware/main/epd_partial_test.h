#pragma once

#include "gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Endless e-paper partial refresh test (enabled with CONFIG_AIRMON_EPD_PARTIAL_TEST).
 * Each cycle: one full refresh, then PARTIAL_TEST_STEPS black/white partial refreshes.
 * Logs the duration of every refresh. Never returns.
 */
void epd_partial_test_run(gfx_canvas_t *canvas);

#ifdef __cplusplus
}
#endif
