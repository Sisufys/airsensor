#include "leds.h"

#include <math.h>
#include <string.h>
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_state.h"

static const char *TAG = "leds";

// Position in the chain
#define LED_SYSTEM 0
#define LED_SPS    1
#define LED_CO2    2
#define LED_COUNT  3

// Brightness of the brightest channel, in WS2812 levels (0..255). Everything scales from this.
// Level 1 is the dimmest the LED can do by itself; fractions come from the sub-frames below.
#define LED_PEAK        1.0f
#define LED_FAULT_LEVEL 0.25f // solid fault red, relative to LED_PEAK

// Dimming below level 1: each frame is sent as SUBFRAMES fast sub-frames and a channel is lit in
// only some of them, giving steps of 1/SUBFRAMES level. The slowest pattern repeats every frame
// (62.5 Hz). The RMT peripheral times the sub-frames: each one is padded to SUBFRAME_US on the wire
// and a whole frame of them is queued in the driver, so task scheduling cannot stretch one (that
// shows as shimmer in dim fades). SUBFRAMES must be a power of two.
#define SUBFRAMES       8
#define SUBFRAME_US     2000
#define REFRESH_US      (1LL * 1000000) // resend an unchanged frame this often (LED glitch / late 5 V)

// Fades are linear: one brightness step (1/SUBFRAMES level) per frame on the channel with the
// furthest to go, the other channels of that LED in proportion. A step may last at most this long.
#define FADE_STEP_US    20000
_Static_assert(SUBFRAMES * SUBFRAME_US <= FADE_STEP_US, "a frame is longer than a fade step may last");

// Boot: a glow passes once over the LEDs, each one ramping up to BOOT_PEAK (WS2812 levels) and
// back down at one fade step per frame. The peak therefore sets how long a pass takes:
// 6 levels = 48 steps = 0.77 s per ramp, 3.1 s for the pass.
#define BOOT_PEAK       6.0f
#define BOOT_RAMP_US    ((int64_t)(BOOT_PEAK * SUBFRAMES) * SUBFRAMES * SUBFRAME_US)
#define BOOT_PASS_US    ((LED_COUNT + 1) * BOOT_RAMP_US)
#define DONE_HOLD_US    (1LL * 1000000) // green after an SPS30 measurement

// Thresholds, with hysteresis
#define CO2_CLEAR_PPM   (APP_CO2_HIGH_PPM - 50)
#define PM25_BAD        35.0f   // ug/m3
#define PM25_CLEAR      30.0f
#define PM10_BAD        100.0f
#define PM10_CLEAR      85.0f

// WS2812B bit timing (ns). The diode + 10 k pull-up level shifter on LED_CTRL has a slow rising
// edge, which shortens every high pulse at the LED: the highs are on the long side for that.
// Wrong colours / white / nothing: lengthen the highs and shorten the lows by the same amount.
#define WS_T0H_NS   400
#define WS_T0L_NS   850
#define WS_T1H_NS   800
#define WS_T1L_NS   450
#define WS_RESET_US 300
#define RMT_RES_HZ  10000000 // 1 tick = 100 ns
#define NS_TO_TICKS(ns) ((ns) / 100)
#define US_TO_TICKS(us) ((us) * (RMT_RES_HZ / 1000000))
#define WS_BIT_TICKS    (NS_TO_TICKS(WS_T0H_NS) + NS_TO_TICKS(WS_T0L_NS))
// Low time after the data that fills the sub-frame; it is also the WS2812 reset
#define WS_PAD_TICKS    (US_TO_TICKS(SUBFRAME_US) - LED_COUNT * 24 * WS_BIT_TICKS)

_Static_assert(NS_TO_TICKS(WS_T1H_NS) + NS_TO_TICKS(WS_T1L_NS) == WS_BIT_TICKS, "0 and 1 bits must be equally long");
_Static_assert(WS_PAD_TICKS >= US_TO_TICKS(WS_RESET_US), "SUBFRAME_US too short for the data and the reset");
_Static_assert(WS_PAD_TICKS <= 2 * 32767, "SUBFRAME_US too long for one RMT symbol");

