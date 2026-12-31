#include "speech/speaker.hpp"

#include "speech/ssip.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

extern char **environ;

namespace stillwater::speech {

namespace {
using Clock = std::chrono::steady_clock;
constexpr int kAnswerMs = 3000;
constexpr std::chrono::milliseconds kPatience{8000}, kLetter{250};  // the slowest voice needs a fifth of a second a letter
constexpr size_t kMostJobs = 512, kMostHeard = 1 << 20;

int connectTo(const std::string &path) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof a.sun_path) return -1;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && ::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0) return fd;
    if (fd >= 0) ::close(fd);
    return -1;
}

// The service is started by systemd as its socket is asked; where it isn't, as its own library does it.
void startService() {
    const std::string exe = programAt("speech-dispatcher");
    if (exe.empty()) return;
    char *argv[] = {const_cast<char *>(exe.c_str()), const_cast<char *>("--spawn"), nullptr};
    posix_spawn_file_actions_t files;  // it stays: nothing of ours with it
    posix_spawn_file_actions_init(&files);
    for (int fd = 0; fd < 3; ++fd) posix_spawn_file_actions_addopen(&files, fd, "/dev/null", O_RDWR, 0);
    pid_t pid = -1;
    const int rc = ::posix_spawn(&pid, exe.c_str(), &files, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&files);
    if (rc != 0) return;
    int status = 0;  // it goes into the background by itself
    for (const auto end = Clock::now() + std::chrono::seconds(4); Clock::now() < end;) {
        if (::waitpid(pid, &status, WNOHANG) != 0) return;
        ::usleep(20 * 1000);
    }
}

