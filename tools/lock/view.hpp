// The lock's side of stillwater-lock-view (tools/lock-view/protocol.md): a lock screen package drawing in a
// process of its own. This starts it, hands it messages and holds its frames; what it asks is main.cpp's to
// decide. Nothing it does can unlock: it ends (any way) and the lock's own look is there.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <sys/types.h>
#include <wayland-client.h>

namespace lock {

class View {
public:
    ~View() { stop(); }

    // One of an output's buffers, as the view made it: the compositor may have it, and it stays while it's the
    // one shown last (the reveal copies it).
    struct Buffer {
        View *view = nullptr;
        int output = 0, n = 0;
        wl_buffer *wl = nullptr;
        const uint8_t *data = nullptr;
        size_t size = 0;
        int w = 0, h = 0;  // pixels
        bool attached = false, latest = false;
        int64_t minute = 0;
        uint64_t serial = 0;  // of the frame in it
    };

    // The person chose a plugin's lock screen (lock_screen.conf). Started; false: it isn't there.
    static bool chosen();
    // `home`: another account's look for a home folder (the login screen, util/login_look.hpp); the view is shut off from all else.
    bool start(wl_shm *shm, const std::string &home = {});
    void stop();
    bool running() const { return fd_ >= 0; }
    bool ready() const { return ready_; }
    int fd() const { return fd_; }
    // Reads what it says; false once it has gone (say so: failed()).
    bool read();
    // Each loop: pings; false when it hangs.
    bool alive(float now);

    void send(const std::string &message);
    void output(int id, int w, int h, double scale);
    void gone(int id);
    // The newest frame of an output, or null. shown(): attached to its surface; the view hears when it's free.
    Buffer *latest(int id);
    void shown(Buffer &b);

    std::function<void(int output)> onFrame;
    std::function<void(const std::string &action, const std::string &target, double value)> onAct;

private:
    static constexpr int kBuffers = 3;
    struct Output {
        int pw = 0, ph = 0;
        std::unique_ptr<Buffer> buffers[kBuffers];
    };
    void message(const std::string &m, int fd);
    void drop(std::unique_ptr<Buffer> &b);
    void free(Buffer &b);
    bool flush();
    static void released(void *data, wl_buffer *);

    wl_shm *shm_ = nullptr;
    int fd_ = -1;
    pid_t pid_ = -1;
    bool ready_ = false, broken_ = false;
    uint64_t serial_ = 0;
    std::map<int, Output> outputs_;
    std::deque<std::string> waiting_;
    float pingAt_ = -100, startedAt_ = -1;
    unsigned ping_ = 0, pong_ = 0;
};

}  // namespace lock
