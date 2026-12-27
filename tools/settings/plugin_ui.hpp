// A package's own settings page (parts.settings, WIT world settings-ui), drawn inside one of Settings' pages: the space
// under Desktop's list of bars, or a page of its own (settingsPages "from": "settings.wasm"). docs/plugins.md "Drawn
// settings".
//
// It has its settings, drawing, input and timers, and for a bar its height and switches (bar-settings). No storage: Settings
// has no pass for it. A confined package's sends nothing out: no notifications, no open-url (plugins::classConflict
// counts on it). A call that takes too long or fails ends it (error()); the page shows Settings' own rows instead.
#pragma once

#include "plugins/draw.hpp"
#include "plugins/package.hpp"
#include "stillwater/swr.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace settings {

class PluginUi final : public stillwater::plugins::draw::Owner {
public:
    // What the page may know and change of the package's bar in use.
    struct BarNow {
        std::string style;  // the manifest's id for it
        int thickness = 0, min = 0, max = 0;
        bool canFloat = false, floats = false, canShrink = false, shrinks = false;
    };
    struct Hooks {
        std::function<void()> wake;
        std::function<bool(BarNow &)> bar;                   // false: no bar of this package is in use
        std::function<void(uint32_t op, int value)> barSet;  // swr_bar_settings_op
        std::function<void(const std::string &)> copy;
        std::function<bool(const std::string &)> openUrl;    // false: it couldn't
        bool readOnly = false;
    };

    PluginUi(stillwater::plugins::Package pkg, const std::string &page, Hooks hooks);
    ~PluginUi() override;
    PluginUi(const PluginUi &) = delete;
    PluginUi &operator=(const PluginUi &) = delete;

    const std::string &error() const { return error_; }  // "" while it runs
    // Its height at this width, and one paint of it.
    float height(stillwater::ui::kit::Ui &ui, float w);
    void paint(stillwater::ui::kit::Ui &ui, const stillwater::ui::kit::Box &b);
    bool paintedSince();  // since the last call: a page no longer shown is let go

    bool event(const stillwater::ui::kit::Event &e);  // true: it was one of its hits
    bool typing() const { return !surface_.focusedField.empty(); }
    void stopTyping();
    bool key(uint32_t sym, uint32_t mods, const std::string &text);
    void ime(const std::string &text, const std::string &preedit, uint32_t before, uint32_t after);
    bool scroll(float x, float y, float dy);  // window coordinates: a text area under them took it
    bool textState(stillwater::plugins::draw::TextState &out) const;  // the caret in window coordinates

    void tick(uint64_t now);    // due timers, settings changed elsewhere
    uint64_t nextMs() const;    // when tick() is next wanted (UINT64_MAX: not)

    // draw::Owner
    stillwater::plugins::draw::Surface *surface(uint64_t cookie) const override;
    const stillwater::ui::Theme &theme() const override;
    bool blinded() const override { return !pkg_.system && !confined_; }
    float windowRadius() const override { return 12.f; }
    float scale() const override;
    stillwater::ui::Gpu *gpu() const override;
    uint64_t nowMs() const override;
    swr_status call(const char *what, const std::function<swr_status()> &f) override;
    void log(int severity, const std::string &line) override;
    void frameWanted(stillwater::plugins::draw::Surface &s) override;
    void closeWanted(stillwater::plugins::draw::Surface &) override {}
    void copyText(const std::string &text) override;

private:
    struct Timer {
        uint32_t id, ms;
        bool repeat;
        uint64_t due;
    };
    void callbacks();
    void load(const std::string &page);
    void fail(const std::string &why);
    int32_t barSettings(uint32_t op, uint32_t value, swr_out *out);
    // While the person's click, drag or key is passed on: what only they may ask for works then.
    struct Acting;

    stillwater::plugins::Package pkg_;
    bool confined_ = false;
    Hooks hooks_;
    std::unique_ptr<stillwater::plugins::SettingsStore> store_;
    swr_host host_{};
    mutable stillwater::plugins::draw::Surface surface_;
    std::string error_;
    bool inCall_ = false, acting_ = false, painted_ = false;
    std::vector<Timer> timers_;
    uint32_t nextTimer_ = 1;
    uint64_t nextStoreLook_ = 0;
    stillwater::ui::Theme noTheme_{};
    stillwater::ui::kit::Ui *ui_ = nullptr;
    stillwater::ui::kit::Box at_;  // where it was last painted, in the window
};

}  // namespace settings
