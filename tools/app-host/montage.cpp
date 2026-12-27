#include "montage.hpp"

#include "ui/skia_gpu.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkStream.h"
#include "include/encode/SkPngEncoder.h"

#include <GLES2/gl2.h>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <poll.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

namespace swapp::montage {

namespace draw = stillwater::plugins::draw;
namespace json = stillwater::json;

namespace {

constexpr int kPreviewHeight = 540, kSourceHeight = 1080;
constexpr size_t kMaxSources = 256, kMaxQueued = 2000;

// Containers that hold their own streams and name no other file (hls, dash, concat, sdp, image sequences... do).
const std::string kFormats =
    "matroska,webm,mov,mp4,m4a,3gp,3g2,mj2,avi,mpegts,mpeg,mpegvideo,flv,ogg,asf,wav,w64,aiff,flac,mp3,aac,ac3,eac3,amr,caf,gif,h264,hevc,av1,obu,ivf,mxf,"
    "dv,nut,rm,wv,tta,ape,au,png_pipe";

swr_str S(const std::string &s) { return {s.data(), s.size()}; }

int64_t monoMs() {
    timespec t{};
    ::clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

struct Fd {
    int fd = -1;
    explicit Fd(int f = -1) : fd(f) {}
    ~Fd() { reset(); }
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;
    void reset(int f = -1) {
        if (fd >= 0) ::close(fd);
        fd = f;
    }
};

// A pipe whose ends are clear of the numbers a child gets.
bool pipeOf(Fd &r, Fd &w) {
    int p[2];
    if (::pipe2(p, O_CLOEXEC) != 0) return false;
    r.reset(::fcntl(p[0], F_DUPFD_CLOEXEC, 10));
    w.reset(::fcntl(p[1], F_DUPFD_CLOEXEC, 10));
    ::close(p[0]), ::close(p[1]);
    return r.fd >= 0 && w.fd >= 0;
}

constexpr int kGiven = 700;  // the first descriptor given to a child is this one there, the next 701...
std::string given(size_t i) { return "/proc/self/fd/" + std::to_string(kGiven + int(i)); }

// Runs a program with `fds` given to it, hands its output to `read` as it comes, and waits for its end. "" or why it failed
// (its last line of complaint). `stop` or `seconds` over: it and its children are killed.
std::string run(std::vector<std::string> args, const std::vector<int> &fds, int seconds, const std::atomic<bool> &stop,
                const std::function<void(const char *, size_t)> &read) {
    Fd outR, outW, errR, errW, endR, endW;
    if (!pipeOf(outR, outW) || !pipeOf(errR, errW) || !pipeOf(endR, endW)) return std::strerror(errno);
    // The process has SIGCHLD ignored (main.cpp), so no exit status reaches wait(): a shell writes it down.
    const std::string name = args[0];
    args.insert(args.begin(), {"/bin/sh", "-c", "\"$@\"; echo $? >&3", "sh"});
    std::vector<char *> argv;
    for (auto &a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    ::posix_spawn_file_actions_init(&fa);
    ::posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    ::posix_spawn_file_actions_adddup2(&fa, outW.fd, 1);
    ::posix_spawn_file_actions_adddup2(&fa, errW.fd, 2);
    ::posix_spawn_file_actions_adddup2(&fa, endW.fd, 3);
    for (size_t i = 0; i < fds.size(); ++i) ::posix_spawn_file_actions_adddup2(&fa, fds[i], kGiven + int(i));
    posix_spawnattr_t at;
    ::posix_spawnattr_init(&at);
    sigset_t defaults, none;
    ::sigemptyset(&defaults), ::sigemptyset(&none);
    ::sigaddset(&defaults, SIGCHLD), ::sigaddset(&defaults, SIGPIPE);
    ::posix_spawnattr_setsigdefault(&at, &defaults);
    ::posix_spawnattr_setsigmask(&at, &none);
    ::posix_spawnattr_setpgroup(&at, 0);
    ::posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETPGROUP);
    pid_t pid = -1;
    const int rc = ::posix_spawn(&pid, argv[0], &fa, &at, argv.data(), environ);
    ::posix_spawn_file_actions_destroy(&fa);
    ::posix_spawnattr_destroy(&at);
    if (rc != 0) return std::strerror(rc);
    outW.reset(), errW.reset(), endW.reset();

    std::string err, end;
    const int64_t until = monoMs() + int64_t(seconds) * 1000;
    pollfd p[3] = {{outR.fd, POLLIN, 0}, {errR.fd, POLLIN, 0}, {endR.fd, POLLIN, 0}};
    char buf[65536];
    while (p[0].fd >= 0 || p[1].fd >= 0 || p[2].fd >= 0) {
        if (stop || (seconds > 0 && monoMs() > until)) {
            ::kill(-pid, SIGKILL);
            return stop ? "stopped" : name + " took too long";
        }
        if (::poll(p, 3, 100) <= 0) continue;
        for (int i = 0; i < 3; ++i) {
            if (p[i].fd < 0 || !p[i].revents) continue;
            const ssize_t n = ::read(p[i].fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) p[i].fd = -1;
            else if (i == 0) read(buf, size_t(n));
            else if (i == 1) err = (err + std::string(buf, size_t(n))).substr(err.size() + size_t(n) > 8192 ? err.size() + size_t(n) - 8192 : 0);
            else end.append(buf, size_t(n));
        }
    }
    if (end == "0\n") return {};
    if (end == "127\n") return name + " isn't installed";
    while (!err.empty() && (err.back() == '\n' || err.back() == ' ')) err.pop_back();
    if (const size_t nl = err.rfind('\n'); nl != std::string::npos) err = err.substr(nl + 1);
    return err.empty() ? name + " failed" : err;
}

std::vector<std::string> join(std::vector<std::string> a, const std::vector<std::string> &b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

const std::vector<std::string> kInput = {"-protocol_whitelist", "file", "-format_whitelist", kFormats};

double finite(double v, double lo, double hi) { return std::isfinite(v) ? std::clamp(v, lo, hi) : lo; }

}  // namespace

namespace {

// What "swfile://<n>" is; asked on mpv's threads.
struct Served {
    std::mutex lock;
    uint64_t next = 1;
    std::map<uint64_t, int> fds;
} served;

int openServed(uint64_t n) {
    std::lock_guard l(served.lock);
    const auto it = served.fds.find(n);
    return it == served.fds.end() ? -1 : ::fcntl(it->second, F_DUPFD_CLOEXEC, 10);
}

}  // namespace

Montage::Source::Source(int f) : fd(f) {
    std::lock_guard l(served.lock);
    number = served.next++;
    served.fds[number] = fd;
}

void Montage::Source::become(int f) {
    std::lock_guard l(served.lock);
    ::close(fd);
    served.fds[number] = fd = f;
}

Montage::Source::~Source() {
    std::lock_guard l(served.lock);
    served.fds.erase(number);
    ::close(fd);
}

Montage::Save::~Save() {
    stop = true;
    if (thread.joinable()) thread.join();
}

Montage::Montage(Folders &folders, draw::Owner &owner) : folders_(folders), owner_(owner) { wake_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC); }

Montage::~Montage() {
    if (saving() && !save_->over) {  // the process ends: half a file is of no use
        save_->stop = true;
        save_->thread.join();
        folders_.removeCreated(save_->folder, save_->path);
    }
    save_.reset();
    {
        std::lock_guard l(lock_);
        stop_ = true;
    }
    more_.notify_all();
    for (auto &t : workers_) t.join();
    image_.reset();
    player_.reset();
    listener_.reset();
    for (const Texture &t : textures_) {
        if (t.fbo) glDeleteFramebuffers(1, &t.fbo);
        if (t.tex) glDeleteTextures(1, &t.tex);
    }
    ::close(wake_);
}

std::vector<int> Montage::fds() const {
    return {wake_, player_ ? player_->eventFd() : -1, listener_ ? listener_->eventFd() : -1};
}

void Montage::tell(const std::string &key, int64_t n) {
    for (Event &e : events_)
        if (e.key == key && !e.isBool) return void(e.n = n);
    events_.push_back({key, false, n});
}

void Montage::tellBool(const std::string &key, bool yes) { events_.push_back({key, true, yes}); }

std::vector<Montage::Event> Montage::takeEvents() { return std::exchange(events_, {}); }

// ---- the workers ----

uint32_t Montage::queue(Job j) {
    if (j.kind != Job::Probe) j.id = next_++;
    const uint32_t id = j.id;
    {
        std::lock_guard l(lock_);
        // What a source is comes before pictures of others.
        if (j.kind == Job::Probe) jobs_.push_front(std::move(j));
        else jobs_.push_back(std::move(j));
    }
    if (workers_.size() < 3) workers_.emplace_back([this] { work(); });
    more_.notify_one();
    return id;
}

void Montage::work() {
    for (;;) {
        Job j;
        {
            std::unique_lock l(lock_);
            more_.wait(l, [&] { return stop_ || !jobs_.empty(); });
            if (stop_) return;
            j = std::move(jobs_.front());
            jobs_.pop_front();
        }
        Result r = make(j, stop_);
        r.job = std::move(j);
        std::lock_guard l(lock_);
        finished_.push_back(std::move(r));
        ::eventfd_write(wake_, 1);
    }
}

namespace {

constexpr int kPictureSide = 3840;
constexpr double kPictureSeconds = 3600;  // how long a clip of one may be

bool isPicture(int fd) {
    unsigned char b[12] = {};
    if (::pread(fd, b, sizeof b, 0) != ssize_t(sizeof b)) return false;
    return !std::memcmp(b, "\x89PNG", 4) || !std::memcmp(b, "\xff\xd8\xff", 3) || (!std::memcmp(b, "RIFF", 4) && !std::memcmp(b + 8, "WEBP", 4)) || !std::memcmp(b, "BM", 2);
}

// A picture as ffmpeg and mpv get it, whatever it was: turned as its EXIF says, at most kPictureSide px, even sides, on black,
// a PNG in memory. -1 and why not.
int pictureFile(int fd, SourceInfo &info, std::string &why) {
    struct stat st;
    if (::fstat(fd, &st) != 0 || st.st_size > (200 << 20)) return why = "too big a picture", -1;
    sk_sp<SkData> data = SkData::MakeUninitialized(size_t(st.st_size));
    for (size_t at = 0; at < data->size();) {
        const ssize_t n = ::pread(fd, static_cast<char *>(data->writable_data()) + at, data->size() - at, off_t(at));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return why = "it can't be read", -1;
        at += size_t(n);
    }
    const sk_sp<SkImage> img = SkImages::DeferredFromEncodedData(std::move(data));
    if (!img) return why = "not a picture this can read", -1;
    if (int64_t(img->width()) * img->height() > 200'000'000) return why = "too big a picture", -1;
    const double k = std::min(1.0, double(kPictureSide) / std::max(img->width(), img->height()));
    const int w = std::max(2, int(img->width() * k) & ~1), h = std::max(2, int(img->height() * k) & ~1);
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType, SkColorSpace::MakeSRGB()))) return why = "too big a picture", -1;
    bm.eraseColor(SK_ColorBLACK);
    SkCanvas(bm).drawImageRect(img, SkRect::MakeIWH(w, h), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
    SkDynamicMemoryWStream png;
    SkPngEncoder::Options o;
    o.fZLibLevel = 1;
    SkPixmap pm;
    if (!bm.peekPixels(&pm) || !SkPngEncoder::Encode(&png, SkPixmap(pm.info().makeAlphaType(kOpaque_SkAlphaType), pm.addr(), pm.rowBytes()), o)) return why = "it can't be read", -1;
    const sk_sp<SkData> bytes = png.detachAsData();
    const int m = ::memfd_create("picture", MFD_CLOEXEC);
    for (size_t at = 0; m >= 0 && at < bytes->size();) {
        const ssize_t n = ::write(m, bytes->bytes() + at, bytes->size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return why = "no memory for it", ::close(m), -1;
        at += size_t(n);
    }
    if (m < 0) return why = std::strerror(errno), -1;
    info.ok = info.hasVideo = info.still = true;
    info.duration = kPictureSeconds;
    info.width = w, info.height = h, info.videoStreams = 1;
    return m;
}

}  // namespace

Montage::Result Montage::make(const Job &j, const std::atomic<bool> &stop) {
    Result r;
    const std::vector<int> fd{j.source->fd};
    std::string out;
    auto keep = [&](const char *p, size_t n) {
        if (out.size() < (64u << 20)) out.append(p, n);
    };
    if (j.kind == Job::Probe) {
        if (isPicture(fd[0])) {
            r.picture = pictureFile(fd[0], r.info, r.why);
            return r;
        }
        r.why = run(join(join({"ffprobe", "-v", "error"}, kInput), {"-of", "flat", "-show_streams", "-show_format", "-i", given(0)}), fd, 60, stop, keep);
        if (r.why.empty() && !(r.info = readProbe(out)).ok) r.why = "nothing in it plays";
        return r;
    }
    const std::vector<std::string> ff = join({"ffmpeg", "-nostdin", "-v", "error"}, kInput);
    if (j.kind == Job::Still) {
        r.why = run(join(ff, {"-ss", num(j.source->info.still ? 0 : j.seconds), "-i", given(0), "-map", "0:v:0", "-frames:v", "1", "-vf",
                              "scale=" + std::to_string(j.width) + ":" + std::to_string(j.height) + ",format=rgba", "-f", "rawvideo", "-"}),
                    fd, 60, stop, keep);
        r.data = std::move(out);
        if (r.why.empty() && r.data.size() < size_t(j.width) * size_t(j.height) * 4) r.why = "no picture there";
        return r;
    }
    // Peaks: the loudest sample of each stretch, of the sound as one channel at 8000 Hz.
    const double stretch = 8000.0 / j.perSecond;
    size_t samples = 0;
    int loudest = 0;
    char half = 0;
    bool haveHalf = false;
    r.why = run(join(ff, {"-i", given(0), "-map", "0:a:0", "-ac", "1", "-ar", "8000", "-f", "s16le", "-"}), fd, 1800, stop, [&](const char *p, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            if (!haveHalf) {
                half = p[i], haveHalf = true;
                continue;
            }
            haveHalf = false;
            loudest = std::max(loudest, std::abs(int(int16_t(uint16_t(uint8_t(half)) | uint16_t(uint8_t(p[i])) << 8))));
            if (double(++samples) >= stretch * double(r.data.size() + 1)) r.data += char(std::min(255, loudest / 128)), loudest = 0;
        }
    });
    if (r.why.empty() && r.data.empty()) r.why = "no sound in it";
    return r;
}

