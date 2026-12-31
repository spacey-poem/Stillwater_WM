#include "ui/bar_theme.hpp"
#include "ui/style.hpp"
#include "util/account.hpp"

#include "util/config.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace stillwater::ui {

namespace {

bool hexColor(const std::string &s, Rgba &out) {
    if (s.size() != 7 && s.size() != 9) return false;
    if (s[0] != '#') return false;
    auto byte = [&](size_t i) { return std::stoi(s.substr(i, 2), nullptr, 16) / 255.0f; };
    try {
        // #RRGGBB or #AARRGGBB (Qt's order).
        if (s.size() == 7) out = {byte(1), byte(3), byte(5), 1};
        else out = {byte(3), byte(5), byte(7), byte(1)};
    } catch (...) {
        return false;
    }
    return true;
}

// The JSON this file has: flat string/bool values, one object of colours
// ("scheme") and others we skip. Enough of a reader for that, not a
// general one: "key": "string" | true | false | { ... } | [ ... ] | number.
class Reader {
public:
    explicit Reader(const std::string &s) : s_(s) {}
    void ws() { while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\n' || s_[i_] == '\r' || s_[i_] == '\t')) ++i_; }
    bool eat(char c) { ws(); if (i_ < s_.size() && s_[i_] == c) { ++i_; return true; } return false; }
    bool peek(char c) { ws(); return i_ < s_.size() && s_[i_] == c; }
    bool string(std::string &out) {
        if (!eat('"')) return false;
        out.clear();
        while (i_ < s_.size() && s_[i_] != '"') {
            if (s_[i_] == '\\' && i_ + 1 < s_.size()) ++i_;
            out += s_[i_++];
        }
        return eat('"');
    }
    // Skips any value.
    bool skip() {
        ws();
        if (i_ >= s_.size()) return false;
        const char c = s_[i_];
        if (c == '"') { std::string t; return string(t); }
        if (c == '{' || c == '[') {
            const char close = c == '{' ? '}' : ']';
            ++i_;
            while (!eat(close)) {
                if (close == '}') { std::string k; if (!string(k) || !eat(':')) return false; }
                if (!skip()) return false;
                eat(',');
            }
            return true;
        }
        while (i_ < s_.size() && s_[i_] != ',' && s_[i_] != '}' && s_[i_] != ']') ++i_;
        return true;
    }
    bool number(float &out) {
        ws();
        const char *b = s_.c_str() + i_;
        char *e = nullptr;
        out = std::strtof(b, &e);
        if (e == b) return false;
        i_ += size_t(e - b);
        return true;
    }
    bool numbers(std::vector<float> &out) {
        if (!eat('[')) return false;
        out.clear();
        while (!eat(']')) {
            float v;
            if (!number(v)) return false;
            out.push_back(v);
            eat(',');
        }
        return true;
    }
    bool literal(bool &out) {
        ws();
        if (s_.compare(i_, 4, "true") == 0) { i_ += 4; out = true; return true; }
        if (s_.compare(i_, 5, "false") == 0) { i_ += 5; out = false; return true; }
        return false;
    }

private:
    const std::string &s_;
    size_t i_ = 0;
};

}  // namespace

const Motion &Theme::curve(const std::string &name) const {
    static const Motion fallback{{0.2f, 0, 0, 1, 1, 1}, {0.2f, 0, 0, 1, 1, 1}, 250, 250};
    if (style)
        if (const auto own = style->motion.find(name); own != style->motion.end()) return own->second;
    if (!maps) return fallback;
    auto it = maps->motion.find(name);
    if (it != maps->motion.end()) return it->second;
    it = maps->motion.find("standard");
    return it != maps->motion.end() ? it->second : fallback;
}

Rgba Theme::role(const std::string &name, Rgba fallback) const {
    if (!maps) return fallback;
    auto it = maps->scheme.find(name);
    return it == maps->scheme.end() ? fallback : it->second;
}

namespace {
int g_darkOverride = -1;
int64_t g_overrideGen = 0;
}  // namespace

void setDarkOverride(int dark) {
    if (dark == g_darkOverride) return;
    g_darkOverride = dark;
    ++g_overrideGen;
}

namespace {
// The shell's settings file (QSettings "MyShell"/"TelemetryService"): the
// settings app writes every appearance key there as well as to app_theme.json.
std::string shellIniPath() {
    return stillwater::account::configHome() + "/MyShell/TelemetryService.conf";
}

int64_t mtimeOf(const std::string &path) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) return 0;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}

