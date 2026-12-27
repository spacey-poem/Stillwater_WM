#include "ui/skia_gpu.hpp"

#include "stillwater/plugin.hpp"
#include "ui/draw_util.hpp"
#include "ui/font_fallback.hpp"
#include "util/i18n.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkFontArguments.h"
#include "include/core/SkFontStyle.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkRegion.h"
#include "include/core/SkStream.h"
#include "include/effects/SkImageFilters.h"
#include "include/gpu/ganesh/GrBackendSurface.h"
#include "include/gpu/ganesh/GrDirectContext.h"
#include "include/gpu/ganesh/SkImageGanesh.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"
#include "include/gpu/ganesh/gl/GrGLAssembleInterface.h"
#include "include/gpu/ganesh/gl/GrGLBackendSurface.h"
#include "include/gpu/ganesh/gl/GrGLDirectContext.h"
#include "include/gpu/ganesh/gl/GrGLInterface.h"
#include "include/ports/SkFontMgr_fontconfig.h"
#include "include/ports/SkFontScanner_FreeType.h"
#include "modules/skshaper/include/SkShaper.h"
#include "modules/skshaper/include/SkShaper_harfbuzz.h"
#include "modules/skshaper/include/SkShaper_skunicode.h"
#include "modules/skunicode/include/SkUnicode_icu.h"

#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <utility>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <thread>

namespace stillwater::ui {

namespace {
// Where the shell's icon font is: MYSHELL_ICON_FONT, Stillwater's own copy
// (install.sh installs data/fonts/), then the older telemetry-service SDK and
// MyShell repo copies.
std::string iconFontPath() {
    struct stat st{};
    if (const char *p = std::getenv("MYSHELL_ICON_FONT"); p && *p && stat(p, &st) == 0) return p;
    const char *home = std::getenv("HOME");
    const std::string candidates[] = {
        "/usr/local/share/stillwater-core/fonts/MaterialSymbolsRounded.ttf",
        "/usr/share/stillwater-core/fonts/MaterialSymbolsRounded.ttf",
        "/usr/local/share/telemetry-service/sdk/qml/MyShell/Ui/MaterialSymbolsRounded.ttf",
        "/usr/share/telemetry-service/sdk/qml/MyShell/Ui/MaterialSymbolsRounded.ttf",
        std::string(home ? home : "") + "/Workspace/qtwayland_compositor/sdk/qml/MyShell/Ui/MaterialSymbolsRounded.ttf",
    };
    for (const std::string &c : candidates)
        if (stat(c.c_str(), &st) == 0) return c;
    return "";
}
}  // namespace

// The raster thread (docs/canvas.md, "Async canvases"): its own GL context (gl_worker_context,
// sharing textures and syncs with the core's) and its own GrDirectContext. The compositor
// thread records a canvas's frame (an SkPicture: immutable, safe to hand over); this thread
// waits on the core's last use of the target texture (glWaitSync, on the GPU), draws the
// picture into it, flushes, fences, and hands the fence back through an eventfd: the
// compositor thread then calls canvas_ready(). In C terms: a worker thread with a job queue
// under a mutex and a done list written back through an eventfd.
class RasterThread {
public:
    struct Job {
        ms_handle node;
        uint32_t texture;
        int width, height;
        uint64_t waitSync;
        std::vector<ms_rect> damage;
        sk_sp<SkPicture> picture;
    };
    struct Done {
        ms_handle node;
        uint32_t texture;
        uint64_t sync;
    };

    // Made on the compositor thread, with the core's GL context current (the GL interface is
    // assembled here: it reads the GL version and extensions).
    static std::unique_ptr<RasterThread> start(const Host &host, const GpuEnv &env) {
        auto r = std::unique_ptr<RasterThread>(new RasterThread(host));
        if (!host.glMakeCurrent()) return nullptr;
        r->iface_ = GrGLMakeAssembledInterface(const_cast<GpuEnv *>(&env), [](void *e, const char *name) -> GrGLFuncPtr {
            return reinterpret_cast<GrGLFuncPtr>(static_cast<const GpuEnv *>(e)->glProc(name));
        });
        r->fenceSync_ = reinterpret_cast<FenceSync>(env.glProc("glFenceSync"));
        r->waitSync_ = reinterpret_cast<WaitSync>(env.glProc("glWaitSync"));
        r->flush_ = reinterpret_cast<Flush>(env.glProc("glFlush"));
        if (!r->iface_ || !r->fenceSync_ || !r->waitSync_ || !r->flush_) return nullptr;
        r->glctx_ = host.glWorkerContext();
        if (!r->glctx_) return nullptr;
        r->efd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (r->efd_ < 0) return nullptr;
        r->watch_ = host.fdWatch(r->efd_, 1);
        if (!r->watch_) return nullptr;
        r->thread_ = std::thread([p = r.get()] { p->run(); });
        return r;
    }

