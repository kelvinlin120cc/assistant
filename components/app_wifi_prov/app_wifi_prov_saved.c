// SPDX-License-Identifier: Apache-2.0

#include "app_wifi_prov_saved.h"

#include <string.h>

esp_err_t app_wifi_prov_find_saved_password(
    const app_wifi_prov_saved_entry_t *entries, size_t count,
    const char *ssid, char *out, size_t out_len) {
    if (ssid == NULL || ssid[0] == '\0' || out == NULL || out_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '\0';
    if (entries == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    for (size_t i = 0; i < count; ++i) {
        if (entries[i].ssid == NULL || entries[i].password == NULL) {
            continue;
        }
        if (strcmp(entries[i].ssid, ssid) != 0) {
            continue;
        }
        const size_t len = strlen(entries[i].password);
        if (len >= out_len) {
            return ESP_ERR_INVALID_SIZE;
        }
        memcpy(out, entries[i].password, len + 1);
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}
