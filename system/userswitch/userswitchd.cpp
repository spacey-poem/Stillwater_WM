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
//   LAUNCH <user> <argv...>    run a program in <user>'s user manager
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
//                              The compositor asks only for an administrator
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
// Wrong passwords are throttled per account: after 3 in a row, UNLOCK answers
// "ERR wait <seconds>" without asking PAM until the wait is over (5 s,
// doubling to 5 min); a right one resets it. Every UNLOCK, LOGOUT and refusal
// is logged (the journal: journalctl -u myshell-userswitch).
//
// One request per connection, answered with "OK ..." or "ERR <reason>".
// Who may switch to whom is /etc/myshell/user-switch.conf.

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
#include <signal.h>
#include <sstream>
#include <string>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr const char *kConfigPath = "/etc/myshell/user-switch.conf";
constexpr const char *kPamService = "myshell-switch";
// PAM_RHOST during pam_authenticate only. Sign-in and unlocking take a typed password: with
// fingerprint on (pam_fprintd in common-auth / system-auth) the module would wait for a finger
// first, and a finger can't unlock the keyring or the app storage. pam_fprintd skips any request
// whose host isn't local; nothing else in a stock auth stack acts on it beyond logging it.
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
};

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
        } else if (key == "remember") {
            c.remember = value == "true" || value == "yes" || value == "1";
        } else if (key == "background_audio") {
            c.muteBackground = value != "play";
        }
    }
    if (!c.primaries.empty()) c.display = c.primary = c.primaries.front();
    if (std::find(c.primaries.begin(), c.primaries.end(), g_requester) != c.primaries.end()) c.primary = g_requester;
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
};
std::map<std::string, Session> g_sessions;

void waitForSignal() {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGHUP);
    int sig = 0;
    sigwait(&set, &sig);
}

// Forks the process that owns user's session for as long as it lasts — the
// same shape as login(1) or sshd: it authenticates, opens the session
// (pam_systemd registers it with logind and moves this process into its
// scope, which starts user@UID.service), then waits, still root, to close it
// again on SIGTERM. Returns '\0' on success, else the step that failed.
char openSession(const std::string &user, std::string &password, pid_t *outPid) {
    int pipeFd[2];
    if (pipe2(pipeFd, O_CLOEXEC) != 0) return 'P';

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
        wipe(password);
        return 'F';
    }
    if (pid == 0) {
        // Nothing of the daemon's: no listening or client sockets kept open
        // for the session's lifetime.
        if (dup2(pipeFd[1], 3) < 0) _exit(1);
        close_range(4, ~0U, 0);
        const int report = 3;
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
        waitForSignal();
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
        return result;
    }
    *outPid = pid;
    return '\0';
}

