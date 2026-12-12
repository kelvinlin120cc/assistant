// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Local audio loopback status/stats for step-one validation (P5). */
typedef struct {
    uint32_t frames_encoded;     /**< Opus frames successfully encoded. */
    uint32_t frames_decoded;     /**< Opus frames successfully decoded. */
    uint32_t opus_bytes_total;   /**< Total encoded Opus payload bytes. */
    int32_t  latency_ms_last;    /**< End-to-end latency of the last frame, ms. */
    int32_t  latency_ms_max;     /**< Maximum observed latency, ms. */
} app_audio_bridge_stats_t;

/** Initialize BSP ES8311 codec, resamplers and Opus encoder/decoder.
 *  Requires CONFIG_CODEC_ES8311_SUPPORT=y. Call once from app_main. */
esp_err_t app_audio_bridge_init(void);

/** Run the local loopback once: mic(48k/16b/2ch) -> mono 16k -> Opus 60ms
 *  -> decode -> 48k stereo -> speaker. Blocking per frame; call from a task. */
esp_err_t app_audio_bridge_loopback_once(void);

/** Copy the latest latency/throughput stats (thread-safe snapshot). */
esp_err_t app_audio_bridge_get_stats(app_audio_bridge_stats_t *out);

/** Release all owned handles. Idempotent. */
void app_audio_bridge_deinit(void);

#ifdef __cplusplus
}
#endif
