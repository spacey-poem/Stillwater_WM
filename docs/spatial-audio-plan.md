# Sound that follows its window (the plan)

Written 2026-12-27. **Where it stands:** all the stages are built: on for speakers as shipped, off for headphones. What makes the sound is a package others can replace (stage 5). The sound itself was tried in `tools/audio-lab`.

**The goal.** One more cue for where a window is: what it plays is heard from its side of the screen, and moves off as it scrolls away. It is
a cue, not a cinema: it must never cost sound quality, and never point at the wrong window. When in doubt a sound stays as the app made it.

**In short**

| | Earphones | Speakers |
|---|---|---|
| Left and right | the ears' filters (HRTF), a screen 60 cm wide, 100 cm away, its angles times 1.5 (a laptop nearer by is about as wide to the eyes) | panned between the two speakers, the screen's width their whole range |
| The app's stereo | from the window's own edges, what both sides share from its middle (the lab's `Splitter`) | from the window's own edges: a full-width window is untouched |
| Room | a little, a setting | none |
| Up and down | a choice, off, marked experimental | none |
| Added delay | 11 ms and a block | a block |

## 1. What the lab said (one listener, 52 answers)

- Sideways and stereo from the window's edges: good enough
- Height: 19 of 52 right, luck is 17. The model learned from them sat at its limits, so it's no better ground than the start
- Sounds placed low were made duller, and heard behind (11 of 23; placed high, 3 of 21). So nothing is made duller for being low, and only
  a little for being away
- In front: 4 of 52. Not promised; head tracking is what would do it, and is put off

## 2. What is already there

- **Streams**: `libs/services/services/audio_pulse.cpp`: every app's stream with pid and scope; and whether an output is `headphones`, `laptop`, `speaker` or `hdmi`
- **Players**: `libs/services/services/mpris.cpp`: pid, title, playing
- **A player's window**: `Interface::showPlayer` (glue/topbar_glue.cpp): the pid's window, the title choosing among a browser's
- **A window on the screen**: `Interface::onScreen(workspace, rect)`, with the camera and zoom, both strip directions; `onCamera` every frame it moves
- **The engine**: `tools/audio-lab/engine.*`, with its checks

## 3. The parts

**`stillwater-spatial`, a program of its own** (C++, `tools/spatial`, libpipewire). Sound goes through it, so it isn't in the interface: a reload, a
hang or a crash there must not be heard. The ears are read in `libs/spatial`, for the lab too; the engine is a package (stage 5).
- For each stream it is told to place: a small sink of its own. The stream is pointed at it, and what comes out goes to the output in use
- It is told only: stream, middle and width on the screen, how far away. 30 times a second at most, only while something plays and moves; it glides between
- The interface silent for a while: it holds the last places. The program gone: its sinks go, and PipeWire puts the streams back on the output

**The matcher** (`plugin/stillwater/parts/sound_places.*`, no PipeWire in it, so it can be tested alone): stream -> window.
1. The stream's process has one window, or its scope has: that one
2. Several (a Chrome-family browser draws all its PWAs from one process): the playing MPRIS player's title (else its artist) among their titles. Chrome's
   one player turns to the page that started last, so the one stream that is nobody's yet is that window's. Two web apps can play at once
   and both are known, if they were seen to start one after the other
3. Else: not placed

Once matched it stays matched while the stream plays: the title of a window changes, its sound must not jump. `showPlayer` uses the same matcher, so
"go to the player" and the sound never disagree.

**Not placed:** games (`gamePlaceReason`), streams of more than two channels, passthrough, recorders' and system sounds, a minimized or hidden
window's (music in the background stays as it is), apps the person took out.

## 4. What the person sees

**Settings > Sound > Sound follows windows** (built, but for up and down)
- *On speakers* (laptop, HDMI, DisplayPort and the like): on as shipped. *On headphones*: its own, off as shipped. Which of them is in use is said
- *Strength*: 0 to 100 %: how far it's pulled from the app's own sound
- *Off the screen*: how much quieter one screen away (6 dB as shipped, 0 to 20)
- *Room on headphones*: 60 % as shipped
- *Up and down*, *Muffle minimized windows*: stage 5. All the sliders are the engine's own page now
- the apps taken out, each with a way back in

**The media card**: a small toggle by the source line, "Follows its window". Off: that app is taken out, remembered by app id (a PWA has its own).
Greyed when it can't be placed; not there where the output in use has it off. What it does, or why it can't, is said in the source line while it is pointed at. Only on our own card: a plugin's
bar that draws its own (Tidebar, Mac-like) has none, so there it is Settings' list.

## 5. What can go wrong

- **Chrome**: one process, one MPRIS player for whatever has its media session, streams that don't say which tab. Two PWAs that were
  already playing when this was turned on can't be told apart: neither is placed until one starts anew. A tab that plays behind another one in its window has another title: not placed. Our tabs extension
  (`tools/chrome-tabs`) could say which tab is audible: later, if this is met often. Firefox PWAs have a profile, so a process, each: no trouble
- **WirePlumber remembers where a stream was sent.** What we point somewhere must be let go again, or an app is silent after we're gone. First thing to try
- **Our own output looks like an app's stream**: to be left out of App volumes, the Control menu and the privacy list. An app's volume stays on its own stream
- **Bluetooth's headset mode** (a call): one channel. Nothing is placed then
- **An output changes**: earphones to speakers goes from one way to the other in a crossfade
- **More monitors**: the main one's middle is ahead; the others go on to the side by their place in Arrangement. On speakers they stop at the edge
- **Cost**: 23 % of a core for one moving window in the lab; about 1 % in the engine, 2 % with PipeWire's part. So no limit but the program's 16 streams

## 6. Stages, each of use by itself

1. **Speakers.** The program, one sink a stream, panning, let go cleanly. Matcher rule 1 only. A test with a PipeWire of its own, so nobody's sound is touched:
   placed, moved, program killed, interface reloaded. **Built.** What it showed:
   - Taking a stream over, or letting it go, is about 40 ms of silence. So a stream once placed stays with the program; a minimized window's goes to
     the middle instead, and so does an app's that plays on with its window closed. It is let go only when the switch goes off,
     or the person takes the app out
   - WirePlumber remembers nothing of ours if the stream is sent to our sink by *name*
   - 6 dB quieter a screen away, 12 dB at most
   - A Flatpak app says a process number that means something only inside its sandbox: not placed yet (its app id could tell)
   - Where the output in use has it off the program isn't running at all
   - Our own apps (the video player, Files, Music) play through mpv, whose PipeWire output says no process number on the stream, so at first none was
     placed. Its connection has one, from the kernel, and that is asked now. The video player is heard from its corner, also while it is dragged, and as the film has it
     in full screen. Music with its window closed is nobody's window's: "Plays in the background" (Settings, the media card). Test: `scripts/probe/spatial_apps.sh`
2. **The matcher's rule 2**, PWAs; `showPlayer` over to it; test with `build/probe/hosted_probe` (one process, several app ids) and made-up players. **Built**;
   tested with a real Chrome instead (`scripts/probe/spatial_web.sh`). A match waits 0.8 s after the last change, as the player may still name the page before.
   Media under 5 s gets no player from Chrome, so it isn't placed when there are several windows. Zoomed out, a window's stereo is as wide as its picture
3. **Settings and the media card's toggle.** **Built.** Kept in `[Spatial]` of TelemetryService.conf (`speakers`, `headphones`, `engine`, `leftOut`; the rest is the engine's since stage 5), written by the shell only
4. **Headphones.** **Built** (measured, not listened to by the time it was written). What came of it:
   - The app's stereo was split in short overlapping frames already: the ears and the room are now multiplied in those same frames, so a moving window costs nothing more
   - The measured head cancels 8 kHz straight ahead by 27 dB and has no bass. As this is a cue and not a cinema, what is common to both ears is held within 3 dB of the app's
     own colour (single reflections add their own few dB); what differs between them, so the side, stays: 6 dB and 0.3 ms at the screen's edge
   - Nothing for height; a sound away is a little duller, not more
   - Speakers to headphones is a 40 ms fade in the running program. A minimized window: stage 5
   - The ears are libmysofa's (`/usr/share/libmysofa/default.sofa`; ffmpeg brings it along; `STILLWATER_EARS=FILE.sofa`: others). Without them Settings says so and sound stays as it is
