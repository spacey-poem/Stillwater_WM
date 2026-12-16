#pragma once

#include "stillwater/desktop_widget.hpp"

#include <memory>
#include <string>
#include <vector>

namespace stillwater::desktop {

class DesktopWidgetRegistry {
public:
    DesktopWidgetRegistry() = default;
    ~DesktopWidgetRegistry() = default;

    DesktopWidgetRegistry(const DesktopWidgetRegistry &) = delete;
    DesktopWidgetRegistry &operator=(const DesktopWidgetRegistry &) = delete;

    bool add(std::unique_ptr<DesktopWidgetPlugin> plugin, DesktopWidgetHost &host);
    void loadTrustedWidgets(DesktopWidgetHost &host);

    DesktopWidgetPlugin *findById(const std::string &id) const;
    const std::vector<std::unique_ptr<DesktopWidgetPlugin>> &widgets() const { return widgets_; }

    static std::string ensureStorageDir(const std::string &widgetId);

private:
    std::vector<std::unique_ptr<DesktopWidgetPlugin>> widgets_;
};

} // namespace stillwater::desktop
