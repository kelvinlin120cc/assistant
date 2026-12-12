// SPDX-License-Identifier: Apache-2.0

#include "app_assistant_state.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/** Longest detail kept. The status label shows ~30 characters, so this only
 *  needs to hold a readable phrase; longer texts are truncated, not dropped. */
#define APP_AS_DETAIL_MAX 48

typedef struct {
    app_assistant_state_t state;
    char detail[APP_AS_DETAIL_MAX];
    app_assistant_state_cb_t cb;
    void *cb_ctx;
} state_store_t;

static state_store_t s_store;
static SemaphoreHandle_t s_lock;

static void notify_locked_copy(app_assistant_state_t state, const char *detail,
                               app_assistant_state_cb_t cb, void *ctx) {
    if (cb != NULL) {
        cb(state, detail, ctx);
    }
}

esp_err_t app_assistant_state_init(void) {
    if (s_lock != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_store.state = APP_AS_BOOT;
    s_store.detail[0] = '\0';
    s_store.cb = NULL;
    s_store.cb_ctx = NULL;
    return ESP_OK;
}

void app_assistant_state_set(app_assistant_state_t state, const char *detail) {
    app_assistant_state_cb_t cb;
    void *cb_ctx;
    char snapshot[APP_AS_DETAIL_MAX];

    if (s_lock == NULL) {
        return;   // not initialized yet: nothing to tell
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_store.state = state;
    if (detail != NULL) {
        snprintf(s_store.detail, sizeof(s_store.detail), "%s", detail);
    }
    cb = s_store.cb;
    cb_ctx = s_store.cb_ctx;
    snprintf(snapshot, sizeof(snapshot), "%s", s_store.detail);
    xSemaphoreGive(s_lock);

    /* Notify outside the lock: the listener is UI code and may call setters
     * that take their own locks. */
    notify_locked_copy(state, snapshot, cb, cb_ctx);
}

void app_assistant_state_set_detail(const char *detail) {
    if (s_lock == NULL || detail == NULL) {
        return;
    }
    app_assistant_state_set(app_assistant_state_get(), detail);
}

app_assistant_state_t app_assistant_state_get(void) {
    if (s_lock == NULL) {
        return APP_AS_BOOT;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const app_assistant_state_t state = s_store.state;
    xSemaphoreGive(s_lock);
    return state;
}

const char *app_assistant_state_detail(void) {
    if (s_lock == NULL) {
        return "";
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    static char copy[APP_AS_DETAIL_MAX];
    snprintf(copy, sizeof(copy), "%s", s_store.detail);
    xSemaphoreGive(s_lock);
    return copy;
}

esp_err_t app_assistant_state_subscribe(app_assistant_state_cb_t cb, void *ctx) {
    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_store.cb = cb;
    s_store.cb_ctx = ctx;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

const char *app_assistant_state_name(app_assistant_state_t state) {
    switch (state) {
        case APP_AS_BOOT:            return "boot";
        case APP_AS_PROVISIONING:    return "provisioning";
        case APP_AS_WIFI_CONNECTING: return "wifi-connecting";
        case APP_AS_WIFI_READY:      return "wifi-ready";
        case APP_AS_ACTIVATING:      return "activating";
        case APP_AS_ONLINE_IDLE:     return "online-idle";
        case APP_AS_LISTENING:       return "listening";
        case APP_AS_THINKING:        return "thinking";
        case APP_AS_SPEAKING:        return "speaking";
        case APP_AS_ERROR:           return "error";
    }
    return "unknown";
}
