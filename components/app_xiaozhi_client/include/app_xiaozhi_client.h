// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Default OTA endpoint (xiaozhi-esp32 v2.6.0 Kconfig.projbuild CONFIG_OTA_URL). */
#define APP_XIAOZHI_OTA_URL "https://api.tenclass.net/xiaozhi/ota/"

/** Protocol baseline: hello audio_params (xiaozhi-esp32 v2.6.0 websocket.md). */
#define APP_XIAOZHI_AUDIO_FORMAT   "opus"
#define APP_XIAOZHI_SAMPLE_RATE    16000
#define APP_XIAOZHI_CHANNELS       1
#define APP_XIAOZHI_FRAME_DURATION 20
/** Server-hello wait timeout; v2.6.0 websocket_protocol.cc uses pdMS_TO_TICKS(10000). */
#define APP_XIAOZHI_HELLO_TIMEOUT_MS 10000

/** Client events delivered to the composition root. */
typedef enum {
    APP_XZ_EVT_OTA_OK = 0,       /**< OTA query succeeded; data = sanitized JSON summary. */
    APP_XZ_EVT_OTA_FAIL,         /**< OTA query failed; data = error description. */
    APP_XZ_EVT_ACTIVATION_CODE,  /**< data = six-digit activation.code. */
    APP_XZ_EVT_ACTIVATING,       /**< activate poll pending (HTTP 202). */
    APP_XZ_EVT_BOUND,            /**< activation complete (HTTP 200). */
    APP_XZ_EVT_TRANSPORT_MQTT,   /**< OTA response carried an mqtt object; WS path not used. */
    APP_XZ_EVT_WS_CONNECTED,     /**< wss connected and valid server hello received. */
    APP_XZ_EVT_WS_HELLO_TIMEOUT, /**< no valid server hello within 10s. */
    APP_XZ_EVT_WS_TEXT,          /**< server JSON text; data = raw text. */
    APP_XZ_EVT_WS_AUDIO,         /**< server binary Opus frame; data/len via audio accessor. */
    APP_XZ_EVT_WS_DISCONNECTED,
    APP_XZ_EVT_MQTT_CONNECTED,   /**< Broker connection up and subscription sent. */
    APP_XZ_EVT_MQTT_DISCONNECTED,
    APP_XZ_EVT_CHANNEL_OPEN,     /**< UDP audio channel ready; server params known. */
    APP_XZ_EVT_CHANNEL_CLOSED,   /**< Audio channel closed (server goodbye or local). */
    APP_XZ_EVT_TTS_STOP,         /**< The server finished speaking; the turn is over. */
    APP_XZ_EVT_TTS_START,        /**< The server started replying; the utterance is over. */
} app_xiaozhi_event_t;

typedef void (*app_xiaozhi_cb_t)(app_xiaozhi_event_t event,
                                 const char *data, size_t len, void *ctx);

typedef struct {
    const char *ota_url;         /**< NULL uses APP_XIAOZHI_OTA_URL. */
    const char *mac_address;     /**< Device-Id header value (aa:bb:...). */
    app_xiaozhi_cb_t on_event;
    void *event_ctx;
} app_xiaozhi_config_t;

/** MQTT transport configuration from the OTA response.
 *
 *  This deployment answers the OTA query with both an mqtt object and a wss
 *  URL, but the wss endpoint closes every session right after the upgrade, so
 *  the mqtt credentials are the usable transport. */
typedef struct {
    char endpoint[96];       /**< Broker host, no scheme or port. */
    char client_id[160];     /**< GID group prefix + MAC + Client-Id. */
    char username[128];
    char password[176];
    char publish_topic[64];  /**< Device -> server topic (e.g. device-server). */
} app_xiaozhi_mqtt_t;

/** Parsed OTA configuration snapshot (public subset needed by step one). */
typedef struct {
    char activation_code[8];     /**< Six digits + NUL, empty when already bound. */
    char websocket_url[256];
    char websocket_token[256];
    char challenge[128];         /**< v2 activation challenge; empty for v1. */
    app_xiaozhi_mqtt_t mqtt;
    bool has_mqtt_object;        /**< True = official contract prefers MQTT over WS. */
    bool has_activation;
} app_xiaozhi_ota_t;

/** Parse an OTA JSON response body into out_ota.
 *
 *  Pure function: no network, no NVS, no event emission. Extracted so the
 *  contract mapping (mqtt-vs-websocket precedence, six-digit code, token
 *  handling, malformed-input tolerance) is host-testable without a device.
 *
 *  Returns ESP_OK when the body is a JSON object (even if every optional field
 *  is absent), ESP_ERR_INVALID_ARG on NULL/empty input, and ESP_FAIL when the
 *  body is not a JSON object. Absent or wrongly-typed fields leave the
 *  corresponding output members zeroed instead of failing the whole parse.
 *
 *  @param json      NUL-terminated response body.
 *  @param out_ota   Receives the parsed result; zeroed before parsing.
 *  @param summary   Optional; receives a sanitized one-line description that is
 *                   safe to log (no secret values, only presence/length).
 *  @param summary_len Size of summary in bytes.
 */
