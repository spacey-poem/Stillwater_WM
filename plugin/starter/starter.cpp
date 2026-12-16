// The starter interface layer: one example of each mechanism the
// compositor offers a plugin, to grow into the real one.
//
//   - the shell's socket ($XDG_RUNTIME_DIR/myshell-wm.sock, what
//     telemetry-service's CompositorSocket connects to): HELLO, GET_WINDOWS
//     (the original ipc_server.cpp's JSON), a few window commands, and
//     EVENT:WINDOWS_CHANGED pushed on every change;
//   - a custom Wayland protocol through the bridge:
//     zmyshell_layer_shadow_manager_v1 (protocols/myshell-layer-shadow-v1.xml)
//     turned into the compositor's layer styles;
//   - a key binding (Mod+F5 reloads this plugin);
//   - state that survives a reload (stash), and a `msg plugin` command.
//
// Edit, rebuild (cmake --build), and the running compositor picks it up.

#include "myshell/plugin.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkFont.h"
#include "include/core/SkBBHFactory.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkImage.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkGradient.h"
#include "include/effects/SkImageFilters.h"
#include "include/gpu/ganesh/SkImageGanesh.h"
#include "include/gpu/ganesh/GrBackendSurface.h"
#include "include/gpu/ganesh/GrDirectContext.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"
#include "include/gpu/ganesh/gl/GrGLAssembleInterface.h"
#include "include/gpu/ganesh/gl/GrGLBackendSurface.h"
#include "include/gpu/ganesh/gl/GrGLDirectContext.h"
#include "include/gpu/ganesh/gl/GrGLInterface.h"
#include "include/ports/SkFontMgr_fontconfig.h"
#include "include/ports/SkFontScanner_FreeType.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <sstream>
#include <string>

#ifndef MYSHELL_PROTOCOLS_DIR
#define MYSHELL_PROTOCOLS_DIR "protocols"
#endif

namespace {

constexpr uint32_t kKeyF5 = 0xffc2;

std::string jsonEscape(std::string_view s) {
    std::string o;
    for (char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\t': o += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                o += b;
            } else {
                o += c;
            }
        }
    }
    return o;
}

// zmyshell_layer_shadow_manager_v1 requests, in XML order.
enum LayerShadowRequest : uint32_t { kDestroy = 0, kSetShape, kUnsetShape, kSetBlur, kSetRaiseProgress, kSetElevation };

}  // namespace

class Starter : public myshell::Plugin {
public:
    Starter(const ms_host *h, std::string_view stash) : Plugin(h) {
        restore(stash);
        ++reloads_;
        const char *path = std::getenv("MYSHELL_WM_SOCKET");
        socket_ = host.listen(path && *path ? path : "myshell-wm.sock");
        layerShadow_ = host.global(MYSHELL_PROTOCOLS_DIR "/myshell-layer-shadow-v1.xml", "zmyshell_layer_shadow_manager_v1", 4);
        host.info("starter plugin up (load #" + std::to_string(reloads_) + ")");
        // A canvas outlives the reload (the core keeps it); its timer doesn't.
        if (canvas_) canvasTimer_ = host.timerStart(16, true);
    }

    // ---- surviving a reload -----------------------------------------
    // Everything the compositor owns comes back by itself (connections with
    // their tags, protocol objects, the world). Only our own state needs
    // carrying: here, the reload count and the layer styles we built up.
    // The format is ours to pick; one record per line, tab-separated.
    void onUnload() override {
#ifdef MYSHELL_HAVE_SKIA
        // GPU state goes with the GL context current (the core keeps the
        // canvas's texture; the next version paints it again).
        if (gr_) {
            host.glMakeCurrent();
            surface_.reset();
            picture_.reset();
            gr_->releaseResourcesAndAbandonContext();
            gr_.reset();
        }
#endif
        std::ostringstream o;
        o << "reloads\t" << reloads_ << '\n';
        for (auto &[ns, st] : styles_) o << "style\t" << ns << '\t' << st.radius << '\t' << st.level << '\t' << st.blur << '\n';
        if (canvas_) o << "canvas\t" << canvas_ << '\t' << barX_ << '\t' << barStep_ << '\n';
        host.stash(o.str());
    }

