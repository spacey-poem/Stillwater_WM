// stillwater-fusion-lab: a bench for the popout bubble's emerge / fuse-back animation (a declared
// outline with solved fillets, fusion_model.hpp; its exact distance field, fusion_sksl.hpp) before
// it goes into the compositor. --scale S draws everything at S device px per px (a HiDPI output).
//
// A Wayland window (xdg-shell, EGL + GLES, Skia Ganesh). The scene (a desktop picture, the bar,
// the bubble) lives in a surface of its own that is kept between frames, as the compositor keeps
// its framebuffer: each frame redraws only the damage rectangle the model returns (F: the whole
// scene, to compare). The scene pass is timed on the GPU (GL_EXT_disjoint_timer_query) and with a
// synchronous flush.
//
// Views (D): normal; damage flashes (each frame's damage, red, fading); static (what did not
// change dimmed, what was redrawn live).
//
// The popout's content is the shell's own kit (libs/ui: ListRow, ToggleSwitch, PillButton,
// IconButton through a kit::Ui frame, the live theme), drawn the way the real popouts are
// (shell_ui/base/hero.hpp): painted once at its final size into a surface of its own (the canvas's FBO),
// uncovered in place by the shape, never repainted while the shape flies. Only what the kit
// animates (a hover ripple, a press, a selection, a switch) repaints it, and only the tiles that
// changed (kit::FrameDamage), which are the scene's damage too. G compares: in place (the hero),
// grown from its 100% picture (kit::saveScaledLayer's way), grown by re-rasterizing each frame
// (text steps between pixel rows: the jagged one).
//
// Keys: Space or a click on the bar: open / close (a click sets the anchor); 1-4 the neck;
// B the bar (strip / floating / island / island at the right / wide island; closed only);
// Up/Down select a row, Return toggles it, Esc deselects (then closes); G the content's growth; Z X C put the popout at the
// bar's left end, right end, middle (snapped flush with an end: the L); D the view; F full redraw; L the lens; I iso-lines; S slow motion;
// P pause, Left/Right scrub; A auto-repeat; [ ] the neck's radius; 9 0 its growth; - = the fillet;
// , . the drop's width; H the HUD; Q quit.
// R: the reveal (no fusion): the popout comes up in place as if out of water: a straight front
// sweeps away from the pointer uncovering the card blurred; it grows from 85 % and slides toward
// the pointer, half clearing; at its place the rest of the blur recedes off it. There [ ] how much
// clears with the move, - = the blur, , . the fade from the front, 9 0 the clearing's gradient,
// W the waterline (the clearing front bends what is behind it), K writes the settings out.
#include "breakout.hpp"
#include "fusion_model.hpp"
#include "fusion_sksl.hpp"
#include "reveal.hpp"

#include "xdg-shell-client-protocol.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-egl.h>
#include <xkbcommon/xkbcommon.h>

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkRRect.h"
#include "include/core/SkRegion.h"
#include "include/core/SkShader.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTypeface.h"
#include "include/effects/SkGradient.h"
#include "include/effects/SkImageFilters.h"
#include "include/effects/SkRuntimeEffect.h"
#include "include/encode/SkPngEncoder.h"
#include "include/core/SkStream.h"
#include "include/gpu/ganesh/GrBackendSurface.h"
#include "include/gpu/ganesh/GrDirectContext.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"
#include "include/gpu/ganesh/gl/GrGLAssembleInterface.h"
#include "include/gpu/ganesh/gl/GrGLBackendSurface.h"
#include "include/gpu/ganesh/gl/GrGLDirectContext.h"
#include "include/gpu/ganesh/gl/GrGLInterface.h"
#include "include/ports/SkFontMgr_fontconfig.h"
#include "include/ports/SkFontScanner_FreeType.h"

#include "ui/bar_theme.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/frame_damage.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/ui.hpp"
#include "ui/skia_gpu.hpp"

#include <memory>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

using namespace fusionlab;
using Clock = std::chrono::steady_clock;
namespace kit = stillwater::ui::kit;

namespace {

// GL_EXT_disjoint_timer_query (GLES): the scene pass's GPU time.
constexpr unsigned kTimeElapsed = 0x88BF, kQueryResult = 0x8866, kQueryAvailable = 0x8867, kGpuDisjoint = 0x8FBB;
using PFGenQueries = void (*)(int, unsigned *);
using PFBeginQuery = void (*)(unsigned, unsigned);
using PFEndQuery = void (*)(unsigned);
using PFGetQueryObjectuiv = void (*)(unsigned, unsigned, unsigned *);
using PFGetQueryObjectui64v = void (*)(unsigned, unsigned, uint64_t *);
using PFGetIntegerv = void (*)(unsigned, int *);

struct Timer {
    PFGenQueries gen = nullptr;
    PFBeginQuery begin = nullptr;
    PFEndQuery end = nullptr;
    PFGetQueryObjectuiv avail = nullptr;
    PFGetQueryObjectui64v result = nullptr;
    PFGetIntegerv getInt = nullptr;
    static constexpr int N = 6;
    unsigned q[N] = {};
    bool pending[N] = {};
    int next = 0;
    bool ok() const { return gen && begin && end && avail && result; }
};

struct Stats {
    // This run of the animation (from a toggle to rest).
    int frames = 0;
    double pxSum = 0, pxPeak = 0;
    double gpuSum = 0;
    int gpuN = 0;
    double syncSum = 0;
    // The last frame.
    double lastPx = 0, lastGpu = -1, lastSync = 0, lastDt = 0;
    void reset() { *this = Stats{}; }
};

struct Flash {
    Rect r;
    Clock::time_point at;
};

// The popout's content: the kit, in a surface of its own at the popout's final size.
struct Content {
    kit::Ui ui;
    kit::FrameDamage fd;
    sk_sp<SkSurface> surf;
    sk_sp<SkImage> snap;      // this frame's picture of it, for the scene's shader
    int W = 0, H = 0;
    bool dirty = true;        // the pointer, a key or a click changed something
    bool fresh = true;        // a new surface: paint it all
    bool on[4] = {true, false, true, false};
    int sel = -1;             // the keyboard's row (-1: none)
    int mode = 0;             // 0 uncovered in place, 1 grown from its 100% picture, 2 grown re-rasterized
    float lastK = 1;          // mode 2: the scale it was last painted at
    long repaints = 0, tiles = 0;
};
static const char *contentModeName(int m) {
    static const char *n[] = {"in place (hero)", "grow: 100% picture scaled", "grow: re-rasterized (jagged)"};
    return n[m % 3];
}

struct App {
    wl_display *dpy = nullptr;
    wl_compositor *comp = nullptr;
    xdg_wm_base *wm = nullptr;
    wl_seat *seat = nullptr;
    wl_keyboard *kbd = nullptr;
    wl_pointer *ptr = nullptr;
    wl_surface *surf = nullptr;
    xdg_surface *xsurf = nullptr;
    xdg_toplevel *top = nullptr;
    xkb_context *xkb = nullptr;
    xkb_keymap *keymap = nullptr;
    xkb_state *xstate = nullptr;

    EGLDisplay edpy = EGL_NO_DISPLAY;
    EGLContext ectx = EGL_NO_CONTEXT;
    EGLSurface esurf = EGL_NO_SURFACE;
    wl_egl_window *ewin = nullptr;
    PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC swapDamage = nullptr;

    std::unique_ptr<stillwater::ui::Gpu> gpu;  // the kit's Skia: its context is the only one
    stillwater::ui::Theme theme;
    Content content;
    sk_sp<GrDirectContext> gr;
    SkSurface *window = nullptr;  // the default framebuffer, wrapped by gpu (each frame)
    sk_sp<SkSurface> scene;   // kept between frames
    sk_sp<SkShader> sharp, blurred;
    sk_sp<SkRuntimeEffect> effect;
    sk_sp<SkFontMgr> fonts;
    sk_sp<SkTypeface> face;
    Timer timer;

    int w = 1280, h = 800;
    int bw = 0, bh = 0;  // the buffers' size
    bool configured = false, running = true;

    Bubble bubble;
    // M: the break-out (a window leaving the bar: the scratchpad, the clipboard) instead of the popout.
    Breakout brk;
    bool breakMode = false;
    int targetMode = 0;  // T: where the window goes (below the button, the middle, the right)
    // R: the reveal instead of the fused popout (the bubble stays shut: only the bar is drawn).
    Reveal rev;
    bool revealMode = false;
    sk_sp<SkRuntimeEffect> revealFx;
    sk_sp<SkImage> levels[4];  // the card (glass, rim, content, shadow) blurred 0, σ/4, σ/2, σ
    Rect levelsAt;             // where levels[] sit on the screen
    bool levelsDirty = true;
    Field fieldNow() const { return breakMode ? brk.field() : bubble.field(); }
    bool movingNow() const { return revealMode ? rev.moving() : breakMode ? brk.moving() : bubble.moving(); }
    bool openNow() const { return revealMode ? rev.isOpen() : breakMode ? brk.isOpen() : bubble.isOpen(); }
    Rect contentRect() const { return revealMode ? rev.card() : breakMode ? brk.window() : bubble.finalRect(); }
    void stepNow(float dt) { revealMode ? rev.step(dt) : breakMode ? brk.step(dt) : bubble.step(dt); }
    // What the frame redraws (up to two rectangles).
    void reachesNow(const Field &f, Rect out[2]) const {
        if (revealMode) {
            out[0] = rev.reach(), out[1] = {};
            return;
        }
        if (breakMode) return brk.reaches(f, out);
        out[0] = Bubble::reach(f, bubble.p), out[1] = {};
    }
    // How far it is out (the content's growth in modes 1 and 2).
    float progressNow() const {
        if (revealMode) return rev.motion();
        return breakMode ? brk.size() : std::clamp(std::min(bubble.grow(), bubble.spread()), 0.0f, 1.0f);
    }
    int barMode = 0;  // 0 strip, 1 floating bar, 2 island, 3 island at the right, 4 wide island
    float anchorX = -1;   // where the popout was asked for (re-placed when the bar changes)
    std::string anchorArg;
    int view = 0;  // 0 normal, 1 damage flashes, 2 static dimmed
    bool fullRedraw = false, lensOn = false, isoOn = false, slow = false, paused = false, autoRun = false;
    bool hud = true;
    float scrubT = 0;
    bool forceFull = true;  // the whole scene next frame (a size, a mode, a parameter changed)
    bool hudDirty = true;
    Rect prevReaches[2];
    std::deque<Flash> flashes;
    Stats stats;
    Clock::time_point last = Clock::now(), restAt = Clock::now(), lastHud = Clock::now();
    double px = 0, py = 0;

