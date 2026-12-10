#include "sensirion_i2c.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SENSIRION_I2C_TIMEOUT_MS 1000

esp_err_t sensirion_i2c_cmd(i2c_master_dev_handle_t dev, uint16_t cmd)
{
    uint8_t buf[2] = {(uint8_t)(cmd >> 8), (uint8_t)(cmd & 0xFF)};
    return i2c_master_transmit(dev, buf, sizeof(buf), SENSIRION_I2C_TIMEOUT_MS);
}

esp_err_t sensirion_i2c_cmd_args(i2c_master_dev_handle_t dev, uint16_t cmd, const uint16_t *args, size_t n_args)
{
    uint8_t buf[2 + 4 * 3];
    if (n_args > 4) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t n = 0;
    buf[n++] = (uint8_t)(cmd >> 8);
    buf[n++] = (uint8_t)(cmd & 0xFF);
    for (size_t i = 0; i < n_args; i++) {
        buf[n++] = (uint8_t)(args[i] >> 8);
        buf[n++] = (uint8_t)(args[i] & 0xFF);
        buf[n] = sensirion_crc8(&buf[n - 2], 2);
        n++;
    }
    return i2c_master_transmit(dev, buf, n, SENSIRION_I2C_TIMEOUT_MS);
}

esp_err_t sensirion_i2c_read_words(i2c_master_dev_handle_t dev, uint16_t cmd, uint32_t delay_ms,
                                   uint16_t *words, size_t n_words)
{
    uint8_t rx[30 * 3];
    size_t rx_len = n_words * 3;
    if (rx_len > sizeof(rx)) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t err = sensirion_i2c_cmd(dev, cmd);
    if (err != ESP_OK) {
        return err;
    }
    if (delay_ms) {
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
    err = i2c_master_receive(dev, rx, rx_len, SENSIRION_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }
    for (size_t i = 0; i < n_words; i++) {
        const uint8_t *chunk = &rx[i * 3];
        if (chunk[2] != sensirion_crc8(chunk, 2)) {
            return ESP_ERR_INVALID_CRC;
        }
        words[i] = ((uint16_t)chunk[0] << 8) | chunk[1];
    }
    return ESP_OK;
}

float sensirion_words_to_float(uint16_t msw, uint16_t lsw)
{
    uint32_t raw = ((uint32_t)msw << 16) | lsw;
    float value;
    memcpy(&value, &raw, sizeof(value));
    return value;
}