    ~RasterThread() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_one();
        if (thread_.joinable()) thread_.join();
        if (watch_) host_.fdUnwatch(watch_);
        if (efd_ >= 0) close(efd_);
        if (glctx_) host_.glWorkerDestroy(glctx_);
    }

    bool up() const { return !failed_.load(); }
    ms_handle watch() const { return watch_; }

    void push(Job job) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            jobs_.push_back(std::move(job));
        }
        cv_.notify_one();
    }

    // Compositor thread: the paints done since the last call.
    std::vector<Done> drain() {
        uint64_t n;
        while (read(efd_, &n, sizeof n) > 0) {
        }
        std::lock_guard<std::mutex> lk(mu_);
        return std::exchange(done_, {});
    }

private:
    using FenceSync = void *(*)(uint32_t, uint32_t);
    using WaitSync = void (*)(void *, uint32_t, uint64_t);
    using Flush = void (*)();

    explicit RasterThread(const Host &host) : host_(host) {}

    void run() {
        // gl_worker_bind is the one host function allowed here.
        if (!host_.glWorkerBind(glctx_)) {
            failed_ = true;
            return;
        }
        sk_sp<GrDirectContext> gr = GrDirectContexts::MakeGL(iface_);
        if (!gr) {
            failed_ = true;
            host_.glWorkerBind(0);
            return;
        }
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [&] { return stop_ || !jobs_.empty(); });
                if (stop_) break;
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            // The core's last use of this texture is behind its fence.
            if (job.waitSync) waitSync_(reinterpret_cast<void *>(job.waitSync), 0, ~0ull /* GL_TIMEOUT_IGNORED */);
            // Wrapped anew each time: a texture name the core freed can come back as another
            // texture, which a kept wrapping (its fbo) would not see.
            GrGLTextureInfo info{0x0DE1 /* GL_TEXTURE_2D */, job.texture, 0x8058 /* GL_RGBA8 */};
            auto backend = GrBackendTextures::MakeGL(job.width, job.height, skgpu::Mipmapped::kNo, info);
            sk_sp<SkSurface> surface =
                SkSurfaces::WrapBackendTexture(gr.get(), backend, kTopLeft_GrSurfaceOrigin, 0, kRGBA_8888_SkColorType, nullptr, nullptr);
            uint64_t sync = 0;
            if (surface && job.picture) {
                SkCanvas *c = surface->getCanvas();
                SkRegion clip;
                for (const ms_rect &r : job.damage) clip.op(SkIRect::MakeXYWH(r.x, r.y, r.w, r.h), SkRegion::kUnion_Op);
                c->save();
                if (!clip.isEmpty()) c->clipRegion(clip);
                c->drawPicture(job.picture);
                c->restore();
                gr->flushAndSubmit(surface.get(), GrSyncCpu::kNo);
                sync = reinterpret_cast<uint64_t>(fenceSync_(0x9117 /* GL_SYNC_GPU_COMMANDS_COMPLETE */, 0));
                flush_();
            }
            surface.reset();
            {
                std::lock_guard<std::mutex> lk(mu_);
                done_.push_back({job.node, job.texture, sync});
            }
            const uint64_t one = 1;
            [[maybe_unused]] ssize_t w = write(efd_, &one, sizeof one);
        }
        gr->releaseResourcesAndAbandonContext();
        gr.reset();
        host_.glWorkerBind(0);
    }

    const Host &host_;
    sk_sp<const GrGLInterface> iface_;
    FenceSync fenceSync_ = nullptr;
    WaitSync waitSync_ = nullptr;
    Flush flush_ = nullptr;
    uint64_t glctx_ = 0;
    int efd_ = -1;
    ms_handle watch_ = 0;
    std::thread thread_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    std::vector<Done> done_;
    bool stop_ = false;
    std::atomic<bool> failed_{false};
};

