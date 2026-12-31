// Skottie glyph morphs the kit shares (the top bar's play/pause, the video
// player's): a Lottie JSON per glyph, made once per plugin version, seeked
// by a progress value and tinted to a colour. Pair with Ui::ease() for the
// motion: `drawMorph(ui, Morph::PlayPauseRounded, box, ui.ease("pp", playing, "emphasized"), colour)`.
#pragma once

#include "ui/kit/ui.hpp"

namespace stillwater::ui::kit {

enum class Morph {
    PlayPause,         // 0: play (a triangle), 1: pause (two bars); sharp corners
    PlayPauseRounded,  // the same with every corner rounded (a Lottie "rd" modifier)
    GridList,          // 0: grid (icons), 1: list (rows); 4 rounded blocks morphing
    MuteUnmute,        // 0: mute (volume_off with slash), 1: unmute (lowest volume: volume_down)
    VolumeMute,        // 0: unmute/volume (volume_down), 1: mute (volume_off)
    VolumeLevel,       // 0: 0% volume (1 arc), 1.0: full volume (2 arcs)
    Volume = VolumeLevel,
    VolumeUp = VolumeLevel,
    BrightnessLevel,   // 0: lowest brightness (small ball), 1.0: full brightness (solid sun); monotonic steps
    Brightness = BrightnessLevel,
    DriveActivity,     // Google Drive logo; frames 0..30 drive->activity, 31..90 loop, 91..120 activity->drive (use drawDriveActivity)
    PlayPauseLoading,  // multi-step: play_to_pause (0..30), pause_to_loading (31..60), loading_loop (61..120), loading_to_pause (121..150)
};

// `b`: where the glyph's 100x100 design box goes. progress 0..1.
void drawMorph(Ui &ui, Morph m, Box b, float progress, Rgba color);

// Smooth Play <-> Pause morph (progress 0..1) using kPlayPauseLoadingJson (frames 0..30).
// When loading is true, loops the M3 loading spinner (frames 61..120) and wakes the UI.
void drawPlayPause(Ui &ui, Box b, float progress, bool loading, Rgba color);

// The Drive glyph with its activity cycle: drive -> activity (once) -> loop while `active`
// -> activity -> drive (once, after the current loop pass). `key` keeps the phase per instance.
void drawDriveActivity(Ui &ui, const std::string &key, Box b, bool active, Rgba color);

// The folder-open glyph (progress 0: closed folder, 1: open, its sheet a full square filling `b`).
// The sheet's fill and border take the given colours (theme surface / outline); the folder keeps its own.
void drawFolderOpen(Ui &ui, Box b, float progress, Rgba sheetFill, Rgba sheetBorder,
                    const std::string &overlayGlyph = "");

// Animated 5-bar playing equalizer glyph. Asks for a frame every kSlowFrameMs while `active` is true.
void drawPlayingBars(Ui &ui, Box b, Rgba color, bool active = true);

}  // namespace stillwater::ui::kit
