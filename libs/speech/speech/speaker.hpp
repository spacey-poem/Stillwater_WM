// Says things by the system's speech service, Speech Dispatcher: its default voice and engine (espeak-ng, piper...), as the person set them
// up, for GNOME's Orca too. A thread of its own does the talking to it; nothing here waits.
#pragma once

#include "speech/config.hpp"

#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::speech {

class Speaker {
public:
    enum class How {
        Now,    // instead of what is being said: where the person has got to
        After,  // after it: a long text, a part at a time
        Note,   // after it, and dropped if something is said Now
    };
    // `ended` is told on its thread when all that was asked for has been said or was cut off.
    explicit Speaker(std::string client, std::function<void()> ended = {});
    ~Speaker();
    Speaker(const Speaker &) = delete;
    Speaker &operator=(const Speaker &) = delete;

    void settings(const Config &c);
    void say(std::string text, How how = How::Now);
    void stop();
    bool speaking() const;
    std::string fault() const;  // why nothing is heard, "": as far as is known it is

    static std::string socketPath();
    static bool installed();  // the service, or a socket somebody listens on
    // The voices it has ("name\tlanguage"); asks it, up to 3 s: not for a thread that draws.
    static std::vector<std::string> voices();

private:
    struct Job {
        std::string text;  // "": stop
        How how = How::Now;
    };
    void run();

    const std::string client_;
    const std::function<void()> ended_;
    mutable std::mutex lock_;
    std::deque<Job> jobs_;
    Config config_;
    bool configured_ = false, quit_ = false, speaking_ = false;
    std::string fault_;
    int wake_ = -1;
    std::thread thread_;
};

}  // namespace stillwater::speech
