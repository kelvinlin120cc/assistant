# app_status_ui

Compiled GSP screens for the voice assistant: home, settings, activation, the
Wi-Fi picker hand-off and the live chat transcript. The composition root owns
these pages and switches between them; this component owns the scene, the
status text and the chat list rows.

## Dependencies

- `esp-gsp` 1.5.1, scene compiled by `mosaico_gsp_add_ui_bundle`.
- `app_chat_log` for the chat transcript; the list binder reads it on the
  render task while the MQTT task owns writes under its own lock.
- FreeType (`gsp_enable_freetype()`) with the static
  `ui/fonts/NotoSansSC-Regular-dynamic.ttf` embedded in application rodata.
  Runtime chat text can contain any Chinese character, so the compiled glyph
  packs are backed by this fallback; the fallback must remain valid until
  `esp_gsp_stop()`. `ui_apps` is only 1 MB and keeps the compiled bundle.

## Public interface

`include/app_status_ui.h` exposes `create()`, `show_page()`, status/Wi-Fi/code
setters, activation and mic state setters, and the GSP event predicates used
by the composition root.

Calls that touch GSP objects must run on the UI/render task; the composition
root owns the `esp_gsp_handle_t`. `app_status_ui_open_bundle()` is passed the
`esp_gsp_config_t` filled by the bundle and adds the embedded fallback font
before `esp_gsp_esp_lcd_start()` consumes it.

`chat_row` is a compiled list template whose authored text contains the
common-character corpus. `gspc` 0.6.1 bakes glyphs into that template from its
static text, not from a runtime-bound charset declaration; FreeType covers the
characters outside the corpus.
