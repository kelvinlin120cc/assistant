// SPDX-License-Identifier: Apache-2.0

#include "app_wifi_prov.h"
#include "app_wifi_prov_ap_filter.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "esp_event.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "ssid_manager.h"
#include "wifi_manager.h"

static const char *TAG = "app_wifi_prov";

// SSIDs that only ever appear as probe artefacts. Joining them cannot
// succeed, so they are noise in a 6-row picker.
extern "C" const char *const app_wifi_prov_dummy_ssids[] = {
    "-",           // bare hyphen
    "0x",          // hex prefix probe
    "                    ",  // all-space probe
    "hidden",
    "<hidden>",
    nullptr,
};


namespace {

struct ProvContext {
    app_wifi_prov_cb_t on_event = nullptr;
    void *event_ctx = nullptr;
};

ProvContext g_ctx;

/* --- On-demand scan -------------------------------------------------------
 *
 * The picker needs an AP list without disturbing the connection, so the scan
 * runs in plain station mode. The difficulty is ownership of the results: the
 * driver keeps them in its own buffer and hands them over exactly once, and
 * WifiStation has its own SCAN_DONE handler that consumes them for its saved
 * networks. Whoever calls esp_wifi_scan_get_ap_records() first wins, so this
 * handler claims the results only when app_wifi_prov_scan() asked for a scan;
 * every other SCAN_DONE returns immediately and leaves the station's own
 * reconnect logic untouched.
 *
 * The handler is registered during init(), before the station starts, so it is
 * always called ahead of the station's handler. */

struct ScanCache {
    SemaphoreHandle_t done = nullptr;      // signalled by the ISR-safe event task
    volatile bool pending = false;         // a scan was requested by us
    std::vector<wifi_ap_record_t> records; // last completed scan
    size_t count = 0;
};

ScanCache g_scan;

void scan_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)base;
    (void)data;
    if (id != WIFI_EVENT_SCAN_DONE || !g_scan.pending) {
        return;   // not ours: let the station handle it
    }
    uint16_t found = 0;
    if (esp_wifi_scan_get_ap_num(&found) == ESP_OK && found > 0) {
        g_scan.records.resize(found);
        if (esp_wifi_scan_get_ap_records(&found, g_scan.records.data()) != ESP_OK) {
            found = 0;
        }
        g_scan.records.resize(found);
    } else {
        g_scan.records.clear();
    }
    g_scan.count = found;
    g_scan.pending = false;
    xSemaphoreGive(g_scan.done);
}

app_wifi_prov_event_t map_event(WifiEvent event) {
    switch (event) {
        case WifiEvent::Scanning:     return APP_WIFI_PROV_SCANNING;
        case WifiEvent::Connecting:   return APP_WIFI_PROV_CONNECTING;
        case WifiEvent::Connected:    return APP_WIFI_PROV_CONNECTED;
        case WifiEvent::Disconnected: return APP_WIFI_PROV_DISCONNECTED;
        case WifiEvent::ConfigModeEnter: return APP_WIFI_PROV_CONFIG_ENTER;
        case WifiEvent::ConfigModeExit:  return APP_WIFI_PROV_CONFIG_EXIT;
    }
    return APP_WIFI_PROV_DISCONNECTED;
}

}  // namespace

