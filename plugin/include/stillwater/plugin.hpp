// myshell/plugin.hpp - C++ on top of plugin.h: a Plugin base class with
// virtual hooks, a mirror of the world kept up to date before they run,
// the host's functions with C++ types, and the C entry point (catching
// every exception at the boundary).
//
//   class MyLayer : public myshell::Plugin {
//   public:
//       MyLayer(const ms_host *h, std::string_view stash) : Plugin(h) { ... }
//       void onWindow(uint32_t what, const myshell::Window &w) override { ... }
//   };
//   MYSHELL_PLUGIN(MyLayer)
//
// Header-only, C++17.
#pragma once

#include "stillwater/plugin.h"

#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Rects compare by value (the C struct has no operator of its own).
inline bool operator==(const ms_rect &a, const ms_rect &b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }
inline bool operator!=(const ms_rect &a, const ms_rect &b) { return !(a == b); }

namespace stillwater {

inline std::string_view sv(ms_str s) { return s.ptr ? std::string_view(s.ptr, s.len) : std::string_view(); }
inline ms_str ms(std::string_view s) { return ms_str{s.data(), s.size()}; }

// ms_arg builders, for Host::send().
namespace arg {
inline ms_arg i(int32_t v) { ms_arg a{}; a.type = MS_ARG_INT; a.i = v; return a; }
inline ms_arg u(uint32_t v) { ms_arg a{}; a.type = MS_ARG_UINT; a.u = v; return a; }
inline ms_arg f(double v) { ms_arg a{}; a.type = MS_ARG_FIXED; a.f = v; return a; }
inline ms_arg s(std::string_view v) { ms_arg a{}; a.type = MS_ARG_STRING; a.data = v.data() ? v.data() : ""; a.len = v.size(); return a; }
inline ms_arg null_string() { ms_arg a{}; a.type = MS_ARG_STRING; return a; }
inline ms_arg obj(ms_handle h) { ms_arg a{}; a.type = MS_ARG_OBJECT; a.object = h; return a; }
inline ms_arg new_id(ms_handle h) { ms_arg a{}; a.type = MS_ARG_NEW_ID; a.object = h; return a; }
inline ms_arg array(const void *p, size_t n) { ms_arg a{}; a.type = MS_ARG_ARRAY; a.data = static_cast<const char *>(p); a.len = n; return a; }
inline ms_arg fd(int v) { ms_arg a{}; a.type = MS_ARG_FD; a.i = v; return a; }
}  // namespace arg

// Reading a request's arguments (checked: a wrong type gives 0 / "").
struct Args {
    const ms_arg *a;
    uint32_t n;
    int32_t i(uint32_t k) const { return k < n && a[k].type == MS_ARG_INT ? a[k].i : 0; }
    uint32_t u(uint32_t k) const { return k < n && a[k].type == MS_ARG_UINT ? a[k].u : 0; }
    double f(uint32_t k) const { return k < n && a[k].type == MS_ARG_FIXED ? a[k].f : 0.0; }
    std::string_view s(uint32_t k) const {
        return k < n && a[k].type == MS_ARG_STRING && a[k].data ? std::string_view(a[k].data, a[k].len) : std::string_view();
    }
    ms_handle obj(uint32_t k) const {
        return k < n && (a[k].type == MS_ARG_OBJECT || a[k].type == MS_ARG_NEW_ID) ? a[k].object : 0;
    }
    int fd(uint32_t k) const { return k < n && a[k].type == MS_ARG_FD ? a[k].i : -1; }
    std::string_view array(uint32_t k) const {
        return k < n && a[k].type == MS_ARG_ARRAY && a[k].data ? std::string_view(a[k].data, a[k].len) : std::string_view();
    }
};

// A scene item change for Host::item(): only the fields you call are set,
// the rest stay as they are. reset() hands fields back to the core's
// fallback policy.
//   host.item(w.surface, myshell::Item().rect(x, y, w, h).z(1.5).screen());
// A fractional rect as whole px (an older core without the *_f functions).
inline ms_rect roundRect(const ms_frect &r) {
    auto px = [](float v) { return static_cast<int32_t>(std::lround(v)); };
    const int32_t x = px(r.x), y = px(r.y);
    return {x, y, px(r.x + r.w) - x, px(r.y + r.h) - y};
}
inline ms_frect fractional(const ms_rect &r) { return {float(r.x), float(r.y), float(r.w), float(r.h)}; }

struct Item {
    ms_item raw{};
    ms_frect frect{};
    bool exact = false;
    Item &rect(int32_t x, int32_t y, int32_t w, int32_t h) { raw.set |= MS_ITEM_RECT; raw.rect = {x, y, w, h}; exact = false; return *this; }
    // With fractions kept (item_rect_f): what follows the pointer or the plugin's own progress
    // moves smoothly at scale 1 instead of a whole pixel at a time. Whole px on an older core.
    Item &rectF(float x, float y, float w, float h) {
        raw.set |= MS_ITEM_RECT;
        frect = {x, y, w, h};
        raw.rect = roundRect(frect);
        exact = true;
        return *this;
    }
    Item &z(float v) { raw.set |= MS_ITEM_Z; raw.z = v; return *this; }
    // Drawn in the stack at `v` (a z), its shadow still cast from z.
    Item &order(float v) { raw.set |= MS_ITEM_ORDER; raw.order = v; return *this; }
    Item &radius(float v) { raw.set |= MS_ITEM_RADIUS; raw.radius = v; return *this; }
    Item &material(uint32_t m) { raw.set |= MS_ITEM_MATERIAL; raw.material = m; return *this; }
    Item &rim(bool on) { raw.set |= MS_ITEM_RIM; raw.rim = on; return *this; }
    Item &rimBloom() { raw.set |= MS_ITEM_RIM; raw.rim = MS_RIM_BLOOM; return *this; }
    Item &opacity(float v) { raw.set |= MS_ITEM_OPACITY; raw.opacity = v; return *this; }
    Item &contentOpacity(float v) { raw.set |= MS_ITEM_CONTENT_OPACITY; raw.content_opacity = v; return *this; }
    Item &space(uint32_t workspace) { raw.set |= MS_ITEM_SPACE; raw.space = workspace; return *this; }
    Item &screen() { return space(MS_SPACE_SCREEN); }
    Item &keyless() { raw.set |= MS_ITEM_INPUT; raw.input = MS_INPUT_KEYLESS; return *this; }  // never the keyboard by itself
    Item &passthrough(bool on) { raw.set |= MS_ITEM_INPUT; raw.input = on ? MS_INPUT_PASSTHROUGH : MS_INPUT_NORMAL; return *this; }
    Item &configure(int32_t w, int32_t h) { raw.set |= MS_ITEM_CONFIGURE; raw.configure_w = w; raw.configure_h = h; return *this; }
    Item &shadow(bool on) { raw.set |= MS_ITEM_SHADOW; raw.shadow = on; return *this; }
    Item &curve(uint32_t c, bool firm = false) { raw.curve = c; raw.firm = firm; return *this; }
    Item &instant() { raw.curve = MS_CURVE_INSTANT; return *this; }
    Item &reset(uint32_t fields) { raw.clear |= fields; return *this; }
};

// A node change for Host::nodeSet(), like Item: only what you call is set.
//   ms_handle n = host.nodeCreate(MS_NODE_OUTLINE);
//   host.nodeSet(n, myshell::Node().rect(x, y, w, h).z(1.05f).color(1, 1, 1, 1));
struct Node {
    ms_node raw{};
    std::string iconBuf;
    ms_frect frect{};
    bool exact = false;
    std::vector<ms_fshape> fshapes;
    std::vector<ms_shape> roundShapes;  // fshapes as whole px, for an older core
    bool exactShapes = false;
    Node &rect(int32_t x, int32_t y, int32_t w, int32_t h) { raw.set |= MS_NODE_SET_RECT; raw.rect = {x, y, w, h}; exact = false; return *this; }
    // With fractions kept (node_rect_f; see Item::rectF).
    Node &rectF(float x, float y, float w, float h) {
        raw.set |= MS_NODE_SET_RECT;
        frect = {x, y, w, h};
        raw.rect = roundRect(frect);
        exact = true;
        return *this;
    }
    Node &z(float v) { raw.set |= MS_NODE_SET_Z; raw.z = v; return *this; }
    Node &radius(float v) { raw.set |= MS_NODE_SET_RADIUS; raw.radius = v; return *this; }
    Node &color(float r, float g, float b, float a) { raw.set |= MS_NODE_SET_COLOR; raw.color[0] = r; raw.color[1] = g; raw.color[2] = b; raw.color[3] = a; return *this; }
    Node &color2(float r, float g, float b, float a) { raw.set |= MS_NODE_SET_COLOR2; raw.color2[0] = r; raw.color2[1] = g; raw.color2[2] = b; raw.color2[3] = a; return *this; }
    Node &opacity(float v) { raw.set |= MS_NODE_SET_OPACITY; raw.opacity = v; return *this; }
    Node &space(uint32_t workspace) { raw.set |= MS_NODE_SET_SPACE; raw.space = workspace; return *this; }
    Node &screen() { return space(MS_SPACE_SCREEN); }
    Node &cameraSpace() { return space(MS_SPACE_CAMERA); }
    Node &material(uint32_t m) { raw.set |= MS_NODE_SET_MATERIAL; raw.material = m; return *this; }
    Node &rim(bool on) { raw.set |= MS_NODE_SET_RIM; raw.rim = on; return *this; }
    Node &shadow(bool on) { raw.set |= MS_NODE_SET_SHADOW; raw.shadow = on; return *this; }
    Node &ring(float px) { raw.set |= MS_NODE_SET_RING; raw.ring_px = px; return *this; }
    Node &holes(std::initializer_list<ms_rect> hs, float radius) {
        raw.set |= MS_NODE_SET_HOLES;
        raw.nholes = 0;
        for (const ms_rect &h : hs) {
            if (raw.nholes == 4) break;
            raw.holes[raw.nholes++] = h;
        }
        raw.hole_radius = radius;
        return *this;
    }
    Node &icon(std::string_view appId) { raw.set |= MS_NODE_SET_ICON; iconBuf = std::string(appId); return *this; }
    Node &curve(uint32_t c, bool firm = false) { raw.curve = c; raw.firm = firm; return *this; }
    Node &instant() { raw.curve = MS_CURVE_INSTANT; return *this; }
    // Catch the pointer only inside these (the node's own px); elsewhere it goes through.
    // MS_NODE_SET_CATCH goes with it: a core that predates the rects ignores their bit
    // and catches the whole node instead of nothing; a newer one applies CATCH first,
    // then the rects.
    Node &catchRects(const ms_rect *rects, uint32_t n) {
        raw.set |= MS_NODE_SET_CATCH | MS_NODE_SET_CATCH_RECTS;
        raw.catch_rects = rects;
        raw.ncatch = n;
        return *this;
    }
    // The bodies its shadow, glass and rim go round (the node's own px; up to 8): one canvas
    // drawing separate islands. Copied during the call; none: the whole rect again.
    Node &shapes(const ms_shape *ss, uint32_t n) {
        raw.set |= MS_NODE_SET_SHAPES;
        raw.shapes = ss;
        raw.nshapes = n;
        exactShapes = false;
        return *this;
    }
    // With fractions kept (node_shapes_f): a box shrinking with the plugin's own drawing keeps
    // its glass, shadow and rim on the drawing's edge instead of a whole pixel off it.
    Node &shapesF(const ms_fshape *ss, uint32_t n) {
        raw.set |= MS_NODE_SET_SHAPES;
        fshapes.assign(ss, ss + n);
        roundShapes.clear();
        for (const ms_fshape &f : fshapes) roundShapes.push_back({roundRect(f.rect), f.radius, 0});
        exactShapes = true;
        return *this;
    }
    // Drawn and hit where a z of this value would be, its shadow still cast from z().
    Node &order(float v) { raw.set |= MS_NODE_SET_ORDER; raw.order = v; return *this; }
    Node &desktop(bool on = true) { raw.set |= MS_NODE_SET_DESKTOP; raw.desktop = on ? 1u : 0u; return *this; }
    // Out of screen captures for good (a plain box there).
    Node &hideFromCaptures() { raw.set |= MS_NODE_SET_PRIVATE; return *this; }
    Node &catchPointer(bool on) { raw.set |= on ? MS_NODE_SET_CATCH : MS_NODE_SET_PASS; return *this; }
};

// The compositor's functions (plugin.h's ms_host) with C++ types.
// What only asks the core to do something returns nothing, though the C function says whether it
// took it: the interface is to run in a process of its own, where waiting for an answer isn't
// possible (docs/split-plan.md section 2). Look at the World, or at canX() for an older core.
class Host {
public:
    explicit Host(const ms_host *h) : h_(h) {}
    const ms_host *raw() const { return h_; }

