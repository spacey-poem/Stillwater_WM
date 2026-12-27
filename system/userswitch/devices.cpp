#include "devices.hpp"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <pwd.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace devices {
namespace {

constexpr const char *kOwner = "/run/myshell/devices", *kLock = "/run/myshell/devices.lock";
constexpr const char *kTagged = "/run/udev/tags/stillwater-person";
constexpr int kLetGoMs = 2000, kEndMs = 1000;

int run(std::vector<std::string> argv) {
    const pid_t pid = fork();
    if (pid == 0) {
        close_range(3, ~0U, 0);
        const int null = open("/dev/null", O_RDWR);
        if (null >= 0) dup2(null, 0), dup2(null, 1), dup2(null, 2);
        std::vector<char *> args;
        for (auto &a : argv) args.push_back(a.data());
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    int status = 0;
    while (pid > 0 && waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return pid > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// uid_t(-1): nobody.
uid_t owner() {
    std::ifstream f(kOwner);
    long long uid = -1;
    return f >> uid && uid > 0 ? uid_t(uid) : uid_t(-1);
}
void setOwner(uid_t uid) {
    mkdir("/run/myshell", 0755);
    const std::string tmp = std::string(kOwner) + ".tmp";
    if (std::FILE *f = std::fopen(tmp.c_str(), "we")) {
        if (uid != uid_t(-1)) std::fprintf(f, "%u\n", unsigned(uid));
        std::fclose(f);
        chmod(tmp.c_str(), 0644);
        rename(tmp.c_str(), kOwner);
    }
}

// What the rule marked: udev keeps a name per device there, "c<major>:<minor>".
std::vector<std::string> nodes() {
    std::vector<std::string> out;
    DIR *d = opendir(kTagged);
    while (const dirent *e = d ? readdir(d) : nullptr) {
        if (e->d_name[0] != 'c') continue;
        char real[PATH_MAX];
        if (realpath((std::string("/dev/char/") + (e->d_name + 1)).c_str(), real) && !strncmp(real, "/dev/", 5)) out.push_back(real);
    }
    if (d) closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

// Off the lists of `off`, onto `on`'s (one call: nobody has them twice).
void lists(const std::vector<uid_t> &off, uid_t on, const std::vector<std::string> &of) {
    if (of.empty()) return;
    std::vector<std::string> argv{"setfacl"};
    for (uid_t u : off)
        if (u != on) argv.insert(argv.end(), {"-x", "u:" + std::to_string(u)});
    if (on != uid_t(-1)) argv.insert(argv.end(), {"-m", "u:" + std::to_string(on) + ":rw"});
    if (argv.size() == 1) return;
    argv.push_back("--");
    argv.insert(argv.end(), of.begin(), of.end());
    run(argv);
}

void wirePlumber(const Person &p, bool on) {
    const auto user = [&](std::initializer_list<const char *> what) {
        std::vector<std::string> argv{"timeout", "20", "systemctl", "--user", "--machine=" + p.name + "@.host", "--quiet", "--runtime"};
        argv.insert(argv.end(), what.begin(), what.end());
        argv.push_back("wireplumber.service");
        run(argv);
    };
    // Masked, not only stopped: PipeWire, started again, would bring it back.
    if (!on) return user({"--now", "mask"});
    // It leaves Bluetooth alone for who has no seat, and nobody has one here. Whose turn it is, is decided right here: so not for
    // them (person/wireplumber/). Written as them, in their runtime folder: gone when they sign out.
    if (const struct passwd *pw = getpwuid(p.uid))
        run({"timeout", "10", "setpriv", "--reuid=" + std::to_string(p.uid), "--regid=" + std::to_string(pw->pw_gid), "--clear-groups", "sh", "-c",
             "cd \"$1\" && mkdir -p systemd/user/wireplumber.service.d && "
             "printf '[Service]\\nEnvironment=XDG_CONFIG_DIRS=%s:/etc/xdg\\n' \"$2\" >systemd/user/wireplumber.service.d/50-stillwater-person.conf",
             "sh", "/run/user/" + std::to_string(p.uid), STILLWATER_DATADIR "/person"});
    user({"unmask"});  // (reads the units again)
    user({"restart"});  // (it looks for the cameras only as it starts)
}

// Who of `uids` has a sound card's stream or a camera open (not a mixer: that hears nothing).
struct Holder {
    pid_t pid;
    std::string name, node;
};
std::vector<Holder> holders(const std::vector<uid_t> &uids, const std::vector<std::string> &all) {
    std::vector<std::pair<dev_t, std::string>> held;
    for (const auto &n : all) {
        struct stat st;
        if ((n.rfind("/dev/snd/pcm", 0) == 0 || n.rfind("/dev/video", 0) == 0) && stat(n.c_str(), &st) == 0 && S_ISCHR(st.st_mode)) held.emplace_back(st.st_rdev, n);
    }
    std::vector<Holder> out;
    DIR *proc = held.empty() ? nullptr : opendir("/proc");
    while (const dirent *e = proc ? readdir(proc) : nullptr) {
        const pid_t pid = atoi(e->d_name);
        struct stat st;
        const std::string dir = std::string("/proc/") + e->d_name;
        if (pid <= 0 || stat(dir.c_str(), &st) != 0 || std::find(uids.begin(), uids.end(), st.st_uid) == uids.end()) continue;
        DIR *fds = opendir((dir + "/fd").c_str());
        while (const dirent *f = fds ? readdir(fds) : nullptr) {
            if (stat((dir + "/fd/" + f->d_name).c_str(), &st) != 0 || !S_ISCHR(st.st_mode)) continue;
            const auto h = std::find_if(held.begin(), held.end(), [&](const auto &x) { return x.first == st.st_rdev; });
            if (h == held.end()) continue;
            std::string name;
            std::ifstream c(dir + "/comm");
            std::getline(c, name);
            out.push_back({pid, name, h->second});
            break;
        }
        if (fds) closedir(fds);
    }
    if (proc) closedir(proc);
    return out;
}

// Everybody's sound and camera as /run/myshell/devices says: any number of these may be waiting, in any order.
void settle(uid_t to, const std::vector<Person> &everybody) {
    const int lock = open(kLock, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX) != 0) return;
    const uid_t on = owner();
    std::vector<uid_t> others;
    for (const Person &p : everybody)
        if (p.uid != on) wirePlumber(p, false), others.push_back(p.uid);
    if (on == to)
        for (const Person &p : everybody)
            if (p.uid == on) wirePlumber(p, true);
    const auto still = [&] { return owner() == on; };
    const auto wait = [&](int ms) {
        for (; ms > 0 && still() && !holders(others, nodes()).empty(); ms -= 100) usleep(100 * 1000);
    };
    wait(kLetGoMs);
    for (const int sig : {SIGTERM, SIGKILL}) {
        if (!still()) return;
        for (const Holder &h : holders(others, nodes())) {
            std::fprintf(stderr, "myshell-userswitchd: ending %s (%d): it had %s open, which is somebody else's now\n", h.name.c_str(), h.pid, h.node.c_str());
            kill(h.pid, sig);
        }
        wait(kEndMs);
    }
}

}  // namespace

bool has(uid_t uid) { return owner() == uid; }

void give(const Person *to, const std::vector<Person> &everybody) {
    const uid_t on = to ? to->uid : uid_t(-1), was = owner();
    std::vector<uid_t> off;
    for (const Person &p : everybody) off.push_back(p.uid);
    if (was != uid_t(-1) && std::find(off.begin(), off.end(), was) == off.end()) off.push_back(was);
    setOwner(on);
    lists(off, on, nodes());
    if (on == was || everybody.empty()) return;
    // The rest takes seconds. (A child's child: nobody has to wait for it.)
    const pid_t pid = fork();
    if (pid == 0) {
        close_range(3, ~0U, 0);
        if (fork() == 0) {
            setsid();
            settle(on, everybody);
        }
        _exit(0);
    }
    while (pid > 0 && waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
}

int plugged(const char *node) {
    const uid_t on = owner();
    if (on == uid_t(-1) || strncmp(node, "/dev/", 5) != 0) return 0;
    lists({}, on, {node});
    return 0;
}

}  // namespace devices
