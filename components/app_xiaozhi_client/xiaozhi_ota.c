// SPDX-License-Identifier: Apache-2.0

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "xiaozhi_internal.h"

static const char *TAG = "xiaozhi_ota";

#define OTA_RESPONSE_BUFFER 8192
#define HTTP_TIMEOUT_MS 15000

/** Redact a secret for logs: keep length and first two characters only. */
static void log_secret(const char *label, const char *value) {
    if (!value || value[0] == '\0') {
        ESP_LOGI(TAG, "%s=<empty>", label);
        return;
    }
    size_t len = strlen(value);
    if (len > 2) {
        ESP_LOGI(TAG, "%s=<%c%c... len=%u>", label, value[0], value[1], (unsigned)len);
    } else {
        ESP_LOGI(TAG, "%s=<%c len=%u>", label, value[0], (unsigned)len);
    }
}

/** Build the OTA query body per v2.6.0 ota_zh.md section 2.2 (version 2 layout).
 *  Only the stable identity fields are sent; board/chip details are "待核实"
 *  for this mosaico device and deliberately omitted rather than fabricated. */
static char *build_query_body(const xiaozhi_ctx_t *ctx) {
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    cJSON_AddNumberToObject(root, "version", 2);
    cJSON_AddStringToObject(root, "language", "zh-CN");
    cJSON_AddStringToObject(root, "mac_address", ctx->mac);
    cJSON_AddStringToObject(root, "uuid", ctx->client_id);
    char application[64];
    snprintf(application, sizeof(application), "assistant-%s",
             xiaozhi_app_version());
    cJSON_AddStringToObject(root, "application", application);

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

/** Configure the shared identity/protocol headers on an OTA request. */
static void set_common_headers(esp_http_client_handle_t client, const xiaozhi_ctx_t *ctx) {
    char header[512];
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Accept-Language", "zh-CN");
    snprintf(header, sizeof(header), "esp-mosaico-assistant/%s",
             xiaozhi_app_version());
    esp_http_client_set_header(client, "User-Agent", header);
    snprintf(header, sizeof(header), "%s", ctx->mac);
    esp_http_client_set_header(client, "Device-Id", header);
    esp_http_client_set_header(client, "Client-Id", ctx->client_id);
    // v1 activation: no serial number proof (v2.6.0 ota_zh.md section 4).
    esp_http_client_set_header(client, "Activation-Version", "1");
}

/** Response capture for esp_http_client_perform().
 *
 *  perform() streams the body to the event handler and keeps nothing, so a
 *  post-perform esp_http_client_read_response() returns 0 bytes and the JSON
 *  parse always failed with "not a JSON object". The handler copies the
 *  (already de-chunked) HTTP_EVENT_ON_DATA chunks here instead. */
typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    bool overflow;
} response_capture_t;

static esp_err_t capture_event(esp_http_client_event_t *evt) {
    response_capture_t *capture = (response_capture_t *)evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_DATA || capture == NULL ||
            capture->buf == NULL || evt->data == NULL || evt->data_len <= 0) {
        return ESP_OK;
    }
    const size_t room = (capture->cap > 0) ? capture->cap - 1 - capture->len : 0;
    size_t copy = (size_t)evt->data_len;
    if (copy > room) {
        copy = room;
        capture->overflow = true;
    }
    if (copy > 0) {
        memcpy(capture->buf + capture->len, evt->data, copy);
        capture->len += copy;
        capture->buf[capture->len] = '\0';
    }
    return ESP_OK;
}

