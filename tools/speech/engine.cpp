#include "engine.hpp"

#include "listen.hpp"

#include <cerrno>
#include <csignal>
#include <chrono>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace stillwater::speech {
namespace {
constexpr int kLongestMs = 120 * 1000;  // for half a minute of sound, on a slow machine

class Whisper : public Engine {
public:
    explicit Whisper(const Config &c) : c_(c), exe_(programAt(c.engine)) {}
    std::string fault() const override {
        if (exe_.empty()) return c_.engine.empty() ? "No engine for dictation is chosen" : c_.engine + " isn't installed";
        if (c_.model.empty()) return "No model for dictation is chosen";
        if (::access(c_.model.c_str(), R_OK) != 0) return "The model can't be read: " + c_.model;
        return {};
    }
    std::string hear(const std::vector<int16_t> &sound, std::string &why) override {
        const std::string file = wav(sound);
        const int in = ::memfd_create("dictation", MFD_CLOEXEC);
        int out[2];
        if (in < 0 || ::write(in, file.data(), file.size()) != ssize_t(file.size()) || ::pipe2(out, O_CLOEXEC) != 0) {
            if (in >= 0) ::close(in);
            return why = "out of memory", std::string();
        }
        const std::vector<std::string> args{exe_, "-m", c_.model, "-l", c_.language.empty() ? "auto" : c_.language, "-nt", "-np", "-f", "/proc/self/fd/3"};
        std::vector<char *> argv;
        for (const std::string &a : args) argv.push_back(const_cast<char *>(a.c_str()));
        argv.push_back(nullptr);
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&files, out[1], 1);
        posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
        const int apart = ::fcntl(in, F_DUPFD_CLOEXEC, 10);  // (were it 3 already, it would stay close-on-exec)
        posix_spawn_file_actions_adddup2(&files, apart, 3);
        pid_t pid = -1;
        const int rc = ::posix_spawn(&pid, exe_.c_str(), &files, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&files);
        ::close(in), ::close(apart), ::close(out[1]);
        std::string said;
        bool late = false;
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(kLongestMs);
        while (rc == 0) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
            pollfd p{out[0], POLLIN, 0};
            if (left <= 0 || said.size() > 64 * 1024) {
                late = true, ::kill(pid, SIGKILL);
                break;
            }
            if (::poll(&p, 1, int(left)) <= 0) continue;
            char buf[4096];
            const ssize_t n = ::read(out[0], buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            said.append(buf, size_t(n));
        }
        ::close(out[0]);
        int status = -1;
        if (rc == 0) ::waitpid(pid, &status, 0);
        if (rc != 0 || late || !WIFEXITED(status) || WEXITSTATUS(status) != 0) return why = c_.engine + (late ? " took too long" : " failed"), std::string();
        return words(said);
    }

private:
    const Config c_;
    const std::string exe_;
};
}  // namespace

std::unique_ptr<Engine> Engine::make(const Config &c) { return std::make_unique<Whisper>(c); }

}  // namespace stillwater::speech