    void restore(std::string_view stash) {
        std::istringstream in{std::string(stash)};
        std::string line;
        while (std::getline(in, line)) {
            std::istringstream f(line);
            std::string kind, ns, radius, level, blur;
            std::getline(f, kind, '\t');
            if (kind == "reloads") {
                f >> reloads_;
            } else if (kind == "canvas") {
                f >> canvas_ >> barX_ >> barStep_;
            } else if (kind == "style" && std::getline(f, ns, '\t') && std::getline(f, radius, '\t') &&
                       std::getline(f, level, '\t') && std::getline(f, blur)) {
                ms_layer_style st{};
                st.radius = std::stof(radius);
                st.level = std::stof(level);
                st.blur = static_cast<uint32_t>(std::stoul(blur));
                st.rim = 1;
                styles_[ns] = st;
            }
        }
    }

    // ---- the world --------------------------------------------------
    void onWindow(uint32_t what, const myshell::Window &w) override {
        if (what == MS_ADDED) host.debug("window " + std::to_string(w.id) + " " + w.appId + ": " + w.title);
        windowsChanged();
    }
    void onWorkspaces(const ms_workspaces &) override { windowsChanged(); }

    // ---- keys ---------------------------------------------------------
    bool onKey(uint32_t sym, uint32_t mods) override {
        if (sym == kKeyF5 && (mods & MS_MOD_MAIN)) {
            host.requestReload();
            return true;
        }
        return false;
    }

    // ---- the shell's socket ---------------------------------------------
    void onSocketOpen(ms_handle, ms_handle conn, uint32_t pid, std::string_view tag) override {
        conns_.insert(conn);
        host.debug("socket " + std::to_string(conn) + " from pid " + std::to_string(pid) + (tag.empty() ? "" : " (" + std::string(tag) + ")"));
    }
    void onSocketClosed(ms_handle conn) override { conns_.erase(conn); }

    void onSocketLine(ms_handle conn, std::string_view line) override {
        std::istringstream in{std::string(line)};
        std::string cmd;
        in >> cmd;
        if (cmd == "HELLO") {
            // HELLO <role> <pid>: kept on the connection, so it's known again after a reload.
            std::string role, pid;
            in >> role >> pid;
            host.setSocketTag(conn, role + " " + pid);
        } else if (cmd == "GET_WINDOWS" || cmd == "LIST_WINDOWS" || cmd == "LIST") {
            host.sendLine(conn, windowsJson());
        } else if (cmd == "ACTIVATE_WORKSPACE" || cmd == "JUMP_WORKSPACE") {
            uint32_t ws = 0;
            in >> ws;
            host.activateWorkspace(ws);
        } else if (cmd == "FOCUS_WINDOW" || cmd == "RESTORE_WINDOW") {
            uint64_t id = 0;
            in >> id;
            host.activate(id);
        } else if (cmd == "CLOSE_WINDOW") {
            uint64_t id = 0;
            in >> id;
            host.close(id);
        } else if (cmd == "MINIMIZE_WINDOW") {
            uint64_t id = 0;
            in >> id;
            host.setMinimized(id, true);
        } else if (cmd == "MAXIMIZE_WINDOW") {
            uint64_t id = 0;
            in >> id;
            auto it = world.windows.find(id);
            host.setMaximized(id, it == world.windows.end() || !it->second.maximized());
        } else if (cmd == "MOVE_WINDOW_TO_WORKSPACE") {
            uint64_t id = 0;
            uint32_t ws = 0;
            in >> id >> ws;
            host.moveToWorkspace(id, ws);
        } else if (cmd == "TOGGLE_OVERVIEW") {
            host.setOverview(!world.workspaces.overview);
        } else if (cmd == "SET_DOCK_WIDTH") {
            int w = 0;
            in >> w;
            host.reserveArea(0, w, 0, 0);
        } else {
            host.debug("socket: unhandled " + std::string(line));
        }
    }

