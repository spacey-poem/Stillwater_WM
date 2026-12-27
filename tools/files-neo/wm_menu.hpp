#pragma once
// Persistent non-blocking helper connection to myshell-wm.sock for publishing files-neo's
// context-aware app menu (folder view, selection, right-click menu, or media viewer) and
// receiving menu actions and live filter queries from the compositor / command palette.

#include "services/internal_menu.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace files {

class WmMenuClient {
public:
    WmMenuClient() = default;
    ~WmMenuClient() { close(); }
    WmMenuClient(const WmMenuClient &) = delete;
    WmMenuClient &operator=(const WmMenuClient &) = delete;

    int fd() const { return fd_; }
    bool connected() const { return fd_ >= 0; }

    void setCallbacks(std::function<void(const std::string &actionId)> onAction,
                      std::function<void(const std::string &query)> onFilter) {
        onAction_ = std::move(onAction);
        onFilter_ = std::move(onFilter);
    }

    // Attempts to connect if not already connected (throttled to every 2 s).
    void ensureConnected(uint64_t nowMs);
    // Publishes `st` if connected and the serialized JSON changed since the last send.
    void publish(const stillwater::svc::InternalMenuState &st);
    // Reads any pending lines from myshell-wm.sock and dispatches callbacks.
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

}  // namespace files
