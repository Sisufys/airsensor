#include "sensors.h"

#include <math.h>
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "app_state.h"
#include "history.h"
#include "net.h"
#include "scd30.h"
#include "sps30.h"

static const char *TAG = "sensors";

#define I2C_SPEED_HZ             50000
#define SCD30_MEAS_INTERVAL_S    2
#define SENSOR_POLL_INTERVAL_MS  500
#define MQTT_PUBLISH_INTERVAL_US (30LL * 1000000)
#define DIAG_PUBLISH_INTERVAL_US (5LL * 60 * 1000000)

// SCD30: retry start every 3 s; if no reading arrives for 60 s, soft-reset and restart it;
// after 5 recoveries in a row without a reading, reboot.
#define SCD30_RETRY_US           (3LL * 1000000)
#define SCD30_STALL_US           (60LL * 1000000)
#define SCD30_MAX_RECOVERIES     5

// SPS30: probe every 30 s while absent; 3 failed reads in a row = sensor gone.
// The fan whines, so the sensor only runs in bursts: fan on, discard the first 70 s, average 20
// readings (1 per second), fan off: ~90 s every 10 min. Measured at ~0.5 ug/m3: the fan start
// stirs up coarse dust that reads ~2x high for over a minute (PM10 > PM2.5 until ~65 s), so a short
// warm-up biases clean-air readings upwards. The warm-up also covers a 10 s fan cleaning.
// A burst starts every 10 min, or right after the last one (fan on continuously) while the reading
// is abnormal: PM2.5 or PM10 above the WHO 24 h guideline (the "good" gauge zone in ui.c), or PM2.5
// moved notably since the last burst.
#define SPS30_PROBE_INTERVAL_US  (30LL * 1000000)
#define SPS30_INTERVAL_US        (10LL * 60 * 1000000)
#define SPS30_FAST_INTERVAL_US   (30LL * 1000000)
#define SPS30_WARMUP_US          (70LL * 1000000)
#define SPS30_AVG_SAMPLES        20
#define SPS30_MAX_FAILS          3
#define SPS30_PM25_ABNORMAL      15.0f // ug/m3
#define SPS30_PM10_ABNORMAL      45.0f
#define SPS30_PM25_JUMP          5.0f  // change between two bursts
// Automatic fan cleaning: the SPS30 cleans itself only after 168 h of measuring, which bursts
// never reach, so clean once a week (local time) instead, as Sensirion advises for duty cycling.
#define SPS30_CLEAN_WDAY         1  // tm_wday: 0 = Sunday, 1 = Monday
#define SPS30_CLEAN_HOUR         12 // any time in 12:00-12:59 (catches up after a reboot / no time yet)
// Between bursts the last reading is repeated into the history, so the graphs have no gaps
#define SPS30_HISTORY_REPEAT_US  (30LL * 1000000)

typedef struct {
    sensor_cmd_type_t type;
    int value;
} sensor_cmd_t;

static QueueHandle_t s_cmd_queue;
static i2c_master_bus_handle_t s_bus;
static scd30_handle_t s_scd30;
static sps30_handle_t s_sps30;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static void count_i2c_error(void)
{
    app_state_lock();
    app_state()->i2c_errors++;
    app_state_unlock();
}

static void set_scd30_status(sensor_status_t status)
{
    app_state_lock();
    sensor_status_t prev = app_state()->scd30_status;
    app_state()->scd30_status = status;
    app_state_unlock();
    if (prev != status && status == SENSOR_STATUS_ERROR) {
        app_notify_display(APP_DISP_BIT_REFRESH);
    }
}

bool sensors_send_cmd(sensor_cmd_type_t type, int value)
{
    sensor_cmd_t cmd = {.type = type, .value = value};
    return s_cmd_queue && xQueueSend(s_cmd_queue, &cmd, 0) == pdTRUE;
}

// ---------------------------------------------------------------------------
// SCD30
// ---------------------------------------------------------------------------

