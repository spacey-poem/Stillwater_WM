#pragma once
// The sign-in's way back from the browser: a listener on 127.0.0.1 that waits for one
// GET /callback?... and keeps its query. Its thread waits in poll() only, so stop() returns at once
// whatever a client does: one that connects and says nothing is dropped after a few seconds.
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace files::cloud {

class OAuthListener {
public:
    struct Limits {
        int clientMs = 5000;            // for one connection's request
        int totalMs = 10 * 60 * 1000;  // for the person to sign in
    };
    ~OAuthListener() { stop(); }

    // The port, or 0 with why. done is called on the listener's thread once poll() has an answer.
    uint16_t start(std::function<void()> done, std::string &why) { return start(std::move(done), why, Limits{}); }
    uint16_t start(std::function<void()> done, std::string &why, Limits limits);
    void stop();

    enum class State { Idle, Waiting, Done, Failed };
    // Done: text is the query; Failed: why. Either is given once.
    State poll(std::string &text);

private:
    void run(int listenFd, int stopFd, Limits limits, std::function<void()> done);
    void finish(State s, std::string text);

    std::mutex mu_;
    State state_ = State::Idle;
    std::string text_;
    int stopFd_ = -1;
    std::thread thread_;
};

}  // namespace files::cloud
