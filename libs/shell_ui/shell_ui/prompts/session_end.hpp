// The power menu and the session end (log out / restart / shut down) as a card on the critical
// overlay, in place of the shell's SessionEndOverlay.qml. The state lives in the glue
// (ui/session_glue.cpp); this only draws it and reports what was pressed.
//
//   menu     Log out / Restart / Shut down tiles, a lock button in the top left corner
//   confirm  the open apps and a countdown that confirms by itself
//   closing  each app's row ticks over as it closes
//   blocked  the apps that didn't close: Cancel, Try again, <Verb> anyway
//   ending   the command runs; nothing to press
//
// A hung app's icon carries a red exclamation mark: it can't answer the close, so the choice is
// to cancel and deal with it, or end anyway.
#pragma once

#include "shell_ui/base/app_icons.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"
#include "ui/motion.hpp"

#include <functional>
#include <string>
#include <vector>

namespace stillwater::ui {

struct SessionRow {
    std::string key, name, icon;  // icon: the AppIcons key (the app id)
    int windows = 1;
    std::string status;           // open closing closed prompting failed
    bool hung = false;
    bool operator==(const SessionRow &) const = default;
};

struct SessionView {
    std::string phase = "menu", action = "logout";
    std::vector<SessionRow> rows;
    int countdown = 30, confirmSeconds = 30;
    int uploads = 0;  // Google Drive files still going up
    bool canSwitch = false;  // others can be switched to: the menu has "Switch user"
    bool operator==(const SessionView &) const = default;
};

class SessionEndContent : public OverlayContent {
public:
    // action: logout|restart|shutdown (a menu tile), lock, confirm, cancel, now, retry.
    SessionEndContent(const Host &host, Gpu &gpu, std::function<void(const std::string &)> onAction);
    void setView(SessionView v);
    const SessionView &view() const { return v_; }

    float width(float screenW) const override;
    float draw(kit::Ui &ui, float W) override;
    void click(const kit::Event &e) override;
    void key(uint32_t sym, uint32_t mods) override;
    bool axis(double dy) override;
    CardWords words() const override;
    bool ticking() const override { return v_.phase == "confirm"; }

private:
    void fire(std::string a);
    int menuCount() const;
    std::vector<std::pair<std::string, std::string>> buttons() const;  // {id, label}; "now" at the left, the last of the rest filled
    SessionView v_;
    std::function<void(const std::string &)> onAction_;
    AppIcons icons_;
    int menuIndex_ = -1;
    float scroll_ = 0, view_ = 0;
    Anim phaseAlpha_{1.f};
    bool seenView_ = false;
    bool fadeArmed_ = false;
};

}  // namespace stillwater::ui
