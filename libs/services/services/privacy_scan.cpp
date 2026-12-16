#include "services/privacy_scan.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

std::string baseName(const std::string &p) {
    const size_t s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

bool startsWith(const std::string &s, const char *prefix) { return s.rfind(prefix, 0) == 0; }
bool endsWith(const std::string &s, const char *suffix) {
    const size_t n = std::strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

bool isPortalBackend(const std::string &exe) { return startsWith(baseName(exe), "xdg-desktop-portal"); }

// PipeWire's own processes hold /dev/video* for PipeWire camera clients: those count from the
// graph, not as v4l2 users.
bool isMediaServer(const std::string &exe) {
    const std::string b = baseName(exe);
    return b == "pipewire" || b == "wireplumber" || b == "pipewire-pulse" || b == "pipewire-media-session";
}

std::string videoDeviceName(const std::string &dev) {
    std::ifstream f("/sys/class/video4linux/" + baseName(dev) + "/name");
    std::string name;
    if (f && std::getline(f, name)) {
        while (!name.empty() && (name.back() == '\n' || name.back() == ' ')) name.pop_back();
        // UVC names often repeat themselves: "HD User Facing: HD User Facing".
        const size_t sep = name.find(": ");
        if (sep != std::string::npos && name.substr(0, sep) == name.substr(sep + 2)) name = name.substr(0, sep);
        if (!name.empty()) return name;
    }
    return dev;
}

const json::Value *props(const json::Value &o) {
    const json::Value *info = o.get("info");
    return info && info->isObject() ? info->get("props") : nullptr;
}

std::string propStr(const json::Value *p, const char *key, const std::string &fallback = {}) {
    if (!p) return fallback;
    const json::Value *v = p->get(key);
    if (!v) return fallback;
    if (v->kind == json::Value::String) return v->s;
    if (v->kind == json::Value::Number) return json::number(v->n);
    return fallback;
}

int64_t propInt(const json::Value *p, const char *key) {
    if (!p) return 0;
    const json::Value *v = p->get(key);
    if (!v) return 0;
    if (v->kind == json::Value::Number) return int64_t(v->n);
    if (v->kind == json::Value::String) return std::atoll(v->s.c_str());
    return 0;
}

bool propTrue(const json::Value *p, const char *key) {
    if (!p) return false;
    const json::Value *v = p->get(key);
    return v && ((v->kind == json::Value::Bool && v->b) || (v->kind == json::Value::String && v->s == "true"));
}

// info.params.Props[0] (a node's volume and mute state).
const json::Value *firstProps(const json::Value &o) {
    const json::Value *info = o.get("info");
    const json::Value *params = info ? info->get("params") : nullptr;
    const json::Value *p = params ? params->get("Props") : nullptr;
    return p && p->isArray() && !p->a.empty() ? &p->a[0] : nullptr;
}

}  // namespace

int64_t nowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Another user's process (people's apps run as them, the compositor as its own account): its exe
// link can't be read, its command line can. The first argument, as a path if it is one.
std::string argv0Of(long pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
    std::string a;
    std::getline(f, a, '\0');
    return a;
}
std::string exeOf(int pid) {
    if (pid <= 0) return {};
    char buf[4096];
    const std::string link = "/proc/" + std::to_string(pid) + "/exe";
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof buf - 1);
    if (n <= 0) return argv0Of(pid);
    std::string exe(buf, size_t(n));
    if (endsWith(exe, " (deleted)")) exe.resize(exe.size() - 10);
    return exe;
}

int parentPid(int pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string stat((std::istreambuf_iterator<char>(f)), {});
    // "pid (comm) state ppid ...": comm may itself hold spaces and parens.
    const size_t close = stat.rfind(')');
    if (close == std::string::npos || close + 2 >= stat.size()) return 0;
    std::istringstream rest(stat.substr(close + 2));
    std::string state;
    int ppid = 0;
    rest >> state >> ppid;
    return ppid;
}

std::string sandboxOf(int pid, std::string *appId) {
    if (pid <= 0) return {};
    if (std::ifstream info("/proc/" + std::to_string(pid) + "/root/.flatpak-info"); info) {
        if (appId) {
            bool inApp = false;
            for (std::string line; std::getline(info, line);) {
                if (startsWith(line, "[")) inApp = line.rfind("[Application]", 0) == 0;
                else if (inApp && startsWith(line, "name=")) *appId = line.substr(5);
            }
        }
        return "flatpak";
    }
    std::ifstream cg("/proc/" + std::to_string(pid) + "/cgroup");
    const std::string text((std::istreambuf_iterator<char>(cg)), {});
    if (const size_t i = text.find("/snap."); i != std::string::npos) {
        if (appId) {
            const size_t start = i + 6, dot = text.find('.', start);
            *appId = text.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        }
        return "snap";
    }
    return {};
}

void PwGraph::clear() {
    objects_.clear();
    since_.clear();
    buf_.clear();
    scan_ = docStart_ = 0;
    depth_ = 0;
    inString_ = escape_ = false;
}

