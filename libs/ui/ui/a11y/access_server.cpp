#include "ui/a11y/access_server.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <poll.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace stillwater::ui {

using kit::AccessNode;
using kit::Role;

namespace {

constexpr const char *kRoot = "/org/a11y/atspi/accessible/root";
constexpr const char *kPrefix = "/org/a11y/atspi/accessible/";
constexpr const char *kNull = "/org/a11y/atspi/null";
constexpr const char *kCache = "/org/a11y/atspi/cache";
constexpr const char *kRegistry = "org.a11y.atspi.Registry";
constexpr int kWindow = 1;  // the window's number; its nodes' start after it

constexpr int64_t kHoldMs = 700;       // a question waits this long for the first nodes
constexpr int64_t kStaleOkMs = 3'000;  // no frame came (a window nobody sees): answered with what there is
constexpr size_t kHeldMost = 64;
constexpr size_t kTextMost = 256 * 1024;

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ── AT-SPI's numbers (atspi-constants.h) ──
enum : uint32_t {
    RCheckBox = 7, RCheckItem = 8, RDialog = 16, RFrame = 23, RImage = 27, RLabel = 29, RList = 31, RListItem = 32, RMenu = 33,
    RMenuItem = 35, RPageTab = 37, RPageTabList = 38, RPanel = 39, RPassword = 40, RProgress = 42, RButton = 43, RRadio = 44,
    RScrollBar = 48, RSlider = 51, RStatusBar = 54, RTerminal = 60, RToggle = 62, RToolBar = 63, RTree = 65, RApplication = 75,
    REntry = 79, RHeading = 83, RLink = 88, RTreeItem = 91,
};
enum : int {
    SActive = 1, SChecked = 4, SEditable = 7, SEnabled = 8, SExpandable = 9, SExpanded = 10, SFocusable = 11, SFocused = 12,
    SHorizontal = 14, SModal = 16, SMultiLine = 17, SPressed = 20, SSelectable = 22, SSelected = 23, SSensitive = 24, SShowing = 25,
    SSingleLine = 26, SVertical = 29, SVisible = 30, SSelectableText = 38, SCheckable = 41, SHasPopup = 42,
};
struct StateName {
    int bit;
    const char *name;
};
constexpr StateName kStateNames[] = {
    {SActive, "active"}, {SChecked, "checked"}, {SEnabled, "enabled"}, {SExpandable, "expandable"}, {SExpanded, "expanded"},
    {SFocused, "focused"}, {SPressed, "pressed"}, {SSelected, "selected"}, {SSensitive, "sensitive"}, {SShowing, "showing"},
};

struct RoleInfo {
    uint32_t number;
    const char *name;
};
RoleInfo roleInfo(Role r) {
    switch (r) {
    case Role::ToolBar: return {RToolBar, "tool bar"};
    case Role::List: return {RList, "list"};
    case Role::Tree: return {RTree, "tree"};
    case Role::TabList: return {RPageTabList, "page tab list"};
    case Role::Menu: return {RMenu, "menu"};
    case Role::Dialog: return {RDialog, "dialog"};
    case Role::Status: return {RStatusBar, "status bar"};
    case Role::Label: return {RLabel, "label"};
    case Role::Heading: return {RHeading, "heading"};
    case Role::Image: return {RImage, "image"};
    case Role::Button: return {RButton, "button"};
    case Role::Toggle: return {RToggle, "toggle button"};
    case Role::CheckBox: return {RCheckBox, "check box"};
    case Role::Radio: return {RRadio, "radio button"};
    case Role::Tab: return {RPageTab, "page tab"};
    case Role::Link: return {RLink, "link"};
    case Role::ListItem: return {RListItem, "list item"};
    case Role::TreeItem: return {RTreeItem, "tree item"};
    case Role::MenuItem: return {RMenuItem, "menu item"};
    case Role::CheckItem: return {RCheckItem, "check menu item"};
    case Role::Slider: return {RSlider, "slider"};
    case Role::ScrollBar: return {RScrollBar, "scroll bar"};
    case Role::Progress: return {RProgress, "progress bar"};
    case Role::Entry: return {REntry, "entry"};
    case Role::Password: return {RPassword, "password text"};
    case Role::Terminal: return {RTerminal, "terminal"};
    case Role::None:
    case Role::Panel: break;
    }
    return {RPanel, "panel"};
}

bool isField(const AccessNode &n) { return n.is.role == Role::Entry || n.is.role == Role::Password; }
bool isGroup(const AccessNode &n) { return n.key.rfind("g:", 0) == 0; }

uint64_t bit(int s) { return uint64_t(1) << s; }

uint64_t statesOf(const AccessNode &n) {
    const uint32_t s = n.is.states;
    uint64_t o = bit(SVisible);
    if (!(s & kit::kAccDisabled)) o |= bit(SEnabled) | bit(SSensitive);
    if (!(s & kit::kAccHidden)) o |= bit(SShowing);
    if (s & kit::kAccCheckable) o |= bit(SCheckable);
    if (s & kit::kAccChecked) o |= bit(SChecked) | (n.is.role == Role::Toggle ? bit(SPressed) : 0);
    if (s & kit::kAccSelectable) o |= bit(SSelectable);
    if (s & kit::kAccSelected) o |= bit(SSelected);
    if (s & kit::kAccExpandable) o |= bit(SExpandable);
    if (s & kit::kAccExpanded) o |= bit(SExpanded);
    if (s & kit::kAccPopup) o |= bit(SHasPopup);
    if (s & kit::kAccFocused) o |= bit(SFocused);
    if (s & kit::kAccFocusable) o |= bit(SFocusable);
    if (isField(n)) {
        o |= bit(SFocusable) | bit(SSelectableText) | bit(s & kit::kAccMultiLine ? SMultiLine : SSingleLine);
        if (!(s & kit::kAccDisabled)) o |= bit(SEditable);
    }
    if (n.is.role == Role::Slider || n.is.role == Role::ScrollBar) o |= bit(n.is.range.vertical ? SVertical : SHorizontal);
    if (n.is.role == Role::Dialog) o |= bit(SModal);
    return o;
}

// ── Text by characters, as AT-SPI counts it ──
size_t chars(const std::string &s) {
    size_t n = 0;
    for (const unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}
size_t byteOf(const std::string &s, long ch) {
    if (ch < 0) return s.size();
    size_t i = 0;
    for (; i < s.size(); ++i)
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80 && ch-- == 0) return i;
    return s.size();
}
int charOf(const std::string &s, size_t byte) { return int(chars(s.substr(0, std::min(byte, s.size())))); }

struct Span {
    int from = 0, to = 0;  // characters
};
enum Grain { GChar, GWord, GSentence, GLine, GParagraph };
Span spanAt(const std::string &s, int at, Grain g) {
    std::vector<uint32_t> u;  // one a character, its first byte is enough to tell spaces and ends
    for (const unsigned char c : s)
        if ((c & 0xC0) != 0x80) u.push_back(c);
    const int n = int(u.size());
    at = std::clamp(at, 0, n);
    if (g == GChar) return {at, std::min(n, at + 1)};
    const auto space = [&](int i) { return u[size_t(i)] == ' ' || u[size_t(i)] == '\t' || u[size_t(i)] == '\n'; };
    // Where a unit starts: units run on to the next one's start.
    const auto starts = [&](int i) {
        if (i <= 0 || i >= n) return true;
        if (g == GWord) return space(i - 1) && !space(i);
        if (g == GSentence) return space(i - 1) && !space(i) && i >= 2 && std::strchr(".!?\n", int(u[size_t(i - 2)])) != nullptr;
        return u[size_t(i - 1)] == '\n';
    };
    int a = at, b = std::min(n, at + 1);
    while (a > 0 && !starts(a)) --a;
    while (b < n && !starts(b)) ++b;
    return {a, std::max(a, b)};
}
std::string cut(const std::string &s, Span r) {
    const size_t a = byteOf(s, r.from), b = byteOf(s, r.to);
    return b > a ? s.substr(a, b - a) : std::string();
}

// What sd-bus takes as a string: UTF-8 whole, no NUL.
std::string clean(const std::string &in, size_t most = 4096) {
    std::string o;
    o.reserve(std::min(in.size(), most));
    for (size_t i = 0; i < in.size() && o.size() < most;) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        const size_t len = c < 0x80 ? 1 : (c >= 0xC2 && c < 0xE0) ? 2 : (c >= 0xE0 && c < 0xF0) ? 3 : (c >= 0xF0 && c < 0xF5) ? 4 : 0;
        bool ok = len > 0 && c != 0 && i + len <= in.size();
        for (size_t k = 1; ok && k < len; ++k) ok = (static_cast<unsigned char>(in[i + k]) & 0xC0) == 0x80;
        if (ok && len == 3) {
            const unsigned char d = static_cast<unsigned char>(in[i + 1]);
            ok = !(c == 0xE0 && d < 0xA0) && !(c == 0xED && d >= 0xA0);
        } else if (ok && len == 4) {
            const unsigned char d = static_cast<unsigned char>(in[i + 1]);
            ok = !(c == 0xF0 && d < 0x90) && !(c == 0xF4 && d >= 0x90);
        }
        if (ok) o.append(in, i, len), i += len;
        else o += c == 0 ? " " : "\xEF\xBF\xBD", ++i;
    }
    return o;
}

}  // namespace

