# app_status_ui

Minimal GSP status display for the protocol-gate step. It is **not** an avatar:
only a status line and a six-digit activation-code label (480x480 scene).
Kept separate so step two can add `avatar_ui` without touching protocol code.

## Dependencies
- `esp-gsp` 1.5.1; scene compiled by `mosaico_gsp_add_ui_bundle`.

## Public interface
`include/app_status_ui.h`: `create()`, `set_status()`, `set_code()`, `destroy()`.
Setters must run on the UI loop; the composition root owns the GSP handle.
