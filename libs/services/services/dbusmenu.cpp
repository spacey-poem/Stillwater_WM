#include "services/dbusmenu.hpp"

#include "services/sdbus.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

constexpr const char *kIface = "com.canonical.dbusmenu";

// "_File" -> "File", "Save __As" -> "Save _As".
std::string stripMnemonic(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '_') {
            if (i + 1 < s.size() && s[i + 1] == '_') out += '_', ++i;
            continue;
        }
        out += s[i];
    }
    return out;
}

// At a 'v' holding aas (one key combination: its modifiers, then the key): "Ctrl+Shift+S".
std::string readShortcut(sd_bus_message *m) {
    std::string out;
    if (sd_bus_message_enter_container(m, 'v', "aas") < 0) return out;
    if (sd_bus_message_enter_container(m, 'a', "as") >= 0) {
        // Only the first combination: the one a menu shows.
        if (sd_bus_message_enter_container(m, 'a', "s") > 0) {
            const char *p = nullptr;
            while (sd_bus_message_read_basic(m, 's', &p) > 0) {
                std::string k = p ? p : "";
                if (k == "Control") k = "Ctrl";
                if (k.size() == 1 && k[0] >= 'a' && k[0] <= 'z') k[0] = char(k[0] - 'a' + 'A');  // Chrome's are "n"
                if (!out.empty()) out += '+';
                out += k;
            }
            sd_bus_message_exit_container(m);
        }
        while (sd_bus_message_skip(m, "as") > 0) {}
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return out;
}

// At a (ia{sv}av): one node and, recursively, its children.
bool readNode(sd_bus_message *m, MenuItem &it, int depth) {
    if (depth > 12 || sd_bus_message_enter_container(m, 'r', "ia{sv}av") < 0) return false;
    int32_t id = 0;
    sd_bus_message_read_basic(m, 'i', &id);
    it.id = id;
    std::string display;
    svc::sdbus::forEachEntry(m, [&](const char *name, sd_bus_message *mm) {
        if (!std::strcmp(name, "shortcut")) {
            it.shortcut = readShortcut(mm);
            return;
        }
        svc::sdbus::Var v;
        svc::sdbus::readVar(mm, v);
        if (!std::strcmp(name, "label")) it.label = stripMnemonic(v.s);
        else if (!std::strcmp(name, "type")) it.type = v.s.empty() ? "standard" : v.s;
        else if (!std::strcmp(name, "enabled")) it.enabled = v.b();
        else if (!std::strcmp(name, "visible")) it.visible = v.b();
        else if (!std::strcmp(name, "toggle-type")) it.toggleType = v.s;
        else if (!std::strcmp(name, "toggle-state")) it.toggleState = int(v.i);
        else if (!std::strcmp(name, "icon-name")) it.icon = v.s;
        else if (!std::strcmp(name, "children-display")) display = v.s;
    });
    if (sd_bus_message_enter_container(m, 'a', "v") >= 0) {
        while (sd_bus_message_enter_container(m, 'v', "(ia{sv}av)") > 0) {
            MenuItem child;
            if (readNode(m, child, depth + 1)) it.items.push_back(std::move(child));
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }
    it.submenu = display == "submenu" || !it.items.empty();
    sd_bus_message_exit_container(m);
    return true;
}

struct Conn {
    sd_bus *bus = nullptr;
    sd_bus_slot *slot = nullptr;
    std::string service, path, owner;
    bool dirty = false;          // the app said the layout changed
    int requested = -1;          // an ItemActivationRequested
    bool requestedPending = false;
};

int onSignal(sd_bus_message *msg, void *ud, sd_bus_error *) {
    auto *c = static_cast<Conn *>(ud);
    const char *sender = sd_bus_message_get_sender(msg);
    const char *member = sd_bus_message_get_member(msg);
    if (!member || (!c->owner.empty() && (!sender || c->owner != sender))) return 0;
    if (!std::strcmp(member, "LayoutUpdated") || !std::strcmp(member, "ItemsPropertiesUpdated")) {
        c->dirty = true;
    } else if (!std::strcmp(member, "ItemActivationRequested")) {
        int32_t id = 0;
        if (sd_bus_message_read(msg, "i", &id) >= 0) c->requested = id, c->requestedPending = true;
    }
    return 0;
}

std::string ownerOf(sd_bus *bus, const std::string &name) {
    if (name.empty() || name[0] == ':') return name;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    std::string out;
    if (sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner", &err, &reply, "s",
                           name.c_str()) >= 0) {
        const char *u = nullptr;
        if (sd_bus_message_read_basic(reply, 's', &u) >= 0 && u) out = u;
        sd_bus_message_unref(reply);
    }
    sd_bus_error_free(&err);
    return out;
}

bool fetch(Conn &c, MenuTree &out) {
    out = MenuTree{};
    if (c.service.empty() || c.path.empty()) return true;
    out.available = true;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    const int r = sd_bus_call_method(c.bus, c.service.c_str(), c.path.c_str(), kIface, "GetLayout", &err, &reply, "iias", 0, -1, 0);
    sd_bus_error_free(&err);
    if (r < 0) return false;
    uint32_t revision = 0;
    MenuItem root;
    if (sd_bus_message_read_basic(reply, 'u', &revision) >= 0 && readNode(reply, root, 0)) {
        for (MenuItem &m : root.items)
            if (m.visible && m.type != "separator" && !m.label.empty()) out.menus.push_back(std::move(m));
    }
    sd_bus_message_unref(reply);
    return true;
}

void sendEvent(Conn &c, int id, const char *event) {
    if (c.service.empty() || c.path.empty()) return;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    const uint32_t ts = uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    sd_bus_call_method(c.bus, c.service.c_str(), c.path.c_str(), kIface, "Event", &err, nullptr, "isvu", id, event, "i", 0, ts);
    sd_bus_error_free(&err);
}

// True: the app wants the layout fetched again.
bool callAboutToShow(Conn &c, int id) {
    if (c.service.empty() || c.path.empty()) return false;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    int needs = 0;
    if (sd_bus_call_method(c.bus, c.service.c_str(), c.path.c_str(), kIface, "AboutToShow", &err, &reply, "i", id) >= 0) {
        sd_bus_message_read_basic(reply, 'b', &needs);
        sd_bus_message_unref(reply);
    }
    sd_bus_error_free(&err);
    return needs != 0;
}

}  // namespace