typedef struct {
    float r, g, b; // relative to LED_PEAK: 0..1, more only in the boot effect
} rgb_t;

static const rgb_t BLACK = {0, 0, 0};
static const rgb_t RED = {1.0f, 0, 0};
static const rgb_t GREEN = {0, 1.0f, 0};
static const rgb_t BLUE = {0, 0.05f, 1.0f};
// Green is far stronger than red on these LEDs. 0.25 is 2 of the 8 sub-frames at LED_PEAK 1: an
// even 125 Hz pattern. 0.125 is redder, 0.375 yellower, both with a 62.5 Hz part.
static const rgb_t ORANGE = {1.0f, 0.25f, 0};
static const rgb_t BOOT_GLOW = {0.45f, 0.8f, 1.0f};

static rmt_channel_handle_t s_chan;
static rmt_encoder_handle_t s_encoder;
static volatile bool s_boot_done;

// ---------------------------------------------------------------------------
// WS2812 output
// ---------------------------------------------------------------------------

static const rmt_symbol_word_t s_ws_zero = {
    .level0 = 1, .duration0 = NS_TO_TICKS(WS_T0H_NS),
    .level1 = 0, .duration1 = NS_TO_TICKS(WS_T0L_NS),
};
static const rmt_symbol_word_t s_ws_one = {
    .level0 = 1, .duration0 = NS_TO_TICKS(WS_T1H_NS),
    .level1 = 0, .duration1 = NS_TO_TICKS(WS_T1L_NS),
};
static const rmt_symbol_word_t s_ws_pad = {
    .level0 = 0, .duration0 = WS_PAD_TICKS / 2,
    .level1 = 0, .duration1 = WS_PAD_TICKS - WS_PAD_TICKS / 2,
};

static size_t ws_encode(const void *data, size_t data_size, size_t symbols_written, size_t symbols_free,
                        rmt_symbol_word_t *symbols, bool *done, void *arg)
{
    if (symbols_free < 8) {
        return 0;
    }
    size_t pos = symbols_written / 8;
    const uint8_t *bytes = data;
    if (pos < data_size) {
        size_t n = 0;
        for (int mask = 0x80; mask != 0; mask >>= 1) {
            symbols[n++] = (bytes[pos] & mask) ? s_ws_one : s_ws_zero;
        }
        return n;
    }
    symbols[0] = s_ws_pad;
    *done = true;
    return 1;
}

// Queue one sub-frame; waits while the driver's queue is full. grb must stay valid until it is sent.
static bool ws_queue(const uint8_t *grb)
{
    static bool logged;
    static const rmt_transmit_config_t tx_cfg = {.loop_count = 0};
    esp_err_t err = rmt_transmit(s_chan, s_encoder, grb, LED_COUNT * 3, &tx_cfg);
    if (err != ESP_OK && !logged) {
        logged = true;
        ESP_LOGW(TAG, "LED update failed: %s", esp_err_to_name(err));
    }
    return err == ESP_OK;
}

// ---------------------------------------------------------------------------
// What to show
// ---------------------------------------------------------------------------

static rgb_t scale(rgb_t c, float k)
{
    return (rgb_t){c.r * k, c.g * k, c.b * k};
}

// Glow travelling LED 1 -> 2 -> 3, from all dark to all dark; t_us is the time into the pass
static void boot_targets(int64_t t_us, rgb_t out[LED_COUNT])
{
    float pos = (float)t_us / BOOT_RAMP_US - 1.0f;
    for (int i = 0; i < LED_COUNT; i++) {
        float level = 1.0f - fabsf(pos - i);
        out[i] = scale(BOOT_GLOW, level > 0 ? level * (BOOT_PEAK / LED_PEAK) : 0.0f);
    }
}

