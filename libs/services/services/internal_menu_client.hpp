#pragma once
// Persistent non-blocking helper connection to myshell-wm.sock for publishing an internal app's
// live context-aware menu (APP_MENU_STATE / APP_MENU_CLEAR) and receiving actions & filter
// queries (EVENT:APP_MENU_ACTION / EVENT:APP_MENU_FILTER).
// Pure POSIX + internal_menu.hpp, zero Qt/Wayland/Skia dependencies.

#include "services/internal_menu.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace stillwater::svc {

class InternalMenuClient {
public:
    InternalMenuClient() = default;
    ~InternalMenuClient() { close(); }
    InternalMenuClient(const InternalMenuClient &) = delete;
    InternalMenuClient &operator=(const InternalMenuClient &) = delete;

    int fd() const { return fd_; }
    bool connected() const { return fd_ >= 0; }

    void setCallbacks(std::function<void(const std::string &actionId)> onAction,
                      std::function<void(const std::string &query)> onFilter) {
        onAction_ = std::move(onAction);
        onFilter_ = std::move(onFilter);
    }

    // Attempts to connect if disconnected (throttled to once every 2 s).
    void ensureConnected(uint64_t nowMs);
    // Publishes `st` if connected and the serialized payload changed since last send.
    void publish(const InternalMenuState &st);
    // Reads pending lines from myshell-wm.sock and dispatches callbacks.
    void pump();
    void close();

private:
    bool sendLine(const std::string &line);

    int fd_ = -1;
    uint64_t nextRetryMs_ = 0;
    std::string rx_;
    std::string lastPayload_;
    std::function<void(const std::string &)> onAction_;
    std::function<void(const std::string &)> onFilter_;
};

}  // namespace stillwater::svc
