// SPDX-License-Identifier: Apache-2.0
//
// Pure OTA response parsing.
//
// Deliberately free of ESP-IDF dependencies (no HTTP, no NVS, no logging, no
// event emission) so the exact same translation unit is compiled both into the
// firmware and into the host unit test. Keeping one source of truth matters:
// a host test that exercises a re-implementation proves nothing about what
// actually runs on the device.

#include <stdio.h>
#include <string.h>

#include "cJSON.h"

#include "app_xiaozhi_client.h"

/** Copy a cJSON string item into a fixed buffer, truncating rather than failing.
 *  Empty strings and non-strings are treated as absent. */
static bool copy_str(cJSON *item, char *dst, size_t dst_len) {
    if (!cJSON_IsString(item) || !item->valuestring || item->valuestring[0] == '\0') {
        return false;
    }
    snprintf(dst, dst_len, "%s", item->valuestring);
    return true;
}

/** A usable activation code is exactly six ASCII digits. */
static bool is_six_digits(const char *s) {
    if (!s || strlen(s) != 6) {
        return false;
    }
    for (size_t i = 0; i < 6; ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
    }
    return true;
}

esp_err_t app_xiaozhi_parse_ota(const char *json, app_xiaozhi_ota_t *out_ota,
                                char *summary, size_t summary_len) {
    if (!json || !out_ota) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_ota, 0, sizeof(*out_ota));
    if (summary && summary_len) {
        summary[0] = '\0';
    }

    cJSON *root = cJSON_Parse(json);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }

    // Contract: presence of an mqtt object (even an empty one) means the
    // official flow prefers MQTT over WebSocket.
    cJSON *mqtt = cJSON_GetObjectItem(root, "mqtt");
    out_ota->has_mqtt_object = cJSON_IsObject(mqtt);
    if (out_ota->has_mqtt_object) {
        copy_str(cJSON_GetObjectItem(mqtt, "endpoint"), out_ota->mqtt.endpoint,
                 sizeof(out_ota->mqtt.endpoint));
        copy_str(cJSON_GetObjectItem(mqtt, "client_id"), out_ota->mqtt.client_id,
                 sizeof(out_ota->mqtt.client_id));
        copy_str(cJSON_GetObjectItem(mqtt, "username"), out_ota->mqtt.username,
                 sizeof(out_ota->mqtt.username));
        copy_str(cJSON_GetObjectItem(mqtt, "password"), out_ota->mqtt.password,
                 sizeof(out_ota->mqtt.password));
        copy_str(cJSON_GetObjectItem(mqtt, "publish_topic"),
                 out_ota->mqtt.publish_topic, sizeof(out_ota->mqtt.publish_topic));
    }

    cJSON *ws = cJSON_GetObjectItem(root, "websocket");
    cJSON *ws_url = cJSON_IsObject(ws) ? cJSON_GetObjectItem(ws, "url") : NULL;
    cJSON *ws_token = cJSON_IsObject(ws) ? cJSON_GetObjectItem(ws, "token") : NULL;

    cJSON *act = cJSON_GetObjectItem(root, "activation");
    out_ota->has_activation = cJSON_IsObject(act);
    cJSON *code = out_ota->has_activation ? cJSON_GetObjectItem(act, "code") : NULL;
    cJSON *challenge =
        out_ota->has_activation ? cJSON_GetObjectItem(act, "challenge") : NULL;

    if (cJSON_IsString(code) && is_six_digits(code->valuestring)) {
        snprintf(out_ota->activation_code, sizeof(out_ota->activation_code), "%s",
                 code->valuestring);
    }
    copy_str(ws_url, out_ota->websocket_url, sizeof(out_ota->websocket_url));
    copy_str(ws_token, out_ota->websocket_token, sizeof(out_ota->websocket_token));
    copy_str(challenge, out_ota->challenge, sizeof(out_ota->challenge));

    if (summary && summary_len) {
        snprintf(summary, summary_len,
                 "mqtt=%s ws=%s token=%s activation=%s code=%s challenge_len=%d",
                 out_ota->has_mqtt_object ? "yes" : "no",
                 out_ota->websocket_url[0] ? "yes" : "no",
                 out_ota->websocket_token[0] ? "present" : "empty",
                 out_ota->has_activation ? "yes" : "no",
                 out_ota->activation_code[0] ? out_ota->activation_code : "-",
                 (int)strlen(out_ota->challenge));
    }

    cJSON_Delete(root);
    return ESP_OK;
}
