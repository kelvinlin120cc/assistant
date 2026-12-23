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
 *  The two directions run at different rates on this service: the uplink is
 *  encoded at the rate the hello requests (16 kHz) while the downlink follows
 *  the server's chosen rate (e.g. 24 kHz). Encoding a 24 kHz 60 ms frame
 *  crashes inside the Opus CELT encoder, so they cannot share one rate.
 *
 *  @param encode_rate Rate for the microphone -> Opus path. 0 selects 16 kHz.
 *  @param play_rate   Rate of the Opus frames the server sends; the decoder is
 *                     configured for it and resampled to the hardware rate.
 *                     0 reuses @p encode_rate.
 *
 *  Both rates must divide or be divided by the 48 kHz hardware rate so the
 *  conversion stays frame-exact. Requires CONFIG_CODEC_ES8311_SUPPORT=y. Call
 *  once per session from a task. */
esp_err_t app_audio_bridge_init(uint32_t encode_rate, uint32_t play_rate);

/** Capture one frame and return the encoded Opus bytes.
 *
 *  Microphone -> mono -> resample to the session rate -> Opus (60 ms).
 *  Blocking; call from a task. @p out_len receives the encoded size. */
esp_err_t app_audio_bridge_capture_opus(uint8_t *out, size_t capacity, size_t *out_len);

/** Peak absolute PCM amplitude (0..32768) of the last captured frame.
 *  Used to suppress silent utterances before the server runs ASR on them. */
uint16_t app_audio_bridge_capture_peak(void);

/** Decode and play one Opus frame: Opus -> mono -> hardware rate -> stereo.
 *  Blocking (~one frame); call from a task, never from a GSP callback. */
esp_err_t app_audio_bridge_play_opus(const uint8_t *data, size_t len);

/** Run the local loopback once: capture a frame and immediately play it back.
 *  Used by the hardware self-test; conversation code uses the two calls above. */
esp_err_t app_audio_bridge_loopback_once(void);

/** Encode one synthetic frame with the configured encoder.
 *
 *  Isolates the encoder from the microphone and the transport: it feeds a known
 *  PCM pattern straight to esp_opus_enc_process(). Call after
 *  app_audio_bridge_init(); a failure here means the fault is in the codec, not
 *  in capture. */
esp_err_t app_audio_bridge_selftest_encode(void);

/** Run every plausible codec configuration with synthetic PCM and log the
 *  result of each: rate (8/16/24 kHz), frame duration (20/60 ms) and the VOIP /
 *  AUDIO application modes. Records the configuration in NVS before each
 *  attempt, so a reset identifies the one that killed the firmware.
 *
 *  Needs no microphone, transport or task plumbing. */
esp_err_t app_audio_bridge_probe_matrix(void);

/** Encode synthetic frames through the libopus entry points exported by the
 *  codec library, bypassing the wrapper that faults on this target. Records its
 *  own cursor in NVS under a separate generation. */
esp_err_t app_audio_bridge_probe_libopus(void);

/** Copy the latest latency/throughput stats (thread-safe snapshot). */
esp_err_t app_audio_bridge_get_stats(app_audio_bridge_stats_t *out);

/** Set the speaker output volume, 0 (mute) .. 100 (max). Values outside the
 *  range are clamped. The codec keeps the setting until the next reboot. */
esp_err_t app_audio_bridge_set_volume(int volume);

/** Current speaker output volume, 0..100. */
int app_audio_bridge_get_volume(void);

/** Mute or unmute the speaker output without changing the volume setting.
 *  Requires an initialized codec; returns ESP_ERR_INVALID_STATE otherwise. */
esp_err_t app_audio_bridge_set_mute(bool mute);

/** Release all owned handles. Idempotent. */
void app_audio_bridge_deinit(void);

#ifdef __cplusplus
}
#endif
