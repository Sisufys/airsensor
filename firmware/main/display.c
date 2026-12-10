#include "display.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"

#include "app_state.h"
#include "history.h"
#include "epd_2in9_bwr.h"
#include "net.h"
#include "online.h"
#include "settings.h"
#include "sun.h"
#include "ui.h"

static const char *TAG = "display";

// BOOT button on ESP32-C6 dev boards (active low)
#define BOOT_BUTTON_GPIO       GPIO_NUM_9
#define BUTTON_DEBOUNCE_US     (50 * 1000)
#define BUTTON_LONG_PRESS_US   (800 * 1000)

// Display refresh policy:
//  - fast B/W partial refresh (~0.5 s) as soon as a value changes notably, the clock minute
//    changes, the Wi-Fi/HA status changes, the screen changes, or BOOT / HA commands ask for it;
//  - full BWR refresh every 15 min to clear ghosting (partial refreshes leave red alone, so it
//    does not fade), and when red content appears (partial refresh can only draw black/white);
//  - night mode: only a full refresh every 15 min.
#define FULL_REFRESH_INTERVAL_US    (15LL * 60 * 1000000)
#define NIGHT_REFRESH_INTERVAL_US   (15LL * 60 * 1000000)
#define MIN_PARTIAL_INTERVAL_US     (10LL * 1000000) // rate limit for value-change partial refreshes
#define GRAPH_RED_DELAY_US          (5LL * 1000000)  // after a graph scale change: full refresh once BOOT is idle
#define FIRST_SCREEN_HISTORY_WAIT_US (20LL * 1000000) // since boot
#define SCREEN_TIMEOUT_US           (5LL * 60 * 1000000) // other screens return to the home screen
#define NIGHT_BUTTON_WAKE_US        (5LL * 60 * 1000000) // BOOT at night: normal mode for 5 min
#define DISPLAY_CHECK_INTERVAL_MS   1000
// "Notable change" thresholds (compared with the values currently on screen)
#define CO2_CHANGE_PPM              20.0f
#define CO2_JUMP_PPM                100.0f // for demos: this much skips the rate limit, so every measurement shows
#define TEMP_CHANGE_C               0.2f
#define RH_CHANGE_PCT               1.0f
#define PM_CHANGE_UGM3              2.0f

// CO2 rise detection for night mode: one sample per minute, 15 minutes
#define CO2_RISE_WINDOW_MIN         15

static TaskHandle_t s_display_task;
static atomic_int s_short_presses;
static atomic_int s_long_presses;
static int64_t s_press_start_us;
static volatile bool s_pressed;

void app_notify_display(uint32_t bits)
{
    if (s_display_task) {
        xTaskNotify(s_display_task, bits, eSetBits);
    }
}

// ---------------------------------------------------------------------------
// BOOT button: a long press acts as soon as it has been held long enough (timer);
// a short press acts on release.
// ---------------------------------------------------------------------------

static TimerHandle_t s_long_timer;
static volatile bool s_long_fired; // the current press already counted as a long press

static void notify_button_from_isr(void)
{
    BaseType_t hp_woken = pdFALSE;
    if (s_display_task) {
        xTaskNotifyFromISR(s_display_task, APP_DISP_BIT_BUTTON, eSetBits, &hp_woken);
    }
    portYIELD_FROM_ISR(hp_woken);
}

// Timer service task: the button is still held after BUTTON_LONG_PRESS_US
static void long_press_timer_cb(TimerHandle_t t)
{
    if (s_pressed && !s_long_fired && gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
        s_long_fired = true;
        atomic_fetch_add(&s_long_presses, 1);
        app_notify_display(APP_DISP_BIT_BUTTON);
    }
}

