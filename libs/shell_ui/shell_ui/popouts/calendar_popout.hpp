// The clock's popout drawn by the plugin with Skia: the shell's calendar
// popout (shell/UI/CalendarPopout.qml and calendar/*, media/MediaColumn.qml
// and PlayerCard.qml) as one sheet that grows out of the top bar under the
// clock, to the same measures:
//
//   header   the time, the weekday and the date; close
//   left     one card (300 wide): the month (title, "Today", chevrons, the
//            weekday letters, 42 days with the selected day on the brand
//            gradient and a dot under days with events) over a divider and
//            the agenda (the selected day and the six after it, by section)
//   right    a column (340 wide) of the settings Timers (calendar_timers.cpp:
//            the running ones, a picker of settings, an editor: value, span),
//            with a Media tab while a player exists (Media opens when one
//            is playing). Media is one card per player (scrolling): playing (or within the audio-focus cooldown
//            after) a full card (source line, art, title, artist, times and a
//            thin seek line, previous / play / next), else a compact row; the
//            two fold into each other
//
// Not here: the Reminder (dropped), the timers' Repeat (schedules) and typed
// end time (the command palette's `timer` has them), the Music app's own card (a player saying it
// has videos: its Audio|Video choice and up-next list), the app's icon on
// the source line (its glyph stands in).
//
// Deliberately simple where the Qt popout was not: it opens on a click on
// the clock or the media button and closes on Escape, the close button, a
// click anywhere outside it, or the clock again. No hover to open, no leave
// to close, no takeover timing; opening another bar panel closes it.
//
// The canvas is the panel's final size; the grow is the plugin's own spring
// (the "standard" curve, firm) revealing it from the bar's edge, square at
// the top, rounded at the bottom. Content is uncovered in place, never
// stretched. While anything moves (the grow, a hover wash, a card folding,
// a drag) the whole canvas is repainted each frame; at rest nothing is.
//
// Drawn with the kit (ui/kit: the SDK's IconButton, PlayButton, StateLayer,
// the shell's ThinSlider): the drawing places the pointer's targets too.
#pragma once

#include "shell_ui/base/popout_frame.hpp"
#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/popouts/timer_types.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/motion.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/ui.hpp"
#include "shell_ui/popouts/media_popout.hpp"

#include "include/core/SkRefCnt.h"

#include <functional>
#include <string>
#include <vector>

class SkCanvas;
class SkImage;

namespace stillwater::ui {

class Gpu;

struct PopoutEvent {
    std::string summary, color;  // "#rrggbb", or empty
    int64_t startMs = 0, endMs = 0;
    bool allDay = false;
    bool operator==(const PopoutEvent &) const = default;
};

struct PopoutConfig : PopoutFrame {
    std::vector<PopoutEvent> events;
    std::vector<PopoutTimer> timers;
    std::vector<TimerSetting> settings;
    bool operator==(const PopoutConfig &) const = default;
};

class CalendarPopout {
public:
    CalendarPopout(const Host &host, Gpu &gpu);
    ~CalendarPopout();

    void act(const PopoutAction &a) { if (handler_) handler_(a); }
    void setHandler(std::function<void(const PopoutAction &)> h) { handler_ = std::move(h); }

    bool isOpen() const { return open_; }
    // The field of a timer's end was pressed, so somebody means to type (0: not since it is there). For the on-screen keyboard.
    uint32_t fieldPresses() const { return open_ && mode_ == 2 && !durationMode_ ? fieldPresses_ : 0; }
    void open();
    void close();
    void toggle() { isOpen() ? close() : open(); }
    // Open on the Timers column (the command palette's `timer`): with a setting's key, its
    // editor; with "", the running timers.
    void openTimers(const std::string &key);
    // The theme, the screen, the timers or the events changed.
    void update(const PopoutConfig &cfg);
    bool timer(ms_handle t);
    // The core's box for this popout landed or shut (Interface::onSettled).
    bool settled(ms_handle node);
    // How the next open() is reached: the button it grows out of, a sheet it takes over.
    void setLaunch(const hero::Launch &l) { launch_ = l; }
    // A sheet closing in this click, where it has got to (see hero::Sheet::shape).
    bool closingShape(hero::Taken &t) const { return heroSheet_.shape(t); }
    // Gone at once (another sheet took it over).
    void dismiss();
    // Where the sheet is (output px; empty while shut), and what shows through its card.
    ms_rect box() const;
    void setGlass(uint32_t material);

