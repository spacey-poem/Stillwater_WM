#include "services/backends.hpp"
#include "services/ui_service.hpp"
#include "services/sdbus.hpp"
#include "ui/kit/controls.hpp"

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace stillwater::svc;

namespace stillwater::svc {
uint64_t monoMs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec) / 1000000;
}
BusState::~BusState() {
    sd_bus_slot_unref(btAgentSlot);
    if (btAgentMsg) sd_bus_message_unref(btAgentMsg);
    if (sys) sd_bus_flush_close_unref(sys);
    if (user) sd_bus_flush_close_unref(user);
}
}

namespace {

void check(bool condition, const std::string &msg) {
    if (!condition) {
        std::cerr << "FAIL: " << msg << "\n";
        std::exit(1);
    }
    std::cout << "  ✓ " << msg << "\n";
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

// Simulated Settings UI row representation
struct UiRow {
    std::string icon;
    std::string title;
    std::string subtitle;
    std::string actionId;
    std::string actionLabel;
    bool actionTonal = false;
};

UiRow formatDeviceRow(const BtDevice &d, bool powered) {
    const bool hasRealName = !d.name.empty() && !isAddressString(d.name) && d.name != d.address;
    const std::string fallback = fallbackDeviceTitle(d.icon);
    const std::string title = hasRealName ? d.name : (!fallback.empty() ? fallback : d.address);
    std::string sub = hasRealName ? d.address : (!fallback.empty() ? (d.address + " · Ready to pair") : "Pair to connect");
    if (!d.error.empty()) sub = "Failed: " + d.error;
    else if (!d.state.empty()) sub = d.state + "…";

    UiRow r;
    r.icon = deviceIcon(d.icon, title);
    r.title = title;
    r.subtitle = sub;

    if (d.paired) {
        r.actionId = "bt/device/" + d.path;
        r.actionLabel = d.connected ? "Disconnect" : "Connect";
    } else {
        if (d.state == "pairing" || d.state == "connecting") {
            r.actionId = "bt/dev/cancel/" + d.path;
            r.actionLabel = "Cancel";
            r.actionTonal = true;
        } else {
            r.actionId = "bt/dev/pair/" + d.path;
            r.actionLabel = "Pair";
            r.actionTonal = false;
        }
    }
    return r;
}

// Simulated App Event Dispatcher
struct MockApp {
    Bluetooth status;
    std::string forgetPath;
    std::string forgetName;
    std::vector<Command> sentCommands;
    bool dirty = false;

    void send(Command c) {
        sentCommands.push_back(std::move(c));
    }

    void handleEvent(const std::string &id, const std::string &password = "") {
        std::string tail;
        if (id.rfind("bt/dev/pair/", 0) == 0) {
            tail = id.substr(12);
            send({Command::BtPair, tail});
        } else if (id.rfind("bt/dev/cancel/", 0) == 0) {
            tail = id.substr(14);
            send({Command::BtPairReject, tail});
        } else if (id == "bt/dialog/pair/cancel" || id == "bt/pair/cancel") {
            if (status.pairingRequest.active) {
                send({Command::BtPairReject, status.pairingRequest.path});
                status.pairingRequest.active = false;
            }
            dirty = true;
        } else if (id == "bt/dialog/pair/confirm" || id == "bt/dialog/pair/ok" || id == "bt/pair/ok" || id == "bt/pair/confirm") {
            if (status.pairingRequest.active) {
                send({Command::BtPairAccept, status.pairingRequest.path, password});
                status.pairingRequest.active = false;
            }
            dirty = true;
        } else if (id == "bt/overlay/scrim") {
            if (!forgetPath.empty()) {
                forgetPath.clear();
                forgetName.clear();
                dirty = true;
            } else if (status.pairingRequest.active) {
                send({Command::BtPairReject, status.pairingRequest.path});
                status.pairingRequest.active = false;
                dirty = true;
            }
        } else if (id == "bt/forget/confirm") {
            if (!forgetPath.empty()) {
                send({Command::BtForget, forgetPath});
                forgetPath.clear();
                forgetName.clear();
                dirty = true;
            }
        } else if (id == "bt/forget/cancel") {
            forgetPath.clear();
            forgetName.clear();
            dirty = true;
        }
    }

    void handleEscape() {
        if (!forgetPath.empty()) { forgetPath.clear(); forgetName.clear(); dirty = true; return; }
        if (status.pairingRequest.active) { handleEvent("bt/dialog/pair/cancel"); return; }
    }
};

void runUnitTests() {
    std::cout << "\n[TEST SUITE 1] Name Resolution & Fallbacks\n";
    {
        // Friendly name present
        BtDevice d1{.path = "/org/bluez/hci0/dev_01", .address = "00:11:22:33:44:55", .name = "HP Bluetooth Mouse X4000b", .icon = "input-mouse", .paired = false};
        auto r1 = formatDeviceRow(d1, true);
        check(r1.title == "HP Bluetooth Mouse X4000b", "Device with broadcast name uses friendly name");
        check(r1.subtitle == "00:11:22:33:44:55", "Subtitle is MAC address");
        check(r1.icon == "mouse", "Icon is mouse for HP mouse");
        check(r1.actionId == "bt/dev/pair//org/bluez/hci0/dev_01", "Pair action ID is bt/dev/pair/<path>");
        check(r1.actionLabel == "Pair", "Button label is Pair");

        // Mouse appearance with address name
        BtDevice d2{.path = "/org/bluez/hci0/dev_02", .address = "AA:BB:CC:DD:EE:FF", .name = "AA:BB:CC:DD:EE:FF", .icon = "input-mouse", .paired = false};
        auto r2 = formatDeviceRow(d2, true);
        check(r2.title == "Bluetooth Mouse", "Nameless mouse falls back to 'Bluetooth Mouse'");
        check(r2.subtitle == "AA:BB:CC:DD:EE:FF · Ready to pair", "Subtitle shows MAC and Ready to pair");
        check(r2.icon == "mouse", "Icon is mouse");

        // Keyboard appearance
        BtDevice d3{.path = "/org/bluez/hci0/dev_03", .address = "11:22:33:44:55:66", .name = "11-22-33-44-55-66", .icon = "input-keyboard", .paired = false};
        auto r3 = formatDeviceRow(d3, true);
        check(r3.title == "Bluetooth Keyboard", "Nameless keyboard falls back to 'Bluetooth Keyboard'");
        check(r3.icon == "keyboard", "Icon is keyboard");

        // Audio device
        BtDevice d4{.path = "/org/bluez/hci0/dev_04", .address = "22:33:44:55:66:77", .name = "Realme Buds", .icon = "audio-headset", .paired = true, .connected = true, .battery = 85};
        auto r4 = formatDeviceRow(d4, true);
        check(r4.title == "Realme Buds", "Audio device title");
        check(r4.icon == "headphones", "Icon is headphones");
        check(r4.actionLabel == "Disconnect", "Connected device action is Disconnect");
    }

    std::cout << "\n[TEST SUITE 2] Pairing Transition & Cancel Button\n";
    {
        // Device in pairing state
        BtDevice d{.path = "/org/bluez/hci0/dev_mouse", .address = "00:11:22:33:44:55", .name = "HP Mouse", .paired = false, .state = "pairing"};
        auto r = formatDeviceRow(d, true);
        check(r.subtitle == "pairing…", "Subtitle indicates pairing… in progress");
        check(r.actionLabel == "Cancel", "Button text switches from Pair to Cancel");
        check(r.actionId == "bt/dev/cancel//org/bluez/hci0/dev_mouse", "Action ID switches to bt/dev/cancel/<path>");
        check(r.actionTonal == true, "Cancel button uses Tonal variant");
    }

    std::cout << "\n[TEST SUITE 3] Event Dispatcher & Non-colliding IDs\n";
    {
        MockApp app;
        // 1. Click Pair on row
        app.handleEvent("bt/dev/pair//org/bluez/hci0/dev_mouse");
        check(!app.sentCommands.empty() && app.sentCommands.back().kind == Command::BtPair, "bt/dev/pair dispatches BtPair command");
        check(app.sentCommands.back().target == "/org/bluez/hci0/dev_mouse", "Target matches device path");

        // 2. Click Cancel on row
        app.handleEvent("bt/dev/cancel//org/bluez/hci0/dev_mouse");
        check(app.sentCommands.back().kind == Command::BtPairReject, "bt/dev/cancel dispatches BtPairReject command");
        check(app.sentCommands.back().target == "/org/bluez/hci0/dev_mouse", "Target matches device path");

        // 3. Remote pairing request dialog active
        app.status.pairingRequest = {
            .path = "/org/bluez/hci0/dev_phone",
            .name = "Test Phone",
            .kind = "confirm",
            .code = "492015",
            .active = true
        };

        // Click Cancel in modal dialog
        app.handleEvent("bt/dialog/pair/cancel");
        check(app.sentCommands.back().kind == Command::BtPairReject, "bt/dialog/pair/cancel rejects pairing");
        check(!app.status.pairingRequest.active, "Dialog active state is immediately cleared to false");

        // Reactivate and test Confirm
        app.status.pairingRequest.active = true;
        app.handleEvent("bt/dialog/pair/confirm");
        check(app.sentCommands.back().kind == Command::BtPairAccept, "bt/dialog/pair/confirm accepts pairing");
        check(!app.status.pairingRequest.active, "Dialog active state is immediately cleared to false");

        // Reactivate and test Scrim click
        app.status.pairingRequest.active = true;
        app.handleEvent("bt/overlay/scrim");
        check(app.sentCommands.back().kind == Command::BtPairReject, "Clicking backdrop scrim rejects pairing");
        check(!app.status.pairingRequest.active, "Dialog active state cleared by scrim click");

        // Reactivate and test Escape key
        app.status.pairingRequest.active = true;
        app.handleEscape();
        check(app.sentCommands.back().kind == Command::BtPairReject, "Pressing Escape rejects pairing");
        check(!app.status.pairingRequest.active, "Dialog active state cleared by Escape");
    }

    std::cout << "\n[TEST SUITE 4] Forget Device Confirmation Dialog\n";
    {
        MockApp app;
        app.forgetPath = "/org/bluez/hci0/dev_dell";
        app.forgetName = "Dell Mouse MS5120W";

        // Click Cancel
        app.handleEvent("bt/forget/cancel");
        check(app.forgetPath.empty(), "Forget dialog cancel clears target path");
        check(app.sentCommands.empty(), "No command sent on forget cancel");

        // Re-open and Confirm
        app.forgetPath = "/org/bluez/hci0/dev_dell";
        app.forgetName = "Dell Mouse MS5120W";
        app.handleEvent("bt/forget/confirm");
        check(app.sentCommands.back().kind == Command::BtForget, "Forget confirm sends BtForget command");
        check(app.sentCommands.back().target == "/org/bluez/hci0/dev_dell", "Target matches forgotten device path");
        check(app.forgetPath.empty(), "Forget path cleared after confirmation");
    }

    std::cout << "\nAll Unit Tests Passed Successfully!\n";
}

void runLiveInspection(bool activeScan) {
    std::cout << "\n=========================================\n";
    std::cout << "        LIVE BLUETOOTH UI INSPECTION       \n";
    std::cout << "=========================================\n";

    BusState st;
    int r = sd_bus_open_system(&st.sys);
    if (r < 0) {
        std::cerr << "Cannot connect to System D-Bus: " << strerror(-r) << "\n";
        return;
    }

    readBluetooth(st);
    std::cout << "Adapter Path:        " << (st.adapter.empty() ? "(none)" : st.adapter) << "\n";
    std::cout << "Adapter Name:        " << st.status.bluetooth.adapterName << "\n";
    std::cout << "Radio Powered:       " << (st.status.bluetooth.powered ? "YES (On)" : "NO (Off)") << "\n";
    std::cout << "Discoverable:        " << (st.status.bluetooth.discoverable ? "YES (Visible to others)" : "NO") << "\n";
    std::cout << "Discovering (Scan):  " << (st.status.bluetooth.discovering ? "ACTIVE (Scanning)" : "IDLE") << "\n";
    std::cout << "Connected Devices:   " << st.status.bluetooth.connected << "\n";

    if (activeScan) {
        std::cout << "\n--> Initiating 6-second active discovery lease (BtScan)...\n";
        bluetoothCommand(st, {Command::BtScan, {}, {}, 0, true});
        for (int i = 0; i < 6; ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            while (sd_bus_process(st.sys, nullptr) > 0) {}
            readBluetooth(st);
            std::cout << "    [" << (i + 1) << "s] scanning... "
                      << st.status.bluetooth.devices.size() << " total devices in BlueZ\n";
        }
    }

    std::cout << "\n── How the Settings UI Renders These Devices ──\n\n";

    int pairedCount = 0;
    std::cout << "┌─ PAIRED DEVICES ────────────────────────────────────────────────────────┐\n";
    for (const auto &d : st.status.bluetooth.devices) {
        if (!d.paired) continue;
        pairedCount++;
        auto row = formatDeviceRow(d, st.status.bluetooth.powered);
        std::cout << "│ [" << std::left << std::setw(12) << row.icon << "] "
                  << std::setw(28) << row.title.substr(0, 27) << " "
                  << std::setw(20) << row.subtitle.substr(0, 19) << " "
                  << "[" << row.actionLabel << "] │\n";
    }
    if (pairedCount == 0) {
        std::cout << "│  (No paired devices)                                                    │\n";
    }
    std::cout << "└─────────────────────────────────────────────────────────────────────────┘\n\n";

    int nearbyCount = 0;
    std::cout << "┌─ NEARBY / AVAILABLE DEVICES ────────────────────────────────────────────┐\n";
    for (const auto &d : st.status.bluetooth.devices) {
        if (d.paired) continue;
        nearbyCount++;
        auto row = formatDeviceRow(d, st.status.bluetooth.powered);
        std::cout << "│ [" << std::left << std::setw(12) << row.icon << "] "
                  << std::setw(28) << row.title.substr(0, 27) << " "
                  << std::setw(20) << row.subtitle.substr(0, 19) << " "
                  << "[" << row.actionLabel << "] │\n";
    }
    if (nearbyCount == 0) {
        std::cout << "│  " << (st.status.bluetooth.discovering ? "Scanning for nearby devices in pairing mode…" : "No devices found (Click Scan to discover)") << "    │\n";
        std::cout << "│  Hint: Put peripheral into pairing mode (hold connect button until LED blinks). │\n";
    }
    std::cout << "└─────────────────────────────────────────────────────────────────────────┘\n";

    if (activeScan) {
        bluetoothCommand(st, {Command::BtScan, {}, {}, 0, false});
        while (sd_bus_process(st.sys, nullptr) > 0) {}
    }
}

} // namespace

int main(int argc, char **argv) {
    bool live = false;
    bool scan = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--live") live = true;
        else if (arg == "--scan") { live = true; scan = true; }
        else if (arg == "--help") {
            std::cout << "Usage: settings-bluetooth-test [--live] [--scan]\n";
            std::cout << "  (no args): Runs full UI unit tests (fast, automated)\n";
            std::cout << "  --live   : Queries live system BlueZ and dumps formatted UI components\n";
            std::cout << "  --scan   : Runs active 6-second Bluetooth discovery and renders UI output\n";
            return 0;
        }
    }

    runUnitTests();
    if (live) runLiveInspection(scan);
    return 0;
}
