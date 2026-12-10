#include "epd_2in9_bwr.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "epd_2in9_bwr";

#define EPD_BUSY_TIMEOUT_MS 30000

// SSD1680 / GDEM029C90 command definitions
#define SSD1680_CMD_DRIVER_OUTPUT_CTRL   0x01
#define SSD1680_CMD_DEEP_SLEEP_MODE      0x10
#define SSD1680_CMD_DATA_ENTRY_MODE      0x11
#define SSD1680_CMD_SW_RESET             0x12
#define SSD1680_CMD_TEMP_SENSOR_CTRL     0x18
#define SSD1680_CMD_WRITE_TEMP_REG       0x1A
#define SSD1680_CMD_MASTER_ACTIVATION    0x20
#define SSD1680_CMD_DISPLAY_UPDATE_CTRL1 0x21
#define SSD1680_CMD_DISPLAY_UPDATE_CTRL2 0x22
#define SSD1680_CMD_WRITE_RAM_BW         0x24
#define SSD1680_CMD_WRITE_RAM_RED        0x26
#define SSD1680_CMD_BORDER_WAVEFORM      0x3C
#define SSD1680_CMD_SET_RAM_X_RANGE      0x44
#define SSD1680_CMD_SET_RAM_Y_RANGE      0x45
#define SSD1680_CMD_SET_RAM_X_COUNTER    0x4E
#define SSD1680_CMD_SET_RAM_Y_COUNTER    0x4F
#define SSD1680_CMD_GATE_VOLTAGE         0x03
#define SSD1680_CMD_SOURCE_VOLTAGE       0x04
#define SSD1680_CMD_WRITE_VCOM           0x2C
#define SSD1680_CMD_WRITE_LUT            0x32
#define SSD1680_CMD_DISPLAY_OPTION       0x37
#define SSD1680_CMD_END_OPTION           0x3F

#define EPD_PARTIAL_BUSY_TIMEOUT_MS 5000

/*
 * Black/white partial ("fast") refresh waveform for SSD1680 2.9" panels
 * (from Waveshare's EPD_2in9_V2 driver, WF_PARTIAL_2IN9; MIT-style license, see THIRD_PARTY_NOTICES.md).
 * Bytes 0..152: LUT (command 0x32); 153: EOPT (0x3F); 154: gate voltage (0x03);
 * 155..157: VSH1/VSH2/VSL (0x04); 158: VCOM (0x2C).
 *
 * This panel (tri-colour GDEM029C90-class) has no partial waveform in its OTP, so it is
 * loaded from the host. In display mode 2 the controller uses RAM 0x26 as the "previous"
 * image and drives only the pixels whose black/white value changes.
 */
/*
 * (*) Changed from Waveshare's table, where LUT3 was 0x00, 0x80 (a 1-frame VSL "touch-up" for
 * pixels that stay white). Red pixels kept on screen are white in the B/W image, so that pulse
 * hit them on every partial refresh and the red faded out within ~10 updates. With no drive,
 * unchanged pixels (including red ones) are left alone; full refreshes clean up white ghosting.
 */
static const uint8_t s_lut_partial[159] = {
    0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x80, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x40, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // LUT3 white->white: no drive (*)
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x00, 0x00, 0x00,
    0x22, 0x17, 0x41, 0xB0, 0x32, 0x36,
};

struct epd_2in9_bwr_dev_s {
    epd_2in9_bwr_config_t cfg;
    spi_device_handle_t spi;
    uint8_t *bw_buf;
    uint8_t *red_buf;
    // Partial refresh state (panel RAM layout, 1 bit per pixel)
    uint8_t *shown_bw;   // black/white image believed to be on the panel (1 = white)
    uint8_t *red_shown;  // pixels still showing red from the last full refresh (1 = red)
    uint8_t *new_buf;    // partial frame: new image (RAM 0x24)
    uint8_t *old_buf;    // partial frame: previous image (RAM 0x26)
    bool has_full;       // a full refresh has been done (partial needs a known base)
    int full_temp_c;     // full refresh waveform for this temperature; EPD_TEMP_SENSOR = measured
};

