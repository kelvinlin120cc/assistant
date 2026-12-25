// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

/** On-device Wi-Fi picker: AP list -> password entry -> result.
 *
 * Owns no Wi-Fi state. The composition root supplies the AP snapshot and
 * performs the (blocking) connect, so this component never includes driver
 * headers and stays testable in the simulator. */

typedef struct app_wifi_ui *app_wifi_ui_handle_t;

/** Which page the picker is showing. */
typedef enum {
    APP_WIFI_UI_PAGE_LIST = 0,
    APP_WIFI_UI_PAGE_PASSWORD,
} app_wifi_ui_page_t;

/** Why the picker is asking the application to act. */
typedef enum {
    /** A row was tapped. @c ssid is set, @c needs_password says whether the
     *  UI already moved to the password page. When a saved credential was
     *  reused, @c needs_password is false and @c password holds that saved
     *  password (empty for an open network); otherwise @c password is NULL. */
    APP_WIFI_UI_EVENT_SSID_PICKED = 0,
    /** The keypad's OK was pressed. @c password holds the typed text; the
     *  application must validate it off the UI task. */
    APP_WIFI_UI_EVENT_PASSWORD_SUBMIT,
    /** The user asked to rescan (list page refresh affordance). */
    APP_WIFI_UI_EVENT_RESCAN,
    /** BACK was pressed on the list page: leave the picker. Pressing BACK on
     *  the password page is handled inside the picker and reports nothing. */
    APP_WIFI_UI_EVENT_BACK,
} app_wifi_ui_event_t;

/** Event payload. Pointers are valid only for the duration of the callback. */
typedef struct {
    app_wifi_ui_event_t type;
    const char *ssid;       /**< NUL-terminated; never NULL for SSID_PICKED. */
    const char *password;   /**< NUL-terminated; never NULL for PASSWORD_SUBMIT. */
    bool needs_password;
} app_wifi_ui_event_data_t;

/** Runs on the GSP render task. Must not block or call back into this API. */
typedef void (*app_wifi_ui_cb_t)(const app_wifi_ui_event_data_t *event,
                                 void *ctx);

/** Runs on the GSP render task once the picker has really bound its list,
 *  i.e. after the wifi_select scene became current and the compiled
 *  directory resolved ap_list. Reports success or the bind error.
 *
 *  The caller must not touch picker setters before this fires: the list
 *  binding only exists after the scene is live. */
typedef void (*app_wifi_ui_ready_cb_t)(esp_err_t result, void *ctx);

/** Optional raw pointer sample, before the picker's own gesture routing.
 *  Used by the composition root for diagnostics and scene-level fallbacks. */
typedef void (*app_wifi_ui_pointer_cb_t)(int32_t x, int32_t y, bool pressed,
                                         void *ctx);

typedef struct {
    app_wifi_ui_cb_t on_event;
    void *event_ctx;
    /** Optional. Fires from the render task when the deferred bind settles. */
    app_wifi_ui_ready_cb_t on_ready;
    void *ready_ctx;
    /** Optional. Fires from the render task for every mapped touch sample. */
    app_wifi_ui_pointer_cb_t on_pointer;
    void *pointer_ctx;
} app_wifi_ui_config_t;

/** Create the picker over an already-started GSP instance.
 *
 *  The scene ships inside the application's single ui_apps bundle, so this
 *  component has no open_bundle(): the bundle owner (app_status_ui) opens it
 *  once at boot and hands the instance to every screen.
 *
 *  BINDING IS DEFERRED. esp_gsp_goto_scene() is asynchronous and
 *  esp_gsp_list_bind_component() resolves its template through the CURRENT
 *  scene directory, so binding right after the goto fails while the old
 *  scene is still current. This call therefore only registers the scene
 *  listener; the ap_list bind runs when ESP_GSP_EVENT_SCENE_CHANGED reports
 *  the wifi_select scene, then @c config->on_ready fires with the outcome.
 *  Until then every setter on the returned handle is a safe no-op.
 *
 *  Navigation is the caller's job: it must still goto the wifi_select scene
 *  before or after this call. */
