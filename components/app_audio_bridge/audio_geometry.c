// SPDX-License-Identifier: Apache-2.0
//
// Pure audio geometry for the loopback path.
//
// The Opus codec and the sample-rate converters ship as prebuilt static
// libraries for xtensa/riscv only, so they cannot run in a host test. What can
// be verified host-side — and what most often goes wrong — is the arithmetic
// around them: how many samples a 60 ms frame holds at each rate, how many
// bytes a codec_dev read/write must move, and whether the up/down conversion
// pair is exactly rate-neutral. Those values are defined here once and shared
// by the firmware and the host test.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_audio_geometry.h"

bool app_audio_geometry_for(bridge_format_t *out, uint32_t hw_rate, uint16_t hw_bits,
                            uint8_t hw_channels, uint32_t opus_rate, uint16_t frame_ms) {
    if (!out || hw_rate == 0 || opus_rate == 0 || frame_ms == 0 || hw_channels == 0 ||
        (hw_bits != 8 && hw_bits != 16 && hw_bits != 24 && hw_bits != 32)) {
        return false;
    }
    // Integer frame windows only: a fractional sample count would silently drift.
    if ((hw_rate * frame_ms) % 1000 != 0 || (opus_rate * frame_ms) % 1000 != 0) {
        return false;
    }
    // The down-conversion must land exactly on one Opus frame, otherwise every
    // encode call would feed a partial or oversized buffer.
    if (hw_rate % opus_rate != 0) {
        return false;
    }

    out->hw_rate = hw_rate;
    out->hw_bits = hw_bits;
    out->hw_channels = hw_channels;
    out->opus_rate = opus_rate;
    out->frame_ms = frame_ms;

    out->hw_samples_per_ch = (hw_rate * frame_ms) / 1000;
    out->opus_samples = (opus_rate * frame_ms) / 1000;
    out->bytes_per_sample = hw_bits / 8;

    const uint32_t bps = (uint32_t)out->bytes_per_sample;
    out->hw_block_bytes = out->hw_samples_per_ch * hw_channels * bps;
    out->hw_mono_bytes = out->hw_samples_per_ch * bps;
    out->opus_mono_bytes = out->opus_samples * 2;  // Opus path is always 16-bit.
    out->down_factor = hw_rate / opus_rate;
    return true;
}
