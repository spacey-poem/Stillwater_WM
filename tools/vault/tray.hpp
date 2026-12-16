// The vault's tray icon (a StatusNotifierItem with a com.canonical.dbusmenu menu, on the session
// bus through sd-bus, on a thread of its own), there while myshell-vault runs: an open padlock while
// the vault is unlocked, a ring around it filling as files go up to the vault's drive, and a closed
// one while a locked vault still finishes its uploads. Click: the vault in Files. Menu: Open, what's
// going on, Lock.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace vault {

struct TrayState {
    std::string name;        // "Vault", "Vault (Projects)"
    bool mounted = true;     // false: locked, still finishing uploads
    int uploading = 0;       // files still going up
    int64_t total = 0;       // bytes of this round of uploads
    int64_t sent = 0;        //   ... of them there already
    int adding = 0;          // files being written in right now
    bool indexPending = false;  // the index not yet on the drive
    bool failing = false;    // the drive doesn't take it (retrying)
    bool operator==(const TrayState &) const = default;
};

class Tray {
public:
    Tray(std::function<void()> onOpen, std::function<void()> onLock);
    ~Tray();
    // false when there's no session bus (then there's simply no icon).
    bool start(const TrayState &initial);
    void update(const TrayState &s);
    void stop();

    // The icon's pixels (ARGB32, network byte order, as StatusNotifierItem's IconPixmap), for tests.
    static std::string pixmap(int size, const TrayState &s);
    // The status line (tooltip, menu).
    static std::string statusLine(const TrayState &s);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace vault
