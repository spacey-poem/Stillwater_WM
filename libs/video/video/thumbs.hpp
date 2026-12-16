// Seek-bar thumbnails: a second, headless mpv on a worker thread. It opens the
// same stream as the player (same URL and options: a local file, or whatever
// the app streams), and for a requested time seeks to the nearest keyframe and
// renders one small frame into memory with mpv's software renderer
// (MPV_RENDER_API_TYPE_SW: no GL, no window, any size). mpv, not libav: the
// codecs are the player's own (Fedora's free libavcodec has no H.264), and a
// stream needs no storyboard.
//
// Requests coalesce: only the latest time is worked on (a hover sweeps the bar).
// The thread writes an eventfd when a thumbnail is ready (Host::fdWatch), the
// compositor thread then take()s them. stop() joins the thread: unload() calls
// it, a reload simply opens the stream again.
#pragma once

#include "video/mpv_api.hpp"

#ifdef MYSHELL_HAVE_MPV
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::video {

struct Thumb {
    double time = 0;
    int w = 0, h = 0;
    std::vector<uint8_t> px;  // "rgb0": 4 bytes a pixel, the last unused; w * 4 stride
};

class Thumbnailer {
public:
    static constexpr int kWidth = 224;  // px; the height follows the picture's shape

    Thumbnailer() = default;
    ~Thumbnailer() { stop(); }
    Thumbnailer(const Thumbnailer &) = delete;
    Thumbnailer &operator=(const Thumbnailer &) = delete;

    bool start();
    void stop();
    int fd() const { return notify_; }

    // The stream to take frames from ("name=value" options as the player's: headers, agent).
    // Pending requests are dropped.
    void open(const std::string &url, const std::vector<std::string> &options);
    // A frame near `seconds`, when the worker gets to it.
    void request(double seconds);
    std::vector<Thumb> take();

private:
    void run();
    void poke();

    std::thread thread_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::string url_;
    std::vector<std::string> options_;
    uint64_t generation_ = 0;
    double want_ = -1;
    std::vector<Thumb> out_;
    std::atomic<bool> quit_{false};
    int notify_ = -1;
};

}  // namespace stillwater::video
#endif
