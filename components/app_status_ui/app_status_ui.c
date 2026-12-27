// SPDX-License-Identifier: Apache-2.0

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

#include "app_chat_log.h"

// The scene-qualified bind IDs are only declared when this is set before the
// include; in a multi-scene bundle the plain GSP_BIND_* names are #undef'd at
// the end of the generated header.
#define GSP_BUNDLE_ENABLE_RAW_IDS 1
#include "bundle_gsp.h"
#include "ui_bundle.h"
#include "app_status_ui.h"

static const char *TAG = "app_status_ui";

/* Embedded by app_status_ui/CMakeLists.txt. The UI may keep borrowing these
 * bytes for its whole lifetime, so they live in application rodata. */
extern const uint8_t _binary_assistant_chat_font_start[];
extern const uint8_t _binary_assistant_chat_font_end[];

/* Signal bar colours: the scene is RGB565, so the runtime colour setter takes a
 * native value. The RGB888 helper converts, which keeps this file free of pixel
 * format details. */
#define BAR_ON 0x2F6B4F
#define BAR_MID 0xA4691F
#define BAR_OFF 0xD9D7CF

struct app_status_ui {
    esp_gsp_handle_t ui;
    bool mic_active;
    bool home_ready;
};

static esp_err_t set_bar(esp_gsp_handle_t ui, gsp_component_key_t key, uint32_t rgb) {
    return esp_gsp_component_set_color_rgb888(ui, key, rgb) == ESP_GSP_OK ? ESP_OK
                                                                         : ESP_FAIL;
}

/** One place owns all microphone icon layers so home/chat cannot drift out of
 *  sync. */
static void apply_mic_icons(app_status_ui_handle_t h) {
    const bool active = h->mic_active;
    const bool ready = h->home_ready;
    (void)esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_MIC_ACTIVE_VISIBLE,
                              ready && active);
    (void)esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_MIC_IDLE_VISIBLE,
                              ready && !active);
    (void)esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_MIC_DISABLED_VISIBLE,
                              !ready);
    (void)esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_CHAT_ICON_VISIBLE,
                              ready);
    (void)esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_CHAT_DISABLED_VISIBLE,
                              !ready);
    (void)esp_gsp_set_visible(h->ui,
                              GSP_ASSISTANT_STATUS_BIND_CHAT_MIC_ACTIVE_VISIBLE,
                              ready && active);
    (void)esp_gsp_set_visible(h->ui,
                              GSP_ASSISTANT_STATUS_BIND_CHAT_MIC_IDLE_VISIBLE,
                              ready && !active);
}

esp_err_t app_status_ui_open_bundle(esp_gsp_config_t *out_config) {
    if (!out_config) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ui_bundle_open(out_config);
    if (err != ESP_OK) {
        return err;
    }
    /* Runtime chat text can contain any Chinese the server sends. The baked
     * GSP font packs cover only the authored corpus; let FreeType rasterize
     * every other glyph from this static fallback. */
    out_config->ttf = _binary_assistant_chat_font_start;
    out_config->ttf_size = (size_t)(_binary_assistant_chat_font_end -
                                    _binary_assistant_chat_font_start);
    return ESP_OK;
}

