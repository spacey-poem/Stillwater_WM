// stillwater-reader: says what is on the screen, by the system's speech service (docs/speech.md). Two jobs:
//
//   the screen reader  what gets the keyboard (a control, with what it is and how it stands), where the caret goes, and what changes of
//                      the control in hand: from the accessibility bus (AT-SPI2), which GTK, Qt, Chrome, LibreOffice and our own apps
//                      are on. Only of the program in front: the interface says which (EVENT:READER_FRONT).
//   reading aloud      texts the interface hands over (a window's words, read off its picture), a part at a time.
//
// The interface starts it (parts/speech_part.*) and it ends with the interface's connection, or by itself when it is off and has said all.
// A password's text is never asked for. Nothing is written down.
//
//   EVENT:READER_MODE on|off   the screen reader          READER_STATE speaking|idle
//   EVENT:READER_FRONT <pid>   the program in front       READER_FAULT <why nothing is heard>
//   EVENT:READER_SAY <text>    now                        EVENT:READER_ADD <text>   after what is being said
//   EVENT:READER_STOP
//   EVENT:READER_SHELL on|off|told   something of the interface's own has the keyboard (the command palette, Alt+Tab) and is said by SAY:
//                              nothing of apps meanwhile. off: what the app in front got since is said; told: its window's name was already
#include "reader_rules.hpp"
#include "services/atspi_rules.hpp"
#include "services/sdbus.hpp"
#include "speech/speaker.hpp"
#include "wm_line.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <utility>

namespace {
using namespace stillwater;
using namespace stillwater::speech;
namespace at = svc::atspi;

constexpr const char *kAccessible = "org.a11y.atspi.Accessible", *kText = "org.a11y.atspi.Text", *kValue = "org.a11y.atspi.Value", *kProperties = "org.freedesktop.DBus.Properties";
constexpr uint64_t kCallUs = 500 * 1000;
constexpr int kIdleMs = 20 * 1000;     // with nothing to do, off
constexpr int kTypedMs = 250;          // a caret that moves this soon after the text changed was moved by typing
constexpr int kMostText = 400;         // characters of a field said with it

int64_t nowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct Ref {
    std::string bus, path;
    bool operator==(const Ref &) const = default;
};

struct Reader {
    Speaker *speaker = nullptr;
    sd_bus *bus = nullptr;
    bool on = false;
    int64_t retryAt = 0;
    uint32_t front = 0;
    std::map<std::string, uint32_t> pids;  // of bus names

    std::optional<Ref> focused, moved;  // to be looked at once the bus is quiet: a burst is one
    bool again = false;                 // something about the control in hand changed
    std::string window, windowBus;
    bool shell = false;
    int64_t typedAt = 0;
    Ref in;     // the control in hand
    Node node;
    int caret = -1;
    std::set<std::string> woken;
    bool wakes = false;  // another program is in front

