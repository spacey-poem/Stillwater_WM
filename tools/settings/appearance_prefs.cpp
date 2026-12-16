#include "appearance_prefs.hpp"

#if SETTINGS_HAVE_SKIA
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkStream.h"
#include "include/encode/SkPngEncoder.h"
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace settings {

namespace {

namespace fs = std::filesystem;
namespace json = stillwater::json;

std::string configRoot() {
    if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) return xdg;
    const char *home = std::getenv("HOME");
    return (home && *home) ? std::string(home) + "/.config" : std::string();
}

std::string trim(std::string s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string unquoteIniString(std::string v) {
    v = trim(std::move(v));
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
        v = v.substr(1, v.size() - 2);
        std::string out;
        out.reserve(v.size());
        for (size_t i = 0; i < v.size(); ++i) {
            if (v[i] == '\\' && i + 1 < v.size()) {
                out.push_back(v[i + 1]);
                ++i;
            } else {
                out.push_back(v[i]);
            }
        }
        return out;
    }
    return v;
}

std::string escapeIniString(const std::string &s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

bool parseBoolStr(std::string v, bool fallback) {
    for (char &c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (v == "true" || v == "1" || v == "yes") return true;
    if (v == "false" || v == "0" || v == "no") return false;
    return fallback;
}

int parseIntStr(const std::string &v, int fallback, int lo, int hi) {
    if (v.empty()) return fallback;
    char *end = nullptr;
    const long n = std::strtol(v.c_str(), &end, 10);
    if (end == v.c_str() || *end != '\0') return fallback;
    return int(std::clamp<long>(n, lo, hi));
}

bool writeAtomic(const std::string &path, const std::string &body) {
    if (path.empty()) return false;
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    if (ec) return false;
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        out << body;
        out.flush();
        if (!out) {
            std::error_code rmEc;
            fs::remove(tmp, rmEc);
            return false;
        }
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        std::error_code rmEc;
        fs::remove(tmp, rmEc);
        return false;
    }
    return true;
}

const json::Value *objGet(const json::Value &v, std::string_view key) {
    return v.isObject() ? v.get(key) : nullptr;
}

void setJsonKey(json::Value &obj, const std::string &key, json::Value val) {
    if (obj.kind != json::Value::Object) obj = json::Value{json::Value::Object};
    for (auto &[k, v] : obj.o) {
        if (k == key) {
            v = std::move(val);
            return;
        }
    }
    obj.o.emplace_back(key, std::move(val));
}

json::Value jsonBool(bool b) {
    json::Value v;
    v.kind = json::Value::Bool;
    v.b = b;
    return v;
}

json::Value jsonNum(double n) {
    json::Value v;
    v.kind = json::Value::Number;
    v.n = n;
    return v;
}

json::Value jsonStr(std::string s) {
    json::Value v;
    v.kind = json::Value::String;
    v.s = std::move(s);
    return v;
}

json::Value schemeToJson(const palette::SchemeMap &m) {
    json::Value v;
    v.kind = json::Value::Object;
    for (const auto &[k, hex] : m) v.o.emplace_back(k, jsonStr(hex));
    return v;
}

void dumpJson(std::ostringstream &o, const json::Value &v, int indent) {
    const std::string pad(size_t(indent * 2), ' ');
    const std::string childPad(size_t((indent + 1) * 2), ' ');
    switch (v.kind) {
    case json::Value::Null: o << "null"; break;
    case json::Value::Bool: o << (v.b ? "true" : "false"); break;
    case json::Value::Number: o << json::number(v.n); break;
    case json::Value::String: o << json::quote(v.s); break;
    case json::Value::Array:
        if (v.a.empty()) { o << "[]"; break; }
        o << '[';
        for (size_t i = 0; i < v.a.size(); ++i) {
            if (i) o << ", ";
            dumpJson(o, v.a[i], indent + 1);
        }
        o << ']';
        break;
    case json::Value::Object:
        if (v.o.empty()) { o << "{}"; break; }
        o << "{\n";
        for (size_t i = 0; i < v.o.size(); ++i) {
            o << childPad << json::quote(v.o[i].first) << ": ";
            dumpJson(o, v.o[i].second, indent + 1);
            if (i + 1 < v.o.size()) o << ',';
            o << '\n';
        }
        o << pad << '}';
        break;
    }
}

void parseOverridesObject(const json::Value &obj, std::map<std::string, std::string> &light, std::map<std::string, std::string> &dark) {
    if (!obj.isObject()) return;
    auto readOne = [](const json::Value *sub, std::map<std::string, std::string> &dst) {
        if (!sub || !sub->isObject()) return;
        for (const auto &[role, val] : sub->o) {
            palette::Rgb rgb;
            if (val.kind == json::Value::String && palette::parseHex(val.s, rgb)) dst[role] = palette::toHex(rgb);
        }
    };
    readOne(obj.get("light"), light);
    readOne(obj.get("dark"), dark);
}

std::string buildCompactOverridesJson(const AppearanceConfig &cfg) {
    auto emitMap = [](const std::map<std::string, std::string> &m) {
        std::string s = "{";
        bool first = true;
        for (const auto &[k, v] : m) {
            if (!first) s += ",";
            first = false;
            s += json::quote(k) + ":" + json::quote(v);
        }
        s += "}";
        return s;
    };
    return "{\"dark\":" + emitMap(cfg.colorOverridesDark) + ",\"light\":" + emitMap(cfg.colorOverridesLight) + "}";
}

std::string buildCompactSurfaceJson(const std::map<std::string, int> &m) {
    std::string s = "{";
    bool first = true;
    for (const auto &[k, v] : m) {
        if (!first) s += ",";
        first = false;
        s += json::quote(k) + ":" + std::to_string(v);
    }
    return s + "}";
}

void parseWindowRulesArray(const json::Value &arr, std::vector<WindowRule> &out) {
    if (!arr.isArray()) return;
    out.clear();
    for (const auto &item : arr.a) {
        if (!item.isObject()) continue;
        std::string id = item.str("appId");
        if (id.empty()) continue;
        WindowRule r;
        r.appId = id;
        if (const auto *v = item.get("blur"); v && v->kind == json::Value::Bool) r.blur = v->b;
        if (const auto *v = item.get("opacity"); v && v->kind == json::Value::Number) r.opacity = std::clamp(int(v->n), 10, 100);
        if (const auto *v = item.get("edge"); v && v->kind == json::Value::Number) r.edge = std::clamp(int(v->n), 0, 8);
        if (const auto *v = item.get("appBlur"); v && v->kind == json::Value::Bool) r.appBlur = v->b;
        out.push_back(std::move(r));
    }
}

std::string buildCompactRulesJson(const std::vector<WindowRule> &rules) {
    std::string s = "[";
    for (size_t i = 0; i < rules.size(); ++i) {
        if (i) s += ",";
        const auto &r = rules[i];
        s += "{\"appBlur\":" + std::string(r.appBlur ? "true" : "false")
           + ",\"appId\":" + json::quote(r.appId)
           + ",\"blur\":" + std::string(r.blur ? "true" : "false")
           + ",\"edge\":" + std::to_string(std::clamp(r.edge, 0, 8))
           + ",\"opacity\":" + std::to_string(std::clamp(r.opacity, 10, 100)) + "}";
    }
    return s + "]";
}

void updateIniSections(const std::string &path, const std::map<std::string, std::map<std::string, std::string>> &updates) {
    if (path.empty()) return;
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
    }
    std::map<std::string, std::map<std::string, bool>> wrote;
    std::vector<std::string> out;
    std::string section;
    for (const std::string &line : lines) {
        const std::string s = trim(line);
        if (!s.empty() && s.front() == '[' && s.back() == ']') {
            if (!section.empty()) {
                if (const auto sit = updates.find(section); sit != updates.end()) {
                    for (const auto &[k, v] : sit->second) {
                        if (!wrote[section][k]) {
                            out.push_back(k + "=" + v);
                            wrote[section][k] = true;
                        }
                    }
                }
            }
            section = trim(s.substr(1, s.size() - 2));
            out.push_back(line);
            continue;
        }
        if (!section.empty() && !s.empty() && s[0] != '#' && s[0] != ';') {
            if (const size_t eq = s.find('='); eq != std::string::npos) {
                const std::string k = trim(s.substr(0, eq));
                if (const auto sit = updates.find(section); sit != updates.end()) {
                    if (const auto kit = sit->second.find(k); kit != sit->second.end()) {
                        out.push_back(k + "=" + kit->second);
                        wrote[section][k] = true;
                        continue;
                    }
                }
            }
        }
        out.push_back(line);
    }
    if (!section.empty()) {
        if (const auto sit = updates.find(section); sit != updates.end()) {
            for (const auto &[k, v] : sit->second) {
                if (!wrote[section][k]) {
                    out.push_back(k + "=" + v);
                    wrote[section][k] = true;
                }
            }
        }
    }
    for (const auto &[sec, kvs] : updates) {
        bool anyWritten = false;
        for (const auto &[k, _] : kvs) anyWritten = anyWritten || wrote[sec][k];
        if (!anyWritten) {
            if (!out.empty() && !out.back().empty()) out.emplace_back();
            out.push_back("[" + sec + "]");
            for (const auto &[k, v] : kvs) out.push_back(k + "=" + v);
        }
    }
    std::ostringstream body;
    for (const std::string &l : out) body << l << '\n';
    writeAtomic(path, body.str());
}

void spawnDetachedArgs(const char *const argv[]) {
    const pid_t pid = ::fork();
    if (pid < 0) return;
    if (pid == 0) {
        const pid_t grand = ::fork();
        if (grand == 0) {
            execvp(argv[0], const_cast<char *const *>(argv));
            _exit(127);
        }
        _exit(grand < 0 ? 1 : 0);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
}

}  // namespace

std::string appThemeJsonPath() {
    const std::string root = configRoot();
    return root.empty() ? std::string() : root + "/myshell/app_theme.json";
}

std::string appearanceTelemetryConfPath() {
    const std::string root = configRoot();
    return root.empty() ? std::string() : root + "/MyShell/TelemetryService.conf";
}

std::string effectiveSeedColor(const AppearanceConfig &cfg) {
    if (cfg.seedFromWallpaper && !cfg.wallpaperSeedColor.empty()) {
        palette::Rgb rgb;
        if (palette::parseHex(cfg.wallpaperSeedColor, rgb)) return palette::toHex(rgb);
    }
    return cfg.seedColor;
}

palette::Style appearanceStyle(const AppearanceConfig &cfg) {
    return {
        static_cast<palette::Variant>(std::clamp(cfg.paletteVariant, 0, 4)),
        std::clamp(cfg.gradientSweepDeg, 0, 90),
        std::clamp(cfg.gradientContrastPct, 0, 100),
    };
}

palette::SchemeMap generatedAppearanceScheme(const AppearanceConfig &cfg, bool dark) {
    return palette::generateScheme(effectiveSeedColor(cfg), dark, appearanceStyle(cfg));
}

palette::SchemeMap resolvedAppearanceScheme(const AppearanceConfig &cfg, bool dark) {
    auto s = generatedAppearanceScheme(cfg, dark);
    const auto &edits = dark ? cfg.colorOverridesDark : cfg.colorOverridesLight;
    for (const auto &[role, hex] : edits) {
        palette::Rgb rgb;
        if (s.contains(role) && palette::parseHex(hex, rgb)) s[role] = palette::toHex(rgb);
    }
    return s;
}

double effectiveSurfaceOpacity(const AppearanceConfig &cfg, const std::string &type) {
    if (const auto it = cfg.surfaceOpacity.find(type); it != cfg.surfaceOpacity.end())
        return std::clamp(it->second, 0, 100) / 100.0;
    if (type == "shelf") return 0.50;
    if (type == "dock") return 0.60;  // the shell's Theme.dockOpacity default (and the plugin's)
    if (type == "bar") return 0.65;
    return 1.0;
}

std::array<uint32_t, 3> blurToneMille(bool dark, int blurTonePct) {
    const double lo = dark ? 0.0 : 0.72;
    const double hi = dark ? 0.32 : 1.0;
    const double fullContrast = hi - lo;
    const double fullBrightness = 1.0 + lo - (1.0 - fullContrast) / 2.0;
    const double fullSaturation = 1.6;
    constexpr double kPlainBrightness = 0.9, kPlainContrast = 0.9, kPlainSaturation = 1.1;
    const double t = std::clamp(blurTonePct, 0, 100) / 100.0;
    auto mixMille = [t](double a, double b) -> uint32_t {
        const double v = a + (b - a) * t;
        return uint32_t(std::lround(std::clamp(v, 0.0, 2.0) * 1000.0));
    };
    return {mixMille(kPlainBrightness, fullBrightness), mixMille(kPlainContrast, fullContrast), mixMille(kPlainSaturation, fullSaturation)};
}

uint32_t argbFromHex(const std::string &hex, uint32_t fallback) {
    palette::Rgb rgb{};
    if (!palette::parseHex(hex, rgb)) return fallback;
    return 0xFF000000u | (uint32_t(rgb.r) << 16) | (uint32_t(rgb.g) << 8) | uint32_t(rgb.b);
}

AppearanceConfig readAppearanceConfig(const std::string &themeJsonPath, const std::string &confPath) {
    AppearanceConfig cfg;
    const std::string jPath = themeJsonPath.empty() ? appThemeJsonPath() : themeJsonPath;
    const std::string cPath = confPath.empty() ? appearanceTelemetryConfPath() : confPath;

    if (std::ifstream in(jPath); in) {
        std::ostringstream ss;
        ss << in.rdbuf();
        cfg.rawJson = json::parse(ss.str());
    }

    // Legacy / parallel Qt shell store fallback for metadata not yet in app_theme.json
    std::map<std::string, std::map<std::string, std::string>> ini;
    if (std::ifstream cin(cPath); cin) {
        std::string line, sec;
        while (std::getline(cin, line)) {
            const std::string s = trim(line);
            if (s.empty() || s[0] == '#' || s[0] == ';') continue;
            if (s.front() == '[' && s.back() == ']') {
                sec = trim(s.substr(1, s.size() - 2));
                continue;
            }
            if (const size_t eq = s.find('='); eq != std::string::npos)
                ini[sec][trim(s.substr(0, eq))] = trim(s.substr(eq + 1));
        }
    }

    auto iniVal = [&](const char *sec, const char *key) -> std::string {
        const auto sit = ini.find(sec);
        if (sit == ini.end()) return {};
        const auto kit = sit->second.find(key);
        return kit == sit->second.end() ? std::string() : kit->second;
    };

    if (const auto *v = objGet(cfg.rawJson, "isDarkMode"); v && v->kind == json::Value::Bool) cfg.isDarkMode = v->b;
    else if (const std::string s = iniVal("Theme", "lastDarkMode"); !s.empty()) cfg.isDarkMode = parseBoolStr(s, cfg.isDarkMode);

    if (const auto *v = objGet(cfg.rawJson, "blurWindows"); v && v->kind == json::Value::Bool) cfg.blurWindows = v->b;
    else if (const std::string s = iniVal("Blur", "windows"); !s.empty()) cfg.blurWindows = parseBoolStr(s, cfg.blurWindows);

    if (const auto *v = objGet(cfg.rawJson, "blurPopouts"); v && v->kind == json::Value::Bool) cfg.blurPopouts = v->b;
    else if (const std::string s = iniVal("Blur", "popouts"); !s.empty()) cfg.blurPopouts = parseBoolStr(s, cfg.blurPopouts);

    if (const auto *v = objGet(cfg.rawJson, "blurDock"); v && v->kind == json::Value::Bool) cfg.blurDock = v->b;
    else if (const std::string s = iniVal("Blur", "dock"); !s.empty()) cfg.blurDock = parseBoolStr(s, cfg.blurDock);

    if (const auto *v = objGet(cfg.rawJson, "blurBar"); v && v->kind == json::Value::Bool) cfg.blurBar = v->b;
    else if (const std::string s = iniVal("Blur", "bar"); !s.empty()) cfg.blurBar = parseBoolStr(s, cfg.blurBar);
    if (const auto *v = objGet(cfg.rawJson, "experimentalSkiaUi"); v && v->kind == json::Value::Bool) cfg.experimentalSkiaUi = v->b;
    else if (const std::string s = iniVal("Blur", "experimentalSkiaUi"); !s.empty()) cfg.experimentalSkiaUi = parseBoolStr(s, cfg.experimentalSkiaUi);
    if (const auto *v = objGet(cfg.rawJson, "experimentalDamageOverlay"); v && v->kind == json::Value::Bool) cfg.experimentalDamageOverlay = v->b;
    else if (const std::string s = iniVal("Blur", "experimentalDamageOverlay"); !s.empty())
        cfg.experimentalDamageOverlay = parseBoolStr(s, cfg.experimentalDamageOverlay);
    if (const auto *v = objGet(cfg.rawJson, "experimentalBlurBoxes"); v && v->kind == json::Value::Bool) cfg.experimentalBlurBoxes = v->b;
    else if (const std::string s = iniVal("Blur", "experimentalBlurBoxes"); !s.empty())
        cfg.experimentalBlurBoxes = parseBoolStr(s, cfg.experimentalBlurBoxes);

    if (const auto *v = objGet(cfg.rawJson, "seedColor"); v && v->kind == json::Value::String) {
        palette::Rgb rgb;
        if (palette::parseHex(v->s, rgb)) cfg.seedColor = palette::toHex(rgb);
    } else if (const std::string s = iniVal("Theme", "seedColor"); !s.empty()) {
        palette::Rgb rgb;
        if (palette::parseHex(unquoteIniString(s), rgb)) cfg.seedColor = palette::toHex(rgb);
    }

    if (const auto *v = objGet(cfg.rawJson, "seedFromWallpaper"); v && v->kind == json::Value::Bool) cfg.seedFromWallpaper = v->b;
    else if (const std::string s = iniVal("Theme", "seedFromWallpaper"); !s.empty()) cfg.seedFromWallpaper = parseBoolStr(s, cfg.seedFromWallpaper);

    if (const auto *v = objGet(cfg.rawJson, "wallpaperSeedColor"); v && v->kind == json::Value::String) {
        palette::Rgb rgb;
        if (palette::parseHex(v->s, rgb)) cfg.wallpaperSeedColor = palette::toHex(rgb);
    } else if (const std::string s = iniVal("Theme", "wallpaperSeed"); !s.empty()) {
        palette::Rgb rgb;
        if (palette::parseHex(unquoteIniString(s), rgb)) cfg.wallpaperSeedColor = palette::toHex(rgb);
    }

    if (const auto *v = objGet(cfg.rawJson, "paletteVariant"); v && v->kind == json::Value::Number)
        cfg.paletteVariant = std::clamp(int(v->n), 0, 4);
    else if (const std::string s = iniVal("Theme", "paletteVariant"); !s.empty())
        cfg.paletteVariant = parseIntStr(s, cfg.paletteVariant, 0, 4);

    if (const auto *v = objGet(cfg.rawJson, "gradientSweepDeg"); v && v->kind == json::Value::Number)
        cfg.gradientSweepDeg = std::clamp(int(v->n), 0, 90);
    else if (const std::string s = iniVal("Theme", "gradientSweepDeg"); !s.empty())
        cfg.gradientSweepDeg = parseIntStr(s, cfg.gradientSweepDeg, 0, 90);

    if (const auto *v = objGet(cfg.rawJson, "gradientContrastPct"); v && v->kind == json::Value::Number)
        cfg.gradientContrastPct = std::clamp(int(v->n), 0, 100);
    else if (const std::string s = iniVal("Theme", "gradientContrastPct"); !s.empty())
        cfg.gradientContrastPct = parseIntStr(s, cfg.gradientContrastPct, 0, 100);

    if (const auto *v = objGet(cfg.rawJson, "cursorSize"); v && v->kind == json::Value::Number)
        cfg.cursorSize = std::clamp(int(v->n), 24, 96);
    else if (const std::string s = iniVal("Theme", "lastCursorSize"); !s.empty())
        cfg.cursorSize = parseIntStr(s, cfg.cursorSize, 24, 96);

    if (const auto *v = objGet(cfg.rawJson, "cursorTheme"); v && v->kind == json::Value::String)
        cfg.cursorTheme = v->s;
    else if (const std::string s = iniVal("Theme", "lastCursorTheme"); !s.empty())
        cfg.cursorTheme = unquoteIniString(s);

    if (const auto *v = objGet(cfg.rawJson, "darkCursorTheme"); v && v->kind == json::Value::String)
        cfg.darkCursorTheme = v->s;
    else if (const std::string s = iniVal("Theme", "lastDarkCursorTheme"); !s.empty())
        cfg.darkCursorTheme = unquoteIniString(s);
    if (cfg.cursorTheme.empty()) {
        if (const char *envTheme = std::getenv("XCURSOR_THEME"); envTheme && *envTheme && std::string(envTheme) != "default") {
            cfg.cursorTheme = envTheme;
        } else if (const char *home = std::getenv("HOME"); home && *home) {
            std::ifstream in(std::string(home) + "/.icons/default/index.theme");
            std::string line;
            while (std::getline(in, line)) {
                line = trim(line);
                if (line.rfind("Inherits=", 0) == 0) {
                    const std::string inh = trim(line.substr(9));
                    if (!inh.empty() && inh != "default") cfg.cursorTheme = inh;
                    break;
                }
            }
        }
    }

    if (const auto *v = objGet(cfg.rawJson, "wallpaperPath"); v && v->kind == json::Value::String) cfg.wallpaperPath = v->s;
    else if (const std::string s = iniVal("Desktop", "wallpaperPath"); !s.empty()) cfg.wallpaperPath = unquoteIniString(s);

    if (const auto *v = objGet(cfg.rawJson, "darkWallpaperPath"); v && v->kind == json::Value::String) cfg.darkWallpaperPath = v->s;
    else if (const std::string s = iniVal("Desktop", "darkWallpaperPath"); !s.empty()) cfg.darkWallpaperPath = unquoteIniString(s);

    if (const auto *v = objGet(cfg.rawJson, "surfaceOpacity"); v && v->isObject()) {
        for (const auto &[k, val] : v->o)
            if (val.kind == json::Value::Number) cfg.surfaceOpacity[k] = std::clamp(int(val.n), 0, 100);
    } else if (const std::string s = iniVal("Theme", "surfaceOpacity"); !s.empty()) {
        const auto so = json::parse(unquoteIniString(s));
        if (so.isObject()) {
            for (const auto &[k, val] : so.o)
                if (val.kind == json::Value::Number) cfg.surfaceOpacity[k] = std::clamp(int(val.n), 0, 100);
        }
    }

    if (const auto *v = objGet(cfg.rawJson, "colorOverrides"); v && v->isObject()) {
        parseOverridesObject(*v, cfg.colorOverridesLight, cfg.colorOverridesDark);
    } else if (const std::string s = iniVal("Theme", "colorOverrides"); !s.empty()) {
        parseOverridesObject(json::parse(unquoteIniString(s)), cfg.colorOverridesLight, cfg.colorOverridesDark);
    }

    auto readIntProp = [&](const char *jsonKey, const char *iniSec, const char *iniKey, int &dst, int lo, int hi) {
        if (const auto *v = objGet(cfg.rawJson, jsonKey); v && v->kind == json::Value::Number)
            dst = std::clamp(int(v->n), lo, hi);
        else if (const std::string s = iniVal(iniSec, iniKey); !s.empty())
            dst = parseIntStr(s, dst, lo, hi);
    };
    auto readBoolProp = [&](const char *jsonKey, const char *iniSec, const char *iniKey, bool &dst) {
        if (const auto *v = objGet(cfg.rawJson, jsonKey); v && v->kind == json::Value::Bool)
            dst = v->b;
        else if (const std::string s = iniVal(iniSec, iniKey); !s.empty())
            dst = parseBoolStr(s, dst);
    };

    readIntProp("frameRadiusPx", "Frame", "radiusPx", cfg.frameRadiusPx, 0, 32);
    readIntProp("windowHeightPct", "Frame", "windowHeightPct", cfg.windowHeightPct, 10, 100);
    readIntProp("popoutHeightPct", "Frame", "popoutHeightPct", cfg.popoutHeightPct, 10, 300);
    readIntProp("ambientPct", "Frame", "ambientPct", cfg.ambientPct, 0, 100);
    readIntProp("windowReceiverPct", "Frame", "windowReceiverPct", cfg.windowReceiverPct, 0, 100);
    readIntProp("bloomStrengthLightPct", "Frame", "bloomStrengthLightPct", cfg.bloomStrengthLightPct, 0, 300);
    readIntProp("bloomStrengthDarkPct", "Frame", "bloomStrengthDarkPct", cfg.bloomStrengthDarkPct, 0, 300);
    readIntProp("bloomBackLightPct", "Frame", "bloomBackLightPct", cfg.bloomBackLightPct, 0, 500);
    readIntProp("bloomBackDarkPct", "Frame", "bloomBackDarkPct", cfg.bloomBackDarkPct, 0, 500);
    readIntProp("bloomReflectLightPct", "Frame", "bloomReflectLightPct", cfg.bloomReflectLightPct, 0, 300);
    readIntProp("bloomReflectDarkPct", "Frame", "bloomReflectDarkPct", cfg.bloomReflectDarkPct, 0, 300);
    readIntProp("bloomSizePx", "Frame", "bloomSizePx", cfg.bloomSizePx, 1, 16);
    readIntProp("bloomTailPct", "Frame", "bloomTailPct", cfg.bloomTailPct, 0, 100);
    readBoolProp("bloomShadows", "Frame", "bloomShadows", cfg.bloomShadows);
    readBoolProp("bloomAllSides", "Frame", "bloomAllSides", cfg.bloomAllSides);

    readIntProp("blurRadius", "Blur", "radius", cfg.blurRadius, 1, 20);
    readIntProp("blurPasses", "Blur", "passes", cfg.blurPasses, 1, 4);
    readIntProp("blurTonePct", "Blur", "tonePct", cfg.blurTonePct, 0, 100);
    readIntProp("desktopBlurScalePct", "Blur", "desktopScalePct", cfg.desktopBlurScalePct, 25, 400);
    readIntProp("rimBlurPct", "Blur", "rimBlurPct", cfg.rimBlurPct, 100, 800);
    readIntProp("rimBoostPct", "Blur", "rimBoostPct", cfg.rimBoostPct, 0, 100);
    readIntProp("lensBandPx", "Blur", "lensBandPx", cfg.lensBandPx, 0, 64);
    readIntProp("lensBendPx", "Blur", "lensBendPx", cfg.lensBendPx, 0, 40);
    readIntProp("lensCurveTenths", "Blur", "lensCurveTenths", cfg.lensCurveTenths, 10, 80);
    readBoolProp("lensRgbSplit", "Blur", "lensRgbSplit", cfg.lensRgbSplit);
    readIntProp("popoutTintPct", "Blur", "popoutTintPct", cfg.popoutTintPct, 0, 100);
    readIntProp("windowTintPct", "Blur", "windowTintPct", cfg.windowTintPct, 0, 100);

    if (const auto *v = objGet(cfg.rawJson, "glassStyle"); v && v->kind == json::Value::String) {
        if (v->s == "droplet" || v->s == "islands" || v->s == "sheet") cfg.glassStyle = v->s;
    } else if (const std::string s = unquoteIniString(iniVal("Blur", "glassStyle")); !s.empty()) {
        if (s == "droplet" || s == "islands" || s == "sheet") cfg.glassStyle = s;
    }


    if (const auto *v = objGet(cfg.rawJson, "windowRules"); v && v->isArray()) {
        parseWindowRulesArray(*v, cfg.windowRules);
    } else if (const std::string s = iniVal("WindowRules", "json"); !s.empty()) {
        parseWindowRulesArray(json::parse(unquoteIniString(s)), cfg.windowRules);
    }
    return cfg;
}

bool writeAppearanceConfig(const AppearanceConfig &cfg, const std::string &themeJsonPath, const std::string &confPath) {
    const std::string jPath = themeJsonPath.empty() ? appThemeJsonPath() : themeJsonPath;
    const std::string cPath = confPath.empty() ? appearanceTelemetryConfPath() : confPath;

    json::Value doc = cfg.rawJson;
    if (doc.kind != json::Value::Object) doc = json::Value{json::Value::Object};
    if (!doc.get("version")) setJsonKey(doc, "version", jsonNum(1));

    const auto lightScheme = resolvedAppearanceScheme(cfg, false);
    const auto darkScheme = resolvedAppearanceScheme(cfg, true);
    const auto &activeScheme = cfg.isDarkMode ? darkScheme : lightScheme;
    const std::string edgeColor = activeScheme.contains("primary") ? activeScheme.at("primary") : cfg.seedColor;

    setJsonKey(doc, "isDarkMode", jsonBool(cfg.isDarkMode));
    setJsonKey(doc, "frameRadiusPx", jsonNum(std::clamp(cfg.frameRadiusPx, 0, 32)));
    setJsonKey(doc, "frameFocusedColor", jsonStr(edgeColor));
    setJsonKey(doc, "windowHeightPct", jsonNum(std::clamp(cfg.windowHeightPct, 10, 100)));
    setJsonKey(doc, "popoutHeightPct", jsonNum(std::clamp(cfg.popoutHeightPct, 10, 300)));
    setJsonKey(doc, "ambientPct", jsonNum(std::clamp(cfg.ambientPct, 0, 100)));
    setJsonKey(doc, "windowReceiverPct", jsonNum(std::clamp(cfg.windowReceiverPct, 0, 100)));
    setJsonKey(doc, "bloomStrengthLightPct", jsonNum(std::clamp(cfg.bloomStrengthLightPct, 0, 300)));
    setJsonKey(doc, "bloomStrengthDarkPct", jsonNum(std::clamp(cfg.bloomStrengthDarkPct, 0, 300)));
    setJsonKey(doc, "bloomBackLightPct", jsonNum(std::clamp(cfg.bloomBackLightPct, 0, 500)));
    setJsonKey(doc, "bloomBackDarkPct", jsonNum(std::clamp(cfg.bloomBackDarkPct, 0, 500)));
    setJsonKey(doc, "bloomReflectLightPct", jsonNum(std::clamp(cfg.bloomReflectLightPct, 0, 300)));
    setJsonKey(doc, "bloomReflectDarkPct", jsonNum(std::clamp(cfg.bloomReflectDarkPct, 0, 300)));
    setJsonKey(doc, "bloomSizePx", jsonNum(std::clamp(cfg.bloomSizePx, 1, 16)));
    setJsonKey(doc, "bloomTailPct", jsonNum(std::clamp(cfg.bloomTailPct, 0, 100)));
    setJsonKey(doc, "bloomShadows", jsonBool(cfg.bloomShadows));
    setJsonKey(doc, "bloomAllSides", jsonBool(cfg.bloomAllSides));
    setJsonKey(doc, "blurWindows", jsonBool(cfg.blurWindows));
    setJsonKey(doc, "blurPopouts", jsonBool(cfg.blurPopouts));
    setJsonKey(doc, "blurDock", jsonBool(cfg.blurDock));
    setJsonKey(doc, "blurBar", jsonBool(cfg.blurBar));
    setJsonKey(doc, "experimentalSkiaUi", jsonBool(cfg.experimentalSkiaUi));
    setJsonKey(doc, "experimentalDamageOverlay", jsonBool(cfg.experimentalDamageOverlay));
    setJsonKey(doc, "experimentalBlurBoxes", jsonBool(cfg.experimentalBlurBoxes));
    setJsonKey(doc, "blurRadius", jsonNum(std::clamp(cfg.blurRadius, 1, 20)));
    setJsonKey(doc, "blurPasses", jsonNum(std::clamp(cfg.blurPasses, 1, 4)));
    setJsonKey(doc, "blurTonePct", jsonNum(std::clamp(cfg.blurTonePct, 0, 100)));
    setJsonKey(doc, "desktopBlurScalePct", jsonNum(std::clamp(cfg.desktopBlurScalePct, 25, 400)));
    setJsonKey(doc, "rimBlurPct", jsonNum(std::clamp(cfg.rimBlurPct, 100, 800)));
    setJsonKey(doc, "rimBoostPct", jsonNum(std::clamp(cfg.rimBoostPct, 0, 100)));
    setJsonKey(doc, "lensBandPx", jsonNum(std::clamp(cfg.lensBandPx, 0, 64)));
    setJsonKey(doc, "lensBendPx", jsonNum(std::clamp(cfg.lensBendPx, 0, 40)));
    setJsonKey(doc, "lensCurveTenths", jsonNum(std::clamp(cfg.lensCurveTenths, 10, 80)));
    setJsonKey(doc, "lensRgbSplit", jsonBool(cfg.lensRgbSplit));
    setJsonKey(doc, "glassStyle", jsonStr(cfg.glassStyle == "droplet" || cfg.glassStyle == "sheet" ? cfg.glassStyle : "islands"));
    setJsonKey(doc, "motionStyle", jsonStr("glide"));  // one motion style: older files said brisk or bouncy
    setJsonKey(doc, "popoutTintPct", jsonNum(std::clamp(cfg.popoutTintPct, 0, 100)));
    setJsonKey(doc, "windowTintPct", jsonNum(std::clamp(cfg.windowTintPct, 0, 100)));
    setJsonKey(doc, "seedColor", jsonStr(cfg.seedColor));
    setJsonKey(doc, "seedFromWallpaper", jsonBool(cfg.seedFromWallpaper));
    if (!cfg.wallpaperSeedColor.empty()) setJsonKey(doc, "wallpaperSeedColor", jsonStr(cfg.wallpaperSeedColor));
    setJsonKey(doc, "paletteVariant", jsonNum(std::clamp(cfg.paletteVariant, 0, 4)));
    setJsonKey(doc, "gradientSweepDeg", jsonNum(std::clamp(cfg.gradientSweepDeg, 0, 90)));
    setJsonKey(doc, "gradientContrastPct", jsonNum(std::clamp(cfg.gradientContrastPct, 0, 100)));
    setJsonKey(doc, "cursorSize", jsonNum(std::clamp(cfg.cursorSize, 24, 96)));
    if (!cfg.cursorTheme.empty()) setJsonKey(doc, "cursorTheme", jsonStr(cfg.cursorTheme));
    if (!cfg.darkCursorTheme.empty()) setJsonKey(doc, "darkCursorTheme", jsonStr(cfg.darkCursorTheme));
    setJsonKey(doc, "wallpaperPath", jsonStr(cfg.wallpaperPath));
    setJsonKey(doc, "darkWallpaperPath", jsonStr(cfg.darkWallpaperPath));

    {
        json::Value wr;
        wr.kind = json::Value::Array;
        for (const auto &r : cfg.windowRules) {
            if (r.appId.empty()) continue;
            json::Value item;
            item.kind = json::Value::Object;
            item.o.emplace_back("appId", jsonStr(r.appId));
            item.o.emplace_back("blur", jsonBool(r.blur));
            item.o.emplace_back("opacity", jsonNum(std::clamp(r.opacity, 10, 100)));
            item.o.emplace_back("edge", jsonNum(std::clamp(r.edge, 0, 8)));
            item.o.emplace_back("appBlur", jsonBool(r.appBlur));
            wr.a.push_back(std::move(item));
        }
        setJsonKey(doc, "windowRules", std::move(wr));
    }
    {
        json::Value so;
        so.kind = json::Value::Object;
        for (const auto &[k, val] : cfg.surfaceOpacity) so.o.emplace_back(k, jsonNum(std::clamp(val, 0, 100)));
        setJsonKey(doc, "surfaceOpacity", std::move(so));
    }
    {
        json::Value co, lo, dko;
        co.kind = lo.kind = dko.kind = json::Value::Object;
        for (const auto &[k, hex] : cfg.colorOverridesLight) lo.o.emplace_back(k, jsonStr(hex));
        for (const auto &[k, hex] : cfg.colorOverridesDark) dko.o.emplace_back(k, jsonStr(hex));
        co.o.emplace_back("light", std::move(lo));
        co.o.emplace_back("dark", std::move(dko));
        setJsonKey(doc, "colorOverrides", std::move(co));
    }

    setJsonKey(doc, "scheme", schemeToJson(activeScheme));
    {
        json::Value schemes;
        schemes.kind = json::Value::Object;
        schemes.o.emplace_back("light", schemeToJson(lightScheme));
        schemes.o.emplace_back("dark", schemeToJson(darkScheme));
        setJsonKey(doc, "schemes", std::move(schemes));
    }

    std::ostringstream out;
    dumpJson(out, doc, 0);
    out << '\n';
    if (!writeAtomic(jPath, out.str())) return false;

    if (!cPath.empty()) {
        std::map<std::string, std::map<std::string, std::string>> iniUpd;
        iniUpd["Desktop"]["wallpaperPath"] = escapeIniString(cfg.wallpaperPath);
        iniUpd["Desktop"]["darkWallpaperPath"] = escapeIniString(cfg.darkWallpaperPath);
        // Theme/lastDarkMode is not written here: it's telemetry-service's cache of the
        // compositor's flag, kept by myshell-settingsd (svc/appearance.cpp) on the core.
        iniUpd["Theme"]["seedColor"] = cfg.seedColor;
        iniUpd["Theme"]["seedFromWallpaper"] = cfg.seedFromWallpaper ? "true" : "false";
        iniUpd["Theme"]["paletteVariant"] = std::to_string(std::clamp(cfg.paletteVariant, 0, 4));
        iniUpd["Theme"]["gradientSweepDeg"] = std::to_string(std::clamp(cfg.gradientSweepDeg, 0, 90));
        iniUpd["Theme"]["gradientContrastPct"] = std::to_string(std::clamp(cfg.gradientContrastPct, 0, 100));
        iniUpd["Theme"]["lastCursorSize"] = std::to_string(std::clamp(cfg.cursorSize, 24, 96));
        if (!cfg.cursorTheme.empty()) iniUpd["Theme"]["lastCursorTheme"] = escapeIniString(cfg.cursorTheme);
        if (!cfg.darkCursorTheme.empty()) iniUpd["Theme"]["lastDarkCursorTheme"] = escapeIniString(cfg.darkCursorTheme);
        iniUpd["Theme"]["colorOverrides"] = escapeIniString(buildCompactOverridesJson(cfg));
        iniUpd["Theme"]["surfaceOpacity"] = escapeIniString(buildCompactSurfaceJson(cfg.surfaceOpacity));
        iniUpd["Frame"]["radiusPx"] = std::to_string(std::clamp(cfg.frameRadiusPx, 0, 32));
        iniUpd["Frame"]["windowHeightPct"] = std::to_string(std::clamp(cfg.windowHeightPct, 10, 100));
        iniUpd["Frame"]["popoutHeightPct"] = std::to_string(std::clamp(cfg.popoutHeightPct, 10, 300));
        iniUpd["Frame"]["ambientPct"] = std::to_string(std::clamp(cfg.ambientPct, 0, 100));
        iniUpd["Frame"]["windowReceiverPct"] = std::to_string(std::clamp(cfg.windowReceiverPct, 0, 100));
        iniUpd["Frame"]["bloomStrengthLightPct"] = std::to_string(std::clamp(cfg.bloomStrengthLightPct, 0, 300));
        iniUpd["Frame"]["bloomStrengthDarkPct"] = std::to_string(std::clamp(cfg.bloomStrengthDarkPct, 0, 300));
        iniUpd["Frame"]["bloomBackLightPct"] = std::to_string(std::clamp(cfg.bloomBackLightPct, 0, 500));
        iniUpd["Frame"]["bloomBackDarkPct"] = std::to_string(std::clamp(cfg.bloomBackDarkPct, 0, 500));
        iniUpd["Frame"]["bloomReflectLightPct"] = std::to_string(std::clamp(cfg.bloomReflectLightPct, 0, 300));
        iniUpd["Frame"]["bloomReflectDarkPct"] = std::to_string(std::clamp(cfg.bloomReflectDarkPct, 0, 300));
        iniUpd["Frame"]["bloomSizePx"] = std::to_string(std::clamp(cfg.bloomSizePx, 1, 16));
        iniUpd["Frame"]["bloomTailPct"] = std::to_string(std::clamp(cfg.bloomTailPct, 0, 100));
        iniUpd["Frame"]["bloomShadows"] = cfg.bloomShadows ? "true" : "false";
        iniUpd["Frame"]["bloomAllSides"] = cfg.bloomAllSides ? "true" : "false";
        iniUpd["Blur"]["windows"] = cfg.blurWindows ? "true" : "false";
        iniUpd["Blur"]["popouts"] = cfg.blurPopouts ? "true" : "false";
        iniUpd["Blur"]["dock"] = cfg.blurDock ? "true" : "false";
        iniUpd["Blur"]["bar"] = cfg.blurBar ? "true" : "false";
        iniUpd["Blur"]["experimentalSkiaUi"] = cfg.experimentalSkiaUi ? "true" : "false";
        iniUpd["Blur"]["experimentalDamageOverlay"] = cfg.experimentalDamageOverlay ? "true" : "false";
        iniUpd["Blur"]["experimentalBlurBoxes"] = cfg.experimentalBlurBoxes ? "true" : "false";
        iniUpd["Blur"]["radius"] = std::to_string(std::clamp(cfg.blurRadius, 1, 20));
        iniUpd["Blur"]["passes"] = std::to_string(std::clamp(cfg.blurPasses, 1, 4));
        iniUpd["Blur"]["tonePct"] = std::to_string(std::clamp(cfg.blurTonePct, 0, 100));
        iniUpd["Blur"]["desktopScalePct"] = std::to_string(std::clamp(cfg.desktopBlurScalePct, 25, 400));
        iniUpd["Blur"]["rimBlurPct"] = std::to_string(std::clamp(cfg.rimBlurPct, 100, 800));
        iniUpd["Blur"]["rimBoostPct"] = std::to_string(std::clamp(cfg.rimBoostPct, 0, 100));
        iniUpd["Blur"]["lensBandPx"] = std::to_string(std::clamp(cfg.lensBandPx, 0, 64));
        iniUpd["Blur"]["lensBendPx"] = std::to_string(std::clamp(cfg.lensBendPx, 0, 40));
        iniUpd["Blur"]["lensCurveTenths"] = std::to_string(std::clamp(cfg.lensCurveTenths, 10, 80));
        iniUpd["Blur"]["lensRgbSplit"] = cfg.lensRgbSplit ? "true" : "false";
        iniUpd["Blur"]["glassStyle"] = cfg.glassStyle;
        iniUpd["Blur"]["popoutTintPct"] = std::to_string(std::clamp(cfg.popoutTintPct, 0, 100));
        iniUpd["Blur"]["windowTintPct"] = std::to_string(std::clamp(cfg.windowTintPct, 0, 100));
        iniUpd["Motion"]["style"] = "glide";  // one motion style (the plugin pins it too)
        iniUpd["WindowRules"]["json"] = escapeIniString(buildCompactRulesJson(cfg.windowRules));
        updateIniSections(cPath, iniUpd);
    }
    return true;
}

bool sendWmIpc(const std::string &payload) {
    const char *env = std::getenv("MYSHELL_WM_SOCKET");
    const char *runtime = std::getenv("XDG_RUNTIME_DIR");
    std::string path;
    if (env && *env) {
        path = env[0] == '/' ? std::string(env) : (runtime && *runtime ? std::string(runtime) + "/" + env : std::string());
    } else if (runtime && *runtime) {
        path = std::string(runtime) + "/myshell-wm.sock";
    }
    if (path.empty() || path.size() >= sizeof(sockaddr_un::sun_path)) return false;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    bool ok = false;
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0) {
        size_t off = 0;
        while (off < payload.size()) {
            const ssize_t n = ::send(fd, payload.data() + off, payload.size() - off, MSG_NOSIGNAL);
            if (n <= 0) break;
            off += size_t(n);
        }
        ok = off == payload.size();
    }
    ::close(fd);
    return ok;
}