// Read the sensor's stored settings into app_state and publish them to Home Assistant.
static void scd30_read_info(void)
{
    uint8_t major = 0, minor = 0;
    uint16_t offset = 0, altitude = 0;
    bool asc = false;
    if (scd30_get_firmware_version(s_scd30, &major, &minor) != ESP_OK ||
        scd30_get_temperature_offset(s_scd30, &offset) != ESP_OK ||
        scd30_get_asc(s_scd30, &asc) != ESP_OK ||
        scd30_get_altitude(s_scd30, &altitude) != ESP_OK) {
        count_i2c_error();
        ESP_LOGW(TAG, "reading SCD30 settings failed");
        return;
    }
    app_state_lock();
    app_state_t *st = app_state();
    st->scd30_info_valid = true;
    st->scd30_fw_major = major;
    st->scd30_fw_minor = minor;
    st->temp_offset_c = offset / 100.0f;
    st->asc_enabled = asc;
    st->altitude_m = altitude;
    app_state_unlock();
    ESP_LOGI(TAG, "SCD30 fw %u.%u, temperature offset %.2f C, auto-calibration %s, altitude %u m",
             major, minor, offset / 100.0f, asc ? "on" : "off", altitude);
    net_publish_settings();
}

static esp_err_t scd30_try_start(void)
{
    esp_err_t err = scd30_start_continuous_measurement(s_scd30, 0);
    if (err == ESP_OK) {
        err = scd30_set_measurement_interval(s_scd30, SCD30_MEAS_INTERVAL_S);
    }
    return err;
}

static void handle_scd30_reading(const scd30_measurement_t *m, int64_t *last_publish_us)
{
    ESP_LOGI(TAG, "CO2: %.0f ppm | Temp: %.1f C | RH: %.1f %%", m->co2_ppm, m->temperature_c, m->humidity_rh);

    app_state_lock();
    app_state_t *st = app_state();
    st->co2_valid = true;
    st->co2_ppm = m->co2_ppm;
    st->temperature_c = m->temperature_c;
    st->humidity_rh = m->humidity_rh;
    app_state_unlock();

    history_add(m->co2_ppm, m->temperature_c, m->humidity_rh);
    history_persist_tick();
    app_notify_display(APP_DISP_BIT_DATA);

    int64_t now_us = esp_timer_get_time();
    if (*last_publish_us == 0 || now_us - *last_publish_us >= MQTT_PUBLISH_INTERVAL_US) {
        *last_publish_us = now_us;
        net_publish_state();
    }
}

// ---------------------------------------------------------------------------
// SPS30
// ---------------------------------------------------------------------------

static struct {
    sps30_status_t status;
    bool measuring;        // fan running (burst in progress)
    int64_t next_probe_us;
    int64_t start_us;      // start of the current / last burst
    int64_t next_burst_us;
    int fails;
    bool logged_absent;
    float sum[4];          // PM1.0, PM2.5, PM4.0, PM10 of the current burst
    int n_samples;
    bool have_last;        // last_pm25 holds the previous burst's average
    float last_pm25;
    int64_t last_hist_us;
    int clean_done_yday;   // tm_yday of the last scheduled cleaning, -1 = none since boot
} s_sps = {.clean_done_yday = -1};

static void sps30_set_status(sps30_status_t status)
{
    s_sps.status = status;
    app_state_lock();
    app_state()->sps30_status = status;
    if (status != SPS30_STATUS_OK) {
        app_state()->pm_valid = false;
    }
    app_state_unlock();
}

// Fan / measurement state, also for the status LED. Set the status first when both change.
static void sps30_set_measuring(bool measuring)
{
    s_sps.measuring = measuring;
    app_state_lock();
    app_state()->sps30_measuring = measuring;
    app_state_unlock();
}

static void sps30_lost(int64_t now_us)
{
    ESP_LOGW(TAG, "SPS30 stopped responding");
    s_sps.have_last = false;
    sps30_set_status(SPS30_STATUS_ABSENT);
    sps30_set_measuring(false);
    s_sps.next_probe_us = now_us + SPS30_PROBE_INTERVAL_US;
    app_notify_display(APP_DISP_BIT_DATA);
    net_publish_diag();
}

static void sps30_restart_average(int64_t now_us)
{
    s_sps.start_us = now_us;
    s_sps.n_samples = 0;
    memset(s_sps.sum, 0, sizeof(s_sps.sum));
}

// Start the fan and a measurement burst. False (sensor marked absent) when it does not answer.
static bool sps30_begin_burst(int64_t now_us)
{
    if (sps30_start_measurement(s_sps30) != ESP_OK) {
        count_i2c_error();
        sps30_lost(now_us);
        return false;
    }
    sps30_set_measuring(true);
    s_sps.fails = 0;
    sps30_restart_average(now_us);
    return true;
}