static void live_targets(int64_t now_us, rgb_t out[LED_COUNT])
{
    static bool co2_high, pm_bad;
    static enum { SYS_IDLE, SYS_SENSING, SYS_DONE } sys;
    static int64_t done_us;

    app_state_lock();
    const app_state_t *st = app_state();
    sensor_status_t scd30_status = st->scd30_status;
    bool co2_valid = st->co2_valid;
    float co2 = st->co2_ppm;
    sps30_status_t sps30_status = st->sps30_status;
    bool measuring = st->sps30_measuring;
    bool pm_valid = st->pm_valid;
    float pm25 = st->pm2_5, pm10 = st->pm10;
    bool night = st->night_active;
    bool epd_error = st->epd_error;
    app_state_unlock();

    // CO2
    if (!co2_valid) {
        co2_high = false;
    } else if (co2 >= APP_CO2_HIGH_PPM) {
        co2_high = true;
    } else if (co2 < CO2_CLEAR_PPM) {
        co2_high = false;
    }
    if (scd30_status == SENSOR_STATUS_ERROR) {
        out[LED_CO2] = scale(RED, LED_FAULT_LEVEL);
    } else if (co2_high) {
        out[LED_CO2] = ORANGE;
    } else {
        out[LED_CO2] = BLACK;
    }

    // Particles
    if (!pm_valid) {
        pm_bad = false;
    } else if (pm25 >= PM25_BAD || pm10 >= PM10_BAD) {
        pm_bad = true;
    } else if (pm25 < PM25_CLEAR && pm10 < PM10_CLEAR) {
        pm_bad = false;
    }
    if (sps30_status == SPS30_STATUS_ABSENT) {
        out[LED_SPS] = scale(RED, LED_FAULT_LEVEL);
    } else if (pm_bad) {
        out[LED_SPS] = ORANGE;
    } else {
        out[LED_SPS] = BLACK;
    }

    // System: SPS30 measurement in progress / done, device fault
    if (measuring) {
        sys = SYS_SENSING;
    } else if (sys == SYS_SENSING) {
        if (sps30_status == SPS30_STATUS_OK && pm_valid) {
            sys = SYS_DONE;
            done_us = now_us;
        } else {
            sys = SYS_IDLE; // sensor lost or switched off mid-measurement
        }
    } else if (sys == SYS_DONE && now_us - done_us >= DONE_HOLD_US) {
        sys = SYS_IDLE;
    }
    if (epd_error) {
        out[LED_SYSTEM] = scale(RED, LED_FAULT_LEVEL);
    } else if (sys == SYS_SENSING) {
        out[LED_SYSTEM] = BLUE;
    } else if (sys == SYS_DONE) {
        out[LED_SYSTEM] = GREEN;
    } else {
        out[LED_SYSTEM] = BLACK;
    }

    if (night) {
        for (int i = 0; i < LED_COUNT; i++) {
            out[i] = BLACK;
        }
    }
}

// ---------------------------------------------------------------------------
// Task
// ---------------------------------------------------------------------------

// Move cur (r, g, b in 0..255) one frame towards target, in a straight line
static void fade(float cur[3], rgb_t target)
{
    float d[3] = {target.r * LED_PEAK - cur[0], target.g * LED_PEAK - cur[1], target.b * LED_PEAK - cur[2]};
    float steps = fmaxf(fabsf(d[0]), fmaxf(fabsf(d[1]), fabsf(d[2]))) * SUBFRAMES;
    float k = steps > 1.0f ? 1.0f / steps : 1.0f; // the last step lands exactly on the target
    for (int c = 0; c < 3; c++) {
        cur[c] += d[c] * k;
    }
}

// Brightness in steps of 1/SUBFRAMES level
static int quantize(float v)
{
    int q = (int)lroundf(v * SUBFRAMES);
    return q < 0 ? 0 : q > 255 * SUBFRAMES ? 255 * SUBFRAMES : q;
}

// Sub-frame k of a channel at q steps. The extra sub-frames are spread evenly (bit-reversed order).
static uint8_t subframe_level(int q, int k)
{
    int rank = 0;
    for (int bit = 1, rev = SUBFRAMES >> 1; bit < SUBFRAMES; bit <<= 1, rev >>= 1) {
        if (k & bit) {
            rank |= rev;
        }
    }
    return (uint8_t)(q / SUBFRAMES + ((q % SUBFRAMES) > rank ? 1 : 0));
}

