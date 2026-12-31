#include "parts/bar_right.hpp"

#ifdef MYSHELL_HAVE_SKIA

#include "services/launcher.hpp"
#include "shell_ui/bar/status_glyphs.hpp"

#include <algorithm>
#include <cstdio>

namespace stillwater::iface {

namespace {
// What "when needed" means for each.
bool needed(const std::string &id, const svc::Status &s, const BarRight &r) {
    if (id == "audio") return !s.audio.present || s.audio.outMuted || s.audio.outBluetooth || !(s.audio.outKind == "speaker" || s.audio.outKind == "laptop");
    if (id == "wifi") return ui::networkTrouble(s.network);
    if (id == "bluetooth") return s.bluetooth.connected > 0;
    if (id == "battery") return s.battery.plugged || ui::batteryLow(s.battery);
    if (id == "tailscale") return s.tailscale.state == "Running" || s.tailscale.state == "Starting";
    if (id == "display") return r.warmthK < 6500;
    return true;
}
}  // namespace

void barRight(ui::BarModel &m, const svc::Status &s, const BarRight &r, const ui::Theme &t) {
    const auto &items = svc::launcher::statusItems();
    auto order = [&](const std::string &key) {
        for (size_t i = 0; i < items.size(); ++i)
            if (key == items[i].id) return int(i);
        return -1;
    };
    auto shows = [&](const std::string &id) {
        const auto it = r.modes.find(id);
        const std::string mode = it != r.modes.end() ? it->second : items[size_t(order(id))].shipped;
        return mode == "needed" ? needed(id, s, r) : mode != "hidden";
    };
    const ui::Rgba on = t.role("colorOnSurface");
    m.status.push_back(ui::BarStatus{"display", r.warmthK < 6500 ? "nightlight" : "brightness_medium", "", "", on, on, on});
    std::erase_if(m.status, [&](const ui::BarStatus &x) { return order(x.key) >= 0 && !shows(x.key); });
    for (ui::BarStatus &x : m.status) {
        if (order(x.key) < 0) {
            x.outside = true;
            continue;
        }
        if (x.key == "audio") x.state = ui::audioGlyph(s.audio);
        else if (x.key == "wifi") x.state = ui::networkGlyph(s.network);
        else if (x.key == "bluetooth") x.state = ui::bluetoothGlyph(s.bluetooth);
        else if (x.key == "display") x.state = ui::displayGlyph(t.dark, r.warmthK < 6500);
        else if (x.key == "battery") {
            x.state = ui::batteryGlyph(s.battery);
            if (ui::batteryLow(s.battery)) x.label = std::to_string(s.battery.percent) + "%", x.labelColor = t.error();
        }
    }
    // The menu's own order for the group; what stands outside keeps its own, before it.
    std::stable_sort(m.status.begin(), m.status.end(), [&](const ui::BarStatus &a, const ui::BarStatus &b) { return order(a.key) < order(b.key); });
    if (r.recordingSec >= 0) {  // a recording: how long, and a click stops it
        const ui::Rgba ink = t.role("colorOnError");
        ui::BarStatus rec{"record", "stop", "", "", ink, ink, ink};
        rec.glyphs = {"stop"};
        char time[24];
        std::snprintf(time, sizeof time, "%lld:%02lld", (long long)(r.recordingSec / 60), (long long)(r.recordingSec % 60));
        rec.textLabel = time;
        rec.pill = t.error();
        rec.outside = true;
        m.status.insert(m.status.begin(), std::move(rec));
    }
    m.bell = {ui::kit::StateGlyph::Notification, r.bellOpen ? 100.f : 0.f, r.unread ? "unread" : "", false, r.rings};
    m.bellOff = r.dnd;
    m.clips = r.clips;
    m.moreOpen = r.moreOpen;
    m.bellOpen = r.bellOpen;
}

}  // namespace stillwater::iface

#endif