esp_err_t app_status_ui_create(esp_gsp_handle_t ui, app_status_ui_handle_t *out) {
    if (!ui || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    struct app_status_ui *h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->ui = ui;
    esp_gsp_err_t err = gsp_assistant_status_status_label_set_text(ui, "Booting");
    if (err != ESP_GSP_OK) {
        free(h);
        return ESP_FAIL;
    }
    *out = h;
    /* Every section ships visible so the compiler keeps its glyphs and geometry;
     * the opening page and the activation section are chosen here instead of
     * relying on the scene's `hidden` flag, which the runtime does not apply to
     * containers. */
    (void)app_status_ui_set_activation(h, APP_STATUS_ACT_OFFLINE, NULL);
    (void)app_status_ui_set_network(h, false, NULL, 0);
    (void)app_status_ui_set_battery(h, -1, false);
    (void)app_status_ui_show_page(h, APP_STATUS_PAGE_HOME);
    (void)app_status_ui_set_volume(h, 50, false);
    (void)app_status_ui_set_home_ready(h, false);
    return ESP_OK;
}

esp_err_t app_status_ui_set_status(app_status_ui_handle_t h, const char *text) {
    if (!h || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    return gsp_assistant_status_status_label_set_text(h->ui, text) == ESP_GSP_OK
               ? ESP_OK : ESP_FAIL;
}

esp_err_t app_status_ui_set_network(app_status_ui_handle_t h, bool connected,
                                    const char *ssid, unsigned bars) {
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *name = connected && ssid != NULL && ssid[0] != '\0' ? ssid : "未连接";
    const char *sub = connected ? "当前网络" : "点击选择网络";

    esp_gsp_err_t err = gsp_assistant_status_net_name_set_text(h->ui, name);
    if (err == ESP_GSP_OK) {
        err = gsp_assistant_status_net_sub_set_text(h->ui, sub);
    }
    if (err == ESP_GSP_OK) {
        err = esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_NET_ON_VISIBLE, connected);
    }
    if (err == ESP_GSP_OK) {
        err = esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_NET_OFF_VISIBLE, !connected);
    }
    if (err == ESP_GSP_OK) {
        err = esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_HOME_WIFI_ON_VISIBLE,
                                  connected);
    }
    if (err == ESP_GSP_OK) {
        err = esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_HOME_WIFI_OFF_VISIBLE,
                                  !connected);
    }

    /* Fill the bars left to right: below three bars the link is only usable for
     * short replies, so those bars are shown in the warning colour. */
    if (bars > 4) {
        bars = 4;
    }
    const uint32_t on = bars >= 3 ? BAR_ON : BAR_MID;
    const uint32_t levels[4] = {
        bars > 0 ? on : BAR_OFF,
        bars > 1 ? on : BAR_OFF,
        bars > 2 ? on : BAR_OFF,
        bars > 3 ? on : BAR_OFF,
    };
    const gsp_component_key_t keys[4] = {
        GSP_ASSISTANT_STATUS_OBJ_KEY_BAR1,
        GSP_ASSISTANT_STATUS_OBJ_KEY_BAR2,
        GSP_ASSISTANT_STATUS_OBJ_KEY_BAR3,
        GSP_ASSISTANT_STATUS_OBJ_KEY_BAR4,
    };
    esp_err_t bar_err = ESP_OK;
    for (size_t i = 0; i < 4; ++i) {
        if (set_bar(h->ui, keys[i], levels[i]) != ESP_OK) {
            bar_err = ESP_FAIL;
        }
    }

    if (err != ESP_GSP_OK || bar_err != ESP_OK) {
        ESP_LOGE(TAG, "set_network(%d) failed: 0x%X", (int)connected, (unsigned)err);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t app_status_ui_set_battery(app_status_ui_handle_t h, int percent, bool charging) {
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint16_t binds[7] = {
        GSP_ASSISTANT_STATUS_BIND_HOME_BAT_0_VISIBLE,
        GSP_ASSISTANT_STATUS_BIND_HOME_BAT_1_VISIBLE,
        GSP_ASSISTANT_STATUS_BIND_HOME_BAT_2_VISIBLE,
        GSP_ASSISTANT_STATUS_BIND_HOME_BAT_3_VISIBLE,
        GSP_ASSISTANT_STATUS_BIND_HOME_BAT_4_VISIBLE,
        GSP_ASSISTANT_STATUS_BIND_HOME_BAT_5_VISIBLE,
        GSP_ASSISTANT_STATUS_BIND_HOME_BAT_CHARGE_VISIBLE,
    };
    if (percent < 0) {
        for (size_t i = 0; i < 7; ++i) {
            (void)esp_gsp_set_visible(h->ui, binds[i], false);
        }
        return ESP_OK;
    }
    if (percent > 100) {
        percent = 100;
    }
    const int level = charging ? 6 : (percent + 9) / 20;
    for (size_t i = 0; i < 7; ++i) {
        const esp_gsp_err_t err = esp_gsp_set_visible(h->ui, binds[i], (int)i == level);
        if (err != ESP_GSP_OK) {
            ESP_LOGE(TAG, "set_battery(%d,%d) bind %u failed: 0x%X", percent, (int)charging,
                     (unsigned)i, (unsigned)err);
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

esp_err_t app_status_ui_set_activation(app_status_ui_handle_t h,
                                       app_status_activation_t state, const char *code) {
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Exactly one section is visible. The digits live in the code section, whose
     * text is set here too, so a stale code cannot leak into another state. */
    const bool show_code = state == APP_STATUS_ACT_CODE;
    const bool show_bound = state == APP_STATUS_ACT_BOUND;
    const bool show_failed = state == APP_STATUS_ACT_FAILED;
    const bool show_offline = state == APP_STATUS_ACT_OFFLINE;

    esp_gsp_err_t err = esp_gsp_set_visible(
        h->ui, GSP_ASSISTANT_STATUS_BIND_CODE_SECTION_VISIBLE, show_code);
    if (err == ESP_GSP_OK) {
        err = esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_BOUND_SECTION_VISIBLE,
                                  show_bound);
    }
    if (err == ESP_GSP_OK) {
        err = esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_FAILED_SECTION_VISIBLE,
                                  show_failed);
    }
    if (err == ESP_GSP_OK) {
        err = esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_OFFLINE_SECTION_VISIBLE,
                                  show_offline);
    }
    if (err == ESP_GSP_OK && show_code) {
        err = gsp_assistant_status_activation_code_set_text(
            h->ui, code != NULL && code[0] != '\0' ? code : "------");
    }
    if (err != ESP_GSP_OK) {
        ESP_LOGE(TAG, "set_activation(%d) failed: 0x%X", (int)state, (unsigned)err);
        return ESP_FAIL;
    }
    return ESP_OK;
}

bool app_status_ui_is_wifi_card_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_wifi_card(event);
}

