// The login screen before this person has signed in (a core that is the display manager; docs/split-plan.md, section 16): it runs
// in the core's account, which can't read a home folder, so it has what is made here: their theme, light or dark, the clock's 12 or
// 24 hours, and the lock screen they chose, with its package if that is one of theirs. One file in memory (util/login_look.hpp),
// again when any of it changed; the core keeps the last (plugin/split/relay.cpp, keepLook).

#include "interface.hpp"

#include "plugins/image.hpp"
#include "plugins/package.hpp"
#include "util/config.hpp"
#include "util/json.hpp"
#include "util/login_look.hpp"
#include "util/qsettings_ini.hpp"

#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::iface {

namespace plugins = stillwater::plugins;
namespace look = stillwater::look;

namespace {

constexpr uint32_t kEvery = 3000;

int64_t mtimeOf(const std::string &path) {
    struct stat st{};
    return path.empty() || ::stat(path.c_str(), &st) != 0 ? 0 : int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}
std::string bytesOf(const std::string &path, size_t most) {
    std::error_code ec;
    if (path.empty() || !std::filesystem::is_regular_file(path, ec) || std::filesystem::file_size(path, ec) > most) return {};
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// The settings file holds a lot more: what the theme's reader (ui/bar_theme.cpp) and the clock ask of it.
std::string confOf(const std::string &all) {
    std::istringstream in(all);
    std::string out, group, said;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line[0] == '[') group = line;
        else if ((group == "[Blur]" && (line.rfind("bar=", 0) == 0 || line.rfind("lens", 0) == 0)) || (group == "[Frame]" && (line.rfind("bloom", 0) == 0 || line.rfind("radiusPx=", 0) == 0)) ||
                 (group == "[Theme]" && line.rfind("surfaceOpacity=", 0) == 0) || (group == "[Time]" && line.rfind("format=", 0) == 0)) {
            if (said != group) out += (said = group) + '\n';
            out += line + '\n';
        }
    }
    return out;
}

// plugins.json with this one package in it: that it is on, what it may see, and whose it is.
std::string pluginsOf(const std::string &all, const std::string &id) {
    using JV = json::Value;
    const JV root = json::parse(all);
    const auto object = [] { JV v; v.kind = JV::Object; return v; };
    JV out = object();
    for (const char *part : {"enabled", "publishers", "classes"}) {
        const JV *all_ = root.get(part), *mine = all_ ? all_->get(id) : nullptr;
        if (!mine) continue;
        JV one = object(), kept = object();
        if (std::string(part) == "enabled") {
            if (const JV *p = mine->get("permissions")) kept.o.emplace_back("permissions", *p);
        } else kept = *mine;
        one.o.emplace_back(id, std::move(kept));
        out.o.emplace_back(part, std::move(one));
    }
    return json::dump(out);
}

// Their lock screen, if it isn't the built-in one: false leaves the login screen with that.
bool addLockScreen(look::Parts &parts) {
    const plugins::LockChoice c = plugins::lockChoice();
    if (c.package.empty()) return true;
    plugins::EnabledList on;
    on.load();
    if (!on.enabled(c.package)) return false;
    for (const plugins::Package &p : plugins::discover()) {
        if (p.manifest.id != c.package) continue;
        if (!p.error.empty() || p.manifest.lockPart.empty()) return false;
        std::string image = p.image, err;
        const bool theirs = !p.system && !(p.preinstalled && image.empty());  // (one that came with the system is only named)
        if (theirs && image.empty()) {  // a folder of theirs, as while it is being made
            const char *rt = std::getenv("XDG_RUNTIME_DIR");
            image = std::string(rt ? rt : "/tmp") + "/stillwater-look.swplugin";
            if (!plugins::image::pack(p.dir, image, err)) return false;
        }
        if (theirs) {
            const std::string bytes = bytesOf(image, look::kMost - 4 * look::kMostText);
            if (p.image.empty()) ::unlink(image.c_str());
            if (bytes.empty()) return false;
            parts.emplace_back(image.ends_with(".swapp") ? "package.swapp" : "package.swplugin", bytes);
        }
        parts.emplace_back("lock", "screen=" + c.package + "/" + c.screen + "\n");
        parts.emplace_back("plugins", pluginsOf(bytesOf(plugins::enabledPath(), 4 * look::kMostText), c.package));
        if (const std::string s = bytesOf(plugins::settingsPath(c.package), look::kMostText); !s.empty()) parts.emplace_back("settings:" + c.package, s);
        return true;
    }
    return false;
}

}  // namespace

void Interface::loginLookStart() {
    if (canSwitchScreen()) loginLookTimer_ = host.timerStart(kEvery, true);
}

bool Interface::loginLookTimer(ms_handle t) {
    if (!t || t != loginLookTimer_) return false;
    const std::string choice = plugins::lockChoicePath(), theme = accountConfigPath("app_theme.json");
    std::string stamp = std::to_string(settings_.uiDark);
    const auto also = [&](const std::string &path) { stamp += '/' + std::to_string(mtimeOf(path)); };
    for (const std::string &f : {theme, stillwater::qs::shellConfPath(), choice}) also(f);
    if (const auto c = plugins::lockChoice(); !c.package.empty()) {
        also(plugins::enabledPath()), also(plugins::settingsPath(c.package));
        for (const auto &r : plugins::packageRoots()) also(r), also(r + "/" + c.package + "/manifest.json");
        for (const auto &f : plugins::image::folders()) also(f);
    }
    if (stamp == loginLookStamp_) return true;

    look::Parts parts;
    if (const std::string s = bytesOf(theme, look::kMostText); !s.empty()) parts.emplace_back("theme", s);
    parts.emplace_back("conf", confOf(bytesOf(stillwater::qs::shellConfPath(), 4 * look::kMostText)));
    parts.emplace_back("dark", settings_.uiDark == 0 ? "0" : "1");
    look::Parts with = parts;
    if (addLockScreen(with)) parts = std::move(with);
    else host.info("login screen: the lock screen in use can't go along: the built-in one there");

    const std::string all = look::pack(parts);
    const int fd = ::memfd_create("login-look", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    bool ok = fd >= 0;
    for (size_t at = 0; ok && at < all.size();) {
        const ssize_t n = ::write(fd, all.data() + at, all.size() - at);
        ok = n > 0;
        at += ok ? size_t(n) : 0;
    }
    ok = ok && ::fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) == 0;
    if (ok) {
        const auto said = host.request(R"({"type":"login_look","file":)" + std::to_string(fd) + "}");
        if (said.empty() || said[0] != "later") loginLookStamp_ = stamp;
        if (!said.empty() && said[0] != "later") host.info("login screen: " + said[0]);
    }
    if (fd >= 0) ::close(fd);
    return true;
}

}  // namespace stillwater::iface
