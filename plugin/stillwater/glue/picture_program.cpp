#include "glue/picture_program.hpp"

#include "glue/capture_program.hpp"
#include "ui/picture.hpp"

#include <atomic>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace stillwater::iface::pictures {

namespace {
constexpr const char *kName = "stillwater-pictures";
constexpr uint64_t kIdleMs = 20000;
constexpr int kMainMs = 1500, kNeededMs = 2500, kThreadMs = 15000;  // how long a picture may take: where frames are drawn (3 s without an answer there ends us), and elsewhere
constexpr size_t kKept = 4;                       // processes kept for the next picture

struct Program {
    capture::Fd sock;
    pid_t pid = -1;
    uint64_t used = 0;
};
std::mutex mu;
std::vector<Program> idle;
std::vector<pid_t> gone;  // ending, to be waited for
std::function<void(const std::string &)> tell;
std::vector<std::string> notes;
bool missing = false, over = false;
std::atomic<bool> soon{false};
size_t asked = 0, refused = 0;

uint64_t nowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

void reap() {  // with `mu`
    std::erase_if(gone, [](pid_t p) { return ::waitpid(p, nullptr, WNOHANG) != 0; });
}

void drop(Program p, bool kill) {
    p.sock.reset();
    if (kill) ::kill(p.pid, SIGKILL);  // still our child, so still its number
    const std::lock_guard lock(mu);
    gone.push_back(p.pid);
    reap();
    if (!gone.empty()) soon = true;
}

// The host hears it on its own thread (tick).
void say(const std::string &what) {  // with `mu`
    soon = true;
    if (notes.size() < 50) notes.push_back("pictures: " + what);
}

bool take(Program &p, bool fresh) {
    {
        const std::lock_guard lock(mu);
        if (over) return false;
        if (!fresh && !idle.empty()) return p = std::move(idle.back()), idle.pop_back(), true;
    }
    const std::string err = capture::start(p.sock, p.pid, false, kName);
    if (err.empty()) return true;
    const std::lock_guard lock(mu);
    if (!missing) say(err);
    missing = true, soon = true;
    return false;
}

// The answer to one question. False: the program is of no more use. `died`: it was gone already, which is no fault of this picture.
bool ask(Program &p, const std::string &line, int file, sk_sp<SkImage> &out, std::string &why, bool &died, bool needed) {
    died = false;
    if (!capture::say(p.sock, line, {file})) return died = true, why = "gone", false;
    const int most = ::getpid() == ::gettid() ? (needed ? kNeededMs : kMainMs) : kThreadMs;
    pollfd fd{p.sock.fd, POLLIN, 0};
    const uint64_t until = nowMs() + uint64_t(most);
    for (;;) {
        const uint64_t now = nowMs();
        const int r = now < until ? ::poll(&fd, 1, int(until - now)) : 0;
        if (r > 0) break;
        if (r == 0) return why = "took too long", false;
        if (errno != EINTR) return why = "poll", false;
    }
    capture::Heard h = capture::hear(p.sock);
    if (h.what != capture::Heard::Line) return why = "ended over it", false;
    int w = 0, ht = 0;
    if (h.line.rfind("failed ", 0) == 0) return why = capture::plain(h.line.substr(7)), true;
    if (std::sscanf(h.line.c_str(), "picture %d %d", &w, &ht) != 2) return why = "said nonsense", false;
    const capture::Picture got = capture::mapped(std::make_shared<capture::Fd>(std::move(h.files[0])), w, ht, int64_t(w) * 4);
    if (!got) return why = "gave no picture", false;
    out = capture::imageOf(got);
    return true;
}

sk_sp<SkImage> decode(const std::string &path, const void *data, size_t size, ui::picture::Want want) {
    capture::Fd file = path.empty() ? capture::fileOf(data, size) : capture::Fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY));
    struct stat st {};
    if (!file || ::fstat(file.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size == 0) return nullptr;
    const std::string line = "decode " + std::to_string(std::max(0, want.square)) + " " + std::to_string(std::max(0, want.most));
    sk_sp<SkImage> out;
    std::string why;
    for (const bool fresh : {false, true}) {
        Program p;
        if (!take(p, fresh)) return nullptr;
        bool died = false;
        const bool good = ask(p, line, file.fd, out, why, died, want.needed);
        if (!good) drop(std::move(p), true);
        else {
            std::unique_lock lock(mu);
            p.used = nowMs();
            if (!over) idle.push_back(std::move(p));
            else lock.unlock(), ::kill(p.pid, SIGKILL), ::waitpid(p.pid, nullptr, 0);
        }
        if (!died) break;
    }
    const std::lock_guard lock(mu);
    ++asked;
    if (!out) ++refused, say((path.empty() ? std::string("a picture") : capture::plain(path)) + ": " + why);
    return out;
}
}  // namespace

void start(std::function<void(const std::string &)> log) {
    tell = std::move(log);
    ui::picture::setDecoder(decode);
}

void tick() {
    std::vector<Program> old;
    std::vector<std::string> news;
    {
        const std::lock_guard lock(mu);
        const uint64_t now = nowMs();
        for (size_t i = idle.size(); i-- > 0;)
            if (now - idle[i].used > kIdleMs || idle.size() > kKept) old.push_back(std::move(idle[i])), idle.erase(idle.begin() + ptrdiff_t(i));
        missing = false;  // it may have been installed
        reap();
        news.swap(notes);
        soon = !gone.empty();
    }
    if (tell)
        for (const std::string &n : news) tell(n);
    for (Program &p : old) drop(std::move(p), false);  // it ends with its socket
}

bool waiting() { return soon; }

void stop() {
    // The decoder stays: a thread that still asks gets no picture, never Skia.
    const std::lock_guard lock(mu);
    over = true, tell = nullptr;
    for (Program &p : idle) ::kill(p.pid, SIGKILL), gone.push_back(p.pid);
    idle.clear();
    for (const pid_t p : gone) ::waitpid(p, nullptr, 0);
    gone.clear();
}

std::string describe() {
    const std::lock_guard lock(mu);
    std::string s = "pictures asked " + std::to_string(asked) + " refused " + std::to_string(refused) + " programs";
    for (const Program &p : idle) s += " " + std::to_string(p.pid);
    return s;
}

}  // namespace stillwater::iface::pictures
