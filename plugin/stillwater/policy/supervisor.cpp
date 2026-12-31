// Keeps the shell's processes running (the original's supervisor.cpp):
// each component from $MYSHELL_COMPONENTS_FILE (the session's), else
// $XDG_CONFIG_HOME/myshell/components.conf
// (`name[:hang-seconds]=command` per line, the original's --shell spec) is
// started as a core-kept child (it outlives plugin reloads), restarted when
// it exits (0.5 s, doubling to 10 s; 5 exits within a minute and it's
// given up on until restarted by hand), and SIGKILLed when the connection
// it opened (HELLO shell|component <pid>) stops answering EVENT:PING for its
// hang timeout (default 15 s; pings every 3 s). A tick far later than due
// (a suspend) forgives the gap.
//
// The shell asks GET_COMPONENTS / RESTART_COMPONENT <name> / RESTART_SHELL
// and hears EVENT:COMPONENT <name> <state>. Super+Ctrl+Shift+R restarts all.
// Without a components.conf nothing is supervised (the core's --shell
// starts the shell unsupervised).

#include <algorithm>
#include "interface.hpp"
#include "util/config.hpp"

#include <csignal>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr uint32_t kPingMs = 3000;
constexpr int64_t kDefaultHangMs = 15000;
constexpr int64_t kMinHangMs = 6000;
constexpr uint32_t kKillGraceMs = 2000;
constexpr int kFirstRestartMs = 500, kMaxRestartMs = 10000;
constexpr int kMaxExits = 5;
constexpr int64_t kCrashWindowMs = 60000;

const char *stateName(Component::State s) {
    switch (s) {
    case Component::Starting: return "starting";
    case Component::Running: return "running";
    case Component::Restarting: return "restarting";
    case Component::Hung: return "hung";
    case Component::Failed: return "failed";
    }
    return "?";
}

bool supervisedRole(const std::string &role) { return role == "shell" || role == "component"; }

// The parent of `pid` (0 if unknown): a component's `sh -c` may stay as the
// parent of the program that says HELLO.
uint32_t parentOf(uint32_t pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string stat;
    std::getline(f, stat);
    const size_t close = stat.rfind(')');
    if (close == std::string::npos) return 0;
    std::istringstream rest(stat.substr(close + 1));
    char state = 0;
    uint32_t ppid = 0;
    rest >> state >> ppid;
    return ppid;
}
}  // namespace

// components.conf, once per load (a reload keeps the running ones).
void Interface::loadComponents() {
    // The session's own list (data/myshell-core-session writes one per
    // login), else the user's.
    const char *session = std::getenv("MYSHELL_COMPONENTS_FILE");
    std::ifstream f(session && *session ? std::string(session) : configPath("components.conf"));
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        std::string head = line.substr(0, eq);
        Component c;
        c.cmd = line.substr(eq + 1);
        if (const size_t colon = head.find(':'); colon != std::string::npos) {
            c.hangMs = std::max<int64_t>(kMinHangMs, std::atoll(head.c_str() + colon + 1) * 1000);
            head.resize(colon);
        }
        c.name = head;
        if (!components_.count(c.name)) components_[c.name] = c;
    }
}

void Interface::startSupervisor() {
    loadComponents();
    for (auto &[name, c] : components_)
        if (!c.process && !c.givenUp) startComponent(c);  // a restart timer dies with a reload too
    // After a reload: the connections came back before the processes did.
    for (auto &[conn, cl] : clients_)
        if (cl.component.empty()) componentHello(conn);
    pingTimer_ = host.timerStart(kPingMs, true);
    lastPingTick_ = host.timeMs();
}

void Interface::startComponent(Component &c) {
    c.process = host.processSpawn(c.cmd, "component " + c.name);
    c.pid = c.process ? host.processPid(c.process) : 0;
    c.startedMs = static_cast<int64_t>(host.timeMs());
    if (!c.restartDelayMs) c.restartDelayMs = kFirstRestartMs;
    setComponentState(c, Component::Starting);
    if (!c.process) onComponentExit(c, -1);
    else host.info("supervisor: started " + c.name + " (pid " + std::to_string(c.pid) + ")");
}

