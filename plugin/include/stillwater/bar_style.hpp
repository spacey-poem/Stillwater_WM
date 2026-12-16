#pragma once
// Bar styles: the shell's bar and the frame its popouts hang in, as plugins.
//
// A style is a bar (a ui::BarView: it lays itself out, paints its canvas, hit-tests and reports
// where each popout opens) plus a spec saying where it sits and how the popouts are framed:
// fused to the bar's inner edge (square at the bar, fillets joining them) or detached island
// cards. The popouts' content is the same whatever the style; only the frame differs.
//
// The built-in styles (the top bar, the islands, the side bar, the bottom bar) are registered
// in the interface layer itself. Installable ones are .so files exporting
// stillwater_bar_style_create (STILLWATER_BAR_STYLE_PLUGIN below), loaded from
// $XDG_DATA_HOME/stillwater/bar-styles/, /usr/local/lib/stillwater/bar-styles/ and
// /usr/lib/stillwater/bar-styles/ (owned by you or root, not group/other writable), or from the
// paths in $STILLWATER_BAR_STYLES. They are read when the interface layer (re)loads.
//
// The bar's input is BarModel (ui/topbar.hpp): the workspaces and their windows, the status
// icons, what's playing, the pins and the quick actions, already gathered by the host. A style
// draws what it likes of it; the keys it reports from hovered() / targetRect() ("start",
// "clock", "status:<key>", "media", "quick:<n>", "cell:<window>", ...) are what the host opens
// popouts and runs actions for.

#include "ui/topbar.hpp"

#include <functional>
#include <string>

namespace stillwater::bar {

// The screen edge the bar sits along.
enum class StyleEdge { Top, Bottom, Left, Right };

// How the popouts are framed.
enum class PopoutFrame {
    Fused,   // dropped out of the bar's inner edge: square there, the far corners and the fillets
             // that join it to the bar growing as it opens (the top bar's drops, the side bar)
    Island,  // detached cards with all four corners, a gap off the bar (the islands)
};

struct BarStyleSpec {
    std::string id;           // [a-z0-9_-]+, what the shell_layout.conf line and SET_BAR_STYLE name
    std::string title;        // shown in Settings > Desktop > Layout
    std::string description;  // one line under it
    StyleEdge edge = StyleEdge::Top;
    // Left / Right only: the bar follows Settings' bar edge (right or left) instead of `edge`.
    bool mirrorable = false;
    PopoutFrame frame = PopoutFrame::Fused;
    // The overview and workspace swipes run in a row (else a column).
    bool horizontalWorkspaces = true;
    // Logical px the bar keeps off the tiled area along its edge (0: the host's default for
    // that edge: the compact strip on top, the dock's width on a side or the bottom).
    int thickness = 0;
    int position = 100;  // ordering in Settings
};

// What a style is given to build its bar with.
struct BarStyleContext {
    const Host &host;                                     // the compositor (plugin.hpp)
    ui::Gpu &gpu;                                         // the shared Skia GPU context
    std::function<std::string(const std::string &)> iconPath;  // an app id / icon key -> file
};

class BarStylePlugin {
public:
    static constexpr int kApiVersion = 2;  // 2: BarGroup::fixed

    virtual ~BarStylePlugin() = default;
    virtual int apiVersion() const { return kApiVersion; }
    virtual std::string version() const { return "1.0.0"; }
    virtual BarStyleSpec spec() const = 0;
    // A new bar; the host owns it and deletes it before this plugin goes.
    virtual ui::BarView *create(const BarStyleContext &ctx) = 0;
};

}  // namespace stillwater::bar

#define STILLWATER_BAR_STYLE_PLUGIN(ClassName)                        \
    extern "C" __attribute__((visibility("default")))                 \
    stillwater::bar::BarStylePlugin *stillwater_bar_style_create() {  \
        return new ClassName();                                       \
    }