Gpu::Gpu(const Host &host)
    : env_{[h = &host](const char *name) { return h->glProc(name); },
           [h = &host](int level, const std::string &m) {
               if (level <= 0) h->error(m);
               else if (level == 1) h->warn(m);
               else h->info(m);
           }},
      host_(&host) {}

Gpu::Gpu(GpuEnv env) : env_(std::move(env)) {}

Gpu::~Gpu() {
    raster_.reset();  // joins the thread (its own GL context and Skia go with it)
    surfaces_.clear();
    if (gr_) gr_->releaseResourcesAndAbandonContext();
}

bool Gpu::up() {
    if (gr_) return true;
    if (failed_) return false;
    failed_ = true;  // until it works: one try per version
    auto iface = GrGLMakeAssembledInterface(&env_, [](void *e, const char *name) -> GrGLFuncPtr {
        return reinterpret_cast<GrGLFuncPtr>(static_cast<const GpuEnv *>(e)->glProc(name));
    });
    if (!iface) {
        env_.log(0, "skia: no GL interface from the core");
        return false;
    }
    gr_ = GrDirectContexts::MakeGL(iface);
    if (!gr_) {
        env_.log(0, "skia: no GrDirectContext");
        return false;
    }
    failed_ = false;
    env_.log(2, "skia: GL context up");
    return true;
}


// Fonts and the shaper need no GL: layout measures text before any paint.
void Gpu::rebuildFonts() {
    const auto customFonts = stillwater::i18n::activeFonts();
    FcConfig *fc = nullptr;
    if (!customFonts.empty()) {
        fc = FcInitLoadConfigAndFonts();
        if (fc) {
            for (const std::string &path : customFonts) {
                FcConfigAppFontAddFile(fc, reinterpret_cast<const FcChar8 *>(path.c_str()));
            }
        }
    }
    fonts_ = SkFontMgr_New_FontConfig(fc, SkFontScanner_Make_FreeType());
    activeFontPaths_ = customFonts;
    ui_.clear();
    faces_.clear();
    textBlobs_.clear();
    layouts_.clear();
    iconsUp();
    if (!unicode_) unicode_ = SkUnicodes::ICU::Make();
    shaper_ = unicode_ && fonts_ ? SkShapers::HB::ShaperDrivenWrapper(unicode_, fallbackCached(fonts_)) : nullptr;
}

void Gpu::fontsUp() {
    if (fonts_) return;
    rebuildFonts();
    i18nGen_ = stillwater::i18n::catalogGeneration();
}

void Gpu::iconsUp() {
    if (iconBase_ || !fonts_) return;
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
    if (iconTriedMs_ >= 0 && now - iconTriedMs_ < 2000) return;
    const bool first = iconTriedMs_ < 0;
    if (const std::string path = iconFontPath(); !path.empty()) iconBase_ = fonts_->makeFromFile(path.c_str(), 0);
    if (iconBase_) {
        if (!first) env_.log(2, "skia: Material Symbols Rounded found: icons on");
        return;
    }
    iconTriedMs_ = now;
    if (first) env_.log(1, "skia: Material Symbols Rounded not found (MYSHELL_ICON_FONT): no icons until it appears");
}

SkSurface *Gpu::begin(ms_handle node, const ms_canvas_target &t) {
    return begin(node, t.fbo, t.format, int(t.width), int(t.height), t.fresh);
}

SkSurface *Gpu::begin(uint64_t key, uint32_t fbo, uint32_t format, int width, int height, bool fresh, bool bottomUp) {
    if (!up()) return nullptr;
    gr_->resetContext();
    auto &[seen, surface] = surfaces_[key];
    if (!surface || fresh || seen != fbo) {
        GrGLFramebufferInfo info{fbo, format};
        auto rt = GrBackendRenderTargets::MakeGL(width, height, 0, 0, info);
        surface = SkSurfaces::WrapBackendRenderTarget(gr_.get(), rt, bottomUp ? kBottomLeft_GrSurfaceOrigin : kTopLeft_GrSurfaceOrigin,
                                                      kRGBA_8888_SkColorType, nullptr, nullptr);
        seen = fbo;
    }
    return surface.get();
}