static void boot_button_isr(void *arg)
{
    int64_t now = esp_timer_get_time();
    BaseType_t hp_woken = pdFALSE;
    if (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
        if (!s_pressed) {
            s_pressed = true;
            s_long_fired = false;
            s_press_start_us = now;
            xTimerResetFromISR(s_long_timer, &hp_woken); // (re)starts the one-shot timer
        }
        portYIELD_FROM_ISR(hp_woken);
        return;
    }
    if (!s_pressed) {
        return;
    }
    s_pressed = false;
    xTimerStopFromISR(s_long_timer, &hp_woken);
    int64_t held = now - s_press_start_us;
    if (s_long_fired || held < BUTTON_DEBOUNCE_US) {
        portYIELD_FROM_ISR(hp_woken);
        return; // long press already handled, or contact bounce
    }
    if (held >= BUTTON_LONG_PRESS_US) {
        s_long_fired = true; // timer was late (busy timer task): count it here
        atomic_fetch_add(&s_long_presses, 1);
    } else {
        atomic_fetch_add(&s_short_presses, 1);
    }
    portYIELD_FROM_ISR(hp_woken);
    notify_button_from_isr();
}

static void boot_button_init(void)
{
    s_long_timer = xTimerCreate("btn_long", pdMS_TO_TICKS(BUTTON_LONG_PRESS_US / 1000), pdFALSE, NULL,
                                long_press_timer_cb);
    configASSERT(s_long_timer);
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << BOOT_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(BOOT_BUTTON_GPIO, boot_button_isr, NULL));
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static bool changed(float a, float b, float threshold)
{
    return fabsf(a - b) >= threshold;
}

static bool local_time(struct tm *out)
{
    time_t now = time(NULL);
    if (!app_clock_valid(now)) {
        return false; // until SNTP has synced
    }
    localtime_r(&now, out);
    return true;
}

static int64_t wall_minute(void)
{
    time_t now = time(NULL);
    return app_clock_valid(now) ? (int64_t)now / 60 : -1;
}

// Has anything on the dashboard changed enough to be worth a (partial) refresh?
static const char *notable_change(const app_state_t *now, const app_state_t *shown)
{
    if (now->co2_valid != shown->co2_valid) {
        return "sensor";
    }
    if (now->co2_valid) {
        if (changed(now->co2_ppm, shown->co2_ppm, CO2_CHANGE_PPM)) {
            return "CO2";
        }
        if (changed(now->temperature_c, shown->temperature_c, TEMP_CHANGE_C)) {
            return "temperature";
        }
        if (changed(now->humidity_rh, shown->humidity_rh, RH_CHANGE_PCT)) {
            return "humidity";
        }
    }
    if (now->pm_valid != shown->pm_valid ||
        (now->pm_valid && (changed(now->pm1_0, shown->pm1_0, PM_CHANGE_UGM3) ||
                           changed(now->pm2_5, shown->pm2_5, PM_CHANGE_UGM3) ||
                           changed(now->pm4_0, shown->pm4_0, PM_CHANGE_UGM3) ||
                           changed(now->pm10, shown->pm10, PM_CHANGE_UGM3)))) {
        return "PM";
    }
    if (app_weather_valid(now) != app_weather_valid(shown) ||
        (app_weather_valid(now) &&
         (lroundf(now->out_temp_c) != lroundf(shown->out_temp_c) ||
          lroundf(now->out_low_c) != lroundf(shown->out_low_c) ||
          lroundf(now->out_high_c) != lroundf(shown->out_high_c) ||
          strcmp(now->out_cond, shown->out_cond) != 0 || strcmp(now->out_cond_key, shown->out_cond_key) != 0))) {
        return "weather";
    }
    if (now->graph_scale != shown->graph_scale) {
        return "graph scale";
    }
    return NULL;
}

// Overview and dashboard show the live values; other screens return to the last of them.
static bool is_home_screen(screen_t s)
{
    return s == SCREEN_OVERVIEW || s == SCREEN_DASHBOARD;
}

static void render(gfx_canvas_t *canvas, const app_state_t *st, bool full)
{
    switch (st->screen) {
    case SCREEN_OVERVIEW:
        ui_render_overview(canvas, st);
        break;
    case SCREEN_CLIMATE:
        ui_render_climate(canvas, st);
        break;
    case SCREEN_WEEK:
        ui_render_week(canvas, st);
        break;
    case SCREEN_FORECAST:
        ui_render_forecast(canvas, st);
        break;
    case SCREEN_INFO:
        ui_render_info(canvas, st);
        break;
    case SCREEN_SETTINGS:
        ui_render_settings(canvas, st);
        break;
    default:
        ui_render_dashboard(canvas, st, full);
        break;
    }
}

