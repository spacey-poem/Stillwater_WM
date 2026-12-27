// A drag and drop (a client's or the interface layer's own: text, files; not a window, which is
// roles/tile_drag.cpp) held over the bar, opening what it is held over as a window drag does:
//   a window's icon, home    its workspace (the desktop), to drop on a window there
//   the clipboard's button   the widgets popout's Clipboard tab, to drop on the history
//   the widgets button       the widgets popout, on the tab it was left on
//   a plugin's popout button its popout (a press outside closes it, so it can't be open already)
// The bar's canvas (both, of a bar in two parts) is a drop target that takes nothing: the core then asks it about every motion of
// a drag over it (Dnd, core dnd.rs), which is how a client's drag is heard of at all. What is under
// the pointer is looked up in onPointer, which comes right after and knows where the icons are.
#include "interface.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "ext/ext_host.hpp"
#include "shell_ui/base/dnd.hpp"
#include "shell_ui/base/hero.hpp"
#include "shell_ui/bar/topbar.hpp"
#include "shell_ui/popouts/widgets_popout.hpp"
#endif

#include <string>

namespace stillwater::iface {

#ifdef MYSHELL_HAVE_SKIA

namespace {
constexpr uint32_t kHoldMs = 450;  // as a carried window's (tile_drag.cpp kIconDwellMs)
}

class Interface::BarDrop final : public ui::DropTarget {
public:
    explicit BarDrop(Interface &i) : i_(i) {}
    uint32_t dndOver(double, double, const std::vector<std::string_view> &, uint32_t, bool, uint32_t &) override {
        i_.barDropOver_ = true;
        return 0;
    }
    void dndLeave() override { i_.barDropEnd(); }
    void dndDrop(double, double, std::string_view, std::string_view, uint32_t, bool) override {}

private:
    Interface &i_;
};

void Interface::barDropSync() {
    const ms_handle node = skiaBar_ ? skiaBar_->canvas() : 0;
    const ms_handle strip = skiaBar_ ? skiaBar_->stripCanvas() : 0;
    if (node == barDropNode_ && strip == barDropStrip_) return;
    barDropEnd();
    for (const ms_handle old : {barDropNode_, barDropStrip_})
        if (old) dnd().target(old, nullptr);
    barDropNode_ = node, barDropStrip_ = strip;
    if (!node) {
        delete barDrop_;
        barDrop_ = nullptr;
        return;
    }
    if (!barDrop_) barDrop_ = new BarDrop(*this);
    dnd().target(node, barDrop_);
    if (strip) dnd().target(strip, barDrop_);
}

void Interface::barDropEnd() {
    barDropOver_ = false;
    barDropKey_.clear();
    if (barDropWait_) host.timerCancel(barDropWait_);
    barDropWait_ = 0;
}

std::string Interface::barDropAt() const {
    if (overviewShown()) return {};
    if (const int ws = iconWorkspaceAt(pointerX_, pointerY_); ws >= 0)
        return uint32_t(ws) == world.workspaces.active ? std::string() : "workspace:" + std::to_string(ws);
    if (!skiaBar_) return {};
    const std::string &key = skiaBar_->hovered();
    if (key.empty()) return {};
    if (key.rfind("status:ext:", 0) == 0) return ext_ && ext_->opensPopout(key.substr(7)) ? key : std::string();
    if (skiaWidgets_ && !skiaWidgets_->isOpen()) {
        const std::string action = barQuickAction(key);
        if (action == "clipboard") return "clipboard:" + key;
        if (action == "widgets" || action == "shelf" || key == widgetsKey_) return "widgets:" + key;
    }
    return {};
}

void Interface::barDropPointer() {
    if (!barDropOver_) return;
    std::string now = barDropAt();
    if (now == barDropKey_) return;
    barDropKey_ = std::move(now);
    if (barDropWait_) host.timerCancel(barDropWait_);
    barDropWait_ = barDropKey_.empty() ? 0 : host.timerStart(kHoldMs, false);
}

bool Interface::barDropTimer(ms_handle t) {
    if (!t || t != barDropWait_) return false;
    barDropWait_ = 0;
    const std::string what = barDropKey_;
    if (!barDropOver_ || barDropAt() != what) return true;  // it moved, went or opened meanwhile
    if (what.rfind("workspace:", 0) == 0) {
        const uint32_t ws = uint32_t(std::stoul(what.substr(10)));
        host.camera(float(ws), 1.f);
        host.activateWorkspace(ws);
    } else if (what.rfind("clipboard:", 0) == 0) {
        barOpenWidgets(what.substr(10), true);
        skiaBarSync();
    } else if (what.rfind("widgets:", 0) == 0) {
        barOpenWidgets(what.substr(8), false);
        skiaBarSync();
    } else {
        ui::hero::Launch l;
        ms_rect r{};
        if (skiaBar_->targetRect(what, r)) l.origin = r, l.hasOrigin = true, l.originRadius = skiaBar_->targetRadius(what);
        ext_->dragOpen(what.substr(7), l);
    }
    return true;
}

#else

class Interface::BarDrop {};
void Interface::barDropSync() {}
void Interface::barDropEnd() {}
void Interface::barDropPointer() {}
bool Interface::barDropTimer(ms_handle) { return false; }
std::string Interface::barDropAt() const { return {}; }

#endif

}  // namespace stillwater::iface