    void log(int level, std::string_view m) const { h_->log(h_->ctx, level, ms(m)); }
    void error(std::string_view m) const { log(0, m); }
    void warn(std::string_view m) const { log(1, m); }
    void info(std::string_view m) const { log(2, m); }
    void debug(std::string_view m) const { log(3, m); }

    void stash(std::string_view bytes) const { h_->stash(h_->ctx, bytes.data(), bytes.size()); }
    uint64_t timeMs() const { return h_->time_ms(h_->ctx); }
    ms_handle timerStart(uint32_t ms, bool repeat) const { return h_->timer_start(h_->ctx, ms, repeat); }
    void timerCancel(ms_handle t) const { h_->timer_cancel(h_->ctx, t); }
    uint32_t spawn(std::string_view cmd) const { return h_->spawn(h_->ctx, ms(cmd)); }
    void requestReload() const { h_->request_reload(h_->ctx); }

    void activate(uint64_t id) const { h_->window_activate(h_->ctx, id); }
    void close(uint64_t id) const { h_->window_close(h_->ctx, id); }
    void setMinimized(uint64_t id, bool on) const { h_->window_set_minimized(h_->ctx, id, on); }
    void setMaximized(uint64_t id, bool on) const { h_->window_set_maximized(h_->ctx, id, on); }
    void setFullscreen(uint64_t id, bool on) const { h_->window_set_fullscreen(h_->ctx, id, on); }
    void setFloating(uint64_t id, bool on) const { h_->window_set_floating(h_->ctx, id, on); }
    void moveToWorkspace(uint64_t id, uint32_t ws) const { h_->window_move_to_workspace(h_->ctx, id, ws); }
    void activateWorkspace(uint32_t ws) const { h_->workspace_activate(h_->ctx, ws); }
    void setOverview(bool on) const { h_->overview_set(h_->ctx, on); }
    void action(std::string_view name, int32_t a = 0, int32_t b = 0) const { h_->action(h_->ctx, ms(name), a, b); }
    void reserveArea(int32_t top, int32_t right, int32_t bottom, int32_t left) const {
        h_->reserve_area(h_->ctx, top, right, bottom, left);
    }

    void layerStyle(std::string_view ns, const ms_layer_style &s) const { h_->layer_style(h_->ctx, ms(ns), &s); }
    void clearLayerStyle(std::string_view ns) const { h_->layer_style(h_->ctx, ms(ns), nullptr); }
    void heroOrigin(std::string_view ns, ms_rect r) const { h_->hero_origin(h_->ctx, ms(ns), r); }
    void dockIcon(std::string_view appId, ms_rect r) const { h_->dock_icon(h_->ctx, ms(appId), r); }
    void appIcon(std::string_view appId, std::string_view path) const { h_->app_icon(h_->ctx, ms(appId), ms(path)); }

    // Anything the JSON IPC does (crates/common/src/ipc.rs); the reply lines.
    std::vector<std::string> request(std::string_view json) const {
        std::vector<std::string> out;
        h_->request_json(h_->ctx, ms(json), [](void *u, ms_str line) {
            static_cast<std::vector<std::string> *>(u)->emplace_back(sv(line));
        }, &out);
        return out;
    }

    ms_handle listen(std::string_view path) const { return h_->socket_listen(h_->ctx, ms(path)); }
    bool send(ms_handle conn, std::string_view data) const { return h_->socket_send(h_->ctx, conn, data.data(), data.size()) != 0; }
    bool sendLine(ms_handle conn, std::string_view line) const { return send(conn, std::string(line) + '\n'); }
    void closeSocket(ms_handle conn) const { h_->socket_close(h_->ctx, conn); }
    void setSocketTag(ms_handle conn, std::string_view tag) const { h_->socket_set_tag(h_->ctx, conn, ms(tag)); }

    ms_handle global(std::string_view xml, std::string_view iface, uint32_t version) const {
        const ms_handle own = pick();
        const ms_handle h = h_->proto_global(h_->ctx, ms(xml), ms(iface), version);
        return own ? own : h;
    }
    void send(ms_handle object, uint32_t opcode, std::initializer_list<ms_arg> args) const {
        h_->proto_send(h_->ctx, object, opcode, args.begin(), static_cast<uint32_t>(args.size()));
    }
    ms_handle create(ms_handle client, std::string_view iface, uint32_t version) const {
        const ms_handle own = pick();
        const ms_handle h = h_->proto_create(h_->ctx, client, ms(iface), version);
        return own ? own : h;
    }
    void destroy(ms_handle object) const { h_->proto_destroy(h_->ctx, object); }
    void postError(ms_handle object, uint32_t code, std::string_view m) const { h_->proto_error(h_->ctx, object, code, ms(m)); }
    void setTag(ms_handle object, std::string_view tag) const { h_->proto_set_tag(h_->ctx, object, ms(tag)); }

    bool surfaceInfo(ms_handle surface, ms_surface_info &out) const { return h_->surface_info(h_->ctx, surface, &out) != 0; }
    // The pid of the client whose object or request is being told of.
    uint32_t clientPid(ms_handle client) const { return now() ? now()->client_pid : h_->client_pid(h_->ctx, client); }

    // Scene items. An older core without them: false / no-op.
    void item(ms_handle surface, const Item &i) const {
        if (!has(offsetof(ms_host, item_set))) return;
        if (!i.exact || !has(offsetof(ms_host, item_rect_f))) return void(h_->item_set(h_->ctx, surface, &i.raw));
        // The rect with its fractions, after the rest (its curve and firmness are this call's).
        ms_item rest = i.raw;
        rest.set &= ~uint32_t(MS_ITEM_RECT);
        if (rest.set || rest.clear) h_->item_set(h_->ctx, surface, &rest);
        h_->item_rect_f(h_->ctx, surface, &i.frect, i.raw.curve, i.raw.firm);
    }
    // The window and popout z the plugin places things at (ms_host.shadow_heights).
    void shadowHeights(float windowZ, float popoutZ) const {
        if (has(offsetof(ms_host, shadow_heights))) h_->shadow_heights(h_->ctx, windowZ, popoutZ);
    }
    void shadowParams(const ms_shadow_params &p) const {
        if (has(offsetof(ms_host, shadow_params))) h_->shadow_params(h_->ctx, &p);
    }
    void rimParams(const ms_rim_params &p) const {
        if (has(offsetof(ms_host, rim_params))) h_->rim_params(h_->ctx, &p);
    }
    void blurParams(const ms_blur_params &p) const {
        if (has(offsetof(ms_host, blur_params))) h_->blur_params(h_->ctx, &p);
    }
    void lensParams(const ms_lens_params &p) const {
        if (has(offsetof(ms_host, lens_params))) h_->lens_params(h_->ctx, &p);
    }
    // The rectangles (surface-local) of the wl_region the request being told of names: empty for
    // none; `whole` the count the region has (more than `cap`: the list is cut short).
    std::vector<ms_rect> regionRects(ms_handle region, uint32_t cap = 16, uint32_t *whole = nullptr) const {
        std::vector<ms_rect> out(cap);
        uint32_t n = 0;
        if (const ms_now *t = now()) {
            n = t->region == region ? t->region_count : 0;
            std::copy_n(t->region_rects, std::min(n, cap), out.begin());
        } else if (has(offsetof(ms_host, region_rects)) && cap) {
            n = h_->region_rects(h_->ctx, region, out.data(), cap);
        }
        if (whole) *whole = n;
        out.resize(std::min(n, cap));
        return out;
    }
    // `count` taps of the key typing `keysym` to the focused client, held
    // modifiers let go meanwhile (see ms_host.key_tap). Nothing on a core
    // without it, or with no focus.
    void keyTap(uint32_t keysym, uint32_t count = 1) const {
        if (has(offsetof(ms_host, key_tap))) h_->key_tap(h_->ctx, keysym, count);
    }
    // Pings the window's client unless a ping to it is still out. onWindowPinged() says a little
    // later: 0 sent, >0 ms the outstanding one has waited, -1 no such window. (An older core
    // doesn't tell, only answers.)
    bool tellsPing() const { return now() != nullptr; }
    int64_t windowPing(uint64_t window) const {
        return has(offsetof(ms_host, window_ping)) ? h_->window_ping(h_->ctx, window) : -1;
    }
    // Painting off the compositor's thread (plugin.h, "painting off the compositor's thread").
    // glWorkerBind() is the one host call allowed from another thread.
    uint64_t glWorkerContext() const {
        return has(offsetof(ms_host, gl_worker_context)) ? h_->gl_worker_context(h_->ctx) : 0;
    }
    bool glWorkerBind(uint64_t context) const {
        return has(offsetof(ms_host, gl_worker_bind)) && h_->gl_worker_bind(h_->ctx, context) != 0;
    }
    void glWorkerDestroy(uint64_t context) const {
        if (has(offsetof(ms_host, gl_worker_destroy))) h_->gl_worker_destroy(h_->ctx, context);
    }
    bool canvasAsync(ms_handle node, bool on) const {
        return has(offsetof(ms_host, canvas_async)) && h_->canvas_async(h_->ctx, node, on ? 1u : 0u) != 0;
    }
    void canvasReady(ms_handle node, uint32_t texture, uint64_t sync) const {
        if (has(offsetof(ms_host, canvas_ready))) h_->canvas_ready(h_->ctx, node, texture, sync);
    }
    // The size a canvas node's reveal coordinates are in (ms_host.node_reveal_size; 0: its
    // rect's), so its rect can zoom with the box scaling along.
    bool canNodeRevealSize() const { return has(offsetof(ms_host, node_reveal_size)); }
    void nodeRevealSize(ms_handle node, float w, float h) const {
        if (has(offsetof(ms_host, node_reveal_size))) h_->node_reveal_size(h_->ctx, node, w, h);
    }
    // Paper grain over windows (ms_host.paper_grain); strength 0 is off.
    void paperGrain(uint32_t strengthPct, uint32_t speckPx, uint32_t texturePct) const {
        if (has(offsetof(ms_host, paper_grain))) h_->paper_grain(h_->ctx, strengthPct, speckPx, texturePct);
    }
    // A named cursor over everything ("col-resize"...); "": the client's own again.
    void cursorNamed(std::string_view name) const {
        if (has(offsetof(ms_host, cursor_named))) h_->cursor_named(h_->ctx, ms(name));
    }
    // Reload the compositor's own xcursor theme (when non-empty) and/or size (when > 0).
    void cursorConfig(std::string_view theme, uint32_t size) const {
        if (has(offsetof(ms_host, cursor_config))) h_->cursor_config(h_->ctx, ms(theme), size);
    }
    // A screen node drawn on the extra outputs too, where its rect reaches
    // (a drag card carried across monitors).
    void nodeSpan(ms_handle node, bool on) const {
        if (has(offsetof(ms_host, node_span))) h_->node_span(h_->ctx, node, on ? 1u : 0u);
    }
    // The core knows extra outputs (MS_SPACE_OUTPUT, ms_window.output, outputs()).
    bool multiOutput() const { return has(offsetof(ms_host, node_span)); }
    // Glass only in these boxes of the item (surface-local); none: all of it.
    void itemGlassBoxes(ms_handle surface, const std::vector<ms_rect> &boxes) const {
        if (has(offsetof(ms_host, item_glass_boxes))) h_->item_glass_boxes(h_->ctx, surface, boxes.empty() ? nullptr : boxes.data(), uint32_t(boxes.size()));
    }
    // A window's corners one by one ; a negative one: one radius again.
    bool canItemFrame() const { return has(offsetof(ms_host, item_frame)); }
    void itemFrame(ms_handle surface, float top, float topLeft, float topRight, float bottomRight, float bottomLeft) const {
        if (canItemFrame()) h_->item_frame(h_->ctx, surface, top, topLeft, topRight, bottomRight, bottomLeft);
    }
    // Where an item is drawn, frame by frame, for the program on `conn` (see plugin.h).
    bool canPlaceShare() const { return has(offsetof(ms_host, place_share)); }
    void placeShare(ms_handle conn, uint32_t slot, ms_handle item, const ms_frect *part = nullptr) const {
        if (canPlaceShare()) h_->place_share(h_->ctx, conn, slot, item, part);
    }
    void lightParams(const ms_light_params &p) const {
        if (has(offsetof(ms_host, light_params))) h_->light_params(h_->ctx, &p);
    }