// ---- the preview ----

Lookup Montage::lookup() const {
    return [this](uint32_t id) -> const SourceInfo * {
        const auto it = sources_.find(id);
        return it == sources_.end() ? nullptr : &it->second->info;
    };
}

std::string Montage::timelineOf(const json::Value &v, Timeline &t, std::map<uint32_t, SourceRef> &uses) const {
    if (std::string why = parse(v, lookup(), t); !why.empty()) return why;
    auto use = [&](uint32_t id) { uses[id] = sources_.at(id); };
    for (const Section &s : t.sections)
        for (const Clip &c : s.clips) use(c.source);
    for (const Sound &s : t.sounds) use(s.source);
    return {};
}

namespace {

// What every mpv here is told: nothing beside the file is opened, and only kFormats. (References stay allowed, and "unsafe"
// ones: an EDL of ours is one and may name swfile:// only so. See Player::serveFiles for why no other list gets that far.)
std::vector<std::string> playerOptions() {
    return {"keep-open=always", "hr-seek=yes", "audio-display=no", "audio-fallback-to-null=yes", "ordered-chapters=no", "autoload-files=no", "sub-auto=no",
            "sid=no", "load-unsafe-playlists=yes", "config=no", "audio-client-name=Stillwater", "demuxer-lavf-o-append=format_whitelist=" + kFormats,
            "demuxer-lavf-o-append=protocol_whitelist=file"};
}

}  // namespace

