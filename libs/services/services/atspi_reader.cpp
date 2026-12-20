#include "services/atspi_reader.hpp"

#include "services/sdbus.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <unordered_set>

namespace stillwater::svc {

namespace {

constexpr const char *kRegistryBus = "org.a11y.atspi.Registry";
constexpr const char *kRegistryPath = "/org/a11y/atspi/accessible/root";
constexpr const char *kAccessibleIface = "org.a11y.atspi.Accessible";
constexpr const char *kActionIface = "org.a11y.atspi.Action";

constexpr int kMaxDepth = 8;
constexpr int kMaxNodes = 250;
constexpr int kMaxItems = 120;

std::string lowerStr(std::string_view s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) o += char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

bool isSkippedSubtreeRole(const std::string &role) {
    return role == "document web" || role == "document frame" || role == "web area" ||
           role == "internal frame" || role == "embedded";
}

std::string queryA11yAddress() {
    if (const char *env = std::getenv("AT_SPI_BUS_ADDRESS"); env && *env) return env;
    sd_bus *session = nullptr;
    if (sd_bus_open_user(&session) < 0 || !session) return {};
    sd_bus_set_method_call_timeout(session, 1000 * 1000);
    // Ask org.a11y.Bus to enable accessibility for apps that watch org.a11y.Status.IsEnabled.
    {
        sd_bus_error setErr = SD_BUS_ERROR_NULL;
        sd_bus_call_method(session, "org.a11y.Bus", "/org/a11y/bus", "org.freedesktop.DBus.Properties", "Set", &setErr,
                           nullptr, "ssv", "org.a11y.Status", "IsEnabled", "b", 1);
        sd_bus_error_free(&setErr);
    }
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    std::string addr;
    if (sd_bus_call_method(session, "org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress", &err, &reply, "") >= 0) {
        const char *s = nullptr;
        if (sd_bus_message_read_basic(reply, 's', &s) >= 0 && s) addr = s;
        sd_bus_message_unref(reply);
    }
    sd_bus_error_free(&err);
    sd_bus_flush_close_unref(session);
    return addr;
}

sd_bus *openA11yBus() {
    const std::string addr = queryA11yAddress();
    if (addr.empty()) return nullptr;
    sd_bus *bus = nullptr;
    if (sd_bus_new(&bus) < 0 || !bus) return nullptr;
    if (sd_bus_set_address(bus, addr.c_str()) < 0 || sd_bus_start(bus) < 0) {
        sd_bus_unref(bus);
        return nullptr;
    }
    sd_bus_set_method_call_timeout(bus, 800 * 1000);
    return bus;
}

uint32_t pidOfBus(sd_bus *bus, const std::string &name) {
    if (name.empty()) return 0;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    uint32_t pid = 0;
    if (sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                           "GetConnectionUnixProcessID", &err, &reply, "s", name.c_str()) >= 0) {
        sd_bus_message_read_basic(reply, 'u', &pid);
        sd_bus_message_unref(reply);
    }
    sd_bus_error_free(&err);
    return pid;
}

std::vector<std::pair<std::string, std::string>> getChildren(sd_bus *bus, const std::string &dest, const std::string &path) {
    std::vector<std::pair<std::string, std::string>> out;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    if (sd_bus_call_method(bus, dest.c_str(), path.c_str(), kAccessibleIface, "GetChildren", &err, &reply, "") >= 0) {
        if (sd_bus_message_enter_container(reply, 'a', "(so)") >= 0) {
            while (sd_bus_message_enter_container(reply, 'r', "so") > 0) {
                const char *b = nullptr, *p = nullptr;
                if (sd_bus_message_read(reply, "so", &b, &p) >= 0 && b && p) out.emplace_back(b, p);
                sd_bus_message_exit_container(reply);
            }
            sd_bus_message_exit_container(reply);
        }
        sd_bus_message_unref(reply);
    }
    sd_bus_error_free(&err);
    return out;
}

std::string getRoleName(sd_bus *bus, const std::string &dest, const std::string &path) {
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    std::string role;
    if (sd_bus_call_method(bus, dest.c_str(), path.c_str(), kAccessibleIface, "GetRoleName", &err, &reply, "") >= 0) {
        const char *s = nullptr;
        if (sd_bus_message_read_basic(reply, 's', &s) >= 0 && s) role = lowerStr(s);
        sd_bus_message_unref(reply);
    }
    sd_bus_error_free(&err);
    return role;
}

bool hasActionInterface(sd_bus *bus, const std::string &dest, const std::string &path) {
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    bool has = false;
    if (sd_bus_call_method(bus, dest.c_str(), path.c_str(), kAccessibleIface, "GetInterfaces", &err, &reply, "") >= 0) {
        if (sd_bus_message_enter_container(reply, 'a', "s") >= 0) {
            const char *s = nullptr;
            while (sd_bus_message_read_basic(reply, 's', &s) > 0) {
                if (s && std::strcmp(s, kActionIface) == 0) {
                    has = true;
                    break;
                }
            }
            sd_bus_message_exit_container(reply);
        }
        sd_bus_message_unref(reply);
    }
    sd_bus_error_free(&err);
    return has;
}

// Returns the first action's (name, keybinding) if present.
bool firstAction(sd_bus *bus, const std::string &dest, const std::string &path, std::string &keybinding) {
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    bool ok = false;
    if (sd_bus_call_method(bus, dest.c_str(), path.c_str(), kActionIface, "GetActions", &err, &reply, "") >= 0) {
        if (sd_bus_message_enter_container(reply, 'a', "(sss)") >= 0) {
            if (sd_bus_message_enter_container(reply, 'r', "sss") > 0) {
                const char *name = nullptr, *desc = nullptr, *kb = nullptr;
                if (sd_bus_message_read(reply, "sss", &name, &desc, &kb) >= 0) {
                    ok = true;
                    if (kb) keybinding = kb;
                }
                sd_bus_message_exit_container(reply);
            }
            sd_bus_message_exit_container(reply);
        }
        sd_bus_message_unref(reply);
    }
    sd_bus_error_free(&err);
    return ok;
}

std::string getAccessibleName(sd_bus *bus, const std::string &dest, const std::string &path) {
    sdbus::Var v;
    if (sdbus::get(bus, dest.c_str(), path.c_str(), kAccessibleIface, "Name", v)) return v.s;
    return {};
}

struct WalkCtx {
    sd_bus *bus = nullptr;
    int nodesVisited = 0;
    std::unordered_set<std::string> seenLabels;
    std::vector<AtspiItem> items;
    const std::atomic<bool> *quit = nullptr;
};

void walkNode(WalkCtx &ctx, const std::string &dest, const std::string &path, int depth) {
    if (ctx.quit && ctx.quit->load()) return;
    if (depth > kMaxDepth || ctx.nodesVisited >= kMaxNodes || int(ctx.items.size()) >= kMaxItems) return;
    ++ctx.nodesVisited;

    const std::string role = getRoleName(ctx.bus, dest, path);
    if (isSkippedSubtreeRole(role)) return;

    const std::string name = getAccessibleName(ctx.bus, dest, path);
    if (!name.empty() && role != "frame" && role != "application" && role != "panel" && role != "filler" &&
        hasActionInterface(ctx.bus, dest, path)) {
        std::string kb;
        if (firstAction(ctx.bus, dest, path, kb)) {
            const std::string dedupKey = role + ":" + name;
            if (ctx.seenLabels.insert(dedupKey).second) {
                AtspiItem item;
                item.bus = dest;
                item.path = path;
                item.name = name;
                item.role = role;
                item.shortcut = kb;
                item.actionIndex = 0;
                ctx.items.push_back(std::move(item));
            }
        }
    }

    for (const auto &[childBus, childPath] : getChildren(ctx.bus, dest, path)) {
        if (ctx.nodesVisited >= kMaxNodes || int(ctx.items.size()) >= kMaxItems) break;
        walkNode(ctx, childBus, childPath, depth + 1);
    }
}

AtspiTree fetchTree(sd_bus *bus, uint32_t pid, const std::string &windowTitle, const std::atomic<bool> &quit) {
    AtspiTree out;
    out.pid = pid;
    if (!bus || pid == 0) return out;

    const auto apps = getChildren(bus, kRegistryBus, kRegistryPath);
    std::pair<std::string, std::string> appNode;
    for (const auto &[appBus, appPath] : apps) {
        if (quit.load()) return out;
        if (pidOfBus(bus, appBus) == pid) {
            appNode = {appBus, appPath};
            break;
        }
    }
    if (appNode.first.empty()) return out;

    out.available = true;
    WalkCtx ctx;
    ctx.bus = bus;
    ctx.quit = &quit;

    // Pick the matching frame if the app has multiple windows, otherwise walk all its frames.
    const auto frames = getChildren(bus, appNode.first, appNode.second);
    std::vector<std::pair<std::string, std::string>> targets;
    if (!windowTitle.empty()) {
        for (const auto &[fb, fp] : frames) {
            if (getAccessibleName(bus, fb, fp) == windowTitle) {
                targets.emplace_back(fb, fp);
                break;
            }
        }
    }
    if (targets.empty()) targets = frames;
    for (const auto &[fb, fp] : targets) walkNode(ctx, fb, fp, 0);

    out.items = std::move(ctx.items);
    return out;
}

void doAction(sd_bus *bus, const std::string &dest, const std::string &path, int index) {
    if (!bus || dest.empty() || path.empty()) return;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_call_method(bus, dest.c_str(), path.c_str(), kActionIface, "DoAction", &err, nullptr, "i", index);
    sd_bus_error_free(&err);
}

}  // namespace