    // Children the core keeps across reloads (onProcessOpen/onProcessExit).
    ms_handle processSpawn(std::string_view cmd, std::string_view tag = {}) const {
        return has(offsetof(ms_host, process_spawn)) ? h_->process_spawn(h_->ctx, ms(cmd), ms(tag)) : 0;
    }
    void workspaceInsert(uint32_t at) const { if (has(offsetof(ms_host, workspace_insert))) h_->workspace_insert(h_->ctx, at); }
    void workspaceRemove(uint32_t at) const { if (has(offsetof(ms_host, workspace_remove))) h_->workspace_remove(h_->ctx, at); }
    void globalAllow(ms_handle global, uint32_t pid, std::string_view exe = {}) const {
        if (has(offsetof(ms_host, proto_global_allow))) h_->proto_global_allow(h_->ctx, global, pid, ms(exe));
    }
    void captureBlank(uint32_t pid, bool on) const {
        if (has(offsetof(ms_host, capture_blank))) h_->capture_blank(h_->ctx, pid, on ? 1 : 0);
    }
    bool surfaceCapture(ms_handle surface, ms_capture &out) const {
        return has(offsetof(ms_host, surface_capture)) && h_->surface_capture(h_->ctx, surface, &out) != 0;
    }
    bool sendLineWithFd(ms_handle conn, std::string_view line, int fd) const {
        const std::string l = std::string(line) + '\n';
        return has(offsetof(ms_host, socket_send_fd)) && h_->socket_send_fd(h_->ctx, conn, l.data(), l.size(), fd) != 0;
    }
    void itemReveal(ms_handle surface, const ms_reveal *reveal) const {
        if (has(offsetof(ms_host, item_reveal))) h_->item_reveal(h_->ctx, surface, reveal);
    }
    bool canReveal() const { return has(offsetof(ms_host, item_reveal)); }
    // item_reveal with an outline: per-corner radii, a join with a fillet
    // (ms_outline).
    void itemRevealOutline(ms_handle surface, const ms_reveal *reveal, const ms_outline *outline) const {
        if (has(offsetof(ms_host, item_reveal_outline))) h_->item_reveal_outline(h_->ctx, surface, reveal, outline);
    }
    bool canRevealOutline() const { return has(offsetof(ms_host, item_reveal_outline)); }
    // item_reveal / item_reveal_outline with fractions kept (whole px on an older core).
    void itemRevealF(ms_handle surface, const ms_freveal *reveal, const ms_foutline *outline = nullptr) const {
        if (has(offsetof(ms_host, item_reveal_f))) return void(h_->item_reveal_f(h_->ctx, surface, reveal, outline));
        if (!reveal) return itemReveal(surface, nullptr);
        const ms_reveal r{roundRect(reveal->box), reveal->radius, roundRect(reveal->content), reveal->content_radius,
                          {reveal->fill[0], reveal->fill[1], reveal->fill[2], reveal->fill[3]}, reveal->curve, reveal->flags};
        if (!outline) return itemReveal(surface, &r);
        const ms_outline o{{outline->corners[0], outline->corners[1], outline->corners[2], outline->corners[3]},
                           roundRect(outline->join), outline->fillet, outline->flags};
        return itemRevealOutline(surface, &r, &o);
    }
    // Idle inhibited by the plugin on top of clients' idle-inhibit objects
    // (kept by the core across reloads).
    void idleInhibit(bool on) const {
        if (!has(offsetof(ms_host, idle_inhibit))) return;
        h_->idle_inhibit(h_->ctx, on ? 1 : 0);
    }
    // The keys onKey() may take from now on (see ms_host.key_rules): the others don't wait for it,
    // they come as onKeyPassed().
    bool canKeyRules() const { return has(offsetof(ms_host, key_answer)); }
    void keyRules(const std::vector<ms_key_rule> &rules) const {
        if (canKeyRules()) h_->key_rules(h_->ctx, rules.data(), uint32_t(rules.size()));
    }
    void keyAnswer(uint64_t serial, bool taken) const {
        if (canKeyRules()) h_->key_answer(h_->ctx, serial, taken ? 1 : 0);
    }
    // The swipes (bit n: n fingers) that are ours, and whether onAxis() wants every scroll rather than
    // those over our own nodes (see ms_host.input_rules).
    bool canAsk() const { return has(offsetof(ms_host, dnd_accept)); }
    void inputRules(uint32_t swipeFingers, bool everyAxis) const {
        if (canAsk()) h_->input_rules(h_->ctx, swipeFingers, everyAxis ? 1 : 0);
    }
    void answer(uint64_t serial, bool yes) const {
        if (canAsk()) h_->answer(h_->ctx, serial, yes ? 1 : 0);
    }
    void dndAccept(ms_handle node, uint32_t mime, uint32_t action) const {
        if (canAsk()) h_->dnd_accept(h_->ctx, node, mime, action);
    }
    // From onKey() for a press it takes: held back rather than swallowed,
    // until keyHoldEnd() (see ms_host.key_hold).
    bool canKeyHold() const { return has(offsetof(ms_host, key_hold)); }
    void keyHold() const {
        if (!has(offsetof(ms_host, key_hold))) return;
        h_->key_hold(h_->ctx);
    }
    void keyHoldEnd(bool deliver) const {
        if (has(offsetof(ms_host, key_hold_end))) h_->key_hold_end(h_->ctx, deliver ? 1 : 0);
    }
    // The core's open motion on a mapped window (see ms_host.window_open).
    void windowOpen(uint64_t id) const { if (has(offsetof(ms_host, window_open))) h_->window_open(h_->ctx, id); }
    bool canNodePicture() const { return has(offsetof(ms_host, node_picture)); }
    void nodePicture(ms_handle node, const ms_rect *picture, const ms_rect *clip, float clipRadius, uint32_t curve) const {
        if (has(offsetof(ms_host, node_picture))) h_->node_picture(h_->ctx, node, picture, clip, clipRadius, curve);
    }
    // node_picture with fractions kept (whole px on an older core).
    void nodePictureF(ms_handle node, const ms_frect *picture, const ms_frect *clip, float clipRadius, uint32_t curve) const {
        if (has(offsetof(ms_host, node_picture_f))) return void(h_->node_picture_f(h_->ctx, node, picture, clip, clipRadius, curve));
        const ms_rect p = picture ? roundRect(*picture) : ms_rect{}, c = clip ? roundRect(*clip) : ms_rect{};
        return nodePicture(node, picture ? &p : nullptr, clip ? &c : nullptr, clipRadius, curve);
    }
    // An xdg-activation token for a program about to be started ("" on an older core): its
    // windows' activations with it reach onWindowActivation as MS_ACTIVATION_LAUNCH.
    std::string activationToken(std::string_view appId) const {
        if (!has(offsetof(ms_host, activation_token_new))) return "";
        char buf[256];
        const uint32_t n = h_->activation_token_new(h_->ctx, ms_str{appId.data(), appId.size()}, buf, sizeof buf);
        return n ? std::string(buf, n) : std::string();
    }
    // A window's sandbox (security-context-v1, e.g. Flatpak): empty engine when it isn't
    // sandboxed (or on an older core).
    struct Sandbox {
        std::string engine, appId, instanceId;
        explicit operator bool() const { return !engine.empty() || !appId.empty(); }
    };
    static Sandbox sandboxOf(std::string_view text) {  // Window::sandbox
        Sandbox sb;
        if (text.empty()) return sb;
        const size_t a = text.find('\n');
        const size_t b = a == std::string_view::npos ? a : text.find('\n', a + 1);
        sb.engine = std::string(text.substr(0, a));
        if (a != std::string_view::npos) sb.appId = std::string(text.substr(a + 1, b == std::string_view::npos ? b : b - a - 1));
        if (b != std::string_view::npos) sb.instanceId = std::string(text.substr(b + 1));
        if (sb.engine.empty() && sb.appId.empty()) sb.engine = "sandbox";
        return sb;
    }
    // What a window's event tells beside ms_window's old fields; asked for on an older core.
    struct WindowMore {
        std::string sandbox, identifier;
        int minW = 0, minH = 0;
    };
    WindowMore windowMore(const ms_window &w) const {
        if (now()) return {std::string(sv(w.sandbox)), std::string(sv(w.identifier)), w.min_w, w.min_h};
        WindowMore m;
        char buf[1024];
        if (has(offsetof(ms_host, window_sandbox))) m.sandbox.assign(buf, h_->window_sandbox(h_->ctx, w.id, buf, sizeof buf));
        if (has(offsetof(ms_host, window_identifier))) m.identifier.assign(buf, std::min<size_t>(h_->window_identifier(h_->ctx, w.id, buf, sizeof buf), sizeof buf - 1));
        if (has(offsetof(ms_host, window_min_size))) h_->window_min_size(h_->ctx, w.id, &m.minW, &m.minH);
        return m;
    }
    // Sandboxed clients see this proto global too (they don't by default): app-facing ones only.
    void globalSandboxed(ms_handle global, bool visible) const {
        if (has(offsetof(ms_host, proto_global_sandboxed))) h_->proto_global_sandboxed(h_->ctx, global, visible ? 1u : 0u);
    }
    // A declared outline for a node's edge (node_edge_outline): n pieces (at most
    // MS_OUTLINE_PIECES_MAX, node px, one closed clockwise outline), `cut` the
    // neighbour's rounded box taken out of a covering node (nullptr: none), `bound`
    // what differs from the neighbour's own shape, `gap` px of content kept clear of
    // the edge, flags MS_EDGE_COVER. n 0: none again.
    void nodeEdgeOutline(ms_handle node, const ms_outline_piece *pieces, uint32_t n, const ms_fshape *cut,
                         const ms_frect &bound, float gap, uint32_t flags) const {
        if (has(offsetof(ms_host, node_edge_outline))) h_->node_edge_outline(h_->ctx, node, pieces, n, cut, &bound, gap, flags);
    }
    // node_edge_outline and frame_request are there (a declared outline can be driven frame by frame).
    bool canEdgeOutline() const { return has(offsetof(ms_host, node_edge_outline)) && has(offsetof(ms_host, frame_request)); }
    // nodeEdgeOutline() for a window's or a layer surface's item (its wl_surface handle), in the
    // item's own px. Nothing for anything else.
    void itemEdgeOutline(ms_handle item, const ms_outline_piece *pieces, uint32_t n, const ms_fshape *cut,
                         const ms_frect &bound, float gap, uint32_t flags) const {
        if (has(offsetof(ms_host, item_edge_outline))) h_->item_edge_outline(h_->ctx, item, pieces, n, cut, &bound, gap, flags);
    }
    bool canItemEdgeOutline() const { return canEdgeOutline() && has(offsetof(ms_host, item_edge_outline)); }
    // Asks for onFrame() once, before the next frame is drawn (call it again from
    // onFrame() to keep them coming).
    void frameRequest() const {
        if (!has(offsetof(ms_host, frame_request))) return;
        h_->frame_request(h_->ctx);
    }
    void motionTakeover(uint32_t mask) const {
        if (has(offsetof(ms_host, motion_takeover))) h_->motion_takeover(h_->ctx, mask);
    }
    void overviewScrub(float progress, bool done) const {
        if (!has(offsetof(ms_host, overview_scrub))) return;
        h_->overview_scrub(h_->ctx, progress, done ? 1 : 0);
    }
    // Accounts (instant user switching): see plugin.h.
    uint32_t pidUid(uint32_t pid) const { return has(offsetof(ms_host, pid_uid)) ? h_->pid_uid(h_->ctx, pid) : 0xffffffffu; }
    bool canSwitchOwner() const { return has(offsetof(ms_host, socket_listen_fd)); }
    void ownerSet(uint32_t uid) const {
        if (has(offsetof(ms_host, owner_set))) h_->owner_set(h_->ctx, uid);
    }
    uint32_t ownerGet() const { return now() ? now()->owner : has(offsetof(ms_host, owner_get)) ? h_->owner_get(h_->ctx) : 0xffffffffu; }
    bool waylandListenFd(int fd) const { return has(offsetof(ms_host, wayland_listen_fd)) && h_->wayland_listen_fd(h_->ctx, fd) != 0; }
    ms_handle socketListenFd(int fd) const { return has(offsetof(ms_host, socket_listen_fd)) ? h_->socket_listen_fd(h_->ctx, fd) : 0; }
    void workspaceAxis(bool horizontal) const {
        if (has(offsetof(ms_host, workspace_axis))) h_->workspace_axis(h_->ctx, horizontal ? 1 : 0);
    }
    void pointerGrabBegin() const { if (has(offsetof(ms_host, pointer_grab_begin))) h_->pointer_grab_begin(h_->ctx); }
    void inputPopupPin(bool on) const {
        if (has(offsetof(ms_host, input_popup_pin))) h_->input_popup_pin(h_->ctx, on ? 1 : 0);
    }
    void luminanceWatch(uint32_t intervalMs) const {
        if (has(offsetof(ms_host, luminance_watch))) h_->luminance_watch(h_->ctx, intervalMs);
    }
    void inputConfig(const ms_input_config &c) const {
        if (has(offsetof(ms_host, input_config))) h_->input_config(h_->ctx, &c);
    }
    // Sticky modifiers, double taps and the Caps Lock key (plugin.h ms_key_modes).
    void keyModes(const ms_key_modes &m) const {
        if (!has(offsetof(ms_host, key_modes))) return;
        h_->key_modes(h_->ctx, &m);
    }
    bool canKeyModes() const { return has(offsetof(ms_host, key_modes)); }
    // Screen capture by clients (plugin.h capture_clients): one executable path a line, '?' first
    // for grant-only. An older core lets every unsandboxed client capture.
    bool canCaptureClients() const { return has(offsetof(ms_host, capture_clients)); }
    void captureClients(const std::string &exes) const {
        if (!has(offsetof(ms_host, capture_clients))) return;
        h_->capture_clients(h_->ctx, exes.c_str());
    }
    void captureGrant(uint32_t pid, uint32_t kind, uint64_t id, bool on) const {
        if (has(offsetof(ms_host, capture_grant))) h_->capture_grant(h_->ctx, pid, kind, id, on ? 1 : 0);
    }
    void setKeymap(const ms_keymap &km) const {
        if (!has(offsetof(ms_host, set_keymap))) return;
        h_->set_keymap(h_->ctx, &km);
    }
    void setKeymap(std::string_view layout, std::string_view variant = {}, std::string_view options = {},
                   std::string_view keymapText = {}) const {
        const ms_keymap km{ms(layout), ms(variant), ms(options), ms(keymapText)};
        return setKeymap(km);
    }
    // Remote desktop (plugin.h remote_input): one event of a session the person allowed. False if
    // refused (locked) or on an older core.
    void remoteInput(uint32_t kind, uint32_t code = 0, bool pressed = false, double x = 0, double y = 0) const {
        if (!has(offsetof(ms_host, remote_input))) return;
        const ms_remote_input ev{kind, code, pressed ? 1u : 0u, 0, x, y};
        h_->remote_input(h_->ctx, &ev);
    }
    bool canRemoteInput() const { return has(offsetof(ms_host, remote_input_now)); }
    // The input hook running now is a remote session's event: no prompt takes it as an answer.
    bool remoteInputNow() const { return now() ? now()->remote_input != 0 : has(offsetof(ms_host, remote_input_now)) && h_->remote_input_now(h_->ctx) != 0; }
    // The pointer to (x, y) (main px, as onPointer's), right after this hook. False if refused
    // (locked) or on an older core.
    void pointerWarp(double x, double y) const { if (has(offsetof(ms_host, pointer_warp))) h_->pointer_warp(h_->ctx, x, y); }
    // The core tells of subsurfaces' commits (onWindowContent): it came with pointer_warp.
    bool tellsWindowContent() const { return has(offsetof(ms_host, pointer_warp)); }