bool Montage::startPlayer(std::string &why) {
    if (player_) return true;
    auto p = std::make_unique<stillwater::video::Player>();
    GLint fbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
    const bool ok = p->start(playerOptions()) && p->serveFiles(openServed) && p->initRender();
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(fbo));
    owner_.gpu()->resetContext();
    if (!ok) {
        why = p->why();
        return false;
    }
    p->setMuted(muted_);
    player_ = std::move(p);
    return true;
}

void Montage::load(double at) {
    Shown &s = *shown_;
    seeking_ = true, pending_ = -1, backNew_ = false;
    error_.clear();
    if (!s.graph) {
        if (s.source->info.still) at = 0, wantPlay_ = false;  // nothing to play
        position_ = std::clamp(at, 0.0, s.source->info.duration);
        player_->setProperty("external-files", "");  // a graph's
        player_->load(s.source->url(), position_, !wantPlay_);
        return;
    }
    const Lookup of = [&](uint32_t id) -> const SourceInfo * {
        const auto it = s.uses.find(id);
        return it == s.uses.end() ? nullptr : &it->second->info;
    };
    const Graph g = compile(s.timeline, of, at, Target::Preview, kPreviewHeight);
    if (g.empty()) {
        seeking_ = false, wantPlay_ = false;
        image_.reset();
        player_->stop();
        return;
    }
    s.base = position_ = g.from;
    s.end = g.from + g.duration;
    s.width = g.width, s.height = g.height;
    std::vector<std::string> urls;
    for (const Input &i : g.inputs) urls.push_back(i.still ? s.uses.at(i.source)->url() : edl(s.uses.at(i.source)->url(), i, s.uses.at(i.source)->info.begins));
    player_->loadGraph(urls, g.filter, g.hasAudio, !wantPlay_);
}

