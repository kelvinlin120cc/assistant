# app_assistant_state

Single source of truth for what the assistant is doing.

## Why

Before this component every stage of the flow wrote the status label directly
from wherever it happened to run (Wi-Fi event task, assistant task, WebSocket
event task), and nothing but that label knew the phase. The digital-human stage
needs the same phase to drive the avatar animation, and adding a second
independent copy of "are we listening or speaking" is how the two drift apart.

## Contract

- `app_assistant_state_set(state, detail)` transitions and notifies the single
  listener. `detail` is the short phrase shown on the status line; passing
  `NULL` keeps the previous one.
- `app_assistant_state_set_detail(detail)` keeps the state and only refreshes
  the text, so existing status-line call sites did not have to change.
- `app_assistant_state_subscribe(cb, ctx)` registers the one listener. Pass
  `NULL` to clear.
- The listener runs in the task that made the change and outside the internal
  lock, so it must be short and must not block. The UI setters used today
  simply queue a command, which is what makes that safe.

## Ownership

One static store plus one mutex. No allocation after `init()`. The detail text
is capped at 48 bytes and truncated rather than dropped, so a long error message
still shows its beginning.

## Thread safety

All setters and getters are safe from any task. `app_assistant_state_detail()`
returns a pointer into a small static buffer and is intended for logging, not
for crossing tasks; prefer the listener callback which receives its own copy.

## Next stage

The avatar animation layer subscribes here: `listening`/`thinking`/`speaking`
map to animation states without the audio or cloud code knowing about rendering.
