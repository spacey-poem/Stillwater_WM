// myshell-userswitchd: the root half of instant user switching.
//
// The compositor runs as the primary user and can't do any of this itself:
// check another account's password (pam_unix's unix_chkpwd only checks the
// caller's own), open a logind session for it, or start processes as it.
// This daemon does those few things for the primary user's processes only,
// over a socket systemd hands it (myshell-userswitch.socket):
//
//   LIST                       which accounts can be switched to
//   UNLOCK <user> <password>   PAM-authenticate; the first time this boot
//                              also opens a logind session for <user> (so
//                              its user manager, D-Bus and runtime dir come
//                              up) and keeps it open until LOGOUT
//   START <user>               listening sockets in <user>'s runtime dir,
//                              owned by <user> — Wayland, then the shell's
//                              IPC (myshell-wm.sock) — passed back to the
//                              compositor (SCM_RIGHTS) to accept on: <user>'s
//                              apps and shell connect to the compositor
//                              directly, as themselves. Then starts their
//                              session (myshell-user-session.sh: their own
//                              shell) if it isn't running
//   PERSON <user> <token>      for a core that is the display manager (`display` in the
//                              config; nobody else may): <user>'s whole session as a process
//                              of their own (stillwater-session --person), started inside the
//                              logind session UNLOCK opened, and the socket the core talks to it
//                              over, passed back (SCM_RIGHTS). "ERR elsewhere": they have a desktop
//                              in another session (GDM's)
//   AGAIN                      from such a process itself, whose core is gone: a new socket (SCM_RIGHTS), whose
//                              other end waits here for the next core. That gets it by PERSON, as if the session
//                              were started then: after the password, always. Only from the very process this
//                              daemon started, and only once the core it was given to has ended.
//                              "ERR enough": two cores in ten minutes went that way (what is kept may be why),
//                              or no other came within 30 s
//   RESTARTING                 from root, who ends the display's core next (stillwater-system-setup display restart):
//                              not one of those two
//   LAUNCH <user> <token> <argv...>  run a program in <user>'s user manager
//                              (argv separated by \x1f)
//   GRANT <user>               <user>'s apps may reach the primary user's
//                              audio server (its PipeWire and Pulse sockets
//                              are world-connectable; the runtime dirs above
//                              them get a traverse-only ACL). Idempotent;
//                              the compositor sends it on every switch to
//                              <user>, so a restarted audio server is
//                              covered
//   SETTINGSD <user>           a connection to <user>'s settings daemon
//                              (myshell-settings.sock in their runtime dir),
//                              passed back (SCM_RIGHTS): the compositor's
//                              timers and settings follow whoever is on
//                              screen. Connected as <user> (a child that
//                              drops to their uid), never as root, so a
//                              link planted at that path reaches nothing
//                              they couldn't reach themselves
//   AUTOLOGIN ?|on|off         GDM's automatic login into the first `primary` account
//                              (the compositor's own, phase 7): /etc/gdm/
//                              custom.conf [daemon] AutomaticLoginEnable and
//                              AutomaticLogin. "?" answers "OK on" or "OK off".
//                              Changing it is root's alone
//   USERBUS <user>             a connection to <user>'s session bus, passed back (SCM_RIGHTS):
//                              the compositor's MPRIS (and whatever else reads the person's
//                              bus) follows whoever is on screen. Connected as <user> (as
//                              SETTINGSD): sd-bus's EXTERNAL authentication names no uid, so the
//                              bus takes the socket's, theirs
//   ONSCREEN -                 nobody's on screen (the greeter): clears /run/myshell/on-screen,
//                              which GRANT <user> sets to <user>. The polkit rule
//                              (49-myshell-on-screen.rules) gives that person what an active local
//                              session gets: their session has no seat, so polkit sees it as
//                              neither, and asked a password for a Wi-Fi scan or an SD card
//   ONSCREEN <user> <token>    <user>, who has a PERSON session, came on screen: the same for them, and the
//                              sound cards, cameras and gamepads are theirs now (devices.hpp)
//   POWER suspend|reboot|off   the greeter's power menu (phase 7): systemctl as root, so
//                              people signed in behind the greeter don't turn it into an
//                              administrator's question nobody at the greeter can answer
//   LOGOUT <user>              sign <user> out without touching the compositor:
//                              stops their session unit (their agent or
//                              shell, the apps it started, the session
//                              target), then closes the session opened by
//                              UNLOCK; logind stops their user manager once
//                              no session of theirs is left
//
// Being the primary account isn't enough to act as someone else: every program of that person's
// is. A right UNLOCK answers "OK <token>", random and the same until that session ends, and START,
// PERSON, LAUNCH, GRANT, SETTINGSD and USERBUS want it after the name (LAUNCH <user> <token> <argv...>).
// AUTOLOGIN on|off is root's alone: `stillwater-system-setup autologin` runs
// `myshell-userswitchd --autologin on|off`, through pkexec from Settings.
//
//   PIN <user> ?               the lock PIN of a switchable user or the asking account (root keeps
//                              them, pin_store.hpp): "OK <digits, 0: none> <tries left>"
//   PIN <user> SET <pin> <password>, PIN <user> CLEAR
//   PIN <user> CHECK <pin>     OK | ERR auth | ERR password (no tries left: the password first)
//   PIN <user> ALLOW <password>  the password was typed: the tries start over
//
// Wrong passwords are throttled per account: after 3 in a row, UNLOCK answers
// "ERR wait <seconds>" without asking PAM until the wait is over (5 s,
// doubling to 5 min); a right one resets it. Every UNLOCK, LOGOUT and refusal
// is logged (the journal: journalctl -u myshell-userswitch).
//
// One request per connection, answered with "OK ..." or "ERR <reason>".
// Who may switch to whom is /etc/myshell/user-switch.conf.

#include "../common/serve.hpp"
#include "devices.hpp"
#include "pin_store.hpp"

#include <security/pam_appl.h>

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <grp.h>
#include <initializer_list>
#include <map>
#include <poll.h>
#include <pwd.h>
#include <random>
#include <deque>
#include <signal.h>
extern "C" {  // (glibc before 2.39 forgets to say so)
#if __has_include(<sys/pidfd.h>)
#include <sys/pidfd.h>
#else
// glibc before 2.36 (EL9, which the release builds on): the system call itself.
#include <sys/syscall.h>
#include <unistd.h>
static int pidfd_open(pid_t pid, unsigned int flags) { return static_cast<int>(::syscall(SYS_pidfd_open, pid, flags)); }
#endif
}
#include <sstream>
#include <string>
#include <sys/mount.h>
#include <sys/random.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

constexpr const char *kConfigPath = "/etc/myshell/user-switch.conf";
constexpr const char *kPamService = "myshell-switch";
// PAM_RHOST during pam_authenticate only. Sign-in and unlocking take a typed password, as a finger
// or a face can't unlock the keyring or the app storage. What makes sure of it is the service:
// myshell-switch asks stillwater-password, which has no other module. This is for one written
// before that, on the system's own stack: pam_fprintd skips a request whose host isn't local
// (pam_visage doesn't look).
constexpr const char *kPasswordOnlyHost = "stillwater-password-only";
// The Wayland socket START makes, inside the target's XDG_RUNTIME_DIR.
constexpr const char *kWaylandSocket = "wayland-myshell";
// The shell's IPC socket (compositor/src/ipc/ipc_server.cpp), same place a
// primary session has it.
constexpr const char *kIpcSocket = "myshell-wm.sock";
// The switched-to user's session: their shell, Files service, portals.
#ifndef STILLWATER_BINDIR
#define STILLWATER_BINDIR "/usr/local/bin"
#endif
constexpr const char *kUserSession = STILLWATER_BINDIR "/myshell-user-session.sh";
constexpr const char *kUserSessionUnit = "myshell-user-session.service";
// A person's session on a core that is the display manager (PERSON; docs/split-plan.md, section 15).
constexpr const char *kPersonSession = STILLWATER_BINDIR "/stillwater-session";
// Only when not socket-activated (a manual run while developing).
constexpr const char *kFallbackListen = "/run/myshell/user-switch.sock";
constexpr int kRequestTimeoutMs = 5000;
constexpr size_t kMaxRequest = 64 * 1024;
// pam_systemd waits for the user manager to come up on a first login.
constexpr int kSessionOpenTimeoutMs = 90000;

void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void logf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

void wipe(std::string &s) {
    if (!s.empty()) explicit_bzero(s.data(), s.size());
    s.clear();
}