    // A window out of every screen capture, or back in (plugin.h window_capture_hide). False: no
    // such window, or an older core.
    bool canCaptureHide() const { return has(offsetof(ms_host, window_capture_hide)); }
    void captureHide(uint64_t win, bool on) const { if (canCaptureHide()) h_->window_capture_hide(h_->ctx, win, on ? 1 : 0); }
    // Input for the plugin's own cards alone (plugin.h secure_input: MS_SECURE_KEYS | _POINTER; 0: over).
    void secureInput(uint32_t mask) const {
        if (has(offsetof(ms_host, secure_input))) h_->secure_input(h_->ctx, mask);
    }
    // A test run (plugin.h test_input). False on an older core, too.
    bool testInput() const { return now() ? now()->test_input != 0 : has(offsetof(ms_host, test_input)) && h_->test_input(h_->ctx) != 0; }
    // Every pop-up of the window closed, as by a click outside (plugin.h window_popups_dismiss).
    bool canPopupsDismiss() const { return has(offsetof(ms_host, window_popups_dismiss)); }
    // Whether it has any open (true if that isn't known: only the focused window's is told).
    bool popupsOpen(uint64_t win) const { return now() && now()->popups_of == win ? now()->popups > 0 : canPopupsDismiss(); }
    void popupsDismiss(uint64_t win) const { if (canPopupsDismiss()) h_->window_popups_dismiss(h_->ctx, win); }
    // A drag and drop is going on, anyone's (plugin.h dnd_active; its changes: onDndChanged).
    // The compositor's process, which isn't this one when the plugin runs in its own (apart()).
    uint32_t corePid() const { return now() && now()->size >= sizeof(ms_now) && now()->core_pid ? now()->core_pid : uint32_t(::getpid()); }
    bool apart() const { return now() && now()->size >= sizeof(ms_now) && now()->apart != 0; }
    bool dndActive() const { return now() ? now()->dnd_active != 0 : has(offsetof(ms_host, dnd_active)) && h_->dnd_active(h_->ctx) != 0; }
    // How the bars' glass sees a surface or a node (plugin.h glass_view); the glass's sigma, physical px.
    bool canGlassView() const { return has(offsetof(ms_host, glass_view)); }
    float glassView(ms_handle item, uint32_t view, ms_handle of = 0, float reach = 0.f) const {
        return canGlassView() ? h_->glass_view(h_->ctx, item, view, of, reach) : 0.f;
    }
    // `item` stands where `from` was: its glass goes on from that one's (plugin.h glass_from).
    void glassFrom(ms_handle item, ms_handle from) const {
        if (item && from && has(offsetof(ms_host, glass_from))) h_->glass_from(h_->ctx, item, from);
    }
    // Scroll capture (ms_host.window_damage / window_read / window_scroll).
    bool hasWindowProbe() const { return has(offsetof(ms_host, window_scroll)); }
    // Rects redrawn since the last call (the first starts watching); -1: no window.
    int windowDamage(uint64_t win, std::vector<ms_rect> &out, int max = 32) const {
        out.clear();
        if (!has(offsetof(ms_host, window_damage))) return -1;
        out.resize(max > 0 ? size_t(max) : 0);
        int n = h_->window_damage(h_->ctx, win, out.data(), max);
        out.resize(n > 0 ? size_t(n) : 0);
        return n;
    }
    void windowDamageStop(uint64_t win) const {
        if (has(offsetof(ms_host, window_damage))) h_->window_damage(h_->ctx, win, nullptr, -1);
    }
    // The window's RGBA pixels into `px` (resized as needed); false if it can't be drawn.
    bool windowRead(uint64_t win, std::vector<uint8_t> &px, int &w, int &h, double scale = 0) const {
        if (!has(offsetof(ms_host, window_read))) return false;
        int32_t ww = 0, hh = 0;
        if (h_->window_read(h_->ctx, win, scale, px.data(), px.size(), &ww, &hh)) { w = ww; h = hh; return true; }
        if (ww <= 0 || hh <= 0) return false;
        px.resize(size_t(ww) * size_t(hh) * 4);
        if (!h_->window_read(h_->ctx, win, scale, px.data(), px.size(), &ww, &hh)) return false;
        w = ww; h = hh;
        return true;
    }
    // With its pop-ups on it. `at`: the picture's top left in the window's logical px, its size in px. An older core: without them.
    bool canReadOpen() const { return has(offsetof(ms_host, window_read_open)); }
    bool windowReadOpen(uint64_t win, std::vector<uint8_t> &px, ms_rect &at, double scale = 0) const {
        at = {};
        if (!canReadOpen()) return windowRead(win, px, at.w, at.h, scale);
        for (int i = 0; i < 2; ++i) {
            if (h_->window_read_open(h_->ctx, win, scale, px.data(), px.size(), &at)) return true;
            if (at.w <= 0 || at.h <= 0) return false;
            px.resize(size_t(at.w) * size_t(at.h) * 4);
        }
        return false;
    }
    // hold: the window keeps the pointer focus after it (one gesture of several scrolls; end it with end).
    bool windowScroll(uint64_t win, double x, double y, double dx, double dy, bool end, bool hold = false, bool apart = false) const {
        return has(offsetof(ms_host, window_scroll)) &&
               h_->window_scroll(h_->ctx, win, x, y, dx, dy, (end ? MS_SCROLL_END : 0) | (hold ? MS_SCROLL_HOLD : 0) | (apart && canApart() ? MS_SCROLL_APART : 0)) != 0;
    }
    // A browser's page without the browser around it (plugin.h window_page_only); Window::pageOnly() once it is so.
    bool canPageOnly() const { return has(offsetof(ms_host, window_page_only)); }
    void pageOnly(uint64_t win, bool on) const { if (canPageOnly()) h_->window_page_only(h_->ctx, win, on ? 1 : 0); }
    // Input for one window only (plugin.h window_input). Look at the window for what it did.
    bool canWindowInput() const { return has(offsetof(ms_host, window_input)); }
    void windowInput(uint64_t win, uint32_t kind, double x = 0, double y = 0, uint32_t keysym = 0, uint32_t mods = 0, bool apart = false, bool popups = false) const {
        const ms_window_input ev{kind, keysym, mods, (apart && canApart() ? uint32_t(MS_WINDOW_INPUT_APART) : 0u) | (popups && canReadOpen() ? uint32_t(MS_WINDOW_INPUT_POPUPS) : 0u), x, y};
        if (canWindowInput()) h_->window_input(h_->ctx, win, &ev);
    }
    // Whether that can be while the person is in another window (`apart`), and whether they hold a button, a drag or a pop-up now.
    bool canApart() const { return canWindowInput() && now() && now()->input & MS_INPUT_APART; }
    // What pressed last, if no key came after it: a finger or a pen, the mouse.
    bool lastTouched() const { return now() && now()->input & MS_INPUT_TOUCHED; }
    bool lastClicked() const { return now() && now()->input & MS_INPUT_CLICKED; }
    bool pointerHeld() const { return now() && now()->input & MS_INPUT_POINTER_HELD; }
    bool touchOnly() const { return now() && now()->input & MS_INPUT_TOUCH_ONLY; }
    // What the client with the pointer wants the cursor to be (ms_cursor_kind).
    uint32_t cursorKind() const { return canWindowInput() && now() ? now()->cursor : 0u; }
    uint32_t processPid(ms_handle proc) const { return has(offsetof(ms_host, process_pid)) ? h_->process_pid(h_->ctx, proc) : 0; }
    bool processSignal(ms_handle proc, int sig) const {
        return has(offsetof(ms_host, process_signal)) && h_->process_signal(h_->ctx, proc, sig) != 0;
    }