bool AtspiReader::start() {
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

void AtspiReader::stop() {
    quit_ = true;
    if (wake_ >= 0) {
        const uint64_t one = 1;
        (void)!write(wake_, &one, sizeof one);
    }
    if (thread_.joinable()) thread_.join();
    for (int *fd : {&notify_, &wake_})
        if (*fd >= 0) close(*fd), *fd = -1;
}

void AtspiReader::poke() {
    const uint64_t one = 1;
    (void)!write(notify_, &one, sizeof one);
}

void AtspiReader::target(uint32_t pid, const std::string &windowTitle) {
    {
        std::lock_guard lock(mu_);
        Cmd c;
        c.kind = Cmd::Target;
        c.pid = pid;
        c.title = windowTitle;
        cmds_.push_back(std::move(c));
    }
    const uint64_t one = 1;
    (void)!write(wake_, &one, sizeof one);
}

void AtspiReader::refresh() {
    {
        std::lock_guard lock(mu_);
        Cmd c;
        c.kind = Cmd::Refresh;
        cmds_.push_back(std::move(c));
    }
    const uint64_t one = 1;
    (void)!write(wake_, &one, sizeof one);
}

void AtspiReader::activate(const std::string &bus, const std::string &path, int actionIndex) {
    {
        std::lock_guard lock(mu_);
        Cmd c;
        c.kind = Cmd::Activate;
        c.bus = bus;
        c.path = path;
        c.actionIndex = actionIndex;
        cmds_.push_back(std::move(c));
    }
    const uint64_t one = 1;
    (void)!write(wake_, &one, sizeof one);
}

bool AtspiReader::take(AtspiTree &out) {
    uint64_t n = 0;
    (void)!read(notify_, &n, sizeof n);
    std::lock_guard lock(mu_);
    if (!changed_) return false;
    changed_ = false;
    out = shared_;
    return true;
}

void AtspiReader::run() {
    sd_bus *bus = openA11yBus();
    uint32_t curPid = 0;
    std::string curTitle;

    auto publish = [&](const AtspiTree &t) {
        {
            std::lock_guard lock(mu_);
            if (!(shared_ == t)) shared_ = t, changed_ = true;
        }
        poke();
    };

    while (!quit_) {
        std::vector<Cmd> cmds;
        {
            std::lock_guard lock(mu_);
            cmds.swap(cmds_);
        }
        bool needFetch = false;
        for (const Cmd &cmd : cmds) {
            switch (cmd.kind) {
            case Cmd::Target:
                if (cmd.pid != curPid || cmd.title != curTitle) {
                    curPid = cmd.pid;
                    curTitle = cmd.title;
                    needFetch = true;
                }
                break;
            case Cmd::Refresh:
                needFetch = true;
                break;
            case Cmd::Activate:
                if (!bus) bus = openA11yBus();
                doAction(bus, cmd.bus, cmd.path, cmd.actionIndex);
                needFetch = true;
                break;
            }
        }
        if (needFetch) {
            if (curPid == 0) {
                publish(AtspiTree{});
            } else {
                if (!bus) bus = openA11yBus();
                publish(fetchTree(bus, curPid, curTitle, quit_));
            }
        }

        pollfd p[1] = {{wake_, POLLIN, 0}};
        while (poll(p, 1, 1000) < 0 && errno == EINTR) {}
        if (p[0].revents & POLLIN) {
            uint64_t n = 0;
            (void)!read(wake_, &n, sizeof n);
        }
    }

    if (bus) sd_bus_flush_close_unref(bus);
}

}  // namespace stillwater::svc
