#include "ui/video_controls.hpp"

#include <algorithm>
#include <cmath>

#include "ui/draw_util.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/glyphs.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/codec/SkCodec.h"
#include "include/codec/SkJpegDecoder.h"
#include "include/codec/SkPngDecoder.h"
#include "include/codec/SkWebpDecoder.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkRRect.h"
#include "include/effects/SkGradient.h"

namespace stillwater::ui {

namespace {
constexpr Rgba kWhite{1, 1, 1, 1};

kit::IconButtonSpec ib(std::string icon, float size, Rgba color) {
    kit::IconButtonSpec s;
    s.icon = std::move(icon), s.size = size, s.iconColor = color;
    return s;
}
constexpr float kCardW = 168;
constexpr float kPad = 12, kCompactWidth = 520, kBottomH = 112, kTopH = 72;

// A vertical scrim: black at `a` on the `from` edge, clear on the other.
void scrim(SkCanvas *c, const SkRect &r, bool bottomSolid, float a) {
    const SkColor4f cols[2] = {{0, 0, 0, bottomSolid ? 0.f : a}, {0, 0, 0, bottomSolid ? a : 0.f}};
    const SkPoint pts[2] = {{0, r.top()}, {0, r.bottom()}};
    SkPaint p;
    p.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, SkTileMode::kClamp), {})));
    c->drawRect(r, p);
}

SkRect centerCrop(float imgW, float imgH, float dstW, float dstH) {
    if (imgW <= 0.f || imgH <= 0.f || dstW <= 0.f || dstH <= 0.f) return SkRect::MakeEmpty();
    const float imgAspect = imgW / imgH;
    const float dstAspect = dstW / dstH;
    if (imgAspect > dstAspect) {
        const float cropW = imgH * dstAspect;
        return SkRect::MakeXYWH((imgW - cropW) * 0.5f, 0.f, cropW, imgH);
    } else {
        const float cropH = imgW / dstAspect;
        return SkRect::MakeXYWH(0.f, (imgH - cropH) * 0.5f, imgW, cropH);
    }
}
}  // namespace

VideoControls::VideoControls(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {}

VideoControls::~VideoControls() {
    if (cursorHidden_) emit(VideoAction::HideCursor, 0.f);
    if (hideTimer_) host_.timerCancel(hideTimer_);
    if (node_) {
        gpu_.forget(node_);
        host_.nodeDestroy(node_);
    }
}

void VideoControls::damage() const {
    if (node_) host_.canvasDamage(node_);
}

void VideoControls::setView(const VideoView &v) {
    view_ = v;
    damage();
}

void VideoControls::place(ms_rect r, double scale, float z, float radius, float opacity) {
    rect_ = r, scale_ = scale > 0 ? scale : 1.0, radius_ = radius;
    if (!node_) {
        node_ = host_.nodeCreate(MS_NODE_CANVAS);
        if (!node_) return;
        lastActivity_ = host_.timeMs();
    }
    host_.nodeSet(node_, Node().screen().rect(r.x, r.y, r.w, r.h).z(z).radius(radius).catchPointer(true).opacity(opacity).instant());
    host_.canvasSize(node_, int32_t(std::lround(r.w * scale_)), int32_t(std::lround(r.h * scale_)), false);
    damage();
}

bool VideoControls::contains(double x, double y) const {
    return node_ && x >= rect_.x && x < rect_.x + rect_.w && y >= rect_.y && y < rect_.y + rect_.h;
}

void VideoControls::activity() {
    lastActivity_ = host_.timeMs();
    if (hideTimer_) host_.timerCancel(hideTimer_);
    hideTimer_ = host_.timerStart(uint32_t(kHideMs) + 50, false);
    damage();
}

bool VideoControls::timer(ms_handle t) {
    if (!t || t != hideTimer_) return false;
    hideTimer_ = 0;
    damage();  // the next paint finds the stillness and fades
    return true;
}

// The thumbnails are one every ~1/120 of the duration (at least a second apart).
double VideoControls::thumbStep() const { return std::max(1.0, view_.duration / 120.0); }
int VideoControls::thumbBucket(double seconds) const { return int(std::lround(std::max(0.0, seconds) / thumbStep())); }

void VideoControls::resetThumbs() {
    thumbs_.clear();
    thumbAsked_ = -1;
    artCache_.clear();
}

sk_sp<SkImage> VideoControls::loadArt(const std::string &rawPath) {
    if (rawPath.empty()) return nullptr;
    auto it = artCache_.find(rawPath);
    if (it != artCache_.end()) return it->second;

    std::string path = rawPath;
    if (path.rfind("http://", 0) == 0 || path.rfind("https://", 0) == 0) {
        if (!artFetcher_) return nullptr;
        path = artFetcher_->resolve(rawPath);
        if (path.empty()) return nullptr;  // fetch in flight: notification will trigger redraw
    }
    if (path.rfind("file://", 0) == 0) {
        std::string dec;
        dec.reserve(path.size() - 7);
        for (size_t i = 7; i < path.size(); ++i) {
            if (path[i] == '%' && i + 2 < path.size()) {
                dec += char(std::strtol(path.substr(i + 1, 2).c_str(), nullptr, 16));
                i += 2;
            } else {
                dec += path[i];
            }
        }
        path = std::move(dec);
    }
    if (path.empty() || path[0] != '/') return nullptr;

    it = artCache_.find(path);
    if (it != artCache_.end()) {
        artCache_[rawPath] = it->second;
        return it->second;
    }

    if (artCache_.size() > 50) artCache_.clear();
    sk_sp<SkImage> img;
    if (sk_sp<SkData> d = SkData::MakeFromFileName(path.c_str())) {
        if (d->size() >= 8) {
            SkCodec::Result r;
            std::unique_ptr<SkCodec> codec;
            if (SkPngDecoder::IsPng(d->data(), d->size())) codec = SkPngDecoder::Decode(d, &r);
            else if (SkJpegDecoder::IsJpeg(d->data(), d->size())) codec = SkJpegDecoder::Decode(d, &r);
            else if (SkWebpDecoder::IsWebp(d->data(), d->size())) codec = SkWebpDecoder::Decode(d, &r);
            if (codec) {
                auto [image, res] = codec->getImage();
                img = image;
            }
        }
        if (!img) img = SkImages::DeferredFromEncodedData(d);
    }
    artCache_[path] = img;
    artCache_[rawPath] = img;
    return img;
}

void VideoControls::addThumb(double seconds, int w, int h, const uint8_t *rgb0) {
    if (w <= 0 || h <= 0 || !rgb0) return;
    const SkImageInfo info = SkImageInfo::Make(w, h, kRGB_888x_SkColorType, kOpaque_SkAlphaType);
    if (sk_sp<SkImage> img = SkImages::RasterFromPixmapCopy(SkPixmap(info, rgb0, size_t(w) * 4))) thumbs_[thumbBucket(seconds)] = std::move(img);
    damage();
}

// Which edges the point is within kEdge of (screen px), for a resize; 0 inside.
uint32_t VideoControls::edgesAt(double x, double y) const {
    uint32_t e = 0;
    if (y < rect_.y + kEdge) e |= 1;
    if (y >= rect_.y + rect_.h - kEdge) e |= 2;
    if (x < rect_.x + kEdge) e |= 4;
    if (x >= rect_.x + rect_.w - kEdge) e |= 8;
    return e;
}

// A held grab follows the pointer: past a few px it is a move or a resize (else it's a click).
void VideoControls::grabMove(double x, double y) {
    const double dx = x - grab_.x, dy = y - grab_.y;
    if (!grab_.active) {
        if (std::hypot(dx, dy) < 4) return;
        grab_.active = true;
        grab_.kind = grab_.edges ? Grab::Resize : Grab::Move;
    }
    ms_rect r = grab_.from;
    if (grab_.kind == Grab::Move) {
        r.x += int(std::lround(dx)), r.y += int(std::lround(dy));
    } else {
        constexpr uint32_t kTop = 1, kBottom = 2, kLeft = 4, kRight = 8;
        const ms_rect f = grab_.from;
        const double aspect = f.h > 0 ? double(f.w) / f.h : 16.0 / 9.0;
        double w = f.w, fromH = f.h;
        if (grab_.edges & kRight) w = f.w + dx;
        if (grab_.edges & kLeft) w = f.w - dx;
        if (grab_.edges & kBottom) fromH = f.h + dy;
        if (grab_.edges & kTop) fromH = f.h - dy;
        if (grab_.edges & (kTop | kBottom)) {
            const double wh = fromH * aspect;
            w = (grab_.edges & (kLeft | kRight)) ? std::max(w, wh) : wh;
        }
        r.w = int(std::lround(w));
        r.h = int(std::lround(w / aspect));
        r.x = (grab_.edges & kLeft) ? f.x + f.w - r.w : f.x;
        r.y = (grab_.edges & kTop) ? f.y + f.h - r.h : f.y;
    }
    emit(VideoAction::Rect, 0, r);
}

void VideoControls::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (grab_.kind != Grab::None) {
        grabMove(x, y);
        return;  // the box follows the pointer: nothing under it matters until the drop
    }
    const bool in = contains(x, y);
    if (in) {
        if (!inside_ || std::fabs(x - rect_.x - ui_.pointer().fX) > 0.5 || std::fabs(y - rect_.y - ui_.pointer().fY) > 0.5) activity();
        if (ui_.pointerMove(x - rect_.x, y - rect_.y)) damage();
    } else if (inside_) {
        ui_.pointerLeave();
        damage();
        if (cursorHidden_) cursorHidden_ = false, emit(VideoAction::HideCursor, 0.f);
    }
    inside_ = in;
    if (const kit::Event e = ui_.drag()) handle(e);  // a held slider follows the pointer
}

