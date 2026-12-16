#pragma once

#include "pages.hpp"
#include "power_prefs.hpp"
#include "settingsd_client.hpp"
#include "services/ui_service.hpp"
#include "ui/kit/ui.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace settings {

namespace kit = stillwater::ui::kit;

// Capabilities a settings plugin may request from the host.
// Write capabilities are automatically withheld in --read-only mode.
enum PluginCap : uint32_t {
    CapNone         = 0,
    CapReadPower    = 1u << 0,
    CapWritePower   = 1u << 1,
    CapReadFan      = 1u << 2,
    CapWriteFan     = 1u << 3,
    CapTimers       = 1u << 4,
    CapNotify       = 1u << 5,
    CapKbdBacklight = 1u << 6,
    CapPowerProfile = 1u << 7,
    CapIdleConfig   = 1u << 8,
};

struct PluginPageSpec {
    std::string groupId;    // Target main group (e.g. "power")
    int position = 100;     // Requested order within group (lower = earlier; built-ins default to 100)
    std::string pageId;     // Unique page ID ([a-z0-9_-]+)
    std::string title;
    std::string subtitle;
    std::string iconName;   // Named kit glyph (e.g. "mode_fan")
    std::string iconSvg;    // Optional packed inline SVG (<svg ...>...</svg>); overrides iconName in sidebar
    std::vector<Section> sections;
};

// Capability-gated host interface exposed to settings plugins.
// Plugins never receive raw App*, wl_display*, or unrestricted settingsd access.
class SettingsHost {
public:
    virtual ~SettingsHost() = default;

    virtual bool isReadOnly() const = 0;
    virtual bool hasCap(uint32_t cap) const = 0;

    virtual void wake() = 0;
    virtual void notify(bool isError, const std::string &msg) = 0;
    virtual void section(const std::string &id, const std::string &title, float x, float &y, float w) = 0;
    virtual void card(kit::Box b) = 0;

    // Power / Battery / Idle / Backlight (gated by CapReadPower / CapWritePower / CapPowerProfile / CapIdleConfig / CapKbdBacklight)
    virtual const stillwater::svc::Battery &batteryInfo() const = 0;
    virtual const PowerIdleConfig &powerIdle() const = 0;
    virtual bool savePowerIdle(const PowerIdleConfig &cfg) = 0;
    virtual bool transferHold() const = 0;
    virtual bool setTransferHold(bool on) = 0;
    virtual const KbdBacklightState &kbdBacklight() const = 0;
    virtual const std::vector<stillwater::util::KbdBacklightDevice> &kbdBacklights() const = 0;
    virtual bool setKbdBacklightPercent(int pct, const std::string &deviceId = {}) = 0;
    virtual bool setPowerProfile(const std::string &profile) = 0;
    virtual bool setFanProfileLimit(const std::string &profile, double watts) = 0;
    virtual bool setFanClampBursts(bool on) = 0;
    virtual bool setFanTurbo(bool on) = 0;
    virtual bool setFanMaxPerfPct(int pct) = 0;

    // Timers (gated by CapTimers)
    virtual const TimersState &timers() const = 0;
    virtual void openTimerDialog(const std::string &timerKey) = 0;

    // Fan / Cooling (gated by CapReadFan / CapWriteFan; fanDo validates against allowlist)
    virtual const FanState &fan() const = 0;
    virtual bool fanDo(const std::string &cmd, const std::string &label) = 0;

    virtual void openTerminal(const std::string &cmd) = 0;
};

class SettingsPlugin {
public:
    static constexpr int kApiVersion = 1;

    virtual ~SettingsPlugin() = default;

    virtual int apiVersion() const { return kApiVersion; }
    virtual std::string id() const = 0;
    virtual std::string version() const { return "1.0.0"; }
    virtual uint32_t requiredCaps() const { return CapNone; }
    virtual PluginPageSpec pageSpec() const = 0;

    virtual void init(SettingsHost &host) { host_ = &host; }
    virtual void onPageEnter() {}
    virtual void onPageLeave() {}

    virtual void render(kit::Ui &ui, float x, float &y, float w) = 0;
    virtual bool handleEvent(const kit::Event &e) { return false; }
    virtual bool handleSliderDrag(const std::string &sliderId, float value) { return false; }
    virtual bool handleSliderCommit(const std::string &sliderId, float value) { return false; }

    virtual uint64_t nextTickMs() const { return 0; }
    virtual void tick(uint64_t nowMs) {}

protected:
    SettingsHost *host_ = nullptr;
};

} // namespace settings

#define STILLWATER_SETTINGS_PLUGIN(ClassName)                                      \
    extern "C" __attribute__((visibility("default")))                              \
    settings::SettingsPlugin *stillwater_settings_plugin_create() {                \
        return new ClassName();                                                    \
    }