// Burst complete: publish the average, stop the fan and schedule the next burst.
static void sps30_finish_burst(int64_t now_us)
{
    float pm[4];
    for (int i = 0; i < 4; i++) {
        pm[i] = s_sps.sum[i] / s_sps.n_samples;
    }
    if (sps30_stop_measurement(s_sps30) != ESP_OK) {
        count_i2c_error();
        ESP_LOGW(TAG, "stopping the SPS30 failed, the fan may keep running");
    }
    s_sps.measuring = false;

    bool abnormal = pm[1] >= SPS30_PM25_ABNORMAL || pm[3] >= SPS30_PM10_ABNORMAL ||
                    (s_sps.have_last && fabsf(pm[1] - s_sps.last_pm25) > SPS30_PM25_JUMP);
    int64_t interval_us = abnormal ? SPS30_FAST_INTERVAL_US : SPS30_INTERVAL_US;
    s_sps.next_burst_us = s_sps.start_us + interval_us;
    s_sps.last_pm25 = pm[1];
    s_sps.have_last = true;

    bool first = s_sps.status != SPS30_STATUS_OK;
    if (first) {
        sps30_set_status(SPS30_STATUS_OK);
    }
    app_state_lock();
    app_state_t *st = app_state();
    st->pm_valid = true;
    st->pm1_0 = pm[0];
    st->pm2_5 = pm[1];
    st->pm4_0 = pm[2];
    st->pm10 = pm[3];
    st->sps30_measuring = false; // together with the reading: the LED shows "done"
    app_state_unlock();
    history_add_pm(pm[1]);
    s_sps.last_hist_us = now_us;

    ESP_LOGI(TAG, "PM2.5: %.1f | PM10: %.1f ug/m3%s, fan off, next measurement %d s after the last",
             pm[1], pm[3], abnormal ? " (abnormal)" : "", (int)(interval_us / 1000000));
    app_notify_display(APP_DISP_BIT_DATA);
    if (first) {
        net_publish_diag();
    }
}

static void sps30_try_detect(int64_t now_us, bool enabled)
{
    s_sps.next_probe_us = now_us + SPS30_PROBE_INTERVAL_US;
    if (i2c_master_probe(s_bus, SPS30_I2C_ADDR, 50) != ESP_OK) {
        if (!s_sps.logged_absent) {
            ESP_LOGI(TAG, "SPS30 not detected, retrying every 30 s");
            s_sps.logged_absent = true;
        }
        return;
    }
    if (!s_sps30 && sps30_init(s_bus, I2C_SPEED_HZ, &s_sps30) != ESP_OK) {
        ESP_LOGE(TAG, "SPS30: adding I2C device failed");
        return;
    }
    char serial[33] = "";
    uint8_t major = 0, minor = 0;
    if (sps30_probe(s_sps30) != ESP_OK || sps30_read_serial(s_sps30, serial, sizeof(serial)) != ESP_OK ||
        sps30_get_firmware_version(s_sps30, &major, &minor) != ESP_OK) {
        count_i2c_error();
        ESP_LOGW(TAG, "device at 0x69 does not respond like an SPS30");
        return;
    }
    // The sensor keeps measuring (fan on) over a reset of this chip: stop it, whatever it was doing
    sps30_stop_measurement(s_sps30);

    app_state_lock();
    strlcpy(app_state()->sps30_serial, serial, sizeof(app_state()->sps30_serial));
    app_state()->sps30_fw_major = major;
    app_state()->sps30_fw_minor = minor;
    app_state_unlock();
    ESP_LOGI(TAG, "SPS30 found: serial %s, fw %u.%u; %s", serial, major, minor,
             enabled ? "measuring" : "fan switched off");

    s_sps.measuring = false;
    s_sps.fails = 0;
    s_sps.have_last = false;
    s_sps.logged_absent = false;
    if (!enabled) {
        sps30_set_status(SPS30_STATUS_OFF);
    } else {
        sps30_set_status(SPS30_STATUS_STARTING);
        if (!sps30_begin_burst(now_us)) {
            return;
        }
    }
    net_publish_diag();
}

