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
            styleThickness_ = 0;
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
    styleRow_ = e->builtin ? -1 : s.horizontalWorkspaces ? 1 : 0;  // the strip's way (horizontal())
}

bool Interface::setBarStyle(const std::string &id, const std::string &edge) {
    const bar::BarStyleRegistry::Entry *e = barStyles().find(id);
    if (!e) return false;
    const std::string was = barStyleId(), wasEdge = settings_.barEdge;
    if (id != was) settings_.barStyleHeight = 0;  // another style: its own height until the person picks one
    barStyleAdopt(id);
    if (e->spec.mirrorable && (edge == "left" || edge == "right")) settings_.barEdge = edge;
    if (was == barStyleId() && wasEdge == settings_.barEdge) return true;
    saveShellLayout();
    applyReservedArea();
    if (skiaBar_) {
        // The new style's bar, its popouts anchored there.
        skiaBarStop();
        skiaBarOn_ = true;
        skiaBarStart();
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
            skiaBarStop();
            skiaBarOn_ = true;
            skiaBarStart();
        }
    }
    broadcast("EVENT:BAR_STYLE_HEIGHT " + std::to_string(styleThickness_));
    return true;
}

std::string Interface::barStyleMsg(std::string_view args) {
    std::istringstream in{std::string(args)};
    std::string id, edge;
    in >> id >> edge;
    // barstyle height <px>: the plugin style in force at that height (as Settings' slider).
    if (id == "height") return setBarStyleHeight(std::atoi(edge.c_str())) ? "height " + std::to_string(styleThickness_) + "\n" : "no plugin style in force\n";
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
        return out + "\n";
    }
    if (id == "json") return barStyles().json();
    if (!setBarStyle(id, edge)) return "no such bar style: " + id;
    return "bar style " + barStyleId() + (settings_.shellLayout == "sidebar" ? " " + settings_.barEdge : std::string());
}

}  // namespace stillwater::iface
