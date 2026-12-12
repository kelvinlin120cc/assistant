# Cloud protocol, as verified against the service

Reverse-engineered from the device, from an independent PC client, and confirmed
against the reference implementation `78/xiaozhi-esp32` tag `v2.6.0`
(commit `4de00aed`, `main/protocols/mqtt_protocol.cc`).

## Transport selection

The OTA response offers two transports:

- `websocket.url` + `token` — **unusable for this deployment**: the endpoint
  completes the WebSocket upgrade and closes every session with status 1005,
  with or without a hello, from the device and from a PC client, across header
  and query variants.
- `mqtt` — accepted (`CONNACK 0`) and used by this application.

Control runs over MQTT; **audio does not**. Audio travels over UDP, encrypted.

## MQTT control channel

```
uri        mqtts://<ota.mqtt.endpoint>:8883      (TLS, IDF CA bundle)
client_id  ota.mqtt.client_id                    (bound to the username; a
                                                  variant is rejected)
username   ota.mqtt.username
password   ota.mqtt.password
subscribe  devices/p2p/<mac>                     mac lowercased, ':' -> '_'
publish    ota.mqtt.publish_topic (device-server)
```

`ota.mqtt.subscribe_topic` is the literal string `"null"`; the real topic is
derived from the device id.

### Ordering

1. Subscribe to `devices/p2p/<mac>`.
2. The server immediately opens JSON-RPC: `mcp` / `initialize` (id 10000) with
   `params.capabilities.vision` and `params.clientInfo.name =
   "xiaozhi-mqtt-client"`. **The device is the MCP server.**
3. Device answers `initialize` with a result containing `protocolVersion`,
   `capabilities` and `serverInfo`.
4. Server sends `notifications/initialized` (no reply) and `tools/list`
   (id 10001, `withUserTools:false`); the device answers with its tool list.
5. The device sends the audio-channel hello (below) on the publish topic.

Two hard-won rules:

- **Do not send the websocket-style hello before the MCP handshake.** Any
  non-MCP message at that point — `{"type":"hello","version":1,...}`,
  `{"type":"listen",...}`, `{"type":"abort"}`, `{}` — makes the server answer
  `{"type":"goodbye"}` and end the session.
- The session survives idle periods; it only dies on a malformed message or a
  transport failure.

## Audio channel hello (MQTT, after the handshake)

```json
{"type":"hello","version":3,"transport":"udp",
 "features":{"aec":false,"mcp":false},
 "audio_params":{"format":"opus","sample_rate":16000,"channels":1,"frame_duration":60}}
```

Reference: `MqttProtocol::GetHelloMessage()`. `version` must be 3 and
`transport` must be `udp`; version 1 with `transport: "mqtt"` is rejected.

## Server hello (verified response)

```json
{"type":"hello","version":3,"session_id":"ead68b01","transport":"udp",
 "udp":{"server":"api.tenclass.net","port":8800,"encryption":"aes-128-ctr",
        "key":"4707f8990e7fa5111c3ca9e888d58b6c",
        "nonce":"010000008db071230000000000000000"},
 "audio_params":{"format":"opus","sample_rate":24000,"channels":1,"frame_duration":60}}
```

- `udp.key` and `udp.nonce` are **hex**, 16 bytes each.
- The server chose **24000 Hz**, not the 16000 Hz the hello requested: the
  uplink must be encoded at the server's rate.
- No `features` object in this response, so `udp_probe` negotiation is not
  required; the legacy UDP channel applies.

## UDP audio frame

Reference: `MqttProtocol::SendAudio()`, `kAudioHeaderSize = 16`.

```
offset  size  content
0       1     nonce[0]  (from the server hello)
1       1     nonce[1]
2       2     payload length, big endian
4       4     nonce[4..7] (from the server hello)
8       4     timestamp, big endian
12      4     sequence, big endian (starts at 1, ++ per frame)
16      n     AES-128-CTR(payload) with the 16-byte header as the counter block
```

The encrypted payload is the raw Opus frame. The receiving side recovers the
header from the packet and decrypts with the same block.

## What this application implements today

- MQTT control, TLS, topic derivation, full MCP handshake, stable session.
- PCM capture and Opus encode/decode at 16 kHz mono, 60 ms frames (local
  loopback verified on the device).
- Not yet: the v3 UDP hello, server-hello parsing, the UDP socket, AES-CTR
  framing, and re-tuning the codec to the server's sample rate.
