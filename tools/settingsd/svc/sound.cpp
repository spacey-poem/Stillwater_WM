// "sound": session event sounds from the XDG sound theme (the shell's
// SoundManager), and the headset button's actions.
//
// The theme is kdeglobals' [Sounds] Theme ("ocean" when unset), re-read on
// every play. Event ids are sound-naming-spec names resolved the way
// libcanberra does: the theme, its Inherits chain, then "freedesktop"; with
// no match the last "-segment" is dropped ("dialog-error-serious" →
// "dialog-error" → "dialog"). Played with pw-play (paplay as a fallback) in
// the Notification role; a sound started again stops its previous play (a
// held volume key restarts its click).
//
// Settings (telemetry domain, the shell's keys): Sounds/enabled,
// Sounds/volumeFeedback, Sounds/notifications, Sounds/notificationSound,
// Sounds/headset{SinglePress,DoubleClick,LongPress}Action
// (0 play/pause, 1 next, 2 previous, 3 the assistant).
//
// desktop-login plays once per login session (a marker in XDG_RUNTIME_DIR,
// which logind clears when the last session ends) when the daemon starts.
//
// DO sound play <event-id>       DO sound file <path>
// DO sound volume                the volume-change click, if volumeFeedback
// DO sound headset press|release DO sound resolve <event-id> → {"path":...}
#include "daemon.hpp"
#include "jsonw.hpp"
#include "util.hpp"

#include <algorithm>
#include <csignal>
#include <map>

namespace settingsd {

namespace {

const char *kExt[] = {"oga", "ogg", "wav"};

class Sound : public Service {
public:
    explicit Sound(Daemon &d) : Service(d) {}
    const char *name() const override { return "sound"; }

    void start() override {
        player_ = findExecutable("pw-play");
        if (player_.empty()) player_ = findExecutable("paplay");
        if (const std::string h = dataHome(); !h.empty()) dirs_.push_back(h + "/sounds");
        for (const std::string &d : splitOn(envOr("XDG_DATA_DIRS", "/usr/local/share:/usr/share"), ':'))
            dirs_.push_back(d + "/sounds");
        d_.store.listen([this](const std::string &dom, const std::string &key, const std::string *) {
            if (dom == "telemetry" && key.rfind("Sounds/", 0) == 0) changed();
        });
        if (d_.options().loginSound) playLogin();
    }

    std::string state() const override {
        JsonW j;
        j.beginObj().boolean("enabled", enabled()).boolean("volumeFeedback", setting("Sounds/volumeFeedback", true))
            .boolean("notificationSounds", setting("Sounds/notifications", true))
            .str("notificationSound", d_.store.get("telemetry", "Sounds/notificationSound", "message-new-instant"))
            .str("theme", themeName()).str("player", player_)
            .num("headsetSinglePressAction", d_.store.getInt("telemetry", "Sounds/headsetSinglePressAction", 0))
            .num("headsetDoubleClickAction", d_.store.getInt("telemetry", "Sounds/headsetDoubleClickAction", 1))
            .num("headsetLongPressAction", d_.store.getInt("telemetry", "Sounds/headsetLongPressAction", 3))
            .endObj();
        return j.done();
    }

    bool command(const std::string &verb, const std::string &args, std::string &reply, std::string &err) override {
        if (verb == "play") return play(trim(args)), true;
        if (verb == "file") return playFile(trim(args)), true;
        if (verb == "volume") {
            if (setting("Sounds/volumeFeedback", true)) play("audio-volume-change");
            return true;
        }
        if (verb == "resolve") {
            JsonW j;
            j.beginObj().str("path", resolve(trim(args))).endObj();
            reply = j.done();
            return true;
        }
        if (verb == "headset") return headset(trim(args)), true;
        err = "unknown verb (play|file|volume|resolve|headset)";
        return false;
    }

private:
    bool setting(const char *key, bool fallback) const { return d_.store.getBool("telemetry", key, fallback); }
    bool enabled() const { return setting("Sounds/enabled", true); }

    std::string themeName() const {
        ConfFile kde(ConfFile::Ini);
        std::string text;
        if (readFile(configHome() + "/kdeglobals", text)) kde.parse(text);
        auto it = kde.values().find("Sounds/Theme");
        const std::string t = it == kde.values().end() ? "" : trim(it->second);
        return t.empty() ? "ocean" : t;
    }

    std::string themeDir(const std::string &theme) const {
        for (const std::string &d : dirs_)
            if (exists(d + "/" + theme + "/index.theme")) return d + "/" + theme;
        return {};
    }

    ConfFile themeIndex(const std::string &dir) const {
        ConfFile f(ConfFile::Ini);
        std::string text;
        if (readFile(dir + "/index.theme", text)) f.parse(text);
        return f;
    }

