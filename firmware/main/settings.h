#pragma once

#include "app_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Load the user settings from NVS into app_state()->settings (defaults when none saved). */
void settings_init(void);

/** Save app_state()->settings to NVS (call after changing it, without holding the state lock). */
void settings_save(void);

/** Screen shown last and the last "home" screen (overview or dashboard), kept over power off. */
void settings_load_screen(screen_t *screen, screen_t *home);
void settings_save_screen(screen_t screen, screen_t home);

/** Save app_state()->sps30_enabled (particle sensor fan on/off) to NVS. */
void settings_save_sps30_enabled(void);

#ifdef __cplusplus
}
#endif