    // ---- asking -----------------------------------------------------------
    template <class... A>
    sd_bus_message *call(const Ref &r, const char *iface, const char *member, const char *types, A... args) {
        sd_bus_message *m = nullptr, *reply = nullptr;
        if (sd_bus_message_new_method_call(bus, &m, r.bus.c_str(), r.path.c_str(), iface, member) < 0) return nullptr;
        if (!*types || sd_bus_message_append(m, types, args...) >= 0) {
            sd_bus_error e = SD_BUS_ERROR_NULL;
            if (sd_bus_call(bus, m, kCallUs, &e, &reply) < 0) reply = nullptr;
            sd_bus_error_free(&e);
        }
        sd_bus_message_unref(m);
        return reply;
    }
    std::string text(sd_bus_message *m) {
        const char *s = nullptr;
        if (m) sd_bus_message_read_basic(m, 's', &s);
        std::string o = s ? s : "";
        sd_bus_message_unref(m);
        return o;
    }
    std::string property(const Ref &r, const char *iface, const char *name) {
        svc::sdbus::Var v;
        svc::sdbus::get(bus, r.bus.c_str(), r.path.c_str(), iface, name, v);
        return v.type == 'd' ? std::to_string(v.d) : v.s;
    }
    std::optional<double> number(const Ref &r, const char *iface, const char *name) {
        svc::sdbus::Var v;
        if (!svc::sdbus::get(bus, r.bus.c_str(), r.path.c_str(), iface, name, v) || !v.type) return std::nullopt;
        return v.type == 'd' ? v.d : double(v.i);
    }
    uint32_t pidOf(const std::string &name) {
        if (auto it = pids.find(name); it != pids.end()) return it->second;
        if (pids.size() > 500) pids.clear();
        uint32_t pid = 0;
        if (sd_bus_message *m = call({"org.freedesktop.DBus", "/org/freedesktop/DBus"}, "org.freedesktop.DBus", "GetConnectionUnixProcessID", "s", name.c_str()))
            sd_bus_message_read_basic(m, 'u', &pid), sd_bus_message_unref(m);
        return pids[name] = pid;
    }
    // Whether `name` is the program in front: by its process, or by its launch (a Flatpak speaks through a proxy beside it).
    bool inFront(const std::string &name) {
        const uint32_t pid = pidOf(name);
        if (!front || !pid || pid == front) return front && pid;
        const auto scope = [](uint32_t p) {
            std::ifstream f("/proc/" + std::to_string(p) + "/cgroup");
            std::string l;
            std::getline(f, l);
            const size_t s = l.rfind('/');
            return s != std::string::npos && l.compare(s, 5, "/app-") == 0 ? l.substr(s) : std::string();
        };
        const std::string a = scope(front);
        return !a.empty() && a == scope(pid);
    }
    Node look(const Ref &r) {
        Node n;
        n.role = text(call(r, kAccessible, "GetRoleName", ""));
        n.name = property(r, kAccessible, "Name");
        if (sd_bus_message *m = call(r, kAccessible, "GetState", "")) {
            const void *data = nullptr;
            size_t bytes = 0;
            if (sd_bus_message_read_array(m, 'u', &data, &bytes) >= 0 && bytes >= 4) std::memcpy(&n.state, data, 4);
            sd_bus_message_unref(m);
        }
        if (at::isPasswordRole(n.role)) return n;
        n.description = property(r, kAccessible, "Description");
        if (at::isValueRole(n.role)) {
            const auto now = number(r, kValue, "CurrentValue"), low = number(r, kValue, "MinimumValue"), high = number(r, kValue, "MaximumValue");
            char said[64] = "";
            if (now && low && high && n.role != "spin button" && *high > *low) std::snprintf(said, sizeof said, "%.0f percent", (*now - *low) * 100 / (*high - *low));
            else if (now) std::snprintf(said, sizeof said, "%g", *now);
            n.text = said;
        } else if (n.state & at::kEditable || n.role == "entry" || n.role == "text") {
            n.text = text(call(r, kText, "GetText", "ii", 0, kMostText));
        }
        return n;
    }

    // Chromium, so Electron too, tells of what is in a page only once somebody has asked its window for this.
    void wake(const Ref &frame) { sd_bus_message_unref(call(frame, kAccessible, "GetAttributes", "")); }
    std::vector<Ref> children(const Ref &r) {
        std::vector<Ref> out;
        sd_bus_message *m = call(r, kAccessible, "GetChildren", "");
        const char *name = nullptr, *path = nullptr;
        if (m && sd_bus_message_enter_container(m, 'a', "(so)") > 0)
            while (out.size() < 200 && sd_bus_message_read(m, "(so)", &name, &path) > 0) out.push_back({name, path});
        sd_bus_message_unref(m);
        return out;
    }
    // The windows that were there before we were, of the program in front.
    void wakeFront() {
        for (const Ref &app : children({"org.a11y.atspi.Registry", "/org/a11y/atspi/accessible/root"}))
            if (inFront(app.bus) && woken.insert(app.bus).second)
                for (const Ref &frame : children(app)) wake(frame);
    }

