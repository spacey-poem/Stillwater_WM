#pragma once
// The bar styles on offer: the built-ins and the trusted .so files (stillwater/bar_style.hpp).
// The registry outlives every bar it built: a style's bar runs code from its .so, which is only
// closed when the registry goes.
#include "stillwater/bar_style.hpp"

#include <memory>
#include <string>
#include <vector>

namespace stillwater::bar {

class BarStyleRegistry {
public:
    BarStyleRegistry();  // the built-ins
    ~BarStyleRegistry();
    BarStyleRegistry(const BarStyleRegistry &) = delete;
    BarStyleRegistry &operator=(const BarStyleRegistry &) = delete;

    // The installable ones (bar-styles/ folders, $STILLWATER_BAR_STYLES). Once.
    void loadTrusted();
    // Third-party plugins' styles (ext/ext_bar.hpp), owned by the plugin host: replaces the last
    // set. A bar built from one must go before its entry does (the host's contributionsChanged).
    void setExternal(const std::vector<BarStylePlugin *> &styles, const std::string &source);

    struct Entry {
        BarStyleSpec spec;
        BarStylePlugin *plugin = nullptr;
        bool builtin = true;
        std::string path;  // the .so's (empty: built in); a plugin's: "plugin"
        bool external = false;
    };
    const Entry *find(const std::string &id) const;
    const std::vector<Entry> &styles() const { return entries_; }

    // The built-ins' ids.
    static constexpr const char *kTopBar = "topbar";
    static constexpr const char *kIslands = "islands";
    static constexpr const char *kSideBar = "sidebar";
    static constexpr const char *kBottomBar = "bottombar";

    // [{"id":..,"title":..,"description":..,"edge":"top|bottom|left|right","frame":"fused|island",
    //   "builtin":true}, ...] for Settings.
    std::string json() const;

private:
    bool add(std::unique_ptr<BarStylePlugin> p, bool builtin, const std::string &path);
    bool addEntry(BarStylePlugin *p, bool builtin, const std::string &path, bool external);
    std::vector<std::unique_ptr<BarStylePlugin>> owned_;
    std::vector<Entry> entries_;
    std::vector<void *> handles_;
    bool loaded_ = false;
};

}  // namespace stillwater::bar
