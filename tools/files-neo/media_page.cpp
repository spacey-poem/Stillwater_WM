// A picture's or a video's item page: the document page (doc_page.cpp) with the picture, or a
// player, where the document goes; its panel (actions, About, tags and a note, where it came from,
// related files) is the document page's, with cards of its own:
//
//   ┌──────────────────────────────────────┐  ┌──────────────────────┐
//   │ DSC_0122.jpg         − 42% + ⛶ ↻  ⤢ │  │ ▣ JPEG IMAGE          │
//   │                                      │  │ [Open] [Open with] …  │
//   │          the picture: fit, zoomed    │  ├──────────────────────┤
//   │          (wheel, + −, drag to pan),  │  │ About   6016 × 4016 … │
//   │          turned (the view only)      │  │ Camera  50 mm 1/250 s │
//   │                                      │  │ Where it was taken    │
//   └──────────────────────────────────────┘  │ Tags and a note …     │
//
//   A video: the page's own mpv (made off the window's thread, drawn as the viewer draws it), a
//   seek bar with the chapters, play, ±10 s, speed, subtitles, sound, a frame saved beside it; where
//   it was left is offered once (media_info.hpp keeps it). The panel's cards: tracks and chapters.
#include "app.hpp"
#include "spawn.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"

#include <GLES2/gl2.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <thread>

#include <sys/stat.h>
#include <unistd.h>