std::string trim(const std::string &s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

// The compositor account the request being handled came from (uid): one of `primary`'s.
std::string g_requester;

struct Config {
    // `primary = myshell akhil`: every account the compositor may run as (GDM starting its own
    // account, or a person logging in as themselves). `primary` is the one asking now (the one
    // running the compositor: its audio server, never switched to), `display` the first, which
    // GDM logs in automatically when AUTOLOGIN is on.
    std::vector<std::string> primaries;
    std::string primary, display;
    std::vector<std::string> users;
    bool remember = true;
    // An account that isn't on screen is muted (the compositor runs
    // myshell-audio-focus) — or keeps playing.
    bool muteBackground = true;
    // `display = stillwater`: the account of a core that is the display manager. It signs in `people`
    // (none named: every person's account), each into a session of their own; `primary` and `users`
    // are for a compositor that is somebody's session, and stay as they are beside it.
    std::string displayCore;
    std::vector<std::string> people;
    bool asDisplay = false;  // it is the one asking
};

// Every account a person signs in to: from 1000 on, with a shell.
std::vector<std::string> everyPerson(const std::string &but) {
    std::vector<std::string> out;
    setpwent();
    while (const struct passwd *pw = getpwent()) {
        const std::string shell = pw->pw_shell ? pw->pw_shell : "";
        const std::string prog = shell.substr(shell.rfind('/') + 1);
        if (pw->pw_uid < 1000 || pw->pw_uid >= 60000 || prog == "nologin" || prog == "false" || pw->pw_name == but) continue;
        out.push_back(pw->pw_name);
    }
    endpwent();
    return out;
}

Config loadConfig() {
    Config c;
    std::ifstream in(kConfigPath);
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line.substr(0, line.find('#')));
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(line.substr(0, eq));
        std::string value = trim(line.substr(eq + 1));
        if (key == "primary") {
            std::replace(value.begin(), value.end(), ',', ' ');
            std::istringstream words(value);
            std::string w;
            while (words >> w) c.primaries.push_back(w);
        } else if (key == "users") {
            std::replace(value.begin(), value.end(), ',', ' ');
            std::istringstream words(value);
            std::string w;
            while (words >> w) c.users.push_back(w);
        } else if (key == "display") {
            c.displayCore = value;
        } else if (key == "people") {
            std::replace(value.begin(), value.end(), ',', ' ');
            std::istringstream words(value);
            std::string w;
            while (words >> w) c.people.push_back(w);
        } else if (key == "remember") {
            c.remember = value == "true" || value == "yes" || value == "1";
        } else if (key == "background_audio") {
            c.muteBackground = value != "play";
        }
    }
    if (!c.primaries.empty()) c.display = c.primary = c.primaries.front();
    if (std::find(c.primaries.begin(), c.primaries.end(), g_requester) != c.primaries.end()) c.primary = g_requester;
    if (!c.displayCore.empty()) {
        if (c.people.empty()) c.people = everyPerson(c.displayCore);
        if (g_requester == c.displayCore) c.asDisplay = true, c.primary = c.displayCore, c.users = c.people;
    }
    return c;
}

// --- PAM -----------------------------------------------------------------

int pamConversation(int count, const struct pam_message **msg, struct pam_response **resp, void *data) {
    auto *password = static_cast<const std::string *>(data);
    auto *replies = static_cast<struct pam_response *>(calloc(count, sizeof(struct pam_response)));
    if (!replies) return PAM_BUF_ERR;
    for (int i = 0; i < count; ++i) {
        if (msg[i]->msg_style != PAM_PROMPT_ECHO_OFF && msg[i]->msg_style != PAM_PROMPT_ECHO_ON) continue;
        replies[i].resp = strdup(password->c_str());
        if (!replies[i].resp) {
            for (int j = 0; j < i; ++j) {
                if (replies[j].resp) {
                    explicit_bzero(replies[j].resp, strlen(replies[j].resp));
                    free(replies[j].resp);
                }
            }
            free(replies);
            return PAM_BUF_ERR;
        }
    }
    *resp = replies;
    return PAM_SUCCESS;
}

// Password and account checks only — for a user whose session is already
// open (a later switch with remember off, or unlocking their lock screen).
bool pamCheck(const std::string &user, const std::string &password) {
    const struct pam_conv conv = { pamConversation, const_cast<std::string *>(&password) };
    pam_handle_t *h = nullptr;
    if (pam_start(kPamService, user.c_str(), &conv, &h) != PAM_SUCCESS) return false;
    pam_set_item(h, PAM_RHOST, kPasswordOnlyHost);
    int rc = pam_authenticate(h, 0);
    pam_set_item(h, PAM_RHOST, nullptr);
    if (rc == PAM_SUCCESS) rc = pam_acct_mgmt(h, 0);
    pam_end(h, rc);
    return rc == PAM_SUCCESS;
}

// --- Sessions --------------------------------------------------------------

struct Session {
    pid_t pid = -1;     // the process holding the PAM session open
    uid_t uid = 0;
    gid_t gid = 0;
    std::string token;  // what acting as this account takes (UNLOCK's answer)
    int control = -1;   // to the holder: a descriptor sent starts their session on it (PERSON)
    bool started = false, person = false;  // what is theirs to end: START's sockets and units, PERSON's session
    pid_t personPid = -1;                  // PERSON's process,
    int life = -1;                         // and a pidfd of it
    int waiting = -1;                      // the next core's end of its socket (AGAIN)
    bool enough = false;                   // it isn't kept another time
};
std::map<std::string, Session> g_sessions;

void drop(int &fd) {
    if (fd >= 0) close(fd);
    fd = -1;
}
// By a pidfd; none: ended.
bool ended(int pidfd, int waitMs = 0) {
    struct pollfd p = { pidfd, POLLIN, 0 };
    return pidfd < 0 || poll(&p, 1, waitMs) > 0;
}
void forget(std::map<std::string, Session>::iterator it) {
    for (int *fd : { &it->second.control, &it->second.life, &it->second.waiting }) drop(*fd);
    g_sessions.erase(it);
}

// The display's cores: the one that has people, and whatever of that account asked lately (the core and its login
// screen): while one lives, somebody can still type a password.
int g_core = -1;
bool g_coreCounted = false;       // its end is in g_coresGone
std::deque<time_t> g_coresGone;   // when
std::map<pid_t, int> g_display;   // pidfds
time_t g_displayAt = 0;           // when one lived last
constexpr int kAgainWithin = 600;
time_t g_restarting = 0;          // RESTARTING: the core that ends until then was meant to
bool g_goneOnPurpose = false;     // as the last one was

time_t now() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}
void displaySeen(pid_t pid) {
    std::erase_if(g_display, [](auto &d) { return ended(d.second) && (drop(d.second), true); });
    if (!g_display.count(pid) && g_display.size() < 64)
        if (const int fd = pidfd_open(pid, 0); fd >= 0) g_display[pid] = fd;
}
int againSeconds() {  // (the variable: for tests)
    const char *e = getenv("MYSHELL_AGAIN_SECONDS");
    return e && atoi(e) > 0 ? atoi(e) : 30;
}
// Those that wait for a core that doesn't come.
void waitingTick() {
    const bool any = std::any_of(g_sessions.begin(), g_sessions.end(), [](const auto &s) { return s.second.waiting >= 0; });
    if (!any) return;
    if (std::any_of(g_display.begin(), g_display.end(), [](const auto &d) { return !ended(d.second); })) return void(g_displayAt = now());
    if (now() - g_displayAt < againSeconds()) return;
    for (auto &[name, s] : g_sessions) {
        if (s.waiting < 0) continue;
        logf("%s's session: no core came for it", name.c_str());
        s.enough = true;
        drop(s.waiting);
    }
}

// 128 random bits in hex; "" if the kernel gives none.
std::string newToken() {
    unsigned char b[16];
    if (getrandom(b, sizeof b, 0) != ssize_t(sizeof b)) return {};
    std::string out;
    for (unsigned char c : b) out += "0123456789abcdef"[c >> 4], out += "0123456789abcdef"[c & 15];
    return out;
}

bool sameToken(const std::string &a, const std::string &b) {
    if (a.empty() || a.size() != b.size()) return false;
    unsigned char d = 0;
    for (size_t i = 0; i < a.size(); ++i) d |= static_cast<unsigned char>(a[i] ^ b[i]);
    return d == 0;
}

