// Settings > Connections > Stillwater network: what Stillwater's own parts and the plugins reach on the internet, through the
// network broker (docs/network.md): switches for each, for each host of one and for a host whoever asks; the connections; and
// their requests, live, while the person records.
//   sn/off/<key>  a switch      sn/open/<who>  its hosts      sn/conn/<id>  a connection's details
#include "app.hpp"
#include "command_link.hpp"
#include "fingerprint_pam.hpp"
#include "net/endpoints.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>

namespace settings {
using namespace kit;
namespace plugins = stillwater::plugins;

namespace {

constexpr float kRow = 64.f, kHostRow = 52.f;

// The command that turns sw0 on or off ("": not installed).
std::string adapterCommand(bool on) {
    std::string tool = systemSetupPath();
#ifdef MYSHELL_DEV_OVERRIDES
    if (const char *t = std::getenv("STILLWATER_SETTINGS_SETUP"); t && *t) tool = t;
#endif
    return tool.empty() ? "" : "sudo " + tool + " sw0 " + (on ? "on" : "off");
}

std::string clockText(double ms) {
    const std::time_t t = std::time_t(ms / 1000);
    std::tm tm{}, now{};
    localtime_r(&t, &tm);
    const std::time_t n = std::time(nullptr);
    localtime_r(&n, &now);
    char b[32];
    std::strftime(b, sizeof b, tm.tm_yday == now.tm_yday && tm.tm_year == now.tm_year ? "%H:%M:%S" : "%e %b, %H:%M", &tm);
    return b;
}

std::string lasted(double ms) {
    const int s = int(std::max(0.0, ms) / 1000);
    if (s < 1) return "under a second";
    if (s < 60) return std::to_string(s) + " s";
    if (s < 3600) return std::to_string(s / 60) + " min " + std::to_string(s % 60) + " s";
    return std::to_string(s / 3600) + " h " + std::to_string(s % 3600 / 60) + " min";
}

const char *endpointGlyph(std::string_view id) {
    if (id == "maps.tiles") return "map";
    if (id == "location.lookup") return "my_location";
    if (id == "timezone.lookup") return "schedule";
    if (id == "packs.download") return "download";
    if (id == "calendar.feeds") return "calendar_month";
    if (id == "media.art") return "album";
    if (id == "media.storyboards") return "movie";
    if (id == "lan.find") return "radar";
    return "public";
}

// An app's card looked for servers of a type on the local network (netd's FIND).
bool isSearch(const std::string &host) { return !host.empty() && host[0] == '_'; }

std::string hostText(const std::string &host, int port) {
    if (isSearch(host)) return "Looked for " + host + " on your network";
    const std::string h = host.find(':') != std::string::npos ? "[" + host + "]" : host;
    return port == 443 ? h : h + ":" + std::to_string(port);
}

// (The broker's words for it are for its log.)
std::string whyText(const std::string &why) {
    if (why == "turned off") return "turned off here";
    if (why == "turned off by the administrator") return "turned off by your administrator";
    if (why == "not on a metered connection") return "the connection is metered";
    if (why == "not on the plugin's list") return "the plugin doesn't list it";
    if (why.rfind("not an address of ", 0) == 0) return "not one of its servers";
    return why.empty() ? "it didn't get through" : why;
}

}  // namespace

std::string App::netWho(const std::string &who) const {
    if (who == "*") return "Everything";
    if (const auto *e = stillwater::net::endpoint(who)) return e->title;
    if (who.rfind("app:", 0) == 0) {
        const auto *p = pkgFind(who.substr(4));
        return p && !p->manifest.name.empty() ? p->manifest.name : who.substr(4);
    }
    return who == "other" ? "Others, together" : who.empty() ? "Unknown" : who;
}

namespace {
// A way out in words: "through wg0", "through the proxy nas.lan:1080".
std::string wayText(const std::string &route) {
    if (route.empty()) return "";
    if (route == "direct") return "directly";
    if (route.rfind("if:", 0) == 0) return "through " + route.substr(3);
    std::string at = route.substr(std::min(route.find("://") + 3, route.size()));
    if (const size_t name = at.rfind('@'); name != std::string::npos) at.erase(0, name + 1);
    return "through the proxy " + at;
}
}  // namespace

void App::netEdit(const std::string &what, const std::string &text) {
    snEditing_ = what, snSent_.clear();
    snEdit_.set(text, stillwater::svc::monoMs());
    snEdit_.all = !text.empty();
    focus(what.empty() ? 0 : 19);
}

void App::netEditSave() {
    const size_t slash = snEditing_.find('/');
    if (slash == std::string::npos || snEdit_.text.empty()) return netEdit("", "");
    snSent_ = (snEditing_.compare(0, slash, "route") == 0 ? "ROUTE " : "REPLACE ") + snEditing_.substr(slash + 1) + " " + snEdit_.text;
    netBroker_.send(snSent_);
    dirty_ = true;
}

// Which way it goes out, not on a metered connection, another server in its place.
void App::netWays(const std::string &who, float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &v = netView_;
    if (!v.ways || who == "other") return;
    if (const auto *e = stillwater::net::endpoint(who); e && !*e->hosts) return;  // it connects to nothing
    const float left = x + 56, right = x + w - 16;
    const bool fixed = readOnly_ || v.locked;
    const auto in = [](const auto &m, const std::string &k) { return m.find(k) != m.end() ? m.at(k) : std::string(); };
    // The field's answer has come: right, it closes; else it says why.
    if (!snSent_.empty() && v.sent == snSent_ && v.refused.empty()) netEdit("", "");
    const auto field = [&](const char *hint, const std::string &help) {
        snEditBox_ = {left, y, right - left - 84, 40};
        searchField(ui_, "sn/edit", snEditBox_, snEdit_, {.placeholder = hint, .focused = focus_ == 19});
        if (focus_ == 19) preedit(snEditBox_, snEdit_, false);
        const PillSpec save{.text = "Save", .variant = PillVariant::Filled, .enabled = !snEdit_.text.empty()};
        pillButton(ui_, "sn/save", right - pillWidth(ui_, save), y + 4, save);
        y += 44;
        const bool no = v.sent == snSent_ && !snSent_.empty() && !v.refused.empty();
        y = lines(ui_, wrap(ui_, no ? "Not kept: " + v.refused : help, type::bodySmall, right - left, 3), left, y + 13, 17, type::bodySmall, no ? P.errorColor : P.colorOnSurfaceVariant) + 4;
    };

    // The way
    const std::string theirs = v.managedRoute.count(who) ? in(v.managedRoute, who) : in(v.managedRoute, "*"), mine = in(v.route, who);
    const bool set = v.managedRoute.count(who) || v.managedRoute.count("*");
    label(ui_, set ? "Goes " + (theirs.empty() ? "directly" : wayText(theirs)) + ", set by your administrator" : "Goes out through", {left, y, right - left, 26}, type::bodyMedium, P.colorOnSurface);
    y += 30;
    if (!set) {
        float px = left;
        const auto pick = [&](const std::string &value, const std::string &name, const std::string &glyphName, bool on, bool there = true) {
            const PillSpec pill{.text = name, .icon = on ? "check" : glyphName, .variant = on ? PillVariant::Filled : PillVariant::Tonal, .compact = true, .enabled = !fixed && (there || on)};
            const float pw = pillWidth(ui_, pill);
            if (px > left && px + pw > right) px = left, y += pillHeight(pill) + 8;
            pillButton(ui_, "sn/way/" + who + "/" + value, px, y, pill);
            px += pw + 8;
        };
        const std::string all = in(v.route, "*");
        const bool others = who != "*" && !all.empty() && all != "direct";
        pick("-", others ? "As everything" : "Any way", "route", mine.empty() || (mine == "direct" && !others));
        if (others) pick("direct", "Directly", "arrow_forward", mine == "direct");
        for (const auto &l : v.links) pick("if:" + l, l, "lan", mine == "if:" + l);
        const bool link = mine.rfind("if:", 0) == 0;
        if (link && std::find(v.links.begin(), v.links.end(), mine.substr(3)) == v.links.end()) pick(mine, mine.substr(3) + " (not there)", "link_off", true, false);
        const bool proxy = !mine.empty() && !link && mine != "direct";
        pick("proxy", proxy ? "Proxy" : "Proxy\u2026", "swap_horiz", proxy);
        y += 32 + 8;
        const std::string note = proxy ? "Through " + mine + ". What is in your own network doesn't go through it."
                                 : link ? "Only by " + mine.substr(3) + ": while it isn't there, nothing gets through." : "";
        if (snEditing_ == "route/" + who) field("socks5h://127.0.0.1:9050", "http://, socks5:// (names are looked up by this computer) or socks5h:// (by the proxy); name:password@ before the address if it wants them.");
        else if (!note.empty()) y = lines(ui_, wrap(ui_, note, type::bodySmall, right - left, 2), left, y + 13, 17, type::bodySmall, P.colorOnSurfaceVariant) + 4;
    }

    // Metered
    {
        const bool by = v.managedUnmetered.count(who) || v.managedUnmetered.count("*"), all = who != "*" && v.unmetered.count("*");
        label(ui_, "Not on metered connections", {left, y + 4, right - left - kSwitchW - 12, 22}, type::bodyMedium, P.colorOnSurface);
        label(ui_, by ? "Set by your administrator" : all ? "Set for everything" : "A phone's hotspot, or one you marked as metered", {left, y + 25, right - left - kSwitchW - 12, 18}, type::bodySmall, P.colorOnSurfaceVariant);
        toggleSwitch(ui_, "sn/metered/" + who, right - kSwitchW, y + (kHostRow - kSwitchH) / 2.f, by || all || v.unmetered.count(who), !fixed && !by && !all, true);
        y += kHostRow;
    }

    // sw0: root's to turn on, so its command is typed below and the person presses Enter.
    if (who == "*" && !v.adapter.empty()) {
        const bool on = v.adapter != "off";
        const PillSpec turn{.text = on ? "Turn off" : "Turn on", .icon = "terminal", .variant = PillVariant::Tonal, .compact = true, .enabled = !readOnly_ && !adapterCommand(!on).empty()};
        const float pw = pillWidth(ui_, turn), lw = right - left - pw - 12;
        label(ui_, "An interface of its own, sw0", {left, y + 4, lw, 22}, type::bodyMedium, P.colorOnSurface);
        label(ui_, v.adapter == "down" ? "On, but not used: " + v.adapterWhy : on ? "On: firewalls and network tools see this traffic by itself" : "Lets firewalls and network tools see this traffic by itself",
              {left, y + 25, lw, 18}, type::bodySmall, v.adapter == "down" ? P.errorColor : P.colorOnSurfaceVariant);
        pillButton(ui_, on ? "sn/sw0/off" : "sn/sw0/on", right - pw, y + (kHostRow - 32) / 2, turn);
        y += kHostRow;
    }

    // Another server
    if (const auto *e = stillwater::net::endpoint(who); e && *e->replace) {
        const bool by = v.managedReplace.count(who);
        const std::string at = by ? in(v.managedReplace, who) : in(v.replace, who);
        const PillSpec other{.text = at.empty() ? "Use another" : "Back to the usual", .variant = PillVariant::Tonal, .compact = true, .enabled = !fixed && !by};
        const float pw = pillWidth(ui_, other), lw = right - left - pw - 12;
        label(ui_, at.empty() ? "Its usual servers" : at, {left, y + 4, lw, 22}, type::bodyMedium, P.colorOnSurface);
        label(ui_, by ? "Set by your administrator" : at.empty() ? e->hosts : "In the place of its usual servers", {left, y + 25, lw, 18}, type::bodySmall, P.colorOnSurfaceVariant);
        pillButton(ui_, "sn/other/" + who, right - pw, y + (kHostRow - 32) / 2, other);
        y += kHostRow;
        if (snEditing_ == "replace/" + who) field(who == "maps.tiles" ? "https://tiles.example.org/{z}/{x}/{y}.png" : "https://", std::string(e->replace) + ". It sees what the usual one would.");
    }
    y += 8;
}

// One switch's row: what may be reached under `key`. `who` opens to its hosts.
void App::netWhoRow(const std::string &who, const std::string &icon, const std::string &what, float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &v = netView_;
    double up = 0, down = 0;
    int refused = 0;
    std::vector<const NetBrokerView::Row *> hosts;
    for (const auto &r : v.usage)
        if (r.who == who) up += r.up, down += r.down, refused += r.refused, hosts.push_back(&r);
    const int by = v.offBy(who);
    const bool open = netOpen_ == who;
    std::string sub = by == 2 ? "Turned off by your administrator" : by == 1 ? "Off" : what;
    if (up + down > 0) sub += (sub.empty() ? "" : " \u00b7 ") + NetUsage::formatBytes(up + down);
    else if (by == 0 && what.empty()) sub = "Nothing in this time";
    if (by == 0 && v.ways) {
        const auto way = [&](const auto &m) { return m.count(who) ? m.at(who) : std::string(); };
        const std::string to = wayText(way(v.managedRoute).empty() ? way(v.route) : way(v.managedRoute));
        if (!to.empty()) sub = who == "*" ? "Goes " + to : sub + (sub.empty() ? "" : " \u00b7 ") + to;
    }
    if (refused > 0 && by == 0) sub += " \u00b7 " + std::to_string(refused) + " didn't get through";
    // Hosts that are off and weren't asked for in this time.
    std::vector<std::string> alsoOff;
    for (const auto &k : v.off)
        if (k.rfind(who + "/", 0) == 0 && std::none_of(hosts.begin(), hosts.end(), [&](const auto *r) { return r->host == k.substr(who.size() + 1); }))
            alsoOff.push_back(k.substr(who.size() + 1));

    const std::string rowId = "sn/open/" + who;
    const Box slot = listRow(ui_, rowId, {x + 4, y + 4, w - 8, 56},
                             {.icon = icon, .text = netWho(who), .supportingText = sub, .trailingWidth = kSwitchW + 40});
    ui_.tip(rowId, open ? "Show less" : who == "*" ? "Show the ways out" : "Show the servers and the way out");
    glyph(ui_, open ? "expand_less" : "expand_more", slot.x + 14, slot.cy(), 20, P.colorOnSurfaceVariant);
    if (who != "*") toggleSwitch(ui_, "sn/off/" + who, slot.right() - kSwitchW, slot.cy() - kSwitchH / 2.f, by == 0, by != 2 && !readOnly_ && !v.locked, true);
    y += kRow;
    if (!open) return;
    netWays(who, x, y, w);
    if (who == "*") return;
    const size_t shown = std::min<size_t>(hosts.size(), 30);
    if (const auto *e = stillwater::net::endpoint(who); e && !*e->hosts) {
        label(ui_, "Only what announces itself, and only while a plugin asks you for an address", {x + 56, y, w - 72, 28}, type::bodySmall, P.colorOnSurfaceVariant);
        y += 36;
    } else if (!shown && alsoOff.empty()) {
        label(ui_, "No server was contacted in this time", {x + 56, y, w - 72, 28}, type::bodySmall, P.colorOnSurfaceVariant);
        y += 36;
    }
    const auto hostRow = [&](const std::string &host, const std::string &text) {
        const std::string key = who + "/" + host;
        const int hostBy = std::max(v.offBy(key), v.offBy("host:" + host));
        const bool everywhere = v.off.count("host:" + host) && !v.off.count(key);
        const float lw = w - 56 - 24 - kSwitchW - 12;
        label(ui_, host.empty() ? "Other servers, together" : host, {x + 56, y + 4, lw, 22}, type::bodyMedium, P.colorOnSurface);
        label(ui_, everywhere ? "Blocked for everything" : text, {x + 56, y + 25, lw, 18}, type::bodySmall, P.colorOnSurfaceVariant);
        if (!host.empty())
            toggleSwitch(ui_, "sn/off/" + key, x + w - 16 - kSwitchW, y + (kHostRow - kSwitchH) / 2.f, by == 0 && hostBy == 0, by == 0 && hostBy != 2 && !everywhere && !readOnly_ && !v.locked, true);
        y += kHostRow;
    };
    for (size_t i = 0; i < shown; ++i) {
        const auto &r = *hosts[i];
        std::string t = r.up + r.down > 0 ? NetUsage::formatBytes(r.down) + " received \u00b7 " + NetUsage::formatBytes(r.up) + " sent" : r.times ? "Nothing moved" : "";
        if (r.times) t += (t.empty() ? "" : " \u00b7 ") + std::to_string(r.times) + (r.times == 1 ? " connection" : " connections");
        if (r.refused) t += (t.empty() ? "" : " \u00b7 ") + std::to_string(r.refused) + " failed: " + whyText(r.why);
        hostRow(r.host, t);
    }
    if (hosts.size() > shown) {
        label(ui_, "and " + std::to_string(hosts.size() - shown) + " more", {x + 56, y, w - 72, 24}, type::bodySmall, P.colorOnSurfaceVariant);
        y += 28;
    }
    for (const auto &h : alsoOff) hostRow(h, "Off");
    y += 4;
}

void App::systemNetworkPage(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &v = netView_;
    const auto paragraph = [&](const std::string &t) { y = lines(ui_, wrap(ui_, t, type::bodyMedium, w - 8, 6), x + 4, y + 2, 20, type::bodyMedium, P.colorOnSurfaceVariant) + 12; };
    const auto divider = [&] { fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, .6f)); };

    section("system_network", "Stillwater network", x, y, w);
    paragraph("Stillwater's own parts and the plugins reach the internet through one service. It sees who asks, which server and how much, "
              "but not what is said. Browsers and other apps don't use it.");
    if (v.state != NetBrokerView::Here) {
        struct {
            const char *title, *sub, *cmd;
        } s = v.state == NetBrokerView::Asking ? decltype(s){"Asking the network service", "", ""}
              : v.state == NetBrokerView::None ? decltype(s){"The network service isn't installed", "Stillwater's parts and plugins connect by themselves, and nothing is logged.", ""}
              : v.state == NetBrokerView::Old  ? decltype(s){"The network service is older than Settings", "It works, but can't be shown here until Stillwater is installed again.", ""}
                                               : decltype(s){"The network service doesn't answer", "Until it does, Stillwater's parts and plugins have no internet.", "sudo systemctl restart stillwater-net.service"};
        const bool cmd = *s.cmd;
        card({x, y, w, cmd ? 92.f : 64.f});
        listRow(ui_, "sn/state", {x + 4, y + 4, w - 8, 56}, {.icon = v.state == NetBrokerView::Asking ? "hourglass_top" : "error", .text = s.title, .supportingText = s.sub, .flags = kNoHover});
        if (cmd) commandLink(ui_, "sn/cmd", x + 48.f, y + 60.f, w - 64.f, s.cmd);
        y += (cmd ? 92 : 64) + 16;
        return;
    }
    {
        const struct {
            std::string value, what;
        } figures[] = {{std::to_string(v.open), v.open == 1 ? "Open connection" : "Open connections"},
                       {NetUsage::formatBytes(v.downToday), "Received today"},
                       {NetUsage::formatBytes(v.upToday), "Sent today"},
                       {std::to_string(v.refusedToday), "Failed today"}};
        card({x, y, w, 80});
        const float cw = (w - 32) / 4;
        for (int i = 0; i < 4; ++i) {
            text(ui_, figures[i].value, x + 20 + cw * float(i), y + 38, type::headlineMedium.px(22).bold(600).tnum(), P.colorOnSurface);
            label(ui_, figures[i].what, {x + 20 + cw * float(i), y + 48, cw - 8, 18}, type::bodySmall, P.colorOnSurfaceVariant);
        }
        y += 80 + 16;
    }
    if (v.managedBroken || v.locked || !v.managed.empty() || !v.managedRoute.empty() || !v.managedReplace.empty() || !v.managedUnmetered.empty()) {
        card({x, y, w, 64});
        listRow(ui_, "sn/managed", {x + 4, y + 4, w - 8, 56},
                {.icon = v.managedBroken ? "error" : "admin_panel_settings", .text = v.managedBroken ? "Your administrator's rules can't be read" : "Some of this is set by your administrator",
                 .supportingText = v.managedBroken ? "Nothing gets through until /etc/stillwater/network.json is mended" : v.locked ? "In /etc/stillwater/network.json; nothing can be changed here" : "In /etc/stillwater/network.json; it can't be changed here", .flags = kNoHover});
        y += 64 + 16;
    }

    const auto rows = [&](float &h, const auto &draw) {
        // (The card's height is known only once its rows are laid out: the frame before's.)
        const float from = y;
        card({x, y, w, std::max(h, kRow)});
        draw();
        if (std::fabs(h - (y - from)) > .5f) h = y - from, ui_.wake();
        y += 16;
    };
    if (v.ways) rows(netCardH_[3], [&] { netWhoRow("*", "alt_route", "Goes out as this computer's other traffic does", x, y, w); });

    // ── Our own parts ──
    const std::vector<Segment> ranges = {{"1", "Today"}, {"7", "7 days"}, {"30", "30 days"}};
    const float segW = segmentedWidth(ui_, ranges), top = y;
    section("sn_services", "System services", x, y, w - segW - 16);
    segmented(ui_, "sn/range", x + w - segW, top - 2, ranges, netRange_, true);
    rows(netCardH_[0], [&] {
        bool first = true;
        for (const auto &e : stillwater::net::kEndpoints) {
            if (!std::exchange(first, false)) divider();
            netWhoRow(e.id, endpointGlyph(e.id), e.purpose, x, y, w);
        }
    });

    // ── Plugins ──: those that may use the network, and those that did.
    section("sn_plugins", "Plugins", x, y, w);
    std::vector<std::string> who;
    const auto add = [&](const std::string &id) {
        if (std::find(who.begin(), who.end(), id) == who.end()) who.push_back(id);
    };
    for (const auto &r : v.usage)
        if (r.who.rfind("app:", 0) == 0 || r.who == "other") add(r.who);
    for (const auto &p : pkgs_)
        if (p.error.empty() && pkgEnabled_.enabled(p.manifest.id) && (pkgEnabled_.granted(p.manifest.id) & (plugins::PermNet | plugins::PermSockets))) add("app:" + p.manifest.id);
    for (const auto &k : v.off)
        if (k.rfind("app:", 0) == 0) add(k.substr(0, k.find('/')));
    if (who.empty()) {
        card({x, y, w, 64});
        listRow(ui_, "sn/noplugins", {x + 4, y + 4, w - 8, 56}, {.icon = "extension", .text = "No plugin uses the internet", .supportingText = "Those that may are listed here", .flags = kNoHover});
        y += 64 + 16;
    } else {
        rows(netCardH_[1], [&] {
            for (size_t i = 0; i < who.size(); ++i) {
                if (i) divider();
                netWhoRow(who[i], who[i] == "other" ? "more_horiz" : "extension", who[i] == "other" || pkgFind(who[i].substr(4)) ? "" : "Not installed any more", x, y, w);
            }
        });
    }

    // ── Blocked ──
    std::vector<std::string> blocked;
    for (const auto *set : {&v.managed, &v.off})
        for (const auto &k : *set)
            if (k.rfind("host:", 0) == 0 && std::find(blocked.begin(), blocked.end(), k) == blocked.end()) blocked.push_back(k);
    if (!blocked.empty()) {
        section("sn_blocked", "Blocked servers", x, y, w);
        card({x, y, w, kRow * float(blocked.size())});
        for (size_t i = 0; i < blocked.size(); ++i) {
            if (i) divider();
            const bool theirs = v.offBy(blocked[i]) == 2;
            const PillSpec pill{.text = "Unblock", .variant = PillVariant::Tonal, .compact = true, .enabled = !readOnly_};
            const float pw = theirs ? 0.f : pillWidth(ui_, pill);
            const Box slot = listRow(ui_, "sn/blockrow/" + blocked[i], {x + 4, y + 4, w - 8, 56},
                                     {.icon = "block", .text = blocked[i].substr(5), .supportingText = theirs ? "Blocked by your administrator" : "For Stillwater's parts and every plugin", .trailingWidth = pw, .flags = kNoHover});
            if (pw > 0) pillButton(ui_, "sn/unblock/" + blocked[i], slot.right() - pw, slot.cy() - pillHeight(pill) / 2, pill);
            y += kRow;
        }
        y += 16;
    }

    // ── Connections ──
    section("sn_connections", "Connections", x, y, w);
    if (v.recent.empty()) {
        card({x, y, w, 64});
        listRow(ui_, "sn/noconn", {x + 4, y + 4, w - 8, 56}, {.icon = "sync_alt", .text = "None yet", .supportingText = "Since the service started, or the log was cleared", .flags = kNoHover});
        y += 64 + 16;
    } else {
        const size_t shown = std::min<size_t>(v.recent.size(), netMore_ ? v.recent.size() : 8);
        rows(netCardH_[2], [&] {
            for (size_t i = 0; i < shown; ++i) {
                const auto &c = v.recent[i];
                if (i) divider();
                const bool open = netConn_ == c.id;
                std::string sub = netWho(c.who) + " \u00b7 " + (c.result == "open" ? "open for " + lasted(std::time(nullptr) * 1000.0 - c.start) : clockText(c.start));
                sub += " \u00b7 " + (c.refused() ? whyText(c.result) : isSearch(c.host) ? std::string("a list for you to pick from") : NetUsage::formatBytes(c.up + c.down));
                if (c.result == "cut") sub += " \u00b7 ended by a switch";
                listRow(ui_, "sn/conn/" + std::to_string(c.id), {x + 4, y + 4, w - 8, 56},
                        {.icon = c.result == "open" ? "sync_alt" : c.refused() ? "block" : c.result == "cut" ? "link_off" : "check", .text = hostText(c.host, c.port), .supportingText = sub,
                         .trailingIcon = open ? "expand_less" : "expand_more"});
                y += kRow;
                if (!open) continue;
                const auto line = [&](const std::string &name, const std::string &value) {
                    label(ui_, name, {x + 56, y, 120, 20}, type::bodySmall, P.colorOnSurfaceVariant);
                    label(ui_, value, {x + 176, y, w - 192, 20}, type::bodySmall, P.colorOnSurface);
                    y += 22;
                };
                if (!c.address.empty()) line("Address", c.address + ", port " + std::to_string(c.port));
                if (!c.via.empty()) line("Went through", c.via);
                line("Started", clockText(c.start));
                if (!c.refused()) {
                    if (c.end > 0) line("Lasted", lasted(c.end - c.start));
                    if (!isSearch(c.host)) line("Received, sent", NetUsage::formatBytes(c.down) + ", " + NetUsage::formatBytes(c.up));
                }
                if (c.who.rfind("app:", 0) == 0 && !c.verified) line("Asked by", "a program that says it is this plugin's; not proven");
                const std::string key = "host:" + c.host;
                if (const int by = v.offBy(key); isSearch(c.host)) {
                } else if (by == 0) {
                    const PillSpec pill{.text = "Block this server", .icon = "block", .variant = PillVariant::Tonal, .compact = true, .enabled = !readOnly_ && !v.locked};
                    pillButton(ui_, "sn/block/" + key, x + 56, y + 4, pill);
                    ui_.tip("sn/block/" + key, "For Stillwater's parts and every plugin");
                    y += pillHeight(pill) + 16;
                } else {
                    y += 8;
                }
            }
        });
        if (v.recent.size() > 8) {
            const PillSpec more{.text = netMore_ ? "Show fewer" : "Show more", .variant = PillVariant::Text, .compact = true};
            pillButton(ui_, "sn/more", x, y - 8, more);
            y += pillHeight(more);
        }
    }

    // ── Requests ──
    section("sn_requests", "Requests", x, y, w);
    paragraph("Record to see each request's full address as it happens. Only while this page is open, and nothing of it is saved. Keys and tokens are "
              "hidden. Streams and apps' own protocols show as connections only.");
    {
        const PillSpec pill{.text = v.recording ? "Stop" : "Record", .icon = v.recording ? "stop" : "fiber_manual_record", .variant = v.recording ? PillVariant::Filled : PillVariant::Tonal, .zoomHover = true};
        pillButton(ui_, "sn/record", x, y, pill);
        if (v.recording) label(ui_, v.requests.empty() ? "Recording: nothing asked for yet" : "Recording", {x + pillWidth(ui_, pill) + 12, y, w - 200, pillHeight(pill)}, type::bodyMedium, P.colorOnSurfaceVariant);
        y += pillHeight(pill) + 12;
    }
    if (!v.requests.empty()) {
        const size_t shown = std::min<size_t>(v.requests.size(), 40);
        card({x, y, w, kHostRow * float(shown) + 8});
        y += 4;
        for (size_t i = 0; i < shown; ++i) {
            const auto &q = v.requests[i];
            if (i) divider();
            const bool bad = !q.error.empty() || q.status >= 400;
            const std::string id = "sn/request/" + std::to_string(i);
            const float mw = 64;
            ui_.hit(id, {x + 8, y, w - 16, kHostRow}, 0, kNoHover);
            ui_.tip(id, q.url);
            label(ui_, q.method, {x + 16, y + 6, mw, 20}, type::bodySmall, P.primary);
            label(ui_, q.url, {x + 16 + mw, y + 5, w - 32 - mw, 22}, type::bodyMedium, P.colorOnSurface);
            std::string sub = netWho(q.who) + " \u00b7 " + (!q.error.empty() ? q.error : q.status ? std::to_string(q.status) : "no answer");
            sub += " \u00b7 " + NetUsage::formatBytes(q.bytes) + " \u00b7 " + std::to_string(int(q.ms)) + " ms \u00b7 " + clockText(q.time);
            label(ui_, sub, {x + 16 + mw, y + 26, w - 32 - mw, 18}, type::bodySmall, bad ? P.errorColor : P.colorOnSurfaceVariant);
            y += kHostRow;
        }
        y += 4 + 16;
    }

    // ── The log ──
    section("sn_log", "Log", x, y, w);
    card({x, y, w, 64});
    const PillSpec clear{.text = netClear_ ? "Clear: are you sure?" : "Clear the log", .variant = netClear_ ? PillVariant::Filled : PillVariant::Tonal, .destructive = netClear_, .compact = true,
                         .enabled = !readOnly_};
    const float cw = pillWidth(ui_, clear);
    const Box slot = listRow(ui_, "sn/logrow", {x + 4, y + 4, w - 8, 56},
                             {.icon = "history", .text = "Kept for 35 days", .supportingText = "Per day: who, which server, how much. Only you and the administrator can see it.", .trailingWidth = cw, .flags = kNoHover});
    pillButton(ui_, "sn/clear", slot.right() - cw, slot.cy() - pillHeight(clear) / 2, clear);
    y += 64 + 16;
}

