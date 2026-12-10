#include "history.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// ---------------------------------------------------------------------------
// 24 h of 30 s slots (monotonic time; placed on the wall clock when saving/restoring)
// ---------------------------------------------------------------------------

// Slots per bar for each scale: 60 bars * N slots * 30 s = scale duration
static const uint16_t s_slots_per_bar[GRAPH_SCALE_COUNT] = {48, 24, 12, 6, 2};

static uint16_t s_slots[HISTORY_SLOTS]; // CO2 ppm, 0 = no data
static int16_t s_temp[HISTORY_SLOTS];   // temperature in 0.01 C, HISTORY_TEMP_NONE = no data
static uint8_t s_rh[HISTORY_SLOTS];     // relative humidity in 0.5 %, HISTORY_RH_NONE = no data
static uint16_t s_pm[HISTORY_SLOTS];    // PM2.5 in 0.1 ug/m3, HISTORY_PM_NONE = no data
static int s_head;                      // index of the current (newest) slot
static int64_t s_cur_slot = -1;         // absolute slot number of s_head
static uint32_t s_acc_sum;              // running sums of the current slot (slot = average)
static int32_t s_acc_temp_sum;
static uint32_t s_acc_rh_sum;           // 0.5 % units
static uint32_t s_acc_n;
static uint32_t s_acc_pm_sum;           // 0.1 ug/m3
static uint32_t s_acc_pm_n;
static SemaphoreHandle_t s_mutex;

// ---------------------------------------------------------------------------
// Long history on the wall clock: hourly (31 days) and daily (1 year). Entries are tagged with
// their hour / day, so stale entries are recognised without shifting and restoring needs no
// alignment. Sums (not running averages) keep long averages exact.
// ---------------------------------------------------------------------------

typedef struct {
    int32_t hour;     // unix time / 3600, 0 = empty
    uint32_t co2_sum; // ppm
    int32_t temp_sum; // 0.01 C
    uint32_t rh_sum;  // 0.5 %
    uint32_t pm_sum;  // 0.1 ug/m3
    uint16_t n;       // SCD30 readings
    uint16_t pm_n;    // PM readings
} hour_entry_t;

typedef struct {
    int32_t day; // local days since 1970-01-01, 0 = empty
    uint32_t co2_sum;
    int32_t temp_sum;
    uint32_t rh_sum;
    uint32_t pm_sum;
    uint32_t n;
    uint32_t pm_n;
    uint16_t co2_max;
    int16_t temp_min, temp_max;
    uint16_t pad;
} day_entry_t;

static hour_entry_t s_hours[HISTORY_HOURS];
static day_entry_t s_days[HISTORY_DAYS];

static hour_entry_t *hour_slot(int64_t hour)
{
    return &s_hours[(hour > 0 ? hour : 0) % HISTORY_HOURS];
}

static day_entry_t *day_slot(int32_t day)
{
    return &s_days[((day % HISTORY_DAYS) + HISTORY_DAYS) % HISTORY_DAYS];
}

static int64_t now_slot(void)
{
    return esp_timer_get_time() / ((int64_t)HISTORY_SLOT_SECONDS * 1000000);
}

// Days since 1970-01-01 of a civil date (proleptic Gregorian)
static int32_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