static esp_err_t epd_spi_write(epd_2in9_bwr_handle_t handle, const uint8_t *data, size_t len, bool is_data)
{
    if (len == 0) {
        return ESP_OK;
    }

    gpio_set_level(handle->cfg.dc_io_num, is_data ? 1 : 0);
    gpio_set_level(handle->cfg.cs_io_num, 0);

    spi_transaction_t trans = {
        .length = len * 8,
        .tx_buffer = data,
    };

    esp_err_t err = (len <= 64)
                        ? spi_device_polling_transmit(handle->spi, &trans)
                        : spi_device_transmit(handle->spi, &trans);

    gpio_set_level(handle->cfg.cs_io_num, 1);
    return err;
}

static esp_err_t epd_send_cmd(epd_2in9_bwr_handle_t handle, uint8_t cmd)
{
    return epd_spi_write(handle, &cmd, 1, false);
}

static esp_err_t epd_send_data(epd_2in9_bwr_handle_t handle, const uint8_t *data, size_t len)
{
    return epd_spi_write(handle, data, len, true);
}

static esp_err_t epd_send_cmd_data(epd_2in9_bwr_handle_t handle, uint8_t cmd, const uint8_t *data, size_t len)
{
    ESP_RETURN_ON_ERROR(epd_send_cmd(handle, cmd), TAG, "cmd 0x%02X failed", cmd);
    return epd_send_data(handle, data, len);
}

static esp_err_t epd_wait_busy(epd_2in9_bwr_handle_t handle, uint32_t timeout_ms)
{
    int64_t deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (gpio_get_level(handle->cfg.busy_io_num) == 1) {
        if (esp_timer_get_time() >= deadline_us) {
            ESP_LOGE(TAG, "EPD BUSY timeout after %" PRIu32 " ms", timeout_ms);
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ESP_OK;
}

static esp_err_t epd_hw_reset(epd_2in9_bwr_handle_t handle)
{
    gpio_set_level(handle->cfg.res_io_num, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(handle->cfg.res_io_num, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(handle->cfg.res_io_num, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    return epd_wait_busy(handle, 5000);
}

static esp_err_t epd_set_ram_window_full(epd_2in9_bwr_handle_t handle)
{
    const uint8_t x_range[2] = {0x00, (EPD_2IN9_WIDTH / 8) - 1};
    const uint8_t y_range[4] = {
        0x00,
        0x00,
        (uint8_t)((EPD_2IN9_HEIGHT - 1) & 0xFF),
        (uint8_t)(((EPD_2IN9_HEIGHT - 1) >> 8) & 0xFF),
    };
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_SET_RAM_X_RANGE, x_range, sizeof(x_range)),
                        TAG, "set RAM X range failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_SET_RAM_Y_RANGE, y_range, sizeof(y_range)),
                        TAG, "set RAM Y range failed");
    return ESP_OK;
}

static esp_err_t epd_reset_ram_cursor(epd_2in9_bwr_handle_t handle)
{
    const uint8_t x_cnt[1] = {0x00};
    const uint8_t y_cnt[2] = {0x00, 0x00};
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_SET_RAM_X_COUNTER, x_cnt, sizeof(x_cnt)),
                        TAG, "set RAM X counter failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_SET_RAM_Y_COUNTER, y_cnt, sizeof(y_cnt)),
                        TAG, "set RAM Y counter failed");
    return ESP_OK;
}

static esp_err_t epd_init_panel(epd_2in9_bwr_handle_t handle)
{
    ESP_RETURN_ON_ERROR(epd_hw_reset(handle), TAG, "HW reset failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd(handle, SSD1680_CMD_SW_RESET), TAG, "SW reset failed");
    ESP_RETURN_ON_ERROR(epd_wait_busy(handle, 5000), TAG, "busy wait after SW reset failed");

    const uint8_t drv_out[3] = {
        (uint8_t)((EPD_2IN9_HEIGHT - 1) & 0xFF),
        (uint8_t)(((EPD_2IN9_HEIGHT - 1) >> 8) & 0xFF),
        0x00,
    };
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_DRIVER_OUTPUT_CTRL, drv_out, sizeof(drv_out)),
                        TAG, "driver output ctrl failed");

    const uint8_t entry_mode[1] = {0x03}; // X+, Y+
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_DATA_ENTRY_MODE, entry_mode, sizeof(entry_mode)),
                        TAG, "data entry mode failed");

    ESP_RETURN_ON_ERROR(epd_set_ram_window_full(handle), TAG, "RAM window failed");

    const uint8_t border[1] = {0x05};
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_BORDER_WAVEFORM, border, sizeof(border)),
                        TAG, "border waveform failed");

    const uint8_t update_ctrl1[2] = {0x00, 0x80};
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_DISPLAY_UPDATE_CTRL1, update_ctrl1, sizeof(update_ctrl1)),
                        TAG, "display update ctrl1 failed");

    const uint8_t temp_ctrl[1] = {0x80}; // Internal temperature sensor
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_TEMP_SENSOR_CTRL, temp_ctrl, sizeof(temp_ctrl)),
                        TAG, "temp sensor ctrl failed");

    ESP_RETURN_ON_ERROR(epd_reset_ram_cursor(handle), TAG, "reset RAM cursor failed");
    return epd_wait_busy(handle, 5000);
}

