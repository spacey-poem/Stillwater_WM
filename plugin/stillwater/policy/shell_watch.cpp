// The shell refreshed whenever what it runs on changes, with no restart step
// of its own: the core's copy of the shell's QML (MYSHELL_QML's folder,
// preview-rs/shell, set by data/myshell-core-session) is polled once a
// second, and a change that has then held still for one poll restarts the
// supervised "shell" component (an editor's save, or install.sh replacing
// the tree, lands as a burst of writes). A plugin reload restarts it too,
// once the reload's process replay is in (onTimer, supervisorStartTimer_).
// Without MYSHELL_QML (the shell's own QML) nothing is watched.

#include "interface.hpp"

#include <cstdlib>
#include <filesystem>
#include <system_error>

namespace stillwater::iface {

namespace {
constexpr uint32_t kShellWatchMs = 1000;

// The newest QML/JS/qmldir write under `dir`, folded with the file count
// (a deleted file changes it too); 0 if the folder can't be read.
uint64_t qmlStamp(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    uint64_t newest = 0, count = 0;
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path &p = it->path();
        const auto ext = p.extension();
        if (ext != ".qml" && ext != ".js" && p.filename() != "qmldir") continue;
        const auto t = fs::last_write_time(p, ec);
        if (ec) continue;
        newest = std::max<uint64_t>(newest, static_cast<uint64_t>(t.time_since_epoch().count()));
        ++count;
    }
    return newest ? newest * 31 + count : 0;
}
}  // namespace

void Interface::startShellWatch() {
    const char *qml = std::getenv("MYSHELL_QML");
    if (!qml || !*qml) return;
    shellQmlDir_ = std::filesystem::path(qml).parent_path().string();
    shellQmlStamp_ = qmlStamp(shellQmlDir_);
    shellQmlPending_ = 0;
    shellWatchTimer_ = host.timerStart(kShellWatchMs, true);
}

bool Interface::shellWatchTimer(ms_handle t) {
    if (t != shellWatchTimer_) return false;
    const uint64_t now = qmlStamp(shellQmlDir_);
    if (!now || now == shellQmlStamp_) {
        shellQmlPending_ = 0;
        return true;
    }
    if (now != shellQmlPending_) {
        shellQmlPending_ = now;  // still being written: wait a poll
        return true;
    }
    shellQmlStamp_ = now;
    shellQmlPending_ = 0;
    if (restartComponent("shell")) host.info("shell QML changed: restarting the shell");
    // The media popout is a process of its own on the same QML: it would
    // keep running the old files until something restarted it.
    if (restartComponent("media")) host.info("shell QML changed: restarting the media popout");
    return true;
}

}  // namespace stillwater::iface