    // --record DIR: one open / close cycle, every few frames saved, the stats printed, then exit.
    std::string recordDir;
    // --verify: each frame the whole scene is drawn again into `truth` and compared with the kept
    // scene (damage only): any pixel that differs is one the damage rectangle missed.
    bool verify = false;
    sk_sp<SkSurface> truth;
    long verifyBad = 0;
    int recordPhase = 0;  // 0 waiting, 1 opening, 2 open rest, 5 the pointer and keys on the content, 3 closing, 4 done
    int recordStep = 0;
    int recordFrame = 0;
    int recordEvery = 3;  // --every: each Nth frame saved
    float fixedDt = 0;    // --dt MS: each frame steps this long
    Clock::time_point recordAt;

    Rect screen() const { return {0, 0, float(w), float(h)}; }
    // Device px per px (--scale): the bar, the popout's lengths, the lens and the content.
    float S = 1;
    bool sizeFixed = false;  // --size: the window keeps it (a bigger scene than the output, for --scale)
    void applyScale() {
        Params &p = bubble.p;
        for (float *v : {&p.width, &p.height, &p.radius, &p.fillet, &p.dropWidth, &p.hide, &p.neckK, &p.shadowReach,
                         &p.shadowDrop, &p.lensBand, &p.snap})
            *v *= S;
        BreakParams &q = brk.p;
        for (float *v : {&q.width, &q.height, &q.radius, &q.drop, &q.hide, &q.neckWide, &q.neck, &q.tip, &q.pullPast,
                         &q.meetShort, &q.gap, &q.margin, &q.shadowReach, &q.shadowDrop, &q.lensBand})
            *v *= S;
        RevealParams &r = rev.p;
        for (float *v : {&r.gap, &r.radius, &r.sigma, &r.fade, &r.band, &r.lineWidth, &r.lineBend, &r.shift, &r.shadowReach, &r.shadowDrop}) *v *= S;
    }
    void layoutBar() {
        switch (barMode) {
        case 1: bubble.setBar({12 * S, 8 * S, float(w) - 24 * S, 40 * S}, 14 * S); break;
        case 2: bubble.setBar({w * 0.5f - 110 * S, 8 * S, 220 * S, 38 * S}, 19 * S); break;
        case 3: bubble.setBar({float(w) - 232 * S, 8 * S, 200 * S, 38 * S}, 19 * S); break;
        case 4: bubble.setBar({w * 0.5f - 320 * S, 8 * S, 640 * S, 38 * S}, 19 * S); break;
        default: bubble.setBar({-64, -64, float(w) + 128, 64 + 40 * S}, 0); break;
        }
        {
            const Field f = bubble.field();
            brk.setBar(f.bar, f.barRadius);
        }
        setAnchor(anchorX < 0 ? w * 0.5f : anchorX);
        forceFull = true;
    }
    static const char *barName(int m) {
        static const char *n[] = {"strip", "floating", "island", "island at the right", "wide island"};
        return n[m % 5];
    }
    void toggle() {
        if (openNow()) content.ui.pointerLeave();
        if (revealMode) rev.open(!rev.isOpen());
        else if (breakMode) brk.open(!brk.isOpen());
        else bubble.open(!bubble.isOpen());
        stats.reset();
        hudDirty = true;
    }
    // Only while nothing is showing: a bubble that moves while out would jump.
    void setAnchor(float x) {
        if (movingNow() || openNow()) return;
        anchorX = x;
        bubble.place(x, float(w));
        brk.place(x, float(w), float(h), targetMode);
        placeReveal();
        forceFull = true;
    }
    // The card where the popout rests, the gap below the bar; the circle from the button (where
    // the bar was clicked, inside its rounded ends) at the bar's middle line.
    void placeReveal() {
        const Field f = bubble.field();
        Rect card = bubble.finalRect();
        card.y = f.bar.b() + rev.p.gap;
        const float r = f.barRadius;
        const float bx = std::clamp(anchorX < 0 ? w * 0.5f : anchorX, f.bar.x + r, std::max(f.bar.x + r, f.bar.r() - r));
        rev.place(card, {bx, std::max(f.bar.y, 0.0f) + (f.bar.b() - std::max(f.bar.y, 0.0f)) * 0.5f});
        levelsDirty = true;
    }
    // An end of the bar (or the screen, for a strip), or its middle.
    void anchorAt(int where) {
        const Field f = fieldNow();
        const float l = barMode == 0 ? 0.0f : f.bar.x, r = barMode == 0 ? float(w) : f.bar.r();
        setAnchor(where < 0 ? l : where > 0 ? r : (l + r) * 0.5f);
    }
};

// ---------- the desktop picture ----------

void makeBackdrop(App &a) {
    const SkImageInfo info = SkImageInfo::MakeN32Premul(a.w, a.h);
    sk_sp<SkSurface> s = SkSurfaces::RenderTarget(a.gr.get(), skgpu::Budgeted::kNo, info);
    SkCanvas *c = s->getCanvas();
    // A dusk gradient, soft colour blobs and a grid of thin lines (they show what the lens bends).
    SkPoint pts[2] = {{0, 0}, {float(a.w), float(a.h)}};
    SkColor4f cols[3] = {SkColor4f::FromColor(0xFF1B2A4A), SkColor4f::FromColor(0xFF4B3A6B),
                         SkColor4f::FromColor(0xFFB0605A)};
    SkPaint p;
    p.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, SkTileMode::kClamp), {})));
    c->drawPaint(p);
    p.setShader(nullptr);
    p.setAntiAlias(true);
    struct Blob { float x, y, r; SkColor c; } blobs[] = {
        {0.18f, 0.30f, 0.22f, 0xAA3FA7D6}, {0.62f, 0.22f, 0.18f, 0xAAF2B134},
        {0.80f, 0.70f, 0.26f, 0xAA6CC551}, {0.35f, 0.78f, 0.20f, 0xAAE0457B},
        {0.50f, 0.50f, 0.10f, 0xCCFFFFFF},
    };
    for (const Blob &b : blobs) {
        p.setColor(b.c);
        c->drawCircle(b.x * a.w, b.y * a.h, b.r * std::min(a.w, a.h), p);
    }
    p.setColor(0x40FFFFFF);
    p.setStrokeWidth(1);
    for (int x = 0; x < a.w; x += 32) c->drawLine(x + 0.5f, 0, x + 0.5f, float(a.h), p);
    for (int y = 0; y < a.h; y += 32) c->drawLine(0, y + 0.5f, float(a.w), y + 0.5f, p);
    if (a.face) {
        SkFont f(a.face, 64);
        f.setEdging(SkFont::Edging::kAntiAlias);
        p.setColor(0xD0FFFFFF);
        for (int i = 0; i < 4; ++i) c->drawString("Stillwater fusion", 40.0f + i * 170, 170.0f + i * 150, f, p);
    }
    sk_sp<SkImage> img = s->makeImageSnapshot();
    a.sharp = img->makeShader(SkSamplingOptions(SkFilterMode::kLinear));

    // The glass's blur map: the picture blurred once (sigma 18), mirrored at the edges.
    sk_sp<SkSurface> bs = SkSurfaces::RenderTarget(a.gr.get(), skgpu::Budgeted::kNo, info);
    SkPaint bp;
    bp.setImageFilter(SkImageFilters::Blur(18, 18, SkTileMode::kMirror, nullptr));
    bs->getCanvas()->drawImage(img, 0, 0, SkSamplingOptions(SkFilterMode::kLinear), &bp);
    a.blurred = bs->makeImageSnapshot()->makeShader(SkSamplingOptions(SkFilterMode::kLinear));
}

// ---------- surfaces ----------

void ensureSurfaces(App &a) {
    const bool fresh = a.bw != a.w || a.bh != a.h;
    if (fresh) wl_egl_window_resize(a.ewin, a.w, a.h, 0, 0);
    a.window = a.gpu->begin(1, 0, 0x8058 /* GL_RGBA8 */, a.w, a.h, fresh, true);
    if (!a.window) return;
    if (!a.gr) a.gr = sk_ref_sp(GrAsDirectContext(a.window->recordingContext()));
    if (!fresh && a.scene) return;
    a.bw = a.w, a.bh = a.h;
    a.scene = SkSurfaces::RenderTarget(a.gr.get(), skgpu::Budgeted::kNo, SkImageInfo::MakeN32Premul(a.w, a.h));
    makeBackdrop(a);
    a.layoutBar();
    a.forceFull = true;
}

// ---------- the popout's content (the kit) ----------

uint64_t monoMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
}

// The content's growth (modes 1 and 2): 92 % while the drop comes out, 100 % as it settles.
float contentScale(const App &a) {
    if (a.content.mode == 0) return 1;
    return 0.92f + 0.08f * a.progressNow();
}

void drawContent(App &a) {
    Content &ct = a.content;
    kit::Ui &ui = ct.ui;
    const kit::Palette &P = ui.pal();
    const float W = float(ct.W) / a.S;
    kit::text(ui, "Quick settings", 20, kit::midBaseline(ui, kit::type::titleMedium, 12, 40), kit::type::titleMedium,
              P.colorOnSurface);
    kit::IconButtonSpec gear;
    gear.icon = "settings";
    kit::iconButton(ui, "hdr/settings", W - 52, 12, gear);
    struct Row { const char *icon, *text, *sub; } rows[4] = {
        {"wifi", "Wi-Fi", "Stillwater-5G"},
        {"bluetooth", "Bluetooth", "2 devices"},
        {"dark_mode", "Dark style", "Follows the sunset"},
        {"do_not_disturb_on", "Do not disturb", "Until 08:00"},
    };
    for (int i = 0; i < 4; ++i) {
        kit::ListRowSpec rs;
        rs.icon = rows[i].icon;
        rs.text = rows[i].text;
        rs.supportingText = rows[i].sub;
        rs.selected = ct.sel == i;
        rs.checked = ct.on[i];
        rs.centerFill = true;
        rs.trailingWidth = 64;
        const kit::Box b{8, 60.0f + i * 58.0f, W - 16, 56};
        const kit::Box t = kit::listRow(ui, "row/" + std::to_string(i), b, rs);
        kit::toggleSwitch(ui, "row/" + std::to_string(i) + "/sw", t.x + t.w - kit::kSwitchW - 8, t.y + (t.h - kit::kSwitchH) / 2,
                          ct.on[i], true, false);
    }
    float x = 20;
    const float y = 60 + 4 * 58 + 12;
    kit::PillSpec lock{"Lock", "lock", kit::PillVariant::Tonal};
    x += kit::pillButton(ui, "btn/lock", x, y, lock) + 8;
    kit::PillSpec out{"Sign out", "logout", kit::PillVariant::Outlined};
    x += kit::pillButton(ui, "btn/out", x, y, out) + 8;
    kit::PillSpec power{"Power", "power_settings_new", kit::PillVariant::Filled};
    kit::pillButton(ui, "btn/power", W - 20 - kit::pillWidth(ui, power), y, power);
}

