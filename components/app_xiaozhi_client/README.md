# app_xiaozhi_client

Minimal xiaozhi protocol client for step one (Go/No-Go gate). Implements OTA
query/activation (P3) and the WebSocket hello handshake (P4) only. No avatar,
no frame animation, no cloud speech semantics in this component.

## Protocol source
xiaozhi-esp32 v2.6.0 / commit `4de00aed`:
- `docs/ota_zh.md` — headers, response fields, activate 202/200, mqtt-vs-ws rule.
- `docs/websocket.md` — hello fields, 4 handshake headers, 10s timeout, v1 raw Opus.
- `main/boards/common/websocket_protocol.cc` — GetHelloMessage() and ParseServerHello().

Key contract points encoded here:
- OTA default `https://api.tenclass.net/xiaozhi/ota/`; activate URL = base + `activate`.
- Headers: `Device-Id`, `Client-Id` (persistent UUID v4), `Activation-Version: 1`.
- v1 activation body is `{}`.
- Presence of an `mqtt` object (even empty) means prefer MQTT; WS path is skipped.
- hello: `type=hello`, `version=1`, `transport=websocket`, `features`,
  `audio_params={format:opus,sample_rate:16000,channels:1,frame_duration:60}`.
- WS headers: `Authorization: Bearer <token>`, `Protocol-Version`, `Device-Id`, `Client-Id`.
- Server hello must have `type=hello` and `transport=websocket`; wait <= 10s.

## Dependencies
- `esp_http_client` (OTA), `esp_websocket_client` ^1.8.0 (wss; IDF 6.2 no longer
  bundles it; resolved cleanly in reconfigure), `cjson`, `esp_system`, `nvs_flash`.

## Ownership
Single static context owns the WS handle (mutex-guarded) and NVS-backed Client-Id.
The composition root (`app_main`) is the only caller; events are delivered via
`app_xiaozhi_cb_t`. Tokens/challenges are never logged in full (length + first 2
chars only), satisfying the "device-side sanitized log" evidence decision.