bool App::systemNetworkEvent(const Event &e) {
    if (!e.under("sn/")) return false;
    std::string tail;
    const auto set = [&](const std::string &key, bool off) {
        if (readOnly_ || netView_.locked) return;
        netBroker_.send((off ? "OFF " : "ON ") + key);
        if (off) netView_.off.insert(key);  // shown at once; the broker's answer follows
        else netView_.off.erase(key);
    };
    if (!e.is("sn/clear")) netClear_ = false;
    if (e.under("sn/off/", &tail)) set(tail, !netView_.off.count(tail));
    else if (e.under("sn/way/", &tail)) {
        const size_t slash = tail.find('/');
        const std::string who = tail.substr(0, slash), way = slash == std::string::npos ? "" : tail.substr(slash + 1);
        const auto now = netView_.route.find(who);
        if (way == "proxy") {
            // (Its password is hidden here: a proxy with one is typed anew.)
            const bool proxy = now != netView_.route.end() && now->second.find("://") != std::string::npos && now->second.find('@') == std::string::npos;
            netEdit(snEditing_ == "route/" + who ? "" : "route/" + who, proxy ? now->second : "");
        } else {
            netEdit("", "");
            netBroker_.send("ROUTE " + who + " " + way);
        }
    } else if (e.under("sn/metered/", &tail)) netBroker_.send("UNMETERED " + tail + (netView_.unmetered.count(tail) ? " off" : " on"));
    else if (e.under("sn/other/", &tail)) {
        if (netView_.replace.count(tail)) netBroker_.send("REPLACE " + tail + " -");
        else netEdit(snEditing_ == "replace/" + tail ? "" : "replace/" + tail, "");
    } else if (e.is("sn/edit")) focus(19);
    else if (e.is("sn/save")) netEditSave();
    else if (e.under("sn/block/", &tail)) set(tail, true);
    else if (e.under("sn/unblock/", &tail)) set(tail, false);
    else if (e.under("sn/open/", &tail)) netOpen_ = netOpen_ == tail ? "" : tail;
    else if (e.under("sn/range/", &tail)) netRange_ = tail, netBroker_.days(std::atoi(tail.c_str()));
    else if (e.under("sn/conn/", &tail)) {
        const uint64_t id = std::strtoull(tail.c_str(), nullptr, 10);
        netConn_ = netConn_ == id ? 0 : id;
    } else if (e.is("sn/more")) netMore_ = !netMore_;
    else if (e.is("sn/record")) netBroker_.record(!netView_.recording);
    else if (e.under("sn/sw0/", &tail)) openTerminal(adapterCommand(tail == "on"));
    else if (e.is("sn/cmd")) openTerminal("sudo systemctl restart stillwater-net.service");
    else if (e.is("sn/clear")) {
        if (netClear_) netBroker_.send("CLEAR"), netConn_ = 0;
        netClear_ = !netClear_;
    }
    dirty_ = true;
    return true;
}

}  // namespace settings