static void led_task(void *arg)
{
    // Two frames of sub-frames, used in turn: the driver still reads the previous frame while the
    // next one is filled. When the last sub-frame of a frame is accepted, the frame before it is out.
    static uint8_t frames[2][SUBFRAMES][LED_COUNT * 3];
    int fill = 0;

    float cur[LED_COUNT][3] = {0}; // r, g, b in 0..255
    int q[LED_COUNT * 3];          // the frame, in wire order (g, r, b)
    uint8_t sent[LED_COUNT * 3];   // what the LEDs hold
    memset(sent, 0xFF, sizeof(sent)); // force the first frame out

    int64_t pass_us = esp_timer_get_time(); // start of the current boot pass
    bool booting = true;
    int64_t last_tx_us = 0;

    while (1) {
        int64_t now_us = esp_timer_get_time();
        rgb_t target[LED_COUNT];
        if (booting && now_us - pass_us >= BOOT_PASS_US) { // only whole passes
            booting = !s_boot_done;
            pass_us += BOOT_PASS_US;
        }
        if (booting) {
            boot_targets(now_us - pass_us, target);
        } else {
            live_targets(now_us, target);
        }
        for (int i = 0; i < LED_COUNT; i++) {
            fade(cur[i], target[i]);
            q[i * 3 + 0] = quantize(cur[i][1]);
            q[i * 3 + 1] = quantize(cur[i][0]);
            q[i * 3 + 2] = quantize(cur[i][2]);
        }

        uint8_t (*frame)[LED_COUNT * 3] = frames[fill];
        bool still = true;
        for (int sub = 0; sub < SUBFRAMES; sub++) {
            for (int i = 0; i < LED_COUNT * 3; i++) {
                frame[sub][i] = subframe_level(q[i], sub);
            }
            still = still && memcmp(frame[sub], sent, sizeof(sent)) == 0;
        }
        if (still && now_us - last_tx_us < REFRESH_US) {
            vTaskDelay(pdMS_TO_TICKS(20)); // nothing to change: leave the LEDs alone
            continue;
        }

        bool ok = true;
        for (int sub = 0; sub < SUBFRAMES && ok; sub++) {
            ok = ws_queue(frame[sub]); // paces the loop: one frame per SUBFRAMES * SUBFRAME_US
        }
        if (!ok) {
            rmt_tx_wait_all_done(s_chan, 100); // nothing may still point into the frames
            memset(sent, 0xFF, sizeof(sent));
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        memcpy(sent, frame[SUBFRAMES - 1], sizeof(sent));
        last_tx_us = now_us;
        fill ^= 1;
    }
}

void leds_start(gpio_num_t data_gpio)
{
    // 96 symbols hold a whole sub-frame (72 bits + padding), so it is sent without a refill interrupt.
    // The driver starts the next queued sub-frame from its interrupt, right after the previous one.
    rmt_tx_channel_config_t chan_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .gpio_num = data_gpio,
        .mem_block_symbols = 96,
        .resolution_hz = RMT_RES_HZ,
        .trans_queue_depth = SUBFRAMES,
    };
    const rmt_simple_encoder_config_t enc_cfg = {
        .callback = ws_encode,
        .min_chunk_size = 8,
    };
    esp_err_t err = rmt_new_tx_channel(&chan_cfg, &s_chan);
    if (err == ESP_OK) {
        err = rmt_new_simple_encoder(&enc_cfg, &s_encoder);
    }
    if (err == ESP_OK) {
        err = rmt_enable(s_chan);
    }
    if (err != ESP_OK) { // the device works without its LEDs
        ESP_LOGE(TAG, "LED init failed: %s", esp_err_to_name(err));
        return;
    }
    xTaskCreate(led_task, "led", 3072, NULL, 10, NULL); // above the other tasks: the queue never runs dry
}

void leds_boot_done(void)
{
    s_boot_done = true;
}