bool app_status_ui_is_retry_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_retry(event);
}

bool app_status_ui_is_settings_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_settings(event);
}

bool app_status_ui_is_back_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_back(event);
}

bool app_status_ui_is_mic_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_mic(event);
}

esp_err_t app_status_ui_show_page(app_status_ui_handle_t h, app_status_page_t page) {
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Both pages are full-screen containers whose visibility is a bind, so the
     * render task applies them in order rather than the caller switching
     * scenes. Showing one hides the other. */
    const bool settings = page == APP_STATUS_PAGE_SETTINGS;
    const bool chat = page == APP_STATUS_PAGE_CHAT;
    const esp_gsp_err_t home = esp_gsp_set_visible(
        h->ui, GSP_ASSISTANT_STATUS_BIND_HOME_PAGE_VISIBLE, !settings && !chat);
    const esp_gsp_err_t config = esp_gsp_set_visible(
        h->ui, GSP_ASSISTANT_STATUS_BIND_SETTINGS_PAGE_VISIBLE, settings);
    const esp_gsp_err_t transcript = esp_gsp_set_visible(
        h->ui, GSP_ASSISTANT_STATUS_BIND_CHAT_PAGE_VISIBLE, chat);
    if (home != ESP_GSP_OK || config != ESP_GSP_OK || transcript != ESP_GSP_OK) {
        ESP_LOGE(TAG, "show_page(%d) failed: 0x%X/0x%X/0x%X", (int)page, (unsigned)home,
                 (unsigned)config, (unsigned)transcript);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "show_page(%d) applied", (int)page);
    if (chat) {
        (void)app_status_ui_set_chat_messages(h);
    }
    return ESP_OK;
}

/* The built-in message_list lays out incoming (agent, left) and outgoing
 * (user, right) bubbles itself; these callbacks publish the borrowed text view
 * from the chat log. They run on the render task, where the log is read-only
 * (the MQTT task owns writes under its own lock). */
static uint32_t chat_message_count(void *user_ctx) {
    (void)user_ctx;
    return (uint32_t)app_chat_log_count();
}

