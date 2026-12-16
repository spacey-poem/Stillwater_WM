// Album art for the plugin's own drawing. MPRIS players give mpris:artUrl as
// a file:// path (Chromium's temp copy) or an http(s) URL (Spotify, most web
// players); the plugin's Skia draws files only. resolve() turns a URL into a
// file:// one: a file URL is itself, an http(s) one is downloaded once, by
// libcurl on a thread of its own, into $XDG_RUNTIME_DIR/myshell-art (tmpfs;
// the newest few kept), and until it's there resolve() gives "" (the card
// shows its placeholder) and `done` is called from the thread when it lands.
//
// Without libcurl (MYSHELL_HAVE_CURL) only file URLs resolve.
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace stillwater::svc {

class ArtCache {
public:
    explicit ArtCache(std::function<void()> done);
    ~ArtCache();
    ArtCache(const ArtCache &) = delete;
    ArtCache &operator=(const ArtCache &) = delete;

    // The file:// URL to draw for `url`, or "" (not here yet, or none).
    std::string resolve(const std::string &url);

private:
    void run();
    bool fetch(const std::string &url, const std::string &path);
    std::string pathFor(const std::string &url) const;

    std::function<void()> done_;
    std::string dir_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::string> queue_;
    std::set<std::string> pending_, failed_;
    std::atomic<bool> quit_{false};
    std::thread thread_;
};

}  // namespace stillwater::svc
