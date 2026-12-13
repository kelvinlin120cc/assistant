// SPDX-License-Identifier: Apache-2.0

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

// The scene-qualified bind IDs are only declared when this is set before the
// include; in a multi-scene bundle the plain GSP_BIND_* names are #undef'd at
// the end of the generated header.
#define GSP_BUNDLE_ENABLE_RAW_IDS 1
#include "bundle_gsp.h"
#include "ui_bundle.h"
#include "app_status_ui.h"

static const char *TAG = "app_status_ui";

struct app_status_ui {
    esp_gsp_handle_t ui;
};

esp_err_t app_status_ui_open_bundle(esp_gsp_config_t *out_config) {
    if (!out_config) {
        return ESP_ERR_INVALID_ARG;
    }
    return ui_bundle_open(out_config);
}

esp_err_t app_status_ui_create(esp_gsp_handle_t ui, app_status_ui_handle_t *out) {
    if (!ui || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    struct app_status_ui *h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->ui = ui;
    esp_gsp_err_t err = gsp_assistant_status_status_label_set_text(ui, "Booting");
    if (err == ESP_GSP_OK) {
        err = gsp_assistant_status_activation_code_set_text(ui, "------");
    }
    if (err != ESP_GSP_OK) {
        free(h);
        return ESP_FAIL;
    }
    *out = h;
    /* Start on the home page: the JSON ships the settings page hidden, and this
     * makes the bind state match it before any code arrives. */
    (void)app_status_ui_show_page(h, APP_STATUS_PAGE_HOME);
    return ESP_OK;
}

esp_err_t app_status_ui_set_status(app_status_ui_handle_t h, const char *text) {
    if (!h || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    return gsp_assistant_status_status_label_set_text(h->ui, text) == ESP_GSP_OK
               ? ESP_OK : ESP_FAIL;
}

esp_err_t app_status_ui_set_wifi(app_status_ui_handle_t h, const char *text) {
    if (!h || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    return gsp_assistant_status_wifi_label_set_text(h->ui, text) == ESP_GSP_OK
               ? ESP_OK : ESP_FAIL;
}

bool app_status_ui_is_change_wifi_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_change_wifi(event);
}

bool app_status_ui_is_settings_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_settings(event);
}

bool app_status_ui_is_back_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_back(event);
}

bool app_status_ui_is_mic_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_mic(event);
}

esp_err_t app_status_ui_show_page(app_status_ui_handle_t h, app_status_page_t page) {
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Both pages are full-screen containers whose visibility is a bind, so the
     * render task applies them in order rather than the caller switching
     * scenes. Showing one hides the other. */
    const bool settings = page == APP_STATUS_PAGE_SETTINGS;
    const esp_gsp_err_t home =
        esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_HOME_PAGE_VISIBLE, !settings);
    const esp_gsp_err_t config = esp_gsp_set_visible(
        h->ui, GSP_ASSISTANT_STATUS_BIND_SETTINGS_PAGE_VISIBLE, settings);
    if (home != ESP_GSP_OK || config != ESP_GSP_OK) {
        ESP_LOGE(TAG, "show_page(%d) failed: 0x%X/0x%X", (int)page, (unsigned)home,
                 (unsigned)config);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t app_status_ui_set_mic_active(app_status_ui_handle_t h, bool active) {
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    /* The active icon is a second image on the same spot rather than a runtime
     * image update: two compiled sprites cost 8 KB and switch instantly. */
    const esp_gsp_err_t err = esp_gsp_set_visible(
        h->ui, GSP_ASSISTANT_STATUS_BIND_MIC_ACTIVE_VISIBLE, active);
    if (err != ESP_GSP_OK) {
        ESP_LOGE(TAG, "set_visible(mic_active,%d) failed: 0x%X", (int)active, (unsigned)err);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t app_status_ui_set_code(app_status_ui_handle_t h, const char *six_digits) {
    if (!h || !six_digits) {
        return ESP_ERR_INVALID_ARG;
    }
    return gsp_assistant_status_activation_code_set_text(h->ui, six_digits) == ESP_GSP_OK
               ? ESP_OK : ESP_FAIL;
}

void app_status_ui_destroy(app_status_ui_handle_t *h) {
    if (h && *h) {
        free(*h);
        *h = NULL;
    }
}
