// SPDX-License-Identifier: Apache-2.0
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"

#include "app_assistant_state.h"
#include "app_audio_bridge.h"
#include "app_chat_log.h"
#include "app_config.h"
#include "app_display.h"
#include "app_status_ui.h"
#include "app_wifi_prov.h"
#include "app_wifi_ui.h"
#include "app_xiaozhi_client.h"
#include "app_crt_bundle.h"
#include "bsp/battery.h"
#include "esp_crt_bundle.h"
#include "esp_iris.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_gsp_debug.h"
#include "iris_ota_support.h"
#include "iris_screen_mirror.h"
#include "mbedtls/platform_util.h"

static const char *TAG = "assistant";

/** Scene ids in the single ui_apps bundle. They follow the SCENES order in
 *  app_status_ui/CMakeLists.txt -- not a discovery order -- so a reorder there
 *  must be mirrored here. */
#define SCENE_ASSISTANT_STATUS 0
#define SCENE_WIFI_SELECT      1

static struct {
    esp_gsp_handle_t ui;
    app_status_ui_handle_t status_ui;
    app_wifi_ui_handle_t wifi_ui;
    /** True once the wifi_select scene has been requested. The picker handle
     *  is long-lived: esp-gsp has no list unbind, so the handle and its
     *  binding must survive scene changes. */
    bool wifi_picker_active;
    /** Set when the picker failed to bind; stops the AP poll from spinning on
     *  a dead handle. */
    bool wifi_picker_failed;
} application;

#define WIFI_WAIT_TIMEOUT_MS 120000
/* Activation polling: the user has to read a six-digit code off the screen and
 * type it at xiaozhi.me, so a 30 s window was far too short. 120 polls of 5 s
 * keeps listening for ten minutes while the code stays visible. */
#define ACTIVATE_POLL_MAX 120
#define ACTIVATE_POLL_DELAY_MS 5000
/* OTA retry: a failed query (DNS/TLS/socket) must not end the task, or the
 * settings page stays at "waiting for network" even after Wi-Fi recovers.
 * esp_http_client_cleanup() releases the socket on each attempt, but a tight
 * TLS loop still exhausted the pool, so keep a generous interval. */
#define OTA_RETRY_MAX 60
#define OTA_RETRY_DELAY_MS 5000
/** Loopback iterations between failure logs: 5 ms per frame, so ~5 s. */
#define APP_LOOPBACK_LOG_EVERY 1000U
/** Largest Opus packet the transport carries: a 60 ms packet is three frames of
 *  at most 1275 bytes (RFC 6716). */
#define APP_AUDIO_FRAME_MAX (3 * 1275)
/** Safety cap for one uplink utterance: the server VAD normally ends the
 *  utterance, but silence or a lost reply must not keep the stream open. */
#define APP_UPLINK_MAX_SECONDS 60
#define APP_UPLINK_MAX_FRAMES (APP_UPLINK_MAX_SECONDS * 1000 / APP_XIAOZHI_FRAME_DURATION)
/** Audio tasks must sit BELOW the GSP render task (priority 4): at priority 5
 *  they preempted it, the TE present queue could not be serviced and the panel
 *  reported "spi transmit (queue) color failed". */
/** Audio task stack.
 *
 *  Measured, not guessed: the codec probe runs the exact encode path in a
 *  32768-byte task and reports a 12552-byte high-water mark, so the encoder
 *  plus its callers use about 20 KiB of stack (run_prefilter allocates
 *  ((N+1024)*CC*4) bytes dynamically for its prefilter state). Every stack
 *  tried before -- 6144, 8192 and 16384 -- was below that and overflowed,
 *  corrupting the encoder's arguments and faulting inside celt_encode_with_ec /
 *  clt_mdct_forward_c with mcause 0x1b. */
#define APP_AUDIO_TASK_STACK 32768
#define APP_AUDIO_TASK_PRIO 3
/** Core for the audio tasks. Pinned away from the default so the display/
 *  present pipeline on the other core is not competing with Opus work. */
#define APP_AUDIO_CORE 0

/** Downlink jitter buffer. The server can send a whole reply in bursts, so the
 *  old 6-slot queue (~360 ms) dropped many 60 ms frames. 512 slots hold about
 *  30 s of audio in PSRAM while playback consumes one frame every ~60 ms. */
#define PLAY_QUEUE_DEPTH 512
#define PLAYBACK_POLL_MS 20
/** Start playback only after a few frames accumulate (or a short grace when
 *  the stream is sparse), so jitter does not immediately become an underrun. */
#define PLAYBACK_PREBUFFER_FRAMES 4
#define PLAYBACK_PREBUFFER_WAIT_MS 150
/** After TTS_STOP, wait for the queue to drain and allow trailing packets to
 *  arrive before returning to listening. */
#define PLAYBACK_DRAIN_GRACE_MS 300
#define PLAYBACK_STATS_EVERY 64


/** Start one listening turn automatically when the audio channel opens.
 *
 *  Disabled: the panel pipeline is already oversubscribed (TE schedule reports
 *  190-380% of the frame budget) and streaming the microphone pushes it over,
 *  so the SPI color transfers fail with ESP_ERR_NO_MEM and the display stalls.
 *  The audio path itself is ready; the trigger returns once a "talk" control
 *  exists and the display path has headroom. */
/** Master switch for the audio bridge.
 *
 *  0 stops the bridge from initialising at channel open. The bundled Opus codec
 *  faults on this target: retained core dumps show store access faults inside
 *  clt_mdct_forward_c / celt_encode_with_ec (mtval=0, a 0xa5a5a5a5 stack pattern
 *  in the unwind), independent of sample rate (16/24 kHz), frame duration
 *  (20/60 ms), output buffer size (775/1275/3825) and task stack (6/16 KiB),
 *  and with esp_audio_codec 2.5.0 and 2.7.0 alike. Until that is resolved the
 *  device must not touch it, or every boot resets within seconds.
 *
 *  The cloud session itself is unaffected: MQTT control, the MCP handshake and
 *  the encrypted UDP channel all work with this off. */
/** Run the codec probe matrix at boot instead of the normal flow. */
#define APP_AUDIO_PROBE 0
#define APP_AUDIO_ENABLE 1
#define APP_AUDIO_UPLINK_AUTOSTART 0
#define APP_TOUCH_POLL_MS 30
/** Picker housekeeping period. Short so a CHANGE WIFI tap is serviced quickly;
 *  the AP snapshot itself is refreshed every APP_AP_REFRESH_TICKS of these. */
#define APP_PICKER_TICK_MS 500
/** Upper bound for one on-demand scan. A full active sweep of 13 channels takes
 *  a few hundred ms; the margin covers a congested band without letting the
 *  picker task stall. */
#define APP_SCAN_TIMEOUT_MS 4000
#define APP_AP_REFRESH_TICKS 10
#define APP_BATTERY_REFRESH_TICKS 40

/** One on-device connect attempt, handed from the render task to a worker and
 *  then back to the assistant task through s_connect_queue. The queue owns one
 *  slot, so a second attempt while one is in flight is refused rather than
 *  queued. */
typedef struct {
    esp_err_t result;
    char ssid[33];
    char password[65];   /**< Wiped with mbedtls_platform_zeroize() after use. */
    bool used_saved_password;
} wifi_connect_result_t;

static QueueHandle_t s_connect_queue;
static volatile bool s_connect_in_flight;
/** True once the station got an IP at least once this boot. Gates the
 *  automatic return to the picker: a network that worked and then dropped
 *  should not yank the assistant off the screen. */
static bool s_ever_connected;
/** Set by the ready callback, consumed by a normal task. Picker setters must
 *  not run from a GSP callback: the same burst from the render task wedged the
 *  board once already (see app_wifi_ui.c's tap_queue note). */
static volatile bool s_portal_hint_pending;
/** True while a six-digit activation code is on screen and the account binding
 *  has not completed. Gates the transport status so it cannot overwrite the
 *  binding instruction -- the OTA response carries both an activation object
 *  and mqtt credentials, and the transport event is emitted last. */
static volatile bool s_awaiting_binding;
/** True while the chat transcript page is on screen, so new sentences are
 *  pushed to it instead of waiting for the user to reopen the page. */
static volatile bool s_chat_visible;

/** UI requests recorded on the render task and applied by the picker task.
 *  The GSP callback runs on the render task, so it may only set flags. */
static volatile bool s_chat_pending;
static volatile bool s_chat_back_pending;
static volatile bool s_settings_pending;
static volatile bool s_back_pending;
static volatile bool s_mic_pending;

/** A microphone tap arrived before the channel was open: start the turn from
 *  the channel-open event instead of dropping the request. */
static volatile bool s_start_on_channel_open;
/** Channel reopened while the microphone stayed active: restart the uplink
 *  task from the picker task once the previous task has released itself. */
static volatile bool s_reopen_uplink_pending;
/** Last attempt to reopen a closed audio channel while the mic is active. */
static TickType_t s_last_channel_reopen_tick;

/** The picker's error line is wiped by the next AP-list poll. Hold the message
 *  until this tick so "wrong password" stays readable. */
static TickType_t s_wifi_error_until;

/** OK was tapped on the password page. The GSP callback runs on the render
 *  task, where visibility setters must not be called, so the visible "connecting"
 *  feedback is applied by wifi_picker_task instead. */
static volatile bool s_wifi_show_connecting_pending;
/** True while a connect worker owns the station: the AP poll must not replace
 *  "Connecting..." with a scan hint. */
static volatile bool s_wifi_connecting;
/** The settings card binds resolve only after the status scene is current, so
 *  refresh it again once the deferred page switch has landed. */
static volatile bool s_sync_card_pending;

/** goto_scene() is asynchronous: the page binds resolve only after the status
 *  scene has actually become current. Requests made during the switch are kept
 *  and replayed on ESP_GSP_EVENT_SCENE_CHANGED instead of being dropped -- that
 *  dropped request was what left the settings page stuck after provisioning. */
static volatile bool s_status_page_pending;
static app_status_page_t s_status_page_requested = APP_STATUS_PAGE_HOME;
static volatile bool s_status_scene_settled;

/** Set once the first frame has run and the opening page has been applied. */
static bool s_ui_page_ready;

/** UI requests from the settings page, recorded on the render task. */
static volatile bool s_wifi_card_pending;
static volatile bool s_retry_pending;

/** Speaker volume/mute, owned by main and mirrored in the settings volume
 *  card. Persisted in application-owned NVS ("assist_cfg"); the read is
 *  retried from wifi_picker_task because nvs_flash_init() runs later, from the
 *  xiaozhi client task. */
#define APP_VOLUME_DEFAULT 50
#define APP_VOLUME_MIN 0
#define APP_VOLUME_MAX 100
#define APP_VOLUME_NVS_NAMESPACE "assist_cfg"
#define APP_VOLUME_NVS_KEY "vol"
#define APP_VOLUME_NVS_KEY_MUTED "muted"

static int s_volume = APP_VOLUME_DEFAULT;
static bool s_volume_muted;
static bool s_volume_loaded;
static bool s_audio_bridge_ready;
/** UI requests from the volume card, recorded on the render task. */
static volatile bool s_volume_pending;
static volatile int s_volume_pending_value;
static volatile bool s_volume_mute_pending;

/** Activation section state and the digits behind it. Owned by main: the code
 *  is a platform answer, not a UI detail, and it must survive page switches. */
