// The settings store: every settings file the daemon owns, held in memory,
// kept in step with the disk and changed through one place.
//
// A domain is one file (ConfFile: QSettings INI or KEY=VALUE). Its folder is
// watched with inotify, so an edit by anyone (the Skia Settings app, the Qt
// shell's QSettings, a text editor) is re-read 60 ms after it settles and
// the keys that changed are told to the listeners. A set() re-reads the file
// first (another writer's change since is kept, and told), edits only that
// key's line and writes the file atomically.
//
// The domains (Store::addDefaults):
//   telemetry  ~/.config/MyShell/TelemetryService.conf  (INI; the shell's QSettings)
//   power      ~/.config/myshell/power.conf             (env; swayidle's timeouts)
//   startup    ~/.config/myshell/startup.conf           (env; myshell-autostart.sh)
//   input      ~/.config/myshell/input.conf             (env; autocorrect)
//   player     ~/.config/myshell/player.conf            (INI; the native player)
//   adaptive   ~/.config/myshell/adaptive_brightness.conf (env; the plugin's)
//   playermgr  ~/.config/MyShell/PlayerManager.conf     (INI; audio focus)
#pragma once

#include "conf_file.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace settingsd {

class Loop;

class Store {
public:
    // value null: the key was removed.
    using Listener = std::function<void(const std::string &domain, const std::string &key, const std::string *value)>;

    explicit Store(Loop &loop);
    ~Store();

    void add(const std::string &domain, const std::string &path, ConfFile::Format fmt);
    void addDefaults();

    bool has(const std::string &domain) const { return domains_.count(domain) != 0; }
    std::vector<std::pair<std::string, std::string>> domains() const;  // name, path
    const std::string *get(const std::string &domain, const std::string &key) const;
    std::string get(const std::string &domain, const std::string &key, const std::string &fallback) const;
    bool getBool(const std::string &domain, const std::string &key, bool fallback) const;
    int getInt(const std::string &domain, const std::string &key, int fallback) const;
    std::vector<std::pair<std::string, std::string>> dump(const std::string &domain, const std::string &prefix = {}) const;

    // false with *err set: no such domain, a bad key, the file unwritable.
    bool set(const std::string &domain, const std::string &key, const std::string &value, std::string *err = nullptr);
    // Several keys of one domain in one write (power.conf's four idle steps:
    // one restart of the idle daemon, not four).
    bool setMany(const std::string &domain, const std::vector<std::pair<std::string, std::string>> &kv,
                 std::string *err = nullptr);
    bool unset(const std::string &domain, const std::string &key, std::string *err = nullptr);

    int listen(Listener fn);
    void unlisten(int id);

    void reloadAll();  // SIGHUP

private:
    struct Domain {
        std::string name, path;
        ConfFile file;
        int wd = -1;
        uint64_t pending = 0;  // the debounce timer
    };
    void reload(Domain &d);
    void apply(Domain &d, ConfFile next);
    void onInotify();
    void watchDir(Domain &d);

    Loop &loop_;
    int inotify_ = -1;
    std::map<std::string, Domain> domains_;
    std::map<int, Listener> listeners_;
    int nextListener_ = 1;
};

}  // namespace settingsd