    // ---- a custom protocol ---------------------------------------------
    void onProtoObject(ms_handle obj, std::string_view iface, uint32_t version, ms_handle, std::string_view) override {
        host.debug("protocol object " + std::to_string(obj) + ": " + std::string(iface) + " v" + std::to_string(version));
    }

    void onProtoRequest(ms_handle, uint32_t opcode, const myshell::Args &a) override {
        if (opcode == kDestroy || opcode > kSetElevation) return;
        // Every other request names its target by layer-shell namespace.
        std::string ns(a.s(0));
        ms_layer_style &st = styles_[ns];
        st.rim = 1;
        switch (opcode) {
        case kSetShape:  // scope, x, y, w, h, radius, alpha
            st.radius = static_cast<float>(a.u(5));
            if (st.level <= 0) st.level = 1.0f;
            break;
        case kUnsetShape:
            styles_.erase(ns);
            host.clearLayerStyle(ns);
            return;
        case kSetBlur:
            st.blur = a.u(1) != 0;
            break;
        case kSetElevation:
            st.level = a.u(1) / 1000.0f;
            break;
        default:
            return;
        }
        host.layerStyle(ns, st);
    }

    // ---- `myshell-preview msg plugin ...` --------------------------------
    std::string onCommand(std::string_view cmd) override {
        if (cmd == "ping") return "pong (load #" + std::to_string(reloads_) + ")";
        if (cmd == "windows") return windowsJson();
        if (cmd == "layers") {
            std::string o;
            for (auto &[h, l] : world.layers)
                o += std::to_string(h) + " " + l.nameSpace + " layer " + std::to_string(l.layer) + " at " + std::to_string(l.rect.x) +
                     "," + std::to_string(l.rect.y) + " " + std::to_string(l.rect.w) + "x" + std::to_string(l.rect.h) + "\n";
            return o.empty() ? "no layer surfaces" : o;
        }
        if (cmd == "styles") {
            std::string o;
            for (auto &[ns, st] : styles_)
                o += ns + ": radius " + std::to_string(st.radius) + " level " + std::to_string(st.level) + " blur " +
                     std::to_string(st.blur) + "\n";
            return o.empty() ? "no layer styles" : o;
        }
        // A role is only item properties: a PiP is a window fixed to the
        // screen, out of the tiling, in a corner, at height 1.5 (between
        // windows and popouts). Its shadow on the windows below comes from
        // that height alone.
        if (cmd.rfind("pip ", 0) == 0) {
            auto it = world.windows.find(std::strtoull(std::string(cmd.substr(4)).c_str(), nullptr, 10));
            if (it == world.windows.end()) return "no such window";
            const ms_rect u = world.output.usable;
            const int w = 480, h = 270, m = 24;
            bool ok = host.item(it->second.surface, myshell::Item()
                                                        .screen()
                                                        .rect(u.x + u.w - w - m, u.y + u.h - h - m, w, h)
                                                        .z(1.5f)
                                                        .material(MS_MATERIAL_NONE)
                                                        .curve(MS_CURVE_WINDOW_MORPH));
            return ok ? "pip on" : "not an item";
        }
        if (cmd.rfind("unpip ", 0) == 0) {
            auto it = world.windows.find(std::strtoull(std::string(cmd.substr(6)).c_str(), nullptr, 10));
            if (it == world.windows.end()) return "no such window";
            host.item(it->second.surface, myshell::Item().reset(MS_ITEM_SPACE | MS_ITEM_RECT | MS_ITEM_Z | MS_ITEM_MATERIAL));
            return "pip off";
        }
        // The light: degrees from straight above, clockwise, and the
        // penumbra spread. Shadows swing away from it, the lit rim edge
        // turns toward it (a light sensor would call this).
        if (cmd.rfind("light ", 0) == 0) {
            float deg = 0.f, spread = 1.f;
            std::sscanf(std::string(cmd.substr(6)).c_str(), "%f %f", &deg, &spread);
            const float rad = deg * 3.14159265f / 180.f;
            ms_light_params l{};
            l.to_light_x = std::sin(rad);
            l.to_light_y = -std::cos(rad);
            l.spread = spread;
            host.lightParams(l);
            return "light at " + std::to_string(deg) + " deg, spread " + std::to_string(spread);
        }
        // A canvas: the plugin's own drawing on the GPU (here plain GL
        // clears, a Skia plugin draws the same way). A bar sweeps across it
        // and only the strips it leaves and enters are repainted.
        if (cmd == "canvas" || cmd.rfind("canvas ", 0) == 0) {
            if (canvas_) {
                host.timerCancel(canvasTimer_);
                host.nodeDestroy(canvas_);
                canvas_ = 0;
                return "canvas off";
            }
            if (!host.canCanvas()) return "this core has no canvases";
            // `canvas compose`: the canvas drawn whole by the plugin, what is under it
            // included (a blurred, tinted, rounded card with the bar and a line on it).
            if (cmd == "canvas compose") {
                if (!host.canCanvasCompose()) return "this core has no compose canvases";
                canvas_ = host.nodeCreate(MS_NODE_CANVAS);
                host.nodeSet(canvas_, myshell::Node().screen().rect(60, 80, kCanvasW, kCanvasH).z(1.2f).instant());
                const double scale = world.output.scale > 0 ? world.output.scale : 1.0;
                const int32_t w = int32_t(kCanvasW * scale), h = int32_t(kCanvasH * scale);
                host.canvasSize(canvas_, w, h, false);
                host.canvasBackdrop(canvas_, ms_rect{0, 0, w, h}, 64);
                barX_ = 0;
                canvasTimer_ = host.timerStart(16, true);
                return "compose canvas " + std::to_string(canvas_) + " on";
            }
            const float radius = cmd.size() > 7 ? std::strtof(std::string(cmd.substr(7)).c_str(), nullptr) : 0.f;
            canvas_ = host.nodeCreate(MS_NODE_CANVAS);
            host.nodeSet(canvas_, myshell::Node().screen().rect(60, 80, kCanvasW, kCanvasH).z(1.2f).radius(radius).shadow(true).instant());
            const double scale = world.output.scale > 0 ? world.output.scale : 1.0;
            host.canvasSize(canvas_, int32_t(kCanvasW * scale), int32_t(kCanvasH * scale), radius <= 0.f);
            barX_ = 0;
            canvasTimer_ = host.timerStart(16, true);
            return "canvas " + std::to_string(canvas_) + " on";
        }
        return "starter: ping | windows | layers | styles | pip <id> | unpip <id> | light <deg> [spread] | canvas [radius|compose]";
    }

