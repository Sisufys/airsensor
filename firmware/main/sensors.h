#pragma once

#include <stdbool.h>
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SENSOR_CMD_SET_ASC,         // value: 0/1
    SENSOR_CMD_CALIBRATE,       // forced recalibration to settings.frc_ref_ppm
    SENSOR_CMD_SET_TEMP_OFFSET, // value: 0.01 C
    SENSOR_CMD_SET_ALTITUDE,    // value: metres
    SENSOR_CMD_FAN_CLEAN,       // SPS30 fan cleaning
} sensor_cmd_type_t;

/** Start the sensor task (SCD30 + SPS30 on the shared bus). */
void sensors_start(i2c_master_bus_handle_t bus);

/** Queue a command for the sensor task (the only task that talks to I2C). False if the queue is full. */
bool sensors_send_cmd(sensor_cmd_type_t type, int value);

#ifdef __cplusplus
}
#endif
