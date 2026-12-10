#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "nvs_flash.h"

#include "app_state.h"
#include "display.h"
#include "epd_2in9_bwr.h"
#include "epd_partial_test.h"
#include "gfx.h"
#include "history.h"
#include "leds.h"
#include "net.h"
#include "sensors.h"
#include "settings.h"
#include "web.h"

static const char *TAG = "air_monitor";

// Shared I2C bus: SCD30 (0x61) and SPS30 (0x69)
// (ESP32-C6-MINI-1 module pins 12/13 -> IO0/IO1)
#define I2C_SDA_GPIO GPIO_NUM_0
#define I2C_SCL_GPIO GPIO_NUM_1

// WeAct 2.9" Red/Black E-Paper SPI + control pins
#define EPD_BUSY_GPIO  GPIO_NUM_23
#define EPD_RES_GPIO   GPIO_NUM_22
#define EPD_DC_GPIO    GPIO_NUM_21
#define EPD_CS_GPIO    GPIO_NUM_20
#define EPD_SCL_GPIO   GPIO_NUM_19
#define EPD_SDA_GPIO   GPIO_NUM_18

// 3 x WS2812B-2020 status LEDs (LED_CTRL, level-shifted to 5 V)
#define LED_CTRL_GPIO  GPIO_NUM_7

void app_main(void)
{
    ESP_LOGI(TAG, "Starting air monitor (SCD30 + SPS30 + WeAct 2.9\" BWR e-paper)");

    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);

    app_state_init();
    leds_start(LED_CTRL_GPIO); // boot effect during the slow e-paper start
    settings_init();
    history_init();
    history_persist_init();

    epd_2in9_bwr_config_t epd_cfg = {
        .spi_host = SPI2_HOST,
        .busy_io_num = EPD_BUSY_GPIO,
        .res_io_num = EPD_RES_GPIO,
        .dc_io_num = EPD_DC_GPIO,
        .cs_io_num = EPD_CS_GPIO,
        .scl_io_num = EPD_SCL_GPIO,
        .sda_io_num = EPD_SDA_GPIO,
        .spi_clock_hz = 4 * 1000 * 1000,
    };
    epd_2in9_bwr_handle_t epd = NULL;
    ESP_ERROR_CHECK(epd_2in9_bwr_init(&epd_cfg, &epd));
#if CONFIG_AIRMON_EPD_FULL_TEMP_C != 0
    epd_2in9_bwr_set_full_temperature(epd, CONFIG_AIRMON_EPD_FULL_TEMP_C); // faster full refresh
#endif

    static gfx_canvas_t canvas;
    gfx_init(&canvas, epd, GFX_ROTATION_90_CCW);

#if CONFIG_AIRMON_EPD_PARTIAL_TEST
    epd_partial_test_run(&canvas); // never returns
#endif

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA_GPIO,
        .scl_io_num = I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t i2c_bus = NULL;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &i2c_bus));

    net_start();
    web_start();
    display_start(&canvas);
    sensors_start(i2c_bus);
    leds_boot_done();
}