struct Line {
    int fd = -1;
    std::string in;
    std::string going;  // the message it is saying, "": none
    Clock::time_point until;  // by then it must have ended
    ~Line() { shut(); }
    void shut() {
        if (fd >= 0) ::close(fd);
        fd = -1, in.clear(), going.clear();
    }
    bool send(const std::string &s) {
        for (size_t at = 0; at < s.size();) {
            const ssize_t n = ::send(fd, s.data() + at, s.size() - at, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            at += size_t(n);
        }
        return true;
    }
    bool more() {
        char buf[4096];
        const ssize_t n = ::recv(fd, buf, sizeof buf, MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return true;
        if (n <= 0 || in.size() > kMostHeard) return false;
        in.append(buf, size_t(n));
        return true;
    }
    void happened(const ssip::Answer &a) {
        if ((a.code == 702 || a.code == 703) && !a.lines.empty() && a.lines[0] == going) going.clear();  // ended, cancelled: of a message by its number
    }
    // The answer to what was just sent; what happens meanwhile is noted. False: gone or silent.
    bool answer(ssip::Answer &a) {
        const auto end = Clock::now() + std::chrono::milliseconds(kAnswerMs);
        for (;;) {
            while (ssip::take(in, a)) {
                if (!a.event()) return true;
                happened(a);
            }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count();
            pollfd p{fd, POLLIN, 0};
            if (left <= 0 || (::poll(&p, 1, int(left)) <= 0 && errno != EINTR) || !more()) return false;
        }
    }
    bool ask(const std::string &s, ssip::Answer *to = nullptr) {
        ssip::Answer a;
        const bool ok = send(s + "\r\n") && answer(a);
        if (!ok) shut();
        else if (to) *to = a;
        return ok;
    }
    bool open(const std::string &client) {
        if (fd >= 0) return true;
        fd = connectTo(Speaker::socketPath());
        if (fd < 0) startService(), fd = connectTo(Speaker::socketPath());
        // user:program:connection, for the person's own settings by program (~/.config/speech-dispatcher/clients).
        return fd >= 0 && ask("SET self CLIENT_NAME stillwater:" + client + ":main") && ask("SET self NOTIFICATION END on") && ask("SET self NOTIFICATION CANCEL on") &&
               ask("SET self SSML_MODE off");
    }
    bool settings(const Config &c) {
        const std::string voice = ssip::word(c.voice);
        return ask("SET self RATE " + std::to_string(c.rate)) && ask("SET self PITCH " + std::to_string(c.pitch)) && ask("SET self VOLUME " + std::to_string(c.volume)) &&
               (voice.empty() || ask("SET self SYNTHESIS_VOICE " + voice));
    }
};
}  // namespace

std::string Speaker::socketPath() {
    if (const char *a = std::getenv("SPEECHD_ADDRESS"); a && !std::strncmp(a, "unix_socket:", 12)) return a + 12;
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    return rt && *rt ? std::string(rt) + "/speech-dispatcher/speechd.sock" : std::string();
}

bool Speaker::installed() { return !programAt("speech-dispatcher").empty() || ::access(socketPath().c_str(), W_OK) == 0; }

std::vector<std::string> Speaker::voices() {
    Line l;
    ssip::Answer a;
    std::vector<std::string> out;
    if (!l.open("settings") || !l.ask("LIST SYNTHESIS_VOICES", &a) || !a.good()) return out;
    for (size_t i = 0; i + 1 < a.lines.size() && out.size() < 2000; ++i) {  // "name\tlanguage\tvariant"; the last says OK
        const std::string &v = a.lines[i];
        const size_t t = v.find('\t');
        if (v.substr(0, t).find('+') != std::string::npos) continue;  // espeak's hundred ways to say each of its own
        out.push_back(t == std::string::npos ? v : v.substr(0, v.find('\t', t + 1)));
    }
    l.ask("QUIT");
    return out;
}

Speaker::Speaker(std::string client, std::function<void()> ended) : client_(std::move(client)), ended_(std::move(ended)) {
    wake_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    thread_ = std::thread([this] { run(); });
}

Speaker::~Speaker() {
    {
        std::lock_guard g(lock_);
        quit_ = true;
    }
    ::eventfd_write(wake_, 1);
    thread_.join();
    ::close(wake_);
}

void Speaker::settings(const Config &c) {
    {
        std::lock_guard g(lock_);
        config_ = c, configured_ = false;
    }
    ::eventfd_write(wake_, 1);
}

void Speaker::say(std::string text, How how) {
    if (text.empty()) return;
    {
        std::lock_guard g(lock_);
        if (how == How::Now) jobs_.clear(), jobs_.push_back({});
        if (jobs_.size() >= kMostJobs) return;
        jobs_.push_back({std::move(text), how});
        speaking_ = true;
    }
    ::eventfd_write(wake_, 1);
}

void Speaker::stop() {
    {
        std::lock_guard g(lock_);
        jobs_.clear(), jobs_.push_back({});
    }
    ::eventfd_write(wake_, 1);
}

bool Speaker::speaking() const {
    std::lock_guard g(lock_);
    return speaking_;
}

std::string Speaker::fault() const {
    std::lock_guard g(lock_);
    return fault_;
}

void Speaker::run() {
    Line line;
    for (;;) {
        Job job;
        Config config;
        bool have = false, tell = false, ended = false;
        {
            std::lock_guard g(lock_);
            if (quit_) break;
            // One message at a time is with the service: what is still here can be dropped at no cost.
            if (!jobs_.empty() && (line.going.empty() || jobs_.front().text.empty())) job = std::move(jobs_.front()), jobs_.pop_front(), have = true;
            config = config_, tell = !configured_ || line.fd < 0;
            if (!have && jobs_.empty() && line.going.empty() && speaking_) speaking_ = false, ended = true;
        }
        if (ended && ended_) ended_();
        if (!have) {
            pollfd p[2] = {{wake_, POLLIN, 0}, {line.fd, POLLIN, 0}};
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(line.until - Clock::now()).count();
            ::poll(p, line.fd >= 0 ? 2 : 1, line.going.empty() ? -1 : int(std::max<int64_t>(left, 0)));
            if (!line.going.empty() && Clock::now() >= line.until) {
                // With no sound output the service never says that it has ended.
                line.shut();
                std::lock_guard g(lock_);
                jobs_.clear();
                fault_ = "Speech Dispatcher never came to the end: is there a sound output?";
                continue;
            }
            eventfd_t n;
            if (p[0].revents) ::eventfd_read(wake_, &n);
            if (line.fd >= 0 && p[1].revents) {
                if (!line.more()) line.shut();  // it went: opened again with the next word
                for (ssip::Answer a; line.fd >= 0 && ssip::take(line.in, a);) line.happened(a);
            }
            continue;
        }
        if (job.text.empty()) {
            if (line.fd >= 0) line.ask("CANCEL self");
            line.going.clear();
            continue;
        }
        std::string fault;
        ssip::Answer a;
        if (!line.open(client_)) fault = installed() ? "Speech Dispatcher doesn't answer" : "Speech Dispatcher isn't installed";
        else if (tell && !line.settings(config)) fault = "Speech Dispatcher went away";
        else if (!line.ask(std::string("SET self PRIORITY ") + (job.how == How::Note ? "text" : "message")) || !line.ask("SPEAK", &a)) fault = "Speech Dispatcher went away";
        else if (a.code != 230) fault = "Speech Dispatcher takes no text";
        else if (!line.send(ssip::body(job.text)) || !line.answer(a)) line.shut(), fault = "Speech Dispatcher went away";
        else if (!a.good()) fault = "Speech Dispatcher can't say it";
        else line.going = a.lines.size() > 1 ? a.lines[0] : std::string(), line.until = Clock::now() + kPatience + job.text.size() * kLetter;
        std::lock_guard g(lock_);
        fault_ = fault;
        if (fault.empty() && config == config_) configured_ = true;
        if (!fault.empty()) jobs_.clear();
    }
    if (line.fd >= 0) line.ask("CANCEL self") && line.ask("QUIT");
}

}  // namespace stillwater::speech
