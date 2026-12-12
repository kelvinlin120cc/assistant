# app_wifi_prov

Thin C wrapper over the third-party `78/esp-wifi-connect` `WifiManager` C++ API.
Responsibilities: boot-time NVS/event-loop setup, choosing station vs. SoftAP
provisioning, and forwarding Wi-Fi events to the composition root.

## Dependencies
- `78/esp-wifi-connect` 3.3.3 (provides SoftAP + captive portal at `http://192.168.4.1`,
  credentials persisted in NVS namespace `wifi`).
- `esp_event`, `nvs_flash`, `log` (IDF built-ins).

## Public interface
`include/app_wifi_prov.h` — `init()`, `start()`, `is_connected()`, `get_mac()`.
Events are delivered through `app_wifi_prov_cb_t` on the Wi-Fi event task.

## Minimal usage
```c
app_wifi_prov_init(&(app_wifi_prov_config_t){
    .on_event = on_wifi, .event_ctx = NULL,
});
app_wifi_prov_start();  // saved Wi-Fi, else SoftAP portal
```

## Ownership and constraints
- Single owned `WifiManager` singleton from the third-party component; no state
  duplicated here except the callback context.
- The portal and credential storage are owned entirely by `esp-wifi-connect`;
  this component writes no web page and no credentials.
- `app_main()` is the only caller of `init()`/`start()`.

## Credential persistence (library gap)

`WifiManager::ConnectToWifi()` only verifies that the AP accepts the
credentials and then disconnects; it does not save them. The library persists
credentials from its captive-portal form handler only. `app_wifi_prov_connect()`
therefore calls `SsidManager::AddSsid()` itself after a verified association, so
`app_wifi_prov_start()` finds the saved network on the next call and boots into
station mode. Without that call the device reports "No saved Wi-Fi" right after
a successful on-device connect and reopens the SoftAP.

The saved channel is `0` (unknown) because the library keeps the last connected
channel private; the station then scans all channels on the next boot.