static bool chat_message_get(void *user_ctx, uint32_t index,
                             esp_gsp_message_t *out) {
    (void)user_ctx;
    const app_chat_entry_t *entry = app_chat_log_get(index);
    if (entry == NULL || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->id = index + 1;
    out->revision = 1;
    out->direction = entry->speaker == APP_CHAT_USER
                         ? ESP_GSP_MESSAGE_OUTGOING
                         : ESP_GSP_MESSAGE_INCOMING;
    out->text = entry->text;
    return true;
}

/* The scene's chat_row template keeps the speaker label outside the bubble.
 * message_list owns bubble geometry and message text; this callback selects the
 * side's label while the other label is left empty. */
static gsp_err_t chat_message_decorate(esp_gsp_handle_t gsp, esp_gsp_row_t row,
                                       const esp_gsp_message_t *message,
                                       void *user_ctx) {
    (void)user_ctx;
    if (message == NULL) {
        return GSP_ERR_INVALID_ARG;
    }
    const bool outgoing = message->direction == ESP_GSP_MESSAGE_OUTGOING;
    gsp_err_t err = gsp_assistant_status_chat_row_row_set_who_in_text(
        gsp, row, outgoing ? "" : "小智");
    if (err != GSP_OK) {
        return err;
    }
    return gsp_assistant_status_chat_row_row_set_who_out_text(
        gsp, row, outgoing ? "我" : "");
}

esp_err_t app_status_ui_set_chat_messages(app_status_ui_handle_t h) {
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Bind once the scene owns the list. Re-binding every refresh would leak
     * list slots; the WiFi picker learned this the hard way. The source is
     * static because GSP copies it on bind; callbacks borrow chat-log views. */
    static esp_gsp_list_t chat_list = ESP_GSP_LIST_NONE;
    if (chat_list == ESP_GSP_LIST_NONE) {
        static const esp_gsp_message_source_t source = {
            .struct_size = sizeof(source),
            .count = chat_message_count,
            .get = chat_message_get,
            .decorate = chat_message_decorate,
            .user_ctx = NULL,
            .flags = 0,
        };
        chat_list = esp_gsp_message_list_bind_component(
            h->ui, GSP_ASSISTANT_STATUS_OBJ_KEY_CHAT_LIST, &source);
        if (chat_list == ESP_GSP_LIST_NONE) {
            return ESP_FAIL;
        }
    }
    const size_t total = app_chat_log_count();
    (void)esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_CHAT_EMPTY_VISIBLE,
                               total == 0);
    const esp_err_t err = esp_gsp_message_list_changed(h->ui, chat_list, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "chat message list update failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    return ESP_OK;
}

bool app_status_ui_is_chat_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_chat(event);
}

bool app_status_ui_is_chat_back_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_chat_back(event);
}

bool app_status_ui_is_chat_mic_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_chat_mic(event);
}

esp_err_t app_status_ui_set_chat_mic_active(app_status_ui_handle_t h, bool active) {
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    h->mic_active = active;
    apply_mic_icons(h);
    return ESP_OK;
}

esp_err_t app_status_ui_set_mic_active(app_status_ui_handle_t h, bool active) {
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    h->mic_active = active;
    apply_mic_icons(h);
    return ESP_OK;
}

esp_err_t app_status_ui_set_home_ready(app_status_ui_handle_t h, bool ready) {
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    h->home_ready = ready;
    apply_mic_icons(h);
    return ESP_OK;
}

esp_err_t app_status_ui_set_volume(app_status_ui_handle_t h, int volume, bool muted) {
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (volume < 0) {
        volume = 0;
    } else if (volume > 100) {
        volume = 100;
    }
    esp_gsp_err_t err = gsp_assistant_status_volume_slider_set_value(h->ui, volume);
    if (err == ESP_GSP_OK) {
        err = esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_VOL_ICON_ON_VISIBLE, !muted);
    }
    if (err == ESP_GSP_OK) {
        err = esp_gsp_set_visible(h->ui, GSP_ASSISTANT_STATUS_BIND_VOL_ICON_MUTE_VISIBLE, muted);
    }
    if (err == ESP_GSP_OK) {
        char text[16];
        if (muted) {
            snprintf(text, sizeof(text), "已静音");
        } else {
            snprintf(text, sizeof(text), "%d%%", volume);
        }
        err = gsp_assistant_status_vol_value_set_text(h->ui, text);
    }
    if (err != ESP_GSP_OK) {
        ESP_LOGE(TAG, "set_volume(%d,%d) failed: 0x%X", volume, (int)muted, (unsigned)err);
        return ESP_FAIL;
    }
    return ESP_OK;
}

bool app_status_ui_is_volume_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_volume(event);
}

bool app_status_ui_is_volume_mute_event(const esp_gsp_event_t *event) {
    return event != NULL && event->type == ESP_GSP_EVENT_CALL &&
           gsp_assistant_status_event_is_on_volume_mute(event);
}

void app_status_ui_destroy(app_status_ui_handle_t *h) {
    if (h && *h) {
        free(*h);
        *h = NULL;
    }
}