    void onTimer(ms_handle t) override {
        if (t != canvasTimer_ || !canvas_) return;
        // The strip the bar leaves and the one it enters.
        host.canvasDamage(canvas_, ms_rect{barX_, 0, kBar, texH_});
        barX_ += barStep_;
        if (barX_ < 0 || barX_ + kBar > texW_) {
            barStep_ = -barStep_;
            barX_ += 2 * barStep_;
        }
        host.canvasDamage(canvas_, ms_rect{barX_, 0, kBar, texH_});
    }

    void onCanvasPaint(ms_handle node, const ms_canvas_target &t) override {
        if (node != canvas_) return;
        texW_ = t.width;
        texH_ = t.height;
#ifdef MYSHELL_HAVE_SKIA
        if (t.reserved & MS_CANVAS_RECORD) {
            skiaRecord(t);
            return;
        }
        if (skiaPaint(t)) return;
#endif
        if (!gl_.clear) {
            gl_.clearColor = reinterpret_cast<void (*)(float, float, float, float)>(host.glProc("glClearColor"));
            gl_.clear = reinterpret_cast<void (*)(uint32_t)>(host.glProc("glClear"));
            gl_.enable = reinterpret_cast<void (*)(uint32_t)>(host.glProc("glEnable"));
            gl_.scissor = reinterpret_cast<void (*)(int, int, int, int)>(host.glProc("glScissor"));
            if (!gl_.clearColor || !gl_.clear || !gl_.enable || !gl_.scissor) {
                gl_ = {};
                return;
            }
        }
        constexpr uint32_t kColorBufferBit = 0x4000, kScissorTest = 0x0C11;
        gl_.enable(kScissorTest);
        // Row 0 is the top: a blue top half over a grey bottom one shows
        // the orientation; the bar is orange.
        auto fill = [&](const ms_rect &d, ms_rect part, float r, float g, float b) {
            const int x0 = std::max(d.x, part.x), y0 = std::max(d.y, part.y);
            const int x1 = std::min(d.x + d.w, part.x + part.w), y1 = std::min(d.y + d.h, part.y + part.h);
            if (x1 <= x0 || y1 <= y0) return;
            gl_.scissor(x0, y0, x1 - x0, y1 - y0);
            gl_.clearColor(r, g, b, 1.f);
            gl_.clear(kColorBufferBit);
        };
        for (uint32_t i = 0; i < t.ndamage; ++i) {
            const ms_rect &d = t.damage[i];
            fill(d, {0, 0, t.width, t.height / 2}, 0.20f, 0.40f, 0.90f);
            fill(d, {0, t.height / 2, t.width, t.height - t.height / 2}, 0.25f, 0.25f, 0.28f);
            fill(d, {barX_, 0, kBar, t.height}, 0.95f, 0.55f, 0.15f);
        }
        painted_ += t.ndamage;
    }

#ifdef MYSHELL_HAVE_SKIA
    // A compose canvas, drawn while the core builds the frame: no host call from here.
    bool onCanvasCompose(ms_handle node, const ms_canvas_target &t, const ms_canvas_backdrop &b) override {
        if (node != canvas_ || !gr_ || !picture_) return false;
        gr_->resetContext();
        if (!skiaSurface(t)) return false;
        SkCanvas *c = surface_->getCanvas();
        const SkRect card = SkRect::MakeWH(t.width, t.height);
        const SkRRect outline = SkRRect::MakeRectXY(card.makeInset(1, 1), 28, 28);
        // What is under the canvas: the core's texture, borrowed.
        sk_sp<SkImage> under;
        if (b.texture.texture) {
            GrGLTextureInfo info{0x0DE1 /* GL_TEXTURE_2D */, b.texture.texture, b.texture.format};
            auto tex = GrBackendTextures::MakeGL(b.texture.width, b.texture.height, skgpu::Mipmapped::kNo, info);
            under = SkImages::BorrowTextureFrom(gr_.get(), tex, kTopLeft_GrSurfaceOrigin, kRGBA_8888_SkColorType, kPremul_SkAlphaType, nullptr);
        }
        for (uint32_t i = 0; i < t.ndamage; ++i) {
            const ms_rect &d = t.damage[i];
            c->save();
            c->clipRect(SkRect::MakeXYWH(d.x, d.y, d.w, d.h));
            c->clear(SK_ColorTRANSPARENT);
            c->clipRRect(outline, true);
            if (under) {
                SkPaint blur;
                blur.setImageFilter(SkImageFilters::Blur(18, 18, SkTileMode::kClamp, nullptr));
                c->drawImageRect(under, SkRect::MakeWH(b.used_w, b.used_h), SkRect::MakeXYWH(b.rect.x, b.rect.y, b.rect.w, b.rect.h),
                                 SkSamplingOptions(SkFilterMode::kLinear), &blur, SkCanvas::kStrict_SrcRectConstraint);
            }
            c->drawColor(SkColor4f{1, 1, 1, 0.18f});
            c->drawPicture(picture_);
            SkPaint rim;
            rim.setStyle(SkPaint::kStroke_Style);
            rim.setStrokeWidth(1.5f);
            rim.setAntiAlias(true);
            rim.setColor4f({1, 1, 1, 0.5f});
            c->drawRRect(outline, rim);
            c->restore();
        }
        gr_->flushAndSubmit(surface_.get());
        ++composed_;
        return true;
    }
#endif

private:
#ifdef MYSHELL_HAVE_SKIA
    bool skiaUp() {
        if (gr_) return true;
        auto iface = GrGLMakeAssembledInterface(this, [](void *self, const char *name) -> GrGLFuncPtr {
            return reinterpret_cast<GrGLFuncPtr>(static_cast<Starter *>(self)->host.glProc(name));
        });
        if (!iface) return false;
        gr_ = GrDirectContexts::MakeGL(iface);
        if (!gr_) return false;
        if (!fonts_) fonts_ = SkFontMgr_New_FontConfig(nullptr, SkFontScanner_Make_FreeType());
        // Once: a fontconfig match costs milliseconds.
        if (fonts_ && !typeface_) typeface_ = fonts_->legacyMakeTypeface(nullptr, SkFontStyle::Bold());
        host.info("canvas: Skia GL context up");
        return true;
    }

