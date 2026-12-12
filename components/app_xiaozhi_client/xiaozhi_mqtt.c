// SPDX-License-Identifier: Apache-2.0
//
// MQTT transport.
//
// The OTA response for this deployment carries both an mqtt object and a wss
// URL, but the wss endpoint completes the upgrade and then closes every session
// (status 1005) from both the device and an independent PC client, while the
// mqtt credentials are accepted (CONNACK 0) and the server publishes MCP
// JSON-RPC. The mqtt path is therefore the working transport.

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "mqtt_client.h"

#include "xiaozhi_internal.h"

static const char *TAG = "xiaozhi_mqtt";

/** TLS port used by the broker; the OTA endpoint field carries only the host. */
#define XIAOZHI_MQTT_PORT 8883
/** How long to wait for the broker connection before giving up. */
#define XIAOZHI_MQTT_CONNECT_TIMEOUT_MS 10000
/** QoS for the server-published topic: its MCP messages must not be dropped. */
#define XIAOZHI_MQTT_SUBSCRIBE_QOS 1

/** Derive the server-published topic, e.g. "1C:29:04:D1:08:F2" ->
 *  "devices/p2p/1c_29_04_d1_08_f2".
 *
 *  The OTA response's subscribe_topic is the literal string "null", so the
 *  device works the topic out from its own id; the format was confirmed by
 *  observing the broker's traffic. */
static void derive_p2p_topic(const char *mac, char *out, size_t out_len) {
    char norm[24];
    size_t j = 0;
    for (size_t i = 0; mac != NULL && mac[i] != '\0' && j < sizeof(norm) - 1; ++i) {
        const char c = mac[i];
        if (c == ':') {
            norm[j++] = '_';
        } else if (c >= 'A' && c <= 'Z') {
            norm[j++] = (char)(c - 'A' + 'a');
        } else {
            norm[j++] = c;
        }
    }
    norm[j] = '\0';
    snprintf(out, out_len, "devices/p2p/%s", norm);
}

void xiaozhi_mqtt_event_handler(void *handler_arg, esp_event_base_t base,
                                int32_t event_id, void *event_data) {
    (void)handler_arg;
    (void)base;
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED: {
            ESP_LOGI(TAG, "mqtt broker connected");
            if (ctx->mqtt_events != NULL) {
                xEventGroupSetBits(ctx->mqtt_events, XIAOZHI_MQTT_CONNECTED_BIT);
            }
            char topic[64];
            derive_p2p_topic(ctx->mac, topic, sizeof(topic));
            const int msg_id =
                esp_mqtt_client_subscribe(ctx->mqtt, topic, XIAOZHI_MQTT_SUBSCRIBE_QOS);
            ESP_LOGI(TAG, "subscribe %s -> msg_id=%d", topic, msg_id);
            break;
        }
        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "mqtt disconnected");
            xiaozhi_emit(APP_XZ_EVT_MQTT_DISCONNECTED, NULL, 0);
            break;
        case MQTT_EVENT_DATA:
            if (ev->data == NULL || ev->data_len <= 0) {
                break;
            }
            ESP_LOGI(TAG, "mqtt data topic=%.*s len=%d",
                     (int)(ev->topic_len > 0 ? ev->topic_len : 0),
                     ev->topic != NULL ? ev->topic : "", ev->data_len);
            /* Forwarded through the session-event name: the payload is what the
             * transport delivered, JSON control for now and audio later. */
            xiaozhi_emit(APP_XZ_EVT_WS_TEXT, ev->data, (size_t)ev->data_len);
            break;
        case MQTT_EVENT_ERROR: {
            const esp_mqtt_error_codes_t *err = ev->error_handle;
            ESP_LOGE(TAG, "mqtt error type=%d tls=%d stack=%d sock_errno=%d",
                     (int)(err != NULL ? err->error_type : -1),
                     (int)(err != NULL ? err->esp_tls_last_esp_err : 0),
                     (int)(err != NULL ? err->esp_tls_stack_err : 0),
                     (int)(err != NULL ? err->esp_transport_sock_errno : 0));
            break;
        }
        default:
            break;
    }
}

