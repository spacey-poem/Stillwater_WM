// An app window's frame (docs/plugins.md "Apps: frames", WIT sdk/wit/frame.wit). stillwater-app
// draws it round what the app draws, so every app's windows look and behave alike:
//
//   pieces    up to four glass pieces round the opaque content: a top bar and a bottom bar (the
//             bar material: the theme's window bar colour over the blur) and a left and a right
//             pane (the shelf material: its surface colour, lighter). The bars run the window's
//             width; the panes stand between them; a seam marks each piece off. A "sheet" is all
//             glass: a top bar over shelf. The window asks for blur over all of itself
//             (ext-background-effect-v1); with blur off every piece is opaque, still apart. "split": the
//             left pane goes up to the window's top, the bar over the content alone (kit/window_chrome.hpp).
//   chrome    the title, the window buttons (at the end the person chose; a popout only close), the
//             left pane's fold button and its pages. Drawn after the app: its hits ("frame/...")
//             are on top.
//   areas     where the app draws its own controls: content, header, left, right, bottom (area()).
//   moving    a press on the header row that no control took moves the window; a double click
//             maximizes it.
//   narrow    the right pane goes first, then the left folds to a rail.
//   kept      the left pane folded or open and the page shown, per package and window, in
//             $XDG_STATE_HOME/stillwater/app-frames (never in the plugin's own storage).
#pragma once

#include "plugins/package.hpp"
#include "ui/kit/ui.hpp"
#include "ui/kit/window_chrome.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace swapp {

namespace kit = stillwater::ui::kit;

class Frame {
public:
    // `key`: "<package id>/<window id>", what its state is kept under. `popout`: only a close button.
    Frame(const stillwater::plugins::FrameDecl &d, std::string key, bool popout);

    static constexpr float kHeader = 52, kRail = 68;

    // What the chrome shows this paint.
    struct Look {
        std::string title;    // the window's title (manifest)
        std::string appTitle; // the app's name (the sidebar's top row)
        std::string appIcon;  // a kit glyph name, "" none
        bool glass = false;   // the compositor blurs behind the window
        bool maximized = false;
        bool focused = true;
    };

    // Lays the frame out for a W x H window (eases the sidebar); before paintBack.
    void layout(kit::Ui &ui, float W, float H, const Look &look);
    // The glass tints, the opaque content, the seams: before the app paints.
    void paintBack(kit::Ui &ui, const Look &look);
    // The title, the buttons, the sidebar's pages: after the app paints.
    void paintChrome(kit::Ui &ui, const Look &look);

    // One of the areas (frame.wit) as laid out last; nullopt when the style has none.
    std::optional<kit::Box> area(std::string_view name) const;
    // Where its parts are, for the keyboard and a screen reader: after layout(), before anything is drawn ("frame/top", ...).
    void tellAreas(kit::Ui &ui) const;
    // The opaque part (the window's opaque region while it has glass).
    kit::Box opaque() const;
    bool animating() const { return animating_; }

    // A press or click on one of the frame's hits ("frame/..."): what to do.
    enum class Act { None, Move, Minimize, Maximize, Close, Page, Repaint };
    Act event(const kit::Event &e, uint64_t nowMs);
    // A press there that no control took moves the window (the header row).
    bool movesAt(float x, float y) const;
    // A press that moves it: true when it is the second of a double click (maximize instead).
    bool movePress(uint64_t nowMs);

    const std::string &page() const { return page_; }
    const std::string &title() const { return shownTitle_; }
    bool setPage(const std::string &id);  // false: no such page
    void setTitle(std::string t) { title_ = std::move(t); }

private:
    void save() const;
    const stillwater::plugins::FramePage *pageDecl(const std::string &id) const;

    stillwater::plugins::FrameDecl d_;
    std::string key_;
    bool popout_ = false;
    bool folded_ = false;
    std::string page_, title_;
    float W_ = 0, H_ = 0;
    bool narrow_ = false;              // too narrow for the open left pane: a rail
    bool animating_ = false;
    uint64_t lastMovePress_ = 0;
    // Laid out.
    kit::Box top_, bottom_, left_, right_, content_, back_, opaque_, headerFree_, leftFree_;
    float L_ = 0, R_ = 0, sideTop_ = 0;  // the panes' widths now (eased), where they start
    std::string shownTitle_;
    float titleX_ = 0, titleW_ = 0;
    kit::BarSlots slots_;              // the bar over a pane that folds
};

}  // namespace swapp