// Repaints the content where the kit says it changed. Returns that region in screen px (empty:
// nothing changed). The surface keeps everything else (buffer age 1).
Rect paintContent(App &a) {
    Content &ct = a.content;
    const Rect at = a.contentRect();
    const int W = int(at.w), H = int(at.h);
    if (!ct.surf || ct.W != W || ct.H != H) {
        ct.surf = SkSurfaces::RenderTarget(a.gr.get(), skgpu::Budgeted::kNo, SkImageInfo::MakeN32Premul(W, H));
        ct.W = W, ct.H = H;
        ct.fresh = true;
        ct.fd.invalidate();
    }
    const float k = ct.mode == 2 ? contentScale(a) : 1.0f;
    const bool need = ct.fresh || ct.dirty || ct.ui.moving() || (ct.mode == 2 && k != ct.lastK);
    if (!need) return {};
    a.gpu->setUiFamily(a.theme.font);
    const float lw = W / a.S, lh = H / a.S;
    SkCanvas *c = ct.fd.begin(lw, lh, a.S);
    ct.ui.begin(c, *a.gpu, a.theme, monoMs(), 18, lw, lh);
    if (k != 1.0f) {
        // Re-rasterized at the new size each frame: what saveScaledLayer is there to avoid.
        c->translate(lw * 0.5f, 0);
        c->scale(k, k);
        c->translate(-lw * 0.5f, 0);
    }
    drawContent(a);
    ct.ui.end();
    const SkRegion &rgn = ct.fd.end(ct.fresh ? 0 : 1);
    std::vector<int> rects;
    ct.fd.paint(ct.surf.get(), rects);
    ct.dirty = false;
    ct.fresh = false;
    ct.lastK = k;
    if (rgn.isEmpty()) return {};
    ct.repaints++;
    for (SkRegion::Iterator it(rgn); !it.done(); it.next()) ct.tiles++;
    const SkIRect b = rgn.getBounds();
    return {at.x + b.x(), at.y + b.y(), float(b.width()), float(b.height())};
}

sk_sp<SkShader> fieldShader(App &a, const Field &f) {
    SkRuntimeShaderBuilder b(a.effect);
    b.uniform("bar") = SkV4{f.bar.x, f.bar.y, f.bar.w, f.bar.h};
    b.uniform("barRadius") = f.barRadius;
    b.uniform("hasBox") = f.hasBox ? 1.0f : 0.0f;
    b.uniform("nearR") = SkV4{f.near.x, f.near.y, f.near.w, f.near.h};
    b.uniform("deep") = SkV4{f.deep[0], f.deep[1], f.deep[2], f.deep[3]};
    std::vector<Prim> pr;
    prims(f.outline, f.loops, pr);
    if (int(pr.size()) > kMaxPrims) {
        std::fprintf(stderr, "fusion-lab: %zu outline pieces (max %d)\n", pr.size(), kMaxPrims);
        pr.resize(kMaxPrims);
    }
    SkV4 pa[kMaxPrims] = {}, pb[kMaxPrims] = {};
    for (size_t i = 0; i < pr.size(); ++i) {
        pa[i] = {pr[i].a[0], pr[i].a[1], pr[i].a[2], pr[i].a[3]};
        pb[i] = {pr[i].b[0], pr[i].b[1], pr[i].b[2], pr[i].b[3]};
    }
    b.uniform("primCount") = float(pr.size());
    b.uniform("primA").set(pa, kMaxPrims);
    b.uniform("primB").set(pb, kMaxPrims);
    b.uniform("lens") = SkV4{a.bubble.p.lensBand, 10 * a.S, 2.2f, 1.2f * a.S};  // the compositor's defaults: band, bend, curve, ring
    b.uniform("lensOn") = a.lensOn ? 1.0f : 0.0f;
    b.uniform("isoOn") = a.isoOn ? 1.0f : 0.0f;
    b.uniform("shadow") = SkV2{a.bubble.p.shadowReach, a.bubble.p.shadowDrop};
    const Rect at = f.content;
    const V2 sh = a.breakMode ? a.brk.contentShift() : V2{};
    const float alpha = a.breakMode ? a.brk.contentAlpha() : 1.0f;
    b.uniform("contentXf") = SkV4{at.x + sh.x, at.y + sh.y, a.content.mode == 1 ? contentScale(a) : 1.0f, alpha};
    b.uniform("cw") = at.w;
    // Closing, the window's picture rides in the body and is cut to it (it never shows in the bar).
    if (a.breakMode && (sh.x != 0 || sh.y != 0)) b.uniform("contentClip") = SkV4{f.box.x, f.box.y, f.box.r(), f.box.b()};
    else b.uniform("contentClip") = SkV4{-1e6f, -1e6f, 1e6f, 1e6f};
    // At least a pixel of glass between the rim and the content (the rim is 1.2 px).
    b.uniform("contentGap") = (1.2f + 1.0f) * a.S;
    if (a.content.snap) {
        const SkMatrix m = SkMatrix::Translate(at.x + sh.x, at.y + sh.y);
        b.child("content") = a.content.snap->makeShader(SkTileMode::kDecal, SkTileMode::kDecal,
                                                         SkSamplingOptions(SkFilterMode::kLinear), &m);
    } else {
        b.child("content") = SkShaders::Color(SK_ColorTRANSPARENT);
    }
    b.child("backdrop") = a.sharp;
    b.child("blurred") = a.blurred;
    return b.makeShader();
}

// ---------- the reveal ----------

// The front (a line square to the sweep): clear at it and fading in over `fade` px behind it. The
// unblur front on the same line, later: blurred ahead of it, sharp over `band` behind it (mixed
// from the levels); a light along the front if asked.
constexpr const char *kRevealSkSL = R"(
uniform shader l0, l1, l2, l3;
uniform float2 org, dir, ctr, off;
uniform float front, clear, fade, band, residual, sheen, scale;
uniform float4 cardHalf;   // the card's half size, its corner radius, the haze
uniform half3 tint;        // the glass's tint (the water's colour)
uniform float2 line;       // the waterline: band, bend (0: none)
half4 main(float2 p) {
    float along = dot(p - org, dir);
    float d = front - along;
    float cov = smoothstep(0.0, fade, d);
    if (cov <= 0.0) return half4(0);
    // The card at its size and offset now: where this pixel is on the card at rest.
    float2 q = ctr + (p - ctr - off) / scale;
    // Behind the clearing front by x px.
    float x = clear - along;
    // The waterline: a thin band just behind the front bends what is under it along the sweep.
    if (line.y > 0.0) {
        float u = x / line.x;
        q -= dir * (line.y * u * exp(1.0 - u * u * 0.5) * 0.6 * step(0.0, u));
    }
    // Under water: what the move left of it ahead of the clearing front, none `band` px behind.
    float w = residual * (1.0 - smoothstep(0.0, band, x));
    float k = 3.0 * w;
    half4 c;
    if (k <= 0.0) c = l0.eval(q);
    else if (k < 1.0) c = mix(l0.eval(q), l1.eval(q), k);
    else if (k < 2.0) c = mix(l1.eval(q), l2.eval(q), k - 1.0);
    else c = mix(l2.eval(q), l3.eval(q), k - 2.0);
    // The haze: inside the card only (not its shadow), toward the tint, contrast lost.
    float2 e = abs(q - ctr) - cardHalf.xy + cardHalf.z;
    float sd = length(max(e, 0.0)) + min(max(e.x, e.y), 0.0) - cardHalf.z;
    float inCard = clamp(0.5 - sd, 0.0, 1.0);
    c.rgb = mix(c.rgb, tint * c.a, cardHalf.w * w * inCard);
    float s = sheen * exp(-(d / fade) * (d / fade) * 4.0) * c.a;
    c.rgb = c.rgb + (c.a - c.rgb) * s;
    return c * cov;
}
)";

// The card as it rests (shadow, glass from the blurred desktop, tint, rim, the content) and three
// blurred copies of it. Remade only when the content repaints or the card moves.
void makeLevels(App &a) {
    const RevealParams &q = a.rev.p;
    const Rect card = a.rev.card();
    const Rect at = a.rev.bounds().pixels();
    a.levelsAt = at;
    const SkImageInfo info = SkImageInfo::MakeN32Premul(int(at.w), int(at.h));
    sk_sp<SkSurface> s = SkSurfaces::RenderTarget(a.gr.get(), skgpu::Budgeted::kNo, info);
    if (!s) return;
    SkCanvas *c = s->getCanvas();
    c->clear(SK_ColorTRANSPARENT);
    c->translate(-at.x, -at.y);
    const SkRRect rr = SkRRect::MakeRectXY(SkRect::MakeXYWH(card.x, card.y, card.w, card.h), q.radius, q.radius);
    // The shadow: outside the card only (the glass shows the desktop, not the shadow).
    {
        SkPaint sp;
        sp.setAntiAlias(true);
        sp.setColor(0x66000000);
        sp.setImageFilter(SkImageFilters::Blur(q.shadowReach / 2.5f, q.shadowReach / 2.5f, nullptr));
        c->save();
        c->clipRRect(rr, SkClipOp::kDifference, true);
        c->drawRRect(rr.makeOffset(0, q.shadowDrop), sp);
        c->restore();
    }
    // The glass: the desktop's blur map, tinted with the theme's surface.
    {
        SkPaint gp;
        gp.setAntiAlias(true);
        gp.setShader(a.blurred);
        c->drawRRect(rr, gp);
        const kit::Palette &P = a.content.ui.pal();
        const SkColor4f tint{P.surfaceContainer.r, P.surfaceContainer.g, P.surfaceContainer.b, 0.72f};
        SkPaint tp;
        tp.setAntiAlias(true);
        tp.setColor4f(tint);
        c->drawRRect(rr, tp);
        SkPaint rim;
        rim.setAntiAlias(true);
        rim.setStyle(SkPaint::kStroke_Style);
        rim.setStrokeWidth(1.2f * a.S);
        rim.setColor(0x59FFFFFF);
        c->drawRRect(rr.makeOffset(0, 0), rim);
    }
    if (a.content.surf) {
        c->save();
        c->clipRRect(rr, true);
        c->drawImage(a.content.surf->makeImageSnapshot(), card.x, card.y, SkSamplingOptions(SkFilterMode::kLinear));
        c->restore();
    }
    a.levels[0] = s->makeImageSnapshot();
    const float sig[3] = {q.sigma * 0.25f, q.sigma * 0.55f, q.sigma};
    for (int i = 0; i < 3; ++i) {
        sk_sp<SkSurface> b = SkSurfaces::RenderTarget(a.gr.get(), skgpu::Budgeted::kNo, info);
        b->getCanvas()->clear(SK_ColorTRANSPARENT);
        SkPaint bp;
        bp.setImageFilter(SkImageFilters::Blur(sig[i], sig[i], SkTileMode::kDecal, nullptr));
        b->getCanvas()->drawImage(a.levels[0], 0, 0, SkSamplingOptions(SkFilterMode::kLinear), &bp);
        a.levels[i + 1] = b->makeImageSnapshot();
    }
    a.levelsDirty = false;
}

