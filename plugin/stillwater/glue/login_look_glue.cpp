// The login screen before this person has signed in (a core that is the display manager; docs/split-plan.md, section 16): it runs
// in the core's account, which can't read a home folder, so it has what is made here: their theme, light or dark, the clock's 12 or
// 24 hours, and the theme of the lock screen they chose. One file in memory (util/login_look.hpp),
// again when any of it changed; the core keeps the last (plugin/split/relay.cpp, keepLook).

#include "interface.hpp"

#include "util/config.hpp"
#include "util/lock_theme.hpp"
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

namespace look = stillwater::look;

namespace {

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

}  // namespace

void Interface::loginLookSync() {
    if (!canSwitchScreen()) return;
    const std::string theme = accountConfigPath("app_theme.json");
    std::string stamp = std::to_string(settings_.uiDark);
    const auto also = [&](const std::string &path) { stamp += '/' + std::to_string(mtimeOf(path)); };
    for (const std::string &f : {theme, stillwater::qs::shellConfPath(), locktheme::choicePath(), locktheme::pathOf(locktheme::chosen())}) also(f);
    std::string input;
    for (const char *k : {"osk_auto", "osk_secret", "osk_left", "osk_top"}) input += std::string(k) + '=' + settings_.input[k] + '\n';
    stamp += '/' + input;
    if (stamp == loginLookStamp_) return;

    look::Parts parts;
    if (const std::string s = bytesOf(theme, look::kMostText); !s.empty()) parts.emplace_back("theme", s);
    parts.emplace_back("conf", confOf(bytesOf(stillwater::qs::shellConfPath(), 4 * look::kMostText)));
    parts.emplace_back("dark", settings_.uiDark == 0 ? "0" : "1");
    parts.emplace_back("input", input);
    if (const std::string t = locktheme::chosenText(); !t.empty()) parts.emplace_back("lock-theme", t);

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
        loginLookLater_ = !said.empty() && said[0] == "later";
        if (!loginLookLater_) loginLookStamp_ = stamp;
        if (!said.empty() && said[0] != "later") host.info("login screen: " + said[0]);
    }
    if (fd >= 0) ::close(fd);
}

}  // namespace stillwater::iface