int32_t history_local_day(time_t t)
{
    struct tm tm;
    localtime_r(&t, &tm);
    return days_from_civil(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

// Move the head forward to the current time, clearing skipped slots. Caller holds the mutex.
static void advance_to(int64_t slot)
{
    if (s_cur_slot < 0) {
        s_cur_slot = slot;
        s_head = 0;
        return;
    }
    int64_t steps = slot - s_cur_slot;
    if (steps <= 0) {
        return;
    }
    if (steps >= HISTORY_SLOTS) {
        steps = HISTORY_SLOTS; // clears every slot below
    }
    for (int64_t i = 0; i < steps; i++) {
        s_head = (s_head + 1) % HISTORY_SLOTS;
        s_slots[s_head] = 0;
        s_temp[s_head] = HISTORY_TEMP_NONE;
        s_rh[s_head] = HISTORY_RH_NONE;
        s_pm[s_head] = HISTORY_PM_NONE;
    }
    s_cur_slot = slot;
    s_acc_sum = 0;
    s_acc_temp_sum = 0;
    s_acc_rh_sum = 0;
    s_acc_n = 0;
    s_acc_pm_sum = 0;
    s_acc_pm_n = 0;
}

void history_init(void)
{
    for (int i = 0; i < HISTORY_SLOTS; i++) {
        s_temp[i] = HISTORY_TEMP_NONE;
        s_pm[i] = HISTORY_PM_NONE;
    }
    memset(s_rh, HISTORY_RH_NONE, sizeof(s_rh));
    s_mutex = xSemaphoreCreateMutex();
    configASSERT(s_mutex);
}

// Hour / day entries for the current wall-clock time (NULL until the clock is valid). Caller holds the mutex.
static hour_entry_t *cur_hour(time_t now)
{
    int32_t hour = (int32_t)(now / 3600);
    hour_entry_t *e = hour_slot(hour);
    if (e->hour != hour) {
        *e = (hour_entry_t){.hour = hour};
    }
    return e;
}

static day_entry_t *cur_day(time_t now)
{
    int32_t day = history_local_day(now);
    day_entry_t *e = day_slot(day);
    if (e->day != day) {
        *e = (day_entry_t){.day = day, .temp_min = INT16_MAX, .temp_max = INT16_MIN};
    }
    return e;
}

void history_add(float co2_ppm, float temperature_c, float rh)
{
    temperature_c = temperature_c < -100.0f ? -100.0f : (temperature_c > 300.0f ? 300.0f : temperature_c);
    co2_ppm = co2_ppm < 1.0f ? 1.0f : (co2_ppm > 65535.0f ? 65535.0f : co2_ppm); // 0 = "no data"
    rh = rh < 0.0f ? 0.0f : (rh > 100.0f ? 100.0f : rh);
    uint32_t co2 = (uint32_t)(co2_ppm + 0.5f);
    int32_t temp = (int32_t)lroundf(temperature_c * 100.0f);
    uint32_t rh2 = (uint32_t)lroundf(rh * 2.0f);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    advance_to(now_slot());
    s_acc_sum += co2;
    s_acc_temp_sum += temp;
    s_acc_rh_sum += rh2;
    s_acc_n++;
    s_slots[s_head] = (uint16_t)(s_acc_sum / s_acc_n);
    s_temp[s_head] = (int16_t)(s_acc_temp_sum / (int32_t)s_acc_n);
    s_rh[s_head] = (uint8_t)(s_acc_rh_sum / s_acc_n);

    time_t now = time(NULL);
    if (app_clock_valid(now)) {
        hour_entry_t *h = cur_hour(now);
        if (h->n < UINT16_MAX) {
            h->co2_sum += co2;
            h->temp_sum += temp;
            h->rh_sum += rh2;
            h->n++;
        }
        day_entry_t *d = cur_day(now);
        d->co2_sum += co2;
        d->temp_sum += temp;
        d->rh_sum += rh2;
        d->n++;
        d->co2_max = co2 > d->co2_max ? (uint16_t)co2 : d->co2_max;
        d->temp_min = temp < d->temp_min ? (int16_t)temp : d->temp_min;
        d->temp_max = temp > d->temp_max ? (int16_t)temp : d->temp_max;
    }
    xSemaphoreGive(s_mutex);
}

void history_add_pm(float pm25)
{
    pm25 = pm25 < 0.0f ? 0.0f : (pm25 > 6000.0f ? 6000.0f : pm25);
    uint32_t pm = (uint32_t)lroundf(pm25 * 10.0f);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    advance_to(now_slot());
    s_acc_pm_sum += pm;
    s_acc_pm_n++;
    s_pm[s_head] = (uint16_t)(s_acc_pm_sum / s_acc_pm_n);
    time_t now = time(NULL);
    if (app_clock_valid(now)) {
        hour_entry_t *h = cur_hour(now);
        if (h->pm_n < UINT16_MAX) {
            h->pm_sum += pm;
            h->pm_n++;
        }
        day_entry_t *d = cur_day(now);
        d->pm_sum += pm;
        d->pm_n++;
    }
    xSemaphoreGive(s_mutex);
}

static history_point_t hour_point(const hour_entry_t *e, int64_t hour)
{
    history_point_t p = {.co2 = 0, .temp = HISTORY_TEMP_NONE, .rh = HISTORY_RH_NONE, .pm25 = HISTORY_PM_NONE};
    if (e->hour != hour) {
        return p;
    }
    if (e->n) {
        p.co2 = (uint16_t)(e->co2_sum / e->n);
        p.temp = (int16_t)(e->temp_sum / (int32_t)e->n);
        p.rh = (uint8_t)(e->rh_sum / e->n);
    }
    if (e->pm_n) {
        p.pm25 = (uint16_t)(e->pm_sum / e->pm_n);
    }
    return p;
}

void history_export_hours(int64_t first_hour, int count, history_point_t *out)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < count; i++) {
        int64_t hour = first_hour + i;
        out[i] = hour_point(hour_slot(hour), hour);
    }
    xSemaphoreGive(s_mutex);
}

