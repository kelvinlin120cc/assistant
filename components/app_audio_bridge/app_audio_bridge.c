// SPDX-License-Identifier: Apache-2.0

#include <stdio.h>
#include <math.h>
#include <string.h>

#include "bsp/audio.h"
#include "esp_audio_types.h"
#include "esp_ae_ch_cvt.h"
#include "esp_ae_rate_cvt.h"
#include "esp_audio_enc.h"
#include "esp_audio_dec.h"
#include "esp_opus_enc.h"
#include "esp_opus_dec.h"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "app_audio_bridge.h"
#include "app_audio_geometry.h"

static const char *TAG = "app_audio_bridge";

/* BSP hardware format: 48 kHz / 16-bit / 2ch (bsp/audio.h). */
#define HW_RATE       BSP_AUDIO_DEFAULT_SAMPLE_RATE   /* 48000 */
#define HW_BITS       BSP_AUDIO_DEFAULT_BITS_PER_SAMPLE /* 16 */
#define HW_CHANNELS   BSP_AUDIO_DEFAULT_CHANNELS       /* 2 */

/* Opus uplink format: 16 kHz / mono / 60 ms (v2.6.0 audio_params). */
#define OPUS_RATE_DEFAULT 16000U
#define OPUS_CHANNELS 1
/** Maximum size of one Opus *frame* (RFC 6716).
 *
 *  A 60 ms packet is not one frame: the encoder assembles it with
 *  encode_multiframe_packet() from FRAME_MS/20 sub-frames, and each of those can
 *  reach the per-frame maximum. A 1275-byte buffer passed the encoder's size
 *  check (it compares against the single-frame size, 775) and was then written
 *  past: the retained core dump shows a store fault inside
 *  celt_encode_with_ec with 1275 in a register. Reserve the whole packet. */
#define OPUS_MAX_FRAME_BYTES 1275U
#define OPUS_FRAMES_PER_PACKET (ENCODE_FRAME_MS / 20U)
#define OPUS_MAX_PACKET_BYTES (OPUS_MAX_FRAME_BYTES * OPUS_FRAMES_PER_PACKET)
/* Frame durations.
 *
 * The uplink uses 20 ms because this build's Opus encoder faults inside its
 * 60 ms path: the retained core dump shows a store access fault in
 * celt_encode_with_ec reached through encode_multiframe_packet, at both 16 kHz
 * and 24 kHz, whatever output buffer size it is given. 20 ms is a native Opus
 * duration and stays on the single-frame path.
 *
 * The downlink keeps the server's 60 ms frames, which is what its hello
 * advertises and what the decoder is configured for. */
#define ENCODE_FRAME_MS 20U
#define PLAY_FRAME_MS   60U

/* Frame geometry is derived by app_audio_geometry, which has a host test that
 * pins the exact values (960 samples, 11520-byte stereo block, factor 3). The
 * macros below name only the slots the loopback indexes by role. */
static bridge_format_t s_fmt;
#define OPUS_SAMPLES   (s_fmt.opus_samples)       /* 960 */
#define HW_SAMPLES     (s_fmt.hw_samples_per_ch)  /* 2880 per channel */
#define IO_CHUNK_BYTES (s_fmt.hw_block_bytes)     /* 11520 */

typedef struct {
    esp_codec_dev_handle_t mic;
    esp_codec_dev_handle_t spk;
    esp_ae_ch_cvt_handle_t ch_2to1;
    esp_ae_ch_cvt_handle_t ch_1to2;
    esp_ae_rate_cvt_handle_t rate_down;   /* 48k -> 16k, mono */
    esp_ae_rate_cvt_handle_t rate_up;     /* 16k -> 48k, mono */
    void *opus_enc;
    void *opus_dec;
    app_audio_bridge_stats_t stats;
    SemaphoreHandle_t stats_lock;
    bool initialized;
    /** Counts microphone read failures so the loopback can report them
     *  periodically instead of on every 5 ms iteration. */
    uint32_t read_failures;
    /** Peak absolute PCM amplitude of the most recent captured frame. */
    uint16_t last_capture_peak;
    /** Downlink frames decoded since init; used to bound the diagnostics. */
    uint32_t play_frames;
    /** Opus sample rate of the microphone -> uplink path. */
    uint32_t opus_rate;
    /** Opus sample rate of the downlink path (the server's choice). */
    uint32_t play_rate;
    /** Samples per 60 ms downlink frame at play_rate. */
    uint32_t play_samples;
    /** Samples per downlink frame at the hardware rate (play_samples scaled by
     *  HW_RATE/play_rate). The playback buffers are sized from this, not from
     *  the uplink block, because the two directions use different frame
     *  durations: encoding 20 ms, playback the server's 60 ms. */
    uint32_t play_hw_samples;

    uint8_t *hw_in;        /* IO_CHUNK_BYTES */
    uint8_t *mono48k;      /* HW_SAMPLES * 2 */
    uint8_t *mono16k;      /* OPUS_SAMPLES * 2 */
    uint8_t *opus_buf;     /* opus out frame size */
    /** Bytes actually available in opus_buf. The encoder refuses a frame that
     *  does not fit, and 60 ms at 16 kHz needs up to OPUS_MAX_FRAME_BYTES. */
    uint32_t opus_out_capacity;
    uint8_t *decoded16k;   /* OPUS_SAMPLES * 2 */
    uint8_t *mono48k_back; /* HW_SAMPLES * 2 */
    uint8_t *stereo_out;   /* IO_CHUNK_BYTES */
} bridge_t;

