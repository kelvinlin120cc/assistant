/* Host-side unit test for app_audio_geometry.
 *
 * The Opus codec and sample-rate converters are prebuilt xtensa/riscv static
 * libraries, so they cannot run here. This test instead pins down the frame
 * arithmetic around them, which is where silent drift bugs live: a wrong
 * sample count or byte length shows up as periodic clicks on hardware but is
 * invisible in a log.
 */
#include <stdio.h>
#include <string.h>

#include "app_audio_geometry.h"

static int g_checks;
static int g_failures;

#define CHECK(cond, fmt, ...)                                            \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(cond)) {                                                   \
            ++g_failures;                                                \
            printf("  FAIL %s:%d  " fmt "\n", __FILE__, __LINE__,        \
                   ##__VA_ARGS__);                                       \
        }                                                                \
    } while (0)

/* The exact production path: BSP 48 kHz/16-bit/stereo -> Opus 16 kHz mono 60 ms. */
static void case_production_path(void) {
    printf("[case 1] production path 48k/16bit/2ch -> 16k/mono/60ms\n");
    bridge_format_t f;
    CHECK(app_audio_geometry_for(&f, 48000, 16, 2, 16000, 60), "geometry accepted");

    CHECK(f.hw_samples_per_ch == 2880, "48 kHz * 60 ms = 2880 samples/ch (got %u)",
          f.hw_samples_per_ch);
    CHECK(f.opus_samples == 960, "16 kHz * 60 ms = 960 samples (got %u)",
          f.opus_samples);
    CHECK(f.bytes_per_sample == 2, "16-bit is 2 bytes/sample");
    CHECK(f.hw_block_bytes == 11520, "stereo block = 2880*2*2 = 11520 B (got %u)",
          f.hw_block_bytes);
    CHECK(f.hw_mono_bytes == 5760, "mono block = 2880*2 = 5760 B (got %u)",
          f.hw_mono_bytes);
    CHECK(f.opus_mono_bytes == 1920, "opus frame = 960*2 = 1920 B (got %u)",
          f.opus_mono_bytes);
    CHECK(f.down_factor == 3, "48k/16k down-conversion factor is 3 (got %u)",
          f.down_factor);
}

/* Opus frame sizes for the durations the protocol allows. */
static void case_frame_durations(void) {
    printf("[case 2] opus frame size per duration at 16 kHz\n");
    struct {
        uint16_t ms;
        uint32_t samples;
    } cases[] = {
        {10, 160}, {20, 320}, {40, 640}, {60, 960}, {80, 1280}, {120, 1920},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        bridge_format_t f;
        bool ok = app_audio_geometry_for(&f, 48000, 16, 2, 16000, cases[i].ms);
        CHECK(ok, "%u ms geometry accepted", cases[i].ms);
        if (ok) {
            CHECK(f.opus_samples == cases[i].samples,
                  "%u ms -> %u samples (got %u)", cases[i].ms, cases[i].samples,
                  f.opus_samples);
            // The hardware block must convert to exactly one Opus frame.
            CHECK(f.hw_samples_per_ch == cases[i].samples * 3,
                  "%u ms hardware samples are 3x the opus frame", cases[i].ms);
        }
    }
}

/* The up/down pair must be rate-neutral: what goes down comes back whole. */
static void case_round_trip_neutral(void) {
    printf("[case 3] 48k->16k->48k is sample-neutral\n");
    bridge_format_t f;
    CHECK(app_audio_geometry_for(&f, 48000, 16, 2, 16000, 60), "geometry accepted");

    const uint32_t down = f.hw_samples_per_ch / f.down_factor;
    CHECK(down == f.opus_samples, "down-converted samples equal the opus frame");

    const uint32_t up = f.opus_samples * f.down_factor;
    CHECK(up == f.hw_samples_per_ch,
          "up-conversion restores the original sample count (%u vs %u)", up,
          f.hw_samples_per_ch);

    // A full loop must not accumulate drift across frames.
    uint32_t total_hw = 0, total_opus = 0;
    for (int frame = 0; frame < 100; ++frame) {
        total_hw += f.hw_samples_per_ch;
        total_opus += f.opus_samples;
    }
    CHECK(total_hw == total_opus * f.down_factor,
          "100 frames stay drift-free (%u vs %u)", total_hw,
          total_opus * f.down_factor);
}

