// Bar styles (stillwater/bar_style.hpp): which one is in force, choosing one, and telling the
// shell and Settings. The bar itself is built in skiaBarStart (glue/topbar_glue.cpp) from the
// style in force.
//
// A style maps onto the layout words the rest of the interface layer reads (settings_.shellLayout,
// sideStyle, barEdge): its edge picks the family (top: "topbar", bottom: "bottombar", a side:
// "sidebar"), its frame the sidebar's look (fused: "bar", island: "islands"). The built-ins are
// exactly those words; an installable style also keeps its id in settings_.barStyle (saved as
// `style=<id>` on the shell_layout.conf line).
#include "interface.hpp"
#include "ext/ext_host.hpp"
#include "styles/bar_style_registry.hpp"

#include <sstream>

namespace stillwater::iface {

bar::BarStyleRegistry &Interface::barStyles() const {
    if (!barStyles_) {
        barStyles_ = new bar::BarStyleRegistry();
        // The plugins' styles too (only the list: the bar follows in barStylesFromPlugins).
        if (ext_) barStyles_->setExternal(ext_->barStyles(), "plugin");
    }
    return *barStyles_;
}

// A plugin's style (ext/ext_bar.hpp) has an id "ext-<package>-<style>": kept as the choice while
// its plugin is away (not loaded yet, stopped, disabled), the family's built-in drawing meanwhile.
bool Interface::pluginBarStyle(const std::string &id) { return id.rfind("ext-", 0) == 0; }

// The built-in of the family in force (the words a style maps onto), whatever settings_.barStyle says.
std::string Interface::builtinBarStyleId() const {
    if (settings_.shellLayout == "topbar") return bar::BarStyleRegistry::kTopBar;
    if (settings_.shellLayout == "bottombar") return bar::BarStyleRegistry::kBottomBar;
    return settings_.sideStyle == "bar" ? bar::BarStyleRegistry::kSideBar : bar::BarStyleRegistry::kIslands;
}

std::string Interface::barStyleId() const {
    if (!settings_.barStyle.empty()) return settings_.barStyle;
    if (settings_.shellLayout == "topbar") return bar::BarStyleRegistry::kTopBar;
    if (settings_.shellLayout == "bottombar") return bar::BarStyleRegistry::kBottomBar;
    return settings_.sideStyle == "bar" ? bar::BarStyleRegistry::kSideBar : bar::BarStyleRegistry::kIslands;
}

void Interface::barStyleAdopt(const std::string &id) {
    const bar::BarStyleRegistry::Entry *e = barStyles().find(id);
    if (!e) {
        if (pluginBarStyle(id)) {  // its plugin isn't here (yet): kept; the words stand
            settings_.barStyle = id;
            styleThickness_ = styleStrip_ = 0;
            styleFloats_ = false;
            styleRow_ = -1;
        }
        return;
    }
    const bar::BarStyleSpec &s = e->spec;
    switch (s.edge) {
    case bar::StyleEdge::Top: normalizeShellLayout("topbar"); break;
    case bar::StyleEdge::Bottom: normalizeShellLayout("bottombar"); break;
    case bar::StyleEdge::Left:
    case bar::StyleEdge::Right:
        normalizeShellLayout("sidebar");
        settings_.sideStyle = s.frame == bar::PopoutFrame::Island ? "islands" : "bar";
        if (!s.mirrorable) settings_.barEdge = s.edge == bar::StyleEdge::Left ? "left" : "right";
        break;
    }
    settings_.barStyle = e->builtin ? std::string() : s.id;
    styleThickness_ = e->builtin ? 0
                      : settings_.barStyleHeight > 0 ? std::clamp(settings_.barStyleHeight, s.minThickness, s.maxThickness)
                                                     : s.thickness;
    styleStrip_ = e->builtin ? 0 : s.strip;
    styleFloats_ = !e->builtin && s.floats && settings_.barStyleFloat;
    styleRow_ = e->builtin ? -1 : s.horizontalWorkspaces ? 1 : 0;  // the strip's way (horizontal())
}

bool Interface::setBarStyle(const std::string &wanted, const std::string &wantedEdge) {
    std::string id = wanted, edge = wantedEdge;
    if (id == "builtin") {  // the built-in as the person had it, else the nearest to the plugin's
        if (settings_.barStyle.empty()) return true;
        const std::string &had = settings_.barBuiltin;
        const size_t colon = std::min(had.find(':'), had.size());
        id = had.substr(0, colon);
        if (const auto *b = barStyles().find(id); b && b->builtin) edge = had.substr(std::min(colon + 1, had.size()));
        else id = builtinBarStyleId();
    }
    const bar::BarStyleRegistry::Entry *e = barStyles().find(id);
    if (!e) return false;
    const std::string was = barStyleId(), wasEdge = settings_.barEdge;
    if (settings_.barStyle.empty() && !e->builtin) settings_.barBuiltin = was + ":" + wasEdge;
    if (id != was) settings_.barStyleHeight = 0, settings_.barStyleFloat = false;  // another style: its own height until the person picks one
    barStyleAdopt(id);
    if (e->spec.mirrorable && (edge == "left" || edge == "right")) settings_.barEdge = edge;
    if (was == barStyleId() && wasEdge == settings_.barEdge) return true;
    saveShellLayout();
    appIconsLook(false);  // (its icons for the apps, before it is made)
    applyReservedArea();
    if (skiaBar_) {
        // The new style's bar, its popouts anchored there.
        skiaBarRemake();
    }
    broadcast("EVENT:SHELL_LAYOUT " + settings_.shellLayout);
    broadcast("EVENT:SHELL_COMPACT " + std::to_string(settings_.shellCompact));
    sendSideStyle(0);
    broadcast("EVENT:BAR_STYLE " + barStyleId());
    return true;
}

// The person's height for the plugin style in force (Settings' slider): saved with it, the reserved
// area and the bar made again. False when no plugin style is in force.
bool Interface::setBarStyleHeight(int px) {
    const bar::BarStyleRegistry::Entry *e = barStyles().find(settings_.barStyle);
    if (!e || e->builtin) return false;
    const int h = std::clamp(px, e->spec.minThickness, e->spec.maxThickness);
    if (h != styleThickness_) {
        settings_.barStyleHeight = h;
        barStyleAdopt(e->spec.id);
        saveShellLayout();
        applyReservedArea();
        if (skiaBar_) {
            skiaBarRemake();
        }
    }
    broadcast("EVENT:BAR_STYLE_HEIGHT " + std::to_string(styleThickness_));
    return true;
}

// The plugin style in force floating (Settings' switch), or keeping its room again. Saved with it. False when it can't.
bool Interface::setBarStyleFloat(bool on) {
    const bar::BarStyleRegistry::Entry *e = barStyles().find(settings_.barStyle);
    if (!e || e->builtin || !e->spec.floats) return false;
    if (on != settings_.barStyleFloat) {
        settings_.barStyleFloat = on;
        barStyleAdopt(e->spec.id);
        saveShellLayout();
        applyReservedArea();
        skiaBarSync();
    }
    broadcast(std::string("EVENT:BAR_STYLE_FLOAT ") + (on ? "1" : "0"));
    return true;
}

// Windows on their way into the bar and back: the host's own flights, or the bar's where it draws them (barFlight).
// The person's choice, kept whatever the bar. False when the one in force draws none.
bool Interface::setBarStyleShrink(bool on) {
    const bar::BarStyleRegistry::Entry *e = barStyles().find(settings_.barStyle);
    if (!e || e->builtin || !e->spec.flights) return false;
    if (on != settings_.barShrink) {
        settings_.barShrink = on;
        saveShellLayout();
    }
    broadcast(std::string("EVENT:BAR_STYLE_SHRINK ") + (on ? "1" : "0"));
    return true;
}

void Interface::barSummon(uint32_t ms) {
    if (!barFloats()) return;
    barSummonUntil_ = host.timeMs() + ms;
    if (barSummonTimer_) host.timerCancel(barSummonTimer_);
    barSummonTimer_ = host.timerStart(ms, false);
    skiaBarSync();
}

std::string Interface::barStyleMsg(std::string_view args) {
    std::istringstream in{std::string(args)};
    std::string id, edge;
    in >> id >> edge;
    // barstyle height <px>: the plugin style in force at that height (as Settings' slider).
    if (id == "height") return setBarStyleHeight(std::atoi(edge.c_str())) ? "height " + std::to_string(styleThickness_) + "\n" : "no plugin style in force\n";
    // barstyle float on|off: that style floating (as Settings' switch).
    if (id == "float") return setBarStyleFloat(edge == "on") ? "float " + edge + "\n" : "no plugin style in force that floats\n";
    // barstyle shrink on|off: windows shrink straight to their icon, or go as the bar draws them.
    if (id == "shrink") return setBarStyleShrink(edge == "on") ? "shrink " + edge + "\n" : "no plugin style in force that draws them\n";
    if (id.empty() || id == "list") {
        std::string out;
        const std::string cur = barStyleId();
        for (const auto &e : barStyles().styles())
            out += (e.spec.id == cur ? "* " : "  ") + e.spec.id + "\t" + e.spec.title + (e.builtin ? "" : "\t" + e.path) + "\n";
        // The bar as it stands (for tests): its canvas and where its start and clock buttons are.
        if (!skiaBar_) return out + "bar: off\n";
        out += "bar: canvas " + std::to_string(skiaBar_->canvas());
        for (const char *key : {"start", "clock"}) {
            ms_rect r{};
            if (skiaBar_->targetRect(key, r))
                out += std::string(" ") + key + " " + std::to_string(r.x) + "," + std::to_string(r.y) + " " + std::to_string(r.w) + "x" +
                       std::to_string(r.h);
        }
        return out + (barFloats() ? skiaBar_->away() ? " floats away" : " floats out" : "") + " glass " + (skiaBar_->glass() == MS_MATERIAL_LIVE ? "live" : skiaBar_->glass() ? "desktop" : "none") + "\n";
    }
    if (id == "json") return barStyles().json();
    if (!setBarStyle(id, edge)) return "no such bar style: " + id;
    return "bar style " + barStyleId() + (settings_.shellLayout == "sidebar" ? " " + settings_.barEdge : std::string());
}

}  // namespace stillwater::iface
