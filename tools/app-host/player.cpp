#include "player.hpp"

#include "ui/picture.hpp"
#include "ui/skia_gpu.hpp"
#include "util/json.hpp"
#include "video/player_prefs.hpp"

#include "include/core/SkImageInfo.h"
#include "include/core/SkPixmap.h"

#include <GLES2/gl2.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sys/eventfd.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

namespace swapp {

namespace draw = stillwater::plugins::draw;
namespace json = stillwater::json;
namespace svc = stillwater::svc;
namespace video = stillwater::video;
using draw::S;

namespace {

constexpr int kPreviewW = 168;  // the seek bar's card, logical px (packages/player)

uint64_t idleMs() {  // tests shorten it: STILLWATER_PLAYER_IDLE_S
    static const uint64_t ms = [] {
        const char *s = std::getenv("STILLWATER_PLAYER_IDLE_S");
        return (s && *s ? std::strtoull(s, nullptr, 10) : 10) * 1000;
    }();
    return ms;
}

// power-profiles-daemon's mode, asked as a film starts (nobody there: no).
bool powerSaver() {
    sd_bus *bus = nullptr;
    if (sd_bus_open_system(&bus) < 0) return false;
    sd_bus_set_method_call_timeout(bus, 300000);
    bool saver = false;
    for (const auto &[name, path] : {std::pair{"org.freedesktop.UPower.PowerProfiles", "/org/freedesktop/UPower/PowerProfiles"},
                                     std::pair{"net.hadess.PowerProfiles", "/net/hadess/PowerProfiles"}}) {
        char *mode = nullptr;
        const int r = sd_bus_get_property_string(bus, name, path, name, "ActiveProfile", nullptr, &mode);
        if (r >= 0) saver = mode && std::string(mode) == "power-saver";
        std::free(mode);
        if (r >= 0) break;
    }
    sd_bus_flush_close_unref(bus);
    return saver;
}

video::PrefMap prefsNow() {
    const video::PlayerConfig cfg = video::readPlayerPrefs();
    return video::resolvePrefs(cfg.preset, cfg.custom, powerSaver());
}

std::string localPath(const std::string &url) {
    if (url.rfind("file://", 0) != 0) return url;
    std::string out;
    for (size_t i = 7; i < url.size(); ++i) {
        if (url[i] == '%' && i + 2 < url.size() && std::isxdigit(static_cast<unsigned char>(url[i + 1])) && std::isxdigit(static_cast<unsigned char>(url[i + 2]))) {
            out += char(std::strtol(url.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            out += url[i];
        }
    }
    return out;
}

bool isWeb(const std::string &u) { return u.rfind("http://", 0) == 0 || u.rfind("https://", 0) == 0; }

// swr.h's packing: a text is its length and its bytes.
struct Pack {
    std::string b;
    template <class T> void raw(T v) { b.append(reinterpret_cast<const char *>(&v), sizeof v); }
    void n(size_t v) { raw(uint32_t(v)); }
    void s(const std::string &t) { n(t.size()), b += t; }
};

double clampTo(double v, double lo, double hi) { return std::isfinite(v) ? std::clamp(v, lo, hi) : lo; }

}  // namespace

SystemPlayer::SystemPlayer(draw::Owner &owner) : host_(owner) { idleSince_ = host_.nowMs(); }

SystemPlayer::~SystemPlayer() {
    stop("crashed");  // (nothing is open when it ends by itself)
    bus_.reset();
    if (artFd_ >= 0) ::close(artFd_);
}

bool SystemPlayer::start(std::string &why) {
    auto bus = std::make_unique<svc::PlayerBus>();
    if (!bus->start()) return why = "no session bus", false;
    bus_ = std::move(bus);
    return true;
}

std::array<int, 5> SystemPlayer::fds() const {
    return {bus_ ? bus_->fd() : -1, video_ ? video_->eventFd() : -1, boards_ ? boards_->fd() : -1, thumbs_ ? thumbs_->fd() : -1, artFd_};
}

void SystemPlayer::tell(const char *key, bool yes) {
    for (Event &e : events_)
        if (e.key == key) return void(e.yes = yes);
    events_.push_back({key, yes});
}

int SystemPlayer::timeoutMs(uint64_t now) const {
    if (open()) return -1;
    const uint64_t end = idleSince_ + idleMs();
    return end <= now ? 0 : int(std::min<uint64_t>(end - now, 1000));
}

bool SystemPlayer::idle(uint64_t now) {
    if (open() || hasEvents() || now < idleSince_ + idleMs()) return false;
    if (!bus_ || bus_->leave()) return true;
    idleSince_ = now;
    return false;
}

void SystemPlayer::dispatch(uint64_t now) {
    if (bus_)
        for (const svc::PlayerRequest &r : bus_->take()) request(r);
    if (video_) report(video_->drain(), now);
    if (boards_ && boards_->take()) repaint_ = true;
    if (thumbs_) {
        for (const video::Thumb &t : thumbs_->take()) {
            if (t.w <= 0 || t.h <= 0 || t.px.size() < size_t(t.w) * size_t(t.h) * 4 || !video_) continue;
            const SkImageInfo as = SkImageInfo::Make(t.w, t.h, kRGB_888x_SkColorType, kOpaque_SkAlphaType);
            const double step = std::max(1.0, video_->state().duration / 120.0);
            thumbSeen_[int(std::lround(t.time / step))] = SkImages::RasterFromPixmapCopy(SkPixmap(as, t.px.data(), size_t(t.w) * 4));
            repaint_ = true;
        }
    }
    if (artFd_ >= 0) {
        uint64_t n = 0;
        if (::read(artFd_, &n, sizeof n) > 0) repaint_ = true;
    }
}

void SystemPlayer::window(int w, int h, float scale, bool fullscreen) {
    winW_ = w, winH_ = h, scale_ = scale > 0 ? scale : 1;
    if (fullscreen == fullscreen_) return;
    fullscreen_ = fullscreen;
    tell("player:status");
    if (fullscreen_ != ownerFullscreen_ && owned()) bus_->fullscreen(owner_, fullscreen_);
    ownerFullscreen_ = fullscreen_;
}

std::pair<int, int> SystemPlayer::shape() const {
    return video_ ? std::pair{video_->state().videoW, video_->state().videoH} : std::pair{0, 0};
}

// ---- mpv ----

bool SystemPlayer::ensure() {
    if (video_) return true;
    const video::PrefMap active = prefsNow();
    std::vector<std::string> options;
    for (const auto &[k, v] : video::mpvOptionsFor(active)) options.push_back(k + "=" + v);
    auto p = std::make_unique<video::Player>();
    GLint fbo = 0;
    stillwater::ui::Gpu *gpu = host_.gpu();
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
    const bool ok = p->start(options) && p->initRender();
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(fbo));
    gpu->resetContext();
    if (!ok) return host_.log(3, "video: " + p->why()), false;
    video_ = std::move(p);
    prefs_ = active;
    if (bus_) bus_->setStreaming(true, prefs_);
    tell("player:open");
    return true;
}

void SystemPlayer::stop(const char *reason) {
    if (!video_) return;
    if (reason && owned()) bus_->closed(owner_, reason);
    thumbs_.reset(), thumbSeen_.clear(), thumbAsked_ = -1;
    boards_.reset(), sheets_.clear();
    artFetch_.reset(), arts_.clear();
    preview_.reset(), previewKey_.clear();
    image_.reset(), fresh_ = false;
    for (Texture &t : textures_) {
        if (t.fbo) glDeleteFramebuffers(1, &t.fbo);
        if (t.tex) glDeleteTextures(1, &t.tex);
        t = {};
    }
    video_.reset();
    host_.gpu()->resetContext();
    film_ = {};
    owner_.clear(), identity_.clear(), appId_.clear(), ownMpris_ = false;
    fill_ = filled_ = false, pointer_ = true;
    wantFullscreen_ = false, ownerFullscreen_ = false;
    prefs_.clear();
    if (bus_) bus_->setOwner(""), bus_->setStreaming(false, {});
    mpris();
    idleSince_ = host_.nowMs();
    tell("player:open", false);
}

// The newest picture, as large as the window shows it.
sk_sp<SkImage> SystemPlayer::frame() {
    if (!video_ || winW_ <= 0 || winH_ <= 0) return nullptr;
    const video::State &st = video_->state();
    if (!st.hasVideo || st.videoW <= 0 || st.videoH <= 0) return nullptr;
    int w = winW_, h = winH_;
    const bool fill = fullscreen_ && fill_;
    if (fill != filled_) filled_ = fill, video_->setProperty("panscan", fill ? "1" : "0");
    if (!fill) {
        const double shape = double(st.videoW) / st.videoH;
        if (double(w) / h > shape) w = std::max(1, int(std::lround(h * shape)));
        else h = std::max(1, int(std::lround(w / shape)));
        // The window has the film's shape, to the pixel or so: no hairline beside it.
        if (!fullscreen_ && winW_ - w <= 3 && winH_ - h <= 3) w = winW_, h = winH_;
    }
    if (image_ && !fresh_ && image_->width() == w && image_->height() == h) return image_;
    GLint fbo = 0, vp[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_VIEWPORT, vp);
    Texture &t = textures_[back_];
    if (t.w != w || t.h != h) {
        if (!t.tex) glGenTextures(1, &t.tex), glGenFramebuffers(1, &t.fbo);
        glBindTexture(GL_TEXTURE_2D, t.tex);
        for (const GLenum f : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, f, GL_LINEAR);
        for (const GLenum f : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, f, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
        t.w = w, t.h = h;
    }
    const bool ok = video_->render(t.fbo, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(fbo));
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    host_.gpu()->resetContext();
    fresh_ = false;
    if (!ok) return image_;
    if (sk_sp<SkImage> img = host_.gpu()->borrow(t.tex, 0x8058 /* GL_RGBA8 */, w, h)) image_ = std::move(img), back_ ^= 1;
    return image_;
}

// What mpv did since the last look: for the window, and for the owner.
void SystemPlayer::report(const video::Player::Drained &d, uint64_t now) {
    const video::State &st = video_->state();
    if (d.redraw) fresh_ = repaint_ = true;
    // The position moves with every picture, and the window asks for it as it paints; the rest is news.
    const Seen seen{st.paused, st.loading, st.hasVideo, st.ended, st.duration, st.volume, st.speed, st.videoW, st.videoH};
    if (!(seen == seen_) || d.loaded || d.failed || d.restarted) seen_ = seen, repaint_ = true, tell("player:status");
    if (d.state && !st.hasVideo) repaint_ = true;
    if (d.failed) host_.log(2, "playback failed" + (d.error.empty() ? "" : ": " + d.error));
    if (d.state || d.ended || d.loaded) mpris();
    if (!owned()) return;
    if (d.failed) bus_->failed(owner_);
    if (d.loaded) bus_->loaded(owner_);
    if (st.duration != sentDur_ && st.duration > 0) sentDur_ = st.duration, bus_->duration(owner_, st.duration);
    if (int(st.paused) != sentPaused_) sentPaused_ = int(st.paused), bus_->paused(owner_, st.paused);
    if (d.ended) bus_->ended(owner_);
    if (st.position != sentPos_ && now - sentAt_ >= 250) {  // it moves with every frame: four a second do for a seek bar
        sentPos_ = st.position, sentAt_ = now;
        bus_->position(owner_, st.position);
    }
}

// ---- what is asked over the bus ----

void SystemPlayer::play(const svc::PlayerRequest &r, bool load) {
    const svc::PlayerOptions &o = r.opts;
    if (!ensure()) {
        if (bus_) bus_->failed(r.sender);
        return;
    }
    if (!load) {
        if (owned() && owner_ != r.sender) bus_->closed(owner_, "taken");
        owner_ = o.detached ? std::string() : r.sender;
        if (bus_) bus_->setOwner(owner_), bus_->pauseOthers(o.mprisName, r.sender);
        identity_ = o.identity, appId_ = o.appId, ownMpris_ = !o.mprisName.empty();
    }
    ++track_;
    film_ = {};
    film_.title = o.title.empty() ? o.subtitle : o.title;
    film_.subtitle = o.title.empty() ? std::string() : o.subtitle;
    film_.current = {film_.title, film_.subtitle, o.thumb};
    film_.url = localPath(o.videoUrl);
    film_.options = o.mpvOptions;
    if (!o.userAgent.empty()) film_.options.push_back("user-agent=" + o.userAgent);
    arts_.clear(), sheets_.clear(), thumbSeen_.clear(), thumbAsked_ = -1, preview_.reset(), previewKey_.clear();
    if (boards_) boards_->clear();  // the app sends this one's after Open or Load
    if (thumbs_) thumbs_->open(film_.url, film_.options);
    image_.reset(), fresh_ = false;

    // What the last stream was given is no other's: an app's way out, its cookies, its headers. Only what was given is taken
    // back: an empty referrer would be sent as one.
    for (const std::string &k : given_)
        if (k == "http-header-fields") video_->clearList(k);  // ("" is a list of one empty header, which ends the request there)
        else video_->setProperty(k, k == "cookies" ? "no" : "");
    given_.clear();
    video_->setProperty("user-agent", o.userAgent.empty() ? "libmpv" : o.userAgent);  // (mpv's own)
    video_->setProperty("audio-client-name", o.identity.empty() ? "Video" : o.identity);
    for (const std::string &pair : o.mpvOptions)
        if (const size_t eq = pair.find('='); eq != std::string::npos && eq > 0) {
            const std::string k = pair.substr(0, eq);
            video_->setProperty(k, pair.substr(eq + 1));
            if (k == "http-proxy" || k == "http-header-fields" || k == "referrer" || k == "cookies-file" || k == "cookies") given_.insert(k);
        }
    video_->setVolume(clampTo(o.volume, 0, 100));
    wantFullscreen_ = ownerFullscreen_ = o.fullscreen;
    sentPos_ = sentDur_ = -1, sentPaused_ = -1;
    video_->load(film_.url, o.start > 1 ? o.start : 0, o.paused, o.audioUrl);
    repaint_ = true;
    tell("player:open"), tell("player:film"), tell("player:status");
    mpris();
}

void SystemPlayer::applySettings() {
    if (!video_) return;
    const video::PrefMap next = prefsNow();
    for (const video::PlayerOption &o : video::playerOptions()) {
        if (!o.live) continue;
        const auto it = next.find(o.key);
        const std::string val = it != next.end() ? it->second : "";
        if (val.empty() || prefs_[o.key] == val) continue;
        for (const auto &[k, v] : video::mpvOptionFor(o.key, val)) video_->setProperty(k, v);
        prefs_[o.key] = val;
    }
    if (bus_) bus_->setStreaming(true, prefs_);
}

void SystemPlayer::request(const svc::PlayerRequest &r) {
    using K = svc::PlayerRequest::Kind;
    if (r.kind == K::Open) return play(r, false);
    if (r.kind == K::OwnerGone) {
        if (r.sender == owner_) stop(nullptr);
        return;
    }
    if (r.kind == K::ApplySettings) return applySettings();
    // The rest steers the stream of its owner; from anyone else but the media controls it is ignored.
    if (!video_ || (r.sender != owner_ && !r.mpris)) return;
    switch (r.kind) {
    case K::SetPaused: video_->setPaused(r.flag); break;
    case K::Seek: video_->seek(std::max(0.0, clampTo(r.number, 0, 1e9))); break;
    case K::SetVolume: video_->setVolume(clampTo(r.number, 0, 100)); break;
    case K::Next:
        if (owned()) bus_->nextRequested(owner_);
        break;
    case K::Previous:
        if (owned()) bus_->previousRequested(owner_);
        break;
    case K::Close:  // by its owner: nobody is told. By the media controls' Stop: the owner is.
        stop(r.mpris ? "user" : nullptr);
        return;
    default: {
        if (r.mpris) return;  // they steer, nothing more
        if (r.kind == K::Load) return play(r, true);
        if (r.kind == K::SetFullscreen) wantFullscreen_ = ownerFullscreen_ = r.flag;
        if (r.kind == K::SetInfo) info(r.a);
        if (r.kind == K::SetNeighbours) {
            const auto track = [](const std::string &text) {
                Track t;
                if (text.size() <= 2 || text == "null") return t;
                const json::Value v = json::parse(text);
                if (!v.isObject()) return t;
                const auto first = [&](std::initializer_list<const char *> keys) {
                    for (const char *k : keys)
                        if (std::string s = v.str(k); !s.empty()) return s;
                    return std::string();
                };
                return Track{v.str("title"), first({"subtitle", "artists", "artist"}), first({"thumb", "art", "thumbSmall", "thumbnail"})};
            };
            film_.previous = track(r.a), film_.next = track(r.b);
            const Track cur = track(r.c);
            if (!cur.title.empty()) film_.current.title = cur.title;
            if (!cur.subtitle.empty()) film_.current.subtitle = cur.subtitle;
            if (!cur.art.empty()) film_.current.art = cur.art;
        }
        tell("player:film");
    }
    }
    repaint_ = true;
    mpris();
}

// What the app says about it (SetInfo): titles, its buttons, subtitles, chapters, the seek bar's sheets.
void SystemPlayer::info(const std::string &text) {
    if (!boards_) {
        auto b = std::make_unique<svc::Storyboards>();
        if (b->start()) boards_ = std::move(b);
    }
    if (boards_) boards_->set(text);
    const json::Value v = json::parse(text);
    if (!v.isObject()) return;
    const auto yes = [](const json::Value *b) { return b && b->kind == json::Value::Bool && b->b; };
    const auto list = [&](const char *key) -> const std::vector<json::Value> * {
        const json::Value *a = v.get(key);
        return a && a->isArray() ? &a->a : nullptr;
    };
    for (const char *k : {"art", "thumb", "thumbnail", "thumbSmall"})
        if (std::string s = v.str(k); !s.empty()) {
            film_.current.art = std::move(s);
            break;
        }
    std::string sub = v.str("subtitle");
    if (const std::string heading = v.str("heading"); !heading.empty()) {
        const std::string line = v.str("episodeLine"), name = v.str("episodeName");
        film_.title = film_.current.title = heading;
        // (An episode's own line; else what goes with any heading.)
        if (!line.empty() || !name.empty()) sub = line + (line.empty() || name.empty() ? "" : " \xc2\xb7 ") + name;
        film_.subtitle = film_.current.subtitle = sub;
    } else if (!sub.empty()) {
        film_.subtitle = film_.current.subtitle = sub;
    }

    film_.actions.clear();
    if (const auto *a = list("actions")) {
        for (const auto &i : *a)
            if (i.isObject() && !i.str("id").empty() && !i.str("icon").empty() && film_.actions.size() < 8)
                film_.actions.push_back({i.str("id"), i.str("icon"), i.str("label"), yes(i.get("checked"))});
    } else {  // an older Watchlist's
        if (const json::Value *w = v.get("watched"); w && w->kind == json::Value::Bool)
            film_.actions.push_back({"toggleWatched", w->b ? "check_circle" : "radio_button_unchecked", w->b ? "Watched" : "Mark watched", w->b});
        if (const json::Value *l = v.get("liked"); l && l->kind == json::Value::Bool)
            film_.actions.push_back({"toggleLiked", l->b ? "thumb_up" : "thumb_up_off_alt", l->b ? "Liked" : "Like", l->b});
    }

    if (const auto *a = list("subtitles")) {
        // Sent again with every change of the rest: mpv is given only what is new.
        std::vector<Subtitle> next;
        for (size_t i = 0; i < a->size() && i < 200; ++i) {
            const auto &s = (*a)[i];
            if (!s.isObject()) continue;
            Subtitle t{"x" + std::to_string(i), s.str("name"), s.str("lang"), s.str("url")};
            if (t.name.empty()) t.name = t.lang.empty() ? "Subtitle " + std::to_string(i + 1) : t.lang;
            next.push_back(std::move(t));
        }
        for (const Subtitle &t : next)
            if (!t.url.empty() && std::none_of(film_.subtitles.begin(), film_.subtitles.end(), [&](const Subtitle &o) { return o.url == t.url; }))
                video_->addSubtitle(t.url, t.name, t.lang, false);
        film_.subtitles = std::move(next);
    } else {
        film_.subtitles.clear();
    }

    film_.chapters.clear();
    if (const auto *a = list("chapters"))
        for (const auto &c : *a)
            if (c.isObject() && film_.chapters.size() < 1000) film_.chapters.push_back({clampTo(c.num("start"), 0, 1e9), c.str("title")});

    film_.details = {v.str("description"), v.str("channel"), v.str("published"), uint64_t(clampTo(v.num("views"), 0, 1e15))};
    if (film_.details.channel.empty()) film_.details.channel = v.str("uploader");
}

void SystemPlayer::mpris() {
    if (!bus_) return;
    svc::PlayerMpris m;
    if (video_ && !ownMpris_) {
        const video::State &st = video_->state();
        m.active = true;
        m.identity = identity_, m.desktop = appId_;
        m.title = !film_.current.title.empty() ? film_.current.title : !film_.title.empty() ? film_.title : st.title;
        m.subtitle = film_.current.subtitle;
        m.art = film_.current.art;
        if (!isWeb(m.art) && m.art.rfind("file://", 0) != 0) m.art = !m.art.empty() && m.art[0] == '/' ? "file://" + m.art : std::string();
        m.track = track_;
        m.position = st.position, m.duration = st.duration, m.volume = st.volume;
        m.paused = st.paused, m.stopped = st.ended;
        m.canNext = !film_.next.title.empty(), m.canPrevious = !film_.previous.title.empty();
    }
    bus_->setMpris(m);
}

// ---- pictures ----

sk_sp<SkImage> SystemPlayer::art(const std::string &url) {
    if (url.empty()) return nullptr;
    if (auto it = arts_.find(url); it != arts_.end()) return it->second;
    std::string path = url;
    if (isWeb(url)) {
        if (artFd_ < 0) artFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (!artFetch_)
            artFetch_ = std::make_unique<svc::ArtCache>([fd = artFd_] { ::eventfd_write(fd, 1); });
        path = artFetch_->resolve(url);
        if (path.empty()) return nullptr;  // on its way: the window is painted again then
    }
    path = localPath(path);
    if (path.empty() || path[0] != '/') return nullptr;
    if (arts_.size() > 20) arts_.clear();
    return arts_[url] = stillwater::ui::picture::ofFile(path, {.most = 2048});
}

// The app's sheets first; else, from a file here, frames of it (a stream would cost a second connection); else nothing.
sk_sp<SkImage> SystemPlayer::preview(double seconds) {
    if (!video_ || !(video_->state().duration > 0)) return nullptr;
    const double duration = video_->state().duration;
    seconds = clampTo(seconds, 0, duration);
    if (const auto board = boards_ ? boards_->pick(double(kPreviewW) * scale_) : nullptr) {
        const svc::Tile t = board->at(seconds);
        if (t.sheet < 0) return preview_;
        const std::string path = boards_->sheetPath(*board, t.sheet);
        if (path.empty()) return preview_;  // the last one stays up while the sheet is coming
        const std::string key = path + '\n' + std::to_string(t.x) + ' ' + std::to_string(t.y);
        if (key == previewKey_) return preview_;
        auto it = sheets_.find(path);
        if (it == sheets_.end()) {
            if (sheets_.size() > 6) sheets_.clear();  // a long film's are hundreds of MB
            it = sheets_.emplace(path, stillwater::ui::picture::ofFile(path)).first;
        }
        if (!it->second) return preview_;
        SkIRect part = t.w > 0 && t.h > 0 ? SkIRect::MakeXYWH(t.x, t.y, t.w, t.h) : it->second->bounds();
        if (!part.intersect(it->second->bounds())) return preview_;
        if (sk_sp<SkImage> cut = it->second->makeSubset(nullptr, part, {})) preview_ = std::move(cut), previewKey_ = key;
        return preview_;
    }
    if (film_.url.empty() || film_.url[0] != '/') return nullptr;
    if (!thumbs_) {
        auto t = std::make_unique<video::Thumbnailer>();
        if (!t->start()) return nullptr;
        t->open(film_.url, film_.options);
        thumbs_ = std::move(t);
    }
    const double step = std::max(1.0, duration / 120.0);
    const int b = int(std::lround(seconds / step));
    if (!thumbSeen_.count(b) && b != thumbAsked_) thumbAsked_ = b, thumbs_->request(b * step);
    for (int d = 0; d <= 6; ++d)  // the nearest there is, till the right one comes
        for (const int s : {b - d, b + d})
            if (auto it = thumbSeen_.find(s); it != thumbSeen_.end()) return it->second;
    return nullptr;
}

// ---- the package's calls ----

int64_t SystemPlayer::give(const sk_sp<SkImage> &img, swr_out *out) {
    if (!img) return swr_out_str(out, S(std::string("0 0"))), 0;
    swr_out_str(out, S(std::to_string(img->width()) + " " + std::to_string(img->height())));
    return int64_t(draw::giveImage(host_, img));
}

std::string SystemPlayer::packed() const {
    Pack p;
    p.n(track_);
    const std::string &own = video_->state().title;  // the file's
    p.s(film_.title.empty() ? own : film_.title), p.s(film_.subtitle);
    const bool prev = !film_.previous.title.empty(), next = !film_.next.title.empty();
    p.n((prev ? 1 : 0) | (next ? 2 : 0) | (film_.details.any() ? 4 : 0));
    p.s(film_.previous.title), p.s(film_.previous.subtitle), p.s(film_.next.title), p.s(film_.next.subtitle);
    p.s(film_.details.description), p.s(film_.details.channel), p.s(film_.details.published), p.raw(film_.details.views);
    p.s(film_.subtitleShown);
    p.n(film_.actions.size());
    for (const Action &a : film_.actions) p.s(a.id), p.s(a.icon), p.s(a.label), p.n(a.checked);
    p.n(film_.subtitles.size());
    for (const Subtitle &s : film_.subtitles) p.s(s.id), p.s(s.name);
    p.n(film_.chapters.size());
    for (const Chapter &c : film_.chapters) p.raw(c.start), p.s(c.title);
    return std::move(p.b);
}

int64_t SystemPlayer::call(uint32_t op, double a, const std::string &text, swr_out *out) {
    if (op == SWR_PLAYER_POINTER) return pointer_ = a != 0, 0;
    if (!video_) return 0;
    const video::State &st = video_->state();
    switch (op) {
    case SWR_PLAYER_STATUS: {
        char b[160];
        std::snprintf(b, sizeof b, "%.3f %.3f %.2f %.3f %d", st.position, st.duration, st.volume, st.speed > 0 ? st.speed : 1.0,
                      (st.paused ? 1 : 0) | (st.loading ? 2 : 0) | (st.hasVideo ? 4 : 0) | (fullscreen_ ? 8 : 0) | (fill_ ? 16 : 0));
        swr_out_str(out, {b, std::char_traits<char>::length(b)});
        return 1;
    }
    case SWR_PLAYER_STREAM: {
        const std::string b = packed();
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
        return 1;
    }
    case SWR_PLAYER_FRAME: return give(frame(), out);
    case SWR_PLAYER_ART: return give(art(a == 1 ? film_.previous.art : a == 2 ? film_.next.art : film_.current.art), out);
    case SWR_PLAYER_PREVIEW: return give(preview(a), out);
    case SWR_PLAYER_PAUSED: video_->setPaused(a != 0); break;
    case SWR_PLAYER_SEEK: video_->seek(clampTo(a, 0, st.duration > 0 ? st.duration : 1e9)); break;
    case SWR_PLAYER_STEP: video_->seek(clampTo(a, -1e6, 1e6), false); break;
    case SWR_PLAYER_VOLUME: video_->setVolume(clampTo(a, 0, 100)); break;
    case SWR_PLAYER_SPEED: video_->setSpeed(clampTo(a, 0.25, 4)); break;
    case SWR_PLAYER_FULLSCREEN: wantFullscreen_ = a != 0; break;
    case SWR_PLAYER_FILL: fill_ = a != 0, fresh_ = repaint_ = true, tell("player:status"); break;
    case SWR_PLAYER_PREVIOUS:
        if (owned()) bus_->previousRequested(owner_);
        break;
    case SWR_PLAYER_NEXT:
        if (owned()) bus_->nextRequested(owner_);
        break;
    case SWR_PLAYER_ACTION:
        if (owned() && std::any_of(film_.actions.begin(), film_.actions.end(), [&](const Action &x) { return x.id == text; })) bus_->action(owner_, text, "");
        break;
    case SWR_PLAYER_SUBTITLE: {
        const auto it = std::find_if(film_.subtitles.begin(), film_.subtitles.end(), [&](const Subtitle &s) { return s.id == text; });
        film_.subtitleShown = it == film_.subtitles.end() ? "no" : it->id;
        if (it == film_.subtitles.end()) video_->setSubtitle("no");
        else if (!it->url.empty()) video_->addSubtitle(it->url, it->name, it->lang, true);
        tell("player:film");
        break;
    }
    case SWR_PLAYER_CLOSE: stop("user"); break;
    default: return -1;
    }
    return 0;
}

}  // namespace swapp
