// SPDX-License-Identifier: Apache-2.0

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"

#include "xiaozhi_internal.h"

static const char *TAG = "xiaozhi_ws";

/** Build the device hello JSON per v2.6.0 websocket_protocol.cc GetHelloMessage().
 *  Shared with the MQTT transport, which carries the same hello payload. */
char *xiaozhi_build_hello(void) {
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "type", "hello");
    cJSON_AddNumberToObject(root, "version", 1);
    cJSON_AddStringToObject(root, "transport", "websocket");
    cJSON *features = cJSON_CreateObject();
    if (features) {
        cJSON_AddFalseToObject(features, "mcp");
        cJSON_AddFalseToObject(features, "aec");
        cJSON_AddItemToObject(root, "features", features);
    }
    cJSON *audio = cJSON_CreateObject();
    if (audio) {
        cJSON_AddStringToObject(audio, "format", APP_XIAOZHI_AUDIO_FORMAT);
        cJSON_AddNumberToObject(audio, "sample_rate", APP_XIAOZHI_SAMPLE_RATE);
        cJSON_AddNumberToObject(audio, "channels", APP_XIAOZHI_CHANNELS);
        cJSON_AddNumberToObject(audio, "frame_duration", APP_XIAOZHI_FRAME_DURATION);
        cJSON_AddItemToObject(root, "audio_params", audio);
    }
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

/** Parse a server hello; valid requires type=="hello" and transport=="websocket". */
static bool is_valid_server_hello(const char *data, int len) {
    cJSON *root = cJSON_ParseWithLength(data, (size_t)len);
    if (!root) {
        return false;
    }
    cJSON *type = cJSON_GetObjectItem(root, "type");
    cJSON *transport = cJSON_GetObjectItem(root, "transport");
    bool valid = cJSON_IsString(type) && strcmp(type->valuestring, "hello") == 0 &&
                 cJSON_IsString(transport) && strcmp(transport->valuestring, "websocket") == 0;
    if (valid) {
        cJSON *sid = cJSON_GetObjectItem(root, "session_id");
        if (cJSON_IsString(sid) && sid->valuestring[0]) {
            ESP_LOGI(TAG, "server hello session_id=<%c%c... len=%d>",
                     sid->valuestring[0],
                     sid->valuestring[1] ? sid->valuestring[1] : '?',
                     (int)strlen(sid->valuestring));
        }
    }
    cJSON_Delete(root);
    return valid;
}

/** Send the device hello. Called from the CONNECTED event, not from
 *  app_xiaozhi_ws_connect(): esp_websocket_client_start() only schedules the
 *  connection, so sending right after it fails with "Websocket client is not
 *  connected" (observed: the send failed ~640 ms before the socket was up).
 *  Sending here also re-handshakes after an automatic reconnect. */
static void send_hello(void) {
    char *hello = xiaozhi_build_hello();
    if (hello == NULL) {
        return;
    }
    const int sent = app_xiaozhi_ws_send_text(hello);
    free(hello);
    if (sent < 0) {
        ESP_LOGE(TAG, "hello send failed");
        return;
    }
    ESP_LOGI(TAG, "hello sent: type=hello version=1 transport=websocket audio=%s/%d/%d/%d",
             APP_XIAOZHI_AUDIO_FORMAT, APP_XIAOZHI_SAMPLE_RATE, APP_XIAOZHI_CHANNELS,
             APP_XIAOZHI_FRAME_DURATION);
}

void xiaozhi_ws_event_handler(void *handler_arg, esp_event_base_t base,
                              int32_t event_id, void *event_data) {
    (void)handler_arg;
    (void)base;
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();

    if (event_id == WEBSOCKET_EVENT_CONNECTED) {
        ESP_LOGI(TAG, "wss transport connected");
        send_hello();
        return;
    }
    if (event_id == WEBSOCKET_EVENT_DISCONNECTED) {
        xiaozhi_emit(APP_XZ_EVT_WS_DISCONNECTED, NULL, 0);
        return;
    }
    if (event_id != WEBSOCKET_EVENT_DATA || !event_data) {
        return;
    }

    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;
    if (!data->fin || data->data_len <= 0 || !data->data_ptr) {
        return;
    }

    if (data->op_code == 0x2) {  // binary = Opus audio (v1 raw frames).
        xiaozhi_emit(APP_XZ_EVT_WS_AUDIO, data->data_ptr, (size_t)data->data_len);
        return;
    }

    char text[2048];
    size_t copy = (size_t)data->data_len < sizeof(text) - 1
                      ? (size_t)data->data_len : sizeof(text) - 1;
    memcpy(text, data->data_ptr, copy);
    text[copy] = '\0';

    ESP_LOGI(TAG, "wss text: %.*s...", (int)(copy < 80 ? copy : 80), text);
    if (is_valid_server_hello(text, (int)copy)) {
        if (ctx->hello_events) {
            xEventGroupSetBits(ctx->hello_events, XIAOZHI_HELLO_BIT);
        }
    }
    xiaozhi_emit(APP_XZ_EVT_WS_TEXT, text, copy);
}

