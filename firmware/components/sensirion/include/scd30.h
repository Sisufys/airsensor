#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SCD30_I2C_ADDR 0x61

typedef struct {
    i2c_master_bus_handle_t bus; // shared I2C master bus (created by the application)
    uint32_t scl_speed_hz;       // 0 = default 50 kHz
} scd30_config_t;

typedef struct {
    float co2_ppm;
    float temperature_c;
    float humidity_rh;
} scd30_measurement_t;

typedef struct scd30_dev_s *scd30_handle_t;

/**
 * @brief Add the SCD30 to an existing I2C master bus.
 */
esp_err_t scd30_init(const scd30_config_t *config, scd30_handle_t *out_handle);

/**
 * @brief Remove the SCD30 from the bus and free the handle (the bus itself is not deleted).
 */
esp_err_t scd30_deinit(scd30_handle_t handle);

/**
 * @brief Trigger continuous measurement with optional ambient pressure compensation (0 to disable).
 */
esp_err_t scd30_start_continuous_measurement(scd30_handle_t handle, uint16_t pressure_mbar);

/**
 * @brief Stop continuous measurement.
 */
esp_err_t scd30_stop_continuous_measurement(scd30_handle_t handle);

/**
 * @brief Set measurement interval in seconds (2..1800).
 */
esp_err_t scd30_set_measurement_interval(scd30_handle_t handle, uint16_t interval_s);

/**
 * @brief Check if a new measurement is ready in the SCD30 buffer.
 */
esp_err_t scd30_get_data_ready(scd30_handle_t handle, bool *ready);

/**
 * @brief Read CO2 (ppm), temperature (C), and relative humidity (%).
 */
esp_err_t scd30_read_measurement(scd30_handle_t handle, scd30_measurement_t *measurement);

/**
 * @brief Read the stored temperature offset in 0.01 C units (e.g. 200 = 2.00 C).
 */
esp_err_t scd30_get_temperature_offset(scd30_handle_t handle, uint16_t *offset_0_01c);

/**
 * @brief Set the temperature offset in 0.01 C units (stored in SCD30 NVM; compensates both temp and RH).
 */
esp_err_t scd30_set_temperature_offset(scd30_handle_t handle, uint16_t offset_0_01c);

/** Automatic self-calibration (ASC) state; stored in the SCD30. */
esp_err_t scd30_get_asc(scd30_handle_t handle, bool *enabled);
esp_err_t scd30_set_asc(scd30_handle_t handle, bool enabled);

/**
 * Forced recalibration: tell the sensor the current CO2 level (400..2000 ppm). Only valid after
 * the sensor has been measuring for >= 2 min in air at that (stable) level.
 */
esp_err_t scd30_set_frc(scd30_handle_t handle, uint16_t co2_ppm);
/** The last forced recalibration value. */
esp_err_t scd30_get_frc(scd30_handle_t handle, uint16_t *co2_ppm);

/** Altitude compensation in metres above sea level; stored in the SCD30. */
esp_err_t scd30_get_altitude(scd30_handle_t handle, uint16_t *meters);
esp_err_t scd30_set_altitude(scd30_handle_t handle, uint16_t meters);

/** Firmware version (major.minor). */
esp_err_t scd30_get_firmware_version(scd30_handle_t handle, uint8_t *major, uint8_t *minor);

/**
 * @brief Issue a soft reset to the SCD30 sensor.
 */
esp_err_t scd30_soft_reset(scd30_handle_t handle);

#ifdef __cplusplus
}
#endif
