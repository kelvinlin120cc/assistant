// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** One saved credential pair, borrowed from the credential store. */
typedef struct {
    const char *ssid;
    const char *password;
} app_wifi_prov_saved_entry_t;

/** Find @p ssid in @p entries and copy its password into @p out.
 *
 *  Pure lookup policy shared by the firmware wrapper and host tests. An empty
 *  password represents a saved open network. Never logs credentials.
 *
 *  @return ESP_OK when found, ESP_ERR_NOT_FOUND when absent,
 *          ESP_ERR_INVALID_ARG / ESP_ERR_INVALID_SIZE for bad arguments. */
esp_err_t app_wifi_prov_find_saved_password(
    const app_wifi_prov_saved_entry_t *entries, size_t count,
    const char *ssid, char *out, size_t out_len);

#ifdef __cplusplus
}
#endif