void Interface::setComponentState(Component &c, Component::State s) {
    if (c.state == s) return;
    c.state = s;
    broadcast("EVENT:COMPONENT " + c.name + " " + stateName(s));
}

// A process the core kept across a reload: which component it is.
void Interface::onProcessOpen(ms_handle process, uint32_t pid, std::string_view tag) {
    if (tag == "switch-lock") sw_.lock = process;  // a switch in flight across the reload
    if (tag == "spatial") spatial_.processOpen(process);
    if (tag.rfind("speech ", 0) == 0) speech_.processOpen(process, tag);
    if (tag == "cast") castProcess_ = process;     // a recording going on across the reload
    if (tag.rfind("plugin-app ", 0) == 0) extProcessOpen(process, std::string(tag.substr(11)));
    if (tag.rfind("component ", 0) != 0) return;
    const std::string name(tag.substr(10));
    if (!components_.count(name)) loadComponents();  // the stash is from before it was started
    auto it = components_.find(name);
    if (it == components_.end()) return;
    it->second.process = process;
    it->second.pid = pid;
}

void Interface::onProcessExit(ms_handle process, int32_t status) {
    if (clipboard_.processExit(process, status)) return;
    if (spatial_.processExit(process)) return;
    if (speech_.processExit(process, status)) return;
    if (comebackProcessExit(process)) return;
    if (paletteProcessExit(process, status)) return;
    if (overlayProcessExit(process, status)) return;
    if (sessionProcessExit(process, status)) return;
    if (castProcessExit(process, status)) return;
    if (lockProcessExit(process, status)) return;
    if (lockPowerProcessExit(process, status)) return;
    if (userSwitchProcessExit(process)) return;
    if (extProcessExit(process, status)) return;
    if (webAgentProcessExit(process)) return;
    for (auto &[name, c] : components_)
        if (c.process == process) {
            c.process = 0;
            c.pid = 0;
            if (c.killTimer) host.timerCancel(c.killTimer);
            c.killTimer = 0;
            host.info("supervisor: " + name + " exited (" + std::to_string(status) + ")");
            onComponentExit(c, status);
            return;
        }
}

void Interface::onComponentExit(Component &c, int32_t) {
    // The shell may have held the session's polkit agent: ours tries again now, and a restart
    // waits a moment so the new shell doesn't take it back first (it registers once, at start).
    const bool polkitPending = c.name == "shell" && polkitRetry();
    if (c.restartRequested) {
        c.restartRequested = false;
        setComponentState(c, Component::Restarting);
        c.restartTimer = host.timerStart(polkitPending ? 750 : 1, false);
        return;
    }
    const int64_t now = static_cast<int64_t>(host.timeMs());
    if (now - c.startedMs > kCrashWindowMs) {
        c.recentExits.clear();
        c.restartDelayMs = kFirstRestartMs;
    }
    c.recentExits.push_back(now);
    while (!c.recentExits.empty() && now - c.recentExits.front() > kCrashWindowMs) c.recentExits.pop_front();
    if (static_cast<int>(c.recentExits.size()) >= kMaxExits) {
        c.givenUp = true;
        setComponentState(c, Component::Failed);
        host.error("supervisor: " + c.name + " exited " + std::to_string(kMaxExits) + " times in a minute; not restarting it until asked");
        return;
    }
    setComponentState(c, Component::Restarting);
    c.restartTimer = host.timerStart(static_cast<uint32_t>(c.restartDelayMs), false);
    c.restartDelayMs = std::min(c.restartDelayMs * 2, kMaxRestartMs);
}

// RESTART_COMPONENT / RESTART_SHELL / the binding: stop it (SIGTERM, SIGKILL
// after a grace) and start it again at once, clearing any give-up.
bool Interface::restartComponent(const std::string &name) {
    auto it = components_.find(name);
    if (it == components_.end()) return false;
    Component &c = it->second;
    c.givenUp = false;
    c.recentExits.clear();
    c.restartDelayMs = kFirstRestartMs;
    if (!c.process) {
        if (c.restartTimer) host.timerCancel(c.restartTimer);
        c.restartTimer = 0;
        startComponent(c);
        return true;
    }
    c.restartRequested = true;
    host.processSignal(c.process, SIGTERM);
    c.killTimer = host.timerStart(kKillGraceMs, false);
    return true;
}