extern "C" esp_err_t app_wifi_prov_init(const app_wifi_prov_config_t *config) {
    if (config == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    g_ctx.on_event = config->on_event;
    g_ctx.event_ctx = config->event_ctx;

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) {
        return ret;
    }
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    auto &wifi = WifiManager::GetInstance();
    WifiManagerConfig wifi_config;
    wifi_config.ssid_prefix = config->ap_ssid_prefix ? config->ap_ssid_prefix
                                                     : APP_WIFI_PROV_AP_SSID_PREFIX;
    wifi_config.language = config->language ? config->language : "zh-CN";
    // Keep the portal minimal: no custom OTA URL or sleep timer fields for this step.
    wifi_config.show_ota_config = false;
    wifi_config.show_sleep_config = false;

    if (!wifi.Initialize(wifi_config)) {
        ESP_LOGE(TAG, "WifiManager initialization failed");
        return ESP_FAIL;
    }

    /* Registered before the station starts so this handler sees SCAN_DONE
     * ahead of WifiStation's own. Without the ordering the station would consume
     * the results of our on-demand scans and the picker would stay empty. */
    g_scan.done = xSemaphoreCreateBinary();
    if (g_scan.done == nullptr) {
        ESP_LOGE(TAG, "scan semaphore allocation failed");
        return ESP_ERR_NO_MEM;
    }
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, WIFI_EVENT_SCAN_DONE, scan_event_handler, nullptr, nullptr));

    wifi.SetEventCallback([](WifiEvent event, const std::string &data) {
        if (g_ctx.on_event) {
            g_ctx.on_event(map_event(event), data.c_str(), g_ctx.event_ctx);
        }
    });

    ESP_LOGI(TAG, "Wi-Fi provisioning initialized");
    return ESP_OK;
}