// A bracket depth counter that skips string contents, resumed where the last read stopped.
bool PwGraph::feed(const char *data, size_t n) {
    buf_.append(data, n);
    bool changed = false;
    for (size_t i = scan_; i < buf_.size(); ++i) {
        const char ch = buf_[i];
        if (inString_) {
            if (escape_) escape_ = false;
            else if (ch == '\\') escape_ = true;
            else if (ch == '"') inString_ = false;
            continue;
        }
        if (ch == '"') {
            inString_ = true;
        } else if (ch == '[' || ch == '{') {
            if (depth_++ == 0) docStart_ = i;
        } else if ((ch == ']' || ch == '}') && depth_ > 0 && --depth_ == 0) {
            const json::Value doc = json::parse(std::string_view(buf_).substr(docStart_, i - docStart_ + 1));
            if (doc.isArray())
                for (const json::Value &o : doc.a) {
                    if (!o.isObject()) continue;
                    const int id = int(o.num("id", -1));
                    if (id < 0) continue;
                    const json::Value *info = o.get("info");
                    if (!info || info->kind == json::Value::Null) objects_.erase(id);
                    else objects_[id] = o;
                    changed = true;
                }
            buf_.erase(0, i + 1);
            i = size_t(-1);  // the loop's ++ makes it 0
        }
    }
    scan_ = buf_.size();
    return changed;
}

bool PwGraph::portalNode(const json::Value &node) const {
    const json::Value *p = props(node);
    if (startsWith(propStr(p, "node.name"), "xdpw")) return true;
    const auto client = objects_.find(int(propInt(p, "client.id")));
    return client != objects_.end() && isPortalBackend(propStr(props(client->second), "application.process.binary"));
}

std::vector<PrivacyUse> PwGraph::uses() {
    // node -> the nodes feeding it
    std::map<int, std::vector<int>> inputs;
    for (const auto &[id, o] : objects_) {
        if (!endsWith(o.str("type"), ":Link")) continue;
        const json::Value *info = o.get("info");
        if (!info) continue;
        const int in = int(info->num("input-node-id", -1)), out = int(info->num("output-node-id", -1));
        if (in < 0 || out < 0) continue;
        auto &v = inputs[in];
        if (std::find(v.begin(), v.end(), out) == v.end()) v.push_back(out);
    }
    const int64_t now = nowUs();
    std::vector<PrivacyUse> uses;
    std::set<int> running;
    for (const auto &[id, o] : objects_) {
        if (!endsWith(o.str("type"), ":Node")) continue;
        const json::Value *info = o.get("info");
        const json::Value *p = props(o);
        const std::string mediaClass = propStr(p, "media.class");
        const bool audio = startsWith(mediaClass, "Stream/Input/Audio"), video = startsWith(mediaClass, "Stream/Input/Video");
        if (!audio && !video) continue;
        if (endsWith(mediaClass, "/Internal")) continue;  // filter-chain splits, echo cancel: not apps
        // Only actively streaming nodes count.
        if (!info || info->str("state") != "running") continue;
        // Level meters (pavucontrol's, a volume slider's) only read peaks.
        if (propTrue(p, "stream.monitor")) continue;
        {
            std::string media = propStr(p, "media.name");
            for (char &c : media) c = char(std::tolower(static_cast<unsigned char>(c)));
            if (media.find("peak detect") != std::string::npos) continue;
        }
        PrivacyUse use;
        std::vector<std::string> devices;
        bool allMuted = true;
        auto addDevice = [&](const std::string &d) {
            if (std::find(devices.begin(), devices.end(), d) == devices.end()) devices.push_back(d);
        };
        for (int srcId : inputs[id]) {
            const auto src = objects_.find(srcId);
            if (src == objects_.end()) continue;
            const json::Value *sp = props(src->second);
            const std::string srcClass = propStr(sp, "media.class");
            // node.nick is the short form ("Internal Microphone 2").
            const std::string desc = propStr(sp, "node.nick", propStr(sp, "node.description", propStr(sp, "node.name")));
            if (audio) {
                // A real input device: not a sink monitor, not another app.
                if (!startsWith(srcClass, "Audio/Source") && srcClass != "Audio/Duplex") continue;
                use.kind = "microphone";
                use.source = "pipewire";
                addDevice(desc);
                const json::Value *fp = firstProps(src->second);
                const json::Value *mute = fp ? fp->get("mute") : nullptr, *soft = fp ? fp->get("softMute") : nullptr;
                if (!(mute && mute->kind == json::Value::Bool && mute->b) && !(soft && soft->kind == json::Value::Bool && soft->b)) allMuted = false;
            } else {
                if (!startsWith(srcClass, "Video/Source")) continue;
                if (portalNode(src->second)) {
                    use.kind = "screen";
                    use.source = "portal";
                } else if (propStr(sp, "media.role") == "Camera" || (sp && sp->get("device.api"))) {
                    if (use.kind != "screen") use.kind = "camera", use.source = "pipewire";
                    std::string cam = desc;
                    if (const size_t v = cam.find(" (V4L2)"); v != std::string::npos) cam.erase(v, 7);
                    addDevice(cam);
                }
            }
        }
        // Not linked yet: a camera stream says so itself.
        if (video && use.kind.empty() && inputs[id].empty() && propStr(p, "media.role") == "Camera") use.kind = "camera", use.source = "pipewire";
        if (use.kind.empty()) continue;
        running.insert(id);
        if (!since_.count(id)) since_[id] = now;
        use.since = since_[id];
        for (size_t i = 0; i < devices.size(); ++i) use.device += (i ? ", " : "") + devices[i];
        if (use.kind == "microphone") use.hasMuted = true, use.muted = allMuted;

        // Which process this really is: pipewire.sec.pid is the socket peer (the app for a
        // native client); on the PulseAudio API that peer is pipewire-pulse, and only the app's
        // own claim, application.process.id, points at it (in its pid namespace: a sandbox's
        // is caught by its binary not matching).
        const auto client = objects_.find(int(propInt(p, "client.id")));
        const json::Value *cp = client != objects_.end() ? props(client->second) : nullptr;
        const std::string binary = propStr(p, "application.process.binary", propStr(cp, "application.process.binary"));
        const int secPid = int(propInt(cp, "pipewire.sec.pid"));
        int claimed = int(propInt(p, "application.process.id"));
        if (claimed <= 0) claimed = int(propInt(cp, "application.process.id"));
        const bool viaPulse = propStr(p, "client.api") == "pipewire-pulse" || propStr(cp, "client.api") == "pipewire-pulse" || isMediaServer(exeOf(secPid));
        use.pid = viaPulse ? claimed : (secPid > 0 ? secPid : claimed);
        use.executable = exeOf(use.pid);
        if (!binary.empty() && !use.executable.empty() && baseName(use.executable) != binary) use.pid = 0, use.executable.clear();
        if (use.executable.empty()) use.executable = binary;
        // "Google Chrome input": the client names its direction.
        use.appNameHint = propStr(p, "application.name", propStr(cp, "application.name"));
        for (const char *suffix : {" input", " output", " Input", " Output"})
            if (endsWith(use.appNameHint, suffix)) use.appNameHint.resize(use.appNameHint.size() - std::strlen(suffix));
        use.appIdHint = propStr(cp, "pipewire.access.portal.app_id");
        use.iconHint = propStr(p, "application.icon-name", propStr(cp, "application.icon-name"));
        uses.push_back(std::move(use));
    }
    for (auto it = since_.begin(); it != since_.end();) it = running.count(it->first) ? std::next(it) : since_.erase(it);
    return uses;
}