struct AccessServer::Impl {
    // ── Shared with the app's thread ──
    mutable std::mutex mutex;
    std::vector<AccessNode> incoming;
    bool hasIncoming = false;
    struct Window {
        std::string title;
        int w = 0, h = 0;
        bool active = false;
    } windowNext;
    bool windowChanged = false;
    std::vector<Request> requests;
    std::atomic<bool> wanted{false}, quit{false};
    int toApp = -1, toBus = -1;
    std::thread thread;
    std::string app;

    // STILLWATER_A11Y_DEBUG=MS: says on stderr when it is read, and for how long after the last question.
    const char *debug = std::getenv("STILLWATER_A11Y_DEBUG");
    const int64_t awakeMs = debug && std::atoi(debug) > 0 ? std::atoi(debug) : 60'000;

    // ── The thread's own ──
    sd_bus *bus = nullptr;
    std::string self;  // our unique name
    Window win;
    struct Tree {
        std::vector<AccessNode> nodes;
        std::vector<int> ids;                    // of each node
        std::vector<std::vector<int>> children;  // indexes
        std::vector<int> top;                    // the window's
        std::vector<int> place;                  // each node's among its siblings
        std::unordered_map<int, int> at;         // id -> index
    } tree;
    std::unordered_map<std::string, int> idOf;
    int nextId = kWindow + 1;
    bool fresh = false;           // the tree is of the window as it is now
    int64_t staleOkUntil = 0;
    int64_t lastAsked = 0;
    bool listened = false;
    int32_t appId = 0;
    std::string parentName, parentPath;
    struct Held {
        sd_bus_message *m;
        int64_t until;
    };
    std::vector<Held> held;

    static void ring(int fd) {
        const uint64_t one = 1;
        if (fd >= 0) { [[maybe_unused]] const ssize_t n = write(fd, &one, sizeof one); }
    }
    static void hush(int fd) {
        uint64_t v;
        if (fd >= 0) { [[maybe_unused]] const ssize_t n = read(fd, &v, sizeof v); }
    }

    // ── Being asked ──
    void setWanted(bool on) {
        if (wanted.exchange(on) != on) {
            if (on) fresh = false;
            if (debug) std::fprintf(stderr, "a11y: %s\n", on ? "being read" : "no longer read");
            ring(toApp);
        }
    }
    void request(Request r) {
        {
            const std::lock_guard lock(mutex);
            if (requests.size() < 256) requests.push_back(std::move(r));
        }
        ring(toApp);
    }

    // ── References ──
    static std::string pathOf(int id) { return kPrefix + std::to_string(id); }
    int appendRef(sd_bus_message *r, const std::string &path) const {
        return sd_bus_message_append(r, "(so)", path == kNull ? "" : self.c_str(), path.c_str());
    }
    std::string parentPathOf(int index) const {
        const int p = tree.nodes[size_t(index)].parent;
        return pathOf(p < 0 ? kWindow : tree.ids[size_t(p)]);
    }

