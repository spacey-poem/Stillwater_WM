// ext-background-effect-v1 (protocols/ext-background-effect-v1.xml, the
// original's background_effect_protocol.cpp): third-party apps
// (KWindowEffects::enableBlurBehind, ...) asking for blur behind their
// surface. Double-buffered: set_blur_region applies on the surface's
// commit. A window that asks gets a window's glass (policy/windows.cpp: the
// desktop picture tiled, live floating, the original's rule path), unless
// its Glass windows rule opts it out (set_window_rule_app_blur 0).
//
// The glass is where the region is: its rectangles (read during the
// request: the client may destroy the region right after) become the
// window's glass boxes, each with its own lens, rim and bloom. A region
// over the whole surface, or of more rectangles than the core takes boxes
// (their bounds then), is the whole window's glass as before; a null one
// stops it.

#include "interface.hpp"

#include <algorithm>

namespace stillwater::iface {

namespace {
enum : uint32_t { kManagerDestroy = 0, kGetBackgroundEffect };
enum : uint32_t { kEffectDestroy = 0, kSetBlurRegion };
constexpr uint32_t kErrorExists = 0;
}  // namespace

void Interface::bgEffectRequest(ms_handle obj, uint32_t opcode, const Args &a) {
    const std::string &iface = objects_[obj];
    if (iface == "ext_background_effect_manager_v1") {
        if (opcode != kGetBackgroundEffect) return;
        const ms_handle effect = a.obj(0), surface = a.obj(1);
        for (auto &[e, s] : effectSurface_)
            if (s == surface) {
                host.postError(obj, kErrorExists, "the surface already has a background effect object");
                return;
            }
        effectSurface_[effect] = surface;
        // After a reload the effect comes back through its tag.
        host.setTag(effect, std::to_string(surface));
        return;
    }
    if (opcode != kSetBlurRegion) return;
    auto it = effectSurface_.find(obj);
    if (it == effectSurface_.end()) return;
    const ms_handle region = a.obj(0);
    blurPending_[it->second] = region != 0;
    auto &boxes = blurPendingBoxes_[it->second];
    boxes.clear();
    if (!region) return;
    uint32_t whole = 0;
    boxes = host.regionRects(region, MS_GLASS_BOXES_MAX, &whole);
    if (whole > MS_GLASS_BOXES_MAX) {
        // Too many for a box each: one box round them all.
        auto all = host.regionRects(region, 64);
        int x0 = all[0].x, y0 = all[0].y, x1 = x0 + all[0].w, y1 = y0 + all[0].h;
        for (const ms_rect &r : all) {
            x0 = std::min(x0, r.x);
            y0 = std::min(y0, r.y);
            x1 = std::max(x1, r.x + r.w);
            y1 = std::max(y1, r.y + r.h);
        }
        boxes = {ms_rect{x0, y0, x1 - x0, y1 - y0}};
    }
}

// The boxes a window's glass is drawn in: none (all of it) unless its glass
// is the app's own request and the region leaves part of the window out.
std::vector<ms_rect> Interface::appGlassBoxes(const Window &w) const {
    auto it = blurBoxes_.find(w.surface);
    if (it == blurBoxes_.end() || !blurCurrent_.count(w.surface)) return {};
    auto rule = rules_.find(w.appId);
    // A Glass windows rule (or a shell app) glasses the whole window.
    if (shellAppWindow(w) || (rule != rules_.end() && rule->second.blur)) return {};
    if (it->second.size() == 1) {
        const ms_rect &b = it->second[0];
        if (b.x <= 0 && b.y <= 0 && b.x + b.w >= w.rect.w && b.y + b.h >= w.rect.h) return {};
    }
    return it->second;
}

// The object going away drops the effect on the next commit.
void Interface::bgEffectGone(ms_handle obj) {
    auto it = effectSurface_.find(obj);
    if (it == effectSurface_.end()) return;
    blurPending_[it->second] = false;
    blurPendingBoxes_[it->second].clear();
    effectSurface_.erase(it);
}

void Interface::onSurfaceCommit(ms_handle surface) {
    if (!growths_.empty()) growthDrew(surface);  // (roles/glass_stills.cpp)
    if (!outPreviews_.empty()) outPreviewCommit(surface);  // its picture on a monitor's preview (roles/output_previews.cpp)
    auto it = blurPending_.find(surface);
    if (it == blurPending_.end()) return void(quiet_ = true);
    const bool on = it->second;
    blurPending_.erase(it);
    std::vector<ms_rect> boxes;
    if (auto b = blurPendingBoxes_.find(surface); b != blurPendingBoxes_.end()) {
        boxes = std::move(b->second);
        blurPendingBoxes_.erase(b);
    }
    auto same = [](const std::vector<ms_rect> &a, const std::vector<ms_rect> &b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].x != b[i].x || a[i].y != b[i].y || a[i].w != b[i].w || a[i].h != b[i].h) return false;
        return true;
    };
    auto cur = blurBoxes_.find(surface);
    const bool sameBoxes = same(boxes, cur == blurBoxes_.end() ? std::vector<ms_rect>{} : cur->second);
    if (on == (blurCurrent_.count(surface) > 0) && sameBoxes) return;
    if (on) blurCurrent_.insert(surface);
    else blurCurrent_.erase(surface);
    if (on && !boxes.empty()) blurBoxes_[surface] = std::move(boxes);
    else blurBoxes_.erase(surface);
    for (auto &[id, w] : world.windows)
        if (w.surface == surface) applyWindowLook(w);
}

}  // namespace stillwater::iface