bool sendFd(int to, int fd) {
    char byte = 'p';
    struct iovec iov = { &byte, 1 };
    alignas(struct cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
    struct msghdr mh = {};
    mh.msg_iov = &iov, mh.msg_iovlen = 1, mh.msg_control = control, mh.msg_controllen = sizeof control;
    struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
    cm->cmsg_level = SOL_SOCKET, cm->cmsg_type = SCM_RIGHTS, cm->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &fd, sizeof fd);
    return sendmsg(to, &mh, MSG_NOSIGNAL) == 1;
}
// -1: the other end is gone; -2: nothing that reads.
int takeFd(int from) {
    char byte;
    struct iovec iov = { &byte, 1 };
    alignas(struct cmsghdr) char control[CMSG_SPACE(sizeof(int))];
    struct msghdr mh = {};
    mh.msg_iov = &iov, mh.msg_iovlen = 1, mh.msg_control = control, mh.msg_controllen = sizeof control;
    if (recvmsg(from, &mh, MSG_CMSG_CLOEXEC) <= 0) return -1;
    struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
    if (!cm || cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS) return -2;
    int fd;
    memcpy(&fd, CMSG_DATA(cm), sizeof fd);
    return fd;
}

// The person's session (stillwater-session --person), as them, `sock` at 3: from inside their PAM
// session, with what that says for an environment and nothing of this daemon's.
pid_t startPerson(pam_handle_t *h, const std::string &user, int sock) {
    const struct passwd *pw = getpwnam(user.c_str());
    if (!pw) return -1;
    std::vector<std::string> env;
    char **list = pam_getenvlist(h);
    auto has = [&](const char *name) {
        const size_t n = strlen(name);
        return std::any_of(env.begin(), env.end(), [&](const std::string &e) { return e.compare(0, n, name) == 0 && e[n] == '='; });
    };
    for (char **e = list; e && *e; ++e) env.push_back(*e), free(*e);
    free(list);
    for (const auto &[name, value] : std::initializer_list<std::pair<const char *, std::string>>{
             { "HOME", pw->pw_dir }, { "USER", user }, { "LOGNAME", user }, { "SHELL", pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/sh" },
             { "PATH", "/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin:/sbin" }, { "XDG_RUNTIME_DIR", "/run/user/" + std::to_string(pw->pw_uid) } })
        if (!has(name)) env.push_back(std::string(name) + "=" + value);
    const pid_t pid = fork();
    if (pid != 0) return pid;
    setsid();
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    // (The socket first out of the way of 0, as this has no stdin.)
    const int s = fcntl(sock, F_DUPFD, 10), null = open("/dev/null", O_RDONLY);
    if (s < 0 || dup2(null, 0) < 0 || dup2(s, 3) < 0) _exit(126);
    close_range(4, ~0U, 0);
    if (initgroups(pw->pw_name, pw->pw_gid) != 0 || setgid(pw->pw_gid) != 0 || setuid(pw->pw_uid) != 0) _exit(126);
    if (chdir(pw->pw_dir) != 0 && chdir("/") != 0) _exit(126);
    umask(022);
    std::vector<char *> envp;
    for (auto &e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    char *const argv[] = { const_cast<char *>(kPersonSession), const_cast<char *>("--person"), nullptr };
    execve(kPersonSession, argv, envp.data());
    logf("%s: %s", kPersonSession, strerror(errno));
    _exit(127);
}

void endPerson(pid_t &pid) {
    if (pid <= 0) return;
    kill(pid, SIGTERM);  // stillwater-person ends what it started
    for (int i = 0; i < 40; ++i) {
        if (waitpid(pid, nullptr, WNOHANG) != 0) return void(pid = -1);
        usleep(100 * 1000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    pid = -1;
}

// What a session's holder does all its life: starts the person's session when the daemon sends the
// socket for it, and goes on SIGTERM (the daemon's, or logind's: `loginctl terminate-session`).
void holdSession(pam_handle_t *h, const std::string &user, int control) {
    sigset_t set;
    sigemptyset(&set);
    for (int s : { SIGTERM, SIGINT, SIGHUP, SIGCHLD }) sigaddset(&set, s);
    sigprocmask(SIG_BLOCK, &set, nullptr);
    const int signals = signalfd(-1, &set, SFD_CLOEXEC);
    pid_t person = -1;
    for (;;) {
        struct pollfd p[] = { { signals, POLLIN, 0 }, { control, POLLIN, 0 } };
        if (poll(p, 2, -1) < 0 && errno != EINTR) break;
        if (p[0].revents) {
            struct signalfd_siginfo si;
            if (read(signals, &si, sizeof si) != ssize_t(sizeof si)) break;
            if (si.ssi_signo != SIGCHLD) break;
            for (pid_t c; (c = waitpid(-1, nullptr, WNOHANG)) > 0;)
                if (c == person) person = -1;
        }
        if (!p[1].revents) continue;
        const int sock = takeFd(control);
        if (sock == -1) {  // the daemon went; the session stays
            close(control);
            control = -1;
            continue;
        }
        if (sock < 0) continue;
        endPerson(person);  // one left from a core that is gone
        person = startPerson(h, user, sock);
        close(sock);
        (void)!send(control, &person, sizeof person, MSG_NOSIGNAL);  // (-1: it couldn't)
    }
    endPerson(person);
}

// Forks the process that owns user's session for as long as it lasts — the
// same shape as login(1) or sshd: it authenticates, opens the session
// (pam_systemd registers it with logind and moves this process into its
// scope, which starts user@UID.service), then waits, still root, to close it
// again on SIGTERM. Returns '\0' on success, else the step that failed.
char openSession(const std::string &user, std::string &password, bool display, pid_t *outPid, int *outControl) {
    int pipeFd[2];
    if (pipe2(pipeFd, O_CLOEXEC) != 0) return 'P';
    int controlFd[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, controlFd) != 0) {
        close(pipeFd[0]), close(pipeFd[1]);
        return 'P';
    }

    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGHUP);
    sigprocmask(SIG_BLOCK, &block, &old);

    const pid_t pid = fork();
    if (pid < 0) {
        sigprocmask(SIG_SETMASK, &old, nullptr);
        close(pipeFd[0]);
        close(pipeFd[1]);
        close(controlFd[0]), close(controlFd[1]);
        wipe(password);
        return 'F';
    }
    if (pid == 0) {
        // Nothing of the daemon's: no listening or client sockets kept open
        // for the session's lifetime.
        const int up = fcntl(pipeFd[1], F_DUPFD_CLOEXEC, 10), down = fcntl(controlFd[1], F_DUPFD_CLOEXEC, 10);
        const int report = 3, control = 4;
        if (dup3(up, report, O_CLOEXEC) < 0 || dup3(down, control, O_CLOEXEC) < 0) _exit(1);
        close_range(5, ~0U, 0);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        auto fail = [report](char step) {
            (void)!write(report, &step, 1);
            _exit(1);
        };

        const struct pam_conv conv = { pamConversation, &password };
        pam_handle_t *h = nullptr;
        if (pam_start(kPamService, user.c_str(), &conv, &h) != PAM_SUCCESS) fail('P');
        // Seatless: the seat (and its devices) stays the primary session's.
        pam_putenv(h, "XDG_SESSION_TYPE=wayland");
        pam_putenv(h, "XDG_SESSION_CLASS=user");
        pam_putenv(h, "XDG_SESSION_DESKTOP=MyShell");
        // Where nobody else has a session on the seat: the GPU, from logind, for as long as the session lasts
        // (systemd 260 or newer). Sound, cameras and gamepads go to who is on screen: devices.hpp.
        if (display) pam_putenv(h, "XDG_SESSION_EXTRA_DEVICE_ACCESS=render");
        // The password, not a finger: the keyring and the app storage need it (kPasswordOnlyHost).
        // Cleared again before the session, which pam_systemd would otherwise mark remote.
        pam_set_item(h, PAM_RHOST, kPasswordOnlyHost);
        int rc = pam_authenticate(h, 0);
        pam_set_item(h, PAM_RHOST, nullptr);
        if (rc != PAM_SUCCESS) { pam_end(h, rc); wipe(password); fail('A'); }
        rc = pam_acct_mgmt(h, 0);
        if (rc != PAM_SUCCESS) { pam_end(h, rc); wipe(password); fail('C'); }
        pam_setcred(h, PAM_ESTABLISH_CRED);
        rc = pam_open_session(h, 0);
        wipe(password);
        if (rc != PAM_SUCCESS) {
            logf("pam_open_session(%s): %s", user.c_str(), pam_strerror(h, rc));
            pam_setcred(h, PAM_DELETE_CRED);
            pam_end(h, rc);
            fail('S');
        }
        const char ok = '\0';
        (void)!write(report, &ok, 1);
        close(report);

        // Its logind id, to take along anything started inside it (the
        // keyring daemon pam_oo7 / pam_gnome_keyring launched): closing the PAM session
        // alone leaves logind keeping it, "closing", for as long as that runs.
        const char *sessionId = pam_getenv(h, "XDG_SESSION_ID");
        const std::string id = sessionId ? sessionId : "";
        holdSession(h, user, control);
        pam_close_session(h, 0);
        pam_setcred(h, PAM_DELETE_CRED);
        pam_end(h, PAM_SUCCESS);
        if (!id.empty()) {
            // Gone before LOGOUT answers: a sign-in right after would otherwise meet the old
            // session still "closing", its keyring daemon unlocked by the new login, dying with
            // it a while later (then a locked one starts and prompts), and its polkit agent's
            // session the dead one.
            auto loginctl = [](std::initializer_list<const char *> args) {
                std::vector<const char *> argv{"loginctl"};
                argv.insert(argv.end(), args);
                argv.push_back(nullptr);
                const pid_t p = fork();
                if (p == 0) {
                    const int null = open("/dev/null", O_WRONLY);
                    if (null >= 0) { dup2(null, 1); dup2(null, 2); }
                    execvp("loginctl", const_cast<char *const *>(argv.data()));
                    _exit(127);
                }
                int st = 0;
                if (p < 0 || waitpid(p, &st, 0) != p) return -1;
                return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
            };
            loginctl({"terminate-session", id.c_str()});
            for (int i = 0; i < 100 && loginctl({"show-session", id.c_str()}) == 0; ++i) {
                if (i == 40) loginctl({"kill-session", "--signal=KILL", id.c_str()});
                usleep(100 * 1000);
            }
        }
        _exit(0);
    }

    sigprocmask(SIG_SETMASK, &old, nullptr);
    close(pipeFd[1]);
    close(controlFd[1]);
    wipe(password);

    char result = 'T';
    struct pollfd pfd = { pipeFd[0], POLLIN, 0 };
    if (poll(&pfd, 1, kSessionOpenTimeoutMs) > 0) {
        char c;
        result = read(pipeFd[0], &c, 1) == 1 ? c : 'E';
    }
    close(pipeFd[0]);
    if (result != '\0') {
        kill(pid, SIGKILL);
        waitpid(pid, nullptr, 0);
        close(controlFd[0]);
        return result;
    }
    *outControl = controlFd[0];
    *outPid = pid;
    return '\0';
}

// Session holders that have gone (killed, or their session ended some other
// way) are forgotten, so the next UNLOCK opens a fresh one.
void reapSessions() {
    for (auto it = g_sessions.begin(); it != g_sessions.end();) {
        if (waitpid(it->second.pid, nullptr, WNOHANG) == it->second.pid) {
            logf("session of %s ended", it->first.c_str());
            forget(it++);
        } else {
            ++it;
        }
    }
}

// Who's on screen, for the polkit rule: /run/myshell/on-screen, world-readable (polkitd reads it
// as its own user), replaced whole.
void setOnScreen(const std::string &user) {
    const std::string path = "/run/myshell/on-screen", tmp = path + ".tmp";
    mkdir("/run/myshell", 0755);
    if (std::FILE *f = std::fopen(tmp.c_str(), "w")) {
        std::fprintf(f, "%s\n", user.c_str());
        std::fclose(f);
        chmod(tmp.c_str(), 0644);
        rename(tmp.c_str(), path.c_str());
    }
}

// Who is signed in on the display, for the devices.
std::vector<devices::Person> displayPeople() {
    std::vector<devices::Person> out;
    for (const auto &[name, s] : g_sessions)
        if (s.person) out.push_back({ name, s.uid });
    return out;
}

void closeSession(const std::string &user) {
    auto it = g_sessions.find(user);
    if (it == g_sessions.end()) return;
    if (it->second.person && devices::has(it->second.uid)) {
        it->second.person = false;  // (their sound ends with their session)
        devices::give(nullptr, displayPeople());
    }
    const pid_t pid = it->second.pid;
    const std::string dir = "/run/user/" + std::to_string(it->second.uid) + "/";
    if (it->second.started) {  // (another session of theirs may have its own there)
        unlink((dir + kWaylandSocket).c_str());
        unlink((dir + kIpcSocket).c_str());
    }
    for (int *fd : { &it->second.control, &it->second.life, &it->second.waiting }) drop(*fd);
    kill(pid, SIGTERM);
    // The holder waits for logind to drop the session (up to 10 s, see openSession).
    for (int i = 0; i < 120; ++i) {
        if (waitpid(pid, nullptr, WNOHANG) == pid) {
            g_sessions.erase(it);
            return;
        }
        usleep(100 * 1000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    g_sessions.erase(it);
}

// --- Running things --------------------------------------------------------

// Runs argv to completion (stdout/stderr to the journal); its exit status, or -1.
int run(const std::vector<std::string> &argv) {
    const pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        close_range(3, ~0U, 0);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) dup2(devnull, 0);
        std::vector<char *> args;
        for (const auto &a : argv) args.push_back(const_cast<char *>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// What argv prints.
std::string output(const std::vector<std::string> &argv) {
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) return {};
    const pid_t pid = fork();
    if (pid == 0) {
        dup2(p[1], 1);
        const int null = open("/dev/null", O_RDWR);
        if (null >= 0) dup2(null, 0), dup2(null, 2);
        close_range(3, ~0U, 0);
        std::vector<char *> args;
        for (const auto &a : argv) args.push_back(const_cast<char *>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    close(p[1]);
    std::string out;
    char b[4096];
    for (ssize_t n; pid > 0 && ((n = read(p[0], b, sizeof b)) > 0 || (n < 0 && errno == EINTR));)
        if (n > 0) out.append(b, size_t(n));
    close(p[0]);
    while (pid > 0 && waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    return out;
}

// Whether they have a desktop already that isn't ours: two in one account would share a runtime
// dir, a user manager and a D-Bus, and end each other.
bool desktopElsewhere(const std::string &user, pid_t ours) {
    std::istringstream ids(output({ "loginctl", "show-user", user, "--property=Sessions", "--value" }));
    for (std::string id; ids >> id;) {
        std::istringstream lines(output({ "loginctl", "show-session", id, "--property=Type", "--property=State", "--property=Leader" }));
        std::string type, state, leader;
        for (std::string l; std::getline(lines, l);) {
            if (l.rfind("Type=", 0) == 0) type = l.substr(5);
            else if (l.rfind("State=", 0) == 0) state = l.substr(6);
            else if (l.rfind("Leader=", 0) == 0) leader = l.substr(7);
        }
        if ((type == "wayland" || type == "x11" || type == "mir") && state != "closing" && leader != std::to_string(ours)) return true;
    }
    return false;
}

std::vector<std::string> userManager(const std::string &user) {
    return { "systemctl", "--user", "--machine=" + user + "@.host", "--quiet" };
}

// The environment every unit the user's manager starts from now on gets —
// D-Bus activated services included (dbus-broker activates through it).
// Sound: a seatless session can't open the sound card (its ACLs follow the
// seat's active session) and the primary user's PipeWire holds it anyway, so
// a switched-to user's audio goes into the primary user's PipeWire graph —
// the same devices, Bluetooth headsets included, and the same default output.
// Their own PipeWire daemon and session manager are masked for the session
// (runtime: gone with their runtime dir at logout); PIPEWIRE_REMOTE points
// native clients (mpv, pw-dump, screen-cast streams) at the primary user's
// socket, and their Pulse server — pipewire-pulse, which myshell-user-
// session.sh runs itself, as its unit is bound to the masked daemon — is a
// bridge into that graph, so Pulse clients (most apps) keep using their own
// $XDG_RUNTIME_DIR/pulse/native. Nothing of theirs needs into the primary
// user's pulse/ dir. See grantAudio().
std::string primaryRuntimeDir() {
    const Config cfg = loadConfig();
    struct passwd *pw = cfg.primary.empty() ? nullptr : getpwnam(cfg.primary.c_str());
    return pw ? "/run/user/" + std::to_string(pw->pw_uid) : std::string();
}

void routeAudio(const std::string &user) {
    const std::string primary = primaryRuntimeDir();
    if (primary.empty()) return;
    std::vector<std::string> mask = userManager(user);
    mask.insert(mask.end(), { "--runtime", "--now", "mask", "pipewire.socket", "pipewire.service",
                              "pipewire-pulse.socket", "pipewire-pulse.service", "wireplumber.service" });
    run(mask);
    std::vector<std::string> env = userManager(user);
    env.insert(env.end(), { "set-environment", "PIPEWIRE_REMOTE=" + primary + "/pipewire-0" });
    run(env);
    // An earlier helper pointed Pulse clients at the primary user's socket.
    std::vector<std::string> unset = userManager(user);
    unset.insert(unset.end(), { "unset-environment", "PULSE_SERVER" });
    run(unset);
}

// Traverse (x) only, for user, on the primary user's runtime dir: enough to
// reach its pipewire-0 socket, which is mode 0666 — nothing else there is
// readable, and its other sockets aren't connectable by others. The mask is
// set with it: a chmod of the dir resets the mask and would silently cancel
// the entry, which GRANT on every switch then puts back.
bool grantAudio(const struct passwd &pw) {
    const std::string primary = primaryRuntimeDir();
    if (primary.empty()) return false;
    return run({ "setfacl", "-m", "u:" + std::to_string(pw.pw_uid) + ":x,m::x", primary }) == 0;
}

bool setUserEnvironment(const std::string &user) {
    std::vector<std::string> set = userManager(user);
    set.insert(set.end(), { "set-environment",
                            std::string("WAYLAND_DISPLAY=") + kWaylandSocket,
                            "XDG_SESSION_TYPE=wayland",
                            "XDG_CURRENT_DESKTOP=MyShell",
                            "QT_QPA_PLATFORM=wayland",
                            "GDK_BACKEND=wayland",
                            "MOZ_ENABLE_WAYLAND=1",
                            "ELECTRON_OZONE_PLATFORM_HINT=wayland" });
    // The user manager may still be starting (first login): retry for a while.
    for (int i = 0; i < 40; ++i) {
        if (run(set) == 0) {
            // No X11 for switched-to users: the compositor's Xwayland belongs
            // to the primary user (see Server::clientUid()).
            std::vector<std::string> unset = userManager(user);
            unset.insert(unset.end(), { "unset-environment", "DISPLAY", "XAUTHORITY" });
            run(unset);
            routeAudio(user);
            return true;
        }
        usleep(250 * 1000);
    }
    return false;
}

// --- Requests ----------------------------------------------------------------

void reply(int fd, const std::string &line, const std::vector<int> &passFds = {}) {
    std::string msg = line + "\n";
    struct iovec iov = { msg.data(), msg.size() };
    struct msghdr mh = {};
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    char control[CMSG_SPACE(4 * sizeof(int))] = {};
    if (!passFds.empty() && passFds.size() <= 4) {
        const size_t bytes = passFds.size() * sizeof(int);
        mh.msg_control = control;
        mh.msg_controllen = CMSG_SPACE(bytes);
        struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(bytes);
        memcpy(CMSG_DATA(cm), passFds.data(), bytes);
    }
    while (sendmsg(fd, &mh, MSG_NOSIGNAL) < 0 && errno == EINTR) {}
}

// A descriptor `make` opened as `pw`: in a child that drops to its uid and gids for good first, so
// a link planted in that account's own folder reaches nothing they couldn't reach themselves. -1:
// none.
template <class Make>
int fdAs(const struct passwd &pw, Make make) {
    int sp[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) != 0) return -1;
    const pid_t child = fork();
    if (child < 0) {
        close(sp[0]), close(sp[1]);
        return -1;
    }
    if (child == 0) {
        close(sp[0]);
        if (initgroups(pw.pw_name, pw.pw_gid) != 0 || setgid(pw.pw_gid) != 0 || setuid(pw.pw_uid) != 0) _exit(1);
        const int s = make();
        if (s < 0) _exit(1);
        reply(sp[1], "OK", { s });
        _exit(0);
    }
    close(sp[1]);
    int got = -1;
    pollfd pfd = { sp[0], POLLIN, 0 };
    if (poll(&pfd, 1, 2000) > 0) {
        char byte[8];
        struct iovec iov = { byte, sizeof byte };
        char control[CMSG_SPACE(sizeof(int))] = {};
        struct msghdr mh = {};
        mh.msg_iov = &iov, mh.msg_iovlen = 1, mh.msg_control = control, mh.msg_controllen = sizeof control;
        if (recvmsg(sp[0], &mh, MSG_CMSG_CLOEXEC) > 0)
            for (struct cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm))
                if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) memcpy(&got, CMSG_DATA(cm), sizeof got);
    }
    close(sp[0]);
    if (got < 0) kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
    return got;
}

bool unixAddress(const std::string &path, sockaddr_un &addr) {
    addr = {};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof addr.sun_path) return false;
    memcpy(addr.sun_path, path.c_str(), path.size());
    return true;
}

// Connects to `path` as `pw`: the peer the daemon sees is that account, not root.
int connectAs(const struct passwd &pw, const std::string &path) {
    sockaddr_un addr;
    if (!unixAddress(path, addr)) return -1;
    return fdAs(pw, [&] {
        const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        return s >= 0 && connect(s, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0 ? s : -1;
    });
}

// A listening socket <dir>/<name> that only `pw` can connect to; the compositor accepts on the
// fd. Bound as `pw`, whose folder it is: root changing the owner or mode of a path in there could
// be led to any file by a link swapped in between.
int makeUserSocket(const struct passwd &pw, const std::string &dir, const char *name) {
    struct stat st;
    for (int i = 0; i < 40 && stat(dir.c_str(), &st) != 0; ++i) usleep(250 * 1000);
    if (stat(dir.c_str(), &st) != 0 || st.st_uid != pw.pw_uid) return -1;
    const std::string path = dir + "/" + name;
    sockaddr_un addr;
    if (!unixAddress(path, addr)) return -1;
    const int fd = fdAs(pw, [&] {
        const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        unlink(path.c_str());
        umask(0077);
        return s >= 0 && bind(s, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) == 0 && listen(s, 128) == 0 ? s : -1;
    });
    if (fd < 0) logf("socket %s: couldn't be made as %s", path.c_str(), pw.pw_name);
    return fd;
}

// GDM's custom.conf: whether it logs `user` in at boot, and setting it. Other keys and
// sections are kept as they are.
const char *const kGdmConf = access("/etc/gdm3", F_OK) == 0 ? "/etc/gdm3/custom.conf" : "/etc/gdm/custom.conf";  // (Debian's and Ubuntu's: gdm3)

bool gdmAutologin(const std::string &user) {
    std::ifstream in(kGdmConf);
    std::string line;
    bool daemon = false, enabled = false;
    std::string who;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (!t.empty() && t[0] == '[') daemon = t == "[daemon]";
        else if (daemon && t.rfind("AutomaticLoginEnable", 0) == 0) {
            std::string v = trim(t.substr(t.find('=') == std::string::npos ? t.size() : t.find('=') + 1));
            for (char &c : v) c = char(tolower(static_cast<unsigned char>(c)));
            enabled = v == "true" || v == "1";
        } else if (daemon && t.rfind("AutomaticLogin=", 0) == 0) {
            who = trim(t.substr(15));
        }
    }
    return enabled && who == user;
}

bool setGdmAutologin(const std::string &user, bool on) {
    std::ifstream in(kGdmConf);
    std::vector<std::string> lines;
    for (std::string l; std::getline(in, l);) lines.push_back(l);
    in.close();
    std::vector<std::string> out;
    bool daemon = false, placed = false;
    const std::vector<std::string> ours = on ? std::vector<std::string>{"AutomaticLoginEnable=True", "AutomaticLogin=" + user}
                                            : std::vector<std::string>{"AutomaticLoginEnable=False"};
    for (const std::string &l : lines) {
        const std::string t = trim(l);
        if (!t.empty() && t[0] == '[') {
            daemon = t == "[daemon]";
            out.push_back(l);
            if (daemon && !placed) out.insert(out.end(), ours.begin(), ours.end()), placed = true;
            continue;
        }
        if (daemon && (t.rfind("AutomaticLoginEnable", 0) == 0 || t.rfind("AutomaticLogin=", 0) == 0)) continue;
        out.push_back(l);
    }
    if (!placed) {
        out.push_back("[daemon]");
        out.insert(out.end(), ours.begin(), ours.end());
    }
    mkdir(std::string(kGdmConf).substr(0, std::string(kGdmConf).rfind('/')).c_str(), 0755);
    const std::string tmp = std::string(kGdmConf) + ".myshell-tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        for (const std::string &l : out) f << l << "\n";
        if (!f) return false;
    }
    chmod(tmp.c_str(), 0644);
    if (rename(tmp.c_str(), kGdmConf) != 0) return false;
    if (access("/usr/sbin/restorecon", X_OK) == 0) run({ "/usr/sbin/restorecon", kGdmConf });  // GDM's SELinux label
    return true;
}

bool lookup(const std::string &user, struct passwd &pw, std::string &display) {
    struct passwd *p = getpwnam(user.c_str());
    if (!p) return false;
    pw = *p;
    display = p->pw_gecos ? p->pw_gecos : "";
    display = trim(display.substr(0, display.find(',')));
    if (display.empty()) display = user;
    return true;
}

bool switchable(const Config &cfg, const std::string &user) {
    return std::find(cfg.users.begin(), cfg.users.end(), user) != cfg.users.end() && user != cfg.primary;
}

// --- Wrong passwords -------------------------------------------------------

struct Throttle {
    int fails = 0;
    time_t until = 0;
};
std::map<std::string, Throttle> g_throttle;
constexpr int kFreeFails = 3;
constexpr int kFirstWait = 5, kMaxWait = 300;

// Seconds left to wait before <user>'s password may be tried again (0: now).
int throttleLeft(const std::string &user) {
    auto it = g_throttle.find(user);
    if (it == g_throttle.end()) return 0;
    const time_t now = time(nullptr);
    return it->second.until > now ? static_cast<int>(it->second.until - now) : 0;
}

void throttleResult(const std::string &user, bool ok) {
    if (ok) {
        g_throttle.erase(user);
        return;
    }
    Throttle &t = g_throttle[user];
    if (++t.fails < kFreeFails) return;
    int wait = kFirstWait;
    for (int i = kFreeFails; i < t.fails && wait < kMaxWait; ++i) wait *= 2;
    t.until = time(nullptr) + std::min(wait, kMaxWait);
    logf("%d wrong passwords for %s in a row: next try in %d s", t.fails, user.c_str(), std::min(wait, kMaxWait));
}

std::map<std::string, int> g_pinWrong;  // wrong PINs in a row, per account

void handlePin(int fd, const Config &cfg, const std::string &user, std::string &rest) {
    struct passwd pw;
    std::string display;
    if (!(switchable(cfg, user) || (!user.empty() && user == g_requester)) || !lookup(user, pw, display)) return reply(fd, "ERR unknown-user");
    const size_t sp = rest.find(' ');
    const std::string verb = rest.substr(0, sp);
    std::string arg = sp == std::string::npos ? std::string() : rest.substr(sp + 1);
    const auto w = g_pinWrong.find(user);
    const int left = pinstore::kTries - (w == g_pinWrong.end() ? 0 : w->second);

    if (verb == "?") return reply(fd, "OK " + std::to_string(pinstore::length(pw.pw_uid)) + " " + std::to_string(std::max(0, left)));
    if (verb == "CLEAR") return reply(fd, pinstore::clear(pw.pw_uid) ? "OK" : "ERR write");
    if (verb == "CHECK") {
        if (left <= 0 || !pinstore::length(pw.pw_uid)) {
            wipe(arg);
            return reply(fd, "ERR password");
        }
        const bool ok = pinstore::check(pw.pw_uid, arg);
        wipe(arg);
        if (ok) g_pinWrong.erase(user);
        else if (++g_pinWrong[user] >= pinstore::kTries) logf("%d wrong PINs for %s in a row: the password next", pinstore::kTries, user.c_str());
        return reply(fd, ok ? "OK" : "ERR auth");
    }
    if (verb == "SET" || verb == "ALLOW") {
        std::string pin;
        if (verb == "SET") {
            const size_t end = arg.find(' ');
            pin = arg.substr(0, end);
            std::string password = end == std::string::npos ? std::string() : arg.substr(end + 1);
            wipe(arg);
            arg.swap(password);
            if (!pinstore::valid(pin)) {
                wipe(pin);
                wipe(arg);
                return reply(fd, "ERR usage");
            }
        } else if (left == pinstore::kTries) {  // nothing to start over
            wipe(arg);
            return reply(fd, "OK");
        }
        if (const int wait = throttleLeft(user)) {
            wipe(pin);
            wipe(arg);
            return reply(fd, "ERR wait " + std::to_string(wait));
        }
        const bool ok = !arg.empty() && pamCheck(user, arg);
        wipe(arg);
        throttleResult(user, ok);
        const bool kept = ok && (verb == "ALLOW" || pinstore::store(pw.pw_uid, pin));
        wipe(pin);
        if (kept) g_pinWrong.erase(user);
        return reply(fd, kept ? "OK" : ok ? "ERR write" : "ERR auth");
    }
    reply(fd, "ERR usage");
}

// A person's process, whose core is gone.
void handleAgain(int fd, const struct ucred &cred) {
    const auto it = std::find_if(g_sessions.begin(), g_sessions.end(), [&](const auto &s) {
        return s.second.person && s.second.uid == cred.uid && s.second.personPid == cred.pid && !ended(s.second.life);
    });
    if (it == g_sessions.end()) {
        logf("refused AGAIN from uid %u (pid %d): not a session's process", cred.uid, cred.pid);
        return reply(fd, "ERR denied");
    }
    Session &s = it->second;
    const char *name = it->first.c_str();
    if (s.enough) return reply(fd, "ERR enough");
    // (Its sockets close a moment before it has ended.) A core that lives let go of them itself: signed out.
    if (!ended(g_core, 2000)) return reply(fd, "ERR core");
    if (!std::exchange(g_coreCounted, true)) {
        setOnScreen("");
        while (!g_coresGone.empty() && now() - g_coresGone.front() > kAgainWithin) g_coresGone.pop_front();
        g_goneOnPurpose = now() <= std::exchange(g_restarting, 0);
        if (!g_goneOnPurpose) g_coresGone.push_back(now());
        logf("the display's core is gone (%s%zu in ten minutes)", g_goneOnPurpose ? "it was asked to; crashed: " : "", g_coresGone.size());
    }
    if (!g_goneOnPurpose && g_coresGone.size() >= 2) {
        logf("%s's session isn't kept again", name);
        s.enough = true;
        return reply(fd, "ERR enough");
    }
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) return reply(fd, "ERR session");
    drop(s.waiting);
    s.waiting = pair[0];
    g_displayAt = now();
    logf("%s's session waits for the next core", name);
    reply(fd, "OK", { pair[1] });
    close(pair[1]);
}

void handleRequest(int fd, std::string &line) {
    struct ucred cred = {};
    socklen_t len = sizeof(cred);
    const bool gotCred = getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0;
    if (gotCred && line == "AGAIN") return handleAgain(fd, cred);
    // Which compositor account asks (any of `primary`'s): the rest of the request is for it.
    g_requester.clear();
    if (gotCred && cred.uid != 0)
        if (struct passwd *pw = getpwuid(cred.uid)) g_requester = pw->pw_name;
    Config cfg = loadConfig();
    // Somebody the display's core signed in: their own lock's PIN, and no more.
    const bool person = gotCred && cred.uid != 0 && g_requester != cfg.primary && !cfg.displayCore.empty() &&
                        std::find(cfg.people.begin(), cfg.people.end(), g_requester) != cfg.people.end();
    if (gotCred && cred.uid == 0)  // (root may ask about either's)
        for (const auto &u : cfg.people)
            if (std::find(cfg.users.begin(), cfg.users.end(), u) == cfg.users.end()) cfg.users.push_back(u);
    if (person) cfg.users.clear();
    if (!gotCred || !(cred.uid == 0 || (!g_requester.empty() && g_requester == cfg.primary) || (person && (line.rfind("PIN ", 0) == 0 || line == "LIST")))) {
        logf("refused a request from uid %u (pid %d): not root or the primary account", cred.uid, cred.pid);
        wipe(line);
        reply(fd, "ERR denied");
        return;
    }

    reapSessions();
    if (cfg.asDisplay && cred.uid != 0) displaySeen(cred.pid);

    const size_t sp1 = line.find(' ');
    const std::string cmd = line.substr(0, sp1);
    std::string user, rest;
    if (sp1 != std::string::npos) {
        const size_t sp2 = line.find(' ', sp1 + 1);
        user = line.substr(sp1 + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp1 - 1);
        if (sp2 != std::string::npos) rest = line.substr(sp2 + 1);
    }
    wipe(line);

    if (cmd == "ONSCREEN" && user == "-") {  // (the devices stay whose they are, until somebody else comes)
        setOnScreen("");
        reply(fd, "OK");
        return;
    }
    if (cmd == "POWER") {
        const char *verb = user == "suspend" ? "suspend" : user == "reboot" ? "reboot" : user == "off" ? "poweroff" : nullptr;
        if (!verb) return reply(fd, "ERR usage");
        logf("POWER %s (from the compositor's greeter)", verb);
        reply(fd, "OK");
        run({ "systemctl", verb });
        return;
    }
    if (cmd == "AUTOLOGIN") {
        if (cfg.primary.empty()) return reply(fd, "ERR no-primary");
        if (user == "?") return reply(fd, std::string("OK ") + (gdmAutologin(cfg.display) ? "on" : "off"));
        if (user != "on" && user != "off") return reply(fd, "ERR usage");
        if (cred.uid != 0) {
            logf("refused AUTOLOGIN %s from uid %u (pid %d): root only", user.c_str(), cred.uid, cred.pid);
            return reply(fd, "ERR denied");
        }
        const bool ok = setGdmAutologin(cfg.display, user == "on");
        logf("AUTOLOGIN %s for %s%s", user.c_str(), cfg.display.c_str(), ok ? "" : ": couldn't write GDM's custom.conf");
        return reply(fd, ok ? "OK" : "ERR write");
    }

    if (cmd == "RESTARTING") {
        if (cred.uid != 0) {
            logf("refused RESTARTING from uid %u (pid %d): root only", cred.uid, cred.pid);
            return reply(fd, "ERR denied");
        }
        g_restarting = now() + 10;
        return reply(fd, "OK");
    }

    if (cmd == "LIST") {
        std::string out = "OK remember=" + std::string(cfg.remember ? "1" : "0") +
                          " background_audio=" + (cfg.muteBackground ? "mute" : "play");
        reply(fd, out);
        for (const auto &u : cfg.users) {
            struct passwd pw;
            std::string display;
            if (!switchable(cfg, u) || !lookup(u, pw, display)) continue;
            reply(fd, "USER " + u + " " + std::to_string(pw.pw_uid) + " " +
                      (g_sessions.count(u) && !g_sessions[u].enough ? "1" : "0") + " " + display);
        }
        reply(fd, "END");
        return;
    }

    if (cmd == "PIN") {
        handlePin(fd, cfg, user, rest);
        wipe(rest);
        return;
    }

    struct passwd pw;
    std::string display;
    if (!switchable(cfg, user) || !lookup(user, pw, display)) {
        wipe(rest);
        reply(fd, "ERR unknown-user");
        return;
    }

    if (cmd == "UNLOCK") {
        if (const int left = throttleLeft(user)) {
            wipe(rest);
            reply(fd, "ERR wait " + std::to_string(left));
            return;
        }
        if (g_sessions.count(user)) {
            const bool ok = pamCheck(user, rest);
            wipe(rest);
            throttleResult(user, ok);
            if (ok) g_pinWrong.erase(user);
            if (!ok) logf("UNLOCK %s: wrong password", user.c_str());
            reply(fd, ok ? "OK " + g_sessions[user].token : "ERR auth");
            return;
        }
        const std::string token = newToken();
        if (token.empty()) {
            wipe(rest);
            return reply(fd, "ERR session");
        }
        pid_t pid = -1;
        int control = -1;
        const char failed = openSession(user, rest, cfg.asDisplay, &pid, &control);
        if (failed == 'A') throttleResult(user, false);
        if (failed == '\0') {
            throttleResult(user, true);
            g_pinWrong.erase(user);
            g_sessions[user] = Session{ pid, pw.pw_uid, pw.pw_gid, token, control };
            logf("opened session for %s (holder %d)", user.c_str(), pid);
            reply(fd, "OK " + token);
        } else {
            logf("UNLOCK %s failed at step %c", user.c_str(), failed);
            reply(fd, failed == 'A' || failed == 'C' ? "ERR auth" : "ERR session");
        }
        return;
    }

    auto it = g_sessions.find(user);
    if (cmd == "LOGOUT") {
        // Their session unit first (agent or shell, and what it started), while the user
        // manager is still reachable; then the PAM session.
        if (it != g_sessions.end() && (it->second.started || it->second.person)) {
            std::vector<std::string> stop = userManager(user);
            stop.insert(stop.end(), { "stop", kUserSessionUnit, "myshell-session.target" });
            if (run(stop) != 0) logf("LOGOUT %s: stopping their session unit failed", user.c_str());
            // FUSE mounts its processes held (files-neo's Drive: myshell-drive) die with the unit
            // and stay behind as dead mounts ("Transport endpoint is not connected" next time):
            // detached here, every fuse mount under their runtime dir.
            const std::string rt = "/run/user/" + std::to_string(it->second.uid) + "/";
            std::ifstream mounts("/proc/self/mounts");
            std::string dev, dir, type, line;
            std::vector<std::string> fuse;
            while (std::getline(mounts, line)) {
                std::istringstream ls(line);
                if (!(ls >> dev >> dir >> type)) continue;
                if (type.rfind("fuse", 0) == 0 && dir.rfind(rt, 0) == 0) fuse.push_back(dir);
            }
            for (auto d = fuse.rbegin(); d != fuse.rend(); ++d)
                if (umount2(d->c_str(), MNT_DETACH) == 0) logf("LOGOUT %s: detached %s", user.c_str(), d->c_str());
        }
        closeSession(user);
        {  // no longer on screen for polkit, if they were
            std::ifstream f("/run/myshell/on-screen");
            std::string who;
            if (std::getline(f, who) && who == user) setOnScreen("");
        }
        logf("signed %s out", user.c_str());
        reply(fd, "OK");
        return;
    }
    if (it == g_sessions.end()) {
        reply(fd, "ERR locked");
        return;
    }
    // From here on it's done as <user>: only for who gave their password.
    const std::string given = rest.substr(0, rest.find(' '));
    rest = rest.find(' ') == std::string::npos ? std::string() : rest.substr(rest.find(' ') + 1);
    if (cred.uid != 0 && !sameToken(it->second.token, given)) {
        logf("refused %s %s from pid %d: no token of that session's", cmd.c_str(), user.c_str(), cred.pid);
        reply(fd, "ERR token");
        return;
    }

    if (cmd == "ONSCREEN") {
        // The display's core, on every switch: polkit's answers and the devices are theirs now.
        if (!cfg.asDisplay || !it->second.person) return reply(fd, "ERR denied");
        setOnScreen(user);
        const devices::Person them{ user, pw.pw_uid };
        devices::give(&them, displayPeople());
        reply(fd, "OK");
        return;
    }

    if (cmd == "GRANT") {
        setOnScreen(user);  // sent on every switch to <user>: they're on screen now
        reply(fd, grantAudio(pw) ? "OK" : "ERR acl");
        return;
    }

    if (cmd == "USERBUS") {
        const int b = connectAs(pw, "/run/user/" + std::to_string(pw.pw_uid) + "/bus");
        if (b < 0) return reply(fd, "ERR none");
        reply(fd, "OK", { b });
        close(b);
        return;
    }

    if (cmd == "SETTINGSD") {
        const int s = connectAs(pw, "/run/user/" + std::to_string(pw.pw_uid) + "/myshell-settings.sock");
        if (s < 0) {
            reply(fd, "ERR none");
            return;
        }
        reply(fd, "OK", { s });
        close(s);
        return;
    }

    if (cmd == "PERSON") {
        // The display's core: their whole session is a process of their own, which it talks to over
        // the socket this answers with (plugin/split/person.cpp).
        if (!cfg.asDisplay) return reply(fd, "ERR denied");
        const auto theirs = [&](int sock) {
            // Whose end will be the core's (handleAgain). Of all who are signed in: it is one core.
            drop(g_core);
            g_core = cred.uid ? pidfd_open(cred.pid, 0) : -1;
            g_coreCounted = false;
            it->second.person = true;
            setOnScreen(user);
            const devices::Person them{ user, pw.pw_uid };
            devices::give(&them, displayPeople());
            reply(fd, "OK", { sock });
        };
        if (it->second.waiting >= 0 && !ended(it->second.life)) {
            theirs(it->second.waiting);
            drop(it->second.waiting);
            logf("%s's session goes on with a new core", user.c_str());
            return;
        }
        drop(it->second.waiting);
        if (desktopElsewhere(user, it->second.pid)) {
            logf("PERSON %s: they have a desktop in another session", user.c_str());
            closeSession(user);
            return reply(fd, "ERR elsewhere");
        }
        int pair[2];
        if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) return reply(fd, "ERR session");
        const bool sent = sendFd(it->second.control, pair[1]);
        close(pair[1]);
        struct pollfd pfd = { it->second.control, POLLIN, 0 };
        pid_t started = -1;
        if (!sent || poll(&pfd, 1, 10000) <= 0 || recv(it->second.control, &started, sizeof started, 0) != ssize_t(sizeof started) || started <= 0) {
            close(pair[0]);
            logf("PERSON %s: their session couldn't be started", user.c_str());
            return reply(fd, "ERR session");
        }
        it->second.personPid = started, it->second.enough = false;
        drop(it->second.life);
        it->second.life = pidfd_open(started, 0);
        logf("started %s's session", user.c_str());
        theirs(pair[0]);
        close(pair[0]);
        return;
    }

    if (cmd == "START") {
        it->second.started = true;
        grantAudio(pw);
        if (!setUserEnvironment(user)) {
            reply(fd, "ERR user-manager");
            return;
        }
        const std::string dir = "/run/user/" + std::to_string(pw.pw_uid);
        const int wayland = makeUserSocket(pw, dir, kWaylandSocket);
        const int ipc = wayland >= 0 ? makeUserSocket(pw, dir, kIpcSocket) : -1;
        if (wayland < 0 || ipc < 0) {
            if (wayland >= 0) close(wayland);
            reply(fd, "ERR socket");
            return;
        }
        // Their session next. A compositor STARTs a user once, so a session
        // still running is left from a compositor that's gone: its shell
        // gave up reconnecting (five quick exits) while the compositor was
        // down, and the unit lingers on its other loops. Stopped and started
        // fresh. The compositor accepts on the sockets right after this
        // reply; until then the shell's connects wait in their backlog.
        std::vector<std::string> active = userManager(user);
        active.insert(active.end(), { "is-active", kUserSessionUnit });
        if (access(kUserSession, X_OK) == 0 && run(active) == 0) {
            std::vector<std::string> stop = userManager(user);
            stop.insert(stop.end(), { "stop", kUserSessionUnit });
            if (run(stop) != 0) logf("stopping %s's old session failed", user.c_str());
        }
        if (access(kUserSession, X_OK) == 0) {
            std::vector<std::string> start = {
                "systemd-run", "--user", "--machine=" + user + "@.host", "--quiet", "--collect", "--no-block",
                std::string("--unit=") + kUserSessionUnit, "--service-type=exec", "--", kUserSession };
            if (run(start) != 0) logf("starting %s's session failed", user.c_str());
        }
        reply(fd, std::string("OK ") + kWaylandSocket, { wayland, ipc });
        close(wayland);
        close(ipc);
        return;
    }

    if (cmd == "LAUNCH") {
        std::vector<std::string> argv;
        size_t start = 0;
        while (start <= rest.size()) {
            const size_t end = rest.find('\x1f', start);
            argv.push_back(rest.substr(start, end == std::string::npos ? std::string::npos : end - start));
            if (end == std::string::npos) break;
            start = end + 1;
        }
        if (argv.empty() || argv[0].empty()) {
            reply(fd, "ERR usage");
            return;
        }
        // app-myshell-<program>-<random>.service, like the shell's own
        // app-myshell-*.scope launches (AppManager::startScoped()).
        std::string name = argv[0].substr(argv[0].rfind('/') + 1);
        for (char &c : name) {
            if (!isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '.') c = '_';
        }
        static std::mt19937 rng(std::random_device{}());
        char suffix[16];
        snprintf(suffix, sizeof(suffix), "%08x", static_cast<unsigned>(rng()));
        std::vector<std::string> cmdline = {
            "systemd-run", "--user", "--machine=" + user + "@.host", "--quiet", "--collect", "--no-block",
            "--slice=app.slice", "--unit=app-myshell-" + name.substr(0, 64) + "-" + suffix + ".service",
            "--service-type=exec",
            // Launchers that fork the real app and exit (most browsers) keep
            // their unit alive instead of having the app killed with it.
            "--property=ExitType=cgroup",
            "--property=OOMScoreAdjust=200",
            "--" };
        cmdline.insert(cmdline.end(), argv.begin(), argv.end());
        reply(fd, run(cmdline) == 0 ? "OK" : "ERR launch");
        return;
    }

    reply(fd, "ERR unknown-command");
}

