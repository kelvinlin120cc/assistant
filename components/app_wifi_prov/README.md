# app_wifi_prov

Thin C wrapper over the third-party `78/esp-wifi-connect` `WifiManager` C++ API.
Responsibilities: boot-time NVS/event-loop setup, choosing station vs. SoftAP
provisioning, and forwarding Wi-Fi events to the composition root.

## Dependencies
- `78/esp-wifi-connect` 3.3.3 (provides SoftAP + captive portal at `http://192.168.4.1`,
  credentials persisted in NVS namespace `wifi`).
- `esp_event`, `nvs_flash`, `log` (IDF built-ins).

## Public interface
`include/app_wifi_prov.h` — `init()`, `start()`, `is_connected()`, `get_mac()`,
`get_saved_password()`.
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

`78/esp-wifi-connect` 3.3.3 does not expose the config AP's scan list or its
`ConnectToWifi()`/`GetAccessPoints()` helpers through `WifiManager`.
`app_wifi_prov` keeps its own scan snapshot for the picker. In provisioning
mode, `app_wifi_prov_connect()` verifies the chosen credentials by associating
on the config AP's station interface, saves them with `SsidManager::AddSsid()`,
then calls `WifiManager::StartStation()` to stop the portal and obtain a DHCP
address. If the station does not connect, it restarts the config AP for retry.

The saved channel is `0` (unknown) because the library keeps the last connected
channel private when saving from station mode; the station then scans all
channels on the next boot. The provisioning path saves the channel reported by
the verified association.

`app_wifi_prov_get_saved_password()` exposes the verified credentials held by
`SsidManager` (NVS namespace `wifi`, up to 10 networks) so the on-device picker
can reconnect to a previously successful SSID without asking for the password
again. It never logs passwords; callers must wipe their output buffer after use.
