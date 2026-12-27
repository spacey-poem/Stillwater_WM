// Fetches one of a package's downloads (plugins/downloads.hpp) on a thread of its own and puts it in place: HTTPS only,
// redirects too, never from this computer or the local network, no more than the size the manifest says, and nothing is
// kept unless every file's SHA-256 is the manifest's. A file inside a zip (`member`) is taken out of it after that.
#pragma once

#include "plugins/downloads.hpp"

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace stillwater::plugins {

class Fetch {
public:
    // `wake` is called on the thread: progress moved on, or it ended.
    Fetch(std::string pkg, DownloadDecl d, std::function<void()> wake);
    ~Fetch();  // cancels and waits (a second at most)
    Fetch(const Fetch &) = delete;
    Fetch &operator=(const Fetch &) = delete;

    const std::string &package() const { return pkg_; }
    const DownloadDecl &decl() const { return d_; }
    void cancel() { quit_ = true; }
    bool cancelled() const { return quit_; }
    uint64_t got() const { return got_; }
    bool ended() const { return ended_; }
    // Once ended: "" it's installed, else what went wrong, in words for the person.
    const std::string &error() const { return error_; }

private:
    std::string run();
    std::string get(const DownloadFile &f, uint64_t before, std::string &bytes);

    std::string pkg_;
    DownloadDecl d_;
    std::function<void()> wake_;
    std::atomic<bool> quit_{false}, ended_{false};
    std::atomic<uint64_t> got_{0};
    std::string error_;
    std::thread thread_;
};

// A file in a zip in memory; false if it isn't there, is damaged, or has more than `max` bytes.
bool zipMember(const std::string &zip, const std::string &name, size_t max, std::string &out);

}  // namespace stillwater::plugins
