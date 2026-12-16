// The screencast's place in the interface (ui/screencast.hpp, the overlay):
// the recording, the file and what's told when it ends.
//
//   record   the core's record_start (docs/core-abi.md): ffmpeg spawned with
//            the region's raw frames on its stdin, stamped as they arrive,
//            encoded at a constant 30 fps (H.264 through the first encoder
//            ffmpeg has of libx264, libopenh264, h264_vaapi; else MPEG-4),
//            with what's playing (the default output's monitor) when Audio
//            is on
//   stop     record_stop: the pipe closes, ffmpeg finishes the file; SIGINT
//            after 4 s, SIGTERM after 8 if it hasn't
//   file     $XDG_VIDEOS_DIR/Screencasts/<app id under the region | Desktop>/
//            <yyyy-MM-dd_HH-mm-ss>.mp4 (ScreenRecorder::nextPath)
//   ended    notify-send: "Recording saved" with the path, or "Recording
//            failed" with ffmpeg's last line
//
// It opens from the screenshot menu's Screencast; while it records, a click on
// the screenshot button stops it (SHELL_SHOT window), and the button shows
// "stop". The last size and the audio choice are kept in
// ~/.config/myshell/screencast.conf. A recording goes on across a plugin
// reload (the core owns it): the stash carries its handle, region, start and
// file.
//
//   msg plugin cast [begin|record|stop|cancel|region x y w h|audio]

#include "interface.hpp"
#include "util/account.hpp"
#include "util/config.hpp"

#include <csignal>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

#ifdef MYSHELL_HAVE_SKIA
#include "ui/screencast.hpp"
#endif

namespace stillwater::iface {

namespace {
constexpr uint32_t kFps = 30, kSigintMs = 4000, kSigtermMs = 4000;

std::string castBase() {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    return std::string(rt && *rt ? rt : "/tmp") + "/myshell-cast-" + std::to_string(getpid());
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

// ScreenshotManager::sanitizeFolderName (as ui/screenshot_glue.cpp's).
std::string folderName(const std::string &raw) {
    std::string out;
    bool gap = false;
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c >= 0x80 || c == '.' || c == '-' || c == '_' || c == ' ') {
            out += char(c);
            gap = false;
        } else if (!gap && !out.empty()) {
            out += '_';
            gap = true;
        }
    }
    auto trim = [](char c) { return c == '_' || c == ' ' || c == '.'; };
    while (!out.empty() && trim(out.back())) out.pop_back();
    size_t from = 0;
    while (from < out.size() && trim(out[from])) ++from;
    out = out.substr(from);
    if (out.size() > 80) out.resize(80);
    return out;
}

std::string nextVideoPath(const std::string &appId) {
    std::string folder = "Desktop";
    if (!appId.empty()) {
        folder = folderName(appId);
        if (folder.empty()) folder = "Unknown";
    }
    const std::string dir = videosDir() + "/Screencasts/" + folder;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d_%H-%M-%S", &tm);
    std::string path = dir + "/" + stamp + ".mp4";
    for (int i = 1; std::filesystem::exists(path, ec); ++i) path = dir + "/" + stamp + "-" + std::to_string(i) + ".mp4";
    return path;
}

std::string lastLine(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ' || s.back() == '\r')) s.pop_back();
    const size_t nl = s.rfind('\n');
    return nl == std::string::npos ? s : s.substr(nl + 1);
}
}  // namespace

