#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "app_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HISTORY_SLOT_SECONDS 30
#define HISTORY_SLOTS        2880 // 24 h of 30 s slots
#define HISTORY_BARS         60
#define HISTORY_TEMP_NONE    INT16_MIN // "no data" marker for temperature values
#define HISTORY_RH_NONE      0xFF      // "no data" marker for relative humidity values
#define HISTORY_PM_NONE      0xFFFF    // "no data" marker for PM2.5 values
#define HISTORY_HOURS        744       // hourly averages: 31 days
#define HISTORY_DAYS         366       // daily averages: one year

/** One averaged point. Missing values use the *_NONE markers (co2: 0). */
typedef struct {
    uint16_t co2;  // ppm
    int16_t temp;  // 0.01 C
    uint8_t rh;    // 0.5 % units
    uint16_t pm25; // 0.1 ug/m3
} history_point_t;

typedef struct {
    history_point_t avg;
    uint16_t co2_max;
    int16_t temp_min, temp_max; // 0.01 C
} history_day_t;

void history_init(void);
/** Add one SCD30 reading; readings within the same 30 s slot / hour / day are averaged. */
void history_add(float co2_ppm, float temperature_c, float rh);
/** Add one PM2.5 reading (ug/m3). */
void history_add_pm(float pm25);
/**
 * Average CO2 (ppm, 0 = no data), temperature (0.01 C, HISTORY_TEMP_NONE = no data) and relative
 * humidity (%, HISTORY_RH_NONE = no data) per bar for the given scale, oldest first
 * (index HISTORY_BARS-1 is the most recent). Each bar averages all stored 30 s slot averages it
 * covers. temp_out and rh_out may be NULL.
 */
void history_get_bars(graph_scale_t scale, uint16_t co2_out[HISTORY_BARS], int16_t temp_out[HISTORY_BARS],
                      uint8_t rh_out[HISTORY_BARS]);

/**
 * Recent 30 s history averaged over `per` slots per point: `count` points, oldest first, the
 * last one containing the current slot. Returns the number of points written.
 */
int history_export_recent(int per, history_point_t *out, int count);
/**
 * Hourly points for `count` hours from `first_hour` (unix time / 3600). The last HISTORY_HOURS
 * hours are kept; hours are recorded once the wall clock is valid.
 */
void history_export_hours(int64_t first_hour, int count, history_point_t *out);
/** Local calendar day number (days since 1970-01-01 in local time) of a wall-clock time. */
int32_t history_local_day(time_t t);
/** Daily points for `count` days from local day `first_day`. */
void history_export_days(int32_t first_day, int count, history_day_t *out);

/**
 * Open the "history" NVS partition and load the last saved history.
 * The saved 30 s data is merged into the live history by history_persist_tick() once the
 * wall clock (SNTP) is valid, so the time the device was off shows up as a gap.
 */
void history_persist_init(void);

/** Call periodically (e.g. after each reading): restores loaded data and saves every 10 min. */
void history_persist_tick(void);

/**
 * False while saved history is loaded but not yet placed (waiting for the wall clock to know
 * how old it is). Placing it requests a full display refresh (APP_DISP_BIT_FULL).
 */
bool history_ready(void);

#ifdef __cplusplus
}
#endif
