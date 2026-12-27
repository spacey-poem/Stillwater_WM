// parts/bar_right.*: which status icons show and what they say, on states no machine here is in.
#include "parts/bar_right.hpp"

#include <cstdio>
#include <string>

using namespace stillwater;

namespace {
int failed = 0;
void is(const char *what, const std::string &got, const std::string &want) {
    const bool ok = got == want;
    std::printf("%s %s%s\n", ok ? "PASS" : "FAIL", what, ok ? "" : (": " + got + ", not " + want).c_str());
    failed += !ok;
}
svc::Status calm() {
    svc::Status s;
    s.audio.present = true, s.audio.outMuted = false, s.audio.outVolume = 40, s.audio.outKind = "laptop";
    s.network.present = s.network.wifiEnabled = s.network.wifiConnected = true, s.network.strength = 80, s.network.internet = 4;
    s.bluetooth.available = s.bluetooth.powered = true;
    s.battery.present = true, s.battery.percent = 60;
    s.tailscale.available = true, s.tailscale.state = "Stopped";
    return s;
}
ui::BarModel run(const svc::Status &s, const iface::BarRight &r) {
    ui::BarModel m;  // the order statusIcons gives them in, a tray icon last
    for (const char *k : {"audio", "wifi", "tailscale", "bluetooth", "battery", "tray:x"}) {
        ui::BarStatus b;
        b.key = k;
        m.status.push_back(b);
    }
    iface::barRight(m, s, r, ui::Theme{});
    return m;
}
std::string keys(const ui::BarModel &m) {
    std::string o;
    for (const ui::BarStatus &b : m.status) o += (o.empty() ? "" : " ") + b.key + (b.outside ? "^" : "") + (b.label.empty() ? "" : "=" + b.label);
    return o;
}
}  // namespace

int main() {
    iface::BarRight r;
    svc::Status s = calm();
    is("as shipped, all calm", keys(run(s, r)), "tray:x^ audio wifi battery");
    s.bluetooth.connected = 1, s.tailscale.state = "Running";
    is("a device connected, Tailscale on", keys(run(s, r)), "tray:x^ audio wifi bluetooth battery tailscale");
    s = calm();
    for (const char *k : {"audio", "wifi", "bluetooth", "battery", "tailscale", "display"}) r.modes[k] = "needed";
    is("all when needed, all calm: none", keys(run(s, r)), "tray:x^");
    s.audio.outMuted = true;
    is("muted", keys(run(s, r)), "tray:x^ audio");
    s = calm(), s.audio.outKind = "headphones";
    is("headphones", keys(run(s, r)), "tray:x^ audio");
    s = calm(), s.network.connecting = true;
    is("connecting", keys(run(s, r)), "tray:x^ wifi");
    s = calm(), s.network.internet = 1;
    is("no internet", keys(run(s, r)), "tray:x^ wifi");
    s = calm(), s.battery.plugged = true;
    is("plugged in", keys(run(s, r)), "tray:x^ battery");
    s = calm(), s.battery.percent = 20;
    is("20%: not low yet", keys(run(s, r)), "tray:x^");
    s.battery.percent = 19;
    is("19%: its percent beside it", keys(run(s, r)), "tray:x^ battery=19%");
    s.battery.plugged = true;
    is("19% plugged in: no percent", keys(run(s, r)), "tray:x^ battery");
    s = calm(), r.warmthK = 4500;
    is("warm light", keys(run(s, r)), "tray:x^ display");
    r = {}, s.battery.percent = 5;
    r.modes["battery"] = "hidden";
    is("hidden stays hidden", keys(run(s, r)), "tray:x^ audio wifi");
    r = {}, s = calm(), r.recordingSec = 125, r.unread = r.dnd = true;
    const ui::BarModel m = run(s, r);
    is("a recording stands first, outside", keys(m), "record^ tray:x^ audio wifi battery");
    is("with its time", m.status.front().textLabel, "2:05");
    is("the bell", m.bell.on + (m.bellOff ? " off" : ""), "unread off");
    return failed ? 1 : 0;
}