bool VideoControls::button(uint32_t b, bool pressed) {
    if (!inside_ && grab_.kind == Grab::None && !ui_.pressed(ui_.over())) return false;
    if (pressed) {
        activity();
        // A press on the picture itself (no control under it) may turn into a move or a resize.
        if (b == kit::Ui::kLeftButton && !view_.fullscreen && ui_.over() == "surface") {
            grab_ = {};
            grab_.kind = Grab::Pending;
            grab_.edges = edgesAt(px_, py_);
            grab_.x = px_, grab_.y = py_;
            grab_.from = rect_;
        }
        if (const kit::Event e = ui_.press(b)) handle(e);
    } else {
        const kit::Event e = ui_.release(b);
        if (grab_.kind != Grab::None && b == kit::Ui::kLeftButton) {
            const bool dragged = grab_.active;
            grab_ = {};
            if (dragged) {
                emit(VideoAction::Settled);  // dropped: not a click either
                damage();
                return true;
            }
        }
        if (e) handle(e);
    }
    damage();
    return true;
}

void VideoControls::handle(const kit::Event &e) {
    if (!handler_) return;
    auto emit = [&](VideoAction::Kind k, float v = 0) { handler_({k, v, {}, {}, {}}); };
    if (e.is("seek")) {
        if (e.kind == kit::Event::Release) seekDrag_ = -1;
        else if (e.kind == kit::Event::Press || e.kind == kit::Event::Drag) {
            seekDrag_ = e.ratio();
            emit(VideoAction::Seek, seekDrag_);
        }
    } else if (e.is("vol")) {
        if (e.kind == kit::Event::Press || e.kind == kit::Event::Drag) emit(VideoAction::Volume, e.ratio() * 100.f);
    } else if (e.kind == kit::Event::Click) {
        if (e.is("play")) emit(VideoAction::TogglePause);
        else if (e.is("prev")) {
            const uint64_t now = host_.timeMs();
            if (view_.position > 3.0) {
                if (now - lastRestartClick_ < 2000 && view_.hasPrevious) {
                    lastRestartClick_ = 0;
                    emit(VideoAction::Previous);
                } else {
                    lastRestartClick_ = now;
                    emit(VideoAction::Seek, 0.f);
                }
            } else {
                if (view_.hasPrevious) emit(VideoAction::Previous);
                else emit(VideoAction::Seek, 0.f);
            }
        }
        else if (e.is("next")) emit(VideoAction::Next);
        else if (e.is("fs")) emit(VideoAction::Fullscreen);
        else if (e.is("fill")) emit(VideoAction::Fill);
        else if (e.is("close")) emit(VideoAction::Close);
        else if (e.is("mute")) emit(VideoAction::Volume, view_.volume > 0 ? 0.f : 100.f);
        else if (e.is("subs")) {
            subtitleCardOpen_ = !subtitleCardOpen_;
            speedMenuOpen_ = false;
            damage();
        } else if (e.is("subs_close")) {
            subtitleCardOpen_ = false;
            damage();
        } else if (e.is("sub_no")) {
            VideoAction act;
            act.kind = VideoAction::SelectSubtitle;
            act.actionId = "no";
            handler_(act);
            view_.activeSubtitleId = "no";
            view_.subtitlesOn = false;
            damage();
        } else if (e.id.rfind("sub_item_", 0) == 0) {
            const int idx = std::stoi(e.id.substr(9));
            if (idx >= 0 && idx < int(view_.subtitles.size())) {
                VideoAction act;
                act.kind = VideoAction::SelectSubtitle;
                act.actionId = view_.subtitles[idx].id;
                handler_(act);
                view_.activeSubtitleId = view_.subtitles[idx].id;
                view_.subtitlesOn = true;
                damage();
            }
        } else if (e.is("speed_btn")) {
            speedMenuOpen_ = !speedMenuOpen_;
            subtitleCardOpen_ = false;
            damage();
        } else if (e.id.rfind("spd_", 0) == 0) {
            const int val = std::stoi(e.id.substr(4));
            const double spd = double(val) / 100.0;
            emit(VideoAction::SetSpeed, float(spd));
            view_.speed = spd;
            speedMenuOpen_ = false;
            damage();
        } else if (e.is("info")) {
            infoPanelOpen_ = !infoPanelOpen_;
            subtitleCardOpen_ = false;
            speedMenuOpen_ = false;
            damage();
        } else if (e.is("panel_close")) {
            infoPanelOpen_ = false;
            damage();
        } else if (e.is("tab_chap")) {
            infoPanelTab_ = "chapters";
            damage();
        } else if (e.is("tab_det")) {
            infoPanelTab_ = "details";
            damage();
        } else if (e.id.rfind("chap_", 0) == 0) {
            const int idx = std::stoi(e.id.substr(5));
            if (idx >= 0 && idx < int(view_.chapters.size()) && view_.duration > 0) {
                const float r = float(view_.chapters[idx].start / view_.duration);
                emit(VideoAction::Seek, std::clamp(r, 0.f, 1.f));
                damage();
            }
        } else if (e.is("chapter_label")) {
            infoPanelOpen_ = true;
            infoPanelTab_ = "chapters";
            damage();
        } else if (e.id.rfind("act_", 0) == 0) {
            VideoAction act;
            act.kind = VideoAction::AppAction;
            act.actionId = e.id.substr(4);
            handler_(act);
        } else if (e.is("surface")) {
            if (subtitleCardOpen_ || speedMenuOpen_ || infoPanelOpen_) {
                subtitleCardOpen_ = false;
                speedMenuOpen_ = false;
                infoPanelOpen_ = false;
                damage();
                return;
            }
            // A click pauses; the second of a double click undoes that and goes fullscreen.
            const uint64_t now = host_.timeMs();
            emit(VideoAction::TogglePause);
            if (now - lastClick_ < 300) emit(VideoAction::TogglePause), emit(VideoAction::Fullscreen), lastClick_ = 0;
            else lastClick_ = now;
        }
    }
}

