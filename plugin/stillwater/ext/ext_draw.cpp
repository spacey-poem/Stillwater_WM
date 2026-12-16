// The interface layer's side of plugin drawing: the shared callbacks (plugins/draw.hpp) into the
// table, a surface's plugin object made on its first paint, and the desktop widget adapter
// (desktop::DesktopWidgetPlugin).
#include "ext/ext_internal.hpp"

#include "stillwater/desktop_widget.hpp"

#include <algorithm>

namespace stillwater::ext {

namespace {

class Card final : public desktop::DesktopWidgetPlugin {
public:
    Card(Instance &inst, const plugins::DesktopWidgetDecl &d) : inst_(inst), decl_(d) {
        auto s = std::make_unique<Surface>();
        s->kind = Surface::Card;
        s->owner = &inst;
        s->widget = d.id;
        s->serial = nextSurfaceSerial();
        s->wake = [this] {
            if (host_) host_->wake();
        };
        surface_ = s.get();
        inst.surfaces.push_back(std::move(s));
    }
    ~Card() override {
        // Its surface goes with it (the plugin's object is dropped with the plugin, or here).
        if (surface_->obj && inst_.alive()) {
            Surface *s = surface_;
            guarded(inst_, "drop", [&] { return swr_obj_drop(inst_.p, s->obj); });
        }
        auto &v = inst_.surfaces;
        v.erase(std::remove_if(v.begin(), v.end(), [&](const auto &p) { return p.get() == surface_; }), v.end());
    }
    std::string id() const override { return "ext." + inst_.id() + "." + decl_.id; }
    std::string version() const override { return inst_.pkg.manifest.version; }
    desktop::DesktopWidgetSpec spec() const override {
        desktop::DesktopWidgetSpec s;
        s.id = id();
        s.title = decl_.title;
        s.iconName = plugins::validLocalId(decl_.icon) ? decl_.icon : "widgets";
        s.defaultCellsW = decl_.cellsW;
        s.defaultCellsH = decl_.cellsH;
        s.minCellsW = decl_.minW;
        s.minCellsH = decl_.minH;
        return s;
    }
    void render(kit::Ui &ui, kit::Box bounds) override { ext::paintSurface(*surface_, ui, bounds); }
    bool handleEvent(const kit::Event &e) override { return surfaceEvent(*surface_, e); }

private:
    Instance &inst_;
    plugins::DesktopWidgetDecl decl_;
    Surface *surface_ = nullptr;
};

}  // namespace

void fillDrawCallbacks(swr_host &h) { plugins::draw::fillCallbacks(h); }

std::unique_ptr<desktop::DesktopWidgetPlugin> makeCard(Instance &inst, const plugins::DesktopWidgetDecl &d) {
    return std::make_unique<Card>(inst, d);
}

bool paintSurface(Surface &s, kit::Ui &ui, const kit::Box &box) {
    Instance &inst = instanceOf(s);
    if (!inst.alive() || s.failed || !ui.canvas()) return false;
    if (!s.obj && s.kind == Surface::Bar) return false;  // made by its WasmBarView, with its stash
    if (!s.obj) {
        const swr_cookie cookie = reinterpret_cast<swr_cookie>(&s);
        swr_obj o = 0;
        const swr_status st = guarded(inst, s.kind == Surface::Card ? "desktop-widget.card" : "bar-widget.popout", [&] {
            return s.kind == Surface::Card ? swr_card_new(inst.p, S(s.widget), 0, cookie, &o) : swr_popout_new(inst.p, S(s.widget), cookie, &o);
        });
        if (st != SWR_OK || !o) {
            s.failed = true;
            if (st == SWR_ERR || st == SWR_BAD_ARG) inst.log(2, "widget " + s.widget + " could not be made");
            return false;
        }
        s.obj = o;
    }
    return plugins::draw::paintSurface(s, ui, box);
}

}  // namespace stillwater::ext
