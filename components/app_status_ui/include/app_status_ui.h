// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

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

/** Set the dedicated Wi-Fi line, e.g. "Wi-Fi HiWiFi", "Wi-Fi off".
 *
 *  Kept separate from the status line so a later stage (OTA, WebSocket) cannot
 *  overwrite the connectivity information and make the user think provisioning
 *  failed. */
esp_err_t app_status_ui_set_wifi(app_status_ui_handle_t h, const char *text);

/** Set the six-digit code; pass "" to clear. Must be called on the UI loop. */
esp_err_t app_status_ui_set_code(app_status_ui_handle_t h, const char *six_digits);

/** Choose between the avatar page and the activation page.
 *
 *  The activation page shows the six-digit code large, because until the device
 *  is bound nothing else on screen matters; the avatar page shows the digital
 *  human with the status and Wi-Fi lines beneath it. Both pages share the
 *  CHANGE WIFI control. Must be called on the UI loop (render task). */
esp_err_t app_status_ui_set_activation_mode(app_status_ui_handle_t h, bool activation);

/** Show or hide the open-mouth sprite over the avatar.
 *
 *  A single open-mouth overlay is swapped against the closed avatar by the
 *  caller; at the compositor's frame rate a fixed sprite toggled a few times a
 *  second reads as speech, while a real animation would need far more frames
 *  than the ui_apps partition can hold. Must be called on the UI loop. */
esp_err_t app_status_ui_set_mouth_open(app_status_ui_handle_t h, bool open);

/** True when @p event is the status page's CHANGE WIFI tap.
 *
 *  A GSP instance has one application event callback, so the composition root
 *  registers it once and routes: this predicate claims the button, everything
 *  else goes to the Wi-Fi picker. */
bool app_status_ui_is_change_wifi_event(const esp_gsp_event_t *event);

void app_status_ui_destroy(app_status_ui_handle_t *h);

#ifdef __cplusplus
}
#endif
