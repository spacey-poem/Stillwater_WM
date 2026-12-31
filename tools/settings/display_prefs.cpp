#include "display_prefs.hpp"
#include "util/workspace_assignments.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace settings {

namespace {

namespace fs = std::filesystem;

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string configRoot() {
    const char *cfg = std::getenv("XDG_CONFIG_HOME");
    if (cfg && *cfg) return cfg;
    const char *home = std::getenv("HOME");
    return (home && *home) ? (std::string(home) + "/.config") : std::string();
}

bool parseBoolStr(std::string s, bool fallback) {
    s = trim(s);
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (s == "true" || s == "1" || s == "yes" || s == "on") return true;
    if (s == "false" || s == "0" || s == "no" || s == "off") return false;
    return fallback;
}

int parseIntStr(const std::string &s, int fallback, int minVal, int maxVal) {
    if (s.empty()) return fallback;
    char *end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (!end || *end != '\0') return fallback;
    return std::clamp(static_cast<int>(v), minVal, maxVal);
}

float parseFloatStr(const std::string &s, float fallback, float minVal, float maxVal) {
    if (s.empty()) return fallback;
    char *end = nullptr;
    const float v = std::strtof(s.c_str(), &end);
    if (!end || *end != '\0') return fallback;
    return std::clamp(v, minVal, maxVal);
}

bool writeAtomic(const std::string &path, const std::string &content) {
    if (path.empty()) return false;
    const fs::path p(path);
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    const fs::path tmp = p.string() + ".tmp." + std::to_string(::getpid());
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) {
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, p, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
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

}  // namespace

std::string displayTelemetryConfPath() {
    const std::string root = configRoot();
    return root.empty() ? std::string() : root + "/MyShell/TelemetryService.conf";
}

void clampDisplayConfig(DisplayConfig &cfg) {
    cfg.scale = std::clamp(cfg.scale, 1.0f, 2.0f);
    cfg.colorTemperatureK = std::clamp(cfg.colorTemperatureK, 1000, 6500);
    cfg.contrastPct = std::clamp(cfg.contrastPct, 50, 150);
    cfg.gammaPct = std::clamp(cfg.gammaPct, 50, 200);
    cfg.paperGrainStrengthPct = std::clamp(cfg.paperGrainStrengthPct, 5, 100);
    cfg.paperGrainSizePx = std::clamp(cfg.paperGrainSizePx, 1, 3);
    cfg.paperGrainTexturePct = std::clamp(cfg.paperGrainTexturePct, 0, 100);
}

DisplayConfig readDisplayConfig(const std::string &confPath) {
    DisplayConfig cfg;
    const std::string cPath = confPath.empty() ? displayTelemetryConfPath() : confPath;

    std::map<std::string, std::map<std::string, std::string>> ini;
    if (std::ifstream in(cPath); in) {
        std::string line, sec;
        while (std::getline(in, line)) {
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

    // Color
    if (const std::string s = iniVal("Color", "temperatureK"); !s.empty())
        cfg.colorTemperatureK = parseIntStr(s, cfg.colorTemperatureK, 1000, 6500);
    if (const std::string s = iniVal("Color", "contrastPct"); !s.empty())
        cfg.contrastPct = parseIntStr(s, cfg.contrastPct, 50, 150);
    if (const std::string s = iniVal("Color", "gammaPct"); !s.empty())
        cfg.gammaPct = parseIntStr(s, cfg.gammaPct, 50, 200);
    if (const std::string s = iniVal("Color", "invert"); !s.empty())
        cfg.invertColors = parseBoolStr(s, cfg.invertColors);

    // PaperGrain
    if (const std::string s = iniVal("PaperGrain", "enabled"); !s.empty())
        cfg.paperGrainEnabled = parseBoolStr(s, cfg.paperGrainEnabled);
    if (const std::string s = iniVal("PaperGrain", "strengthPct"); !s.empty())
        cfg.paperGrainStrengthPct = parseIntStr(s, cfg.paperGrainStrengthPct, 5, 100);
    if (const std::string s = iniVal("PaperGrain", "sizePx"); !s.empty())
        cfg.paperGrainSizePx = parseIntStr(s, cfg.paperGrainSizePx, 1, 3);
    if (const std::string s = iniVal("PaperGrain", "texturePct"); !s.empty())
        cfg.paperGrainTexturePct = parseIntStr(s, cfg.paperGrainTexturePct, 0, 100);
    if (const std::string s = iniVal("PaperGrain", "hideFullscreen"); !s.empty())
        cfg.paperGrainHideFullscreen = parseBoolStr(s, cfg.paperGrainHideFullscreen);

    // Display
    if (const std::string s = iniVal("Display", "scale"); !s.empty())
        cfg.scale = parseFloatStr(s, cfg.scale, 1.0f, 2.0f);
    else if (const std::string s2 = iniVal("Display", "displayScale"); !s2.empty())
        cfg.scale = parseFloatStr(s2, cfg.scale, 1.0f, 2.0f);

    clampDisplayConfig(cfg);
    return cfg;
}

bool writeDisplayConfig(const DisplayConfig &cfgIn, const std::string &confPath) {
    DisplayConfig cfg = cfgIn;
    clampDisplayConfig(cfg);
    const std::string cPath = confPath.empty() ? displayTelemetryConfPath() : confPath;
    if (cPath.empty()) return false;

    std::map<std::string, std::map<std::string, std::string>> iniUpd;

    iniUpd["Color"]["temperatureK"] = std::to_string(cfg.colorTemperatureK);
    iniUpd["Color"]["contrastPct"] = std::to_string(cfg.contrastPct);
    iniUpd["Color"]["gammaPct"] = std::to_string(cfg.gammaPct);
    iniUpd["Color"]["invert"] = cfg.invertColors ? "true" : "false";

    iniUpd["PaperGrain"]["enabled"] = cfg.paperGrainEnabled ? "true" : "false";
    iniUpd["PaperGrain"]["strengthPct"] = std::to_string(cfg.paperGrainStrengthPct);
    iniUpd["PaperGrain"]["sizePx"] = std::to_string(cfg.paperGrainSizePx);
    iniUpd["PaperGrain"]["texturePct"] = std::to_string(cfg.paperGrainTexturePct);
    iniUpd["PaperGrain"]["hideFullscreen"] = cfg.paperGrainHideFullscreen ? "true" : "false";

    iniUpd["Display"]["scale"] = std::to_string(cfg.scale);

    updateIniSections(cPath, iniUpd);
    return true;
}

std::string wmSocketPath() {
    const char *env = std::getenv("MYSHELL_WM_SOCKET");
    const char *runtime = std::getenv("XDG_RUNTIME_DIR");
    if (env && *env) {
        return env[0] == '/' ? std::string(env) : (runtime && *runtime ? std::string(runtime) + "/" + env : std::string());
    }
    if (runtime && *runtime) {
        return std::string(runtime) + "/myshell-wm.sock";
    }
    return {};
}

bool sendWmCommand(const std::string &cmd, std::string *replyOut = nullptr) {
    const std::string path = wmSocketPath();
    if (path.empty() || path.size() >= sizeof(sockaddr_un::sun_path)) return false;

    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;

    struct timeval tv{};
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);

    bool ok = false;
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0) {
        size_t off = 0;
        while (off < cmd.size()) {
            const ssize_t n = ::send(fd, cmd.data() + off, cmd.size() - off, MSG_NOSIGNAL);
            if (n <= 0) break;
            off += static_cast<size_t>(n);
        }
        ok = off == cmd.size();
        if (ok && replyOut) {
            replyOut->clear();
            char buf[4096];
            while (true) {
                const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
                if (n <= 0) break;
                replyOut->append(buf, static_cast<size_t>(n));
                if (replyOut->find('\n') != std::string::npos) break;
            }
        }
    }
    ::close(fd);
    return ok;
}

bool sendWmScale(float scale) {
    scale = std::clamp(scale, 1.0f, 2.0f);
    std::ostringstream msg;
    msg << "SET_SCALE " << scale << '\n';
    return sendWmCommand(msg.str());
}

float fetchWmScale() {
    std::string resp;
    if (!sendWmCommand("GET_SCALE\n", &resp)) return 0.f;
    const size_t pos = resp.find("EVENT:DISPLAY_SCALE ");
    if (pos != std::string::npos) {
        return std::strtof(resp.c_str() + pos + 20, nullptr);
    }
    return 0.f;
}

std::vector<MonitorInfo> parseMonitorsJson(const std::string &jsonText) {
    std::vector<MonitorInfo> out;
    const stillwater::json::Value root = stillwater::json::parse(jsonText);
    const stillwater::json::Value *arr = nullptr;
    if (root.isArray()) {
        arr = &root;
    } else if (root.isObject()) {
        arr = root.get("monitors");
    }
    if (!arr || !arr->isArray()) return out;

    for (const auto &item : arr->a) {
        if (!item.isObject()) continue;
        MonitorInfo m;
        m.name = item.str("name");
        if (m.name.empty()) continue;
        m.make = item.str("make");
        m.model = item.str("model");
        m.width = static_cast<int>(item.num("width"));
        m.height = static_cast<int>(item.num("height"));
        m.refreshMhz = static_cast<int>(item.num("refresh_mhz"));
        m.transform = item.str("transform", "normal");
        m.scale = item.num("scale", 1.0);
        if (const auto *cs = item.get("color_supported"); cs && cs->kind == stillwater::json::Value::Bool) {
            m.colorSupported = cs->b;
        }
        if (item.get("color_temperature_k")) m.colorTemperatureK = std::clamp(static_cast<int>(item.num("color_temperature_k", 6500)), 1000, 6500);
        if (item.get("contrast_pct")) m.contrastPct = std::clamp(static_cast<int>(item.num("contrast_pct", 100)), 50, 150);
        if (item.get("gamma_pct")) m.gammaPct = std::clamp(static_cast<int>(item.num("gamma_pct", 100)), 50, 200);
        if (const auto *inv = item.get("invert_colors"); inv && inv->kind == stillwater::json::Value::Bool) {
            m.invertColors = inv->b;
        }
        if (const auto *ss = item.get("saturation_supported"); ss && ss->kind == stillwater::json::Value::Bool) {
            m.saturationSupported = ss->b;
        }
        if (item.get("saturation_pct")) m.saturationPct = std::clamp(static_cast<int>(item.num("saturation_pct", 100)), 0, 200);
        m.vrrSupport = item.str("vrr_support", "no");
        m.vrr = item.str("vrr", "off");
        if (const auto *on = item.get("vrr_on"); on && on->kind == stillwater::json::Value::Bool) m.vrrOn = on->b;
        if (const auto *no = item.get("vrr_refused"); no && no->kind == stillwater::json::Value::Bool) m.vrrRefused = no->b;
        if (const auto *can = item.get("tearing_support"); can && can->kind == stillwater::json::Value::Bool) m.tearingSupport = can->b;
        m.tearing = item.str("tearing", "asked");
        if (const auto *on = item.get("tearing_on"); on && on->kind == stillwater::json::Value::Bool) m.tearingOn = on->b;
        m.x = static_cast<int>(item.num("x"));
        m.y = static_cast<int>(item.num("y"));
        m.logicalWidth = static_cast<int>(item.num("logical_width"));
        m.logicalHeight = static_cast<int>(item.num("logical_height"));
        if (const auto *pr = item.get("primary"); pr && pr->kind == stillwater::json::Value::Bool) m.primary = pr->b;
        if (const auto *vr = item.get("is_virtual"); vr && vr->kind == stillwater::json::Value::Bool) m.isVirtual = vr->b;
        m.maxWindows = static_cast<int>(item.num("max_windows"));
        if (const auto *modesVal = item.get("modes"); modesVal && modesVal->isArray()) {
            for (const auto &mv : modesVal->a) {
                if (!mv.isObject()) continue;
                MonitorMode mode;
                mode.width = static_cast<int>(mv.num("width"));
                mode.height = static_cast<int>(mv.num("height"));
                mode.refreshMhz = static_cast<int>(mv.num("refresh_mhz"));
                if (const auto *pref = mv.get("preferred"); pref && pref->kind == stillwater::json::Value::Bool) {
                    mode.preferred = pref->b;
                }
                if (mode.width > 0 && mode.height > 0) m.modes.push_back(mode);
            }
        }
        out.push_back(std::move(m));
    }
    return out;
}

void parseTileAreas(const std::string &reply, std::vector<MonitorInfo> &monitors) {
    const std::string prefix = "EVENT:TILE_AREAS ";
    const size_t at = reply.find(prefix);
    if (at == std::string::npos) return;
    const size_t from = at + prefix.size();
    std::istringstream in(reply.substr(from, reply.find('\n', from) - from));
    std::string name;
    TileArea a;
    while (in >> name >> a.x >> a.y >> a.w >> a.h)
        for (auto &m : monitors)
            if (m.name == name && a.w > 0 && a.h > 0) m.tiles = a;
}

std::vector<MonitorInfo> fetchWmMonitors() {
    std::string resp;
    if (!sendWmCommand("GET_MONITORS\n", &resp)) return {};
    const std::string prefix = "EVENT:MONITORS ";
    const size_t pos = resp.find(prefix);
    if (pos == std::string::npos) return {};
    size_t end = resp.find('\n', pos);
    if (end == std::string::npos) end = resp.size();
    std::vector<MonitorInfo> out = parseMonitorsJson(resp.substr(pos + prefix.size(), end - (pos + prefix.size())));
    // Which numbered workspace each extra one is: the interface layer's, not the core's.
    const std::string numbers = "EVENT:WORKSPACE_MONITORS ";
    if (out.size() > 1 && sendWmCommand("GET_WORKSPACE_MONITORS\n", &resp))
        if (const size_t at = resp.find(numbers); at != std::string::npos) {
            const size_t from = at + numbers.size();
            const auto map = stillwater::util::parseMonitorWorkspacesJson(resp.substr(from, resp.find('\n', from) - from));
            for (auto &m : out)
                if (auto it = map.find(m.name); it != map.end()) m.workspace = static_cast<int>(it->second);
        }
    if (!out.empty() && sendWmCommand("GET_TILE_AREAS\n", &resp)) parseTileAreas(resp, out);
    return out;
}

bool sendWmMonitorMode(const std::string &name, int width, int height, int refreshMhz) {
    if (name.empty() || width <= 0 || height <= 0) return false;
    std::ostringstream msg;
    msg << "SET_MONITOR_MODE " << name << ' ' << width << ' ' << height;
    if (refreshMhz > 0) msg << ' ' << refreshMhz;
    msg << '\n';
    std::string resp;
    if (!sendWmCommand(msg.str(), &resp)) return false;
    return resp.find("EVENT:MONITOR_ERROR") == std::string::npos;
}

bool sendWmMonitorTransform(const std::string &name, const std::string &transform) {
    if (name.empty() || transform.empty()) return false;
    std::ostringstream msg;
    msg << "SET_MONITOR_TRANSFORM " << name << ' ' << transform << '\n';
    std::string resp;
    if (!sendWmCommand(msg.str(), &resp)) return false;
    return resp.find("EVENT:MONITOR_ERROR") == std::string::npos;
}

bool sendWmMonitorScale(const std::string &name, float scale) {
    if (name.empty()) return false;
    scale = std::clamp(scale, 1.0f, 2.0f);
    std::ostringstream msg;
    msg << "SET_MONITOR_SCALE " << name << ' ' << scale << '\n';
    std::string resp;
    if (!sendWmCommand(msg.str(), &resp)) return false;
    return resp.find("EVENT:MONITOR_ERROR") == std::string::npos;
}

bool sendWmMonitorColor(const std::string &name, int temperatureK, int contrastPct, int gammaPct, bool invert,
                        int saturationPct) {
    if (name.empty()) return false;
    temperatureK = std::clamp(temperatureK, 1000, 6500);
    contrastPct = std::clamp(contrastPct, 50, 150);
    gammaPct = std::clamp(gammaPct, 50, 200);
    saturationPct = std::clamp(saturationPct, 0, 200);
    std::ostringstream msg;
    msg << "SET_MONITOR_COLOR " << name << ' ' << temperatureK << ' ' << contrastPct
        << ' ' << gammaPct << ' ' << (invert ? 1 : 0) << ' ' << saturationPct << '\n';
    std::string resp;
    if (!sendWmCommand(msg.str(), &resp)) return false;
    return resp.find("EVENT:MONITOR_ERROR") == std::string::npos;
}

static bool sendMonitorLine(const std::string &line) {
    std::string resp;
    if (!sendWmCommand(line, &resp)) return false;
    return resp.find("EVENT:MONITOR_ERROR") == std::string::npos;
}

bool sendWmMonitorPosition(const std::string &name, int x, int y) {
    if (name.empty()) return false;
    std::ostringstream msg;
    msg << "SET_MONITOR_POSITION " << name << ' ' << x << ' ' << y << '\n';
    return sendMonitorLine(msg.str());
}

bool sendWmMonitorVrr(const std::string &name, const std::string &mode) {
    if (name.empty()) return false;
    return sendMonitorLine("SET_MONITOR_VRR " + name + ' ' + mode + "\n");
}

bool sendWmMonitorTearing(const std::string &name, const std::string &mode) {
    if (name.empty()) return false;
    return sendMonitorLine("SET_MONITOR_TEARING " + name + ' ' + mode + "\n");
}

bool sendWmMonitorPrimary(const std::string &name) {
    if (name.empty()) return false;
    return sendMonitorLine("SET_MONITOR_PRIMARY " + name + "\n");
}

bool sendWmMonitorMaxWindows(const std::string &name, int maxWindows) {
    if (name.empty()) return false;
    std::ostringstream msg;
    msg << "SET_MONITOR_MAX_WINDOWS " << name << ' ' << std::clamp(maxWindows, 0, 16) << '\n';
    return sendMonitorLine(msg.str());
}

bool sendWmMonitorWorkspace(const std::string &name, int workspace) {
    if (name.empty()) return false;
    return sendMonitorLine("SET_WORKSPACE_MONITOR " + name + " " + std::to_string(std::clamp(workspace, 0, 10)) + "\n");
}

static bool sendMonitorLineWithError(const std::string &line, std::string *errorOut) {
    std::string resp;
    if (!sendWmCommand(line, &resp)) {
        if (errorOut) *errorOut = "Could not reach the compositor.";
        return false;
    }
    const std::string errPrefix = "EVENT:MONITOR_ERROR ";
    if (const size_t pos = resp.find(errPrefix); pos != std::string::npos) {
        if (errorOut) {
            const size_t from = pos + errPrefix.size();
            const size_t end = resp.find('\n', from);
            const std::string payload = resp.substr(from, end == std::string::npos ? std::string::npos : end - from);
            const stillwater::json::Value v = stillwater::json::parse(payload);
            const std::string msg = v.isObject() ? v.str("message") : std::string();
            *errorOut = msg.empty() ? payload : msg;
        }
        return false;
    }
    if (resp.find("EVENT:MONITORS ") == std::string::npos) {
        if (errorOut) *errorOut = "The compositor did not update the monitor list.";
        return false;
    }
    return true;
}

bool sendWmCreateVirtualOutput(int width, int height, int refreshMhz, float scale, const std::string &name,
                               std::string *errorOut) {
    if (width <= 0 || height <= 0) {
        if (errorOut) *errorOut = "Invalid resolution.";
        return false;
    }
    std::ostringstream msg;
    msg << "CREATE_VIRTUAL_OUTPUT " << width << ' ' << height << ' ' << std::max(0, refreshMhz);
    if (scale > 0.f || !name.empty()) msg << ' ' << (scale > 0.f ? scale : 0.f);
    if (!name.empty()) msg << ' ' << name;
    msg << '\n';
    return sendMonitorLineWithError(msg.str(), errorOut);
}

bool sendWmRemoveVirtualOutput(const std::string &name, std::string *errorOut) {
    if (name.empty()) {
        if (errorOut) *errorOut = "No virtual screen specified.";
        return false;
    }
    return sendMonitorLineWithError("REMOVE_VIRTUAL_OUTPUT " + name + "\n", errorOut);
}

std::vector<MonitorBrightnessInfo> parseBrightnessJson(const std::string &jsonText) {
    std::vector<MonitorBrightnessInfo> out;
    const stillwater::json::Value root = stillwater::json::parse(jsonText);
    const stillwater::json::Value *arr = root.isObject() ? root.get("monitors") : nullptr;
    if (!arr || !arr->isArray()) return out;
    for (const auto &item : arr->a) {
        if (!item.isObject()) continue;
        MonitorBrightnessInfo b;
        b.name = item.str("name");
        if (b.name.empty()) continue;
        b.internal = item.str("kind") == "backlight";
        b.state = item.str("state", "unsupported");
        b.percent = static_cast<int>(item.num("percent", -1));
        b.note = item.str("note");
        out.push_back(std::move(b));
    }
    return out;
}

std::vector<MonitorBrightnessInfo> fetchWmBrightness(bool refresh) {
    std::string resp;
    if (!sendWmCommand(refresh ? "GET_BRIGHTNESS refresh\n" : "GET_BRIGHTNESS\n", &resp)) return {};
    const std::string prefix = "EVENT:BRIGHTNESS ";
    const size_t pos = resp.find(prefix);
    if (pos == std::string::npos) return {};
    size_t end = resp.find('\n', pos);
    if (end == std::string::npos) end = resp.size();
    return parseBrightnessJson(resp.substr(pos + prefix.size(), end - (pos + prefix.size())));
}

bool sendWmMonitorBrightness(const std::string &name, int percent) {
    if (name.empty()) return false;
    std::ostringstream msg;
    msg << "SET_MONITOR_BRIGHTNESS " << name << ' ' << std::clamp(percent, 1, 100) << '\n';
    return sendWmCommand(msg.str());
}

int fetchWmAdaptiveBrightness() {
    std::string resp;
    if (!sendWmCommand("GET_ADAPTIVE_BRIGHTNESS\n", &resp)) return -1;
    const size_t pos = resp.find("EVENT:ADAPTIVE_BRIGHTNESS enabled=");
    if (pos == std::string::npos) return -1;
    return resp[pos + 34] == '1' ? 1 : 0;
}

bool sendWmAdaptiveBrightness(bool on) {
    return sendWmCommand(std::string("SET_ADAPTIVE_BRIGHTNESS enabled ") + (on ? "1" : "0") + "\n");
}

RotationInfo parseRotation(const std::string &jsonText) {
    RotationInfo r;
    const auto v = stillwater::json::parse(jsonText);
    if (!v.isObject()) return r;
    const auto yes = [&](const char *k) { const auto *b = v.get(k); return b && b->kind == stillwater::json::Value::Bool && b->b; };
    r.sensor = v.str("sensor"), r.panel = v.str("panel");
    r.axes = int(v.num("axes", 0)), r.side = std::clamp(int(v.num("side", -1)), -1, 3);
    r.folds = yes("folds"), r.touch = yes("touch"), r.turns = yes("turns"), r.locked = yes("locked");
    return r;
}

RotationInfo fetchWmRotation() {
    std::string resp;
    const std::string prefix = "EVENT:ROTATION ";
    if (!sendWmCommand("GET_ROTATION\n", &resp)) return {};
    const size_t pos = resp.find(prefix);
    if (pos == std::string::npos) return {};
    return parseRotation(resp.substr(pos + prefix.size(), resp.find('\n', pos) - pos - prefix.size()));
}

bool sendWmRotationUpright() { return sendWmCommand("ROTATION_UPRIGHT\n"); }

}  // namespace settings