// Over the bar: the card as far as the front has come.
void drawReveal(App &a, SkCanvas *c) {
    if (!a.rev.shows() || !a.levels[0] || !a.revealFx) return;
    SkRuntimeShaderBuilder b(a.revealFx);
    const SkMatrix m = SkMatrix::Translate(a.levelsAt.x, a.levelsAt.y);
    const char *names[4] = {"l0", "l1", "l2", "l3"};
    for (int i = 0; i < 4; ++i)
        b.child(names[i]) = a.levels[i]->makeShader(SkTileMode::kDecal, SkTileMode::kDecal, SkSamplingOptions(SkFilterMode::kLinear), &m);
    b.uniform("org") = SkV2{a.rev.origin().x, a.rev.origin().y};
    b.uniform("dir") = SkV2{a.rev.dir().x, a.rev.dir().y};
    const Rect card = a.rev.card();
    b.uniform("ctr") = SkV2{card.x + card.w * 0.5f, card.y + card.h * 0.5f};
    b.uniform("off") = SkV2{a.rev.offset().x, a.rev.offset().y};
    b.uniform("scale") = a.rev.scale();
    b.uniform("front") = a.rev.front();
    b.uniform("fade") = a.rev.p.fade;
    b.uniform("clear") = a.rev.clearFront();
    b.uniform("band") = a.rev.p.band;
    b.uniform("residual") = a.rev.residual();
    b.uniform("sheen") = a.rev.p.sheen;
    b.uniform("cardHalf") = SkV4{card.w * 0.5f, card.h * 0.5f, a.rev.p.radius, a.rev.p.haze};
    {
        const kit::Palette &P = a.content.ui.pal();
        b.uniform("tint") = SkV3{P.surfaceContainer.r, P.surfaceContainer.g, P.surfaceContainer.b};
    }
    b.uniform("line") = SkV2{a.rev.p.lineWidth, a.rev.bend()};
    SkPaint p;
    p.setShader(b.makeShader());
    // Nothing over the bar: the blur would spread the card's top edge up onto it.
    const Rect r = a.levelsAt.outset(a.rev.p.shift);
    const float top = std::max(r.y, a.fieldNow().bar.b());
    c->drawRect(SkRect::MakeLTRB(r.x, top, r.r(), r.b()), p);
}

// ---------- the GPU timer ----------

void timerInit(App &a) {
    const char *ext = reinterpret_cast<const char *>(
        reinterpret_cast<const unsigned char *(*)(unsigned)>(eglGetProcAddress("glGetString"))(0x1F03 /* GL_EXTENSIONS */));
    if (!ext || !std::strstr(ext, "GL_EXT_disjoint_timer_query")) return;
    Timer &t = a.timer;
    t.gen = reinterpret_cast<PFGenQueries>(eglGetProcAddress("glGenQueriesEXT"));
    t.begin = reinterpret_cast<PFBeginQuery>(eglGetProcAddress("glBeginQueryEXT"));
    t.end = reinterpret_cast<PFEndQuery>(eglGetProcAddress("glEndQueryEXT"));
    t.avail = reinterpret_cast<PFGetQueryObjectuiv>(eglGetProcAddress("glGetQueryObjectuivEXT"));
    t.result = reinterpret_cast<PFGetQueryObjectui64v>(eglGetProcAddress("glGetQueryObjectui64vEXT"));
    t.getInt = reinterpret_cast<PFGetIntegerv>(eglGetProcAddress("glGetIntegerv"));
    if (t.ok()) t.gen(Timer::N, t.q);
}

void timerCollect(App &a) {
    Timer &t = a.timer;
    if (!t.ok()) return;
    int disjoint = 0;
    if (t.getInt) t.getInt(kGpuDisjoint, &disjoint);
    for (int i = 0; i < Timer::N; ++i) {
        if (!t.pending[i]) continue;
        unsigned ready = 0;
        t.avail(t.q[i], kQueryAvailable, &ready);
        if (!ready) continue;
        uint64_t ns = 0;
        t.result(t.q[i], kQueryResult, &ns);
        t.pending[i] = false;
        if (disjoint) continue;
        a.stats.lastGpu = ns / 1e6;
        a.stats.gpuSum += ns / 1e6;
        a.stats.gpuN++;
    }
}

// ---------- a frame ----------

void drawHud(App &a, SkCanvas *c) {
    if (!a.hud || !a.face) return;
    const Field f = a.fieldNow();
    const Stats &s = a.stats;
    const double screenPx = double(a.w) * a.h;
    char l[6][256];
    static const char *views[] = {"normal", "damage flashes", "static dimmed"};
    std::snprintf(l[0], 256, "%s  ·  bar %s%s  ·  view %s  ·  redraw %s  ·  lens %s%s%s%s", neckName(a.bubble.p.neck),
                  App::barName(a.barMode),
                  a.bubble.flushLeft() && a.bubble.flushRight() ? " (flush both)" : a.bubble.flushLeft() ? " (flush left: L)"
                  : a.bubble.flushRight() ? " (flush right: L)" : "", views[a.view], a.fullRedraw ? "FULL" : "damage only",
                  a.lensOn ? "on" : "off", a.slow ? "  ·  slow ×0.2" : "", a.paused ? "  ·  PAUSED (←/→)" : "",
                  a.autoRun ? "  ·  auto" : "");
    if (a.revealMode) {
        std::snprintf(l[0], 256, "REVEAL (R)  ·  %s  ·  waterline %s (W)  ·  K saves the settings  ·  bar %s  ·  view %s  ·  redraw %s%s%s%s", a.rev.isOpen() ? "open" : "shut",
                      a.rev.p.waterline ? "on" : "off", App::barName(a.barMode), views[a.view], a.fullRedraw ? "FULL" : "damage only", a.slow ? "  ·  slow ×0.2" : "",
                      a.paused ? "  ·  PAUSED (←/→)" : "", a.autoRun ? "  ·  auto" : "");
        std::snprintf(l[1], 256, "t %.3f  revealed %.3f  unblurred %.3f  size %.0f %%  ·  cleared with the move %.2f ([ ])  blur σ %.1f (- =)  fade %.0f (, .)  clearing gradient %.0f (9 0)  ·  scale %.2f",
                      a.rev.t(), a.rev.revealed(), a.rev.sharp(), 100 * a.rev.scale(), a.rev.p.preClear, a.rev.p.sigma, a.rev.p.fade, a.rev.p.band, a.S);
    } else if (a.breakMode) {
        static const char *targets[] = {"below the button", "the middle", "the right"};
        std::snprintf(l[0], 256, "BREAK-OUT (M)  ·  %s  ·  window at %s (T)  ·  bar %s  ·  view %s  ·  redraw %s  ·  lens %s%s%s%s",
                      Breakout::phaseName(a.brk.phase()), targets[a.brk.target() % 3], App::barName(a.barMode), views[a.view],
                      a.fullRedraw ? "FULL" : "damage only", a.lensOn ? "on" : "off", a.slow ? "  ·  slow ×0.2" : "",
                      a.paused ? "  ·  PAUSED (←/→: the open run)" : "", a.autoRun ? "  ·  auto" : "");
        std::snprintf(l[1], 256, "size %.3f  fillets %.1f / %.1f px (want %.1f)  ·  neck wide %.0f → %.0f at the pinch  drop %.0f  ·  body %.0f×%.0f at %.0f,%.0f  ·  loops %zu  ·  scale %.2f",
                      a.brk.size(), f.fillet[0].f, f.fillet[1].f, f.fWant, a.brk.p.neckWide, a.brk.p.neck, a.brk.p.drop, f.box.w,
                      f.box.h, f.box.x, f.box.y, f.loops.size() + 1, a.S);
    } else
    std::snprintf(l[1], 256, "grow %.3f  spread %.3f  fillets %.1f / %.1f px (want %.1f)  ·  neck %.0f  growth %.2f  fillet %.0f  drop %.0f  ·  box %.0f×%.0f  ·  scale %.2f",
                  a.bubble.grow(), a.bubble.spread(), f.fillet[0].f, f.fillet[1].f, f.fWant, a.bubble.p.neckK, a.bubble.p.neckGrowth,
                  a.bubble.p.fillet, a.bubble.p.dropWidth, f.box.w, f.box.h, a.S);
    std::snprintf(l[2], 256, "damage  last %.0f px (%.1f %% of the screen)  ·  this run: %d frames, avg %.0f px/frame (%.1f %%), peak %.1f %%",
                  s.lastPx, 100 * s.lastPx / screenPx, s.frames, s.frames ? s.pxSum / s.frames : 0.0,
                  s.frames ? 100 * s.pxSum / s.frames / screenPx : 0.0, 100 * s.pxPeak / screenPx);
    if (a.timer.ok())
        std::snprintf(l[3], 256, "scene pass  GPU %.3f ms last, %.3f ms avg  ·  flush+wait %.3f ms last, %.3f ms avg  ·  frame %.1f ms",
                      s.lastGpu, s.gpuN ? s.gpuSum / s.gpuN : 0.0, s.lastSync, s.frames ? s.syncSum / s.frames : 0.0,
                      s.lastDt);
    else
        std::snprintf(l[3], 256, "scene pass  (no GPU timer)  flush+wait %.3f ms last, %.3f ms avg  ·  frame %.1f ms", s.lastSync,
                      s.frames ? s.syncSum / s.frames : 0.0, s.lastDt);
    std::snprintf(l[4], 256, "Space / click bar: open-close   M popout / break-out   R reveal   T window place   Z X C: left end, right end, middle   1-4 neck   B bar   D view   F full redraw   L lens   I iso   S slow   G content: %s",
                  contentModeName(a.content.mode));
    std::snprintf(l[5], 256, "↑/↓ select  ⏎ toggle  Esc deselect   P pause, ←/→ scrub   A auto   [ ] neck   9 0 growth   - = fillet   , . drop   H hud   Q quit   ·  content repaints %ld (%ld rects)",
                  a.content.repaints, a.content.tiles);
    SkFont font(a.face, 13);
    font.setEdging(SkFont::Edging::kAntiAlias);
    const float lh = 18, pad = 10;
    const SkRect panel = SkRect::MakeXYWH(12, a.h - 12 - pad * 2 - lh * 6, std::min(a.w - 24.0f, 900.0f), pad * 2 + lh * 6);
    SkPaint bg;
    bg.setColor(0xC0101218);
    bg.setAntiAlias(true);
    c->drawRRect(SkRRect::MakeRectXY(panel, 10, 10), bg);
    SkPaint tp;
    tp.setAntiAlias(true);
    for (int i = 0; i < 6; ++i) {
        tp.setColor(i < 4 ? 0xFFEDEFF4 : 0xFF9AA3B2);
        c->drawString(l[i], panel.left() + pad, panel.top() + pad + lh * (i + 1) - 5, font, tp);
    }
}

