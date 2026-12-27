// The screencast's place in the interface (shell_ui/capture/screencast.hpp, the overlay):
// the recording, the file and what's told when it ends.
//
//   record   the core's record_start (docs/core-abi.md) starts `stillwater-capture record` (crates/capture/src/record.rs) with
//            the region's raw frames on its stdin: it names the file, has ffmpeg pack it at a constant 30 fps (H.264
//            through the first encoder ffmpeg has of libx264, libopenh264, h264_vaapi; else MPEG-4), with what's
//            playing (the default output's monitor) when Audio is on, and sees that it is finished
//   stop     record_stop: the pipe closes; an ffmpeg that hangs then is that program's to end (16 s at most)
//   file     $XDG_VIDEOS_DIR/Screencasts/<app id under the region | Desktop>/<yyyy-MM-dd_HH-mm-ss>.mp4
//   ended    notify-send: "Recording saved" with the path, or "Recording
//            failed" with why
//
// It opens from the screenshot menu's Screencast; while it records, a click on
// the screenshot button stops it (SHELL_SHOT window), and the button shows
// "stop". The last size and the audio choice are kept in
// ~/.config/myshell/screencast.conf. A recording goes on across a plugin
// reload (the core owns it): the stash carries its handle, region, start and
// the file its program tells in.
//
//   msg plugin cast [begin|record|stop|cancel|region x y w h|audio]

#include "interface.hpp"
#include "glue/capture_program.hpp"
#include "util/account.hpp"
#include "util/config.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/capture/screencast.hpp"
#endif

namespace stillwater::iface {

std::string besideCore(const std::string &name);  // cast_pick_glue.cpp
std::string timeStamp();                          // screenshot_glue.cpp

namespace {
constexpr uint32_t kFps = 30, kStuckMs = 20000;

std::string castBase() {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    return std::string(rt && *rt ? rt : "/tmp") + "/stillwater-cast-" + std::to_string(getpid());
}

std::string q(const std::string &s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

// ~/Videos, or what xdg-user-dirs says.
std::string videosDir() {
    const stillwater::account::Paths acct = stillwater::account::current();
    const std::string h = acct.home.empty() ? "/tmp" : acct.home;
    std::ifstream in(acct.config + "/user-dirs.dirs");
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("XDG_VIDEOS_DIR=", 0) != 0) continue;
        std::string v = line.substr(15);
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        if (v.rfind("$HOME", 0) == 0) v = h + v.substr(5);
        if (!v.empty() && v != h && v != h + "/") return v;
    }
    return h + "/Videos";
}

// What a recording's program has said (record.rs): `what` one of file, saved, failed; "" if it hasn't.
std::string said(const std::string &file, const std::string &what) {
    std::ifstream f(file);
    for (std::string line; std::getline(f, line);)
        if (line.rfind(what + " ", 0) == 0) return line.substr(what.size() + 1);
    return {};
}
}  // namespace

// ffmpeg's encoders, asked once (the menu's Screencast waits for the answer).
void Interface::castProbe() {
    if (castProbe_ || !castEncoder_.empty()) return;
    const std::string exe = besideCore(capture::kProgram);
    if (exe.empty()) {
        host.log(1, std::string("screencast: no ") + capture::kProgram + " beside the core");
        castEncoder_ = "-";
        return;
    }
    castProbe_ = host.processSpawn("exec " + q(exe) + " encoders > " + q(castBase() + "-encoders"), "cast-probe");
}

bool Interface::castAvailable() const { return !castEncoder_.empty() && castEncoder_ != "-" && host.canRecord(); }

bool Interface::castRecording() const { return castProcess_ != 0; }

// The window under the region's centre (the focused one first): the folder.
std::string Interface::castAppId(ms_rect r) const {
    const double cx = r.x + r.w / 2.0, cy = r.y + r.h / 2.0;
    std::vector<const Window *> ws;
    for (const auto &[id, w] : world.windows)
        if (w.mapped() && !w.minimized() && w.workspace == world.workspaces.active) ws.push_back(&w);
    std::stable_sort(ws.begin(), ws.end(), [](const Window *a, const Window *b) { return a->focused() > b->focused(); });
    for (const Window *w : ws) {
        const ms_rect s = onScreen(w->workspace, w->rect);
        if (cx >= s.x && cx < s.x + s.w && cy >= s.y && cy < s.y + s.h) return w->appId;
    }
    return {};
}

void Interface::castRecord(ms_rect region, bool audio) {
    if (castProcess_) return;
    auto failed = [&](const std::string &why) {
        host.log(1, "screencast: " + why);
        spawnUser("notify-send -a 'Screen Recorder' -i media-record 'Recording failed' " + q(why));
    };
    if (!castAvailable()) return failed(host.canRecord() ? "ffmpeg is not installed" : "this core can't record (record_start)");
    // Remembered for next time (RecordRegionOverlay's Settings).
    if (std::ofstream out(accountConfigPath("screencast.conf")); out) out << region.w << ' ' << region.h << ' ' << (audio ? 1 : 0) << '\n';
    int32_t w = 0, h = 0;
    if (!host.recordSize(&region, w, h) || w < 16 || h < 16) return failed("Region is too small");
    // What it says goes to a file: it outlives a reload, as the recording does.
    castSaid_ = castBase() + "-" + timeStamp();
    const std::string app = castAppId(region);
    std::ostringstream c;
    c << "exec " << q(besideCore(capture::kProgram)) << " record " << castEncoder_ << ' ' << w << ' ' << h << ' ' << kFps << ' ' << (audio ? 1 : 0) << ' '
      << q(videosDir() + "/Screencasts") << ' ' << timeStamp() << ' ' << q(app.empty() ? "Desktop" : app) << " > " << q(castSaid_);
    castProcess_ = host.recordStart(&region, true, kFps, c.str(), "cast");
    if (!castProcess_) return failed("The recording could not start.");
    castRegion_ = region;
    castStart_ = host.timeMs();
#ifdef MYSHELL_HAVE_SKIA
    if (castOverlay_) castOverlay_->recording(region, castStart_);
#endif
    skiaBarSync();  // the screenshot button shows "stop"
}

