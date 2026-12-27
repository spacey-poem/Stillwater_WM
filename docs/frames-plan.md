# Frames: full screen, variable refresh, tearing (the plan)

Written 2026-12-24. **Where it stands:** stage 1 is built (2026-12-24); the rest isn't.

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
  (`SKIP_CURSOR_ONLY_UPDATES`). The core calls none of it. Our copy (0.7.0) has no tearing: neither the protocol (`wp_tearing_control_v1`) nor flips that don't wait (stage 4)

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

### Stage 3: variable refresh
A choice for each monitor that can do it (Settings > Display): **Off** (as shipped), **In games**, **Always**.

- **In games:** on while a game has the focus in full screen there
- **Always:** the desktop too. Where something moves, frames come at the highest rate as before; at rest the monitor may slow down
- In a game, the game's frames set the pace: the pointer alone makes none, and what we draw over it waits for its next frame, 50 ms at most
- Over HDMI switching needs a full mode change (smithay says so), so the screen may go dark for a moment: switched only on entering and leaving

**Experimental until somebody with such a monitor has tried it.** The monitor here has a range of 50 to 75 Hz but doesn't say it can vary.

| Can be tested without one | Can't |
|---|---|
| when it is on and off, what `use_vrr` is asked, a monitor that can't, one that refuses, the timing (simulated) | flicker, the dark moment, how smooth it is, what each driver does below the lowest rate |

### Stage 4: tearing
For the lowest delay, in direct full screen only. The protocol, so a game can ask, and a choice in Settings: **Never** / **If the game asks** (as shipped) / **Always in games**.

**smithay's own work on it.** It isn't missing for a reason of principle: two people of the project have had it in open pull requests since February 2024
([#1335](https://github.com/Smithay/smithay/pull/1335), now [#1948](https://github.com/Smithay/smithay/pull/1948); the protocol is
[#1325](https://github.com/Smithay/smithay/pull/1325)). What held it up: a flip that doesn't wait may change nothing but the picture on the main plane, and the kernel
refused it with a fence or a damage list along; some chips refuse some memory layouts; and each compositor wants to decide by itself when to tear. People
report #1948 working on AMD and NVIDIA. So: take #1948 and #1325 into our copy rather than write our own, listed in `MYSHELL-PATCHES.md`, so that
they can go again once smithay has them. To take care of:

- the first such frame is an ordinary flip without a damage list; after it only the picture changes
- refused by the driver: the same frame goes as an ordinary flip, and tearing stays off for that window
- the pointer moving on its own plane counts as another change
- programs must not be told "draw on" the moment a frame is out, or one that doesn't limit itself spins (seen in a fork of niri)

**Done when** a game that turns vertical sync off runs past the monitor's rate without the core holding it, and the desktop never tears.
Any monitor shows this, so it can be tested here.

With variable refresh on as well: inside the monitor's range frames come as they are ready; above it this choice decides.

## 3. Decisions

| Decision | Recommendation |
|---|---|
| Variable refresh on the desktop | offered as "Always", not as shipped: some panels change brightness with the rate |
| Tearing on the desktop | no |
| Tearing as shipped | if the game asks |
| Order | 1, 2, 4, 3: what can be tried on this machine comes first |

## 4. Not part of it
A game on a desk of its own, with the interface ended to free its memory: it builds on stage 2 and gets its own plan. HDR.