void history_export_days(int32_t first_day, int count, history_day_t *out)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < count; i++) {
        int32_t day = first_day + i;
        const day_entry_t *e = day_slot(day);
        history_day_t d = {
            .avg = {.co2 = 0, .temp = HISTORY_TEMP_NONE, .rh = HISTORY_RH_NONE, .pm25 = HISTORY_PM_NONE},
            .co2_max = 0,
            .temp_min = HISTORY_TEMP_NONE,
            .temp_max = HISTORY_TEMP_NONE,
        };
        if (e->day == day && e->n) {
            d.avg.co2 = (uint16_t)(e->co2_sum / e->n);
            d.avg.temp = (int16_t)(e->temp_sum / (int32_t)e->n);
            d.avg.rh = (uint8_t)(e->rh_sum / e->n);
            d.co2_max = e->co2_max;
            d.temp_min = e->temp_min;
            d.temp_max = e->temp_max;
        }
        if (e->day == day && e->pm_n) {
            d.avg.pm25 = (uint16_t)(e->pm_sum / e->pm_n);
        }
        out[i] = d;
    }
    xSemaphoreGive(s_mutex);
}

// Average of `per` slots ending `back_end` slots before the head. Caller holds the mutex.
static history_point_t slots_point(int back_end, int per)
{
    uint32_t sum = 0, n = 0, hsum = 0, hn = 0, psum = 0, pn = 0;
    int32_t tsum = 0, tn = 0;
    for (int k = 0; k < per; k++) {
        int back = back_end + k;
        int idx = ((s_head - back) % HISTORY_SLOTS + HISTORY_SLOTS) % HISTORY_SLOTS;
        if (s_slots[idx]) {
            sum += s_slots[idx];
            n++;
        }
        if (s_temp[idx] != HISTORY_TEMP_NONE) {
            tsum += s_temp[idx];
            tn++;
        }
        if (s_rh[idx] != HISTORY_RH_NONE) {
            hsum += s_rh[idx];
            hn++;
        }
        if (s_pm[idx] != HISTORY_PM_NONE) {
            psum += s_pm[idx];
            pn++;
        }
    }
    return (history_point_t){
        .co2 = n ? (uint16_t)(sum / n) : 0,
        .temp = tn ? (int16_t)(tsum / tn) : HISTORY_TEMP_NONE,
        .rh = hn ? (uint8_t)(hsum / hn) : HISTORY_RH_NONE,
        .pm25 = pn ? (uint16_t)(psum / pn) : HISTORY_PM_NONE,
    };
}

void history_get_bars(graph_scale_t scale, uint16_t co2_out[HISTORY_BARS], int16_t temp_out[HISTORY_BARS],
                      uint8_t rh_out[HISTORY_BARS])
{
    if (scale >= GRAPH_SCALE_COUNT) {
        scale = GRAPH_SCALE_24H;
    }
    history_point_t p[HISTORY_BARS];
    history_export_recent(s_slots_per_bar[scale], p, HISTORY_BARS);
    for (int b = 0; b < HISTORY_BARS; b++) {
        co2_out[b] = p[b].co2;
        if (temp_out) {
            temp_out[b] = p[b].temp;
        }
        if (rh_out) {
            rh_out[b] = p[b].rh == HISTORY_RH_NONE ? HISTORY_RH_NONE : (uint8_t)((p[b].rh + 1) / 2); // 0.5 % -> %
        }
    }
}