static esp_err_t epd_deep_sleep(epd_2in9_bwr_handle_t handle)
{
    const uint8_t sleep_mode[1] = {0x01};
    return epd_send_cmd_data(handle, SSD1680_CMD_DEEP_SLEEP_MODE, sleep_mode, sizeof(sleep_mode));
}

static void epd_free_buffers(epd_2in9_bwr_handle_t handle)
{
    free(handle->bw_buf);
    free(handle->red_buf);
    free(handle->new_buf);
    free(handle->old_buf);
    free(handle->shown_bw);
    free(handle->red_shown);
}

esp_err_t epd_2in9_bwr_init(const epd_2in9_bwr_config_t *config, epd_2in9_bwr_handle_t *out_handle)
{
    ESP_RETURN_ON_FALSE(config && out_handle, ESP_ERR_INVALID_ARG, TAG, "invalid args");

    epd_2in9_bwr_handle_t handle = calloc(1, sizeof(struct epd_2in9_bwr_dev_s));
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_NO_MEM, TAG, "no memory");
    handle->cfg = *config;

    handle->bw_buf = heap_caps_malloc(EPD_2IN9_BUF_SIZE, MALLOC_CAP_DMA);
    handle->red_buf = heap_caps_malloc(EPD_2IN9_BUF_SIZE, MALLOC_CAP_DMA);
    handle->new_buf = heap_caps_malloc(EPD_2IN9_BUF_SIZE, MALLOC_CAP_DMA);
    handle->old_buf = heap_caps_malloc(EPD_2IN9_BUF_SIZE, MALLOC_CAP_DMA);
    handle->shown_bw = malloc(EPD_2IN9_BUF_SIZE);
    handle->red_shown = malloc(EPD_2IN9_BUF_SIZE);
    if (!handle->bw_buf || !handle->red_buf || !handle->new_buf || !handle->old_buf ||
        !handle->shown_bw || !handle->red_shown) {
        epd_free_buffers(handle);
        free(handle);
        return ESP_ERR_NO_MEM;
    }

    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << config->res_io_num) |
                        (1ULL << config->dc_io_num) |
                        (1ULL << config->cs_io_num),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&out_cfg);
    if (err != ESP_OK) {
        goto fail_mem;
    }

    gpio_set_level(config->cs_io_num, 1);
    gpio_set_level(config->dc_io_num, 1);
    gpio_set_level(config->res_io_num, 1);

    gpio_config_t in_cfg = {
        .pin_bit_mask = (1ULL << config->busy_io_num),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&in_cfg);
    if (err != ESP_OK) {
        goto fail_mem;
    }

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = config->sda_io_num,
        .miso_io_num = -1,
        .sclk_io_num = config->scl_io_num,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = EPD_2IN9_BUF_SIZE + 16,
    };
    err = spi_bus_initialize(config->spi_host, &bus_cfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        goto fail_mem;
    }

    spi_device_interface_config_t dev_cfg = {
        .clock_speed_hz = config->spi_clock_hz > 0 ? config->spi_clock_hz : (4 * 1000 * 1000),
        .mode = 0,
        .spics_io_num = -1, // CS managed explicitly for command/data framing
        .queue_size = 4,
    };
    err = spi_bus_add_device(config->spi_host, &dev_cfg, &handle->spi);
    if (err != ESP_OK) {
        spi_bus_free(config->spi_host);
        goto fail_mem;
    }

    epd_2in9_bwr_clear_buffer(handle, EPD_COLOR_WHITE);
    handle->full_temp_c = EPD_TEMP_SENSOR;
    *out_handle = handle;
    ESP_LOGI(TAG, "EPD 2.9\" BWR initialized (BUSY=%d RES=%d DC=%d CS=%d SCL=%d SDA=%d)",
             config->busy_io_num, config->res_io_num, config->dc_io_num,
             config->cs_io_num, config->scl_io_num, config->sda_io_num);
    return ESP_OK;

