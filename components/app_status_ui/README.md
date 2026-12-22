# app_status_ui

Compiled GSP screens for the voice assistant: home, settings, activation, the
Wi-Fi picker hand-off and the live chat transcript. The composition root owns
these pages and switches between them; this component owns the scene, the
status text and the chat transcript.

## Dependencies

- `esp-gsp` 1.12.1, scenes compiled into one deployable bundle by the
  application's `mosaico_gsp_add_ui_bundle_scenes` helper.
- `app_chat_log` for the chat transcript; the `message_list` source reads it
  on the render task while the MQTT task owns writes under its own lock.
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

`chat_list` is a `message_list` using the scene's `chat_row` template: the
speaker label sits outside the bubble on the same side as its text, and the
outgoing/incoming bubble colors differ. `message_list` sets the bubble geometry
and message text; the source's `decorate` callback fills the two label slots.
The template's dynamic bubble ranges must match the list configuration
(`bubble_x` 0..393, `bubble_w` 31..320, `bubble_h` 21..125), and `message_text`
must be a sibling of the bubble in row coordinates whose clip width spans the
row (x 15, width 394); nesting it in the bubble or clipping it to the bubble
width pushes outgoing glyphs off-screen. Its compiled font pack carries the
common-character corpus; FreeType covers characters outside the corpus. Both
paths must use the same font file/weight: the compiled glyph pack is baked at
build time from the scene's `font` (currently `NotoSansSC-Regular-dynamic.ttf`,
weight 400) while FreeType rasterizes out-of-corpus glyphs from the embedded
`ttf` config with the same file. Using a different weight for the two (e.g. a
Thin baked pack with a Regular fallback) makes out-of-corpus characters render
visibly bolder than the rest of the sentence. An
opaque `background_color` and `incoming_color` matching the page background
are required; fully transparent colors suppress bubble painting in GSP 1.5.1.
The page opens with the conversation mic off; the composition root toggles the
turn and mirrors its state to the bottom mic control.