void Interface::restartAllComponents() {
    for (auto &[name, c] : components_) restartComponent(name);
}

void Interface::componentHello(ms_handle conn) {
    const Client &cl = clients_[conn];
    if (!supervisedRole(cl.role)) return;
    // The component's pid or an ancestor up to a few levels (a wrapper script, a forking daemon).
    uint32_t chain[5] = {cl.pid};
    for (int i = 1; i < 5; ++i) chain[i] = chain[i - 1] > 1 ? parentOf(chain[i - 1]) : 0;
    for (auto &[name, c] : components_)
        if (c.pid && std::find(std::begin(chain), std::end(chain), c.pid) != std::end(chain)) {
            clients_[conn].component = name;
            setComponentState(c, Component::Running);
        }
}

// Every ping tick: the heartbeat out, and anyone too long silent killed.
void Interface::supervisorTick() {
    const int64_t now = static_cast<int64_t>(host.timeMs());
    const bool resumed = lastPingTick_ && now - lastPingTick_ > 3 * kPingMs;
    lastPingTick_ = now;
    // Back from sleep: monitors' DDC/CI levels read again (glue/brightness_glue.cpp); one not
    // awake yet is retried by itself.
    if (resumed && brightness_) brightness_->refresh();
    const std::string ping = "EVENT:PING " + std::to_string(++pingSeq_);
    for (auto &[conn, cl] : clients_) {
        if (!supervisedRole(cl.role)) continue;
        if (resumed || !cl.lastPongMs) cl.lastPongMs = now;
        host.sendLine(conn, ping);
    }
    if (resumed) return;
    for (auto &[name, c] : components_) {
        if (c.state != Component::Running || !c.process) continue;
        for (auto &[conn, cl] : clients_) {
            if (!supervisedRole(cl.role) || cl.component != name || now - cl.lastPongMs <= c.hangMs) continue;
            // Only a connection of this run counts: one left from an earlier run (a child that
            // inherited the socket, a connection replayed across a reload) never answers, and
            // would kill every new run 3 s in, before it could come up.
            const bool ours = c.pid && (cl.pid == c.pid || parentOf(cl.pid) == c.pid);
            if (!ours) {
                clients_[conn].component.clear();
                continue;
            }
            host.error("supervisor: " + name + " hasn't answered for " + std::to_string((now - cl.lastPongMs) / 1000) + " s; killing it");
            setComponentState(c, Component::Hung);
            host.processSignal(c.process, SIGKILL);
            // Its connections are done with it: the next run is judged on its own.
            for (auto &[k, other] : clients_)
                if (other.component == name) other.component.clear();
            break;
        }
    }
}

bool Interface::supervisorTimer(ms_handle t) {
    if (t == pingTimer_) {
        supervisorTick();
        return true;
    }
    for (auto &[name, c] : components_) {
        if (t == c.restartTimer) {
            c.restartTimer = 0;
            startComponent(c);
            return true;
        }
        if (t == c.killTimer) {
            c.killTimer = 0;
            if (c.process) host.processSignal(c.process, SIGKILL);
            return true;
        }
    }
    return false;
}

std::string Interface::componentsText() const {
    std::string o;
    for (auto &[name, c] : components_)
        o += name + " " + stateName(c.state) + " pid " + std::to_string(c.pid) + " hang " + std::to_string(c.hangMs / 1000) + "s: " + c.cmd + "\n";
    return o.empty() ? "no components (components.conf)" : o;
}

void Interface::sendComponents(ms_handle conn) {
    for (auto &[name, c] : components_) reply(conn, "EVENT:COMPONENT " + name + " " + stateName(c.state));
}

}  // namespace stillwater::iface