static bridge_t s_bridge;

static esp_err_t codec_ret(int ret, const char *op) {
    if (ret == ESP_CODEC_DEV_OK) {
        return ESP_OK;
    }
    ESP_LOGE(TAG, "%s failed (codec err=%d)", op, ret);
    return ESP_FAIL;
}

esp_err_t app_audio_bridge_init(uint32_t encode_rate, uint32_t play_rate) {
    if (s_bridge.initialized) {
        return ESP_OK;
    }
    memset(&s_bridge, 0, sizeof(s_bridge));
    /* Set the rates AFTER the reset: assigning them before memset() cleared
     * them, and the geometry check then saw opus=0. */
    s_bridge.opus_rate = (encode_rate == 0) ? OPUS_RATE_DEFAULT : encode_rate;
    s_bridge.play_rate = (play_rate == 0) ? s_bridge.opus_rate : play_rate;
    s_bridge.play_samples = s_bridge.play_rate * PLAY_FRAME_MS / 1000;
    s_bridge.play_hw_samples = HW_RATE * PLAY_FRAME_MS / 1000;
    if (s_bridge.play_samples == 0 || (HW_RATE % s_bridge.play_rate) != 0) {
        ESP_LOGE(TAG, "playback rate %u does not divide the hardware rate %u",
                 (unsigned)s_bridge.play_rate, (unsigned)HW_RATE);
        return ESP_ERR_INVALID_ARG;
    }
    if (!app_audio_geometry_for(&s_fmt, HW_RATE, HW_BITS, HW_CHANNELS, s_bridge.opus_rate,
                                ENCODE_FRAME_MS)) {
        ESP_LOGE(TAG, "unsupported audio geometry: hw=%u/%ubit/%uch opus=%u/%ums",
                 (unsigned)HW_RATE, (unsigned)HW_BITS, (unsigned)HW_CHANNELS,
                 (unsigned)s_bridge.opus_rate, (unsigned)ENCODE_FRAME_MS);
        return ESP_ERR_INVALID_ARG;
    }
    s_bridge.stats_lock = xSemaphoreCreateMutex();
    if (!s_bridge.stats_lock) {
        return ESP_ERR_NO_MEM;
    }

    s_bridge.mic = bsp_audio_codec_microphone_init();
    s_bridge.spk = bsp_audio_codec_speaker_init();
    if (!s_bridge.mic || !s_bridge.spk) {
        ESP_LOGE(TAG, "ES8311 codec init failed; check CONFIG_CODEC_ES8311_SUPPORT=y");
        return ESP_FAIL;
    }

    esp_codec_dev_sample_info_t info = {
        .sample_rate = HW_RATE, .bits_per_sample = HW_BITS,
        .channel = HW_CHANNELS, .channel_mask = 0,
    };
    esp_err_t err = codec_ret(esp_codec_dev_open(s_bridge.mic, &info), "open mic");
    if (err != ESP_OK) return err;
    err = codec_ret(esp_codec_dev_open(s_bridge.spk, &info), "open spk");
    if (err != ESP_OK) return err;
    codec_ret(esp_codec_dev_set_in_gain(s_bridge.mic, 30.0f), "mic gain");
    codec_ret(esp_codec_dev_set_out_vol(s_bridge.spk, 50), "spk vol");

    esp_ae_ch_cvt_cfg_t ch21 = {
        .sample_rate = HW_RATE, .bits_per_sample = HW_BITS,
        .src_ch = 2, .dest_ch = 1, .weight = NULL, .weight_len = 0,
    };
    esp_ae_ch_cvt_cfg_t ch12 = {
        .sample_rate = HW_RATE, .bits_per_sample = HW_BITS,
        .src_ch = 1, .dest_ch = 2, .weight = NULL, .weight_len = 0,
    };
    if (esp_ae_ch_cvt_open(&ch21, &s_bridge.ch_2to1) != ESP_AE_ERR_OK ||
        esp_ae_ch_cvt_open(&ch12, &s_bridge.ch_1to2) != ESP_AE_ERR_OK) {
        return ESP_FAIL;
    }

    esp_ae_rate_cvt_cfg_t down = {
        .src_rate = HW_RATE, .dest_rate = s_bridge.opus_rate,
        .channel = 1, .bits_per_sample = 16, .complexity = 1,
        .perf_type = ESP_AE_RATE_CVT_PERF_TYPE_SPEED,
    };
    esp_ae_rate_cvt_cfg_t up = {
        .src_rate = s_bridge.play_rate, .dest_rate = HW_RATE,
        .channel = 1, .bits_per_sample = 16, .complexity = 1,
        .perf_type = ESP_AE_RATE_CVT_PERF_TYPE_SPEED,
    };
    if (esp_ae_rate_cvt_open(&down, &s_bridge.rate_down) != ESP_AE_ERR_OK ||
        esp_ae_rate_cvt_open(&up, &s_bridge.rate_up) != ESP_AE_ERR_OK) {
        return ESP_FAIL;
    }

    esp_opus_enc_config_t enc_cfg = ESP_OPUS_ENC_CONFIG_DEFAULT();
    enc_cfg.sample_rate = (int)s_bridge.opus_rate;
    enc_cfg.channel = ESP_AUDIO_MONO;
    enc_cfg.bits_per_sample = ESP_AUDIO_BIT16;
    enc_cfg.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_20_MS;
    enc_cfg.application_mode = ESP_OPUS_ENC_APPLICATION_VOIP;
    if (esp_opus_enc_open(&enc_cfg, sizeof(enc_cfg), &s_bridge.opus_enc) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "opus encoder open failed");
        return ESP_FAIL;
    }

    esp_opus_dec_cfg_t dec_cfg = ESP_OPUS_DEC_CONFIG_DEFAULT();
    dec_cfg.sample_rate = (int)s_bridge.play_rate;
    dec_cfg.channel = ESP_AUDIO_MONO;
    dec_cfg.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_60_MS;
    if (esp_opus_dec_open(&dec_cfg, sizeof(dec_cfg), &s_bridge.opus_dec) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "opus decoder open failed");
        return ESP_FAIL;
    }

    int in_size = 0, out_size = 0;
    esp_opus_enc_get_frame_size(s_bridge.opus_enc, &in_size, &out_size);
    ESP_LOGI(TAG, "opus frame: in=%d out=%d; expected in=%d", in_size, out_size,
             OPUS_SAMPLES * 2);

    s_bridge.hw_in = heap_caps_malloc(IO_CHUNK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_bridge.mono48k = heap_caps_malloc(HW_SAMPLES * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_bridge.mono16k = heap_caps_malloc(OPUS_SAMPLES * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    /* Reserve a whole 60 ms packet, not one sub-frame: the encoder's own size
     * check only covers the latter. */
    s_bridge.opus_out_capacity = (out_size > 0 && (uint32_t)out_size > OPUS_MAX_PACKET_BYTES)
                                     ? (uint32_t)out_size
                                     : OPUS_MAX_PACKET_BYTES;
    s_bridge.opus_buf = heap_caps_malloc(s_bridge.opus_out_capacity,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_bridge.decoded16k = heap_caps_malloc(s_bridge.play_samples * 2,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_bridge.mono48k_back = heap_caps_malloc(s_bridge.play_hw_samples * 2,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    /* Shared by both directions: the capture path writes IO_CHUNK_BYTES (20 ms
     * stereo), the playback path writes play_hw_samples * stereo, which is
     * larger. Size for the larger one. */
    const size_t capture_out_bytes = IO_CHUNK_BYTES;
    const size_t playback_out_bytes =
        (size_t)s_bridge.play_hw_samples * HW_CHANNELS * (HW_BITS / 8);
    s_bridge.stereo_out = heap_caps_malloc(
        capture_out_bytes > playback_out_bytes ? capture_out_bytes : playback_out_bytes,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_bridge.hw_in || !s_bridge.mono48k || !s_bridge.mono16k ||
        !s_bridge.opus_buf || !s_bridge.decoded16k ||
        !s_bridge.mono48k_back || !s_bridge.stereo_out) {
        ESP_LOGE(TAG, "buffer allocation failed");
        return ESP_ERR_NO_MEM;
    }

    s_bridge.initialized = true;
    ESP_LOGI(TAG, "bridge ready: HW=%d/%dbit/%dch -> up %u/mono/%dms, down %u/mono/%dms",
             HW_RATE, HW_BITS, HW_CHANNELS, (unsigned)s_bridge.opus_rate, ENCODE_FRAME_MS,
             (unsigned)s_bridge.play_rate, PLAY_FRAME_MS);
    return ESP_OK;
}

/** One capture path: microphone -> mono -> Opus. The encoded frame is left in
 *  s_bridge.opus_buf and its size is returned through @p out_len. */
esp_err_t app_audio_bridge_capture_opus(uint8_t *out, size_t capacity, size_t *out_len) {
    if (!s_bridge.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (out == NULL || out_len == NULL || capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const int64_t t0 = esp_timer_get_time();

    /* 1) Microphone: 48 kHz / 16-bit / stereo, one 60 ms block.
     *
     * esp_codec_dev_read() returns ESP_CODEC_DEV_OK (0) on success, not a byte
     * count -- the I2S data layer reports the count through its own out
     * parameter and discards it. Comparing the result with IO_CHUNK_BYTES made
     * every successful read look like "read 0 bytes", which is why this whole
     * path reported failure while the microphone was working. */
    int ret = esp_codec_dev_read(s_bridge.mic, s_bridge.hw_in, IO_CHUNK_BYTES);
    
    if (ret != ESP_CODEC_DEV_OK) {
        if ((s_bridge.read_failures % 83u) == 0u) {
            ESP_LOGE(TAG, "codec read failed: %d, n=%lu", ret,
                     (unsigned long)s_bridge.read_failures);
        }
        ++s_bridge.read_failures;
        return ESP_FAIL;
    }

    /* 2) Stereo -> mono at 48 kHz. */
    ret = esp_ae_ch_cvt_process(s_bridge.ch_2to1, HW_SAMPLES, s_bridge.hw_in, s_bridge.mono48k);
    
    if (ret != ESP_AE_ERR_OK) {
        ESP_LOGE(TAG, "ch_cvt 2->1 failed: %d", ret);
        return ESP_FAIL;
    }

    /* 3) Hardware rate -> Opus rate, mono. Per-channel sample counts. */
    uint32_t out_samples = OPUS_SAMPLES;
    ret = esp_ae_rate_cvt_process(s_bridge.rate_down, s_bridge.mono48k, HW_SAMPLES,
                                  s_bridge.mono16k, &out_samples);
    
    if (ret != ESP_AE_ERR_OK || out_samples == 0) {
        ESP_LOGE(TAG, "rate_cvt hw->opus failed: %d out=%u", ret, (unsigned)out_samples);
        return ESP_FAIL;
    }

    uint16_t peak = 0;
    const int16_t *pcm = (const int16_t *)s_bridge.mono16k;
    for (uint32_t i = 0; i < out_samples; ++i) {
        const int32_t v = pcm[i];
        const uint16_t a = (uint16_t)(v < 0 ? -v : v);
        if (a > peak) {
            peak = a;
        }
    }
    s_bridge.last_capture_peak = peak;

    /* 4) Opus encode. */
    esp_audio_enc_in_frame_t in_frame = {
        .buffer = s_bridge.mono16k,
        .len = (uint32_t)(out_samples * 2),
    };
    esp_audio_enc_out_frame_t out_frame = {
        .buffer = s_bridge.opus_buf,
        .len = s_bridge.opus_out_capacity,
        .encoded_bytes = 0,
        .pts = 0,
    };
    ret = esp_opus_enc_process(s_bridge.opus_enc, &in_frame, &out_frame);
    
    if (ret != ESP_AUDIO_ERR_OK || out_frame.encoded_bytes == 0) {
        ESP_LOGE(TAG, "opus encode failed: %d", ret);
        return ESP_FAIL;
    }

    const size_t produced = out_frame.encoded_bytes;
    if (produced > capacity) {
        ESP_LOGE(TAG, "capture output buffer too small (%u > %u)", (unsigned)produced,
                 (unsigned)capacity);
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(out, s_bridge.opus_buf, produced);
    *out_len = produced;

    xSemaphoreTake(s_bridge.stats_lock, portMAX_DELAY);
    s_bridge.stats.frames_encoded++;
    s_bridge.stats.opus_bytes_total += produced;
    xSemaphoreGive(s_bridge.stats_lock);
    ESP_LOGD(TAG, "capture %u bytes in %lldus", (unsigned)produced,
             (long long)(esp_timer_get_time() - t0));
    return ESP_OK;
}

uint16_t app_audio_bridge_capture_peak(void) {
    return s_bridge.last_capture_peak;
}

/** Downlink path: Opus -> mono -> hardware rate -> stereo -> speaker. */
esp_err_t app_audio_bridge_play_opus(const uint8_t *data, size_t len) {
    if (!s_bridge.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (data == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const int64_t t0 = esp_timer_get_time();

    esp_audio_dec_in_raw_t raw = {
        .buffer = (uint8_t *)data,
        .len = (uint32_t)len,
        .consumed = 0,
        .frame_recover = ESP_AUDIO_DEC_RECOVERY_NONE,
    };
    esp_audio_dec_out_frame_t dec_frame = {
        .buffer = s_bridge.decoded16k,
        .len = s_bridge.play_samples * 2,
        .needed_size = 0,
        .decoded_size = 0,
    };
    esp_audio_dec_info_t dec_info;
    memset(&dec_info, 0, sizeof(dec_info));
    int ret = esp_opus_dec_decode(s_bridge.opus_dec, &raw, &dec_frame, &dec_info);
    if (ret != ESP_AUDIO_ERR_OK || dec_frame.decoded_size == 0) {
        ESP_LOGE(TAG, "opus decode failed: %d decoded=%u", ret,
                 (unsigned)dec_frame.decoded_size);
        return ESP_FAIL;
    }

    /* Resample exactly what the decoder produced. Feeding the fixed 60 ms frame
     * size instead played stale bytes from the previous packet whenever a packet
     * was shorter, which is heard as noise between words. */
    const uint32_t decoded_samples = (uint32_t)(dec_frame.decoded_size / sizeof(int16_t));
    if (decoded_samples == 0 || decoded_samples > s_bridge.play_samples) {
        ESP_LOGE(TAG, "unexpected decoded size %u samples", (unsigned)decoded_samples);
        return ESP_FAIL;
    }
    /* Diagnostic: the first frames of a reply report what the decoder really
     * produced, so a frame-duration or rate mismatch is visible in the log
     * instead of only being heard as noise. */
    if (s_bridge.play_frames < 3 || (s_bridge.play_frames % 500) == 0) {
        int32_t peak = 0;
        int64_t energy = 0;
        const int16_t *pcm = (const int16_t *)s_bridge.decoded16k;
        for (uint32_t i = 0; i < decoded_samples; ++i) {
            const int32_t v = pcm[i];
            energy += (int64_t)v * v;
            const int32_t a = v < 0 ? -v : v;
            if (a > peak) {
                peak = a;
            }
        }
        const int32_t rms = (int32_t)sqrt((double)energy / (double)decoded_samples);
        ESP_LOGI(TAG,
                 "rx frame %u: bytes=%u samples=%u info(rate=%d ch=%d frame_size=%d) peak=%d rms=%d",
                 (unsigned)s_bridge.play_frames, (unsigned)dec_frame.decoded_size,
                 (unsigned)decoded_samples, (int)dec_info.sample_rate,
                 (int)dec_info.channel, (int)dec_info.frame_size, (int)peak, (int)rms);
    }
    ++s_bridge.play_frames;

    const uint32_t expect_hw =
        (uint32_t)((uint64_t)decoded_samples * HW_RATE / s_bridge.play_rate);
    uint32_t back_samples = expect_hw;
    ret = esp_ae_rate_cvt_process(s_bridge.rate_up, s_bridge.decoded16k,
                                  decoded_samples, s_bridge.mono48k_back,
                                  &back_samples);
    if (ret != ESP_AE_ERR_OK || back_samples == 0) {
        ESP_LOGE(TAG, "rate_cvt opus->hw failed: %d out=%u", ret, (unsigned)back_samples);
        return ESP_FAIL;
    }
    ret = esp_ae_ch_cvt_process(s_bridge.ch_1to2, back_samples, s_bridge.mono48k_back,
                                s_bridge.stereo_out);
    if (ret != ESP_AE_ERR_OK) {
        ESP_LOGE(TAG, "ch_cvt 1->2 failed: %d", ret);
        return ESP_FAIL;
    }
    ret = esp_codec_dev_write(s_bridge.spk, s_bridge.stereo_out,
                              back_samples * HW_CHANNELS * (HW_BITS / 8));
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "codec write failed: %d", ret);
        return ESP_FAIL;
    }

    xSemaphoreTake(s_bridge.stats_lock, portMAX_DELAY);
    s_bridge.stats.frames_decoded++;
    s_bridge.stats.latency_ms_last = (int32_t)((esp_timer_get_time() - t0) / 1000);
    if (s_bridge.stats.latency_ms_last > s_bridge.stats.latency_ms_max) {
        s_bridge.stats.latency_ms_max = s_bridge.stats.latency_ms_last;
    }
    xSemaphoreGive(s_bridge.stats_lock);
    return ESP_OK;
}

/** Encode one synthetic frame, bypassing the microphone and the transport. */
esp_err_t app_audio_bridge_selftest_encode(void) {
    if (!s_bridge.initialized || s_bridge.opus_enc == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Two blocks of PCM live in PSRAM: they are only touched by this call. */
    const uint32_t samples = OPUS_SAMPLES;
    const size_t pcm_bytes = samples * sizeof(int16_t);
    int16_t *pcm = heap_caps_malloc(pcm_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *out = heap_caps_malloc(OPUS_MAX_PACKET_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (pcm == NULL || out == NULL) {
        heap_caps_free(pcm);
        heap_caps_free(out);
        return ESP_ERR_NO_MEM;
    }
    for (uint32_t i = 0; i < samples; ++i) {
        /* A quiet triangle wave: real samples, no silence shortcut. */
        const int32_t phase = (int32_t)(i % 40);
        pcm[i] = (int16_t)((phase < 20 ? phase : 40 - phase) * 100 - 2000);
    }
    esp_audio_enc_in_frame_t in_frame = {
        .buffer = (uint8_t *)pcm,
        .len = (uint32_t)pcm_bytes,
    };
    esp_audio_enc_out_frame_t out_frame = {
        .buffer = out,
        .len = OPUS_MAX_PACKET_BYTES,
        .encoded_bytes = 0,
        .pts = 0,
    };
    const int ret = esp_opus_enc_process(s_bridge.opus_enc, &in_frame, &out_frame);
    ESP_LOGI(TAG, "encoder selftest: ret=%d in=%u out=%u samples=%u", ret,
             (unsigned)in_frame.len, (unsigned)out_frame.encoded_bytes,
             (unsigned)samples);
    heap_caps_free(pcm);
    heap_caps_free(out);
    return (ret == ESP_AUDIO_ERR_OK && out_frame.encoded_bytes > 0) ? ESP_OK : ESP_FAIL;
}

/** Record which probe configuration is about to run.
 *
 *  The point of the probe is that some configurations kill the firmware, and a
 *  reset takes the log ring with it. Writing the label before the attempt means
 *  the next boot can say what was running when the device died. */
static void probe_mark(const char *label) {
    nvs_handle_t handle;
    if (nvs_open("assist_dbg", NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    if (nvs_set_str(handle, "probe", label) == ESP_OK) {
        (void)nvs_commit(handle);
    }
    nvs_close(handle);
}

typedef struct {
    uint32_t rate;
    esp_opus_enc_frame_duration_t frame;  /**< Enum, not milliseconds. */
    int application;
    const char *label;
} probe_cfg_t;

/** Cursor generation. Increment whenever the library or the configuration list
 *  changes, so the matrix restarts instead of resuming a stale position. */
#define PROBE_GENERATION 6

/** Try every codec configuration this application could plausibly use and log
 *  each result, so a crash can be pinned to one of them.
 *
 *  Synthetic PCM only: no microphone, no transport, no task plumbing. */
esp_err_t app_audio_bridge_probe_matrix(void) {
    /* The vendor's own test uses AUDIO mode, so that runs first: if it works,
     * the fault is in the VOIP/hybrid path this application chose. */
    static const probe_cfg_t cfgs[] = {
        {16000, ESP_OPUS_ENC_FRAME_DURATION_20_MS, ESP_OPUS_ENC_APPLICATION_AUDIO,
         "16k/20/AUDIO"},
        {16000, ESP_OPUS_ENC_FRAME_DURATION_20_MS, ESP_OPUS_ENC_APPLICATION_VOIP,
         "16k/20/VOIP"},
        {16000, ESP_OPUS_ENC_FRAME_DURATION_60_MS, ESP_OPUS_ENC_APPLICATION_AUDIO,
         "16k/60/AUDIO"},
        {8000, ESP_OPUS_ENC_FRAME_DURATION_20_MS, ESP_OPUS_ENC_APPLICATION_VOIP,
         "8k/20/VOIP"},
        {24000, ESP_OPUS_ENC_FRAME_DURATION_20_MS, ESP_OPUS_ENC_APPLICATION_AUDIO,
         "24k/20/AUDIO"},
    };
    const int total = (int)(sizeof(cfgs) / sizeof(cfgs[0]));
    int start = 0;
    nvs_handle_t reader;
    if (nvs_open("assist_dbg", NVS_READWRITE, &reader) == ESP_OK) {
        int32_t generation = 0;
        int32_t saved = 0;
        /* Bump PROBE_GENERATION when the library or the list changes, otherwise
         * a cursor left behind by the previous build skips the configurations
         * that still need testing. */
        const bool fresh = nvs_get_i32(reader, "probe_gen", &generation) != ESP_OK ||
                           generation != PROBE_GENERATION;
        if (fresh) {
            (void)nvs_set_i32(reader, "probe_gen", PROBE_GENERATION);
            (void)nvs_set_i32(reader, "probe_idx", 0);
            (void)nvs_commit(reader);
        } else if (nvs_get_i32(reader, "probe_idx", &saved) == ESP_OK && saved >= 0 &&
                   saved < total) {
            start = (int)saved;
        }
        nvs_close(reader);
    }
    ESP_LOGI(TAG, "probe matrix from index %d of %d", start, total);
    for (int i = start; i < total; ++i) {
        const probe_cfg_t *c = &cfgs[i];
        /* Advance the cursor before the attempt: a crash here must not trap the
         * device in a reboot loop on the same configuration. */
        nvs_handle_t cursor;
        if (nvs_open("assist_dbg", NVS_READWRITE, &cursor) == ESP_OK) {
            (void)nvs_set_i32(cursor, "probe_idx", i + 1);
            (void)nvs_commit(cursor);
            nvs_close(cursor);
        }
        probe_mark(c->label);
        const uint32_t samples = c->rate * (c->frame == ESP_OPUS_ENC_FRAME_DURATION_60_MS
                                                ? 60U
                                                : 20U) /
                                1000U;
        ESP_LOGI(TAG, "probe %s: open (samples=%u)", c->label, (unsigned)samples);

        esp_opus_enc_config_t cfg = ESP_OPUS_ENC_CONFIG_DEFAULT();
        cfg.sample_rate = (int)c->rate;
        cfg.channel = ESP_AUDIO_MONO;
        cfg.bits_per_sample = ESP_AUDIO_BIT16;
        cfg.bitrate = 90000;
        cfg.frame_duration = c->frame;
        cfg.application_mode = c->application;
        void *enc = NULL;
        esp_audio_err_t err = esp_opus_enc_open(&cfg, sizeof(cfg), &enc);
        if (err != ESP_AUDIO_ERR_OK || enc == NULL) {
            ESP_LOGW(TAG, "probe %s: open failed (%d)", c->label, err);
            continue;
        }
        int in_size = 0, out_size = 0;
        esp_opus_enc_get_frame_size(enc, &in_size, &out_size);
        ESP_LOGI(TAG, "probe %s: opened in=%d out=%d", c->label, in_size, out_size);

        const size_t pcm_bytes = (size_t)samples * sizeof(int16_t);
        int16_t *pcm = heap_caps_malloc(pcm_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        uint8_t *out = heap_caps_malloc(OPUS_MAX_PACKET_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (pcm == NULL || out == NULL) {
            heap_caps_free(pcm);
            heap_caps_free(out);
            (void)esp_opus_enc_close(enc);
            ESP_LOGW(TAG, "probe %s: buffer allocation failed", c->label);
            continue;
        }
        for (uint32_t s = 0; s < samples; ++s) {
            const int32_t phase = (int32_t)(s % 40);
            pcm[s] = (int16_t)((phase < 20 ? phase : 40 - phase) * 100 - 2000);
        }
        esp_audio_enc_in_frame_t in_frame = {.buffer = (uint8_t *)pcm, .len = (uint32_t)pcm_bytes};
        esp_audio_enc_out_frame_t out_frame = {
            .buffer = out,
            .len = OPUS_MAX_PACKET_BYTES,
            .encoded_bytes = 0,
            .pts = 0,
        };
        const esp_audio_err_t rc = esp_opus_enc_process(enc, &in_frame, &out_frame);
        ESP_LOGI(TAG, "probe %s: encode=%d bytes=%u", c->label, rc,
                 (unsigned)out_frame.encoded_bytes);
        heap_caps_free(pcm);
        heap_caps_free(out);
        (void)esp_opus_enc_close(enc);
    }
    probe_mark("matrix done");
    ESP_LOGI(TAG, "probe matrix finished");
    return ESP_OK;
}

/* --- Direct libopus access -------------------------------------------------
 *
 * esp_audio_codec ships the Opus implementation as a prebuilt library and only
 * declares its wrapper API, but the raw libopus entry points are exported
 * symbols (verified with nm on libesp_audio_codec.a: opus_encoder_create,
 * opus_encode, opus_encoder_ctl, opus_encoder_destroy). The wrapper faults on
 * this target, so its layer is bypassed and the stable libopus ABI is declared
 * here instead. No header ships with the component. */
typedef struct OpusEncoder OpusEncoder;

#define XZ_OPUS_APPLICATION_VOIP  2048
#define XZ_OPUS_SET_BITRATE       4002
#define XZ_OPUS_SET_COMPLEXITY    4010
#define XZ_OPUS_SET_VBR           4006

extern OpusEncoder *opus_encoder_create(int32_t fs, int channels, int application,
                                        int *error);
extern int32_t opus_encode(OpusEncoder *st, const int16_t *pcm, int frame_size,
                           uint8_t *data, int32_t max_data_bytes);
extern int opus_encoder_ctl(OpusEncoder *st, int request, ...);
extern void opus_encoder_destroy(OpusEncoder *st);

/** Encode frames through libopus directly with synthetic PCM.
 *
 *  Same idea as the wrapper probe: no microphone, no transport, no tasks. */
esp_err_t app_audio_bridge_probe_libopus(void) {
    static const struct {
        uint32_t rate;
        uint16_t frame_ms;
        const char *label;
    } cfgs[] = {
        {16000, 20, "libopus 16k/20"},
        {16000, 60, "libopus 16k/60"},
        {24000, 60, "libopus 24k/60"},
    };
    const int total = (int)(sizeof(cfgs) / sizeof(cfgs[0]));
    int start = 0;
    nvs_handle_t reader;
    if (nvs_open("assist_dbg", NVS_READWRITE, &reader) == ESP_OK) {
        int32_t generation = 0;
        int32_t saved = 0;
        const bool fresh = nvs_get_i32(reader, "probe_gen", &generation) != ESP_OK || generation != 2;
        if (fresh) {
            (void)nvs_set_i32(reader, "probe_gen", 2);
            (void)nvs_set_i32(reader, "probe_idx", 0);
            (void)nvs_commit(reader);
        } else if (nvs_get_i32(reader, "probe_idx", &saved) == ESP_OK && saved >= 0 && saved < total) {
            start = (int)saved;
        }
        nvs_close(reader);
    }
    ESP_LOGI(TAG, "libopus probe from index %d of %d", start, total);

    for (int i = start; i < total; ++i) {
        const uint32_t rate = cfgs[i].rate;
        const uint32_t ms = cfgs[i].frame_ms;
        nvs_handle_t cursor;
        if (nvs_open("assist_dbg", NVS_READWRITE, &cursor) == ESP_OK) {
            (void)nvs_set_i32(cursor, "probe_idx", i + 1);
            (void)nvs_commit(cursor);
            nvs_close(cursor);
        }
        probe_mark(cfgs[i].label);

        const uint32_t samples = rate * ms / 1000U;
        ESP_LOGI(TAG, "probe %s: create (samples=%u)", cfgs[i].label, (unsigned)samples);
        int error = 0;
        OpusEncoder *enc = opus_encoder_create((int32_t)rate, 1, XZ_OPUS_APPLICATION_VOIP, &error);
        if (enc == NULL || error != 0) {
            ESP_LOGW(TAG, "probe %s: create failed (err=%d)", cfgs[i].label, error);
            continue;
        }
        (void)opus_encoder_ctl(enc, XZ_OPUS_SET_BITRATE, (int32_t)24000);
        (void)opus_encoder_ctl(enc, XZ_OPUS_SET_COMPLEXITY, 3);
        (void)opus_encoder_ctl(enc, XZ_OPUS_SET_VBR, 1);
        ESP_LOGI(TAG, "probe %s: created", cfgs[i].label);

        const size_t pcm_bytes = (size_t)samples * sizeof(int16_t);
        int16_t *pcm = heap_caps_malloc(pcm_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        uint8_t *out = heap_caps_malloc(OPUS_MAX_PACKET_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (pcm != NULL && out != NULL) {
            for (uint32_t s = 0; s < samples; ++s) {
                const int32_t phase = (int32_t)(s % 40);
                pcm[s] = (int16_t)((phase < 20 ? phase : 40 - phase) * 100 - 2000);
            }
            for (int frame = 0; frame < 3; ++frame) {
                const int32_t bytes = opus_encode(enc, pcm, (int)samples, out,
                                                  OPUS_MAX_PACKET_BYTES);
                ESP_LOGI(TAG, "probe %s: frame %d -> %d bytes", cfgs[i].label, frame,
                         (int)bytes);
            }
        } else {
            ESP_LOGW(TAG, "probe %s: buffer allocation failed", cfgs[i].label);
        }
        heap_caps_free(pcm);
        heap_caps_free(out);
        opus_encoder_destroy(enc);
    }
    probe_mark("libopus done");
    ESP_LOGI(TAG, "libopus probe finished");
    return ESP_OK;
}

esp_err_t app_audio_bridge_loopback_once(void) {    if (!s_bridge.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t len = 0;
    const esp_err_t err = app_audio_bridge_capture_opus(
        s_bridge.opus_buf, s_bridge.opus_out_capacity, &len);
    if (err != ESP_OK) {
        return err;
    }
    return app_audio_bridge_play_opus(s_bridge.opus_buf, len);
}

esp_err_t app_audio_bridge_get_stats(app_audio_bridge_stats_t *out) {
    if (!out || !s_bridge.stats_lock) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_bridge.stats_lock, portMAX_DELAY);
    *out = s_bridge.stats;
    xSemaphoreGive(s_bridge.stats_lock);
    return ESP_OK;
}

void app_audio_bridge_deinit(void) {
    if (!s_bridge.initialized) {
        return;
    }
    if (s_bridge.opus_enc) esp_opus_enc_close(s_bridge.opus_enc);
    if (s_bridge.opus_dec) esp_opus_dec_close(s_bridge.opus_dec);
    if (s_bridge.ch_2to1) esp_ae_ch_cvt_close(s_bridge.ch_2to1);
    if (s_bridge.ch_1to2) esp_ae_ch_cvt_close(s_bridge.ch_1to2);
    if (s_bridge.rate_down) esp_ae_rate_cvt_close(s_bridge.rate_down);
    if (s_bridge.rate_up) esp_ae_rate_cvt_close(s_bridge.rate_up);
    heap_caps_free(s_bridge.hw_in);
    heap_caps_free(s_bridge.mono48k);
    heap_caps_free(s_bridge.mono16k);
    heap_caps_free(s_bridge.opus_buf);
    heap_caps_free(s_bridge.decoded16k);
    heap_caps_free(s_bridge.mono48k_back);
    heap_caps_free(s_bridge.stereo_out);
    if (s_bridge.stats_lock) vSemaphoreDelete(s_bridge.stats_lock);
    memset(&s_bridge, 0, sizeof(s_bridge));
}


esp_err_t app_audio_bridge_set_volume(int volume) {
    if (!s_bridge.initialized || s_bridge.spk == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (volume < 0) {
        volume = 0;
    } else if (volume > 100) {
        volume = 100;
    }
    const int ret = esp_codec_dev_set_out_vol(s_bridge.spk, volume);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "set volume failed (codec err=%d)", ret);
        return ESP_FAIL;
    }
    return ESP_OK;
}

int app_audio_bridge_get_volume(void) {
    if (!s_bridge.initialized || s_bridge.spk == NULL) {
        return 0;
    }
    int volume = 0;
    if (esp_codec_dev_get_out_vol(s_bridge.spk, &volume) != ESP_CODEC_DEV_OK) {
        return 0;
    }
    return volume;
}

esp_err_t app_audio_bridge_set_mute(bool mute) {
    if (!s_bridge.initialized || s_bridge.spk == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    const int ret = esp_codec_dev_set_out_mute(s_bridge.spk, mute);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "set mute(%d) failed (codec err=%d)", (int)mute, ret);
        return ESP_FAIL;
    }
    return ESP_OK;
}
