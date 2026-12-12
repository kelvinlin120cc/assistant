// SPDX-License-Identifier: Apache-2.0

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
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
    cJSON_AddStringToObject(root, "application", "assistant-1.0.0");

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

/** Configure the shared identity/protocol headers on an OTA request. */
static void set_common_headers(esp_http_client_handle_t client, const xiaozhi_ctx_t *ctx) {
    char header[512];
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Accept-Language", "zh-CN");
    esp_http_client_set_header(client, "User-Agent", "esp-mosaico-assistant/1.0.0");

    snprintf(header, sizeof(header), "%s", ctx->mac);
    esp_http_client_set_header(client, "Device-Id", header);
    esp_http_client_set_header(client, "Client-Id", ctx->client_id);
    // v1 activation: no serial number proof (v2.6.0 ota_zh.md section 4).
    esp_http_client_set_header(client, "Activation-Version", "1");
}

static esp_err_t read_response(esp_http_client_handle_t client, char *buf, size_t buflen) {
    int total = 0;
    while (total < (int)buflen - 1) {
        int n = esp_http_client_read_response(client, buf + total, (int)buflen - 1 - total);
        if (n < 0) {
            return ESP_FAIL;
        }
        if (n == 0) {
            break;
        }
        total += n;
    }
    buf[total] = '\0';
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

    esp_http_client_config_t http_cfg = {
        .url = ctx->ota_url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .is_async = false,
        .cert_pem = NULL,  // Use esp-tls default; CA bundle is a host config concern.
    };
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) {
        free(body);
        return ESP_ERR_NO_MEM;
    }

    set_common_headers(client, ctx);
    esp_http_client_set_post_field(client, body, (int)strlen(body));
    esp_err_t err = esp_http_client_perform(client);
    free(body);

    const int status = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "OTA query HTTP status=%d", status);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA query transport failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        xiaozhi_emit(APP_XZ_EVT_OTA_FAIL, "transport failed", 0);
        return err;
    }
    if (status != 200) {
        esp_http_client_cleanup(client);
        xiaozhi_emit(APP_XZ_EVT_OTA_FAIL, "non-200 status", 0);
        return ESP_FAIL;
    }

    char *buffer = heap_caps_malloc(OTA_RESPONSE_BUFFER, MALLOC_CAP_8BIT);
    if (!buffer) {
        esp_http_client_cleanup(client);
        return ESP_ERR_NO_MEM;
    }
    err = read_response(client, buffer, OTA_RESPONSE_BUFFER);
    esp_http_client_cleanup(client);
    if (err != ESP_OK) {
        heap_caps_free(buffer);
        return err;
    }

    app_xiaozhi_ota_t parsed;
    char summary[256];
    esp_err_t parse_err = app_xiaozhi_parse_ota(buffer, &parsed, summary, sizeof(summary));
    heap_caps_free(buffer);
    if (parse_err != ESP_OK) {
        ESP_LOGE(TAG, "OTA response is not a JSON object");
        return parse_err;
    }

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
        .cert_pem = NULL,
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
        xiaozhi_emit(APP_XZ_EVT_OTA_FAIL, "activate transport failed", 0);
        return err;
    }
    if (status == 202) {
        xiaozhi_emit(APP_XZ_EVT_ACTIVATING, "202 pending", 0);
        return ESP_OK;
    }
    if (status == 200) {
        xiaozhi_emit(APP_XZ_EVT_BOUND, "200 bound", 0);
        return ESP_OK;
    }
    xiaozhi_emit(APP_XZ_EVT_OTA_FAIL, "activate unexpected status", 0);
    return ESP_FAIL;
}
