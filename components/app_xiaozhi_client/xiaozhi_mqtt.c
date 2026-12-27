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

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "mqtt_client.h"

#include "app_chat_log.h"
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

/** Publish one JSON document on the device -> server topic. */
static int publish_json(const char *json) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    if (ctx->mqtt == NULL || json == NULL) {
        return -1;
    }
    const char *topic = ctx->mqtt_publish_topic[0] ? ctx->mqtt_publish_topic
                                                   : "device-server";
    return esp_mqtt_client_publish(ctx->mqtt, topic, json, (int)strlen(json), 0, 0);
}

/** Decode a hex string of exactly 32 characters into 16 bytes. */
static bool hex_decode_16(const char *hex, uint8_t out[16]) {
    if (hex == NULL || strlen(hex) != 32) {
        return false;
    }
    for (size_t i = 0; i < 16; ++i) {
        unsigned value = 0;
        if (sscanf(hex + i * 2, "%2x", &value) != 1) {
            return false;
        }
        out[i] = (uint8_t)value;
    }
    return true;
}

/** Ask the server to open the UDP audio channel.
 *
 *  Only valid after the MCP handshake: on this transport the server answers a
 *  websocket-style hello (or any other non-MCP message) with {"type":"goodbye"}
 *  and drops the session. The hello must be version 3 with transport "udp". */
static bool open_audio_channel(void) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    char hello[256];
    snprintf(hello, sizeof(hello),
             "{\"type\":\"hello\",\"version\":3,\"transport\":\"udp\","
             "\"features\":{\"aec\":false,\"mcp\":false},"
             "\"audio_params\":{\"format\":\"opus\",\"sample_rate\":%d,"
             "\"channels\":1,\"frame_duration\":%d}}",
             APP_XIAOZHI_SAMPLE_RATE, APP_XIAOZHI_FRAME_DURATION);
    ctx->awaiting_hello = true;
    if (publish_json(hello) < 0) {
        ctx->awaiting_hello = false;
        ESP_LOGE(TAG, "audio channel hello publish failed");
        return false;
    }
    ESP_LOGI(TAG, "audio channel hello sent (version 3, transport udp)");
    return true;
}

/** Handle the server hello: it carries the session id and the UDP endpoint. */
static void handle_server_hello(cJSON *root) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    ctx->awaiting_hello = false;

    cJSON *version = cJSON_GetObjectItem(root, "version");
    cJSON *transport = cJSON_GetObjectItem(root, "transport");
    if (!cJSON_IsNumber(version) || version->valueint != 3 ||
            !cJSON_IsString(transport) || strcmp(transport->valuestring, "udp") != 0) {
        ESP_LOGE(TAG, "unsupported server hello (version/transport)");
        return;
    }

    cJSON *session = cJSON_GetObjectItem(root, "session_id");
    if (cJSON_IsString(session)) {
        snprintf(ctx->session_id, sizeof(ctx->session_id), "%s", session->valuestring);
    }

    cJSON *audio = cJSON_GetObjectItem(root, "audio_params");
    if (cJSON_IsObject(audio)) {
        cJSON *rate = cJSON_GetObjectItem(audio, "sample_rate");
        if (cJSON_IsNumber(rate) && rate->valueint > 0) {
            ctx->server_sample_rate = (uint32_t)rate->valueint;
        }
    }

    cJSON *udp = cJSON_GetObjectItem(root, "udp");
    cJSON *server = cJSON_IsObject(udp) ? cJSON_GetObjectItem(udp, "server") : NULL;
    cJSON *port = cJSON_IsObject(udp) ? cJSON_GetObjectItem(udp, "port") : NULL;
    cJSON *key_hex = cJSON_IsObject(udp) ? cJSON_GetObjectItem(udp, "key") : NULL;
    cJSON *nonce_hex = cJSON_IsObject(udp) ? cJSON_GetObjectItem(udp, "nonce") : NULL;
    uint8_t key[16];
    uint8_t nonce[16];
    if (!cJSON_IsString(server) || !cJSON_IsNumber(port) || port->valueint <= 0 ||
            !cJSON_IsString(key_hex) || !cJSON_IsString(nonce_hex) ||
            !hex_decode_16(key_hex->valuestring, key) ||
            !hex_decode_16(nonce_hex->valuestring, nonce)) {
        ESP_LOGE(TAG, "server hello has no usable udp endpoint");
        return;
    }

    const esp_err_t err = xiaozhi_udp_open(
        server->valuestring, port->valueint, key, nonce, ctx->server_sample_rate);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "udp channel open failed: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "audio channel ready: session=%s rate=%u",
             ctx->session_id, (unsigned)ctx->server_sample_rate);
    xiaozhi_emit(APP_XZ_EVT_CHANNEL_OPEN, NULL, 0);
}

