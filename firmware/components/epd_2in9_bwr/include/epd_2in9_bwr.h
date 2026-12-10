#pragma once

#include <stdint.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EPD_2IN9_WIDTH    128
#define EPD_2IN9_HEIGHT   296
#define EPD_2IN9_BUF_SIZE ((EPD_2IN9_WIDTH * EPD_2IN9_HEIGHT) / 8)

typedef enum {
    EPD_COLOR_WHITE = 0,
    EPD_COLOR_BLACK = 1,
    EPD_COLOR_RED   = 2,
} epd_color_t;

typedef struct {
    spi_host_device_t spi_host;
    gpio_num_t busy_io_num;
    gpio_num_t res_io_num;
    gpio_num_t dc_io_num;
    gpio_num_t cs_io_num;
    gpio_num_t scl_io_num;
    gpio_num_t sda_io_num;
    int spi_clock_hz;
} epd_2in9_bwr_config_t;

typedef struct epd_2in9_bwr_dev_s *epd_2in9_bwr_handle_t;

/**
 * @brief Initialize GPIO, SPI bus, and framebuffers for the WeAct 2.9" BWR e-paper display.
 */
esp_err_t epd_2in9_bwr_init(const epd_2in9_bwr_config_t *config, epd_2in9_bwr_handle_t *out_handle);

/**
 * @brief Deinitialize the e-paper driver and free allocated buffers.
 */
esp_err_t epd_2in9_bwr_deinit(epd_2in9_bwr_handle_t handle);

/**
 * @brief Fill both Black/White and Red framebuffers with a uniform color.
 */
void epd_2in9_bwr_clear_buffer(epd_2in9_bwr_handle_t handle, epd_color_t color);

/**
 * @brief Set a pixel in physical display coordinates (x: 0..127, y: 0..295).
 */
void epd_2in9_bwr_set_pixel(epd_2in9_bwr_handle_t handle, int x, int y, epd_color_t color);

#define EPD_TEMP_SENSOR (-1000) // epd_2in9_bwr_set_full_temperature: use the panel's sensor

/**
 * @brief Choose the full refresh waveform by a fixed temperature instead of the panel's sensor.
 *
 * The panel stores one BWR waveform per temperature range; warmer ones are shorter (faster
 * refresh) but may give weaker red or more ghosting. EPD_TEMP_SENSOR (default) = measured.
 */
void epd_2in9_bwr_set_full_temperature(epd_2in9_bwr_handle_t handle, int temp_c);

/**
 * @brief Wake/initialize panel, upload framebuffers, trigger full BWR refresh, and enter deep sleep.
 */
esp_err_t epd_2in9_bwr_display(epd_2in9_bwr_handle_t handle);

/**
 * @brief Fast black/white partial refresh (~0.5 s, no full-screen flashing).
 *
 * Uploads the framebuffers and updates only pixels whose black/white value changed, using a
 * host-loaded waveform (this tri-colour panel has none in OTP). The B/W waveform cannot draw
 * red: new red content needs a full refresh. Red can be removed (pixels that stop being red are
 * driven to black/white), and unchanged red is not driven, so it stays red. Do a full refresh
 * (epd_2in9_bwr_display) regularly to clear ghosting.
 *
 * @return ESP_ERR_NOT_SUPPORTED if the frame contains red pixels not already shown in red
 *         (nothing is sent; do a full refresh), ESP_ERR_INVALID_STATE if no full refresh has been done since init
 *         (or after an error).
 */
esp_err_t epd_2in9_bwr_display_partial(epd_2in9_bwr_handle_t handle);

#ifdef __cplusplus
}
#endif
