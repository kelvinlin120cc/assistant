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
 *
 *  @param opus_rate Opus sample rate for this session. The cloud service may
 *                   pick a rate other than the requested one (it answers the
 *                   hello with e.g. 24000), so this is not a compile-time
 *                   constant. 0 selects the 16000 Hz default.
 *
 *  Requires CONFIG_CODEC_ES8311_SUPPORT=y. The hardware rate must be an integer
 *  multiple of @p opus_rate (48 kHz / 24 kHz = 2 is fine). Call once per session
 *  from a task. */
esp_err_t app_audio_bridge_init(uint32_t opus_rate);

/** Capture one frame and return the encoded Opus bytes.
 *
 *  Microphone -> mono -> resample to the session rate -> Opus (60 ms).
 *  Blocking; call from a task. @p out_len receives the encoded size. */
esp_err_t app_audio_bridge_capture_opus(uint8_t *out, size_t capacity, size_t *out_len);

/** Decode and play one Opus frame: Opus -> mono -> hardware rate -> stereo.
 *  Blocking (~one frame); call from a task, never from a GSP callback. */
esp_err_t app_audio_bridge_play_opus(const uint8_t *data, size_t len);

/** Run the local loopback once: capture a frame and immediately play it back.
 *  Used by the hardware self-test; conversation code uses the two calls above. */
esp_err_t app_audio_bridge_loopback_once(void);

/** Copy the latest latency/throughput stats (thread-safe snapshot). */
esp_err_t app_audio_bridge_get_stats(app_audio_bridge_stats_t *out);

/** Release all owned handles. Idempotent. */
void app_audio_bridge_deinit(void);

#ifdef __cplusplus
}
#endif
