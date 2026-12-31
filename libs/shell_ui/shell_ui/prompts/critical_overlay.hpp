// The critical overlay: the one place for cards the user must answer or see (the polkit
// prompt, and what other processes ask for over myshell-wm.sock: OVERLAY_SHOW, ipc in
// ui/overlay_glue.cpp).
//
// Every card that is up shows, as one column: the highest priority at the top, each its own
// canvas (its own shadow and rim), sliding up when one above it leaves. A column taller than
// the screen scrolls (the wheel over a gap or over a card's own non-scrolling part).
//
// A card is modal or not:
//   modal      the backdrop (transparent: the pointer is still the overlay's; translucent: a
//              dim, alpha 0..1, 0.6 by default; opaque: nothing behind shows) is the highest
//              modal card's, the column is centred, and the overlay holds all input: the
//              pointer, the wheel and every key (the compositor's key hook, so no client
//              reads what is typed). The top modal card has the keyboard.
//   non-modal  with no modal card up there is no backdrop: the column sits at the top centre,
//              the pointer is the overlay's only over a card, and keys only after a click into
//              one (a click anywhere else gives them back).
//
// While a card has the keyboard or a modal one is up, the core sends that input here and nowhere
// else (host.secureInput: no client, no other reader of the devices, nothing made up), and no card
// is in a screen capture (a plain box is).
//
// Non-modal cards can be hidden (the hide button, while no modal card is up and something can
// bring them back: OverlayConfig::canHide, the bar's `overlay` status icon) and arrive hidden
// (quiet); reveal() shows them again. A modal card never hides.
//
// No process is trusted more than another: what a client asks for always carries a close
// button (NoticeContent draws it whatever the request says), so nothing can hold the screen.
#pragma once

#include "stillwater/plugin.hpp"
#include "shell_ui/prompts/card_words.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/ui.hpp"
#include "ui/motion.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace stillwater::ui {

class Gpu;

enum class Backdrop { Transparent, Translucent, Opaque };
bool parseBackdrop(std::string_view word, Backdrop &out);

// What the overlay tells a card before each draw and each input call.
struct CardState {
    bool focused = false;    // it has the keyboard
    bool canHide = false;    // a hide button is wanted (non-modal, nothing modal up, a way back exists)
    bool revealing = false;  // mid-resize: the overlay paints the card's background and border
    uint64_t now = 0;        // host.timeMs()
    std::string wheel;       // for axis(): the card's kWheel region under the pointer ("" none)
};

// Whether something is being typed into: for the on-screen keyboard (glue/osk_glue.cpp).
enum class Typing { None, Text, Secret };

// What a card shows. draw() lays out and paints (it is also run against a 1x1 canvas to
// measure) and returns the card's height for width W.
class OverlayContent {
public:
    virtual ~OverlayContent() = default;
    virtual float width(float screenW) const;
    virtual float radius() const { return 28; }
    virtual float draw(kit::Ui &ui, float W) = 0;
    virtual void click(const kit::Event &) {}
    virtual void key(uint32_t /*sym*/, uint32_t /*mods*/) {}
    // A key that isn't for it although it has the keyboard: the shell's own keys may have it (no client ever does).
    virtual bool lets(uint32_t /*sym*/, uint32_t /*mods*/) const { return false; }
    // A scroll over the card: true when the card took it (its own list), false lets the
    // column scroll.
    virtual bool axis(double /*dy*/) { return false; }
    virtual float offsetX() const { return 0; }  // a shake
    virtual CardWords words() const = 0;
    // Its text field takes what is typed; how often that was pressed (its region is "field").
    virtual Typing typing() const { return Typing::None; }
    uint32_t fieldPresses = 0;
    // A caret or a countdown: the overlay repaints it every 500 ms while it is shown.
    virtual bool ticking() const { return false; }
    CardState state;
};

struct OverlayConfig {
    Theme theme;
    int32_t screenWidth = 0, screenHeight = 0;
    double scale = 1.0;
    float z = 3.0f;
    float topInset = 16;   // where a non-modal column starts (under the bar)
    bool canHide = false;  // the bar can show the hidden cards' icon
    bool operator==(const OverlayConfig &) const = default;
};

class CriticalOverlay {
public:
    using Id = uint64_t;
    static constexpr int kPriorityPolkit = 100, kPriorityDefault = 50, kPriorityClientMax = 90;

    CriticalOverlay(const Host &host, Gpu &gpu);
    ~CriticalOverlay();

    // The content is not owned: it stays alive until close(id). A quiet non-modal card starts
    // hidden; so does any non-modal card while others are hidden.
    Id show(OverlayContent *content, Backdrop b, float alpha = 0.6f, int priority = kPriorityDefault, bool modal = true,
            bool quiet = false);
    void close(Id id);
    void setBackdrop(Id id, Backdrop b, float alpha);
    // The content's size changed (instant: no resize curve) / its look changed.
    void relayout(Id id, bool instant = false);
    void damage(Id id);
    // The keyboard to a non-modal card, 0: to none, as a click would. Not while a modal one is up.
    void focus(Id id);

    // Non-modal cards off the screen and back.
    void hideNonModal();
    void reveal();
    void reveal(Id id);  // just this one back on the screen (a hung app you're waiting on)
    size_t hiddenCount() const;
    bool isHidden(Id id) const;
    // The hidden set changed (the bar's icon follows).
    void setChanged(std::function<void()> cb) { changed_ = std::move(cb); }

    bool isOpen() const;              // a card is on the screen
    bool modalUp() const;             // a modal card is on the screen: all input is the overlay's
    size_t depth() const { return stack_.size(); }
    Id focused() const;
    const OverlayContent *focusedContent() const;
    void update(const OverlayConfig &cfg);

