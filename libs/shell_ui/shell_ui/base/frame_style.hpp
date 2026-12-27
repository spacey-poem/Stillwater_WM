#pragma once
// Frames a bar style paints (docs/plugins.md "Frames: the launcher and widget outlines"): the
// launcher's backdrop and the outline of widgets (plugins' popouts, desktop widget cards). The style
// in force sets a painter; each frame is a picture it recorded beforehand (never when a launcher or
// a widget opens: the style can't tell when, or which). The content over it stays the host's.
#include "include/core/SkCanvas.h"
#include "include/core/SkRect.h"

namespace stillwater::ui {

enum class FrameKind { Launcher, Popout, Card };

// The launcher is painted at its own size; popouts and cards at one canonical size, drawn nine-sliced
// (kFrameInset px corners kept, the edges and middle stretched), so their sizes tell the style nothing.
constexpr float kLauncherFrameW = 400, kLauncherFrameH = 444;
constexpr float kFrameCanon = 240, kFrameInset = 64;

struct FramePainter {
    virtual ~FramePainter() = default;
    // Draws the frame of `kind` filling `box` (logical px on c); false: none, the host draws its own.
    virtual bool drawFrame(SkCanvas *c, FrameKind kind, const SkRect &box) const = 0;
};

void setFramePainter(const FramePainter *p);  // null: the host's own frames
const FramePainter *framePainter();
// framePainter()->drawFrame when there is one; false otherwise.
bool drawStyledFrame(SkCanvas *c, FrameKind kind, const SkRect &box);

}  // namespace stillwater::ui