// One request (its first line), "" from someone who may ask nothing.
void serveRequest(int fd, std::string &in) {
    const size_t nl = in.find('\n');
    if (nl == std::string::npos && !in.empty()) return reply(fd, "ERR too-long");
    std::string line = in.substr(0, nl);
    wipe(in);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    handleRequest(fd, line);
}

int listeningSocket() {
    // systemd socket activation: the socket is fd 3.
    const char *pidStr = getenv("LISTEN_PID");
    const char *fdsStr = getenv("LISTEN_FDS");
    if (pidStr && fdsStr && atoi(pidStr) == getpid() && atoi(fdsStr) >= 1) {
        fcntl(3, F_SETFD, FD_CLOEXEC);
        return 3;
    }
    mkdir("/run/myshell", 0755);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", kFallbackListen);
    unlink(kFallbackListen);
    if (fd < 0 || bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 ||
        chmod(kFallbackListen, 0666) != 0 || listen(fd, 16) != 0) {
        logf("listen %s: %s", kFallbackListen, strerror(errno));
        return -1;
    }
    return fd;
}

volatile sig_atomic_t g_quit = 0;
void onQuit(int) { g_quit = 1; }

} // namespace

// Said to the daemon that runs. 0: it understood.
int tell(const char *what) {
    const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = {};
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", kFallbackListen);
    const struct timeval t = { 5, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
    const std::string line = std::string(what) + "\n";
    char b[3] = {};
    const bool ok = connect(s, reinterpret_cast<sockaddr *>(&a), sizeof(a)) == 0 && send(s, line.data(), line.size(), MSG_NOSIGNAL) == ssize_t(line.size()) &&
                    recv(s, b, 2, MSG_WAITALL) == 2 && !strcmp(b, "OK");
    close(s);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (geteuid() != 0) {
        logf("myshell-userswitchd must run as root");
        return 1;
    }
    // stillwater-system-setup autologin on|off|status
    if (argc == 3 && !strcmp(argv[1], "--autologin")) {
        const std::string what = argv[2], who = loadConfig().display;
        if (who.empty() || (what != "on" && what != "off" && what != "status")) return 2;
        if (what == "status") return puts(gdmAutologin(who) ? "on" : "off") < 0;
        return setGdmAutologin(who, what == "on") ? 0 : 1;
    }
    if (argc == 2 && !strcmp(argv[1], "--restarting")) return tell("RESTARTING");  // stillwater-system-setup display restart
    if (argc == 3 && !strcmp(argv[1], "--device")) return devices::plugged(argv[2]);  // from udev
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa = {};
    sa.sa_handler = onQuit;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);

    const int listenFd = listeningSocket();
    if (listenFd < 0) return 1;
    devices::give(nullptr, {});  // nobody is signed in: an earlier daemon's word, if it was killed

    serve::Limits limits;
    limits.maxBytes = kMaxRequest;
    limits.readMs = kRequestTimeoutMs;
    serve::loop(
        listenFd, g_quit, limits,
        [](uid_t uid) {  // the rest are refused at once (handleRequest says so)
            if (uid == 0) return true;
            const struct passwd *pw = getpwuid(uid);
            const std::string name = pw ? pw->pw_name : "";
            const Config cfg = loadConfig();
            const auto in = [&](const std::vector<std::string> &l) { return std::find(l.begin(), l.end(), name) != l.end(); };
            return !name.empty() && (in(cfg.primaries) || (!cfg.displayCore.empty() && (name == cfg.displayCore || in(cfg.people))));
        },
        serveRequest,
        [] {  // now and then: session holders that went away, and who waits in vain
            reapSessions();
            waitingTick();
        });

    // Stopping the daemon logs the switched-to users out rather than leaving
    // sessions nothing tracks any more.
    std::vector<std::string> users;
    for (const auto &kv : g_sessions) users.push_back(kv.first);
    for (const auto &u : users) closeSession(u);
    return 0;
}
