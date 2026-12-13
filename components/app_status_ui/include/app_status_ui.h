// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Status scene: a home screen with the digital human and the two controls the
 *  product needs, plus a settings page behind the gear icon. Device code and
 *  Wi-Fi details live on the settings page so the home screen stays clean.
 *  Ownership of `ui` stays with the caller. */
typedef struct app_status_ui *app_status_ui_handle_t;

/** Open this component's compiled GSP bundle. Fills out_config on success.
 *  Call before app_display_init()/esp_gsp_esp_lcd_start(), like ui_bundle_open(). */
esp_err_t app_status_ui_open_bundle(esp_gsp_config_t *out_config);

esp_err_t app_status_ui_create(esp_gsp_handle_t ui, app_status_ui_handle_t *out);

/** Which page of the status scene is showing. */
typedef enum {
    APP_STATUS_PAGE_HOME = 0,   /**< Avatar with the settings and microphone controls. */
    APP_STATUS_PAGE_SETTINGS,   /**< Wi-Fi status, device code, CHANGE WIFI. */
} app_status_page_t;

/** Show the home page or the settings page. Called on the UI loop. */
esp_err_t app_status_ui_show_page(app_status_ui_handle_t h, app_status_page_t page);

/** Set the status line shown on the settings page, e.g. "Waiting for binding". */
esp_err_t app_status_ui_set_status(app_status_ui_handle_t h, const char *text);

/** Set the Wi-Fi line shown on the settings page, e.g. "Wi-Fi HiWiFi", "Wi-Fi off".
 *
 *  Kept separate from the status line so a later stage (OTA, WebSocket) cannot
 *  overwrite the connectivity information and make the user think provisioning
 *  failed. */
esp_err_t app_status_ui_set_wifi(app_status_ui_handle_t h, const char *text);

/** Set the six-digit code shown on the settings page; pass "" to clear. */
esp_err_t app_status_ui_set_code(app_status_ui_handle_t h, const char *six_digits);

/** Reflect whether a conversation is running by swapping the microphone icon.
 *
 *  The icon is the only feedback on the home page: idle is a neutral disc, active
 *  the accent colour, so a tap that started listening is visible immediately. */
esp_err_t app_status_ui_set_mic_active(app_status_ui_handle_t h, bool active);

/** Event predicates for the composition root's single GSP callback.
 *
 *  A GSP instance exposes one application event callback, so `main` registers it
 *  once and routes: these claim their control, everything else goes to the Wi-Fi
 *  picker. */
bool app_status_ui_is_change_wifi_event(const esp_gsp_event_t *event);
bool app_status_ui_is_settings_event(const esp_gsp_event_t *event);
bool app_status_ui_is_back_event(const esp_gsp_event_t *event);
bool app_status_ui_is_mic_event(const esp_gsp_event_t *event);

void app_status_ui_destroy(app_status_ui_handle_t *h);

#ifdef __cplusplus
}
#endif
