#include "sps30.h"

#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sensirion_i2c.h"

static const char *TAG = "sps30";

#define SPS30_CMD_START_MEASUREMENT 0x0010
#define SPS30_CMD_STOP_MEASUREMENT  0x0104
#define SPS30_CMD_DATA_READY        0x0202
#define SPS30_CMD_READ_VALUES       0x0300
#define SPS30_CMD_FAN_CLEANING      0x5607
#define SPS30_CMD_PRODUCT_TYPE      0xD002
#define SPS30_CMD_SERIAL            0xD033
#define SPS30_CMD_FIRMWARE          0xD100
#define SPS30_CMD_RESET             0xD304

#define SPS30_OUTPUT_FLOAT          0x0300
#define SPS30_READ_DELAY_MS         5

struct sps30_dev_s {
    i2c_master_dev_handle_t dev;
};

static esp_err_t read_words(sps30_handle_t h, uint16_t cmd, uint16_t *words, size_t n)
{
    return sensirion_i2c_read_words(h->dev, cmd, SPS30_READ_DELAY_MS, words, n);
}

// Data words hold two ASCII characters each.
static esp_err_t read_string(sps30_handle_t h, uint16_t cmd, size_t n_words, char *out, size_t out_len)
{
    uint16_t w[16];
    if (n_words > 16 || out_len == 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    ESP_RETURN_ON_ERROR(read_words(h, cmd, w, n_words), TAG, "read string 0x%04X failed", cmd);
    size_t n = 0;
    for (size_t i = 0; i < n_words && n + 1 < out_len; i++) {
        char c[2] = {(char)(w[i] >> 8), (char)(w[i] & 0xFF)};
        for (int k = 0; k < 2 && n + 1 < out_len; k++) {
            if (c[k] == '\0') {
                out[n] = '\0';
                return ESP_OK;
            }
            out[n++] = c[k];
        }
    }
    out[n] = '\0';
    return ESP_OK;
}

esp_err_t sps30_init(i2c_master_bus_handle_t bus, uint32_t scl_speed_hz, sps30_handle_t *out_handle)
{
    ESP_RETURN_ON_FALSE(bus && out_handle, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    sps30_handle_t h = calloc(1, sizeof(*h));
    ESP_RETURN_ON_FALSE(h, ESP_ERR_NO_MEM, TAG, "no memory");
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = SPS30_I2C_ADDR,
        .scl_speed_hz = scl_speed_hz ? scl_speed_hz : 50000, // SPS30: max 100 kHz
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &cfg, &h->dev);
    if (err != ESP_OK) {
        free(h);
        return err;
    }
    *out_handle = h;
    return ESP_OK;
}

esp_err_t sps30_probe(sps30_handle_t h)
{
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    char type[12];
    esp_err_t err = read_string(h, SPS30_CMD_PRODUCT_TYPE, 4, type, sizeof(type));
    if (err != ESP_OK) {
        return err;
    }
    return strncmp(type, "0008", 4) == 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t sps30_read_serial(sps30_handle_t h, char *out, size_t out_len)
{
    ESP_RETURN_ON_FALSE(h && out, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    return read_string(h, SPS30_CMD_SERIAL, 16, out, out_len);
}

esp_err_t sps30_get_firmware_version(sps30_handle_t h, uint8_t *major, uint8_t *minor)
{
    ESP_RETURN_ON_FALSE(h && major && minor, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    uint16_t v = 0;
    ESP_RETURN_ON_ERROR(read_words(h, SPS30_CMD_FIRMWARE, &v, 1), TAG, "read firmware failed");
    *major = v >> 8;
    *minor = v & 0xFF;
    return ESP_OK;
}

esp_err_t sps30_start_measurement(sps30_handle_t h)
{
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    uint16_t arg = SPS30_OUTPUT_FLOAT;
    esp_err_t err = sensirion_i2c_cmd_args(h->dev, SPS30_CMD_START_MEASUREMENT, &arg, 1);
    vTaskDelay(pdMS_TO_TICKS(25)); // execution time 20 ms
    return err;
}

esp_err_t sps30_stop_measurement(sps30_handle_t h)
{
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    esp_err_t err = sensirion_i2c_cmd(h->dev, SPS30_CMD_STOP_MEASUREMENT);
    vTaskDelay(pdMS_TO_TICKS(25));
    return err;
}

esp_err_t sps30_get_data_ready(sps30_handle_t h, bool *ready)
{
    ESP_RETURN_ON_FALSE(h && ready, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    uint16_t v = 0;
    esp_err_t err = read_words(h, SPS30_CMD_DATA_READY, &v, 1);
    *ready = (err == ESP_OK) && (v & 0x01);
    return err;
}

esp_err_t sps30_read_measurement(sps30_handle_t h, sps30_measurement_t *out)
{
    ESP_RETURN_ON_FALSE(h && out, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    uint16_t w[20];
    esp_err_t err = read_words(h, SPS30_CMD_READ_VALUES, w, 20);
    if (err != ESP_OK) {
        return err;
    }
    float v[10];
    for (int i = 0; i < 10; i++) {
        v[i] = sensirion_words_to_float(w[2 * i], w[2 * i + 1]);
    }
    out->mc_1p0 = v[0];
    out->mc_2p5 = v[1];
    out->mc_4p0 = v[2];
    out->mc_10p0 = v[3];
    out->nc_0p5 = v[4];
    out->nc_1p0 = v[5];
    out->nc_2p5 = v[6];
    out->nc_4p0 = v[7];
    out->nc_10p0 = v[8];
    out->typical_size_um = v[9];
    return ESP_OK;
}

esp_err_t sps30_start_fan_cleaning(sps30_handle_t h)
{
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    esp_err_t err = sensirion_i2c_cmd(h->dev, SPS30_CMD_FAN_CLEANING);
    vTaskDelay(pdMS_TO_TICKS(5));
    return err;
}

esp_err_t sps30_reset(sps30_handle_t h)
{
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    esp_err_t err = sensirion_i2c_cmd(h->dev, SPS30_CMD_RESET);
    vTaskDelay(pdMS_TO_TICKS(100));
    return err;
}