static void sps30_poll(int64_t now_us)
{
    app_state_lock();
    bool enabled = app_state()->sps30_enabled;
    app_state_unlock();

    if (s_sps.status == SPS30_STATUS_ABSENT) {
        if (now_us >= s_sps.next_probe_us) {
            sps30_try_detect(now_us, enabled);
        }
        return;
    }

    if (!enabled) { // fan stopped by the user
        if (s_sps.status != SPS30_STATUS_OFF) {
            if (sps30_stop_measurement(s_sps30) != ESP_OK) {
                count_i2c_error();
                if (++s_sps.fails >= SPS30_MAX_FAILS) {
                    sps30_lost(now_us);
                }
                return; // try again at the next poll
            }
            ESP_LOGI(TAG, "SPS30 fan switched off");
            s_sps.have_last = false;
            sps30_set_status(SPS30_STATUS_OFF);
            sps30_set_measuring(false);
            app_notify_display(APP_DISP_BIT_DATA);
            net_publish_diag();
        }
        return;
    }
    if (s_sps.status == SPS30_STATUS_OFF) {
        ESP_LOGI(TAG, "SPS30 fan switched on");
        sps30_set_status(SPS30_STATUS_STARTING);
        if (sps30_begin_burst(now_us)) {
            net_publish_diag();
        }
        return;
    }

    if (s_sps.have_last && now_us - s_sps.last_hist_us >= SPS30_HISTORY_REPEAT_US) {
        s_sps.last_hist_us = now_us;
        history_add_pm(s_sps.last_pm25);
    }
    if (!s_sps.measuring) {
        if (now_us >= s_sps.next_burst_us) {
            sps30_begin_burst(now_us);
        }
        return;
    }

    bool ready = false;
    sps30_measurement_t m;
    esp_err_t err = sps30_get_data_ready(s_sps30, &ready);
    if (err == ESP_OK && ready) {
        err = sps30_read_measurement(s_sps30, &m);
    }
    if (err != ESP_OK) {
        count_i2c_error();
        if (++s_sps.fails >= SPS30_MAX_FAILS) {
            sps30_lost(now_us);
        }
        return;
    }
    s_sps.fails = 0;
    if (!ready || now_us - s_sps.start_us < SPS30_WARMUP_US) {
        return;
    }

    s_sps.sum[0] += m.mc_1p0;
    s_sps.sum[1] += m.mc_2p5;
    s_sps.sum[2] += m.mc_4p0;
    s_sps.sum[3] += m.mc_10p0;
    if (++s_sps.n_samples >= SPS30_AVG_SAMPLES) {
        sps30_finish_burst(now_us);
    }
}

// Fan cleaning (~10 s): from Home Assistant or the weekly schedule
static void sps30_fan_clean(void)
{
    if (s_sps.status == SPS30_STATUS_ABSENT || s_sps.status == SPS30_STATUS_OFF) {
        ESP_LOGW(TAG, "fan cleaning: %s", s_sps.status == SPS30_STATUS_OFF ? "the fan is switched off" : "no SPS30");
        return;
    }
    // Cleaning only works while measuring: start a burst if the fan is off, and restart the
    // warm-up so that the cleaning stays out of the average.
    int64_t now_us = esp_timer_get_time();
    if (!s_sps.measuring && !sps30_begin_burst(now_us)) {
        return;
    }
    ESP_LOGI(TAG, "SPS30 fan cleaning (~10 s)");
    if (sps30_start_fan_cleaning(s_sps30) != ESP_OK) {
        count_i2c_error();
        ESP_LOGW(TAG, "starting the fan cleaning failed");
    }
    sps30_restart_average(now_us);
}

// Weekly cleaning, Monday 12:00 local time. Needs the clock set (SNTP); skipped while the user
// has the fan switched off (not retried that week).
static void sps30_clean_schedule(void)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    if (!app_clock_valid(now) || tm.tm_wday != SPS30_CLEAN_WDAY || tm.tm_hour != SPS30_CLEAN_HOUR ||
        tm.tm_yday == s_sps.clean_done_yday) {
        return;
    }
    s_sps.clean_done_yday = tm.tm_yday;
    ESP_LOGI(TAG, "weekly SPS30 fan cleaning");
    sps30_fan_clean();
}

// ---------------------------------------------------------------------------
// Commands from Home Assistant
// ---------------------------------------------------------------------------

