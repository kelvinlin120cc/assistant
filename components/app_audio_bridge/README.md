# app_audio_bridge

Local audio loopback for step-one validation (P5). No cloud semantics.

## Pipeline (one 60 ms frame per call)
```
mic ES8311 48k/16b/2ch
  -> ch_cvt 2ch->1ch (48k mono)
  -> rate_cvt 48k->16k (mono)
  -> Opus encode 16k/mono/60ms (960 samples)
  -> Opus decode back to 16k/mono PCM
  -> rate_cvt 16k->48k (mono)
  -> ch_cvt 1ch->2ch (48k stereo)
  -> speaker ES8311
```
Formats come from `bsp/audio.h` (48 kHz/16-bit/2ch) and v2.6.0
`audio_params` (16 kHz/mono/60 ms). Latency is measured with `esp_timer`
across the whole frame via `esp_timer_get_time()`.

## Dependencies
- `esp_codec_dev` 1.6.2 (BSP ES8311), `esp_audio_codec` 2.5.0 (Opus enc/dec,
  direct `esp_opus_enc_*` / `esp_opus_dec_*` API), `esp_audio_effects` 1.3.0
  (`esp_ae_ch_cvt`, `esp_ae_rate_cvt`).

## Config
Requires `CONFIG_CODEC_ES8311_SUPPORT=y` in sdkconfig; P5 is skipped with a
clear log if the codec handles cannot be created.

## Ownership
Single static context owns codec handles, effect handles, Opus handles and
PSRAM buffers. All buffers are instance-owned (no large task-stack arrays).
`app_main()` is the only caller; stats are guarded by a mutex.
