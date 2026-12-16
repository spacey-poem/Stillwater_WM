#include "power_prefs.hpp"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

std::string writeFile(const std::string &p, const std::string &body) {
    fs::create_directories(fs::path(p).parent_path());
    std::ofstream out(p, std::ios::trunc);
    out << body;
    return p;
}

}  // namespace

int main() {
    const std::string tmpRoot = (fs::temp_directory_path() / ("settings-power-test-" + std::to_string(::getpid()))).string();
    fs::create_directories(tmpRoot);

    // 1. Default values when power.conf does not exist.
    {
        const auto cfg = settings::readPowerConf(tmpRoot + "/missing.conf");
        assert(cfg.kbdDimTimeout == 20);
        assert(cfg.dimTimeout == 120);
        assert(cfg.dimBrightness == 10);
        assert(cfg.lockTimeout == 300);
        assert(cfg.dpmsTimeout == 330);
        assert(cfg.suspendTimeout == 900);
    }

    // 2. Round-trip + clamping + quoted values.
    {
        const std::string p = tmpRoot + "/power.conf";
        settings::PowerIdleConfig w{15, 0, 25, 600, 900, 1800, true};
        assert(settings::writePowerConf(w, p));
        const auto r = settings::readPowerConf(p);
        assert(r == w);

        writeFile(p, "MYSHELL_DIM_TIMEOUT=\"180\"\nMYSHELL_DIM_BRIGHTNESS=0\nMYSHELL_SUSPEND_TIMEOUT=999999\n");
        const auto clamped = settings::readPowerConf(p);
        assert(clamped.dimTimeout == 180);
        assert(clamped.dimBrightness == 1);
        assert(clamped.suspendTimeout == 86400);
    }

    // 3. TelemetryService.conf [transferHold] preservation of other sections.
    {
        const std::string p = tmpRoot + "/TelemetryService.conf";
        writeFile(p, "[General]\ninterval=5\n\n[transferHold]\nminRate=1024\nenabled=true\n\n[Other]\nfoo=bar\n");
        assert(settings::readTransferHoldEnabled(p) == true);
        assert(settings::writeTransferHoldEnabled(false, p));
        assert(settings::readTransferHoldEnabled(p) == false);
        std::ifstream in(p);
        std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(all.find("interval=5") != std::string::npos);
        assert(all.find("minRate=1024") != std::string::npos);
        assert(all.find("foo=bar") != std::string::npos);
    }

    // 4. Synthetic keyboard backlight sysfs dirs (leds and OpenRazer).
    {
        const std::string leds = tmpRoot + "/leds";
        writeFile(leds + "/chromeos::kbd_backlight/brightness", "50\n");
        writeFile(leds + "/chromeos::kbd_backlight/max_brightness", "100\n");
        const auto kb = settings::readKbdBacklight(leds);
        assert(kb.available);
        assert(kb.percent == 50);

        const std::string leds2 = tmpRoot + "/leds2";
        writeFile(leds2 + "/clevo::kbd-backlight/brightness", "2\n");
        writeFile(leds2 + "/clevo::kbd-backlight/max_brightness", "3\n");
        const auto kb2 = settings::readKbdBacklight(leds2);
        assert(kb2.available);
        assert(kb2.percent == 67);

        const std::string usbReal = tmpRoot + "/devices/pci0000:00/usb1/1-2/leds/hid::kbd_backlight";
        writeFile(usbReal + "/brightness", "10\n");
        writeFile(usbReal + "/max_brightness", "20\n");
        std::error_code symEc;
        fs::create_symlink(usbReal, leds2 + "/hid::kbd_backlight", symEc);
        assert(!symEc);
        const auto devs2 = settings::readKbdBacklights(leds2, {});
        assert(devs2.size() == 2);
        assert(devs2[0].label == "Built-in keyboard");
        assert(!devs2[0].external);
        assert(devs2[1].label == "External keyboard");
        assert(devs2[1].external);

        const std::string razer = tmpRoot + "/razerkbd";
        writeFile(razer + "/0003:1532:0235.0001/country", "0\n");
        writeFile(razer + "/0003:1532:0235.0003/matrix_brightness", "128\n");
        writeFile(razer + "/0003:1532:0235.0003/device_type", "Razer BlackWidow Lite\n");
        const auto rkb = settings::readKbdBacklight(leds, razer);
        assert(rkb.available);
        assert(rkb.percent == 50);
        assert(rkb.sysfsDir == razer + "/0003:1532:0235.0003");

        const auto allDevs = settings::readKbdBacklights(leds, razer);
        assert(allDevs.size() == 2);
        assert(allDevs[0].id == "0003:1532:0235.0003");
        assert(allDevs[0].label == "External keyboard");
        assert(allDevs[0].external);
        assert(allDevs[0].percent == 50);
        assert(allDevs[1].id == "chromeos::kbd_backlight");
        assert(allDevs[1].label == "Built-in keyboard");
        assert(!allDevs[1].external);
        assert(allDevs[1].percent == 50);
    }

    // 5. Duration formatting, conflict checks, and timer placeholder lookup.
    assert(settings::formatDuration(0) == "Never");
    assert(settings::formatDuration(30) == "30 s");
    assert(settings::formatDuration(120) == "2 min");
    assert(settings::formatDuration(3600) == "1 h");

    {
        settings::PowerIdleConfig ok{20, 120, 10, 300, 330, 900};
        assert(settings::idleConflictWarning(ok).empty());
        ok.dpmsTimeout = 300;
        assert(!settings::idleConflictWarning(ok).empty());
    }

    std::error_code ec;
    fs::remove_all(tmpRoot, ec);
    return 0;
}