static app_status_activation_t s_activation = APP_STATUS_ACT_OFFLINE;
static char s_activation_code[8];

/** Consecutive failed on-screen join attempts while the device has no network.
 *
 *  The SoftAP stays off during normal network changes: the station scan that
 *  serves the picker never touches it. It is started only when the screen alone
 *  cannot provision the device, which is the one case a phone can still help. */
static unsigned s_provision_failures;
#define APP_FALLBACK_AP_AFTER_FAILURES 3

/** SSID captured when the picker was opened.
 *
 *  The picker runs with the config AP up, which stops the station, so the live
 *  accessor no longer reports the network the device is configured for. Reading
 *  it before the AP starts is what keeps "current network" on the list. */
static char s_picker_ssid[33];

/** True from the first microphone tap until the user taps the microphone
 *  again. The uplink task watches it so a second tap stops the stream
 *  promptly; no idle timer or silent utterance may clear it. */
static volatile bool s_conversation_active;
/** True when the picker was opened on an already-connected device, so a
 *  successful join can return to the settings page instead of rebooting. */
static bool s_reprovisioning;
/** True while an upstream capture task owns the microphone. */
static volatile bool s_uplink_running;
/** Set when the server VAD ended the utterance (TTS_START) so the capture task
 *  stops streaming without sending listen-stop. */
static volatile bool s_uplink_stop_requested;
/** Set by the picker's BACK control (render task), consumed by
 *  wifi_picker_task. */
static volatile bool s_picker_back_pending;
/** Downlink audio frames received on the websocket; evidence for the playback
 *  stage before any decoder exists. */
static volatile uint32_t s_audio_frames_rx;
static volatile uint32_t s_audio_frames_dropped;
/** TTS_STOP arrives when the server has finished sending, usually well before
 *  the speaker has finished playing the buffered reply. The playback task is
 *  the only owner of the end-of-reply transition. */
static volatile bool s_tts_stream_ended;
static volatile bool s_playback_drop;
static volatile TickType_t s_tts_stop_tick;
static volatile TickType_t s_last_playback_tick;

/** One audio frame on its way between the network and the codec. Sized for the
 *  RFC 6716 maximum so a queued frame can never be truncated. */
typedef struct {
    uint16_t len;
    uint8_t data[APP_AUDIO_FRAME_MAX];
} audio_frame_t;

/* --- Persistent breadcrumbs -------------------------------------------------
 *
 * A reset replaces the log ring, and a software reset leaves no panic, so a run
 * that dies says nothing about where it died. These helpers keep the last
 * reached phase in an application-owned NVS namespace and report it on the next
 * boot. Writes happen only at phase boundaries, never per audio frame. */

/** Record a phase name; ignores NVS errors, callable from any task. */
static void breadcrumb(const char *phase) {
    nvs_handle_t handle;
    if (nvs_open("assist_dbg", NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    if (nvs_set_str(handle, "phase", phase) == ESP_OK) {
        (void)nvs_commit(handle);
    }
    nvs_close(handle);
}

/** Report the phase the previous run reached, then clear it. */
static void breadcrumb_report(void) {
    nvs_handle_t handle;
    if (nvs_open("assist_dbg", NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    char value[64];
    size_t size = sizeof(value);
    if (nvs_get_str(handle, "phase", value, &size) == ESP_OK) {
        ESP_LOGW(TAG, "previous run reached: %s", value);
        (void)nvs_erase_key(handle, "phase");
        (void)nvs_commit(handle);
    }
    size = sizeof(value);
    if (nvs_get_str(handle, "probe", value, &size) == ESP_OK) {
        ESP_LOGW(TAG, "previous codec probe: %s", value);
        (void)nvs_erase_key(handle, "probe");
        (void)nvs_commit(handle);
    }
    nvs_close(handle);
}

static QueueHandle_t s_play_queue;
static TaskHandle_t s_playback_task;
static void audio_playback_task(void *arg);
static void audio_uplink_task(void *arg);

/** UI sink for the shared assistant state. This is the only place the status
 *  label is written, so every task's transition lands on the screen whether it
 *  came from Wi-Fi, the cloud session or the audio path. */
static void on_state_changed(app_assistant_state_t state, const char *detail,
                             void *ctx) {
    (void)state;
    (void)ctx;
    if (application.status_ui != NULL) {
        app_status_ui_set_status(application.status_ui, detail);
    }
}

static void set_status(const char *s) {
    app_assistant_state_set_detail(s);
    ESP_LOGI(TAG, "STATUS: %s", s);
}

/** Transition the shared state; the listener updates the status label. */
static void set_state(app_assistant_state_t state, const char *detail) {
    app_assistant_state_set(state, detail);
    ESP_LOGI(TAG, "STATE: %s (%s)", app_assistant_state_name(state), detail);
}

/** Connectivity line. Separate from set_status() so a later stage (OTA,
 *  WebSocket) cannot overwrite it and make a working Wi-Fi look like a
 *  provisioning failure. */
/** Record a Wi-Fi stage transition.
 *
 *  The settings card renders the live state from the driver, so this is a
 *  diagnostic trail rather than a second source of truth for the screen. */
static void set_wifi(const char *s) {
    ESP_LOGI(TAG, "WIFI: %s", s);
}

/** Signal bars for the card: 4 strongest .. 1 weakest, 0 unknown. */
static unsigned bars_from_rssi(int rssi) {
    if (rssi == 0) {
        return 0;
    }
    if (rssi >= -55) {
        return 4;
    }
    if (rssi >= -65) {
        return 3;
    }
    if (rssi >= -75) {
        return 2;
    }
    return 1;
}

/** Refresh the settings network card from the driver. */
static bool home_is_ready(void) {
    return app_wifi_prov_is_connected() && s_activation == APP_STATUS_ACT_BOUND;
}

/** Grey out the home microphone and chat controls until Wi-Fi is configured
 *  and the device has completed platform activation. */
static void sync_home_ready(void) {
    if (application.status_ui != NULL) {
        (void)app_status_ui_set_home_ready(application.status_ui, home_is_ready());
    }
}

static void sync_network_card(void) {
    if (application.status_ui == NULL) {
        return;
    }
    sync_home_ready();
    /* Binds belong to the scene that owns them. While the picker is on screen
     * the settings page is not the current scene, so its binds do not resolve
     * and the update is rejected with "Unknown bind ID" -- pointless work that
     * also spams the log. The card is refreshed when the page is shown again. */
    if (application.wifi_picker_active) {
        return;
    }
    const bool connected = app_wifi_prov_is_connected();
    char ssid[33] = "";
    int8_t rssi = 0;
    if (connected) {
        (void)app_wifi_prov_get_connected_ssid(ssid, sizeof(ssid));
        if (app_wifi_prov_get_connected_rssi(&rssi) != ESP_OK) {
            rssi = 0;
        }
    }
    (void)app_status_ui_set_network(application.status_ui, connected, ssid,
                                    bars_from_rssi(rssi));
}

/** Poll the BQ27220 fuel gauge and update the home battery icon. */
static void sync_battery_indicator(void) {
    if (application.status_ui == NULL || application.wifi_picker_active) {
        return;
    }
    bsp_battery_status_t status;
    if (bsp_battery_read(&status) != ESP_OK) {
        (void)app_status_ui_set_battery(application.status_ui, -1, false);
        return;
    }
    const bool charging = status.current_ma > 5;
    ESP_LOGD(TAG, "battery soc=%u%% voltage=%dmV current=%dmA charging=%d",
             status.state_of_charge, status.voltage_mv, status.current_ma, (int)charging);
    (void)app_status_ui_set_battery(application.status_ui, status.state_of_charge, charging);
}

/** Apply one activation state to the settings page. */
static void apply_activation(app_status_activation_t state, const char *code) {
    if (code != NULL && code[0] != '\0') {
        snprintf(s_activation_code, sizeof(s_activation_code), "%s", code);
    } else if (state != APP_STATUS_ACT_CODE) {
        s_activation_code[0] = '\0';
    }
    s_activation = state;
    if (application.status_ui != NULL) {
        (void)app_status_ui_set_activation(application.status_ui, state, s_activation_code);
    }
    sync_home_ready();
}

static void volume_apply_ui(void) {
    if (application.status_ui != NULL) {
        (void)app_status_ui_set_volume(application.status_ui, s_volume, s_volume_muted);
    }
}

static void volume_apply(void) {
    volume_apply_ui();
#if APP_AUDIO_ENABLE
    if (s_audio_bridge_ready) {
        (void)app_audio_bridge_set_volume(s_volume);
        (void)app_audio_bridge_set_mute(s_volume_muted);
    }
#endif
}

static void volume_save(void) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(APP_VOLUME_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "volume save unavailable: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_u8(handle, APP_VOLUME_NVS_KEY, (uint8_t)s_volume);
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, APP_VOLUME_NVS_KEY_MUTED, s_volume_muted ? 1u : 0u);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "volume save failed: %s", esp_err_to_name(err));
    }
    nvs_close(handle);
}

static void volume_load(void) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(APP_VOLUME_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        s_volume_loaded = true;
        volume_apply();
        return;
    }
    if (err != ESP_OK) {
        /* nvs_flash_init() runs from the xiaozhi task; retry on the next tick. */
        return;
    }
    uint8_t vol = APP_VOLUME_DEFAULT;
    uint8_t muted = 0;
    if (nvs_get_u8(handle, APP_VOLUME_NVS_KEY, &vol) != ESP_OK || vol > APP_VOLUME_MAX) {
        vol = APP_VOLUME_DEFAULT;
    }
    if (nvs_get_u8(handle, APP_VOLUME_NVS_KEY_MUTED, &muted) != ESP_OK) {
        muted = 0;
    }
    nvs_close(handle);
    s_volume = vol;
    s_volume_muted = muted != 0;
    s_volume_loaded = true;
    volume_apply();
}

static void volume_changed(int value) {
    if (value < APP_VOLUME_MIN) {
        value = APP_VOLUME_MIN;
    } else if (value > APP_VOLUME_MAX) {
        value = APP_VOLUME_MAX;
    }
    if (value == s_volume && !s_volume_muted) {
        return;
    }
    s_volume = value;
    /* Dragging the slider is an explicit request to hear something: it also
     * releases mute, which is why the mute button keeps the slider position. */
    s_volume_muted = false;
    s_volume_loaded = true;
    volume_apply();
    volume_save();
}

static void volume_mute_toggled(void) {
    s_volume_muted = !s_volume_muted;
    s_volume_loaded = true;
    volume_apply();
    volume_save();
}

static void on_wifi_ui_event(const app_wifi_ui_event_data_t *event, void *ctx);
static void show_wifi_scene(void);
static void cancel_network_change(void);
static void poll_connect_results(void);

/** Queue a status-page change until the status scene is current. Direct calls
 *  during a goto_scene() race were silently dropped by the GSP binder, which is
 *  why BACK appeared to do nothing after provisioning. */
static void request_status_page(app_status_page_t page) {
    s_status_page_requested = page;
    s_status_page_pending = true;
    if (!application.wifi_picker_active && application.status_ui != NULL) {
        if (app_status_ui_show_page(application.status_ui, page) == ESP_OK) {
            s_status_page_pending = false;
        }
    }
}

/** Status-page action: reopen provisioning on a running device.
 *
 *  The list is served by a station-mode scan, so opening it does not touch the
 *  current connection: no config AP is started and the station keeps its
 *  address. The radio does leave the serving channel while sweeping, which is
 *  why the scan is skipped while audio is playing. */