fail_mem:
    epd_free_buffers(handle);
    free(handle);
    return err;
}

esp_err_t epd_2in9_bwr_deinit(epd_2in9_bwr_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    if (handle->spi) {
        spi_bus_remove_device(handle->spi);
        spi_bus_free(handle->cfg.spi_host);
    }
    epd_free_buffers(handle);
    free(handle);
    return ESP_OK;
}

void epd_2in9_bwr_clear_buffer(epd_2in9_bwr_handle_t handle, epd_color_t color)
{
    if (!handle) {
        return;
    }

    uint8_t bw_fill = (color == EPD_COLOR_BLACK) ? 0x00 : 0xFF;
    uint8_t red_fill = (color == EPD_COLOR_RED) ? 0xFF : 0x00;

    memset(handle->bw_buf, bw_fill, EPD_2IN9_BUF_SIZE);
    memset(handle->red_buf, red_fill, EPD_2IN9_BUF_SIZE);
}

void epd_2in9_bwr_set_pixel(epd_2in9_bwr_handle_t handle, int x, int y, epd_color_t color)
{
    if (!handle || x < 0 || x >= EPD_2IN9_WIDTH || y < 0 || y >= EPD_2IN9_HEIGHT) {
        return;
    }

    size_t byte_idx = (size_t)y * (EPD_2IN9_WIDTH / 8) + (size_t)(x / 8);
    uint8_t bit_mask = (uint8_t)(0x80U >> (x % 8));

    switch (color) {
    case EPD_COLOR_BLACK:
        handle->bw_buf[byte_idx] &= (uint8_t)(~bit_mask);
        handle->red_buf[byte_idx] &= (uint8_t)(~bit_mask);
        break;
    case EPD_COLOR_RED:
        handle->bw_buf[byte_idx] |= bit_mask;
        handle->red_buf[byte_idx] |= bit_mask;
        break;
    case EPD_COLOR_WHITE:
    default:
        handle->bw_buf[byte_idx] |= bit_mask;
        handle->red_buf[byte_idx] &= (uint8_t)(~bit_mask);
        break;
    }
}

void epd_2in9_bwr_set_full_temperature(epd_2in9_bwr_handle_t handle, int temp_c)
{
    if (handle) {
        handle->full_temp_c = temp_c;
    }
}