esp_err_t app_wifi_ui_create(esp_gsp_handle_t ui,
                             const app_wifi_ui_config_t *config,
                             app_wifi_ui_handle_t *out);

/** Apply one GSP application event to the picker.
 *
 *  A GSP instance has a single application callback and the status page owns
 *  its own control, so the composition root registers the callback once and
 *  forwards every event here. SCENE_CHANGED drives the deferred list bind;
 *  CALL events drive row taps and the keypad's OK. Returns ESP_ERR_INVALID_ARG
 *  for a NULL handle or event; unhandled events return ESP_OK. */
esp_err_t app_wifi_ui_handle_gsp_event(app_wifi_ui_handle_t h,
                                       const esp_gsp_event_t *event);

/** Replace the visible AP list. Safe from any task.
 *
 * @param aps   Entries to render; copied before this call returns.
 * @param count Number of entries (0 shows the "Scanning..." hint).
 */
esp_err_t app_wifi_ui_set_ap_list(app_wifi_ui_handle_t h,
                                  const void *aps, size_t count);

/** Mark which row is the network the device is configured for.
 *
 *  Drawn as the "saved network" card and a per-row badge. The application
 *  passes the saved SSID before showing the list: opening the picker stops the
 *  station, so the picker cannot read a live association to decide this itself.
 *  NULL or "" hides the card and clears the mark.
 *
 *  Safe from any task and before the deferred bind settles. */
esp_err_t app_wifi_ui_set_current_ssid(app_wifi_ui_handle_t h, const char *ssid);

/** Update the "Scanning..." / status line on the list page. */
esp_err_t app_wifi_ui_set_list_hint(app_wifi_ui_handle_t h, const char *text);

/** Set the phone-portal hint in the list page footer.
 *
 *  The compiled label cannot name the real SoftAP: its suffix is derived from
 *  the MAC. The composition root replaces it once the picker is ready, and
 *  passes NULL to hide it when a saved network exists. No-op before the
 *  deferred bind settles. */
esp_err_t app_wifi_ui_set_portal_hint(app_wifi_ui_handle_t h, const char *text);

/** Show the password page for @p ssid, clearing any previous input. */
esp_err_t app_wifi_ui_show_password(app_wifi_ui_handle_t h, const char *ssid);

/** Require manual password entry on the next selection of @p ssid.
 *
 *  Called after a saved credential was rejected by the AP, so the user can
 *  enter the router's current password instead of reusing a stale one.
 *  Showing the password page for @p ssid clears this override. Safe from any
 *  task; NULL or "" clears all overrides. */
esp_err_t app_wifi_ui_force_password_prompt(app_wifi_ui_handle_t h, const char *ssid);

/** Return to the list page. */
esp_err_t app_wifi_ui_show_list(app_wifi_ui_handle_t h);

/** Report the outcome of a connect attempt: shown on whichever page is
 *  current, and returns to the list page when @p ok is false. */
esp_err_t app_wifi_ui_show_result(app_wifi_ui_handle_t h, bool ok,
                                  const char *message);

/** Handle a raw logical press-release coordinate from the board's touch
 *  poller. When GSP runs with its own touch handle detached, injected pointers
 *  do not reach esp_gsp_set_pointer_observer(), so the row-tap fallback needs
 *  an explicit entry point. Coordinates are in scene pixels. */
void app_wifi_ui_handle_raw_tap(app_wifi_ui_handle_t h, int32_t x, int32_t y);

/** Drop the picker. Safe to call before the deferred bind settled.
 *
 *  esp-gsp has no list unbind API: a binding lives as long as the UI
 *  instance. free()ing a handle that still owns a live list binding would
 *  leave the framework calling into freed memory, so this function is only
 *  intended for teardown at shutdown. Prefer keeping one picker alive and
 *  showing/hiding its scene. */
void app_wifi_ui_destroy(app_wifi_ui_handle_t *h);

#ifdef __cplusplus
}
#endif
