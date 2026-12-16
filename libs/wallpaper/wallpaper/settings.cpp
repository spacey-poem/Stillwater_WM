#include "wallpaper/settings.hpp"

#include "util/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>

namespace sw::wallpaper {
namespace json = stillwater::json;

namespace {

std::optional<json::Value> readObject(const std::string &path) {
    std::ifstream f(path);
    if (!f) return std::nullopt;
    std::stringstream ss;
    ss << f.rdbuf();
    json::Value v = json::parse(ss.str());
    if (!v.isObject()) return std::nullopt;
    return v;
}

void put(json::Value &obj, const std::string &key, double n) {
    json::Value num;
    num.kind = json::Value::Number;
    num.n = std::round(n * 100.0) / 100.0;  // 0.95, not 0.949999988
    for (auto &[k, v] : obj.o)
        if (k == key) { v = num; return; }
    obj.o.emplace_back(key, num);
}

}  // namespace

void Settings::clamp() {
    pitch = std::clamp(pitch, 0.f, 80.f);
    yaw = std::fmod(std::fmod(yaw, 360.f) + 360.f, 360.f);
    roll = std::clamp(roll, -180.f, 180.f);
    fov = std::clamp(fov, 10.f, 90.f);
    lightAzimuth = std::fmod(std::fmod(lightAzimuth, 360.f) + 360.f, 360.f);
    lightElevation = std::clamp(lightElevation, 8.f, 89.f);
    contrastDay = std::clamp(contrastDay, kContrastMin, kContrastMax);
    contrastNight = std::clamp(contrastNight, kContrastMin, kContrastMax);
}

void Settings::applyTo(Params &p) const {
    p.seed = seed;
    p.cameraPitchDeg = pitch;
    p.cameraYawDeg = yaw;
    p.cameraRollDeg = roll;
    p.fovDeg = fov;
    p.lightAzimuthDeg = lightAzimuth;
    p.lightElevationDeg = lightElevation;
    p.contrast = p.night ? contrastNight : contrastDay;
}

std::string settingsPath() {
    std::string root;
    if (const char *x = std::getenv("XDG_CONFIG_HOME"); x && *x) root = x;
    else if (const char *h = std::getenv("HOME"); h && *h) root = std::string(h) + "/.config";
    return root + "/myshell/wallpaper.json";
}

bool loadSettings(const std::string &path, Settings &s) {
    auto v = readObject(path);
    if (!v) return false;
    if (const json::Value *n = v->get("seed"); n && n->kind == json::Value::Number && n->n >= 0) s.seed = uint64_t(n->n);
    s.pitch = float(v->num("pitch", v->num("tilt", s.pitch)));
    s.yaw = float(v->num("yaw", s.yaw));
    s.roll = float(v->num("roll", s.roll));
    s.fov = float(v->num("fov", s.fov));
    s.lightAzimuth = float(v->num("lightAzimuth", s.lightAzimuth));
    s.lightElevation = float(v->num("lightElevation", s.lightElevation));
    s.contrastDay = float(v->num("contrastDay", s.contrastDay));
    s.contrastNight = float(v->num("contrastNight", s.contrastNight));
    s.clamp();
    return true;
}

bool saveSettings(const std::string &path, const Settings &s) {
    json::Value obj = readObject(path).value_or(json::Value{});
    obj.kind = json::Value::Object;
    put(obj, "seed", double(s.seed));
    put(obj, "pitch", s.pitch);
    put(obj, "yaw", s.yaw);
    put(obj, "roll", s.roll);
    put(obj, "fov", s.fov);
    put(obj, "lightAzimuth", s.lightAzimuth);
    put(obj, "lightElevation", s.lightElevation);
    put(obj, "contrastDay", s.contrastDay);
    put(obj, "contrastNight", s.contrastNight);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) return false;
        f << json::dump(obj) << '\n';
        if (!f) return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

}  // namespace sw::wallpaper
