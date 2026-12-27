// The plugin's Skia (docs/canvas.md): one GrDirectContext on the core's GL
// context, a surface per canvas, and the fonts the shell's UI draws with
// (the UI family from the theme, Material Symbols Rounded for icons, as
// the QML's Theme.iconFont), all made once: a fontconfig match or a
// HarfBuzz shape costs milliseconds, a paint must not.
//
// Fonts come up on first use (no GL needed: layout measures text); the GPU
// context in the first canvas_paint (the GL context is current there); freed
// in the destructor, which must run with the context current (unload:
// host.glMakeCurrent() first).
//
// Outside the core (tools/settings, a Wayland client with its own EGL
// context) it is made from a GpuEnv instead of the Host, and draws into
// any fbo through the begin() that takes it.
#pragma once

#include "stillwater/plugin.h"  // the canvas target and its rects; the C++ Host only by name: apps have none

#include "include/core/SkFont.h"
#include "include/core/SkImage.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkRefCnt.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTextBlob.h"
#include "include/core/SkTypeface.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

class GrDirectContext;
class SkCanvas;
class SkPictureRecorder;
class SkShaper;
class SkUnicode;

namespace stillwater {
class Host;
}

namespace stillwater::ui {

// A cache in two generations: entries live in `hot`; when it fills, it becomes `cold` and a fresh
// `hot` starts; a hit in `cold` moves back. What a frame uses keeps surviving (a list a little over
// the cap no longer loses everything at once, as a cleared map did), what it stopped using goes
// after two turns.
template <class K, class V>
struct GenCache {
    explicit GenCache(size_t cap) : cap(cap) {}
    const V *find(const K &k) {
        if (auto it = hot.find(k); it != hot.end()) return &it->second;
        if (auto it = cold.find(k); it != cold.end()) {
            V v = std::move(it->second);
            cold.erase(it);
            return &put(k, std::move(v));
        }
        return nullptr;
    }
    V &put(const K &k, V v) {
        if (hot.size() >= cap) {
            cold = std::move(hot);
            hot.clear();
        }
        return hot.insert_or_assign(k, std::move(v)).first->second;
    }
    void clear() {
        hot.clear();
        cold.clear();
    }
    size_t cap;
    std::map<K, V> hot, cold;
};

class RasterThread;

// What Gpu needs from whoever owns the GL context: its functions, and a log
// (levels as Host::log: 0 error, 1 warning, 2 info).
struct GpuEnv {
    std::function<void *(const char *)> glProc;
    std::function<void(int level, const std::string &)> log;
};

class Gpu {
public:
    explicit Gpu(const Host &host);
    explicit Gpu(GpuEnv env);
    ~Gpu();
    Gpu(const Gpu &) = delete;
    Gpu &operator=(const Gpu &) = delete;

    // A surface over the target's fbo, Skia's GL state reset (the core
    // drew since); nullptr if Skia can't come up. end() submits.
    SkSurface *begin(ms_handle node, const ms_canvas_target &t);
    // The same over any fbo (`format`: its GL internal format, GL_RGBA8),
    // kept under `key`; wrapped again when `fresh` or the fbo changed.
    // `bottomUp`: row 0 is the bottom (a window's default framebuffer, 0).
    SkSurface *begin(uint64_t key, uint32_t fbo, int width, int height, bool fresh) {
        return begin(key, fbo, 0x8058, width, height, fresh, fbo == 0);
    }
    SkSurface *begin(uint64_t key, uint32_t fbo, uint32_t format, int width, int height, bool fresh, bool bottomUp = false);
    void end(SkSurface *surface);
    void forget(ms_handle node) { surfaces_.erase(node); }

    // A canvas's paint (canvas_paint): the canvas to draw on, nullptr if Skia can't. An async
    // target (MS_CANVAS_ASYNC) gets a recording canvas: endPaint() hands the recorded frame to
    // the raster thread, which draws it into the target's texture on its own GL context and
    // tells the core (canvas_ready). Any other target is drawn in place as begin()/end() did;
    // such a canvas is then made async for its next paint (docs/canvas.md, "Async canvases"),
    // unless keepInPlace(node) said not to. One paint at a time.
    SkCanvas *beginPaint(ms_handle node, const ms_canvas_target &t);
    void endPaint();
    // Painted on the compositor's thread always: it samples core textures while painting (a
    // carried window's picture), which a recorded frame can't carry to another context.
    void keepInPlace(ms_handle node);
    // The raster thread's handoff (an eventfd): true when `watch` was it.
    bool fdReady(ms_handle watch);

    // beginPaint()/endPaint() as a scope: endPaint() runs at done() or when it goes, so an early
    // return can't leave an async paint out (the core would never ask that canvas again).
    class Painting {
    public:
        Painting(Gpu &gpu, ms_handle node, const ms_canvas_target &t) : gpu_(gpu), canvas_(gpu.beginPaint(node, t)) {}
        ~Painting() { done(); }
        Painting(const Painting &) = delete;
        Painting &operator=(const Painting &) = delete;
        SkCanvas *canvas() const { return canvas_; }
        void done() {
            if (open_) gpu_.endPaint();
            open_ = false;
        }

