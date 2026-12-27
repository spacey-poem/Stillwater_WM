#include "app.hpp"
#include "command_link.hpp"
#include "util/i18n.hpp"
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkStream.h"
#include "modules/svg/include/SkSVGDOM.h"
#include "modules/svg/include/SkSVGRenderContext.h"
#include "modules/svg/include/SkSVGSVG.h"
#include <algorithm>
#include <cstdlib>
#include <unistd.h>
namespace settings {
using namespace kit;
namespace {
std::string signal(int s) { return s >= 80 ? "signal_wifi_4_bar" : s >= 60 ? "network_wifi_3_bar" : s >= 40 ? "network_wifi_2_bar" : s >= 20 ? "network_wifi_1_bar" : "signal_wifi_0_bar"; }
std::string band(int f) { return f >= 5925 ? "6 GHz" : f >= 4900 ? "5 GHz" : f ? "2.4 GHz" : ""; }
std::string mask(const std::string &s) { std::string out; for (unsigned char c : s) if ((c & 0xc0) != 0x80) out += "•"; return out; }
sk_sp<SkImage> loadIconFile(const std::string &path, int targetPx) {
    if (path.empty()) return nullptr;
    if (path.size() > 4 && path.compare(path.size() - 4, 4, ".svg") == 0) {
        if (sk_sp<SkData> data = SkData::MakeFromFileName(path.c_str())) {
            SkMemoryStream stream(std::move(data));
            if (sk_sp<SkSVGDOM> dom = SkSVGDOM::Builder().make(stream)) {
                SkBitmap bm;
                bm.allocPixels(SkImageInfo::MakeN32Premul(targetPx, targetPx));
                bm.eraseColor(SK_ColorTRANSPARENT);
                SkCanvas c(bm);
                const SkSize box = SkSize::Make(float(targetPx), float(targetPx));
                SkSize own = box;
                if (SkSVGSVG *root = dom->getRoot()) own = root->intrinsicSize(SkSVGLengthContext(box));
                if (own.isEmpty()) own = box;
                const float s = std::min(float(targetPx) / own.width(), float(targetPx) / own.height());
                c.translate((float(targetPx) - own.width() * s) / 2.f, (float(targetPx) - own.height() * s) / 2.f);
                c.scale(s, s);
                dom->setContainerSize(own);
                dom->render(&c);
                bm.setImmutable();
                return bm.asImage();
            }
        }
    }
    if (sk_sp<SkData> data = SkData::MakeFromFileName(path.c_str())) return SkImages::DeferredFromEncodedData(data);
    return nullptr;
}
float netConfigPanelHeight(const stillwater::svc::NetIpConfig &cfg, const std::string &err) {
    float h = 12.f;
    if (!cfg.activeIpv4.empty()) h += 26.f;
    h += 44.f;  // Auto-connect
    h += 68.f;  // IPv4 method
    if (cfg.ipv4Method == "manual") h += 96.f;  // Address+Prefix, Gateway
    h += 68.f;  // DNS method
    if (!cfg.dnsAuto) h += 96.f;  // DNS servers, Search domains
    if (!err.empty()) h += 24.f;
    h += 50.f;  // Action buttons + bottom padding
    return h;
}
struct NetmonHint {
    const char *title;
    const char *subtitle;
    const char *command;
};

NetmonHint netmonHint() {
    auto exists = [](const char *path) { return ::access(path, F_OK) == 0; };
    const bool unitInstalled =
        exists("/etc/systemd/system/stillwater-netmon.service") ||
        exists("/usr/local/lib/systemd/system/stillwater-netmon.service") ||
        exists("/usr/lib/systemd/system/stillwater-netmon.service") ||
        exists("/lib/systemd/system/stillwater-netmon.service");
    if (unitInstalled) {
        return {"Network monitor not running",
                "Data use is counted by stillwater-netmon.service.",
                "sudo systemctl enable --now stillwater-netmon"};
    }
    if (exists("/usr/local/libexec/stillwater/stillwater-netmon") &&
        exists("/usr/local/libexec/stillwater/stillwater-system-setup")) {
        return {"Network monitor not enabled",
                "stillwater-netmon is installed but its system service is not active yet.",
                "sudo /usr/local/libexec/stillwater/stillwater-system-setup activate netmon"};
    }
    if (exists("/usr/libexec/stillwater/stillwater-netmon") &&
        exists("/usr/libexec/stillwater/stillwater-system-setup")) {
        return {"Network monitor not enabled",
                "stillwater-netmon is installed but its system service is not active yet.",
                "sudo /usr/libexec/stillwater/stillwater-system-setup activate netmon"};
    }
    return {"Network monitor not installed",
            "Per-app data usage requires the optional stillwater-netmon system service (installed with --system).",
            ""};
}
}  // namespace

void App::openNetConfig(const std::string &connPath, const stillwater::svc::NetIpConfig &cfg,
                        const std::string &devicePath, bool isWifi) {
    if (netCfgPath_ == connPath) {
        netCfgPath_.clear();
        netCfgDevicePath_.clear();
        netCfgError_.clear();
        netForgetConfirm_.clear();
        netFieldKey_.clear();
        if (focus_ == 16) focus(0);
        return;
    }
    netCfgPath_ = connPath;
    netCfgDevicePath_ = devicePath;
    netCfgIsWifi_ = isWifi;
    netCfgDraft_ = cfg;
    netCfgError_.clear();
    netForgetConfirm_.clear();
    netFieldKey_.clear();
    if (focus_ == 16) focus(0);
}

void App::netFieldCommit() {
    if (focus_ != 16 || netFieldKey_.empty()) return;
    if (netFieldKey_ == "addr") netCfgDraft_.ipv4Address = netFieldEdit_.text;
    else if (netFieldKey_ == "prefix") {
        try {
            netCfgDraft_.ipv4Prefix = netFieldEdit_.text.empty() ? 24 : std::stoi(netFieldEdit_.text);
        } catch (...) {
            netCfgDraft_.ipv4Prefix = 24;
        }
    } else if (netFieldKey_ == "gw") netCfgDraft_.ipv4Gateway = netFieldEdit_.text;
    else if (netFieldKey_ == "dns") netCfgDraft_.dnsServers = netFieldEdit_.text;
    else if (netFieldKey_ == "search") netCfgDraft_.dnsSearch = netFieldEdit_.text;
}

bool App::netFieldPress(const Event &e) {
    std::string tail;
    if (!e.under("net/field/", &tail)) return false;
    netFieldCommit();
    netFieldKey_ = tail;
    std::string val;
    if (tail == "addr") val = netCfgDraft_.ipv4Address;
    else if (tail == "prefix") val = std::to_string(netCfgDraft_.ipv4Prefix);
    else if (tail == "gw") val = netCfgDraft_.ipv4Gateway;
    else if (tail == "dns") val = netCfgDraft_.dnsServers;
    else if (tail == "search") val = netCfgDraft_.dnsSearch;
    netFieldEdit_.set(val, stillwater::svc::monoMs());
    focus(16);
    netFieldEdit_.all = false;
    netFieldEdit_.cursor = netFieldEdit_.text.size();
    syncText();
    dirty_ = true;
    return true;
}

void App::drawNetConfigPanel(float x, float &y, float w) {
    const auto &p = ui_.pal();
    const float ix = x + 16.f;
    const float iw = w - 32.f;

    fill(ui_, {ix, y, iw, 1}, 0, alpha(p.outlineVariant, 0.5f));
    y += 12.f;

    if (!netCfgDraft_.activeIpv4.empty()) {
        std::string activeInfo = "Active: " + netCfgDraft_.activeIpv4;
        if (!netCfgDraft_.activeGateway.empty()) activeInfo += " · Gateway " + netCfgDraft_.activeGateway;
        if (!netCfgDraft_.activeDns.empty()) activeInfo += " · DNS " + netCfgDraft_.activeDns;
        label(ui_, activeInfo, {ix, y, iw, 20}, type::bodySmall, p.colorOnSurfaceVariant);
        y += 26.f;
    }

    // Auto-connect toggle
    listRow(ui_, "net/cfg/autoconnect", {ix - 4, y, iw + 8, 40},
            {.text = "Connect automatically", .zoomHover = true, .trailingWidth = 56});
    toggleSwitch(ui_, "net/cfg/autoconnect/sw", ix + iw - 50, y + 6, netCfgDraft_.autoConnect, true, false);
    y += 44.f;

    // IPv4 method
    label(ui_, "IPv4 configuration", {ix, y, iw, 20}, type::labelMedium, p.colorOnSurfaceVariant);
    y += 24.f;
    const std::vector<Segment> ipOpts = {{"auto", "Automatic (DHCP)"}, {"manual", "Manual"}, {"disabled", "Disabled"}};
    segmented(ui_, "net/cfg/method", ix, y, ipOpts, netCfgDraft_.ipv4Method);
    y += 44.f;

    auto drawField = [&](const std::string &key, const Box &box, const std::string &placeholder, const std::string &val) {
        const auto origin = ui_.origin();
        netFieldBoxes_[key] = box.moved(origin.fX, origin.fY);
        const bool isFocused = (focus_ == 16 && netFieldKey_ == key);
        LineEdit shown;
        if (isFocused) {
            shown = netFieldEdit_;
        } else {
            shown.text = val;
            shown.cursor = val.size();
        }
        textField(ui_, "net/field/" + key, box, shown, {.placeholder = placeholder, .focused = isFocused});
    };

    if (netCfgDraft_.ipv4Method == "manual") {
        const float prefixW = 96.f;
        const float addrW = std::max(120.f, iw - prefixW - 10.f);
        drawField("addr", {ix, y, addrW, 40}, "IPv4 address (e.g. 192.168.1.50)", netCfgDraft_.ipv4Address);
        drawField("prefix", {ix + addrW + 10.f, y, prefixW, 40}, "Prefix (24)", std::to_string(netCfgDraft_.ipv4Prefix));
        y += 48.f;
        drawField("gw", {ix, y, iw, 40}, "Gateway (e.g. 192.168.1.1)", netCfgDraft_.ipv4Gateway);
        y += 48.f;
    }

    // DNS method
    label(ui_, "DNS", {ix, y, iw, 20}, type::labelMedium, p.colorOnSurfaceVariant);
    y += 24.f;
    const std::vector<Segment> dnsOpts = {{"auto", "Automatic"}, {"manual", "Manual"}};
    segmented(ui_, "net/cfg/dns", ix, y, dnsOpts, netCfgDraft_.dnsAuto ? "auto" : "manual");
    y += 44.f;

    if (!netCfgDraft_.dnsAuto) {
        drawField("dns", {ix, y, iw, 40}, "DNS servers (e.g. 1.1.1.1, 8.8.8.8)", netCfgDraft_.dnsServers);
        y += 48.f;
        drawField("search", {ix, y, iw, 40}, "Search domains (optional, e.g. lan)", netCfgDraft_.dnsSearch);
        y += 48.f;
    }

    if (!netCfgError_.empty()) {
        label(ui_, netCfgError_, {ix, y, iw, 20}, type::bodySmall, p.errorColor);
        y += 24.f;
    }

    // Action buttons
    float bx = ix;
    const PillSpec saveSpec{.text = "Save", .icon = "check", .variant = PillVariant::Filled, .zoomHover = true, .enabled = !readOnly_};
    bx += pillButton(ui_, "net/cfg/save", bx, y + 4.f, saveSpec) + 8.f;
    const PillSpec cancelSpec{.text = "Cancel", .variant = PillVariant::Text, .zoomHover = true};
    bx += pillButton(ui_, "net/cfg/cancel", bx, y + 4.f, cancelSpec) + 8.f;
    if (netCfgIsWifi_) {
        const bool confirming = (netForgetConfirm_ == netCfgPath_);
        const PillSpec forgetSpec{.text = confirming ? "Confirm forget" : "Forget network",
                                  .icon = "delete",
                                  .variant = confirming ? PillVariant::Filled : PillVariant::Outlined,
                                  .destructive = true,
                                  .zoomHover = true,
                                  .enabled = !readOnly_};
        const float fw = pillWidth(ui_, forgetSpec);
        pillButton(ui_, "net/cfg/forget", std::max(bx, ix + iw - fw), y + 4.f, forgetSpec);
    }
    y += 50.f;
}

bool App::wifiEvent(const Event &e) {
    std::string tail;
    if (e.is("cmd/netmon")) {
        const auto hint = netmonHint();
        if (hint.command[0]) openTerminal(hint.command);
        return true;
    }
    if (e.is("wifi/radio")) {
        send({Command::WifiEnable, {}, {}, 0, !status_.network.wifiEnabled});
        return true;
    }
    if (e.is("wifi/disconnect")) {
        send({Command::WifiDisconnect});
        return true;
    }
    if (e.is("wifi/saved/toggle")) {
        expanded_["wifi/saved"] = !expanded_["wifi/saved"];
        dirty_ = true;
        return true;
    }
    if (e.under("network/", &tail)) {
        for (const auto &n : status_.network.networks) {
            if (n.ssid == tail && !n.active && !status_.network.connecting) {
                if (n.secure && !n.known) {
                    passwordSsid_ = n.ssid;
                    password_.clear(stillwater::svc::monoMs());
                    focus(2);
                } else {
                    send({Command::WifiConnect, n.ssid});
                }
                break;
            }
        }
        return true;
    }
    if (e.is("password/connect")) {
        send({Command::WifiConnect, passwordSsid_, password_.text});
        password_.clear(stillwater::svc::monoMs());
        passwordSsid_.clear();
        focus(0);
        return true;
    }
    if (e.is("password/cancel")) {
        password_.clear(stillwater::svc::monoMs());
        passwordSsid_.clear();
        focus(0);
        return true;
    }
    if (e.under("net/cfg/open/", &tail)) {
        for (const auto &sw : status_.network.savedNetworks) {
            if (sw.connPath == tail) {
                openNetConfig(sw.connPath, sw.config, sw.active ? "__wifi__" : "", true);
                return true;
            }
        }
        for (const auto &wd : status_.network.wiredDevices) {
            if (wd.connPath == tail) {
                openNetConfig(wd.connPath, wd.config, wd.connected ? wd.devicePath : "", false);
                return true;
            }
        }
        for (const auto &vpn : status_.network.vpns) {
            if (vpn.connPath == tail) {
                openNetConfig(vpn.connPath, vpn.config, "", false);
                return true;
            }
        }
        return true;
    }
    if (e.under("net/forget/", &tail)) {
        if (netForgetConfirm_ != tail) {
            netForgetConfirm_ = tail;
        } else {
            send({Command::WifiForget, tail});
            if (netCfgPath_ == tail) netCfgPath_.clear();
            netForgetConfirm_.clear();
            notify({Notice::Info, "Forgot Wi-Fi network"});
        }
        dirty_ = true;
        return true;
    }
    if (e.is("net/cfg/autoconnect")) {
        netCfgDraft_.autoConnect = !netCfgDraft_.autoConnect;
        dirty_ = true;
        return true;
    }
    if (e.under("net/cfg/method/", &tail)) {
        netFieldCommit();
        netCfgDraft_.ipv4Method = tail;
        netCfgError_.clear();
        if (focus_ == 16 && (netFieldKey_ == "addr" || netFieldKey_ == "prefix" || netFieldKey_ == "gw")) focus(0);
        dirty_ = true;
        return true;
    }
    if (e.under("net/cfg/dns/", &tail)) {
        netFieldCommit();
        netCfgDraft_.dnsAuto = (tail == "auto");
        netCfgError_.clear();
        if (focus_ == 16 && (netFieldKey_ == "dns" || netFieldKey_ == "search")) focus(0);
        dirty_ = true;
        return true;
    }
    if (e.is("net/cfg/save")) {
        netFieldCommit();
        std::string err;
        if (!stillwater::svc::validateNetIpConfig(netCfgDraft_, err)) {
            netCfgError_ = err;
            dirty_ = true;
            return true;
        }
        netCfgError_.clear();
        std::string dev = netCfgDevicePath_;
        if (dev == "__wifi__") {
            // Re-activate Wi-Fi via WifiConnect if active; empty devicePath avoids passing "__wifi__" as an object path
            dev.clear();
        }
        send({Command::NetSaveConfig, netCfgPath_, stillwater::svc::serializeNetConfig(netCfgDraft_, dev)});
        notify({Notice::Success, "Network settings saved"});
        netCfgPath_.clear();
        if (focus_ == 16) focus(0);
        dirty_ = true;
        return true;
    }
    if (e.is("net/cfg/cancel")) {
        netCfgPath_.clear();
        netCfgError_.clear();
        netForgetConfirm_.clear();
        if (focus_ == 16) focus(0);
        dirty_ = true;
        return true;
    }
    if (e.is("net/cfg/forget")) {
        if (netForgetConfirm_ != netCfgPath_) {
            netForgetConfirm_ = netCfgPath_;
        } else {
            send({Command::WifiForget, netCfgPath_});
            netCfgPath_.clear();
            netForgetConfirm_.clear();
            if (focus_ == 16) focus(0);
            notify({Notice::Info, "Forgot Wi-Fi network"});
        }
        dirty_ = true;
        return true;
    }
    if (e.under("wired/toggle/", &tail)) {
        for (const auto &wd : status_.network.wiredDevices) {
            if (wd.devicePath == tail) {
                send({Command::WiredConnect, wd.devicePath, wd.connPath, 0, !wd.connected});
                return true;
            }
        }
        return true;
    }
    if (e.is("vpn/tailscale")) {
        send({Command::TailscaleUp, {}, {}, 0, status_.tailscale.state != "Running"});
        return true;
    }
    if (e.under("vpn/toggle/", &tail)) {
        for (const auto &vpn : status_.network.vpns) {
            if (vpn.connPath == tail) {
                const bool connect = !(vpn.active || vpn.connecting);
                send({Command::VpnToggle, vpn.connPath, vpn.activePath, 0, connect});
                return true;
            }
        }
        return true;
    }
    return false;
}

void App::wifi(float x, float &y, float w) {
    const auto &n = status_.network; const auto &p = ui_.pal();
    netFieldBoxes_.clear();

    // ── Wi-Fi ──
    section("wifi", stillwater::i18n::tr("settings.section.wifi.wifi", "Wi-Fi"), x, y, w);
    card({x, y, w, 64});
    listRow(ui_, "wifi/radio", {x + 4, y + 4, w - 8, 56},
            {.icon = n.wifiEnabled ? "wifi" : "wifi_off",
             .text = stillwater::i18n::tr("settings.section.wifi.wifi", "Wi-Fi"),
             .supportingText = !n.present ? stillwater::i18n::tr("settings.wifi.unavailable", "NetworkManager is unavailable")
                                          : n.wifiEnabled ? stillwater::i18n::tr("common.on", "On")
                                                          : stillwater::i18n::tr("common.off", "Off"),
             .zoomHover = true, .enabled = n.present, .trailingWidth = 64});
    toggleSwitch(ui_, "wifi/radio/switch", x + w - 64, y + 18, n.wifiEnabled, n.present, false);
    y += 76;

    // Active Wi-Fi status card
    std::string activeConnPath;
    for (const auto &sw : n.savedNetworks) {
        if (sw.active) {
            activeConnPath = sw.connPath;
            break;
        }
    }
    const bool activePanelOpen = !activeConnPath.empty() && netCfgPath_ == activeConnPath;
    const float activeCardH = 64.f + (activePanelOpen ? netConfigPanelHeight(netCfgDraft_, netCfgError_) : 0.f);
    card({x, y, w, activeCardH});
    const std::string link = n.connecting ? stillwater::i18n::tr("settings.wifi.connecting", "Connecting…") + " " + n.connectingSsid
                                          : n.wifiConnected ? n.ssid
                                                            : stillwater::i18n::tr("settings.wifi.notConnected", "Not connected");
    std::string details = n.wifiConnected ? std::to_string(n.strength) + "% signal · " + band(n.frequency) + " · " + std::to_string(n.bitrate) + " Mb/s"
                                          : stillwater::i18n::tr("settings.wifi.chooseNetwork", "Choose a network below");
    if (n.wifiConnected && !n.failedSsid.empty()) details = "Couldn't connect to " + n.failedSsid + (n.failedReason.empty() ? "" : ": " + n.failedReason);
    else if (!n.wifiConnected && !n.failedSsid.empty()) details = "Couldn't connect to " + n.failedSsid + (n.failedReason.empty() ? "" : ": " + n.failedReason);

    const float activeTrailing = n.wifiConnected ? (activeConnPath.empty() ? 116.f : 160.f) : 0.f;
    listRow(ui_, "wifi/link", {x + 4, y + 4, w - 8, 56},
            {.icon = signal(n.strength), .text = link, .supportingText = details, .trailingWidth = activeTrailing, .flags = kNoHover});
    if (n.wifiConnected) {
        if (!activeConnPath.empty()) {
            iconButton(ui_, "net/cfg/open/" + activeConnPath, x + w - 160, y + 12,
                       {.icon = "tune", .variant = activePanelOpen ? Variant::Tonal : Variant::Standard,
                        .checkable = true, .checked = activePanelOpen, .size = 40, .tip = "Network settings"});
        }
        pillButton(ui_, "wifi/disconnect", x + w - 116, y + 16,
                   {.text = stillwater::i18n::tr("common.disconnect", "Disconnect"), .variant = PillVariant::Tonal, .zoomHover = true});
    }
    y += 64.f;
    if (activePanelOpen) drawNetConfigPanel(x, y, w);
    y += 16.f;

    // Available networks
    label(ui_, n.scanning ? stillwater::i18n::tr("settings.wifi.scanning", "Scanning…")
                          : stillwater::i18n::tr("settings.wifi.available", "Available networks"),
          {x + 4, y, w - 8, 32}, type::titleMedium, p.primary);
    y += 38.f;
    if (!n.wifiEnabled || n.networks.empty()) {
        card({x, y, w, 72});
        row("wifi/empty",
            !n.wifiEnabled ? stillwater::i18n::tr("settings.wifi.isOff", "Wi-Fi is off")
                           : stillwater::i18n::tr("settings.wifi.noNetworks", "No networks found"),
            readOnly_ ? "Read-only mode does not request a network scan."
                      : stillwater::i18n::tr("settings.wifi.noNetworks.desc", "Nearby networks appear here while this page is open."),
            "wifi_find", x, y, w);
        y += 28.f;
    } else {
        for (const auto &ap : n.networks) {
            const bool asking = (ap.ssid == passwordSsid_);
            const bool hasTuneBtn = ap.known && !ap.connPath.empty() && !ap.active;
            const bool cfgOpen = hasTuneBtn && netCfgPath_ == ap.connPath;
            const float extraH = (asking ? 100.f : 0.f) + (cfgOpen ? netConfigPanelHeight(netCfgDraft_, netCfgError_) : 0.f);
            card({x, y, w, 64.f + extraH});
            const float trailingW = hasTuneBtn ? 52.f : 0.f;
            listRow(ui_, "network/" + ap.ssid, {x + 4, y + 4, w - 8, 56},
                    {.icon = signal(ap.strength), .text = ap.ssid,
                     .supportingText = ap.active ? "Connected" : ap.ssid == n.connectingSsid && n.connecting ? "Connecting…" : ap.known ? "Saved · " + band(ap.frequency) : band(ap.frequency),
                     .trailingText = std::to_string(ap.strength) + "%", .trailingIcon = ap.secure ? "lock" : "",
                     .checked = ap.active, .zoomHover = true, .centerFill = true, .enabled = !n.connecting,
                     .trailingWidth = trailingW});
            if (hasTuneBtn) {
                iconButton(ui_, "net/cfg/open/" + ap.connPath, x + w - 52, y + 12,
                           {.icon = "tune", .variant = cfgOpen ? Variant::Tonal : Variant::Standard,
                            .checkable = true, .checked = cfgOpen, .size = 40, .tip = "IP & DNS settings"});
            }
            y += 64.f;
            if (asking) {
                const Box b{x + 16, y + 4, w - 32, 40};
                const auto origin = ui_.origin();
                passwordBox_ = b.moved(origin.fX, origin.fY);
                rect(ui_, b, radiusSm, p.surface, focus_ == 2 ? 2 : 1, focus_ == 2 ? p.primary : p.outlineVariant);
                ui_.hit("password", b, radiusSm);
                if (ui_.access()) ui_.describe("password", b, accessOf(password_, "Password", focus_ == 2, true));
                const auto full = password_.text.substr(0, password_.cursor) + preedit_ + password_.text.substr(password_.cursor);
                std::string shown = mask(full);
                label(ui_, shown.empty() ? "Network password" : shown, b.inset(12, 0), type::bodyMedium, shown.empty() ? p.colorOnSurfaceVariant : p.colorOnSurface);
                if (focus_ == 2) {
                    preedit(b.inset(12, 0), password_, true);
                    if ((ui_.now() - password_.edited) / 500 % 2 == 0) {
                        const float caret = std::min(b.right() - 12, b.x + 12 + textWidth(ui_, mask(password_.text.substr(0, password_.cursor)), type::bodyMedium));
                        fill(ui_, {caret, b.y + 10, 1, 20}, 0, p.primary);
                    }
                }
                pillButton(ui_, "password/connect", x + 16, y + 52, {.text = "Connect", .icon = "wifi", .zoomHover = true, .enabled = !password_.text.empty()});
                pillButton(ui_, "password/cancel", x + 128, y + 52, {.text = "Cancel", .variant = PillVariant::Text, .zoomHover = true});
                y += 100.f;
            }
            if (cfgOpen) drawNetConfigPanel(x, y, w);
            y += 8.f;
        }
    }

    // Saved / known Wi-Fi networks (collapsible list, includes out-of-range networks)
    if (!n.savedNetworks.empty()) {
        const bool savedOpen = expanded_["wifi/saved"];
        y += 8.f;
        card({x, y, w, 56});
        listRow(ui_, "wifi/saved/toggle", {x + 4, y + 4, w - 8, 48},
                {.icon = "bookmarks",
                 .text = "Saved Wi-Fi networks",
                 .supportingText = std::to_string(n.savedNetworks.size()) + " remembered",
                 .trailingIcon = savedOpen ? "expand_less" : "expand_more",
                 .zoomHover = true});
        y += 64.f;
        if (savedOpen) {
            for (const auto &sw : n.savedNetworks) {
                const bool cfgOpen = netCfgPath_ == sw.connPath;
                const bool confirmingForget = netForgetConfirm_ == sw.connPath;
                card({x, y, w, 64.f + (cfgOpen ? netConfigPanelHeight(netCfgDraft_, netCfgError_) : 0.f)});
                std::string sub = sw.active ? "Connected" : sw.inRange ? "In range" : "Out of range";
                if (sw.config.ipv4Method == "manual") sub += " · Static IP";
                if (!sw.config.dnsAuto) sub += " · Custom DNS";
                const float forgetW = confirmingForget ? 140.f : 44.f;
                listRow(ui_, "saved/" + sw.connPath, {x + 4, y + 4, w - 8, 56},
                        {.icon = sw.active ? "wifi" : "wifi_password",
                         .text = sw.ssid,
                         .supportingText = sub,
                         .trailingWidth = 52.f + forgetW,
                         .flags = kNoHover});
                iconButton(ui_, "net/cfg/open/" + sw.connPath, x + w - 52.f - forgetW, y + 12,
                           {.icon = "tune", .variant = cfgOpen ? Variant::Tonal : Variant::Standard,
                            .checkable = true, .checked = cfgOpen, .size = 40, .tip = "IP & DNS settings"});
                if (confirmingForget) {
                    pillButton(ui_, "net/forget/" + sw.connPath, x + w - 144, y + 16,
                               {.text = "Confirm forget", .icon = "delete", .variant = PillVariant::Filled, .destructive = true, .zoomHover = true, .enabled = !readOnly_});
                } else {
                    iconButton(ui_, "net/forget/" + sw.connPath, x + w - 52, y + 12,
                               {.icon = "delete", .variant = Variant::Standard, .size = 40, .enabled = !readOnly_, .tip = "Forget network"});
                }
                y += 64.f;
                if (cfgOpen) drawNetConfigPanel(x, y, w);
                y += 8.f;
            }
        }
    }

    // ── Wired connection ──
    y += 16.f;
    section("wired", stillwater::i18n::tr("settings.section.wifi.wired", "Wired connection"), x, y, w);
    if (n.wiredDevices.empty()) {
        card({x, y, w, 72});
        row("wired/empty", "No wired adapter", "Connect an Ethernet cable or USB tethering device.", "lan", x, y, w);
        y += 28.f;
    } else {
        for (const auto &wd : n.wiredDevices) {
            const bool cfgOpen = !wd.connPath.empty() && netCfgPath_ == wd.connPath;
            card({x, y, w, 64.f + (cfgOpen ? netConfigPanelHeight(netCfgDraft_, netCfgError_) : 0.f)});
            std::string sub = wd.interface;
            if (wd.connected) {
                sub += " · Connected";
                if (wd.speedMbps > 0) sub += " · " + std::to_string(wd.speedMbps) + " Mb/s";
            } else if (!wd.carrier) {
                sub += " · Cable unplugged";
            } else {
                sub += " · Disconnected";
            }
            const float trailingW = (!wd.connPath.empty() ? 52.f : 0.f) + 124.f;
            listRow(ui_, "wired/row/" + wd.devicePath, {x + 4, y + 4, w - 8, 56},
                    {.icon = wd.usbTethered ? "usb" : "lan",
                     .text = wd.connName,
                     .supportingText = sub,
                     .checked = wd.connected,
                     .trailingWidth = trailingW,
                     .flags = kNoHover});
            if (!wd.connPath.empty()) {
                iconButton(ui_, "net/cfg/open/" + wd.connPath, x + w - 172, y + 12,
                           {.icon = "tune", .variant = cfgOpen ? Variant::Tonal : Variant::Standard,
                            .checkable = true, .checked = cfgOpen, .size = 40, .tip = "IP & DNS settings"});
            }
            pillButton(ui_, "wired/toggle/" + wd.devicePath, x + w - 120, y + 16,
                       {.text = wd.connected ? "Disconnect" : "Connect",
                        .variant = wd.connected ? PillVariant::Tonal : PillVariant::Filled,
                        .zoomHover = true,
                        .enabled = !readOnly_ && (wd.connected || wd.carrier)});
            y += 64.f;
            if (cfgOpen) drawNetConfigPanel(x, y, w);
            y += 8.f;
        }
    }

    // ── VPN ──
    y += 16.f;
    section("vpn", stillwater::i18n::tr("settings.section.wifi.vpn", "VPN"), x, y, w);
    const auto &ts = status_.tailscale;
    if (ts.available) {
        const bool tsRunning = ts.state == "Running";
        card({x, y, w, 64});
        std::string tsSub = ts.state;
        if (tsRunning && !ts.selfIp.empty()) tsSub = ts.selfIp + (ts.tailnet.empty() ? "" : " · " + ts.tailnet) + " · " + std::to_string(ts.peersOnline) + " peers online";
        listRow(ui_, "vpn/tailscale", {x + 4, y + 4, w - 8, 56},
                {.icon = "vpn_lock",
                 .text = ts.self.empty() ? "Tailscale" : "Tailscale (" + ts.self + ")",
                 .supportingText = tsSub,
                 .checked = tsRunning,
                 .zoomHover = true,
                 .enabled = !readOnly_,
                 .trailingWidth = 64});
        toggleSwitch(ui_, "vpn/tailscale/sw", x + w - 64, y + 18, tsRunning, !readOnly_, false);
        y += 72.f;
    }
    if (!n.vpns.empty()) {
        for (const auto &vpn : n.vpns) {
            const bool cfgOpen = netCfgPath_ == vpn.connPath;
            card({x, y, w, 64.f + (cfgOpen ? netConfigPanelHeight(netCfgDraft_, netCfgError_) : 0.f)});
            std::string sub = vpn.active ? "Connected" : vpn.connecting ? "Connecting…" : vpn.serviceType.empty() ? "Disconnected" : vpn.serviceType;
            if (vpn.active && !vpn.config.activeIpv4.empty()) sub += " · " + vpn.config.activeIpv4;
            listRow(ui_, "vpn/row/" + vpn.connPath, {x + 4, y + 4, w - 8, 56},
                    {.icon = "vpn_key",
                     .text = vpn.id,
                     .supportingText = sub,
                     .checked = vpn.active,
                     .trailingWidth = 116,
                     .flags = kNoHover});
            iconButton(ui_, "net/cfg/open/" + vpn.connPath, x + w - 116, y + 12,
                       {.icon = "tune", .variant = cfgOpen ? Variant::Tonal : Variant::Standard,
                        .checkable = true, .checked = cfgOpen, .size = 40, .tip = "DNS & IP settings"});
            toggleSwitch(ui_, "vpn/toggle/" + vpn.connPath, x + w - 64, y + 18, vpn.active || vpn.connecting, !readOnly_, true);
            y += 64.f;
            if (cfgOpen) drawNetConfigPanel(x, y, w);
            y += 8.f;
        }
    } else if (!ts.available) {
        card({x, y, w, 72});
        row("vpn/empty", "No VPNs configured",
            "NetworkManager VPN profiles (OpenVPN, WireGuard) and Tailscale appear here.",
            "vpn_lock", x, y, w);
        y += 28.f;
    }

    y += 16.f;
    dataUsage(x, y, w);
}
sk_sp<SkImage> App::appIcon(const std::string &iconPath, int &budget) {
    if (iconPath.empty()) return nullptr;
    if (const auto it = appIcons_.find(iconPath); it != appIcons_.end()) return it->second;
    if (budget <= 0) {
        ui_.wake();
        return nullptr;
    }
    --budget;
    sk_sp<SkImage> img = loadIconFile(iconPath, 56);
    appIcons_[iconPath] = img;
    return img;
}
void App::dataUsage(float x, float &y, float w) {
    const auto &p = ui_.pal();
    section("data", "Data usage", x, y, w);
    const auto subLines = wrap(ui_, "Network data each app sends and receives via the network monitor service (local traffic excluded).", type::bodySmall, w - 8, 2);
    if (!subLines.empty()) {
        lines(ui_, subLines, x + 4, y + 10, 16, type::bodySmall, p.colorOnSurfaceVariant);
        y += 8.f + 16.f * float(subLines.size());
    }

    if (!net_.available) {
        const auto hint = netmonHint();
        const bool hasCmd = hint.command[0] != '\0';
        card({x, y, w, hasCmd ? 92.f : 72.f});
        row("data/unavailable", hint.title, hint.subtitle, "error", x, y, w);
        if (hasCmd) {
            commandLink(ui_, "cmd/netmon", x + 48.f, y - 2.f, w - 64.f, hint.command);
            y += 44;
        } else {
            y += 24;
        }
    } else {
        std::string activeStr;
        if (net_.now.empty()) {
            activeStr = "Nothing is transferring right now.";
        } else {
            const size_t limit = std::min<size_t>(net_.now.size(), 4);
            for (size_t i = 0; i < limit; ++i) {
                if (i > 0) activeStr += " · ";
                activeStr += net_.now[i].name + ": " + NetUsage::formatRate(net_.now[i].rxRate)
                           + " down, " + NetUsage::formatRate(net_.now[i].txRate) + " up";
            }
        }
        const Font infoFont = type::bodyMedium.px(13);
        const auto activeLines = wrap(ui_, activeStr, infoFont, w - 40, 3);
        const auto holdLines = net_.transferHolders.empty()
            ? std::vector<std::string>{}
            : wrap(ui_, "Waiting for " + net_.transferHolders + " before suspending when idle.", infoFont, w - 40, 2);
        const float cardH = 88.f + 18.f * float(activeLines.size()) + (holdLines.empty() ? 0.f : 6.f + 18.f * float(holdLines.size()));
        card({x, y, w, cardH});

        const Font rateFont = type::headlineMedium.px(26).bold(600).tnum();
        const float col2 = std::max(x + 240.f, x + w * 0.42f);
        glyph(ui_, "south", x + 28, y + 32, 22, p.colorOnSurfaceVariant);
        text(ui_, NetUsage::formatRate(net_.rxRate), x + 44, y + 41, rateFont, p.colorOnSurface);
        label(ui_, "Receiving", {x + 20, y + 48, 180, 18}, type::bodySmall, p.colorOnSurfaceVariant);

        glyph(ui_, "north", col2 + 8, y + 32, 22, p.colorOnSurfaceVariant);
        text(ui_, NetUsage::formatRate(net_.txRate), col2 + 24, y + 41, rateFont, p.colorOnSurface);
        label(ui_, "Sending", {col2, y + 48, 180, 18}, type::bodySmall, p.colorOnSurfaceVariant);

        const float nextBase = lines(ui_, activeLines, x + 20, y + 84, 18, infoFont, p.colorOnSurfaceVariant);
        if (!holdLines.empty()) lines(ui_, holdLines, x + 20, nextBase + 24, 18, infoFont, p.primary);
        y += cardH + 16;
    }

    const std::vector<Segment> rangeOpts = {{"1", "Today"}, {"7", "7 days"}, {"30", "30 days"}};
    const float segW = segmentedWidth(ui_, rangeOpts);
    label(ui_, "Apps", {x + 4, y, std::max(0.f, w - segW - 16), 36}, type::titleMedium, p.primary);
    segmented(ui_, "data/range", x + w - segW, y, rangeOpts, dataRange_, true);
    y += 40;

    const int rangeDays = std::max(1, std::atoi(dataRange_.c_str()));
    const auto rows = NetUsage::usage(net_, rangeDays);
    double totalRx = 0, totalTx = 0;
    for (const auto &r : rows) { totalRx += r.rx; totalTx += r.tx; }
    label(ui_, NetUsage::formatBytes(totalRx) + " received · " + NetUsage::formatBytes(totalTx) + " sent",
          {x + 4, y, w - 8, 22}, type::bodySmall, p.colorOnSurfaceVariant);
    y += 28;

    if (rangeDays > 1) {
        const auto days = NetUsage::daily(net_, rangeDays);
        double maxDay = 0;
        for (const auto &d : days) maxDay = std::max(maxDay, d.rx + d.tx);
        if (!days.empty() && maxDay > 0) {
            card({x, y, w, 112});
            const float bx = x + 16, by = y + 14, bw = w - 32, bh = 68, gap = 3.f;
            const float barW = std::max(1.f, (bw - gap * float(days.size() - 1)) / float(days.size()));
            for (size_t i = 0; i < days.size(); ++i) {
                const auto &d = days[i];
                const double total = d.rx + d.tx;
                const float barH = total > 0 ? std::max(2.f, bh * float(total / maxDay)) : 0.f;
                const float barX = bx + float(i) * (barW + gap);
                const float rad = std::min(3.f, barW / 2.f);
                const std::string barId = "data/day/" + d.day;
                ui_.hit(barId, {barX, by, barW, bh}, rad, kNoHover);
                const bool hov = ui_.over(barId);
                if (barH > 0) {
                    const auto col = i + 1 == days.size() ? p.primary : fade(p.primary, hov ? 0.72f : 0.45f);
                    fill(ui_, {barX, by + bh - barH, barW, barH}, rad, col);
                }
                ui_.tip(barId, d.tipLabel + ": " + NetUsage::formatBytes(d.rx) + " received, " + NetUsage::formatBytes(d.tx) + " sent");
            }
            label(ui_, days.front().shortLabel, {bx, by + bh + 6, 120, 18}, type::labelSmall, p.colorOnSurfaceVariant);
            label(ui_, "Today", {bx + bw - 80, by + bh + 6, 80, 18}, type::labelSmall, p.colorOnSurfaceVariant, Align::Right);
            y += 128;
        }
    }

    if (rows.empty()) {
        card({x, y, w, 72});
        row("data/empty", "No data use recorded yet",
            net_.available ? "Figures build up every couple of seconds." : "This fills in once the network monitor is running.",
            "hourglass_empty", x, y, w);
        y += 24;
    } else {
        const float rowH = 60.f;
        const double maxRow = rows.front().rx + rows.front().tx;
        card({x, y, w, float(rows.size()) * rowH + 8.f});
        float ry = y + 4.f;
        int iconBudget = 4;
        const Font totFont = type::bodyMedium.px(13).tnum();
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto &r = rows[i];
            if (i > 0) fill(ui_, {x + 16, ry, w - 32, 1}, 0, fade(p.outlineVariant, 0.6f));
            if (const sk_sp<SkImage> img = appIcon(r.iconPath, iconBudget)) {
                ui_.canvas()->drawImageRect(img, SkRect::MakeXYWH(x + 18, ry + (rowH - 28.f) / 2.f, 28, 28),
                                             SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
            } else {
                glyph(ui_, "apps", x + 32, ry + rowH / 2.f, 22, p.colorOnSurfaceVariant);
            }
            const float cx = x + 60, cw = std::max(0.f, w - 78);
            const std::string totStr = NetUsage::formatBytes(r.rx + r.tx);
            const float totW = textWidth(ui_, totStr, totFont);
            text(ui_, elided(ui_, r.name, type::bodyMedium, std::max(0.f, cw - totW - 12)), cx, ry + 21, type::bodyMedium, p.colorOnSurface);
            text(ui_, totStr, cx + cw, ry + 21, totFont, p.colorOnSurface, Align::Right);

            fill(ui_, {cx, ry + 29, cw, 4}, 2, p.surfaceContainerHighest);
            const float fillW = maxRow > 0 ? std::max(2.f, cw * float((r.rx + r.tx) / maxRow)) : 0.f;
            if (fillW > 0) fill(ui_, {cx, ry + 29, fillW, 4}, 2, p.primary);

            const std::string sub = NetUsage::formatBytes(r.rx) + " received · " + NetUsage::formatBytes(r.tx) + " sent";
            text(ui_, elided(ui_, sub, type::bodySmall, cw), cx, ry + 49, type::bodySmall, p.colorOnSurfaceVariant);
            ry += rowH;
        }
        y += float(rows.size()) * rowH + 24.f;
    }

    const PillSpec clearSpec{.text = "Clear history", .icon = "delete_sweep", .variant = PillVariant::Tonal, .zoomHover = true, .enabled = !rows.empty() && !readOnly_};
    const float bw = pillWidth(ui_, clearSpec);
    pillButton(ui_, "data/clear", x + w - bw, y, clearSpec);
    y += 56;
}
}
