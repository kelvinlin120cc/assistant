// SPDX-License-Identifier: Apache-2.0

#include "app_chat_log.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static app_chat_entry_t s_entries[APP_CHAT_MAX_ENTRIES];
static size_t s_count;
static SemaphoreHandle_t s_lock;

esp_err_t app_chat_log_init(void) {
    if (s_lock != NULL) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_count = 0;
    return ESP_OK;
}

void app_chat_log_clear(void) {
    if (s_lock == NULL) {
        return;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_count = 0;
        xSemaphoreGive(s_lock);
    }
}

esp_err_t app_chat_log_append(app_chat_speaker_t speaker, const char *text, size_t len) {
    if (s_lock == NULL || text == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Keep the copy at a UTF-8 character boundary. The last copied byte is at
     * keep-1, so a lead byte at keep would already be outside the buffer and
     * must not be copied. */
    size_t keep = len;
    if (keep > APP_CHAT_TEXT_MAX - 1) {
        keep = APP_CHAT_TEXT_MAX - 1;
        while (keep > 0 && ((unsigned char)text[keep - 1] & 0xC0) == 0x80) {
            --keep;
        }
    }

    if (xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_count == APP_CHAT_MAX_ENTRIES) {
        memmove(&s_entries[0], &s_entries[1],
                (APP_CHAT_MAX_ENTRIES - 1) * sizeof(s_entries[0]));
        --s_count;
    }
    app_chat_entry_t *slot = &s_entries[s_count++];
    slot->speaker = speaker;
    memcpy(slot->text, text, keep);
    slot->text[keep] = '\0';
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

size_t app_chat_log_count(void) {
    if (s_lock == NULL) {
        return 0;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return 0;
    }
    const size_t n = s_count;
    xSemaphoreGive(s_lock);
    return n;
}

const app_chat_entry_t *app_chat_log_get(size_t index) {
    if (s_lock == NULL || index >= APP_CHAT_MAX_ENTRIES) {
        return NULL;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return NULL;
    }
    const app_chat_entry_t *entry = index < s_count ? &s_entries[index] : NULL;
    xSemaphoreGive(s_lock);
    return entry;
}