// telemetry-service rewrites app_theme.json from the copy of its settings it
// read at startup (it never reloads them, and it has no blurBar), so after
// any of its writes the file has lost the settings app's top-bar switch and
// may hold an old surfaceOpacity. The ini keeps both (QSettings leaves keys
// it doesn't touch alone): it wins where it has them.
void applyShellIni(Theme &t, bool styled) {
    std::string style;
    std::ifstream in(shellIniPath());
    std::string line, group;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] == '[') {
            group = line.substr(1, line.find(']') - 1);
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        if (group == "Style" && key == "name") {
            style = v;
        } else if (group == "WindowButtons" && key == "layout") {
            t.windowButtons = winbuttons::parse(v);
        } else if (group == "Blur" && key == "bar") {
            t.glassBar = v == "true" || v == "1";
        } else if (group == "Blur" && (key == "lensBandPx" || key == "lensBendPx" || key == "lensCurveTenths")) {
            // The plugin's ranges (protocols/settings.cpp).
            const int n = std::atoi(v.c_str());
            if (key == "lensBandPx") t.lensBand = float(std::clamp(n, 0, 64));
            else if (key == "lensBendPx") t.lensBend = float(std::clamp(n, 0, 40));
            else t.lensCurve = std::clamp(n, 10, 80) / 10.f;
        } else if (group == "Frame" && key.rfind("bloom", 0) == 0 && key.size() > 3 && key.compare(key.size() - 3, 3, "Pct") == 0) {
            const float f = std::max(0, std::atoi(v.c_str())) / 100.f;
            if (key == "bloomStrengthPct") t.bloomStrength[0] = t.bloomStrength[1] = std::min(f, 3.f);  // legacy: both
            else if (key == "bloomStrengthLightPct") t.bloomStrength[0] = std::min(f, 3.f);
            else if (key == "bloomStrengthDarkPct") t.bloomStrength[1] = std::min(f, 3.f);
            else if (key == "bloomReflectLightPct") t.bloomReflect[0] = std::min(f, 3.f);
            else if (key == "bloomReflectDarkPct") t.bloomReflect[1] = std::min(f, 3.f);
        } else if (group == "Blur" && key == "lensRgbSplit") {
            t.lensRgbSplit = v == "true" || v == "1";
        } else if (group == "Theme" && key == "surfaceOpacity") {
            // A quoted JSON object, its quotes escaped: "{\"dock\":40}".
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
                std::string u;
                for (size_t i = 1; i + 1 < v.size(); ++i) {
                    if (v[i] == '\\' && i + 2 < v.size()) ++i;
                    u += v[i];
                }
                v = u;
            }
            Reader r(v);
            if (!r.eat('{')) continue;
            float dock = -1, bar = -1;
            while (!r.eat('}')) {
                std::string name;
                float n = 0;
                if (!r.string(name) || !r.eat(':') || !r.number(n)) break;
                if (name == "dock") dock = n;
                if (name == "bar") bar = n;
                r.eat(',');
            }
            // Absent: automatic (the shell's Theme.dockOpacity default).
            t.dockOpacity = dock < 0 ? 0.6f : std::clamp(dock / 100.f, 0.f, 1.f);
            t.barOpacity = bar < 0 ? -1.f : std::clamp(bar / 100.f, 0.f, 1.f);
        }
    }
    if (styled) t.style = style::load(style);
}
}  // namespace

int64_t themeStamp() {
    const int64_t json = mtimeOf(iface::accountConfigPath("app_theme.json"));
    if (json == 0) return 0;
    return json + mtimeOf(shellIniPath()) + style::stamp() + g_overrideGen;
}

