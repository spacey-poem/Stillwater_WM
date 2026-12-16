#pragma once

#include "ui/kit/ui.hpp"

#include <cstdint>
#include <string>

namespace stillwater::bar {

namespace kit = stillwater::ui::kit;

struct BarWidgetSpec {
    std::string id;          // Safe identifier ([a-z0-9_-]+), also used for scoped storage dir
    std::string title;       // Display title in bar / popout header
    std::string tooltip;     // Hover tooltip on bar button
    std::string iconName;    // Kit glyph name (e.g. "edit_note")
    std::string iconSvg;     // Optional packed inline SVG (<svg ...>...</svg>)
    float width = 360.f;     // Preferred popout card width (logical px)
    float height = 440.f;    // Preferred popout card height (logical px)
    int position = 100;      // Ordering hint in bar
    bool autoClose = false;  // Close on outside click
    bool draggable = true;   // Allow dragging card by header
    bool wantsKeyboard = true;
};

// Scoped host interface provided to bar widget plugins.
// Each widget gets its own private storage directory under
// $XDG_DATA_HOME/stillwater/widgets/<widget-id>/.
class BarWidgetHost {
public:
    virtual ~BarWidgetHost() = default;

    // Private per-widget storage directory (mode 0700).
    virtual std::string storageDir() const = 0;

    virtual void wake() = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;

    // Clipboard integration (data-control)
    virtual void copyText(const std::string &text) = 0;
    virtual void requestPaste() = 0;
};

class BarWidgetPlugin {
public:
    static constexpr int kApiVersion = 1;

    virtual ~BarWidgetPlugin() = default;

    virtual int apiVersion() const { return kApiVersion; }
    virtual std::string id() const = 0;
    virtual std::string version() const { return "1.0.0"; }
    virtual BarWidgetSpec spec() const = 0;

    virtual void init(BarWidgetHost &host) { host_ = &host; }
    virtual void onOpen() {}
    virtual void onClose() {}

    virtual void render(kit::Ui &ui, kit::Box bounds) = 0;
    virtual bool handleEvent(const kit::Event &e) { return false; }
    virtual bool key(uint32_t sym, uint32_t mods) { return false; }
    virtual bool textInput(const std::string &utf8) { return false; }
    virtual void onPaste(const std::string &text) {}
    virtual void tick(uint64_t nowMs) {}

protected:
    BarWidgetHost *host_ = nullptr;
};

} // namespace stillwater::bar

#define STILLWATER_BAR_WIDGET_PLUGIN(ClassName)                                    \
    extern "C" __attribute__((visibility("default")))                              \
    stillwater::bar::BarWidgetPlugin *stillwater_bar_widget_create() {             \
        return new ClassName();                                                    \
    }