int history_export_recent(int per, history_point_t *out, int count)
{
    if (per < 1) {
        per = 1;
    }
    if (count * per > HISTORY_SLOTS) {
        count = HISTORY_SLOTS / per;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_cur_slot >= 0) {
        advance_to(now_slot());
    }
    for (int i = 0; i < count; i++) {
        out[i] = slots_point(((count - 1) - i) * per, per);
    }
    xSemaphoreGive(s_mutex);
    return count;
}

// ---------------------------------------------------------------------------
// Persistence (NVS partition "history")
// ---------------------------------------------------------------------------

#define PERSIST_PARTITION    "history"
#define PERSIST_NAMESPACE    "co2hist"
#define PERSIST_KEY          "slots"
#define PERSIST_WEEK_KEY     "week"  // old 7-day hourly format, migrated
#define PERSIST_HOURS_KEY    "hours"
#define PERSIST_DAYS_KEY     "days"
#define PERSIST_WEEK_MAGIC   0x574B3031 // "WK01"
#define PERSIST_HOURS_MAGIC  0x48523031 // "HR01"
#define PERSIST_DAYS_MAGIC   0x44593031 // "DY01"
#define PERSIST_MAGIC_V2     0x43483032 // "CH02": CO2 only
#define PERSIST_MAGIC_V3     0x43483033 // "CH03": + temperature
#define PERSIST_MAGIC_V4     0x43483034 // "CH04": + humidity
#define PERSIST_MAGIC        0x43483035 // "CH05": + PM2.5
#define PERSIST_INTERVAL_US  (10LL * 60 * 1000000)
// Without a valid wall clock, assume the reboot was short after this long
#define RESTORE_NO_CLOCK_US  (5LL * 60 * 1000000)

typedef struct {
    uint32_t magic;
    uint16_t slot_seconds;
    uint16_t slot_count;
    int64_t newest_unix_slot;        // wall-clock slot number of slots[HISTORY_SLOTS - 1]
    uint16_t slots[HISTORY_SLOTS];   // CO2, oldest first
    int16_t temp[HISTORY_SLOTS];     // temperature (0.01 C), oldest first (v3+)
    uint8_t rh[HISTORY_SLOTS];       // relative humidity (0.5 %), oldest first (v4+)
    uint16_t pm[HISTORY_SLOTS];      // PM2.5 (0.1 ug/m3), oldest first (v5)
} history_blob_t;

#define BLOB_V2_SIZE offsetof(history_blob_t, temp)
#define BLOB_V3_SIZE offsetof(history_blob_t, rh)
#define BLOB_V4_SIZE offsetof(history_blob_t, pm)

// Old week format (before v5)
typedef struct {
    int32_t hour;
    uint16_t co2;
    int16_t temp;
    uint16_t n;
    uint16_t pad;
} week_entry_v1_t;

typedef struct {
    uint32_t magic;
    week_entry_v1_t entries[168];
} week_blob_v1_t;

static const char *PTAG = "history";
static history_blob_t *s_restore;    // loaded data waiting to be merged
static history_blob_t s_save_buf;    // static to keep it off the task stack
static bool s_persist_ok;
static int64_t s_last_save_us;

static bool wall_slot_now(int64_t *out)
{
    time_t now = time(NULL);
    if (!app_clock_valid(now)) {
        return false;
    }
    *out = (int64_t)now / HISTORY_SLOT_SECONDS;
    return true;
}

// Load a tagged ring blob: uint32 magic followed by the entries
static bool load_ring(nvs_handle_t h, const char *key, uint32_t magic, void *ring, size_t ring_size)
{
    size_t len = 0;
    if (nvs_get_blob(h, key, NULL, &len) != ESP_OK || len != sizeof(uint32_t) + ring_size) {
        return false;
    }
    uint8_t *buf = malloc(len);
    bool ok = buf && nvs_get_blob(h, key, buf, &len) == ESP_OK && memcmp(buf, &magic, sizeof(magic)) == 0;
    if (ok) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        memcpy(ring, buf + sizeof(magic), ring_size);
        xSemaphoreGive(s_mutex);
    }
    free(buf);
    return ok;
}