bool DbusMenu::start() {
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

void DbusMenu::stop() {
    quit_ = true;
    if (wake_ >= 0) {
        const uint64_t one = 1;
        (void)!write(wake_, &one, sizeof one);
    }
    if (thread_.joinable()) thread_.join();
    for (int *fd : {&notify_, &wake_})
        if (*fd >= 0) close(*fd), *fd = -1;
}

void DbusMenu::poke() {
    const uint64_t one = 1;
    (void)!write(notify_, &one, sizeof one);
}

void DbusMenu::post(Cmd::Kind k, int id) {
    {
        std::lock_guard lock(mu_);
        Cmd c;
        c.kind = k;
        c.id = id;
        cmds_.push_back(std::move(c));
    }
    const uint64_t one = 1;
    (void)!write(wake_, &one, sizeof one);
}

void DbusMenu::target(const std::string &service, const std::string &path) {
    {
        std::lock_guard lock(mu_);
        Cmd c;
        c.kind = Cmd::Target;
        c.service = service;
        c.path = path;
        cmds_.push_back(std::move(c));
    }
    const uint64_t one = 1;
    (void)!write(wake_, &one, sizeof one);
}

bool DbusMenu::take(MenuTree &out, int &requested) {
    uint64_t n = 0;
    (void)!read(notify_, &n, sizeof n);
    std::lock_guard lock(mu_);
    requested = requested_;
    requested_ = -1;
    if (!changed_) return requested >= 0;
    changed_ = false;
    out = shared_;
    return true;
}

void DbusMenu::run() {
    Conn c;
    if (sd_bus_open_user(&c.bus) < 0 || !c.bus) return;
    sd_bus_set_method_call_timeout(c.bus, 1500 * 1000);
    MenuTree last;
    auto publish = [&](const MenuTree &t, int requested) {
        {
            std::lock_guard lock(mu_);
            if (!(shared_ == t)) shared_ = t, changed_ = true;
            if (requested >= 0) requested_ = requested;
        }
        poke();
    };
    auto refetch = [&] {
        c.dirty = false;
        MenuTree t;
        if (!fetch(c, t)) return;  // the app is gone or slow: the last tree stays until the target moves
        last = t;
        publish(t, -1);
    };
    // The debounce: apps send LayoutUpdated in bursts.
    auto dirtyAt = std::chrono::steady_clock::time_point::max();
    while (!quit_) {
        std::vector<Cmd> cmds;
        {
            std::lock_guard lock(mu_);
            cmds.swap(cmds_);
        }
        for (const Cmd &cmd : cmds) {
            switch (cmd.kind) {
            case Cmd::Target:
                if (cmd.service == c.service && cmd.path == c.path) break;
                c.slot = sd_bus_slot_unref(c.slot);
                c.service = cmd.service;
                c.path = cmd.path;
                c.owner.clear();
                c.dirty = false;
                if (!c.service.empty() && !c.path.empty()) {
                    c.owner = ownerOf(c.bus, c.service);
                    const std::string match = "type='signal',path='" + c.path + "',interface='" + kIface + "'";
                    sd_bus_add_match(c.bus, &c.slot, match.c_str(), onSignal, &c);
                    refetch();
                } else {
                    last = MenuTree{};
                    publish(last, -1);
                }
                break;
            case Cmd::About:
                if (callAboutToShow(c, cmd.id)) c.dirty = true;
                break;
            case Cmd::Opened: sendEvent(c, cmd.id, "opened"); break;
            case Cmd::Closed: sendEvent(c, cmd.id, "closed"); break;
            case Cmd::Clicked: sendEvent(c, cmd.id, "clicked"); break;
            }
        }
        while (sd_bus_process(c.bus, nullptr) > 0) {}
        if (c.requestedPending) {
            c.requestedPending = false;
            publish(last, c.requested);
        }
        const auto now = std::chrono::steady_clock::now();
        if (c.dirty && dirtyAt == std::chrono::steady_clock::time_point::max()) dirtyAt = now + std::chrono::milliseconds(60);
        if (dirtyAt != std::chrono::steady_clock::time_point::max() && now >= dirtyAt) {
            dirtyAt = std::chrono::steady_clock::time_point::max();
            if (c.dirty) refetch();
        }
        // Wait for the bus, a command, or the debounce.
        int timeout = 1000;
        if (dirtyAt != std::chrono::steady_clock::time_point::max())
            timeout = int(std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::milliseconds>(dirtyAt - now).count()));
        pollfd p[2] = {{sd_bus_get_fd(c.bus), short(sd_bus_get_events(c.bus)), 0}, {wake_, POLLIN, 0}};
        while (poll(p, 2, timeout) < 0 && errno == EINTR) {}
        if (p[1].revents & POLLIN) {
            uint64_t n = 0;
            (void)!read(wake_, &n, sizeof n);
        }
    }
    c.slot = sd_bus_slot_unref(c.slot);
    c.bus = sd_bus_flush_close_unref(c.bus);
}

}  // namespace stillwater::svc