void Gpu::end(SkSurface *surface) {
    if (gr_ && surface) gr_->flushAndSubmit(surface);
}

// Async canvases are on unless MYSHELL_ASYNC_CANVAS=0 (to compare, or to rule them out).
static bool asyncWanted() {
    static const bool on = [] {
        const char *v = std::getenv("MYSHELL_ASYNC_CANVAS");
        return !(v && std::string(v) == "0");
    }();
    return on;
}

bool Gpu::startRaster() {
    if (raster_) return raster_->up();
    if (rasterFailed_ || !host_ || !asyncWanted()) return false;
    raster_ = RasterThread::start(*host_, env_);
    if (!raster_) {
        rasterFailed_ = true;
        env_.log(1, "skia: no raster thread (no worker GL context): canvases paint in place");
        return false;
    }
    env_.log(2, "skia: raster thread up: canvases paint off the compositor thread");
    return true;
}

void Gpu::keepInPlace(ms_handle node) {
    auto it = asked_.find(node);
    if (it != asked_.end() && it->second && host_) host_->canvasAsync(node, false);
    asked_[node] = false;
}

SkCanvas *Gpu::beginPaint(ms_handle node, const ms_canvas_target &t) {
    paint_ = Paint{};
    paint_.node = node;
    if ((t.reserved & MS_CANVAS_ASYNC) && raster_ && raster_->up()) {
        surfaces_.erase(node);  // an in-place wrapping of its old fbo
        if (!recorder_) recorder_ = std::make_unique<SkPictureRecorder>();
        paint_.async = true;
        paint_.texture = t.texture;
        paint_.width = int(t.width);
        paint_.height = int(t.height);
        paint_.fresh = t.fresh != 0;
        paint_.waitSync = t.wait_sync;
        paint_.damage.assign(t.damage, t.damage + t.ndamage);
        return recorder_->beginRecording(SkRect::MakeWH(float(t.width), float(t.height)));
    }
    if (t.reserved & MS_CANVAS_ASYNC) {
        // Async but no raster thread (it died): nothing can be drawn here (no fbo). Back in place.
        if (host_) host_->canvasAsync(node, false);
        asked_[node] = false;
        return nullptr;
    }
    // In place; async from the next paint unless kept here (a compose canvas never is).
    if (!(t.reserved & MS_CANVAS_RECORD) && !asked_.count(node) && startRaster()) {
        asked_[node] = host_->canvasAsync(node, true);
    }
    paint_.surface = begin(node, t);
    return paint_.surface ? paint_.surface->getCanvas() : nullptr;
}

void Gpu::endPaint() {
    if (paint_.async) {
        sk_sp<SkPicture> picture = recorder_->finishRecordingAsPicture();
        raster_->push({paint_.node, paint_.texture, paint_.width, paint_.height, paint_.waitSync, std::move(paint_.damage), std::move(picture)});
    } else if (paint_.surface) {
        end(paint_.surface);
    }
    paint_ = Paint{};
}

bool Gpu::fdReady(ms_handle watch) {
    if (!raster_ || !watch || watch != raster_->watch()) return false;
    for (const RasterThread::Done &d : raster_->drain()) host_->canvasReady(d.node, d.texture, d.sync);
    return true;
}

void Gpu::resetContext() {
    if (gr_) gr_->resetContext();
}

sk_sp<SkImage> Gpu::borrow(uint32_t texture, uint32_t format, int width, int height) {
    if (!gr_ || !texture || width <= 0 || height <= 0) return nullptr;
    gr_->resetContext();
    GrGLTextureInfo info{0x0DE1 /* GL_TEXTURE_2D */, texture, format ? format : 0x8058};
    auto backend = GrBackendTextures::MakeGL(width, height, skgpu::Mipmapped::kNo, info);
    return SkImages::BorrowTextureFrom(gr_.get(), backend, kTopLeft_GrSurfaceOrigin, kRGBA_8888_SkColorType, kPremul_SkAlphaType, nullptr);
}

