// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Wi-Fi provisioning states reported to the composition root. */
typedef enum {
    APP_WIFI_PROV_SCANNING = 0,
    APP_WIFI_PROV_CONNECTING,
    APP_WIFI_PROV_CONNECTED,
    APP_WIFI_PROV_DISCONNECTED,
    APP_WIFI_PROV_CONFIG_ENTER,   /**< SoftAP + captive portal is up (192.168.4.1). */
    APP_WIFI_PROV_CONFIG_EXIT,    /**< Credentials saved; portal is closing. */
} app_wifi_prov_event_t;

/** One visible access point for the on-device picker.
 *  Deliberately flat and esp_wifi-free so UI code never includes driver headers. */
typedef struct {
    char ssid[33];      /**< NUL-terminated; 32 is the 802.11 maximum. */
    int8_t rssi;        /**< dBm, negative; closer to 0 is stronger. */
    uint8_t authmode;   /**< WIFI_AUTH_OPEN means no password prompt is needed. */
    uint8_t channel;
} app_wifi_prov_ap_t;

/** Maximum entries app_wifi_prov_get_ap_list() will ever return. */
#define APP_WIFI_PROV_AP_LIST_MAX 24

/** SoftAP SSID prefix. The underlying WifiManager appends "-<4 hex MAC
 *  digits>", so this value must NOT end with a dash: "XIAOZHI-" produced the
 *  confusing "XIAOZHI--08F2", which never matched the on-screen instruction. */
#define APP_WIFI_PROV_AP_SSID_PREFIX "XIAOZHI"


/** Event callback. Runs on the Wi-Fi event task; keep handlers short. */
typedef void (*app_wifi_prov_cb_t)(app_wifi_prov_event_t event, const char *data, void *ctx);

/** Configuration for the provisioning wrapper. */
typedef struct {
    const char *ap_ssid_prefix;  /**< SoftAP SSID prefix; APP_WIFI_PROV_AP_SSID_PREFIX when NULL. */
    const char *language;        /**< Portal language; default "zh-CN" when NULL. */
    app_wifi_prov_cb_t on_event;
    void *event_ctx;
} app_wifi_prov_config_t;

/** Initialize NVS/event loop dependencies and the underlying WifiManager.
 * Call once at boot. Returns ESP_OK on success; output unchanged on failure. */
esp_err_t app_wifi_prov_init(const app_wifi_prov_config_t *config);

/** Start station mode with saved credentials, or SoftAP portal when none exist.
 * Non-blocking. Must be called after app_wifi_prov_init(). */
esp_err_t app_wifi_prov_start(void);

/** True once the station has a valid IP. */
bool app_wifi_prov_is_connected(void);

/** Fallback only: start the SoftAP captive portal.
 *
 *  The on-screen picker no longer needs this. It exists for the one case the
 *  screen cannot cover: a device that has never been provisioned and whose
 *  on-screen attempts all failed. The library stops the station when the AP
 *  starts, so the connection drops by design and this must never run on a
 *  normal network change. Non-blocking; ESP_OK when the AP is (now) active. */
esp_err_t app_wifi_prov_start_config_ap(void);

/** Scan for access points without touching the current connection.
 *
 *  Runs entirely in station mode: no SoftAP, no disconnect. The radio leaves the
 *  serving channel for a moment while sweeping, so callers should avoid this
 *  while audio is streaming. Blocking for up to @p timeout_ms; call off the UI
 *  task. Results are cached for app_wifi_prov_get_ap_list().
 *
 *  @return ESP_OK when a scan completed (possibly with zero results),
 *          ESP_ERR_TIMEOUT when the driver did not finish in time. */
esp_err_t app_wifi_prov_scan(uint32_t timeout_ms);

/** SSID of the network the station targets, or empty when none is saved.
 *  This is the configured target, not proof of a live association; use
 *  app_wifi_prov_is_connected() for that. */
esp_err_t app_wifi_prov_get_connected_ssid(char *out, size_t out_len);

/** RSSI of the current association in dBm (negative).
 *
 *  Distinct from app_wifi_prov_get_connected_ssid(): that reports the saved
 *  target even while the station is down, this reports a live association and
 *  fails when there is none. The settings card shows both together, so the
 *  caller can present "name + strength" only when the link really exists. */
esp_err_t app_wifi_prov_get_connected_rssi(int8_t *out);

/** Hardware MAC in "aa:bb:cc:dd:ee:ff" form; copies at most out_len-1 bytes. */
esp_err_t app_wifi_prov_get_mac(char *out, size_t out_len);

/** The SoftAP SSID this device actually starts, e.g. "XIAOZHI-08F2".
 *
 *  The UI cannot name it from the compiled scene: the suffix comes from the
 *  MAC. Derives the same string the underlying configuration AP uses, so the
 *  on-screen instruction matches what a phone sees. Writes an empty string and
 *  returns an error when the MAC is unavailable. Needs out_len >= 13 bytes. */
esp_err_t app_wifi_prov_format_ap_ssid(char *out, size_t out_len);

/** Snapshot of the last scan, filtered and sorted strongest-first.
 *
 * Reads the cache filled by app_wifi_prov_scan(); it never triggers a scan, so
 * it is cheap enough to poll. Duplicate SSIDs are collapsed to their strongest
 * BSS, and hidden (empty-SSID) networks are dropped. Empty until the first scan
 * completes, and while the fallback config AP is running the scan cache is not
 * used -- the portal's own list is.
 *
 * @param out      Destination array; may be NULL when @p cap is 0.
 * @param cap      Capacity of @p out in entries.
 * @return         Number of entries written (0 when config AP is inactive,
 *                 still scanning, or nothing is in range).
 */
size_t app_wifi_prov_get_ap_list(app_wifi_prov_ap_t *out, size_t cap);

/** Validate credentials and persist them on success.
 *
 * BLOCKING for up to ~10 s (25 s on 5 GHz-capable targets) while the driver
 * associates; never call this from the UI/render task. On success the
 * credentials are already in NVS but the station is left DISCONNECTED 鈥?call
 * app_wifi_prov_start() to establish the connection that actually persists.
 *
 * @return ESP_OK when the AP accepted the credentials, ESP_ERR_INVALID_ARG
 *         for empty/oversized input, ESP_ERR_INVALID_STATE when the config AP
 *         is not running, ESP_FAIL when association was rejected.
 */
esp_err_t app_wifi_prov_connect(const char *ssid, const char *password);

/** True when the config AP (and therefore on-device picking) is available. */
bool app_wifi_prov_is_config_mode(void);

/** Look up a password saved by a previous successful connection to @p ssid.
 *
 *  Reads the in-memory credential list loaded from NVS namespace "wifi" by
 *  SsidManager; no NVS access or logging happens here. An empty password
 *  represents a saved open network. The caller owns @p out and must wipe it
 *  after use; never log the returned value.
 *
 *  @return ESP_OK when @p ssid has a saved entry, ESP_ERR_NOT_FOUND otherwise,
 *          ESP_ERR_INVALID_ARG / ESP_ERR_INVALID_SIZE for bad arguments. */
esp_err_t app_wifi_prov_get_saved_password(const char *ssid, char *out, size_t out_len);

#ifdef __cplusplus
}
#endif