    // What a call is about.
    struct Target {
        enum Kind { None, App, Window, Node } kind = None;
        int index = -1;
    };
    Target targetOf(const char *path) const {
        if (!std::strcmp(path, kRoot)) return {Target::App, -1};
        if (std::strncmp(path, kPrefix, std::strlen(kPrefix)) != 0) return {};
        char *end = nullptr;
        const long id = std::strtol(path + std::strlen(kPrefix), &end, 10);
        if (!end || *end) return {};
        if (id == kWindow) return {Target::Window, -1};
        const auto it = tree.at.find(int(id));
        return it == tree.at.end() ? Target{} : Target{Target::Node, it->second};
    }
    const AccessNode &node(const Target &t) const { return tree.nodes[size_t(t.index)]; }
    const std::vector<int> &childrenOf(const Target &t) const {
        static const std::vector<int> none;
        return t.kind == Target::Window ? tree.top : t.kind == Target::Node ? tree.children[size_t(t.index)] : none;
    }
    // Under a dialog nothing can be pressed: neither from here.
    bool reachable(int index) const {
        int modal = -1;
        for (size_t k = 0; k < tree.nodes.size(); ++k)
            if (tree.nodes[k].is.role == Role::Dialog && isGroup(tree.nodes[k])) modal = int(k);
        if (modal < 0) return true;
        // What was drawn after the dialog lies over it (its own menus).
        if (index > modal && tree.nodes[size_t(index)].parent < 0) return true;
        for (int k = index; k >= 0; k = tree.nodes[size_t(k)].parent)
            if (k == modal || (k > modal && tree.nodes[size_t(k)].parent < 0)) return true;
        return false;
    }
    bool can(const Target &t) const {
        return t.kind == Target::Node && !(node(t).is.states & kit::kAccDisabled) && !node(t).id.empty() && reachable(t.index);
    }
    std::vector<std::pair<const char *, Request::Kind>> actionsOf(const Target &t) const {
        std::vector<std::pair<const char *, Request::Kind>> o;
        if (t.kind != Target::Node) return o;
        const auto &n = node(t);
        if (n.is.states & kit::kAccPressable) o.push_back({"click", Request::Press});
        if (n.is.actions & kit::kAccOpen) o.push_back({"open", Request::Open});
        if (n.is.actions & kit::kAccMenu) o.push_back({"menu", Request::Menu});
        return o;
    }
    bool ask(const Target &t, Request::Kind kind, float value = 0, std::string text = {}) {
        if (!can(t)) return false;
        request({kind, node(t).key, value, std::move(text)});
        return true;
    }

    std::vector<const char *> interfacesOf(const Target &t) const {
        if (t.kind == Target::App) return {"org.a11y.atspi.Accessible", "org.a11y.atspi.Application"};
        std::vector<const char *> o{"org.a11y.atspi.Accessible", "org.a11y.atspi.Component"};
        if (t.kind != Target::Node) return o;
        const auto &n = node(t);
        if (!actionsOf(t).empty()) o.push_back("org.a11y.atspi.Action");
        if (n.is.range.any()) o.push_back("org.a11y.atspi.Value");
        if (isField(n)) {
            o.push_back("org.a11y.atspi.Text");
            o.push_back("org.a11y.atspi.EditableText");
        }
        return o;
    }

    // ── Properties ──
    // Appends the variant; 0: there is no such property.
    int appendProperty(sd_bus_message *r, const Target &t, const std::string &iface, const std::string &name) const {
        const auto is = [&](const char *i, const char *n) { return iface == i && name == n; };
        const auto str = [&](const std::string &s) { return sd_bus_message_append(r, "v", "s", clean(s).c_str()); };
        const auto num = [&](int32_t v) { return sd_bus_message_append(r, "v", "i", v); };
        const auto real = [&](double v) { return sd_bus_message_append(r, "v", "d", v); };
        constexpr const char *A = "org.a11y.atspi.Accessible", *P = "org.a11y.atspi.Application", *V = "org.a11y.atspi.Value";
        if (iface == A) {
            if (name == "Name") return str(t.kind == Target::App ? app : t.kind == Target::Window ? win.title : node(t).is.name);
            if (name == "Description") return str(t.kind == Target::Node ? node(t).is.description : std::string());
            if (name == "HelpText") return str({});
            if (name == "Locale") return str(locale());
            if (name == "AccessibleId") return str(t.kind == Target::Node ? node(t).id : std::string());
            if (name == "ChildCount") return num(t.kind == Target::App ? 1 : int32_t(childrenOf(t).size()));
            if (name == "version") return sd_bus_message_append(r, "v", "u", uint32_t(1));
            if (name == "Parent") {
                if (t.kind == Target::App) {
                    return sd_bus_message_append(r, "v", "(so)", parentName.c_str(), parentPath.empty() ? kNull : parentPath.c_str());
                }
                return sd_bus_message_append(r, "v", "(so)", self.c_str(),
                                             t.kind == Target::Window ? kRoot : parentPathOf(t.index).c_str());
            }
            return 0;
        }
        if (iface == P && t.kind == Target::App) {
            if (name == "ToolkitName") return str("Stillwater");
            if (name == "Version" || name == "ToolkitVersion") return str("1.0");
            if (name == "AtspiVersion") return str("2.1");
            if (name == "InterfaceVersion") return sd_bus_message_append(r, "v", "u", uint32_t(1));
            if (name == "Id") return num(appId);
            return 0;
        }
        if (is("org.a11y.atspi.Component", "version")) return sd_bus_message_append(r, "v", "u", uint32_t(1));
        if (t.kind != Target::Node) return 0;
        const auto &n = node(t);
        if (is("org.a11y.atspi.Action", "NActions")) return num(int32_t(actionsOf(t).size()));
        if (iface == V && n.is.range.any()) {
            const auto &g = n.is.range;
            if (name == "MinimumValue") return real(g.from);
            if (name == "MaximumValue") return real(g.to);
            if (name == "MinimumIncrement") return real(g.step);
            if (name == "CurrentValue") return real(g.value);
            if (name == "Text") return str(n.is.description);
            return 0;
        }
        if (iface == "org.a11y.atspi.Text" && isField(n)) {
            if (name == "CharacterCount") return num(int32_t(chars(n.is.text)));
            if (name == "CaretOffset") return num(charOf(n.is.text, n.is.caret));
        }
        return 0;
    }
    static std::string locale() {
        for (const char *v : {"LC_ALL", "LC_MESSAGES", "LANG"})
            if (const char *s = std::getenv(v); s && *s) return s;
        return "C";
    }
    static const std::vector<const char *> &propertiesOf(const std::string &iface) {
        static const std::vector<const char *> acc{"Name", "Description", "Parent", "ChildCount", "Locale", "AccessibleId", "HelpText"},
            app{"ToolkitName", "Version", "ToolkitVersion", "AtspiVersion", "InterfaceVersion", "Id"}, act{"NActions"},
            val{"MinimumValue", "MaximumValue", "MinimumIncrement", "CurrentValue", "Text"}, txt{"CharacterCount", "CaretOffset"}, none;
        if (iface == "org.a11y.atspi.Accessible") return acc;
        if (iface == "org.a11y.atspi.Application") return app;
        if (iface == "org.a11y.atspi.Action") return act;
        if (iface == "org.a11y.atspi.Value") return val;
        if (iface == "org.a11y.atspi.Text") return txt;
        return none;
    }

    // ── Calls ──
    static int onCall(sd_bus_message *m, void *self, sd_bus_error *) { return static_cast<Impl *>(self)->call(m, true); }

    static bool looksInside(const Target &t, const char *path, const std::string &iface, const std::string &member) {
        if (t.kind == Target::App || !std::strcmp(path, kCache)) return false;
        if (t.kind != Target::Window) return true;
        return member == "GetChildren" || member == "GetChildAtIndex" || member == "GetAccessibleAtPoint" || member == "GetAll" ||
               (member == "Get" && iface == "org.freedesktop.DBus.Properties");
    }