    // Each returns true when the overlay took it: always while a modal card is up; otherwise
    // over a card (keys: while a card has the keyboard).
    bool pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    bool axis(double dy, int32_t v120y, uint32_t source);
    bool key(uint32_t sym, uint32_t mods);
    bool timer(ms_handle t);
    bool owns(ms_handle node) const;
    void paint(ms_handle node, const ms_canvas_target &t);
    std::string describe() const;  // msg plugin overlay

private:
    struct Entry {
        Id id = 0;
        OverlayContent *content = nullptr;
        Backdrop backdrop = Backdrop::Translucent;
        float alpha = 0.6f;
        int priority = kPriorityDefault;
        bool modal = true, hidden = false;
        ms_handle canvas = 0;
        std::unique_ptr<kit::Ui> ui;
        kit::Box box;  // on the screen, logical px
        // A height change is a reveal: the canvas holds the card's final layout (nothing in it
        // stretches or moves), its surface edge eases from the old height to the new one and
        // the content is cut to it. The canvas is as tall as the larger of the two meanwhile.
        Anim revealH, revealY;
        float canvasH = 0;
        bool revealing = false;
    };
    Entry *find(Id id);
    const Entry *find(Id id) const;
    Entry *at(double x, double y);
    Entry *topModal();
    const Entry *focusEntry() const;
    void sort();
    void layout(bool instant);
    void openCanvas(Entry &e);
    void closeCanvas(Entry &e);
    void placeCanvas(Entry &e);                 // its final box, no reveal
    void stepReveal(Entry &e, uint64_t now);  // this frame's edge (ends the reveal when it's there)
    void syncScrim(bool instant);
    void prepare(Entry &e);  // its CardState
    void damageEntry(Entry &e);
    void wantTick();
    void secure();  // which input is the overlay's alone now (host.secureInput)
    void notify() {
        if (changed_) changed_();
    }

    const Host &host_;
    Gpu &gpu_;
    OverlayConfig cfg_;
    std::vector<Entry> stack_;  // ascending priority: the top of the column is back()
    Id nextId_ = 1, focus_ = 0, hover_ = 0, pressed_ = 0;
    kit::Ui measure_;
    uint32_t secured_ = 0;  // MS_SECURE_*, as last told
    ms_handle scrim_ = 0, tick_ = 0;
    float scroll_ = 0;
    double px_ = -1e6, py_ = -1e6;
    std::function<void()> changed_;
};

// A client's card: an icon, a title, a body, an optional pick list and text field, buttons,
// and always a close button (the emergency exit) in its corner. Escape is the close button too.
struct NoticeItem {
    std::string id, text, subtitle, icon;
};
struct NoticeSpec {
    std::string icon = "warning", title, body;
    std::vector<std::pair<std::string, std::string>> buttons;  // {id, label}; the last is the filled one
    bool destructive = false;                                   // the filled button in the error colour
    std::vector<NoticeItem> items;                              // a pick list
    bool multi = false;                                         // checkboxes: several picks
    std::vector<std::string> selected;                          // picked at the start
    bool input = false;                                         // a one-line text field
    std::string placeholder, text;
    bool password = false;                                      // dots (hold the eye to see it)
    std::string requester;                                      // the program that asked for the card ("": the system)
};

class NoticeContent : public OverlayContent {
public:
    // action: a button's id, "select" (a row picked in a list without buttons), "close" (the
    // close button, Escape), "hide" (the hide button: not an answer).
    explicit NoticeContent(NoticeSpec spec, std::function<void(const std::string &action)> onAction);
    void setSpec(NoticeSpec spec);
    const NoticeSpec &spec() const { return spec_; }
    // A countdown under the buttons (host ms; 0: none).
    void setDeadline(uint64_t ms) { deadline_ = ms; }
    // Anything the user did to the card (the glue restarts its timeout).
    void setActivity(std::function<void()> cb) { onActivity_ = std::move(cb); }
    // Ctrl+V in the field: the owner fetches the clipboard and calls pasted().
    void setPaste(std::function<void()> cb) { onPaste_ = std::move(cb); }
    void pasted(const std::string &text);

    float width(float screenW) const override;
    float draw(kit::Ui &ui, float W) override;
    void click(const kit::Event &e) override;
    void key(uint32_t sym, uint32_t mods) override;
    bool axis(double dy) override;
    CardWords words() const override;
    bool ticking() const override { return deadline_ != 0 || (spec_.input && state.focused); }
    Typing typing() const override { return !spec_.input ? Typing::None : spec_.password ? Typing::Secret : Typing::Text; }

    // What the answer carries: the picked ids (in list order) and the field's text.
    bool hasResult() const { return !spec_.items.empty() || spec_.input; }
    std::vector<std::string> picked() const;
    const std::string &fieldText() const { return field_.text; }

private:
    void fire(std::string action);
    void activity() {
        if (onActivity_) onActivity_();
    }
    void submit();  // Enter, a double click: the filled button, else "select"
    void moveCursor(int to);
    NoticeSpec spec_;
    std::function<void(const std::string &)> onAction_;
    std::function<void()> onActivity_, onPaste_;
    std::vector<char> checked_;  // per item
    int cursor_ = -1;            // the keyboard's row
    float listScroll_ = 0, listView_ = 0, rowH_ = 40;
    kit::LineEdit field_;
    uint64_t deadline_ = 0, lastClickAt_ = 0;
    int lastClickRow_ = -1;
};

}  // namespace stillwater::ui