void applyDesktopDarkMode(bool dark) {
    // Notify the compositor plugin first so its ColorScheme state, darkOverride,
    // Skia bars, and desktop update in sync with gsettings/gtk/kdeglobals.
    const std::string msg = "HELLO settings " + std::to_string(::getpid()) + "\nSET_DARK " + (dark ? "1" : "0") + "\n";
    if (sendWmIpc(msg)) return;
    const char *scheme = dark ? "prefer-dark" : "default";
    const char *gtk = dark ? "adw-gtk3-dark" : "adw-gtk3";
    const char *const a1[] = {"gsettings", "set", "org.gnome.desktop.interface", "color-scheme", scheme, nullptr};
    const char *const a2[] = {"gsettings", "set", "org.gnome.desktop.interface", "gtk-theme", gtk, nullptr};
    const char *const a3[] = {"plasma-apply-colorscheme", dark ? "BreezeDark" : "BreezeLight", nullptr};
    spawnDetachedArgs(a1);
    spawnDetachedArgs(a2);
    spawnDetachedArgs(a3);
}

void applyDesktopCursorSize(int size) {
    const std::string s = std::to_string(std::clamp(size, 24, 96));
    const std::string msg = "HELLO settings " + std::to_string(::getpid()) + "\nSET_CURSOR_SIZE " + s + "\n";
    sendWmIpc(msg);
    const char *const args[] = {"gsettings", "set", "org.gnome.desktop.interface", "cursor-size", s.c_str(), nullptr};
    spawnDetachedArgs(args);
}

