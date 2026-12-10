#include "scd30.h"

#include <stdlib.h>
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sensirion_i2c.h"

static const char *TAG = "scd30";

#define SCD30_CMD_START_CONTINUOUS 0x0010
#define SCD30_CMD_STOP_CONTINUOUS  0x0104
#define SCD30_CMD_SET_INTERVAL     0x4600
#define SCD30_CMD_GET_DATA_READY   0x0202
#define SCD30_CMD_READ_MEASUREMENT 0x0300
#define SCD30_CMD_ASC              0x5306
#define SCD30_CMD_FRC              0x5204
#define SCD30_CMD_TEMP_OFFSET      0x5403
#define SCD30_CMD_ALTITUDE         0x5102
#define SCD30_CMD_FIRMWARE         0xD100
#define SCD30_CMD_SOFT_RESET       0xD304

// SCD30 does not support repeated start: separate write and read with a >= 3 ms gap.
#define SCD30_WRITE_READ_DELAY_MS  5

struct scd30_dev_s {
    i2c_master_dev_handle_t dev_handle;
};

static esp_err_t write_arg(scd30_handle_t handle, uint16_t cmd, uint16_t arg)
{
    return sensirion_i2c_cmd_args(handle->dev_handle, cmd, &arg, 1);
}

static esp_err_t read_words(scd30_handle_t handle, uint16_t cmd, uint16_t *words, size_t n)
{
    esp_err_t err = sensirion_i2c_read_words(handle->dev_handle, cmd, SCD30_WRITE_READ_DELAY_MS, words, n);
    if (err != ESP_OK) {
        ESP_LOGD(TAG, "read 0x%04X failed: %s", cmd, esp_err_to_name(err));
    }
    return err;
}

esp_err_t scd30_init(const scd30_config_t *config, scd30_handle_t *out_handle)
{
    ESP_RETURN_ON_FALSE(config && config->bus && out_handle, ESP_ERR_INVALID_ARG, TAG, "invalid args");

    scd30_handle_t handle = calloc(1, sizeof(struct scd30_dev_s));
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_NO_MEM, TAG, "no memory");

    // SCD30 stretches SCL up to 150 ms; request 200 ms (ESP-IDF clamps to max supported).
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = SCD30_I2C_ADDR,
        .scl_speed_hz = config->scl_speed_hz ? config->scl_speed_hz : 50000,
        .scl_wait_us = 200000,
    };

    esp_err_t err = i2c_master_bus_add_device(config->bus, &dev_cfg, &handle->dev_handle);
    if (err != ESP_OK) {
        free(handle);
        return err;
    }

    *out_handle = handle;
    ESP_LOGI(TAG, "SCD30 added to I2C bus (%" PRIu32 " Hz)", dev_cfg.scl_speed_hz);
    return ESP_OK;
}

esp_err_t scd30_deinit(scd30_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    if (handle->dev_handle) {
        i2c_master_bus_rm_device(handle->dev_handle);
    }
    free(handle);
    return ESP_OK;
}

esp_err_t scd30_start_continuous_measurement(scd30_handle_t handle, uint16_t pressure_mbar)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    return write_arg(handle, SCD30_CMD_START_CONTINUOUS, pressure_mbar);
}

esp_err_t scd30_stop_continuous_measurement(scd30_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    return sensirion_i2c_cmd(handle->dev_handle, SCD30_CMD_STOP_CONTINUOUS);
}

esp_err_t scd30_set_measurement_interval(scd30_handle_t handle, uint16_t interval_s)
{
    ESP_RETURN_ON_FALSE(handle && interval_s >= 2 && interval_s <= 1800,
                        ESP_ERR_INVALID_ARG, TAG, "invalid interval");
    return write_arg(handle, SCD30_CMD_SET_INTERVAL, interval_s);
}

