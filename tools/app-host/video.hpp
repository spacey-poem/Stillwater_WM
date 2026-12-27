// The system video player bridge (sdk/wit/video.wit -> org.myshell.Player over D-Bus).
#pragma once

#include "plugins/package.hpp"
#include "stillwater/swr.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct sd_bus;
struct sd_bus_slot;

namespace swapp {

class Outside;

class Video {
public:
    Video(const stillwater::plugins::Manifest &m, const Outside &outside);
    ~Video();
    Video(const Video &) = delete;
    Video &operator=(const Video &) = delete;

    int32_t call(const swr_video_call &c, swr_out *err);

    int fd() const;
    int timeoutMs() const;
    void dispatch();

    bool open() const { return open_; }

    struct Events {
        bool status = false;
        uint32_t statusSerial = 0;
        bool ended = false;
        bool failed = false;
        bool hasClosed = false;
        std::string closedReason;
        bool next = false;
        bool prev = false;
        std::vector<std::pair<std::string, std::string>> actions;
        bool any() const {
            return status || ended || failed || hasClosed || next || prev || !actions.empty();
        }
    };
    Events takeEvents();
    bool hasEvents() const { return events_.any(); }

    void onGone(bool never);  // the player's process ended, or was never there
    void onSignal(const char *member, const char *owner, double d, int32_t b, const char *s1, const char *s2);

private:
    bool ensureBus(std::string &err);
    std::string runtimeDir() const;
    void clearRuntimeFiles();
    bool sendSimple(const char *method, const char *sig = nullptr, double d = 0, int b = 0);

    const Outside &outside_;
    std::string pkgId_;
    std::string identity_;
    std::string appId_;
    sd_bus *bus_ = nullptr;
    sd_bus_slot *slot_ = nullptr, *names_ = nullptr;
    std::string unique_;
    bool open_ = false;
    bool paused_ = false;
    bool fullscreen_ = false;
    double position_ = 0.0;
    double duration_ = 0.0;
    float volume_ = 100.0f;
    uint32_t serial_ = 0;
    Events events_;
};

}  // namespace swapp