    // ---- saying -------------------------------------------------------------
    void say(const std::string &s, Speaker::How how = Speaker::How::Now) {
        if (!s.empty()) speaker->say(s, how);
    }
    // The interface's own is gone. What came of windows passed on the way isn't of the one in front now.
    void shellGone(bool told) {
        shell = false;
        if (focused && !inFront(focused->bus)) focused.reset();
        if (told || !inFront(windowBus)) window.clear();
    }
    void quiet() {  // nothing more waits on the bus
        if (shell) return moved.reset(), void(again = false);
        if (focused) {
            const Ref r = *std::exchange(focused, std::nullopt);
            moved.reset(), again = false;
            if (r == in && window.empty()) return;
            in = r;
            node = look(r);
            const auto at = at::isPasswordRole(node.role) ? std::nullopt : number(r, kText, "CaretOffset");
            caret = at ? int(*at) : -1;
            std::string s = describe(node);
            if (!window.empty()) s = window + (s.empty() ? "" : ". " + s), window.clear();
            return say(s);
        }
        if (!window.empty()) return say(std::exchange(window, {}));
        if (std::exchange(again, false)) {
            const Node now = look(in);
            const std::string s = nowMs() - typedAt < kTypedMs ? std::string() : changed(node, now);
            node = now;
            say(s);
        }
        if (moved) {
            const Ref r = *std::exchange(moved, std::nullopt);
            if (!(r == in) || at::isPasswordRole(node.role)) return;
            const auto at = number(r, kText, "CaretOffset");
            const int to = at ? int(*at) : -1, from = std::exchange(caret, to);
            const Step step = caretStep(from, to);
            if (step == Step::None || nowMs() - typedAt < kTypedMs) return;  // what is typed isn't said: a setting of its own, later
            const std::string part = text(call(r, kText, "GetStringAtOffset", "iu", to, step == Step::Letter ? 0u : 3u));
            say(step == Step::Letter ? letter(part) : part.find_first_not_of(" \t\r\n") == std::string::npos ? "blank" : part);
        }
    }

    // ---- what happens ---------------------------------------------------------
    static int event(sd_bus_message *m, void *me, sd_bus_error *) {
        static_cast<Reader *>(me)->happened(m);
        return 0;
    }
    void happened(sd_bus_message *m) {
        const char *sender = sd_bus_message_get_sender(m), *path = sd_bus_message_get_path(m), *member = sd_bus_message_get_member(m), *detail = nullptr;
        int32_t one = 0, two = 0;
        if (!sender || !path || !member || sd_bus_message_read(m, "sii", &detail, &one, &two) < 0) return;
        const Ref r{sender, path};
        const std::string what = member, how = detail ? detail : "";
        if (what == "TextChanged") {
            if (r == in) typedAt = nowMs();
            return;
        }
        if (what == "StateChanged" && how == "focused" && one) {
            if (inFront(r.bus)) focused = r;
        } else if (what == "StateChanged" || what == "PropertyChange") {
            if (r == in) again = true;
        } else if (what == "TextCaretMoved") {
            if (r == in) moved = r;
        } else if (what == "Activate") {
            if (inFront(r.bus)) window = property(r, kAccessible, "Name"), windowBus = r.bus, in = {}, wake(r);
        }
    }

    void readerFlag(bool to) {  // browsers and Electron build their trees only for a screen reader
        sd_bus *session = nullptr;
        if (sd_bus_open_user(&session) < 0) return;
        sd_bus_set_method_call_timeout(session, 1000 * 1000);
        sd_bus_error e = SD_BUS_ERROR_NULL;
        sd_bus_call_method(session, "org.a11y.Bus", "/org/a11y/bus", kProperties, "Set", &e, nullptr, "ssv", "org.a11y.Status", "ScreenReaderEnabled", "b", int(to));
        sd_bus_error_free(&e);
        sd_bus_flush_close_unref(session);
    }
    void open() {
        if (bus && sd_bus_is_open(bus) <= 0) sd_bus_unref(bus), bus = nullptr;
        if (bus || nowMs() < retryAt) return;
        retryAt = nowMs() + 5000;
        bus = at::openBus();
        if (!bus) return;
        for (const char *match : {"type='signal',interface='org.a11y.atspi.Event.Object',member='StateChanged'", "type='signal',interface='org.a11y.atspi.Event.Object',member='TextCaretMoved'",
                                  "type='signal',interface='org.a11y.atspi.Event.Object',member='TextChanged'", "type='signal',interface='org.a11y.atspi.Event.Object',member='PropertyChange'",
                                  "type='signal',interface='org.a11y.atspi.Event.Window',member='Activate'"})
            sd_bus_add_match(bus, nullptr, match, event, this);
        const Ref registry{"org.a11y.atspi.Registry", "/org/a11y/atspi/registry"};
        for (const char *name : {"object:state-changed:focused", "object:state-changed:checked", "object:state-changed:pressed", "object:state-changed:expanded", "object:text-caret-moved",
                                 "object:text-changed", "object:property-change:accessible-value", "window:activate"})
            sd_bus_message_unref(call(registry, "org.a11y.atspi.Registry", "RegisterEvent", "s", name));
    }
    void turn(bool to) {
        if (to == on) return;
        on = to, retryAt = 0;
        readerFlag(on);
        if (on) open();
        else if (bus) sd_bus_flush_close_unref(bus), bus = nullptr;
        focused.reset(), moved.reset(), window.clear(), in = {}, woken.clear(), wakes = on;
        say(on ? "Screen reader on" : "Screen reader off");
    }
};

int64_t stampOf(const std::string &file) {
    struct stat st {};
    return ::stat(file.c_str(), &st) == 0 ? int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec : 0;
}
}  // namespace

