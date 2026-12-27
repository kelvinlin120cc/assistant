// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Status scene: a home screen with the digital human and the two controls the
 *  product needs, plus a settings page behind the gear icon. The settings page
 *  carries the two pieces of configuration the user may need: the network the
 *  device is on, and the xiaozhi platform activation code.
 *  Ownership of `ui` stays with the caller. */
typedef struct app_status_ui *app_status_ui_handle_t;

/** Open this component's compiled GSP bundle. Fills out_config on success.
 *  Call before app_display_init()/esp_gsp_esp_lcd_start(), like ui_bundle_open(). */
esp_err_t app_status_ui_open_bundle(esp_gsp_config_t *out_config);

esp_err_t app_status_ui_create(esp_gsp_handle_t ui, app_status_ui_handle_t *out);

/** Which page of the status scene is showing. */
typedef enum {
    APP_STATUS_PAGE_HOME = 0,   /**< Avatar with the settings and microphone controls. */
    APP_STATUS_PAGE_SETTINGS,   /**< Network status, activation code, retry. */
    APP_STATUS_PAGE_CHAT,       /**< Live speech-to-text transcript. */
} app_status_page_t;

/** What the activation section of the settings page is showing.
 *
 *  These are wire failures and platform answers, not UI details: CODE means the
 *  six digits are valid and the platform is still waiting for them, BOUND means
 *  the platform confirmed the binding, FAILED means the code could not be
 *  fetched at all (offer a retry), OFFLINE means there is no network yet. */
typedef enum {
    APP_STATUS_ACT_CODE = 0,   /**< Six digits on screen, not yet activated. */
    APP_STATUS_ACT_BOUND,      /**< Activation completed. */
    APP_STATUS_ACT_FAILED,     /**< The code could not be fetched. */
    APP_STATUS_ACT_OFFLINE,    /**< No network, so no code yet. */
} app_status_activation_t;

/** Show the home page or the settings page. Called on the UI loop. */
esp_err_t app_status_ui_show_page(app_status_ui_handle_t h, app_status_page_t page);

/** Set the status line kept for diagnostics; it is not drawn.
 *
 *  The settings page shows configuration only, so state reporting moved to the
 *  microphone icon and the activation section. The setter stays because many
 *  call sites still record progress through it. */
esp_err_t app_status_ui_set_status(app_status_ui_handle_t h, const char *text);

/** Update the network card: name, state line and signal bars.
 *
 *  @param connected  true when the station has an address.
 *  @param ssid       Connected network name; ignored when @p connected is false.
 *  @param bars       Signal strength 0-4, 0 shows an empty indicator. */
esp_err_t app_status_ui_set_network(app_status_ui_handle_t h, bool connected,
                                    const char *ssid, unsigned bars);

/** Update the home page's top-right battery indicator.
 *
 *  @param percent  State of charge 0-100; a negative value hides the icon when
 *                  no gauge reading is available.
 *  @param charging true draws the charging icon instead of the level. */
esp_err_t app_status_ui_set_battery(app_status_ui_handle_t h, int percent, bool charging);

/** Select the activation section and, for @p APP_STATUS_ACT_CODE, its digits.
 *
 *  @param state  Which section to show.
 *  @param code   Six digits for ACT_CODE; NULL or "" elsewhere. */
esp_err_t app_status_ui_set_activation(app_status_ui_handle_t h,
                                       app_status_activation_t state, const char *code);

/** Refresh the chat transcript from app_chat_log. Show the newest entries at
 *  the bottom, oldest at the top; rows without a message are hidden. */
esp_err_t app_status_ui_set_chat_messages(app_status_ui_handle_t h);
esp_err_t app_status_ui_set_chat_mic_active(app_status_ui_handle_t h, bool active);

/** Reflect whether a conversation is running by swapping the microphone icon.
 *
 *  The icon is the only feedback on the home page: idle is a neutral disc, active
 *  the accent colour, so a tap that started listening is visible immediately. */
esp_err_t app_status_ui_set_mic_active(app_status_ui_handle_t h, bool active);

/** Whether the home page's microphone and chat controls are usable.
 *
 *  Before Wi-Fi is configured and the device is bound to the xiaozhi platform
 *  these two icons render greyed out; the gear stays active so the user can
 *  reach configuration. */
esp_err_t app_status_ui_set_home_ready(app_status_ui_handle_t h, bool ready);

/** Refresh the volume card: slider position, mute icon and readout.
 *
 *  @param volume  Speaker volume 0-100; the slider position is remembered while
 *                 muted, so dragging it also un-mutes (the caller decides that
 *                 policy, this only draws what it is told).
 *  @param muted   true draws the muted icon and "已静音" instead of the
 *                 percentage. */
esp_err_t app_status_ui_set_volume(app_status_ui_handle_t h, int volume, bool muted);

/** Event predicates for the composition root's single GSP callback.
 *
 *  A GSP instance exposes one application event callback, so `main` registers it
 *  once and routes: these claim their control, everything else goes to the Wi-Fi
 *  picker. */
bool app_status_ui_is_settings_event(const esp_gsp_event_t *event);
bool app_status_ui_is_back_event(const esp_gsp_event_t *event);
bool app_status_ui_is_mic_event(const esp_gsp_event_t *event);
bool app_status_ui_is_chat_event(const esp_gsp_event_t *event);
bool app_status_ui_is_chat_back_event(const esp_gsp_event_t *event);
bool app_status_ui_is_chat_mic_event(const esp_gsp_event_t *event);
bool app_status_ui_is_wifi_card_event(const esp_gsp_event_t *event);
bool app_status_ui_is_retry_event(const esp_gsp_event_t *event);
/** The volume slider committed a new value: event->arg is the value (0-100). */
bool app_status_ui_is_volume_event(const esp_gsp_event_t *event);
/** The speaker icon on the volume card was tapped: toggle mute. */
bool app_status_ui_is_volume_mute_event(const esp_gsp_event_t *event);

void app_status_ui_destroy(app_status_ui_handle_t *h);

#ifdef __cplusplus
}
#endif