void Montage::seekTo(double seconds) {
    if (!shown_ || (!shown_->graph && shown_->source->info.still)) return;
    // The playhead is there now; the picture follows, one load or seek at a time.
    position_ = std::clamp(seconds, 0.0, shown_->graph ? shown_->end : shown_->source->info.duration);
    tell("montage:status", ++serial_);
    if (seeking_) {
        pending_ = position_;
        return;
    }
    if (shown_->graph) return load(position_);
    seeking_ = true, backNew_ = false;
    player_->seekExact(position_);
}

void Montage::seekDone() {
    seeking_ = false;
    if (pending_ >= 0) seekTo(std::exchange(pending_, -1));
}

void Montage::play() {
    if (!shown_ || !player_ || (!shown_->graph && shown_->source->info.still)) return;
    unlisten();
    wantPlay_ = true;
    if (shown_->graph) {
        if (position_ >= shown_->end - 0.05) seekTo(0);
    } else if (position_ < shown_->from - 0.05 || position_ >= shown_->to - 0.05) {
        seekTo(shown_->from);
    }
    player_->setPaused(false);
    tell("montage:status", ++serial_);
}

void Montage::pause() {
    if (!shown_ || !player_) return;
    wantPlay_ = false;
    player_->setPaused(true);
    tell("montage:status", ++serial_);
}