/** Answer one MCP request as the MCP server the device is expected to be.
 *
 *  The server opens JSON-RPC over MQTT right after the broker connection:
 *  initialize (id 10000), notifications/initialized, then tools/list. Answering
 *  tools/list completes the handshake, which is when the audio channel hello is
 *  allowed to go out. @p root is already parsed by handle_message(). */
static void handle_mcp_message(cJSON *root) {
    cJSON *payload = cJSON_GetObjectItem(root, "payload");
    if (!cJSON_IsObject(payload)) {
        return;
    }

    cJSON *method = cJSON_GetObjectItem(payload, "method");
    cJSON *id = cJSON_GetObjectItem(payload, "id");
    const char *name = cJSON_IsString(method) ? method->valuestring : "";

    if (strcmp(name, "initialize") == 0) {
        cJSON *reply = cJSON_CreateObject();
        if (reply == NULL) {
            return;
        }
        cJSON_AddStringToObject(reply, "type", "mcp");
        cJSON *inner = cJSON_AddObjectToObject(reply, "payload");
        cJSON_AddStringToObject(inner, "jsonrpc", "2.0");
        if (cJSON_IsNumber(id)) {
            cJSON_AddNumberToObject(inner, "id", id->valuedouble);
        }
        cJSON *result = cJSON_AddObjectToObject(inner, "result");
        cJSON_AddStringToObject(result, "protocolVersion", "2024-11-05");
        cJSON_AddObjectToObject(result, "capabilities");
        cJSON *info = cJSON_AddObjectToObject(result, "serverInfo");
        cJSON_AddStringToObject(info, "name", "esp-mosaico-assistant");
        cJSON_AddStringToObject(info, "version", xiaozhi_app_version());
        char *text = cJSON_PrintUnformatted(reply);
        if (text != NULL) {
            publish_json(text);
            ESP_LOGI(TAG, "answered mcp initialize (id=%.0f)",
                     cJSON_IsNumber(id) ? id->valuedouble : 0.0);
            free(text);
        }
        cJSON_Delete(reply);
    } else if (strcmp(name, "tools/list") == 0) {
        char reply[160];
        const int rid = cJSON_IsNumber(id) ? (int)id->valuedouble : 0;
        snprintf(reply, sizeof(reply),
                 "{\"type\":\"mcp\",\"payload\":{\"jsonrpc\":\"2.0\",\"id\":%d,"
                 "\"result\":{\"tools\":[]}}}", rid);
        publish_json(reply);
        ESP_LOGI(TAG, "answered mcp tools/list (id=%d, no tools)", rid);
        /* Handshake complete: now the audio channel hello is accepted. */
        (void)open_audio_channel();
    } else {
        ESP_LOGI(TAG, "mcp notification/other: %s", name);
    }
}

