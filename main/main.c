// SPDX-License-Identifier: Apache-2.0
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "app_audio_bridge.h"
#include "app_config.h"
#include "app_display.h"
#include "app_status_ui.h"
#include "app_wifi_prov.h"
#include "app_wifi_ui.h"
#include "app_xiaozhi_client.h"
#include "esp_iris.h"
#include "esp_log.h"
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
#define ACTIVATE_POLL_MAX 10
#define ACTIVATE_POLL_DELAY_MS 3000

/** How often the on-device picker re-reads the AP scan while it is showing.
 *  The config AP rescans every 10 s, so polling faster only burns CPU. */
#define AP_REFRESH_PERIOD_MS 5000

/** One on-device connect attempt, handed from the render task to a worker and
 *  then back to the assistant task through s_connect_queue. The queue owns one
 *  slot, so a second attempt while one is in flight is refused rather than
 *  queued. */
typedef struct {
    esp_err_t result;
    char ssid[33];
    char password[65];   /**< Wiped with mbedtls_platform_zeroize() after use. */
} wifi_connect_result_t;

static QueueHandle_t s_connect_queue;
static volatile bool s_connect_in_flight;
/** True once the station got an IP at least once this boot. Gates the
 *  automatic return to the picker: a network that worked and then dropped
 *  should not yank the assistant off the screen. */
static bool s_ever_connected;
/** Set by the render-task ready callback, consumed by a normal task. Picker
 *  setters must not run from a GSP callback: the same burst from the render
 *  task wedged the board once already (see app_wifi_ui.c's tap_queue note). */
static volatile bool s_portal_hint_pending;

static void set_status(const char *s) {
    if (application.status_ui) {
        app_status_ui_set_status(application.status_ui, s);
    }
    ESP_LOGI(TAG, "STATUS: %s", s);
}

static void on_wifi_ui_event(const app_wifi_ui_event_data_t *event, void *ctx);

/* --- Wi-Fi picker --------------------------------------------------------- */

static void show_status_scene(void);
static void show_status_scene(void) {
    // The picker handle is kept alive on purpose: esp-gsp has no list unbind,
    // so the binding belongs to the UI instance and outlives this navigation.
    // Re-creating it per visit was what exhausted the List quota, and freeing
    // it would leave the framework calling into freed memory.
    application.wifi_picker_active = false;
    esp_gsp_goto_scene(application.ui, SCENE_ASSISTANT_STATUS,
                       ESP_GSP_FADE_THROUGH_BLACK);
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
    snprintf(hint, sizeof(hint), "Or join %s and open 192.168.4.1", ssid);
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
                       ESP_GSP_FADE_THROUGH_BLACK);
}

/** Re-read the scan snapshot into the picker. Cheap: reads the AP's cached
 *  results, never triggers a scan. */
static void refresh_ap_list(void) {
    if (application.wifi_ui == NULL || application.wifi_picker_failed) {
        return;
    }
    app_wifi_prov_ap_t aps[APP_WIFI_PROV_AP_LIST_MAX];
    const size_t count = app_wifi_prov_get_ap_list(aps, APP_WIFI_PROV_AP_LIST_MAX);
    app_wifi_ui_set_list_hint(application.wifi_ui,
                              count == 0 ? "Scanning..." : "");
    app_wifi_ui_set_ap_list(application.wifi_ui, aps, count);
}

static void wifi_picker_task(void *arg) {
    (void)arg;
    for (;;) {
        if (s_portal_hint_pending) {
            s_portal_hint_pending = false;
            update_portal_hint();
        }
        refresh_ap_list();
        vTaskDelay(pdMS_TO_TICKS(AP_REFRESH_PERIOD_MS));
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
            // Open networks skip the password page and go straight to connect.
            if (!event->needs_password) {
                ESP_LOGI(TAG, "Open network selected; connecting");
            } else {
                return;
            }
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
            s_connect_in_flight = true;
            if (xTaskCreate(wifi_connect_task, "wifi_connect", 6144, job, 4,
                            NULL) != pdPASS) {
                ESP_LOGE(TAG, "Could not start connect worker");
                s_connect_in_flight = false;
                mbedtls_platform_zeroize(job->password, sizeof(job->password));
                free(job);
                return;
            }
            app_wifi_ui_set_list_hint(application.wifi_ui, "Connecting...");
            break;
        }
        case APP_WIFI_UI_EVENT_RESCAN:
            refresh_ap_list();
            break;
        default:
            break;
    }
}

/** Drain connect results. Runs on the assistant task, never on the render
 *  task, because app_wifi_ui_* setters are not safe from a GSP callback. */
static void poll_connect_results(void) {
    if (s_connect_queue == NULL) {
        return;
    }
    wifi_connect_result_t done;
    if (xQueueReceive(s_connect_queue, &done, 0) != pdTRUE) {
        return;
    }
    s_connect_in_flight = false;
    if (done.result == ESP_OK) {
        ESP_LOGI(TAG, "Credentials accepted; starting station");
        // ConnectToWifi() leaves the station disconnected by design; this is
        // what actually makes the connection persist across reboots.
        app_wifi_prov_start();
    } else {
        ESP_LOGW(TAG, "Connect rejected: %s", esp_err_to_name(done.result));
        if (application.wifi_ui != NULL) {
            // Report first, then re-read the list: refresh_ap_list() rewrites
            // the hint, so the error text must be the last word on that line.
            refresh_ap_list();
            app_wifi_ui_show_result(application.wifi_ui, false,
                                    "Wrong password or out of range");
        }
    }
}