esp_err_t app_xiaozhi_parse_ota(const char *json, app_xiaozhi_ota_t *out_ota,
                                char *summary, size_t summary_len);

/** Initialize client identity. Loads or creates a persistent UUID v4 Client-Id in NVS. */
esp_err_t app_xiaozhi_init(const app_xiaozhi_config_t *config);

/** Return the persistent Client-Id UUID v4 string (stable across reboots). */
esp_err_t app_xiaozhi_get_client_id(char *out, size_t out_len);

/** POST OTA query. On success fills out_ota (may be NULL) and emits OTA_OK plus
 *  ACTIVATION_CODE / TRANSPORT_MQTT as applicable. Blocking; call from a task. */
esp_err_t app_xiaozhi_ota_query(app_xiaozhi_ota_t *out_ota);

/** Poll POST <ota_url>activate with Activation-Version:1 and body {}.
 *  One attempt: HTTP 202 -> APP_XZ_EVT_ACTIVATING, 200 -> APP_XZ_EVT_BOUND. */
esp_err_t app_xiaozhi_activate_once(void);

/** Establish wss connection using websocket_url/token, send hello, and wait up to
 *  10s for a valid server hello. Emits WS_CONNECTED or WS_HELLO_TIMEOUT.
 *  Returns ESP_OK only after a valid server hello. Blocking; call from a task. */
esp_err_t app_xiaozhi_ws_connect(const app_xiaozhi_ota_t *ota);

/** Send a JSON text or a binary Opus frame (v1 raw Opus). */
int app_xiaozhi_ws_send_text(const char *text);
int app_xiaozhi_ws_send_opus(const uint8_t *data, size_t len);

/** True while the wss channel is connected. */
bool app_xiaozhi_ws_is_connected(void);

/** Close the wss channel and release the client. Idempotent. */
void app_xiaozhi_ws_close(void);

/** Connect the MQTT transport from the OTA configuration.
 *
 *  Builds mqtts://<endpoint>:8883 with the IDF CA bundle, connects with the
 *  OTA credentials, subscribes to @c devices/p2p/<mac> (the OTA
 *  @c subscribe_topic is the literal string "null") and publishes a hello on
 *  the OTA publish topic. Blocking up to 10 s; call from a task.
 *
 *  Server payloads arrive as APP_XZ_EVT_WS_TEXT: the event name is historical,
 *  the payload is whatever the transport delivered. */
esp_err_t app_xiaozhi_mqtt_connect(const app_xiaozhi_ota_t *ota);

/** Publish a JSON control message on the OTA publish topic. */
int app_xiaozhi_mqtt_send_text(const char *text);

/** True while the broker connection is up. */
bool app_xiaozhi_mqtt_is_connected(void);

/** Stop and destroy the MQTT client. Idempotent. */
void app_xiaozhi_mqtt_close(void);

/** Drop the current audio session after a network change.
 *
 *  Closes the UDP channel (if any) and clears the session id, emitting
 *  CHANNEL_CLOSED. The MQTT client and its auto-reconnect state are left
 *  untouched; the next microphone tap sends a fresh hello. */
void app_xiaozhi_reset_session(void);

/** Send one Opus frame on the audio channel. Returns the frame size or -1. */
int app_xiaozhi_audio_send(const uint8_t *opus, size_t len);

/** Sample rate the audio channel negotiated (0 when closed). */
uint32_t app_xiaozhi_audio_sample_rate(void);

/** True while the audio channel is open. */
bool app_xiaozhi_audio_is_open(void);

/** Ask the server for a new audio channel if none is open.
 *
 *  The server closes an idle session after a while; the MQTT session survives,
 *  so sending the channel hello again opens a fresh one and the next channel-open
 *  event carries its parameters. Returns 0 when a hello was sent (or a channel
 *  was already open), -1 when the transport is gone. */
int app_xiaozhi_audio_open_channel(void);

/** Ask the server to start listening in auto mode (needs an open channel and
 *  session id). The server's VAD decides when the utterance ends, so the
 *  device keeps streaming until APP_XZ_EVT_TTS_START arrives. */
esp_err_t app_xiaozhi_audio_listen_start(void);

/** Tell the server the utterance ended. */
esp_err_t app_xiaozhi_audio_listen_stop(void);

/** Abort the current turn and drop whatever the server is still sending.
 *
 *  Sent when the user taps the microphone again while a turn is running; the
 *  reply is the server's own stop, so the caller only has to stop its own
 *  uplink and reset the UI. */
esp_err_t app_xiaozhi_audio_abort(void);

#ifdef __cplusplus
}
#endif
