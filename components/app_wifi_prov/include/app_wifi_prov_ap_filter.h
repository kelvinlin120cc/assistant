// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "app_wifi_prov.h"

#ifdef __cplusplus
extern "C" {
#endif

/** SSIDs that must never appear in the picker: they describe probe traffic
 *  rather than a joinable network, and connecting to them cannot succeed.
 *  NULL-terminated. */
extern const char *const app_wifi_prov_dummy_ssids[];

/** Trim trailing spaces in place. NULL-tolerant. */
void app_wifi_prov_ap_shrink(char *ssid);

/** True when @p ssid is worth showing: non-empty and not a dummy entry. */
bool app_wifi_prov_ap_usable(const char *ssid);

/** Normalise and order an AP list in place.
 *
 * Steps: trim, drop unusable, collapse duplicate SSIDs to the strongest BSS,
 * then sort by RSSI descending (stable for ties).
 *
 * @param aps    Array to shape in place.
 * @param count  Valid entries in @p aps.
 * @param cap    Capacity of @p aps; @p count is clamped to it.
 * @return       Number of entries remaining at the front of @p aps.
 */
size_t app_wifi_prov_ap_shape(app_wifi_prov_ap_t *aps, size_t count,
                              size_t cap);

#ifdef __cplusplus
}
#endif
