#pragma once
// Removable media (USB sticks, SD cards) mounted as they appear, over udisks, the way
// Nautilus/gvfs do; nothing else in this session would (the original Files app's PlacesModel
// automount). A filesystem is mounted when its block device is not a system disk, not hidden
// from desktops (HintIgnore), wants automounting (HintAuto) and isn't mounted yet: media
// plugged in while Files runs, and media already in when it starts.
//
// Its own thread and system-bus connection; the mount table's POLLPRI (app.cpp) shows the new
// mount in Devices. Without udisks (or a system bus) it does nothing.
#include <atomic>
#include <functional>
#include <thread>

namespace files {

class Automounter {
public:
    explicit Automounter(std::function<void()> changed);  // changed: any thread, after a mount attempt
    ~Automounter();
    Automounter(const Automounter &) = delete;

private:
    void run();
    std::function<void()> changed_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

}  // namespace files