namespace files {
using namespace kit;
using stillwater::ui::Rgba;
namespace fs = std::filesystem;

namespace {
constexpr float kBarH = 52.f;
constexpr float kSteps[] = {0.05f, 0.1f, 0.25f, 0.5f, 1.f, 2.f, 4.f, 8.f, 16.f};
constexpr double kSpeeds[] = {0.5, 0.75, 1.0, 1.25, 1.5, 2.0};

// Decoded here, capped (a 50-megapixel picture's first upload is what stalls a frame); EXIF's
// orientation is Skia's to apply
sk_sp<SkImage> decodePicture(const std::string &path) {
    auto data = SkData::MakeFromFileName(path.c_str());
    if (!data) return nullptr;
    auto img = SkImages::DeferredFromEncodedData(data);
    if (!img) return nullptr;
    constexpr int kMax = 4096;
    const int w = img->width(), h = img->height();
    if (std::max(w, h) > kMax) {
        const float s = float(kMax) / float(std::max(w, h));
        SkBitmap bm;
        if (bm.tryAllocN32Pixels(std::max(1, int(float(w) * s)), std::max(1, int(float(h) * s))) &&
            img->scalePixels(bm.pixmap(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear))) {
            bm.setImmutable();
            return bm.asImage();
        }
    }
    auto raster = img->makeRasterImage(nullptr);
    return raster ? raster : img;
}

std::string pct(float z) {
    char b[16];
    std::snprintf(b, sizeof b, z < 0.1f ? "%.1f%%" : "%.0f%%", double(z) * 100.0);
    return b;
}

std::string takenText(int64_t t) {
    if (t <= 0) return {};
    const time_t tt = time_t(t);
    struct tm lt{};
    localtime_r(&tt, &lt);
    char b[64];
    std::strftime(b, sizeof b, "%-d %b %Y, %H:%M", &lt);
    return b;
}

std::string trackName(const media::Track &t, const char *noun) {
    std::string n = media::languageName(t.lang);
    if (!t.title.empty() && t.title != n) n = n.empty() ? t.title : n + " · " + t.title;
    if (n.empty()) n = std::string(noun) + " " + std::to_string(t.id);
    return n;
}

std::string audioDetail(const media::Track &t) {
    std::string d = t.codec;
    if (const std::string c = media::channelsText(t.channels); !c.empty()) d += (d.empty() ? "" : " ") + c;
    return d;
}

std::string bitrateText(int64_t bps) {
    if (bps <= 0) return {};
    char b[32];
    if (bps >= 1000000) std::snprintf(b, sizeof b, "%.1f Mb/s", double(bps) / 1e6);
    else std::snprintf(b, sizeof b, "%lld kb/s", (long long)(bps / 1000));
    return b;
}

std::string fpsText(double fps) {
    if (fps <= 0) return {};
    char b[24];
    std::snprintf(b, sizeof b, std::abs(fps - std::round(fps)) < 0.01 ? "%.0f fps" : "%.2f fps", fps);
    return b;
}

// A free name beside it: "talk at 4m12s.png", "talk at 4m12s (2).png"
std::string frameName(const std::string &dir, const std::string &stem, double pos) {
    const int64_t t = int64_t(pos);
    char at[32];
    if (t >= 3600) std::snprintf(at, sizeof at, "%lldh%02lldm%02llds", (long long)(t / 3600), (long long)(t / 60 % 60), (long long)(t % 60));
    else std::snprintf(at, sizeof at, "%lldm%02llds", (long long)(t / 60), (long long)(t % 60));
    std::string base = stem + " at " + at;
    std::string p = dir + "/" + base + ".png";
    std::error_code ec;
    for (int k = 2; fs::exists(p, ec) && k < 1000; ++k) p = dir + "/" + base + " (" + std::to_string(k) + ").png";
    return p;
}
}  // namespace

// ── The picture's zoom ──

float App::mediaFitZoom() const {
    const auto &du = page_.docUi;
    const Box st = du.stageBox;
    if (du.picW <= 0.f || du.picH <= 0.f || st.w <= 0.f) return 1.f;
    const bool turned = du.turns % 2 != 0;
    const float w = turned ? du.picH : du.picW, h = turned ? du.picW : du.picH;
    const float s = float(wl_.scale);
    // Fit, but a small picture no bigger than its own pixels
    return std::min(1.f, std::min((st.w - 24.f) / w, (st.h - 24.f) / h) * s);
}

void App::mediaZoomTo(float z, float ax, float ay) {
    auto &du = page_.docUi;
    const float fit = mediaFitZoom();
    const float cur = du.zoom > 0.f ? du.zoom : fit;
    z = std::clamp(z, std::min(fit, kSteps[0]), 16.f);
    const Box st = du.stageBox;
    const float cx = st.cx(), cy = st.cy();
    // The point under (ax, ay) stays there
    const float k = z / cur;
    du.panX = (du.panX + cx - ax) * k + ax - cx;
    du.panY = (du.panY + cy - ay) * k + ay - cy;
    du.zoom = std::abs(z - fit) < 1e-4f ? 0.f : z;
    if (du.zoom == 0.f) du.panX = du.panY = 0.f;
    dirty_ = true;
}

// ── The page's player ──

void App::pageVideoWant(const std::string &path) {
    auto &v = pageVideo_;
    if (path.empty()) {
        if (!v.loaded.empty()) pageVideoStop(false);
        v.want.clear();
        return;
    }
    v.want = path;
    if (!v.player) {
        if (!v.prep && !v.failed) {
            // mpv's start is slow: off the window's thread, once
            auto prep = std::make_shared<PageVideo::Prep>();
            v.prep = prep;
            std::thread([prep, wake = wakeFn()] {
                auto p = std::make_unique<stillwater::video::Player>();
                // audio-display=no: an audio file's cover is the page's to draw, never mpv's "video"
                p->start({"audio-client-name=Files", "audio-display=no"});
                std::lock_guard lk(prep->mu);
                prep->made = std::move(p);
                prep->done = true;
                wake();
            }).detach();
        }
        return;
    }
    if (v.loaded != path) {
        if (!v.loaded.empty() && v.moved) media::savePosition(v.loaded, v.player->state().position, v.player->state().duration);
        v.loaded = path;
        v.moved = false;
        v.resumeAt = media::savedPosition(path);
        v.aid = 0;
        v.speed = 1.0;
        v.lastPos = v.lastDur = 0.0;
        page_.docUi.resumeGone = false;
        v.player->load(path, 0, true);  // paused on its first frame: nothing plays by itself
        v.player->setSpeed(1.0);
        v.player->setVolume(v.muted ? 0.0 : 100.0);
        dirty_ = true;
    }
}

void App::pageVideoStop(bool destroy) {
    auto &v = pageVideo_;
    if (!v.loaded.empty() && v.player) {
        // Opened and left as it was: where it was left before stays
        if (v.moved) media::savePosition(v.loaded, v.player->state().position, v.player->state().duration);
        v.player->stop();
    }
    v.loaded.clear();
    v.want.clear();
    if (v.inhibiting) {
        wl_.inhibitIdle(false);
        v.inhibiting = false;
    }
    if (destroy) {
        v.player.reset();
        v.prep.reset();
        v.failed = false;
        v.why.clear();
    }
}

void App::pageVideoUpdate() {
    auto &v = pageVideo_;
    if (v.prep) {
        std::unique_ptr<stillwater::video::Player> made;
        {
            std::lock_guard lk(v.prep->mu);
            if (v.prep->done) made = std::move(v.prep->made);
        }
        if (made) {
            v.prep.reset();
            if (made->running() && made->initRender()) {
                v.player = std::move(made);
            } else {
                v.failed = true;
                v.why = made->why().empty() ? "mpv couldn’t start" : made->why();
            }
            dirty_ = true;
        }
    }
    if (!v.player) return;
    const auto d = v.player->drain();
    if (d.redraw || d.state || d.loaded || d.failed) dirty_ = true;
    const auto &st = v.player->state();
    if (!v.loaded.empty()) {
        if (st.position > 0.5) v.moved = true;
        v.lastPos = st.position;
        if (st.duration > 0) v.lastDur = st.duration;
    }
    const bool playing = !v.loaded.empty() && !st.paused && !st.ended;
    if (playing != v.inhibiting) {
        wl_.inhibitIdle(playing);
        v.inhibiting = playing;
    }
}

// ── Full screen: the gallery ──

bool App::pageFullscreenable() const {
    const int idx = pageIndex();
    if (!page_.open || page_.selection || idx < 0) return false;
    const doc::Kind k = pageDocKind(fsModel_.items()[size_t(idx)]);
    return k == doc::Kind::Picture || k == doc::Kind::Video;
}

void App::pageGallery() {
    if (!pageFullscreenable()) return;
    const auto &items = fsModel_.items();
    const FileItem &f = items[size_t(pageIndex())];
    const std::string path = f.path;
    double at = 0.0;
    if (pageVideo_.player && pageVideo_.loaded == path) at = pageVideo_.player->state().position;
    // Stepping through the selection only: the gallery too
    std::vector<FileItem> pool;
    if (pageFiltered()) {
        for (const auto &it : visibleItems())
            if (page_.pool.count(it.path)) pool.push_back(it);
    } else {
        pool = visibleItems();
    }
    pageVideoStop(false);  // where it is now is kept (if it moved), and the viewer goes on from there
    mediaViewer_.open(path, pool, {}, true, true, at);
    if (!mediaViewer_.isFullscreen()) mediaViewer_.toggleFullscreen();
    galleryFromPage_ = true;
    dirty_ = true;
}

// ── Drawing ──

void App::mediaPreview(const FileItem *f, const doc::Info &info, bool have, kit::Box pv, bool live, bool front) {
    const auto &P = ui_.pal();
    auto &du = page_.docUi;
    const std::string pre = live ? "" : "peek/";
    const bool video = pageDocKind(*f) == doc::Kind::Video;
    fill(ui_, pv, 20.f, P.dark ? Rgba{0.035f, 0.04f, 0.05f, 1.f} : Rgba{0.10f, 0.11f, 0.12f, 1.f});
    const Rgba onDark{1.f, 1.f, 1.f, 0.92f}, onDarkMuted{1.f, 1.f, 1.f, 0.62f};
    const Box st{pv.x, pv.y + kBarH, pv.w, pv.h - kBarH};
    if (live) du.stageBox = st;

    auto drawFit = [&](const sk_sp<SkImage> &img, Box in) {
        const float iw = float(img->width()), ih = float(img->height());
        if (iw <= 0 || ih <= 0) return;
        const float s = std::min(in.w / iw, in.h / ih);
        const Box d{in.cx() - iw * s / 2.f, in.cy() - ih * s / 2.f, iw * s, ih * s};
        ui_.canvas()->drawImageRect(img, d.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
    };
    auto poster = [&](Box in) {
        bool wake = false;
        auto th = thumbCache_.get(f->path, f->mime, f->mtimeSec, f->sizeBytes, wake);
        if (wake) dirty_ = true;
        if (th.image && th.image->width() > 0) { drawFit(th.image, in); return true; }
        return false;
    };

    // ── The bar: its name, and the view's own controls ──
    {
        Ui::Scope clip(ui_, {pv.x, pv.y, pv.w, kBarH});
        float rx = pv.right() - 10.f;
        auto btn = [&](const std::string &id, const std::string &icon, const std::string &tip, bool on = true) {
            rx -= 40.f;
            if (live && front)
                iconButton(ui_, pre + id, rx, pv.y + 6.f, {.icon = icon, .size = 40, .iconColor = on ? onDark : fade(onDark, 0.35f), .enabled = on, .tip = tip});
            else
                glyph(ui_, icon, rx + 20.f, pv.y + 26.f, 22, onDarkMuted);
        };
        btn("page/media/view", "open_in_full", video ? "Watch it in the viewer (Space)" : "View it full size (Space)");
        if (!video) {
            rx -= 8.f;
            const float fit = mediaFitZoom();
            const float z = du.zoom > 0.f ? du.zoom : fit;
            btn("page/media/rot", "rotate_right", "Turn it (R); the file stays as it is");
            btn("page/media/fit", "fit_screen", du.zoom > 0.f ? "Fit (0)" : "Its own size (1)");
            btn("page/media/zin", "zoom_in", "Zoom in (+)", z < 16.f);
            const float tw = 54.f;
            rx -= tw;
            text(ui_, du.picW > 0.f ? pct(z) : "", rx + tw / 2.f, midBaseline(ui_, type::labelLarge.tnum(), pv.y, kBarH), type::labelLarge.tnum(),
                 onDark, Align::Center);
            btn("page/media/zout", "zoom_out", "Zoom out (−)", du.zoom > 0.f);
        }
        const float nameW = rx - pv.x - 28.f;
        text(ui_, elided(ui_, f->label(), type::titleSmall, nameW), pv.x + 20.f, midBaseline(ui_, type::titleSmall, pv.y, kBarH), type::titleSmall, onDark);
    }

    Ui::Scope clip(ui_, st);
    if (!video) {
        // ── A picture ──
        std::shared_ptr<ItemPage::PicBox> box;
        if (front) {
            struct stat sb{};
            std::string key = f->path;
            if (::stat(f->path.c_str(), &sb) == 0) key += "\n" + std::to_string(sb.st_mtim.tv_sec) + "." + std::to_string(sb.st_mtim.tv_nsec) + "\n" + std::to_string(sb.st_size);
            if (!page_.pic || page_.pic->key != key) {
                if (page_.pic) page_.pic->cancel = true;
                auto nb = std::make_shared<ItemPage::PicBox>();
                nb->key = key;
                page_.pic = nb;
                std::thread([nb, path = f->path, wake = wakeFn()] {
                    sk_sp<SkImage> img = decodePicture(path);
                    if (nb->cancel) return;
                    {
                        std::lock_guard lk(nb->mu);
                        nb->img = std::move(img);
                        nb->done = true;
                        nb->failed = !nb->img;
                    }
                    wake();
                }).detach();
            }
            box = page_.pic;
        }
        sk_sp<SkImage> img;
        bool failed = false;
        if (box) {
            std::lock_guard lk(box->mu);
            img = box->img;
            failed = box->failed;
        }
        if (!img) {
            if (!poster(st.inset(24.f))) kit::icon(ui_, f->icon, st.cx(), st.cy(), std::min(150.f, std::min(st.w, st.h) * 0.4f));
            if (failed && live)
                text(ui_, "Files can’t draw this picture; Open shows it in its app.", st.cx(), st.bottom() - 22.f, type::bodyMedium, onDarkMuted, Align::Center);
            if (live) ui_.hit(pre + "page/media/stage", st, 0.f, kClick);
            return;
        }
        // Its own size: the header's, else the decoded picture's (a HEIC, a capped one)
        float W = float(info.picture.w), H = float(info.picture.h);
        if (!have || W <= 0.f || H <= 0.f) { W = float(img->width()); H = float(img->height()); }
        if (live) { du.picW = W; du.picH = H; }
        const float fit = live ? mediaFitZoom() : std::min(1.f, std::min((st.w - 24.f) / W, (st.h - 24.f) / H) * float(wl_.scale));
        const float z = (live && du.zoom > 0.f) ? du.zoom : fit;
        const float k = z / float(wl_.scale);  // points per original pixel
        const bool turned = du.turns % 2 != 0;
        const float dw = (turned ? H : W) * k, dh = (turned ? W : H) * k;
        if (live) {
            const float mx = std::max(0.f, (dw - st.w) / 2.f + 12.f), my = std::max(0.f, (dh - st.h) / 2.f + 12.f);
            du.panX = std::clamp(du.panX, -mx, mx);
            du.panY = std::clamp(du.panY, -my, my);
        }
        const float cx = st.cx() + (live ? du.panX : 0.f), cy = st.cy() + (live ? du.panY : 0.f);
        SkCanvas *c = ui_.canvas();
        c->save();
        c->translate(cx, cy);
        if (live && du.turns % 4) c->rotate(90.f * float(du.turns % 4));
        const SkRect r = SkRect::MakeXYWH(-W * k / 2.f, -H * k / 2.f, W * k, H * k);
        if (info.picture.format.find("PNG") != std::string::npos || info.picture.format.find("GIF") != std::string::npos ||
            info.picture.format.find("WebP") != std::string::npos) {
            // A see-through picture: a quiet checkerboard under it
            c->save();
            c->clipRect(r);
            SkPaint a, b;
            a.setColor(SkColorSetRGB(58, 60, 64));
            b.setColor(SkColorSetRGB(44, 46, 50));
            c->drawRect(r, a);
            const float cs = 10.f;
            for (float yy = r.top(); yy < r.bottom(); yy += cs)
                for (float xx = r.left() + (int((yy - r.top()) / cs) % 2 ? cs : 0.f); xx < r.right(); xx += cs * 2.f)
                    c->drawRect(SkRect::MakeXYWH(xx, yy, cs, cs), b);
            c->restore();
        }
        // Up close, its pixels as they are; else smooth
        const SkSamplingOptions smp = z >= 2.f ? SkSamplingOptions(SkFilterMode::kNearest)
                                               : SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear);
        c->drawImageRect(img, r, smp, nullptr);
        c->restore();
        // The viewer grows from here (full screen) and goes back to it
        if (live && front && du.turns % 2 == 0) heroRects_[f->path] = Box{cx - dw / 2.f, cy - dh / 2.f, dw, dh};
        if (live) ui_.hit(pre + "page/media/stage", st, 0.f, kClick | kDrag | kGrab);
        if (info.picture.animated && live) {
            const std::string t = "Moves: the viewer plays it";
            const float tw = textWidth(ui_, t, type::labelMedium) + 24.f;
            const Box tb{st.x + 14.f, st.bottom() - 42.f, tw, 28.f};
            fill(ui_, tb, 14.f, Rgba{0.f, 0.f, 0.f, 0.55f});
            text(ui_, t, tb.cx(), midBaseline(ui_, type::labelMedium, tb.y, tb.h), type::labelMedium, onDark, Align::Center);
        }
        return;
    }

    // ── A video ──
    auto &v = pageVideo_;
    stillwater::video::Player *pl = (front && v.player && v.loaded == f->path) ? v.player.get() : nullptr;
    bool drewFrame = false;
    if (pl && live) {
        const auto &s = pl->state();
        if (s.videoW > 0 && s.videoH > 0) {
            GLint prevFbo = 0;
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
            GLint vp[4];
            glGetIntegerv(GL_VIEWPORT, vp);
            v.surface.resize(s.videoW, s.videoH);
            pl->render(v.surface.fbo(), s.videoW, s.videoH);
            glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
            glViewport(vp[0], vp[1], vp[2], vp[3]);
            egl_.gpu().resetContext();
            if (pl->hasFrame() && v.surface.ready()) {
                if (sk_sp<SkImage> frame = egl_.gpu().borrow(v.surface.texture(), 0x8058 /* GL_RGBA8 */, s.videoW, s.videoH)) {
                    drawFit(frame, st);
                    drewFrame = true;
                    const float k = std::min(st.w / float(s.videoW), st.h / float(s.videoH));
                    heroRects_[f->path] = Box{st.cx() - float(s.videoW) * k / 2.f, st.cy() - float(s.videoH) * k / 2.f, float(s.videoW) * k,
                                              float(s.videoH) * k};
                }
            }
        }
    }
    if (!drewFrame && !poster(st)) kit::icon(ui_, f->icon, st.cx(), st.cy(), std::min(150.f, std::min(st.w, st.h) * 0.4f));
    if (!live || !front) return;
    if (v.failed) {
        const std::string t = "Files can’t play videos here (" + v.why + "). Open plays it in its app.";
        text(ui_, elided(ui_, t, type::bodyMedium, st.w - 40.f), st.cx(), st.bottom() - 24.f, type::bodyMedium, onDarkMuted, Align::Center);
        return;
    }
    // A click on the picture plays and pauses it
    ui_.hit(pre + "page/media/stage", {st.x, st.y, st.w, st.h - 76.f}, 0.f, kClick);
    const double pos = pl ? pl->state().position : 0.0;
    const double dur = pl && pl->state().duration > 0 ? pl->state().duration : (have ? info.video.duration : 0.0);
    const bool playing = pl && !pl->state().paused && !pl->state().ended;
    if (!pl || (!drewFrame && pl->state().loading)) {
        const std::string t = pl ? "Opening…" : "Starting the player…";
        text(ui_, t, st.cx(), st.y + 30.f, type::labelLarge, onDarkMuted, Align::Center);
    }

    // Where it was left, offered once
    if (pl && v.resumeAt > 0.0 && !du.resumeGone && pos < 1.0 && !playing) {
        const std::string t = "Resume from " + media::clock(v.resumeAt);
        PillSpec go{.text = "Resume", .icon = "play_arrow", .variant = PillVariant::Filled, .compact = true};
        const float gw = pillWidth(ui_, go);
        const float tw = textWidth(ui_, t, type::labelLarge);
        const float bw = 16.f + tw + 12.f + gw + 4.f + 32.f + 6.f;
        const Box rb{st.cx() - bw / 2.f, st.y + 14.f, bw, 40.f};
        fill(ui_, rb, 20.f, Rgba{0.08f, 0.09f, 0.10f, 0.92f});
        text(ui_, t, rb.x + 16.f, midBaseline(ui_, type::labelLarge, rb.y, rb.h), type::labelLarge, onDark);
        pillButton(ui_, "page/media/resume", rb.x + 16.f + tw + 12.f, rb.y + 4.f, go);
        iconButton(ui_, "page/media/resume/x", rb.right() - 38.f, rb.y + 4.f,
                   {.icon = "close", .size = 32, .iconColor = onDarkMuted, .tip = "Start from the beginning"});
    }

    // ── The controls, over its foot ──
    const float ch = 76.f;
    const Box cb{st.x, st.bottom() - ch, st.w, ch};
    for (int i = 0; i < 12; ++i) {
        const float t = float(i) / 12.f;
        fill(ui_, {cb.x, cb.y - 24.f + (ch + 24.f) * t, cb.w, (ch + 24.f) / 12.f + 0.5f}, 0.f, Rgba{0.f, 0.f, 0.f, 0.62f * t * t + 0.08f});
    }
    const Box seek{cb.x + 18.f, cb.y + 6.f, cb.w - 36.f, 16.f};
    du.seekBox = seek;
    thinSlider(ui_, "page/media/seek", seek,
               {.value = dur > 0 ? float(std::clamp(pos / dur, 0.0, 1.0)) : 0.f, .trackColor = Rgba{1.f, 1.f, 1.f, 0.25f}, .enabled = pl != nullptr});
    // The chapters, as marks on it
    const std::vector<media::Chapter> &chapters = info.video.chapters;
    if (have && dur > 0)
        for (size_t k = 1; k < chapters.size(); ++k) {
            const float x = seek.x + seek.w * float(std::clamp(chapters[k].start / dur, 0.0, 1.0));
            fill(ui_, {x - 1.f, seek.cy() - 5.f, 2.f, 10.f}, 1.f, Rgba{1.f, 1.f, 1.f, 0.7f});
        }
    if (ui_.over("page/media/seek") && dur > 0) {
        const float r = std::clamp((float(px_) - seek.x) / std::max(1.f, seek.w), 0.f, 1.f);
        const std::string t = media::clock(double(r) * dur);
        const float tw = textWidth(ui_, t, type::labelMedium.tnum()) + 16.f;
        const Box tb{std::clamp(seek.x + seek.w * r - tw / 2.f, st.x + 4.f, st.right() - tw - 4.f), seek.y - 30.f, tw, 24.f};
        fill(ui_, tb, 8.f, Rgba{0.08f, 0.09f, 0.10f, 0.95f});
        text(ui_, t, tb.cx(), midBaseline(ui_, type::labelMedium.tnum(), tb.y, tb.h), type::labelMedium.tnum(), onDark, Align::Center);
    }
    const float ry = cb.y + 28.f;
    float x = cb.x + 10.f;
    auto ib = [&](const std::string &id, const std::string &icon, const std::string &tip, float size = 40.f) {
        iconButton(ui_, id, x, ry, {.icon = icon, .size = size, .fill = icon == "play_arrow" || icon == "pause" ? 1.f : 0.f,
                                    .iconColor = onDark, .enabled = pl != nullptr, .tip = tip});
        x += size + 2.f;
    };
    ib("page/media/play", playing ? "pause" : "play_arrow", playing ? "Pause (Space)" : "Play (Space)");
    ib("page/media/back", "replay_10", "Back 10 seconds (J)");
    ib("page/media/fwd", "forward_10", "On 10 seconds (L)");
    const std::string tm = media::clock(pos) + " / " + media::clock(dur);
    text(ui_, tm, x + 8.f, midBaseline(ui_, type::labelLarge.tnum(), ry, 40.f), type::labelLarge.tnum(), onDark);
    const float timeEnd = x + 8.f + textWidth(ui_, tm, type::labelLarge.tnum());
    // From the right: the sound, subtitles, a frame, the speed, then the chapter it's in
    float r = cb.right() - 10.f;
    auto rb = [&](const std::string &id, const std::string &icon, const std::string &tip, bool on = true) {
        r -= 42.f;
        iconButton(ui_, id, r, ry, {.icon = icon, .size = 40, .iconColor = on ? onDark : onDarkMuted, .enabled = pl != nullptr, .tip = tip});
    };
    rb("page/media/mute", v.muted ? "volume_off" : "volume_up", v.muted ? "Sound on (M)" : "Sound off (M)");
    const std::string sid = pl ? pl->state().sid : std::string();
    const bool subsOn = !sid.empty() && sid != "no" && sid != "false";
    if (have && !info.video.subs.empty())
        rb("page/media/cc", subsOn ? "closed_caption" : "closed_caption_disabled", subsOn ? "Subtitles off (C)" : "Subtitles on (C)", subsOn);
    rb("page/media/frame", "photo_camera", "Save this frame as a picture beside it");
    {
        char sp[16];
        std::snprintf(sp, sizeof sp, "%g×", v.speed);
        PillSpec ps{.text = sp, .variant = PillVariant::Tonal, .compact = true, .enabled = pl != nullptr};
        const float pw = pillWidth(ui_, ps);
        r -= pw + 6.f;
        pillButton(ui_, "page/media/speed", r, ry + 4.f, ps);
        ui_.tip("page/media/speed", "Speed");
    }
    if (have && !chapters.empty()) {
        size_t k = 0;
        for (size_t i = 0; i < chapters.size(); ++i)
            if (chapters[i].start <= pos + 0.05) k = i;
        const float room = r - 12.f - timeEnd - 16.f;
        if (room > 60.f)
            text(ui_, elided(ui_, chapters[k].title, type::labelLarge, room), r - 12.f, midBaseline(ui_, type::labelLarge, ry, 40.f), type::labelLarge,
                 onDarkMuted, Align::Right);
    }

    // A frame being saved came back
    {
        auto fsv = page_.frameSave;
        std::lock_guard lk(fsv->mu);
        if (fsv->done) {
            fsv->done = false;
            if (!fsv->err.empty()) toastError(fsv->err);
            else toastInfo("Saved the frame as " + fs::path(fsv->path).filename().string());
        }
    }
}

// ── The panel's rows and cards ──

void App::mediaAboutRows(const FileItem &f, const doc::Info &info, std::vector<std::pair<std::string, std::string>> &bigs,
                         std::vector<std::pair<std::string, std::string>> &facts) {
    const std::string where = FsModel::collapseHome(fs::path(f.path).parent_path().string());
    if (info.kind == doc::Kind::Picture) {
        const auto &p = info.picture;
        int W = p.w, H = p.h;
        if (W <= 0 && page_.docUi.path == f.path && page_.docUi.picW > 0.f) { W = int(page_.docUi.picW); H = int(page_.docUi.picH); }
        if (W > 0 && H > 0) {
            bigs.push_back({std::to_string(W) + " × " + std::to_string(H), "pixels"});
            const double mp = double(W) * double(H) / 1e6;
            if (mp >= 1.0) {
                char b[16];
                std::snprintf(b, sizeof b, mp >= 10 ? "%.0f MP" : "%.1f MP", mp);
                bigs.push_back({b, "megapixels"});
            }
        }
        bigs.push_back({f.size, "on disk"});
        if (const std::string t = takenText(p.exif.taken); !t.empty()) facts.push_back({"Taken", t});
        facts.push_back({"Kind", p.format});
        facts.push_back({"Changed", f.modified});
        if (!p.exif.software.empty()) facts.push_back({"Made with", p.exif.software});
        facts.push_back({"Location", where});
        return;
    }
    if (info.kind == doc::Kind::Audio) {
        const auto &a = info.audio;
        const auto *pl = (pageVideo_.player && pageVideo_.loaded == f.path) ? pageVideo_.player.get() : nullptr;
        const double dur = a.duration > 0 ? a.duration : pl ? pl->state().duration : 0.0;
        if (dur > 0) bigs.push_back({dur >= 3600 ? media::lengthText(dur) : media::clock(dur), "long"});
        if (a.lossless) {
            if (a.bits > 0) bigs.push_back({std::to_string(a.bits) + "-bit", a.sampleRate > 0 ? std::to_string((a.sampleRate + 50) / 1000) + " kHz" : "lossless"});
            if (const std::string b = bitrateText(a.bitrate); !b.empty()) bigs.push_back({b, a.codec.empty() ? "lossless" : a.codec + ", lossless"});
        } else {
            if (const std::string b = bitrateText(a.bitrate); !b.empty()) bigs.push_back({b, a.codec.empty() ? "bit rate" : a.codec});
            if (a.sampleRate > 0) {
                char k[24];
                std::snprintf(k, sizeof k, a.sampleRate % 1000 ? "%.1f kHz" : "%.0f kHz", a.sampleRate / 1000.0);
                std::string ch = media::channelsText(a.channels);
                for (auto &c : ch) c = char(std::tolower(static_cast<unsigned char>(c)));
                bigs.push_back({k, ch.empty() ? "sample rate" : ch});
            }
        }
        if (a.lossless && a.channels > 0) facts.push_back({"Sound", media::channelsText(a.channels) + (a.codec.empty() ? "" : ", " + a.codec)});
        facts.push_back({"Size", f.size});
        facts.push_back({"Tags", a.tagFormat.empty() ? (a.probed ? "None this page can change" : "—") : a.tagFormat});
        if (!a.gainTrack.empty() || !a.gainAlbum.empty()) {
            std::string g;
            if (!a.gainTrack.empty()) g = "track " + a.gainTrack;
            if (!a.gainAlbum.empty()) g += (g.empty() ? "" : " · ") + std::string("album ") + a.gainAlbum;
            facts.push_back({"ReplayGain", g});
        }
        if (!a.created.empty()) facts.push_back({"Recorded", a.created});
        if (!a.encoder.empty() && a.encoder.rfind("Lavf", 0) != 0 && a.encoder.rfind("Lavc", 0) != 0) facts.push_back({"Made with", a.encoder});
        facts.push_back({"Changed", f.modified});
        if (!a.probed && findExecutable("ffprobe").empty()) facts.push_back({"More", "Install ffmpeg to see its tags"});
        facts.push_back({"Location", where});
        return;
    }
    const auto &v = info.video;
    const auto *pl = (pageVideo_.player && pageVideo_.loaded == f.path) ? pageVideo_.player.get() : nullptr;
    const double dur = v.duration > 0 ? v.duration : pl ? pl->state().duration : 0.0;
    int W = v.w, H = v.h;
    if (W <= 0 && pl) { W = pl->state().videoW; H = pl->state().videoH; }
    if (dur > 0) bigs.push_back({media::lengthText(dur), "long"});
    if (const std::string rn = media::resolutionName(W, H); !rn.empty()) bigs.push_back({rn, std::to_string(W) + " × " + std::to_string(H)});
    if (const std::string fr = fpsText(v.fps); !fr.empty()) bigs.push_back({fr, "frame rate"});
    if (!v.vcodec.empty()) {
        std::string s = v.vcodec;
        if (const std::string b = bitrateText(v.bitrate); !b.empty()) s += ", " + b;
        facts.push_back({"Video", s});
    }
    if (!v.audio.empty()) {
        std::string s;
        for (size_t k = 0; k < v.audio.size() && k < 3; ++k) {
            std::string one = trackName(v.audio[k], "Track");
            if (const std::string d = audioDetail(v.audio[k]); !d.empty()) one += ", " + d;
            s += (s.empty() ? "" : " · ") + one;
        }
        if (v.audio.size() > 3) s += " · " + std::to_string(v.audio.size() - 3) + " more";
        facts.push_back({"Sound", s});
    } else if (v.probed) {
        facts.push_back({"Sound", "None"});
    }
    if (!v.subs.empty()) {
        std::string s;
        int files = 0;
        for (const auto &t : v.subs) {
            if (!t.file.empty()) ++files;
            const std::string n = media::languageName(t.lang);
            if (!n.empty() && s.find(n) == std::string::npos) s += (s.empty() ? "" : ", ") + n;
        }
        if (s.empty()) s = std::to_string(v.subs.size()) + (v.subs.size() == 1 ? " track" : " tracks");
        if (files > 0) s += files == 1 ? " (a file beside it)" : " (" + std::to_string(files) + " files beside it)";
        facts.push_back({"Subtitles", s});
    }
    if (!v.created.empty()) facts.push_back({"Recorded", v.created});
    facts.push_back({"Size", f.size});
    facts.push_back({"Changed", f.modified});
    if (!v.probed && findExecutable("ffprobe").empty()) facts.push_back({"More", "Install ffmpeg to see its tracks and chapters"});
    facts.push_back({"Location", where});
}

float App::mediaCards(const doc::Info &info, float x, float y, float w, bool live) {
    const auto &P = ui_.pal();
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const float cp = 18.f, inner = w - cp * 2.f, gap = 12.f;
    auto title = [&](float cy, const std::string &icon, const std::string &t, const std::string &right = {}) {
        float tx = x + cp;
        if (!icon.empty()) {
            glyph(ui_, icon, tx + 9.f, cy + 11.f, 18, P.primary);
            tx += 26.f;
        }
        text(ui_, t, tx, cy + 16.f, type::titleSmall, P.colorOnSurface);
        if (!right.empty()) text(ui_, elided(ui_, right, type::bodySmall, inner * 0.5f), x + w - cp, cy + 16.f, type::bodySmall, muted, Align::Right);
    };
    auto bigRow = [&](float cy, const std::vector<std::pair<std::string, std::string>> &bigs) {
        float bx = x + cp;
        for (const auto &[v, l] : bigs) {
            const float bw = std::max(textWidth(ui_, v, type::titleLarge.bold(600)), textWidth(ui_, l, type::bodySmall));
            if (bx + bw > x + w - cp) break;
            text(ui_, v, bx, cy + 24.f, type::titleLarge.bold(600), P.colorOnSurface);
            text(ui_, l, bx, cy + 42.f, type::bodySmall, muted);
            bx += bw + 22.f;
        }
    };
    auto factRows = [&](float cy, const std::vector<std::pair<std::string, std::string>> &facts) {
        for (const auto &[k, v] : facts) {
            text(ui_, k, x + cp, cy + 14.f, type::bodyMedium, muted);
            text(ui_, elided(ui_, v, type::bodyMedium, inner - 84.f), x + cp + 84.f, cy + 14.f, type::bodyMedium, P.colorOnSurface);
            cy += 23.f;
        }
        return cy;
    };

    if (info.kind == doc::Kind::Picture) {
        const auto &e = info.picture.exif;
        // ── Camera ──
        std::vector<std::pair<std::string, std::string>> bigs, facts;
        if (e.focal > 0) {
            char b[24];
            std::snprintf(b, sizeof b, "%.0f mm", e.focal);
            std::string sub = media::fnumberText(e.fnumber);
            if (e.focal35 > 0 && std::abs(e.focal35 - e.focal) > 1) sub += (sub.empty() ? "" : ", ") + std::to_string(int(e.focal35)) + " mm full-frame";
            bigs.push_back({b, sub.empty() ? "focal length" : sub});
        } else if (e.fnumber > 0) {
            bigs.push_back({media::fnumberText(e.fnumber), "aperture"});
        }
        if (const std::string ex = media::exposureText(e.exposure); !ex.empty()) bigs.push_back({ex, "exposure"});
        if (e.iso > 0) bigs.push_back({"ISO " + std::to_string(e.iso), e.flash < 0 ? "sensitivity" : (e.flash & 1) ? "flash fired" : "no flash"});
        if (!e.camera.empty()) facts.push_back({"Camera", e.camera});
        if (!e.lens.empty()) facts.push_back({"Lens", e.lens});
        if (!bigs.empty() || !facts.empty()) {
            const Box card{x, y, w, cp + 26.f + (bigs.empty() ? 0.f : 52.f) + float(facts.size()) * 23.f + cp - 4.f};
            fill(ui_, card, 20.f, cardFill);
            title(card.y + cp - 4.f, "photo_camera", "Camera");
            float cy = card.y + cp + 24.f;
            if (!bigs.empty()) { bigRow(cy, bigs); cy += 52.f; }
            factRows(cy, facts);
            y = card.bottom() + gap;
        }
        // ── Where it was taken ──
        if (e.gps) {
            const Box card{x, y, w, cp + 26.f + 26.f + 44.f + cp - 6.f};
            fill(ui_, card, 20.f, cardFill);
            title(card.y + cp - 4.f, "location_on", "Where it was taken");
            float cy = card.y + cp + 26.f;
            text(ui_, media::coordText(e.lat, e.lon), x + cp, cy + 14.f, type::bodyMedium.tnum(), P.colorOnSurface);
            cy += 26.f;
            if (live) {
                pillButton(ui_, "page/media/map", x + cp, cy + 4.f, {.text = "Show on a map", .icon = "map", .variant = PillVariant::Tonal, .compact = true});
                ui_.tip("page/media/map", "OpenStreetMap, in the browser");
            }
            y = card.bottom() + gap;
        }
        return y;
    }

    // ── A video: its tracks, when there's a choice ──
    const auto &v = info.video;
    auto *pl = pageVideo_.player && pageVideo_.loaded == page_.docUi.path ? pageVideo_.player.get() : nullptr;
    const float rh = 40.f;
    auto choiceRow = [&](const std::string &id, float cy, const std::string &name, const std::string &detail, bool on) {
        const Box row{x + cp - 8.f, cy, inner + 16.f, rh};
        if (live) stateLayer(ui_, id, row, 12.f, P.colorOnSurface, {.zoomHover = false});
        if (on) fill(ui_, row, 12.f, fade(P.primary, 0.14f));
        glyph(ui_, on ? "radio_button_checked" : "radio_button_unchecked", row.x + 20.f, row.cy(), 20, on ? P.primary : muted);
        const float nw = std::min(textWidth(ui_, name, type::bodyMedium), row.w - 56.f);
        text(ui_, elided(ui_, name, type::bodyMedium, row.w - 56.f), row.x + 40.f, midBaseline(ui_, type::bodyMedium, row.y, rh), type::bodyMedium,
             P.colorOnSurface);
        if (!detail.empty() && row.w - 56.f - nw > 60.f)
            text(ui_, elided(ui_, detail, type::bodySmall, row.w - 56.f - nw - 12.f), row.right() - 12.f, midBaseline(ui_, type::bodySmall, row.y, rh),
                 type::bodySmall, muted, Align::Right);
    };
    const bool audioChoice = v.audio.size() > 1;
    if (audioChoice || !v.subs.empty()) {
        const size_t rows = (audioChoice ? v.audio.size() : 0) + (v.subs.empty() ? 0 : v.subs.size() + 1);
        const float heads = (audioChoice ? 24.f : 0.f) + (v.subs.empty() ? 0.f : 24.f);
        const Box card{x, y, w, cp + 26.f + heads + float(rows) * rh + cp - 6.f};
        fill(ui_, card, 20.f, cardFill);
        title(card.y + cp - 4.f, "subtitles", "Sound and subtitles");
        float cy = card.y + cp + 24.f;
        if (audioChoice) {
            text(ui_, "Sound", x + cp, cy + 16.f, type::labelMedium, muted);
            cy += 24.f;
            int cur = pageVideo_.aid;
            if (cur == 0) {
                cur = 1;
                for (const auto &t : v.audio) if (t.isDefault) { cur = t.id; break; }
            }
            for (const auto &t : v.audio) {
                choiceRow("page/media/aid/" + std::to_string(t.id), cy, trackName(t, "Track"), audioDetail(t), t.id == cur);
                cy += rh;
            }
        }
        if (!v.subs.empty()) {
            text(ui_, "Subtitles", x + cp, cy + 16.f, type::labelMedium, muted);
            cy += 24.f;
            const std::string sid = pl ? pl->state().sid : std::string("no");
            const bool off = sid.empty() || sid == "no" || sid == "false";
            choiceRow("page/media/sid/0", cy, "Off", "", off);
            cy += rh;
            for (const auto &t : v.subs) {
                std::string detail = t.file.empty() ? "In the file" : fs::path(t.file).filename().string();
                if (t.forced) detail = "Forced · " + detail;
                choiceRow("page/media/sid/" + std::to_string(t.id), cy, trackName(t, "Subtitles"), detail, !off && sid == std::to_string(t.id));
                cy += rh;
            }
        }
        y = card.bottom() + gap;
    }
    // ── Chapters ──
    if (!v.chapters.empty()) {
        const double pos = pl ? pl->state().position : 0.0;
        size_t curK = 0;
        for (size_t k = 0; k < v.chapters.size(); ++k)
            if (v.chapters[k].start <= pos + 0.05) curK = k;
        const Box card{x, y, w, cp + 26.f + float(v.chapters.size()) * rh + cp - 6.f};
        fill(ui_, card, 20.f, cardFill);
        title(card.y + cp - 4.f, "list", "Chapters", std::to_string(v.chapters.size()) + " in the file");
        float cy = card.y + cp + 24.f;
        for (size_t k = 0; k < v.chapters.size(); ++k) {
            const auto &c = v.chapters[k];
            const Box row{x + cp - 8.f, cy, inner + 16.f, rh};
            const std::string id = "page/media/chap/" + std::to_string(k);
            if (live) stateLayer(ui_, id, row, 12.f, P.colorOnSurface, {.zoomHover = false});
            const bool on = pl && k == curK;
            if (on) fill(ui_, row, 12.f, fade(P.primary, 0.14f));
            text(ui_, media::clock(c.start), row.x + 12.f, midBaseline(ui_, type::bodyMedium.tnum(), row.y, rh), type::bodyMedium.tnum(), on ? P.primary : muted);
            const std::string t = c.title.empty() ? "Chapter " + std::to_string(k + 1) : c.title;
            text(ui_, elided(ui_, t, type::bodyMedium, row.w - 84.f), row.x + 72.f, midBaseline(ui_, type::bodyMedium, row.y, rh), type::bodyMedium,
                 P.colorOnSurface);
            cy += rh;
        }
        y = card.bottom() + gap;
    }
    return y;
}

// ── Input ──

bool App::mediaPageButton(const kit::Event &e, uint32_t b, bool down, const FileItem &f) {
    auto &du = page_.docUi;
    auto &v = pageVideo_;
    const bool video = pageDocKind(f) == doc::Kind::Video;
    auto *pl = (v.player && v.loaded == f.path) ? v.player.get() : nullptr;
    if (b == Ui::kLeftButton && !down) du.panning = false;  // the release; its click (if any) is below
    if (b == Ui::kLeftButton && down) {
        if (e.is("page/media/seek")) {
            if (pl && du.seekBox.w > 0.f && pl->state().duration > 0) {
                const double r = std::clamp((px_ - double(du.seekBox.x)) / double(du.seekBox.w), 0.0, 1.0);
                pl->seek(r * pl->state().duration, true);
                du.resumeGone = true;
            }
            dirty_ = true;
            return true;
        }
        if (e.is("page/media/stage") && !video) {
            // Zoomed in past the stage: a drag moves it
            du.panning = du.zoom > 0.f;
            du.pressX = float(px_);
            du.pressY = float(py_);
            du.panFromX = du.panX;
            du.panFromY = du.panY;
            return true;
        }
        return false;
    }
    if (e.kind != Event::Click) return false;
    std::string tail;
    const float fit = mediaFitZoom();
    const float z = du.zoom > 0.f ? du.zoom : fit;
    const Box st = du.stageBox;
    if (e.is("page/media/stage")) {
        if (video) {
            if (pl) { pl->setPaused(!pl->state().paused); du.resumeGone = true; }
        } else {
            // A double click: its own size there, or back to fit
            const uint64_t now = monoMs();
            const bool dbl = now - du.lastStageClick < 400 && std::hypot(float(px_) - du.pressX, float(py_) - du.pressY) < 6.f;
            du.lastStageClick = now;
            if (dbl) {
                du.lastStageClick = 0;
                if (du.zoom > 0.f) mediaZoomTo(fit, st.cx(), st.cy());
                else mediaZoomTo(std::max(1.f, fit * 2.f), float(px_), float(py_));
            }
        }
    }
    else if (e.is("page/media/zin")) {
        float nz = z * 2.f;
        for (float s : kSteps) if (s > z * 1.01f) { nz = s; break; }
        mediaZoomTo(nz, st.cx(), st.cy());
    }
    else if (e.is("page/media/zout")) {
        float nz = fit;
        for (float s : kSteps) if (s < z * 0.99f) nz = s;
        mediaZoomTo(std::max(nz, std::min(fit, kSteps[0])), st.cx(), st.cy());
        if (du.zoom > 0.f && du.zoom <= fit) mediaZoomTo(fit, st.cx(), st.cy());
    }
    else if (e.is("page/media/fit")) {
        if (du.zoom > 0.f) mediaZoomTo(fit, st.cx(), st.cy());
        else mediaZoomTo(1.f, st.cx(), st.cy());
    }
    else if (e.is("page/media/rot")) {
        du.turns = (du.turns + 1) % 4;
        du.zoom = 0.f;
        du.panX = du.panY = 0.f;
    }
    else if (e.is("page/media/view")) {
        const std::string path = f.path;
        closePage();
        mediaViewer_.open(path, visibleItems(), {}, true);
    }
    else if (e.is("page/media/play")) { if (pl) { pl->setPaused(!pl->state().paused); du.resumeGone = true; } }
    else if (e.is("page/media/back")) { if (pl) pl->seek(-10.0, false); }
    else if (e.is("page/media/fwd")) { if (pl) pl->seek(10.0, false); }
    else if (e.is("page/media/mute")) {
        v.muted = !v.muted;
        if (pl) pl->setVolume(v.muted ? 0.0 : 100.0);
    }
    else if (e.is("page/media/speed")) {
        size_t k = 0;
        for (size_t i = 0; i < std::size(kSpeeds); ++i) if (std::abs(kSpeeds[i] - v.speed) < 1e-6) k = i;
        // 1 → 1.25 → 1.5 → 2 → 0.5 → 0.75 → 1
        v.speed = kSpeeds[(k + 1) % std::size(kSpeeds)];
        if (pl) pl->setSpeed(v.speed);
    }
    else if (e.is("page/media/cc")) {
        if (pl) {
            const std::string sid = pl->state().sid;
            const bool on = !sid.empty() && sid != "no" && sid != "false";
            pl->setSubtitle(on ? "no" : "1");
        }
    }
    else if (e.is("page/media/frame")) mediaSaveFrame();
    else if (e.is("page/media/resume")) {
        if (pl) { pl->seek(v.resumeAt, true); pl->setPaused(false); }
        du.resumeGone = true;
    }
    else if (e.is("page/media/resume/x")) du.resumeGone = true;
    else if (e.under("page/media/chap/", &tail)) {
        std::vector<media::Chapter> chapters;
        if (auto box = page_.doc) { std::lock_guard lk(box->mu); chapters = box->info.video.chapters; }
        const size_t k = size_t(std::atoi(tail.c_str()));
        if (pl && k < chapters.size()) { pl->seek(chapters[k].start, true); du.resumeGone = true; }
    }
    else if (e.under("page/media/aid/", &tail)) {
        v.aid = std::atoi(tail.c_str());
        if (pl) pl->setProperty("aid", std::to_string(v.aid));
    }
    else if (e.under("page/media/sid/", &tail)) {
        if (pl) pl->setSubtitle(tail == "0" ? "no" : tail);
    }
    else if (e.is("page/media/map")) {
        bool gps = false;
        double lat = 0, lon = 0;
        if (auto box = page_.doc) {
            std::lock_guard lk(box->mu);
            gps = box->info.picture.exif.gps;
            lat = box->info.picture.exif.lat;
            lon = box->info.picture.exif.lon;
        }
        if (gps) spawnDetached({"xdg-open", media::mapUrl(lat, lon)});
    }
    else return false;
    dirty_ = true;
    return true;
}

void App::mediaPointer(double x, double y) {
    auto &du = page_.docUi;
    if (du.panning && ui_.pressed("page/media/stage")) {
        du.panX = du.panFromX + float(x) - du.pressX;
        du.panY = du.panFromY + float(y) - du.pressY;
        dirty_ = true;
    }
    if (ui_.pressed("page/media/seek") && pageVideo_.player && !pageVideo_.loaded.empty() && du.seekBox.w > 0.f) {
        auto *pl = pageVideo_.player.get();
        if (pl->state().duration > 0) {
            const double r = std::clamp((x - double(du.seekBox.x)) / double(du.seekBox.w), 0.0, 1.0);
            pl->seek(r * pl->state().duration, true);
        }
        dirty_ = true;
    }
}

bool App::mediaPageWheel(double dy, int v120y) {
    auto &du = page_.docUi;
    if (du.stageBox.w <= 0.f || !du.stageBox.contains(float(px_), float(py_)) || du.picW <= 0.f) return false;
    // The wheel over the picture zooms it, at the pointer
    const float notches = v120y != 0 ? float(v120y) / 120.f : float(dy) / 40.f;
    if (std::abs(notches) < 1e-3f) return true;
    const float fit = mediaFitZoom();
    const float z = du.zoom > 0.f ? du.zoom : fit;
    float nz = z * std::pow(1.2f, -notches);
    if ((nz - fit) * (z - fit) < 0.f) nz = fit;  // passing fit on the way stops there
    mediaZoomTo(nz, float(px_), float(py_));
    return true;
}

bool App::mediaPageKey(uint32_t sym, uint32_t mods, const FileItem &f) {
    if ((mods & MS_MOD_CTRL) || (mods & MS_MOD_ALT)) return false;
    auto &du = page_.docUi;
    const Box st = du.stageBox;
    if (pageDocKind(f) == doc::Kind::Video || pageDocKind(f) == doc::Kind::Audio) {
        auto *pl = (pageVideo_.player && pageVideo_.loaded == f.path) ? pageVideo_.player.get() : nullptr;
        if (!pl) return false;
        switch (sym) {
        case XKB_KEY_space: case XKB_KEY_k: case XKB_KEY_K: pl->setPaused(!pl->state().paused); du.resumeGone = true; break;
        case XKB_KEY_j: case XKB_KEY_J: pl->seek(-10.0, false); break;
        case XKB_KEY_l: case XKB_KEY_L: pl->seek(10.0, false); break;
        case XKB_KEY_m: case XKB_KEY_M:
            pageVideo_.muted = !pageVideo_.muted;
            pl->setVolume(pageVideo_.muted ? 0.0 : 100.0);
            break;
        case XKB_KEY_c: case XKB_KEY_C: {
            const std::string sid = pl->state().sid;
            pl->setSubtitle(!sid.empty() && sid != "no" && sid != "false" ? "no" : "1");
            break;
        }
        default: return false;
        }
        dirty_ = true;
        return true;
    }
    const float fit = mediaFitZoom();
    const float z = du.zoom > 0.f ? du.zoom : fit;
    switch (sym) {
    case XKB_KEY_plus: case XKB_KEY_equal: case XKB_KEY_KP_Add: {
        float nz = z * 2.f;
        for (float s : kSteps) if (s > z * 1.01f) { nz = s; break; }
        mediaZoomTo(nz, st.cx(), st.cy());
        return true;
    }
    case XKB_KEY_minus: case XKB_KEY_KP_Subtract: {
        float nz = fit;
        for (float s : kSteps) if (s < z * 0.99f) nz = s;
        mediaZoomTo(std::max(nz, fit), st.cx(), st.cy());
        return true;
    }
    case XKB_KEY_0: case XKB_KEY_KP_0: mediaZoomTo(fit, st.cx(), st.cy()); return true;
    case XKB_KEY_1: case XKB_KEY_KP_1: mediaZoomTo(1.f, st.cx(), st.cy()); return true;
    case XKB_KEY_r: case XKB_KEY_R:
        du.turns = (du.turns + ((mods & MS_MOD_SHIFT) ? 3 : 1)) % 4;
        du.zoom = 0.f;
        du.panX = du.panY = 0.f;
        dirty_ = true;
        return true;
    default: return false;
    }
}

// ── A frame, saved ──

void App::mediaSaveFrame() {
    auto &v = pageVideo_;
    if (!v.player || v.loaded.empty()) return;
    auto fsv = page_.frameSave;
    {
        std::lock_guard lk(fsv->mu);
        if (fsv->saving) return;
        fsv->saving = true;
    }
    const double pos = v.player->state().position;
    const std::string path = v.loaded;
    std::string dir = fs::path(path).parent_path().string();
    if (::access(dir.c_str(), W_OK) != 0) {
        const char *home = std::getenv("HOME");
        dir = std::string(home ? home : "/tmp") + "/Pictures";
        std::error_code ec;
        fs::create_directories(dir, ec);
    }
    const std::string out = frameName(dir, fs::path(path).stem().string(), pos);
    std::thread([fsv, path, out, pos, wake = wakeFn()] {
        std::string err;
        if (findExecutable("ffmpeg").empty()) {
            err = "Saving a frame needs ffmpeg.";
        } else {
            char at[32];
            std::snprintf(at, sizeof at, "%.3f", pos);
            std::vector<std::string> argv = {"ffmpeg", "-v", "error", "-nostdin", "-n", "-ss", at, "-i", path, "-frames:v", "1", out};
            if (const std::string to = findExecutable("timeout"); !to.empty()) argv.insert(argv.begin(), {to, "30"});
            std::error_code ec;
            if (runWait(argv) != 0 || !fs::exists(out, ec)) err = "Couldn’t save the frame.";
        }
        {
            std::lock_guard lk(fsv->mu);
            fsv->saving = false;
            fsv->done = true;
            fsv->err = err;
            fsv->path = out;
        }
        wake();
    }).detach();
}

}  // namespace files
