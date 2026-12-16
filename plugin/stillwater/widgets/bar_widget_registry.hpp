#pragma once

#include "stillwater/bar_widget.hpp"

#include <memory>
#include <string>
#include <vector>

namespace stillwater::bar {

class BarWidgetRegistry {
public:
    BarWidgetRegistry() = default;
    ~BarWidgetRegistry() = default;

    BarWidgetRegistry(const BarWidgetRegistry &) = delete;
    BarWidgetRegistry &operator=(const BarWidgetRegistry &) = delete;

    bool add(std::unique_ptr<BarWidgetPlugin> plugin, BarWidgetHost &host);
    void loadTrustedWidgets(BarWidgetHost &host);

    BarWidgetPlugin *findById(const std::string &id) const;
    const std::vector<std::unique_ptr<BarWidgetPlugin>> &widgets() const { return widgets_; }

    static std::string ensureStorageDir(const std::string &widgetId);

private:
    std::vector<std::unique_ptr<BarWidgetPlugin>> widgets_;
};

} // namespace stillwater::bar
