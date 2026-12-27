// A right click on one of the bar's app icons (parts/icon_menu_part.hpp): every bar but the islands,
// whose menu grows out of the dock (shell_ui/bar/sidebar.cpp), and a plugin's bar that draws its own.
#include "interface.hpp"

#ifdef MYSHELL_HAVE_SKIA

#include "services/browser_tabs.hpp"
#include "shell_ui/popouts/calendar_popout.hpp"
#include "shell_ui/launcher/command_palette.hpp"
#include "shell_ui/bar/control_popout.hpp"
#include "shell_ui/popouts/media_popout.hpp"
#include "ui/skia_gpu.hpp"
#include "shell_ui/launcher/start_panel.hpp"
#include "shell_ui/bar/topbar.hpp"
#include "shell_ui/bar/tray_menu.hpp"
#include "util/icons.hpp"

namespace stillwater::iface {

bool Interface::iconMenuBar() const { return iconMenu_ && skiaBar_ && (topBarLayout() || sideBarStyle()); }

void Interface::iconMenuEnsure() {
    if (iconMenu_ || !gpu_) return;
    iconMenu_ = new IconMenuPart(host, *gpu_, [](const std::string &key) { return iconPathFor(key); }, [this](const ui::ShellAction &a) {
        shellAct(a);
        skiaBarSync();
    });
}

void Interface::iconMenuSync(const ui::PopoutFrame &frame, bool overview) {
    if (!iconMenu_) return;
    // Its icon went (the window closed or was minimized, the pin was taken off or its app started).
    if (ms_rect r{}; iconMenu_->isOpen() && !(skiaBar_ && skiaBar_->targetRect(iconMenu_->key(), r))) iconMenu_->close();
    ui::IconMenuConfig c;
    c.frame() = frame;
    c.menu.glass = frame.theme.glass;
    c.menu.windows = dockWindows();
    c.menu.catalog = apps_ ? apps_->get() : nullptr;
    c.menu.browserTabs = browserTabs_;
    c.desktopGlyph = builtinBar() && !topBarLayout();
    iconMenu_->update(c, overview);
    iconMenu_->setGlass(popoutGlass(frame.theme, iconMenu_->box()));
}

// Everything else that hangs from the bar goes: one at a time.
void Interface::barPopoutsClose() {
    broadcast("EVENT:SHELL_OPEN close panels");
    skiaBar_->closeMenu();
    if (skiaStart_) skiaStart_->close();
    if (skiaCal_) skiaCal_->close();
    if (skiaMedia_) skiaMedia_->close();
    if (skiaControl_) skiaControl_->close();
    if (skiaPalette_) skiaPalette_->close();
    if (skiaTrayMenu_) skiaTrayMenu_->close();
    barCardsClose();
}

// `clicked`: by its icon, whose second click shuts it.
bool Interface::iconMenuOpen(const std::string &key, const std::string &kind, const std::string &id, bool clicked) {
    if (!iconMenuBar()) return false;
    barPopoutsClose();
    ui::hero::Launch from;
    ms_rect r{};
    if (skiaBar_->targetRect(key, r)) from.origin = r, from.hasOrigin = true, from.originRadius = skiaBar_->targetRadius(key);
    if (clicked) iconMenu_->clicked(key, kind, id, from);
    else iconMenu_->open(key, kind, id, from);
    skiaBarSync();
    return true;
}

std::string Interface::iconMenuMsg() const {
    if (!iconMenu_ || !iconMenu_->isOpen()) return "iconmenu shut";
    const ms_rect b = iconMenu_->box();
    return "iconmenu " + iconMenu_->key() + " " + std::to_string(b.x) + "," + std::to_string(b.y) + " " + std::to_string(b.w) + "x" + std::to_string(b.h) + (iconMenu_->confirming() ? " asking" : "");
}

}  // namespace stillwater::iface

#endif