    int call(sd_bus_message *m, bool mayHold) {
        uint8_t type = 0;
        sd_bus_message_get_type(m, &type);
        if (type != SD_BUS_MESSAGE_METHOD_CALL) return 0;
        const char *path = sd_bus_message_get_path(m), *i = sd_bus_message_get_interface(m), *mem = sd_bus_message_get_member(m);
        if (!path || !mem) return 0;
        const std::string iface = i ? i : "", member = mem;
        if (iface == "org.freedesktop.DBus.Introspectable" || iface == "org.freedesktop.DBus.Peer") return 0;
        Target t = targetOf(path);
        if (looksInside(t, path, iface, member)) {
            // The window's name and parent say nothing about what is in it: whoever goes through all
            // apps for a title wakes nobody.
            bool inside = true;
            if (t.kind == Target::Window && member == "Get") {
                const char *pi = nullptr, *pn = nullptr;
                if (sd_bus_message_read(m, "ss", &pi, &pn) > 0) inside = !std::strcmp(pn, "ChildCount");
                sd_bus_message_rewind(m, 1);
            }
            if (inside) {
                lastAsked = nowMs();
                setWanted(true);
                if (!fresh && mayHold && lastAsked > staleOkUntil && held.size() < kHeldMost) {
                    held.push_back({sd_bus_message_ref(m), lastAsked + kHoldMs});
                    return 1;
                }
            }
        }
        if (iface == "org.a11y.atspi.Cache" || !std::strcmp(path, kCache)) return cacheCall(m, member);
        if (t.kind == Target::None) return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_UNKNOWN_OBJECT, "Not there any more");
        sd_bus_message *r = nullptr;
        if (sd_bus_message_new_method_return(m, &r) < 0) return -ENOMEM;
        int rc = -EOPNOTSUPP;
        if (iface == "org.freedesktop.DBus.Properties") rc = properties(m, r, t, member);
        else if (iface == "org.a11y.atspi.Accessible") rc = accessible(m, r, t, member);
        else if (iface == "org.a11y.atspi.Application" && t.kind == Target::App) rc = application(m, r, member);
        else if (iface == "org.a11y.atspi.Component" && t.kind != Target::App) rc = component(m, r, t, member);
        else if (iface == "org.a11y.atspi.Action") rc = action(m, r, t, member);
        else if (iface == "org.a11y.atspi.Text" && t.kind == Target::Node && isField(node(t))) rc = text(m, r, t, member);
        else if (iface == "org.a11y.atspi.EditableText" && t.kind == Target::Node && isField(node(t))) rc = editable(m, r, t, member);
        if (rc >= 0) sd_bus_send(bus, r, nullptr);
        sd_bus_message_unref(r);
        if (rc == -EOPNOTSUPP) return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_UNKNOWN_METHOD, "No %s here", member.c_str());
        if (rc < 0) return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_INVALID_ARGS, "%s: bad arguments", member.c_str());
        return 1;
    }

    // Clients fill their cache as they go: the tree may not be there yet when this is asked.
    static int cacheCall(sd_bus_message *m, const std::string &member) {
        if (member != "GetItems") return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_UNKNOWN_METHOD, "No %s here", member.c_str());
        sd_bus_message *r = nullptr;
        if (sd_bus_message_new_method_return(m, &r) < 0) return -ENOMEM;
        sd_bus_message_open_container(r, 'a', "((so)(so)(so)iiassusau)");
        sd_bus_message_close_container(r);
        sd_bus_send(sd_bus_message_get_bus(m), r, nullptr);
        sd_bus_message_unref(r);
        return 1;
    }

    int properties(sd_bus_message *m, sd_bus_message *r, const Target &t, const std::string &member) {
        const char *iface = nullptr, *name = nullptr;
        if (member == "Get") {
            if (sd_bus_message_read(m, "ss", &iface, &name) < 0) return -EINVAL;
            const int rc = appendProperty(r, t, iface, name);
            return rc == 0 ? -EINVAL : rc;
        }
        if (member == "GetAll") {
            if (sd_bus_message_read(m, "s", &iface) < 0) return -EINVAL;
            sd_bus_message_open_container(r, 'a', "{sv}");
            for (const char *p : propertiesOf(iface)) {
                // Asked first: an entry can't be taken back.
                sd_bus_message *probe = nullptr;
                sd_bus_message_new_signal(bus, &probe, "/", "a.b", "c");
                const bool has = appendProperty(probe, t, iface, p) > 0;
                sd_bus_message_unref(probe);
                if (!has) continue;
                sd_bus_message_open_container(r, 'e', "sv");
                sd_bus_message_append(r, "s", p);
                appendProperty(r, t, iface, p);
                sd_bus_message_close_container(r);
            }
            return sd_bus_message_close_container(r);
        }
        if (member != "Set") return -EOPNOTSUPP;
        if (sd_bus_message_read(m, "ss", &iface, &name) < 0) return -EINVAL;
        if (t.kind == Target::App && !std::strcmp(name, "Id")) return sd_bus_message_read(m, "v", "i", &appId) < 0 ? -EINVAL : 0;
        if (t.kind == Target::Node && !std::strcmp(iface, "org.a11y.atspi.Value") && !std::strcmp(name, "CurrentValue")) {
            double v = 0;
            if (sd_bus_message_read(m, "v", "d", &v) < 0 || !std::isfinite(v)) return -EINVAL;
            const auto &g = node(t).is.range;
            if (!g.any()) return -EINVAL;
            v = std::clamp(v, double(std::min(g.from, g.to)), double(std::max(g.from, g.to)));
            return ask(t, Request::SetValue, float(v)) ? 0 : -EINVAL;
        }
        return -EINVAL;
    }

    int accessible(sd_bus_message *m, sd_bus_message *r, const Target &t, const std::string &member) {
        const auto &kids = childrenOf(t);
        if (member == "GetChildren") {
            sd_bus_message_open_container(r, 'a', "(so)");
            if (t.kind == Target::App) appendRef(r, pathOf(kWindow));
            for (const int k : kids) appendRef(r, pathOf(tree.ids[size_t(k)]));
            return sd_bus_message_close_container(r);
        }
        if (member == "GetChildAtIndex") {
            int32_t at = 0;
            if (sd_bus_message_read(m, "i", &at) < 0) return -EINVAL;
            if (t.kind == Target::App) return appendRef(r, at == 0 ? pathOf(kWindow) : kNull);
            return appendRef(r, at >= 0 && size_t(at) < kids.size() ? pathOf(tree.ids[size_t(kids[size_t(at)])]) : kNull);
        }
        if (member == "GetIndexInParent")
            return sd_bus_message_append(r, "i", t.kind == Target::App ? -1 : t.kind == Target::Window ? 0 : tree.place[size_t(t.index)]);
        if (member == "GetRelationSet") {
            sd_bus_message_open_container(r, 'a', "(ua(so))");
            return sd_bus_message_close_container(r);
        }
        const RoleInfo role = t.kind == Target::App      ? RoleInfo{RApplication, "application"}
                              : t.kind == Target::Window ? RoleInfo{RFrame, "frame"}
                                                         : roleInfo(node(t).is.role);
        if (member == "GetRole") return sd_bus_message_append(r, "u", role.number);
        if (member == "GetRoleName" || member == "GetLocalizedRoleName") return sd_bus_message_append(r, "s", role.name);
        if (member == "GetState") {
            const uint64_t s = states(t);
            return sd_bus_message_append(r, "au", 2, uint32_t(s), uint32_t(s >> 32));
        }
        if (member == "GetAttributes") {
            sd_bus_message_open_container(r, 'a', "{ss}");
            sd_bus_message_append(r, "{ss}", "toolkit", "Stillwater");
            if (t.kind == Target::Node) {
                const auto &n = node(t);
                if (!n.id.empty()) sd_bus_message_append(r, "{ss}", "id", clean(n.id).c_str());
                if (n.is.of > 0) {
                    sd_bus_message_append(r, "{ss}", "posinset", std::to_string(n.is.pos).c_str());
                    sd_bus_message_append(r, "{ss}", "setsize", std::to_string(n.is.of).c_str());
                }
            }
            return sd_bus_message_close_container(r);
        }
        if (member == "GetApplication") return appendRef(r, kRoot);
        if (member == "GetInterfaces") {
            sd_bus_message_open_container(r, 'a', "s");
            for (const char *i : interfacesOf(t)) sd_bus_message_append(r, "s", i);
            return sd_bus_message_close_container(r);
        }
        return -EOPNOTSUPP;
    }
    uint64_t states(const Target &t) const {
        if (t.kind == Target::App) return 0;
        if (t.kind == Target::Window)
            return bit(SEnabled) | bit(SSensitive) | bit(SVisible) | bit(SShowing) | (win.active ? bit(SActive) : 0);
        return statesOf(node(t));
    }

    int application(sd_bus_message *m, sd_bus_message *r, const std::string &member) {
        if (member == "GetLocale") return sd_bus_message_append(r, "s", locale().c_str());
        if (member == "GetApplicationBusAddress") return sd_bus_message_append(r, "s", "");
        return -EOPNOTSUPP;
    }

    struct Rect {
        float x, y, w, h;
        bool holds(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    };
    // `coords`: 2 is the parent's; a Wayland window doesn't know where it is, so the screen's (0)
    // are the window's (1).
    Rect rectOf(const Target &t, uint32_t coords) const {
        if (t.kind == Target::Window) return {0, 0, float(win.w), float(win.h)};
        const auto &n = node(t);
        Rect r{n.x, n.y, n.w, n.h};
        if (coords == 2 && n.parent >= 0) r.x -= tree.nodes[size_t(n.parent)].x, r.y -= tree.nodes[size_t(n.parent)].y;
        return r;
    }
    int component(sd_bus_message *m, sd_bus_message *r, const Target &t, const std::string &member) {
        int32_t x = 0, y = 0;
        uint32_t coords = 1;
        const auto i = [](float v) { return int32_t(std::lround(v)); };
        if (member == "GetExtents" || member == "GetPosition") {
            if (sd_bus_message_read(m, "u", &coords) < 0) return -EINVAL;
            const Rect e = rectOf(t, coords);
            return member == "GetPosition" ? sd_bus_message_append(r, "ii", i(e.x), i(e.y))
                                           : sd_bus_message_append(r, "(iiii)", i(e.x), i(e.y), i(e.w), i(e.h));
        }
        if (member == "GetSize") {
            const Rect e = rectOf(t, 1);
            return sd_bus_message_append(r, "ii", i(e.w), i(e.h));
        }
        if (member == "Contains") {
            if (sd_bus_message_read(m, "iiu", &x, &y, &coords) < 0) return -EINVAL;
            return sd_bus_message_append(r, "b", int(rectOf(t, coords).holds(float(x), float(y))));
        }
        if (member == "GetAccessibleAtPoint") {
            if (sd_bus_message_read(m, "iiu", &x, &y, &coords) < 0) return -EINVAL;
            int best = -1;
            for (size_t k = 0; k < tree.nodes.size(); ++k) {
                const auto &n = tree.nodes[k];
                if (isGroup(n) || (n.is.states & kit::kAccHidden) || !Rect{n.x, n.y, n.w, n.h}.holds(float(x), float(y))) continue;
                if (best < 0 || n.w * n.h <= tree.nodes[size_t(best)].w * tree.nodes[size_t(best)].h) best = int(k);
            }
            return appendRef(r, best < 0 ? pathOf(kWindow) : pathOf(tree.ids[size_t(best)]));
        }
        if (member == "GetLayer") return sd_bus_message_append(r, "u", t.kind == Target::Window ? 7u : 3u);
        if (member == "GetMDIZOrder") return sd_bus_message_append(r, "n", int16_t(0));
        if (member == "GetAlpha") return sd_bus_message_append(r, "d", 1.0);
        if (member == "GrabFocus")
            return sd_bus_message_append(r, "b", int(t.kind == Target::Node && (isField(node(t)) || (node(t).is.states & kit::kAccFocusable)) && ask(t, Request::Focus)));
        if (member == "ScrollTo" || member == "ScrollToPoint") return sd_bus_message_append(r, "b", int(ask(t, Request::Reveal)));
        if (member == "SetExtents" || member == "SetPosition" || member == "SetSize") return sd_bus_message_append(r, "b", 0);
        return -EOPNOTSUPP;
    }

    int action(sd_bus_message *m, sd_bus_message *r, const Target &t, const std::string &member) {
        const auto acts = actionsOf(t);
        if (member == "GetActions") {
            sd_bus_message_open_container(r, 'a', "(sss)");
            for (const auto &a : acts) sd_bus_message_append(r, "(sss)", a.first, "", "");
            return sd_bus_message_close_container(r);
        }
        int32_t at = 0;
        if (sd_bus_message_read(m, "i", &at) < 0) return -EINVAL;
        const bool there = at >= 0 && size_t(at) < acts.size();
        if (member == "GetName" || member == "GetLocalizedName") return sd_bus_message_append(r, "s", there ? acts[size_t(at)].first : "");
        if (member == "GetDescription" || member == "GetKeyBinding") return sd_bus_message_append(r, "s", "");
        if (member == "DoAction") return sd_bus_message_append(r, "b", int(there && ask(t, acts[size_t(at)].second)));
        return -EOPNOTSUPP;
    }

    int text(sd_bus_message *m, sd_bus_message *r, const Target &t, const std::string &member) {
        const auto &is = node(t).is;
        const std::string s = clean(is.text, kTextMost);
        const int n = int(chars(s));
        int32_t a = 0, b = 0;
        uint32_t u = 0;
        const auto noAttributes = [&] {
            sd_bus_message_open_container(r, 'a', "{ss}");
            return sd_bus_message_close_container(r);
        };
        if (member == "GetText") {
            if (sd_bus_message_read(m, "ii", &a, &b) < 0) return -EINVAL;
            return sd_bus_message_append(r, "s", cut(s, {std::clamp(a, 0, n), b < 0 ? n : std::min(b, n)}).c_str());
        }
        if (member == "GetStringAtOffset" || member == "GetTextAtOffset" || member == "GetTextBeforeOffset" || member == "GetTextAfterOffset") {
            if (sd_bus_message_read(m, "iu", &a, &u) < 0) return -EINVAL;
            // The older calls name boundaries: a character, then a start and an end of each unit.
            const Grain g = member == "GetStringAtOffset" ? Grain(std::min(u, 4u)) : u == 0 ? GChar : u <= 2 ? GWord : u <= 4 ? GSentence : GLine;
            Span at = spanAt(s, a, g);
            if (member == "GetTextBeforeOffset") at = at.from > 0 ? spanAt(s, at.from - 1, g) : Span{0, 0};
            if (member == "GetTextAfterOffset") at = at.to < n ? spanAt(s, at.to, g) : Span{n, n};
            return sd_bus_message_append(r, "sii", cut(s, at).c_str(), at.from, at.to);
        }
        if (member == "GetCharacterAtOffset") {
            if (sd_bus_message_read(m, "i", &a) < 0) return -EINVAL;
            const std::string c = a >= 0 && a < n ? cut(s, {a, a + 1}) : std::string();
            uint32_t cp = c.empty() ? 0 : static_cast<unsigned char>(c[0]);
            if (c.size() > 1) {
                cp &= 0xFFu >> (c.size() + 1);
                for (size_t k = 1; k < c.size(); ++k) cp = cp << 6 | (static_cast<unsigned char>(c[k]) & 0x3F);
            }
            return sd_bus_message_append(r, "i", int32_t(cp));
        }
        if (member == "GetNSelections") return sd_bus_message_append(r, "i", int32_t(is.selTo > is.selFrom));
        if (member == "GetSelection")
            return sd_bus_message_append(r, "ii", charOf(s, is.selFrom), charOf(s, is.selTo));
        if (member == "GetDefaultAttributes" || member == "GetDefaultAttributeSet") return noAttributes();
        if (member == "GetAttributes" || member == "GetAttributeRun") {
            const int rc = noAttributes();
            return rc < 0 ? rc : sd_bus_message_append(r, "ii", 0, n);
        }
        if (member == "GetAttributeValue") return sd_bus_message_append(r, "s", "");
        // Where a character is isn't told: the field is.
        if (member == "GetCharacterExtents" || member == "GetRangeExtents") {
            const Rect e = rectOf(t, 1);
            return sd_bus_message_append(r, "iiii", int32_t(e.x), int32_t(e.y), int32_t(e.w), int32_t(e.h));
        }
        if (member == "GetOffsetAtPoint") return sd_bus_message_append(r, "i", -1);
        if (member == "GetBoundedRanges") {
            sd_bus_message_open_container(r, 'a', "(iisv)");
            return sd_bus_message_close_container(r);
        }
        if (member == "ScrollSubstringTo" || member == "ScrollSubstringToPoint")
            return sd_bus_message_append(r, "b", int(ask(t, Request::Reveal)));
        if (member == "SetCaretOffset" || member == "AddSelection" || member == "RemoveSelection" || member == "SetSelection")
            return sd_bus_message_append(r, "b", 0);
        return -EOPNOTSUPP;
    }

    int editable(sd_bus_message *m, sd_bus_message *r, const Target &t, const std::string &member) {
        const auto &is = node(t).is;
        const char *with = nullptr;
        int32_t a = 0, b = 0;
        std::string s = is.text;
        if (member == "SetTextContents") {
            if (sd_bus_message_read(m, "s", &with) < 0) return -EINVAL;
            s = with;
        } else if (is.role == Role::Password) {
            // What it has isn't known here, so it can only be set whole.
            return member == "CopyText" ? 0 : sd_bus_message_append(r, "b", 0);
        } else if (member == "InsertText") {
            int32_t len = 0;
            if (sd_bus_message_read(m, "isi", &a, &with, &len) < 0) return -EINVAL;
            std::string w = with;
            if (len >= 0 && size_t(len) < w.size()) {
                size_t end = size_t(len);
                while (end > 0 && (static_cast<unsigned char>(w[end]) & 0xC0) == 0x80) --end;
                w.resize(end);
            }
            s.insert(byteOf(s, std::max(0, a)), w);
        } else if (member == "DeleteText") {
            if (sd_bus_message_read(m, "ii", &a, &b) < 0) return -EINVAL;
            const size_t from = byteOf(s, std::max(0, a)), to = byteOf(s, b);
            if (to > from) s.erase(from, to - from);
        } else if (member == "CopyText") {
            return 0;
        } else if (member == "CutText" || member == "PasteText") {
            return sd_bus_message_append(r, "b", 0);
        } else {
            return -EOPNOTSUPP;
        }
        if (s.size() > kTextMost) return -EINVAL;
        return sd_bus_message_append(r, "b", int(ask(t, Request::SetText, 0, std::move(s))));
    }

    // ── Events ──
    template <typename... A>
    void event(const char *iface, const char *member, const std::string &path, const char *type, int d1, int d2, const char *sig, A... value) {
        sd_bus_message *s = nullptr;
        if (sd_bus_message_new_signal(bus, &s, path.c_str(), iface, member) < 0) return;
        sd_bus_message_append(s, "sii", type, int32_t(d1), int32_t(d2));
        sd_bus_message_append(s, "v", sig, value...);
        sd_bus_message_open_container(s, 'a', "{sv}");
        sd_bus_message_close_container(s);
        sd_bus_send(bus, s, nullptr);
        sd_bus_message_unref(s);
    }
    static constexpr const char *kObject = "org.a11y.atspi.Event.Object";

    void windowNow(const Window &next) {
        const bool was = win.active, renamed = win.title != next.title;
        win = next;
        const std::string path = pathOf(kWindow);
        if (renamed) event(kObject, "PropertyChange", path, "accessible-name", 0, 0, "s", clean(win.title).c_str());
        if (was != win.active) {
            event("org.a11y.atspi.Event.Window", win.active ? "Activate" : "Deactivate", path, "", 0, 0, "s", clean(win.title).c_str());
            event(kObject, "StateChanged", path, "active", win.active, 0, "i", int32_t(0));
        }
    }

    void treeNow(std::vector<AccessNode> nodes) {
        Tree next;
        next.nodes = std::move(nodes);
        const size_t n = next.nodes.size();
        next.children.resize(n);
        next.place.resize(n);
        std::unordered_set<std::string> seen;
        for (size_t k = 0; k < n; ++k) {
            AccessNode &a = next.nodes[k];
            while (!seen.insert(a.key).second) a.key += '~';
            const auto [it, fresh_] = idOf.try_emplace(a.key, nextId);
            if (fresh_) ++nextId;
            next.ids.push_back(it->second);
            next.at[it->second] = int(k);
            auto &siblings = a.parent < 0 ? next.top : next.children[size_t(a.parent)];
            next.place[k] = int(siblings.size());
            siblings.push_back(int(k));
        }
        std::erase_if(idOf, [&](const auto &e) { return !next.at.count(e.second); });
        const Tree old = std::move(tree);
        tree = std::move(next);
        fresh = true;

        const auto parentOf = [&](const Tree &t, int index) {
            const int p = t.nodes[size_t(index)].parent;
            return p < 0 ? kWindow : t.ids[size_t(p)];
        };
        const auto moved = [&](const Tree &t, int index, const Tree &other) {
            const auto it = other.at.find(t.ids[size_t(index)]);
            return it == other.at.end() || parentOf(other, it->second) != parentOf(t, index);
        };
        // Gone, last first so that the indexes hold; of a group that went, only the group.
        for (size_t k = old.nodes.size(); k-- > 0;) {
            if (!moved(old, int(k), tree)) continue;
            const int p = parentOf(old, int(k));
            if (p != kWindow && !tree.at.count(p)) continue;
            event(kObject, "ChildrenChanged", pathOf(p), "remove", old.place[k], 0, "(so)", self.c_str(), pathOf(old.ids[k]).c_str());
        }
        for (size_t k = 0; k < tree.nodes.size(); ++k) {
            const AccessNode &a = tree.nodes[k];
            const std::string path = pathOf(tree.ids[k]);
            const bool isNew = moved(tree, int(k), old);
            if (isNew) {
                const int p = parentOf(tree, int(k));
                if (p == kWindow || old.at.count(p))
                    event(kObject, "ChildrenChanged", pathOf(p), "add", tree.place[k], 0, "(so)", self.c_str(), path.c_str());
                if (a.is.states & kit::kAccFocused) event(kObject, "StateChanged", path, "focused", 1, 0, "i", int32_t(0));
                continue;
            }
            const AccessNode &b = old.nodes[size_t(old.at.at(tree.ids[k]))];
            if (a.is == b.is) continue;
            if (a.is.name != b.is.name) event(kObject, "PropertyChange", path, "accessible-name", 0, 0, "s", clean(a.is.name).c_str());
            if (a.is.description != b.is.description)
                event(kObject, "PropertyChange", path, "accessible-description", 0, 0, "s", clean(a.is.description).c_str());
            if (a.is.range.value != b.is.range.value)
                event(kObject, "PropertyChange", path, "accessible-value", 0, 0, "d", double(a.is.range.value));
            const uint64_t sa = statesOf(a), sb = statesOf(b);
            for (const StateName &s : kStateNames)
                if ((sa ^ sb) & bit(s.bit)) event(kObject, "StateChanged", path, s.name, (sa & bit(s.bit)) != 0, 0, "i", int32_t(0));
            if (a.is.text != b.is.text) textEvents(path, clean(b.is.text, kTextMost), clean(a.is.text, kTextMost));
            if (a.is.caret != b.is.caret || a.is.text != b.is.text)
                event(kObject, "TextCaretMoved", path, "", charOf(a.is.text, a.is.caret), 0, "i", int32_t(0));
            if (a.is.selFrom != b.is.selFrom || a.is.selTo != b.is.selTo)
                event(kObject, "TextSelectionChanged", path, "", 0, 0, "i", int32_t(0));
        }
    }
    void textEvents(const std::string &path, const std::string &was, const std::string &is) {
        const auto lead = [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; };
        size_t a = 0;
        while (a < was.size() && a < is.size() && was[a] == is[a]) ++a;
        while (a > 0 && ((a < was.size() && !lead(was[a])) || (a < is.size() && !lead(is[a])))) --a;
        size_t z = 0;
        while (z < was.size() - a && z < is.size() - a && was[was.size() - 1 - z] == is[is.size() - 1 - z]) ++z;
        while (z > 0 && !lead(is[is.size() - z])) --z;
        const std::string gone = was.substr(a, was.size() - a - z), come = is.substr(a, is.size() - a - z);
        const int at = charOf(is, a);
        if (!gone.empty()) event(kObject, "TextChanged", path, "delete", at, int(chars(gone)), "s", gone.c_str());
        if (!come.empty()) event(kObject, "TextChanged", path, "insert", at, int(chars(come)), "s", come.c_str());
    }

    // ── The bus ──
    std::string busAddress() const {
        if (const char *a = std::getenv("AT_SPI_BUS_ADDRESS"); a && *a) return a;
        sd_bus *session = nullptr;
        std::string address;
        if (sd_bus_open_user(&session) < 0) return {};
        sd_bus_message *reply = nullptr;
        const char *a = nullptr;
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(session, &m, "org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress") >= 0 &&
            sd_bus_call(session, m, 2'000'000, nullptr, &reply) >= 0 && sd_bus_message_read(reply, "s", &a) > 0 && a)
            address = a;
        sd_bus_message_unref(m);
        sd_bus_message_unref(reply);
        sd_bus_flush_close_unref(session);
        return address;
    }

    bool connect() {
        const std::string address = busAddress();
        if (address.empty() || quit) return false;
        if (sd_bus_new(&bus) < 0) return false;
        const char *unique = nullptr;
        const bool ok = sd_bus_set_address(bus, address.c_str()) >= 0 && sd_bus_set_bus_client(bus, 1) >= 0 && sd_bus_start(bus) >= 0 &&
                        sd_bus_add_fallback(bus, nullptr, "/org/a11y/atspi", &Impl::onCall, this) >= 0 &&
                        sd_bus_get_unique_name(bus, &unique) >= 0;
        if (!ok) {
            disconnect();
            return false;
        }
        self = unique;
        sd_bus_match_signal(bus, nullptr, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged",
                            [](sd_bus_message *m, void *d, sd_bus_error *) {
                                const char *name = nullptr, *from = nullptr, *to = nullptr;
                                if (sd_bus_message_read(m, "sss", &name, &from, &to) > 0 && !std::strcmp(name, kRegistry)) {
                                    if (*to) static_cast<Impl *>(d)->embed();
                                    else static_cast<Impl *>(d)->listened = false;
                                }
                                return 0;
                            }, this);
        for (const char *member : {"EventListenerRegistered", "EventListenerDeregistered"})
            sd_bus_match_signal(bus, nullptr, kRegistry, "/org/a11y/atspi/registry", kRegistry, member,
                                [](sd_bus_message *, void *d, sd_bus_error *) {
                                    static_cast<Impl *>(d)->askListeners();
                                    return 0;
                                }, this);
        embed();
        return true;
    }
    void disconnect() {
        for (const Held &h : held) sd_bus_message_unref(h.m);
        held.clear();
        if (bus) sd_bus_flush_close_unref(bus);
        bus = nullptr;
        listened = false;
    }
    void embed() {
        sd_bus_call_method_async(bus, nullptr, kRegistry, kRoot, "org.a11y.atspi.Socket", "Embed",
                                 [](sd_bus_message *m, void *d, sd_bus_error *) {
                                     const char *name = nullptr, *path = nullptr;
                                     if (!sd_bus_message_is_method_error(m, nullptr) && sd_bus_message_read(m, "(so)", &name, &path) > 0) {
                                         static_cast<Impl *>(d)->parentName = name;
                                         static_cast<Impl *>(d)->parentPath = path;
                                     }
                                     return 0;
                                 }, this, "(so)", self.c_str(), kRoot);
        askListeners();
    }
    void askListeners() {
        sd_bus_call_method_async(bus, nullptr, kRegistry, "/org/a11y/atspi/registry", kRegistry, "GetRegisteredEvents",
                                 [](sd_bus_message *m, void *d, sd_bus_error *) {
                                     if (sd_bus_message_is_method_error(m, nullptr)) return 0;
                                     bool any = false;
                                     const char *who = nullptr, *what = nullptr;
                                     if (sd_bus_message_enter_container(m, 'a', "(ss)") >= 0)
                                         while (sd_bus_message_read(m, "(ss)", &who, &what) > 0)
                                             any |= !strncasecmp(what, "object:", 7) || !strcasecmp(what, "object") || !*what;
                                     static_cast<Impl *>(d)->listened = any;
                                     return 0;
                                 }, this, "");
    }

    void answerHeld(bool all) {
        if (held.empty()) return;
        const int64_t now = nowMs();
        std::vector<Held> due;
        for (auto it = held.begin(); it != held.end();) {
            if (all || it->until <= now) due.push_back(*it), it = held.erase(it);
            else ++it;
        }
        if (!all && !due.empty()) staleOkUntil = now + kStaleOkMs;
        for (const Held &h : due) {
            sd_bus_message_rewind(h.m, 1);
            call(h.m, false);
            sd_bus_message_unref(h.m);
        }
    }

    void run() {
        int wait = 1'000;
        int64_t retry = 0;
        while (!quit) {
            if (!bus && nowMs() >= retry && !connect()) {
                retry = nowMs() + wait;
                wait = std::min(wait * 2, 120'000);
            }
            if (bus) {
                wait = 1'000;
                int rc;
                while ((rc = sd_bus_process(bus, nullptr)) > 0 && !quit) {}
                if (rc < 0) {
                    disconnect();
                    retry = nowMs() + wait;
                }
            }
            std::vector<AccessNode> nodes;
            Window next;
            bool haveTree = false, haveWindow = false;
            {
                const std::lock_guard lock(mutex);
                if (hasIncoming) nodes.swap(incoming), hasIncoming = false, haveTree = true;
                if (windowChanged) next = windowNext, windowChanged = false, haveWindow = true;
            }
            if (bus) {
                if (haveWindow) windowNow(next);
                if (haveTree) treeNow(std::move(nodes));
                answerHeld(haveTree);
                const int64_t now = nowMs();
                setWanted(listened || (lastAsked && now - lastAsked < awakeMs));
            } else {
                if (haveWindow) win = next;
                setWanted(false);
            }
            int64_t until = nowMs() + 600'000;
            if (!bus) until = retry;
            else {
                for (const Held &h : held) until = std::min(until, h.until);
                if (wanted && !listened) until = std::min(until, lastAsked + awakeMs + 50);
                uint64_t usec = 0;
                if (sd_bus_get_timeout(bus, &usec) >= 0 && usec != UINT64_MAX) until = std::min(until, int64_t(usec / 1000) + 1);
            }
            pollfd fds[2] = {{toBus, POLLIN, 0}, {bus ? sd_bus_get_fd(bus) : -1, 0, 0}};
            if (bus) fds[1].events = short(std::max(0, sd_bus_get_events(bus)));
            poll(fds, 2, int(std::clamp<int64_t>(until - nowMs(), 0, 600'000)));
            if (fds[0].revents) hush(toBus);
        }
        if (bus) event("org.a11y.atspi.Event.Window", "Destroy", pathOf(kWindow), "", 0, 0, "s", clean(win.title).c_str());
        disconnect();
    }
};

AccessServer::AccessServer() : d(std::make_unique<Impl>()) {}
AccessServer::~AccessServer() { stop(); }

void AccessServer::start(const std::string &app) {
    const char *off = std::getenv("NO_AT_BRIDGE");
    if (d->thread.joinable() || (off && *off && std::strcmp(off, "0") != 0)) return;
    d->app = app;
    d->toApp = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    d->toBus = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (d->toApp < 0 || d->toBus < 0) return;
    d->thread = std::thread([this] { d->run(); });
}

void AccessServer::stop() {
    if (d->thread.joinable()) {
        d->quit = true;
        Impl::ring(d->toBus);
        d->thread.join();
    }
    for (int *fd : {&d->toApp, &d->toBus}) {
        if (*fd >= 0) close(*fd);
        *fd = -1;
    }
}

int AccessServer::fd() const { return d->toApp; }
bool AccessServer::wanted() const { return d->wanted; }

std::vector<AccessServer::Request> AccessServer::take() {
    Impl::hush(d->toApp);
    const std::lock_guard lock(d->mutex);
    return std::exchange(d->requests, {});
}

void AccessServer::publish(std::vector<AccessNode> nodes) {
    {
        const std::lock_guard lock(d->mutex);
        d->incoming = std::move(nodes);
        d->hasIncoming = true;
    }
    Impl::ring(d->toBus);
}

void AccessServer::window(const std::string &title, int width, int height, bool active) {
    {
        const std::lock_guard lock(d->mutex);
        auto &w = d->windowNext;
        if (w.title == title && w.w == width && w.h == height && w.active == active) return;
        w = {title, width, height, active};
        d->windowChanged = true;
    }
    Impl::ring(d->toBus);
}

}  // namespace stillwater::ui
