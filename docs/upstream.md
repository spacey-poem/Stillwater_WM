# Changes to community components

What we changed in other people's code, for telling its developers. One entry a change: what was wrong or missing, what
we did, how to see it. **No report is noted here yet.** Before sending one, look whether the project's newest
source still needs it: compared so far are only the releases named below.

How each could go out: **fix** (a bug report with a patch, as it is), **offer** (an addition others might want; ask first),
**ours** (only makes sense here; nothing to send). When one is sent, put the link and the date in its entry.

A new change to anything in `vendor/` gets its entry here, and its reason in the copy's own notes
(`vendor/smithay/MYSHELL-PATCHES.md`, `vendor/wayland-backend/STILLWATER-PATCHES.md`, `vendor/libvterm/README.stillwater`).

## smithay (compositor library, Rust, MIT)

<https://github.com/Smithay/smithay>. Ours is 0.7.0. The newest release, 0.7.1, has the same code in every place below.

### Fixes

| # | Where | What is wrong | What we did | Send as |
|---|---|---|---|---|
| S1 | `backend/drm/surface/atomic.rs`, `use_vrr` | The driver is asked about the state there is (`pending`), not the one wanted: `pending.vrr` is set only after the test. So a driver that can't turn variable refresh on says yes, and it is the next frame that fails. | A copy of the pending state with `vrr` as wanted is tested. | fix |
| S2 | `input/touch/mod.rs`, `cancel` | Fingers with nothing new since the last `wl_touch.frame` are left out, so a cancel right after a frame is never sent and the client keeps a finger down for ever. | Every finger that is down is cancelled. | fix |
| S3 | `wayland/input_method/input_method_handle.rs`, `add_instance` | A second input method on a seat: `unavailable` goes to the one that has the seat, not to the newcomer, and neither works after. | The newcomer is turned away. | fix |
| S4 | the same, `destroyed` | Any input method's end frees the seat, also of one that was turned away. | Only the holder's does. | fix |
| S5 | the same, `commit_string`, `set_preedit_string`, `delete_surrounding_text` | Passed on at once. The protocol says they are double-buffered: applied together on `commit`, the deletion first. | Kept until `commit`. | fix |
| S6 | the same, `commit` | With an old serial, the changes were applied all the same and the client got a wrong serial in `done`. A deletion worked out against text that has changed since removes the wrong letters. | A commit with an old serial that deletes before the cursor is dropped, as wlroots does. | fix |
| S7 | `wayland/input_method/input_method_keyboard_grab.rs`, `destroyed` | Ends whichever grab the keyboard has by then, a menu's for example. | Only its own. | fix |
| S8 | `wayland/text_input/text_input_handle.rs`, `commit` | A client's commit is answered with `done` only when an input method commits. Chromium and Electron wait for it before they send more, so they never send the surrounding text. | Each commit gets its `done`; what is being composed is sent again before it, or it would be cleared. | fix |
| S9 | the same | The input method is told only what this commit changed, but each `done` sets the rest back to nothing: the surrounding text or the content type gets lost. | The whole current state each time. | fix |
| S10 | the same | A commit that changes nothing for the input method (Chromium: only the cursor's rectangle) still gives it a `done`, whose new serial makes the answer it is working on too old. | No `done` when nothing changed, as wlroots does. | fix |
| S11 | the same, `destroyed` | A field destroyed while active, with no `disable` before, stays the active one: every other field is refused until the keyboard goes elsewhere. | It is over with its object. | fix |
| S12 | `wayland/text_input/mod.rs`, `GetTextInput` | A new text input sends `enter` to every text input of the focused client, also when it is another client's. The focused app enables its field again, in the middle of a word. | Only the new one gets `enter`, and only if its client has the keyboard. | fix |

To see them: S1 needs a monitor with variable refresh and a driver that refuses; it was found by reading, and no hardware
has confirmed it. S2: `scripts/probe/touch.sh`. S3 to S12: any input method and Chromium; ours are
`scripts/probe/autocorrect.sh`, `wasm_ime.sh`, `ONLY=typing scripts/probe/display.sh`.

S5, S6 and S8 to S10 lean on each other and are best sent as one.

### Additions

| # | What | Why | Send as |
|---|---|---|---|
| S13 | Drops on what the compositor itself draws (`dnd_foreign_motion` and the like in `wayland/selection/data_device`) | A shell inside the compositor has no `wl_surface` to drop on. | offer |
| S14 | `TouchHandle::known_to(client)`, `TabletToolHandle::known_to(client)` | Whether to send a client touches or a pen, or a pointer made of them. | offer |
| S15 | `SeatHandler::cursor_refused` | A cursor shape asked for with a serial that isn't of the pointer's focus. | ours |
| S16 | `TextInputHandle::field()`, `surrounding_text()`; `InputMethodHandle::has_instance` public | An on-screen keyboard that comes with a text field. | offer |
| S17 | `toplevels_visible`, `data_control_allowed`, `unlock_by(client)` | Which client may see the windows' titles and the clipboard now, and whose lock ended: several people signed in on one compositor. | offer |
| S18 | `ParkedInputMethod`, `trade`, `set_aside`, `put_back` | An input method for each person on one seat. | ours |
| S19 | `live_texels()` | How much graphics memory the renderer's own textures hold. | ours |
| S20 | `SelectionSource::is_data_control` | A clipboard tool's selection told from an app's. | offer |
| S21 | `GlesFrame::set_gain`: a factor on every colour drawn, by the blend constant | Adaptive brightness dims a scene; there is no colour scale for one element. | offer |
| S22 | One framebuffer object kept with each texture (`renderer/gles/{mod,texture}.rs`, `bind_texture`), not made, checked and deleted at every bind | Speed: a blur binds many times a frame. Nothing changes for who uses it. | offer |
| S23 | Tearing: their own open pull requests [#1948](https://github.com/Smithay/smithay/pull/1948) and [#1325](https://github.com/Smithay/smithay/pull/1325) in our copy. Changed in #1948: no damage list in an async flip or the one before it (kernels before 6.14 refuse it); the cursor plane stays in use, and an async flip names only planes that change, so a pointer at rest doesn't stop direct scanout | What we'd say in #1948, once a real monitor has shown it. | offer (a comment there) |
| S24 | `set_popup_origin`: a surface's pop-ups placed from another point than its corner | For X11 windows through xwayland-satellite, which takes them to be at the output's corner. Goes if satellite is ever told where they are. | ours |

Each is described in `vendor/smithay/MYSHELL-PATCHES.md`.

## wayland-backend (part of wayland-rs, MIT)

<https://github.com/Smithay/wayland-rs>. Ours is 0.3.17, the newest release.

| # | Where | What | What we did | Send as |
|---|---|---|---|---|
| W1 | `src/sys/server_impl/mod.rs`, `create_global` | `wl_global_create` announces the global to every client inside the call, before it is on `known_globals`. The filter takes it for somebody else's and shows it to all: a client `can_view` keeps out is offered it, and disconnected when it binds it. | The filter knows the global that is being made by its user data and asks `can_view`. | fix |
| W2 | `server::serving()` | Whose request is being handled, and which, readable in a signal handler. | An addition, for a crash record. | offer |

W1: with a client connected, make a global whose `can_view` says no to it. Ours: `ONLY=people scripts/probe/display.sh`. Only libwayland's
backend has it.

## libvterm (terminal, C, MIT)

<https://launchpad.net/libvterm>. Ours is 0.3.3. Both are in `src/screen.c`, `resize_buffer()`.

| # | What is wrong | What we did | Send as |
|---|---|---|---|
| V1 | A wrapped line that no longer fits after a resize, with the cursor on its last row, leaves the cursor without a place: `abort()`, and the program is gone. | `old_cursor.row <= old_row_end` (was `<`). | fix |
| V2 | A wrapped line that began above the screen is followed to row -1 and read from before the buffer. | `old_row > 0` (was `>= 0`) where its start is looked for. | fix |

To see them: `libs/ui/tests/vterm_resize_test.cpp`, a program of its own that needs little but libvterm. V1 is a crash that text and a resize can bring about, so send it first.

## Seen, not changed

Things of others we run into and live with; worth a report too.

| Component | What | Where it matters here |
|---|---|---|
| xwayland-satellite 0.8.3 | Ends with a panic when the Wayland display goes. | docs/split-plan.md |
| xwayland-satellite 0.8.3 | X11's `_NET_WM_ICON` isn't passed on as xdg-toplevel-icon. | Icons of Wine's windows |
| xwayland-satellite 0.8.3 | A window's request to stay on top is dropped (Wayland has none to pass it on with). | `roles/float_containers.cpp` |
| xwayland-satellite 0.8.3 | Every window is at its output's corner as X11 has it, again at each configure. So an app that asks where its window is and opens a menu or panel there (Zoom) has it in the wrong place. We set the true place from outside, by an X connection of our own; a way to tell satellite (a protocol, or that it leaves a place alone that somebody else set) would be better. | `roles/x11_places.cpp` |
| xwayland-satellite 0.8.3 | A request to move a window that is already shown is dropped, and nobody is told. | the same |
| LibreOffice | Over AT-SPI, wrong key combinations for all menu entries but those with letters. | `keysText`, `libs/services/services/app_menu.*` |
