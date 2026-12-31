// stillwater-dictate: what is said into the microphone, as text (docs/speech.md). One process a dictation: the interface starts it when the
// person asks (parts/speech_part.*), types what it says into the window it was asked in, and ends it. The microphone is on exactly as long as
// it runs and has not been told to end. Sound is kept in memory only, and goes to the engine alone (engine.hpp).
//
//   EVENT:DICTATE_END           the microphone off; what was said till then is still written
//   DICTATE_STATE listening|hearing|working
//   DICTATE_TEXT <a line>       DICTATE_FAULT <why it can't be>: it ends
#include "engine.hpp"
#include "listen.hpp"
#include "wm_line.hpp"

#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <deque>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <thread>

extern char **environ;

namespace {
using namespace stillwater::speech;

// The default microphone, raw, on a pipe: by PipeWire's or PulseAudio's own recorder. STILLWATER_DICTATE_MIC: a test's, a command.
struct Mic {
    pid_t pid = -1;
    int fd = -1;
    std::string start() {
        std::vector<std::string> args;
        if (const char *t = std::getenv("STILLWATER_DICTATE_MIC"); t && *t) args = {"/bin/sh", "-c", t};
        else if (const std::string pw = programAt("pw-record"); !pw.empty()) args = {pw, "--media-role=Communication", "--format=s16", "--rate=16000", "--channels=1", "-"};
        else if (const std::string pa = programAt("parecord"); !pa.empty()) args = {pa, "--raw", "--format=s16le", "--rate=16000", "--channels=1", "--latency-msec=60"};
        else return "Neither pw-record nor parecord is installed (pipewire-utils, pulseaudio-utils)";
        int out[2];
        if (::pipe2(out, O_CLOEXEC) != 0) return "out of memory";
        std::vector<char *> argv;
        for (const std::string &a : args) argv.push_back(const_cast<char *>(a.c_str()));
        argv.push_back(nullptr);
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&files, out[1], 1);
        const int rc = ::posix_spawn(&pid, args[0].c_str(), &files, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&files);
        ::close(out[1]);
        fd = out[0];
        if (rc != 0) return pid = -1, "The microphone's recorder can't be started";
        return {};
    }
    void stop() {
        if (fd >= 0) ::close(fd);
        if (pid > 0) ::kill(pid, SIGTERM), ::waitpid(pid, nullptr, 0);
        fd = -1, pid = -1;
    }
    ~Mic() { stop(); }
};
}  // namespace

int main() {
    ::prctl(PR_SET_NAME, "stw-dictate");
    ::signal(SIGPIPE, SIG_IGN);
    WmLine wm("dictate");
    if (wm.fd() < 0) return std::fputs("stillwater-dictate: the session starts it\n", stderr), 1;
    const auto fail = [&](const std::string &why) { return wm.say("DICTATE_FAULT " + oneLine(why, 200)), 1; };
    const std::unique_ptr<Engine> engine = Engine::make(load());
    if (const std::string why = engine->fault(); !why.empty()) return fail(why);
    Mic mic;
    if (const std::string why = mic.start(); !why.empty()) return fail(why);

    std::mutex lock;
    std::condition_variable woken;
    std::deque<std::vector<int16_t>> todo;
    std::deque<std::string> said;
    std::string fault;
    bool working = false, over = false;
    const int wake = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    std::thread ears([&] {
        std::unique_lock g(lock);
        for (;;) {
            woken.wait(g, [&] { return over || !todo.empty(); });
            if (todo.empty()) return;
            const std::vector<int16_t> sound = std::move(todo.front());
            todo.pop_front();
            working = true;
            g.unlock();
            std::string why, text = engine->hear(sound, why);
            g.lock();
            working = false;
            if (!why.empty()) fault = why, todo.clear();
            else if (!text.empty()) said.push_back(std::move(text));
            ::eventfd_write(wake, 1);
        }
    });

    Listen listen;
    std::string state;
    int result = 0;
    int16_t half = 0;
    bool odd = false;
    for (bool there = true; there;) {
        bool busy = false;
        std::deque<std::string> texts;
        std::string why;
        {
            std::lock_guard g(lock);
            for (std::vector<int16_t> s; listen.take(s);) todo.push_back(std::move(s));
            busy = working || !todo.empty();
            texts.swap(said);
            why = fault;
        }
        woken.notify_one();
        for (const std::string &t : texts) wm.say("DICTATE_TEXT " + t);
        if (!why.empty()) {
            result = fail(why);
            break;
        }
        if (mic.fd < 0 && !busy) break;
        const std::string now = mic.fd >= 0 && listen.hearing() ? "hearing" : busy ? "working" : "listening";
        if (now != state) wm.say("DICTATE_STATE " + (state = now));
        pollfd p[3] = {{wm.fd(), POLLIN, 0}, {wake, POLLIN, 0}, {mic.fd, POLLIN, 0}};
        ::poll(p, 3, -1);
        eventfd_t n;
        if (p[1].revents) ::eventfd_read(wake, &n);
        if (p[2].revents) {
            char buf[8192];
            ssize_t got = ::read(mic.fd, buf + 1, sizeof buf - 1);
            if (got <= 0) mic.stop(), listen.finish();  // unplugged, or a test's sound at its end
            else {
                // Samples are two bytes, a pipe's pieces any number.
                char *at = buf + 1;
                if (odd) *--at = char(half), ++got;
                odd = got & 1;
                if (odd) half = at[got - 1];
                std::vector<int16_t> s(size_t(got / 2));
                std::memcpy(s.data(), at, s.size() * 2);
                listen.feed(s.data(), s.size());
            }
        }
        if (p[0].revents) there = wm.more();
        for (std::string line; wm.next(line);)
            if (line == "EVENT:DICTATE_END") mic.stop(), listen.finish();
    }
    {
        std::lock_guard g(lock);
        over = true, todo.clear();
        if (working) ::_exit(result);  // the interface is gone: nobody waits for the engine
    }
    woken.notify_one();
    ears.join();
    return result;
}