int main(int argc, char **argv) {
    ::prctl(PR_SET_NAME, "stw-reader");
    // By hand: what a voice sounds like, and whether there is one.
    if (argc == 3 && !std::strcmp(argv[1], "--say")) {
        const int over = ::eventfd(0, EFD_CLOEXEC);
        std::string why;
        {
            Speaker s("reader", [&] { ::eventfd_write(over, 1); });
            s.settings(load());
            s.say(argv[2]);
            eventfd_t n;
            ::eventfd_read(over, &n);
            why = s.fault();
        }
        if (!why.empty()) std::fprintf(stderr, "%s\n", why.c_str());
        return why.empty() ? 0 : 1;
    }
    if (argc > 1 && !std::strcmp(argv[1], "--voices")) {
        for (const std::string &v : Speaker::voices()) std::puts(v.c_str());
        return 0;
    }
    WmLine wm("reader");
    if (wm.fd() < 0) return std::fputs("stillwater-reader: the session starts it (or: --say TEXT, --voices)\n", stderr), 1;
    const int ended = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    Speaker speaker("reader", [&] { ::eventfd_write(ended, 1); });
    Reader r;
    r.speaker = &speaker;
    int64_t conf = -1, idleSince = nowMs();
    std::string state = "idle", fault;
    for (bool going = true; going;) {
        if (const int64_t now = stampOf(speech::path()); now != conf) conf = now, speaker.settings(load());
        if (r.on) r.open();
        int wait = r.on ? 2000 : 500;
        if (r.bus) {
            for (int k = 0; k < 200 && sd_bus_process(r.bus, nullptr) > 0; ++k) {}
            r.quiet();
            if (std::exchange(r.wakes, false)) r.wakeFront();
            uint64_t us = UINT64_MAX;
            if (sd_bus_get_n_queued_read(r.bus, &us) >= 0 && us != UINT64_MAX && us > 0) wait = 0;  // (more came during a question)
        }
        const std::string now = speaker.speaking() ? "speaking" : "idle", why = speaker.fault();
        if (now != state) wm.say("READER_STATE " + (state = now)), idleSince = nowMs();
        if (why != fault && !(fault = why).empty()) wm.say("READER_FAULT " + why);
        if (!r.on && state == "idle" && nowMs() - idleSince > kIdleMs) break;
        pollfd p[3] = {{wm.fd(), POLLIN, 0}, {ended, POLLIN, 0}, {r.bus ? sd_bus_get_fd(r.bus) : -1, short(r.bus ? sd_bus_get_events(r.bus) : 0), 0}};
        ::poll(p, 3, wait);
        eventfd_t n;
        if (p[1].revents) ::eventfd_read(ended, &n);
        if (p[0].revents && !wm.more()) going = false;
        for (std::string line; wm.next(line);) {
            const size_t sp = line.find(' ');
            const std::string cmd = line.substr(0, sp), arg = sp == std::string::npos ? std::string() : line.substr(sp + 1);
            if (cmd == "EVENT:READER_MODE") r.turn(arg == "on");
            else if (cmd == "EVENT:READER_FRONT") r.front = uint32_t(std::strtoul(arg.c_str(), nullptr, 10)), r.wakes = true;
            else if (cmd == "EVENT:READER_SAY") speaker.say(arg), state.clear();  // (told in any case: it may be over before anybody looks)
            else if (cmd == "EVENT:READER_ADD") speaker.say(arg, Speaker::How::After);
            else if (cmd == "EVENT:READER_STOP") speaker.stop();
            else if (cmd == "EVENT:READER_SHELL") arg == "on" ? void(r.shell = true) : r.shellGone(arg == "told");
        }
    }
    if (r.on) r.readerFlag(false);
    return 0;
}