void Gpu::setUiFamily(const std::string &family) {
    if (family.empty() || family == uiFamily_) return;
    uiFamily_ = family;
    ui_.clear();
    textBlobs_.clear();
    layouts_.clear();
}

sk_sp<SkTypeface> Gpu::ui(int weight) {
    fontsUp();
    syncI18nCache();
    auto it = ui_.find(weight);
    if (it != ui_.end()) return it->second;
    sk_sp<SkTypeface> face;
    if (fonts_) {
        const SkFontStyle style(weight, SkFontStyle::kNormal_Width, SkFontStyle::kUpright_Slant);
        face = fonts_->matchFamilyStyle(uiFamily_.c_str(), style);
        if (!face) face = fonts_->legacyMakeTypeface(nullptr, style);
    }
    ui_[weight] = face;
    return face;
}

sk_sp<SkTypeface> Gpu::icons(float fill, float weight) {
    fontsUp();
    iconsUp();
    if (!iconBase_) return nullptr;
    const std::pair<int, int> key{int(std::lround(fill * 100)), int(std::lround(weight))};
    auto it = iconFaces_.find(key);
    if (it != iconFaces_.end()) return it->second;
    const SkFontArguments::VariationPosition::Coordinate coords[] = {
        {SkSetFourByteTag('F', 'I', 'L', 'L'), fill},
        {SkSetFourByteTag('w', 'g', 'h', 't'), weight},
    };
    SkFontArguments args;
    args.setVariationDesignPosition({coords, 2});
    sk_sp<SkTypeface> face = iconBase_->makeClone(args);
    if (!face) face = iconBase_;
    iconFaces_[key] = face;
    return face;
}

namespace {
// Whether `blob` is one glyph the font has: a name it has no ligature for comes out as its letters.
bool oneGlyph(const sk_sp<SkTextBlob> &blob) {
    if (!blob) return false;
    int count = 0;
    SkTextBlob::Iter it(*blob);
    for (SkTextBlob::Iter::Run run; it.next(&run);)
        for (int i = 0; i < run.fGlyphCount; ++i, ++count)
            if (run.fGlyphIndices[i] == 0) return false;
    return count == 1;
}
constexpr const char *kMissingIcon = "broken_image";
}  // namespace

sk_sp<SkTextBlob> Gpu::icon(const std::string &name, const SkFont &font) {
    fontsUp();
    if (!shaper_ || !font.getTypeface()) return nullptr;
    const auto key = std::make_tuple(name, font.getSize(), font.getTypeface()->uniqueID());
    auto it = iconBlobs_.find(key);
    if (it != iconBlobs_.end()) return it->second;
    // The ligature ("home" -> one glyph) is HarfBuzz's.
    SkTextBlobBuilderRunHandler handler(name.c_str(), {0, 0});
    shaper_->shape(name.c_str(), name.size(), font, true, FLT_MAX, &handler);
    sk_sp<SkTextBlob> blob = handler.makeBlob();
    // No such icon: the broken picture, never the name written out over what is beside it.
    if (!name.empty() && !oneGlyph(blob)) blob = name == kMissingIcon ? nullptr : icon(kMissingIcon, font);
    iconBlobs_[key] = blob;
    return blob;
}

bool Gpu::hasIcon(const std::string &name, const SkFont &font) {
    if (name.empty()) return false;
    const sk_sp<SkTextBlob> blob = icon(name, font);
    return blob && (name == kMissingIcon || blob != icon(kMissingIcon, font));
}

namespace {
// The blob keeps the font it was shaped with: an unhinted one (text under an animated scale)
// must not be served the hinted blob of the same string, nor the other way round. Nor one shaped
// without subpixel positions, whose advances are whole pixels.
uint32_t faceKey(const SkFont &font) {
    return (font.getTypeface() ? font.getTypeface()->uniqueID() : 0) ^
           (font.getHinting() == SkFontHinting::kNone ? 0x80000000u : 0u) ^ (font.isSubpixel() ? 0u : 0x40000000u);
}
}  // namespace

void Gpu::invalidateTextCache() {
    textBlobs_.clear();
    layouts_.clear();
    i18nGen_ = stillwater::i18n::catalogGeneration();
}