void VideoControls::draw() {
    using namespace kit;
    Ui &u = ui_;
    const float w = u.width(), h = u.height();
    const bool compact = w < kCompactWidth;
    // Over a control (the seek bar, a button) they stay: only a pointer resting on the picture lets them go.
    const std::string over = u.over();
    const bool onControl = !over.empty() && over != "surface";
    const bool want = view_.paused || view_.loading || onControl || u.pressed("seek") || u.pressed("vol") ||
                      speedMenuOpen_ || subtitleCardOpen_ || infoPanelOpen_ ||
                      host_.timeMs() - lastActivity_ < kHideMs;
    const float vis = u.ease("vis", want ? 1.f : 0.f, "fade");
    // The pointer goes with the controls (while it rests on the picture), and comes back with them.
    const bool hideCursor = !want && inside_ && grab_.kind == Grab::None;
    if (hideCursor != cursorHidden_) {
        cursorHidden_ = hideCursor;
        emit(VideoAction::HideCursor, hideCursor ? 1.f : 0.f);
    }
    const float duration = float(view_.duration);

    // The surface under everything: a click pauses.
    u.hit("surface", {0, 0, w, h}, 0, kClick);
    SkCanvas *c = u.canvas();
    const std::string artPath = view_.thumb.empty() ? view_.currentTrack.thumb : view_.thumb;
    if (!view_.hasVideo && !artPath.empty()) {
        if (sk_sp<SkImage> poster = loadArt(artPath)) {
            const float side = std::clamp(std::min(w, h) * 0.46f, 120.f, 320.f);
            const SkRect posterRect = SkRect::MakeXYWH((w - side) * 0.5f, (h - side) * 0.5f, side, side);
            c->save();
            c->clipRRect(SkRRect::MakeRectXY(posterRect, 14, 14), true);
            const SkRect srcRect = centerCrop(poster->width(), poster->height(), posterRect.width(), posterRect.height());
            c->drawImageRect(poster, srcRect, posterRect,
                             SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear),
                             nullptr, SkCanvas::kStrict_SrcRectConstraint);
            c->restore();
            stroke(u, {posterRect.x(), posterRect.y(), side, side}, 14, 1, fade(kWhite, 0.16f));
        }
    }
    if (vis < 0.01f) return;
    const Rgba ink = fade(kWhite, vis);

    scrim(c, SkRect::MakeXYWH(0, h - kBottomH, w, kBottomH), true, 0.72f * vis);
    scrim(c, SkRect::MakeXYWH(0, 0, w, kTopH), false, 0.55f * vis);

    // Top: the title, custom actions, subtitles, close.
    const Font titleFont{15, 600};
    const Font subFont{12, 400};
    const Rgba primary = theme_.role("primary", {0.2f, 0.6f, 1.f, 1.f});
    float rightX = w - kPad - 36;
    iconButton(u, "close", rightX, kPad - 2, ib("close", 36, ink));
    rightX -= 38;

    if ((view_.hasInfo || view_.hasChapters) && !compact) {
        iconButton(u, "info", rightX, kPad - 2, ib("info", 36, infoPanelOpen_ ? primary : ink));
        rightX -= 38;
    }

    float subsBtnX = -1000.f;
    if (view_.hasSubtitles && !compact) {
        subsBtnX = rightX;
        iconButton(u, "subs", rightX, kPad - 2, ib("subtitles", 36, (view_.subtitlesOn || subtitleCardOpen_) ? primary : ink));
        rightX -= 38;
    }

    if (!compact) {
        for (const auto &act : view_.actions) {
            iconButton(u, "act_" + act.id, rightX, kPad - 2, ib(act.icon, 36, act.checked ? primary : ink));
            rightX -= 38;
        }
    }

    float leftX = kPad;
    sk_sp<SkImage> artImg = loadArt(artPath);
    if (artImg) {
        const SkRect artRect = SkRect::MakeXYWH(leftX, kPad - 2, 36, 36);
        c->save();
        c->clipRRect(SkRRect::MakeRectXY(artRect, 8, 8), true);
        const SkRect srcRect = centerCrop(artImg->width(), artImg->height(), artRect.width(), artRect.height());
        c->drawImageRect(artImg, srcRect, artRect,
                         SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear),
                         nullptr, SkCanvas::kStrict_SrcRectConstraint);
        c->restore();
        stroke(u, {leftX, kPad - 2, 36, 36}, 8, 1, fade(kWhite, 0.15f * vis));
        leftX += 46.f;
    }

    const float titleW = std::max(40.f, rightX - leftX - 8);
    if (!view_.title.empty()) {
        if (!view_.subtitle.empty() && !compact) {
            text(u, elided(u, view_.title, titleFont, titleW), leftX, kPad + 14, titleFont, ink);
            text(u, elided(u, view_.subtitle, subFont, titleW), leftX, kPad + 28, subFont, fade(ink, 0.72f));
        } else {
            text(u, elided(u, view_.title, titleFont, titleW), leftX, midBaseline(u, titleFont, kPad - 2, 36), titleFont, ink);
        }
    }

    // Centre: the big play button while paused.
    const float big = u.ease("big", view_.paused && !view_.loading ? 1.f : 0.f, "standard");
    if (big > 0.01f) {
        const float d = std::min(72.f, std::min(w, h) * 0.34f) * (0.85f + 0.15f * big);
        const Box bb{w / 2 - d / 2, h / 2 - d / 2, d, d};
        circle(u, bb.cx(), bb.cy(), d / 2, fade({0, 0, 0, 0.55f}, big * vis));
        stateLayer(u, "play", bb, d / 2, kWhite);
        drawMorph(u, Morph::PlayPauseRounded, bb.inset(d * 0.26f), u.ease("pp", view_.paused ? 0.f : 1.f, "emphasized"), fade(kWhite, big * vis));
    }

    // Bottom: the seek bar...
    const Box bar{kPad, h - 64, w - 2 * kPad, 16};
    ThinSliderSpec seek;
    seek.value = duration > 0 ? clamp01(seekDrag_ >= 0 && u.pressed("seek") ? seekDrag_ : float(view_.position) / duration) : 0.f;
    seek.color = ink;
    seek.trackColor = fade(kWhite, 0.28f * vis);
    seek.enabled = duration > 0;
    // Under the pointer (or while dragging): the frame there, with the time, over the bar.
    // The app's storyboards first; else (a local file) the thumbnailer's frames; else just the time.
    const bool scrubbing = duration > 0 && (u.hovered("seek") || u.pressed("seek"));
    const double hoverT = scrubbing ? double(thinSliderPointer(u, "seek", bar)) * view_.duration : 0;
    sk_sp<SkImage> frame;
    SkRect src{};
    if (scrubbing) {
        std::shared_ptr<const svc::Board> board = boards_ ? boards_->pick(kCardW * scale_) : nullptr;
        if (board) {
            const svc::Tile t = board->at(hoverT);
            if (t.sheet >= 0) {
                if (const std::string path = boards_->sheetPath(*board, t.sheet); !path.empty()) {
                    sk_sp<SkImage> &sheet = sheets_[path];
                    if (!sheet) {
                        if (sheets_.size() > 6) sheets_.clear(), sheets_[path] = nullptr;  // a few at a time (a long video's are hundreds of MB)
                        if (sk_sp<SkData> d = SkData::MakeFromFileName(path.c_str())) sheets_[path] = SkImages::DeferredFromEncodedData(d);
                    }
                    if (sk_sp<SkImage> img = sheets_[path]) {
                        const float tw = t.w > 0 ? float(t.w) : float(img->width()), th = t.h > 0 ? float(t.h) : float(img->height());
                        frame = img, src = SkRect::MakeXYWH(float(t.x), float(t.y), tw, th);
                        lastSheet_ = frame, lastSrc_ = src;
                    }
                }
                if (!frame && lastSheet_) frame = lastSheet_, src = lastSrc_;
            }
        } else {
            const int b = thumbBucket(hoverT);
            if (!thumbs_.count(b) && b != thumbAsked_) {
                thumbAsked_ = b;
                emit(VideoAction::Thumb, float(b * thumbStep()));
            }
            for (int d = 0; d <= 6 && !frame; ++d) {  // the nearest one there is, till the right one comes
                for (int s : {b - d, b + d})
                    if (auto it = thumbs_.find(s); it != thumbs_.end()) {
                        frame = it->second;
                        src = SkRect::MakeWH(float(frame->width()), float(frame->height()));
                        break;
                    }
            }
        }
        if (!frame) seek.tipText = clockSpan(hoverT);  // nothing to show: just the time
    }
    thinSlider(u, "seek", bar, seek);
    if (view_.hasChapters && duration > 0) {
        for (const auto &ch : view_.chapters) {
            if (ch.start <= 1.0) continue;
            const float r = float(ch.start / duration);
            if (r > 0.01f && r < 0.99f) {
                const float tx = bar.x + r * bar.w;
                fill(u, {tx - 1.f, bar.y + 6.f, 2.f, 4.f}, 1.f, fade({0, 0, 0, 0.75f}, vis));
            }
        }
    }
    if (scrubbing && frame && src.width() > 0 && src.height() > 0) {
        const float cw = std::min(kCardW, w - 2 * kPad), ch = cw * src.height() / src.width();
        const float cx = std::clamp(u.pointer().fX - cw / 2, kPad, std::max(kPad, w - kPad - cw)), cy = bar.y - ch - 16;
        const SkRRect card = SkRRect::MakeRectXY(SkRect::MakeXYWH(cx, cy, cw, ch), 10, 10);
        c->save();
        c->clipRRect(card, true);
        c->drawImageRect(frame, src, SkRect::MakeXYWH(cx, cy, cw, ch), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr,
                         SkCanvas::kStrict_SrcRectConstraint);
        c->restore();
        stroke(u, {cx, cy, cw, ch}, 10, 1, fade(kWhite, 0.35f * vis));
        // The time, in a dark pill on the frame's bottom edge.
        const Font tf{12, 600};
        const std::string ts = clockSpan(hoverT);
        const float tw = textWidth(u, ts, tf) + 14, th = 20;
        const Box pill{cx + (cw - tw) / 2, cy + ch - th - 6, tw, th};
        fill(u, pill, th / 2, {0, 0, 0, 0.62f * vis});
        text(u, ts, pill.x + 7, midBaseline(u, tf, pill.y, th), tf, ink);
    }

    // ...and the row under it.
    const float rowY = h - 48, bs = 40;
    float x = kPad - 4;
    const bool showPrev = !compact && (view_.hasPrevious || view_.position > 3.0);
    float prevBtnX = -1000.f;
    if (showPrev) {
        prevBtnX = x;
        iconButton(u, "prev", x, rowY, ib("skip_previous", bs, ink));
        x += bs;
    }
    const Box pb{x, rowY, bs, bs};
    stateLayer(u, "play", pb, bs / 2, kWhite);
    drawMorph(u, Morph::PlayPauseRounded, pb.inset(9), u.ease("pp", view_.paused ? 0.f : 1.f, "emphasized"), ink);
    x += bs;
    float nextBtnX = -1000.f;
    if (!compact && view_.hasNext) {
        nextBtnX = x;
        iconButton(u, "next", x, rowY, ib("skip_next", bs, ink));
        x += bs;
    }
    const Font clockFont{13, 500};
    const std::string t = clockSpan(view_.position) + " / " + clockSpan(view_.duration);
    text(u, t, x + 8, midBaseline(u, clockFont, rowY, bs), clockFont, fade(kWhite, 0.9f * vis));
    const float clockW = textWidth(u, t, clockFont);
    const float afterClockX = x + 8 + clockW + 12;

    int curChapIdx = -1;
    if (view_.hasChapters) {
        for (int i = int(view_.chapters.size()) - 1; i >= 0; --i) {
            if (view_.position >= view_.chapters[i].start) {
                curChapIdx = i;
                break;
            }
        }
    }
    if (curChapIdx >= 0 && !compact) {
        const float maxChapW = std::max(60.f, (w - 280.f) - afterClockX);
        const std::string chapStr = "•  " + view_.chapters[curChapIdx].title;
        const std::string elidedChap = elided(u, chapStr, clockFont, maxChapW);
        const float chapW = textWidth(u, elidedChap, clockFont);
        const Box chapBox{afterClockX, rowY, chapW + 8, bs};
        u.hit("chapter_label", chapBox, 0, kClick);
        const bool chapHover = u.hovered("chapter_label");
        text(u, elidedChap, afterClockX + 4, midBaseline(u, clockFont, rowY, bs), clockFont,
             chapHover ? kWhite : fade(kWhite, 0.75f * vis));
    }

    float right = w - kPad + 4;
    right -= bs;
    iconButton(u, "fs", right, rowY, ib(view_.fullscreen ? "fullscreen_exit" : "fullscreen", bs, ink));
    if (view_.fullscreen) {  // fill: crop the picture to the screen, no black edges
        right -= bs;
        iconButton(u, "fill", right, rowY, ib(view_.fill ? "fit_screen" : "crop_free", bs, ink));
    }
    if (!compact) {
        const float vw = 88;
        right -= vw + 8;
        LevelSliderSpec lv;
        lv.range.value = view_.volume;
        lv.trackColor = fade(kWhite, 0.28f * vis);
        lv.ringColor = Rgba{0, 0, 0, 0};
        levelSlider(u, "vol", {right, rowY + bs / 2 - 14, vw, 28}, lv);
        right -= bs;
        const bool isMuted = (view_.volume <= 0.001f);
        iconButton(u, "mute", right, rowY, ib("", bs, ink));
        const float muteT = u.ease("vol_mute_t", isMuted ? 1.f : 0.f, "quick");
        const float levelT = u.ease("vol_level_t", std::clamp(float(view_.volume) / 100.f, 0.f, 1.f), "quick");
        const Box mb{right, rowY, bs, bs};
        const Box mGlyph = mb.inset(8);
        if (muteT > 0.001f) {
            drawMorph(u, Morph::VolumeMute, mGlyph, muteT, ink);
        } else {
            drawMorph(u, Morph::VolumeLevel, mGlyph, levelT, ink);
        }
    }

    // Playback Speed Chip
    float speedBtnX = -1000.f;
    float speedBtnW = 44.f;
    if (!compact) {
        right -= 6;
        char spdBuf[16];
        if (std::fabs(view_.speed - 1.0) < 0.05) std::snprintf(spdBuf, sizeof spdBuf, "1×");
        else if (std::fabs(view_.speed - 0.25) < 0.05) std::snprintf(spdBuf, sizeof spdBuf, "0.25×");
        else if (std::fabs(view_.speed - 0.5) < 0.05) std::snprintf(spdBuf, sizeof spdBuf, "0.5×");
        else if (std::fabs(view_.speed - 0.75) < 0.05) std::snprintf(spdBuf, sizeof spdBuf, "0.75×");
        else std::snprintf(spdBuf, sizeof spdBuf, "%.2g×", view_.speed);

        const Font spdFont{12, 600};
        speedBtnW = textWidth(u, spdBuf, spdFont) + 20.f;
        right -= speedBtnW;
        speedBtnX = right;
        const Box sBox{speedBtnX, rowY + (bs - 26.f) / 2.f, speedBtnW, 26.f};
        u.hit("speed_btn", sBox, 0, kClick);
        const bool spdHover = u.hovered("speed_btn");
        const Rgba chipBg = speedMenuOpen_ ? primary : (spdHover ? fade(kWhite, 0.22f * vis) : fade(kWhite, 0.12f * vis));
        fill(u, sBox, 13.f, chipBg);
        text(u, spdBuf, sBox.cx(), midBaseline(u, spdFont, sBox.y, sBox.h), spdFont,
             speedMenuOpen_ ? kWhite : ink, Align::Center);
    }

    // Hover cards for previous and next tracks (TrackPeek)
    const bool hoverPrev = showPrev && (u.hovered("prev") || u.pressed("prev"));
    const float peekPrev = u.ease("peek_p", hoverPrev ? 1.f : 0.f, "fade");
    const bool hoverNext = !compact && view_.hasNext && (u.hovered("next") || u.pressed("next"));
    const float peekNext = u.ease("peek_n", hoverNext ? 1.f : 0.f, "fade");

    auto drawTrackCards = [&](float anchorX, float anchorY, float alpha, const std::vector<VideoTrackCard> &cards) {
        if (cards.empty() || alpha < 0.01f) return;
        const float cardW = std::min(260.f, w - 2 * kPad);
        const float cardH = 54.f;
        const float spacing = 6.f;
        const float totalH = float(cards.size()) * cardH + float(cards.size() - 1) * spacing;
        const float cardX = std::clamp(anchorX - cardW / 2.f, kPad, std::max(kPad, w - kPad - cardW));
        float curY = std::max(8.f, anchorY - totalH);

        const Font lblFont{10, 600};
        const Font ttlFont{12, 600};
        const Font subFont{11, 400};

        for (const auto &card : cards) {
            const Box cardBox{cardX, curY, cardW, cardH};
            fill(u, cardBox, 10, {0.08f, 0.08f, 0.09f, 0.94f * alpha});
            stroke(u, cardBox, 10, 1, fade(kWhite, 0.12f * alpha));

            const float artS = 38.f;
            const float artX = cardX + 8.f;
            const float artY = curY + (cardH - artS) / 2.f;
            const SkRect artSkRect = SkRect::MakeXYWH(artX, artY, artS, artS);

            sk_sp<SkImage> art = loadArt(card.thumb);
            if (art) {
                c->save();
                c->clipRRect(SkRRect::MakeRectXY(artSkRect, 6, 6), true);
                const SkRect srcRect = centerCrop(art->width(), art->height(), artSkRect.width(), artSkRect.height());
                c->drawImageRect(art, srcRect, artSkRect,
                                 SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear),
                                 nullptr, SkCanvas::kStrict_SrcRectConstraint);
                c->restore();
                stroke(u, {artX, artY, artS, artS}, 6, 1, fade(kWhite, 0.15f * alpha));

                if (!card.icon.empty()) {
                    fill(u, {artX, artY, artS, artS}, 6, {0, 0, 0, 0.45f * alpha});
                    glyph(u, card.icon, artX + artS / 2.f, artY + artS / 2.f, 20, fade(kWhite, alpha), 0, 500);
                }
            } else {
                fill(u, {artX, artY, artS, artS}, 6, fade(kWhite, 0.08f * alpha));
                glyph(u, card.icon.empty() ? "music_note" : card.icon, artX + artS / 2.f, artY + artS / 2.f, 22, fade(kWhite, 0.6f * alpha), 0, 400);
            }

            const float textX = artX + artS + 10.f;
            const float textW = std::max(20.f, cardX + cardW - 8.f - textX);

            if (!card.label.empty()) {
                text(u, elided(u, card.label, lblFont, textW), textX, curY + 16.f, lblFont, fade(primary, alpha));
                text(u, elided(u, card.title, ttlFont, textW), textX, curY + 32.f, ttlFont, fade(kWhite, alpha));
                if (!card.subtitle.empty()) {
                    text(u, elided(u, card.subtitle, subFont, textW), textX, curY + 46.f, subFont, fade(kWhite, 0.65f * alpha));
                }
            } else {
                if (!card.subtitle.empty()) {
                    text(u, elided(u, card.title, ttlFont, textW), textX, curY + 23.f, ttlFont, fade(kWhite, alpha));
                    text(u, elided(u, card.subtitle, subFont, textW), textX, curY + 39.f, subFont, fade(kWhite, 0.65f * alpha));
                } else {
                    text(u, elided(u, card.title, ttlFont, textW), textX, midBaseline(u, ttlFont, curY, cardH), ttlFont, fade(kWhite, alpha));
                }
            }

            curY += cardH + spacing;
        }
    };

    if (showPrev && peekPrev > 0.01f) {
        std::vector<VideoTrackCard> prevCards;
        const bool restart = view_.position > 3.0;
        if (restart) {
            VideoTrackCard rCard;
            rCard.label = "Restart";
            rCard.icon = "replay";
            rCard.title = view_.title.empty() ? view_.currentTrack.title : view_.title;
            rCard.subtitle = view_.subtitle.empty() ? view_.currentTrack.subtitle : view_.subtitle;
            rCard.thumb = view_.thumb.empty() ? view_.currentTrack.thumb : view_.thumb;
            if (!rCard.title.empty()) prevCards.push_back(std::move(rCard));

            if (view_.hasPrevious && !view_.previousTrack.title.empty()) {
                VideoTrackCard pCard = view_.previousTrack;
                pCard.label = "Press again";
                prevCards.push_back(std::move(pCard));
            }
        } else if (view_.hasPrevious && !view_.previousTrack.title.empty()) {
            VideoTrackCard pCard = view_.previousTrack;
            pCard.label = "Previous";
            prevCards.push_back(std::move(pCard));
        }
        drawTrackCards(prevBtnX + bs / 2.f, rowY - 8.f, peekPrev * vis, prevCards);
    }

    if (!compact && view_.hasNext && peekNext > 0.01f) {
        std::vector<VideoTrackCard> nextCards;
        if (!view_.nextTrack.title.empty()) {
            VideoTrackCard nCard = view_.nextTrack;
            nCard.label = "Up next";
            nextCards.push_back(std::move(nCard));
        }
        drawTrackCards(nextBtnX + bs / 2.f, rowY - 8.f, peekNext * vis, nextCards);
    }

    // Floating Subtitle Card
    if (subtitleCardOpen_ && view_.hasSubtitles && subsBtnX > 0) {
        const float cardW = std::min(260.f, w - 2 * kPad);
        const float itemH = 32.f;
        const float cardH = 40.f + float(view_.subtitles.size() + 1) * itemH + 8.f;
        const float cardX = std::clamp(subsBtnX + 18.f - cardW / 2.f, kPad, std::max(kPad, w - kPad - cardW));
        const float cardY = kPad + 38.f;
        const Box cardBox{cardX, cardY, cardW, std::min(cardH, h - cardY - kPad)};

        fill(u, cardBox, 10, {0.08f, 0.08f, 0.09f, 0.95f * vis});
        stroke(u, cardBox, 10, 1, fade(kWhite, 0.15f * vis));

        const Font hdrFont{13, 600};
        text(u, "Subtitles", cardX + 14, midBaseline(u, hdrFont, cardY + 4, 32), hdrFont, ink);
        iconButton(u, "subs_close", cardX + cardW - 34, cardY + 2, ib("close", 28, fade(ink, 0.7f)));

        float itemY = cardY + 38.f;
        const Font itemFont{12, 500};

        const Box offBox{cardX + 8, itemY, cardW - 16, itemH};
        u.hit("sub_no", offBox, 0, kClick);
        const bool offSel = !view_.subtitlesOn || view_.activeSubtitleId == "no";
        if (offSel) fill(u, offBox, 6, fade(primary, 0.25f * vis));
        else if (u.hovered("sub_no")) fill(u, offBox, 6, fade(kWhite, 0.08f * vis));
        text(u, "Off", offBox.x + 12, midBaseline(u, itemFont, offBox.y, offBox.h), itemFont, offSel ? primary : ink);
        if (offSel) glyph(u, "check", offBox.x + offBox.w - 18, offBox.cy(), 18, primary);
        itemY += itemH;

        for (size_t i = 0; i < view_.subtitles.size() && itemY + itemH <= cardBox.bottom() - 4; ++i) {
            const auto &sub = view_.subtitles[i];
            const std::string sId = "sub_item_" + std::to_string(i);
            const Box sBox{cardX + 8, itemY, cardW - 16, itemH};
            u.hit(sId, sBox, 0, kClick);
            const bool sel = view_.subtitlesOn && (sub.id == view_.activeSubtitleId || (view_.subtitles.size() == 1 && view_.activeSubtitleId != "no"));
            if (sel) fill(u, sBox, 6, fade(primary, 0.25f * vis));
            else if (u.hovered(sId)) fill(u, sBox, 6, fade(kWhite, 0.08f * vis));
            text(u, elided(u, sub.name, itemFont, sBox.w - 40), sBox.x + 12, midBaseline(u, itemFont, sBox.y, sBox.h), itemFont, sel ? primary : ink);
            if (sel) glyph(u, "check", sBox.x + sBox.w - 18, sBox.cy(), 18, primary);
            itemY += itemH;
        }
    }

    // Floating Speed Menu
    if (speedMenuOpen_ && speedBtnX > 0) {
        constexpr double kSpeeds[] = {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0};
        constexpr size_t kNumSpeeds = sizeof(kSpeeds) / sizeof(kSpeeds[0]);
        const float menuW = 110.f;
        const float itemH = 28.f;
        const float menuH = float(kNumSpeeds) * itemH + 12.f;
        const float menuX = std::clamp(speedBtnX + speedBtnW / 2.f - menuW / 2.f, kPad, std::max(kPad, w - kPad - menuW));
        const float menuY = std::max(8.f, rowY - menuH - 6.f);
        const Box menuBox{menuX, menuY, menuW, menuH};

        fill(u, menuBox, 10, {0.08f, 0.08f, 0.09f, 0.95f * vis});
        stroke(u, menuBox, 10, 1, fade(kWhite, 0.15f * vis));

        float itemY = menuY + 6.f;
        const Font spdItemFont{12, 500};
        for (size_t i = 0; i < kNumSpeeds; ++i) {
            const double s = kSpeeds[i];
            const std::string sId = "spd_" + std::to_string(int(s * 100));
            const Box itBox{menuX + 6, itemY, menuW - 12, itemH};
            u.hit(sId, itBox, 0, kClick);
            const bool active = std::fabs(view_.speed - s) < 0.05;
            if (active) fill(u, itBox, 6, fade(primary, 0.25f * vis));
            else if (u.hovered(sId)) fill(u, itBox, 6, fade(kWhite, 0.08f * vis));

            char buf[16];
            if (std::fabs(s - 1.0) < 0.05) std::snprintf(buf, sizeof buf, "Normal");
            else std::snprintf(buf, sizeof buf, "%.2g×", s);

            text(u, buf, itBox.x + 10, midBaseline(u, spdItemFont, itBox.y, itBox.h), spdItemFont, active ? primary : ink);
            if (active) glyph(u, "check", itBox.x + itBox.w - 14, itBox.cy(), 16, primary);
            itemY += itemH;
        }
    }

    // Side Info & Chapters Panel
    if (infoPanelOpen_ && (view_.hasInfo || view_.hasChapters)) {
        const float panelW = std::min(320.f, std::max(240.f, w * 0.36f));
        const Box panelBox{w - panelW, 0, panelW, h};

        fill(u, panelBox, 0, {0.07f, 0.07f, 0.08f, 0.96f * vis});
        SkPaint borderPaint;
        borderPaint.setColor(SkColor4f{1.f, 1.f, 1.f, 0.12f * vis});
        borderPaint.setStrokeWidth(1.f);
        borderPaint.setStyle(SkPaint::kStroke_Style);
        c->drawLine(panelBox.x, 0, panelBox.x, h, borderPaint);

        const float hdrY = kPad;
        float tabX = panelBox.x + 14.f;
        const Font tabFont{12, 600};

        if (view_.hasChapters) {
            const bool onChap = (infoPanelTab_ == "chapters");
            const float tabW = 76.f;
            const Box cTabBox{tabX, hdrY, tabW, 28.f};
            u.hit("tab_chap", cTabBox, 0, kClick);
            fill(u, cTabBox, 14.f, onChap ? primary : fade(kWhite, 0.1f * vis));
            text(u, "Chapters", cTabBox.cx(), midBaseline(u, tabFont, cTabBox.y, cTabBox.h), tabFont,
                 onChap ? kWhite : fade(kWhite, 0.75f * vis), Align::Center);
            tabX += tabW + 8.f;
        }

        const bool onDet = (infoPanelTab_ == "details" || !view_.hasChapters);
        const float dTabW = 68.f;
        const Box dTabBox{tabX, hdrY, dTabW, 28.f};
        u.hit("tab_det", dTabBox, 0, kClick);
        fill(u, dTabBox, 14.f, onDet ? primary : fade(kWhite, 0.1f * vis));
        text(u, "Details", dTabBox.cx(), midBaseline(u, tabFont, dTabBox.y, dTabBox.h), tabFont,
             onDet ? kWhite : fade(kWhite, 0.75f * vis), Align::Center);

        iconButton(u, "panel_close", panelBox.right() - 36, hdrY - 4, ib("close", 32, ink));

        float contentY = hdrY + 38.f;

        if (infoPanelTab_ == "chapters" && view_.hasChapters) {
            const float rowH = 40.f;
            const Font timeFont{11, 500};
            const Font chapFont{12, 500};

            for (size_t i = 0; i < view_.chapters.size() && contentY + rowH <= h - kPad; ++i) {
                const auto &ch = view_.chapters[i];
                const double nextStart = (i + 1 < view_.chapters.size()) ? view_.chapters[i + 1].start : 1e9;
                const bool current = view_.position >= ch.start && view_.position < nextStart;

                const Box rowBox{panelBox.x + 10, contentY, panelW - 20, rowH};
                const std::string rId = "chap_" + std::to_string(i);
                u.hit(rId, rowBox, 0, kClick);

                if (current) fill(u, rowBox, 6, fade(primary, 0.22f * vis));
                else if (u.hovered(rId)) fill(u, rowBox, 6, fade(kWhite, 0.08f * vis));

                const std::string timeStr = clockSpan(ch.start);
                text(u, timeStr, rowBox.x + 8, midBaseline(u, timeFont, rowBox.y, rowBox.h), timeFont,
                     current ? primary : fade(kWhite, 0.6f * vis));
                const float timeW = 44.f;
                text(u, elided(u, ch.title, chapFont, rowBox.w - timeW - 16),
                     rowBox.x + 8 + timeW, midBaseline(u, chapFont, rowBox.y, rowBox.h), chapFont,
                     current ? kWhite : fade(kWhite, 0.9f * vis));

                contentY += rowH + 2.f;
            }
        } else {
            const Font uploaderFont{14, 600};
            const Font statsFont{11, 500};
            const Font descFont{11, 400};

            if (!view_.infoDetails.channel.empty()) {
                text(u, elided(u, view_.infoDetails.channel, uploaderFont, panelW - 28),
                     panelBox.x + 14, contentY + 14, uploaderFont, ink);
                contentY += 26.f;
            }

            std::string statsStr;
            if (view_.infoDetails.views > 0) {
                const uint64_t v = view_.infoDetails.views;
                if (v >= 1000000) statsStr += std::to_string(v / 1000000) + "." + std::to_string((v % 1000000) / 100000) + "M views";
                else if (v >= 1000) statsStr += std::to_string(v / 1000) + "K views";
                else statsStr += std::to_string(v) + " views";
            }
            if (!view_.infoDetails.published.empty()) {
                if (!statsStr.empty()) statsStr += "  •  ";
                statsStr += view_.infoDetails.published;
            }
            if (!statsStr.empty()) {
                text(u, statsStr, panelBox.x + 14, contentY + 12, statsFont, fade(kWhite, 0.65f * vis));
                contentY += 24.f;
            }

            if (!view_.infoDetails.description.empty()) {
                contentY += 6.f;
                const auto descLines = wrap(u, view_.infoDetails.description, descFont, panelW - 28, int((h - contentY - 16) / 16.f));
                lines(u, descLines, panelBox.x + 14, contentY + 12, 16.f, descFont, fade(kWhite, 0.8f * vis));
            }
        }
    }
}

void VideoControls::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, node_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const float s = float(t.width) / std::max(1.f, float(rect_.w));
    SkRect clip = SkRect::MakeEmpty();
    for (uint32_t i = 0; i < t.ndamage; ++i)
        clip.join(SkRect::MakeXYWH(float(t.damage[i].x), float(t.damage[i].y), float(t.damage[i].w), float(t.damage[i].h)));
    c->save();
    c->clipRect(clip);
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    ui_.begin(c, gpu_, theme_, host_.timeMs(), radius_, float(rect_.w), float(t.height) / s);
    draw();
    ui_.end();
    c->restore();
    painting.done();
    if (ui_.moving()) damage();
}

}  // namespace stillwater::ui
