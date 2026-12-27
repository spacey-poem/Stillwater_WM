// appearance: light/dark for everything that reads files, kept in step with the
// compositor's flag (myshell-wm.sock EVENT:DARK; the plugin's color_scheme owns
// it). Whatever flips it (a settings timer, the Settings app, a key, the shell),
// this follows, with no telemetry-service needed:
//   - ~/.config/stillwater/app_theme.json: isDarkMode, the active `scheme` (copied
//     from `schemes.dark|light`, which hold both) and frameFocusedColor (its
//     primary). The SDK apps' ThemeSource and the plugin's bar theme watch it.
//   - TelemetryService.conf Theme/lastDarkMode: the shell's cached flag, so a
//     shell that starts next replays the truth, not a stale value.
// State: {"dark": -1|0|1, "themeFile": path, "synced": bool}.
#include "util/config.hpp"
#include "daemon.hpp"
#include "jsonw.hpp"
#include "store.hpp"
#include "util.hpp"
#include "wm_client.hpp"

#include "util/json.hpp"

#include <cstdio>

namespace settingsd {
namespace {

class Appearance : public Service {
public:
    explicit Appearance(Daemon &d)
        : Service(d), path_(envOr("MYSHELL_APP_THEME", stillwater::iface::accountConfigPath("app_theme.json"))) {}
    const char *name() const override { return "appearance"; }

    void start() override {
        if (!d_.wm) return;
        d_.wm->onDarkChanged([this] { sync(); });
        sync();
    }

    std::string state() const override {
        JsonW j;
        j.beginObj().num("dark", d_.wm ? d_.wm->dark() : -1).str("themeFile", path_).boolean("synced", synced_).endObj();
        return j.done();
    }

private:
    void sync() {
        const int dark = d_.wm ? d_.wm->dark() : -1;
        if (dark < 0) return;  // the compositor is away: nothing to follow
        const bool on = dark == 1;
        synced_ = writeTheme(on);
        const std::string flag = on ? "true" : "false";
        if (d_.store.get("telemetry", "Theme/lastDarkMode", "") != flag) d_.store.set("telemetry", "Theme/lastDarkMode", flag);
        changed();
    }

    // True when app_theme.json says `dark` (now or already).
    bool writeTheme(bool dark) {
        namespace json = stillwater::json;
        std::string text;
        if (!readFile(path_, text)) return false;  // none yet: the Settings app or the shell makes it
        json::Value doc = json::parse(text);
        if (!doc.isObject()) return false;
        auto field = [&](const char *key) -> json::Value * {
            for (auto &[k, v] : doc.o)
                if (k == key) return &v;
            doc.o.emplace_back(key, json::Value{});
            return &doc.o.back().second;
        };
        bool dirty = false;
        json::Value *flag = field("isDarkMode");
        if (flag->kind != json::Value::Bool || flag->b != dark) {
            flag->kind = json::Value::Bool, flag->b = dark;
            dirty = true;
        }
        const json::Value *schemes = doc.get("schemes");
        const json::Value *want = schemes ? schemes->get(dark ? "dark" : "light") : nullptr;
        if (want && want->isObject()) {
            const json::Value wanted = *want;  // `field` may grow doc.o
            json::Value *scheme = field("scheme");
            if (json::dump(*scheme) != json::dump(wanted)) {
                *scheme = wanted;
                dirty = true;
            }
            const std::string primary = wanted.str("primary");
            json::Value *edge = field("frameFocusedColor");
            if (!primary.empty() && (edge->kind != json::Value::String || edge->s != primary)) {
                edge->kind = json::Value::String, edge->s = primary;
                dirty = true;
            }
        }
        if (!dirty) return true;
        if (!writeAtomic(path_, json::dump(doc) + "\n")) {
            std::fprintf(stderr, "settingsd: can't write %s\n", path_.c_str());
            return false;
        }
        return true;
    }

    std::string path_;
    bool synced_ = false;
};

}  // namespace

std::unique_ptr<Service> makeAppearance(Daemon &d) { return std::make_unique<Appearance>(d); }

}  // namespace settingsd
