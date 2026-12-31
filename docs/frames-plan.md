# Frames: full screen, variable refresh, tearing (the plan)

Written 2026-12-24. **Where it stands:** stages 1 to 3 are built; variable refresh (3) hasn't met a monitor that can do it yet. Tearing (4) isn't built.

**The goal.** A frame reaches the monitor when it is ready, by the shortest way there is. Everything the core draws keeps
moving at the right speed whatever the monitor's rate is doing.

**In short**

| | Desktop | Full-screen game | Needs a special monitor |
|---|---|---|---|
| Timing without a fixed rate (stage 1) | yes | yes | no |
| Real full screen, direct frames (stage 2) | no: many windows are always composed | yes | no |
| Variable refresh (stage 3) | a choice | yes, where turned on | **yes** |
| Tearing (stage 4) | never | if the game or the person asks | no |

**Why no tearing on the desktop.** It saves waiting for the monitor, a part of one frame. On the desktop the picture is composed
anyway, and each scroll, swipe and popout would show a cut across it. Variable refresh has no such price, so it may be used everywhere.

## 1. How it was before

- **Full screen is a state, not a mode.** The window is told, gets the monitor's size and lies over the bars (`BAND_FULLSCREEN` in `scene.rs`). It
  still goes through the same composing as any window. `render_frame` allows a surface to go straight to the monitor, and one that
  is opaque, on whole pixels and covers the rest may do so already. Nobody has measured whether it ever happens
- **Direct frames want the same pixel format** as the core's own buffers (`ALLOW_PRIMARY_PLANE_SCANOUT_ANY` isn't set), and programs aren't told which formats
  and layouts the monitor could take (there is one feedback for all, about drawing)
- **Which monitor a program asks to be full screen on is ignored** (`fullscreen_request` in `handlers.rs`)
- **smithay** can detect and switch variable refresh (`vrr_supported`, `use_vrr`) and skip frames that only move the pointer
  (`SKIP_CURSOR_ONLY_UPDATES`). The core calls none of it. Release 0.7.0 has no tearing: neither the protocol (`wp_tearing_control_v1`) nor flips that don't wait (stage 4)

### Where a fixed rate was assumed (before stage 1)

| Where | What it assumes |
|---|---|
| `State::frame_interval` (`state.rs`) | one interval for everything: the main monitor's mode. Other monitors at another rate go by it too |
| `udev_present_time`, `next_vblank_in` (`backend/udev.rs`) | the next picture comes on a grid counted from the last one. Every motion is stepped to that time |
| the timer for programs that wait without damage (`udev_render`) | the same grid |
| `tick_animations_at` | a motion's first step is one interval |
| `udev_vblank`, `post_frame` in `backend/mod.rs` | programs are told a fixed refresh; `udev_vblank` gives them the time the event was handled, not when the picture came |
| `gestures.rs` | a 16 ms timer, but only for `msg swipe`, a test command: left as it is |

Motions themselves go by elapsed time, and the kit in the interface does too (`hero.cpp`, `water.cpp`: 1/60 s only for a first frame). So it is the
few places above, not the whole code.

## 2. The stages

### Stage 1: a clock for each monitor (built)
`crates/compositor/src/clock.rs`; the state is kept with each `Output`. What changed besides the plan below: a program that asks when its frame was seen
(`wp_presentation`) was told the moment it was *queued*. It now hears at the vblank, with the kernel's time, and is told the rate of the monitor it is
on. Tests: `clock.rs` (a simulated monitor at 48 to 165 Hz, fixed and variable, with late frames). The path to a real monitor has no headless test.

- [ ] On the real screen: motion looks as before, video in a browser and in mpv plays evenly

One small object per output replaces `frame_interval`: the shortest interval it can do, the longest (variable refresh only), when its last picture came
(the kernel's time), and from these when a frame made now will be seen. With a fixed rate it answers as today. Every place in the
table asks the clock of the monitor it is about. Programs are told a variable refresh where it is one.

Motions are stepped once for all monitors, for the main one's next picture. That stays: stepped per monitor, a window across two would be in two places.

**Done when** nothing but the clock reads a mode's refresh rate for timing, motion at 60, 75 and 165 Hz is as before, and against a simulated monitor with
uneven frames a motion's position is right for the time each frame is seen.

### Stage 2: real full screen (built)
Two layers, so that something of ours over a game costs little and never brings the desktop back:

1. **The cut** (`crates/compositor/src/render/cover.rs`). While a window rests in full screen, everything under it is left out of the frame: wallpaper,
   bars, other windows, shadows, blurs. The frame is black, the window, what lies over it, the pointer. Every frame does this, captures too.
   A picture of another shape (4:3) is as large as it fits, on black, and the pointer lands where it is seen
2. **Its own buffer on the monitor** (`udev_render`). When nothing lies over it the monitor may show the window's buffer as it is, in any format it
   reads. The program is told which ones those are (`udev_tell_formats`: a scanout tranche for the covering window only). A surface that asks
   for its own is answered under smithay's lock on it: `surface_formats` must ask nothing about the surface there (24 December: it did, and the
   core stood still for ever at the first EGL window; no headless run got that far, `cover_probe` asks now). A smaller picture may be scaled up
   by the monitor. What the monitor refuses is drawn by us, from layer 1's short list

- **The interface** paints no canvas that lies under it: the core keeps back the answer it waits for (`plugin_canvas_told`) until the canvas is seen again.
  Windows under it get no frame callbacks
