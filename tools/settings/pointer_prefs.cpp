#include "pointer_prefs.hpp"

#include "util/json.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace settings {

int connectWm() {
    const char *env = std::getenv("MYSHELL_WM_SOCKET");
    const char *runtime = std::getenv("XDG_RUNTIME_DIR");
    std::string path;
    if (env && *env) path = env[0] == '/' ? std::string(env) : (runtime && *runtime ? std::string(runtime) + "/" + env : std::string());
    else if (runtime && *runtime) path = std::string(runtime) + "/myshell-wm.sock";
    if (path.empty() || path.size() >= sizeof(sockaddr_un::sun_path)) return -1;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    timeval tv{0, 250000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) != 0) { ::close(fd); return -1; }
    return fd;
}

bool sendLine(int fd, const std::string &line) {
    size_t off = 0;
    while (off < line.size()) {
        const ssize_t n = ::send(fd, line.data() + off, line.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += size_t(n);
    }
    return true;
}

const InputPrefs &inputDefaults() {
    static const InputPrefs d = {{"mouse_speed", 0},    {"mouse_accel", 1},    {"mouse_scroll", 1},
                                 {"mouse_natural", 0},  {"touchpad_speed", 0}, {"touchpad_scroll", 1},
                                 {"touchpad_swipe", 1}, {"tap_to_click", 1},   {"touchpad_natural", 1},
                                 {"mouse_debounce_ms", 0}, {"wheel_debounce_ms", 0},
                                 {"pen_button", 1}, {"pen_button2", 2}, {"pen_eraser", 3}, {"pen_pressure", 0}};
    return d;
}

const InputPrefs &keyboardDefaults() {
    static const InputPrefs d = {{"sticky_keys", 0}, {"sticky_ms", 3000}, {"shift_caps", 0}, {"caps_key", 0}, {"debounce_ms", 0}, {"games_keys_off", 1}, {"game_workspace", 1}, {"float_containers", 1}, {"float_on_top", 1}, {"floating_windows", 0}, {"floating_start", 0}, {"x11_floating", 1}, {"osk_float", 0}, {"osk_left", 0}, {"osk_top", 0}, {"osk_auto", 1}, {"osk_secret", 0}, {"rotate_auto", 1}, {"rotate_flip", 0}};
    return d;
}

InputPrefs parseInputEvent(const std::string &line) {
    InputPrefs out;
    const size_t at = line.find("EVENT:INPUT");
    if (at == std::string::npos) return out;
    std::istringstream in(line.substr(at + 11, line.find('\n', at) - at - 11));
    for (std::string field; in >> field;) {
        const size_t eq = field.find('=');
        if (eq == 0 || eq == std::string::npos) continue;
        char *end = nullptr;
        const double v = std::strtod(field.c_str() + eq + 1, &end);
        if (end && *end == '\0') out[field.substr(0, eq)] = v;
    }
    return out;
}

InputPrefs fetchInputPrefs() {
    const int fd = connectWm();
    if (fd < 0) return {};
    std::string got;
    if (sendLine(fd, "GET_INPUT\n")) {
        char buf[1024];
        // Other events may be broadcast first; read until our line is complete.
        for (int i = 0; i < 16; ++i) {
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            if (n <= 0) break;
            got.append(buf, size_t(n));
            const size_t at = got.find("EVENT:INPUT");
            if (at != std::string::npos && got.find('\n', at) != std::string::npos) break;
        }
    }
    ::close(fd);
    return parseInputEvent(got);
}

bool sendInputPref(const std::string &key, double value) {
    static int fd = -1;
    char num[32];
    std::snprintf(num, sizeof num, "%.4g", value);
    const std::string line = "SET_INPUT " + key + " " + num + "\n";
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (fd < 0) fd = connectWm();
        if (fd < 0) return false;
        char sink[512];
        while (::recv(fd, sink, sizeof sink, MSG_DONTWAIT) > 0) {}
        if (sendLine(fd, line)) return true;
        ::close(fd);
        fd = -1;
    }
    return false;
}

GameKeys parseGameKeys(const std::string &line) {
    GameKeys g;
    const size_t at = line.find("EVENT:GAME_KEYS ");
    if (at == std::string::npos) return g;
    const size_t end = line.find('\n', at);
    const auto root = stillwater::json::parse(std::string_view(line).substr(at + 16, end == std::string::npos ? std::string::npos : end - at - 16));
    if (!root.isObject()) return g;
    g.reached = true;
    g.on = root.num("on", 1) != 0;
    g.last = root.str("last");
    if (const auto *a = root.get("apps"); a && a->isArray())
        for (const auto &v : a->a)
            if (v.kind == stillwater::json::Value::String) g.apps.push_back(v.s);
    if (const auto *d = root.get("detected"); d && d->isArray())
        for (const auto &v : d->a)
            if (v.isObject()) g.detected.push_back({v.str("app"), v.str("why")});
    return g;
}

GameKeys fetchGameKeys() {
    const int fd = connectWm();
    if (fd < 0) return {};
    std::string got;
    if (sendLine(fd, "GET_GAME_KEYS\n")) {
        char buf[2048];
        for (int i = 0; i < 16; ++i) {
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            if (n <= 0) break;
            got.append(buf, size_t(n));
            const size_t at = got.find("EVENT:GAME_KEYS ");
            if (at != std::string::npos && got.find('\n', at) != std::string::npos) break;
        }
    }
    ::close(fd);
    return parseGameKeys(got);
}

bool sendGameApp(const std::string &verb, const std::string &app) {
    const int fd = connectWm();
    if (fd < 0) return false;
    const bool ok = sendLine(fd, "SET_GAME_APPS " + verb + " " + app + "\n");
    ::close(fd);
    return ok;
}

}  // namespace settings
