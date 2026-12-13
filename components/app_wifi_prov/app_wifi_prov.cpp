// SPDX-License-Identifier: Apache-2.0

#include "app_wifi_prov.h"
#include "app_wifi_prov_ap_filter.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "esp_event.h"
#include "esp_wifi.h"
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

extern "C" size_t app_wifi_prov_get_ap_list(app_wifi_prov_ap_t *out,
                                            size_t cap) {
    if (out == nullptr || cap == 0) {
        return 0;
    }

    auto &wifi = WifiManager::GetInstance();
    if (!wifi.IsConfigMode()) {
        // No AP running means nothing is scanning; report empty rather than
        // a stale list from a previous session.
        return 0;
    }

    const std::vector<wifi_ap_record_t> records = wifi.GetAccessPoints();
    const size_t limit = cap < APP_WIFI_PROV_AP_LIST_MAX ? cap
                                                         : APP_WIFI_PROV_AP_LIST_MAX;
    const size_t count = records.size() < limit ? records.size() : limit;

    for (size_t i = 0; i < count; ++i) {
        // ssid is uint8_t[33]; copy then force termination in case the driver
        // filled all 32 bytes.
        memcpy(out[i].ssid, records[i].ssid, sizeof(out[i].ssid) - 1);
        out[i].ssid[sizeof(out[i].ssid) - 1] = '\0';
        out[i].rssi = records[i].rssi;
        out[i].authmode = records[i].authmode;
        out[i].channel = records[i].primary;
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

    auto &wifi = WifiManager::GetInstance();
    if (!wifi.IsConfigMode()) {
        ESP_LOGE(TAG, "connect rejected: config AP is not active");
        return ESP_ERR_INVALID_STATE;
    }

    // Do NOT log the password, and do not log the SSID at info level here:
    // this path runs while the user is looking at the screen, and the
    // credential-bearing string must not reach a shared log sink.
    ESP_LOGI(TAG, "On-device connect attempt (ssid_len=%u)", (unsigned)strlen(ssid));

    // Blocking for up to ~10 s / 25 s. Callers must run this off the UI task.
    if (!wifi.ConnectToWifi(ssid, password)) {
        ESP_LOGW(TAG, "On-device connect failed");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "On-device connect verified");
    // ConnectToWifi() only proves the AP accepts these credentials; it does NOT
    // persist them (the library saves from its captive-portal form handler
    // only). Persist here, otherwise app_wifi_prov_start() still sees no saved
    // network and reopens the SoftAP instead of starting the station -- the
    // device would stay unprovisioned with the picker showing forever.
    // Channel 0 means "unknown": the station then scans all channels on the
    // next boot. The exact channel is not exposed by the library's API.
    SsidManager::GetInstance().AddSsid(ssid, password, 0);
    ESP_LOGI(TAG, "Credentials saved for the station");
    // ConnectToWifi() disconnects before returning, so the station is down at
    // this point. The caller is responsible for app_wifi_prov_start() to make
    // the connection persist.
    return ESP_OK;
}