/* --- XiaoZhi client ------------------------------------------------------- */

static void on_xiaozhi_event(app_xiaozhi_event_t event,
                             const char *data, size_t len, void *ctx) {
    (void)ctx;
    switch (event) {
        case APP_XZ_EVT_ACTIVATION_CODE:
            if (data && len == 6) {
                char code[7];
                snprintf(code, sizeof(code), "%.*s", (int)len, data);
                if (application.status_ui) {
                    app_status_ui_set_code(application.status_ui, code);
                }
                set_status("Waiting for binding");
                ESP_LOGI(TAG, "ACTIVATION CODE: %s", code);
            }
            break;
        case APP_XZ_EVT_BOUND:
            set_status("Bound");
            break;
        case APP_XZ_EVT_TRANSPORT_MQTT:
            set_status("MQTT path (WS skipped)");
            break;
        case APP_XZ_EVT_WS_CONNECTED:
            set_status("WebSocket connected");
            break;
        case APP_XZ_EVT_WS_HELLO_TIMEOUT:
            set_status("Hello timeout");
            break;
        case APP_XZ_EVT_OTA_FAIL:
            set_status("OTA failed");
            break;
        default:
            break;
    }
}

static void on_wifi_event(app_wifi_prov_event_t event, const char *data, void *ctx) {
    (void)data;
    (void)ctx;
    switch (event) {
        case APP_WIFI_PROV_CONFIG_ENTER:
            // No saved network: the device is its own AP. Offer the on-device
            // picker, and keep the phone portal as the documented fallback.
            set_status("Provisioning - pick a network here");
            show_wifi_scene();
            break;
        case APP_WIFI_PROV_CONNECTING:
            set_status("Connecting to Wi-Fi");
            break;
        case APP_WIFI_PROV_CONNECTED:
            s_ever_connected = true;
            set_status("Wi-Fi connected");
            break;
        case APP_WIFI_PROV_DISCONNECTED:
            set_status("Wi-Fi disconnected");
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

static void audio_loopback_task(void *arg) {
    (void)arg;
    set_status("Audio loopback running");
    for (;;) {
        esp_err_t err = app_audio_bridge_loopback_once();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "loopback frame failed: %s", esp_err_to_name(err));
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

static void assistant_task(void *arg) {
    (void)arg;
    set_status("Starting");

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
            set_status("Waiting for Wi-Fi");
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
        set_status("Client init failed");
        vTaskDelete(NULL);
        return;
    }
    char client_id[37];
    app_xiaozhi_get_client_id(client_id, sizeof(client_id));
    ESP_LOGI(TAG, "Client-Id: %s", client_id);

    /* P3: OTA query -> activation loop -> refreshed OTA config. */
    app_xiaozhi_ota_t ota;
    set_status("Querying OTA");
    if (app_xiaozhi_ota_query(&ota) != ESP_OK) {
        set_status("OTA query failed");
        vTaskDelete(NULL);
        return;
    }

    if (ota.has_activation) {
        for (int i = 0; i < ACTIVATE_POLL_MAX; ++i) {
            vTaskDelay(pdMS_TO_TICKS(ACTIVATE_POLL_DELAY_MS));
            if (app_xiaozhi_activate_once() != ESP_OK) {
                continue;
            }
            /* 202 pending -> poll again; 200 bound emits APP_XZ_EVT_BOUND.
             * Re-query OTA after each poll to refresh connection settings. */
            app_xiaozhi_ota_query(&ota);
            if (!ota.has_activation) {
                break;
            }
        }
    }

    /* P4: WebSocket hello handshake (skipped if OTA prefers MQTT). */
    set_status("Connecting WebSocket");
    esp_err_t ws_err = app_xiaozhi_ws_connect(&ota);
    if (ws_err == ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "MQTT path selected by server; WS handshake skipped this step");
    } else if (ws_err != ESP_OK) {
        ESP_LOGE(TAG, "wss handshake failed: %s", esp_err_to_name(ws_err));
    }

    /* P5: local audio loopback regardless of cloud result (validates the chain). */
    if (app_audio_bridge_init() == ESP_OK) {
        xTaskCreate(audio_loopback_task, "audio_lb", 6144, NULL, 5, NULL);
    } else {
        set_status("Audio init failed");
    }

    vTaskDelete(NULL);
}

void app_main(void) {
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());
    iris_ota_support_start();

    esp_gsp_config_t config;
    if (app_status_ui_open_bundle(&config) != ESP_OK) {
        ESP_LOGE(TAG, "GSP UI bundle unavailable; Recovery RPC remains active");
        return;
    }
    esp_gsp_esp_lcd_config_t display;
    if (app_display_init(&display) != ESP_OK) {
        ESP_LOGE(TAG, "Display unavailable; Recovery RPC remains active");
        return;
    }
    ESP_ERROR_CHECK(iris_screen_mirror_init());
    ESP_ERROR_CHECK(esp_gsp_esp_lcd_start(&config, &display, &application.ui));
    ESP_ERROR_CHECK(iris_screen_mirror_attach(application.ui));
    app_status_ui_create(application.ui, &application.status_ui);
    set_status("Booting");

    // Single-slot queue: one connect attempt is in flight at a time.
    s_connect_queue = xQueueCreate(1, sizeof(wifi_connect_result_t));
    if (s_connect_queue == NULL) {
        ESP_LOGE(TAG, "Could not create connect result queue");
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
