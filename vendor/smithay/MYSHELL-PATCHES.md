# smithay 0.7.0, vendored for MyShell

Upstream 0.7.0 from crates.io, used through `[patch.crates-io]` in
`preview-rs/Cargo.toml`. Every change is marked `// MyShell:` in the source;
`myshell.patch` is the whole diff against upstream (regenerate it with
`diff -ru <registry>/smithay-0.7.0 vendor/smithay -x Cargo.toml -x myshell.patch -x MYSHELL-PATCHES.md`).

## The changes (2026-11-01)

1. **Input method slot** (`wayland/input_method/input_method_handle.rs`):
   a second `get_input_method` now gets `unavailable` itself (upstream sent
   it to the input method already holding the seat and kept neither), and
   only the holder's destruction frees the seat (upstream: any input
   method's). The core also gates the manager (`protocols.rs`), so a
   turned-away input method never gets smithay's user data at all.
2. **Double-buffered input method state** (same file): `commit_string`,
   `delete_surrounding_text` and `set_preedit_string` are held until
   `commit` (upstream forwarded each at once), and a commit whose serial is
   stale and that deletes text is dropped whole, as wlroots does: the
   deletion was worked out against text that has changed since, and would
   remove the wrong characters. Other commits are applied with the
   client's real serial (upstream sent `done(0)`, which clients apply
   anyway).
3. **Text input `enter`** (`wayland/text_input/mod.rs`): a new text input
   gets `enter` only itself and only if its client has the keyboard.
   Upstream re-sent `enter` to every text input of the focused client
   whenever any client made one, re-activating the input method mid-word.
4. **Text input acknowledgement** (`wayland/text_input/text_input_handle.rs`,
   plus the committed preedit kept in `input_method_handle.rs`): every
   text-input `commit` is answered with `done(serial)`, the input method's
   composition re-sent first (as wlroots compositors, Mutter and KWin do).
   Upstream answered only input-method commits; Chromium/Electron wait for
   the `done` of each commit before sending more, so they went silent after
   enable and autocorrect never saw their text. The input method is now
   told the client's whole current state on each `done` (upstream sent
   only what that commit changed, and input-method state resets on `done`),
   and a commit that changes nothing it sees (Chromium's cursor-rectangle
   commits) sends it no `done`, which would make a correction in flight
   stale.
5. `Cargo.toml`: `[lints.rust] warnings = "allow"` (a path dependency's
   warnings aren't capped like a registry crate's).
6. **Frame gain** (`backend/renderer/gles/mod.rs`, `GlesFrame::set_gain`):
   every colour drawn multiplied by a gain through the blend constant
   (`BlendColor` + `CONSTANT_COLOR, ONE_MINUS_SRC_ALPHA`), with the opaque
   paths (texture opaque regions, opaque `draw_solid`) blended too while
   it's set, and `clear` restoring the gain's blend func. Adaptive
   brightness's shroud as a colour transform (the core's `Gained`
   element); upstream has no per-element colour scale.
7. **One FBO per texture** (`backend/renderer/gles/{mod,texture}.rs`,
   `GlesTextureInternal::fbo` / `fbo_ctx`, `bind_texture`): binding a
   texture as a render target makes its framebuffer object once and keeps
   it with the texture (deleted with it), instead of GenFramebuffers +
   attach + CheckFramebufferStatus + delete on every bind. A live blur is
   2 + 2·passes binds a frame, the desktop picture 13. Only when the
   binding renderer made the texture (FBOs aren't shared between
   contexts); otherwise the old per-bind FBO (`owned_fbo`).

Checked by `ime/autocorrect/eval/ime-live-test.c` in the headless rig
(0 failed), gnome-text-editor and Google Chrome (no flags: "teh i" →
"the I", popout shown) typed through `msg testkey`.

## Moving to a newer smithay

Re-apply (or drop, if fixed upstream) the changes in this file; then
`cargo build --release` and rerun the live test (see preview-rs/docs/testing.md).

## Drop targets of the compositor's own (2026-11-09)

