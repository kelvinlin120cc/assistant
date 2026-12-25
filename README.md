# ESP-Mosaico assistant - xiaozhi

A voice-controlled digital-human assistant for ESP-Mosaico boards. Tap the
microphone, speak, and the on-device avatar listens through a real cloud LLM and
answers with both synthesized speech and a live on-screen transcript. The same
GSP scenes run on PC and on ESP-Mosaico hardware.

[中文文档](README_CN.md)

## 1. Features and experience

### Home page

![Home page](docs/images/home.png)

The home page is deliberately minimal — only the avatar and the three controls
you need to start a conversation:

- **Avatar** — the digital-human portrait in the center.
- **Settings (gear, bottom left)** — opens Wi-Fi status, volume, and the device
  code needed to bind the assistant to xiaozhi.me. If Wi-Fi has not been
  configured, tapping the gear goes straight to the hotspot picker.
- **Microphone (center, bottom)** — starts a conversation; the icon turns orange
  while the device is listening or responding. Tap it again at any time to
  interrupt the current turn (the pending reply is discarded and the session is
  aborted).
- **Chat (bottom right)** — opens the live transcript page.

The microphone and chat icons are greyed out and non-interactive until Wi-Fi is
connected and the device has been activated on xiaozhi.me. No status text, codes
or diagnostics clutter the home screen.

### Settings page

- **返回 (back, top left)** — returns to the home page.
- **Network card** — shows the connected SSID and signal strength; tap it to open
  the hotspot picker and switch networks.
- **Volume card** — a 0–100% slider and a mute button, persisted in application
  NVS (`assist_cfg`). A vertical drag along the left 60 px of the screen also
  adjusts volume (12 px per step) from any page.
- **Activation card** — shows the six-digit device code and binding state
  (pending / bound / failed / offline), plus a **重试** button on failure.

When you join a different network from the picker:

- Selecting an SSID that was joined successfully before reuses its saved
  password and connects immediately without asking for the password again. If
  that password was changed on the router and the join fails, the next
  selection of the same SSID opens the password page for a new one.
- Tapping **OK** on the password page immediately leaves the keyboard and shows
  **Connecting...**.
- On success the device returns to the settings page and refreshes the network
  card with the new SSID and connection status, without rebooting or dropping
  the running voice session.
- On a wrong password the picker shows **密码不正确，请重试** for 8 seconds.
  If a device that has never joined a network fails on-screen provisioning
  three times, a SoftAP fallback portal is started for phone provisioning.

### Live conversation page

![Live conversation](docs/images/chat.png)

Tapping the chat icon opens the real-time transcript:

- Your speech is shown under **我** as it is recognized.
- The assistant's reply appears under **小智** as it streams in, in Chinese or
  English, with the same text that is being spoken aloud.
- The transcript refreshes automatically while the page is open, so sentences
  appear live without interaction.
- The bottom microphone shares the home microphone's activation state: one tap
  activates a continuous two-way conversation, and only a second tap turns it
  off. A reply finishing (TTS `stop`) or an idle period never deactivates it.
- **返回** returns to the home page without interrupting the active conversation.

English speech and mixed Chinese/English punctuation render correctly in the
transcript.

### How it works (brief)

- Wi-Fi credentials are read from Vibe Mode's shared configuration through the
  public `mosaico_shared_get()` API; secrets never enter source, build output or
  logs. If no Wi-Fi is configured, the hotspot picker lets you join a network.
- On first boot the device queries the xiaozhi OTA endpoint, shows a six-digit
  activation code, and waits for you to bind it at xiaozhi.me. Once bound, the
  cloud session stays alive across idle periods.
- Control (MCP JSON-RPC, listen/abort, TTS state) runs over MQTT/TLS. Audio runs
  separately over encrypted UDP (AES-128-CTR) with Opus frames at the sample rate
  the server selects. See
  [`PROTOCOL.md`](components/app_xiaozhi_client/PROTOCOL.md) for the verified wire
  contract.
- Application state (listening / thinking / speaking / idle) is centralized in
  `app_assistant_state`, so the avatar and the audio pipeline never disagree
  about the current phase.
- Touch input is polled directly from the CST9220 controller by a dedicated
  application task and forwarded to GSP with `esp_gsp_inject_touch()`. This
  avoids the interrupt-driven touch reader stalling after a scene switch and
  keeps buttons such as settings **返回** responsive.

## 2. Flashing the firmware and configuring the device