esp_err_t scd30_get_data_ready(scd30_handle_t handle, bool *ready)
{
    ESP_RETURN_ON_FALSE(handle && ready, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    uint16_t status = 0;
    ESP_RETURN_ON_ERROR(read_words(handle, SCD30_CMD_GET_DATA_READY, &status, 1), TAG, "get data ready failed");
    *ready = (status == 1);
    return ESP_OK;
}

esp_err_t scd30_read_measurement(scd30_handle_t handle, scd30_measurement_t *measurement)
{
    ESP_RETURN_ON_FALSE(handle && measurement, ESP_ERR_INVALID_ARG, TAG, "invalid args");

    uint16_t w[6] = {0};
    ESP_RETURN_ON_ERROR(read_words(handle, SCD30_CMD_READ_MEASUREMENT, w, 6), TAG, "read measurement failed");

    measurement->co2_ppm = sensirion_words_to_float(w[0], w[1]);
    measurement->temperature_c = sensirion_words_to_float(w[2], w[3]);
    measurement->humidity_rh = sensirion_words_to_float(w[4], w[5]);
    return ESP_OK;
}

esp_err_t scd30_get_temperature_offset(scd30_handle_t handle, uint16_t *offset_0_01c)
{
    ESP_RETURN_ON_FALSE(handle && offset_0_01c, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    return read_words(handle, SCD30_CMD_TEMP_OFFSET, offset_0_01c, 1);
}

esp_err_t scd30_set_temperature_offset(scd30_handle_t handle, uint16_t offset_0_01c)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    return write_arg(handle, SCD30_CMD_TEMP_OFFSET, offset_0_01c);
}

esp_err_t scd30_get_asc(scd30_handle_t handle, bool *enabled)
{
    ESP_RETURN_ON_FALSE(handle && enabled, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    uint16_t v = 0;
    ESP_RETURN_ON_ERROR(read_words(handle, SCD30_CMD_ASC, &v, 1), TAG, "get ASC failed");
    *enabled = (v == 1);
    return ESP_OK;
}

esp_err_t scd30_set_asc(scd30_handle_t handle, bool enabled)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    return write_arg(handle, SCD30_CMD_ASC, enabled ? 1 : 0);
}

esp_err_t scd30_set_frc(scd30_handle_t handle, uint16_t co2_ppm)
{
    ESP_RETURN_ON_FALSE(handle && co2_ppm >= 400 && co2_ppm <= 2000, ESP_ERR_INVALID_ARG, TAG, "invalid FRC value");
    return write_arg(handle, SCD30_CMD_FRC, co2_ppm);
}

esp_err_t scd30_get_frc(scd30_handle_t handle, uint16_t *co2_ppm)
{
    ESP_RETURN_ON_FALSE(handle && co2_ppm, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    return read_words(handle, SCD30_CMD_FRC, co2_ppm, 1);
}

esp_err_t scd30_get_altitude(scd30_handle_t handle, uint16_t *meters)
{
    ESP_RETURN_ON_FALSE(handle && meters, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    return read_words(handle, SCD30_CMD_ALTITUDE, meters, 1);
}

esp_err_t scd30_set_altitude(scd30_handle_t handle, uint16_t meters)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    return write_arg(handle, SCD30_CMD_ALTITUDE, meters);
}

esp_err_t scd30_get_firmware_version(scd30_handle_t handle, uint8_t *major, uint8_t *minor)
{
    ESP_RETURN_ON_FALSE(handle && major && minor, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    uint16_t v = 0;
    ESP_RETURN_ON_ERROR(read_words(handle, SCD30_CMD_FIRMWARE, &v, 1), TAG, "get firmware failed");
    *major = v >> 8;
    *minor = v & 0xFF;
    return ESP_OK;
}

esp_err_t scd30_soft_reset(scd30_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    esp_err_t err = sensirion_i2c_cmd(handle->dev_handle, SCD30_CMD_SOFT_RESET);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return err;
}