    bool skiaSurface(const ms_canvas_target &t) {
        if (!surface_ || t.fresh || surfaceFbo_ != t.fbo) {
            GrGLFramebufferInfo fb{t.fbo, t.format};
            auto rt = GrBackendRenderTargets::MakeGL(t.width, t.height, 0, 0, fb);
            surface_ = SkSurfaces::WrapBackendRenderTarget(gr_.get(), rt, kTopLeft_GrSurfaceOrigin, kRGBA_8888_SkColorType,
                                                           nullptr, nullptr);
            surfaceFbo_ = t.fbo;
        }
        return surface_ != nullptr;
    }

    // A compose canvas before the frame: what to draw, kept as Skia's draw list (its R-tree
    // skips what a damage clip leaves out). Nothing is drawn here.
    void skiaRecord(const ms_canvas_target &t) {
        if (!skiaUp()) return;  // the GL interface comes from the host: now, not in compose
        SkPictureRecorder rec;
        SkRTreeFactory bbh;
        const float w = t.width, h = t.height;
        SkCanvas *c = rec.beginRecording(SkRect::MakeWH(w, h), &bbh);
        SkPaint text;
        text.setColor(SK_ColorWHITE);
        text.setAntiAlias(true);
        SkFont font(typeface_, h * 0.11f);
        c->drawString("Skia compose canvas", w * 0.08f, h * 0.30f, font, text);
        SkPaint bar;
        bar.setColor4f({0.95f, 0.55f, 0.15f, 0.9f});
        bar.setAntiAlias(true);
        c->drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(barX_ + 2, h * 0.5f, kBar - 4, h * 0.4f), 8, 8), bar);
        picture_ = rec.finishRecordingAsPicture();
    }

    // The same picture through Skia: a gradient top half over a grey
    // bottom, a line of text, the bar as a rounded orange rect. Each damage
    // rect is a clip: Skia draws only inside it.
    bool skiaPaint(const ms_canvas_target &t) {
        if (!skiaUp()) return false;
        // The core touched GL since our last paint.
        gr_->resetContext();
        if (!skiaSurface(t)) return false;
        SkCanvas *c = surface_->getCanvas();
        const float w = t.width, h = t.height;
        for (uint32_t i = 0; i < t.ndamage; ++i) {
            const ms_rect &d = t.damage[i];
            c->save();
            c->clipRect(SkRect::MakeXYWH(d.x, d.y, d.w, d.h));
            const SkPoint pts[2] = {{0, 0}, {w, 0}};
            const SkColor4f cols[2] = {{0.20f, 0.40f, 0.90f, 1}, {0.55f, 0.30f, 0.85f, 1}};
            SkPaint top;
            top.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, SkTileMode::kClamp), {})));
            c->drawRect(SkRect::MakeWH(w, h / 2), top);
            SkPaint bottom;
            bottom.setColor4f({0.25f, 0.25f, 0.28f, 1});
            c->drawRect(SkRect::MakeXYWH(0, h / 2, w, h - h / 2), bottom);
            SkPaint text;
            text.setColor(SK_ColorWHITE);
            text.setAntiAlias(true);
            SkFont font(typeface_, h * 0.11f);
            c->drawString("Skia m157 canvas", w * 0.05f, h * 0.30f, font, text);
            SkPaint bar;
            bar.setColor4f({0.95f, 0.55f, 0.15f, 1});
            bar.setAntiAlias(true);
            c->drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(barX_ + 2, 4, kBar - 4, h - 8), 8, 8), bar);
            c->restore();
        }
        gr_->flushAndSubmit(surface_.get());
        return true;
    }

    sk_sp<GrDirectContext> gr_;
    sk_sp<SkSurface> surface_;
    uint32_t surfaceFbo_ = 0;
    sk_sp<SkFontMgr> fonts_;
    sk_sp<SkTypeface> typeface_;
    sk_sp<SkPicture> picture_;
    uint64_t composed_ = 0;
