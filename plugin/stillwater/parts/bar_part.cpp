#include "parts/bar_part.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/bar/topbar.hpp"
#endif

#include <utility>

namespace stillwater::iface {

#ifdef MYSHELL_HAVE_SKIA

void BarPart::put(ui::BarView *view) {
    drop();
    view_ = view;
}

void BarPart::drop(bool keepNodes) {
    if (view_ && keepNodes) view_->release();
    delete std::exchange(view_, nullptr);  // its canvases go with it
    drawn_ = false;
    since_ = 0;
}

bool BarPart::paint(ms_handle node, const ms_canvas_target &t, bool proof) {
    if (!view_ || !view_->paintNode(node, t)) return false;
    if (proof) told_ = true, seen();
    return true;
}

void BarPart::shown(ms_handle node) {
    told_ = true;
    if (view_ && node && node == view_->canvas()) seen();
}

void BarPart::seen() {
    drawn_ = true;
    tries_ = 0;
}

bool BarPart::dead(bool mayDraw, uint64_t nowMs) {
    if (!view_ || drawn_ || !told_ || !mayDraw || !view_->canvas()) return since_ = 0, false;
    if (!since_) since_ = nowMs;
    return nowMs - since_ >= kUnseen;
}

bool BarPart::again() {
    if (tries_ >= kTries) return false;
    ++tries_;
    ++remade_;
    return true;
}

#else

void BarPart::put(ui::BarView *) {}
void BarPart::drop(bool) {}
bool BarPart::paint(ms_handle, const ms_canvas_target &, bool) { return false; }
void BarPart::shown(ms_handle) {}
void BarPart::seen() {}
bool BarPart::dead(bool, uint64_t) { return false; }
bool BarPart::again() { return false; }

#endif

}  // namespace stillwater::iface