esp_err_t app_xiaozhi_mqtt_connect(const app_xiaozhi_ota_t *ota) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    if (ota == NULL || ota->mqtt.endpoint[0] == '\0' ||
            ota->mqtt.client_id[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    char uri[128];
    snprintf(uri, sizeof(uri), "mqtts://%s:%d", ota->mqtt.endpoint,
             XIAOZHI_MQTT_PORT);

    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = uri,
        /* Verified TLS (CONFIG_ESP_TLS_INSECURE is off), so the client needs the
         * IDF trust anchors just like the HTTPS OTA client. */
        .broker.verification.crt_bundle_attach = esp_crt_bundle_attach,
        .credentials.client_id = ota->mqtt.client_id,
        .credentials.username = ota->mqtt.username[0] ? ota->mqtt.username : NULL,
        .credentials.authentication.password =
            ota->mqtt.password[0] ? ota->mqtt.password : NULL,
        .session.keepalive = 30,
    };

    xSemaphoreTake(ctx->ws_mutex, portMAX_DELAY);
    if (ctx->mqtt != NULL) {
        esp_mqtt_client_stop(ctx->mqtt);
        esp_mqtt_client_destroy(ctx->mqtt);
        ctx->mqtt = NULL;
    }
    ctx->mqtt = esp_mqtt_client_init(&cfg);
    xSemaphoreGive(ctx->ws_mutex);
    if (ctx->mqtt == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_mqtt_client_register_event(ctx->mqtt, ESP_EVENT_ANY_ID,
                                   xiaozhi_mqtt_event_handler, NULL);
    if (ctx->mqtt_events != NULL) {
        xEventGroupClearBits(ctx->mqtt_events, XIAOZHI_MQTT_CONNECTED_BIT);
    }

    esp_err_t err = esp_mqtt_client_start(ctx->mqtt);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mqtt start failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "mqtt connecting to %s as %s", uri, ota->mqtt.client_id);

    if (ctx->mqtt_events != NULL) {
        const EventBits_t bits = xEventGroupWaitBits(
            ctx->mqtt_events, XIAOZHI_MQTT_CONNECTED_BIT, pdTRUE, pdFALSE,
            pdMS_TO_TICKS(XIAOZHI_MQTT_CONNECT_TIMEOUT_MS));
        if ((bits & XIAOZHI_MQTT_CONNECTED_BIT) == 0) {
            ESP_LOGE(TAG, "mqtt not connected within %d ms",
                     XIAOZHI_MQTT_CONNECT_TIMEOUT_MS);
            return ESP_ERR_TIMEOUT;
        }
    }

    /* Announce the device on the OTA publish topic. The broker answered this
     * with an MCP initialize request, which is the next stage's handshake. */
    char *hello = xiaozhi_build_hello();
    if (hello != NULL) {
        const char *topic = ota->mqtt.publish_topic[0] ? ota->mqtt.publish_topic
                                                       : "device-server";
        const int msg_id = esp_mqtt_client_publish(ctx->mqtt, topic, hello,
                                                   (int)strlen(hello), 0, 0);
        ESP_LOGI(TAG, "hello published to %s -> msg_id=%d", topic, msg_id);
        free(hello);
    }

    xiaozhi_emit(APP_XZ_EVT_MQTT_CONNECTED, NULL, 0);
    return ESP_OK;
}

int app_xiaozhi_mqtt_send_text(const char *text) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    if (ctx->mqtt == NULL || text == NULL) {
        return -1;
    }
    return esp_mqtt_client_publish(ctx->mqtt, "device-server", text,
                                   (int)strlen(text), 0, 0);
}

bool app_xiaozhi_mqtt_is_connected(void) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    if (ctx->mqtt_events == NULL) {
        return false;
    }
    return (xEventGroupGetBits(ctx->mqtt_events) & XIAOZHI_MQTT_CONNECTED_BIT) != 0;
}

void app_xiaozhi_mqtt_close(void) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    xSemaphoreTake(ctx->ws_mutex, portMAX_DELAY);
    if (ctx->mqtt != NULL) {
        esp_mqtt_client_stop(ctx->mqtt);
        esp_mqtt_client_destroy(ctx->mqtt);
        ctx->mqtt = NULL;
    }
    xSemaphoreGive(ctx->ws_mutex);
}