extern "C" esp_err_t app_wifi_prov_start(void) {
    auto &wifi = WifiManager::GetInstance();
    if (!wifi.IsInitialized()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (SsidManager::GetInstance().GetSsidList().empty()) {
        ESP_LOGI(TAG, "No saved Wi-Fi; starting SoftAP captive portal at http://192.168.4.1");
        wifi.StartConfigAp();
    } else {
        ESP_LOGI(TAG, "Saved Wi-Fi found; starting station");
        wifi.StartStation();
    }
    return ESP_OK;
}

extern "C" bool app_wifi_prov_is_connected(void) {
    return WifiManager::GetInstance().IsConnected();
}

extern "C" esp_err_t app_wifi_prov_start_config_ap(void) {
    auto &wifi = WifiManager::GetInstance();
    if (!wifi.IsInitialized()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (wifi.IsConfigMode()) {
        return ESP_OK;
    }
    // Non-blocking; the library stops the station first, so the connection
    // drops by design when the user asks to change networks.
    ESP_LOGI(TAG, "Re-entering provisioning: starting config AP");
    wifi.StartConfigAp();
    return ESP_OK;
}

extern "C" esp_err_t app_wifi_prov_get_connected_ssid(char *out, size_t out_len) {
    if (out == nullptr || out_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '\0';
    const std::string ssid = WifiManager::GetInstance().GetSsid();
    if (ssid.empty()) {
        return ESP_ERR_NOT_FOUND;
    }
    snprintf(out, out_len, "%s", ssid.c_str());
    return ESP_OK;
}

extern "C" esp_err_t app_wifi_prov_get_connected_rssi(int8_t *out) {
    if (out == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    wifi_ap_record_t ap{};
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    *out = ap.rssi;
    return ESP_OK;
}

extern "C" esp_err_t app_wifi_prov_get_mac(char *out, size_t out_len) {
    if (out == nullptr || out_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const std::string mac = WifiManager::GetInstance().GetMacAddress();
    if (mac.empty()) {
        return ESP_FAIL;
    }
    snprintf(out, out_len, "%s", mac.c_str());
    return ESP_OK;
}

extern "C" bool app_wifi_prov_is_config_mode(void) {
    return WifiManager::GetInstance().IsConfigMode();
}

extern "C" esp_err_t app_wifi_prov_format_ap_ssid(char *out, size_t out_len) {
    if (out == nullptr || out_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '\0';

    char mac[20];
    const esp_err_t err = app_wifi_prov_get_mac(mac, sizeof(mac));
    if (err != ESP_OK) {
        return err;
    }

    // WifiConfigurationAp::GetSsid() formats "<prefix>-%02X%02X" from the last
    // two MAC bytes. Deriving it here keeps the instruction on the screen
    // correct without reaching into the third-party instance.
    const size_t len = strlen(mac);
    unsigned int high = 0, low = 0;
    if (len < 5 || sscanf(mac + len - 5, "%2x:%2x", &high, &low) != 2) {
        return ESP_FAIL;
    }
    snprintf(out, out_len, "%s-%02X%02X", APP_WIFI_PROV_AP_SSID_PREFIX,
             high & 0xFF, low & 0xFF);
    return ESP_OK;
}

extern "C" esp_err_t app_wifi_prov_scan(uint32_t timeout_ms) {
    if (g_scan.done == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    // One scan at a time: the cache and the driver buffer are single-owner.
    static SemaphoreHandle_t scan_lock = xSemaphoreCreateMutex();
    if (scan_lock == nullptr || xSemaphoreTake(scan_lock, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(g_scan.done, 0);   // drop a stale completion
    g_scan.pending = true;

    // A null config scans every channel actively. Passive is avoided because a
    // full passive sweep is slow enough to be visible as a stall.
    esp_err_t err = esp_wifi_scan_start(nullptr, false);
    if (err != ESP_OK) {
        g_scan.pending = false;
        xSemaphoreGive(scan_lock);
        ESP_LOGW(TAG, "scan start failed: %s", esp_err_to_name(err));
        return err;
    }

    if (xSemaphoreTake(g_scan.done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        // Leave pending set: if the results arrive late the handler still
        // collects them, and the next scan clears the flag.
        xSemaphoreGive(scan_lock);
        ESP_LOGW(TAG, "scan timed out after %u ms", (unsigned)timeout_ms);
        return ESP_ERR_TIMEOUT;
    }

    ESP_LOGI(TAG, "scan complete: %u APs", (unsigned)g_scan.count);
    xSemaphoreGive(scan_lock);
    return ESP_OK;
}

extern "C" size_t app_wifi_prov_get_ap_list(app_wifi_prov_ap_t *out,
                                            size_t cap) {
    if (out == nullptr || cap == 0) {
        return 0;
    }

    // The fallback portal keeps its own list; use it while it is up so the
    // screen matches what the phone sees.
    if (WifiManager::GetInstance().IsConfigMode()) {
        const std::vector<wifi_ap_record_t> records =
            WifiManager::GetInstance().GetAccessPoints();
        const size_t limit = cap < APP_WIFI_PROV_AP_LIST_MAX ? cap
                                                             : APP_WIFI_PROV_AP_LIST_MAX;
        const size_t count = records.size() < limit ? records.size() : limit;
        for (size_t i = 0; i < count; ++i) {
            memcpy(out[i].ssid, records[i].ssid, sizeof(out[i].ssid) - 1);
            out[i].ssid[sizeof(out[i].ssid) - 1] = '\0';
            out[i].rssi = records[i].rssi;
            out[i].authmode = records[i].authmode;
            out[i].channel = records[i].primary;
        }
        return app_wifi_prov_ap_shape(out, count, limit);
    }

    const size_t limit = cap < APP_WIFI_PROV_AP_LIST_MAX ? cap
                                                         : APP_WIFI_PROV_AP_LIST_MAX;
    const size_t count = g_scan.records.size() < limit ? g_scan.records.size()
                                                       : limit;
    for (size_t i = 0; i < count; ++i) {
        // ssid is uint8_t[33]; copy then force termination in case the driver
        // filled all 32 bytes.
        memcpy(out[i].ssid, g_scan.records[i].ssid, sizeof(out[i].ssid) - 1);
        out[i].ssid[sizeof(out[i].ssid) - 1] = '\0';
        out[i].rssi = g_scan.records[i].rssi;
        out[i].authmode = g_scan.records[i].authmode;
        out[i].channel = g_scan.records[i].primary;
    }
    return app_wifi_prov_ap_shape(out, count, limit);
}

extern "C" esp_err_t app_wifi_prov_connect(const char *ssid,
                                           const char *password) {
    if (ssid == nullptr || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (password == nullptr) {
        password = "";
    }
    // 32 / 64 are the 802.11 limits; reject early instead of letting the
    // driver silently truncate into a failed association.
    if (strlen(ssid) > 32 || strlen(password) > 64) {
        return ESP_ERR_INVALID_ARG;
    }

    // Do NOT log the password, and do not log the SSID at info level here:
    // this path runs while the user is looking at the screen, and the
    // credential-bearing string must not reach a shared log sink.
    ESP_LOGI(TAG, "On-device connect attempt (ssid_len=%u)", (unsigned)strlen(ssid));

    if (WifiManager::GetInstance().IsConfigMode()) {
        // Fallback portal is up. Its own ConnectToWifi() stops the AP and joins
        // the station, and it verifies the credentials before returning.
        if (!WifiManager::GetInstance().ConnectToWifi(ssid, password)) {
            ESP_LOGW(TAG, "On-device connect failed (portal path)");
            return ESP_FAIL;
        }
        SsidManager::GetInstance().AddSsid(ssid, password, 0);
        return ESP_OK;
    }

    /* Plain station join. This deliberately does not go through the portal's
     * ConnectToWifi(): that path is tied to the config AP being up. The station
     * is already running and associated with the old network, so saving the new
     * credentials and re-associating is enough -- and if the join fails the old
     * connection is restored, which the portal path could not do because it had
     * already stopped the station. */
    wifi_config_t cfg{};
    size_t ssid_len = strlen(ssid);
    if (ssid_len > sizeof(cfg.sta.ssid)) {
        ssid_len = sizeof(cfg.sta.ssid);
    }
    memcpy(cfg.sta.ssid, ssid, ssid_len);
    size_t pass_len = strlen(password);
    if (pass_len > sizeof(cfg.sta.password)) {
        pass_len = sizeof(cfg.sta.password);
    }
    memcpy(cfg.sta.password, password, pass_len);
    // Pin the channel we just scanned: it removes a full sweep from the join and
    // the AP is known to be there. 0 means "not in the scan", so fall back to a
    // full sweep in that case.
    cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg.sta.failure_retry_cnt = 2;
    for (size_t i = 0; i < g_scan.records.size(); ++i) {
        if (strcmp(reinterpret_cast<const char *>(g_scan.records[i].ssid), ssid) == 0) {
            cfg.sta.channel = g_scan.records[i].primary;
            break;
        }
    }

    /* The station is associated with the old network right now. Reconfiguring it
     * while associated leaves the driver connected to the previous AP, so it has
     * to be dropped first; that is the one moment the link is down, and it lasts
     * until the new association completes. */
    if (WifiManager::GetInstance().IsConnected()) {
        ESP_LOGI(TAG, "Leaving the current network before joining the chosen one");
        esp_wifi_disconnect();
        // Give the driver time to process the disconnect before reconfiguring.
        vTaskDelay(pdMS_TO_TICKS(300));
    }

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set_config failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "connect failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }

    // Blocking: the caller runs this on a worker. A long wait is correct here
    // because success is only known once an address is assigned.
    constexpr uint32_t kTimeoutMs = 20000;
    constexpr uint32_t kStepMs = 200;
    for (uint32_t waited = 0; waited < kTimeoutMs; waited += kStepMs) {
        vTaskDelay(pdMS_TO_TICKS(kStepMs));
        if (WifiManager::GetInstance().IsConnected()) {
            ESP_LOGI(TAG, "On-device connect verified");
            SsidManager::GetInstance().AddSsid(ssid, password, 0);
            ESP_LOGI(TAG, "Credentials saved for the station");
            return ESP_OK;
        }
    }

    ESP_LOGW(TAG, "On-device connect timed out");
    // Put the previous network back so a typo does not leave the device offline.
    // The saved list still holds the old credentials, so restarting the station
    // makes it rejoin them.
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(300));
    WifiManager::GetInstance().StartStation();
    return ESP_FAIL;
}