esp_err_t epd_2in9_bwr_display(epd_2in9_bwr_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");

    ESP_RETURN_ON_ERROR(epd_init_panel(handle), TAG, "panel init failed");

    // The waveform comes from the panel's OTP, chosen by temperature: warmer = shorter. With a
    // fixed temperature, write it to the temperature register and load the LUT for it now
    // (clock on, load LUT, clock off), so the update below does not re-read the sensor.
    uint8_t update = 0xF7; // clock + analog on, load temperature + LUT, display, power off
    if (handle->full_temp_c != EPD_TEMP_SENSOR) {
        int t = handle->full_temp_c < -40 ? -40 : (handle->full_temp_c > 100 ? 100 : handle->full_temp_c);
        const uint8_t temp[2] = {(uint8_t)(int8_t)t, 0x00}; // 12-bit value, 1/16 C, MSB first
        ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_WRITE_TEMP_REG, temp, sizeof(temp)),
                            TAG, "temperature write failed");
        const uint8_t load_lut[1] = {0x91};
        ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_DISPLAY_UPDATE_CTRL2, load_lut, 1),
                            TAG, "LUT load ctrl2 failed");
        ESP_RETURN_ON_ERROR(epd_send_cmd(handle, SSD1680_CMD_MASTER_ACTIVATION), TAG, "LUT load failed");
        ESP_RETURN_ON_ERROR(epd_wait_busy(handle, 5000), TAG, "busy after LUT load");
        update = 0xC7; // clock + analog on, display with the loaded LUT, power off
    }

    ESP_RETURN_ON_ERROR(epd_reset_ram_cursor(handle), TAG, "cursor reset BW failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_WRITE_RAM_BW, handle->bw_buf, EPD_2IN9_BUF_SIZE),
                        TAG, "write BW RAM failed");

    ESP_RETURN_ON_ERROR(epd_reset_ram_cursor(handle), TAG, "cursor reset RED failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_WRITE_RAM_RED, handle->red_buf, EPD_2IN9_BUF_SIZE),
                        TAG, "write RED RAM failed");

    const uint8_t update_seq[1] = {update};
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_DISPLAY_UPDATE_CTRL2, update_seq, sizeof(update_seq)),
                        TAG, "update ctrl2 failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd(handle, SSD1680_CMD_MASTER_ACTIVATION),
                        TAG, "master activation failed");

    esp_err_t err = epd_wait_busy(handle, EPD_BUSY_TIMEOUT_MS);
    esp_err_t sleep_err = epd_deep_sleep(handle);
    if (err == ESP_OK) {
        memcpy(handle->shown_bw, handle->bw_buf, EPD_2IN9_BUF_SIZE);
        memcpy(handle->red_shown, handle->red_buf, EPD_2IN9_BUF_SIZE);
        handle->has_full = true;
    } else {
        handle->has_full = false;
    }
    return (err != ESP_OK) ? err : sleep_err;
}

static esp_err_t epd_load_partial_lut(epd_2in9_bwr_handle_t handle)
{
    const uint8_t *lut = s_lut_partial;
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_WRITE_LUT, lut, 153), TAG, "LUT write failed");
    ESP_RETURN_ON_ERROR(epd_wait_busy(handle, 1000), TAG, "busy after LUT");
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_END_OPTION, &lut[153], 1), TAG, "EOPT failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_GATE_VOLTAGE, &lut[154], 1), TAG, "VGH failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_SOURCE_VOLTAGE, &lut[155], 3), TAG, "VSH/VSL failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_WRITE_VCOM, &lut[158], 1), TAG, "VCOM failed");
    return ESP_OK;
}

