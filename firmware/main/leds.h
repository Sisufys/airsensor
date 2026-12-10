#pragma once

#include "soc/gpio_num.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start the status LED task: 3 x WS2812B-2020 chained on one data pin.
 * LED 1 = system (boot, SPS30 measuring, device fault), LED 2 = particles, LED 3 = CO2.
 * The boot effect is one pass of a glow over the LEDs, repeated while leds_boot_done() has not
 * been called. Needs app_state_init() first.
 */
void leds_start(gpio_num_t data_gpio);

/** Boot finished: show the live state once the current pass of the boot effect ends. */
void leds_boot_done(void);

#ifdef __cplusplus
}
#endif