esp_err_t app_xiaozhi_ws_connect(const app_xiaozhi_ota_t *ota) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    if (!ota || !ota->websocket_url[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Transport choice (product decision, 2026-12-13): use the websocket.
     *
     * The OTA response carries both an mqtt object and this wss URL + token.
     * The published contract only says "presence of mqtt means prefer MQTT",
     * and the MQTT audio framing is not part of the documented protocol, while
     * the websocket flow (hello, raw Opus frames) is. This device therefore
     * takes the websocket path even when the mqtt object is present; the event
     * is still emitted so logs and the UI can say what the server offered. */
    if (ota->has_mqtt_object) {
        ESP_LOGI(TAG, "OTA offers mqtt as well; using the websocket transport");
    }

    // v2.6.0: token gets "Bearer " prefix when it contains no space.
    char auth[320];
    if (ota->websocket_token[0]) {
        if (strchr(ota->websocket_token, ' ') == NULL) {
            snprintf(auth, sizeof(auth), "Bearer %s", ota->websocket_token);
        } else {
            snprintf(auth, sizeof(auth), "%s", ota->websocket_token);
        }
    } else {
        auth[0] = '\0';
    }

    char hdr_auth[400], hdr_ver[32], hdr_dev[80], hdr_cli[80];
    snprintf(hdr_auth, sizeof(hdr_auth), "Authorization: %s\r\n", auth);
    snprintf(hdr_ver, sizeof(hdr_ver), "Protocol-Version: 1\r\n");
    snprintf(hdr_dev, sizeof(hdr_dev), "Device-Id: %s\r\n", ctx->mac);
    snprintf(hdr_cli, sizeof(hdr_cli), "Client-Id: %s\r\n", ctx->client_id);
    char headers[700];
    snprintf(headers, sizeof(headers), "%s%s%s%s", hdr_auth, hdr_ver, hdr_dev, hdr_cli);

    esp_websocket_client_config_t ws_cfg = {
        .uri = ota->websocket_url,
        .headers = headers,
        .task_stack = 6144,
        .buffer_size = 4096,
        .network_timeout_ms = APP_XIAOZHI_HELLO_TIMEOUT_MS,
        /* wss with mandatory verification (CONFIG_ESP_TLS_INSECURE is off)
         * fails the TLS setup without a trust anchor, exactly like the HTTPS
         * OTA client did. */
        .crt_bundle_attach = esp_crt_bundle_attach,
        /* Let the client itself recover a dropped link; the session tokens stay
         * valid for the life of the OTA config. The application still observes
         * WEBSOCKET_EVENT_DISCONNECTED and reports it, and a reconnect produces
         * a fresh CONNECTED event. */
        .disable_auto_reconnect = false,
        .reconnect_timeout_ms = 3000,
    };

    xSemaphoreTake(ctx->ws_mutex, portMAX_DELAY);
    if (ctx->ws) {
        esp_websocket_client_destroy(ctx->ws);
        ctx->ws = NULL;
    }
    ctx->ws = esp_websocket_client_init(&ws_cfg);
    if (!ctx->ws) {
        xSemaphoreGive(ctx->ws_mutex);
        return ESP_ERR_NO_MEM;
    }
    esp_websocket_register_events(ctx->ws, WEBSOCKET_EVENT_ANY,
                                  xiaozhi_ws_event_handler, NULL);
    xEventGroupClearBits(ctx->hello_events, XIAOZHI_HELLO_BIT);
    esp_err_t err = esp_websocket_client_start(ctx->ws);
    xSemaphoreGive(ctx->ws_mutex);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wss start failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "wss connecting to %s", ota->websocket_url);

    /* The hello is sent by the CONNECTED event handler: this function only
     * waits for the resulting server hello. */
    EventBits_t bits = xEventGroupWaitBits(ctx->hello_events, XIAOZHI_HELLO_BIT,
                                           pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(APP_XIAOZHI_HELLO_TIMEOUT_MS));
    if (!(bits & XIAOZHI_HELLO_BIT)) {
        ESP_LOGE(TAG, "no valid server hello within %d ms", APP_XIAOZHI_HELLO_TIMEOUT_MS);
        xiaozhi_emit(APP_XZ_EVT_WS_HELLO_TIMEOUT, NULL, 0);
        return ESP_ERR_TIMEOUT;
    }
    xiaozhi_emit(APP_XZ_EVT_WS_CONNECTED, NULL, 0);
    return ESP_OK;
}

int app_xiaozhi_ws_send_text(const char *text) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    if (!ctx->ws || !text) {
        return -1;
    }
    return esp_websocket_client_send_text(ctx->ws, text, (int)strlen(text),
                                          pdMS_TO_TICKS(2000));
}

int app_xiaozhi_ws_send_opus(const uint8_t *data, size_t len) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    if (!ctx->ws || !data || len == 0) {
        return -1;
    }
    // v1 binary protocol: raw Opus frames, no metadata header.
    return esp_websocket_client_send_bin(ctx->ws, (const char *)data, (int)len,
                                         pdMS_TO_TICKS(2000));
}

bool app_xiaozhi_ws_is_connected(void) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    return ctx->ws && esp_websocket_client_is_connected(ctx->ws);
}

void app_xiaozhi_ws_close(void) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    xSemaphoreTake(ctx->ws_mutex, portMAX_DELAY);
    if (ctx->ws) {
        esp_websocket_client_close(ctx->ws, pdMS_TO_TICKS(1000));
        esp_websocket_client_destroy(ctx->ws);
        ctx->ws = NULL;
    }
    xSemaphoreGive(ctx->ws_mutex);
}