// ---------------------------------------------------------------------------
// Night mode
// ---------------------------------------------------------------------------

static struct {
    bool suspended;           // CO2 rose during this night window: stay awake until it ends
    int64_t button_wake_until; // BOOT pressed at night: normal mode until then
    float co2[CO2_RISE_WINDOW_MIN];
    int n;
    int next;
    int64_t last_sample_min;
} s_night;

static bool in_night_window(const settings_t *s, const struct tm *tm)
{
    int h = tm->tm_hour;
    if (s->night_start == s->night_end) {
        return false;
    }
    if (s->night_start < s->night_end) {
        return h >= s->night_start && h < s->night_end;
    }
    return h >= s->night_start || h < s->night_end; // window crosses midnight
}

// Record one CO2 value per minute; return the rise of the current value over the 15 min minimum.
static float co2_rise(const app_state_t *st, int64_t minute)
{
    if (!st->co2_valid) {
        return 0;
    }
    if (minute != s_night.last_sample_min) {
        s_night.last_sample_min = minute;
        s_night.co2[s_night.next] = st->co2_ppm;
        s_night.next = (s_night.next + 1) % CO2_RISE_WINDOW_MIN;
        if (s_night.n < CO2_RISE_WINDOW_MIN) {
            s_night.n++;
        }
    }
    float min = st->co2_ppm;
    for (int i = 0; i < s_night.n; i++) {
        min = fminf(min, s_night.co2[i]);
    }
    return st->co2_ppm - min;
}

static bool night_mode_active(const app_state_t *st, int64_t now_us, int64_t minute)
{
    struct tm tm;
    float rise = co2_rise(st, minute);
    bool window = st->settings.night_enabled && local_time(&tm) && in_night_window(&st->settings, &tm);
    if (!window) {
        s_night.suspended = false; // the next night starts fresh
        return false;
    }
    if (!s_night.suspended && rise >= st->settings.night_wake_rise_ppm) {
        s_night.suspended = true;
        ESP_LOGI(TAG, "CO2 rose %.0f ppm within %d min: night mode off until %02u:00", rise,
                 CO2_RISE_WINDOW_MIN, st->settings.night_end);
    }
    return !s_night.suspended && now_us >= s_night.button_wake_until;
}

// ---------------------------------------------------------------------------
// Dark mode: off / on / auto (sun below the horizon at the device's location)
// ---------------------------------------------------------------------------

static bool dark_mode_active(const settings_t *s)
{
    static bool last_auto; // kept while the clock or location is unknown
    if (s->dark_mode != DARK_MODE_AUTO) {
        return s->dark_mode == DARK_MODE_ON;
    }
    float lat, lon;
    time_t now = time(NULL);
    if (app_clock_valid(now) && online_location(&lat, &lon)) {
        last_auto = sun_elevation_deg(now, lat, lon) < SUN_HORIZON_DEG;
    }
    return last_auto;
}

// ---------------------------------------------------------------------------
// Display task
// ---------------------------------------------------------------------------