void Gpu::syncI18nCache() {
    const uint64_t g = stillwater::i18n::catalogGeneration();
    if (i18nGen_ != g) {
        if (stillwater::i18n::activeFonts() != activeFontPaths_) {
            rebuildFonts();
        } else {
            textBlobs_.clear();
            layouts_.clear();
        }
        i18nGen_ = g;
    }
}

Gpu::ShapedText Gpu::shapeText(const std::string &text, const SkFont &font) {
    if (text.empty()) return {};
    fontsUp();
    syncI18nCache();
    if (!shaper_) return {};
    const auto key = std::make_tuple(text, font.getSize(), faceKey(font));
    if (const ShapedText *hit = textBlobs_.find(key)) return *hit;
    return textBlobs_.put(key, shapeRaw(text, font));
}

float Gpu::advance(const std::string &text, const SkFont &font) {
    if (text.empty()) return 0.f;
    fontsUp();
    syncI18nCache();
    if (!shaper_) return 0.f;
    if (const ShapedText *hit = textBlobs_.find(std::make_tuple(text, font.getSize(), faceKey(font)))) return hit->advance;
    return shapeRaw(text, font).advance;
}

Gpu::ShapedText Gpu::shapeRaw(const std::string &text, const SkFont &font) {
    class ShapedTextHandler : public SkShaper::RunHandler {
    public:
        explicit ShapedTextHandler(const char *utf8) : utf8_(utf8) {}

        void beginLine() override { pos_ = {0, 0}; }
        void runInfo(const RunInfo &) override {}
        void commitRunInfo() override {}

        Buffer runBuffer(const RunInfo &info) override {
            int glyphCount = int(info.glyphCount);
            int utf8RangeSize = int(info.utf8Range.size());
            const auto &runBuffer = builder_.allocRunTextPos(info.fFont, glyphCount, utf8RangeSize);
            if (runBuffer.utf8text && utf8_) {
                std::memcpy(runBuffer.utf8text, utf8_ + info.utf8Range.begin(), utf8RangeSize);
            }
            clusters_ = runBuffer.clusters;
            glyphCount_ = glyphCount;
            clusterOffset_ = info.utf8Range.begin();
            return {runBuffer.glyphs, runBuffer.points(), nullptr, runBuffer.clusters, pos_};
        }

        void commitRunBuffer(const RunInfo &info) override {
            if (clusters_) {
                for (int i = 0; i < glyphCount_; ++i) clusters_[i] -= clusterOffset_;
            }
            pos_ += info.fAdvance;
        }

        void commitLine() override {}

        sk_sp<SkTextBlob> makeBlob() { return builder_.make(); }
        float advance() const { return pos_.fX; }

    private:
        const char *utf8_;
        SkTextBlobBuilder builder_;
        SkPoint pos_{0, 0};
        uint32_t *clusters_ = nullptr;
        int glyphCount_ = 0;
        int clusterOffset_ = 0;
    };

    ShapedTextHandler handler(text.c_str());
    const uint8_t bidiLevel = stillwater::i18n::activeRtl() ? 1 : 0;
    if (unicode_) {
        auto fontRuns = SkShaper::MakeFontMgrRunIterator(text.c_str(), text.size(), font, fallbackCached(fonts_));
        auto bidiRuns = SkShapers::unicode::BidiRunIterator(unicode_, text.c_str(), text.size(), bidiLevel);
        auto scriptRuns = SkShapers::HB::ScriptRunIterator(text.c_str(), text.size());
        auto langRuns = SkShaper::MakeStdLanguageRunIterator(text.c_str(), text.size());
        if (fontRuns && bidiRuns && scriptRuns && langRuns) {
            shaper_->shape(text.c_str(), text.size(), *fontRuns, *bidiRuns, *scriptRuns, *langRuns, 1000000.0f, &handler);
            return {handler.makeBlob(), handler.advance()};
        }
    }
    shaper_->shape(text.c_str(), text.size(), font, bidiLevel == 0, 1000000.0f, &handler);

    return {handler.makeBlob(), handler.advance()};
}