static bool migrate_week(nvs_handle_t h)
{
    week_blob_v1_t *w = malloc(sizeof(*w));
    size_t len = sizeof(*w);
    bool ok = w && nvs_get_blob(h, PERSIST_WEEK_KEY, w, &len) == ESP_OK && len == sizeof(*w) &&
              w->magic == PERSIST_WEEK_MAGIC;
    if (ok) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        for (int i = 0; i < 168; i++) {
            const week_entry_v1_t *o = &w->entries[i];
            if (o->hour > 0 && o->n) {
                *hour_slot(o->hour) = (hour_entry_t){
                    .hour = o->hour,
                    .co2_sum = (uint32_t)o->co2 * o->n,
                    .temp_sum = (int32_t)o->temp * o->n,
                    .n = o->n,
                };
            }
        }
        xSemaphoreGive(s_mutex);
    }
    free(w);
    return ok;
}

void history_persist_init(void)
{
    esp_err_t err = nvs_flash_init_partition(PERSIST_PARTITION);
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase_partition(PERSIST_PARTITION);
        err = nvs_flash_init_partition(PERSIST_PARTITION);
    }
    if (err != ESP_OK) {
        ESP_LOGW(PTAG, "history partition unavailable (%s); graph will not survive reboots",
                 esp_err_to_name(err));
        return;
    }
    s_persist_ok = true;

    nvs_handle_t h;
    if (nvs_open_from_partition(PERSIST_PARTITION, PERSIST_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGI(PTAG, "no saved history yet");
        return;
    }
    // Long history: entries carry their own hour / day, so they are used as they are.
    if (load_ring(h, PERSIST_HOURS_KEY, PERSIST_HOURS_MAGIC, s_hours, sizeof(s_hours))) {
        ESP_LOGI(PTAG, "loaded saved hourly history");
    } else if (migrate_week(h)) {
        ESP_LOGI(PTAG, "migrated saved week history");
    }
    if (load_ring(h, PERSIST_DAYS_KEY, PERSIST_DAYS_MAGIC, s_days, sizeof(s_days))) {
        ESP_LOGI(PTAG, "loaded saved daily history");
    }

    history_blob_t *blob = malloc(sizeof(*blob));
    size_t len = sizeof(*blob);
    bool ok = blob && nvs_get_blob(h, PERSIST_KEY, blob, &len) == ESP_OK &&
              blob->slot_seconds == HISTORY_SLOT_SECONDS && blob->slot_count == HISTORY_SLOTS &&
              ((blob->magic == PERSIST_MAGIC && len == sizeof(*blob)) ||
               (blob->magic == PERSIST_MAGIC_V4 && len == BLOB_V4_SIZE) ||
               (blob->magic == PERSIST_MAGIC_V3 && len == BLOB_V3_SIZE) ||
               (blob->magic == PERSIST_MAGIC_V2 && len == BLOB_V2_SIZE));
    if (ok) {
        // Older formats lack the later series
        if (len < BLOB_V3_SIZE) {
            for (int i = 0; i < HISTORY_SLOTS; i++) {
                blob->temp[i] = HISTORY_TEMP_NONE;
            }
        }
        if (len < BLOB_V4_SIZE) {
            memset(blob->rh, HISTORY_RH_NONE, sizeof(blob->rh));
        }
        if (len < sizeof(*blob)) {
            for (int i = 0; i < HISTORY_SLOTS; i++) {
                blob->pm[i] = HISTORY_PM_NONE;
            }
        }
        s_restore = blob;
        ESP_LOGI(PTAG, "loaded saved history, waiting for clock to place it");
    } else {
        free(blob);
        ESP_LOGI(PTAG, "no valid saved 24 h history");
    }
    nvs_close(h);
}

