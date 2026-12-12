// SPDX-License-Identifier: Apache-2.0

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "xiaozhi_internal.h"

static const char *TAG = "xiaozhi_core";

#define NVS_NAMESPACE "xiaozhi"
#define NVS_KEY_CLIENT_ID "client_id"

static xiaozhi_ctx_t s_ctx;
static bool s_initialized = false;

xiaozhi_ctx_t *xiaozhi_get_ctx(void) {
    return &s_ctx;
}

void xiaozhi_emit(app_xiaozhi_event_t event, const char *data, size_t len) {
    if (s_ctx.on_event) {
        s_ctx.on_event(event, data, len, s_ctx.event_ctx);
    }
}

/** Format 16 random bytes as an RFC 4122 version-4 UUID string. */
static void format_uuid_v4(const uint8_t bytes[16], char out[37]) {
    uint8_t b[16];
    memcpy(b, bytes, sizeof(b));
    b[6] = (uint8_t)((b[6] & 0x0f) | 0x40);  // version 4
    b[8] = (uint8_t)((b[8] & 0x3f) | 0x80);  // variant 10xx
    snprintf(out, 37,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
             b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

static esp_err_t load_or_create_client_id(char out[37]) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    size_t len = sizeof(s_ctx.client_id);
    err = nvs_get_str(handle, NVS_KEY_CLIENT_ID, out, &len);
    /* nvs_get_str reports the stored length INCLUDING the NUL terminator on
     * this IDF version, so requiring exactly 36 rejected every stored value and
     * regenerated the UUID on each boot ("Created persistent Client-Id" per
     * boot, visible in the log). Accept both conventions and verify the shape
     * from the string itself instead of the reported length. */
    if (err == ESP_OK && (len == 36 || len == 37) && strlen(out) == 36 &&
            out[8] == '-' && out[13] == '-' && out[18] == '-' && out[23] == '-') {
        nvs_close(handle);
        ESP_LOGI(TAG, "Loaded persistent Client-Id: %s", out);
        return ESP_OK;
    }

    uint8_t raw[16];
    for (size_t i = 0; i < sizeof(raw); ++i) {
        ((uint8_t *)raw)[i] = (uint8_t)esp_random();
    }
    format_uuid_v4(raw, out);
    err = nvs_set_str(handle, NVS_KEY_CLIENT_ID, out);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        return err;
    }
    ESP_LOGI(TAG, "Created persistent Client-Id: %s", out);
    return ESP_OK;
}

esp_err_t app_xiaozhi_init(const app_xiaozhi_config_t *config) {
    if (config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(&s_ctx, 0, sizeof(s_ctx));
    snprintf(s_ctx.ota_url, sizeof(s_ctx.ota_url), "%s",
             config->ota_url ? config->ota_url : APP_XIAOZHI_OTA_URL);
    if (config->mac_address) {
        snprintf(s_ctx.mac, sizeof(s_ctx.mac), "%s", config->mac_address);
    }
    s_ctx.on_event = config->on_event;
    s_ctx.event_ctx = config->event_ctx;
    s_ctx.ws_mutex = xSemaphoreCreateMutex();
    if (!s_ctx.ws_mutex) {
        return ESP_ERR_NO_MEM;
    }
    s_ctx.hello_events = xEventGroupCreate();
    if (!s_ctx.hello_events) {
        vSemaphoreDelete(s_ctx.ws_mutex);
        s_ctx.ws_mutex = NULL;
        return ESP_ERR_NO_MEM;
    }
    s_ctx.mqtt_events = xEventGroupCreate();
    if (!s_ctx.mqtt_events) {
        vEventGroupDelete(s_ctx.hello_events);
        s_ctx.hello_events = NULL;
        vSemaphoreDelete(s_ctx.ws_mutex);
        s_ctx.ws_mutex = NULL;
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return err;
    }
    err = load_or_create_client_id(s_ctx.client_id);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Client-Id persistence failed: %s", esp_err_to_name(err));
        return err;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "xiaozhi client initialized; OTA=%s", s_ctx.ota_url);
    return ESP_OK;
}

esp_err_t app_xiaozhi_get_client_id(char *out, size_t out_len) {
    if (!s_initialized || !out || out_len < 37) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(out, out_len, "%s", s_ctx.client_id);
    return ESP_OK;
}
