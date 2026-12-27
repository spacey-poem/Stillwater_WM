#include "services/polkit_agent.hpp"

#include "services/sdbus.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

constexpr const char *kAuthority = "org.freedesktop.PolicyKit1";
constexpr const char *kAuthorityPath = "/org/freedesktop/PolicyKit1/Authority";
constexpr const char *kAgentPath = "/org/myshell/PolicyKit1/AuthenticationAgent";
constexpr const char *kAgentIface = "org.freedesktop.PolicyKit1.AuthenticationAgent";
constexpr const char *kCancelled = "org.freedesktop.PolicyKit1.Error.Cancelled";

std::string helperPath() {
    if (const char *e = std::getenv("MYSHELL_POLKIT_HELPER"); e && *e) return e;
    for (const char *p : {"/usr/lib/polkit-1/polkit-agent-helper-1", "/usr/libexec/polkit-1/polkit-agent-helper-1", "/usr/lib64/polkit-1/polkit-agent-helper-1"})
        if (::access(p, X_OK) == 0) return p;
    return "/usr/lib/polkit-1/polkit-agent-helper-1";
}

// polkit 126+: the helper runs as a root service per connection on this socket (systemd's
// polkit-agent-helper.socket, the helper with --socket-activated), and the binary itself is no
// longer setuid: run directly it can't read the password database, and PAM fails before it asks.
// Over the socket the helper reads the user's name, then the cookie; the rest is the same lines.
// -1 when there's no socket (an older polkit: the setuid binary) or $MYSHELL_POLKIT_HELPER is set.
int helperSocket() {
    if (const char *e = std::getenv("MYSHELL_POLKIT_HELPER"); e && *e) return -1;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::snprintf(a.sun_path, sizeof a.sun_path, "%s", "/run/polkit/agent-helper.socket");
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

std::string realNameOf(const std::string &login) {
    if (const passwd *pw = ::getpwnam(login.c_str()); pw && pw->pw_gecos && *pw->pw_gecos) {
        std::string g = pw->pw_gecos;
        g = g.substr(0, g.find(','));
        const size_t a = g.find_first_not_of(' '), b = g.find_last_not_of(' ');
        if (a != std::string::npos) return g.substr(a, b - a + 1);
    }
    return login;
}

// Whose password to ask for first: this user's when they may authorize, else root's, else the first.
int defaultIdentity(const std::vector<PolkitIdentity> &ids) {
    const passwd *me = ::getpwuid(::getuid());
    int root = -1;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (me && ids[i].name == me->pw_name) return int(i);
        if (ids[i].name == "root") root = int(i);
    }
    return root >= 0 ? root : 0;
}

}  // namespace

struct PolkitAgent::Request {
    std::string actionId, message, cookie;
    std::vector<std::pair<std::string, std::string>> details;
    std::vector<PolkitIdentity> identities;
    sd_bus_message *msg = nullptr;  // the call to answer when it ends
};

// The bus thread's state: the queue, the request on screen and its helper.
struct AgentBus {
    PolkitAgent *a = nullptr;
    sd_bus *bus = nullptr;
    sd_bus_slot *slot = nullptr;
    std::deque<PolkitAgent::Request> queue;
    bool active = false, held = false;
    PolkitAgent::Request cur;
    PolkitView view;
    // The helper.
    pid_t pid = 0;
    int in = -1, out = -1;
    std::string buf;
    bool prompted = false;
    bool waited = false;  // a module said what to do before any prompt (a fingerprint reader)
    std::vector<pid_t> zombies;
    std::string subjectSession;