std::string effectiveCursorTheme(const AppearanceConfig &cfg) {
    if (cfg.isDarkMode && !cfg.darkCursorTheme.empty()) return cfg.darkCursorTheme;
    return cfg.cursorTheme;
}

void applyDesktopCursorTheme(const std::string &theme) {
    if (theme.empty() || theme.find('/') != std::string::npos || theme.find("..") != std::string::npos) return;
    const std::string msg = "HELLO settings " + std::to_string(::getpid()) + "\nSET_CURSOR_THEME " + theme + "\n";
    sendWmIpc(msg);
    const char *const args[] = {"gsettings", "set", "org.gnome.desktop.interface", "cursor-theme", theme.c_str(), nullptr};
    spawnDetachedArgs(args);
    if (const char *home = std::getenv("HOME"); home && *home) {
        const std::string path = std::string(home) + "/.icons/default/index.theme";
        writeAtomic(path, "[Icon Theme]\nInherits=" + theme + "\n");
    }
}

void applyGlassLens(int bandPx, int bendPx, int curveTenths, bool rgbSplit) {
    const std::string band = std::to_string(std::clamp(bandPx, 0, 64));
    const std::string bend = std::to_string(std::clamp(bendPx, 0, 40));
    char curve[16];
    std::snprintf(curve, sizeof curve, "%.1f", std::clamp(curveTenths, 10, 80) / 10.0);
    const char *split = rgbSplit ? "1" : "0";
    const char *const args[] = {"stillwater-core", "msg", "plugin", "lens", band.c_str(), bend.c_str(), curve, split, nullptr};
    spawnDetachedArgs(args);
}

