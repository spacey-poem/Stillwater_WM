#pragma once

#include "services/ui_service.hpp"
#include "ui/kit/ui.hpp"

#include <cstdint>
#include <string>

namespace stillwater::desktop {

namespace kit = stillwater::ui::kit;

struct DesktopWidgetSpec {
    std::string id;          // Safe identifier ([a-z0-9_-]+), also used for scoped storage dir
    std::string title;       // Display name in desktop context menu / settings
    std::string iconName;    // Kit glyph name
    int defaultCellsW = 3;   // Default width in desktop grid cells (96 px each)
    int defaultCellsH = 2;   // Default height in desktop grid cells (104 px each)
    int minCellsW = 2;
    int minCellsH = 2;
};

// Scoped host interface provided to desktop widget plugins.
class DesktopWidgetHost {
public:
    virtual ~DesktopWidgetHost() = default;

    // Private per-widget storage directory ($XDG_DATA_HOME/stillwater/widgets/<id>/, mode 0700).
    virtual std::string storageDir() const = 0;

    // Best available location fix from Location services (GeoClue2 / Google Geolocation).
    virtual stillwater::svc::LocationFix location() const = 0;

    // Current desktop widget card opacity (Settings > Desktop).
    virtual float widgetOpacity() const = 0;

    virtual void wake() = 0;
};

class DesktopWidgetPlugin {
public:
    static constexpr int kApiVersion = 1;

    virtual ~DesktopWidgetPlugin() = default;

    virtual int apiVersion() const { return kApiVersion; }
    virtual std::string id() const = 0;
    virtual std::string version() const { return "1.0.0"; }
    virtual DesktopWidgetSpec spec() const = 0;

    virtual void init(DesktopWidgetHost &host) { host_ = &host; }
    virtual void render(kit::Ui &ui, kit::Box bounds) = 0;
    virtual bool handleEvent(const kit::Event &e) { return false; }
    virtual uint64_t nextTickMs() const { return 0; }
    virtual void tick(uint64_t nowMs) {}

protected:
    DesktopWidgetHost *host_ = nullptr;
};

} // namespace stillwater::desktop

#define STILLWATER_DESKTOP_WIDGET_PLUGIN(ClassName)                                \
    extern "C" __attribute__((visibility("default")))                              \
    stillwater::desktop::DesktopWidgetPlugin *stillwater_desktop_widget_create() { \
        return new ClassName();                                                    \
    }