5. **`dnd_foreign_*`** (`wayland/selection/data_device/{mod.rs,dnd_grab.rs,
   server_dnd_grab.rs}`): three default methods on `DataDeviceHandler`
   (`dnd_foreign_motion`, `dnd_foreign_leave`, `dnd_foreign_drop`; the
   defaults do nothing, so upstream behaviour is unchanged). Both drag grabs,
   a client's (`DnDGrab`) and the compositor's (`ServerDnDGrab`), ask
   `dnd_foreign_motion` on each motion while the pointer is over no client
   surface: the compositor answers whether one of its own drop targets (the
   plugin's canvases) is there, wanting which type by which action. A
   client's source is then told `target` and `action` as a client target
   would tell it. On the drop over such a target: a client's source gets
   `dnd_drop_performed`, and `dnd_foreign_drop` hands the compositor the
   source to `send` the data to it and then `dnd_finished` (no `cancelled`).
   For the compositor's own drag it is `dropped`, `dnd_foreign_drop`,
   `finished`. The core's side: crates/compositor/src/dnd.rs.

## Textures counted (2026-12-23)

6. **`live_texels()`** (`backend/renderer/gles/{texture.rs,mod.rs}`): how many texels the textures
   made by us hold (`from_raw`, `import_memory`; clients' buffers left out), counted as they are made
   and dropped. The core refuses the interface layer's effects past a total
   (`crates/compositor/src/render/blur.rs`, `room_for`): graphics memory counts against no process,
   and not every driver says how much is in use.

## A cursor refused is told (2026-12-29)

7. **`SeatHandler::cursor_refused`** (`input/mod.rs`, `wayland/cursor_shape.rs`; the default does nothing): a
   client asked for a cursor shape with a serial that isn't of the pointer's focus. The core sends some
   windows a pointer of their own (`crates/compositor/src/window_apart.rs`) and wants to know the shape
   there. Only shapes: `wl_pointer.set_cursor` is refused in silence as before.

## Who knows touch (2026-12-29)

8. **`TouchHandle::known_to(client)`** (`wayland/seat/touch.rs`): whether a client made a `wl_touch`. One that didn't
   gets a pointer made of the fingers (`crates/compositor/src/touch.rs`).

9. **`TouchInternal::cancel`** (`input/touch/mod.rs`) reaches every finger that is down. Upstream leaves out those with
   nothing new since the last `wl_touch.frame`, so a cancel right after a frame was never sent.

## Who knows pens (2026-12-29)

10. **`TabletToolHandle::known_to(client)`** (`wayland/tablet_manager/tablet_tool.rs`), as `known_to` above, for
    `crates/compositor/src/pen.rs`.

## Variable refresh is tested (2026-12-30)

11. **`AtomicDrmSurface::use_vrr`** (`backend/drm/surface/atomic.rs`) asks the driver about the value wanted. Upstream
    tests the state there is, so a driver that says no was only found out by the frame after it
    (`crates/compositor/src/vrr.rs`).

## Tearing (2026-12-30)

Two pull requests of smithay's own, put on 0.7.0 by hand. They go when a release has them.

12. **Flips that don't wait** ([#1948](https://github.com/Smithay/smithay/pull/1948), PolyMeilex and Christian Meissl):
    `PresentationMode`, an argument more in `render_frame`, `PageFlipFlags` down to the surfaces, `pending_frame()`
    (`backend/drm/{compositor,surface,device,output}`, `backend/renderer/mod.rs`). Left out: `Element::presentation_mode`
    (nothing reads it), `queued_frame`, and the change of what `frame_submitted` returns. Ours in it:
    - no damage lists in an async frame, nor in the ordinary one before the first: kernels before 6.14 count them as a change
    - the cursor plane is still used (only overlay planes are skipped), and an async flip names only the planes that
      change. Upstream draws the pointer into the picture instead, and then nothing goes to the monitor directly.
13. **`wp_tearing_control_v1`** ([#1325](https://github.com/Smithay/smithay/pull/1325), PolyMeilex): `wayland/tearing_control`,
    as it is.

## Pop-ups placed from elsewhere than the window's corner (2026-12-30)

14. `desktop/wayland/popup/manager.rs`: `set_popup_origin`, `popup_origin`, and `popups_for_surface` adds it to every xdg
    pop-up. xwayland-satellite takes each window to be at its output's corner, so the places it gives are places on the
    screen (plugin `roles/x11_places.cpp`). Everything that draws or finds pop-ups goes through that one function.