/* Invalid combinations must be rejected instead of truncated silently. */
static void case_rejects_invalid(void) {
    printf("[case 4] invalid combinations rejected\n");
    bridge_format_t f;

    CHECK(!app_audio_geometry_for(NULL, 48000, 16, 2, 16000, 60), "NULL out rejected");
    CHECK(!app_audio_geometry_for(&f, 0, 16, 2, 16000, 60), "zero hw rate rejected");
    CHECK(!app_audio_geometry_for(&f, 48000, 16, 0, 16000, 60),
          "zero channels rejected");
    CHECK(!app_audio_geometry_for(&f, 48000, 16, 2, 0, 60), "zero opus rate rejected");
    CHECK(!app_audio_geometry_for(&f, 48000, 16, 2, 16000, 0), "zero frame rejected");
    CHECK(!app_audio_geometry_for(&f, 48000, 12, 2, 16000, 60),
          "12-bit sample width rejected");
    CHECK(!app_audio_geometry_for(&f, 44100, 16, 2, 16000, 60),
          "44100 is not an integer multiple of 16000: rejected");
    CHECK(!app_audio_geometry_for(&f, 48000, 16, 2, 22050, 60),
          "22050 does not divide 48000: rejected");
    // A duration whose sample count is genuinely fractional at the hardware
    // rate: 44100 Hz * 1 ms = 44.1 samples, which cannot form a whole frame.
    CHECK(!app_audio_geometry_for(&f, 44100, 16, 2, 44100, 1),
          "44100 Hz * 1 ms is fractional: rejected");
    // 22050 Hz * 1 ms = 22.05 samples: also fractional.
    CHECK(!app_audio_geometry_for(&f, 22050, 16, 1, 22050, 1),
          "22050 Hz * 1 ms is fractional: rejected");
}

/* Alternative hardware rates that still divide cleanly should be accepted. */
static void case_alternative_rates(void) {
    printf("[case 5] alternative integer-multiple rates\n");
    bridge_format_t f;

    CHECK(app_audio_geometry_for(&f, 32000, 16, 1, 16000, 60), "32k mono accepted");
    CHECK(f.down_factor == 2, "32k/16k factor is 2 (got %u)", f.down_factor);
    CHECK(f.hw_samples_per_ch == 1920, "32k*60ms = 1920 samples (got %u)",
          f.hw_samples_per_ch);

    CHECK(app_audio_geometry_for(&f, 16000, 16, 1, 16000, 60), "16k passthrough accepted");
    CHECK(f.down_factor == 1, "16k/16k factor is 1");

    CHECK(app_audio_geometry_for(&f, 96000, 24, 2, 16000, 60), "96k/24-bit accepted");
    CHECK(f.down_factor == 6, "96k/16k factor is 6");
    CHECK(f.bytes_per_sample == 3, "24-bit is 3 bytes/sample");
    CHECK(f.hw_block_bytes == 5760 * 2 * 3, "24-bit stereo block size (%u)",
          f.hw_block_bytes);
}

int main(void) {
    printf("app_audio_geometry host tests\n");
    printf("================================\n");
    case_production_path();
    case_frame_durations();
    case_round_trip_neutral();
    case_rejects_invalid();
    case_alternative_rates();
    printf("================================\n");
    printf("checks=%d failures=%d -> %s\n", g_checks, g_failures,
           g_failures == 0 ? "PASS" : "FAIL");
    return g_failures == 0 ? 0 : 1;
}
