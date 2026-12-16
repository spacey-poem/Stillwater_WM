// The video player's place in the interface (docs/plugin-interface.md,
// "Video player"): libmpv rendering into a plugin canvas (video/player.hpp).
//
//   msg plugin video play <file|url> [start]   | pause | resume | seek <s> | volume <0-100> | stop | status
//
// The picture in a picture-in-picture box (bottom right), or the whole screen when
// fullscreen; the Skia controls (ui/video_controls.hpp) on a canvas over it, with
// the same rect and radius. The PiP role (drag, resize) and org.myshell.Player
// (D-Bus) come on top of this.
//
// A reload keeps playing: onUnload detaches mpv's callbacks, destroys the
// node and stashes mpv's handle, its render context and the eventfd; the next
// version adopts them and makes the node again.
#include "interface.hpp"

#include <cmath>
#include <fstream>
#include <sstream>
#include <sys/eventfd.h>
#include <unistd.h>

#include "video/player.hpp"
#include "video/player_prefs.hpp"
#include "video/thumbs.hpp"
#include "services/art_cache.hpp"
#include "services/storyboard.hpp"
#include "util/json.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "ui/skia_gpu.hpp"
#include "ui/video_controls.hpp"
#endif

namespace stillwater::iface {

#ifdef MYSHELL_HAVE_MPV

namespace {
constexpr float kVideoZ = 1.5f;       // PiP height (roles/pip.cpp)
constexpr float kFullscreenZ = 4.0f;  // over the bar and the popouts
#ifdef MYSHELL_HAVE_SKIA
// The shell's look, as skiaBarSync last said (statics: resynced right after a reload).
ui::Theme g_theme;
double g_scale = 1.0;
float g_radius = 12.f;
#endif
}  // namespace

// Where the PiP box is: the one the user dragged it to (this run, or pip.conf's: the width and the
// corner), else 30 % of the screen's width at the bottom right; the video's shape, on the screen.
ms_rect Interface::videoBoxFor(double aspect) {
    const ms_rect s = world.output.rect, u = world.output.usable;
    ms_rect b = videoBox_.w > 0 ? videoBox_ : pipSaved_;
    if (b.w <= 0 || b.h <= 0) {
        b.w = int(s.w * 0.3);
        b.h = int(std::lround(b.w / aspect));
        b.x = u.x + u.w - b.w - 24;
        b.y = u.y + u.h - b.h - 24;
    }
    const int maxW = int(s.w * 0.9), maxH = int(s.h * 0.9);
    b.w = std::clamp(b.w, std::min(200, maxW), maxW);
    b.h = int(std::lround(b.w / aspect));
    if (b.h > maxH) b.h = maxH, b.w = int(std::lround(b.h * aspect));
    b.x = std::clamp(b.x, s.x, std::max(s.x, s.x + s.w - b.w));
    b.y = std::clamp(b.y, s.y, std::max(s.y, s.y + s.h - b.h));
    return b;
}

namespace {
// The biggest rect of the video's shape that fits in `o`, centred.
ms_rect fitRect(const ms_rect &o, double aspect) {
    ms_rect r = o;
    if (o.h <= 0 || aspect <= 0) return r;
    if (double(o.w) / o.h > aspect) r.w = int(std::lround(o.h * aspect)), r.x = o.x + (o.w - r.w) / 2;
    else r.h = int(std::lround(o.w / aspect)), r.y = o.y + (o.h - r.h) / 2;
    return r;
}
}  // namespace

// The nodes now, no animation: the picture's canvas at `pic`, the controls over `ctl`.
void Interface::videoApply(ms_rect pic, ms_rect ctl, float radius, float z, float controlsOpacity) {
    const double s = world.output.scale > 0 ? world.output.scale : 1.0;
    if (!videoNode_) {
        videoNode_ = host.nodeCreate(MS_NODE_CANVAS);
        if (!videoNode_) return;
        videoPx_ = {0, 0};
    }
    videoShown_ = pic;
    host.nodeSet(videoNode_, Node().screen().rect(pic.x, pic.y, pic.w, pic.h).z(z).radius(radius).catchPointer(true).opacity(1.f).instant());
    const std::pair<int, int> px{int(std::lround(pic.w * s)), int(std::lround(pic.h * s))};
    if (px != videoPx_) {
        videoPx_ = px;
        host.canvasSize(videoNode_, px.first, px.second, true);
    }
    host.canvasDamage(videoNode_);
#ifdef MYSHELL_HAVE_SKIA
    if (!videoArtCache_) {
        videoArtFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (videoArtFd_ >= 0) {
            videoArtWatch_ = host.fdWatch(videoArtFd_);
            videoArtCache_ = std::make_unique<svc::ArtCache>([this] {
                const uint64_t one = 1;
                (void)!::write(videoArtFd_, &one, sizeof one);
            });
        }
    }
    if (!videoUi_) {
        if (!gpu_) gpu_ = new ui::Gpu(host);
        videoUi_ = new ui::VideoControls(host, *gpu_);
        videoUi_->setTheme(g_theme);
        videoUi_->setStoryboards(videoBoards_.get());
        videoUi_->setArtCache(videoArtCache_.get());
        videoUi_->setHandler([this](const ui::VideoAction &a) {
            videoActed(int(a.kind), a.value, a.rect, a.actionId, a.actionArg);
        });
    }
    videoUi_->place(ctl, s, z + 0.01f, radius, controlsOpacity);
    videoView();
#else
    (void)ctl, (void)controlsOpacity;
#endif
}

// Where the film should be: the PiP box, or the screen. `animate`: the core grows or shrinks the
// picture there on its hero curve (at vblank, with the radius and the black behind it) instead of a jump.
//
// The picture's node is always the video's own shape, so scaling it never distorts: fullscreen it is
// the fitted rect over a black backdrop node. Fill (panscan 1) is the screen-shaped exception and
// lands at the end of a grow, a jump.
void Interface::videoPlace(bool animate) {
    if (!video_) return;
    const video::State &st = video_->state();
    const double aspect = st.videoW > 0 && st.videoH > 0 ? double(st.videoW) / st.videoH : 16.0 / 9.0;
    const double sc = world.output.scale > 0 ? world.output.scale : 1.0;
    const ms_rect o = world.output.rect;
    const ms_rect box = videoBoxFor(aspect);
    if (!videoFullscreen_) videoBox_ = box;
#ifdef MYSHELL_HAVE_SKIA
    const float radius = videoFullscreen_ ? 0.f : g_radius;
#else
    const float radius = videoFullscreen_ ? 0.f : 12.f;
#endif
    const bool fill = videoFullscreen_ && videoFill_;
    const ms_rect fit = fitRect(o, aspect);
    const ms_rect pic = videoFullscreen_ ? (fill ? o : fit) : box;
    const ms_rect ctl = videoFullscreen_ ? o : box;
    const bool placed = videoNode_ && videoShown_.w > 0;
    auto samePlace = [](const ms_rect &a, const ms_rect &b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; };
    const float pan = fill ? 1.f : 0.f;
    const auto setPan = [&](float v) {
        if (videoPan_ != v) videoPan_ = v, video_->setProperty("panscan", std::to_string(v));
    };

    if (videoMoving_ && !animate) {  // a run in flight: aim it at the new place
        host.nodeSet(videoNode_, Node().rect(pic.x, pic.y, pic.w, pic.h).radius(radius).curve(MS_CURVE_HERO));
#ifdef MYSHELL_HAVE_SKIA
        if (videoUi_) videoUi_->place(ctl, sc, kFullscreenZ + 0.01f, radius, 0.f);
#endif
        videoShown_ = pic;
        return;
    }
    if (animate && placed && !samePlace(videoShown_, videoFill_ && videoFullscreen_ ? o : pic)) {
        // From where the picture is now (a filled one steps back to its own shape first), to where it
        // goes; the canvas as big as the bigger of the two, scaled down in the core.
        const bool wasFull = !videoFullscreen_;  // the toggle already happened: this is the run's start
        ms_rect from = videoShown_;
        if (wasFull && samePlace(from, o)) from = fitRect(o, aspect);  // was filled
        const ms_rect to = fill ? fit : pic;  // a grow lands on the fitted rect, fill follows
        const ms_rect big = int64_t(from.w) * from.h > int64_t(to.w) * to.h ? from : to;
        setPan(0.f);
        host.nodeSet(videoNode_, Node().screen().rect(from.x, from.y, from.w, from.h).z(kFullscreenZ).catchPointer(true).instant());
        videoPx_ = {int(std::lround(big.w * sc)), int(std::lround(big.h * sc))};
        host.canvasSize(videoNode_, videoPx_.first, videoPx_.second, true);
        host.canvasDamage(videoNode_);
        if (videoFullscreen_ && !videoBack_) {  // black behind it, from clear
            videoBack_ = host.nodeCreate(MS_NODE_RECT);
            host.nodeSet(videoBack_, Node().screen().rect(o.x, o.y, o.w, o.h).z(kFullscreenZ - 0.005f).color(0, 0, 0, 1).opacity(0.f).instant());
        }
        if (videoBack_) host.nodeSet(videoBack_, Node().opacity(videoFullscreen_ ? 1.f : 0.f).curve(MS_CURVE_HERO));
        videoMoving_ = true;
        host.nodeSet(videoNode_, Node().rect(to.x, to.y, to.w, to.h).radius(radius).curve(MS_CURVE_HERO));
        videoShown_ = to;
#ifdef MYSHELL_HAVE_SKIA
        if (videoUi_) videoUi_->place(ctl, sc, kFullscreenZ + 0.01f, radius, 0.f);  // back with the landing
        else videoApply(to, ctl, radius, kFullscreenZ, 0.f);
#endif
        return;
    }
    setPan(pan);
    if (videoFullscreen_ && !fill && !videoBack_) {
        videoBack_ = host.nodeCreate(MS_NODE_RECT);
        host.nodeSet(videoBack_, Node().screen().rect(o.x, o.y, o.w, o.h).z(kFullscreenZ - 0.005f).color(0, 0, 0, 1).opacity(1.f).instant());
    } else if (videoBack_ && (!videoFullscreen_ || fill)) {
        host.nodeDestroy(videoBack_), videoBack_ = 0;
    }
    if (videoBack_ && videoFullscreen_ && !fill)
        host.nodeSet(videoBack_, Node().screen().rect(o.x, o.y, o.w, o.h).instant());
    videoApply(pic, ctl, radius, videoFullscreen_ ? kFullscreenZ : kVideoZ, 1.f);
}

// The core's run reached its end: now the real z, canvas size, the backdrop, the controls, and a filled
// picture's crop.
bool Interface::videoSettled(ms_handle node) {
    if (!videoMoving_ || (node != videoNode_ && node != videoBack_)) return false;
    if (node == videoBack_) return true;  // its fade ends with the picture's
    videoMoving_ = false;
    videoPlace(false);
    return true;
}

void Interface::videoView() {
#ifdef MYSHELL_HAVE_SKIA
    if (!videoUi_ || !video_) return;
    const video::State &st = video_->state();
    ui::VideoView v;
    v.position = st.position, v.duration = st.duration, v.volume = float(st.volume);
    v.paused = st.paused, v.loading = st.loading, v.fullscreen = videoFullscreen_, v.fill = videoFill_;
    v.hasVideo = st.hasVideo;
    v.title = videoTitle_.empty() ? st.title : videoTitle_;
    v.subtitle = videoSubtitleLine_;
    v.thumb = videoCur_.thumb;
    v.currentTrack = videoCur_;
    v.previousTrack = videoPrev_;
    v.nextTrack = videoNext_;
    v.actions = videoCustomActions_;
    v.subtitles = videoSubtitles_;
    v.hasSubtitles = !videoSubtitles_.empty();
    v.subtitlesOn = !videoActiveSub_.empty() && videoActiveSub_ != "no";
    v.activeSubtitleId = videoActiveSub_.empty() ? "no" : videoActiveSub_;
    v.speed = st.speed > 0 ? st.speed : 1.0;
    v.chapters = videoChapters_;
    v.infoDetails = videoInfoDetails_;
    v.hasChapters = !videoChapters_.empty();
    v.hasInfo = !videoInfoDetails_.description.empty() || !videoInfoDetails_.channel.empty() || videoInfoDetails_.views > 0;
    v.hasPrevious = videoHasPrev_, v.hasNext = videoHasNext_;
    videoUi_->setView(v);
#endif
}

void Interface::videoActed(int kind, float value, ms_rect rect, const std::string &actionId, const std::string &actionArg) {
#ifdef MYSHELL_HAVE_SKIA
    if (!video_) return;
    const video::State &st = video_->state();
    switch (ui::VideoAction::Kind(kind)) {
    case ui::VideoAction::TogglePause: video_->setPaused(!st.paused); break;  // the state follows from mpv's event
    case ui::VideoAction::Seek: video_->seek(double(value) * st.duration); break;
    case ui::VideoAction::Volume: video_->setVolume(double(value)); break;
    case ui::VideoAction::Fullscreen:
        videoFullscreen_ = !videoFullscreen_, videoPlace(true);
        videoFocusUpdate();
        if (videoBus_ && !videoOwner_.empty()) videoBus_->fullscreen(videoOwner_, videoFullscreen_);
        break;
    case ui::VideoAction::Fill:
        videoFill_ = !videoFill_;
        videoPlace(false);  // the crop is a jump (the picture's shape changes)
        break;
    case ui::VideoAction::Close:
        // From inside VideoControls::button(): deleting the controls here ran the rest of that call on
        // freed memory (the session crashed on the close button). The caller stops it once it returns.
        if (videoBus_ && !videoOwner_.empty()) videoBus_->closed(videoOwner_, "user");
        videoStopPending_ = true;
        return;
    case ui::VideoAction::Rect:
        videoBox_ = rect;
        videoPlace();  // clamped to the screen and the shape there
        return;
    case ui::VideoAction::Settled:  // dropped: remembered for the next video (and PiP window)
        pipSaved_ = videoBox_;
        std::ofstream(pipConfPath(), std::ios::trunc) << pipSaved_.x << ' ' << pipSaved_.y << ' ' << pipSaved_.w << ' ' << pipSaved_.h << '\n';
        return;
    case ui::VideoAction::Thumb: videoThumbRequest(double(value)); return;
    case ui::VideoAction::HideCursor:
        host.debug(value > 0.5f ? "video: pointer hidden" : "video: pointer shown");
        host.cursorHide(value > 0.5f);
        return;
    case ui::VideoAction::Previous:  // the app's queue: it answers with a Load
        if (videoBus_ && !videoOwner_.empty()) videoBus_->previousRequested(videoOwner_);
        break;
    case ui::VideoAction::Next:
        if (videoBus_ && !videoOwner_.empty()) videoBus_->nextRequested(videoOwner_);
        break;
    case ui::VideoAction::AppAction:
        if (videoBus_ && !videoOwner_.empty())
            videoBus_->action(videoOwner_, actionId, actionArg);
        break;
    case ui::VideoAction::CycleSubtitles: {
        if (!video_ || videoSubtitles_.empty()) break;
        videoSubIndex_ = (videoSubIndex_ + 1) % (int(videoSubtitles_.size()) + 1);
        if (videoSubIndex_ == 0) {
            videoActiveSub_ = "no";
            video_->setSubtitle("no");
        } else {
            const auto &choice = videoSubtitles_[videoSubIndex_ - 1];
            videoActiveSub_ = choice.id;
            video_->setSubtitle(choice.id);
        }
        break;
    }
    case ui::VideoAction::SelectSubtitle:
        if (video_) {
            videoActiveSub_ = actionId;
            if (actionId == "no" || actionId.empty()) {
                video_->setSubtitle("no");
            } else {
                const auto it = std::find_if(videoSubtitles_.begin(), videoSubtitles_.end(),
                                             [&](const ui::VideoSubtitleChoice &c) { return c.id == actionId; });
                if (it != videoSubtitles_.end() && !it->url.empty()) {
                    video_->addSubtitle(it->url, it->name, it->lang, true);
                } else {
                    video_->setSubtitle(actionId);
                }
            }
        }
        break;
    case ui::VideoAction::SetSpeed:
        if (video_) video_->setSpeed(double(value));
        break;
    }
    videoView();
#else
    (void)kind, (void)value, (void)rect, (void)actionId, (void)actionArg;
#endif
}

// ---- what a playing film asks of the rest of the session ---
bool Interface::videoFocusWanted() const { return video_ && videoFullscreen_ && !video_->state().paused && !video_->state().ended; }
bool Interface::videoHoldsScreen() const { return video_ && !video_->state().paused && !video_->state().ended; }

// The old player's two duties, now the plugin's own (the shell can't see a window to match): the keyboard
// backlight's media focus (2 s quiet while a film is fullscreen, up again when it ends) and the screen hold
// (no idle blank/lock/dim while it plays; paused, it lets go).
void Interface::videoFocusUpdate() {
    const bool focus = videoFocusWanted();
    if (focus != videoFocus_) {
        const bool was = mediaFocusNow();
        videoFocus_ = focus;
        kbdIdleChanged(was);
    }
    updateIdleInhibit();
}

// The keys a full-screen film takes (and only then: in a window they belong to the app):
// Esc back to floating, left/right seek 10 s, space plays or pauses. Mod, Ctrl, Alt and Super
// combinations stay the compositor's and the app's.
bool Interface::videoKey(uint32_t sym, uint32_t mods) {
#ifdef MYSHELL_HAVE_SKIA
    if (!video_ || !videoFullscreen_ || (mods & (MS_MOD_MAIN | MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_LOGO))) return false;
    constexpr uint32_t kEscape = 0xff1b, kLeft = 0xff51, kRight = 0xff53, kSpace = 0x20;
    constexpr double kSeekS = 10;
    switch (sym) {
    case kEscape: videoActed(int(ui::VideoAction::Fullscreen), 0.f, {}); return true;
    case kLeft: video_->seek(-kSeekS, false), videoView(); return true;
    case kRight: video_->seek(kSeekS, false), videoView(); return true;
    case kSpace: videoActed(int(ui::VideoAction::TogglePause), 0.f, {}); return true;
    default: return false;
    }
#else
    (void)sym, (void)mods;
    return false;
#endif
}

bool Interface::videoPointer(double x, double y) {
#ifdef MYSHELL_HAVE_SKIA
    if (videoUi_) videoUi_->pointer(x, y);
#else
    (void)x, (void)y;
#endif
    return false;
}

bool Interface::videoButton(uint32_t button, bool pressed) {
#ifdef MYSHELL_HAVE_SKIA
    if (!videoUi_) return false;
    const bool taken = videoUi_->button(button, pressed);
    if (videoStopPending_) {
        videoStopPending_ = false;
        videoStop();
    }
    return taken;
#else
    (void)button, (void)pressed;
    return false;
#endif
}

bool Interface::videoTimer(ms_handle t) {
#ifdef MYSHELL_HAVE_SKIA
    return videoUi_ && videoUi_->timer(t);
#else
    (void)t;
    return false;
#endif
}

void Interface::videoSync(const ui::Theme &theme, double scale, float windowRadius) {
#ifdef MYSHELL_HAVE_SKIA
    if (theme == g_theme && scale == g_scale && windowRadius == g_radius) return;
    g_theme = theme, g_scale = scale, g_radius = windowRadius;
    if (videoUi_) videoUi_->setTheme(theme);
    if (video_) videoPlace();  // the radius may have changed
#else
    (void)theme, (void)scale, (void)windowRadius;
#endif
}

void Interface::videoUiStop() {
#ifdef MYSHELL_HAVE_SKIA
    delete videoUi_;  // its canvas goes with it; the picture stays until videoUnload
    videoUi_ = nullptr;
#endif
}

bool Interface::videoEnsure() {
    if (video_) return true;
    const video::PlayerConfig cfg = video::readPlayerPrefs();
    const video::PrefMap active = video::resolvePrefs(cfg.preset, cfg.custom, uiStatus_.battery.profile == "power-saver");
    std::vector<std::string> extra;
    for (const auto &[k, v] : video::mpvOptionsFor(active)) extra.push_back(k + "=" + v);
    auto p = std::make_unique<video::Player>();
    if (!p->start(extra)) {
        host.error("video: " + p->why());
        return false;
    }
    if (!host.glMakeCurrent() || !p->initRender()) {
        host.error("video: " + (p->why().empty() ? std::string("no GL context") : p->why()));
        return false;
    }
    videoWatch_ = host.fdWatch(p->eventFd());
    if (!videoWatch_) {
        host.error("video: this core can't watch fds");
        return false;
    }
    video_ = std::move(p);
    videoPrefs_ = active;
    if (videoBus_) videoBus_->setStreaming(true, videoPrefs_);
    return true;
}

bool Interface::videoFdReady(ms_handle watch) {
    if (watch && watch == videoArtWatch_) {
        uint64_t v = 0;
        (void)!::read(videoArtFd_, &v, sizeof v);
#ifdef MYSHELL_HAVE_SKIA
        if (videoUi_) videoUi_->refresh();
#endif
        return true;
    }
    if (watch && watch == videoBoardsWatch_) {
        if (videoBoards_ && videoBoards_->take()) {
#ifdef MYSHELL_HAVE_SKIA
            if (videoUi_) videoUi_->refresh();
#endif
        }
        return true;
    }
    if (watch && watch == videoThumbWatch_) {
        videoThumbDrain();
        return true;
    }
    if (watch && watch == videoBusWatch_) {
        videoBusDrain();
        return true;
    }
    if (!watch || watch != videoWatch_ || !video_) return false;
    const video::State before = video_->state();
    const video::Player::Drained d = video_->drain();
    videoReport(before, d);
    return true;
}

bool Interface::videoPaint(ms_handle node, const ms_canvas_target &t) {
#ifdef MYSHELL_HAVE_SKIA
    if (videoUi_ && node == videoUi_->canvas()) {
        videoUi_->paint(t);
        return true;
    }
#endif
    if (!videoNode_ || node != videoNode_) return false;
    if (!video_ || !video_->render(t.fbo, t.width, t.height)) {
        if (video_) host.error("video: " + video_->why());
        videoStop();
    }
    return true;
}

void Interface::videoStop() {
    videoThumbStop();
    if (videoArtWatch_) host.fdUnwatch(videoArtWatch_), videoArtWatch_ = 0;
    if (videoArtFd_ >= 0) { ::close(videoArtFd_); videoArtFd_ = -1; }
    videoArtCache_.reset();
    if (videoBoardsWatch_) host.fdUnwatch(videoBoardsWatch_), videoBoardsWatch_ = 0;
    videoBoards_.reset();  // joins its thread, and the sheets go
    videoInfo_.clear();
    videoSubtitleLine_.clear();
    videoCustomActions_.clear();
    videoSubtitles_.clear();
    videoActiveSub_.clear();
    videoSubIndex_ = 0;
    videoChapters_.clear();
    videoInfoDetails_ = {};
    videoCur_ = {};
    videoPrev_ = {};
    videoNext_ = {};
    videoChapters_.clear();
    videoInfoDetails_ = {};
    videoUrl_.clear(), videoOptions_.clear();
    host.cursorHide(false);
    videoUiStop();
    videoOwner_.clear(), videoTitle_.clear();
    videoIdentity_.clear(), videoAppId_.clear(), videoOwnMpris_ = false;
    videoHasPrev_ = videoHasNext_ = false;
    videoSentPos_ = videoSentDur_ = -1, videoSentPaused_ = -1;
    if (videoBus_) { videoBus_->setOwner(""); videoBus_->setStreaming(false, {}); }
    videoPrefs_.clear();
    videoMoving_ = false, videoShown_ = {}, videoPan_ = 0;
    if (videoBack_) host.nodeDestroy(videoBack_), videoBack_ = 0;
    if (videoNode_) host.nodeDestroy(videoNode_), videoNode_ = 0;
    if (videoWatch_) host.fdUnwatch(videoWatch_), videoWatch_ = 0;
    if (video_) {
        host.glMakeCurrent();  // the render context frees on the core's GL context
        video_.reset();
    }
    videoFocusUpdate();  // nothing playing: the backlight comes back, the screen may idle
    videoMprisSync();
}

void Interface::videoUnload(std::ostream &o) {
    videoBusStop();  // its thread goes with this version
    videoThumbStop();
    if (videoArtWatch_) host.fdUnwatch(videoArtWatch_), videoArtWatch_ = 0;
    if (videoArtFd_ >= 0) { ::close(videoArtFd_); videoArtFd_ = -1; }
    videoArtCache_.reset();
    if (videoBoardsWatch_) host.fdUnwatch(videoBoardsWatch_), videoBoardsWatch_ = 0;
    if (videoBoards_) {
        videoBoards_->keepFiles();  // the thread goes with this version, the sheets stay for the next
        videoBoards_.reset();
    }
    host.cursorHide(false);  // the flag outlives a reload (a hidden pointer would stay so)
    if (!video_) return;
    videoUiStop();
    video_->detach();
    const video::Handoff h = video_->release();
    video_.reset();
    if (videoWatch_) host.fdUnwatch(videoWatch_), videoWatch_ = 0;
    if (videoNode_) host.nodeDestroy(videoNode_), videoNode_ = 0;
    videoMoving_ = false, videoShown_ = {}, videoPan_ = 0;
    if (videoBack_) host.nodeDestroy(videoBack_), videoBack_ = 0;
    const video::State &s = h.state;
    o << "video\t" << h.mpv << ' ' << h.render << ' ' << h.eventFd << ' ' << s.position << ' ' << s.duration << ' ' << s.volume << ' '
      << s.paused << ' ' << s.videoW << ' ' << s.videoH << ' ' << (s.hasVideo ? 1 : 0) << ' ' << h.drmFd << '\t' << videoOwner_ << '\t' << videoTitle_ << '\t'
      << videoHasPrev_ << videoHasNext_ << '\t' << videoFullscreen_ << videoFill_ << '\t' << videoUrl_ << '\t' << videoInfo_ << '\t'
      << videoIdentity_ << '\t' << videoAppId_ << '\t' << videoOwnMpris_ << '\n';
}

void Interface::videoRestore(std::string_view line) {
    // numbers \t owner \t title \t prev,next \t fullscreen
    std::string owner, title, flags, fs, url, info, identity, appId, ownMpris;
    {
        std::istringstream parts{std::string(line)};
        std::string nums;
        std::getline(parts, nums, '\t');
        std::getline(parts, owner, '\t');
        std::getline(parts, title, '\t');
        std::getline(parts, flags, '\t');
        std::getline(parts, fs, '\t');
        std::getline(parts, url, '\t');
        std::getline(parts, info, '\t');
        std::getline(parts, identity, '\t');  // missing from an older version's line: empty
        std::getline(parts, appId, '\t');
        std::getline(parts, ownMpris, '\t');
        line = std::string_view(line).substr(0, nums.size());
    }
    std::istringstream f{std::string(line)};
    video::Handoff h;
    int paused = 0, hasVideo = 0;
    if (!(f >> h.mpv >> h.render >> h.eventFd >> h.state.position >> h.state.duration >> h.state.volume >> paused >> h.state.videoW >>
          h.state.videoH >> hasVideo))
        return;
    if (!(f >> h.drmFd)) h.drmFd = -1;  // a version before the render node
    h.state.paused = paused != 0, h.state.hasVideo = hasVideo != 0;
    auto p = std::make_unique<video::Player>();
    if (!p->adopt(h)) return;
    videoWatch_ = host.fdWatch(p->eventFd());
    video_ = std::move(p);
    videoPrefs_ = video::readPlayerPrefs().active;
    if (videoBus_) videoBus_->setStreaming(true, videoPrefs_);
    videoOwner_ = owner, videoTitle_ = title;
    videoIdentity_ = identity, videoAppId_ = appId, videoOwnMpris_ = ownMpris == "1";
    ++videoTrack_;
    videoHasPrev_ = flags.size() > 0 && flags[0] == '1', videoHasNext_ = flags.size() > 1 && flags[1] == '1';
    videoFullscreen_ = !fs.empty() && fs[0] == '1', videoFill_ = fs.size() > 1 && fs[1] == '1';
    if (!info.empty()) videoInfoSet(info);  // the sheets are on disk still
    videoUrl_ = url;  // the thumbnails come again with the first hover (its options are not carried)
    videoPlace();
    videoFocusUpdate();
    videoMprisSync();
}

// ---- the app's metadata & storyboards ---
void Interface::videoInfoSet(const std::string &json) {
    videoInfo_ = json;
    if (!videoBoards_) {
        auto b = std::make_unique<svc::Storyboards>();
        if (!b->start()) return;  // no libcurl
        videoBoardsWatch_ = host.fdWatch(b->fd());
        if (!videoBoardsWatch_) return;
        videoBoards_ = std::move(b);
#ifdef MYSHELL_HAVE_SKIA
        if (videoUi_) videoUi_->setStoryboards(videoBoards_.get());
#endif
    }
    videoBoards_->set(json);

    // Parse metadata, generic actions, and subtitles
    const json::Value val = json::parse(json);
    if (val.isObject()) {
        std::string art = val.str("art");
        if (art.empty()) art = val.str("thumb");
        if (art.empty()) art = val.str("thumbnail");
        if (art.empty()) art = val.str("thumbSmall");
        if (!art.empty()) videoCur_.thumb = art;

        const std::string heading = val.str("heading");
        const std::string epLine = val.str("episodeLine");
        const std::string epName = val.str("episodeName");
        if (!heading.empty()) {
            videoTitle_ = heading;
            videoCur_.title = heading;
            if (!epLine.empty() && !epName.empty()) videoSubtitleLine_ = epLine + " \xc2\xb7 " + epName;
            else if (!epLine.empty()) videoSubtitleLine_ = epLine;
            else videoSubtitleLine_ = epName;
            videoCur_.subtitle = videoSubtitleLine_;
        } else {
            const std::string sub = val.str("subtitle");
            if (!sub.empty()) {
                videoSubtitleLine_ = sub;
                videoCur_.subtitle = sub;
            }
        }

        // Custom action buttons: generic declarative array
        videoCustomActions_.clear();
        const json::Value *actionsVal = val.get("actions");
        if (actionsVal && actionsVal->isArray()) {
            for (const auto &item : actionsVal->a) {
                if (!item.isObject()) continue;
                ui::VideoActionItem act;
                act.id = item.str("id");
                act.icon = item.str("icon");
                act.label = item.str("label");
                const json::Value *chk = item.get("checked");
                act.checked = chk && chk->kind == json::Value::Bool ? chk->b : false;
                if (!act.id.empty() && !act.icon.empty())
                    videoCustomActions_.push_back(std::move(act));
            }
        } else {
            // Ingress adaptation for legacy/convention booleans (e.g. Watchlist)
            const json::Value *watchedVal = val.get("watched");
            if (watchedVal && watchedVal->kind == json::Value::Bool) {
                videoCustomActions_.push_back({"toggleWatched", watchedVal->b ? "check_circle" : "radio_button_unchecked",
                                              watchedVal->b ? "Watched" : "Mark watched", watchedVal->b});
            }
            const json::Value *likedVal = val.get("liked");
            if (likedVal && likedVal->kind == json::Value::Bool) {
                videoCustomActions_.push_back({"toggleLiked", likedVal->b ? "thumb_up" : "thumb_up_off_alt",
                                              likedVal->b ? "Liked" : "Like", likedVal->b});
            }
        }

        // Subtitles from owner
        videoSubtitles_.clear();
        const json::Value *subsVal = val.get("subtitles");
        if (subsVal && subsVal->isArray()) {
            for (size_t i = 0; i < subsVal->a.size(); ++i) {
                const auto &item = subsVal->a[i];
                if (!item.isObject()) continue;
                const std::string url = item.str("url");
                std::string name = item.str("name");
                const std::string lang = item.str("lang");
                if (name.empty()) name = lang.empty() ? "Subtitle " + std::to_string(i + 1) : lang;
                ui::VideoSubtitleChoice choice;
                choice.id = "x" + std::to_string(i);
                choice.name = name;
                choice.lang = lang;
                choice.url = url;
                videoSubtitles_.push_back(choice);
                if (video_ && !url.empty()) {
                    video_->addSubtitle(url, name, lang, false);
                }
            }
        }

        // Chapters from owner
        videoChapters_.clear();
        const json::Value *chapVal = val.get("chapters");
        if (chapVal && chapVal->isArray()) {
            for (const auto &item : chapVal->a) {
                if (!item.isObject()) continue;
                ui::VideoChapter ch;
                ch.start = item.num("start");
                ch.end = item.num("end");
                ch.title = item.str("title");
                if (ch.end <= ch.start) ch.end = ch.start + 1.0;
                videoChapters_.push_back(std::move(ch));
            }
        }

        // Details / info
        videoInfoDetails_ = {};
        videoInfoDetails_.description = val.str("description");
        videoInfoDetails_.channel = val.str("channel");
        if (videoInfoDetails_.channel.empty()) videoInfoDetails_.channel = val.str("uploader");
        videoInfoDetails_.published = val.str("published");
        videoInfoDetails_.views = uint64_t(val.num("views"));
        videoInfoDetails_.likes = uint64_t(val.num("likes"));
        const json::Value *liveVal = val.get("live");
        videoInfoDetails_.live = liveVal && liveVal->kind == json::Value::Bool ? liveVal->b : false;
    }
    videoView();
}

// ---- seek-bar thumbnails ---
void Interface::videoThumbRequest(double seconds) {
    // Local files only: a stream would cost a second connection (and its headers); its app hands
    // over storyboards instead (videoInfoSet), and without them the bar shows just the time.
    if (videoUrl_.empty() || videoUrl_[0] != '/') return;
    if (!videoThumbs_) {
        auto t = std::make_unique<video::Thumbnailer>();
        if (!t->start()) return;
        videoThumbWatch_ = host.fdWatch(t->fd());
        if (!videoThumbWatch_) return;
        t->open(videoUrl_, videoOptions_);
        videoThumbs_ = std::move(t);
    }
    videoThumbs_->request(seconds);
}

void Interface::videoThumbStop() {
    if (videoThumbWatch_) host.fdUnwatch(videoThumbWatch_), videoThumbWatch_ = 0;
    videoThumbs_.reset();  // joins its thread
}

void Interface::videoThumbDrain() {
#ifdef MYSHELL_HAVE_SKIA
    if (!videoThumbs_) return;
    for (const video::Thumb &t : videoThumbs_->take())
        if (videoUi_) videoUi_->addThumb(t.time, t.w, t.h, t.px.data());
#endif
}

// ---- org.myshell.Player ------------------------------------------------------
void Interface::videoBusStart() {
#ifdef MYSHELL_HAVE_SDBUS
    if (videoBus_) return;
    auto bus = std::make_unique<svc::PlayerBus>();
    if (!bus->start()) return;
    videoBusWatch_ = host.fdWatch(bus->fd());
    if (!videoBusWatch_) return;  // the core can't watch fds: the bus stops with `bus`
    bus->setOwner(videoOwner_);
    if (video_) bus->setStreaming(true, videoPrefs_);
    videoBus_ = std::move(bus);
    videoMprisSync();  // a stream carried over a reload: its player again
#endif
}

void Interface::videoBusStop() {
    if (videoBusWatch_) host.fdUnwatch(videoBusWatch_), videoBusWatch_ = 0;
    videoBus_.reset();  // joins its thread
}

void Interface::videoBusDrain() {
    if (!videoBus_) return;
    for (const svc::PlayerRequest &r : videoBus_->take()) videoBusRequest(r);
}

// An Open or a Load: the stream, its options, then the picture.
void Interface::videoOpen(const svc::PlayerRequest &r, bool load) {
    const svc::PlayerOptions &o = r.opts;
    if (!videoEnsure()) {
        if (videoBus_) videoBus_->failed(r.sender);
        return;
    }
    if (!load) {
        // A new owner takes the player: the old one is told, and nothing else keeps playing.
        if (!videoOwner_.empty() && videoOwner_ != r.sender && videoBus_) videoBus_->closed(videoOwner_, "taken");
        videoOwner_ = r.sender;
        if (videoBus_) videoBus_->setOwner(videoOwner_), videoBus_->pauseOthers(o.mprisName, r.sender);
        videoHasPrev_ = videoHasNext_ = false;
        videoIdentity_ = o.identity, videoAppId_ = o.appId, videoOwnMpris_ = !o.mprisName.empty();
        for (std::string *f : {&videoIdentity_, &videoAppId_})
            for (char &ch : *f)
                if (ch == '\t' || ch == '\n') ch = ' ';  // the reload stash is a line of tabs
    }
    ++videoTrack_;
    if (!o.title.empty()) videoTitle_ = o.title, videoSubtitleLine_ = o.subtitle;
    else videoTitle_ = o.subtitle, videoSubtitleLine_.clear();
    videoCur_ = {o.title.empty() ? o.subtitle : o.title, o.title.empty() ? "" : o.subtitle, o.thumb, "", ""};
    videoPrev_ = {};
    videoNext_ = {};
    videoCustomActions_.clear();
    videoSubtitles_.clear();
    videoActiveSub_.clear();
    videoSubIndex_ = 0;
    videoChapters_.clear();
    videoInfoDetails_ = {};
    for (char &ch : videoTitle_)
        if (ch == '\t' || ch == '\n') ch = ' ';  // it goes through the reload stash, a line of tabs
    // The stream's own, then the owner's: a plain property each (headers, agent, a test's vo=null does nothing here).
    video_->setProperty("user-agent", o.userAgent);
    if (!o.identity.empty()) video_->setProperty("audio-client-name", o.identity);
    for (const std::string &pair : o.mpvOptions)
        if (const size_t eq = pair.find('='); eq != std::string::npos && eq > 0) video_->setProperty(pair.substr(0, eq), pair.substr(eq + 1));
    video_->setVolume(o.volume);
    videoFullscreen_ = o.fullscreen;
    videoSentPos_ = videoSentDur_ = -1, videoSentPaused_ = -1;
    videoUrl_ = o.videoUrl.rfind("file://", 0) == 0 ? o.videoUrl.substr(7) : o.videoUrl;
    videoOptions_ = o.mpvOptions;
    if (!o.userAgent.empty()) videoOptions_.push_back("user-agent=" + o.userAgent);
    if (videoBoards_) videoBoards_->clear();  // the app sends this stream's info after Open/Load
    videoInfo_.clear();
    if (videoThumbs_) videoThumbs_->open(videoUrl_, videoOptions_);  // started by the first hover
#ifdef MYSHELL_HAVE_SKIA
    if (videoUi_) videoUi_->resetThumbs();
#endif
    video_->load(videoUrl_, o.start > 1 ? o.start : 0, o.paused, o.audioUrl);
    videoPlace();
    videoFocusUpdate();
    videoMprisSync();
}

void Interface::videoBusRequest(const svc::PlayerRequest &r) {
    using K = svc::PlayerRequest::Kind;
    if (r.kind == K::Open) return videoOpen(r, false);
    if (r.kind == K::OwnerGone) {
        if (r.sender == videoOwner_) videoStop();  // the owner went: no signal, nobody to hear it
        return;
    }
    if (r.kind == K::ApplySettings) {
        if (!video_) return;
        const video::PlayerConfig cfg = video::readPlayerPrefs();
        const video::PrefMap next = video::resolvePrefs(cfg.preset, cfg.custom, uiStatus_.battery.profile == "power-saver");
        for (const video::PlayerOption &o : video::playerOptions()) {
            if (!o.live) continue;
            const auto it = next.find(o.key);
            const std::string val = it != next.end() ? it->second : "";
            if (val.empty() || videoPrefs_[o.key] == val) continue;
            for (const auto &[k, v] : video::mpvOptionFor(o.key, val)) video_->setProperty(k, v);
            videoPrefs_[o.key] = val;
        }
        if (videoBus_) videoBus_->setStreaming(true, videoPrefs_);
        return;
    }
    // Everything else steers the stream of its owner; a call from anyone else is ignored.
    if (!video_ || (r.sender != videoOwner_ && !r.mpris)) return;
    if (r.mpris && r.kind != K::SetPaused && r.kind != K::Seek && r.kind != K::SetVolume && r.kind != K::Close && r.kind != K::Next &&
        r.kind != K::Previous)
        return;  // the media controls steer, nothing more
    switch (r.kind) {
    case K::Load: videoOpen(r, true); return;
    case K::SetPaused: video_->setPaused(r.flag); break;
    case K::Seek: video_->seek(r.number); break;
    case K::SetVolume: video_->setVolume(r.number); break;
    case K::SetFullscreen:
        videoFullscreen_ = r.flag;
        videoPlace(true);
        videoFocusUpdate();
        break;
    case K::SetNeighbours: {
        auto parseTrack = [](const std::string &jsonStr) -> ui::VideoTrackCard {
            ui::VideoTrackCard c;
            if (jsonStr.size() <= 2 || jsonStr == "null") return c;
            const json::Value v = json::parse(jsonStr);
            if (!v.isObject()) return c;
            c.title = v.str("title");
            c.subtitle = v.str("subtitle");
            if (c.subtitle.empty()) c.subtitle = v.str("artists");
            if (c.subtitle.empty()) c.subtitle = v.str("artist");
            c.thumb = v.str("thumb");
            if (c.thumb.empty()) c.thumb = v.str("art");
            if (c.thumb.empty()) c.thumb = v.str("thumbSmall");
            if (c.thumb.empty()) c.thumb = v.str("thumbnail");
            return c;
        };
        videoPrev_ = parseTrack(r.a);
        videoNext_ = parseTrack(r.b);
        if (!r.c.empty() && r.c != "null") {
            const ui::VideoTrackCard cur = parseTrack(r.c);
            if (!cur.title.empty()) videoCur_.title = cur.title;
            if (!cur.subtitle.empty()) videoCur_.subtitle = cur.subtitle;
            if (!cur.thumb.empty()) videoCur_.thumb = cur.thumb;
        }
        videoHasPrev_ = !videoPrev_.title.empty();
        videoHasNext_ = !videoNext_.title.empty();
        break;
    }
    case K::Close:
        // The owner asked: no Closed signal. The media controls' Stop: the owner hears of it.
        if (r.mpris && videoBus_ && !videoOwner_.empty()) videoBus_->closed(videoOwner_, "user");
        videoStop();
        return;
    case K::Next:  // the media controls: the app's queue answers with a Load, as from the player's own buttons
    case K::Previous:
        if (videoBus_ && !videoOwner_.empty()) {
            if (r.kind == K::Next) videoBus_->nextRequested(videoOwner_);
            else videoBus_->previousRequested(videoOwner_);
        }
        break;
    case K::SetInfo:  // the storyboards are used; chapters, a heat map: not drawn yet
        videoInfoSet(r.a);
        break;
    case K::SetHidden:  // the core knows what it shows
    default: break;
    }
    videoView();
    videoFocusUpdate();
    videoMprisSync();
}

// The stream as the system's media player (the player bus's MPRIS): whatever the owner, unless it has its own.
void Interface::videoMprisSync() {
    if (!videoBus_) return;
    svc::PlayerMpris m;
    if (video_ && !videoOwnMpris_) {
        const video::State &st = video_->state();
        m.active = true;
        m.identity = videoIdentity_;
        m.desktop = videoAppId_;
        m.title = videoCur_.title.empty() ? (videoTitle_.empty() ? st.title : videoTitle_) : videoCur_.title;
        m.subtitle = videoCur_.subtitle;
        m.art = videoCur_.thumb;
        if (m.art.rfind("http://", 0) != 0 && m.art.rfind("https://", 0) != 0 && m.art.rfind("file://", 0) != 0)
            m.art = !m.art.empty() && m.art[0] == '/' ? "file://" + m.art : std::string();
        m.track = videoTrack_;
        m.position = st.position, m.duration = st.duration, m.volume = st.volume;
        m.paused = st.paused, m.stopped = st.ended;
        m.canNext = videoHasNext_, m.canPrevious = videoHasPrev_;
    }
    videoBus_->setMpris(m);
}

// What mpv did since the last look, told to the owner.
void Interface::videoReport(const video::State &before, const video::Player::Drained &d) {
    (void)before;
    if (d.loaded || d.state) {
        const video::State &st = video_->state();
        if (st.videoW != videoShape_.first || st.videoH != videoShape_.second) {
            videoShape_ = {st.videoW, st.videoH};
            videoPlace();  // the picture's shape changed
        } else {
            videoView();
        }
    }
    if (d.redraw && videoNode_) host.canvasDamage(videoNode_);
    if (d.failed) host.error("video: playback failed");
    if (d.state || d.ended) videoFocusUpdate();  // paused, ended, loaded: media focus and the screen hold follow
    videoMprisSync();
    if (!videoBus_ || videoOwner_.empty()) return;
    const video::State &st = video_->state();
    const std::string &o = videoOwner_;
    if (d.failed) videoBus_->failed(o);
    if (d.loaded) videoBus_->loaded(o);
    if (st.duration != videoSentDur_ && st.duration > 0) videoSentDur_ = st.duration, videoBus_->duration(o, st.duration);
    if (int(st.paused) != videoSentPaused_) videoSentPaused_ = int(st.paused), videoBus_->paused(o, st.paused);
    if (d.ended) videoBus_->ended(o);
    // The position moves with every frame: four a second is what a seek bar needs.
    const uint64_t now = host.timeMs();
    if (st.position != videoSentPos_ && now - videoSentAt_ >= 250) {
        videoSentPos_ = st.position, videoSentAt_ = now;
        videoBus_->position(o, st.position);
    }
}

std::string Interface::videoMsg(std::string_view args) {
    std::istringstream in{std::string(args)};
    std::string verb;
    in >> verb;
    if (verb == "play") {
        std::string url;
        double start = 0;
        in >> url >> start;
        if (url.empty()) return "video play <file|url> [start]";
        if (url[0] == '/') url = "file://" + url;
        if (!videoEnsure()) return "video: " + (video_ ? video_->why() : std::string("mpv unavailable (libmpv)"));
        videoUrl_ = url.rfind("file://", 0) == 0 ? url.substr(7) : url;
        videoOptions_.clear();
        if (videoBoards_) videoBoards_->clear();
        videoInfo_.clear();
        if (videoThumbs_) videoThumbs_->open(videoUrl_, videoOptions_);
#ifdef MYSHELL_HAVE_SKIA
        if (videoUi_) videoUi_->resetThumbs();
#endif
        ++videoTrack_;
        video_->load(videoUrl_, start, false);
        videoPlace();
        return "playing";
    }
    if (!video_) return verb == "status" || verb.empty() ? "video: idle" : "video: nothing playing";
    if (verb == "pause" || verb == "resume") {
        video_->setPaused(verb == "pause");
    } else if (verb == "seek") {
        double s = 0;
        in >> s;
        video_->seek(s);
    } else if (verb == "volume") {
        double v = 100;
        in >> v;
        video_->setVolume(v);
    } else if (verb == "stop") {
        videoStop();
        return "stopped";
    } else if (verb != "status" && !verb.empty()) {
        return "video play <file|url> [start] | pause | resume | seek <s> | volume <0-100> | stop | status";
    }
    const video::State &s = video_->state();
    std::ostringstream o;
    o << "video: " << (s.loading ? "loading" : s.paused ? "paused" : "playing") << " pos " << s.position << " / " << s.duration << " vol "
      << s.volume << " " << s.videoW << "x" << s.videoH << " frames " << (video_->hasFrame() ? "yes" : "no");
    return o.str();
}

#else

void Interface::videoUnload(std::ostream &) {}
void Interface::videoRestore(std::string_view) {}
bool Interface::videoFdReady(ms_handle) { return false; }
bool Interface::videoPaint(ms_handle, const ms_canvas_target &) { return false; }
bool Interface::videoPointer(double, double) { return false; }
bool Interface::videoButton(uint32_t, bool) { return false; }
bool Interface::videoKey(uint32_t, uint32_t) { return false; }
bool Interface::videoTimer(ms_handle) { return false; }
bool Interface::videoSettled(ms_handle) { return false; }
void Interface::videoSync(const ui::Theme &, double, float) {}
bool Interface::videoFocusWanted() const { return false; }
bool Interface::videoHoldsScreen() const { return false; }
void Interface::videoFocusUpdate() {}
void Interface::videoUiStop() {}
void Interface::videoBusStart() {}
void Interface::videoBusStop() {}
std::string Interface::videoMsg(std::string_view) { return "built without libmpv headers"; }

#endif

}  // namespace stillwater::iface