void Interface::castStop() {
    if (!castProcess_ || castStopTimer_) return;
    host.recordStop(castProcess_);
    castStopTimer_ = host.timerStart(kStuckMs, false);
}

bool Interface::castTimer(ms_handle t) {
    if (!t || t != castStopTimer_) return false;
    castStopTimer_ = 0;
    if (castProcess_) host.processSignal(castProcess_, 15);  // it sees to ffmpeg itself: this is for when it doesn't
    return true;
}

bool Interface::castProcessExit(ms_handle process, int32_t status) {
    if (process && process == castProbe_) {
        castProbe_ = 0;
        std::string line;
        if (std::ifstream f(castBase() + "-encoders"); f) std::getline(f, line);
        std::remove((castBase() + "-encoders").c_str());
        castEncoder_ = status == 0 && !line.empty() && line.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos ? line : "-";
        host.debug("screencast: encoder " + castEncoder_);
        skiaBarSync();  // the menu's Screencast
        return true;
    }
    if (!process || process != castProcess_) return false;
    castProcess_ = 0;
    if (castStopTimer_) host.timerCancel(castStopTimer_), castStopTimer_ = 0;
#ifdef MYSHELL_HAVE_SKIA
    if (castOverlay_) castOverlay_->ended();
#endif
    const std::string path = said(castSaid_, "saved");
    if (!path.empty() && path.find("/..") == std::string::npos) {
        agentHandOver(path);  // another account's: into its own Videos (the notice's path is then its own)
        spawnUser("notify-send -a 'Screen Recorder' -i media-record 'Recording saved' " + q(path));
        lastCastPath_ = path;
    } else {
        std::string why = capture::plain(said(castSaid_, "failed"));
        if (why.empty()) why = "The recorder ended with code " + std::to_string(status);
        host.log(1, "screencast: " + why);
        spawnUser("notify-send -a 'Screen Recorder' -i media-record 'Recording failed' " + q(why));
    }
    std::remove(castSaid_.c_str());
    castSaid_.clear();
    skiaBarSync();
    return true;
}

void Interface::castOpen() {
    if (castProcess_ || !castAvailable()) return;
#ifdef MYSHELL_HAVE_SKIA
    if (!castOverlay_) return;
    int32_t w = 1280, h = 720, audio = 0;
    if (std::ifstream in(accountConfigPath("screencast.conf")); in) in >> w >> h >> audio;
    ms_rect focus{};
    if (const Window *f = world.focused(); f && f->mapped() && f->workspace == world.workspaces.active) focus = onScreen(f->workspace, f->rect);
    castOverlay_->begin(focus, w, h, audio != 0);
#endif
}

void Interface::castUnload(std::ostream &o) const {
    if (!castProcess_) return;
    o << "cast\t" << castProcess_ << ' ' << castRegion_.x << ' ' << castRegion_.y << ' ' << castRegion_.w << ' ' << castRegion_.h << ' ' << castStart_ << ' '
      << castSaid_ << '\n';
}

void Interface::castRestore(std::string_view line) {
    std::istringstream in{std::string(line)};
    in >> castProcess_ >> castRegion_.x >> castRegion_.y >> castRegion_.w >> castRegion_.h >> castStart_;
    std::getline(in >> std::ws, castSaid_);
    host.debug("screencast: restored recording " + std::to_string(castProcess_) + " " + std::to_string(castRegion_.w) + "x" + std::to_string(castRegion_.h) + (castOverlay_ ? " (overlay up)" : ""));
#ifdef MYSHELL_HAVE_SKIA
    // The overlay may be up already (the Skia bar restored first): its frame and pill now.
    if (castOverlay_ && castProcess_) castOverlay_->recording(castRegion_, castStart_);
#endif
}

#ifdef MYSHELL_HAVE_SKIA

std::string Interface::castMsg(std::string_view arg) {
    if (!castOverlay_) return "no screencast (the Skia bar is off)";
    std::istringstream in{std::string(arg)};
    std::string verb;
    in >> verb;
    if (verb == "begin") castOpen();
    else if (verb == "record") castOverlay_->record();
    else if (verb == "stop") castStop();
    else if (verb == "cancel") castOverlay_->cancel();
    else if (verb == "audio") castOverlay_->key('a', 0);
    else if (verb == "region") {
        int32_t x = 0, y = 0, w = 0, h = 0;
        in >> x >> y >> w >> h;
        castOverlay_->setRegion(x, y, w, h);
    }
    std::string s = castOverlay_->describe() + " encoder " + (castEncoder_.empty() ? "?" : castEncoder_);
    if (castProcess_) s += " file " + said(castSaid_, "file");
    else if (!lastCastPath_.empty()) s += " last " + lastCastPath_;
    return s;
}

#else

std::string Interface::castMsg(std::string_view) {
    return "built without Skia";
}

#endif

}  // namespace stillwater::iface
