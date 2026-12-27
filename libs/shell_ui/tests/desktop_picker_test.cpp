#include "shell_ui/desktop/desktop.hpp"
#include "ui/skia_gpu.hpp"

#include <cstdlib>
#include <iostream>
#include <map>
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

struct NodeRec {
    uint32_t kind = 0;
    float z = 0.f;
    bool desktop = false;
    bool catchPointer = false;
    int damageCount = 0;
    int hardDamageCount = 0;
};

struct FakeHostState {
    ms_handle nextHandle = 1;
    ms_handle picked = 0;  // the plugin's own number for the next node (ms_host.handle_next)
    std::map<ms_handle, NodeRec> nodes;
    uint64_t nowMs = 1000;
};

FakeHostState *gState = nullptr;

void fHandleNext(void *, ms_handle h) { gState->picked = h; }

ms_handle fNodeCreate(void *, uint32_t kind) {
    const ms_handle h = gState->picked ? gState->picked : gState->nextHandle++;
    gState->picked = 0;
    gState->nodes[h] = NodeRec{kind, 0.f, false, false, 0, 0};
    return h;
}

int fNodeSet(void *, ms_handle node, const ms_node *p) {
    auto it = gState->nodes.find(node);
    if (it == gState->nodes.end() || !p) return 0;
    if (p->set & MS_NODE_SET_Z) it->second.z = p->z;
    if (p->set & MS_NODE_SET_DESKTOP) it->second.desktop = p->desktop != 0;
    if (p->set & MS_NODE_SET_CATCH) it->second.catchPointer = true;
    if (p->set & MS_NODE_SET_PASS) it->second.catchPointer = false;
    return 1;
}

void fNodeDestroy(void *, ms_handle node) {
    gState->nodes.erase(node);
}

int fCanvasSize(void *, ms_handle, int32_t, int32_t, uint32_t) { return 1; }

int fCanvasDamage(void *, ms_handle node, const ms_rect *r) {
    auto it = gState->nodes.find(node);
    if (it == gState->nodes.end()) return 0;
    if (r && (r->w < 0 || r->h < 0)) it->second.hardDamageCount++;
    else it->second.damageCount++;
    return 1;
}

uint64_t fTimeMs(void *) { return gState->nowMs; }
int fPointerGrabBegin(void *) { return 1; }
void fPointerGrabEnd(void *) {}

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
    raw.pointer_grab_begin = fPointerGrabBegin;
    raw.pointer_grab_end = fPointerGrabEnd;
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
    maps->motion["quick"] = m;
    t.maps = maps;
    return t;
}

}  // namespace

int main() {
    FakeHostState st;
    Host host = makeFakeHost(st);
    Gpu gpu(host);

    Desktop desktop(host, gpu, "/tmp/stillwater-picker-test-layout.json", "");
    std::remove("/tmp/stillwater-picker-test-layout.json");

    DesktopConfig cfg;
    cfg.theme = makeTheme();
    cfg.scale = 1.0;
    cfg.z = 0.01f;
    cfg.area = {0.f, 0.f, 1280.f, 800.f};
    cfg.showIcons = true;
    cfg.showWidgets = true;
    cfg.visible = true;
    desktop.update(cfg);

    const ms_handle deskCanvas = desktop.canvas();
    check(deskCanvas != 0, "desktop canvas created");
    check(st.nodes[deskCanvas].desktop == true, "desktop canvas is marked desktop=true");

    // Reset damage counters after initial setup
    st.nodes[deskCanvas].damageCount = 0;
    st.nodes[deskCanvas].hardDamageCount = 0;

    // 1. Open picker at desktop level
    desktop.openPicker(640.f, 400.f, 4, 3);
    const ms_handle pickerCanvas = desktop.pickerCanvas();
    check(pickerCanvas != 0, "picker canvas created");
    check(st.nodes[pickerCanvas].z > cfg.z && st.nodes[pickerCanvas].z < 0.10f,
          "picker stays at desktop level (above desktop, below windows)");
    check(st.nodes[pickerCanvas].desktop == false,
          "picker does not mark desktop=true (does not contribute to desktop picture/damage)");
    check(st.nodes[pickerCanvas].catchPointer == true,
          "picker catches pointer as a desktop-level modal");
    check(st.nodes[deskCanvas].damageCount == 0 && st.nodes[deskCanvas].hardDamageCount == 0,
          "opening picker does not damage desktop canvas");

    // 2. Pointer motion & scroll over picker must not damage desktop canvas
    desktop.pointer(640.0, 400.0, true);
    desktop.axis(24.0, 120, MS_AXIS_WHEEL, true);
    check(st.nodes[deskCanvas].damageCount == 0 && st.nodes[deskCanvas].hardDamageCount == 0,
          "interacting with picker does not damage desktop canvas");

    // 3. Switching away from desktop (dismissModal) closes picker immediately with zero desktop damage
    desktop.dismissModal();
    check(desktop.pickerCanvas() == 0, "picker closed immediately on dismissModal");
    check(st.nodes.find(pickerCanvas) == st.nodes.end(), "picker node destroyed immediately");
    check(st.nodes[deskCanvas].damageCount == 0 && st.nodes[deskCanvas].hardDamageCount == 0,
          "dismissing picker does not damage desktop canvas");

    // 4. Clicking outside desktop (!mine) while picker is open also dismisses immediately
    desktop.openPicker(640.f, 400.f, 4, 3);
    check(desktop.pickerCanvas() != 0, "picker reopened");
    const bool consumed = desktop.button(kit::Ui::kLeftButton, true, false);
    check(!consumed, "button outside desktop is not consumed");
    check(desktop.pickerCanvas() == 0, "picker closed immediately when user clicks outside desktop");

    std::remove("/tmp/stillwater-picker-test-layout.json");
    std::cout << "desktop_picker_test passed\n";
    return 0;
}
