// SPDX-License-Identifier: Apache-2.0

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bundle_gsp.h"
#include "ui_bundle.h"
#include "app_status_ui.h"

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
