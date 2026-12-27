#include "video/player.hpp"

#ifdef MYSHELL_HAVE_MPV
#include <algorithm>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>

namespace stillwater::video {

namespace {

// Observed properties (reply_userdata).
enum Prop : uint64_t { PTime = 1, PDuration, PPause, PEof, PVolume, PWidth, PHeight, PTitle, PSid, PSpeed };

// mpv threads: only wake the window's thread. The context is the eventfd
// itself, not a pointer: nothing here refers to a Player, so a callback
// that's running while a reload swaps versions finds nothing to trip on.
void wake(void *ctx) {
    const uint64_t one = 1;
    const ssize_t r = ::write(int(intptr_t(ctx)), &one, sizeof one);
    (void)r;
}

void *glProc(void *, const char *name) {
    using Get = void *(*)(const char *);
    static Get egl = [] {
        void *h = dlopen("libEGL.so.1", RTLD_NOW | RTLD_NODELETE);
        return reinterpret_cast<Get>(h ? dlsym(h, "eglGetProcAddress") : nullptr);
    }();
    void *p = egl ? egl(name) : nullptr;
    return p ? p : dlsym(RTLD_DEFAULT, name);
}

// The render node of the GL context current now (the core's), through
// EGL_EXT_device_query: the same GPU the picture is drawn on, so mpv's VA
// display decodes there and its dmabufs import without a copy. Empty if
// the driver doesn't say.
std::string currentRenderNode() {
    using Display = void *;
    using GetDisplay = Display (*)();
    using QueryDisplayAttrib = unsigned (*)(Display, int, intptr_t *);
    using QueryDeviceString = const char *(*)(void *, int);
    constexpr int kEglDevice = 0x322C;          // EGL_DEVICE_EXT
    constexpr int kEglRenderNodeFile = 0x3377;  // EGL_DRM_RENDER_NODE_FILE_EXT
    auto getDisplay = reinterpret_cast<GetDisplay>(glProc(nullptr, "eglGetCurrentDisplay"));
    auto queryAttrib = reinterpret_cast<QueryDisplayAttrib>(glProc(nullptr, "eglQueryDisplayAttribEXT"));
    auto queryString = reinterpret_cast<QueryDeviceString>(glProc(nullptr, "eglQueryDeviceStringEXT"));
    if (!getDisplay || !queryAttrib || !queryString) return {};
    Display dpy = getDisplay();
    intptr_t device = 0;
    if (!dpy || !queryAttrib(dpy, kEglDevice, &device) || !device) return {};
    const char *node = queryString(reinterpret_cast<void *>(device), kEglRenderNodeFile);
    return node ? node : "";
}

// serveFiles(): a file read through its descriptor.
struct Served {
    static constexpr int kHead = 12;
    int fd = -1;
    int64_t at = 0;
    char head[kHead];  // read once: what was checked is what mpv gets, whoever writes to the file meanwhile
};

bool isText(const char *p, int n) {
    const auto b = [&](int i) { return static_cast<unsigned char>(p[i]); };
    if ((b(0) == 0xff && b(1) == 0xfe) || (b(0) == 0xfe && b(1) == 0xff)) return true;  // UTF-16's mark
    for (const char *media : {"RIFF", "RF64", "FORM", "#!AMR"})  // may go on with bytes that read as text
        if (std::strncmp(p, media, std::strlen(media)) == 0) return false;
    for (int i = 0; i < n; ++i)
        if (b(i) < 32 && !(b(i) >= 9 && b(i) <= 13)) return false;
    return true;
}

int64_t servedRead(void *cookie, char *buf, uint64_t n) {
    auto *s = static_cast<Served *>(cookie);
    int64_t got;
    if (s->at < Served::kHead) {
        got = std::min<int64_t>(int64_t(n), Served::kHead - s->at);
        std::memcpy(buf, s->head + s->at, size_t(got));
    } else {
        do got = ::pread(s->fd, buf, n, s->at);
        while (got < 0 && errno == EINTR);
    }
    if (got > 0) s->at += got;
    return got;
}

int64_t servedSeek(void *cookie, int64_t to) { return to < 0 ? int64_t(MPV_ERROR_GENERIC) : static_cast<Served *>(cookie)->at = to; }

int64_t servedSize(void *cookie) {
    struct stat st{};
    return ::fstat(static_cast<Served *>(cookie)->fd, &st) == 0 ? int64_t(st.st_size) : int64_t(MPV_ERROR_UNSUPPORTED);
}

void servedClose(void *cookie) {
    auto *s = static_cast<Served *>(cookie);
    ::close(s->fd);
    delete s;
}

int servedOpen(void *ctx, char *uri, mpv_stream_cb_info *info) {
    const char *n = std::strstr(uri, "://");
    const int fd = n ? reinterpret_cast<int (*)(uint64_t)>(ctx)(std::strtoull(n + 3, nullptr, 10)) : -1;
    if (fd < 0) return MPV_ERROR_LOADING_FAILED;
    auto *s = new Served;
    s->fd = fd;
    if (::pread(fd, s->head, Served::kHead, 0) != Served::kHead || isText(s->head, Served::kHead)) {
        servedClose(s);
        return MPV_ERROR_LOADING_FAILED;
    }
    *info = {};
    info->cookie = s;
    info->read_fn = servedRead, info->seek_fn = servedSeek, info->size_fn = servedSize, info->close_fn = servedClose;
    return 0;
}

}  // namespace

Player::~Player() {
    if (!mpv_) return;
    clearCallbacks();
    // The render context needs the GL context current (the owner made it so).
    if (render_) api_->render_context_free(render_);
    api_->terminate_destroy(mpv_);
    if (fd_ >= 0) ::close(fd_);
    if (drmFd_ >= 0) ::close(drmFd_);
}

void Player::clearCallbacks() {
    if (!mpv_) return;
    api_->set_wakeup_callback(mpv_, nullptr, nullptr);
    if (render_) api_->render_context_set_update_callback(render_, nullptr, nullptr);
}

void Player::setCallbacks() {
    api_->set_wakeup_callback(mpv_, wake, reinterpret_cast<void *>(intptr_t(fd_)));
    if (render_) api_->render_context_set_update_callback(render_, wake, reinterpret_cast<void *>(intptr_t(fd_)));
}

bool Player::start(const std::vector<std::string> &extra) {
    const char *why = nullptr;
    api_ = mpvApi(&why);
    if (!api_) {
        why_ = why ? why : "libmpv";
        return false;
    }
    mpv_ = api_->create();
    if (!mpv_) {
        why_ = "mpv_create failed";
        return false;
    }
    auto opt = [&](const char *k, const char *v) { api_->set_option_string(mpv_, k, v); };
    opt("vo", "libmpv");
    // MYSHELL_MPV_HWDEC overrides the decode path (vaapi, no...), to find out which one a picture bug follows.
    const char *hwdec = std::getenv("MYSHELL_MPV_HWDEC");
    opt("hwdec", hwdec && *hwdec ? hwdec : "auto-safe");
    opt("keep-open", "yes");  // the end is eof-reached, the last frame stays up
    opt("idle", "yes");
    baseOptions(*api_, mpv_);
    // MYSHELL_MPV_LOG=/path: mpv's verbose log (hwdec, audio output, why a stream failed), for a bug report.
    if (const char *log = std::getenv("MYSHELL_MPV_LOG"); log && *log) {
        opt("log-file", log);
        opt("msg-level", "all=v");
    }
    opt("audio-client-name", "MyShell Player");
    for (const std::string &o : extra) {
        const size_t eq = o.find('=');
        if (eq != std::string::npos) api_->set_option_string(mpv_, o.substr(0, eq).c_str(), o.substr(eq + 1).c_str());
    }
    if (hwdec && *hwdec) opt("hwdec", hwdec);  // env override wins over player.conf
    // MYSHELL_MPV_AO picks the audio output (null: a headless test run with no sound server, whose
    // audio would otherwise be dropped and the file "end" at once)
    if (const char *ao = std::getenv("MYSHELL_MPV_AO"); ao && *ao) opt("ao", ao);
    if (const int e = api_->initialize(mpv_); e < 0) {
        why_ = std::string("mpv_initialize: ") + api_->error_string(e);
        api_->terminate_destroy(mpv_);
        mpv_ = nullptr;
        return false;
    }
    fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    api_->observe_property(mpv_, PTime, "time-pos", MPV_FORMAT_DOUBLE);
    api_->observe_property(mpv_, PDuration, "duration", MPV_FORMAT_DOUBLE);
    api_->observe_property(mpv_, PPause, "pause", MPV_FORMAT_FLAG);
    api_->observe_property(mpv_, PEof, "eof-reached", MPV_FORMAT_FLAG);
    api_->observe_property(mpv_, PVolume, "volume", MPV_FORMAT_DOUBLE);
    api_->observe_property(mpv_, PWidth, "dwidth", MPV_FORMAT_INT64);
    api_->observe_property(mpv_, PHeight, "dheight", MPV_FORMAT_INT64);
    api_->observe_property(mpv_, PTitle, "media-title", MPV_FORMAT_STRING);
    api_->observe_property(mpv_, PSid, "sid", MPV_FORMAT_STRING);
    api_->observe_property(mpv_, PSpeed, "speed", MPV_FORMAT_DOUBLE);
    setCallbacks();
    return true;
}

void Player::load(const std::string &url, double start, bool paused, const std::string &audioUrl) {
    if (!mpv_) return;
    const double volume = st_.volume;
    st_ = State{};
    frames_ = 0;  // a stale count would draw the previous video's last frame
    st_.volume = volume, st_.paused = paused, st_.loading = true;
    api_->set_property_string(mpv_, "pause", paused ? "yes" : "no");
    api_->set_property_string(mpv_, "start", std::to_string(start > 0 ? start : 0).c_str());
    // Async: with vo=libmpv the VO waits for the render context, which is made on
    // this thread (a synchronous command here would wait for itself).
    if (audioUrl.empty()) {
        const char *cmd[] = {"loadfile", url.c_str(), "replace", nullptr};
        api_->command_async(mpv_, 0, cmd);
    } else {
        const std::string opts = "audio-files-append=%" + std::to_string(audioUrl.size()) + "%" + audioUrl;
        const char *cmd[] = {"loadfile", url.c_str(), "replace", "-1", opts.c_str(), nullptr};  // index -1: mpv 0.38+
        api_->command_async(mpv_, 0, cmd);
    }
}

void Player::loadGraph(const std::vector<std::string> &urls, const std::string &filter, bool audio, bool paused) {
    if (!mpv_ || urls.empty()) return;
    const double volume = st_.volume;
    st_ = State{};
    frames_ = 0;
    st_.volume = volume, st_.paused = paused, st_.loading = true;
    // All of it async, as in load(): the video output waits for this thread.
    int flag = paused;
    api_->set_property_async(mpv_, 0, "pause", MPV_FORMAT_FLAG, &flag);
    auto text = [](const std::string &s) {
        mpv_node n{};
        n.format = MPV_FORMAT_STRING;
        n.u.string = const_cast<char *>(s.c_str());
        return n;
    };
    // The others as a list of their own: loadfile's options can't name a key twice.
    std::vector<mpv_node> extra;
    for (size_t i = 1; i < urls.size(); ++i) extra.push_back(text(urls[i]));
    mpv_node_list extraList{int(extra.size()), extra.data(), nullptr};
    mpv_node extraNode{};
    extraNode.format = MPV_FORMAT_NODE_ARRAY;
    extraNode.u.list = &extraList;
    api_->set_property_async(mpv_, 0, "external-files", MPV_FORMAT_NODE, &extraNode);

    // The graph turns the picture itself; it takes plain frames, so no hardware decoder. Without [ao] mpv would pick a sound.
    const std::string no = "no", zero = "0";
    const char *keys[] = {"lavfi-complex", "start", "video-rotate", "hwdec", "aid"};
    mpv_node values[] = {text(filter), text(zero), text(no), text(no), text(no)};
    mpv_node_list options{audio ? 4 : 5, values, const_cast<char **>(keys)};
    const std::string verb = "loadfile", mode = "replace";
    mpv_node args[5] = {text(verb), text(urls[0]), text(mode), {}, {}};
    args[3].format = MPV_FORMAT_INT64;
    args[3].u.int64 = -1;
    args[4].format = MPV_FORMAT_NODE_MAP;
    args[4].u.list = &options;
    mpv_node_list list{5, args, nullptr};
    mpv_node cmd{};
    cmd.format = MPV_FORMAT_NODE_ARRAY;
    cmd.u.list = &list;
    api_->command_node_async(mpv_, 1, &cmd);
}

void Player::seekExact(double seconds) {
    if (!mpv_) return;
    const std::string s = std::to_string(seconds);
    const char *cmd[] = {"seek", s.c_str(), "absolute+exact", nullptr};
    api_->command_async(mpv_, 1, cmd);
}

bool Player::serveFiles(int (*open)(uint64_t)) {
    return mpv_ && api_->stream_cb_add_ro(mpv_, "swfile", reinterpret_cast<void *>(open), servedOpen) >= 0;
}

void Player::setMuted(bool muted) {
    int flag = muted;
    if (mpv_) api_->set_property_async(mpv_, 0, "mute", MPV_FORMAT_FLAG, &flag);
}

void Player::setPaused(bool paused) {
    if (mpv_) api_->set_property_string(mpv_, "pause", paused ? "yes" : "no");
}

void Player::seek(double seconds, bool absolute) {
    if (!mpv_) return;
    const std::string s = std::to_string(seconds);
    const char *cmd[] = {"seek", s.c_str(), absolute ? "absolute" : "relative", nullptr};
    api_->command(mpv_, cmd);
}

void Player::setVolume(double volume) {
    if (!mpv_) return;
    st_.volume = volume;
    api_->set_property(mpv_, "volume", MPV_FORMAT_DOUBLE, &volume);
}

void Player::setSpeed(double speed) {
    if (!mpv_) return;
    st_.speed = std::clamp(speed, 0.25, 4.0);
    api_->set_property_string(mpv_, "speed", std::to_string(st_.speed).c_str());
}

void Player::clearList(const std::string &name) {
    if (!mpv_) return;
    const char *cmd[] = {"change-list", name.c_str(), "clr", "", nullptr};
    api_->command(mpv_, cmd);  // (now: what is set next must not be overtaken)
}

bool Player::setProperty(const std::string &name, const std::string &value) {
    return mpv_ && api_->set_property_string(mpv_, name.c_str(), value.c_str()) >= 0;
}

void Player::addSubtitle(const std::string &url, const std::string &title, const std::string &lang, bool select) {
    if (!mpv_ || url.empty()) return;
    const char *cmd[] = {"sub-add", url.c_str(), select ? "select" : "auto",
                         title.empty() ? nullptr : title.c_str(),
                         lang.empty() ? nullptr : lang.c_str(), nullptr};
    api_->command_async(mpv_, 0, cmd);
}

void Player::setSubtitle(const std::string &sid) {
    if (!mpv_) return;
    st_.sid = sid;
    api_->set_property_string(mpv_, "sid", sid.empty() || sid == "no" ? "no" : sid.c_str());
}

void Player::stop() {
    if (!mpv_) return;
    const char *cmd[] = {"stop", nullptr};
    api_->command(mpv_, cmd);
    const double volume = st_.volume;
    st_ = State{};
    st_.volume = volume;
    frames_ = 0;
}

Player::Drained Player::drain() {
    Drained d;
    if (!mpv_) return d;
    uint64_t n;
    while (::read(fd_, &n, sizeof n) > 0) {}
    for (;;) {
        mpv_event *e = api_->wait_event(mpv_, 0);
        if (!e || e->event_id == MPV_EVENT_NONE) break;
        switch (e->event_id) {
        case MPV_EVENT_START_FILE:
            st_.loading = true, st_.ended = false, st_.hasVideo = false;
            d.state = true;
            break;
        case MPV_EVENT_FILE_LOADED:
            st_.loading = false;
            d.state = d.loaded = true;
            break;
        case MPV_EVENT_VIDEO_RECONFIG:
            st_.hasVideo = true;
            {   // load() zeroed the size, and mpv does not re-notify an unchanged dwidth/dheight
                int64_t dw = 0, dh = 0;
                if (api_->get_property(mpv_, "dwidth", MPV_FORMAT_INT64, &dw) >= 0 && dw > 0) st_.videoW = int(dw);
                if (api_->get_property(mpv_, "dheight", MPV_FORMAT_INT64, &dh) >= 0 && dh > 0) st_.videoH = int(dh);
            }
            d.state = d.redraw = true;
            break;
        case MPV_EVENT_END_FILE: {
            auto *ef = static_cast<mpv_event_end_file *>(e->data);
            st_.loading = false;
            if (ef && ef->reason == MPV_END_FILE_REASON_ERROR) d.failed = true, d.error = api_->error_string(ef->error);
            d.state = true;
            break;
        }
        case MPV_EVENT_PLAYBACK_RESTART: d.restarted = d.state = true; break;
        case MPV_EVENT_COMMAND_REPLY:
            if (e->reply_userdata == 1 && e->error < 0) d.refused = true;
            break;
        case MPV_EVENT_PROPERTY_CHANGE: {
            auto *p = static_cast<mpv_event_property *>(e->data);
            if (!p || p->format == MPV_FORMAT_NONE) break;
            switch (e->reply_userdata) {
            case PTime: st_.position = *static_cast<double *>(p->data); break;
            case PDuration: st_.duration = *static_cast<double *>(p->data); break;
            case PVolume: st_.volume = *static_cast<double *>(p->data); break;
            case PPause: st_.paused = *static_cast<int *>(p->data) != 0; break;
            case PEof:
                if (*static_cast<int *>(p->data) && !st_.ended) st_.ended = d.ended = true;
                else if (!*static_cast<int *>(p->data)) st_.ended = false;
                break;
            case PWidth: st_.videoW = int(*static_cast<int64_t *>(p->data)); break;
            case PHeight: st_.videoH = int(*static_cast<int64_t *>(p->data)); break;
            case PTitle: st_.title = *static_cast<char **>(p->data) ? *static_cast<char **>(p->data) : ""; break;
            case PSid: st_.sid = *static_cast<char **>(p->data) ? *static_cast<char **>(p->data) : ""; break;
            case PSpeed: st_.speed = *static_cast<double *>(p->data); break;
            }
            d.state = true;
            break;
        }
        default: break;
        }
    }
    if (render_ && (api_->render_context_update(render_) & MPV_RENDER_UPDATE_FRAME)) d.redraw = true;
    return d;
}

bool Player::createRender() {
    if (render_) return true;
    mpv_opengl_init_params gl{glProc, nullptr};
    int advanced = 1;
    // The render node for VA-API (MYSHELL_MPV_RENDER_NODE overrides it). Only
    // render_fd is set: fd -1 (no KMS), so drmprime-overlay stays off.
    if (drmFd_ < 0) {
        const char *env = std::getenv("MYSHELL_MPV_RENDER_NODE");
        const std::string node = env && *env ? env : currentRenderNode();
        if (!node.empty()) drmFd_ = ::open(node.c_str(), O_RDWR | O_CLOEXEC);
    }
    mpv_opengl_drm_params_v2 drm{-1, -1, -1, nullptr, drmFd_};
    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_API_TYPE, const_cast<char *>(MPV_RENDER_API_TYPE_OPENGL)},
        {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl},
        {MPV_RENDER_PARAM_ADVANCED_CONTROL, &advanced},
        {drmFd_ >= 0 ? MPV_RENDER_PARAM_DRM_DISPLAY_V2 : MPV_RENDER_PARAM_INVALID, &drm},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    if (const int e = api_->render_context_create(&render_, mpv_, params); e < 0) {
        why_ = std::string("render context: ") + api_->error_string(e);
        render_ = nullptr;
        return false;
    }
    api_->render_context_set_update_callback(render_, wake, reinterpret_cast<void *>(intptr_t(fd_)));
    return true;
}

bool Player::render(uint32_t fbo, int w, int h) {
    if (!mpv_ || !createRender()) return false;
    mpv_opengl_fbo target{int(fbo), w, h, 0};
    // 0: mpv's own GL orientation is what the core's canvas texture shows upright. (1 was wrong: the
    // picture came out upside down; judged by eye from a test pattern, not against the source frame.)
    int flipY = 0;
    int block = 0;
    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_OPENGL_FBO, &target},
        {MPV_RENDER_PARAM_FLIP_Y, &flipY},
        {MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &block},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    const bool ok = api_->render_context_render(render_, params) >= 0;
    if (ok) ++frames_;
    return ok;
}

}  // namespace stillwater::video
#endif