sk_sp<SkTypeface> Gpu::face(const std::string &family, const SkFontStyle &style) {
    fontsUp();
    syncI18nCache();
    if (!fonts_) return nullptr;
    const auto key = std::make_tuple(family, style.weight(), style.width(), int(style.slant()));
    if (auto it = faces_.find(key); it != faces_.end()) return it->second;
    sk_sp<SkTypeface> f = fonts_->matchFamilyStyle(family.empty() ? uiFamily_.c_str() : family.c_str(), style);
    if (!f) f = fonts_->matchFamilyStyle(uiFamily_.c_str(), style);
    if (!f) f = fonts_->legacyMakeTypeface(nullptr, style);
    if (faces_.size() > 256) faces_.clear();
    faces_[key] = f;
    return f;
}

bool Gpu::hasFamily(const std::string &family) {
    fontsUp();
    syncI18nCache();
    if (!fonts_ || family.empty()) return false;
    sk_sp<SkFontStyleSet> set = fonts_->matchFamily(family.c_str());
    return set && set->count() > 0;
}

std::vector<float> Gpu::caretStops(const std::string &text, const SkFont &font) {
    std::vector<float> out;
    if (text.empty()) return out;
    fontsUp();
    // Where each character starts (bytes) and how many there are.
    std::vector<size_t> starts;
    for (size_t i = 0; i < text.size(); ++i)
        if ((uint8_t(text[i]) & 0xC0) != 0x80) starts.push_back(i);
    if (!shaper_) {
        for (size_t k = 0; k < starts.size(); ++k) out.push_back(font.getSize() * 0.55f * float(k + 1));
        return out;
    }
    // Each glyph's x and the byte its cluster starts at.
    class Stops : public SkShaper::RunHandler {
    public:
        std::vector<SkGlyphID> glyphs;
        std::vector<SkPoint> pos;
        std::vector<uint32_t> clusters;
        std::vector<std::pair<uint32_t, float>> marks;  // (cluster byte, x)
        SkPoint at{0, 0};
        size_t base = 0;
        uint32_t offset = 0;
        void beginLine() override { at = {0, 0}; }
        void runInfo(const RunInfo &) override {}
        void commitRunInfo() override {}
        Buffer runBuffer(const RunInfo &info) override {
            glyphs.assign(info.glyphCount, 0);
            pos.assign(info.glyphCount, {});
            clusters.assign(info.glyphCount, 0);
            return {glyphs.data(), pos.data(), nullptr, clusters.data(), at};
        }
        void commitRunBuffer(const RunInfo &info) override {
            for (size_t i = 0; i < glyphs.size(); ++i) marks.push_back({clusters[i], pos[i].fX});
            at.fX += info.fAdvance.fX;
        }
        void commitLine() override {}
    } h;
    shaper_->shape(text.c_str(), text.size(), font, true, 1e6f, &h);
    const float total = h.at.fX;
    // Cluster starts, sorted by byte, each at its leftmost glyph.
    std::map<uint32_t, float> cl;
    for (const auto &[c, x] : h.marks) {
        auto it = cl.find(c);
        if (it == cl.end() || x < it->second) cl[c] = x;
    }
    if (cl.empty()) {
        for (size_t k = 0; k < starts.size(); ++k) out.push_back(total * float(k + 1) / float(starts.size()));
        return out;
    }
    // The caret before character k: its cluster's x, shared out across the cluster's characters.
    auto before = [&](size_t byte) -> float {
        auto next = cl.upper_bound(uint32_t(byte));
        auto cur = next == cl.begin() ? next : std::prev(next);
        const uint32_t c0 = cur->first, c1 = next == cl.end() ? uint32_t(text.size()) : next->first;
        const float x0 = cur->second, x1 = next == cl.end() ? total : next->second;
        size_t inCluster = 0, upTo = 0;
        for (size_t s : starts) {
            if (s >= c0 && s < c1) {
                ++inCluster;
                if (s < byte) ++upTo;
            }
        }
        return inCluster ? x0 + (x1 - x0) * float(upTo) / float(inCluster) : x0;
    };
    out.reserve(starts.size());
    for (size_t k = 0; k < starts.size(); ++k) out.push_back(k + 1 < starts.size() ? before(starts[k + 1]) : total);
    return out;
}

