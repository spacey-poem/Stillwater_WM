#include "app.hpp"
#include "util/i18n.hpp"
#include <algorithm>
#include <cctype>

namespace settings {
using namespace kit;

namespace {
std::string deviceIcon(const std::string &icon, const std::string &name) {
    std::string s = icon;
    for (char c : name) s += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (s.find("head") != std::string::npos || s.find("earbud") != std::string::npos ||
        s.find("airpod") != std::string::npos || s.find("buds") != std::string::npos ||
        s.find("wh-") != std::string::npos || s.find("wf-") != std::string::npos) return "headphones";
    if (s.find("audio") != std::string::npos || s.find("speaker") != std::string::npos ||
        s.find("sound") != std::string::npos || s.find("boom") != std::string::npos) return "speaker";
    if (s.find("mouse") != std::string::npos || s.find("trackpad") != std::string::npos ||
        s.find("ms5120") != std::string::npos || s.find("logi") != std::string::npos ||
        s.find("mx master") != std::string::npos || s.find("anywhere") != std::string::npos) return "mouse";
    if (s.find("keyboard") != std::string::npos || s.find("keychron") != std::string::npos ||
        s.find("kbd") != std::string::npos) return "keyboard";
    if (s.find("phone") != std::string::npos || s.find("pixel") != std::string::npos ||
        s.find("iphone") != std::string::npos || s.find("galaxy") != std::string::npos ||
        s.find("vivo") != std::string::npos || s.find("oppo") != std::string::npos ||
        s.find("oneplus") != std::string::npos || s.find("xiaomi") != std::string::npos ||
        s.find("redmi") != std::string::npos || s.find("realme") != std::string::npos ||
        s.find("motorola") != std::string::npos || s.find("moto") != std::string::npos ||
        s.find("huawei") != std::string::npos || s.find("honor") != std::string::npos ||
        s.find("sony") != std::string::npos || s.find("xperia") != std::string::npos ||
        s.find("asus") != std::string::npos || s.find("nokia") != std::string::npos ||
        s.find("android") != std::string::npos || s.find("mobile") != std::string::npos) return "smartphone";
    if (s.find("watch") != std::string::npos || s.find("band") != std::string::npos ||
        s.find("bip") != std::string::npos) return "watch";
    if (s.find("laptop") != std::string::npos || s.find("macbook") != std::string::npos ||
        s.find("thinkpad") != std::string::npos || s.find("vivobook") != std::string::npos) return "laptop";
    if (s.find("computer") != std::string::npos || s.find("desktop") != std::string::npos) return "desktop_windows";
    if (s.find("gaming") != std::string::npos || s.find("gamepad") != std::string::npos ||
        s.find("controller") != std::string::npos || s.find("joy") != std::string::npos) return "sports_esports";
    return "bluetooth";
}

std::string mask(const std::string &s) {
    std::string out;
    for (unsigned char c : s) if ((c & 0xc0) != 0x80) out += "•";
    return out;
}

bool isAddressString(const std::string &s) {
    if (s.size() == 17) {
        const char sep = s[2];
        if (sep == ':' || sep == '-' || sep == '_') {
            for (size_t k = 0; k < 17; ++k) {
                if (k % 3 == 2) {
                    if (s[k] != sep) return false;
                } else if (!std::isxdigit(static_cast<unsigned char>(s[k]))) {
                    return false;
                }
            }
            return true;
        }
    }
    return false;
}

std::string fallbackDeviceTitle(const std::string &icon) {
    if (icon == "input-mouse") return "Bluetooth Mouse";
    if (icon == "input-keyboard") return "Bluetooth Keyboard";
    if (icon == "input-gaming") return "Game Controller";
    if (icon == "audio-headset" || icon == "audio-card" || icon == "headphones") return "Audio Device";
    if (icon == "phone" || icon == "smartphone") return "Phone";
    if (icon == "computer" || icon == "laptop") return "Computer";
    if (icon == "watch") return "Smartwatch";
    return "";
}
}  // namespace

void App::bluetooth(float x, float &y, float w) {
    const auto &bt = status_.bluetooth;
    section("bluetooth", "Bluetooth", x, y, w);

    // ── Primary Radio Switch ──
    card({x, y, w, 68});
    const std::string powerSub = !bt.available ? "No Bluetooth adapter available"
        : !bt.powered ? "Turn on Bluetooth to connect to devices"
        : bt.discoverable ? ("Discoverable as \"" + (bt.adapterName.empty() ? "this device" : bt.adapterName) + "\"")
        : "On";
    listRow(ui_, "bt/power", {x + 4, y + 4, w - 8, 60}, {
        .icon = bt.powered ? "bluetooth" : "bluetooth_disabled",
        .text = "Bluetooth",
        .supportingText = powerSub,
        .zoomHover = true,
        .enabled = bt.available,
        .trailingWidth = 64
    });
    toggleSwitch(ui_, "bt/power/switch", x + w - 64, y + 20, bt.powered, bt.available, false);
    y += 84;

    // ── Paired Devices ──
    label(ui_, "Paired devices", {x + 4, y, w - 8, 32}, type::titleMedium, ui_.pal().primary);
    y += 38;

    bool anyPaired = false;
    for (const auto &d : bt.devices) if (d.paired) {
        anyPaired = true;
        card({x, y, w, 64});
        std::string state;
        if (!d.error.empty()) state = "Failed: " + d.error;
        else if (!d.state.empty()) state = d.state + "…";
        else if (d.connected) {
            state = "Connected";
            if (d.battery >= 0) state += " · " + std::to_string(d.battery) + "% battery";
        } else {
            state = "Saved";
        }

        const bool hasRealName = !d.name.empty() && !isAddressString(d.name) && d.name != d.address;
        const std::string title = hasRealName ? d.name : d.address;

        listRow(ui_, "bt/row/" + d.path, {x + 4, y + 4, w - 8, 56}, {
            .icon = deviceIcon(d.icon, title),
            .text = title,
            .supportingText = state,
            .trailingWidth = 200,
            .flags = kNoHover
        });

        PillSpec connSpec{
            .text = d.connected ? "Disconnect" : "Connect",
            .variant = d.connected ? PillVariant::Outlined : PillVariant::Tonal,
            .zoomHover = true,
            .enabled = bt.powered && d.state.empty()
        };
        const float connW = pillWidth(ui_, connSpec);

        PillSpec forgetSpec{
            .text = "Forget",
            .variant = PillVariant::Text,
            .zoomHover = true,
            .enabled = bt.powered && d.state.empty()
        };
        const float forgetW = pillWidth(ui_, forgetSpec);

        pillButton(ui_, "bt/device/" + d.path, x + w - connW - forgetW - 24, y + 16, connSpec);
        pillButton(ui_, "bt/forget/prompt/" + d.path, x + w - forgetW - 12, y + 16, forgetSpec);
        y += 72;
    }

    if (!anyPaired) {
        card({x, y, w, 72});
        row("bt/empty", stillwater::i18n::tr("settings.bt.noPaired", "No paired devices"),
            stillwater::i18n::tr("settings.bt.noPaired.desc", "Scan below to find and pair new devices."), "devices", x, y, w);
        y += 32;
    }
    y += 20;

    // ── Nearby / Discovered Devices ──
    const bool scanning = bt.discovering;
    label(ui_, stillwater::i18n::tr("settings.bt.nearby", "Nearby devices"), {x + 4, y, w - 160, 32}, type::titleMedium, ui_.pal().primary);

    PillSpec scanSpec{
        .text = scanning ? stillwater::i18n::tr("common.stop", "Stop") : stillwater::i18n::tr("common.scan", "Scan"),
        .icon = scanning ? "stop" : "refresh",
        .variant = PillVariant::Tonal,
        .zoomHover = true,
        .enabled = bt.powered
    };
    const float scanW = pillWidth(ui_, scanSpec);
    pillButton(ui_, "bt/scan/toggle", x + w - scanW - 8, y, scanSpec);
    y += 42;

    bool nearbyAny = false;
    for (const auto &d : bt.devices) if (!d.paired) {
        nearbyAny = true;
        card({x, y, w, 64});
        const bool hasRealName = !d.name.empty() && !isAddressString(d.name) && d.name != d.address;
        const std::string fallback = fallbackDeviceTitle(d.icon);
        const std::string title = hasRealName ? d.name : (!fallback.empty() ? fallback : d.address);
        std::string sub = hasRealName ? d.address : (!fallback.empty() ? (d.address + " · Ready to pair") : "Pair to connect");
        if (!d.error.empty()) sub = "Failed: " + d.error;
        else if (!d.state.empty()) sub = d.state + "…";

        listRow(ui_, "bt/nearby/" + d.path, {x + 4, y + 4, w - 8, 56}, {
            .icon = deviceIcon(d.icon, title),
            .text = title,
            .supportingText = sub,
            .trailingWidth = 110,
            .flags = kNoHover
        });

        if (d.state == "pairing" || d.state == "connecting") {
            PillSpec cancelSpec{
                .text = "Cancel",
                .variant = PillVariant::Tonal,
                .zoomHover = true,
                .enabled = true
            };
            pillButton(ui_, "bt/dev/cancel/" + d.path, x + w - pillWidth(ui_, cancelSpec) - 12, y + 16, cancelSpec);
        } else {
            PillSpec pairSpec{
                .text = "Pair",
                .variant = PillVariant::Filled,
                .zoomHover = true,
                .enabled = bt.powered
            };
            pillButton(ui_, "bt/dev/pair/" + d.path, x + w - pillWidth(ui_, pairSpec) - 12, y + 16, pairSpec);
        }
        y += 72;
    }

    if (!nearbyAny) {
        card({x, y, w, 72});
        row("bt/nearby/empty",
            scanning ? "Searching for devices…" : "No devices found",
            scanning ? "Make sure the device is turned on, nearby, and in pairing mode."
                     : "Click Scan to discover nearby Bluetooth devices.",
            scanning ? "bluetooth_searching" : "devices", x, y, w);
        y += 32;
    }
    y += 16;
}

void App::bluetoothOverlay() {
    const auto &bt = status_.bluetooth;
    const bool isPairing = bt.pairingRequest.active;
    const bool isForget = !forgetPath_.empty();
    if (!isPairing) pairAsked_.clear();
    if (!isPairing && !isForget) return;

    const Ui::Group told(ui_, "bt/dialog", kit::Role::Dialog);
    // Full window dimmed backdrop scrim
    const Box scrimBox{0, 0, float(wl_.width), float(wl_.height)};
    const float scrimA = ui_.ease("bt/overlay/scrim", 1.f, "standard", true);
    fill(ui_, scrimBox, 0, fade(ui_.pal().scrim, (ui_.pal().dark ? 0.65f : 0.40f) * scrimA));
    ui_.hit("bt/overlay/scrim", scrimBox, 0, kClick | kNoHover);

    if (isPairing) {
        const auto &req = bt.pairingRequest;
        const bool isInput = (req.kind == "pin" || req.kind == "passkey");
        const bool isDisplay = (req.kind == "display");
        const bool isConfirm = (req.kind == "confirm");
        if (const std::string asked = req.kind + req.path; isInput && pairAsked_ != asked) pairAsked_ = asked, focus(2);

        const float dlgW = std::min(460.f, float(wl_.width) - 40.f);
        const float dlgH = isInput ? 240.f : (isDisplay || isConfirm) ? 220.f : 190.f;
        const float dlgX = (float(wl_.width) - dlgW) / 2.f;
        const float dlgY = (float(wl_.height) - dlgH) / 2.f;
        const Box dlgBox{dlgX, dlgY, dlgW, dlgH};

        floating(dlgBox, ui_.pal().windowCard, scrimA, 1.f);
        ui_.hit("bt/overlay/dialog", dlgBox, radiusLg, kClick | kNoHover);

        // Header badge and title
        rect(ui_, {dlgX + 24, dlgY + 22, 40, 40}, 20, ui_.pal().secondaryContainer);
        glyph(ui_, "bluetooth", dlgX + 44, dlgY + 42, 22, ui_.pal().colorOnSecondaryContainer);

        label(ui_, isDisplay ? "Pairing Request" : "Pair with Device", {dlgX + 76, dlgY + 20, dlgW - 100, 24}, type::titleMedium, ui_.pal().colorOnSurface);
        label(ui_, req.name, {dlgX + 76, dlgY + 44, dlgW - 100, 20}, type::bodyMedium, ui_.pal().primary);

        std::string desc;
        if (req.kind == "confirm") desc = "Confirm the code below matches the one on the device:";
        else if (req.kind == "authorize") desc = req.name + " wants to pair with this computer.";
        else if (req.kind == "display") desc = "Type this code on the device, then press Enter:";
        else if (req.kind == "passkey") desc = "Enter the passkey shown on the device:";
        else if (req.kind == "pin") desc = "Enter the device PIN (often 0000 or 1234):";
        label(ui_, desc, {dlgX + 24, dlgY + 76, dlgW - 48, 22}, type::bodyMedium, ui_.pal().colorOnSurfaceVariant);

        if (isInput) {
            const Box b{dlgX + 24, dlgY + 108, dlgW - 48, 42};
            passwordBox_ = b;
            rect(ui_, b, radiusSm, ui_.pal().surface, focus_ == 2 ? 2.f : 1.f, focus_ == 2 ? ui_.pal().primary : ui_.pal().outlineVariant);
            ui_.hit("password", b, radiusSm);
            if (ui_.access()) ui_.describe("password", b, accessOf(password_, req.kind == "passkey" ? "Passkey" : "PIN", focus_ == 2, true));
            const auto full = password_.text.substr(0, password_.cursor) + preedit_ + password_.text.substr(password_.cursor);
            const std::string shown = mask(full);
            label(ui_, shown.empty() ? (req.kind == "passkey" ? "Enter passkey" : "Enter PIN") : shown,
                  b.inset(14, 0), type::bodyMedium, shown.empty() ? ui_.pal().colorOnSurfaceVariant : ui_.pal().colorOnSurface);
            if (focus_ == 2) {
                preedit(b.inset(14, 0), password_, true);
                if ((ui_.now() - password_.edited) / 500 % 2 == 0) {
                    const float caret = std::min(b.right() - 14.f, b.x + 14.f + textWidth(ui_, mask(password_.text.substr(0, password_.cursor)), type::bodyMedium));
                    fill(ui_, {caret, b.y + 11, 1.5f, 20}, 0, ui_.pal().primary);
                }
            }
            const PillSpec cancelSpec{.text = "Cancel", .variant = PillVariant::Text, .zoomHover = true};
            const PillSpec pairSpec{.text = "Pair", .variant = PillVariant::Filled, .zoomHover = true, .enabled = !password_.text.empty()};
            const float cancelW = pillWidth(ui_, cancelSpec);
            const float pairW = pillWidth(ui_, pairSpec);
            pillButton(ui_, "bt/dialog/pair/cancel", dlgX + dlgW - cancelW - pairW - 28.f, dlgY + dlgH - 46.f, cancelSpec);
            pillButton(ui_, "bt/dialog/pair/ok", dlgX + dlgW - pairW - 20.f, dlgY + dlgH - 46.f, pairSpec);
        } else if (isDisplay) {
            const Box codeBox{dlgX + 24, dlgY + 106, dlgW - 48, 44};
            fill(ui_, codeBox, radiusMd, ui_.pal().surfaceContainerHigh);
            label(ui_, req.code, codeBox, type::headlineMedium, ui_.pal().primary, Align::Center);
            const PillSpec cancelSpec{.text = "Cancel", .variant = PillVariant::Text, .zoomHover = true};
            pillButton(ui_, "bt/dialog/pair/cancel", dlgX + dlgW - pillWidth(ui_, cancelSpec) - 20.f, dlgY + dlgH - 46.f, cancelSpec);
        } else {
            if (!req.code.empty()) {
                const Box codeBox{dlgX + 24, dlgY + 106, dlgW - 48, 44};
                fill(ui_, codeBox, radiusMd, ui_.pal().surfaceContainerHigh);
                label(ui_, req.code, codeBox, type::headlineMedium, ui_.pal().primary, Align::Center);
            }
            const PillSpec cancelSpec{.text = "Cancel", .variant = PillVariant::Text, .zoomHover = true};
            const PillSpec confirmSpec{.text = "Pair", .variant = PillVariant::Filled, .zoomHover = true};
            const float cancelW = pillWidth(ui_, cancelSpec);
            const float confirmW = pillWidth(ui_, confirmSpec);
            pillButton(ui_, "bt/dialog/pair/cancel", dlgX + dlgW - cancelW - confirmW - 28.f, dlgY + dlgH - 46.f, cancelSpec);
            pillButton(ui_, "bt/dialog/pair/confirm", dlgX + dlgW - confirmW - 20.f, dlgY + dlgH - 46.f, confirmSpec);
        }
    } else if (isForget) {
        const float dlgW = std::min(440.f, float(wl_.width) - 40.f);
        const float dlgH = 200.f;
        const float dlgX = (float(wl_.width) - dlgW) / 2.f;
        const float dlgY = (float(wl_.height) - dlgH) / 2.f;
        const Box dlgBox{dlgX, dlgY, dlgW, dlgH};

        floating(dlgBox, ui_.pal().windowCard, scrimA, 1.f);
        ui_.hit("bt/overlay/dialog", dlgBox, radiusLg, kClick | kNoHover);

        // Header badge with warning / red tone & title
        rect(ui_, {dlgX + 24, dlgY + 22, 40, 40}, 20, ui_.pal().errorContainer);
        glyph(ui_, "bluetooth_disabled", dlgX + 44, dlgY + 42, 22, ui_.pal().colorOnErrorContainer);

        label(ui_, "Forget device?", {dlgX + 76, dlgY + 20, dlgW - 100, 24}, type::titleMedium, ui_.pal().colorOnSurface);
        label(ui_, forgetName_, {dlgX + 76, dlgY + 44, dlgW - 100, 20}, type::bodyMedium, ui_.pal().errorColor);

        label(ui_, "This device will be disconnected and forgotten. You will have to pair it again to reconnect.",
              {dlgX + 24, dlgY + 76, dlgW - 48, 44}, type::bodyMedium, ui_.pal().colorOnSurfaceVariant);

        const PillSpec cancelSpec{.text = "Cancel", .variant = PillVariant::Text, .zoomHover = true};
        const PillSpec forgetSpec{.text = "Forget device", .variant = PillVariant::Filled, .destructive = true, .zoomHover = true};
        const float cancelW = pillWidth(ui_, cancelSpec);
        const float forgetW = pillWidth(ui_, forgetSpec);
        pillButton(ui_, "bt/forget/cancel", dlgX + dlgW - cancelW - forgetW - 28.f, dlgY + dlgH - 46.f, cancelSpec);
        pillButton(ui_, "bt/forget/confirm", dlgX + dlgW - forgetW - 20.f, dlgY + dlgH - 46.f, forgetSpec);
    }
}

}  // namespace settings