bool loadTheme(Theme &out, bool styled) {
    std::ifstream in(iface::accountConfigPath("app_theme.json"));
    if (!in) return false;
    std::stringstream buf;
    buf << in.rdbuf();
    const std::string text = buf.str();
    Reader r(text);
    Theme t;
    auto maps = std::make_shared<ThemeMaps>();
    if (!r.eat('{')) return false;
    while (!r.eat('}')) {
        std::string key;
        if (!r.string(key) || !r.eat(':')) return false;
        if (key == "scheme" && r.peek('{')) {
            r.eat('{');
            while (!r.eat('}')) {
                std::string role, value;
                if (!r.string(role) || !r.eat(':') || !r.string(value)) return false;
                Rgba c;
                if (hexColor(value, c)) maps->scheme[role] = c;
                r.eat(',');
            }
        } else if (key == "schemes" && r.peek('{')) {
            // {"light": {role: "#hex", ...}, "dark": {...}}
            r.eat('{');
            while (!r.eat('}')) {
                std::string which;
                if (!r.string(which) || !r.eat(':') || !r.peek('{')) return false;
                auto &dst = maps->schemes[which == "dark" ? 1 : 0];
                r.eat('{');
                while (!r.eat('}')) {
                    std::string role, value;
                    if (!r.string(role) || !r.eat(':') || !r.string(value)) return false;
                    Rgba c;
                    if (hexColor(value, c)) dst[role] = c;
                    r.eat(',');
                }
                r.eat(',');
            }
        } else if (key == "motion" && r.peek('{')) {
            // {"quick": {"curve": [...], "duration": 120, "firmCurve": [...], ...}, ...}
            r.eat('{');
            while (!r.eat('}')) {
                std::string name;
                if (!r.string(name) || !r.eat(':') || !r.eat('{')) return false;
                Motion m;
                while (!r.eat('}')) {
                    std::string field;
                    if (!r.string(field) || !r.eat(':')) return false;
                    float v = 0;
                    if (field == "curve") { if (!r.numbers(m.curve)) return false; }
                    else if (field == "firmCurve") { if (!r.numbers(m.firmCurve)) return false; }
                    else if (field == "duration") { if (!r.number(v)) return false; m.duration = int(v); }
                    else if (field == "firmDuration") { if (!r.number(v)) return false; m.firmDuration = int(v); }
                    else if (field == "omega") { if (!r.number(v)) return false; m.omega = v; }
                    else if (!r.skip()) return false;
                    r.eat(',');
                }
                if (m.firmCurve.empty()) m.firmCurve = m.curve;
                maps->motion[name] = std::move(m);
                r.eat(',');
            }
        } else if (key == "isDarkMode") {
            if (!r.literal(t.dark)) return false;
        } else if (key == "blurPopouts") {
            if (!r.literal(t.glass)) return false;
        } else if (key == "blurWindows") {
            if (!r.literal(t.glassWindows)) return false;
        } else if (key == "blurDock") {
            if (!r.literal(t.glassDock)) return false;
        } else if (key == "blurBar") {
            if (!r.literal(t.glassBar)) return false;
        } else if (key == "glassStyle" && r.peek('"')) {
            std::string v;
            if (!r.string(v)) return false;
            t.islands = v == "islands";
        } else if (key == "surfaceOpacity" && r.peek('{')) {
            // {"bar": 100, "card": 100, ...}, percent
            r.eat('{');
            while (!r.eat('}')) {
                std::string name;
                float v = 100;
                if (!r.string(name) || !r.eat(':') || !r.number(v)) return false;
                if (name == "card") t.cardOpacity = std::clamp(v / 100.f, 0.f, 1.f);
                else if (name == "dock") t.dockOpacity = std::clamp(v / 100.f, 0.f, 1.f);
                else if (name == "shelf") t.sheetOpacity = std::clamp(v / 100.f, 0.f, 1.f);
                else if (name == "bar") t.barOpacity = std::clamp(v / 100.f, 0.f, 1.f);
                r.eat(',');
            }
        } else if (key == "font" && r.peek('"')) {
            if (!r.string(t.font)) return false;
        } else if (!r.skip()) {
            return false;
        }
        r.eat(',');
    }
    applyShellIni(t, styled);
    // The compositor's light/dark wins when the file has that palette.
    if (g_darkOverride >= 0 && !maps->schemes[g_darkOverride].empty()) {
        t.dark = g_darkOverride == 1;
        maps->scheme = maps->schemes[g_darkOverride];
    }
    t.maps = std::move(maps);
    t.stamp = themeStamp();
    out = std::move(t);
    return true;
}

}  // namespace stillwater::ui
