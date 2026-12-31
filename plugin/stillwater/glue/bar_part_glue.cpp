// The bar made, made again and looked after (parts/bar_part.hpp), without the rest of the Skia UI: the launcher, the
// notifications, the password prompt and the other popouts stay as they are when only the bar goes. What the bar shows is
// skiaBarSync's (glue/topbar_glue.cpp), which style it has glue/bar_style_glue.cpp's.
#include "interface.hpp"

#ifdef MYSHELL_HAVE_SKIA

#include "ext/ext_host.hpp"
#include "services/browser_tabs.hpp"
#include "styles/bar_style_registry.hpp"
#include "shell_ui/popouts/calendar_popout.hpp"
#include "shell_ui/bar/control_popout.hpp"
#include "shell_ui/popouts/media_popout.hpp"
#include "shell_ui/bar/sidebar.hpp"
#include "ui/skia_gpu.hpp"
#include "shell_ui/launcher/start_panel.hpp"
#include "shell_ui/bar/topbar.hpp"
#include "shell_ui/bar/tray_menu.hpp"
#include "util/icons.hpp"

#include <algorithm>
#include <sstream>

namespace stillwater::iface {

// The view of the style in force into skiaBar_. (The callers sync it.)
void Interface::skiaBarMake() {
    // The style in force builds it (glue/bar_style_glue.cpp); an unknown one falls back to its
    // family's built-in.
    const bar::BarStyleContext ctx{host, *gpu_, [](const std::string &key) { return iconPathFor(key); }, styleThickness_};
    const bar::BarStyleRegistry::Entry *style = barStyles().find(barStyleId());
    if (!style) {
        // A plugin's style whose plugin is away stays the choice (ext_glue.cpp brings it back).
        if (!pluginBarStyle(settings_.barStyle)) settings_.barStyle.clear();
        styleThickness_ = styleStrip_ = 0;
        styleFloats_ = false;
        style = barStyles().find(builtinBarStyleId());
    }
    ui::BarView *view = nullptr;
    try {
        view = style->plugin->create(ctx);
    } catch (...) {
        view = nullptr;
    }
    if (!view && !style->builtin) {
        host.log(1, ("bar style " + style->spec.id + " made no bar: the built-in instead").c_str());
        if (!pluginBarStyle(settings_.barStyle)) settings_.barStyle.clear();
        styleThickness_ = styleStrip_ = 0;
        styleFloats_ = false;
        view = barStyles().find(builtinBarStyleId())->plugin->create(ctx);
    }
    skiaBar_.put(view);
    if (!view) return;
    if (auto *side = dynamic_cast<ui::SideBar *>(view)) {
        // The islands' menu's actions, as every other icon menu's.
        side->setHandler([this](const ui::ShellAction &a) { shellAct(a); });
        // The menu opening closes the other popouts (one at a time).
        side->setOpening([this] {
            broadcast("EVENT:SHELL_OPEN close panels");
            if (skiaStart_) skiaStart_->close();
            if (skiaCal_) skiaCal_->close();
            if (skiaMedia_) skiaMedia_->close();
            if (skiaControl_) skiaControl_->close();
            barCardsClose();
        });
    }
    // Where each window minimizes into: the bar's own cells and tiles, reported as it lays
    // them out (both bars alike; a layout change's old tiles go first).
    minTiles_.clear();
    winIcons_.clear();
    dockIcons_.clear();
    homeIcon_ = {};
    skiaBar_->setTiles([this](const ui::DockTile &t) { skiaDockTile(t.window, t.rect, t.tray, t.radius, t.iconPx, t.fill); });
    // A reload hands the canvas (and its texture) on.
    // A plugin bar's stash ("wasm ...") is only a plugin bar's to read, and the other way round;
    // a mismatch (the style changed meanwhile) drops the old canvas.
    if (!skiaBarStash_.empty()) {
        const bool wasm = skiaBarStash_.rfind("wasm ", 0) == 0;
        if (wasm == ext::Host::ownsBar(skiaBar_)) {
            skiaBar_->adopt(skiaBarStash_);
        } else {
            std::istringstream in(skiaBarStash_);
            std::string tag;
            ms_handle old = 0;
            if (wasm) in >> tag;
            if (in >> old && old) host.nodeDestroy(old);
            // (A bar in two parts: its other canvases.)
            std::string bytes;
            ms_handle a = 0, b = 0;
            if (wasm && in >> bytes >> a >> b)
                for (const ms_handle n : {a, b})
                    if (n) host.nodeDestroy(n);
        }
    }
    skiaBarStash_.clear();
}

// The bar alone, anew: its style changed, its plugin came or went, or it draws nothing. `broken` (tests) gives it a canvas that
// is gone, as an update once did.
void Interface::skiaBarRemake(bool broken) {
    if (!skiaBar_ || !gpu_) return;
    // What hangs from the bar goes with it, a press on it too.
    skiaBar_->closeMenu();
    if (skiaStart_) skiaStart_->close();
    if (skiaControl_) skiaControl_->close();
    barCardsClose();
    if (skiaCal_) skiaCal_->close();
    if (skiaMedia_) skiaMedia_->close();
    if (skiaTrayMenu_) skiaTrayMenu_->close();
    if (stripMenu_) stripMenu_->close();
    if (skiaHoldTimer_) host.timerCancel(skiaHoldTimer_);
    skiaHoldTimer_ = 0;
    skiaPressKey_.clear();
    skiaBarStash_ = broken && !ext::Host::ownsBar(skiaBar_) ? skiaBar_->stash() : std::string();
    skiaBar_.drop();
    barDropSync();
    skiaBarMake();
    skiaBarSync();
}

// Nothing keeps the bar from being seen now.
bool Interface::skiaBarMayDraw() const {
    const bool covered = std::any_of(world.windows.begin(), world.windows.end(), [](const auto &w) { return w.second.mapped() && w.second.fullscreen() && !w.second.minimized(); });
    return !covered && deskShown_ && !host.sessionLocked() && world.output.rect.w > 0;
}

// Every second until it is seen (skiaBarTick): a bar that is there and draws nothing is made again.
void Interface::skiaBarLook() {
    if (!skiaBar_.dead(skiaBarMayDraw(), host.timeMs())) return;
    if (!skiaBar_.again()) return;
    host.log(1, ("the bar (" + barStyleId() + ") has drawn nothing: made again, try " + std::to_string(skiaBar_.tries())).c_str());
    skiaBarRemake();
}

}  // namespace stillwater::iface

#endif
