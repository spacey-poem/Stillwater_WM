#include "bar_style_registry.hpp"

#include "ui/sidebar.hpp"
#include "ui/topbar.hpp"
#include "widgets/trusted_so.hpp"

#include <algorithm>
#include <cstdio>
#include <dlfcn.h>

namespace stillwater::bar {
namespace {

// The four built-ins: the compact top bar (ui/topbar.cpp), and the sidebar (ui/sidebar.cpp)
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

BarStyleRegistry::~BarStyleRegistry() {
    entries_.clear();
    owned_.clear();  // the plugins' destructors run from their own .so
    for (void *h : handles_) ::dlclose(h);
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
    if (!trusted::isSafeId(s.id)) {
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

void BarStyleRegistry::loadTrusted() {
    if (loaded_) return;
    loaded_ = true;
    using CreateFn = BarStylePlugin *(*)();
    trusted::forEachTrustedSo("STILLWATER_BAR_STYLES", "bar-styles", "stillwater-style", [this](const std::string &path) {
        void *h = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            std::fprintf(stderr, "stillwater-style: failed to load %s: %s\n", path.c_str(), ::dlerror());
            return;
        }
        auto create = reinterpret_cast<CreateFn>(::dlsym(h, "stillwater_bar_style_create"));
        if (!create) {
            std::fprintf(stderr, "stillwater-style: %s has no stillwater_bar_style_create\n", path.c_str());
            ::dlclose(h);
            return;
        }
        std::unique_ptr<BarStylePlugin> p;
        try {
            p.reset(create());
        } catch (...) {
            std::fprintf(stderr, "stillwater-style: %s threw from its create\n", path.c_str());
        }
        if (!add(std::move(p), false, path)) {
            ::dlclose(h);
            return;
        }
        handles_.push_back(h);
    });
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
             (e.external ? ",\"plugin\":true" : "") + "}";
    }
    return o + "]";
}

}  // namespace stillwater::bar
