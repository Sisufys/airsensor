#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SPS30_I2C_ADDR 0x69

typedef struct {
    float mc_1p0, mc_2p5, mc_4p0, mc_10p0;          // mass concentration, ug/m3
    float nc_0p5, nc_1p0, nc_2p5, nc_4p0, nc_10p0;  // number concentration, #/cm3
    float typical_size_um;
} sps30_measurement_t;

typedef struct sps30_dev_s *sps30_handle_t;

/** Add the SPS30 to an existing I2C bus (does not talk to the sensor yet). */
esp_err_t sps30_init(i2c_master_bus_handle_t bus, uint32_t scl_speed_hz, sps30_handle_t *out_handle);

/** Check that an SPS30 answers (reads the product type, "00080000"). */
esp_err_t sps30_probe(sps30_handle_t handle);

/** Serial number as a string (up to 32 characters). */
esp_err_t sps30_read_serial(sps30_handle_t handle, char *out, size_t out_len);

esp_err_t sps30_get_firmware_version(sps30_handle_t handle, uint8_t *major, uint8_t *minor);

/** Start measuring (big-endian float output, one new value per second). The fan starts. */
esp_err_t sps30_start_measurement(sps30_handle_t handle);
esp_err_t sps30_stop_measurement(sps30_handle_t handle);

esp_err_t sps30_get_data_ready(sps30_handle_t handle, bool *ready);
esp_err_t sps30_read_measurement(sps30_handle_t handle, sps30_measurement_t *out);

/** Run the fan at full speed for ~10 s to blow out dust (only while measuring). */
esp_err_t sps30_start_fan_cleaning(sps30_handle_t handle);

esp_err_t sps30_reset(sps30_handle_t handle);

#ifdef __cplusplus
}
#endif