/** Dispatch one server message by its "type". */
static void handle_message(const char *json, size_t len) {
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        return;
    }
    cJSON *type = cJSON_GetObjectItem(root, "type");
    if (!cJSON_IsString(type)) {
        cJSON_Delete(root);
        return;
    }
    const char *name = type->valuestring;
    if (strcmp(name, "mcp") == 0) {
        handle_mcp_message(root);
    } else if (strcmp(name, "hello") == 0) {
        handle_server_hello(root);
    } else if (strcmp(name, "goodbye") == 0) {
        ESP_LOGW(TAG, "server said goodbye; closing the audio channel");
        xiaozhi_udp_close();
        xiaozhi_emit(APP_XZ_EVT_CHANNEL_CLOSED, NULL, 0);
    } else if (strcmp(name, "tts") == 0) {
        /* The reply's end of speech is what finishes a turn: the UI has to know
         * so the microphone icon can go idle again. */
        cJSON *state = cJSON_GetObjectItem(root, "state");
        const char *value = cJSON_IsString(state) ? state->valuestring : "";
        ESP_LOGI(TAG, "server tts state=%s", value);
        /* One sentence of the agent's reply arrives with sentence_start; the
         * transcript is what the chat page shows while it is being spoken. */
        if (strcmp(value, "sentence_start") == 0) {
            cJSON *text = cJSON_GetObjectItem(root, "text");
            if (cJSON_IsString(text) && text->valuestring[0] != '\0') {
                ESP_LOGI(TAG, "server tts text: %s", text->valuestring);
                (void)app_chat_log_append(APP_CHAT_AGENT, text->valuestring,
                                          strlen(text->valuestring));
            }
        }
        if (strcmp(value, "start") == 0) {
            /* Server VAD ended the user's utterance and the reply is starting:
             * the device stops streaming without sending listen-stop. */
            xiaozhi_emit(APP_XZ_EVT_TTS_START, NULL, 0);
        }
        if (strcmp(value, "stop") == 0) {
            xiaozhi_emit(APP_XZ_EVT_TTS_STOP, NULL, 0);
        }
    } else if (strcmp(name, "stt") == 0) {
        /* Text recognised from the user's speech. */
        cJSON *text = cJSON_GetObjectItem(root, "text");
        if (cJSON_IsString(text) && text->valuestring[0] != '\0') {
            ESP_LOGI(TAG, "user said: %s", text->valuestring);
            (void)app_chat_log_append(APP_CHAT_USER, text->valuestring,
                                      strlen(text->valuestring));
        }
    } else {
        ESP_LOGI(TAG, "server message type=%s", name);
    }
    cJSON_Delete(root);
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
            xiaozhi_emit(APP_XZ_EVT_MQTT_CONNECTED, NULL, 0);
            break;
        }
        case MQTT_EVENT_DISCONNECTED: {
            ESP_LOGW(TAG, "mqtt disconnected");
            /* The event group bit used to survive a drop, so callers believed
             * the broker was still up and published into a dead client. */
            if (ctx->mqtt_events != NULL) {
                xEventGroupClearBits(ctx->mqtt_events, XIAOZHI_MQTT_CONNECTED_BIT);
            }
            xiaozhi_emit(APP_XZ_EVT_MQTT_DISCONNECTED, NULL, 0);
            /* The UDP audio session belonged to the dead MQTT session. Leaving
             * it open made a stale channel look usable after a network change. */
            const bool had_channel = xiaozhi_udp_is_open();
            ctx->awaiting_hello = false;
            ctx->session_id[0] = '\0';
            if (had_channel) {
                xiaozhi_udp_close();
                xiaozhi_emit(APP_XZ_EVT_CHANNEL_CLOSED, NULL, 0);
            }
            break;
        }
        case MQTT_EVENT_DATA:
            if (ev->data == NULL || ev->data_len <= 0) {
                break;
            }
            if (ev->total_data_len > ev->data_len) {
                /* Large payloads arrive in fragments. Audio will need reassembly;
                 * control messages are small enough to arrive whole. */
                ESP_LOGW(TAG, "fragmented payload %d/%d", ev->data_len,
                         ev->total_data_len);
            }
            ESP_LOGI(TAG, "mqtt data topic=%.*s len=%d",
                     (int)(ev->topic_len > 0 ? ev->topic_len : 0),
                     ev->topic != NULL ? ev->topic : "", ev->data_len);
            handle_message(ev->data, (size_t)ev->data_len);
            /* Forwarded through the session-event name: the payload is what the
             * transport delivered. The UI shows a bounded prefix, so MCP
             * handshake traffic also proves the session without extra plumbing. */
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
    /* Publish topic for everything the device sends. Set it before the client
     * starts: the server may send the MCP initialize immediately after the
     * subscription, and the reply built in the event handler needs the topic
     * already populated. */
    snprintf(ctx->mqtt_publish_topic, sizeof(ctx->mqtt_publish_topic), "%s",
             ota->mqtt.publish_topic[0] ? ota->mqtt.publish_topic : "device-server");

    esp_err_t err = esp_mqtt_client_start(ctx->mqtt);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mqtt start failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "mqtt connecting to %s as %s", uri, ota->mqtt.client_id);

    if (ctx->mqtt_events != NULL) {
        const EventBits_t bits = xEventGroupWaitBits(
            ctx->mqtt_events, XIAOZHI_MQTT_CONNECTED_BIT, pdFALSE, pdFALSE,
            pdMS_TO_TICKS(XIAOZHI_MQTT_CONNECT_TIMEOUT_MS));
        if ((bits & XIAOZHI_MQTT_CONNECTED_BIT) == 0) {
            ESP_LOGE(TAG, "mqtt not connected within %d ms",
                     XIAOZHI_MQTT_CONNECT_TIMEOUT_MS);
            return ESP_ERR_TIMEOUT;
        }
    }

    /* No websocket-style hello here. The MQTT session is opened by the server:
     * it sends the MCP initialize request immediately after the subscription.
     * Sending {"type":"hello"} on this transport makes the server drop the
     * connection (verified on the device and from a PC client); the MCP reply
     * in handle_mcp_message() is what keeps the session alive. */

    return ESP_OK;
}