SkIRect toI(const Rect &r) { return SkIRect::MakeXYWH(int(r.x), int(r.y), int(r.w), int(r.h)); }

void frame(App &a) {
    const auto now = Clock::now();
    float dt = std::min(std::chrono::duration<float>(now - a.last).count(), 1.0f / 20);
    a.stats.lastDt = std::chrono::duration<double, std::milli>(now - a.last).count();
    a.last = now;
    if (a.fixedDt > 0) dt = a.fixedDt;  // --dt: a recording's steady clock (headless frames come slow)
    if (a.slow) dt *= 0.2f;

    const bool wasMoving = a.movingNow();
    if (!a.paused) a.stepNow(dt);
    if (wasMoving && !a.movingNow()) a.restAt = now;

    ensureSurfaces(a);
    if (!a.window) return;
    const Field f = a.fieldNow();
    // The content first: what the kit repainted is damage too (only while the popout shows).
    const Rect contentDmg = paintContent(a);
    a.content.snap = a.content.surf ? a.content.surf->makeImageSnapshot() : nullptr;
    const bool contentMoves = a.content.mode != 0 && a.movingNow();
    if (a.revealMode && (a.levelsDirty || !contentDmg.empty() || !a.levels[0])) makeLevels(a);
    // Up to two reach rectangles (the bar's part, a broken-away shape): the damage is a region.
    Rect reaches[2];
    a.reachesNow(f, reaches);
    for (Rect &r : reaches) r = r.intersect(a.screen());
    const Rect reach = reaches[0].unite(reaches[1]);
    auto same = [](const Rect &x, const Rect &y) { return x.x == y.x && x.y == y.y && x.w == y.w && x.h == y.h; };
    SkRegion rgn;
    auto addR = [&](const Rect &r) {
        const Rect q = r.pixels().intersect(a.screen());
        if (!q.empty()) rgn.op(toI(q), SkRegion::kUnion_Op);
    };
    if (a.forceFull || a.fullRedraw) {
        addR(a.screen());
    } else {
        if (!same(reaches[0], a.prevReaches[0]) || !same(reaches[1], a.prevReaches[1]) || wasMoving || a.movingNow())
            for (int i = 0; i < 2; ++i) addR(reaches[i]), addR(a.prevReaches[i]);
        if (a.revealMode && !contentDmg.empty() && a.rev.shows()) addR(contentDmg.unite(a.rev.reach()));
        if (f.hasBox)
            for (const Rect &r : reaches) {
                addR(contentDmg.intersect(r));
                if (contentMoves) addR(f.content.intersect(r));
            }
    }
    Rect dmg;
    if (!rgn.isEmpty()) {
        const SkIRect b = rgn.getBounds();
        dmg = {float(b.x()), float(b.y()), float(b.width()), float(b.height())};
    }
    double rgnPx = 0;
    for (SkRegion::Iterator it(rgn); !it.done(); it.next()) rgnPx += double(it.rect().width()) * it.rect().height();
    a.prevReaches[0] = reaches[0], a.prevReaches[1] = reaches[1];
    const bool countFrame = wasMoving || a.movingNow() || !contentDmg.empty();

    // The scene pass: only the damage, into the kept surface.
    if (!dmg.empty()) {
        a.gr->flushAndSubmit();  // nothing of the last frame in this pass's timing
        Timer &t = a.timer;
        int slot = -1;
        if (t.ok() && !t.pending[t.next]) {
            slot = t.next;
            t.next = (t.next + 1) % Timer::N;
            t.begin(kTimeElapsed, t.q[slot]);
        }
        const auto s0 = Clock::now();
        SkCanvas *c = a.scene->getCanvas();
        c->save();
        c->clipRegion(rgn);
        SkPaint p;
        p.setShader(fieldShader(a, f));
        p.setBlendMode(SkBlendMode::kSrc);
        c->drawRect(SkRect::MakeXYWH(dmg.x, dmg.y, dmg.w, dmg.h), p);
        if (a.revealMode) drawReveal(a, c);
        c->restore();
        a.gr->flushAndSubmit(a.scene.get(), GrSyncCpu::kYes);
        if (slot >= 0) {
            t.end(kTimeElapsed);
            t.pending[slot] = true;
        }
        a.stats.lastSync = std::chrono::duration<double, std::milli>(Clock::now() - s0).count();
        a.stats.lastPx = rgnPx;
        if (countFrame && !a.forceFull) {
            a.stats.frames++;
            a.stats.pxSum += a.stats.lastPx;
            a.stats.pxPeak = std::max(a.stats.pxPeak, a.stats.lastPx);
            a.stats.syncSum += a.stats.lastSync;
        }
        for (SkRegion::Iterator it(rgn); !it.done(); it.next())
            a.flashes.push_back({{float(it.rect().x()), float(it.rect().y()), float(it.rect().width()), float(it.rect().height())}, now});
    }
    if (a.verify) {
        if (!a.truth || a.truth->width() != a.w || a.truth->height() != a.h)
            a.truth = SkSurfaces::RenderTarget(a.gr.get(), skgpu::Budgeted::kNo, SkImageInfo::MakeN32Premul(a.w, a.h));
        SkPaint p;
        p.setShader(fieldShader(a, f));
        p.setBlendMode(SkBlendMode::kSrc);
        a.truth->getCanvas()->drawRect(SkRect::MakeWH(a.w, a.h), p);
        if (a.revealMode) drawReveal(a, a.truth->getCanvas());
        SkBitmap x, y;
        x.allocPixels(SkImageInfo::MakeN32Premul(a.w, a.h));
        y.allocPixels(SkImageInfo::MakeN32Premul(a.w, a.h));
        if (a.scene->readPixels(x, 0, 0) && a.truth->readPixels(y, 0, 0)) {
            SkIRect miss = SkIRect::MakeEmpty();
            int maxd = 0;
            long n = 0;
            // Only outside this frame's damage: inside it both were drawn by the same shader (a
            // full-screen and a clipped draw may differ by float rounding, not by a miss).
            const SkRegion &drawn = rgn;
            for (int j = 0; j < a.h; ++j) {
                const uint8_t *r0 = static_cast<const uint8_t *>(x.getAddr(0, j));
                const uint8_t *r1 = static_cast<const uint8_t *>(y.getAddr(0, j));
                for (int i = 0; i < a.w * 4; ++i) {
                    if (drawn.contains(i / 4, j)) continue;
                    const int d = std::abs(int(r0[i]) - int(r1[i]));
                    if (d > 2) {
                        maxd = std::max(maxd, d);
                        ++n;
                        miss.join(SkIRect::MakeXYWH(i / 4, j, 1, 1));
                    }
                }
            }
            if (n) {
                ++a.verifyBad;
                const Field &ff = f;
                std::printf("verify: %ld px off by up to %d in [%d,%d %dx%d]; damage [%.0f,%.0f %.0fx%.0f] reach [%.0f,%.0f %.0fx%.0f] g %.3f s %.3f f %.1f/%.1f box [%.0f,%.0f %.0fx%.0f]\n",
                            n, maxd, miss.x(), miss.y(), miss.width(), miss.height(), dmg.x, dmg.y, dmg.w, dmg.h, reach.x,
                            reach.y, reach.w, reach.h, a.breakMode ? a.brk.size() : a.bubble.grow(), a.bubble.spread(), ff.fillet[0].f, ff.fillet[1].f, ff.box.x, ff.box.y,
                            ff.box.w, ff.box.h);
                std::fflush(stdout);
                static bool dumped = false;
                if (n > 20 && !dumped && getenv("FUSION_LAB_DUMP")) {
                    dumped = true;
                    SkFILEWStream o1((std::string(getenv("FUSION_LAB_DUMP")) + "/kept.png").c_str());
                    SkPngEncoder::Encode(&o1, x.pixmap(), {});
                    SkFILEWStream o2((std::string(getenv("FUSION_LAB_DUMP")) + "/truth.png").c_str());
                    SkPngEncoder::Encode(&o2, y.pixmap(), {});
                }
                // Start the next frame from the truth, so each report is this frame's own miss.
                a.scene->getCanvas()->drawImage(a.truth->makeImageSnapshot(), 0, 0);
            }
        }
    }
    if (dmg.empty()) {
        a.stats.lastPx = 0;
    }
    a.forceFull = false;
    timerCollect(a);

    // The window: the scene, the damage views, the HUD.
    SkCanvas *wc = a.window->getCanvas();
    a.scene->draw(wc, 0, 0);
    while (!a.flashes.empty() && now - a.flashes.front().at > std::chrono::milliseconds(400)) a.flashes.pop_front();
    if (a.view == 1) {
        // This frame's damage filled, the last few as fading outlines (a trail of what moved).
        for (const Flash &fl : a.flashes) {
            const float age = std::chrono::duration<float>(now - fl.at).count() / 0.4f;
            const SkRect r = SkRect::MakeXYWH(fl.r.x + 0.5f, fl.r.y + 0.5f, fl.r.w - 1, fl.r.h - 1);
            SkPaint p;
            p.setAntiAlias(true);
            if (fl.at == now && !dmg.empty()) {
                p.setColor4f({1, 0.15f, 0.15f, 0.22f});
                wc->drawRect(r, p);
            }
            p.setStyle(SkPaint::kStroke_Style);
            p.setColor4f({1, 0.3f, 0.3f, 0.85f * (1 - age)});
            wc->drawRect(r, p);
        }
    } else if (a.view == 2) {
        // What was redrawn in the last 120 ms stays live, the rest is dimmed (it was not touched).
        SkRegion live;
        for (const Flash &fl : a.flashes)
            if (now - fl.at < std::chrono::milliseconds(120)) live.op(toI(fl.r), SkRegion::kUnion_Op);
        SkRegion dim(SkIRect::MakeWH(a.w, a.h));
        dim.op(live, SkRegion::kDifference_Op);
        SkPaint p;
        p.setColor(0xC8080A10);
        wc->save();
        wc->clipRegion(dim);
        wc->drawPaint(p);
        wc->restore();
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(0xFF4CD964);
        wc->drawPath(live.getBoundaryPath(), p);
    }
    drawHud(a, wc);
    a.content.snap.reset();  // (the next repaint of the content needs no copy)
    a.gpu->end(a.window);
    if (!a.recordDir.empty() && (a.recordPhase == 1 || a.recordPhase == 3 || a.recordPhase == 5) && a.recordFrame++ % a.recordEvery == 0) {
        SkBitmap bm;
        bm.allocPixels(SkImageInfo::MakeN32Premul(a.w, a.h));
        if (a.window->readPixels(bm, 0, 0)) {
            char path[512];
            std::snprintf(path, sizeof path, "%s/%s-%03d.png", a.recordDir.c_str(), a.recordPhase == 1 ? "open" : a.recordPhase == 5 ? "hover" : "close",
                          a.recordFrame / a.recordEvery);
            SkFILEWStream out(path);
            SkPngEncoder::Encode(&out, bm.pixmap(), {});
        }
    }

    // What changed in the window, for the compositor: the scene's damage, the HUD, the views.
    std::vector<EGLint> rects;
    auto add = [&](SkIRect r) {
        r.intersect(SkIRect::MakeWH(a.w, a.h));
        if (r.isEmpty()) return;
        rects.insert(rects.end(), {r.left(), a.h - r.bottom(), r.width(), r.height()});
    };
    if (a.view != 0 || !a.swapDamage) {
        eglSwapBuffers(a.edpy, a.esurf);
    } else {
        for (SkRegion::Iterator it(rgn); !it.done(); it.next()) add(it.rect());
        if (a.hud) add(SkIRect::MakeXYWH(0, a.h - 150, a.w, 150));
        if (rects.empty()) add(SkIRect::MakeWH(1, 1));
        a.swapDamage(a.edpy, a.esurf, rects.data(), EGLint(rects.size() / 4));
    }
    a.hudDirty = false;
    a.lastHud = now;
}