Everything runs from the ESP-Mosaico workspace root with Python 3.10+ and a
device connected through the Mosaico Gateway. Use `python mosaico.py` for all
device writes — do not run `idf.py flash`, `esptool` writes or ESP-Iris
device-write commands directly.

### 2.1 Prerequisites

- An ESP-Mosaico board (ESP32-S31) with a display, microphone and speaker.
- Python 3.10+, Git 2.28+, and ESP-IDF at the pinned commit
  `7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe`.
- The workspace checked out and the device attached. Let the Gateway own the
  device; never open USB/serial directly while it does.

### 2.2 First install on a blank or unverified device

Provision Vibe Mode (the retained maintenance firmware) first:

```sh
python mosaico.py recover
```

`recover` writes the reviewed base firmware and verifies Vibe Mode is ready. It
does not install this application yet.

### 2.3 Configure Wi-Fi in Vibe Mode

Enter Vibe Mode's shared-information settings and save your `wifi_ssid` and
`wifi_password` (an empty password means an open network). The application reads
these at boot through `app_config_load_wifi()`; an empty saved password is valid,
a missing key means Wi-Fi is unconfigured. Credentials live in shared
`sysmeta/shared`, not in this repository.

If you skip this step and install the application anyway, tap the gear on the
home page — with no Wi-Fi configured it opens the hotspot picker directly.

### 2.4 Install / update the application

For a new application, or whenever the partition layout or external resources
change, use `system-update` (it writes the application, partition table and
resource images while preserving the fixed Vibe Mode prefix and bootloader):

```sh
python mosaico.py iris system-update --project projects/assistant
```

To install an already-built bundle without rebuilding, run from the project
directory (do not pass `--project` together with `--bundle`):

```sh
cd projects/assistant
python ../../mosaico.py iris system-update --bundle build/assistant-system-update.irisfw
```

If only application code changed and the full partition table and resources are
identical to what is already on the device, the faster path is:

```sh
python mosaico.py iris app-update --project projects/assistant
```

`app-update` refuses a partition-layout mismatch and tells you to use
`system-update` instead; never reshape the partition table to bypass that check.
To build a host-side Iris UART link instead of the default transport, see the
[project guide](AGENTS.md) and `sdkconfig.*.defaults` overlays.

Acceptance is more than a successful upload: with the same Device ID, the device
must complete normal → Vibe Mode → normal with new Boot IDs, report healthy and
show the home page described above. If an update lands the bytes but the device
stays in Vibe Mode, retry the installed app:

```sh
python mosaico.py iris run-app --project projects/assistant
```

If a Gateway crash left an orphaned ownership record, clear it with
`iris reconcile --device-id <Device-ID> --project projects/assistant`.

### 2.5 Bind the device to xiaozhi.me

1. With Wi-Fi connected, the device queries the xiaozhi OTA endpoint
   (`https://api.tenclass.net/xiaozhi/ota/`) and shows a **six-digit activation
   code** on the settings page (小智平台验证码).
2. On a phone or PC, go to **xiaozhi.me**, sign in, and add a new device using
   that six-digit code. The device polls for up to ten minutes while the code is
   on screen; the code is stable per device until redeemed, so a reboot does not
   invalidate it.
3. Once bound, the OTA response no longer carries an activation code and the
   device enters normal online operation. Settings then shows the bound state and
   the microphone/chat icons on the home page become active.

### 2.6 Everyday use

- Tap the **microphone** on the home page to start talking; tap again to stop,
  or to interrupt the current reply and listen again.
- Tap **chat** to watch the live transcript while you talk.
- Tap the **gear** to review Wi-Fi status, adjust volume/mute, and see the
  device code. With no Wi-Fi configured, this opens the hotspot picker.
- Swipe vertically along the left edge of the screen to change volume.

### Component map

Responsibility lives in small `app_*` components; `main` is only the composition
root:

- `components/app_config` — shared Wi-Fi/configuration reads from Vibe Mode.
- `components/app_wifi_prov` — hotspot picker and station connection.
- `components/app_xiaozhi_client` — OTA/activation, MQTT control, encrypted UDP
  audio (`PROTOCOL.md`).
- `components/app_audio_bridge` — ES8311 capture/playback and Opus codec.
- `components/app_assistant_state` — single source of truth for the current phase.
- `components/app_chat_log` — transcript buffer.
- `components/app_status_ui` — GSP home, settings and chat scenes.
- `components/app_display` — BSP-to-GSP display and touch ownership; exposes the
  CST9220 handle for the application's touch bridge.

Dependency direction is `main -> app_* -> ESP-GSP/BSP`; no application component
depends on `main` or on a sibling. Each component README documents its contract.
