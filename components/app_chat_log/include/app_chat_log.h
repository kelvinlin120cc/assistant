// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Who produced one transcript entry. */
typedef enum {
    APP_CHAT_USER = 0,  /**< Text recognised from the user's speech (stt). */
    APP_CHAT_AGENT,     /**< One sentence spoken by the agent (tts sentence_start). */
} app_chat_speaker_t;

#define APP_CHAT_TEXT_MAX 384  /**< bytes including NUL; long TTS sentences need more than 95 bytes. */
#define APP_CHAT_MAX_ENTRIES 12 /**< oldest entries are dropped when full. */

typedef struct {
    app_chat_speaker_t speaker;
    char text[APP_CHAT_TEXT_MAX];
} app_chat_entry_t;

/** Create the lock and clear the transcript. Call once at startup. */
esp_err_t app_chat_log_init(void);

/** Append one message. Safe from any task; copies the text.
 *
 *  UTF-8 is copied verbatim and truncated at a character boundary when needed,
 *  so a Chinese sentence never ends in a broken byte sequence. */
esp_err_t app_chat_log_append(app_chat_speaker_t speaker, const char *text, size_t len);

/** Number of entries currently held, oldest first. */
size_t app_chat_log_count(void);

/** Read entry @p index without copying. The pointer stays valid until the next
 *  append; callers that need to keep it must copy. */
const app_chat_entry_t *app_chat_log_get(size_t index);

/** Remove all entries, e.g. when the conversation is restarted. */
void app_chat_log_clear(void);

#ifdef __cplusplus
}
#endif