- **The monitor a program asks for** is a question to the interface (`MS_ASK_MONITOR`, `onFullscreenMonitor` in `roles/output_workspaces.cpp`)
- **`msg stats`** counts the frames of covered monitors (`full_screen`), those shown directly (`direct`), and why the rest were drawn: `drawn_over` (something
- **`msg plugin status`** says why a full-screen window did *not* cover its monitor, and in how many frames since the start (`full screen, not covering (N frames): ...`): the window itself (on its way, see-through, cut...) or glass over it, by its node and place. Glass off the screen, invisible, or a stand-in for a bar's glass doesn't count. On the first real machine nothing ever covered: this is there to say why
  over it), `drawn_pointer` (the pointer has no plane of its own), `drawn_format`, `drawn_refused` (by the monitor), `drawn_other` (a buffer in ordinary memory,
  several surfaces, a dimmed picture)

Glass made of the desktop's cached picture (`Material::Desktop`) over a game turns the cut off for as long as it is there.

Test: `scripts/probe/full_screen.sh`. Whether a frame really goes direct only shows on a real monitor:

- [ ] A game in full screen shows `direct` in `msg stats`, and the volume card over it doesn't blink

**May not work everywhere:** a game drawn by one graphics card with the monitor on the other needs a copy between them, unless the second can show
the first one's memory. On the machine this is written on the monitor is on the AMD one.

### Stage 3: variable refresh (built 2026-12-30, untried on a real monitor)
A choice for each monitor that can do it (Settings > Display): **Off** (as shipped), **In games**, **Always**.

- **In games:** on while a game covers the monitor (stage 2), focused or not, and 2 s after, so a look at the desktop switches nothing. What a game is, the interface says (ABI `window_game`, by `gamePlaceReason`)
- **Always:** the desktop too. Where something moves, frames come at the highest rate as before; at rest the monitor may slow down
- In a game, the game's frames set the pace: the pointer alone makes none, and what we draw over it waits for its next frame, 50 ms at most. A game that draws less often than that holds nobody up
- Over HDMI switching needs a full mode change (smithay says so), so the screen may go dark for a moment: switched only on entering and leaving
- A monitor that says it can and then doesn't take it (asked, or three frames failed right after) is left at its fixed rate and Settings says so, until it is chosen again or plugged in again

The rules are in `crates/compositor/src/vrr.rs`, a pure state (`Vrr`) with tests. `msg outputs` says what a monitor can and whether it is on (`vrr_*`), `msg stats` the time between two
pictures of a covered monitor (`shown_ms_min`, `shown_ms`, `shown_ms_max`). Test: `scripts/probe/vrr.sh`, on a made-up monitor (`MYSHELL_CORE_HEADLESS_VRR=yes|switch|refuse`).

**Experimental until somebody with such a monitor has tried it.** The monitor here has a range of 50 to 75 Hz but doesn't say it can vary.

| Can be tested without one | Can't |
|---|---|
| when it is on and off, what `use_vrr` is asked, a monitor that can't, one that refuses, the timing (simulated) | flicker, the dark moment, how smooth it is, what each driver does below the lowest rate |

### Stage 4: tearing (built 2026-12-30, untried on a real monitor)
For the lowest delay, in full screen only and with nothing over the window. A choice for each monitor (Settings > Display): **Never** / **If the game asks** (as shipped;
`wp_tearing_control_v1`) / **In games** (whether they ask or not). The rules are in `crates/compositor/src/tear.rs`.

smithay's own work, open there since February 2024, is in our copy: flips that don't wait ([#1948](https://github.com/Smithay/smithay/pull/1948)) and the protocol
([#1325](https://github.com/Smithay/smithay/pull/1325)); `vendor/smithay/MYSHELL-PATCHES.md` says what we changed in it. They can go again once smithay has them.

- The first such picture is an ordinary flip without a damage list; after it only the picture changes. Kernels before 6.14 count a damage list as a change
- Refused by the driver (some memory layouts): that picture goes as an ordinary flip, and no other is tried until the buffers' size or layout changes
- The pointer keeps its own plane. A picture that moves it as well is an ordinary flip, so a game with a pointer that is seen tears only while that rests. One that
  hides it (most that need this) always does
- Programs are told "draw on" at the monitor's rate as ever: one that waits to be told gets no faster, one that doesn't runs past it
- What isn't the game's own waits for its next picture, as with variable refresh
- With variable refresh on as well: inside the monitor's range pictures come as they are ready and whole; only one that is sooner than the monitor can tears

`msg outputs`: `tearing_support`, `tearing`, `tearing_on`; `msg stats`: `torn`. Test: `scripts/probe/tear.sh`, on a made-up monitor (`MYSHELL_CORE_HEADLESS_TEAR=1`).

- [ ] On the real screen, any monitor: a game with vertical sync off runs past the monitor's rate (`torn` in `msg stats` counts), and the desktop never tears

## 3. Decisions

| Decision | Recommendation |
|---|---|
| Variable refresh on the desktop | offered as "Always", not as shipped: some panels change brightness with the rate |
| Tearing on the desktop | no |
| Tearing as shipped | if the game asks |
| Order | 1, 2, 4, 3: what can be tried on this machine comes first |

## 4. Not part of it
A game on a desk of its own, with the interface ended to free its memory: it builds on stage 2 and gets its own plan. HDR.
