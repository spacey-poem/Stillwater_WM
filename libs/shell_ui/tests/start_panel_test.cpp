#include "shell_ui/launcher/start_panel.hpp"
#include "ui/skia_gpu.hpp"

#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <string>

using namespace stillwater;
using namespace stillwater::ui;

namespace {

void check(bool cond, const char *msg) {
    if (!cond) {
        std::cerr << "Assertion failed: " << msg << '\n';
        std::exit(1);
    }
}

struct FakeHostState {
    ms_handle nextHandle = 1;
    ms_handle picked = 0;  // the plugin's own number for the next node (ms_host.handle_next)
    std::map<ms_handle, uint32_t> nodes;
    uint64_t nowMs = 1000;
};

FakeHostState *gState = nullptr;

void fHandleNext(void *, ms_handle h) { gState->picked = h; }

ms_handle fNodeCreate(void *, uint32_t kind) {
    const ms_handle h = gState->picked ? gState->picked : gState->nextHandle++;
    gState->picked = 0;
    gState->nodes[h] = kind;
    return h;
}

int fNodeSet(void *, ms_handle node, const ms_node *p) {
    return (gState->nodes.count(node) && p) ? 1 : 0;
}

void fNodeDestroy(void *, ms_handle node) {
    gState->nodes.erase(node);
}

int fCanvasSize(void *, ms_handle, int32_t, int32_t, uint32_t) { return 1; }
int fCanvasDamage(void *, ms_handle, const ms_rect *) { return 1; }
uint64_t fTimeMs(void *) { return gState->nowMs; }
ms_handle fTimerStart(void *, uint32_t, uint32_t) { return gState->nextHandle++; }
void fTimerCancel(void *, ms_handle) {}
int fNodeRevealSize(void *, ms_handle, float, float) { return 0; }
int fNodeFusedEdges(void *, ms_handle, const ms_fused_span *, uint32_t) { return 0; }
int fNodeRectF(void *, ms_handle, const ms_frect *, uint32_t, uint32_t) { return 1; }
int fItemRevealF(void *, ms_handle, const ms_freveal *, const ms_foutline *) { return 1; }

Host makeFakeHost(FakeHostState &st) {
    gState = &st;
    static ms_host raw{};
    raw.abi_version = MS_ABI_VERSION;
    raw.size = sizeof(ms_host);
    raw.handle_next = fHandleNext;
    raw.node_create = fNodeCreate;
    raw.node_set = fNodeSet;
    raw.node_destroy = fNodeDestroy;
    raw.canvas_size = fCanvasSize;
    raw.canvas_damage = fCanvasDamage;
    raw.time_ms = fTimeMs;
    raw.timer_start = fTimerStart;
    raw.timer_cancel = fTimerCancel;
    raw.node_reveal_size = fNodeRevealSize;
    raw.node_fused_edges = fNodeFusedEdges;
    raw.node_rect_f = fNodeRectF;
    raw.item_reveal_f = fItemRevealF;
    return Host(&raw);
}

Theme makeTheme() {
    Theme t;
    auto maps = std::make_shared<ThemeMaps>();
    Motion m;
    m.curve = {0, 0, 1, 1, 1, 1};
    m.firmCurve = {0, 0, 1, 1, 1, 1};
    m.duration = 200;
    m.firmDuration = 200;
    maps->motion["standard"] = m;
    maps->motion["emphasized"] = m;
    maps->motion["quick"] = m;
    t.maps = maps;
    return t;
}

std::shared_ptr<svc::AppCatalog> makeCatalog(const std::string &id, const std::string &name) {
    auto cat = std::make_shared<svc::AppCatalog>();
    svc::AppEntry e;
    e.id = id;
    e.name = name;
    e.exec = "true";
    cat->apps.push_back(std::move(e));
    cat->byId[cat->apps[0].id] = 0;
    cat->quick.resize(9);
    return cat;
}

}  // namespace

int main() {
    FakeHostState st;
    Host host = makeFakeHost(st);
    Gpu gpu(host);
    StartPanel panel(host, gpu, [](const std::string &) { return std::string(); });

    StartConfig cfg;
    cfg.theme = makeTheme();
    cfg.scale = 1.0;
    cfg.z = 10.0f;
    cfg.screenWidth = 1280.f;
    cfg.screenHeight = 800.f;
    cfg.catalog = makeCatalog("sw.dev.stillwater.watchlist.watchlist.desktop", "Watchlist");
    std::weak_ptr<const svc::AppCatalog> weakFirst = cfg.catalog;

    panel.update(cfg);
    panel.open();
    check(panel.isOpen(), "panel opens");
    check(panel.canvas() != 0, "panel creates canvas");

    // Enter search mode so filtered_ holds raw pointers into cfg.catalog->apps.
    check(panel.key('w', 0), "typing filters catalog");

    // Closing leaves canvas_ alive for the closing animation while open_ becomes false.
    panel.close();
    check(!panel.isOpen(), "panel closes");
    check(panel.canvas() != 0, "closing canvas stays alive until settled");

    // Replace cfg.catalog while closing, dropping the last external shared_ptr to the first catalog.
    cfg.catalog = makeCatalog("sw.dev.stillwater.imageedit.imageedit.desktop", "Image Edit");
    check(weakFirst.use_count() == 1, "panel holds the only remaining ref to first catalog");
    panel.update(cfg);
    check(weakFirst.expired(), "first catalog is freed after update");

    // Reopen and interact: must not dereference freed pointers from the old catalog.
    panel.settled(panel.canvas());
    check(panel.canvas() == 0, "settled destroys closing canvas");
    panel.open();
    check(panel.key('i', 0), "search on new catalog succeeds");
    std::string launched;
    panel.setHandler([&](const StartAction &a) {
        if (a.kind == "launch") launched = a.id;
    });
    check(panel.key(0xff0d /* Return */, 0), "Return launches filtered item from new catalog");
    check(launched == "sw.dev.stillwater.imageedit.imageedit.desktop", "launched entry comes from new catalog");

    std::cout << "start_panel_test passed\n";
    return 0;
}
