// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"
#include "esp_gsp_esp_lcd.h"
#include "esp_lcd_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize the BSP display and optional touch; fill non-NULL out_config.
 * Call once at boot before GSP; hardware ownership and timing: ../README.md.
 * Returns ESP_OK or an initialization error; output unchanged on failure. */
esp_err_t app_display_init(esp_gsp_esp_lcd_config_t *out_config);

/** Return the BSP touch handle owned by app_display, or NULL when absent.
 *  The application polls it and forwards samples to GSP via
 *  esp_gsp_inject_touch(); GSP's built-in touch polling is disabled. */
esp_lcd_touch_handle_t app_display_get_touch(void);

#ifdef __cplusplus
}
#endif