std::vector<PrivacyUse> scanV4l2(std::map<std::string, int64_t> &since) {
    const uid_t uid = ::getuid();
    const int own = ::getpid();
    const int64_t now = nowUs();
    std::map<std::string, int64_t> seen;
    std::vector<PrivacyUse> uses;
    DIR *proc = ::opendir("/proc");
    if (!proc) return uses;
    while (dirent *de = ::readdir(proc)) {
        const int pid = std::atoi(de->d_name);
        if (pid <= 0 || pid == own) continue;
        const std::string base = "/proc/" + std::to_string(pid);
        struct stat st{};
        if (::stat(base.c_str(), &st) != 0 || st.st_uid != uid) continue;
        DIR *fds = ::opendir((base + "/fd").c_str());
        if (!fds) continue;
        std::vector<std::string> devs;
        while (dirent *fe = ::readdir(fds)) {
            if (fe->d_name[0] == '.') continue;
            char target[64];
            const std::string link = base + "/fd/" + fe->d_name;
            const ssize_t len = ::readlink(link.c_str(), target, sizeof target - 1);
            if (len <= 0) continue;
            target[len] = 0;
            if (std::strncmp(target, "/dev/video", 10) != 0) continue;
            if (std::find(devs.begin(), devs.end(), target) == devs.end()) devs.emplace_back(target);
        }
        ::closedir(fds);
        if (devs.empty()) continue;
        const std::string exe = exeOf(pid);
        if (isMediaServer(exe)) continue;
        PrivacyUse use;
        use.kind = "camera";
        use.source = "v4l2";
        use.pid = pid;
        use.executable = exe;
        use.since = now;
        std::vector<std::string> names;
        for (const std::string &dev : devs) {
            // One camera often has a capture node plus a metadata node.
            const std::string name = videoDeviceName(dev);
            if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
            const std::string key = std::to_string(pid) + "|" + dev;
            seen[key] = since.count(key) ? since[key] : now;
            use.since = std::min(use.since, seen[key]);
        }
        for (size_t i = 0; i < names.size(); ++i) use.device += (i ? ", " : "") + names[i];
        uses.push_back(std::move(use));
    }
    ::closedir(proc);
    since = std::move(seen);
    return uses;
}

}  // namespace stillwater::svc