bool wantsFrame(App &a) {
    if (!a.configured) return false;
    if (a.forceFull || a.hudDirty || a.movingNow() || !a.flashes.empty()) return true;
    if (a.content.dirty || a.content.ui.moving()) return true;
    // The HUD's numbers (the GPU timer lands a frame or two late): a few more frames after rest.
    return Clock::now() - a.lastHud < std::chrono::milliseconds(250) && Clock::now() - a.restAt < std::chrono::milliseconds(250);
}

// ---------- Wayland ----------

void wmPing(void *, xdg_wm_base *wm, uint32_t serial) { xdg_wm_base_pong(wm, serial); }
const xdg_wm_base_listener kWm = {wmPing};

void xsConfigure(void *data, xdg_surface *xs, uint32_t serial) {
    auto &a = *static_cast<App *>(data);
    xdg_surface_ack_configure(xs, serial);
    a.configured = true;
    a.forceFull = true;
}
const xdg_surface_listener kXs = {xsConfigure};

void topConfigure(void *data, xdg_toplevel *, int32_t w, int32_t h, wl_array *) {
    auto &a = *static_cast<App *>(data);
    if (w > 0 && h > 0 && !a.sizeFixed) a.w = w, a.h = h;
}
void topClose(void *data, xdg_toplevel *) { static_cast<App *>(data)->running = false; }
void topBounds(void *, xdg_toplevel *, int32_t, int32_t) {}
void topCaps(void *, xdg_toplevel *, wl_array *) {}
const xdg_toplevel_listener kTop = {topConfigure, topClose, topBounds, topCaps};

void key(App &a, xkb_keysym_t sym) {
    Params &p = a.bubble.p;
    a.hudDirty = true;
    // The reveal: K writes its settings (px at scale 1) to stdout and to reveal-settings.txt
    // beside the lab's binary, to be made the defaults.
    if (a.revealMode && (sym == XKB_KEY_k || sym == XKB_KEY_K)) {
        const RevealParams &q = a.rev.p;
        const float S = a.S;
        char buf[1024];
        std::snprintf(buf, sizeof buf,
                      "gap %.1f\nradius %.1f\nsigma %.1f\nhaze %.2f\nfade %.1f\nband %.1f\nsheen %.2f\nstartScale %.2f\nshift %.1f\n"
                      "moveEnd %.2f\nclearFrom %.2f\npreClear %.2f\nopenS %.2f\ncloseS %.2f\nwaterline %d\nlineWidth %.1f\nlineBend %.1f\n",
                      q.gap / S, q.radius / S, q.sigma / S, q.haze, q.fade / S, q.band / S, q.sheen, q.startScale, q.shift / S,
                      q.moveEnd, q.clearFrom, q.preClear, q.openS, q.closeS, q.waterline ? 1 : 0, q.lineWidth / S, q.lineBend / S);
        std::fputs(buf, stdout);
        std::fflush(stdout);
        char exe[4096];
        const ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
        if (n > 0) {
            exe[n] = 0;
            std::string path(exe);
            path = path.substr(0, path.rfind('/') + 1) + "reveal-settings.txt";
            if (FILE *f = std::fopen(path.c_str(), "w")) {
                std::fputs(buf, f);
                std::fclose(f);
                std::fprintf(stderr, "fusion-lab: settings written to %s\n", path.c_str());
            }
        }
        return;
    }
    // The reveal: W the waterline on the clearing front.
    if (a.revealMode && (sym == XKB_KEY_w || sym == XKB_KEY_W)) {
        a.rev.p.waterline = !a.rev.p.waterline;
        a.forceFull = true;
        return;
    }
    // The reveal: 9 0 the clearing front's gradient (blurred to sharp over this many px).
    if (a.revealMode && (sym == XKB_KEY_9 || sym == XKB_KEY_0)) {
        RevealParams &q = a.rev.p;
        q.band = std::clamp(q.band + (sym == XKB_KEY_0 ? 10.0f : -10.0f) * a.S, 10 * a.S, 400 * a.S);
        a.forceFull = true;
        return;
    }
    switch (sym) {
    case XKB_KEY_space: a.toggle(); break;
    case XKB_KEY_h: case XKB_KEY_H: a.hud = !a.hud, a.forceFull = true; break;
    case XKB_KEY_q: case XKB_KEY_Q: a.running = false; break;
    case XKB_KEY_1: case XKB_KEY_2: case XKB_KEY_3: case XKB_KEY_4:
        p.neck = Neck(sym - XKB_KEY_1);
        a.forceFull = true;
        break;
    case XKB_KEY_b: case XKB_KEY_B:
        if (a.openNow() || a.movingNow()) break;  // close it first
        a.barMode = (a.barMode + 1) % 5, a.layoutBar();
        break;
    case XKB_KEY_g: case XKB_KEY_G: a.content.mode = (a.content.mode + 1) % 3, a.content.dirty = true, a.forceFull = true; break;
    case XKB_KEY_Up: case XKB_KEY_Down:
        if (!a.openNow()) break;
        a.content.sel = sym == XKB_KEY_Down ? (a.content.sel + 1) % 4 : (a.content.sel <= 0 ? 3 : a.content.sel - 1);
        a.content.dirty = true;
        break;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter:
        if (a.openNow() && a.content.sel >= 0) a.content.on[a.content.sel] = !a.content.on[a.content.sel], a.content.dirty = true;
        break;
    case XKB_KEY_Escape:
        if (a.content.sel >= 0) a.content.sel = -1, a.content.dirty = true;
        else if (a.openNow()) a.toggle();
        break;
    case XKB_KEY_z: case XKB_KEY_Z: a.anchorAt(-1); break;
    case XKB_KEY_x: case XKB_KEY_X: a.anchorAt(1); break;
    case XKB_KEY_c: case XKB_KEY_C: a.anchorAt(0); break;
    case XKB_KEY_d: case XKB_KEY_D: a.view = (a.view + 1) % 3, a.forceFull = true; break;
    case XKB_KEY_f: case XKB_KEY_F: a.fullRedraw = !a.fullRedraw, a.stats.reset(); break;
    case XKB_KEY_l: case XKB_KEY_L: a.lensOn = !a.lensOn, a.forceFull = true; break;
    case XKB_KEY_i: case XKB_KEY_I: a.isoOn = !a.isoOn, a.forceFull = true; break;
    case XKB_KEY_s: case XKB_KEY_S: a.slow = !a.slow; break;
    case XKB_KEY_a: case XKB_KEY_A: a.autoRun = !a.autoRun, a.restAt = Clock::now(); break;
    case XKB_KEY_r: case XKB_KEY_R:
        if (a.openNow() || a.movingNow()) break;  // close it first
        a.revealMode = !a.revealMode, a.breakMode = false, a.placeReveal(), a.content.fresh = true, a.forceFull = true;
        break;
    case XKB_KEY_m: case XKB_KEY_M:
        if (a.openNow() || a.movingNow() || a.revealMode) break;  // close it first
        a.breakMode = !a.breakMode, a.content.fresh = true, a.forceFull = true;
        break;
    case XKB_KEY_t: case XKB_KEY_T:
        if (a.openNow() || a.movingNow()) break;
        a.targetMode = (a.targetMode + 1) % 3, a.brk.place(a.anchorX < 0 ? a.w * 0.5f : a.anchorX, float(a.w), float(a.h), a.targetMode);
        a.forceFull = true;
        break;
    case XKB_KEY_p: case XKB_KEY_P:
        a.paused = !a.paused;
        a.scrubT = a.revealMode ? a.rev.t() : a.breakMode ? 0 : std::clamp(a.bubble.grow(), 0.0f, 1.0f);
        break;
    case XKB_KEY_Left: case XKB_KEY_Right:
        if (!a.paused) a.paused = true, a.scrubT = a.revealMode ? a.rev.t() : a.breakMode ? 0 : std::clamp(a.bubble.grow(), 0.0f, 1.0f);
        a.scrubT = std::clamp(a.scrubT + (sym == XKB_KEY_Right ? (a.breakMode ? 0.01f : 0.02f) : (a.breakMode ? -0.01f : -0.02f)), 0.0f, 1.0f);
        if (a.revealMode) a.rev.scrub(a.scrubT);
        else if (a.breakMode) a.brk.scrub(a.scrubT, true);
        else a.bubble.scrub(a.scrubT);
        a.forceFull = true;
        break;
    case XKB_KEY_bracketleft: case XKB_KEY_bracketright: case XKB_KEY_minus: case XKB_KEY_equal: case XKB_KEY_comma: case XKB_KEY_period:
        if (a.revealMode) {
            RevealParams &q = a.rev.p;
            const float d = sym == XKB_KEY_bracketright || sym == XKB_KEY_equal || sym == XKB_KEY_period ? 1.0f : -1.0f;
            if (sym == XKB_KEY_bracketleft || sym == XKB_KEY_bracketright) q.preClear = std::clamp(q.preClear + d * 0.05f, 0.0f, 0.95f);
            else if (sym == XKB_KEY_minus || sym == XKB_KEY_equal) q.sigma = std::clamp(q.sigma + d * 2 * a.S, 2 * a.S, 40 * a.S);
            else q.fade = std::clamp(q.fade + d * 10 * a.S, 10 * a.S, 300 * a.S);
            a.levelsDirty = true, a.forceFull = true;
            return;
        }
        if (!a.breakMode) break;  // the popout's (below)
        {
            BreakParams &q = a.brk.p;
            const float d = (sym == XKB_KEY_bracketright || sym == XKB_KEY_equal || sym == XKB_KEY_period ? 2.0f : -2.0f) * a.S;
            if (sym == XKB_KEY_bracketleft || sym == XKB_KEY_bracketright) q.neckWide = std::clamp(q.neckWide + 2 * d, q.neck, 120 * a.S);
            else if (sym == XKB_KEY_minus || sym == XKB_KEY_equal) q.neck = std::clamp(q.neck + d, 4 * a.S, q.neckWide);
            else q.drop = std::clamp(q.drop + 2 * d, 12 * a.S, 120 * a.S);
            a.forceFull = true;
        }
        return;
    default: break;
    }
    if (a.breakMode) return;
    switch (sym) {
    case XKB_KEY_bracketleft: p.neckK = std::max(2.0f, p.neckK - 4 * a.S), a.forceFull = true; break;
    case XKB_KEY_bracketright: p.neckK = std::min(160.0f * a.S, p.neckK + 4 * a.S), a.forceFull = true; break;
    case XKB_KEY_minus: p.fillet = std::max(0.0f, p.fillet - 2 * a.S), a.forceFull = true; break;
    case XKB_KEY_equal: p.fillet = std::min(40.0f * a.S, p.fillet + 2 * a.S), a.forceFull = true; break;
    case XKB_KEY_9: p.neckGrowth = std::max(0.25f, p.neckGrowth - 0.25f), a.forceFull = true; break;
    case XKB_KEY_0: p.neckGrowth = std::min(6.0f, p.neckGrowth + 0.25f), a.forceFull = true; break;
    case XKB_KEY_comma: p.dropWidth = std::max(8.0f * a.S, p.dropWidth - 4 * a.S), a.forceFull = true; break;
    case XKB_KEY_period: p.dropWidth = std::min(p.width, p.dropWidth + 4 * a.S), a.forceFull = true; break;
    default: break;
    }
}