    // Output-local logical px. button() is true when the press or release
    // is the sheet's (inside it); false means it was outside (a press
    // closes it first and goes on to whoever is under it).
    bool contains(double x, double y) const;
    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    // A scroll over the sheet (the agenda, the timer column):
    // true when it was the sheet's.
    bool axis(double dy, int32_t v120y, uint32_t source);
    // True: taken (Escape closes it; arrows move the month).
    bool key(uint32_t sym, uint32_t mods);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }

    std::string stash() const;
    void adopt(std::string_view stash);
    void release() { canvas_ = 0; }

private:
    struct Geometry {
        float w = 0, h = 0, x = 0, y = 0;  // y: the canvas's top (the config's, or off the sidebar's bar)
        float off = 0;  // the box's top in the canvas (over the bottom bar the box stands on its bottom)
    };
    struct AgendaList {
        struct Row {
            bool section = false, empty = false;
            std::string text, time, color;
            float y = 0, h = 0;
        };
        std::vector<Row> rows;
        float height = 0;
    };

    float maxHeight() const;
    float contentHeight() const;
    float targetHeight() const;
    void retarget();

    float agendaMaxScroll() const;
    float timerMaxScroll() const;
    float pickMaxScroll() const;
    float editMaxScroll() const;

    Geometry geometry() const;
    AgendaList buildAgenda() const;
    bool hasEvents(int y, int m, int d) const;
    void place();
    hero::Spec heroSpec() const;
    void damageAll();
    bool animating(uint64_t now) const;
    void draw(const Geometry &g);
    void drawHeader(const Geometry &g);
    void drawMonth();
    void drawAgenda();
    void drawRunningTimers();
    void drawTimerPick();
    void drawTimerEdit();
    void timerAction(const std::string &verb, const std::string &args) { act({"timer", verb, 0, 0, args}); }
    void editTimer(const std::string &key);
    void backToList();
    // The editor (TimerEditor.qml): its keys, the end it asks for, and the commit.
    bool editKey(uint32_t sym, uint32_t mods);
    void commitEdit();
    void setDurationMode(bool on);
    void stepDuration(int field, int dir);
    int64_t editEnd(int64_t now) const;  // epoch ms, -1 when the entry can't be read
    const TimerSetting *settingFor(const std::string &key) const;
    const PopoutTimer *timerFor(const std::string &key) const;
    void onEvent(const kit::Event &e);
    void moveMonth(int delta);
    void today();
    void destroyNode();
    float cardRadius() const;
    float elementRadius(float h) const;

    const Host &host_;
    Gpu &gpu_;
    PopoutConfig cfg_;
    ms_handle canvas_ = 0;
    ms_handle closeTimer_ = 0, tickTimer_ = 0;
    bool open_ = false, placed_ = false, landed_ = false;
    float boxH_ = 0.f;
    uint32_t material_ = MS_MATERIAL_NONE;
    hero::Sheet heroSheet_;
    bool adoptedOpen_ = false;  // reloaded while open: the core's reveal is this sheet's, once placed
    hero::Launch launch_;
    float texW_ = 0, texH_ = 0;
    int viewYear_ = 0, viewMonth_ = 0;  // month 1..12
    int selYear_ = 0, selMonth_ = 0, selDay_ = 0;
    int todayYear_ = 0, todayMonth_ = 0, todayDay_ = 0;
    float agendaScroll_ = 0, timerScroll_ = 0, pickScroll_ = 0, editScroll_ = 0, editContentH_ = 0;
    // The right column: mode 0 list, 1 pick a setting, 2 edit.
    int mode_ = 0;
    std::string editKey_, editId_;
    uint32_t fieldPresses_ = 0;
    int editValue_ = 0, durH_ = 1, durM_ = 0;
    kit::LineEdit endEdit_;      // the typed end ("18:00", "6pm", "45m")
    bool durationMode_ = false;  // FOR (hours and minutes) rather than UNTIL
    int durField_ = 0;           // the stepper Up/Down move: 0 hours, 1 minutes
    double px_ = 0, py_ = 0;
    std::string clockText_;
    kit::Ui ui_;
    std::function<void(const PopoutAction &)> handler_;
};

}  // namespace stillwater::ui