    // The camera over the workspaces: centred on `position`, at `zoom` (1 at rest).
    void camera(float position, float zoom = 1.f, bool follow = false) const {
        if (has(offsetof(ms_host, camera_set))) h_->camera_set(h_->ctx, position, zoom, 0, follow ? 1 : 0);
    }
    // The next camera() is for a swipe's fingers there: the core goes on with them (see plugin.h).
    uint64_t gpuTime() const { return has(offsetof(ms_host, gpu_time)) ? h_->gpu_time(h_->ctx) : 0; }
    void cameraFollow(const ms_camera_follow &f) const {
        if (has(offsetof(ms_host, camera_follow))) h_->camera_follow(h_->ctx, &f);
    }
    // The camera's strip (see ms_camera_params); nullptr: the core's.
    bool canCameraParams() const { return has(offsetof(ms_host, camera_params)); }
    void cameraParams(const ms_camera_params *p) const {
        if (!has(offsetof(ms_host, camera_params))) return;
        h_->camera_params(h_->ctx, p);
    }
    // The surface the pointer is on, 0 if none (or a core that can't say).
    ms_handle pointerFocus() const { return now() ? now()->pointer_focus : has(offsetof(ms_host, pointer_focus)) ? h_->pointer_focus(h_->ctx) : 0; }
    bool canPointerFocus() const { return has(offsetof(ms_host, pointer_focus)); }
    // A SNAPSHOT node's picture from w x h premultiplied RGBA bytes (R first).
    void nodePixels(ms_handle node, int32_t w, int32_t h, const uint8_t *rgba) const {
        if (has(offsetof(ms_host, node_pixels))) h_->node_pixels(h_->ctx, node, w, h, rgba);
    }
    bool canNodePixels() const { return has(offsetof(ms_host, node_pixels)); }
    // Room for `open` (0..1) of a workspace in the strip before workspace
    // `before` (0: none), springing on `curve`.
    void stripSlot(uint32_t before, float open, uint32_t curve = MS_CURVE_OVERVIEW) const {
        if (has(offsetof(ms_host, strip_slot))) h_->strip_slot(h_->ctx, before, open, curve);
    }
    bool canStripSlot() const { return has(offsetof(ms_host, strip_slot)); }
    // A surface's glass and rim faded to `opacity` on `curve`, shadow and
    // content kept (see ms_host.item_fx_opacity); < 0: off.
    void itemFxOpacity(ms_handle surface, float opacity, uint32_t curve = MS_CURVE_WINDOW_FADE) const {
        if (has(offsetof(ms_host, item_fx_opacity))) h_->item_fx_opacity(h_->ctx, surface, opacity, curve);
    }
    // A node drawn in an item's own px, z an offset from its (see
    // ms_host.node_attach); surface 0 detaches.
    void nodeAttach(ms_handle node, ms_handle surface) const {
        if (has(offsetof(ms_host, node_attach))) h_->node_attach(h_->ctx, node, surface);
    }
    bool canNodeAttach() const { return has(offsetof(ms_host, node_attach)); }
    // Every output's hardware gamma LUT: r, g, b of n entries each, in that
    // order (see ms_host.output_gamma); empty = bypass. The outputs that
    // took it, -1 on a core without it.
    // Adaptive brightness's shroud as a colour transform (see
    // ms_host.shroud_set): a full one's transmission, the default cover.
    void shroudSet(float transmission, float defaultCover) const {
        if (!has(offsetof(ms_host, shroud_set))) return;
        h_->shroud_set(h_->ctx, transmission, defaultCover);
    }
    // A window's, layer's or node's cover (< 0: the default).
    void itemShroud(ms_handle item, float cover) const {
        if (has(offsetof(ms_host, item_shroud))) h_->item_shroud(h_->ctx, item, cover);
    }
    // Idle inhibited (a client's idle-inhibit object or the plugin's own);
    // false on a core without it.
    bool idleInhibited() const { return now() ? now()->idle_inhibited != 0 : has(offsetof(ms_host, idle_inhibited)) && h_->idle_inhibited(h_->ctx) != 0; }
    bool sessionLocked() const { return now() ? now()->locked != 0 : has(offsetof(ms_host, session_locked)) && h_->session_locked(h_->ctx) != 0; }
    // Canvases (see ms_host.canvas_size): a CANVAS node's texture size in
    // px (opaque: every pixel covered at alpha 1); canvas_paint() paints it
    // whole before the next frame.
    void canvasSize(ms_handle node, int32_t w, int32_t h, bool opaque = false) const {
        if (has(offsetof(ms_host, gl_make_current))) h_->canvas_size(h_->ctx, node, w, h, opaque ? 1u : 0u);
    }
    // Part of a canvas (texture px) to repaint before the next frame.
    void canvasDamage(ms_handle node, const ms_rect &r) const {
        if (has(offsetof(ms_host, gl_make_current))) h_->canvas_damage(h_->ctx, node, &r);
    }
    // All of it.
    void canvasDamage(ms_handle node) const {
        if (has(offsetof(ms_host, gl_make_current))) h_->canvas_damage(h_->ctx, node, nullptr);
    }
    // Hard damage (actual layout / file / widget bounds change): signals the core to re-capture into desktop blur.
    void canvasHardDamage(ms_handle node) const {
        const ms_rect r{0, 0, -1, -1};
        if (has(offsetof(ms_host, gl_make_current))) h_->canvas_damage(h_->ctx, node, &r);
    }
    // A GL function of the core's context (for Skia's GrGLInterface).
    void *glProc(const char *name) const {
        return has(offsetof(ms_host, gl_make_current)) ? h_->gl_proc(h_->ctx, name) : nullptr;
    }
    // The core's GL context current outside onCanvasPaint() (GPU setup and
    // teardown: in the constructor, in onUnload()).
    bool glMakeCurrent() const {
        return has(offsetof(ms_host, gl_make_current)) && h_->gl_make_current(h_->ctx) != 0;
    }
    bool canCanvas() const { return has(offsetof(ms_host, gl_make_current)); }
    // A VIEW node (MS_NODE_VIEW) showing `crop` (texture px) of CANVAS `source`, live; `source` 0: nothing.
    void nodeView(ms_handle node, ms_handle source, const ms_rect &crop) const {
        if (has(offsetof(ms_host, node_view))) h_->node_view(h_->ctx, node, source, &crop);
    }
    bool canView() const { return has(offsetof(ms_host, node_view)); }
    // A node's own edge bloom (strength 0-3, reach 1-16 px) springing there on `curve`; strength < 0: the global look.
    void nodeBloom(ms_handle node, float strength, float reachPx, uint32_t curve = MS_CURVE_DEFAULT) const {
        if (has(offsetof(ms_host, node_bloom))) h_->node_bloom(h_->ctx, node, strength, reachPx, curve);
    }
    // A node's own glass (plugin.h ms_glass_look; null: the session's). On an older core: the session's always.
    void nodeGlass(ms_handle node, const ms_glass_look *look) const {
        if (has(offsetof(ms_host, node_glass))) h_->node_glass(h_->ctx, node, look);
    }
    // A keyboard on the screen (plugin.h screen_inset, node_fingers; nothing on an older core).
    bool canInset() const { return has(offsetof(ms_host, node_fingers)); }
    void screenInset(int32_t top, int32_t right, int32_t bottom, int32_t left) const {
        if (canInset()) h_->screen_inset(h_->ctx, top, right, bottom, left);
    }
    void nodeFingers(ms_handle node, bool on) const {
        if (canInset()) h_->node_fingers(h_->ctx, node, on);
    }
    // Whether a window is a game (plugin.h window_game).
    void windowGame(uint64_t win, bool on) const {
        if (has(offsetof(ms_host, window_game))) h_->window_game(h_->ctx, win, on);
    }
    // An X11 window that knows its place on the screen; where one that floats goes (plugin.h).
    void windowPopupsAt(uint64_t win, bool on, int x, int y) const {
        if (has(offsetof(ms_host, window_popups_at))) h_->window_popups_at(h_->ctx, win, on, x, y);
    }
    bool canPlaceX11() const { return has(offsetof(ms_host, window_float_at)); }
    void windowFloatAt(uint64_t win, int x, int y) const {
        if (canPlaceX11()) h_->window_float_at(h_->ctx, win, x, y);
    }
    // The edges a finger can draw something out of (plugin.h touch_edges): bits 1 << MS_SIDE_*.
    void touchEdges(uint32_t sides) const {
        if (has(offsetof(ms_host, touch_edges))) h_->touch_edges(h_->ctx, sides);
    }
    bool canBloom() const { return has(offsetof(ms_host, node_bloom)); }
    // Stretches of a node's edge another surface or the screen carries on from (ms_host.
    // node_fused_edges; none: the core's own guesses).
    void nodeFusedEdges(ms_handle node, const ms_fused_span *spans, uint32_t n) const {
        if (has(offsetof(ms_host, node_fused_edges))) h_->node_fused_edges(h_->ctx, node, spans, n);
    }
    // The keyboard's repeat (keys a second, ms before the first); false on a core without it,
    // which sends no onKeyUp() either (a plugin must not repeat a key it can't see let go).
    // A drag of the plugin's data (types and bytes) from the button held now: see ms_host.dnd_start.
    struct DndItem {
        std::string mime, data;
    };
    void dndStart(const std::vector<DndItem> &items, uint32_t actions = MS_DND_COPY) const {
        if (!has(offsetof(ms_host, dnd_start))) return;
        std::vector<ms_dnd_item> v;
        for (const DndItem &i : items) v.push_back({ms(i.mime), i.data.data(), i.data.size()});
        h_->dnd_start(h_->ctx, v.data(), uint32_t(v.size()), actions);
    }
    // The node takes drags (onDndOver, onDndDrop).
    void nodeDrop(ms_handle node, bool on) const { if (has(offsetof(ms_host, node_drop))) h_->node_drop(h_->ctx, node, on ? 1 : 0); }
    bool canDnd() const { return has(offsetof(ms_host, node_drop)); }
    // The primary output's picture (region logical px, nullptr: all of it)
    // after its next frame: onOutputCaptured(request, cap). 0 if refused.
    ms_handle outputCapture(const ms_rect *region = nullptr, bool cursor = false) const {
        return has(offsetof(ms_host, output_capture)) ? h_->output_capture(h_->ctx, region, cursor ? MS_CAPTURE_CURSOR : 0) : 0;
    }
    bool canOutputCapture() const { return has(offsetof(ms_host, output_capture)); }
    // Recording (plugin.h record_start): the frames' size for a region, the encoder
    // spawned with them on its stdin (a process handle), and its end.
    bool recordSize(const ms_rect *region, int32_t &w, int32_t &h) const {
        const ms_now *t = now();
        if (!t) return has(offsetof(ms_host, record_stop)) && h_->record_size(h_->ctx, region, &w, &h) != 0;
        w = t->output_px_w, h = t->output_px_h;
        if (region) {
            const auto px = [&](int32_t v, int32_t most) { return std::clamp(int32_t(std::lround(v * t->output_scale)), 0, most); };
            const int32_t x0 = px(region->x, w), y0 = px(region->y, h);
            w = px(region->x + region->w, w) - x0, h = px(region->y + region->h, h) - y0;
        }
        return w > 0 && h > 0;
    }
    ms_handle recordStart(const ms_rect *region, bool cursor, uint32_t fps, std::string_view command, std::string_view tag = {}) const {
        if (!has(offsetof(ms_host, record_stop))) return 0;
        const ms_handle own = pick();
        const ms_handle h = h_->record_start(h_->ctx, region, cursor ? MS_CAPTURE_CURSOR : 0, fps, ms(command), ms(tag));
        return own ? own : h;
    }
    void recordStop(ms_handle recording) const { if (has(offsetof(ms_host, record_stop))) h_->record_stop(h_->ctx, recording); }
    bool canRecord() const { return has(offsetof(ms_host, record_stop)); }
    // The character the key being handled in key() types, layout and modifiers applied
    // (Shift+8: '*'); 0: nothing, outside key(), or a core without it.
    uint32_t keyChar() const { return now() ? now()->key_char : has(offsetof(ms_host, key_char)) ? h_->key_char(h_->ctx) : 0; }
    // The wallpaper the core draws under the desktop ("" built-in).
    void wallpaperSet(std::string_view path) const {
        if (!has(offsetof(ms_host, wallpaper_set))) return;
        h_->wallpaper_set(h_->ctx, ms(path));
    }
    // The node catching the pointer where it is (0: a surface or nothing gets it).
    ms_handle pointerNode() const { return now() ? now()->pointer_node : has(offsetof(ms_host, pointer_node)) ? h_->pointer_node(h_->ctx) : 0; }
    bool canPointerNode() const { return has(offsetof(ms_host, pointer_node)); }
    // No pointer picture while hidden (it still moves and clicks).
    // The flag outlives a reload: clear it in onUnload().
    void cursorHide(bool hidden) const {
        if (!has(offsetof(ms_host, cursor_hide))) return;
        h_->cursor_hide(h_->ctx, hidden ? 1u : 0u);
    }
    // A SNAPSHOT node's picture as the core's GL texture (borrowed; canvas_paint only).
    bool nodeTexture(ms_handle node, ms_texture &out) const {
        return has(offsetof(ms_host, node_texture)) && h_->node_texture(h_->ctx, node, &out) != 0;
    }
    bool canNodeTexture() const { return has(offsetof(ms_host, node_texture)); }
    // Sets the seat's clipboard selection with one or more MIME types (empty clears it).
    bool canClipboardSet() const { return has(offsetof(ms_host, clipboard_set)); }
    void clipboardSet(const std::vector<DndItem> &items) const {
        if (!has(offsetof(ms_host, clipboard_set))) return;
        std::vector<ms_dnd_item> v;
        v.reserve(items.size());
        for (const DndItem &i : items) v.push_back({ms(i.mime), i.data.data(), i.data.size()});
        h_->clipboard_set(h_->ctx, v.empty() ? nullptr : v.data(), uint32_t(v.size()));
    }
    // A compose canvas (see ms_host.canvas_backdrop): the plugin draws it whole, from what is
    // under `extent` (texture px) and `margin` px round it; onCanvasPaint() then records
    // (MS_CANVAS_RECORD) and onCanvasCompose() draws.
    void canvasBackdrop(ms_handle node, const ms_rect &extent, int32_t margin) const {
        if (has(offsetof(ms_host, canvas_backdrop))) h_->canvas_backdrop(h_->ctx, node, &extent, margin);
    }
    // An ordinary canvas again.
    void canvasBackdropOff(ms_handle node) const {
        if (has(offsetof(ms_host, canvas_backdrop))) h_->canvas_backdrop(h_->ctx, node, nullptr, 0);
    }
    bool canCanvasCompose() const { return has(offsetof(ms_host, canvas_backdrop)); }
    bool keyRepeat(int32_t &rate, int32_t &delay) const {
        if (!has(offsetof(ms_host, key_repeat))) return false;
        if (const ms_now *t = now()) rate = t->repeat_rate, delay = t->repeat_delay;
        else h_->key_repeat(h_->ctx, &rate, &delay);
        return true;
    }
    // onFdReady() while `fd` is readable (events & 1) / writable (& 2),
    // level-triggered; the fd stays yours (unwatch before closing it). A
    // thread's handoff: an eventfd it writes. 0 on an older core.
    ms_handle fdWatch(int fd, uint32_t events = 1) const {
        return has(offsetof(ms_host, fd_unwatch)) ? h_->fd_watch(h_->ctx, fd, events) : 0;
    }
    void fdUnwatch(ms_handle watch) const {
        if (watch && has(offsetof(ms_host, fd_unwatch))) h_->fd_unwatch(h_->ctx, watch);
    }
    // An icon file rasterized by the core (premultiplied RGBA8, size x size,
    // centred).
    bool iconRgba(std::string_view path, int32_t size, uint8_t *out) const {
        return has(offsetof(ms_host, icon_rgba)) && h_->icon_rgba(h_->ctx, ms(path), size, out) != 0;
    }
    // ms_window.parent exists (the core that has it also has session_locked()).
    bool windowParentValid() const { return has(offsetof(ms_host, session_locked)); }
    bool canShroud() const { return has(offsetof(ms_host, item_shroud)); }
    void outputGamma(const std::vector<uint16_t> &ramp) const {
        if (!has(offsetof(ms_host, output_gamma))) return;
        h_->output_gamma(h_->ctx, ramp.empty() ? nullptr : ramp.data(), static_cast<uint32_t>(ramp.size() / 3));
    }

