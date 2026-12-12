// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"
#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Minimal protocol-status UI (not an avatar). Shows connection phase and the
 *  six-digit activation code. Ownership of `ui` stays with the caller. */
typedef struct app_status_ui *app_status_ui_handle_t;

/** Open this component's compiled GSP bundle. Fills out_config on success.
 *  Call before app_display_init()/esp_gsp_esp_lcd_start(), like ui_bundle_open(). */
esp_err_t app_status_ui_open_bundle(esp_gsp_config_t *out_config);

esp_err_t app_status_ui_create(esp_gsp_handle_t ui, app_status_ui_handle_t *out);

/** Set the status line, e.g. "Provisioning", "Waiting for binding". */
esp_err_t app_status_ui_set_status(app_status_ui_handle_t h, const char *text);

/** Set the six-digit code; pass "" to clear. Must be called on the UI loop. */
esp_err_t app_status_ui_set_code(app_status_ui_handle_t h, const char *six_digits);

void app_status_ui_destroy(app_status_ui_handle_t *h);

#ifdef __cplusplus
}
#endif