static void display_task(void *arg)
{
    gfx_canvas_t *canvas = arg;
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));

    bool has_displayed = false;
    bool error_shown = false;      // the SCD30 error screen is on the panel
    app_state_t shown = {0};       // state as last drawn
    int shown_link = -1;
    int64_t shown_minute = -1;
    int64_t last_full_us = 0;
    int64_t graph_full_due_us = 0; // follow-up full refresh to draw the red temperature line
    int64_t last_partial_us = 0;
    int64_t screen_since_us = 0;   // when the current screen was entered (for the auto-return)
    screen_t last_screen, home;    // home: overview or dashboard, whichever was shown last
    settings_load_screen(&last_screen, &home);
    app_state_lock();
    last_screen = app_state()->screen;
    app_state_unlock();
    if (is_home_screen(last_screen)) {
        home = last_screen;
    }
    bool last_night = false;

    while (1) {
        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, pdMS_TO_TICKS(DISPLAY_CHECK_INTERVAL_MS));
        esp_task_wdt_reset();
        int64_t now_us = esp_timer_get_time();

        // Presses made during a (blocking) refresh are applied together here.
        int shorts = atomic_exchange(&s_short_presses, 0);
        int longs = atomic_exchange(&s_long_presses, 0);
        bool pressed = shorts > 0 || longs > 0;
        bool scale_by_button = false;
        if (pressed) {
            app_state_lock();
            app_state_t *st = app_state();
            if (longs > 0) {
                st->screen = (screen_t)((st->screen + longs) % SCREEN_COUNT);
            } else if (st->screen == SCREEN_DASHBOARD) {
                st->graph_scale = (graph_scale_t)((st->graph_scale + shorts) % GRAPH_SCALE_COUNT);
                scale_by_button = true;
            } else if (!is_home_screen(st->screen)) {
                st->screen = home;
            } // overview: just a redraw
            screen_t screen = st->screen;
            graph_scale_t scale = st->graph_scale;
            app_state_unlock();
            ESP_LOGI(TAG, "BOOT: %d short, %d long -> screen %s, graph scale %s", shorts, longs,
                     screen_name(screen), graph_scale_name(scale));
            s_night.button_wake_until = now_us + NIGHT_BUTTON_WAKE_US;
            net_publish_state();
        }

        app_state_t snap;
        app_state_snapshot(&snap);
        bool dark = dark_mode_active(&snap.settings);
        if (dark != snap.dark_active) {
            app_state_lock();
            app_state()->dark_active = dark;
            app_state_unlock();
            snap.dark_active = dark;
            ESP_LOGI(TAG, "dark mode %s", dark ? "on" : "off");
            net_publish_settings();
        }
        gfx_set_dark(dark);

        // Screen bookkeeping: auto-return to the home screen, remember the screen over power off
        if (pressed) {
            screen_since_us = now_us;
        }
        if (snap.screen == last_screen && !is_home_screen(snap.screen) &&
            now_us - screen_since_us >= SCREEN_TIMEOUT_US) {
            ESP_LOGI(TAG, "returning to the %s screen", screen_name(home));
            app_state_lock();
            app_state()->screen = home;
            app_state_unlock();
            snap.screen = home;
        }
        if (snap.screen != last_screen) {
            last_screen = snap.screen;
            screen_since_us = now_us;
            if (is_home_screen(snap.screen)) {
                home = snap.screen;
            }
            settings_save_screen(snap.screen, home);
            net_publish_settings();
        }

        // Wait for the first reading (or a sensor error) before the first screen.
        if (!has_displayed && snap.scd30_status == SENSOR_STATUS_STARTING && !pressed) {
            continue;
        }
        // Saved history waits for the clock (SNTP) to know how old it is: hold the first screen a
        // little so the graph appears at once instead of after a second full refresh.
        if (!has_displayed && !history_ready() && now_us < FIRST_SCREEN_HISTORY_WAIT_US && !pressed) {
            continue;
        }

        if (snap.scd30_status == SENSOR_STATUS_ERROR && is_home_screen(snap.screen)) {
            if (!error_shown) {
                ui_render_error(canvas, "SCD30 NOT FOUND", "Check wiring: SDA=IO0 SCL=IO1");
                if (epd_2in9_bwr_display(canvas->epd) == ESP_OK) {
                    has_displayed = true;
                    error_shown = true;
                    last_full_us = esp_timer_get_time();
                }
                shown = snap;
            }
            continue;
        }

        int64_t minute = wall_minute();
        bool night = night_mode_active(&snap, now_us, minute);
        if (night != last_night) {
            last_night = night;
            app_state_lock();
            app_state()->night_active = night;
            app_state_unlock();
            ESP_LOGI(TAG, "night mode %s", night ? "on" : "off");
            net_publish_settings();
        }
        snap.night_active = night;

        int link = ui_link_state(&snap);
        bool on_dashboard = snap.screen == SCREEN_DASHBOARD;
        bool on_home = is_home_screen(snap.screen); // shows the live values and the red HIGH badge
        const char *reason = NULL;
        bool full = false;

        if (!has_displayed || error_shown) {
            full = true;
            reason = "first screen";
        } else if (bits & APP_DISP_BIT_FULL) {
            full = true;
            reason = "requested";
        } else if (snap.dark_active != shown.dark_active) {
            full = true;
            reason = "dark mode";
        } else if (night && !shown.night_active) {
            full = true;
            reason = "night mode on";
        } else if (night) {
            if (now_us - last_full_us >= NIGHT_REFRESH_INTERVAL_US) {
                full = true;
                reason = "night 15 min";
            } else if (snap.screen != shown.screen) {
                reason = "screen"; // chosen in Home Assistant
            }
        } else if (now_us - last_full_us >= FULL_REFRESH_INTERVAL_US) {
            full = true;
            reason = "15 min clean-up";
        } else if (on_dashboard && graph_full_due_us && now_us >= graph_full_due_us && !pressed &&
                   snap.graph_scale == shown.graph_scale && snap.screen == shown.screen) {
            full = true;
            reason = "graph temperature line";
        } else if (on_home && snap.co2_valid && snap.co2_ppm >= APP_CO2_HIGH_PPM &&
                   !(shown.co2_valid && shown.co2_ppm >= APP_CO2_HIGH_PPM && shown.screen == snap.screen)) {
            full = true; // red "HIGH" badge appears: only a full refresh can draw red
            reason = "CO2 HIGH badge";
        } else if (pressed) {
            reason = "BOOT button";
        } else if (snap.screen != shown.screen) {
            reason = "screen";
        } else if (shown.night_active) {
            reason = "night mode off";
        } else if (bits & APP_DISP_BIT_REFRESH) {
            reason = "requested";
        } else if (minute != shown_minute) {
            reason = "clock";
        } else if (link != shown_link) {
            reason = "connection status";
        } else if (snap.screen == SCREEN_FORECAST && snap.forecast_rx_us != shown.forecast_rx_us) {
            reason = "forecast";
        } else if (on_home && snap.co2_valid && shown.co2_valid &&
                   changed(snap.co2_ppm, shown.co2_ppm, CO2_JUMP_PPM)) {
            reason = "CO2 jump";
        } else if (on_home && now_us - last_partial_us >= MIN_PARTIAL_INTERVAL_US) {
            reason = notable_change(&snap, &shown);
        }

        if (!reason) {
            continue;
        }

        bool scale_changed = on_dashboard && (snap.graph_scale != shown.graph_scale || scale_by_button);
        render(canvas, &snap, full);
        esp_err_t err = ESP_FAIL;
        int64_t t0 = esp_timer_get_time();
        if (!full) {
            err = epd_2in9_bwr_display_partial(canvas->epd);
            if (err == ESP_ERR_NOT_SUPPORTED) {
                ESP_LOGI(TAG, "new red content, using a full refresh");
                full = true;
            } else if (err != ESP_OK) {
                ESP_LOGW(TAG, "partial refresh failed (%s), doing a full refresh", esp_err_to_name(err));
                full = true;
            }
            if (full) {
                render(canvas, &snap, true); // redraw with fresh graph + red line
            }
        }
        if (full) {
            esp_task_wdt_reset(); // a full refresh blocks for up to ~20 s
            err = epd_2in9_bwr_display(canvas->epd);
        }
        int64_t done_us = esp_timer_get_time();
        ESP_LOGI(TAG, "%s refresh (%s, %s): %lld ms", full ? "full" : "partial", reason,
                 screen_name(snap.screen), (long long)((done_us - t0) / 1000));

        if ((err != ESP_OK) != snap.epd_error) { // shown on the system LED
            app_state_lock();
            app_state()->epd_error = err != ESP_OK;
            app_state_unlock();
        }
        if (err == ESP_OK) {
            has_displayed = true;
            error_shown = false;
            shown = snap;
            shown_link = link;
            shown_minute = minute;
            if (full) {
                last_full_us = done_us;
                graph_full_due_us = 0;
            } else if (on_dashboard && (scale_changed || ui_graph_needs_full_refresh())) {
                // New scale drawn with a black temperature line: make it red once BOOT is idle
                if (scale_changed || !graph_full_due_us) {
                    graph_full_due_us = done_us + GRAPH_RED_DELAY_US;
                }
            }
            last_partial_us = done_us;
        } else {
            ESP_LOGE(TAG, "EPD update failed: %s", esp_err_to_name(err));
        }
    }
}

void display_start(gfx_canvas_t *canvas)
{
    xTaskCreate(display_task, "display", 6144, canvas, 5, &s_display_task);
    boot_button_init();
}
