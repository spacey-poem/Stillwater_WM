#include "services/atspi_reader.hpp"

#include "services/atspi_rules.hpp"
#include "services/sdbus.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace stillwater::svc {

namespace {

constexpr const char *kRegistryBus = "org.a11y.atspi.Registry";
constexpr const char *kRegistryPath = "/org/a11y/atspi/accessible/root";
constexpr const char *kAccessibleIface = "org.a11y.atspi.Accessible";
constexpr const char *kActionIface = "org.a11y.atspi.Action";
constexpr const char *kComponentIface = "org.a11y.atspi.Component";
constexpr const char *kValueIface = "org.a11y.atspi.Value";
constexpr uint32_t kCoordWindow = 1;  // Atspi.CoordType.WINDOW
constexpr int kMaxValueTextLen = 120;

constexpr int kMaxDepth = 48;       // GTK4 nests its widgets some 30 deep
constexpr int kMaxNodes = 2000;
constexpr int kMaxItems = 250;
constexpr int kMaxMenuNodes = 3000;  // and in its menu bar (Calc's has some 900)
constexpr int kInFlight = 48;       // nodes asked about at once
constexpr int kWalkMs = 1500;       // a walk's deadline: what it has by then is what there is
constexpr int kOpenMs = 1500;       // and a menu, to open
constexpr int kWakeMs = 2500;       // how long Chromium gets to build its tree
constexpr uint64_t kCallUs = 800 * 1000;

using Clock = std::chrono::steady_clock;
using Ref = std::pair<std::string, std::string>;  // bus name, object path

bool isNull(const std::string &path) { return path.empty() || path == "/org/a11y/atspi/null"; }

std::string lowerStr(std::string_view s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) o += char(std::tolower(static_cast<unsigned char>(c)));
    return o;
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
    // A bus, not a peer: without this there is no Hello, and it refuses every call.
    if (sd_bus_set_address(bus, addr.c_str()) < 0 || sd_bus_set_bus_client(bus, 1) < 0 || sd_bus_start(bus) < 0) {
        sd_bus_unref(bus);
        return nullptr;
    }
    sd_bus_set_method_call_timeout(bus, kCallUs);
    return bus;
}

}  // namespace
sd_bus *atspi::openBus() { return openA11yBus(); }
namespace {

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

// ---- replies ----

std::vector<Ref> readRefs(sd_bus_message *m) {
    std::vector<Ref> out;
    if (sd_bus_message_enter_container(m, 'a', "(so)") < 0) return out;
    while (sd_bus_message_enter_container(m, 'r', "so") > 0) {
        const char *b = nullptr, *p = nullptr;
        if (sd_bus_message_read(m, "so", &b, &p) >= 0 && b && p && *b && !isNull(p)) out.emplace_back(b, p);
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return out;
}

std::vector<atspi::Action> readActions(sd_bus_message *m) {
    std::vector<atspi::Action> out;
    if (sd_bus_message_enter_container(m, 'a', "(sss)") < 0) return out;
    const char *name = nullptr, *desc = nullptr, *keys = nullptr;
    while (sd_bus_message_read(m, "(sss)", &name, &desc, &keys) > 0) out.push_back({name ? name : "", keys ? keys : ""});
    sd_bus_message_exit_container(m);
    return out;
}

struct State {
    uint32_t lo = 0, hi = 0;
};

State readState(sd_bus_message *m) {
    const void *data = nullptr;
    size_t bytes = 0;
    State s;
    if (sd_bus_message_read_array(m, 'u', &data, &bytes) >= 0) std::memcpy(&s, data, std::min(bytes, sizeof s));
    return s;
}

// What labels it (relation 2, labelled by): GTK4's menu items have no name of their own.
Ref readLabel(sd_bus_message *m) {
    Ref out;
    if (sd_bus_message_enter_container(m, 'a', "(ua(so))") < 0) return out;
    while (sd_bus_message_enter_container(m, 'r', "ua(so)") > 0) {
        uint32_t type = 0;
        sd_bus_message_read_basic(m, 'u', &type);
        const std::vector<Ref> to = readRefs(m);
        if (type == 2 && !to.empty() && out.first.empty()) out = to[0];
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return out;
}

// ---- calls, several at once ----

// The calls of one read. Held by each reply's callback too: one that comes after the read gave up
// finds it alive, and does nothing.
struct Batch {
    sd_bus *bus = nullptr;
    const std::atomic<bool> *quit = nullptr;
    Clock::time_point until;
    int pending = 0;
    bool over = false;
};
using BatchPtr = std::shared_ptr<Batch>;

BatchPtr newBatch(sd_bus *bus, const std::atomic<bool> &quit, int ms) {
    auto b = std::make_shared<Batch>();
    b->bus = bus;
    b->quit = &quit;
    b->until = Clock::now() + std::chrono::milliseconds(ms);
    return b;
}

// done(reply), null on an error; always called once unless the batch is over.
void ask(const BatchPtr &b, const Ref &at, const char *iface, const char *member, const std::function<int(sd_bus_message *)> &args,
         std::function<void(sd_bus_message *)> done) {
    ++b->pending;
    const bool sent = sdbus::callAsync(b->bus, at.first.c_str(), at.second.c_str(), iface, member, args,
                                       [b, done](sd_bus_message *reply, const sd_bus_error *err) {
                                           if (b->over) return;
                                           --b->pending;
                                           done(err ? nullptr : reply);
                                       }, kCallUs);
    if (!sent) {
        --b->pending;
        done(nullptr);
    }
}

void askName(const BatchPtr &b, const Ref &at, std::function<void(std::string)> done) {
    ask(b, at, "org.freedesktop.DBus.Properties", "Get",
        [](sd_bus_message *m) { return sd_bus_message_append(m, "ss", kAccessibleIface, "Name"); },
        [done](sd_bus_message *m) {
            sdbus::Var v;
            if (m) sdbus::readVar(m, v);
            done(std::move(v.s));
        });
}

// The name of what labels it, or (GTK4's have none) its text.
void askLabel(const BatchPtr &b, const Ref &at, std::function<void(std::string)> done) {
    ask(b, at, kAccessibleIface, "GetRelationSet", {}, [b, done](sd_bus_message *m) {
        const Ref label = m ? readLabel(m) : Ref{};
        if (label.first.empty()) return;
        askName(b, label, [b, label, done](std::string s) {
            if (!s.empty()) return done(std::move(s));
            ask(b, label, "org.a11y.atspi.Text", "GetText", [](sd_bus_message *t) { return sd_bus_message_append(t, "ii", 0, -1); },
                [done](sd_bus_message *t) {
                    const char *text = nullptr;
                    if (t && sd_bus_message_read_basic(t, 's', &text) > 0 && text) done(text);
                });
        });
    });
}

// Until every reply is in and `more` has nothing to add. False: the deadline, a stop or a lost bus.
bool pump(const BatchPtr &b, const std::function<void()> &more = {}) {
    bool ok = true;
    for (;;) {
        if (more) more();
        if (!b->pending) break;
        const auto left = std::chrono::duration_cast<std::chrono::microseconds>(b->until - Clock::now()).count();
        if (left <= 0 || b->quit->load()) {
            ok = false;
            break;
        }
        const int r = sd_bus_process(b->bus, nullptr);
        if (r < 0) {
            ok = false;
            break;
        }
        if (r == 0) sd_bus_wait(b->bus, uint64_t(std::min<int64_t>(left, 50 * 1000)));  // 50 ms: quit is looked at
    }
    b->over = true;
    return ok;
}

void askDescription(const BatchPtr &b, const Ref &at, std::function<void(std::string)> done) {
    ask(b, at, "org.freedesktop.DBus.Properties", "Get",
        [](sd_bus_message *m) { return sd_bus_message_append(m, "ss", kAccessibleIface, "Description"); },
        [done](sd_bus_message *m) {
            sdbus::Var v;
            if (m) sdbus::readVar(m, v);
            done(std::move(v.s));
        });
}

void askBounds(const BatchPtr &b, const Ref &at, std::function<void(int, int, int, int, bool)> done) {
    ask(b, at, kComponentIface, "GetExtents", [](sd_bus_message *m) { return sd_bus_message_append(m, "u", kCoordWindow); },
        [done](sd_bus_message *m) {
            int32_t x = 0, y = 0, w = 0, h = 0;
            if (m && sd_bus_message_read(m, "(iiii)", &x, &y, &w, &h) > 0 && w >= 0 && h >= 0) done(x, y, w, h, true);
            else done(0, 0, 0, 0, false);
        });
}

// One property at a time, never GetAll: where a control has the interface but not a value (some of Chrome's),
// at-spi2-atk leaves that entry of GetAll's reply half written, and libdbus ends the app for it. A Get is
// answered with an error.
void askValue(const BatchPtr &b, const Ref &at, std::function<void(double, double, double, double)> done) {
    struct Got {
        double v[4] = {};
        bool current = false;
        int waiting = 4;
    };
    static constexpr const char *kProps[4] = {"CurrentValue", "MinimumValue", "MaximumValue", "MinimumIncrement"};
    auto got = std::make_shared<Got>();
    for (int k = 0; k < 4; ++k)
        ask(b, at, "org.freedesktop.DBus.Properties", "Get",
            [k](sd_bus_message *m) { return sd_bus_message_append(m, "ss", kValueIface, kProps[k]); },
            [got, k, done](sd_bus_message *m) {
                sdbus::Var v;
                if (m && sdbus::readVar(m, v) && (v.type == 'd' || v.type == 'i' || v.type == 'u' || v.type == 'x')) {
                    got->v[k] = v.type == 'd' ? v.d : double(v.i);
                    if (k == 0) got->current = true;
                }
                if (--got->waiting == 0 && got->current) done(got->v[0], got->v[1], got->v[2], got->v[3]);
            });
}

struct Seen {
    std::string role, name, label, description, valueText;  // label: what labels it, where it has no name
    State state;
    bool hasBounds = false;
    int x = 0, y = 0, w = 0, h = 0;
    bool hasValue = false;
    double val = 0, valMin = 0, valMax = 0, valStep = 0;
    std::vector<Ref> children;
    std::vector<atspi::Action> actions;
};

// What there is to know of a few objects, asked together.
std::vector<Seen> look(sd_bus *bus, const std::vector<Ref> &at, const std::atomic<bool> &quit, bool actions = false) {
    auto out = std::make_shared<std::vector<Seen>>(at.size());
    const BatchPtr b = newBatch(bus, quit, int(kCallUs / 1000));
    for (size_t i = 0; i < at.size(); ++i) {
        ask(b, at[i], kAccessibleIface, "GetRoleName", {}, [out, i](sd_bus_message *m) {
            const char *s = nullptr;
            if (m && sd_bus_message_read_basic(m, 's', &s) > 0 && s) (*out)[i].role = lowerStr(s);
        });
        ask(b, at[i], kAccessibleIface, "GetState", {}, [out, i](sd_bus_message *m) { if (m) (*out)[i].state = readState(m); });
        ask(b, at[i], kAccessibleIface, "GetChildren", {}, [out, i](sd_bus_message *m) { if (m) (*out)[i].children = readRefs(m); });
        askName(b, at[i], [out, i, b, ref = at[i], actions](std::string s) {
            (*out)[i].name = std::move(s);
            if (actions && (*out)[i].name.empty()) askLabel(b, ref, [out, i](std::string l) { (*out)[i].label = std::move(l); });
        });
        if (actions) ask(b, at[i], kActionIface, "GetActions", {}, [out, i](sd_bus_message *m) { if (m) (*out)[i].actions = readActions(m); });
    }
    pump(b);
    return *out;
}

// ---- the walk ----

struct Node {
    Ref at;
    int parent = -1, depth = 0, waiting = 0, press = -1;
    bool inPage = false;
    bool inBar = false;  // under a menu bar, and read whether it is open or not
    Seen seen;
    std::vector<int> kids;
};

struct Walk {
    // The app's other windows, and what was met already: Chromium lists a menu's window under its
    // parent window and under the app.
    std::unordered_set<std::string> skip;
    std::vector<Node> nodes;
    std::vector<int> queue;
    size_t next = 0;
    int open = 0;
    bool menus = false;  // the menu bar's closed menus too
    int inBar = 0, others = 0;
    bool pageIsApp = false;  // Electron: the outermost page is the app's controls
};

void walkAsk(const BatchPtr &b, const std::shared_ptr<Walk> &w, int i);

void walkAnswered(const BatchPtr &b, const std::shared_ptr<Walk> &w, int i) {
    if (--w->nodes[size_t(i)].waiting > 0) return;
    --w->open;
    const Node &n = w->nodes[size_t(i)];
    // What isn't on screen has nothing on screen under it (not asked of the app and its windows).
    if (n.depth > 1 && !n.inBar && !(n.seen.state.lo & atspi::kVisible)) return;
    const bool page = atspi::isDocument(n.seen.role);
    // VS Code's is an ARIA "application" (embedded) in the page; a page in that is a web view's.
    if (page && !(w->pageIsApp && (n.seen.role == "embedded" || (!n.inPage && n.seen.role == "document web")))) return;
    const bool inPage = page || n.inPage;
    if (n.depth < kMaxDepth) {
        const std::vector<Ref> kids = n.seen.children;
        const int depth = n.depth + 1;
        const bool inBar = w->menus && (n.inBar || n.seen.role == "menu bar");
        for (const Ref &k : kids) {
            if (inBar ? w->inBar >= kMaxMenuNodes : w->others >= kMaxNodes) break;
            if (!w->skip.insert(k.first + k.second).second) continue;
            const int at = int(w->nodes.size());
            Node c;
            c.at = k;
            c.parent = i;
            c.depth = depth;
            c.inBar = inBar;
            c.inPage = inPage;
            ++(inBar ? w->inBar : w->others);
            w->nodes.push_back(std::move(c));
            w->nodes[size_t(i)].kids.push_back(at);
            w->queue.push_back(at);
        }
    }
    const Node &m = w->nodes[size_t(i)];
    if (!atspi::isPressable(m.seen.role) && !(m.inBar && m.seen.role == "menu")) return;
    // A page's menu that can scroll calls its rows hidden, drawn or not: they show if it does.
    const bool ofShownMenu = m.inPage && atspi::isMenuItem(m.seen.role) && m.parent >= 0 && w->nodes[size_t(m.parent)].seen.role == "menu" &&
                             (w->nodes[size_t(m.parent)].seen.state.lo & atspi::kShowing);
    const bool shown = (m.seen.state.lo & atspi::kSensitive) && ((m.seen.state.lo & atspi::kShowing) || ofShownMenu);
    if (!shown && !m.inBar) return;
    ask(b, m.at, kActionIface, "GetActions", {}, [w, i](sd_bus_message *reply) {
        if (!reply) return;
        Node &me = w->nodes[size_t(i)];
        me.seen.actions = readActions(reply);
        me.press = atspi::pressIndex(me.seen.actions);
    });
    if (m.seen.name.empty()) askLabel(b, m.at, [w, i](std::string s) { w->nodes[size_t(i)].seen.label = std::move(s); });
    if (!m.inBar && !atspi::isPasswordRole(m.seen.role)) {
        askDescription(b, m.at, [w, i](std::string s) { w->nodes[size_t(i)].seen.description = std::move(s); });
        askBounds(b, m.at, [w, i](int x, int y, int bw, int bh, bool ok) {
            if (!ok) return;
            Seen &s = w->nodes[size_t(i)].seen;
            s.hasBounds = true;
            s.x = x, s.y = y, s.w = bw, s.h = bh;
        });
        if (atspi::isValueRole(m.seen.role)) {
            askValue(b, m.at, [w, i](double cur, double mn, double mx, double step) {
                Seen &s = w->nodes[size_t(i)].seen;
                s.hasValue = true;
                s.val = cur, s.valMin = mn, s.valMax = mx, s.valStep = step;
            });
        }
        // Short text preview for non-password controls only (never pages/documents).
        if (!m.inPage && !atspi::isMenuItem(m.seen.role) && m.seen.role == "combo box") {
            ask(b, m.at, "org.a11y.atspi.Text", "GetText",
                [](sd_bus_message *t) { return sd_bus_message_append(t, "ii", 0, kMaxValueTextLen); },
                [w, i](sd_bus_message *t) {
                    const char *text = nullptr;
                    if (t && sd_bus_message_read_basic(t, 's', &text) > 0 && text && *text)
                        w->nodes[size_t(i)].seen.valueText = text;
                });
        }
    }
}

void walkAsk(const BatchPtr &b, const std::shared_ptr<Walk> &w, int i) {
    const Ref at = w->nodes[size_t(i)].at;
    w->nodes[size_t(i)].waiting = 4;
    ++w->open;
    ask(b, at, kAccessibleIface, "GetRoleName", {}, [b, w, i](sd_bus_message *m) {
        const char *s = nullptr;
        if (m && sd_bus_message_read_basic(m, 's', &s) > 0 && s) w->nodes[size_t(i)].seen.role = lowerStr(s);
        walkAnswered(b, w, i);
    });
    ask(b, at, kAccessibleIface, "GetState", {}, [b, w, i](sd_bus_message *m) {
        if (m) w->nodes[size_t(i)].seen.state = readState(m);
        walkAnswered(b, w, i);
    });
    ask(b, at, kAccessibleIface, "GetChildren", {}, [b, w, i](sd_bus_message *m) {
        if (m) w->nodes[size_t(i)].seen.children = readRefs(m);
        walkAnswered(b, w, i);
    });
    askName(b, at, [b, w, i](std::string s) {
        w->nodes[size_t(i)].seen.name = std::move(s);
        walkAnswered(b, w, i);
    });
}

// What a walk saw: the controls, and everything there was (to tell what is new after a press).
struct Shot {
    std::vector<AtspiItem> items;
    std::vector<AtspiMenuNode> menuBar;
    std::unordered_map<std::string, std::string> all;  // bus + path -> role
};

// What stays the same for every look at a window.
struct Place {
    Ref app;
    std::unordered_set<std::string> others;  // the app's other windows, when it was read
    bool pageIsApp = false;
    Shot last;                               // what it showed, by the last read
};

// The app's windows but `place.others`; only what isn't in `before`, if given. `menus`: with what is
// in the menu bar's closed menus.
Shot shoot(sd_bus *bus, const Place &place, const std::atomic<bool> &quit,
           const Shot *before = nullptr, bool menus = false) {
    auto w = std::make_shared<Walk>();
    w->menus = menus;
    w->skip = place.others;
    w->pageIsApp = place.pageIsApp;
    Node root;
    root.at = place.app;
    w->nodes.push_back(std::move(root));
    w->queue.push_back(0);
    const BatchPtr b = newBatch(bus, quit, kWalkMs);
    pump(b, [&] {
        while (w->next < w->queue.size() && w->open < kInFlight) walkAsk(b, w, w->queue[w->next++]);
    });

    // In the tree's order, each with the nearest name around it.
    Shot out;
    std::vector<AtspiItem> &items = out.items;
    const auto itemOf = [&](const Node &n) {
        AtspiItem it;
        it.bus = n.at.first;
        it.path = n.at.second;
        it.name = n.seen.name;
        it.role = n.seen.role;
        if (n.press >= 0) it.shortcut = atspi::keysText(n.seen.actions[size_t(n.press)].keys);
        it.label = it.name.empty() ? n.seen.label
                   : atspi::isMenuItem(it.role) || it.name.back() == ')' ? atspi::splitName(it.name, it.shortcut)
                                                                         : it.name;
        it.popup = (n.seen.state.hi & atspi::kHasPopup) || it.role == "combo box";
        if (!atspi::isPasswordRole(it.role)) {
            it.description = n.seen.description;
            it.valueText = n.seen.valueText;
            if (it.valueText.size() > size_t(kMaxValueTextLen)) it.valueText.resize(size_t(kMaxValueTextLen));
            it.hasBounds = n.seen.hasBounds;
            it.x = n.seen.x, it.y = n.seen.y, it.w = n.seen.w, it.h = n.seen.h;
            it.hasValue = n.seen.hasValue;
            it.val = n.seen.val, it.valMin = n.seen.valMin, it.valMax = n.seen.valMax, it.valStep = n.seen.valStep;
        }
        const uint32_t st = n.seen.state.lo;
        it.enabled = (st & atspi::kSensitive) != 0;
        it.checked = (st & atspi::kChecked) != 0;
        it.selected = (st & atspi::kSelected) != 0;
        it.expanded = (st & atspi::kExpanded) != 0;
        it.pressed = (st & atspi::kPressed) != 0;
        it.editable = (st & atspi::kEditable) != 0;
        it.focused = (st & atspi::kFocused) != 0;
        for (const atspi::Action &a : n.seen.actions)
            if (!a.name.empty()) it.actions.push_back(a.name);
        return it;
    };
    // A closed menu of the menu bar, all the way down.
    const std::function<bool(int, AtspiMenuNode &)> barNode = [&](int i, AtspiMenuNode &m) {
        const Node &n = w->nodes[size_t(i)];
        m.item = itemOf(n);
        m.separator = n.seen.role == "separator";
        if (m.separator) return true;
        m.enabled = (n.seen.state.lo & atspi::kSensitive) != 0;
        if (n.seen.role == "check menu item" || n.seen.role == "radio menu item") m.toggle = (n.seen.state.lo & atspi::kChecked) ? 1 : 0;
        // Qt puts a menu object between the item and what is in it.
        const std::function<void(int)> into = [&](int at) {
            for (int k : w->nodes[size_t(at)].kids) {
                if (const Node &c = w->nodes[size_t(k)]; c.seen.name.empty() && c.seen.role != "separator" && c.seen.label.empty()) {
                    into(k);
                    continue;
                }
                AtspiMenuNode kid;
                if (barNode(k, kid)) m.items.push_back(std::move(kid));
            }
        };
        into(i);
        if (n.seen.role == "menu" && m.items.empty()) m.enabled = false;  // nothing to press, nothing in it
        return !m.item.label.empty() && (n.press >= 0 || !m.items.empty() || n.seen.role == "menu");
    };
    const std::function<void(int, const std::string &)> collect = [&](int i, const std::string &within) {
        const Node &n = w->nodes[size_t(i)];
        if (n.inBar) {
            AtspiMenuNode m;
            if (barNode(i, m) && !m.items.empty()) {
                out.menuBar.push_back(std::move(m));
                return;
            }
            if (!(n.seen.state.lo & atspi::kShowing)) return;
        }
        const std::string &name = n.seen.name, ref = n.at.first + n.at.second;
        const bool fresh = !before || !before->all.count(ref);
        if (n.depth < 2 || (n.seen.state.lo & atspi::kVisible))
            if (fresh) out.all.emplace(ref, n.seen.role);
        if (fresh && n.press >= 0 && !(name.empty() && n.seen.label.empty()) && int(items.size()) < kMaxItems) {
            AtspiItem it = itemOf(n);
            it.title = n.inBar;
            // GTK4 says it on a wrapper of the same name around the button.
            for (int up = n.parent, k = 0; !it.popup && up > 0 && k < 3; up = w->nodes[size_t(up)].parent, ++k) {
                const Seen &o = w->nodes[size_t(up)].seen;
                if (!o.name.empty() && o.name != name) break;
                it.popup = o.name == name && (o.state.hi & atspi::kHasPopup);
            }
            if (within != name) it.within = within;
            items.push_back(std::move(it));
        }
        // A page is named as the window is: that tells nothing apart.
        const std::string &inner = n.depth < 2 || name.empty() || atspi::isDocument(n.seen.role) ? within : name;
        for (int k : n.kids) collect(k, inner);
    };
    collect(0, {});

    // The same words still: numbered, never dropped (each does something else).
    std::unordered_map<std::string, int> total, at;
    const auto words = [](const AtspiItem &it) { return it.role + '\n' + it.label + '\n' + it.within; };
    for (const AtspiItem &it : items) ++total[words(it)];
    for (AtspiItem &it : items) {
        const std::string k = words(it);
        if (total[k] < 2) continue;
        const std::string nth = "#" + std::to_string(++at[k]);
        it.within = it.within.empty() ? nth : it.within + " " + nth;
    }
    return out;
}

// ---- finding the window ----

std::vector<Ref> childrenOf(sd_bus *bus, const Ref &at) {
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    std::vector<Ref> out;
    if (sd_bus_call_method(bus, at.first.c_str(), at.second.c_str(), kAccessibleIface, "GetChildren", &err, &reply, "") >= 0) {
        out = readRefs(reply);
        sd_bus_message_unref(reply);
    }
    sd_bus_error_free(&err);
    return out;
}

void wake(sd_bus *bus, const Ref &at) {
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_call_method(bus, at.first.c_str(), at.second.c_str(), kAccessibleIface, "GetAttributes", &err, nullptr, "");
    sd_bus_error_free(&err);
}

// The app's window with this title. Two with the same (two New Tabs): the active one, else none, as
// a press would go to the wrong window half the time.
int frameOf(const std::vector<Seen> &frames, const std::string &title, bool &ambiguous) {
    std::vector<int> match;
    for (size_t i = 0; i < frames.size(); ++i)
        if (!title.empty() && frames[i].name == title) match.push_back(int(i));
    if (match.empty())
        for (size_t i = 0; i < frames.size(); ++i) match.push_back(int(i));
    if (match.size() == 1) return match[0];
    int active = -1, n = 0;
    for (int i : match)
        if (frames[size_t(i)].state.lo & atspi::kActive) active = i, ++n;
    if (n == 1) return active;
    ambiguous = !match.empty();
    return -1;
}

AtspiTree fetchTree(sd_bus *bus, uint32_t pid, const std::string &title, bool mayWake, bool browser, const std::atomic<bool> &quit, Place &place) {
    place = {};
    AtspiTree out;
    out.pid = pid;
    if (!bus || pid == 0) return out;
    Ref app;
    for (const Ref &a : childrenOf(bus, {kRegistryBus, kRegistryPath})) {
        if (quit.load()) return out;
        if (pidOfBus(bus, a.first) == pid) {
            app = a;
            break;
        }
    }
    if (app.first.empty()) return out;
    out.available = true;

    const std::vector<Ref> frames = childrenOf(bus, app);
    const std::vector<Seen> seen = look(bus, frames, quit);
    const int at = frameOf(seen, title, out.ambiguous);
    if (at < 0) return out;
    const Ref frame = frames[size_t(at)];

    bool woken = false;
    if (seen[size_t(at)].children.empty() || !browser) {
        sdbus::Var toolkit;
        sdbus::get(bus, app.first.c_str(), app.second.c_str(), "org.a11y.atspi.Application", "ToolkitName", toolkit);
        place.pageIsApp = !browser && toolkit.s == "Chromium";
        if (toolkit.s == "Chromium" && seen[size_t(at)].children.empty()) {
            if (!mayWake) {
                out.asleep = true;
                return out;
            }
            wake(bus, frame);
            const auto until = Clock::now() + std::chrono::milliseconds(kWakeMs);
            while (!woken && !quit.load() && Clock::now() < until) {
                usleep(60 * 1000);
                woken = !childrenOf(bus, frame).empty();
            }
        }
    }
    place.app = app;
    for (const Ref &f : frames)
        if (f != frame) place.others.insert(f.first + f.second);
    place.last = shoot(bus, place, quit, nullptr, true);
    // Electron's window has its frame's buttons, without the page that is the app, until it is woken.
    const size_t bare = place.last.items.size();
    bool page = false;
    if (place.pageIsApp) {
        page = woken || std::none_of(place.last.all.begin(), place.last.all.end(), [](const auto &e) { return e.second == "document web"; });
        if (page && !mayWake) out.asleep = true, page = false;
        if (page) wake(bus, frame), woken = true;
    }
    // Just built, it may still have been filling in: until two reads agree on how much there is (and, of
    // a page, that there is something).
    const auto until = Clock::now() + std::chrono::milliseconds(page ? 2 * kWakeMs : 1500);
    while (woken && !quit.load() && Clock::now() < until) {
        usleep(200 * 1000);
        Shot again = shoot(bus, place, quit, nullptr, true);
        const bool same = again.items.size() == place.last.items.size() && (!page || again.items.size() > bare);
        place.last = std::move(again);
        if (same) break;
    }
    out.items = place.last.items;
    out.menuBar = place.last.menuBar;
    return out;
}

// Presses it if it is still what the list said. Returns why not.
std::string press(sd_bus *bus, const AtspiItem &it, const std::atomic<bool> &quit) {
    if (!bus) return "no accessibility bus";
    const Seen now = look(bus, {{it.bus, it.path}}, quit, true)[0];
    if (now.role != it.role || now.name != it.name || (now.name.empty() && now.label != it.label)) return "it changed since it was listed";
    if (!(now.state.lo & atspi::kSensitive)) return "it is disabled";
    const int index = atspi::pressIndex(now.actions);
    if (index < 0) return "it has no press action";
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    std::string why;
    int did = 0;
    if (sd_bus_call_method(bus, it.bus.c_str(), it.path.c_str(), kActionIface, "DoAction", &err, &reply, "i", index) < 0)
        why = sdbus::errorText(&err);
    else if (sd_bus_message_read_basic(reply, 'b', &did) < 0 || !did)
        why = "the app refused";
    sd_bus_message_unref(reply);
    sd_bus_error_free(&err);
    return why;
}

bool hasDialog(const Shot &s) {
    return std::any_of(s.all.begin(), s.all.end(), [](const auto &e) { return atspi::isDialog(e.second); });
}

bool hasMenu(const Shot &s) {
    return std::any_of(s.items.begin(), s.items.end(), [](const AtspiItem &it) { return atspi::isMenuItem(it.role); });
}

// The menu its press opens. One that is still open from before is only listed again.
AtspiLevel openMenu(sd_bus *bus, Place &place, const AtspiItem &it, const AtspiLevel *had, const std::atomic<bool> &quit, std::string &why) {
    AtspiLevel out;
    out.opener = it.key();
    const Shot before = shoot(bus, place, quit);
    if (had && had->state == AtspiLevel::Menu && !had->items.empty() && before.all.count(had->items[0].bus + had->items[0].path)) return *had;
    why = press(bus, it, quit);
    out.state = AtspiLevel::Nothing;
    if (!why.empty()) return out;
    size_t count = 0;
    Clock::time_point since;
    for (const auto until = Clock::now() + std::chrono::milliseconds(kOpenMs); !quit.load() && Clock::now() < until;) {
        usleep(60 * 1000);
        Shot now = shoot(bus, place, quit, &before);
        if (now.items.empty()) {
            if (!now.all.empty()) out.state = AtspiLevel::Unreadable;  // so far
            continue;
        }
        // Until two looks agree: it may still be filling in. A page's comes in pieces, some frames apart.
        if (now.items.size() != count) since = Clock::now();
        const bool settled = now.items.size() == count && Clock::now() - since >= std::chrono::milliseconds(place.pageIsApp ? 300 : 0);
        count = now.items.size();
        out.state = AtspiLevel::Menu;
        out.items = std::move(now.items);
        if (settled) break;
    }
    // "Copy, in Find and edit" under Find and edit says it twice.
    for (AtspiItem &i : out.items)
        if (i.within == it.label) i.within.clear();
    return out;
}

// What a press brought up, against what the window showed when it was listed.
AtspiOutcome outcomeOf(sd_bus *bus, const Place &place, const AtspiItem &it, const std::atomic<bool> &quit) {
    AtspiOutcome out;
    out.role = it.role;
    out.label = it.label;
    for (const int ms : {120, 300}) {
        usleep(useconds_t(ms) * 1000);
        if (quit.load()) break;
        const Shot now = shoot(bus, place, quit, &place.last);
        if (hasDialog(now)) out.kind = AtspiOutcome::Dialog;
        else if (hasMenu(now)) out.kind = AtspiOutcome::Menu;
        if (out.kind != AtspiOutcome::None) break;
    }
    return out;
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

void AtspiReader::post(Cmd c) {
    {
        std::lock_guard lock(mu_);
        cmds_.push_back(std::move(c));
    }
    const uint64_t one = 1;
    (void)!write(wake_, &one, sizeof one);
}

void AtspiReader::target(uint32_t pid, const std::string &windowTitle) {
    Cmd c;
    c.kind = Cmd::Target;
    c.pid = pid;
    c.title = windowTitle;
    post(std::move(c));
}

void AtspiReader::refresh(bool mayWake, bool browser) {
    Cmd c;
    c.kind = Cmd::Refresh;
    c.mayWake = mayWake;
    c.browser = browser;
    post(std::move(c));
}

void AtspiReader::activate(const AtspiItem &item) {
    Cmd c;
    c.kind = Cmd::Activate;
    c.item = item;
    post(std::move(c));
}

void AtspiReader::open(const AtspiItem &item) {
    Cmd c;
    c.kind = Cmd::Open;
    c.item = item;
    post(std::move(c));
}

void AtspiReader::forget() {
    Cmd c;
    c.kind = Cmd::Forget;
    post(std::move(c));
}

std::string AtspiReader::takeError() {
    std::lock_guard lock(mu_);
    return std::exchange(error_, {});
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
    // Opened at the start, though nothing is read yet: it turns accessibility on for the session, and
    // toolkits look at that only as an app starts.
    sd_bus *bus = openA11yBus();
    uint32_t curPid = 0;
    std::string curTitle;
    AtspiTree cur;
    Place place;

    auto publish = [&] {
        const AtspiTree &t = cur;
        {
            std::lock_guard lock(mu_);
            if (shared_ == t) return;
            shared_ = t, changed_ = true;
        }
        poke();
    };
    auto ready = [&] {
        if (bus && sd_bus_is_open(bus) <= 0) sd_bus_unref(bus), bus = nullptr;  // the bus went away (a restart)
        if (!bus) bus = openA11yBus();
        return bus != nullptr;
    };

    auto failed = [&](const AtspiItem &it, const std::string &why) {
        {
            std::lock_guard lock(mu_);
            error_ = "\"" + it.label + "\": " + why;
        }
        poke();
    };

    while (!quit_) {
        std::vector<Cmd> cmds;
        {
            std::lock_guard lock(mu_);
            cmds.swap(cmds_);
        }
        bool read = false, mayWake = false, browser = true;
        for (const Cmd &cmd : cmds) {
            switch (cmd.kind) {
            case Cmd::Target:
                if (cmd.pid != curPid || cmd.title != curTitle) {
                    // Another window: what was read is no longer its. Nothing is asked of the app yet.
                    curPid = cmd.pid;
                    curTitle = cmd.title;
                    cur = {};
                    place = {};
                    publish();
                    read = false;
                }
                break;
            case Cmd::Refresh:
                read = true;
                mayWake = cmd.mayWake;
                browser = cmd.browser;
                break;
            case Cmd::Activate: {
                const std::string why = press(ready() ? bus : nullptr, cmd.item, quit_);
                cur.levels.clear();  // an item pressed closes its menu
                if (!why.empty()) failed(cmd.item, why);
                else if (!place.last.all.empty() && !atspi::isMenuItem(cmd.item.role)) cur.outcome = outcomeOf(bus, place, cmd.item, quit_);
                publish();
                break;
            }
            case Cmd::Open: {
                const std::string key = cmd.item.key();
                if (!ready() || place.app.first.empty()) break;
                AtspiLevel had;
                if (const AtspiLevel *l = cur.level(key)) had = *l;
                else {
                    cur.levels.push_back({AtspiLevel::Opening, key, {}});
                    publish();
                }
                std::string why;
                AtspiLevel now = openMenu(bus, place, cmd.item, had.opener.empty() ? nullptr : &had, quit_, why);
                if (!why.empty()) failed(cmd.item, why);
                for (AtspiLevel &l : cur.levels)
                    if (l.opener == key) l = now;
                publish();
                break;
            }
            case Cmd::Forget:
                cur.levels.clear();
                publish();
                break;
            }
        }
        if (read && curPid) {
            if (cur.pid != curPid) {
                cur.pid = curPid;
                cur.reading = true;
                publish();
            }
            AtspiTree t = fetchTree(ready() ? bus : nullptr, curPid, curTitle, mayWake, browser, quit_, place);
            t.levels = std::move(cur.levels);
            t.outcome = cur.outcome;
            cur = std::move(t);
            publish();
        }

        // Signals and late replies are taken off the bus's queue between reads.
        pollfd p[2] = {{wake_, POLLIN, 0}, {bus ? sd_bus_get_fd(bus) : -1, POLLIN, 0}};
        while (poll(p, 2, -1) < 0 && errno == EINTR) {}
        if (p[0].revents & POLLIN) {
            uint64_t n = 0;
            (void)!::read(wake_, &n, sizeof n);
        }
        if (p[1].revents) {
            int r = 0;
            while ((r = sd_bus_process(bus, nullptr)) > 0) {}
            if (r < 0) sd_bus_unref(bus), bus = nullptr;
        }
    }

    if (bus) sd_bus_flush_close_unref(bus);
}

}  // namespace stillwater::svc
