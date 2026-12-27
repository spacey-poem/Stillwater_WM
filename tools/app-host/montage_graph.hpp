// What an app's timeline (sdk/wit/montage.wit) is played and saved with: one libavfilter graph, the same for the preview
// (mpv's lavfi-complex) and the saved file (ffmpeg's -filter_complex), so what plays is what's saved. No process and no window
// here (tests/montage_graph_test.cpp).
//
// Each clip is an input already cut to the part played: the preview opens it as "edl://swfile://n,start,length", ffmpeg as
// "-ss start -t length -i file". mpv seeks every input of a graph to the same time, which differently cut files can't follow,
// so the preview never seeks: it compiles again from the new time (`from`) and loads that.
//
// A picture is an input of one frame, given whole; the graph repeats it for its clip's length.
//
// They differ once more: mpv hands the graph a file's frames as stored and turns the picture at the end, ffmpeg turns them
// first. So the preview's graph turns them itself (with video-rotate=no), and crops land the same in both.
//
// A section is its clips one after another (concat) or, once one has an effect or there is a gap, each laid over the background
// where it plays. Sections are joined by their blends (xfade, acrossfade) and the sounds mixed over them. The graph ends in [vo]
// and, with sound, [ao].
//
// Nothing the app says is put into the graph as text: numbers are checked and written here, kinds are chosen from this file's own
// names (a filter such as movie= opens files).
//
// The JSON (made by crates/plugin-runtime, state.rs json_timeline):
//   {"width", "height", "fps", "wave": 0xRRGGBB,
//    "sections": [{"background": 0xRRGGBB, "muted", "join": "fade", "joinSeconds",
//                  "clips": [{"source", "from", "to", "at", "entrance": {"kind", "seconds", "side"}, "exit": {...}, "over", "crop": [x, y, w, h]}]}],
//    "sounds": [{"source", "from", "to", "at", "volume", "fadeIn", "fadeOut"}]}
#pragma once

#include "util/json.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace swapp::montage {

struct SourceInfo {
    bool ok = false;
    bool hasVideo = false, hasAudio = false;
    double duration = 0, fps = 30;
    double begins = 0;  // its first timestamp (an .mts or .ts rarely starts at 0)
    int width = 0, height = 0;  // as shown
    int rotation = 0;           // counter-clockwise, 0 90 180 270
    bool still = false;         // a picture: one frame, for as long as wanted
    int videoStreams = 0, audioStreams = 0;  // all of the file's (mpv numbers its tracks over them; a cover counts)
};

struct Effect {
    enum Kind { None, Blur, Shrink, Slide } kind = None;
    double seconds = 0;
    int dx = 0, dy = 0;  // Slide: towards (or from) where
};

struct Clip {
    uint32_t source = 0;
    double from = 0, to = 0, at = 0;
    int cx = 0, cy = 0, cw = 0, ch = 0;  // cw 0: all of it
    Effect in, out;
    bool overPrevious = true;
    double length() const { return to - from; }
};

struct Section {
    uint32_t background = 0;
    bool muted = false;
    std::string join;  // xfade's name; "" none
    double joinSeconds = 0;
    std::vector<Clip> clips;
    double length() const;
};

struct Sound {
    uint32_t source = 0;
    double from = 0, to = 0, at = 0, volume = 1, fadeIn = 0, fadeOut = 0;
    double length() const { return to - from; }
};

struct Timeline {
    int width = 0, height = 0;
    double fps = 30;
    uint32_t wave = 0xffffff;
    std::vector<Section> sections;
    std::vector<Sound> sounds;

    // Where each section starts, blends taken off; the last entry is the end.
    std::vector<double> starts() const;
    double length() const;
};

using Lookup = std::function<const SourceInfo *(uint32_t source)>;  // null: no such source

// The timeline, checked: every number in its range, every source known and long enough, crops inside the picture. "" or why not.
std::string parse(const stillwater::json::Value &v, const Lookup &sources, Timeline &out);

struct Input {
    uint32_t source = 0;
    double start = 0, length = 0;
    bool still = false;  // opened as it is, start and length don't count
};

struct Graph {
    std::vector<Input> inputs;
    std::string filter;
    bool hasAudio = false;
    double from = 0;      // the time it starts at
    double duration = 0;  // and how much follows
    int width = 0, height = 0;
    double fps = 30;
    bool empty() const { return inputs.empty(); }
};

enum class Target { Preview, Export };

// `maxHeight` caps the picture (0: as it is).
Graph compile(const Timeline &t, const Lookup &sources, double from, Target target, int maxHeight = 0);

// "edl://..." for mpv, the path quoted by its length. An EDL counts in the file's own timestamps: `begins` is its first.
std::string edl(const std::string &path, const Input &in, double begins = 0);

// ffprobe's answer (-of flat) as a source; ok only if something in it plays.
SourceInfo readProbe(const std::string &flat);

// Seconds with three decimals, whatever the locale.
std::string num(double v);

}  // namespace swapp::montage