bool openWallpaperGenerator() {
    const char *path = std::getenv("PATH");
    bool found = false;
    for (std::string dirs = path ? path : "/usr/local/bin:/usr/bin"; !dirs.empty() && !found;) {
        const size_t c = dirs.find(':');
        const std::string d = dirs.substr(0, c);
        found = !d.empty() && ::access((d + "/stillwater-wallpaper-viewer").c_str(), X_OK) == 0;
        dirs = c == std::string::npos ? std::string() : dirs.substr(c + 1);
    }
    if (!found) return false;
    const char *const args[] = {"stillwater-wallpaper-viewer", nullptr};
    spawnDetachedArgs(args);
    return true;
}

bool sendWmWallpaper(const std::string &path) {
    const std::string msg = "HELLO settings " + std::to_string(::getpid()) + "\nSET_WALLPAPER " + path + "\n";
    return sendWmIpc(msg);
}

std::string wallpaperCacheDir() {
    const char *xdg = std::getenv("XDG_CACHE_HOME");
    std::string root = (xdg && *xdg) ? std::string(xdg) : std::string();
    if (root.empty()) {
        const char *home = std::getenv("HOME");
        root = (home && *home) ? (std::string(home) + "/.cache") : "/tmp";
    }
    const std::string dir = root + "/myshell/wallpapers";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

std::string wallpaperCacheKey(const std::string &path, int targetW, int targetH) {
    if (path.empty()) return "";
    std::error_code ec;
    auto st = fs::status(path, ec);
    if (!fs::exists(st)) return "";
    auto mtime = fs::last_write_time(path, ec).time_since_epoch().count();
    auto sz = fs::file_size(path, ec);
    uint64_t h = 14695981039346656037ULL;
    for (char c : path) h = (h ^ uint64_t(static_cast<unsigned char>(c))) * 1099511628211ULL;
    h = (h ^ uint64_t(mtime)) * 1099511628211ULL;
    h = (h ^ uint64_t(sz)) * 1099511628211ULL;
    h = (h ^ uint64_t(targetW)) * 1099511628211ULL;
    h = (h ^ uint64_t(targetH)) * 1099511628211ULL;
    char buf[40];
    std::snprintf(buf, sizeof(buf), "wp_%016llx.png", static_cast<unsigned long long>(h));
    return std::string(buf);
}

#if SETTINGS_HAVE_SKIA
sk_sp<SkImage> loadFileImage(const std::string &path) {
    if (path.empty()) return nullptr;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return nullptr;
    auto data = SkData::MakeFromFileName(path.c_str());
    if (!data || data->size() == 0) return nullptr;
    return SkImages::DeferredFromEncodedData(std::move(data));
}

// The shell's algorithm (palette::seedFromPixels), as the plugin runs it on the wallpaper too, so
// a seed picked here is the one the session keeps.
std::string extractWallpaperSeed(const sk_sp<SkImage> &img) {
    if (!img) return "";
    constexpr int kSide = 128;
    SkBitmap bm;
    if (!bm.tryAllocN32Pixels(kSide, kSide)) return "";
    bm.eraseColor(SK_ColorTRANSPARENT);
    {
        SkCanvas canvas(bm);
        canvas.drawImageRect(img, SkRect::MakeWH(float(kSide), float(kSide)), SkSamplingOptions(SkFilterMode::kLinear), nullptr);
    }
    // N32 is BGRA in memory on little-endian: each pixel reads as 0xAARRGGBB.
    return palette::seedFromPixels(static_cast<const uint32_t *>(bm.getPixels()), kSide, kSide, int(bm.rowBytesAsPixels()));
}

bool saveThumbnailToDisk(const sk_sp<SkImage> &img, const std::string &destPath, int targetW, int targetH) {
    if (!img || destPath.empty() || targetW <= 0 || targetH <= 0) return false;

    const int srcW = img->width();
    const int srcH = img->height();
    if (srcW <= 0 || srcH <= 0) return false;

    const float scale = std::max(float(targetW) / float(srcW), float(targetH) / float(srcH));
    const float cropW = float(targetW) / scale;
    const float cropH = float(targetH) / scale;
    const float cropX = (float(srcW) - cropW) * 0.5f;
    const float cropY = (float(srcH) - cropH) * 0.5f;

    SkBitmap bm;
    if (!bm.tryAllocN32Pixels(targetW, targetH)) return false;
    bm.eraseColor(SK_ColorTRANSPARENT);
    {
        SkCanvas canvas(bm);
        SkPaint paint;
        const SkRect srcRect = SkRect::MakeXYWH(cropX, cropY, cropW, cropH);
        const SkRect dstRect = SkRect::MakeWH(float(targetW), float(targetH));
        canvas.drawImageRect(img, srcRect, dstRect, SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &paint, SkCanvas::kFast_SrcRectConstraint);
    }
    bm.setImmutable();

    std::error_code ec;
    fs::path p(destPath);
    fs::create_directories(p.parent_path(), ec);

    SkDynamicMemoryWStream stream;
    SkPixmap pm;
    if (!bm.peekPixels(&pm)) return false;
    if (!SkPngEncoder::Encode(&stream, pm, {})) return false;

    sk_sp<SkData> encoded = stream.detachAsData();
    if (!encoded || encoded->size() == 0) return false;

    const std::string tmp = destPath + ".tmp-" + std::to_string(::getpid()) + "-" + std::to_string(reinterpret_cast<uintptr_t>(img.get()));
    {
        std::ofstream out(tmp, std::ios::binary);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(encoded->data()), encoded->size());
        if (!out) {
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, destPath, ec);
    return !ec;
}
#endif

std::vector<WallpaperPreset> discoverWallpaperPresets() {
    std::vector<WallpaperPreset> out;
    std::error_code ec;

    // 1. Fedora Workstation webp backgrounds (paired light/dark)
    const std::string fwDir = "/usr/share/backgrounds/fedora-workstation";
    if (fs::is_directory(fwDir, ec)) {
        for (const auto &entry : fs::directory_iterator(fwDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const std::string p = entry.path().string();
            if (p.size() > 11 && p.compare(p.size() - 11, 11, "_light.webp") == 0) {
                std::string stem = entry.path().stem().string();
                stem = stem.substr(0, stem.size() - 6);
                std::string dark = fwDir + "/" + stem + "_dark.webp";
                if (!fs::is_regular_file(dark, ec)) dark.clear();
                std::string label = stem;
                if (!label.empty()) label[0] = char(std::toupper(static_cast<unsigned char>(label[0])));
                out.push_back({stem, label, p, p, dark});
            }
        }
    }

    // 2. /usr/share/wallpapers collections (with contents/screenshot.* and contents/images)
    const std::string wpDir = "/usr/share/wallpapers";
    if (fs::is_directory(wpDir, ec)) {
        for (const auto &dentry : fs::directory_iterator(wpDir, ec)) {
            if (!dentry.is_directory(ec)) continue;
            const std::string dname = dentry.path().filename().string();
            const std::string contents = (dentry.path() / "contents").string();
            if (!fs::is_directory(contents, ec)) continue;

            std::string thumb;
            for (const char *ext : {".png", ".jpg", ".jpeg", ".webp"}) {
                const std::string t = contents + "/screenshot" + ext;
                if (fs::is_regular_file(t, ec)) { thumb = t; break; }
            }

            std::string mainImg;
            const std::string imgDir = contents + "/images";
            if (fs::is_directory(imgDir, ec)) {
                std::string best;
                for (const auto &ientry : fs::directory_iterator(imgDir, ec)) {
                    if (ientry.is_regular_file(ec)) {
                        const std::string ip = ientry.path().string();
                        if (ip > best) best = ip;
                    }
                }
                mainImg = best;
            }
            if (mainImg.empty() && !thumb.empty()) mainImg = thumb;

            std::string darkImg;
            const std::string darkDir = contents + "/images_dark";
            if (fs::is_directory(darkDir, ec)) {
                std::string best;
                for (const auto &ientry : fs::directory_iterator(darkDir, ec)) {
                    if (ientry.is_regular_file(ec)) {
                        const std::string ip = ientry.path().string();
                        if (ip > best) best = ip;
                    }
                }
                darkImg = best;
            }

            if (!mainImg.empty()) {
                out.push_back({dname, dname, mainImg, thumb.empty() ? mainImg : thumb, darkImg});
            }
        }
    }

    // 3. User's ~/Pictures/
    if (const char *home = std::getenv("HOME"); home && *home) {
        const std::string picDir = std::string(home) + "/Pictures";
        if (fs::is_directory(picDir, ec)) {
            for (const auto &entry : fs::directory_iterator(picDir, ec)) {
                if (!entry.is_regular_file(ec)) continue;
                const std::string ext = entry.path().extension().string();
                if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp") {
                    const std::string name = entry.path().stem().string();
                    if (name.find("Screenshot") != std::string::npos || name.find("grim") != std::string::npos) continue;
                    std::string label = name;
                    if (label.size() > 20) label = label.substr(0, 18) + "…";
                    out.push_back({"user_" + name, label, entry.path().string(), entry.path().string(), ""});
                }
            }
        }
    }

    std::sort(out.begin(), out.end(), [](const WallpaperPreset &a, const WallpaperPreset &b) {
        return a.name < b.name;
    });

    return out;
}

std::vector<CursorThemeInfo> discoverCursorThemes() {
    std::vector<CursorThemeInfo> out;
    std::vector<std::pair<std::string, bool>> searchDirs;  // path, userLocal

    auto addSearchDir = [&](const std::string &p, bool userLocal) {
        if (p.empty()) return;
        for (const auto &existing : searchDirs) {
            if (existing.first == p) return;
        }
        searchDirs.emplace_back(p, userLocal);
    };

    if (const char *xcur = std::getenv("XCURSOR_PATH"); xcur && *xcur) {
        std::istringstream ss(xcur);
        std::string item;
        const char *home = std::getenv("HOME");
        while (std::getline(ss, item, ':')) {
            if (item.empty()) continue;
            if (item.size() >= 2 && item[0] == '~' && item[1] == '/' && home && *home) {
                item = std::string(home) + item.substr(1);
            }
            const bool isUser = home && *home && item.rfind(home, 0) == 0;
            addSearchDir(item, isUser);
        }
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        addSearchDir(std::string(home) + "/.local/share/icons", true);
        addSearchDir(std::string(home) + "/.icons", true);
    }
    if (const char *xdgData = std::getenv("XDG_DATA_DIRS"); xdgData && *xdgData) {
        std::istringstream ss(xdgData);
        std::string item;
        while (std::getline(ss, item, ':')) {
            if (!item.empty()) addSearchDir(item + "/icons", false);
        }
    }
    addSearchDir("/usr/local/share/icons", false);
    addSearchDir("/usr/share/icons", false);

    auto lowerStr = [](std::string s) {
        for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };

    std::vector<std::string> seenIds;
    std::error_code ec;
    for (const auto &[root, isUser] : searchDirs) {
        if (!fs::is_directory(root, ec)) continue;
        for (const auto &entry : fs::directory_iterator(root, ec)) {
            if (!entry.is_directory(ec)) continue;
            const std::string id = entry.path().filename().string();
            if (id.empty() || id[0] == '.' || id == "default") continue;
            if (std::find(seenIds.begin(), seenIds.end(), id) != seenIds.end()) continue;

            const fs::path cursorsDir = entry.path() / "cursors";
            if (!fs::is_directory(cursorsDir, ec)) continue;

            bool hasCursorFile = false;
            for (const auto &cf : fs::directory_iterator(cursorsDir, ec)) {
                (void)cf;
                hasCursorFile = true;
                break;
            }
            if (!hasCursorFile) continue;

            seenIds.push_back(id);
            CursorThemeInfo info;
            info.id = id;
            info.name = id;
            info.dirPath = entry.path().string();
            info.userLocal = isUser;

            const fs::path indexPath = entry.path() / "index.theme";
            if (fs::is_regular_file(indexPath, ec)) {
                std::ifstream in(indexPath);
                std::string line;
                bool inIconTheme = false;
                while (std::getline(in, line)) {
                    line = trim(line);
                    if (line.empty() || line[0] == '#') continue;
                    if (line.front() == '[' && line.back() == ']') {
                        inIconTheme = (line == "[Icon Theme]");
                        continue;
                    }
                    if (!inIconTheme) continue;
                    if (line.rfind("Name=", 0) == 0) {
                        const std::string v = trim(line.substr(5));
                        if (!v.empty()) info.name = v;
                    } else if (line.rfind("Comment=", 0) == 0) {
                        info.comment = trim(line.substr(8));
                    }
                }
            }
            out.push_back(std::move(info));
        }
    }

    std::sort(out.begin(), out.end(), [&](const CursorThemeInfo &a, const CursorThemeInfo &b) {
        const std::string la = lowerStr(a.name), lb = lowerStr(b.name);
        if (la != lb) return la < lb;
        return a.id < b.id;
    });
    return out;
}

#if SETTINGS_HAVE_SKIA
namespace {
uint32_t readLe32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
}  // namespace

sk_sp<SkImage> loadCursorThemePreview(const std::string &dirPath, int preferredSize) {
    std::error_code ec;
    const fs::path cdir = fs::path(dirPath) / "cursors";
    if (!fs::is_directory(cdir, ec)) return nullptr;

    fs::path chosen;
    for (const char *cand : {"left_ptr", "default", "arrow", "top_left_arrow"}) {
        const fs::path p = cdir / cand;
        if (fs::exists(p, ec)) { chosen = p; break; }
    }
    if (chosen.empty()) {
        for (const auto &entry : fs::directory_iterator(cdir, ec)) {
            if (entry.is_regular_file(ec) || entry.is_symlink(ec)) {
                chosen = entry.path();
                break;
            }
        }
    }
    if (chosen.empty()) return nullptr;

    std::ifstream in(chosen, std::ios::binary | std::ios::ate);
    if (!in) return nullptr;
    const std::streamsize sz = in.tellg();
    if (sz < 16 || sz > 8 * 1024 * 1024) return nullptr;
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!in.read(reinterpret_cast<char *>(buf.data()), sz)) return nullptr;

    if (buf[0] != 'X' || buf[1] != 'c' || buf[2] != 'u' || buf[3] != 'r') return nullptr;
    const uint32_t hdrSize = readLe32(buf.data() + 4);
    const uint32_t ntoc = readLe32(buf.data() + 12);
    if (hdrSize < 16 || uint64_t(hdrSize) + uint64_t(ntoc) * 12 > buf.size()) return nullptr;

    constexpr uint32_t kImageType = 0xfffd0002u;
    uint32_t bestPos = 0;
    int bestDiff = 1 << 30;
    for (uint32_t i = 0; i < ntoc; ++i) {
        const uint8_t *toc = buf.data() + hdrSize + i * 12;
        const uint32_t type = readLe32(toc);
        const uint32_t subtype = readLe32(toc + 4);
        const uint32_t pos = readLe32(toc + 8);
        if (type != kImageType) continue;
        const int diff = std::abs(int(subtype) - preferredSize);
        if (bestPos == 0 || diff < bestDiff) {
            bestDiff = diff;
            bestPos = pos;
        }
    }
    if (bestPos == 0 || uint64_t(bestPos) + 36 > buf.size()) return nullptr;

    const uint8_t *img = buf.data() + bestPos;
    const uint32_t chunkHdr = readLe32(img);
    const uint32_t chunkType = readLe32(img + 4);
    const uint32_t w = readLe32(img + 16);
    const uint32_t h = readLe32(img + 20);
    if (chunkHdr < 36 || chunkType != kImageType || w == 0 || h == 0 || w > 512 || h > 512) return nullptr;
    const uint64_t pixBytes = uint64_t(w) * uint64_t(h) * 4;
    if (uint64_t(bestPos) + chunkHdr + pixBytes > buf.size()) return nullptr;

    const SkImageInfo info = SkImageInfo::Make(int(w), int(h), kBGRA_8888_SkColorType, kPremul_SkAlphaType);
    SkBitmap bm;
    if (!bm.tryAllocPixels(info)) return nullptr;
    const uint8_t *src = buf.data() + bestPos + chunkHdr;
    for (uint32_t y = 0; y < h; ++y) {
        std::memcpy(bm.getAddr(0, int(y)), src + size_t(y) * w * 4, size_t(w) * 4);
    }
    bm.setImmutable();
    return bm.asImage();
}
#endif

}  // namespace settings