5. **Up and down, and the engine a package** (2026-12-30). **Built**; the rest is measured, not listened to. All that makes the sound is `packages/spatial` now, which anybody may replace with
   a better one (docs/plugins.md "Spatial sound engines"); its sliders are its own page in Settings > Sound.
   - Height is a parametric EQ, on speakers and headphones alike (`height.rs`, at full): up: 8 dB more round 8 kHz, 9 less at 4 to 6 kHz, and some air (only the highs, in the room);
     down: 11 dB less at 7 to 9 kHz, and the lows once more a millisecond later, a dip round 500 Hz, as off the chest. As shipped at 70 %. A window as high as the screen has none of it
   - What the lab says of it: with such cues up and down was told right 19 times of 52, luck being 17; low and dull was heard as *behind* 11 times of 23. So it is a hint, best with the window in
     view, and the slider goes to 0
   - A minimized window was the quick way to an app's own sound. It is quieter and dull now (8 dB, 13 over 700 Hz, at the 50 % it ships with), and at 0 it is as it was, to the bit
   - The ears' height (`ears.at`'s elevation) is there for engines; ours doesn't use it: one's own ears differ most in just that
6. **In time with the window** (2026-12-28). **Built.** The sound was 88 ms behind a window carried to and fro; now it is 8 to 10 ms, in the same test (`scripts/probe/spatial_live.sh`). What it was, and is:
   - The interface said places at most 30 times a second, and the program glided 40 ms behind them. Now the core writes where the window is *drawn* (camera, zoom, springs, a drag) with each
     frame into a page of memory the program maps read-only (`ms_host.place_share`, `ms_place` in plugin.h, `crates/compositor/src/plugin/places.rs`). The interface only says which window goes in which
     slot (`SpatialPart::live`), and still says a place now and then, for when a slot is empty or the core is older
   - The page has each edge's speed and when the frame is seen. The program knows from PipeWire when the block it is making will be heard, and places it where the window will be by then
     (`libs/spatial/spatial/where.hpp`, `goOn`): 80 ms ahead at most, so Bluetooth's own delay (150 ms and more) isn't made up for
   - Nothing moves: nothing is written, said or worked out, and nobody is woken for it at any time: the page is read as a block of sound is made. The same motion costs the core the same with it on or off
   - A tiled window in the hand is heard from its card: both its sides, so nearly a point. Picked up and dropped, from the box as it closes and opens
   - A browser's picture-in-picture window (Chrome's, Firefox's) has its browser's sound: it says neither which page it is from nor that it plays, so it is taken to be what plays (`pictures` in
     sound_places.cpp: the only stream; of several the one its player names, else the one nobody knows). Closed: its page's again. Tried with a real Chrome; Firefox only by a window with
     its name and title, as a snap can't run in a test's home