void kbKeymap(void *data, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
    auto &a = *static_cast<App *>(data);
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    xkb_keymap *km = xkb_keymap_new_from_string(a.xkb, static_cast<const char *>(map), XKB_KEYMAP_FORMAT_TEXT_V1,
                                                XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    if (!km) return;
    if (a.xstate) xkb_state_unref(a.xstate);
    if (a.keymap) xkb_keymap_unref(a.keymap);
    a.keymap = km;
    a.xstate = xkb_state_new(km);
}
void kbEnter(void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {}
void kbLeave(void *, wl_keyboard *, uint32_t, wl_surface *) {}
void kbKey(void *data, wl_keyboard *, uint32_t, uint32_t, uint32_t k, uint32_t state) {
    auto &a = *static_cast<App *>(data);
    if (!a.xstate || state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
    key(a, xkb_state_key_get_one_sym(a.xstate, k + 8));
}
void kbMods(void *data, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
    auto &a = *static_cast<App *>(data);
    if (a.xstate) xkb_state_update_mask(a.xstate, dep, lat, lock, 0, 0, group);
}
// wl_seat v1: no repeat_info.
const wl_keyboard_listener kKb = {kbKeymap, kbEnter, kbLeave, kbKey, kbMods, nullptr};

void ptEnter(void *data, wl_pointer *, uint32_t, wl_surface *, wl_fixed_t x, wl_fixed_t y) {
    auto &a = *static_cast<App *>(data);
    a.px = wl_fixed_to_double(x), a.py = wl_fixed_to_double(y);
}
// The pointer goes to the content's kit frame (its own px) while the popout is open.
void contentPointer(App &a) {
    const Rect at = a.contentRect();
    if (!a.openNow()) return;
    if (a.content.ui.pointerMove((a.px - at.x) / a.S, (a.py - at.y) / a.S)) a.content.dirty = true;
}
void ptLeave(void *data, wl_pointer *, uint32_t, wl_surface *) {
    auto &a = *static_cast<App *>(data);
    a.content.ui.pointerLeave();
    a.content.dirty = true;
}
void ptMotion(void *data, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) {
    auto &a = *static_cast<App *>(data);
    a.px = wl_fixed_to_double(x), a.py = wl_fixed_to_double(y);
    contentPointer(a);
}
void contentClick(App &a, const kit::Event &e) {
    std::string rest;
    if (e.kind != kit::Event::Click) return;
    if (e.under("row/", &rest)) {
        const int i = std::atoi(rest.c_str());
        if (i >= 0 && i < 4) a.content.on[i] = !a.content.on[i], a.content.sel = i;
    }
    a.content.dirty = true;
}
void ptButton(void *data, wl_pointer *, uint32_t, uint32_t, uint32_t button, uint32_t state) {
    auto &a = *static_cast<App *>(data);
    if (button != 0x110 /* BTN_LEFT */) return;
    const Rect at = a.contentRect();
    const bool inContent = a.openNow() && a.px >= at.x && a.px < at.r() && a.py >= at.y && a.py < at.b();
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) {
        contentClick(a, a.content.ui.release(button));
        a.content.dirty = true;
        return;
    }
    if (inContent) {
        a.content.ui.press(button);
        a.content.dirty = true;
        return;
    }
    const Field f = a.fieldNow();
    const bool onBar = a.px >= f.bar.x && a.px <= f.bar.r() && a.py >= f.bar.y && a.py <= f.bar.b();
    if (onBar) {
        if (a.breakMode || a.revealMode) {
            if (!a.openNow() && !a.movingNow()) a.setAnchor(float(a.px));
            a.toggle();
        } else if (!a.openNow() || std::fabs(a.px - a.bubble.anchor()) > a.bubble.p.width * 0.5) {
            if (a.openNow()) {
                a.toggle();  // fuse back first; the next click opens at the new place
            } else if (!a.movingNow()) {
                a.setAnchor(float(a.px));
                a.toggle();
            }
        } else {
            a.toggle();
        }
    } else if (a.openNow()) {
        const bool inBox = f.hasBox && a.px >= f.box.x && a.px <= f.box.r() && a.py >= f.box.y && a.py <= f.box.b();
        if (!inBox) a.toggle();
    }
}
void ptAxis(void *, wl_pointer *, uint32_t, uint32_t, wl_fixed_t) {}
const wl_pointer_listener kPt = {ptEnter, ptLeave, ptMotion, ptButton, ptAxis,
                                 nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};

void seatCaps(void *data, wl_seat *seat, uint32_t caps) {
    auto &a = *static_cast<App *>(data);
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !a.kbd) {
        a.kbd = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(a.kbd, &kKb, &a);
    }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !a.ptr) {
        a.ptr = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(a.ptr, &kPt, &a);
    }
}
const wl_seat_listener kSeat = {seatCaps, nullptr};

void regGlobal(void *data, wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
    auto &a = *static_cast<App *>(data);
    if (!std::strcmp(iface, wl_compositor_interface.name))
        a.comp = static_cast<wl_compositor *>(wl_registry_bind(reg, name, &wl_compositor_interface, std::min(version, 4u)));
    else if (!std::strcmp(iface, xdg_wm_base_interface.name)) {
        a.wm = static_cast<xdg_wm_base *>(wl_registry_bind(reg, name, &xdg_wm_base_interface, 1));
        xdg_wm_base_add_listener(a.wm, &kWm, &a);
    } else if (!std::strcmp(iface, wl_seat_interface.name) && !a.seat) {
        a.seat = static_cast<wl_seat *>(wl_registry_bind(reg, name, &wl_seat_interface, 1));
        wl_seat_add_listener(a.seat, &kSeat, &a);
    }
}
void regRemove(void *, wl_registry *, uint32_t) {}
const wl_registry_listener kReg = {regGlobal, regRemove};

bool eglUp(App &a) {
    a.edpy = eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(a.dpy));
    if (a.edpy == EGL_NO_DISPLAY || !eglInitialize(a.edpy, nullptr, nullptr)) return false;
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint cfgAttr[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8,
                              EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_STENCIL_SIZE, 8, EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(a.edpy, cfgAttr, &cfg, 1, &n) || n < 1) return false;
    const EGLint ctxAttr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
    a.ectx = eglCreateContext(a.edpy, cfg, EGL_NO_CONTEXT, ctxAttr);
    if (a.ectx == EGL_NO_CONTEXT) return false;
    a.ewin = wl_egl_window_create(a.surf, a.w, a.h);
    a.esurf = eglCreateWindowSurface(a.edpy, cfg, reinterpret_cast<EGLNativeWindowType>(a.ewin), nullptr);
    if (a.esurf == EGL_NO_SURFACE || !eglMakeCurrent(a.edpy, a.esurf, a.esurf, a.ectx)) return false;
    eglSwapInterval(a.edpy, 1);
    const char *ext = eglQueryString(a.edpy, EGL_EXTENSIONS);
    if (ext && std::strstr(ext, "EGL_KHR_swap_buffers_with_damage"))
        a.swapDamage = reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(eglGetProcAddress("eglSwapBuffersWithDamageKHR"));
    // The kit's Skia (ui::Gpu), as Settings and stillwater-app make it: its GrDirectContext is
    // the only one on this GL context (the scene, the backdrop and the content are made on it).
    a.gpu = std::make_unique<stillwater::ui::Gpu>(stillwater::ui::GpuEnv{
        [](const char *name) { return reinterpret_cast<void *>(eglGetProcAddress(name)); },
        [](int level, const std::string &m) { std::fprintf(stderr, "fusion-lab/skia[%d]: %s\n", level, m.c_str()); }});
    return true;
}

}  // namespace