void Montage::hide() {
    if (!shown_) return;
    player_->stop();
    shown_.reset();
    image_.reset();
    wantPlay_ = seeking_ = backNew_ = false;
    pending_ = -1, position_ = 0;
    error_.clear();
    tell("montage:status", ++serial_);
}

void Montage::unlisten() {
    if (!listening_) return;
    listening_ = false;
    listener_->stop();
    tellBool("montage:listening", false);
}

// mpv has a picture: into the texture that isn't shown.
void Montage::drawFrame() {
    Shown &s = *shown_;
    const auto &st = player_->state();
    if (!s.graph) {
        if (st.videoW <= 0 || st.videoH <= 0) return;
        const double k = std::min(1.0, double(kSourceHeight) / st.videoH);
        s.width = std::max(2, int(std::lround(st.videoW * k))), s.height = std::max(2, int(std::lround(st.videoH * k)));
    }
    GLint fbo = 0, vp[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_VIEWPORT, vp);
    Texture &t = textures_[back_];
    if (t.w != s.width || t.h != s.height) {
        if (!t.tex) glGenTextures(1, &t.tex), glGenFramebuffers(1, &t.fbo);
        glBindTexture(GL_TEXTURE_2D, t.tex);
        for (const GLenum f : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, f, GL_LINEAR);
        for (const GLenum f : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, f, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, s.width, s.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
        t.w = s.width, t.h = s.height;
    }
    backNew_ = player_->render(t.fbo, t.w, t.h);
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(fbo));
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    owner_.gpu()->resetContext();
}

void Montage::drainPreview() {
    const auto d = player_->drain();
    if (!shown_) return;
    Shown &s = *shown_;
    const auto &st = player_->state();
    if (d.redraw) drawFrame();
    if (d.failed) {
        error_ = d.error.empty() ? "it can't be played" : d.error;
        pending_ = -1, wantPlay_ = false;
        seekDone();
        tell("montage:status", ++serial_);
        return;
    }
    if (d.restarted) error_.clear();
    const bool settled = d.restarted || d.refused;
    if (settled) seekDone();
    // While a new load or seek is under way what comes belongs to the old place.
    if (!seeking_ && backNew_) {
        const Texture &t = textures_[back_];
        if (sk_sp<SkImage> img = owner_.gpu()->borrow(t.tex, 0x8058 /* GL_RGBA8 */, t.w, t.h)) {
            image_ = std::move(img);
            back_ ^= 1;
            tell("montage:frame", ++serial_);
        }
        backNew_ = false;
    }
    if (!d.state && !d.ended) return;
    if (!seeking_) {
        const double was = position_;
        position_ = s.base + st.position;
        if (s.graph) position_ = std::min(position_, s.end);
        const bool over = st.ended || (!s.graph && s.to > s.from && position_ >= s.to);
        if (wantPlay_ && over) {
            if (s.graph) {
                position_ = s.end;
                wantPlay_ = false;
                player_->setPaused(true);
            } else {
                seekTo(s.from);
                player_->setPaused(false);  // keep-open paused it at the file's end
            }
        }
        if (was != position_ || over || settled) tell("montage:status", ++serial_);
    }
}

int64_t Montage::frame(swr_out *out) {
    if (!shown_ || !image_) return 0;
    swr_out_str(out, S(std::to_string(image_->width()) + " " + std::to_string(image_->height())));
    return int64_t(draw::giveImage(owner_, image_));
}

// ---- saving ----

