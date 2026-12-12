// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_websocket_client.h"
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
} xiaozhi_ctx_t;

#define XIAOZHI_HELLO_BIT (1 << 0)
#define XIAOZHI_MQTT_CONNECTED_BIT (1 << 0)

xiaozhi_ctx_t *xiaozhi_get_ctx(void);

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

#ifdef __cplusplus
}
#endif