static void request_change_network(void) {
    ESP_LOGI(TAG, "CHANGE WIFI requested from the status page");
    s_reprovisioning = app_wifi_prov_is_connected();
    s_picker_ssid[0] = '\0';
    (void)app_wifi_prov_get_connected_ssid(s_picker_ssid, sizeof(s_picker_ssid));
    set_state(APP_AS_PROVISIONING, "Selecting network");
    show_wifi_scene();
}

/** Open the settings page from the gear icon.
 *
 *  With no network configured there is nothing to configure: the gear goes
 *  straight to the network picker instead of a settings page that would only
 *  report "Wi-Fi off". */
static void open_settings(void) {
    if (application.status_ui == NULL) {
        return;
    }
    if (!app_wifi_prov_is_connected()) {
        ESP_LOGI(TAG, "settings tapped without Wi-Fi; opening the network picker");
        request_change_network();
        return;
    }
    sync_network_card();
    request_status_page(APP_STATUS_PAGE_SETTINGS);
}

/** Leave the settings page for the home screen. */
static void close_settings(void) {
    request_status_page(APP_STATUS_PAGE_HOME);
}

#if APP_AUDIO_ENABLE
static void sync_mic_icons(void) {
    if (application.status_ui == NULL) {
        return;
    }
    (void)app_status_ui_set_mic_active(application.status_ui, s_conversation_active);
    (void)app_status_ui_set_chat_mic_active(application.status_ui, s_conversation_active);
}

/** Start (or restart) the upstream capture task. */
static void start_uplink_turn(void) {
    if (!s_conversation_active || s_uplink_running) {
        return;
    }
    if (!app_xiaozhi_mqtt_is_connected()) {
        set_state(APP_AS_WIFI_READY, "Reconnecting...");
        return;
    }
    if (!app_xiaozhi_audio_is_open()) {
        set_state(APP_AS_WIFI_READY, "Connecting...");
        return;
    }
    s_uplink_stop_requested = false;
    if (xTaskCreatePinnedToCoreWithCaps(audio_uplink_task, "audio_up",
                                        APP_AUDIO_TASK_STACK, NULL,
                                        APP_AUDIO_TASK_PRIO, NULL, APP_AUDIO_CORE,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "audio_up task creation failed");
        set_state(APP_AS_ERROR, "Mic unavailable");
    } else {
        s_uplink_running = true;
    }
}

/** Start one turn: the microphone icon turns active and the uplink task runs. */
static void start_conversation(void) {
    if (s_conversation_active) {
        return;
    }
    if (!home_is_ready()) {
        ESP_LOGI(TAG, "microphone tapped before Wi-Fi and activation are ready");
        return;
    }
    if (!app_xiaozhi_mqtt_is_connected()) {
        /* The icon must not turn active while the broker is unreachable: a
         * listen-start publish would fail and the old code left the orange
         * microphone on with no live session behind it. */
        ESP_LOGW(TAG, "microphone tapped while the broker is disconnected");
        set_state(APP_AS_ERROR, "No connection");
        return;
    }
    if (!app_xiaozhi_audio_is_open()) {
        /* The server ends idle sessions; ask for a new channel and start the
         * turn as soon as it arrives instead of refusing the tap. */
        if (app_xiaozhi_audio_open_channel() == 0) {
            s_start_on_channel_open = true;
            set_state(APP_AS_WIFI_READY, "Connecting...");
            ESP_LOGI(TAG, "microphone tapped without a channel; requested a new one");
        } else {
            set_state(APP_AS_ERROR, "No connection");
        }
        return;
    }
    s_conversation_active = true;
    s_playback_drop = false;
    s_tts_stream_ended = false;
    s_reopen_uplink_pending = false;
    sync_mic_icons();
    start_uplink_turn();
}

/** End the turn. @p interrupt also tells the server to drop the reply. */
static void stop_conversation(bool interrupt) {
    const bool was_active = s_conversation_active;
    s_conversation_active = false;
    s_uplink_stop_requested = false;
    sync_mic_icons();
    if (interrupt && was_active) {
        ESP_LOGI(TAG, "conversation interrupted by the microphone");
        (void)app_xiaozhi_audio_abort();
    }
    if (was_active) {
        /* Drop whatever the reply had already queued: the user asked for quiet
         * or the channel ended. Keep dropping late UDP frames until the user
         * starts a new conversation. */
        s_playback_drop = true;
        s_tts_stream_ended = false;
        if (s_play_queue != NULL) {
            audio_frame_t *pending = NULL;
            while (xQueueReceive(s_play_queue, &pending, 0) == pdTRUE) {
                heap_caps_free(pending);
            }
        }
        set_state(APP_AS_ONLINE_IDLE, "Ready");
    }
}

/** Reopen the audio channel while the user keeps the microphone activated.
 *  The server's goodbye closes the UDP channel without ending the MQTT
 *  session; asking for a new hello restores bidirectional audio instead of
 *  silently deactivating the microphone. Repeated attempts are paced by the
 *  picker task's 5 s retry above. */
static void request_audio_channel_reopen(void) {
    if (!s_conversation_active) {
        return;
    }
    s_last_channel_reopen_tick = xTaskGetTickCount();
    s_playback_drop = true;
    s_tts_stream_ended = false;
    s_reopen_uplink_pending = true;
    if (!app_xiaozhi_mqtt_is_connected()) {
        set_state(APP_AS_WIFI_READY, "Reconnecting...");
        return;
    }
    (void)app_xiaozhi_audio_open_channel();
    set_state(APP_AS_WIFI_READY, "Reconnecting...");
}

/** Interrupt the reply and listen again in the same turn: a single tap while
 *  the assistant is thinking or speaking means "stop talking, let me speak",
 *  not "end the conversation". The microphone stays active. */
static void interrupt_and_listen(void) {
    if (!s_conversation_active) {
        return;
    }
    sync_mic_icons();
    ESP_LOGI(TAG, "reply interrupted by the microphone; listening again");
    (void)app_xiaozhi_audio_abort();
    s_playback_drop = true;
    s_tts_stream_ended = false;
    if (s_play_queue != NULL) {
        audio_frame_t *pending = NULL;
        while (xQueueReceive(s_play_queue, &pending, 0) == pdTRUE) {
            heap_caps_free(pending);
        }
    }
    if (s_uplink_running) {
        /* The previous capture task is still unwinding; it will not restart
         * itself, so ask the picker task to try again on its next pass. */
        s_reopen_uplink_pending = true;
        return;
    }
    if (!app_xiaozhi_audio_is_open()) {
        request_audio_channel_reopen();
        return;
    }
    start_uplink_turn();
}

/** The microphone icon: start a turn; while listening, end the conversation;
 *  while the reply is pending or playing, abort it and listen again at once. */
static void handle_mic_single(void) {
    if (!s_conversation_active) {
        start_conversation();
        return;
    }
    /* While the microphone is listening, a tap still ends the conversation.
     * While the reply is being prepared or played, a tap aborts it and starts
     * listening again at once, keeping the microphone active. */
    if (s_uplink_running) {
        stop_conversation(true);
    } else {
        interrupt_and_listen();
    }
}
#endif  /* APP_AUDIO_ENABLE */

/** The single GSP application callback.
 *
 *  A GSP instance exposes one application event callback, and both scenes need
 *  it: the status page's CHANGE WIFI control and the picker's taps/keypad. This
 *  runs on the render task, so actions are recorded as flags that a normal
 *  task applies. */
static void on_ui_event(esp_gsp_handle_t ui, const esp_gsp_event_t *event,
                        void *ctx) {
    (void)ui;
    (void)ctx;
    if (event == NULL) {
        return;
    }
    /* One line per event: without it a tap that the scene does not deliver is
     * indistinguishable from one that was delivered and ignored, and this
     * display path cannot be exercised from the host. */
    ESP_LOGI(TAG, "UI event type=%d action=%u scene=%u", (int)event->type,
             (unsigned)event->action_id, (unsigned)event->scene_id);
    if (event->type == ESP_GSP_EVENT_SCENE_CHANGED) {
        /* The scene directory is only guaranteed from this event; replay any
         * page change that was requested while the fade was in progress. */
        if (event->scene_id == SCENE_ASSISTANT_STATUS) {
            s_status_scene_settled = true;
        }
        /* The picker binds its list only after its scene is current. */
        (void)app_wifi_ui_handle_gsp_event(application.wifi_ui, event);
        return;
    }
    if (app_status_ui_is_chat_event(event)) {
        s_chat_pending = true;
        return;
    }
    if (app_status_ui_is_chat_back_event(event)) {
        s_chat_back_pending = true;
        return;
    }
    if (app_status_ui_is_chat_mic_event(event)) {
#if APP_AUDIO_ENABLE
        s_mic_pending = true;
#endif
        return;
    }
    if (app_status_ui_is_settings_event(event)) {
        s_settings_pending = true;
        return;
    }
    if (app_status_ui_is_back_event(event)) {
        s_back_pending = true;
        return;
    }
    if (app_status_ui_is_mic_event(event)) {
#if APP_AUDIO_ENABLE
        s_mic_pending = true;
#endif
        return;
    }
    if (app_status_ui_is_wifi_card_event(event)) {
        s_wifi_card_pending = true;
        return;
    }
    if (app_status_ui_is_retry_event(event)) {
        s_retry_pending = true;
        return;
    }
    if (app_status_ui_is_volume_event(event)) {
        s_volume_pending_value = (int)event->arg;
        s_volume_pending = true;
        return;
    }
    if (app_status_ui_is_volume_mute_event(event)) {
        s_volume_mute_pending = true;
        return;
    }
    app_wifi_ui_handle_gsp_event(application.wifi_ui, event);
}

/* --- Wi-Fi picker --------------------------------------------------------- */

static void show_status_scene(void);
static void show_status_scene(void) {
    // The picker handle is kept alive on purpose: esp-gsp has no list unbind,
    // so the binding belongs to the UI instance and outlives this navigation.
    // Re-creating it per visit was what exhausted the List quota, and freeing
    // it would leave the framework calling into freed memory.
    application.wifi_picker_active = false;
    s_status_scene_settled = false;   // replay pending page on SCENE_CHANGED
    esp_gsp_goto_scene(application.ui, SCENE_ASSISTANT_STATUS,
                       ESP_GSP_NO_TRANSITION);
}

/** Name the SoftAP the phone portal runs on. The compiled footer cannot know
 *  the MAC-derived suffix, so it is replaced once the picker can accept text. */
static void update_portal_hint(void) {
    if (application.wifi_ui == NULL) {
        return;
    }
    char ssid[33];
    if (app_wifi_prov_format_ap_ssid(ssid, sizeof(ssid)) != ESP_OK) {
        return;
    }
    char hint[80];
    snprintf(hint, sizeof(hint), "Or join %s at 192.168.4.1", ssid);
    app_wifi_ui_set_portal_hint(application.wifi_ui, hint);
}