    std::string resolve(const std::string &eventId) {
        const std::string theme = themeName();
        if (theme != cacheTheme_) {
            cache_.clear();
            cacheTheme_ = theme;
        }
        if (auto it = cache_.find(eventId); it != cache_.end()) return it->second;

        std::vector<std::string> chain, pending{theme};
        std::map<std::string, std::vector<std::string>> subdirs;
        while (!pending.empty()) {
            const std::string t = pending.front();
            pending.erase(pending.begin());
            if (t.empty() || std::find(chain.begin(), chain.end(), t) != chain.end()) continue;
            chain.push_back(t);
            const std::string dir = themeDir(t);
            std::vector<std::string> subs;
            if (!dir.empty()) {
                const ConfFile idx = themeIndex(dir);
                auto inh = idx.values().find("Sound Theme/Inherits");
                if (inh != idx.values().end())
                    for (const std::string &p : splitOn(inh->second, ',')) pending.push_back(trim(p));
                auto ds = idx.values().find("Sound Theme/Directories");
                if (ds != idx.values().end())
                    for (const std::string &s : splitOn(ds->second, ',')) subs.push_back(trim(s));
            }
            if (subs.empty()) subs.push_back("stereo");
            subdirs[t] = subs;
        }
        if (std::find(chain.begin(), chain.end(), "freedesktop") == chain.end()) {
            chain.push_back("freedesktop");
            subdirs["freedesktop"] = {"stereo"};
        }

        std::string found, name = eventId;
        while (found.empty() && !name.empty()) {
            for (const std::string &t : chain) {
                for (const std::string &sub : subdirs[t]) {
                    for (const std::string &base : dirs_) {
                        for (const char *ext : kExt) {
                            const std::string p = base + "/" + t + "/" + sub + "/" + name + "." + ext;
                            if (exists(p)) {
                                found = p;
                                break;
                            }
                        }
                        if (!found.empty()) break;
                    }
                    if (!found.empty()) break;
                }
                if (!found.empty()) break;
            }
            const size_t dash = name.rfind('-');
            name = dash != std::string::npos && dash > 0 ? name.substr(0, dash) : std::string();
        }
        cache_[eventId] = found;
        return found;
    }

    void spawnPlayer(const std::string &path, const std::string &key) {
        if (player_.empty() || path.empty()) return;
        if (auto it = running_.find(key); it != running_.end()) {
            ::kill(it->second, SIGTERM);
            running_.erase(it);
        }
        std::vector<std::string> argv{player_};
        if (player_.size() >= 7 && player_.compare(player_.size() - 7, 7, "pw-play") == 0) {
            argv.push_back("--media-role");
            argv.push_back("Notification");
        } else {
            argv.push_back("--property=media.role=event");
        }
        argv.push_back(path);
        const pid_t pid = spawn(argv);
        if (pid <= 0) return;
        running_[key] = pid;
        d_.loop.child(pid, [this, key, pid](int) {
            auto it = running_.find(key);
            if (it != running_.end() && it->second == pid) running_.erase(it);
        });
    }

    void play(const std::string &eventId) {
        if (!enabled() || eventId.empty()) return;
        spawnPlayer(resolve(eventId), eventId);
    }

    void playFile(std::string path) {
        if (path.rfind("file://", 0) == 0) path = path.substr(7);
        if (!enabled() || path.empty() || path[0] != '/' || !exists(path)) return;
        spawnPlayer(path, path);
    }

    void playLogin() {
        const std::string marker = runtimeDir() + "/myshell-login-sound-" + envOr("XDG_SESSION_ID", "default");
        if (exists(marker)) return;
        writeAtomic(marker, "");
        play("desktop-login");
    }

    // One press: wait 300 ms for a second; held 500 ms: the long press.
    void headset(const std::string &action) {
        if (action == "press") {
            if (clickTimer_) d_.loop.cancel(clickTimer_), clickTimer_ = 0;
            if (longTimer_) d_.loop.cancel(longTimer_);
            longTimer_ = d_.loop.timer(500, [this] {
                longTimer_ = 0;
                clicks_ = 0;
                run(d_.store.getInt("telemetry", "Sounds/headsetLongPressAction", 3));
            });
        } else if (action == "release" && longTimer_) {
            d_.loop.cancel(longTimer_);
            longTimer_ = 0;
            ++clicks_;
            if (clickTimer_) d_.loop.cancel(clickTimer_);
            clickTimer_ = d_.loop.timer(300, [this] {
                clickTimer_ = 0;
                const int n = clicks_;
                clicks_ = 0;
                if (n == 1) run(d_.store.getInt("telemetry", "Sounds/headsetSinglePressAction", 0));
                else if (n >= 2) run(d_.store.getInt("telemetry", "Sounds/headsetDoubleClickAction", 1));
            });
        }
    }

    void run(int action) {
        pid_t pid = -1;
        switch (action) {
        case 0: pid = spawn({"playerctl", "play-pause"}); break;
        case 1: pid = spawn({"playerctl", "next"}); break;
        case 2: pid = spawn({"playerctl", "previous"}); break;
        case 3: pid = spawn({"myshell-assistant"}); break;
        default: break;
        }
        if (pid > 0) d_.loop.child(pid, [](int) {});
    }

    std::string player_, cacheTheme_;
    std::vector<std::string> dirs_;
    std::map<std::string, std::string> cache_;
    std::map<std::string, pid_t> running_;
    uint64_t clickTimer_ = 0, longTimer_ = 0;
    int clicks_ = 0;
};

}  // namespace

std::unique_ptr<Service> makeSound(Daemon &d) { return std::make_unique<Sound>(d); }

}  // namespace settingsd