std::string Gpu::elideUncached(const std::string &s, const SkFont &font, float maxW) {
    return stillwater::ui::elide([this, &font](const std::string &t) { return advance(t, font); }, s, maxW);
}

std::string Gpu::elide(const std::string &s, const SkFont &font, float maxW) {
    if (s.empty()) return s;
    fontsUp();
    syncI18nCache();
    const auto key = std::make_tuple(s, font.getSize(), faceKey(font), int(std::lround(maxW * 4)), -1);
    if (const auto *hit = layouts_.find(key)) return hit->empty() ? std::string() : hit->front();
    std::string out = elideUncached(s, font, maxW);
    layouts_.put(key, {out});
    return out;
}

std::vector<std::string> Gpu::wrap(const std::string &s, const SkFont &font, float maxW, int maxLines) {
    if (s.empty()) return {};
    fontsUp();
    syncI18nCache();
    const auto key = std::make_tuple(s, font.getSize(), faceKey(font), int(std::lround(maxW * 4)), maxLines);
    if (const auto *hit = layouts_.find(key)) return *hit;

    auto trimRightSpaces = [](std::string str) {
        while (!str.empty() && str.back() == ' ') str.pop_back();
        return str;
    };

    // Split on explicit newlines first, then collect ICU line-break segments (supporting both spaces and CJK).
    std::vector<std::string> tokens;
    std::string loc = stillwater::i18n::activeLocale();
    if (loc.empty() || loc == "default") loc = "en";
    auto brk = unicode_ ? unicode_->makeBreakIterator(loc.c_str(), SkUnicode::BreakType::kLines) : nullptr;
    for (size_t lineStart = 0; lineStart <= s.size();) {
        const size_t nl = s.find('\n', lineStart);
        const size_t lineEnd = nl == std::string::npos ? s.size() : nl;
        const std::string para = s.substr(lineStart, lineEnd - lineStart);
        if (para.empty()) {
            tokens.emplace_back();
        } else if (brk && brk->setText(para.c_str(), int(para.size()))) {
            int prev = brk->first();
            while (!brk->isDone()) {
                const int next = brk->next();
                if (next < 0 || size_t(next) > para.size() || next <= prev) break;
                tokens.push_back(para.substr(size_t(prev), size_t(next - prev)));
                prev = next;
            }
            if (prev < int(para.size())) tokens.push_back(para.substr(size_t(prev)));
        } else {
            for (size_t i = 0; i < para.size();) {
                const size_t j = para.find(' ', i);
                tokens.push_back(j == std::string::npos ? para.substr(i) : para.substr(i, j - i + 1));
                if (j == std::string::npos) break;
                i = j + 1;
            }
        }
        if (nl == std::string::npos) break;
        tokens.emplace_back("\n");
        lineStart = nl + 1;
    }

    std::vector<std::string> out;
    std::string cur;
    for (size_t k = 0; k < tokens.size(); ++k) {
        if (tokens[k] == "\n") {
            out.push_back(trimRightSpaces(cur));
            cur.clear();
            if (maxLines > 0 && int(out.size()) >= maxLines) break;
            continue;
        }
        const std::string trial = cur + tokens[k];
        const std::string visibleTrial = trimRightSpaces(trial);
        if (advance(visibleTrial, font) <= maxW || trimRightSpaces(cur).empty()) {
            cur = trial;
            continue;
        }
        out.push_back(trimRightSpaces(cur));
        cur = tokens[k];
        if (maxLines > 0 && int(out.size()) == maxLines - 1) {
            std::string tail = cur;
            for (size_t m = k + 1; m < tokens.size(); ++m) {
                if (tokens[m] == "\n") break;
                tail += tokens[m];
            }
            tail = trimRightSpaces(tail);
            out.push_back(advance(tail, font) > maxW ? elideUncached(tail, font, maxW) : tail);
            return layouts_.put(key, std::move(out));
        }
    }
    const std::string rem = trimRightSpaces(cur);
    if (!rem.empty() && (maxLines <= 0 || int(out.size()) < maxLines)) {
        out.push_back(advance(rem, font) > maxW ? elideUncached(rem, font, maxW) : rem);
    }
    return layouts_.put(key, std::move(out));
}

}  // namespace stillwater::ui