esp_err_t app_xiaozhi_ota_query(app_xiaozhi_ota_t *out_ota) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    if (out_ota) {
        memset(out_ota, 0, sizeof(*out_ota));
    }

    char *body = build_query_body(ctx);
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    char *buffer = heap_caps_malloc(OTA_RESPONSE_BUFFER, MALLOC_CAP_8BIT);
    if (!buffer) {
        free(body);
        return ESP_ERR_NO_MEM;
    }
    buffer[0] = '\0';
    response_capture_t capture = {
        .buf = buffer,
        .cap = OTA_RESPONSE_BUFFER,
        .len = 0,
        .overflow = false,
    };

    esp_http_client_config_t http_cfg = {
        .url = ctx->ota_url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .is_async = false,
        /* Certificate verification is mandatory in this build
         * (CONFIG_ESP_TLS_INSECURE is off), so the client must carry a trust
         * anchor. Without one the handshake fails before any byte is sent;
         * the CA bundle is the one IDF ships, matching the public endpoint. */
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = capture_event,
        .user_data = &capture,
    };
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) {
        free(body);
        heap_caps_free(buffer);
        return ESP_ERR_NO_MEM;
    }

    set_common_headers(client, ctx);
    esp_http_client_set_post_field(client, body, (int)strlen(body));
    esp_err_t err = esp_http_client_perform(client);
    free(body);

    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    ESP_LOGI(TAG, "OTA query HTTP status=%d body_len=%u", status,
             (unsigned)capture.len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA query transport failed: %s", esp_err_to_name(err));
        heap_caps_free(buffer);
        /* Short tag for the screen; the exact esp_err name stays in the log.
         * "transport" + a 28-char cap on a 20 px label was unreadable. */
        const char *tag = (err == ESP_ERR_HTTP_CONNECT) ? "no connection" : "transport";
        xiaozhi_emit(APP_XZ_EVT_OTA_FAIL, tag, strlen(tag));
        return err;
    }
    if (status != 200) {
        heap_caps_free(buffer);
        char reason[24];
        snprintf(reason, sizeof(reason), "http %d", status);
        ESP_LOGE(TAG, "OTA query rejected: %s", reason);
        xiaozhi_emit(APP_XZ_EVT_OTA_FAIL, reason, strlen(reason));
        return ESP_FAIL;
    }
    if (capture.len == 0) {
        heap_caps_free(buffer);
        ESP_LOGE(TAG, "OTA response body is empty");
        xiaozhi_emit(APP_XZ_EVT_OTA_FAIL, "empty body", 0);
        return ESP_FAIL;
    }
    if (capture.overflow) {
        // A truncated body cannot be trusted for activation state.
        ESP_LOGW(TAG, "OTA response truncated at %u bytes", (unsigned)capture.len);
    }

    app_xiaozhi_ota_t parsed;
    char summary[256];
    esp_err_t parse_err = app_xiaozhi_parse_ota(buffer, &parsed, summary, sizeof(summary));
    if (parse_err != ESP_OK) {
        /* Never log the body: it carries the activation code and ws token.
         * Length and lead byte are enough to tell HTML/gateway errors apart. */
        ESP_LOGE(TAG, "OTA response is not a JSON object (len=%u lead=0x%02X)",
                 (unsigned)capture.len, (unsigned char)buffer[0]);
        heap_caps_free(buffer);
        xiaozhi_emit(APP_XZ_EVT_OTA_FAIL, "bad JSON", 0);
        return parse_err;
    }
    heap_caps_free(buffer);

    ESP_LOGI(TAG, "OTA sanitized: %s", summary);
    xiaozhi_emit(APP_XZ_EVT_OTA_OK, summary, strlen(summary));

    if (parsed.websocket_token[0]) {
        log_secret("ws_token", parsed.websocket_token);
    }
    if (out_ota) {
        *out_ota = parsed;
    }
    if (parsed.activation_code[0]) {
        xiaozhi_emit(APP_XZ_EVT_ACTIVATION_CODE, parsed.activation_code,
                     strlen(parsed.activation_code));
    }
    if (parsed.has_mqtt_object) {
        xiaozhi_emit(APP_XZ_EVT_TRANSPORT_MQTT, "mqtt object present in OTA response", 0);
    }
    return ESP_OK;
}

esp_err_t app_xiaozhi_activate_once(void) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    char url[320];
    snprintf(url, sizeof(url), "%sactivate", ctx->ota_url);

    esp_http_client_config_t http_cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .is_async = false,
        /* Same trust anchor as the OTA query: mandatory TLS verification. */
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) {
        return ESP_ERR_NO_MEM;
    }
    set_common_headers(client, ctx);
    esp_http_client_set_post_field(client, "{}", 2);  // v1 activation body.

    esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "activate HTTP status=%d", status);
    esp_http_client_cleanup(client);

    if (err != ESP_OK) {
        xiaozhi_emit(APP_XZ_EVT_OTA_FAIL, "activate transport", 0);
        return err;
    }
    if (status == 202) {
        /* Pending: the account binding has not happened yet. Reported as
         * NOT_FINISHED so the caller can poll cheaply instead of re-querying
         * the OTA endpoint (a second TLS handshake) on every attempt. */
        xiaozhi_emit(APP_XZ_EVT_ACTIVATING, "202 pending", 0);
        return ESP_ERR_NOT_FINISHED;
    }
    if (status == 200) {
        xiaozhi_emit(APP_XZ_EVT_BOUND, "200 bound", 0);
        return ESP_OK;
    }
    xiaozhi_emit(APP_XZ_EVT_OTA_FAIL, "activate http", 0);
    return ESP_FAIL;
}
