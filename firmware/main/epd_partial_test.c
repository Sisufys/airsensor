#include "epd_partial_test.h"

#include <stdio.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "epd_test";

#define PARTIAL_TEST_STEPS    20
#define PARTIAL_TEST_DELAY_MS 1000

/*
 * What to look for on the panel:
 *  - Counter, progress bar, moving square and checkerboard update in ~0.5 s without the
 *    full-screen flashing.
 *  - The red "RED" box and red underline (drawn at the full refresh) stay fully red while
 *    unchanged (unchanged red is not driven).
 *  - Step 10 checks that the driver refuses a frame that ADDS red (ESP_ERR_NOT_SUPPORTED,
 *    nothing sent to the panel) - logged as OK/FAIL.
 *  - Step 15+: the underline is removed (thin red), step 18+: the box is removed (large red
 *    area) by partial refresh - check how cleanly each clears.
 */
static void draw_frame(gfx_canvas_t *c, int cycle, int step, int64_t last_ms, bool is_full, bool extra_red)
{
    char buf[48];
    gfx_clear(c, EPD_COLOR_WHITE);

    snprintf(buf, sizeof(buf), "PARTIAL REFRESH TEST  cycle %d", cycle);
    gfx_draw_text(c, 3, 2, buf, &g_font_sm_12, EPD_COLOR_BLACK);
    gfx_draw_hline(c, 0, 15, GFX_WIDTH, EPD_COLOR_BLACK);

    // Big step counter
    snprintf(buf, sizeof(buf), "%d", is_full ? 0 : step + 1);
    gfx_draw_text(c, 8, 24, buf, &g_font_co2_38, EPD_COLOR_BLACK);

    // Mode + timing
    gfx_draw_text(c, 70, 22, is_full ? "full refresh (BWR)" : "partial refresh (BW)", &g_font_sm_12, EPD_COLOR_BLACK);
    if (last_ms >= 0) {
        snprintf(buf, sizeof(buf), "last update: %lld ms", (long long)last_ms);
        gfx_draw_text(c, 70, 38, buf, &g_font_sm_12, EPD_COLOR_BLACK);
    }

    // Red content from the full refresh; removed later by partial refreshes
    if (is_full || step < 17) {
        gfx_fill_rect(c, 226, 22, 64, 30, EPD_COLOR_RED);
        gfx_draw_text_centered(c, 258, 30, "RED", &g_font_sm_12, EPD_COLOR_WHITE);
    }
    if (is_full || step < 14) {
        gfx_fill_rect(c, 70, 56, 140, 3, EPD_COLOR_RED);
    }
    if (extra_red) { // red that was not on screen: a partial refresh must refuse this frame
        gfx_fill_rect(c, 200, 92, 20, 20, EPD_COLOR_RED);
    }

    // Progress bar
    int done = is_full ? 0 : (step + 1) * 280 / PARTIAL_TEST_STEPS;
    gfx_draw_rect(c, 8, 70, 280, 12, EPD_COLOR_BLACK);
    gfx_fill_rect(c, 8, 70, done, 12, EPD_COLOR_BLACK);

    // Moving square + checkerboard patch (ghosting check)
    int sx = is_full ? 8 : 8 + step * 13;
    gfx_fill_rect(c, sx, 92, 14, 14, EPD_COLOR_BLACK);
    for (int y = 92; y < 120; y++) {
        for (int x = 230; x < 288; x++) {
            if ((((x / 4) + (y / 4) + (is_full ? 0 : step)) & 1) == 0) {
                gfx_draw_pixel(c, x, y, EPD_COLOR_BLACK);
            }
        }
    }
    gfx_draw_text(c, 8, 114, "Full refresh every 20 steps", &g_font_xs_10, EPD_COLOR_BLACK);
}

void epd_partial_test_run(gfx_canvas_t *canvas)
{
    ESP_LOGW(TAG, "E-paper partial refresh test mode (CONFIG_AIRMON_EPD_PARTIAL_TEST) - sensors/network disabled");
    int64_t last_ms = -1;

    for (int cycle = 1;; cycle++) {
        draw_frame(canvas, cycle, 0, last_ms, true, false);
        int64_t t0 = esp_timer_get_time();
        esp_err_t err = epd_2in9_bwr_display(canvas->epd);
        last_ms = (esp_timer_get_time() - t0) / 1000;
        ESP_LOGI(TAG, "cycle %d: FULL refresh %lld ms (%s)", cycle, (long long)last_ms, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(PARTIAL_TEST_DELAY_MS));

        int64_t total = 0;
        for (int step = 0; step < PARTIAL_TEST_STEPS; step++) {
            if (step == 10) {
                // New red -> the driver must refuse without touching the panel
                draw_frame(canvas, cycle, step, last_ms, false, true);
                err = epd_2in9_bwr_display_partial(canvas->epd);
                ESP_LOGI(TAG, "cycle %d: new-red refusal check: %s (%s)", cycle,
                         err == ESP_ERR_NOT_SUPPORTED ? "OK" : "FAIL", esp_err_to_name(err));
            }
            draw_frame(canvas, cycle, step, last_ms, false, false);
            t0 = esp_timer_get_time();
            err = epd_2in9_bwr_display_partial(canvas->epd);
            last_ms = (esp_timer_get_time() - t0) / 1000;
            total += last_ms;
            ESP_LOGI(TAG, "cycle %d: partial %2d/%d %lld ms (%s)", cycle, step + 1, PARTIAL_TEST_STEPS,
                     (long long)last_ms, esp_err_to_name(err));
            if (err != ESP_OK) {
                break; // a full refresh is needed to recover
            }
            vTaskDelay(pdMS_TO_TICKS(PARTIAL_TEST_DELAY_MS));
        }
        ESP_LOGI(TAG, "cycle %d: average partial refresh %lld ms", cycle, (long long)(total / PARTIAL_TEST_STEPS));
    }
}