int64_t Montage::save(uint32_t container, const json::Value &v, std::string &why) {
    if (saving()) return why = "it is saving already", -1;
    const json::Value *tv = v.get("timeline");
    Timeline t;
    std::map<uint32_t, SourceRef> uses;
    if (why = tv ? timelineOf(*tv, t, uses) : "no timeline"; !why.empty()) return -1;
    if (t.sections.empty()) return why = "sounds alone can't be saved as a video", -1;
    const Graph g = compile(t, lookup(), 0, Target::Export);
    if (g.empty()) return why = "nothing to save", -1;
    auto s = std::make_unique<Save>();
    s->folder = v.str("folder"), s->path = v.str("path");
    const int fd = folders_.createFile(s->folder, s->path, why);
    if (fd < 0) return -1;
    s->total = g.duration;
    save_ = std::move(s);
    Save *now = save_.get();
    now->thread = std::thread([this, now, g, uses, fd, container] {
        // One descriptor a source, however many clips use it; the last is the file written.
        std::vector<int> fds;
        std::map<uint32_t, size_t> at;
        for (const auto &[id, src] : uses) at[id] = fds.size(), fds.push_back(src->fd);
        fds.push_back(fd);
        bool x264 = false, open264 = false;
        if (container != 2) {
            std::string list;
            now->error = run({"ffmpeg", "-v", "error", "-hide_banner", "-encoders"}, {}, 20, now->stop, [&](const char *p, size_t n) { list.append(p, n); });
            x264 = list.find(" libx264 ") != std::string::npos;
            open264 = list.find(" libopenh264 ") != std::string::npos;
            if (now->error.empty() && !x264 && !open264) now->error = "the ffmpeg installed here can't write H.264: save as WebM";
        }
        if (now->error.empty()) {
            std::vector<std::string> a{"ffmpeg", "-y", "-nostdin", "-v", "error", "-progress", "pipe:1", "-nostats"};
            for (const Input &i : g.inputs) a = i.still ? join(join(std::move(a), kInput), {"-i", given(at.at(i.source))}) : join(join(std::move(a), kInput), {"-ss", num(i.start), "-t", num(i.length), "-i", given(at.at(i.source))});
            a = join(std::move(a), {"-filter_complex", g.filter, "-map", "[vo]", "-r", num(g.fps)});
            if (g.hasAudio) a = join(std::move(a), {"-map", "[ao]"});
            if (container == 2) a = join(std::move(a), {"-c:v", "libvpx-vp9", "-crf", "28", "-b:v", "0", "-row-mt", "1", "-cpu-used", "3"});
            else if (x264) a = join(std::move(a), {"-c:v", "libx264", "-crf", "18", "-preset", "veryfast", "-pix_fmt", "yuv420p"});
            else a = join(std::move(a), {"-c:v", "libopenh264", "-pix_fmt", "yuv420p", "-b:v", std::to_string(int64_t(g.width * g.height * g.fps * 0.15))});
            if (g.hasAudio) a = join(std::move(a), {"-c:a", container == 2 ? "libopus" : "aac", "-b:a", "192k"});
            if (container == 0) a = join(std::move(a), {"-movflags", "+faststart"});
            a = join(std::move(a), {"-f", container == 0 ? "mp4" : container == 1 ? "matroska" : "webm", given(fds.size() - 1)});
            std::string text;
            now->error = run(std::move(a), fds, 0, now->stop, [&](const char *p, size_t n) {
                text.append(p, n);
                for (size_t nl; (nl = text.find('\n')) != std::string::npos; text.erase(0, nl + 1)) {
                    if (text.rfind("out_time_us=", 0) != 0) continue;
                    const double secs = std::strtod(text.c_str() + 12, nullptr) / 1e6;
                    if (const double done = std::clamp(secs / now->total, 0.0, 1.0); done > now->done + 0.002) {
                        now->done = done;
                        ::eventfd_write(wake_, 1);
                    }
                }
            });
        }
        ::close(fd);
        now->over = true;
        ::eventfd_write(wake_, 1);
    });
    tell("montage:save", ++serial_);
    return 0;
}

// ---- the calls ----

