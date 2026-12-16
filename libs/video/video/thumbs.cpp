#include "video/thumbs.hpp"

#ifdef MYSHELL_HAVE_MPV
#include <sys/eventfd.h>
#include <unistd.h>

#include <chrono>
#include <cmath>

namespace stillwater::video {

bool Thumbnailer::start() {
    if (thread_.joinable()) return true;
    if (!mpvApi()) return false;
    notify_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (notify_ < 0) return false;
    quit_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void Thumbnailer::stop() {
    {
        std::lock_guard lock(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    if (notify_ >= 0) ::close(notify_), notify_ = -1;
}

void Thumbnailer::open(const std::string &url, const std::vector<std::string> &options) {
    {
        std::lock_guard lock(mu_);
        url_ = url, options_ = options;
        want_ = -1;
        out_.clear();
        ++generation_;
    }
    cv_.notify_all();
}

void Thumbnailer::request(double seconds) {
    {
        std::lock_guard lock(mu_);
        want_ = seconds;
    }
    cv_.notify_all();
}

std::vector<Thumb> Thumbnailer::take() {
    uint64_t n;
    while (notify_ >= 0 && ::read(notify_, &n, sizeof n) > 0) {}
    std::lock_guard lock(mu_);
    std::vector<Thumb> t;
    t.swap(out_);
    return t;
}

void Thumbnailer::poke() {
    if (notify_ < 0) return;
    const uint64_t one = 1;
    (void)!::write(notify_, &one, sizeof one);
}

void Thumbnailer::run() {
    const MpvApi *api = mpvApi();
    mpv_handle *mpv = api->create();
    if (!mpv) return;
    baseOptions(*api, mpv);
    auto opt = [&](const char *k, const char *v) { api->set_option_string(mpv, k, v); };
    opt("vo", "libmpv");  // rendered by hand, into memory
    opt("ao", "null");
    opt("aid", "no");
    opt("sid", "no");
    opt("hwdec", "no");
    opt("pause", "yes");
    opt("keep-open", "yes");
    opt("idle", "yes");
    opt("hr-seek", "no");  // keyframes: a thumbnail needs no exact frame
    opt("vd-lavc-skiploopfilter", "all");
    opt("vd-lavc-fast", "yes");
    opt("cache", "no");
    opt("resume-playback", "no");
    opt("save-position-on-quit", "no");
    if (api->initialize(mpv) < 0) {
        api->terminate_destroy(mpv);
        return;
    }
    mpv_render_context *ctx = nullptr;
    mpv_render_param cp[] = {{MPV_RENDER_PARAM_API_TYPE, const_cast<char *>(MPV_RENDER_API_TYPE_SW)}, {MPV_RENDER_PARAM_INVALID, nullptr}};
    if (api->render_context_create(&ctx, mpv, cp) < 0) {
        api->terminate_destroy(mpv);
        return;
    }
    using clock = std::chrono::steady_clock;
    auto pump = [&](double timeout, int stopAt) {  // events until one of `stopAt` (or the timeout): its id, else 0
        const auto end = clock::now() + std::chrono::milliseconds(int(timeout * 1000));
        for (;;) {
            const double left = std::chrono::duration<double>(end - clock::now()).count();
            mpv_event *e = api->wait_event(mpv, left > 0 ? std::min(left, 0.05) : 0);
            if (e->event_id == MPV_EVENT_SHUTDOWN) return int(MPV_EVENT_SHUTDOWN);
            if (e->event_id != MPV_EVENT_NONE && int(e->event_id) == stopAt) return stopAt;
            if (e->event_id == MPV_EVENT_END_FILE && stopAt != 0) return int(MPV_EVENT_END_FILE);
            if (left <= 0) return 0;
        }
    };

    uint64_t seen = 0;
    bool loaded = false;
    int w = 0, h = 0;
    std::vector<uint8_t> buf;
    for (;;) {
        double want = -1;
        std::string url;
        std::vector<std::string> options;
        bool reopen = false;
        {
            std::unique_lock lock(mu_);
            cv_.wait(lock, [&] { return quit_ || generation_ != seen || (want_ >= 0 && loaded); });
            if (quit_) break;
            if (generation_ != seen) {
                seen = generation_;
                url = url_, options = options_;
                reopen = true;
            } else {
                want = want_;
                want_ = -1;
            }
        }
        if (reopen) {
            loaded = false;
            w = h = 0;
            for (const std::string &o : options)
                if (const size_t eq = o.find('='); eq != std::string::npos && eq > 0) api->set_property_string(mpv, o.substr(0, eq).c_str(), o.substr(eq + 1).c_str());
            const char *cmd[] = {"loadfile", url.c_str(), "replace", nullptr};
            api->command(mpv, cmd);
            if (pump(8.0, MPV_EVENT_FILE_LOADED) != MPV_EVENT_FILE_LOADED) continue;  // a stream that won't open: no thumbnails
            int64_t dw = 0, dh = 0;
            pump(1.0, MPV_EVENT_VIDEO_RECONFIG);
            api->get_property(mpv, "dwidth", MPV_FORMAT_INT64, &dw);
            api->get_property(mpv, "dheight", MPV_FORMAT_INT64, &dh);
            if (dw <= 0 || dh <= 0) continue;  // audio only
            w = kWidth;
            h = std::max(2, int(std::lround(double(kWidth) * double(dh) / double(dw))) & ~1);
            buf.assign(size_t(w) * size_t(h) * 4, 0);
            loaded = true;
            continue;
        }
        if (want < 0 || !loaded) continue;
        {
            std::lock_guard lock(mu_);
            if (generation_ != seen) continue;  // another stream since
        }
        const std::string t = std::to_string(want);
        const char *seek[] = {"seek", t.c_str(), "absolute+keyframes", nullptr};
        if (api->command(mpv, seek) < 0) continue;
        pump(4.0, MPV_EVENT_PLAYBACK_RESTART);
        // The frame arrives through the render context's update flag.
        for (int i = 0; i < 60; ++i) {
            if (api->render_context_update(ctx) & MPV_RENDER_UPDATE_FRAME) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        int size[2] = {w, h};
        size_t stride = size_t(w) * 4;
        const char *fmt = "rgb0";
        mpv_render_param rp[] = {{MPV_RENDER_PARAM_SW_SIZE, size},
                                 {MPV_RENDER_PARAM_SW_FORMAT, const_cast<char *>(fmt)},
                                 {MPV_RENDER_PARAM_SW_STRIDE, &stride},
                                 {MPV_RENDER_PARAM_SW_POINTER, buf.data()},
                                 {MPV_RENDER_PARAM_INVALID, nullptr}};
        if (api->render_context_render(ctx, rp) < 0) continue;
        Thumb th;
        th.time = want, th.w = w, th.h = h, th.px = buf;
        {
            std::lock_guard lock(mu_);
            if (generation_ != seen) continue;
            out_.push_back(std::move(th));
        }
        poke();
    }
    api->render_context_free(ctx);
    api->terminate_destroy(mpv);
}

}  // namespace stillwater::video
#endif
