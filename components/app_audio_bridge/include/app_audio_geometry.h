// SPDX-License-Identifier: Apache-2.0
// Pure audio geometry shared by firmware and host tests. No ESP-IDF types.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Derived sizes for one loopback frame. All byte counts are for a single frame. */
typedef struct {
    uint32_t hw_rate;             /**< Hardware sample rate, e.g. 48000. */
    uint16_t hw_bits;             /**< Hardware bits per sample, e.g. 16. */
    uint8_t hw_channels;          /**< Hardware channel count, e.g. 2. */
    uint32_t opus_rate;           /**< Opus sample rate, e.g. 16000. */
    uint16_t frame_ms;            /**< Frame duration in milliseconds, e.g. 60. */

    uint32_t hw_samples_per_ch;   /**< Samples per channel in one frame. */
    uint32_t opus_samples;        /**< Samples per Opus frame (mono). */
    uint32_t bytes_per_sample;    /**< Bytes per hardware sample. */
    uint32_t hw_block_bytes;      /**< Bytes for a full interleaved hardware block. */
    uint32_t hw_mono_bytes;       /**< Bytes for the downmixed mono hardware frame. */
    uint32_t opus_mono_bytes;     /**< Bytes for the Opus-side 16-bit mono frame. */
    uint32_t down_factor;         /**< hw_rate / opus_rate; must be integral. */
} bridge_format_t;

/** Fill out with the frame geometry for the given formats.
 *
 *  Returns false when the parameters cannot describe a whole number of samples
 *  per frame or when the hardware rate is not an integer multiple of the Opus
 *  rate — both would make the conversion drift instead of staying frame-exact.
 */
bool app_audio_geometry_for(bridge_format_t *out, uint32_t hw_rate, uint16_t hw_bits,
                            uint8_t hw_channels, uint32_t opus_rate, uint16_t frame_ms);

#ifdef __cplusplus
}
#endif