int64_t Montage::call(uint32_t op, uint32_t id, double a, double b, swr_bytes in, swr_out *out) {
    const std::string text = in.ptr ? std::string(reinterpret_cast<const char *>(in.ptr), in.len) : std::string();
    auto fail = [&](const std::string &why) {
        swr_out_str(out, S(why));
        return int64_t(-1);
    };
    auto source = [&]() -> SourceRef {
        const auto it = sources_.find(id);
        return it == sources_.end() ? nullptr : it->second;
    };
    switch (op) {
    case SWR_MONTAGE_OPEN: {
        if (sources_.size() >= kMaxSources) return fail("too many open");
        const size_t nl = text.find('\n');
        if (nl == std::string::npos) return fail("no file");
        std::string why;
        const int fd = folders_.openAny(text.substr(0, nl), text.substr(nl + 1), owner_.packageDir, why);
        if (fd < 0) return fail(why);
        auto s = std::make_shared<Source>(fd);
        const uint32_t n = next_++;
        sources_[n] = s;
        Job j;
        j.id = n, j.source = s;
        queue(std::move(j));
        return n;
    }
    case SWR_MONTAGE_ABOUT: {
        const SourceRef s = source();
        if (!s) return fail("no such source");
        if (!s->read) return 0;
        const SourceInfo &i = s->info;
        if (!i.ok) return swr_out_str(out, S(s->why)), 2;
        swr_out_str(out, S(num(i.duration) + " " + std::to_string(i.width) + " " + std::to_string(i.height) + " " + num(i.fps) + (i.hasVideo ? " 1" : " 0") + (i.hasAudio ? " 1" : " 0") + (i.still ? " 1" : " 0")));
        return 1;
    }
    case SWR_MONTAGE_CLOSE: sources_.erase(id); return 0;
    case SWR_MONTAGE_STILL:
    case SWR_MONTAGE_PEAKS: {
        const SourceRef s = source();
        const bool still = op == SWR_MONTAGE_STILL;
        if (!s || !s->info.ok) return fail("no such source, or it isn't read yet");
        if (still ? !s->info.hasVideo : !s->info.hasAudio) return fail(still ? "it has no picture" : "it has no sound");
        {
            std::lock_guard l(lock_);
            if (jobs_.size() >= kMaxQueued) return fail("too many asked for");
        }
        Job j;
        j.source = s;
        if (still) {
            j.kind = Job::Still;
            j.height = int(finite(b, 16, 1080)) & ~1;
            j.width = std::clamp(int(std::lround(double(j.height) * s->info.width / s->info.height)) & ~1, 2, 7680);
            // The last moment has no frame of its own.
            j.seconds = finite(a, 0, std::max(0.0, s->info.duration - 1.5 / s->info.fps));
        } else {
            j.kind = Job::Peaks;
            j.perSecond = int(finite(a, 1, 100));
            if (s->info.duration * j.perSecond > 4e6) return fail("too long a sound for that many");
        }
        return queue(std::move(j));
    }
    case SWR_MONTAGE_TAKE_STILL:
    case SWR_MONTAGE_TAKE_PEAKS: {
        const auto it = results_.find(id);
        const bool still = op == SWR_MONTAGE_TAKE_STILL;
        if (it == results_.end() || (it->second.job.kind == Job::Still) != still) return fail("not ready");
        const Result r = std::move(it->second);
        results_.erase(it);
        if (!r.why.empty()) return fail(r.why);
        if (!still) return swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(r.data.data()), r.data.size()}), 0;
        const SkImageInfo info = SkImageInfo::Make(r.job.width, r.job.height, kRGBA_8888_SkColorType, kOpaque_SkAlphaType, SkColorSpace::MakeSRGB());
        const auto cookie = draw::giveImage(owner_, SkImages::RasterFromData(info, SkData::MakeWithCopy(r.data.data(), r.data.size()), size_t(r.job.width) * 4));
        if (!cookie) return fail("too many images");
        swr_out_str(out, S(std::to_string(r.job.width) + " " + std::to_string(r.job.height)));
        return int64_t(cookie);
    }
    case SWR_MONTAGE_FORGET: {
        std::lock_guard l(lock_);
        const auto gone = std::remove_if(jobs_.begin(), jobs_.end(), [&](const Job &j) { return j.kind != Job::Probe && j.id == id; });
        if (gone != jobs_.end()) jobs_.erase(gone, jobs_.end());
        else if (!results_.erase(id) && id < next_ && forgotten_.size() < 10000) forgotten_.insert(id);
        return 0;
    }
    case SWR_MONTAGE_SHOW:
    case SWR_MONTAGE_SHOW_SOURCE: {
        const json::Value v = json::parse(text);
        auto s = std::make_unique<Shown>();
        std::string why;
        if (op == SWR_MONTAGE_SHOW) {
            const json::Value *tv = v.get("timeline");
            if (why = tv ? timelineOf(*tv, s->timeline, s->uses) : "no timeline"; !why.empty()) return fail(why);
            s->graph = true;
            s->end = s->timeline.length();
        } else {
            s->source = source();
            if (!s->source || !s->source->info.ok) return fail("no such source, or it isn't read yet");
            s->from = finite(v.num("from"), 0, s->source->info.duration);
            s->to = finite(v.num("to"), s->from, s->source->info.duration);
        }
        if (!startPlayer(why)) return fail("video can't be shown here (" + why + ")");
        const json::Value *p = v.get("playing");
        wantPlay_ = p && p->b;
        if (wantPlay_) unlisten();
        // The last picture stays until the new one is there, if it is of the same thing.
        if (!shown_ || shown_->graph != s->graph || shown_->source != s->source) image_.reset();
        shown_ = std::move(s);
        load(finite(v.num("at"), 0, 1e6));
        tell("montage:status", ++serial_);
        return 0;
    }
    case SWR_MONTAGE_RANGE:
        if (shown_ && !shown_->graph) {
            shown_->from = finite(a, 0, shown_->source->info.duration);
            shown_->to = finite(b, shown_->from, shown_->source->info.duration);
        }
        return 0;
    case SWR_MONTAGE_HIDE: hide(); return 0;
    case SWR_MONTAGE_PLAY: id ? play() : pause(); return 0;
    case SWR_MONTAGE_SEEK: seekTo(finite(a, 0, 1e6)); return 0;
    case SWR_MONTAGE_MUTE:
        muted_ = id != 0;
        if (player_) player_->setMuted(muted_);
        return 0;
    case SWR_MONTAGE_STATUS: {
        const double end = !shown_ ? 0 : shown_->graph ? shown_->end : shown_->source->info.duration;
        swr_out_str(out, S(num(position_) + " " + num(end) + (wantPlay_ ? " 1" : " 0") + (seeking_ ? " 1 " : " 0 ") + error_));
        return 0;
    }
    case SWR_MONTAGE_FRAME: return frame(out);
    case SWR_MONTAGE_LISTEN: {
        const SourceRef s = source();
        if (!s || !s->info.hasAudio) return fail("no such source, or it has no sound");
        pause();
        if (!listener_) {
            auto p = std::make_unique<stillwater::video::Player>();
            auto o = playerOptions();
            o.insert(o.end(), {"vid=no", "vo=null"});
            if (!p->start(o) || !p->serveFiles(openServed)) return fail(p->why());
            listener_ = std::move(p);
        }
        listener_->load(s->url(), 0, false);
        listening_ = true;
        tellBool("montage:listening", true);
        return 0;
    }
    case SWR_MONTAGE_UNLISTEN: unlisten(); return 0;
    case SWR_MONTAGE_SAVE: {
        std::string why;
        return save(id, json::parse(text), why) < 0 ? fail(why) : 0;
    }
    case SWR_MONTAGE_SAVING: {
        const bool running = saving();
        swr_out_str(out, S((running ? "1 " : "0 ") + num(save_ ? save_->done.load() : 0) + " " + (save_ && !running && !save_->stop ? save_->error : "")));
        return 0;
    }
    case SWR_MONTAGE_CANCEL_SAVE:
        if (saving()) save_->stop = true;
        return 0;
    default: return fail("unknown call");
    }
}

