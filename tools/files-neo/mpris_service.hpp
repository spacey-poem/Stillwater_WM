#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct sd_bus;
struct sd_bus_slot;

namespace files {

struct MprisCallbacks {
    std::function<void()> play;
    std::function<void()> pause;
    std::function<void()> togglePlay;
    std::function<void()> stop;
    std::function<void()> next;
    std::function<void()> previous;
    std::function<void(double)> seek;        // relative offset in seconds
    std::function<void(double)> setPosition; // absolute seconds
    std::function<void(double)> setVolume;   // 0.0 .. 1.0
    std::function<void(int)> goTo;           // playlist index
    std::function<void()> raise;
};

class MprisService {
public:
    struct Impl;

    MprisService();
    ~MprisService();

    bool start(MprisCallbacks callbacks);
    void stop();

    void updateTrack(const std::string &path, const std::string &title,
                     const std::string &artist, const std::string &album,
                     const std::string &artUrl, double durationSec, bool isPlayable, bool isVideo);
    void updateState(bool isPlaying, double positionSec, double volume01);
    void updatePlaylist(const std::vector<std::string> &queue, int currentIndex);

    void setScreenSaverInhibit(bool inhibit);
    void setSuspendInhibit(bool inhibit);

    void processRequests();

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace files
