// The command palette, drawn by the plugin with Skia: PaletteBody.qml,
// CalcRow.qml and their hosts (CommandPaletteWindow.qml, TopBarPalette.qml)
// in the preview-rs shell, to the same measures:
//
//   header    the search box (40 px): the committed levels as chips
//             (Settings › Dark mode), then what's typed at this level
//   chips     the modules the query found something in, with counts; a tap
//             narrows the list to one
//   results   section titles, rows of 52 px (28 compact): icon, title,
//             description, a Tab keycap on the selected row with a menu, a
//             chevron on a branch; the selected row's menu unfolds in place
//             (Tab), the rest dimming
//   calc      the calculator's one row instead of results: the answer to what
//             is typed, unfolding into its other forms
//
// Where it opens: in the top bar layout a drop out of the bar's middle
// segment (the clock's), which the calendar drops from too, so opening one
// takes the other's sheet over; in the sidebar layout a card at the screen's
// top edge, centred. The canvas is as tall as the palette gets; the core
// springs the box to what the results need (hero::Sheet::setBoxHeight).
//
// What it shows and decides is services/palette_controller.hpp (the model
// is the shell's providers mirrored, searched here: no keystroke waits on
// telemetry-service). Keys come from the compositor while it's open; Super,
// Alt chords and the system keys go past it (a Super tap closes it).
#pragma once

#include "shell_ui/base/popout_frame.hpp"
#include "stillwater/plugin.hpp"
#include "services/palette_controller.hpp"
#include "services/palette_model.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/popouts/calendar_popout.hpp"
#include "shell_ui/popouts/timer_rules.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/ui.hpp"

#include "include/core/SkRefCnt.h"

#include <functional>
#include <map>
#include <string>

class SkImage;

namespace stillwater::ui {

class Gpu;

struct PaletteConfig : PopoutFrame {
    bool detached = false; // the sidebar layout: a card of its own at the top edge
    bool operator==(const PaletteConfig &) const = default;
};

class CommandPalette {
public:
    CommandPalette(const Host &host, Gpu &gpu, svc::PaletteController &ctl, svc::PaletteModel &model,
                   std::function<std::string(const std::string &)> iconPath);
    ~CommandPalette();

    // After anything that may have queued controller actions (the interface sends them).
    void setAfterInput(std::function<void()> f) { afterInput_ = std::move(f); }
    // Ctrl+C on a selection (the calculator's copy is an action), Ctrl+V.
    void setClipboard(std::function<void(const std::string &)> copy, std::function<void()> paste) {
        copy_ = std::move(copy), paste_ = std::move(paste);
    }

    // The settings timers (myshell-settingsd's, as the clock popout has them), and where the
    // card's verbs go ("start", "update", "cancel", "keep", "schedule"; the daemon's
    // `DO timers <verb> <args>`). Choosing a setting under `timer` opens its card here
    // (TimerEditor.qml's rules: shell_ui/popouts/timer_rules.cpp); a schedule opens the card on it.
    void setTimers(const std::vector<TimerSetting> &settings, const std::vector<PopoutTimer> &timers,
                   const std::vector<PopoutSchedule> &schedules);
    void setTimerAction(std::function<void(const std::string &, const std::string &)> f) { timerAct_ = std::move(f); }
    bool openTimer(const std::string &key, bool repeat = false);  // false: no such setting (yet)
    bool openSchedule(const std::string &id);                     // false: no such schedule
    bool timerOpen() const { return timerMode_; }

    bool isOpen() const { return open_; }
    uint32_t fieldPresses() const { return fieldPresses_; }  // for the on-screen keyboard
    void open();
    void close();
    void dismiss();  // gone at once (another sheet took it over)
    void update(const PaletteConfig &cfg);
    // The mirror changed (a push) or the controller did outside a key: repaint, resize.
    void refresh();
    void pasted(const std::string &text);
    bool timer(ms_handle t);
    bool settled(ms_handle node);
    void setLaunch(const hero::Launch &l) { launch_ = l; }
    bool closingShape(hero::Taken &t) const { return heroSheet_.shape(t); }
    ms_rect box() const;
    void setGlass(uint32_t material);