int main(int argc, char **argv) {
    App a;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--island")) a.barMode = 2;
        else if (!std::strcmp(argv[i], "--bar") && i + 1 < argc) a.barMode = std::clamp(std::atoi(argv[++i]), 0, 4);
        else if (!std::strcmp(argv[i], "--content") && i + 1 < argc) a.content.mode = std::clamp(std::atoi(argv[++i]), 0, 2);
        else if (!std::strcmp(argv[i], "--anchor") && i + 1 < argc) a.anchorArg = argv[++i];
        else if (!std::strcmp(argv[i], "--lens")) a.lensOn = true;
        else if (!std::strcmp(argv[i], "--size") && i + 1 < argc) std::sscanf(argv[++i], "%dx%d", &a.w, &a.h), a.sizeFixed = true;
        else if (!std::strcmp(argv[i], "--record") && i + 1 < argc) a.recordDir = argv[++i];
        else if ((!std::strcmp(argv[i], "--neck") || !std::strcmp(argv[i], "--blend")) && i + 1 < argc)
            a.bubble.p.neck = Neck(std::clamp(std::atoi(argv[++i]) - 1, 0, 3));
        else if (!std::strcmp(argv[i], "--scale") && i + 1 < argc) a.S = std::clamp(float(std::atof(argv[++i])), 0.5f, 4.0f);
        else if (!std::strcmp(argv[i], "--view") && i + 1 < argc) a.view = std::clamp(std::atoi(argv[++i]), 0, 2);
        else if (!std::strcmp(argv[i], "--full")) a.fullRedraw = true;
        else if (!std::strcmp(argv[i], "--iso")) a.isoOn = true;
        else if (!std::strcmp(argv[i], "--verify")) a.verify = true;
        else if (!std::strcmp(argv[i], "--breakout")) a.breakMode = true;
        else if (!std::strcmp(argv[i], "--reveal")) a.revealMode = true;
        else if (!std::strcmp(argv[i], "--waterline")) a.rev.p.waterline = true;
        else if (!std::strcmp(argv[i], "--dt") && i + 1 < argc) a.fixedDt = float(std::atof(argv[++i])) / 1000.0f;
        else if (!std::strcmp(argv[i], "--target") && i + 1 < argc) a.targetMode = std::clamp(std::atoi(argv[++i]), 0, 2);
        else if (!std::strcmp(argv[i], "--every") && i + 1 < argc) a.recordEvery = std::max(1, std::atoi(argv[++i]));
        else {
            std::fprintf(stderr, "usage: %s [--bar 0-4 | --island] [--content 0-2] [--anchor left|right|center|X] [--lens] [--iso] [--full] [--neck 1-4] [--scale S] [--view 0-2] [--size WxH] [--record DIR [--every N] [--dt MS]] [--verify] [--breakout [--target 0-2]] [--reveal [--waterline]]\n", argv[0]);
            return 2;
        }
    }
    a.applyScale();
    a.effect = SkRuntimeEffect::MakeForShader(SkString(kFieldSkSL)).effect;
    {
        auto r = SkRuntimeEffect::MakeForShader(SkString(kRevealSkSL));
        if (!r.effect) std::fprintf(stderr, "reveal shader: %s\n", r.errorText.c_str());
        a.revealFx = r.effect;
    }
    if (!a.effect) {
        std::fprintf(stderr, "shader: %s\n", SkRuntimeEffect::MakeForShader(SkString(kFieldSkSL)).errorText.c_str());
        return 1;
    }
    a.dpy = wl_display_connect(nullptr);
    if (!a.dpy) {
        std::fprintf(stderr, "no Wayland display\n");
        return 1;
    }
    a.fonts = SkFontMgr_New_FontConfig(nullptr, SkFontScanner_Make_FreeType());
    if (a.fonts) {
        a.face = a.fonts->matchFamilyStyle("sans-serif", SkFontStyle::Normal());
        if (!a.face) a.face = a.fonts->legacyMakeTypeface(nullptr, SkFontStyle::Normal());
    }
    stillwater::ui::setDarkOverride(1);  // the glass is dark: the kit's dark scheme on it
    stillwater::ui::loadTheme(a.theme);
    a.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    wl_registry *reg = wl_display_get_registry(a.dpy);
    wl_registry_add_listener(reg, &kReg, &a);
    wl_display_roundtrip(a.dpy);
    if (!a.comp || !a.wm) {
        std::fprintf(stderr, "the compositor lacks wl_compositor or xdg_wm_base\n");
        return 1;
    }
    a.surf = wl_compositor_create_surface(a.comp);
    a.xsurf = xdg_wm_base_get_xdg_surface(a.wm, a.surf);
    xdg_surface_add_listener(a.xsurf, &kXs, &a);
    a.top = xdg_surface_get_toplevel(a.xsurf);
    xdg_toplevel_add_listener(a.top, &kTop, &a);
    xdg_toplevel_set_app_id(a.top, "stillwater-fusion-lab");
    xdg_toplevel_set_title(a.top, "Fusion lab — popout bubble");
    wl_surface_commit(a.surf);
    if (!eglUp(a)) {
        std::fprintf(stderr, "EGL / GLES 3 / Skia GL setup failed\n");
        return 1;
    }
    timerInit(a);
    a.recordAt = Clock::now();
    if (a.anchorArg == "left") a.anchorX = 0;
    else if (a.anchorArg == "right") a.anchorX = 1e6f;
    else if (!a.anchorArg.empty() && a.anchorArg != "center") a.anchorX = float(std::atof(a.anchorArg.c_str()));
    std::fprintf(stderr, "fusion-lab: GPU timer %s, swap with damage %s\n", a.timer.ok() ? "yes" : "no",
                 a.swapDamage ? "yes" : "no");

    const int fd = wl_display_get_fd(a.dpy);
    while (a.running) {
        while (wl_display_prepare_read(a.dpy) != 0)
            if (wl_display_dispatch_pending(a.dpy) < 0) { a.running = false; break; }
        if (!a.running) break;
        wl_display_flush(a.dpy);
        int timeout = -1;
        if (wantsFrame(a)) timeout = 0;
        else if (!a.recordDir.empty()) timeout = 20;
        else if (a.autoRun) {
            const auto wait = std::chrono::milliseconds(600) - (Clock::now() - a.restAt);
            timeout = std::max(0, int(std::chrono::duration_cast<std::chrono::milliseconds>(wait).count()));
        }
        pollfd pfd{fd, POLLIN, 0};
        if (poll(&pfd, 1, timeout) > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR))) {
            if (wl_display_read_events(a.dpy) < 0) break;  // the compositor went away
        } else {
            wl_display_cancel_read(a.dpy);
        }
        // Woken from idle: the next frame is the first of a run (one frame's step, not the wait).
        if (timeout != 0) a.last = Clock::now() - std::chrono::milliseconds(16);
        if (wl_display_dispatch_pending(a.dpy) < 0 || wl_display_get_error(a.dpy)) break;
        if (!a.running) break;

        if (!a.recordDir.empty() && a.configured) {
            const auto now = Clock::now();
            auto report = [&](const char *what) {
                const Stats &st = a.stats;
                std::printf("%s: %d frames, damage avg %.0f px (%.2f %% of %dx%d), peak %.2f %%, GPU avg %.3f ms, flush+wait avg %.3f ms\n",
                            what, st.frames, st.frames ? st.pxSum / st.frames : 0.0,
                            st.frames ? 100 * st.pxSum / st.frames / (double(a.w) * a.h) : 0.0, a.w, a.h,
                            100 * st.pxPeak / (double(a.w) * a.h), st.gpuN ? st.gpuSum / st.gpuN : -1.0,
                            st.frames ? st.syncSum / st.frames : 0.0);
                std::fflush(stdout);
            };
            if (a.recordPhase == 0 && now - a.recordAt > std::chrono::milliseconds(500)) {
                a.recordPhase = 1, a.recordFrame = 0;
                a.toggle();
            } else if (a.recordPhase == 1 && !a.movingNow()) {
                timerCollect(a);
                report("open");
                a.recordPhase = 2, a.recordAt = now;
                a.hudDirty = true;
            } else if (a.recordPhase == 2 && now - a.recordAt > std::chrono::milliseconds(400)) {
                a.recordPhase = 5, a.recordFrame = 0, a.recordStep = 0, a.recordAt = now;
                a.stats.reset();
                a.content.repaints = a.content.tiles = 0;
            } else if (a.recordPhase == 5) {
                // The pointer onto row 1, across to row 2, a click there, a row selected by key, out.
                const Rect at = a.contentRect();
                const double ms = std::chrono::duration<double, std::milli>(now - a.recordAt).count();
                auto moveTo = [&](double x, double y) {
                    a.px = x, a.py = y;
                    contentPointer(a);
                };
                const double rowX = at.x + at.w * 0.3, row1 = at.y + (60 + 58 + 28) * a.S, row2 = row1 + 58 * a.S;
                if (a.recordStep == 0) moveTo(rowX, row1), a.recordStep = 1;
                else if (a.recordStep == 1 && ms > 450) moveTo(rowX + 40, row2), a.recordStep = 2;
                else if (a.recordStep == 2 && ms > 900) a.content.ui.press(0x110), a.content.dirty = true, a.recordStep = 3;
                else if (a.recordStep == 3 && ms > 1000) contentClick(a, a.content.ui.release(0x110)), a.content.dirty = true, a.recordStep = 4;
                else if (a.recordStep == 4 && ms > 1500) key(a, XKB_KEY_Down), a.recordStep = 5;
                else if (a.recordStep == 5 && ms > 1900) {
                    moveTo(at.r() + 120, at.b() + 80);  // off the popout: the ripple leaves
                    a.content.ui.pointerLeave();
                    a.content.dirty = true;
                    a.recordStep = 6;
                } else if (a.recordStep == 6 && ms > 2500 && !a.content.ui.moving()) {
                    std::printf("interact: %d frames, damage avg %.0f px (%.2f %%), peak %.2f %%; content repainted %ld times, %ld rects\n",
                                a.stats.frames, a.stats.frames ? a.stats.pxSum / a.stats.frames : 0.0,
                                a.stats.frames ? 100 * a.stats.pxSum / a.stats.frames / (double(a.w) * a.h) : 0.0,
                                100 * a.stats.pxPeak / (double(a.w) * a.h), a.content.repaints, a.content.tiles);
                    std::fflush(stdout);
                    a.recordPhase = 3, a.recordFrame = 0;
                    a.toggle();
                }
            } else if (a.recordPhase == 3 && !a.movingNow()) {
                timerCollect(a);
                report("close");
                if (a.verify) std::printf("verify: %ld frames with pixels outside the damage\n", a.verifyBad);
                a.recordPhase = 4;
                a.running = false;
            }
        }
        if (a.autoRun && !a.movingNow() && !a.paused && Clock::now() - a.restAt > std::chrono::milliseconds(600)) {
            a.toggle();
            a.restAt = Clock::now();
        }
        if (wantsFrame(a)) frame(a);  // eglSwapBuffers waits for the compositor's frame callback (interval 1)
    }
    a.scene.reset();
    a.content.surf.reset();
    a.window = nullptr;
    a.sharp.reset();
    a.blurred.reset();
    a.gr.reset();
    a.gpu.reset();
    eglMakeCurrent(a.edpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(a.edpy, a.esurf);
    wl_egl_window_destroy(a.ewin);
    eglDestroyContext(a.edpy, a.ectx);
    eglTerminate(a.edpy);
    wl_display_disconnect(a.dpy);
    return 0;
}