    static int begin(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<AgentBus *>(ud);
        PolkitAgent::Request r;
        const char *action = nullptr, *message = nullptr, *icon = nullptr, *cookie = nullptr;
        if (sd_bus_message_read(m, "sss", &action, &message, &icon) < 0) return -EINVAL;
        r.actionId = action ? action : "";
        r.message = message ? message : "";
        std::fprintf(stderr, "polkit: asked for %s\n", r.actionId.c_str());
        if (sd_bus_message_enter_container(m, 'a', "{ss}") < 0) return -EINVAL;
        while (sd_bus_message_enter_container(m, 'e', "ss") > 0) {
            const char *k = nullptr, *v = nullptr;
            sd_bus_message_read(m, "ss", &k, &v);
            r.details.push_back({k ? k : "", v ? v : ""});
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
        if (sd_bus_message_read(m, "s", &cookie) < 0) return -EINVAL;
        r.cookie = cookie ? cookie : "";
        if (sd_bus_message_enter_container(m, 'a', "(sa{sv})") < 0) return -EINVAL;
        while (sd_bus_message_enter_container(m, 'r', "sa{sv}") > 0) {
            const char *kind = nullptr;
            sd_bus_message_read_basic(m, 's', &kind);
            uint32_t uid = UINT32_MAX;
            sdbus::readDict(m, [&](const char *name, sdbus::Var &v) {
                if (!std::strcmp(name, "uid")) uid = uint32_t(v.i);
            });
            // Only users: a group identity has no password to ask for.
            if (kind && !std::strcmp(kind, "unix-user") && uid != UINT32_MAX)
                if (const passwd *pw = ::getpwuid(uid)) r.identities.push_back({pw->pw_name, realNameOf(pw->pw_name)});
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
        if (r.identities.empty()) return sd_bus_reply_method_errorf(m, "org.freedesktop.PolicyKit1.Error.Failed", "No identity to authenticate as");
        r.msg = sd_bus_message_ref(m);
        self->queue.push_back(std::move(r));
        return 1;  // answered later
    }

    static int cancelCall(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<AgentBus *>(ud);
        const char *cookie = nullptr;
        if (sd_bus_message_read(m, "s", &cookie) < 0) return -EINVAL;
        self->withdraw(cookie ? cookie : "");
        return sd_bus_reply_method_return(m, "");
    }

    // polkitd withdrew a request (its caller went away, or it timed out).
    void withdraw(const std::string &cookie) {
        for (auto it = queue.begin(); it != queue.end(); ++it)
            if (it->cookie == cookie) {
                answer(*it, false, true);
                queue.erase(it);
                return;
            }
        if (active && cur.cookie == cookie) finish(false, true);
    }

    static void answer(PolkitAgent::Request &r, bool ok, bool cancelled, const char *error = nullptr) {
        if (!r.msg) return;
        if (cancelled) sd_bus_reply_method_errorf(r.msg, kCancelled, "Authentication cancelled");
        else if (error) sd_bus_reply_method_errorf(r.msg, "org.freedesktop.PolicyKit1.Error.Failed", "%s", error);
        else sd_bus_reply_method_return(r.msg, "");
        sd_bus_message_unref(r.msg);
        r.msg = nullptr;
        (void)ok;
    }

    void publish() {
        {
            std::lock_guard lock(a->mu_);
            if (!(a->shared_ == view)) a->shared_ = view, a->changed_ = true;
        }
        a->poke();
    }

    void stopHelper() {
        if (in >= 0) ::close(in), in = -1;
        if (out >= 0) ::close(out), out = -1;
        if (pid > 0) {
            ::kill(pid, SIGTERM);
            zombies.push_back(pid);
            pid = 0;
        }
        buf.clear();
    }

    void reap() {
        for (size_t i = 0; i < zombies.size();) {
            int st = 0;
            if (::waitpid(zombies[i], &st, WNOHANG) != 0) zombies.erase(zombies.begin() + long(i));
            else ++i;
        }
    }

    bool startHelper() {
        stopHelper();
        if (const int sock = helperSocket(); sock >= 0) {
            const std::string user = cur.identities.at(size_t(view.identityIndex)).name;
            in = sock;
            out = ::fcntl(sock, F_DUPFD_CLOEXEC, 0);
            if (out < 0) return stopHelper(), false;
            const std::string first = user + "\n" + cur.cookie + "\n";
            if (::send(in, first.data(), first.size(), MSG_NOSIGNAL) != ssize_t(first.size())) return stopHelper(), false;
            ::fcntl(out, F_SETFL, ::fcntl(out, F_GETFL) | O_NONBLOCK);  // (shared with `in`: lines are short)
            prompted = false;
            waited = false;
            view.busy = true;
            view.prompt.clear();
            view.echo = false;
            view.infoText.clear();
            return true;
        }
        int toChild[2], fromChild[2];
        if (::pipe2(toChild, O_CLOEXEC) < 0) return false;
        if (::pipe2(fromChild, O_CLOEXEC) < 0) return ::close(toChild[0]), ::close(toChild[1]), false;
        const std::string path = helperPath(), user = cur.identities.at(size_t(view.identityIndex)).name;
        pid = ::fork();
        if (pid < 0) {
            pid = 0;
            for (int fd : {toChild[0], toChild[1], fromChild[0], fromChild[1]}) ::close(fd);
            return false;
        }
        if (pid == 0) {
            ::dup2(toChild[0], 0);
            ::dup2(fromChild[1], 1);
            ::execl(path.c_str(), path.c_str(), user.c_str(), static_cast<char *>(nullptr));
            _exit(127);
        }
        ::close(toChild[0]);
        ::close(fromChild[1]);
        in = toChild[1];
        out = fromChild[0];
        ::fcntl(out, F_SETFL, ::fcntl(out, F_GETFL) | O_NONBLOCK);
        // The cookie is the first thing the helper reads.
        const std::string line = cur.cookie + "\n";
        (void)!::write(in, line.data(), line.size());
        prompted = false;
        waited = false;
        view.busy = true;
        view.prompt.clear();
        view.echo = false;
        view.infoText.clear();
        return true;
    }

    void startNext() {
        if (active || held || queue.empty()) return;
        cur = std::move(queue.front());
        queue.pop_front();
        active = true;
        view = PolkitView{};
        view.active = true;
        view.actionId = cur.actionId;
        view.message = cur.message;
        view.details = cur.details;
        view.identities = cur.identities;
        view.identityIndex = defaultIdentity(cur.identities);
        if (!startHelper()) finish(false, false, "Could not start the authentication helper");
        publish();
    }

    void hold(bool on) {
        held = on;
        if (!on || !active) return;
        stopHelper();
        queue.push_front(std::move(cur));
        cur = PolkitAgent::Request{};
        active = false;
        view = PolkitView{};
        publish();
    }

    // The request is over: answered, and the next one (if any) comes up.
    void finish(bool ok, bool cancelled, const char *error = nullptr) {
        stopHelper();
        answer(cur, ok, cancelled, error);
        cur = PolkitAgent::Request{};
        active = false;
        view = PolkitView{};
        publish();
        startNext();
    }

    void onLine(const std::string &line) {
        auto rest = [&](size_t n) {
            std::string t = line.size() > n ? line.substr(n + 1) : std::string();
            while (!t.empty() && (t.back() == ' ' || t.back() == '\r')) t.pop_back();
            return t;
        };
        if (line.rfind("PAM_PROMPT_ECHO_OFF", 0) == 0 || line.rfind("PAM_PROMPT_ECHO_ON", 0) == 0) {
            const bool echo = line.rfind("PAM_PROMPT_ECHO_ON", 0) == 0;
            // Past a fingerprint (out of tries or time): what it last said is a note now, not
            // an error on the password's field.
            if (waited && !prompted && !view.errorText.empty()) view.infoText = view.errorText, view.errorText.clear();
            else if (waited && !prompted) view.infoText.clear();
            prompted = true;
            view.busy = false;
            view.prompt = rest(echo ? 18 : 19);
            view.echo = echo;
        } else if (line.rfind("PAM_ERROR_MSG", 0) == 0) {
            view.errorText = rest(13);
            if (waited && !prompted) ++view.scanMisses;
        } else if (line.rfind("PAM_TEXT_INFO", 0) == 0) {
            view.infoText = rest(13);
            if (!prompted) waited = true;
        } else if (line == "SUCCESS") {
            finish(true, false);
            return;
        } else if (line == "FAILURE") {
            failed();
            return;
        }
        publish();
    }

    // A wrong password: the same request, a new PAM conversation. PAM giving up before it asked
    // anything (a locked account, bad configuration) would only spin: report it.
    void failed() {
        if (!prompted && !waited) {
            const std::string e = view.errorText.empty() ? "Authentication failed" : view.errorText;
            finish(false, false, e.c_str());
            return;
        }
        const uint32_t n = view.failures + 1;
        view.errorText = view.errorText.empty() ? "That didn't work. Try again." : view.errorText;
        const std::string err = view.errorText;
        if (!startHelper()) {
            finish(false, false, "Could not start the authentication helper");
            return;
        }
        view.errorText = err;
        view.failures = n;
        publish();
    }

    void readHelper() {
        char tmp[1024];
        for (;;) {
            const ssize_t n = ::read(out, tmp, sizeof tmp);
            if (n > 0) {
                buf.append(tmp, size_t(n));
                continue;
            }
            if (n == 0) {  // the helper is gone
                const bool had = !buf.empty();
                std::string rest = std::move(buf);
                buf.clear();
                if (had) onLine(rest);
                if (active && out >= 0) failed();
                return;
            }
            break;
        }
        size_t nl;
        while (active && out >= 0 && (nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            onLine(line);
        }
    }

    void command(const PolkitAgent::Cmd &c) {
        if (c.kind == PolkitAgent::Cmd::Hold) return hold(c.index != 0);
        if (!active) return;
        if (c.kind == PolkitAgent::Cmd::Submit) {
            if (view.busy || in < 0) return;
            view.busy = true;
            view.errorText.clear();
            view.infoText.clear();
            std::string line = c.text + "\n";
            // A socket (the socket helper) without SIGPIPE if it's gone; a pipe as before.
            if (::send(in, line.data(), line.size(), MSG_NOSIGNAL) < 0 && errno == ENOTSOCK) (void)!::write(in, line.data(), line.size());
            std::fill(line.begin(), line.end(), '\0');
            publish();
        } else if (c.kind == PolkitAgent::Cmd::Cancel) {
            finish(false, true);
        } else if (c.kind == PolkitAgent::Cmd::Select) {
            if (c.index < 0 || c.index >= int(cur.identities.size()) || c.index == view.identityIndex) return;
            view.identityIndex = c.index;
            view.errorText.clear();
            if (!startHelper()) finish(false, false, "Could not start the authentication helper");
            publish();
        }
    }
};

namespace {
const sd_bus_vtable kVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD_WITH_ARGS("BeginAuthentication",
                            SD_BUS_ARGS("s", action_id, "s", message, "s", icon_name, "a{ss}", details, "s", cookie, "a(sa{sv})", identities),
                            SD_BUS_NO_RESULT, AgentBus::begin, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("CancelAuthentication", SD_BUS_ARGS("s", cookie), SD_BUS_NO_RESULT, AgentBus::cancelCall, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END};

// RegisterAuthenticationAgent / Unregister...(subject (sa{sv}), [locale s,] object_path o).
int callAgent(sd_bus *bus, const char *method, const std::string &session, bool locale) {
    sd_bus_message *m = nullptr;
    if (sd_bus_message_new_method_call(bus, &m, kAuthority, kAuthorityPath, "org.freedesktop.PolicyKit1.Authority", method) < 0) return -1;
    sd_bus_message_open_container(m, 'r', "sa{sv}");
    sd_bus_message_append(m, "s", "unix-session");
    sd_bus_message_open_container(m, 'a', "{sv}");
    sd_bus_message_append(m, "{sv}", "session-id", "s", session.c_str());
    sd_bus_message_close_container(m);
    sd_bus_message_close_container(m);
    if (locale) {
        const char *l = std::getenv("LANG");
        sd_bus_message_append(m, "s", l && *l ? l : "en_US.UTF-8");
    }
    // RegisterAuthenticationAgent((sa{sv})ss) and Unregister((sa{sv})s): the path is a string.
    sd_bus_message_append(m, "s", kAgentPath);
    sd_bus_error err = SD_BUS_ERROR_NULL;
    const int r = sd_bus_call(bus, m, 3000 * 1000, &err, nullptr);
    // Each distinct refusal once (it's retried every 2 s), and the success: the journal then says
    // whether this process is the session's agent (the plugin's log, or the person's agent's).
    static std::string lastSaid;
    const std::string said = r < 0 ? std::string(method) + " for session " + session + " refused: " + (err.name ? err.name : "?") + " " + (err.message ? err.message : "")
                                   : std::string(method) + " for session " + session + ": ok";
    if (said != lastSaid) {
        lastSaid = said;
        std::fprintf(stderr, "polkit: %s\n", said.c_str());
    }
    sd_bus_error_free(&err);
    sd_bus_message_unref(m);
    return r;
}
}  // namespace

bool PolkitAgent::start() {
    if (thread_.joinable()) return true;
    notify_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    wake_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (notify_ < 0 || wake_ < 0) {
        stop();
        return false;
    }
    quit_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void PolkitAgent::stop() {
    quit_ = true;
    if (wake_ >= 0) {
        const uint64_t one = 1;
        (void)!::write(wake_, &one, sizeof one);
    }
    if (thread_.joinable()) thread_.join();
    registered_ = false;
    for (int *f : {&notify_, &wake_})
        if (*f >= 0) ::close(*f), *f = -1;
}

void PolkitAgent::poke() {
    if (notify_ < 0) return;
    const uint64_t one = 1;
    (void)!::write(notify_, &one, sizeof one);
}

bool PolkitAgent::take(PolkitView &out) {
    uint64_t n = 0;
    (void)!::read(notify_, &n, sizeof n);
    std::lock_guard lock(mu_);
    if (!changed_) return false;
    changed_ = false;
    out = shared_;
    return true;
}

void PolkitAgent::post(Cmd c) {
    {
        std::lock_guard lock(mu_);
        cmds_.push_back(std::move(c));
    }
    const uint64_t one = 1;
    (void)!::write(wake_, &one, sizeof one);
}

void PolkitAgent::submit(const std::string &response) { post({Cmd::Submit, response, 0}); }
void PolkitAgent::cancel() { post({Cmd::Cancel, {}, 0}); }
void PolkitAgent::selectIdentity(int index) { post({Cmd::Select, {}, index}); }
void PolkitAgent::hold(bool on) { post({Cmd::Hold, {}, on}); }
void PolkitAgent::retryNow() { post({Cmd::Retry, {}, 0}); }

void PolkitAgent::run() {
    AgentBus b;
    b.a = this;
    const char *sid = std::getenv("XDG_SESSION_ID");
    b.subjectSession = sid ? sid : "";
    // polkitd is on the system bus, and calls the agent back on the connection that registered.
    if (sd_bus_open_system(&b.bus) < 0 || !b.bus) return;
    sd_bus_set_method_call_timeout(b.bus, 3000 * 1000);
    if (sd_bus_add_object_vtable(b.bus, &b.slot, kAgentPath, kAgentIface, kVtable, &b) < 0) {
        sd_bus_flush_close_unref(b.bus);
        return;
    }
    // polkit takes one agent per session, first come first served: refused while another one
    // (the shell's) is registered. It tries every 2 s, and in a burst of 250 ms steps for 3 s
    // after retryNow() (the shell, which held it, has just exited).
    using Clock = std::chrono::steady_clock;
    auto nextTry = Clock::now();
    int burst = 0;
    auto tryRegister = [&] {
        if (registered_ || b.subjectSession.empty()) return;
        if (callAgent(b.bus, "RegisterAuthenticationAgent", b.subjectSession, true) >= 0) {
            registered_ = true;
            burst = 0;
        }
        poke();  // the compositor thread reads registered() (the flag, the log)
    };
    while (!quit_) {
        std::vector<Cmd> cmds;
        {
            std::lock_guard lock(mu_);
            cmds.swap(cmds_);
        }
        for (const Cmd &c : cmds) {
            if (c.kind == Cmd::Retry) {
                burst = 12;
                nextTry = Clock::now();
            } else {
                b.command(c);
            }
        }
        while (sd_bus_process(b.bus, nullptr) > 0) {}
        b.startNext();
        b.reap();
        int waitMs = 1000;
        if (!registered_) {
            const auto now = Clock::now();
            if (now >= nextTry) {
                tryRegister();
                const bool fast = burst > 0;
                if (fast) --burst;
                nextTry = now + std::chrono::milliseconds(fast ? 250 : 2000);
            }
            if (!registered_)
                waitMs = int(std::clamp<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(nextTry - Clock::now()).count(), 0, 1000));
        }
        pollfd fds[3] = {{sd_bus_get_fd(b.bus), short(sd_bus_get_events(b.bus)), 0}, {wake_, POLLIN, 0}, {b.out, POLLIN, 0}};
        poll(fds, b.out >= 0 ? 3 : 2, waitMs);
        if (fds[1].revents & POLLIN) {
            uint64_t v = 0;
            (void)!::read(wake_, &v, sizeof v);
        }
        if (b.out >= 0 && (fds[2].revents & (POLLIN | POLLHUP | POLLERR))) b.readHelper();
    }
    // Whatever is still asked is answered, so no caller is left waiting on an agent that is gone.
    if (b.active) AgentBus::answer(b.cur, false, true);
    for (auto &r : b.queue) AgentBus::answer(r, false, true);
    b.stopHelper();
    if (registered_) callAgent(b.bus, "UnregisterAuthenticationAgent", b.subjectSession, false);
    sd_bus_slot_unref(b.slot);
    sd_bus_flush_close_unref(b.bus);
    for (pid_t z : b.zombies) ::waitpid(z, nullptr, WNOHANG);
}

}  // namespace stillwater::svc