    bool contains(double x, double y) const;
    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    bool axis(double dy, int32_t v120y, uint32_t source);
    bool key(uint32_t sym, uint32_t mods);
    void keyUp(uint32_t sym);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }

private:
    struct RowGeo {
        float y = 0, h = 0;     // in the list's content
        float header = 0;       // the section title above it (0: none)
        float rowH = 0;         // the row's own header (52, 28)
    };
    float width() const { return cfg_.detached ? 600.f : 640.f; }
    float left() const { return std::max(0.f, (float(cfg_.screenWidth) - width()) / 2); }
    bool framed() const;
    float pad() const { return framed() ? 8.f : 0.f; }
    float islandRadius() const { return std::max(cfg_.radius - 10.f, 4.f); }
    float rowRadius() const { return framed() ? std::max(islandRadius() - pad(), 3.f) : kit::radiusSm; }
    float chipsH() const;
    float listTop() const;
    float calcHeight() const;
    float contentHeight();  // the card: header, chips, the list at its limit
    void layoutRows();
    void retarget();
    void place();
    hero::Spec heroSpec() const;
    void damageAll();
    void destroyNode();
    void afterInput();
    void syncText();
    bool handleKey(uint32_t sym, uint32_t mods);
    void repeatStart(uint32_t sym, uint32_t mods);
    void repeatStop();
    void ensureVisible();
    void onEvent(const kit::Event &e);
    void pointerSelects();
    sk_sp<SkImage> icon(const std::string &icon);

    void draw();
    void drawHeader();
    void drawChips();
    void drawList();
    void drawRow(int i, const RowGeo &g, float x, float w);
    void drawCalc(float x, float y, float w);
    void drawMatched(const std::string &s, const std::u32string &fold, float x, float baseline, float maxW, kit::Font f,
                     Rgba color, Rgba hot);
    void drawTimer();
    void closeTimer();
    bool timerKey(uint32_t sym, uint32_t mods);
    void timerCommit();
    void timerSetDuration(bool on);
    int64_t timerEnd(int64_t now) const;
    bool timerWindow(timerrules::Repeat &w, std::string *why) const;  // Repeat: the window it would save
    void timerSetRepeat(bool on);
    void timerAfterEdit();
    void timerSend(const std::string &verb, const std::string &args);
    float drawTimerRepeat(float x0, float y, float w);
    const TimerSetting *timerSetting() const;
    const PopoutTimer *timerRunning() const;
    const PopoutSchedule *timerSchedule() const;
    void drawKeycap(const std::string &label, const std::string &icon, float right, float cy, bool filled, float opacity);

    const Host &host_;
    Gpu &gpu_;
    svc::PaletteController &ctl_;
    svc::PaletteModel &model_;
    std::function<std::string(const std::string &)> iconPath_;
    std::function<void()> afterInput_, paste_;
    std::function<void(const std::string &)> copy_;
    PaletteConfig cfg_;
    ms_handle canvas_ = 0, closeTimer_ = 0, blinkTimer_ = 0, repeatTimer_ = 0, copiedTimer_ = 0;
    bool open_ = false, placed_ = false, landed_ = false;
    uint32_t material_ = MS_MATERIAL_NONE;
    hero::Sheet heroSheet_;
    hero::Launch launch_;
    float boxH_ = 0;
    kit::LineEdit edit_;
    uint32_t fieldPresses_ = 0;
    uint64_t textRev_ = ~0ull;
    std::vector<RowGeo> geo_;
    float rowsH_ = 0;
    float scroll_ = 0;
    int shownCurrent_ = -2;
    double px_ = -1, py_ = -1;
    std::string lastOver_;
    uint32_t repeatSym_ = 0, repeatMods_ = 0, repeatChar_ = 0;
    bool repeating_ = false;
    kit::Ui ui_;
    std::map<std::string, sk_sp<SkImage>> icons_;
    int iconBudget_ = 0;
    bool iconFailed_ = false;
    // The timer card (over the list while a setting's timer is being set).
    bool timerMode_ = false, tDuration_ = false;
    std::vector<TimerSetting> settings_;
    std::vector<PopoutTimer> timers_;
    std::vector<PopoutSchedule> schedules_;
    std::function<void(const std::string &, const std::string &)> timerAct_;
    std::string tKey_, tId_, tSchedId_;  // the setting; the running timer or the schedule being edited
    // Repeat (a schedule): on by Ctrl+R / the chip, or by typing a window ("weekdays 9-17",
    // tRepeatAuto_: typing a plain end again turns it back off). tWin_ is the window the chips
    // and steppers set; a typed one wins over it.
    bool tRepeat_ = false, tRepeatAuto_ = false;
    timerrules::Repeat tWin_;
    int tValue_ = 0, tH_ = 1, tM_ = 0, tField_ = 0;
    kit::LineEdit endEdit_;
    float tHeight_ = 430, tScroll_ = 0;
};

}  // namespace stillwater::ui