    // Nodes (see Node).
    ms_handle nodeCreate(uint32_t kind) const {
        if (!has(offsetof(ms_host, node_create))) return 0;
        const ms_handle own = pick();
        const ms_handle h = h_->node_create(h_->ctx, kind);
        return own ? own : h;
    }
    void nodeSet(ms_handle node, Node n) const {
        if (!has(offsetof(ms_host, node_set))) return;
        n.raw.icon = ms(n.iconBuf);
        const bool rectF = n.exact && has(offsetof(ms_host, node_rect_f));
        const bool shapesF = n.exactShapes && has(offsetof(ms_host, node_shapes_f));
        if (n.exactShapes) {
            n.raw.shapes = n.roundShapes.data();
            n.raw.nshapes = static_cast<uint32_t>(n.roundShapes.size());
        }
        // The rect and the shapes with their fractions, after the rest.
        if (rectF) n.raw.set &= ~uint32_t(MS_NODE_SET_RECT);
        if (shapesF) n.raw.set &= ~uint32_t(MS_NODE_SET_SHAPES);
        if (n.raw.set || (!rectF && !shapesF)) h_->node_set(h_->ctx, node, &n.raw);
        if (rectF) h_->node_rect_f(h_->ctx, node, &n.frect, n.raw.curve, n.raw.firm);
        if (shapesF) h_->node_shapes_f(h_->ctx, node, n.fshapes.data(), static_cast<uint32_t>(n.fshapes.size()));
    }
    // The node's next rect is for the pointer at (x, y): it goes on with it by itself (see plugin.h).
    bool canFollow() const { return has(offsetof(ms_host, node_follow)); }
    void nodeFollow(ms_handle node, double x, double y) const {
        if (node && has(offsetof(ms_host, node_follow))) h_->node_follow(h_->ctx, node, x, y);
    }
    // An item's shape (see plugin.h); shape nullptr: the whole item.
    void nodeSnapshot(ms_handle node, ms_handle surface, const ms_rect *crop = nullptr) const {
        if (has(offsetof(ms_host, node_snapshot))) h_->node_snapshot(h_->ctx, node, surface, crop);
    }
    // The workspace under an output-local point as the strip is drawn now, and where in it.
    bool spaceAt(double x, double y, uint32_t &space, double &lx, double &ly) const {
        const ms_now *t = now();
        if (!t) return has(offsetof(ms_host, space_at)) && h_->space_at(h_->ctx, x, y, &space, &lx, &ly) != 0;
        const ms_strip_now &s = t->strip;
        const float z = std::max(s.zoom, 0.01f);
        const auto slot = [&](uint32_t ws, uint32_t before, float open) { return !before ? 0.f : (ws >= before ? .5f : -.5f) * open * s.step; };
        for (uint32_t ws = 0; ws < s.count; ++ws) {
            const float along = (float(ws) - s.camera) * s.step + slot(ws, s.slot_before, s.slot) + slot(ws, s.slot_closing_before, s.slot_closing);
            const float left = s.pivot_x * (1.f - s.zoom) + (s.horizontal ? along : 0.f), top = s.pivot_y * (1.f - s.zoom) + (s.horizontal ? 0.f : along);
            const float px = float(x) - left, py = float(y) - top;
            if (px < 0.f || py < 0.f || px >= s.w * s.zoom || py >= s.h * s.zoom) continue;
            space = ws, lx = px / z, ly = py / z;
            return true;
        }
        return false;
    }
    void pointerGrabEnd() const {
        if (has(offsetof(ms_host, pointer_grab_end))) h_->pointer_grab_end(h_->ctx);
    }
    void itemShape(ms_handle surface, const ms_rect *shape, float radius, float shadowStrength = 1.f) const {
        if (has(offsetof(ms_host, item_shape))) h_->item_shape(h_->ctx, surface, shape, radius, shadowStrength);
    }
    void nodeDestroy(ms_handle node) const {
        if (has(offsetof(ms_host, node_destroy))) h_->node_destroy(h_->ctx, node);
    }

private:
    // The core knows this function (its ms_host reaches past it).
    bool has(size_t offset) const { return h_->size >= offset + sizeof(void *); }

    // What holds now, brought up to date by the core before each hook; null on an older core.
    const ms_now *now() const {
        static const ms_now *record = nullptr;
        if (!record && has(offsetof(ms_host, now))) record = h_->now(h_->ctx);
        return record;
    }

    // This side's own number for what the next call makes (ms_host.handle_next), so nothing waits
    // for the core's answer. It starts from the core's clock: above all of an earlier version's,
    // which can't have made 16384 things every millisecond. 0 on an older core.
    ms_handle pick() const {
        if (!has(offsetof(ms_host, handle_next))) return 0;
        static ms_handle last = 0;  // (one for every copy of the Host)
        if (!last) last = MS_HANDLE_PICKED + (h_->time_ms(h_->ctx) << 14);
        h_->handle_next(h_->ctx, ++last);
        return last;
    }

    const ms_host *h_;
};

struct Window {
    uint64_t id = 0;
    ms_handle surface = 0;
    std::string title, appId;
    uint32_t workspace = 0, flags = 0, pid = 0;
    ms_rect rect{};
    uint64_t parent = 0;  // the window this is a child of (a dialog), 0 if none; needs Host::windowParentValid()
    uint32_t output = 0;  // the extra output it is on (OutputInfo::id; rect in its px), 0: the main one's workspaces
    std::string sandbox;     // empty: not sandboxed (Host::sandboxOf)
    std::string identifier;  // its ext-foreign-toplevel-list one, empty: none yet
    int minW = 0, minH = 0;  // its client's own smallest size, 0 along an axis without one
    bool focused() const { return flags & MS_WIN_FOCUSED; }
    bool minimized() const { return flags & MS_WIN_MINIMIZED; }
    bool floating() const { return flags & MS_WIN_FLOATING; }
    bool maximized() const { return flags & MS_WIN_MAXIMIZED; }
    bool ssd() const { return flags & MS_WIN_SSD; }
    bool fullscreen() const { return flags & MS_WIN_FULLSCREEN; }
    bool mapped() const { return flags & MS_WIN_MAPPED; }
    bool keysInhibit() const { return flags & MS_WIN_KEYS_INHIBIT; }      // holds the keyboard (shortcuts inhibit)
    bool captureHidden() const { return flags & MS_WIN_CAPTURE_HIDDEN; }  // left out of screen captures
    bool pageOnly() const { return flags & MS_WIN_PAGE_ONLY; }  // it draws itself as if full screen (window_page_only)
    bool pointerLocked() const { return flags & MS_WIN_POINTER_LOCKED; }  // its pointer is locked (mouse look)
};

// One connected output (ms_output_info), the main one included.
struct OutputInfo {
    uint32_t id = 0;
    bool primary = false;
    std::string name;
    ms_rect rect{};  // in the layout, logical px; the main output at 0,0
    double scale = 1.0;
    uint32_t refreshMhz = 0;
    uint32_t maxWindows = 0;  // the Settings' tile limit, 0: unset
};

struct LayerSurface {
    ms_handle surface = 0;
    std::string nameSpace;
    uint32_t layer = 0, pid = 0;
    ms_rect rect{};
};

// Everything the compositor has told the plugin, current as of the hook
// that's running (after a reload it's rebuilt by the replay).
struct World {
    std::map<uint64_t, Window> windows;
    std::map<ms_handle, LayerSurface> layers;
    ms_workspaces workspaces{};
    ms_output output{};
    std::vector<OutputInfo> outputs;  // every connected one (outputs()), the main one first
    // The connected extra (not main) output with this id, or null.
    const OutputInfo *extraOutput(uint32_t id) const {
        for (auto &o : outputs)
            if (o.id == id && !o.primary) return &o;
        return nullptr;
    }
    const Window *focused() const {
        for (auto &[id, w] : windows)
            if (w.focused()) return &w;
        return nullptr;
    }
};

// Override what you need; every hook runs on the compositor's thread.
class Plugin {
public:
    explicit Plugin(const ms_host *h) : host(h) {}
    virtual ~Plugin() = default;

    Host host;
    World world;

