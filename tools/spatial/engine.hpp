// Spatial sound engines: packages with parts.spatial (sdk/wit/spatial.wit, docs/plugins.md "Spatial sound engines"), run here. Nothing
// an engine does may be heard as a fault: whatever fails, hangs, is too slow or gives back no sound is left, and the caller goes on by
// itself (pan.hpp).
#pragma once

#include "plugins/package.hpp"
#include "spatial/ears.hpp"
#include "stillwater/swr.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace spatial {

constexpr const char *kUsualEngine = "dev.stillwater.spatial";
constexpr uint32_t kMostAtOnce = 256;  // samples a call

// A package's settings, as they are now. Made by the thread that watches the file, read by the sound's.
struct Values {
    std::map<std::string, stillwater::plugins::Value> of;
};
struct Live {
    std::atomic<const Values *> now{nullptr};
    std::deque<std::pair<int64_t, std::unique_ptr<const Values>>> all;  // the older ones may still be being read: kept a while
    void put(Values v);
};

// One of them, started: for one stream, one rate, one output.
class Engine {
public:
    struct From {
        stillwater::plugins::Package package;
        std::string stamp;  // which one: its folder, and its file's age
        std::shared_ptr<Live> settings;
    };
    // Compiles if it must, starts it, and has it do some silence. Seconds, at worst: never the sound's thread. null: *why.
    static std::unique_ptr<Engine> start(const From &from, int rate, bool phones, std::string &why);
    ~Engine();
    Engine(const Engine &) = delete;

    // The sound's thread. false: it is done for, and what is in ol, orr is nothing. n: kMostAtOnce at most.
    bool process(const swr_spatial_place &at, const float *l, const float *r, float *ol, float *orr, uint32_t n);
    bool reset();
    std::string why() const;  // it is done for

    std::string id, stamp;
    int rate = 48000;
    bool phones = false;
    uint32_t late = 0;  // samples

private:
    Engine() = default;
    friend struct Calls;
    swr_plugin *plugin_ = nullptr;
    std::shared_ptr<Live> live_;
    const Values *has_ = nullptr;
    const char *why_ = nullptr;
    float held_ = 1;    // the loudest the app was lately: nothing comes out louder
    float slow_ = 0;
    int logged_ = 0;
    std::map<int, std::shared_ptr<Ears>> *ears_ = nullptr;  // only while it starts
    std::string earsWhy_;
};

// Which one is in use, and making them, on a thread of its own.
class Engines {
public:
    struct Answer {
        uint32_t node = 0;  // whose it is; 0: nobody's, only whether it can be done
        bool renew = false;  // another one is to be used, or an update of it: ask again for all
        int rate = 0;
        bool phones = false;
        std::unique_ptr<Engine> engine;  // null: none, *why
        std::string why;
        std::string use, note;  // the package in use ("": none), and why it isn't the chosen one
    };
    explicit Engines(std::function<void()> wake);  // from its thread: there is something to take()
    ~Engines();
    void choose(std::string id);  // again: looks whether it has changed
    void ask(uint32_t node, int rate, bool phones);
    void failed(const Engine &e);  // while it sounded
    std::vector<Answer> take();

private:
    struct Job {
        enum What { Choose, Ask, Failed } what;
        uint32_t node = 0;
        int rate = 0;
        bool phones = false;
        std::string text, stamp;
    };
    void run();
    void put(Job j);
    void look(bool again);  // which there are
    void settings();
    Answer make(const Job &j);

    std::function<void()> wake_;
    std::mutex lock_;
    std::deque<Job> jobs_;
    std::vector<Answer> answers_;
    bool ending_ = false;
    int bell_ = -1, watch_ = -1;
    std::thread thread_;
    // The thread's.
    std::string chosen_ = kUsualEngine, missing_;
    std::vector<Engine::From> there_;  // the chosen one first
    std::map<std::string, std::shared_ptr<Live>> live_;
    struct Fault {
        int times = 0;
        int64_t last = 0;
        bool given = false;  // up
        std::string why;
    };
    std::map<std::string, Fault> faults_;  // by stamp and output
};

// Measures a package's engine and says what it finds; 0: nothing wrong (check.cpp). And one that writes a sound file, to be listened to.
int check(const std::string &dir);
int render(int argc, char **argv);

}  // namespace spatial