// ffmpeg's encoders, asked once (the menu's Screencast waits for the answer).
void Interface::castProbe() {
    if (castProbe_ || !castEncoder_.empty()) return;
    castProbe_ = host.processSpawn("exec ffmpeg -hide_banner -encoders > " + q(castBase() + "-encoders") + " 2>/dev/null", "cast-probe");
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
    castPath_ = nextVideoPath(castAppId(region));
    std::ostringstream c;
    c << "exec ffmpeg -hide_banner -loglevel error -y"
      << " -thread_queue_size 64 -f rawvideo -pixel_format rgba -video_size " << w << 'x' << h << " -framerate " << kFps
      << " -use_wallclock_as_timestamps 1 -i pipe:0";
    // PulseAudio's (and pipewire-pulse's) name for the default output's monitor: what's
    // playing, following headphones or speakers. -shortest: the video's end is the end.
    if (audio) c << " -thread_queue_size 1024 -f pulse -i @DEFAULT_MONITOR@ -map 0:v -map 1:a -shortest";
    // 4:2:0 wants even sizes: at a fractional scale an even logical size can be odd in px.
    const std::string pad = "pad=ceil(iw/2)*2:ceil(ih/2)*2";
    if (castEncoder_ == "h264_vaapi") c << " -vaapi_device /dev/dri/renderD128 -vf '" << pad << ",format=nv12,hwupload' -c:v h264_vaapi";
    else if (castEncoder_ == "libx264") c << " -vf '" << pad << ",format=yuv420p' -c:v libx264 -preset veryfast -crf 23";
    else if (castEncoder_ == "libopenh264") c << " -vf '" << pad << ",format=yuv420p' -c:v libopenh264 -b:v 8M";
    else c << " -vf '" << pad << ",format=yuv420p' -c:v mpeg4 -q:v 3";
    c << " -fps_mode cfr -r " << kFps;
    if (audio) c << " -c:a aac -b:a 160k";
    c << " -movflags +faststart " << q(castPath_) << " 2> " << q(castBase() + "-err");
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
    castSignal_ = SIGINT;
    castSignalled_ = false;
    castStopTimer_ = host.timerStart(kSigintMs, false);
}

bool Interface::castTimer(ms_handle t) {
    if (!t || t != castStopTimer_) return false;
    castStopTimer_ = 0;
    if (!castProcess_) return true;
    // ffmpeg hasn't finished: ask harder (SIGINT finishes the file too).
    host.processSignal(castProcess_, castSignal_);
    castSignalled_ = true;
    if (castSignal_ == SIGINT) {
        castSignal_ = SIGTERM;
        castStopTimer_ = host.timerStart(kSigtermMs, false);
    }
    return true;
}

bool Interface::castProcessExit(ms_handle process, int32_t status) {
    if (process && process == castProbe_) {
        castProbe_ = 0;
        const std::string list = [&] {
            std::ifstream f(castBase() + "-encoders");
            return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        }();
        std::remove((castBase() + "-encoders").c_str());
        castEncoder_ = "-";
        if (status == 0)
            for (const char *e : {"libx264", "libopenh264", "h264_vaapi", "mpeg4"})
                if (list.find(std::string(" ") + e + " ") != std::string::npos) {
                    castEncoder_ = e;
                    break;
                }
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
    std::error_code ec;
    // A file with something in it, from ffmpeg's own end (0) or after a signal of ours (SIGINT
    // finishes the file too, exiting 255).
    const bool ok = std::filesystem::exists(castPath_, ec) && std::filesystem::file_size(castPath_, ec) > 0 && (status == 0 || castSignalled_);
    std::string err;
    if (std::ifstream f(castBase() + "-err"); f) err.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    std::remove((castBase() + "-err").c_str());
    if (ok) {
        agentHandOver(castPath_);  // another account's: into its own Videos (the notice's path is then its own)
        spawnUser("notify-send -a 'Screen Recorder' -i media-record 'Recording saved' " + q(castPath_));
        lastCastPath_ = castPath_;
    } else {
        std::string why = lastLine(err);
        if (why.empty()) why = "ffmpeg exited with code " + std::to_string(status);
        host.log(1, "screencast: " + why);
        spawnUser("notify-send -a 'Screen Recorder' -i media-record 'Recording failed' " + q(why));
    }
    castSignal_ = SIGINT;
    castSignalled_ = false;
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
      << castPath_ << '\n';
}

void Interface::castRestore(std::string_view line) {
    std::istringstream in{std::string(line)};
    in >> castProcess_ >> castRegion_.x >> castRegion_.y >> castRegion_.w >> castRegion_.h >> castStart_;
    std::getline(in >> std::ws, castPath_);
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
    if (castProcess_) s += " file " + castPath_;
    else if (!lastCastPath_.empty()) s += " last " + lastCastPath_;
    return s;
}

#else

std::string Interface::castMsg(std::string_view) {
    (void)lastLine;
    return "built without Skia";
}

#endif

}  // namespace stillwater::iface
