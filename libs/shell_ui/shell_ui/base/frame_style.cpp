#include "shell_ui/base/frame_style.hpp"

namespace stillwater::ui {

namespace {
const FramePainter *g_painter = nullptr;  // the interface layer's thread only
}

void setFramePainter(const FramePainter *p) { g_painter = p; }
const FramePainter *framePainter() { return g_painter; }
bool drawStyledFrame(SkCanvas *c, FrameKind kind, const SkRect &box) { return g_painter && c && g_painter->drawFrame(c, kind, box); }

}  // namespace stillwater::ui
