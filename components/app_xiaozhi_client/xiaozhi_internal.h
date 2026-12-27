// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_websocket_client.h"
#include "esp_app_desc.h"
#include "mqtt_client.h"
#include "app_xiaozhi_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Shared, single-owner client context. Defined in xiaozhi_client.c. */
typedef struct {
    char ota_url[256];
    char mac[32];
    char client_id[37];          // UUID v4 string + NUL.
    app_xiaozhi_cb_t on_event;
    void *event_ctx;
    esp_websocket_client_handle_t ws;
    SemaphoreHandle_t ws_mutex;  // Guards ws handle ownership across tasks.
    EventGroupHandle_t hello_events;  // Bit0 = valid server hello received.
    esp_mqtt_client_handle_t mqtt;
    EventGroupHandle_t mqtt_events;   // Bit0 = broker connection established.
    char mqtt_publish_topic[64];      // Device -> server topic from the OTA config.
    /** Server-assigned audio session id; every control message carries it. */
    char session_id[40];
    /** True while waiting for the server hello that describes the UDP channel. */
    volatile bool awaiting_hello;
    /** Sample rate the server chose for the audio channel (it may differ from
     *  the rate the hello requested). Zero until the channel is open. */
    uint32_t server_sample_rate;
} xiaozhi_ctx_t;

#define XIAOZHI_HELLO_BIT (1 << 0)
#define XIAOZHI_MQTT_CONNECTED_BIT (1 << 0)

xiaozhi_ctx_t *xiaozhi_get_ctx(void);

/** Firmware version from the flashed app_desc, i.e. the same value as the
 *  .irisfw manifest release. Avoids a second hardcoded version string. */
static inline const char *xiaozhi_app_version(void) {
    const esp_app_desc_t *desc = esp_app_get_description();
    return (desc != NULL && desc->version[0] != '\0') ? desc->version : "unknown";
}

/** Emit an event through the configured callback (no-op if unset). */
void xiaozhi_emit(app_xiaozhi_event_t event, const char *data, size_t len);

/** WebSocket event handler installed on the client. */
void xiaozhi_ws_event_handler(void *handler_arg, esp_event_base_t base,
                              int32_t event_id, void *event_data);

/** Allocate the device hello JSON (caller frees). Shared by both transports. */
char *xiaozhi_build_hello(void);

/** MQTT event handler installed on the client. */
void xiaozhi_mqtt_event_handler(void *handler_arg, esp_event_base_t base,
                                int32_t event_id, void *event_data);

/* --- Encrypted UDP audio channel (xiaozhi_udp.c) --- */

/** Open the audio channel from the server hello parameters. @p key and
 *  @p nonce are the decoded 16-byte values; @p sample_rate is the server's. */
esp_err_t xiaozhi_udp_open(const char *host, int port, const uint8_t *key,
                           const uint8_t *nonce, uint32_t sample_rate);

/** Encrypt and send one Opus frame. Returns the frame size or -1. */
int xiaozhi_udp_send_audio(const uint8_t *opus, size_t len);

bool xiaozhi_udp_is_open(void);

/** Sample rate the channel runs at, 0 when closed. */
uint32_t xiaozhi_udp_sample_rate(void);

void xiaozhi_udp_close(void);

#ifdef __cplusplus
}
#endif