static void handle_command(const sensor_cmd_t *cmd)
{
    esp_err_t err = ESP_OK;
    bool scd30_changed = true;
    switch (cmd->type) {
    case SENSOR_CMD_SET_ASC:
        ESP_LOGI(TAG, "SCD30 auto-calibration -> %s", cmd->value ? "on" : "off");
        err = scd30_set_asc(s_scd30, cmd->value != 0);
        break;
    case SENSOR_CMD_CALIBRATE: {
        app_state_lock();
        uint16_t ref = app_state()->settings.frc_ref_ppm;
        app_state_unlock();
        ESP_LOGW(TAG, "SCD30 forced recalibration to %u ppm", ref);
        err = scd30_set_frc(s_scd30, ref);
        break;
    }
    case SENSOR_CMD_SET_TEMP_OFFSET:
        ESP_LOGI(TAG, "SCD30 temperature offset -> %.2f C", cmd->value / 100.0f);
        err = scd30_set_temperature_offset(s_scd30, (uint16_t)cmd->value);
        break;
    case SENSOR_CMD_SET_ALTITUDE:
        ESP_LOGI(TAG, "SCD30 altitude -> %d m", cmd->value);
        err = scd30_set_altitude(s_scd30, (uint16_t)cmd->value);
        break;
    case SENSOR_CMD_FAN_CLEAN:
        scd30_changed = false;
        sps30_fan_clean();
        return;
    }
    if (err != ESP_OK) {
        count_i2c_error();
        ESP_LOGW(TAG, "command failed: %s", esp_err_to_name(err));
    }
    if (scd30_changed) {
        scd30_read_info(); // read back and publish what the sensor now holds
    }
}

// ---------------------------------------------------------------------------
// Task
// ---------------------------------------------------------------------------

static void sensor_task(void *arg)
{
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));

    bool scd30_running = false;
    int64_t scd30_next_try_us = 0;
    int64_t scd30_last_data_us = 0;
    int recoveries = 0;
    int64_t last_publish_us = 0;
    int64_t last_diag_us = 0;

    while (1) {
        esp_task_wdt_reset();
        int64_t now_us = esp_timer_get_time();

        sensor_cmd_t cmd;
        while (xQueueReceive(s_cmd_queue, &cmd, 0) == pdTRUE) {
            handle_command(&cmd);
        }

        if (!scd30_running) {
            if (now_us >= scd30_next_try_us) {
                esp_err_t err = scd30_try_start();
                if (err == ESP_OK) {
                    ESP_LOGI(TAG, "SCD30 continuous measurement started");
                    scd30_running = true;
                    scd30_last_data_us = now_us;
                    set_scd30_status(SENSOR_STATUS_OK);
                    scd30_read_info();
                } else {
                    ESP_LOGE(TAG, "Failed to start SCD30 (%s), retrying...", esp_err_to_name(err));
                    count_i2c_error();
                    set_scd30_status(SENSOR_STATUS_ERROR);
                    scd30_next_try_us = now_us + SCD30_RETRY_US;
                }
            }
        } else {
            bool ready = false;
            esp_err_t err = scd30_get_data_ready(s_scd30, &ready);
            if (err == ESP_OK && ready) {
                scd30_measurement_t m = {0};
                err = scd30_read_measurement(s_scd30, &m);
                if (err == ESP_OK) {
                    scd30_last_data_us = now_us;
                    recoveries = 0;
                    handle_scd30_reading(&m, &last_publish_us);
                }
            }
            if (err != ESP_OK) {
                count_i2c_error();
                ESP_LOGW(TAG, "SCD30 read failed: %s", esp_err_to_name(err));
            }
            if (now_us - scd30_last_data_us > SCD30_STALL_US) {
                if (++recoveries > SCD30_MAX_RECOVERIES) {
                    ESP_LOGE(TAG, "SCD30 still silent after %d resets, rebooting", SCD30_MAX_RECOVERIES);
                    esp_restart();
                }
                ESP_LOGW(TAG, "no SCD30 reading for 60 s, resetting the sensor (attempt %d)", recoveries);
                scd30_soft_reset(s_scd30);
                scd30_running = false;
                scd30_next_try_us = now_us;
                scd30_last_data_us = now_us; // next stall check counts from here
            }
        }

        sps30_poll(now_us);
        sps30_clean_schedule();

        if (now_us - last_diag_us >= DIAG_PUBLISH_INTERVAL_US) {
            last_diag_us = now_us;
            net_publish_diag();
        }

        vTaskDelay(pdMS_TO_TICKS(SENSOR_POLL_INTERVAL_MS));
    }
}

void sensors_start(i2c_master_bus_handle_t bus)
{
    s_bus = bus;
    scd30_config_t cfg = {
        .bus = bus,
        .scl_speed_hz = I2C_SPEED_HZ,
    };
    ESP_ERROR_CHECK(scd30_init(&cfg, &s_scd30));
    s_cmd_queue = xQueueCreate(8, sizeof(sensor_cmd_t));
    configASSERT(s_cmd_queue);
    xTaskCreate(sensor_task, "sensor", 4096, NULL, 6, NULL);
}