// Merge saved data into the live ring; gap = slots between saved newest and now.
static void restore_merge(int64_t gap)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    advance_to(now_slot());
    int restored = 0;
    if (gap >= 0) {
        for (int i = 0; i < HISTORY_SLOTS; i++) {
            int64_t back = (int64_t)(HISTORY_SLOTS - 1 - i) + gap;
            if (back >= HISTORY_SLOTS || (!s_restore->slots[i] && s_restore->pm[i] == HISTORY_PM_NONE)) {
                continue;
            }
            int idx = ((s_head - (int)back) % HISTORY_SLOTS + HISTORY_SLOTS) % HISTORY_SLOTS;
            if (!s_slots[idx] && s_pm[idx] == HISTORY_PM_NONE) {
                s_slots[idx] = s_restore->slots[i];
                s_temp[idx] = s_restore->temp[i];
                s_rh[idx] = s_restore->rh[i];
                s_pm[idx] = s_restore->pm[i];
                restored++;
            }
        }
    }
    xSemaphoreGive(s_mutex);
    ESP_LOGI(PTAG, "restored %d saved slots (device was off ~%lld min)", restored,
             (long long)(gap * HISTORY_SLOT_SECONDS / 60));
    free(s_restore);
    s_restore = NULL;
    app_notify_display(APP_DISP_BIT_FULL); // show the restored graph now
}

bool history_ready(void)
{
    return s_restore == NULL;
}

// Save a tagged ring: magic + entries (copied under the mutex)
static esp_err_t save_ring(nvs_handle_t h, const char *key, uint32_t magic, const void *ring, size_t ring_size)
{
    uint8_t *buf = malloc(sizeof(magic) + ring_size);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(buf, &magic, sizeof(magic));
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memcpy(buf + sizeof(magic), ring, ring_size);
    xSemaphoreGive(s_mutex);
    esp_err_t err = nvs_set_blob(h, key, buf, sizeof(magic) + ring_size);
    free(buf);
    return err;
}

static void save_now(int64_t wall_slot)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    advance_to(now_slot());
    for (int i = 0; i < HISTORY_SLOTS; i++) {
        int idx = (s_head + 1 + i) % HISTORY_SLOTS; // oldest first
        s_save_buf.slots[i] = s_slots[idx];
        s_save_buf.temp[i] = s_temp[idx];
        s_save_buf.rh[i] = s_rh[idx];
        s_save_buf.pm[i] = s_pm[idx];
    }
    xSemaphoreGive(s_mutex);
    s_save_buf.magic = PERSIST_MAGIC;
    s_save_buf.slot_seconds = HISTORY_SLOT_SECONDS;
    s_save_buf.slot_count = HISTORY_SLOTS;
    s_save_buf.newest_unix_slot = wall_slot;

    nvs_handle_t h;
    esp_err_t err = nvs_open_from_partition(PERSIST_PARTITION, PERSIST_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, PERSIST_KEY, &s_save_buf, sizeof(s_save_buf));
        if (err == ESP_OK) {
            err = save_ring(h, PERSIST_HOURS_KEY, PERSIST_HOURS_MAGIC, s_hours, sizeof(s_hours));
        }
        if (err == ESP_OK) {
            err = save_ring(h, PERSIST_DAYS_KEY, PERSIST_DAYS_MAGIC, s_days, sizeof(s_days));
        }
        if (err == ESP_OK) {
            nvs_erase_key(h, PERSIST_WEEK_KEY); // migrated; ignore "not found"
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err == ESP_OK) {
        ESP_LOGI(PTAG, "history saved");
    } else {
        ESP_LOGW(PTAG, "saving history failed: %s", esp_err_to_name(err));
    }
}

void history_persist_tick(void)
{
    if (!s_persist_ok) {
        return;
    }
    int64_t wall_slot = 0;
    bool clock_ok = wall_slot_now(&wall_slot);
    int64_t now_us = esp_timer_get_time();

    if (s_restore) {
        if (clock_ok) {
            restore_merge(wall_slot - s_restore->newest_unix_slot);
        } else if (now_us > RESTORE_NO_CLOCK_US) {
            // No network time: assume the device was only briefly off.
            restore_merge(now_slot());
        } else {
            return; // never overwrite saved data before it has been merged
        }
        s_last_save_us = now_us;
    }

    // Saving needs the wall clock so the data can be placed correctly after the next boot.
    if (clock_ok && now_us - s_last_save_us >= PERSIST_INTERVAL_US) {
        s_last_save_us = now_us;
        save_now(wall_slot);
    }
}