/** Fires from the GSP render task once the deferred ap_list bind settled. */
static void on_wifi_picker_ready(esp_err_t result, void *ctx) {
    (void)ctx;
    if (result == ESP_OK) {
        ESP_LOGI(TAG, "Wi-Fi picker bound; polling for networks");
        application.wifi_picker_failed = false;
        // Runs on the render task: hand the text update to wifi_picker_task.
        s_portal_hint_pending = true;
        return;
    }
    ESP_LOGE(TAG, "Wi-Fi picker bind failed: %s; falling back to the portal",
             esp_err_to_name(result));
    application.wifi_picker_failed = true;
    application.wifi_picker_active = true;
    // The status line still names the phone portal, so the user is not stuck.
    if (application.status_ui != NULL) {
        app_status_ui_set_status(application.status_ui,
                                 "Provisioning - open 192.168.4.1");
    }
}

static void show_wifi_scene(void) {
    if (application.wifi_picker_active) {
        return;
    }
    if (application.wifi_ui == NULL) {
        app_wifi_ui_config_t cfg = {
            .on_event = on_wifi_ui_event,
            .event_ctx = NULL,
            .on_ready = on_wifi_picker_ready,
            .ready_ctx = NULL,
        };
        // create() only registers the scene listener now; it does NOT bind. The
        // bind runs from ESP_GSP_EVENT_SCENE_CHANGED once the scene is really
        // current, because goto_scene() is asynchronous and the list template is
        // resolved through the current scene directory.
        if (app_wifi_ui_create(application.ui, &cfg, &application.wifi_ui) != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi picker unavailable");
            application.wifi_ui = NULL;
            return;
        }
    } else {
        // Re-entry reuses the one picker: its list binding is live and cannot
        // be released, so a second create() would only fight it for the quota.
        app_wifi_ui_show_list(application.wifi_ui);
        update_portal_hint();
    }
    application.wifi_picker_active = true;
    esp_gsp_goto_scene(application.ui, SCENE_WIFI_SELECT,
                       ESP_GSP_NO_TRANSITION);
}

/** Re-read the scan snapshot into the picker. Cheap: reads the AP's cached
 *  results, never triggers a scan. */
/** Publish the scan to the picker, with the configured network pinned first.
 *
 *  Opening the picker stops the station by design, so the network the device is
 *  configured for may be missing from the scan (it drops out of the results as
 *  soon as the link is gone) or found only later. Pinning it keeps the answer to
 *  "which network am I on?" on the first row either way; when the scan does have
 *  it, the row is moved rather than duplicated. */
static void refresh_ap_list(void) {
    if (application.wifi_ui == NULL || application.wifi_picker_failed) {
        return;
    }
    /* A sweep takes the radio off the serving channel for a moment, so it is
     * skipped while audio is streaming; the cached list stays on screen and the
     * next idle refresh picks up changes. */
    if (app_assistant_state_get() != APP_AS_SPEAKING) {
        const esp_err_t err = app_wifi_prov_scan(APP_SCAN_TIMEOUT_MS);
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "scan failed: %s", esp_err_to_name(err));
        }
    }
    char current[33] = "";
    if (s_picker_ssid[0] != '\0') {
        snprintf(current, sizeof(current), "%s", s_picker_ssid);
    } else {
        (void)app_wifi_prov_get_connected_ssid(current, sizeof(current));
    }
    const bool has_current = current[0] != '\0';
    (void)app_wifi_ui_set_current_ssid(application.wifi_ui, has_current ? current : NULL);

    app_wifi_prov_ap_t aps[APP_WIFI_PROV_AP_LIST_MAX];
    size_t count = app_wifi_prov_get_ap_list(aps, APP_WIFI_PROV_AP_LIST_MAX);
    if (has_current) {
        size_t at = count;
        for (size_t i = 0; i < count; ++i) {
            if (strcmp(aps[i].ssid, current) == 0) {
                at = i;
                break;
            }
        }
        if (at == count) {
            /* Absent from the scan: synthesise a row for it. The signal value is
             * the live one when there is an association, otherwise unknown. */
            if (count < APP_WIFI_PROV_AP_LIST_MAX) {
                memmove(&aps[1], &aps[0], count * sizeof(aps[0]));
                memset(&aps[0], 0, sizeof(aps[0]));
                snprintf(aps[0].ssid, sizeof(aps[0].ssid), "%s", current);
                int8_t rssi = 0;
                if (app_wifi_prov_get_connected_rssi(&rssi) != ESP_OK) {
                    rssi = -60;
                }
                aps[0].rssi = rssi;
                ++count;
            }
        } else if (at > 0) {
            const app_wifi_prov_ap_t pinned = aps[at];
            memmove(&aps[1], &aps[0], at * sizeof(aps[0]));
            aps[0] = pinned;
        }
    }

    /* Keep the connect attempt visible until its result arrives, and keep a
     * connection error visible for a few seconds instead of blanking it on the
     * very next 5-second refresh. */
    if (s_wifi_connecting) {
        app_wifi_ui_set_list_hint(application.wifi_ui, "Connecting...");
    } else if (xTaskGetTickCount() >= s_wifi_error_until) {
        app_wifi_ui_set_list_hint(application.wifi_ui, count == 0 ? "正在扫描…" : "");
    }
    app_wifi_ui_set_ap_list(application.wifi_ui, aps, count);
}

/** Re-query the platform for an activation code, off the UI task.
 *
 *  The OTA exchange is a TLS handshake, so it gets its own short-lived task: the
 *  picker task must keep servicing the page, and the block would otherwise be a
 *  visible stall. The reply is applied directly because it is a one-shot query,
 *  not the event stream the boot path listens to. */
static void activation_retry_task(void *arg) {
    (void)arg;
    app_xiaozhi_ota_t *ota = calloc(1, sizeof(*ota));
    if (ota == NULL) {
        apply_activation(APP_STATUS_ACT_FAILED, NULL);
        vTaskDelete(NULL);
        return;
    }
    if (app_xiaozhi_ota_query(ota) != ESP_OK) {
        apply_activation(APP_STATUS_ACT_FAILED, NULL);
    } else if (ota->has_activation) {
        apply_activation(APP_STATUS_ACT_CODE, ota->activation_code);
    } else {
        apply_activation(APP_STATUS_ACT_BOUND, NULL);
    }
    free(ota);
    vTaskDelete(NULL);
}

static void request_activation_retry(void) {
    ESP_LOGI(TAG, "activation retry requested from the settings page");
    if (xTaskCreate(activation_retry_task, "act_retry", 8192, NULL, 3, NULL) != pdPASS) {
        ESP_LOGE(TAG, "activation retry task creation failed");
        apply_activation(APP_STATUS_ACT_FAILED, NULL);
    }
}

static void wifi_picker_task(void *arg) {
    (void)arg;
    uint32_t ticks = 0;
    for (;;) {
        /* Connect results used to be drained only by assistant_task. That task
         * deletes itself once the device is online, so a Wi-Fi change made from
         * the settings page left the result unconsumed and the picker stuck on
         * "Connecting...". This task lives for the whole application lifetime. */
        poll_connect_results();

        if (!s_ui_page_ready && application.status_ui != NULL) {
            s_ui_page_ready = true;
            /* ESP-GSP 1.12 reports navigation settlements, not the initial
             * scene. The bundle opens on scene 0, so mark it current here;
             * otherwise page changes stay pending forever on a cold boot. */
            s_status_scene_settled = true;
            /* Both pages compile visible; the first frame has to run before the
             * visibility binds take effect, so the opening page is applied here
             * rather than in app_main where the request would be dropped. */
            request_status_page(APP_STATUS_PAGE_HOME);
        }

        if (!s_volume_loaded) {
            volume_load();
        }
        if (s_volume_pending) {
            s_volume_pending = false;
            volume_changed(s_volume_pending_value);
        }
        if (s_volume_mute_pending) {
            s_volume_mute_pending = false;
            volume_mute_toggled();
        }

        if (s_chat_pending) {
            s_chat_pending = false;
            if (application.status_ui != NULL && home_is_ready()) {
                /* Navigation must not interrupt an activated microphone: only
                 * tapping the mic again deactivates it. Show the ongoing
                 * transcript instead of clearing it mid-conversation. */
#if APP_AUDIO_ENABLE
                if (!s_conversation_active) {
                    app_chat_log_clear();
                }
                sync_mic_icons();
#else
                app_chat_log_clear();
#endif
                s_chat_visible = true;
                (void)app_status_ui_set_chat_messages(application.status_ui);
                request_status_page(APP_STATUS_PAGE_CHAT);
            }
        }
        if (s_chat_back_pending) {
            s_chat_back_pending = false;
            if (application.status_ui != NULL) {
                s_chat_visible = false;
#if APP_AUDIO_ENABLE
                sync_mic_icons();
#endif
                request_status_page(APP_STATUS_PAGE_HOME);
            }
        }
        if (s_settings_pending) {
            s_settings_pending = false;
            open_settings();
        }
        if (s_wifi_card_pending) {
            s_wifi_card_pending = false;
            request_change_network();
        }
        if (s_retry_pending) {
            s_retry_pending = false;
            request_activation_retry();
        }
        /* The card mirrors a link that can drop on its own, so it is refreshed
         * rather than only on events. The transcript is refreshed on the same
         * tick while the chat page is open, so new sentences appear live. */
        if ((ticks % 2) == 0) {
            sync_network_card();
            if (s_chat_visible && application.status_ui != NULL) {
                (void)app_status_ui_set_chat_messages(application.status_ui);
            }
        }
        if (s_back_pending) {
            s_back_pending = false;
            close_settings();
        }
#if APP_AUDIO_ENABLE
        if (s_mic_pending) {
            s_mic_pending = false;
            handle_mic_single();
            sync_mic_icons();
        }
        /* Keep an activated microphone in a live bidirectional session: the
         * server may end an idle channel with goodbye, and the previous uplink
         * task may still be unwinding when the new channel arrives. */
        if (s_conversation_active && app_xiaozhi_mqtt_is_connected() &&
                !app_xiaozhi_audio_is_open() &&
                (TickType_t)(xTaskGetTickCount() - s_last_channel_reopen_tick) >=
                    pdMS_TO_TICKS(5000)) {
            request_audio_channel_reopen();
        }
        if (s_conversation_active && s_reopen_uplink_pending &&
                app_xiaozhi_audio_is_open() && !s_uplink_running) {
            s_reopen_uplink_pending = false;
            start_uplink_turn();
        }
#endif
        if (s_picker_back_pending) {
            s_picker_back_pending = false;
            cancel_network_change();
        }

        /* OK on the password page: leave it at once and show progress. These
         * setters need ordinary task context; doing them in the GSP callback
         * (render task) could fail silently and look like a dead button. */
        if (s_wifi_show_connecting_pending) {
            s_wifi_show_connecting_pending = false;
            if (application.wifi_ui != NULL && application.wifi_picker_active) {
                (void)app_wifi_ui_show_list(application.wifi_ui);
                (void)app_wifi_ui_set_list_hint(application.wifi_ui, "Connecting...");
            }
        }

        /* A page change requested during a scene fade is retried here until
         * the status scene's binds resolve. SCENE_CHANGED is not guaranteed to
         * arrive on every goto_scene() path, so the retry must not depend on
         * s_status_scene_settled; the setter returns an error while the binds
         * are unavailable and nothing is lost. */
        if (s_status_page_pending && !application.wifi_picker_active &&
                application.status_ui != NULL) {
            if (app_status_ui_show_page(application.status_ui,
                                        s_status_page_requested) == ESP_OK) {
                s_status_page_pending = false;
            }
        }
        if (s_sync_card_pending && !application.wifi_picker_active &&
                application.status_ui != NULL) {
            s_sync_card_pending = false;
            sync_network_card();
            sync_battery_indicator();
        }

        if ((ticks % APP_BATTERY_REFRESH_TICKS) == 0) {
            sync_battery_indicator();
        }

        if (s_portal_hint_pending) {
            s_portal_hint_pending = false;
            update_portal_hint();
        }
        if ((ticks % APP_AP_REFRESH_TICKS) == 0 && application.wifi_picker_active) {
            refresh_ap_list();
        }
        ++ticks;
        vTaskDelay(pdMS_TO_TICKS(APP_PICKER_TICK_MS));
    }
}