#endif

    void windowsChanged() {
        for (ms_handle c : conns_) host.send(c, "EVENT:WINDOWS_CHANGED\n");
    }

    // The original's GET_WINDOWS reply (compositor/src/ipc/ipc_server.cpp).
    std::string windowsJson() const {
        const ms_rect u = world.output.usable;
        std::ostringstream j;
        auto win = [&](const myshell::Window &w) {
            j << "{\"id\":" << w.id << ",\"title\":\"" << jsonEscape(w.title) << "\",\"app_id\":\"" << jsonEscape(w.appId)
              << "\",\"focused\":" << (w.focused() ? "true" : "false") << ",\"x\":" << w.rect.x << ",\"y\":" << w.rect.y
              << ",\"width\":" << w.rect.w << ",\"height\":" << w.rect.h << ",\"maximized\":" << (w.maximized() ? "true" : "false")
              << ",\"fullscreen\":" << (w.fullscreen() ? "true" : "false") << ",\"pid\":" << w.pid
              << ",\"responsive\":true,\"close_pending\":false,\"urgent\":false}";
        };
        j << "{\"usable\":{\"x\":" << u.x << ",\"y\":" << u.y << ",\"width\":" << u.w << ",\"height\":" << u.h << "},";
        j << "\"active\":" << world.workspaces.active << ",\"workspaces\":[";
        for (uint32_t i = 0; i < world.workspaces.count; ++i) {
            if (i) j << ',';
            j << "{\"id\":" << i << ",\"uid\":" << i << ",\"box\":{\"x\":" << u.x << ",\"y\":" << u.y << ",\"width\":" << u.w
              << ",\"height\":" << u.h << "},\"windows\":[";
            bool first = true;
            for (auto &[id, w] : world.windows) {
                if (!w.mapped() || w.workspace != i || w.minimized()) continue;
                if (!first) j << ',';
                first = false;
                win(w);
            }
            j << "]}";
        }
        j << "],\"minimized\":[";
        bool first = true;
        for (auto &[id, w] : world.windows) {
            if (!w.mapped() || !w.minimized()) continue;
            if (!first) j << ',';
            first = false;
            win(w);
        }
        j << "],\"pip\":[]}";
        return j.str();
    }

    int reloads_ = 0;
    // The canvas demo (`msg plugin canvas`).
    static constexpr int32_t kCanvasW = 400, kCanvasH = 260, kBar = 40;
    ms_handle canvas_ = 0, canvasTimer_ = 0;
    int32_t barX_ = 0, barStep_ = 6, texW_ = kCanvasW, texH_ = kCanvasH;
    uint64_t painted_ = 0;
    struct {
        void (*clearColor)(float, float, float, float) = nullptr;
        void (*clear)(uint32_t) = nullptr;
        void (*enable)(uint32_t) = nullptr;
        void (*scissor)(int, int, int, int) = nullptr;
    } gl_;
    ms_handle socket_ = 0;
    ms_handle layerShadow_ = 0;
    std::set<ms_handle> conns_;
    std::map<std::string, ms_layer_style> styles_;
};

MYSHELL_PLUGIN(Starter)