    // Going away: host.stash() what the next version needs (the destructor runs next).
    virtual void onUnload() {}
    virtual void onWindow(uint32_t /*what: MS_ADDED...*/, const Window &) {}
    virtual void onLayer(uint32_t /*what*/, const LayerSurface &) {}
    virtual void onWorkspaces(const ms_workspaces &) {}
    virtual void onOutput(const ms_output &) {}
    // Every connected output, whenever any changed (world.outputs is current).
    virtual void onOutputs() {}
    // A key press before the compositor's bindings: true takes it.
    virtual bool onKey(uint32_t /*keysym*/, uint32_t /*mods*/) { return false; }
    // A window's / layer's surface or a node stopped animating (see plugin.h).
    virtual void onSettled(ms_handle /*item*/) {}
    // A window asks to be moved: true takes it (the pointer grab is then
    // the plugin's until onGrabEnd).
    virtual bool onMoveRequest(uint64_t /*window*/) { return false; }
    virtual void onButton(uint32_t /*button*/, bool /*pressed*/) {}
    virtual void onGrabEnd(bool /*cancelled*/) {}
    // A window asks for server-side decorations: true grants them.
    virtual bool onDecoration(uint64_t /*window*/, bool /*serverSide*/) { return false; }
    // A window closing (motionTakeover MS_TAKE_CLOSE): `node` is a SNAPSHOT
    // node of its last frame where it was; true takes it (animate, destroy).
    virtual bool onClosing(uint64_t /*window*/, ms_handle /*node*/) { return false; }
    // A window asks to be resized by the pointer (edges: xdg resize_edge
    // bits); true takes the pointer as onMoveRequest does.
    virtual bool onResizeRequest(uint64_t /*window*/, uint32_t /*edges*/) { return false; }
    // The primary output's luminance grid (see plugin.h luminance).
    virtual void onLuminance(const float * /*grid*/, uint32_t /*w*/, uint32_t /*h*/, uint32_t /*outW*/, uint32_t /*outH*/) {}
    // A client asked for a screen frame (see plugin.h capture_frame).
    virtual void onCaptureFrame(ms_handle /*client*/, uint32_t /*pid*/, uint32_t /*protocol*/, ms_handle /*output*/, bool /*cursor*/) {}
    // The camera moved this frame; `settled` on the frame it comes to rest.
    virtual void onCamera(float /*position*/, float /*zoom*/, bool /*settled*/) {}
    // The release of a key onKey() let through (it reaches the client anyway).
    virtual void onKeyRelease(uint32_t /*keysym*/, uint32_t /*mods*/) {}
    // A press none of Host::keyRules() names: it went on to the core's bindings and the client.
    virtual void onKeyPassed(uint32_t /*keysym*/, uint32_t /*mods*/) {}
    // After any of the hooks here, and before a key's answer: the place to say what changed about
    // Host::keyRules(). Often: it must cost nothing when nothing changed.
    virtual void onHookDone() {}
    // Input happened, locked or not (module `activity`, ≤ every 200 ms).
    virtual void onActivity() {}
    // A scroll before any client (see ms_module.axis): true takes it.
    virtual bool onAxis(double /*dx*/, double /*dy*/, int32_t /*v120x*/, int32_t /*v120y*/, uint32_t /*source*/) { return false; }
    virtual void onSocketOpen(ms_handle /*listener*/, ms_handle /*conn*/, uint32_t /*pid*/, std::string_view /*tag*/) {}
    virtual void onSocketLine(ms_handle /*conn*/, std::string_view /*line*/) {}
    virtual void onSocketClosed(ms_handle /*conn*/) {}
    virtual void onProtoObject(ms_handle /*object*/, std::string_view /*iface*/, uint32_t /*version*/, ms_handle /*client*/,
                               std::string_view /*tag*/) {}
    virtual void onProtoRequest(ms_handle /*object*/, uint32_t /*opcode*/, const Args &) {}
    virtual void onProtoDestroyed(ms_handle /*object*/) {}
    virtual void onTimer(ms_handle) {}
    // Before a frame is drawn, once per frameRequest(); `nowUs` CLOCK_MONOTONIC.
    virtual void onFrame(uint64_t /*nowUs*/) {}
    virtual std::string onCommand(std::string_view cmd) { return "unknown command: " + std::string(cmd); }
    virtual void onSurfaceCommit(ms_handle /*surface*/) {}
    // Return true on a gesture's MS_GESTURE_BEGIN to take the whole gesture.
    virtual bool onGesture(const ms_gesture &) { return false; }
    virtual void onPointer(double /*x*/, double /*y*/) {}
    virtual void onProcessOpen(ms_handle /*process*/, uint32_t /*pid*/, std::string_view /*tag*/) {}
    virtual void onProcessExit(ms_handle /*process*/, int32_t /*status*/) {}
    // Paint a CANVAS node into target.fbo (bound; GL current): at least
    // target.damage, all of it when target.fresh. See ms_canvas_target.
    virtual void onCanvasPaint(ms_handle /*node*/, const ms_canvas_target & /*target*/) {}
    // A watched fd is ready (Host::fdWatch): events 1 readable, 2 writable, 4 hung up / error.
    virtual void onFdReady(ms_handle /*watch*/, uint32_t /*events*/) {}
    // The release of a key onKey() took (or a core binding swallowed): see Host::keyRepeat.
    virtual void onKeyUp(uint32_t /*keysym*/, uint32_t /*mods*/) {}
    // The keyboard's gestures (ms_key_gesture): modifiers held for the next key (MS_KEY_LATCHED,
    // 0 when that ends), a modifier double-tapped, the Caps Lock key as an action.
    virtual void onKeyGesture(uint32_t /*what*/, uint32_t /*mods*/) {}
    // A subsurface of the window committed on its own (its video, a browser's page).
    virtual void onWindowContent(uint64_t /*window*/) {}
    // Drag and drop (ms_module.dnd_*): over a drop-target node, return the action taken (0 refuses)
    // and set `mime` to the index of the type wanted.
    virtual uint32_t onDndOver(ms_handle /*node*/, double /*x*/, double /*y*/, const std::vector<std::string_view> & /*mimes*/, uint32_t /*actions*/,
                               bool /*own*/, uint32_t & /*mime*/) {
        return 0;
    }
    virtual void onDndLeave(ms_handle /*node*/) {}
    virtual void onDndDrop(ms_handle /*node*/, double /*x*/, double /*y*/, std::string_view /*mime*/, std::string_view /*data*/, uint32_t /*action*/,
                           bool /*own*/) {}
    virtual void onDndEnd(bool /*dropped*/, uint32_t /*action*/) {}
    // Any drag and drop began or was let go, a client's too (ms_module.dnd_changed).
    virtual void onDndChanged(bool /*active*/) {}
    // Ours is on screen now, or somebody else's (ms_module.desk_shown; only where several people can be signed in).
    // Starts with "on screen"; what is the machine's (its lights, its monitors) is not ours while away.
    virtual void onDeskShown(bool /*on*/) {}
    // A finger on a node with nodeFingers() (an ms_finger_phase), and what the keys of the layout type (ms_module.keymap).
    virtual void onFinger(ms_handle /*node*/, uint32_t /*id*/, uint32_t /*phase*/, double /*x*/, double /*y*/) {}
    virtual void onKeymap(std::string_view /*faces*/) {}
    // Folded as a tablet or not, and whether there is a touchscreen (ms_posture flags; ms_module.posture).
    virtual void onPosture(uint32_t /*flags*/) {}
    // An app's text field has the keyboard, or was pressed (ms_field flags; ms_module.text_field).
    virtual void onTextField(uint32_t /*flags*/) {}
    // What became of a windowPing() (see it).
    virtual void onWindowPinged(uint64_t /*window*/, int64_t /*waited*/) {}
    // An outputCapture() answered: cap (nullptr: it failed). Its fd is the
    // plugin's: close it (this default does).
    // A frame shows what was last painted into this canvas: only in a process of its own, and not from one older than this.
    virtual void onCanvasShown(ms_handle /*node*/) {}
    virtual void onOutputCaptured(ms_handle /*request*/, const ms_capture *cap) {
        if (cap && cap->fd >= 0) ::close(cap->fd);
    }
    // A window's own icon (ms_module.window_icon): a theme name and/or size x size straight
    // RGBA8 (nullptr, 0: none), borrowed for the call; both empty: it took its icon away.
    virtual void onWindowIcon(uint64_t /*window*/, std::string_view /*name*/, const uint8_t * /*rgba*/, int /*size*/) {}
    // A window asks to be activated with a good token (`kind`: MS_ACTIVATION_INPUT or
    // MS_ACTIVATION_LAUNCH): true for the core to bring it up and focus it.
    // A window asked for full screen on another monitor than its own (0: the main one): moved there, or not.
    // A finger came down on a node of ours, where the pointer is: true if it drags what is there at once.
    virtual bool onTouch() { return false; }
    virtual bool onFullscreenMonitor(uint64_t /*window*/, uint32_t /*output*/) { return false; }
    virtual bool onWindowActivation(uint64_t /*window*/, uint32_t /*kind*/, std::string_view /*token*/) { return true; }
    // A client set the clipboard selection (`appId` is "" for layer surfaces / data-control).
    virtual void onClipboardOwner(std::string_view /*appId*/) {}
    // Draw a compose canvas from what canvas_paint() kept and `backdrop` (what is under it,
    // the core's texture, no copy). Runs while the core builds a frame: call NO host
    // function here. False: not drawn (the canvas is left out of the frame).
    virtual bool onCanvasCompose(ms_handle /*node*/, const ms_canvas_target & /*target*/, const ms_canvas_backdrop & /*backdrop*/) {
        return false;
    }
};

namespace detail {

// Every entry point: an exception stops at the boundary (logged), never
// unwinds into the compositor.
template <class F>
inline auto guard(Plugin *p, const char *where, F &&f) -> decltype(f()) {
    // On the way out, whatever way that is. Not of unload(), whose plugin is taken apart.
    struct Done {
        Plugin *p;
        ~Done() {
            try {
                if (p) p->onHookDone();
            } catch (...) {
            }
        }
    } done{std::strcmp(where, "unload") ? p : nullptr};
    try {
        return f();
    } catch (const std::exception &e) {
        p->host.error(std::string(where) + ": " + e.what());
    } catch (...) {
        p->host.error(std::string(where) + ": unknown exception");
    }
    return decltype(f())();
}

inline Plugin *self(void *s) { return static_cast<Plugin *>(s); }

inline void fill(ms_module *m, Plugin *p) {
    std::memset(m, 0, sizeof *m);
    m->abi_version = MS_ABI_VERSION;
    m->size = sizeof(ms_module);
    m->self = p;
    m->unload = [](void *s) {
        Plugin *p = self(s);
        guard(p, "unload", [&] { p->onUnload(); });
        try {
            delete p;
        } catch (...) {
        }
    };
    m->window = [](void *s, uint32_t what, const ms_window *w) {
        Plugin *p = self(s);
        guard(p, "window", [&] {
            if (what == MS_REMOVED) {
                auto it = p->world.windows.find(w->id);
                Window old = it != p->world.windows.end() ? it->second : Window{};
                if (it != p->world.windows.end()) p->world.windows.erase(it);
                old.id = w->id;
                p->onWindow(what, old);
                return;
            }
            Window &x = p->world.windows[w->id];
            x.id = w->id;
            x.surface = w->surface;
            x.title = std::string(sv(w->title));
            x.appId = std::string(sv(w->app_id));
            x.workspace = w->workspace;
            x.flags = w->flags;
            x.rect = w->rect;
            x.pid = w->pid;
            x.parent = p->host.windowParentValid() ? w->parent : 0;
            x.output = p->host.multiOutput() ? w->output : 0;
            Host::WindowMore more = p->host.windowMore(*w);
            x.sandbox = std::move(more.sandbox), x.identifier = std::move(more.identifier);
            x.minW = more.minW, x.minH = more.minH;
            p->onWindow(what, x);
        });
    };
    m->layer = [](void *s, uint32_t what, const ms_layer *l) {
        Plugin *p = self(s);
        guard(p, "layer", [&] {
            LayerSurface x{l->surface, std::string(sv(l->name_space)), l->layer, l->pid, l->rect};
            if (what == MS_REMOVED)
                p->world.layers.erase(l->surface);
            else
                p->world.layers[l->surface] = x;
            p->onLayer(what, x);
        });
    };
    m->workspaces = [](void *s, const ms_workspaces *ws) {
        Plugin *p = self(s);
        guard(p, "workspaces", [&] {
            p->world.workspaces = *ws;
            p->onWorkspaces(*ws);
        });
    };
    m->output = [](void *s, const ms_output *o) {
        Plugin *p = self(s);
        guard(p, "output", [&] {
            p->world.output = *o;
            p->onOutput(*o);
        });
    };
    m->key = [](void *s, uint32_t sym, uint32_t mods, uint32_t pressed) -> int {
        Plugin *p = self(s);
        if (!pressed) {
            guard(p, "key", [&] { p->onKeyRelease(sym, mods); });
            return 0;
        }
        if (pressed == 3) {
            guard(p, "key", [&] { p->onKeyPassed(sym, mods); });
            return 0;
        }
        return guard(p, "key", [&] { return p->onKey(sym, mods) ? 1 : 0; });
    };
    m->ask = [](void *s, uint64_t serial, const ms_ask *a) {
        Plugin *p = self(s);
        const bool yes = guard(p, "ask", [&] {
            switch (a->what) {
            case MS_ASK_MOVE: return p->onMoveRequest(a->window);
            case MS_ASK_RESIZE: return p->onResizeRequest(a->window, a->arg);
            case MS_ASK_DECORATION: return p->onDecoration(a->window, true);
            case MS_ASK_CLOSING: return p->onClosing(a->window, a->node);
            case MS_ASK_ACTIVATION: return p->onWindowActivation(a->window, a->arg, sv(a->token));
            case MS_ASK_AXIS: return p->onAxis(a->dx, a->dy, a->v120_x, a->v120_y, a->source);
            case MS_ASK_TOUCH: return p->onTouch();
            case MS_ASK_MONITOR: return p->onFullscreenMonitor(a->window, a->arg);
            default: return false;
            }
        });
        p->host.answer(serial, yes);
    };
    m->dnd_at = [](void *s, ms_handle node, double x, double y, const ms_str *mimes, uint32_t n, uint32_t actions, uint32_t own) {
        Plugin *p = self(s);
        guard(p, "dnd_at", [&] {
            std::vector<std::string_view> v;
            v.reserve(n);
            for (uint32_t i = 0; i < n; ++i) v.push_back(sv(mimes[i]));
            uint32_t chosen = UINT32_MAX;
            const uint32_t action = p->onDndOver(node, x, y, v, actions, own != 0, chosen);
            p->host.dndAccept(node, chosen, action);
        });
    };
    m->key_ask = [](void *s, uint64_t serial, uint32_t sym, uint32_t mods) {
        Plugin *p = self(s);
        // guard() says the rules as this key left them; then the answer, which lets the next keys go.
        const bool taken = guard(p, "key", [&] { return p->onKey(sym, mods); });
        p->host.keyAnswer(serial, taken);
    };
    m->move_request = [](void *s, uint64_t w) -> int {
        Plugin *p = self(s);
        return guard(p, "move_request", [&] { return p->onMoveRequest(w) ? 1 : 0; });
    };
    m->button = [](void *s, uint32_t b, uint32_t pressed) {
        Plugin *p = self(s);
        guard(p, "button", [&] { p->onButton(b, pressed != 0); });
    };
    m->grab_end = [](void *s, uint32_t cancelled) {
        Plugin *p = self(s);
        guard(p, "grab_end", [&] { p->onGrabEnd(cancelled != 0); });
    };
    m->decoration = [](void *s, uint64_t w, uint32_t ssd) -> int {
        Plugin *p = self(s);
        return guard(p, "decoration", [&] { return p->onDecoration(w, ssd != 0) ? 1 : 0; });
    };
    m->closing = [](void *s, uint64_t w, ms_handle node) -> int {
        Plugin *p = self(s);
        return guard(p, "closing", [&] { return p->onClosing(w, node) ? 1 : 0; });
    };
    m->activity = [](void *s) {
        Plugin *p = self(s);
        guard(p, "activity", [&] { p->onActivity(); });
    };
    m->axis = [](void *s, double dx, double dy, int32_t vx, int32_t vy, uint32_t source) -> int {
        Plugin *p = self(s);
        return guard(p, "axis", [&] { return p->onAxis(dx, dy, vx, vy, source) ? 1 : 0; });
    };
    m->resize_request = [](void *s, uint64_t w, uint32_t edges) -> int {
        Plugin *p = self(s);
        return guard(p, "resize_request", [&] { return p->onResizeRequest(w, edges) ? 1 : 0; });
    };
    m->luminance = [](void *s, const float *g, uint32_t w, uint32_t h, uint32_t ow, uint32_t oh) {
        Plugin *p = self(s);
        guard(p, "luminance", [&] { p->onLuminance(g, w, h, ow, oh); });
    };
    m->capture_frame = [](void *s, ms_handle c, uint32_t pid, uint32_t proto, ms_handle out, uint32_t cursor) {
        Plugin *p = self(s);
        guard(p, "capture_frame", [&] { p->onCaptureFrame(c, pid, proto, out, cursor != 0); });
    };
    m->settled = [](void *s, ms_handle h) {
        Plugin *p = self(s);
        guard(p, "settled", [&] { p->onSettled(h); });
    };
    m->camera = [](void *s, float position, float zoom, uint32_t settled) {
        Plugin *p = self(s);
        guard(p, "camera", [&] { p->onCamera(position, zoom, settled != 0); });
    };
    m->socket_open = [](void *s, ms_handle l, ms_handle c, uint32_t pid, ms_str tag) {
        Plugin *p = self(s);
        guard(p, "socket_open", [&] { p->onSocketOpen(l, c, pid, sv(tag)); });
    };
    m->socket_data = [](void *s, ms_handle c, const char *line, size_t len) {
        Plugin *p = self(s);
        guard(p, "socket_data", [&] { p->onSocketLine(c, std::string_view(line, len)); });
    };
    m->socket_closed = [](void *s, ms_handle c) {
        Plugin *p = self(s);
        guard(p, "socket_closed", [&] { p->onSocketClosed(c); });
    };
    m->proto_object = [](void *s, ms_handle o, ms_str iface, uint32_t v, ms_handle client, ms_str tag) {
        Plugin *p = self(s);
        guard(p, "proto_object", [&] { p->onProtoObject(o, sv(iface), v, client, sv(tag)); });
    };
    m->proto_request = [](void *s, ms_handle o, uint32_t op, const ms_arg *a, uint32_t n) {
        Plugin *p = self(s);
        guard(p, "proto_request", [&] { p->onProtoRequest(o, op, Args{a, n}); });
    };
    m->proto_destroyed = [](void *s, ms_handle o) {
        Plugin *p = self(s);
        guard(p, "proto_destroyed", [&] { p->onProtoDestroyed(o); });
    };
    m->timer = [](void *s, ms_handle t) {
        Plugin *p = self(s);
        guard(p, "timer", [&] { p->onTimer(t); });
    };
    m->frame = [](void *s, uint64_t now_us) {
        Plugin *p = self(s);
        guard(p, "frame", [&] { p->onFrame(now_us); });
    };
    m->command = [](void *s, ms_str cmd, ms_reply_fn reply, void *user) {
        Plugin *p = self(s);
        std::string out = guard(p, "command", [&] { return p->onCommand(sv(cmd)); });
        if (reply) reply(user, ms(out));
    };
    m->surface_commit = [](void *s, ms_handle h) {
        Plugin *p = self(s);
        guard(p, "surface_commit", [&] { p->onSurfaceCommit(h); });
    };
    m->gesture = [](void *s, const ms_gesture *g) -> int {
        Plugin *p = self(s);
        return guard(p, "gesture", [&] { return p->onGesture(*g) ? 1 : 0; });
    };
    m->pointer = [](void *s, double x, double y) {
        Plugin *p = self(s);
        guard(p, "pointer", [&] { p->onPointer(x, y); });
    };
    m->process_open = [](void *s, ms_handle h, uint32_t pid, ms_str tag) {
        Plugin *p = self(s);
        guard(p, "process_open", [&] { p->onProcessOpen(h, pid, sv(tag)); });
    };
    m->process_exit = [](void *s, ms_handle h, int32_t status) {
        Plugin *p = self(s);
        guard(p, "process_exit", [&] { p->onProcessExit(h, status); });
    };
    m->canvas_paint = [](void *s, ms_handle node, const ms_canvas_target *t) {
        Plugin *p = self(s);
        if (t) guard(p, "canvas_paint", [&] { p->onCanvasPaint(node, *t); });
    };
    m->fd_ready = [](void *s, ms_handle watch, uint32_t events) {
        Plugin *p = self(s);
        guard(p, "fd_ready", [&] { p->onFdReady(watch, events); });
    };
    m->key_up = [](void *s, uint32_t sym, uint32_t mods) {
        Plugin *p = self(s);
        guard(p, "key_up", [&] { p->onKeyUp(sym, mods); });
    };
    m->key_gesture = [](void *s, uint32_t what, uint32_t mods) {
        Plugin *p = self(s);
        guard(p, "key_gesture", [&] { p->onKeyGesture(what, mods); });
    };
    m->window_content = [](void *s, uint64_t window) {
        Plugin *p = self(s);
        guard(p, "window_content", [&] { p->onWindowContent(window); });
    };
    m->dnd_changed = [](void *s, uint32_t active) {
        Plugin *p = self(s);
        guard(p, "dnd_changed", [&] { p->onDndChanged(active != 0); });
    };
    m->desk_shown = [](void *s, uint32_t on) {
        Plugin *p = self(s);
        guard(p, "desk_shown", [&] { p->onDeskShown(on != 0); });
    };
    m->finger = [](void *s, ms_handle node, uint32_t id, uint32_t phase, double x, double y) {
        Plugin *p = self(s);
        guard(p, "finger", [&] { p->onFinger(node, id, phase, x, y); });
    };
    m->keymap = [](void *s, ms_str faces) {
        Plugin *p = self(s);
        guard(p, "keymap", [&] { p->onKeymap(sv(faces)); });
    };
    m->posture = [](void *s, uint32_t flags) {
        Plugin *p = self(s);
        guard(p, "posture", [&] { p->onPosture(flags); });
    };
    m->text_field = [](void *s, uint32_t flags) {
        Plugin *p = self(s);
        guard(p, "text_field", [&] { p->onTextField(flags); });
    };
    m->window_pinged = [](void *s, uint64_t window, int64_t waited) {
        Plugin *p = self(s);
        guard(p, "window_pinged", [&] { p->onWindowPinged(window, waited); });
    };
    m->dnd_over = [](void *s, ms_handle node, double x, double y, const ms_str *mimes, uint32_t n, uint32_t actions, uint32_t own, uint32_t *mime) -> uint32_t {
        Plugin *p = self(s);
        return guard(p, "dnd_over", [&] {
            std::vector<std::string_view> v;
            for (uint32_t i = 0; i < n; ++i) v.push_back(sv(mimes[i]));
            uint32_t chosen = UINT32_MAX;
            const uint32_t a = p->onDndOver(node, x, y, v, actions, own != 0, chosen);
            if (mime) *mime = chosen;
            return a;
        });
    };
    m->dnd_leave = [](void *s, ms_handle node) {
        Plugin *p = self(s);
        guard(p, "dnd_leave", [&] { p->onDndLeave(node); });
    };
    m->dnd_drop = [](void *s, ms_handle node, double x, double y, ms_str mime, const void *data, size_t len, uint32_t action, uint32_t own) {
        Plugin *p = self(s);
        guard(p, "dnd_drop", [&] { p->onDndDrop(node, x, y, sv(mime), std::string_view(static_cast<const char *>(data), len), action, own != 0); });
    };
    m->dnd_end = [](void *s, uint32_t dropped, uint32_t action) {
        Plugin *p = self(s);
        guard(p, "dnd_end", [&] { p->onDndEnd(dropped != 0, action); });
    };
    m->canvas_shown = [](void *s, ms_handle node, uint32_t, uint32_t, int) {
        auto *p = static_cast<Plugin *>(s);
        guard(p, "canvas_shown", [&] { p->onCanvasShown(node); });
    };
    m->output_captured = [](void *s, ms_handle request, const ms_capture *cap) {
        Plugin *p = self(s);
        guard(p, "output_captured", [&] { p->onOutputCaptured(request, cap); });
    };
    m->clipboard_owner = [](void *s, ms_str app_id) {
        Plugin *p = self(s);
        guard(p, "clipboard_owner", [&] { p->onClipboardOwner(sv(app_id)); });
    };
    m->window_activation = [](void *s, uint64_t window, uint32_t kind, ms_str token) -> int {
        Plugin *p = self(s);
        return guard(p, "window_activation", [&] { return p->onWindowActivation(window, kind, sv(token)) ? 1 : 0; });
    };
    m->window_icon = [](void *s, uint64_t window, ms_str name, const uint8_t *rgba, int32_t size) {
        Plugin *p = self(s);
        guard(p, "window_icon", [&] { p->onWindowIcon(window, sv(name), size > 0 ? rgba : nullptr, size > 0 ? size : 0); });
    };
    m->canvas_compose = [](void *s, ms_handle node, const ms_canvas_target *t, const ms_canvas_backdrop *b) -> int {
        Plugin *p = self(s);
        if (!t || !b) return 0;
        return guard(p, "canvas_compose", [&] { return p->onCanvasCompose(node, *t, *b) ? 1 : 0; });
    };
    m->outputs = [](void *s, const ms_output_info *list, uint32_t n) {
        Plugin *p = self(s);
        guard(p, "outputs", [&] {
            p->world.outputs.clear();
            for (uint32_t i = 0; i < n; ++i) {
                const ms_output_info &o = list[i];
                p->world.outputs.push_back({o.id, o.primary != 0, std::string(sv(o.name)), o.rect, o.scale, o.refresh_mhz, o.max_windows});
            }
            // The main one first.
            std::stable_partition(p->world.outputs.begin(), p->world.outputs.end(), [](const OutputInfo &o) { return o.primary; });
            p->onOutputs();
        });
    };
}

template <class P>
int init(const ms_host *host, const void *stash, size_t len, ms_module *out) {
    if (!host || host->abi_version != MS_ABI_VERSION) return 1;
    try {
        auto *p = new P(host, std::string_view(static_cast<const char *>(stash), stash ? len : 0));
        // `out` is the core's, as long as ITS ms_module: filled here whole, it gets no more than
        // that (an older core than this header runs a newer build after a hot reload). Which core
        // it is, its ms_host says: each module callback came with a host function.
        ms_module m;
        fill(&m, p);
        auto hostHas = [&](size_t offset) { return host->size >= offset + sizeof(void *); };
        size_t room = sizeof(ms_module);
        if (!hostHas(offsetof(ms_host, frame_request))) room = offsetof(ms_module, frame);
        else if (!hostHas(offsetof(ms_host, key_modes))) room = offsetof(ms_module, key_gesture);
        else if (!hostHas(offsetof(ms_host, pointer_warp))) room = offsetof(ms_module, window_content);
        else if (!hostHas(offsetof(ms_host, dnd_active))) room = offsetof(ms_module, dnd_changed);
        else if (!hostHas(offsetof(ms_host, now))) room = offsetof(ms_module, window_pinged);
        else if (!hostHas(offsetof(ms_host, key_answer))) room = offsetof(ms_module, key_ask);
        else if (!hostHas(offsetof(ms_host, dnd_accept))) room = offsetof(ms_module, ask);
        else if (!hostHas(offsetof(ms_host, command_answer))) room = offsetof(ms_module, command_ask);
        else if (!hostHas(offsetof(ms_host, node_share))) room = offsetof(ms_module, canvas_shown);
        else if (!hostHas(offsetof(ms_host, desk_add))) room = offsetof(ms_module, desk_shown);
        else if (!hostHas(offsetof(ms_host, node_fingers))) room = offsetof(ms_module, finger);
        m.size = uint32_t(room);
        std::memcpy(out, &m, room);
        return 0;
    } catch (const std::exception &e) {
        std::string m = std::string("init: ") + e.what();
        host->log(host->ctx, 0, ms(m));
    } catch (...) {
        host->log(host->ctx, 0, ms("init: unknown exception"));
    }
    return 1;
}

}  // namespace detail
}  // namespace stillwater

namespace myshell = stillwater;

// The one exported symbol.
#define STILLWATER_PLUGIN(Class)                                                                           \
    extern "C" __attribute__((visibility("default"))) int myshell_module_init(                            \
        const ms_host *host, const void *stash, size_t stash_len, ms_module *out) {                        \
        return ::stillwater::detail::init<Class>(host, stash, stash_len, out);                             \
    }

#define MYSHELL_PLUGIN(Class) STILLWATER_PLUGIN(Class)