    private:
        Gpu &gpu_;
        SkCanvas *canvas_;
        bool open_ = true;
    };

    // A core GL texture (GL_TEXTURE_2D, premultiplied RGBA, row 0 the top) as an SkImage: borrowed,
    // no copy; valid for the call that was handed the texture. Needs begin() first (the context).
    // Brings the context up now (the GL context current), so a later begin() needs no host call.
    bool ready() { return up(); }
    sk_sp<SkImage> borrow(uint32_t texture, uint32_t format, int width, int height);
    void resetContext();


    // The UI family (the theme's "font"; fontconfig picks), by weight.
    sk_sp<SkTypeface> ui(int weight);
    void setUiFamily(const std::string &family);
    // Material Symbols Rounded at a FILL and wght (variable axes).
    sk_sp<SkTypeface> icons(float fill, float weight);
    // An icon by its ligature name ("home", "apps"), shaped once per font. A name the font
    // doesn't have gives "broken_image".
    sk_sp<SkTextBlob> icon(const std::string &name, const SkFont &font);
    bool hasIcon(const std::string &name, const SkFont &font);
    bool hasIcons() { fontsUp(); iconsUp(); return iconBase_ != nullptr; }

    // Text shaped with full HarfBuzz fallback across system fonts (Noto CJK, Arabic, etc.).
    struct ShapedText {
        sk_sp<SkTextBlob> blob;
        float advance = 0.0f;
    };
    ShapedText shapeText(const std::string &text, const SkFont &font);
    // A family by name at a style (fontconfig's nearest; the UI family for ""), cached.
    sk_sp<SkTypeface> face(const std::string &family, const SkFontStyle &style);
    // Whether fontconfig knows this family by name.
    bool hasFamily(const std::string &family);
    // The caret's x after each character (Unicode scalar) of `text` as shapeText shapes it (a
    // ligature's characters share its width evenly). Empty for empty text.
    std::vector<float> caretStops(const std::string &text, const SkFont &font);
    // Text elided to `maxW` (Text.ElideRight), and wrapped to `maxW` in at most `maxLines` lines
    // (the last elided; 0: no limit). Both cached by text, font, width and line count: a list's
    // rows lay out once, not every frame.
    std::string elide(const std::string &s, const SkFont &font, float maxW);
    std::vector<std::string> wrap(const std::string &s, const SkFont &font, float maxW, int maxLines);
    void invalidateTextCache();

private:
    void rebuildFonts();
    void syncI18nCache();
    // The width of `text` from the blob cache, else measured without keeping a blob (the trial
    // strings wrap and elide try would push out the text actually drawn).
    float advance(const std::string &text, const SkFont &font);
    ShapedText shapeRaw(const std::string &text, const SkFont &font);
    std::string elideUncached(const std::string &s, const SkFont &font, float maxW);
    bool up();
    void fontsUp();
    // Loads the icon font; while it is missing, tries again at most every 2 s (an install
    // can put the font in place after the plugin has reloaded).
    void iconsUp();

    bool startRaster();

    GpuEnv env_;
    const Host *host_ = nullptr;  // only when made from the Host (async canvases need it)
    sk_sp<GrDirectContext> gr_;
    std::unique_ptr<RasterThread> raster_;
    bool rasterFailed_ = false;
    std::map<ms_handle, bool> asked_;  // node -> made async (false: keep in place)
    // The paint between beginPaint() and endPaint().
    struct Paint {
        ms_handle node = 0;
        bool async = false;
        SkSurface *surface = nullptr;
        uint32_t texture = 0;
        int width = 0, height = 0;
        bool fresh = false;
        uint64_t waitSync = 0;
        std::vector<ms_rect> damage;
    } paint_;
    std::unique_ptr<SkPictureRecorder> recorder_;
    std::map<ms_handle, std::pair<uint32_t, sk_sp<SkSurface>>> surfaces_;  // node -> (fbo, surface)
    sk_sp<SkFontMgr> fonts_;
    std::string uiFamily_ = "Sans Serif";
    std::map<int, sk_sp<SkTypeface>> ui_;
    sk_sp<SkTypeface> iconBase_;
    int64_t iconTriedMs_ = -1;  // the last failed try (steady clock), -1: never tried
    std::map<std::pair<int, int>, sk_sp<SkTypeface>> iconFaces_;
    std::map<std::tuple<std::string, float, uint32_t>, sk_sp<SkTextBlob>> iconBlobs_;
    GenCache<std::tuple<std::string, float, uint32_t>, ShapedText> textBlobs_{2048};
    // (text, size, face, width in 1/4 px, lines; -1 for an elide) -> lines.
    GenCache<std::tuple<std::string, float, uint32_t, int, int>, std::vector<std::string>> layouts_{2048};
    std::map<std::tuple<std::string, int, int, int>, sk_sp<SkTypeface>> faces_;
    sk_sp<SkUnicode> unicode_;
    std::unique_ptr<SkShaper> shaper_;
    std::vector<std::string> activeFontPaths_;
    uint64_t i18nGen_ = 0;
    bool failed_ = false;
};

}  // namespace stillwater::ui