// One partial update: RAM 0x24 = new_buf, RAM 0x26 = old_buf. Updates the "shown" state on success.
static esp_err_t epd_partial_pass(epd_2in9_bwr_handle_t handle)
{
    ESP_RETURN_ON_ERROR(epd_init_panel(handle), TAG, "panel init failed");
    ESP_RETURN_ON_ERROR(epd_load_partial_lut(handle), TAG, "partial LUT failed");

    const uint8_t option[10] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00};
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_DISPLAY_OPTION, option, sizeof(option)),
                        TAG, "display option failed");
    const uint8_t border[1] = {0x80};
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_BORDER_WAVEFORM, border, sizeof(border)),
                        TAG, "border failed");

    const uint8_t power_on[1] = {0xC0}; // enable clock + analog
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_DISPLAY_UPDATE_CTRL2, power_on, 1), TAG, "ctrl2 failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd(handle, SSD1680_CMD_MASTER_ACTIVATION), TAG, "activation failed");
    ESP_RETURN_ON_ERROR(epd_wait_busy(handle, EPD_PARTIAL_BUSY_TIMEOUT_MS), TAG, "power on busy");

    ESP_RETURN_ON_ERROR(epd_reset_ram_cursor(handle), TAG, "cursor reset failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_WRITE_RAM_BW, handle->new_buf, EPD_2IN9_BUF_SIZE),
                        TAG, "write new image failed");
    ESP_RETURN_ON_ERROR(epd_reset_ram_cursor(handle), TAG, "cursor reset failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_WRITE_RAM_RED, handle->old_buf, EPD_2IN9_BUF_SIZE),
                        TAG, "write old image failed");

    const uint8_t update_seq[1] = {0x0F}; // display mode 2 (register LUT), then power off
    ESP_RETURN_ON_ERROR(epd_send_cmd_data(handle, SSD1680_CMD_DISPLAY_UPDATE_CTRL2, update_seq, 1), TAG, "ctrl2 failed");
    ESP_RETURN_ON_ERROR(epd_send_cmd(handle, SSD1680_CMD_MASTER_ACTIVATION), TAG, "activation failed");

    esp_err_t err = epd_wait_busy(handle, EPD_PARTIAL_BUSY_TIMEOUT_MS);
    esp_err_t sleep_err = epd_deep_sleep(handle);
    if (err == ESP_OK) {
        memcpy(handle->shown_bw, handle->new_buf, EPD_2IN9_BUF_SIZE);
        memcpy(handle->red_shown, handle->red_buf, EPD_2IN9_BUF_SIZE); // red only removed, never added
    } else {
        handle->has_full = false; // panel state unknown: require a full refresh
    }
    return (err != ESP_OK) ? err : sleep_err;
}

esp_err_t epd_2in9_bwr_display_partial(epd_2in9_bwr_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    ESP_RETURN_ON_FALSE(handle->has_full, ESP_ERR_INVALID_STATE, TAG, "partial refresh needs a full refresh first");

    /*
     * The B/W waveform cannot draw red, so new red content needs a full refresh. Removing red
     * works when the pixel becomes white: it gets old = black, so it is actively driven to white
     * (thin red features clear in one update; large solid areas may need more).
     * Red that stays red is white -> white in the B/W image, which gets no drive, so it stays.
     *
     * Red that becomes black (dark mode: the background is black) is NOT cleared by the
     * white -> black drive: the red particles stay on top until the next full refresh. Those
     * pixels are first driven to white (as above) and then to black in a second, normal pass.
     */
    bool red_to_black = false;
    for (size_t i = 0; i < EPD_2IN9_BUF_SIZE; i++) {
        if (handle->red_buf[i] & (uint8_t)~handle->red_shown[i]) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (handle->red_shown[i] & (uint8_t)~handle->red_buf[i] & (uint8_t)~handle->bw_buf[i]) {
            red_to_black = true;
        }
    }

    if (red_to_black) {
        // Pass 1: every pixel that loses its red goes to white; the rest goes to its final value.
        for (size_t i = 0; i < EPD_2IN9_BUF_SIZE; i++) {
            uint8_t clear_red = handle->red_shown[i] & (uint8_t)~handle->red_buf[i];
            handle->new_buf[i] = handle->bw_buf[i] | clear_red;
            handle->old_buf[i] = handle->shown_bw[i] & (uint8_t)~clear_red; // old = black: drive to white
        }
        ESP_RETURN_ON_ERROR(epd_partial_pass(handle), TAG, "red clearing pass failed");
        // red_shown now equals red_buf, so pass 2 below is a plain B/W update (white -> black).
    }

    for (size_t i = 0; i < EPD_2IN9_BUF_SIZE; i++) {
        uint8_t new_px = handle->bw_buf[i];
        uint8_t clear_red = handle->red_shown[i] & (uint8_t)~handle->red_buf[i];
        handle->new_buf[i] = new_px;
        handle->old_buf[i] = (handle->shown_bw[i] & (uint8_t)~clear_red) | ((uint8_t)~new_px & clear_red);
    }
    return epd_partial_pass(handle);
}
