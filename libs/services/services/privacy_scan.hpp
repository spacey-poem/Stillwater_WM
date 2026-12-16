#pragma once
// The privacy monitor's own sources (the MyShell repo's capture/privacymonitor.cpp, without Qt):
//   - PipeWire, through a long-running `pw-dump --monitor -N`: running capture streams linked
//     to a camera or a microphone, and consumers of a screen-cast portal's stream;
//   - /dev/video* opened directly (browsers without their PipeWire camera option): inotify on
//     the devices says when, a walk of this user's /proc/<pid>/fd says who.
// Both make raw uses, resolved to apps and merged on the compositor thread (ipc/shell_bus_glue.cpp).
// Not ported: the gray camera and the microphone silence rules (the shell's).
#include "util/json.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace stillwater::svc {

// One stream or open device, before it's resolved to an app.
struct PrivacyUse {
    std::string kind;    // camera | microphone | screen
    std::string source;  // pipewire | v4l2 | portal
    int32_t pid = 0;
    std::string executable, appNameHint, appIdHint, iconHint, device;
    int64_t since = 0;   // µs since the epoch
    bool hasMuted = false, muted = false;
};

int64_t nowUs();
std::string exeOf(int pid);
int parentPid(int pid);
// "" | "flatpak" | "snap"; appId gets the sandbox's app id.
std::string sandboxOf(int pid, std::string *appId = nullptr);

// pw-dump's stream: top-level JSON documents split without reparsing, each an array of objects
// (an object whose "info" is null was removed).
class PwGraph {
public:
    // Bytes from pw-dump; true if a document changed the graph.
    bool feed(const char *data, size_t n);
    void clear();
    // The running uses (PrivacyMonitor::recomputePipeWire).
    std::vector<PrivacyUse> uses();

private:
    bool portalNode(const json::Value &node) const;
    std::map<int, json::Value> objects_;
    std::map<int, int64_t> since_;  // node -> first seen running
    std::string buf_;
    size_t scan_ = 0, docStart_ = 0;
    int depth_ = 0;
    bool inString_ = false, escape_ = false;
};

// The processes of this user holding /dev/video* (the media servers aside), as camera uses;
// `since` keeps first-seen times by "pid|device" across scans.
std::vector<PrivacyUse> scanV4l2(std::map<std::string, int64_t> &since);

}  // namespace stillwater::svc
