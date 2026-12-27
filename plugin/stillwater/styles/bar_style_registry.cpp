#include "bar_style_registry.hpp"

#include "shell_ui/bar/sidebar.hpp"
#include "shell_ui/bar/topbar.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace stillwater::bar {
namespace {

// The four built-ins: the compact top bar (shell_ui/bar/topbar.cpp), and the sidebar (shell_ui/bar/sidebar.cpp)
// as islands, as an edge-to-edge bar on the right or left, or as the thin bottom bar. The
// SideBar reads which of its looks from the model (BarModel::bar, ::edge), which the host fills
// from the spec.
class TopBarStyle final : public BarStylePlugin {
public:
    BarStyleSpec spec() const override {
        return {BarStyleRegistry::kTopBar, "Top bar", "A compact strip along the top; popouts drop out of it.",
                StyleEdge::Top, false, PopoutFrame::Fused, true, 0, 10};
    }
    ui::BarView *create(const BarStyleContext &c) override { return new ui::TopBar(c.host, c.gpu, c.iconPath); }
};

class SideStyle final : public BarStylePlugin {
public:
    SideStyle(BarStyleSpec s) : spec_(std::move(s)) {}
    BarStyleSpec spec() const override { return spec_; }
    ui::BarView *create(const BarStyleContext &c) override { return new ui::SideBar(c.host, c.gpu, c.iconPath); }

private:
    BarStyleSpec spec_;
};

const char *edgeName(StyleEdge e) {
    switch (e) {
    case StyleEdge::Top: return "top";
    case StyleEdge::Bottom: return "bottom";
    case StyleEdge::Left: return "left";
    case StyleEdge::Right: return "right";
    }
    return "top";
}

bool isSafeId(const std::string &s) {
    if (s.empty() || s.size() > 64) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; });
}

std::string jsonStr(const std::string &s) {
    std::string o = "\"";
    for (unsigned char ch : s) {
        if (ch == '"' || ch == '\\') o += '\\', o += char(ch);
        else if (ch < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", ch);
            o += b;
        } else o += char(ch);
    }
    return o + "\"";
}

}  // namespace

BarStyleRegistry::BarStyleRegistry() {
    add(std::make_unique<TopBarStyle>(), true, {});
    add(std::make_unique<SideStyle>(BarStyleSpec{kIslands, "Islands", "Floating islands at the side; popouts are cards beside them.",
                                                 StyleEdge::Right, true, PopoutFrame::Island, false, 0, 20}),
        true, {});
    add(std::make_unique<SideStyle>(BarStyleSpec{kSideBar, "Side bar", "One edge-to-edge bar at the side; popouts drop out of it.",
                                                 StyleEdge::Right, true, PopoutFrame::Fused, false, 0, 30}),
        true, {});
    add(std::make_unique<SideStyle>(BarStyleSpec{kBottomBar, "Bottom bar", "A thin bar along the bottom with the dock in it.",
                                                 StyleEdge::Bottom, false, PopoutFrame::Fused, true, 0, 40}),
        true, {});
}

bool BarStyleRegistry::add(std::unique_ptr<BarStylePlugin> p, bool builtin, const std::string &path) {
    if (!p || !addEntry(p.get(), builtin, path, false)) return false;
    owned_.push_back(std::move(p));
    return true;
}

void BarStyleRegistry::setExternal(const std::vector<BarStylePlugin *> &styles, const std::string &source) {
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [](const Entry &e) { return e.external; }), entries_.end());
    for (BarStylePlugin *p : styles) addEntry(p, false, source, true);
}

bool BarStyleRegistry::addEntry(BarStylePlugin *p, bool builtin, const std::string &path, bool external) {
    if (!p) return false;
    if (p->apiVersion() != BarStylePlugin::kApiVersion) {
        std::fprintf(stderr, "stillwater-style: skipping %s (API v%d != v%d)\n", path.c_str(), p->apiVersion(), BarStylePlugin::kApiVersion);
        return false;
    }
    BarStyleSpec s = p->spec();
    if (!isSafeId(s.id)) {
        std::fprintf(stderr, "stillwater-style: skipping %s (invalid id)\n", path.c_str());
        return false;
    }
    if (find(s.id)) {
        std::fprintf(stderr, "stillwater-style: skipping %s (id '%s' taken)\n", path.c_str(), s.id.c_str());
        return false;
    }
    if (s.title.empty()) s.title = s.id;
    s.thickness = std::clamp(s.thickness, 0, 200);
    if (s.edge == StyleEdge::Top || s.edge == StyleEdge::Bottom) s.mirrorable = false;
    entries_.push_back({std::move(s), p, builtin, path, external});
    std::stable_sort(entries_.begin(), entries_.end(), [](const Entry &a, const Entry &b) { return a.spec.position < b.spec.position; });
    return true;
}

const BarStyleRegistry::Entry *BarStyleRegistry::find(const std::string &id) const {
    for (const Entry &e : entries_)
        if (e.spec.id == id) return &e;
    return nullptr;
}

std::string BarStyleRegistry::json() const {
    std::string o = "[";
    for (const Entry &e : entries_) {
        if (o.size() > 1) o += ",";
        o += "{\"id\":" + jsonStr(e.spec.id) + ",\"title\":" + jsonStr(e.spec.title) + ",\"description\":" + jsonStr(e.spec.description) +
             ",\"edge\":\"" + edgeName(e.spec.edge) + "\",\"mirrorable\":" + (e.spec.mirrorable ? "true" : "false") + ",\"frame\":\"" +
             (e.spec.frame == PopoutFrame::Island ? "island" : "fused") + "\",\"builtin\":" + (e.builtin ? "true" : "false") +
             (e.external ? ",\"plugin\":true,\"sealed\":" + std::string(e.spec.sealed ? "true" : "false") +
                               ",\"thickness\":" + std::to_string(e.spec.thickness) + ",\"min\":" + std::to_string(e.spec.minThickness) +
                               ",\"max\":" + std::to_string(e.spec.maxThickness) + ",\"floats\":" + (e.spec.floats ? "true" : "false") + ",\"flights\":" + (e.spec.flights ? "true" : "false") + ",\"package\":" + jsonStr(e.spec.package) +
                               ",\"packageName\":" + jsonStr(e.spec.packageName)
                         : "") +
             "}";
    }
    return o + "]";
}

}  // namespace stillwater::bar