// Session holders that have gone (killed, or their session ended some other
// way) are forgotten, so the next UNLOCK opens a fresh one.
void reapSessions() {
    for (auto it = g_sessions.begin(); it != g_sessions.end();) {
        if (waitpid(it->second.pid, nullptr, WNOHANG) == it->second.pid) {
            logf("session of %s ended", it->first.c_str());
            it = g_sessions.erase(it);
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

void closeSession(const std::string &user) {
    auto it = g_sessions.find(user);
    if (it == g_sessions.end()) return;
    const pid_t pid = it->second.pid;
    const std::string dir = "/run/user/" + std::to_string(it->second.uid) + "/";
    unlink((dir + kWaylandSocket).c_str());
    unlink((dir + kIpcSocket).c_str());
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

// A listening Wayland socket at /run/user/UID/wayland-myshell that only uid
// can connect to; the compositor accepts on the fd.
int makeUserSocket(uid_t uid, gid_t gid, const char *name) {
    const std::string dir = "/run/user/" + std::to_string(uid);
    struct stat st;
    for (int i = 0; i < 40 && stat(dir.c_str(), &st) != 0; ++i) usleep(250 * 1000);
    if (stat(dir.c_str(), &st) != 0 || st.st_uid != uid) return -1;

    const std::string path = dir + "/" + name;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path.c_str());
    unlink(path.c_str());
    const mode_t oldMask = umask(0077);
    const bool bound = bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0;
    umask(oldMask);
    if (!bound || chown(path.c_str(), uid, gid) != 0 || chmod(path.c_str(), 0700) != 0 || listen(fd, 128) != 0) {
        logf("wayland socket %s: %s", path.c_str(), strerror(errno));
        close(fd);
        unlink(path.c_str());
        return -1;
    }
    return fd;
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

// Connects to `path` as `pw` (a child drops to its uid and gids) and returns the connected
// socket, or -1. The peer the daemon sees is that account, not root.

int connectAs(const struct passwd &pw, const std::string &path) {
    if (path.size() >= sizeof(sockaddr_un::sun_path)) return -1;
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
        const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        memcpy(addr.sun_path, path.c_str(), path.size());
        if (s < 0 || connect(s, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) _exit(1);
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

// GDM's custom.conf: whether it logs `user` in at boot, and setting it. Other keys and
// sections are kept as they are.
constexpr const char *kGdmConf = "/etc/gdm/custom.conf";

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
    mkdir("/etc/gdm", 0755);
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

void handleRequest(int fd, std::string &line) {
    struct ucred cred = {};
    socklen_t len = sizeof(cred);
    const bool gotCred = getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0;
    // Which compositor account asks (any of `primary`'s): the rest of the request is for it.
    g_requester.clear();
    if (gotCred && cred.uid != 0)
        if (struct passwd *pw = getpwuid(cred.uid)) g_requester = pw->pw_name;
    const Config cfg = loadConfig();
    if (!gotCred || !(cred.uid == 0 || (!g_requester.empty() && g_requester == cfg.primary))) {
        logf("refused a request from uid %u (pid %d): not root or the primary account", cred.uid, cred.pid);
        wipe(line);
        reply(fd, "ERR denied");
        return;
    }

    reapSessions();

    const size_t sp1 = line.find(' ');
    const std::string cmd = line.substr(0, sp1);
    std::string user, rest;
    if (sp1 != std::string::npos) {
        const size_t sp2 = line.find(' ', sp1 + 1);
        user = line.substr(sp1 + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp1 - 1);
        if (sp2 != std::string::npos) rest = line.substr(sp2 + 1);
    }
    wipe(line);

    if (cmd == "ONSCREEN") {
        if (user != "-") return reply(fd, "ERR usage");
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
        const bool ok = setGdmAutologin(cfg.display, user == "on");
        logf("AUTOLOGIN %s for %s%s", user.c_str(), cfg.display.c_str(), ok ? "" : ": couldn't write /etc/gdm/custom.conf");
        return reply(fd, ok ? "OK" : "ERR write");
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
                      (g_sessions.count(u) ? "1" : "0") + " " + display);
        }
        reply(fd, "END");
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
            if (!ok) logf("UNLOCK %s: wrong password", user.c_str());
            reply(fd, ok ? "OK" : "ERR auth");
            return;
        }
        pid_t pid = -1;
        const char failed = openSession(user, rest, &pid);
        if (failed == 'A') throttleResult(user, false);
        if (failed == '\0') {
            throttleResult(user, true);
            g_sessions[user] = Session{ pid, pw.pw_uid, pw.pw_gid };
            logf("opened session for %s (holder %d)", user.c_str(), pid);
            reply(fd, "OK");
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
        if (it != g_sessions.end()) {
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

    if (cmd == "START") {
        grantAudio(pw);
        if (!setUserEnvironment(user)) {
            reply(fd, "ERR user-manager");
            return;
        }
        const int wayland = makeUserSocket(pw.pw_uid, pw.pw_gid, kWaylandSocket);
        const int ipc = wayland >= 0 ? makeUserSocket(pw.pw_uid, pw.pw_gid, kIpcSocket) : -1;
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

// Reads one request line (bounded, with a timeout) and answers it.
void serveConnection(int fd) {
    std::string buf;
    buf.reserve(4096);
    const time_t deadline = time(nullptr) + kRequestTimeoutMs / 1000;
    while (buf.find('\n') == std::string::npos && buf.size() < kMaxRequest) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        const int left = static_cast<int>(deadline - time(nullptr)) * 1000;
        if (left <= 0 || poll(&pfd, 1, left) <= 0) break;
        char chunk[4096];
        const ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n <= 0) break;
        buf.append(chunk, n);
        explicit_bzero(chunk, sizeof(chunk));
    }
    const size_t nl = buf.find('\n');
    if (nl != std::string::npos) {
        std::string line = buf.substr(0, nl);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        wipe(buf);
        handleRequest(fd, line);
    }
    wipe(buf);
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

int main() {
    if (geteuid() != 0) {
        logf("myshell-userswitchd must run as root");
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa = {};
    sa.sa_handler = onQuit;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);

    const int listenFd = listeningSocket();
    if (listenFd < 0) return 1;

    while (!g_quit) {
        struct pollfd pfd = { listenFd, POLLIN, 0 };
        // Wakes now and then to notice session holders that went away.
        const int n = poll(&pfd, 1, 5000);
        reapSessions();
        if (n <= 0) continue;
        const int client = accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
        if (client < 0) continue;
        serveConnection(client);
        close(client);
    }

    // Stopping the daemon logs the switched-to users out rather than leaving
    // sessions nothing tracks any more.
    std::vector<std::string> users;
    for (const auto &kv : g_sessions) users.push_back(kv.first);
    for (const auto &u : users) closeSession(u);
    return 0;
}