/** Poll the CST9220 directly and feed logical pointers into GSP.
 *
 *  GSP's interrupt-driven touch reader stopped delivering samples after a
 *  scene switch on this board, so settings BACK and other buttons appeared
 *  dead even though GSP's hit testing worked. Polling the BSP handle is
 *  independent of the INT callback and keeps every scene's widgets alive. */
static void touch_bridge_task(void *arg)
{
    (void)arg;
    esp_lcd_touch_handle_t tp = app_display_get_touch();
    if (tp == NULL) {
        ESP_LOGW(TAG, "touch bridge disabled: no touch handle");
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "touch bridge started");
    esp_lcd_touch_point_data_t data[1];
    uint8_t point_cnt = 0;
    bool pressed_prev = false;
    uint16_t last_x = 0;
    uint16_t last_y = 0;
    uint16_t press_x = 0;
    uint16_t press_y = 0;
    uint8_t release_misses = 0;
    TickType_t last_diag = 0;
    while (true) {
        /* CST9220 caches its report in tp->data; read_data performs the I2C
         * transfer and get_data only exposes those cached coordinates. */
        esp_err_t err = esp_lcd_touch_read_data(tp);
        if (err == ESP_OK) {
            err = esp_lcd_touch_get_data(tp, data, &point_cnt, 1);
        } else {
            point_cnt = 0;
        }
        const TickType_t now = xTaskGetTickCount();
        if ((TickType_t)(now - last_diag) >= pdMS_TO_TICKS(5000)) {
            last_diag = now;
            ESP_LOGI(TAG, "touch bridge alive: read=%s points=%u",
                     esp_err_to_name(err), (unsigned)point_cnt);
        }
        const bool pressed = (err == ESP_OK && point_cnt > 0);
        if (pressed) {
            release_misses = 0;
            const uint16_t x = data[0].x;
            const uint16_t y = data[0].y;
            bool inject_down = false;
            if (!pressed_prev) {
                pressed_prev = true;
                last_x = x;
                last_y = y;
                press_x = x;
                press_y = y;
                inject_down = true;
                ESP_LOGI(TAG, "touch bridge press %u,%u", (unsigned)x, (unsigned)y);
                /* Raw fallback for the settings BACK button: a scene switch
                 * can leave GSP's hit test stale for one tap. Setting the same
                 * flag the CALL handler uses is idempotent. */
                if (!application.wifi_picker_active &&
                        s_status_page_requested == APP_STATUS_PAGE_SETTINGS &&
                        x >= 24 && x <= 120 && y >= 20 && y <= 64) {
                    s_back_pending = true;
                }
            } else if (x != last_x || y != last_y) {
                last_x = x;
                last_y = y;
                inject_down = true;
            }
            /* Always inject a down on a new press, even at the same coordinates
             * as the previous tap. last_x/last_y persist across releases, so
             * gating on coordinate change dropped repeated taps on the same
             * hotspot row or button (only the release reached GSP). */
            if (inject_down) {
                esp_err_t inject_err = esp_gsp_inject_touch(
                                           application.ui, (int16_t)x, (int16_t)y, true);
                if (inject_err != ESP_GSP_OK) {
                    ESP_LOGW(TAG, "touch bridge inject down failed: %d", (int)inject_err);
                }
            }
        } else if (pressed_prev) {
            /* The controller can emit one empty report while a finger is still
             * down. Confirm the release before ending the logical tap. */
            if (++release_misses < 2) {
                vTaskDelay(pdMS_TO_TICKS(APP_TOUCH_POLL_MS));
                continue;
            }
            pressed_prev = false;
            ESP_LOGI(TAG, "touch bridge release %u,%u", (unsigned)last_x,
                     (unsigned)last_y);
            esp_err_t inject_err = esp_gsp_inject_touch(
                                       application.ui, (int16_t)last_x, (int16_t)last_y, false);
            if (inject_err != ESP_GSP_OK) {
                ESP_LOGW(TAG, "touch bridge inject up failed: %d", (int)inject_err);
            }
            /* With GSP's touch handle detached, injected pointers do not call
             * esp_gsp_set_pointer_observer(). Feed the Wi-Fi picker's row-tap
             * fallback directly from the confirmed press/release pair. */
            if (application.wifi_picker_active && application.wifi_ui != NULL &&
                    (int)last_x - (int)press_x >= -12 &&
                    (int)last_x - (int)press_x <= 12 &&
                    (int)last_y - (int)press_y >= -12 &&
                    (int)last_y - (int)press_y <= 12) {
                app_wifi_ui_handle_raw_tap(application.wifi_ui, last_x, last_y);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(APP_TOUCH_POLL_MS));
    }
}

/** Blocking connect, deliberately off both the UI and Wi-Fi event tasks:
 *  app_wifi_prov_connect() retries association for up to ~25 s. */
static void wifi_connect_task(void *arg) {
    wifi_connect_result_t *job = (wifi_connect_result_t *)arg;
    job->result = app_wifi_prov_connect(job->ssid, job->password);
    // The password must not linger in heap memory once the attempt ends.
    mbedtls_platform_zeroize(job->password, sizeof(job->password));
    // The queue stores the struct BY VALUE; sending `job` would enqueue the
    // pointer's bytes into a struct-shaped slot and then free the payload.
    xQueueSend(s_connect_queue, job, portMAX_DELAY);
    free(job);
    vTaskDelete(NULL);
}

static void on_wifi_ui_event(const app_wifi_ui_event_data_t *event, void *ctx) {
    (void)ctx;
    if (event == NULL) {
        return;
    }
    switch (event->type) {
        case APP_WIFI_UI_EVENT_SSID_PICKED:
            /* Open networks and networks with a verified saved credential skip
             * the password page and go straight to connect. */
            if (event->needs_password) {
                return;
            }
            ESP_LOGI(TAG, "%s selected; connecting",
                     event->password ? "Saved network" : "Open network");
            /* fall through */
        case APP_WIFI_UI_EVENT_PASSWORD_SUBMIT: {
            // One attempt at a time: the queue has a single slot, and a second
            // worker would fight the first for the driver.
            if (s_connect_in_flight) {
                ESP_LOGW(TAG, "Connect already in progress; ignoring");
                return;
            }
            wifi_connect_result_t *job = calloc(1, sizeof(*job));
            if (job == NULL) {
                ESP_LOGE(TAG, "Out of memory for connect job");
                return;
            }
            snprintf(job->ssid, sizeof(job->ssid), "%s", event->ssid ? event->ssid : "");
            snprintf(job->password, sizeof(job->password), "%s",
                     event->password ? event->password : "");
            job->used_saved_password = event->type == APP_WIFI_UI_EVENT_SSID_PICKED &&
                                       event->password != NULL;
            s_connect_in_flight = true;
            s_wifi_connecting = true;
            if (xTaskCreate(wifi_connect_task, "wifi_connect", 6144, job, 4,
                            NULL) != pdPASS) {
                ESP_LOGE(TAG, "Could not start connect worker");
                s_connect_in_flight = false;
                s_wifi_connecting = false;
                mbedtls_platform_zeroize(job->password, sizeof(job->password));
                free(job);
                return;
            }
            /* Leave the password page immediately: the user must see that OK
             * was accepted. Setters are applied by the picker task, not here. */
            s_wifi_show_connecting_pending = true;
            break;
        }
        case APP_WIFI_UI_EVENT_RESCAN:
            refresh_ap_list();
            break;
        case APP_WIFI_UI_EVENT_BACK:
            /* Runs on the render task: record it, wifi_picker_task applies. */
            s_picker_back_pending = true;
            break;
        default:
            break;
    }
}

/** BACK from the picker: leave it and put the device back the way it was.
 *
 *  Opening provisioning stops the station, so a plain "go back" would leave the
 *  device offline. Restore the saved network when there is one; on a first-time
 *  device keep the portal up and let the status page say how to re-enter. */
static void cancel_network_change(void) {
    const bool was_changing = s_reprovisioning;
    ESP_LOGI(TAG, "picker BACK pressed (changing=%d)", (int)was_changing);
    s_reprovisioning = false;
    s_wifi_error_until = 0;
    show_status_scene();
    /* The picker is entered from the settings card, so back goes there. */
    if (application.status_ui != NULL) {
        sync_network_card();
    }
    request_status_page(APP_STATUS_PAGE_SETTINGS);

    if (app_wifi_prov_is_connected()) {
        return;   // nothing was interrupted
    }
    if (was_changing || s_ever_connected) {
        set_state(APP_AS_WIFI_CONNECTING, "Restoring Wi-Fi");
        if (app_wifi_prov_start() != ESP_OK) {
            ESP_LOGW(TAG, "could not restore the station");
        }
        return;
    }
    // First-time provisioning: no saved network to restore. The portal stays
    // up and CHANGE WIFI on this page is the way back into the picker.
    set_state(APP_AS_PROVISIONING, "Provisioning - pick a network here");
}

/** Drain connect results on the picker task, never on the render task:
 *  app_wifi_ui_* setters are not safe from a GSP callback. Running here (rather
 *  than only in the boot-time assistant task) also covers Wi-Fi changes made
 *  after the device is already online. */
static void poll_connect_results(void) {
    if (s_connect_queue == NULL) {
        return;
    }
    wifi_connect_result_t done;
    if (xQueueReceive(s_connect_queue, &done, 0) != pdTRUE) {
        return;
    }
    s_connect_in_flight = false;
    s_wifi_connecting = false;
    if (done.result == ESP_OK) {
        s_provision_failures = 0;
        s_wifi_error_until = 0;
        s_wifi_show_connecting_pending = false;
        if (application.wifi_ui != NULL) {
            (void)app_wifi_ui_force_password_prompt(application.wifi_ui, NULL);
        }
        const bool was_reprovisioning = s_reprovisioning;
        s_reprovisioning = false;
        /* The join already happened inside app_wifi_prov_connect(), which
         * verified the address. Rebooting here would throw away the running
         * voice session; return to the settings page and show the new network
         * instead, exactly as the user asked. */
        if (was_reprovisioning) {
            ESP_LOGI(TAG, "network changed on a running device; back to settings");
#if APP_AUDIO_ENABLE
            /* The old session belonged to the previous network: end any turn
             * and drop the stale UDP channel instead of letting the next
             * microphone tap reuse it. */
            if (s_conversation_active) {
                stop_conversation(false);
            }
            s_start_on_channel_open = false;
            s_reopen_uplink_pending = false;
#endif
            app_xiaozhi_reset_session();
        }
        if (application.wifi_picker_active) {
            show_status_scene();
        }
        request_status_page(APP_STATUS_PAGE_SETTINGS);
        /* The page switch is deferred until the status scene is current; the
         * settings binds are unavailable until then, so refresh the card once
         * the switch has actually landed. */
        s_sync_card_pending = true;
        set_state(APP_AS_WIFI_READY, "Connected");
        ESP_LOGI(TAG, "Credentials accepted; station already joined");
    } else {
        ESP_LOGW(TAG, "Connect rejected: %s", esp_err_to_name(done.result));
        /* A saved password can go stale when the router changes it. Require
         * manual entry on the next selection of this SSID so the user is not
         * trapped retrying the same rejected credential. */
        if (done.used_saved_password && application.wifi_ui != NULL) {
            (void)app_wifi_ui_force_password_prompt(application.wifi_ui, done.ssid);
        }
        if (application.wifi_ui != NULL && application.wifi_picker_active) {
            // Report first, then re-read the list: refresh_ap_list() rewrites
            // the hint, so the error text must be the last word on that line.
            refresh_ap_list();
            s_wifi_error_until = xTaskGetTickCount() + pdMS_TO_TICKS(8000);
            app_wifi_ui_show_result(application.wifi_ui, false,
                                    "密码不正确，请重试");
            /* The previous network is still up, so the card keeps showing it;
             * say so instead of leaving the user unsure whether they are offline. */
            if (app_wifi_prov_is_connected()) {
                sync_network_card();
            } else if (!s_ever_connected && ++s_provision_failures >=
                       APP_FALLBACK_AP_AFTER_FAILURES) {
                /* The screen could not provision the device. Bring up the
                 * captive portal as a last resort; the station is already down.
                 * This never runs once any network has ever worked. */
                ESP_LOGW(TAG, "%u on-screen attempts failed; starting the SoftAP fallback",
                         s_provision_failures);
                s_provision_failures = 0;
                if (app_wifi_prov_start_config_ap() == ESP_OK) {
                    set_wifi("Fallback portal active");
                }
            }
        }
    }
}

/* --- XiaoZhi client ------------------------------------------------------- */

static void on_xiaozhi_event(app_xiaozhi_event_t event,
                             const char *data, size_t len, void *ctx) {
    (void)ctx;
    switch (event) {
        case APP_XZ_EVT_OTA_OK:
            /* The server only sends an activation object for a device it does
             * not know yet. Restore the dashes so the code line reads as
             * "no code to enter" -- an empty string renders the font's
             * fallback glyph as a lone question mark. */
            if (s_activation_code[0] == '\0') {
                apply_activation(APP_STATUS_ACT_BOUND, NULL);
            }
            break;
        case APP_XZ_EVT_ACTIVATION_CODE:
            if (data && len == 6) {
                char code[7];
                snprintf(code, sizeof(code), "%.*s", (int)len, data);
                apply_activation(APP_STATUS_ACT_CODE, code);
                if (application.status_ui) {
                    /* The code is what the user came for, so show the page that
                     * carries it. */
                    sync_network_card();
                    request_status_page(APP_STATUS_PAGE_SETTINGS);
                }
                s_awaiting_binding = true;
                set_state(APP_AS_ACTIVATING, "Waiting for binding");
                ESP_LOGI(TAG, "ACTIVATION CODE: %s", code);
            }
            break;
        case APP_XZ_EVT_BOUND:
            s_awaiting_binding = false;
            /* Keep the user where they are: the section itself now reports
             * success, and jumping away would hide the confirmation. */
            apply_activation(APP_STATUS_ACT_BOUND, NULL);
            set_state(APP_AS_WIFI_READY, "Bound");
            ESP_LOGI(TAG, "device bound to the account");
            break;
        case APP_XZ_EVT_TRANSPORT_MQTT:
            /* The server also offers MQTT; this product uses the websocket, so
             * this is informational only. It must not touch the status line:
             * the binding instruction or the websocket stage owns that. */
            ESP_LOGI(TAG, "server offered MQTT as well; staying on websocket");
            break;
        case APP_XZ_EVT_MQTT_CONNECTED:
            /* Broker session up and the p2p topic subscribed; the cloud side is
             * reachable, which is the S1 acceptance point. */
            set_state(APP_AS_ONLINE_IDLE, "Broker connected");
            break;
        case APP_XZ_EVT_MQTT_DISCONNECTED:
#if APP_AUDIO_ENABLE
            /* The broker is gone, so the turn cannot continue: deactivate the
             * microphone and drop any pending start. The old code only updated
             * the status line, leaving the icon active on a dead session. */
            s_start_on_channel_open = false;
            s_reopen_uplink_pending = false;
            if (s_conversation_active) {
                stop_conversation(false);
            }
#endif
            set_status("MQTT reconnecting");
            break;
        case APP_XZ_EVT_WS_TEXT: {
            /* The server's ordinary text frames (hello, stt, tts ...) carry no
             * activation information. A previous version treated any of them as
             * "code fetch failed", which overwrote the correct state as soon as
             * the first reply arrived: an already-bound device showed 获取失败.
             * Only the OTA query decides activation; see APP_XZ_EVT_OTA_OK /
             * OTA_FAIL and activation_retry_task(). */
            char line[40];
            const int keep = (data != NULL && len > 0)
                                 ? (int)(len > 26 ? 26 : len) : 0;
            snprintf(line, sizeof(line), "RX: %.*s", keep,
                     (data != NULL) ? data : "");
            set_status(line);
            break;
        }
        case APP_XZ_EVT_CHANNEL_OPEN: {
            /* The server chose the audio rate; the codec must follow it rather
             * than the 16 kHz the hello requested. */
            const uint32_t rate = app_xiaozhi_audio_sample_rate();
            ESP_LOGI(TAG, "heap before audio: internal free=%u largest=%u psram free=%u",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
            set_state(APP_AS_ONLINE_IDLE, "Channel ready");
#if APP_AUDIO_ENABLE
            /* Encode at the rate the hello requested; only playback follows the
             * server's rate. */
            if (app_audio_bridge_init(APP_XIAOZHI_SAMPLE_RATE, rate) != ESP_OK) {
                set_state(APP_AS_ERROR, "Audio init failed");
                break;
            }
            s_audio_bridge_ready = true;
            (void)app_audio_bridge_set_volume(s_volume);
            (void)app_audio_bridge_set_mute(s_volume_muted);
#else
            (void)rate;
#endif
            ESP_LOGI(TAG, "heap after audio init: internal free=%u largest=%u",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
#if APP_AUDIO_ENABLE
            if (s_play_queue != NULL) {
                /* One playback consumer owns the shared I2S TX channel for the
                 * whole app lifetime. Recreating it on every channel open left
                 * several tasks draining the same queue and writing the same
                 * codec concurrently, which stalled i2s_channel_write() for a
                 * full second and produced audible dropouts. */
                if (s_playback_task == NULL) {
                    if (xTaskCreatePinnedToCoreWithCaps(audio_playback_task, "audio_play",
                                                APP_AUDIO_TASK_STACK, NULL,
                                                APP_AUDIO_TASK_PRIO, &s_playback_task,
                                                APP_AUDIO_CORE,
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
                        ESP_LOGE(TAG, "audio_play task creation failed");
                    }
                }
#if APP_AUDIO_UPLINK_AUTOSTART
                if (xTaskCreatePinnedToCoreWithCaps(audio_uplink_task, "audio_up",
                                            APP_AUDIO_TASK_STACK, NULL,
                                            APP_AUDIO_TASK_PRIO, NULL,
                                            APP_AUDIO_CORE,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
                    ESP_LOGE(TAG, "audio_up task creation failed");
                }
#endif

            }
#endif
            /* A tap that arrived while the channel was down asked for a turn;
             * now that the codec and playback task exist, honour it. */
#if APP_AUDIO_ENABLE
            if (s_start_on_channel_open) {
                s_start_on_channel_open = false;
                ESP_LOGI(TAG, "channel ready; starting the pending conversation");
                if (s_conversation_active) {
                    s_reopen_uplink_pending = true;
                } else {
                    start_conversation();
                }
            }
#endif
            break;
        }
        case APP_XZ_EVT_CHANNEL_CLOSED:
            if (!app_xiaozhi_mqtt_is_connected()) {
                /* The channel went away with the broker; don't reopen it. */
                set_status("MQTT reconnecting");
                break;
            }
            set_status("Channel closed");
#if APP_AUDIO_ENABLE
            /* The server ended an idle audio channel. While the microphone is
             * activated, keep the bidirectional session by asking for a new
             * hello instead of deactivating the microphone. */
            if (s_conversation_active) {
                ESP_LOGI(TAG, "channel closed while microphone active; reopening");
                request_audio_channel_reopen();
            }
#endif
            break;
#if APP_AUDIO_ENABLE
        case APP_XZ_EVT_TTS_START:
            /* Server VAD ended the utterance and the reply is starting: the
             * capture task stops streaming without sending listen-stop. */
            s_uplink_stop_requested = true;
            break;
        case APP_XZ_EVT_TTS_STOP:
            /* The server stopped generating; buffered speech still has to be
             * played. The playback task completes the turn once its queue is
             * empty and the trailing-packet grace has elapsed. A STOP that
             * belongs to an interrupted reply must not affect the next turn. */
            if (!s_playback_drop) {
                s_tts_stop_tick = xTaskGetTickCount();
                s_tts_stream_ended = true;
            }
            break;
#endif
        case APP_XZ_EVT_WS_AUDIO: {
            /* Decrypted Opus frame from the transport: hand it to the playback
             * task instead of decoding inside the receive callback. */
            ++s_audio_frames_rx;
            if (s_play_queue != NULL && !s_playback_drop && data != NULL &&
                    len > 0 && len <= APP_AUDIO_FRAME_MAX) {
                /* Frames live in PSRAM and the queue carries pointers: a queue
                 * of inline frames costs ~8 KiB of internal RAM, which starved
                 * the display DMA path (ESP_ERR_NO_MEM from the SPI panel IO). */
                audio_frame_t *frame = heap_caps_malloc(sizeof(audio_frame_t),
                                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (frame != NULL) {
                    frame->len = (uint16_t)len;
                    memcpy(frame->data, data, len);
                    if (xQueueSend(s_play_queue, &frame, 0) != pdTRUE) {
                        ++s_audio_frames_dropped;
                        if (s_audio_frames_dropped == 1 ||
                                (s_audio_frames_dropped % 16u) == 1u) {
                            ESP_LOGW(TAG,
                                     "playback queue full; dropped=%lu queued=%u",
                                     (unsigned long)s_audio_frames_dropped,
                                     (unsigned)uxQueueMessagesWaiting(s_play_queue));
                        }
                        heap_caps_free(frame);
                    }
                }
            }
            if ((s_audio_frames_rx % 16u) == 1u) {
                char line[32];
                snprintf(line, sizeof(line), "RX audio %lu frames",
                         (unsigned long)s_audio_frames_rx);
                set_status(line);
            }
            break;
        }
        case APP_XZ_EVT_WS_CONNECTED:
            set_state(APP_AS_ONLINE_IDLE, "WebSocket connected");
            break;
        case APP_XZ_EVT_WS_HELLO_TIMEOUT:
            set_state(APP_AS_ERROR, "Hello timeout");
            break;
        case APP_XZ_EVT_WS_DISCONNECTED:
            /* The client reconnects on its own; report the gap without
             * pretending the session ended for good. */
            ESP_LOGW(TAG, "websocket disconnected");
            set_status("WS reconnecting");
            break;
        case APP_XZ_EVT_OTA_FAIL: {
            /* Show which layer failed: a DNS/TLS/socket error and a rejecting
             * server need different fixes, and this is the only place a user
             * (or a serial log) can see the difference. */
            char line[40];
            const int keep = (data != NULL && len > 0)
                                 ? (int)(len > 28 ? 28 : len) : 6;
            snprintf(line, sizeof(line), "OTA: %.*s", keep,
                     (data != NULL && len > 0) ? data : "failed");
            set_status(line);
            break;
        }
        default:
            break;
    }
}

/** Some hotspots (notably Windows ICS) advertise a DHCP DNS server that the
 *  ESP32 cannot resolve against even though the same server works for the PC.
 *  Install a public resolver as the primary server after the station gets its
 *  address. The DHCP server is replaced only at the lwIP DNS layer; Wi-Fi
 *  credentials and the station configuration stay untouched. */
static void apply_public_dns(void) {
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta == NULL) {
        return;
    }
    esp_netif_dns_info_t dns = {0};
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4.addr = esp_ip4addr_aton("114.114.114.114");
    esp_err_t err = esp_netif_set_dns_info(sta, ESP_NETIF_DNS_MAIN, &dns);
    ESP_LOGI(TAG, "DNS main 114.114.114.114: %s", esp_err_to_name(err));
    dns.ip.u_addr.ip4.addr = esp_ip4addr_aton("223.5.5.5");
    err = esp_netif_set_dns_info(sta, ESP_NETIF_DNS_BACKUP, &dns);
    ESP_LOGI(TAG, "DNS backup 223.5.5.5: %s", esp_err_to_name(err));
}

static void on_wifi_event(app_wifi_prov_event_t event, const char *data, void *ctx) {
    (void)data;
    (void)ctx;
    switch (event) {
        case APP_WIFI_PROV_CONFIG_ENTER:
            // No saved network: the device is its own AP. Offer the on-device
            // picker, and keep the phone portal as the documented fallback.
            set_wifi("Wi-Fi off - choose a network");
            set_state(APP_AS_PROVISIONING, "Provisioning - pick a network here");
            show_wifi_scene();
            break;
        case APP_WIFI_PROV_CONNECTING:
            set_wifi("Wi-Fi connecting");
            set_state(APP_AS_WIFI_CONNECTING, "Connecting to Wi-Fi");
            break;
        case APP_WIFI_PROV_CONNECTED: {
            s_ever_connected = true;
            apply_public_dns();
            // Connectivity lives on its own line so later stages cannot erase
            // it; the status line belongs to the assistant sequence.
            char ssid[33];
            if (app_wifi_prov_get_connected_ssid(ssid, sizeof(ssid)) == ESP_OK) {
                char line[48];
                snprintf(line, sizeof(line), "Wi-Fi %s", ssid);
                set_wifi(line);
            } else {
                set_wifi("Wi-Fi connected");
            }
            /* Close out the transient "Connecting to Wi-Fi" stage line. Without
             * this a restored connection leaves the status line stuck on the
             * in-progress wording, because nothing else owns it once the
             * assistant sequence has finished. */
            set_state(APP_AS_WIFI_READY, "Connected");
            break;
        }
        case APP_WIFI_PROV_DISCONNECTED:
            set_wifi("Wi-Fi disconnected");
            // Saved credentials can stop being valid (router replaced, password
            // changed). Without this the device would sit on the status page
            // forever with no way to enter another network: the picker is the
            // only place a user can provision Wi-Fi on this product.
            if (!s_ever_connected) {
                show_wifi_scene();
            }
            break;
        default:
            break;
    }
}

#if APP_AUDIO_ENABLE

/** Downlink: decode and play frames the transport delivered.
 *
 *  Runs here rather than in the transport callback because playing blocks for
 *  about one frame; doing that inside the UDP receive task would delay the next
 *  datagram. */
static void audio_playback_task(void *arg) {
    (void)arg;
    bool reply_started = false;
    uint32_t played = 0;
    for (;;) {
        if (s_playback_drop) {
            reply_started = false;
            vTaskDelay(pdMS_TO_TICKS(PLAYBACK_POLL_MS));
            continue;
        }

        audio_frame_t *frame = NULL;
        if (xQueueReceive(s_play_queue, &frame, pdMS_TO_TICKS(PLAYBACK_POLL_MS)) != pdTRUE) {
            /* The server's TTS_STOP marks the end of generation, not the end of
             * playback. Only return to idle after the queue has drained and no
             * trailing packet has arrived during the grace period. */
            if (!s_tts_stream_ended || s_playback_drop ||
                    uxQueueMessagesWaiting(s_play_queue) != 0) {
                continue;
            }
            const TickType_t now = xTaskGetTickCount();
            const TickType_t last = s_last_playback_tick;
            if ((TickType_t)(now - s_tts_stop_tick) >=
                        pdMS_TO_TICKS(PLAYBACK_DRAIN_GRACE_MS) &&
                    (last == 0 || (TickType_t)(now - last) >=
                                       pdMS_TO_TICKS(PLAYBACK_DRAIN_GRACE_MS))) {
                s_tts_stream_ended = false;
                reply_started = false;
                set_state(APP_AS_ONLINE_IDLE, "Ready");
                start_uplink_turn();
            }
            continue;
        }
        if (frame == NULL) {
            continue;
        }
        if (!reply_started) {
            const TickType_t buffered_at = xTaskGetTickCount();
            while (uxQueueMessagesWaiting(s_play_queue) + 1 < PLAYBACK_PREBUFFER_FRAMES &&
                   (TickType_t)(xTaskGetTickCount() - buffered_at) <
                       pdMS_TO_TICKS(PLAYBACK_PREBUFFER_WAIT_MS) &&
                   !s_tts_stream_ended && !s_playback_drop) {
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            reply_started = true;
        }
        if (s_playback_drop) {
            heap_caps_free(frame);
            reply_started = false;
            continue;
        }
        if (app_assistant_state_get() != APP_AS_SPEAKING) {
            set_state(APP_AS_SPEAKING, "Speaking");
        }
        const esp_err_t err = app_audio_bridge_play_opus(frame->data, frame->len);
        s_last_playback_tick = xTaskGetTickCount();
        heap_caps_free(frame);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "playback failed: %s", esp_err_to_name(err));
        } else {
            ++played;
            if ((played % PLAYBACK_STATS_EVERY) == 0) {
                app_audio_bridge_stats_t stats;
                if (app_audio_bridge_get_stats(&stats) == ESP_OK) {
                    ESP_LOGI(TAG,
                             "playback: played=%u queued=%u last=%dms max=%dms dropped=%u",
                             (unsigned)played,
                             (unsigned)uxQueueMessagesWaiting(s_play_queue),
                             (int)stats.latency_ms_last,
                             (int)stats.latency_ms_max,
                             (unsigned)s_audio_frames_dropped);
                }
            }
        }
    }
}

/** Uplink: open one listening turn, stream the microphone until the server VAD
 *  ends the utterance (TTS_START) or the safety cap is reached. */
static void audio_uplink_task(void *arg) {
    (void)arg;
    /* No breadcrumb()/NVS here: this task's stack lives in PSRAM, and a flash
     * write disables the caches, which asserts on a PSRAM-stacked task. The
     * trace logs below are UART-only and stay. */
    if (app_xiaozhi_audio_listen_start() != ESP_OK) {
        ESP_LOGW(TAG, "listen start failed; deactivating the microphone");
        s_uplink_running = false;
        if (s_conversation_active) {
            stop_conversation(false);
        }
        set_state(APP_AS_ERROR, "Listen start failed");
        vTaskDelete(NULL);
        return;
    }
    set_state(APP_AS_LISTENING, "Listening...");

    uint8_t *frame = heap_caps_malloc(APP_AUDIO_FRAME_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (frame == NULL) {
        s_uplink_running = false;
        if (s_conversation_active) {
            stop_conversation(false);
        }
        set_state(APP_AS_ERROR, "Audio buffer failed");
        vTaskDelete(NULL);
        return;
    }
    int sent = 0;
    unsigned frames = 0;
    uint16_t utterance_peak = 0;
    for (;;) {
        /* The microphone icon is also the stop button: when the user taps it
         * mid-turn this flag drops and the loop unwinds without sending a
         * listen-stop, because the caller already aborted the turn. */
        if (!s_conversation_active) {
            ESP_LOGI(TAG, "uplink interrupted after %d frames", sent);
            heap_caps_free(frame);
            s_uplink_running = false;
            vTaskDelete(NULL);
            return;
        }
        if (s_uplink_stop_requested) {
            /* Server VAD ended the utterance and the reply is starting: stop
             * streaming without a listen-stop (the server already knows). */
            ESP_LOGI(TAG, "uplink ended by server VAD after %d frames", sent);
            break;
        }
        if (!app_xiaozhi_audio_is_open()) {
            ESP_LOGI(TAG, "uplink stopped: audio channel closed");
            heap_caps_free(frame);
            s_uplink_running = false;
            vTaskDelete(NULL);
            return;
        }
        if (frames >= APP_UPLINK_MAX_FRAMES) {
            /* Safety cap: the server never ended the utterance (silence or a
             * lost reply). Close the turn so ASR still runs on what it got. */
            ESP_LOGW(TAG, "uplink reached the %d s cap; closing the utterance",
                     APP_UPLINK_MAX_SECONDS);
            break;
        }
        const bool trace = (frames % 25u) == 0;
        size_t len = 0;
        const esp_err_t cap = app_audio_bridge_capture_opus(frame, APP_AUDIO_FRAME_MAX, &len);
        if (trace) {
            ESP_LOGI(TAG, "uplink %u: capture=%s len=%u", frames, esp_err_to_name(cap),
                     (unsigned)len);
        }
        if (cap == ESP_OK) {
            const uint16_t peak = app_audio_bridge_capture_peak();
            if (peak > utterance_peak) {
                utterance_peak = peak;
            }
            const int sent_bytes = app_xiaozhi_audio_send(frame, len);
            if (trace) {
                ESP_LOGI(TAG, "uplink %u: send=%d", frames, sent_bytes);
            }
            if (sent_bytes > 0) {
                ++sent;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(APP_XIAOZHI_FRAME_DURATION));
        ++frames;
    }
    heap_caps_free(frame);

    if (!s_conversation_active) {
        s_uplink_running = false;
        vTaskDelete(NULL);
        return;
    }
    if (!s_uplink_stop_requested) {
        /* Safety cap reached: tell the server the utterance is over so it can
         * run ASR on the audio it received. */
        (void)app_xiaozhi_audio_listen_stop();
    }
    s_uplink_stop_requested = false;
    /* A new turn may follow an interrupted reply: accept its audio again.
     * Frames from the aborted reply that arrive before this point were
     * dropped while s_playback_drop was set. */
    s_playback_drop = false;
    char line[40];
    snprintf(line, sizeof(line), "Sent %d frames", sent);
    ESP_LOGI(TAG, "utterance sent: %d frames peak=%u", sent, (unsigned)utterance_peak);
    set_state(APP_AS_THINKING, line);
    s_uplink_running = false;
    vTaskDelete(NULL);
}
#endif  /* APP_AUDIO_ENABLE */

/** Codec probe task stack. Must exceed the encoder's own dynamic allocation
 *  (see the call site) with margin for the rest of the call chain. */
#define APP_CODEC_PROBE_STACK 32768

/** Run the codec configuration probe and report how much stack it needed. */
static void codec_probe_task(void *arg) {
    (void)arg;
    set_status("Probing codec");
    ESP_LOGI(TAG, "codec probe task: stack=%d", APP_CODEC_PROBE_STACK);
    (void)app_audio_bridge_probe_matrix();
    ESP_LOGI(TAG, "codec probe task: stack high-water=%u bytes remaining",
             (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
    vTaskDelete(NULL);
}

static void assistant_task(void *arg) {
    (void)arg;
    breadcrumb_report();
    set_state(APP_AS_BOOT, "Starting");
#if APP_AUDIO_PROBE
    /* Codec probe runs before Wi-Fi so a crash cannot be blamed on the network
     * and the next boot can report which configuration killed it.
     *
     * It runs in its own task: run_prefilter() allocates its working area on the
     * stack with sub sp,sp,((N+1024)*CC*4+23) & ~15, which is 5392 bytes for a
     * 20 ms frame and 7952 for a 60 ms one, on top of celt_encode_with_ec (496)
     * and the wrapper. The assistant task's 8192-byte stack cannot hold that,
     * and a stack overflow shows up as garbage arguments to the encoder rather
     * than as a stack-overflow panic. */
    xTaskCreatePinnedToCore(codec_probe_task, "codec_probe", APP_CODEC_PROBE_STACK,
                            NULL, 3, NULL, 1);
#endif

    /* P2: wait for station connectivity (user may need to provision first).
     *
     * This used to vTaskDelete(NULL) after WIFI_WAIT_TIMEOUT_MS, which left
     * the device in a dead state: the config AP was still up, but no task was
     * left to consume connect results or start the XiaoZhi client, so a user
     * who provisioned a minute later had to power-cycle. Keep waiting; log the
     * milestone once so the timeout is still visible in a serial capture. */
    app_wifi_prov_start();
    const TickType_t wait_start = xTaskGetTickCount();
    bool reported_wait = false;
    while (!app_wifi_prov_is_connected()) {
        poll_connect_results();
        if (!reported_wait && xTaskGetTickCount() - wait_start >=
                pdMS_TO_TICKS(WIFI_WAIT_TIMEOUT_MS)) {
            reported_wait = true;
            ESP_LOGW(TAG, "still unprovisioned after %d s; keeping the portal open",
                     WIFI_WAIT_TIMEOUT_MS / 1000);
            set_state(APP_AS_PROVISIONING, "Waiting for Wi-Fi");
            // Saved credentials that never associate may not produce a
            // disconnect event. The picker is the only provisioning path, so
            // offer it instead of waiting forever on the status page.
            if (!s_ever_connected) {
                show_wifi_scene();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }

    // Station is up, so the picker (and its scene) has no further purpose.
    if (application.wifi_picker_active) {
        show_status_scene();
    }

    char mac[32];
    app_wifi_prov_get_mac(mac, sizeof(mac));
    ESP_LOGI(TAG, "Device-Id (MAC): %s", mac);

    app_xiaozhi_config_t xz_cfg = {
        .ota_url = APP_XIAOZHI_OTA_URL,
        .mac_address = mac,
        .on_event = on_xiaozhi_event,
        .event_ctx = NULL,
    };
    if (app_xiaozhi_init(&xz_cfg) != ESP_OK) {
        set_state(APP_AS_ERROR, "Client init failed");
        vTaskDelete(NULL);
        return;
    }
    char client_id[37];
    app_xiaozhi_get_client_id(client_id, sizeof(client_id));
    ESP_LOGI(TAG, "Client-Id: %s", client_id);

    /* P3: OTA query -> activation loop -> refreshed OTA config. */
    app_xiaozhi_ota_t ota;
    set_state(APP_AS_WIFI_READY, "Querying OTA");
    /* The first query often races Wi-Fi's DNS readiness: the IP is up, but
     * getaddrinfo() still returns EAI_AGAIN. Deleting the task here left the
     * settings page stuck at "waiting for network" forever, even when the
     * user later switched to a working network. Retry while the station is
     * associated, and show a distinct failure state instead of "offline". */
    bool ota_ready = false;
    for (int attempt = 0; attempt < OTA_RETRY_MAX && !ota_ready; ++attempt) {
        if (!app_wifi_prov_is_connected()) {
            set_state(APP_AS_WIFI_CONNECTING, "Waiting for Wi-Fi");
            vTaskDelay(pdMS_TO_TICKS(OTA_RETRY_DELAY_MS));
            continue;
        }
        if (app_xiaozhi_ota_query(&ota) == ESP_OK) {
            ota_ready = true;
            break;
        }
        /* A DHCP DNS server can stop answering after the initial association;
         * re-assert the public fallback before the next getaddrinfo(). */
        apply_public_dns();
        apply_activation(APP_STATUS_ACT_FAILED, NULL);
        set_state(APP_AS_ERROR, "OTA query failed");
        if (attempt + 1 < OTA_RETRY_MAX) {
            ESP_LOGW(TAG, "OTA query failed (%d/%d); retrying in %d s",
                     attempt + 1, OTA_RETRY_MAX, OTA_RETRY_DELAY_MS / 1000);
            vTaskDelay(pdMS_TO_TICKS(OTA_RETRY_DELAY_MS));
        }
    }
    if (!ota_ready) {
        ESP_LOGE(TAG, "OTA query exhausted %d retries", OTA_RETRY_MAX);
        set_state(APP_AS_ERROR, "OTA unavailable");
        vTaskDelete(NULL);
        return;
    }

    if (ota.has_activation) {
        bool bound = false;
        for (int i = 0; i < ACTIVATE_POLL_MAX && !bound; ++i) {
            vTaskDelay(pdMS_TO_TICKS(ACTIVATE_POLL_DELAY_MS));
            /* 202 pending -> NOT_FINISHED, keep polling. 200 -> bound, emitted
             * as APP_XZ_EVT_BOUND. Re-query OTA only once the binding landed:
             * a second TLS handshake per poll exhausted the socket pool
             * (ESP_ERR_HTTP_CONNECT after ~a minute of polling). */
            if (app_xiaozhi_activate_once() != ESP_OK) {
                continue;
            }
            bound = true;
            if (app_xiaozhi_ota_query(&ota) != ESP_OK || ota.has_activation) {
                ESP_LOGW(TAG, "OTA re-query after binding did not clear activation");
            }
        }
        if (!bound) {
            /* Keep the code on screen: it is only shown here, and the user may
             * still be typing it at xiaozhi.me. A reboot re-queries the server
             * (the code is stable per device until it is redeemed). */
            ESP_LOGW(TAG, "activation still pending after %d s; code kept on screen",
                     (ACTIVATE_POLL_MAX * ACTIVATE_POLL_DELAY_MS) / 1000);
            set_state(APP_AS_ACTIVATING, "Waiting for binding");
            vTaskDelete(NULL);
            return;
        }
    }

    /* P4: transport. The OTA response offers mqtt credentials and a wss URL,
     * but this deployment's wss endpoint completes the upgrade and then closes
     * every session (status 1005, reproduced from the device and from an
     * independent PC client). The mqtt credentials are accepted, so they are
     * the transport actually used; the websocket path stays as the fallback
     * for deployments that only answer over wss. */
    set_state(APP_AS_WIFI_READY, "Connecting transport");
    const bool use_mqtt = ota.has_mqtt_object && ota.mqtt.endpoint[0] != '\0';
    esp_err_t tx_err = use_mqtt ? app_xiaozhi_mqtt_connect(&ota)
                                : app_xiaozhi_ws_connect(&ota);
    if (tx_err != ESP_OK) {
        ESP_LOGE(TAG, "%s connect failed: %s", use_mqtt ? "mqtt" : "wss",
                 esp_err_to_name(tx_err));
        set_state(APP_AS_ERROR, use_mqtt ? "MQTT failed" : "WebSocket failed");
    }

    /* Audio starts when the transport reports the channel open: the server's
     * sample rate is only known then, and the codec must match it. */

    vTaskDelete(NULL);
}

void app_main(void) {
    // Shared state first: every later stage writes it and the UI subscribes.
    ESP_ERROR_CHECK(app_assistant_state_init());
    ESP_ERROR_CHECK(app_chat_log_init());
    ESP_ERROR_CHECK(app_assistant_state_subscribe(on_state_changed, NULL));

    /* api.tenclass.net's certificate is issued by RapidSSL TLS RSA CA G1, which
     * the pinned IDF default CA bundle lacks. Install the extended bundle before
     * OTA, MQTT or any other TLS client starts. */
    esp_err_t crt_err = esp_crt_bundle_set(app_crt_bundle_data, app_crt_bundle_size);
    if (crt_err != ESP_OK) {
        ESP_LOGE(TAG, "custom CA bundle install failed: %s", esp_err_to_name(crt_err));
    }

    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());
    iris_ota_support_start();

    esp_gsp_config_t config;
    if (app_status_ui_open_bundle(&config) != ESP_OK) {
        ESP_LOGE(TAG, "GSP UI bundle unavailable; Recovery RPC remains active");
        return;
    }
    /* Horizontal swipe scene navigation is enabled by default and can retain
     * input ownership across scene switches, swallowing the first tap on the
     * settings page (notably BACK after a Wi-Fi change). The app navigates
     * explicitly, so disable it. */
    config.disable_swipe = true;
    esp_gsp_esp_lcd_config_t display;
    if (app_display_init(&display) != ESP_OK) {
        ESP_LOGE(TAG, "Display unavailable; Recovery RPC remains active");
        return;
    }
    ESP_ERROR_CHECK(iris_screen_mirror_init());
    ESP_ERROR_CHECK(esp_gsp_esp_lcd_start(&config, &display, &application.ui));
    ESP_ERROR_CHECK(iris_screen_mirror_attach(application.ui));
    esp_err_t bat_err = bsp_battery_init();
    if (bat_err != ESP_OK) {
        ESP_LOGW(TAG, "battery gauge unavailable: %s", esp_err_to_name(bat_err));
    }
    app_status_ui_create(application.ui, &application.status_ui);
    set_state(APP_AS_BOOT, "Booting");
    set_wifi("Wi-Fi starting");
    /* One application callback per GSP instance: this dispatcher routes the
     * status page's CHANGE WIFI control and the picker's taps. Register before
     * any scene switch so the picker's deferred bind is never missed. */
    ESP_ERROR_CHECK(esp_gsp_on_event(application.ui, on_ui_event, NULL));
    xTaskCreate(touch_bridge_task, "touch_bridge", 4096, NULL, 5, NULL);

    // Single-slot queue: one connect attempt is in flight at a time.
    s_connect_queue = xQueueCreate(1, sizeof(wifi_connect_result_t));
    if (s_connect_queue == NULL) {
        ESP_LOGE(TAG, "Could not create connect result queue");
        return;
    }

    /* Downlink jitter buffer. The queue object itself lives in PSRAM so the
     * larger capacity does not consume the scarce internal DMA-capable heap. */
    s_play_queue = xQueueCreateWithCaps(PLAY_QUEUE_DEPTH, sizeof(audio_frame_t *),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_play_queue == NULL) {
        ESP_LOGE(TAG, "Could not create playback queue");
        return;
    }

    app_wifi_prov_config_t wifi_cfg = {
        .on_event = on_wifi_event,
        .event_ctx = NULL,
    };
    ESP_ERROR_CHECK(app_wifi_prov_init(&wifi_cfg));

    xTaskCreate(wifi_picker_task, "wifi_picker", 4096, NULL, 3, NULL);
    xTaskCreate(assistant_task, "assistant", 8192, NULL, 5, NULL);
}
