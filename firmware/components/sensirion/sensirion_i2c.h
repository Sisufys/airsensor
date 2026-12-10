#pragma once

#include <stddef.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Shared helpers for Sensirion I2C sensors (SCD30, SPS30): 16-bit commands, 16-bit data words
// each followed by a CRC-8 (poly 0x31, init 0xFF).

static inline uint8_t sensirion_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

/** Send a command without arguments. */
esp_err_t sensirion_i2c_cmd(i2c_master_dev_handle_t dev, uint16_t cmd);

/** Send a command followed by n_args 16-bit argument words (each with CRC); n_args <= 4. */
esp_err_t sensirion_i2c_cmd_args(i2c_master_dev_handle_t dev, uint16_t cmd, const uint16_t *args, size_t n_args);

/**
 * Send a command, wait delay_ms, then read n_words data words and check their CRCs.
 * (No repeated start: the SCD30 does not support it.) n_words <= 30.
 */
esp_err_t sensirion_i2c_read_words(i2c_master_dev_handle_t dev, uint16_t cmd, uint32_t delay_ms,
                                   uint16_t *words, size_t n_words);

/** Two data words (most significant first) as an IEEE-754 float. */
float sensirion_words_to_float(uint16_t msw, uint16_t lsw);

#ifdef __cplusplus
}
#endif
