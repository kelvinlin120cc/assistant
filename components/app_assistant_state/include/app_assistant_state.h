// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Single source of truth for what the assistant is doing.
 *
 *  Every stage of the bring-up and the conversation writes here instead of
 *  calling the status label directly, so the screen text, the future avatar
 *  animation and any diagnostics all read one state. */
typedef enum {
    APP_AS_BOOT = 0,        /**< Startup, before Wi-Fi is known. */
    APP_AS_PROVISIONING,    /**< No saved network; portal/picker is up. */
    APP_AS_WIFI_CONNECTING, /**< Station associating with the saved network. */
    APP_AS_WIFI_READY,      /**< Station has an IP; bring-up in progress. */
    APP_AS_ACTIVATING,      /**< Waiting for the account binding code. */
    APP_AS_ONLINE_IDLE,     /**< Cloud session established; waiting for speech. */
    APP_AS_LISTENING,       /**< Capturing and streaming user audio. */
    APP_AS_THINKING,        /**< Audio sent; waiting for the reply. */
    APP_AS_SPEAKING,        /**< Playing the server's reply. */
    APP_AS_ERROR,           /**< A stage failed; @c detail says which. */
} app_assistant_state_t;

/** State listener. Runs in the task that changed the state, so it must stay
 *  short and must not block; the UI setters used today tolerate that. */
typedef void (*app_assistant_state_cb_t)(app_assistant_state_t state,
                                         const char *detail, void *ctx);

/** Create the internal lock. Call once at startup, before any setter. */
esp_err_t app_assistant_state_init(void);

/** Transition to @p state with a short human-readable @p detail (may be NULL,
 *  which keeps the previous detail). Notifies the listener. */
void app_assistant_state_set(app_assistant_state_t state, const char *detail);

/** Update only the detail text, keeping the current state. Lets existing
 *  status-line call sites keep working while the state stays authoritative. */
void app_assistant_state_set_detail(const char *detail);

app_assistant_state_t app_assistant_state_get(void);

/** Current detail text; never NULL, may be empty. */
const char *app_assistant_state_detail(void);

/** Register the single listener (pass NULL to clear). */
esp_err_t app_assistant_state_subscribe(app_assistant_state_cb_t cb, void *ctx);

/** Stable short name for logs and diagnostics. */
const char *app_assistant_state_name(app_assistant_state_t state);

#ifdef __cplusplus
}
#endif
