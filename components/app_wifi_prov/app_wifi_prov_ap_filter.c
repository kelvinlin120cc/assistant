// SPDX-License-Identifier: Apache-2.0
//
// Pure AP-list shaping: filter hidden/dummy entries, collapse duplicate
// SSIDs to their strongest BSS, and sort by RSSI descending.
//
// Kept free of ESP-IDF and FreeRTOS so the same translation unit builds for
// both the firmware and the host unit tests (see test/host/).

#include "app_wifi_prov_ap_filter.h"

#include <string.h>

void app_wifi_prov_ap_shrink(char *ssid) {
    if (ssid == NULL) {
        return;
    }
    // Trim trailing spaces: several APs padding the SSID field would
    // otherwise render as near-identical list rows.
    size_t len = strlen(ssid);
    while (len > 0 && ssid[len - 1] == ' ') {
        ssid[--len] = '\0';
    }
}

bool app_wifi_prov_ap_usable(const char *ssid) {
    if (ssid == NULL || ssid[0] == '\0') {
        return false;   // Hidden network: nothing to show or pick.
    }
    // Join requests for these pseudo-SSIDs never succeed; they are probe
    // artefacts emitted by some handsets/hotspots.
    for (size_t i = 0; app_wifi_prov_dummy_ssids[i] != NULL; ++i) {
        if (strcmp(ssid, app_wifi_prov_dummy_ssids[i]) == 0) {
            return false;
        }
    }
    return true;
}

static void swap_ap(app_wifi_prov_ap_t *a, app_wifi_prov_ap_t *b) {
    app_wifi_prov_ap_t tmp = *a;
    *a = *b;
    *b = tmp;
}

size_t app_wifi_prov_ap_shape(app_wifi_prov_ap_t *aps, size_t count,
                              size_t cap) {
    if (aps == NULL) {
        return 0;
    }
    if (count > cap) {
        count = cap;
    }

    // 1. Normalise + drop unusable entries, preserving order.
    size_t kept = 0;
    for (size_t i = 0; i < count; ++i) {
        app_wifi_prov_ap_shrink(aps[i].ssid);
        if (!app_wifi_prov_ap_usable(aps[i].ssid)) {
            continue;
        }
        if (kept != i) {
            aps[kept] = aps[i];
        }
        ++kept;
    }

    // 2. Collapse duplicate SSIDs, keeping the strongest BSS. Meshed home
    //    networks routinely advertise 3-5 BSSIDs under one name.
    size_t unique = 0;
    for (size_t i = 0; i < kept; ++i) {
        bool merged = false;
        for (size_t j = 0; j < unique; ++j) {
            if (strcmp(aps[i].ssid, aps[j].ssid) == 0) {
                if (aps[i].rssi > aps[j].rssi) {
                    aps[j].rssi = aps[i].rssi;
                    aps[j].authmode = aps[i].authmode;
                    aps[j].channel = aps[i].channel;
                }
                merged = true;
                break;
            }
        }
        if (!merged) {
            if (unique != i) {
                aps[unique] = aps[i];
            }
            ++unique;
        }
    }

    // 3. Insertion sort by RSSI descending. The list is short (<= 24) and
    //    nearly sorted in practice, so this beats a general sort and keeps
    //    equal-RSSI entries in scan order.
    for (size_t i = 1; i < unique; ++i) {
        size_t j = i;
        while (j > 0 && aps[j - 1].rssi < aps[j].rssi) {
            swap_ap(&aps[j - 1], &aps[j]);
            --j;
        }
    }

    return unique;
}