int app_xiaozhi_mqtt_send_text(const char *text) {
    return publish_json(text);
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
    if (ctx->mqtt_events != NULL) {
        xEventGroupClearBits(ctx->mqtt_events, XIAOZHI_MQTT_CONNECTED_BIT);
    }
    ctx->awaiting_hello = false;
    ctx->session_id[0] = '\0';
    xSemaphoreTake(ctx->ws_mutex, portMAX_DELAY);
    if (ctx->mqtt != NULL) {
        esp_mqtt_client_stop(ctx->mqtt);
        esp_mqtt_client_destroy(ctx->mqtt);
        ctx->mqtt = NULL;
    }
    xSemaphoreGive(ctx->ws_mutex);
    xiaozhi_udp_close();
}

int app_xiaozhi_audio_send(const uint8_t *opus, size_t len) {
    return xiaozhi_udp_send_audio(opus, len);
}

uint32_t app_xiaozhi_audio_sample_rate(void) {
    return xiaozhi_udp_sample_rate();
}

bool app_xiaozhi_audio_is_open(void) {
    return xiaozhi_udp_is_open();
}

/** Send one control message with the session id the server hello assigned.
 *
 *  The reference protocol puts session_id in every control message, and the
 *  server answers a message without it with {"type":"goodbye"} (verified). */
static esp_err_t send_session_command(const char *type, const char *state) {
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    if (!app_xiaozhi_mqtt_is_connected() || !xiaozhi_udp_is_open() ||
            ctx->session_id[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }
    char msg[192];
    if (state != NULL) {
        snprintf(msg, sizeof(msg),
                 "{\"session_id\":\"%s\",\"type\":\"%s\",\"state\":\"%s\"}",
                 ctx->session_id, type, state);
    } else {
        snprintf(msg, sizeof(msg), "{\"session_id\":\"%s\",\"type\":\"%s\"}",
                 ctx->session_id, type);
    }
    if (publish_json(msg) < 0) {
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "sent %s%s%s", type, state ? " state=" : "",
             state ? state : "");
    return ESP_OK;
}

esp_err_t app_xiaozhi_audio_listen_start(void) {
    /* "auto": the server's VAD decides when the utterance ends. The device
     * keeps streaming and does not send listen-stop after a fixed window. */
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    if (!app_xiaozhi_mqtt_is_connected() || !xiaozhi_udp_is_open() ||
            ctx->session_id[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }
    char msg[224];
    snprintf(msg, sizeof(msg),
             "{\"session_id\":\"%s\",\"type\":\"listen\",\"state\":\"start\",\"mode\":\"auto\"}",
             ctx->session_id);
    if (publish_json(msg) < 0) {
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "sent listen state=start mode=auto");
    return ESP_OK;
}

esp_err_t app_xiaozhi_audio_listen_stop(void) {
    return send_session_command("listen", "stop");
}

int app_xiaozhi_audio_open_channel(void) {
    /* The server ends an idle session with {"type":"goodbye"} and the channel
     * goes away; the MQTT session itself stays up, so a new hello opens a fresh
     * one. Without this the microphone would be dead after the first idle
     * timeout until the device rebooted. */
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    if (ctx->mqtt == NULL || !app_xiaozhi_mqtt_is_connected()) {
        return -1;
    }
    if (xiaozhi_udp_is_open()) {
        return 0;
    }
    return open_audio_channel() ? 0 : -1;
}

esp_err_t app_xiaozhi_audio_abort(void) {
    /* "abort" carries no state field; the reference protocol sends it bare. */
    return send_session_command("abort", NULL);
}

void app_xiaozhi_reset_session(void) {
    /* Called after the device joins a different network. The MQTT client keeps
     * its own auto-reconnect state, so the broker bit is left to the MQTT
     * events; only the audio session is invalidated here. */
    xiaozhi_ctx_t *ctx = xiaozhi_get_ctx();
    const bool had_channel = xiaozhi_udp_is_open();
    ctx->awaiting_hello = false;
    ctx->session_id[0] = '\0';
    if (had_channel) {
        xiaozhi_udp_close();
        xiaozhi_emit(APP_XZ_EVT_CHANNEL_CLOSED, NULL, 0);
    }
}