void Montage::dispatch() {
    uint64_t n = 0;
    if (::read(wake_, &n, sizeof n) > 0) {
        std::deque<Result> done;
        {
            std::lock_guard l(lock_);
            done.swap(finished_);
        }
        for (Result &r : done) {
            const std::string id = std::to_string(r.job.id);
            if (r.job.kind == Job::Probe) {
                if (r.picture >= 0) r.job.source->become(r.picture);
                r.job.source->read = true;
                r.job.source->info = r.info;
                r.job.source->why = r.why;
                if (sources_.count(r.job.id)) tellBool("montage:source:" + id, r.info.ok);
            } else if (!forgotten_.erase(r.job.id)) {
                const bool still = r.job.kind == Job::Still, ok = r.why.empty();
                const uint32_t ticket = r.job.id;
                results_[ticket] = std::move(r);
                tellBool((still ? "montage:still:" : "montage:peaks:") + id, ok);
            }
        }
        if (saving()) {
            if (save_->over) {
                save_->thread.join();
                save_->told = true;
                if (!save_->error.empty() || save_->stop) folders_.removeCreated(save_->folder, save_->path);
                else save_->done = 1;
            }
            tell("montage:save", ++serial_);
        }
    }
    if (player_) drainPreview();
    if (listener_) {
        const auto d = listener_->drain();
        if (listening_ && (d.ended || d.failed)) unlisten();
    }
}

}  // namespace swapp::montage
