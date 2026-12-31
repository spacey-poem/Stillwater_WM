#include "media_viewer.hpp"
#include "fsguard.hpp"
#include "spawn.hpp"

#include <xkbcommon/xkbcommon-keysyms.h>

#include "include/core/SkBitmap.h"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkColor.h"
#include "include/core/SkData.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkRRect.h"
#include "include/effects/SkGradient.h"
#include "include/effects/SkImageFilters.h"
#include "include/encode/SkPngEncoder.h"

#include "ui/draw_util.hpp"
#include "ui/glass_panel.hpp"
#include "media_info.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/glyphs.hpp"
#include "ui/kit/menu.hpp"
#include "ui/kit/window_chrome.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"
#include "ui/thumbnail.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <spawn.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <thread>
#include <unistd.h>

extern "C" char **environ;

namespace files {

using namespace kit;
using stillwater::ui::ThumbnailCache;
using stillwater::ui::Rgba;
using stillwater::ui::drawGlassPanel;

namespace {

inline uint64_t monoMs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec) / 1000000;
}

std::string toLowerStr(std::string_view s) {
    std::string res;
    res.reserve(s.size());
    for (char c : s) res.push_back(char(std::tolower(static_cast<unsigned char>(c))));
    return res;
}

void copyToClipboard(const std::string &text) {
    copyText(text);  // spawn.hpp: detached, nothing left to reap
}

static bool endsWith(std::string_view str, std::string_view suffix) {
    return str.size() >= suffix.size() &&
           str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
}

static std::string trimStr(const std::string &s) {
    size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    size_t last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, (last - first + 1));
}

static std::string unescapeXml(std::string str) {
    auto replaceAll = [&](const std::string &from, const std::string &to) {
        size_t pos = 0;
        while ((pos = str.find(from, pos)) != std::string::npos) {
            str.replace(pos, from.length(), to);
            pos += to.length();
        }
    };
    replaceAll("&amp;", "&");
    replaceAll("&lt;", "<");
    replaceAll("&gt;", ">");
    replaceAll("&quot;", "\"");
    replaceAll("&apos;", "'");
    return str;
}

static bool runCommandSync(const std::vector<std::string> &args, std::string *outStdout = nullptr) {
    if (args.empty()) return false;
    int pipeFds[2] = {-1, -1};
    if (outStdout && ::pipe2(pipeFds, O_CLOEXEC) != 0) return false;

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (outStdout) {
        posix_spawn_file_actions_adddup2(&actions, pipeFds[1], STDOUT_FILENO);
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    }

    std::vector<char *> argv;
    for (const auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);

    pid_t pid = -1;
    int spawnErr = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), ::environ);
    posix_spawn_file_actions_destroy(&actions);
    if (outStdout) ::close(pipeFds[1]);

    if (spawnErr != 0) {
        if (outStdout) ::close(pipeFds[0]);
        return false;
    }

    if (outStdout) {
        char buf[2048];
        ssize_t n;
        while ((n = ::read(pipeFds[0], buf, sizeof(buf))) > 0) {
            outStdout->append(buf, n);
        }
        ::close(pipeFds[0]);
    }

    int status = 0;
    ::waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

} // namespace

std::string MediaViewer::detectViewerKind(const std::string &path, const std::string &mime) {
    const size_t dot = path.find_last_of('.');
    const std::string ext = (dot != std::string::npos) ? toLowerStr(path.substr(dot + 1)) : "";
    std::string m = mime;

    // Markdown documents
    if (ext == "md" || ext == "markdown" || ext == "mdown" || ext == "mkd" ||
        m == "text/markdown" || m == "text/x-markdown") {
        return "markdown";
    }

    // Images
    if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "svg" || ext == "bmp" || ext == "ico" || ext == "webp" ||
        (!m.empty() && m.rfind("image/", 0) == 0 && m != "image/gif")) {
        return "image";
    }
    if (ext == "gif" || (!m.empty() && m.rfind("image/gif", 0) == 0)) {
        return "animated";
    }

    // Videos
    if (ext == "mp4" || ext == "mkv" || ext == "webm" || ext == "avi" || ext == "mov" || ext == "m4v" ||
        (!m.empty() && m.rfind("video/", 0) == 0)) {
        return "video";
    }

    // Audio
    if (ext == "mp3" || ext == "wav" || ext == "ogg" || ext == "oga" || ext == "flac" || ext == "m4a" || ext == "aac" ||
        (!m.empty() && m.rfind("audio/", 0) == 0)) {
        return "audio";
    }

    // PDF documents
    if (ext == "pdf" || m == "application/pdf" || endsWith(toLowerStr(path), ".pdf")) {
        return "pdf";
    }

    // Text & Source Code files
    if (ext == "txt" || ext == "log" || ext == "conf" || ext == "cfg" || ext == "ini" || ext == "env" ||
        ext == "csv" || ext == "tsv" || ext == "srt" || ext == "vtt" || ext == "sub" ||
        ext == "c" || ext == "cpp" || ext == "cc" || ext == "cxx" || ext == "h" || ext == "hpp" ||
        ext == "rs" || ext == "py" || ext == "js" || ext == "jsx" || ext == "ts" || ext == "tsx" ||
        ext == "json" || ext == "toml" || ext == "yaml" || ext == "yml" ||
        ext == "sh" || ext == "bash" || ext == "zsh" || ext == "xml" || ext == "html" || ext == "htm" ||
        ext == "css" || ext == "scss" || ext == "sass" || ext == "less" ||
        ext == "lua" || ext == "go" || ext == "java" || ext == "kt" || ext == "kts" ||
        ext == "cmake" || ext == "sql" || ext == "diff" || ext == "patch" || ext == "service" ||
        ext == "desktop" || ext == "theme" || ext == "sksl" ||
        endsWith(toLowerStr(path), "cmakelists.txt") || endsWith(toLowerStr(path), "makefile") ||
        endsWith(toLowerStr(path), "dockerfile") ||
        (!m.empty() && (m.rfind("text/", 0) == 0 ||
                        m == "application/json" || m == "application/xml" ||
                        m == "application/x-yaml" || m == "application/toml" ||
                        m == "application/javascript"))) {
        return "text";
    }

    return "other";
}

MediaViewer::MediaViewer(stillwater::ui::ThumbnailCache &thumbCache,
                         WakeFn wakeFn,
                         SelectionSyncFn selSyncFn,
                         TrashFn trashFn)
    : thumbCache_(thumbCache),
      wakeFn_(std::move(wakeFn)),
      selSyncFn_(std::move(selSyncFn)),
      trashFn_(std::move(trashFn)) {
    MprisCallbacks cb;
    cb.play = [this] {
        if ((kind_ == "video" || kind_ == "audio") && player_ && player_->state().paused) player_->setPaused(false);
    };
    cb.pause = [this] {
        if ((kind_ == "video" || kind_ == "audio") && player_ && !player_->state().paused) player_->setPaused(true);
    };
    cb.togglePlay = [this] {
        if ((kind_ == "video" || kind_ == "audio") && player_) player_->setPaused(!player_->state().paused);
    };
    cb.stop = [this] {
        if ((kind_ == "video" || kind_ == "audio") && player_) { player_->setPaused(true); player_->seek(0); }
    };
    cb.next = [this] { step(1); };
    cb.previous = [this] {
        if ((kind_ == "video" || kind_ == "audio") && player_ && player_->state().position > 3.0) player_->seek(0);
        else step(-1);
    };
    cb.seek = [this](double offset) {
        if ((kind_ == "video" || kind_ == "audio") && player_) player_->seek(offset, false);
    };
    cb.setPosition = [this](double pos) {
        if ((kind_ == "video" || kind_ == "audio") && player_) player_->seek(pos, true);
    };
    cb.setVolume = [this](double vol) {
        volume_ = float(std::clamp(vol, 0.0, 1.0));
        if (player_) player_->setVolume(volume_ * 100.0f);
    };
    cb.goTo = [this](int idx) {
        if (kind_ == "video" || kind_ == "audio") {
            if (idx >= 0 && idx < int(playlist_.size())) {
                open(playlist_[size_t(idx)], {}, playlist_, true);
            }
        } else {
            if (idx >= 0 && idx < int(navList_.size())) {
                open(navList_[size_t(idx)], {}, navList_, false);
            }
        }
    };
    cb.raise = [this] {
        if (wakeFn_) wakeFn_();
    };
    mprisCallbacks_ = std::move(cb);
}

void MediaViewer::syncInhibitors() {
    bool wantScreen = false;
    bool wantSuspend = false;
    if (open_ && player_) {
        const auto &st = player_->state();
        const bool isPlaying = !st.paused && !st.ended;
        if (isPlaying) {
            if (kind_ == "video") {
                wantScreen = true;
                wantSuspend = true;
            } else if (kind_ == "audio") {
                wantScreen = false;
                wantSuspend = true;
            }
        }
    }

    if (wantScreen != lastScreenSaverInhibited_) {
        lastScreenSaverInhibited_ = wantScreen;
        if (idleInhibitFn_) idleInhibitFn_(wantScreen);
        if (mprisRunning_) mpris_.setScreenSaverInhibit(wantScreen);
    }
    if (wantSuspend != lastSuspendInhibited_) {
        lastSuspendInhibited_ = wantSuspend;
        if (mprisRunning_) mpris_.setSuspendInhibit(wantSuspend);
    }
}

void MediaViewer::ensureMprisStarted() {
    if (!mprisRunning_) {
        mpris_.start(mprisCallbacks_);
        mprisRunning_ = true;
    }
}

void MediaViewer::stopMpris() {
    if (prepRunning_) return;  // the bus is still being started: pollAsync() stops it once adopted
    if (mprisRunning_) {
        mpris_.setScreenSaverInhibit(false);
        mpris_.setSuspendInhibit(false);
        mpris_.stop();
        mprisRunning_ = false;
    }
}

MediaViewer::~MediaViewer() {
    close();
    dropPdfCache();
    stopMpris();
    if (ocrThread_.joinable()) ocrThread_.join();
    if (prepThread_.joinable()) prepThread_.join();
}

int MediaViewer::eventFd() const {
    return player_ ? player_->eventFd() : -1;
}

void MediaViewer::wakeChrome() {
    chromeVisible_ = true;
    lastPointerMoveMs_ = monoMs();
    if (wakeFn_) wakeFn_();
}

std::string MediaViewer::formatTime(double sec) const {
    if (sec < 0.0) sec = 0.0;
    int s = int(std::floor(sec));
    int h = s / 3600;
    int m = (s % 3600) / 60;
    int secRem = s % 60;
    char buf[64];
    if (h > 0) {
        std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", h, m, secRem);
    } else {
        std::snprintf(buf, sizeof(buf), "%d:%02d", m, secRem);
    }
    return buf;
}

void MediaViewer::open(const std::string &path,
                       const std::vector<FileItem> &allFolderItems,
                       const std::vector<std::string> &activeSelection,
                       bool mediaOnly,
                       bool gallery,
                       double startAt) {
    heroOpening_ = !open_ && !exiting_;
    gallery_ = gallery;
    galleryFsSeen_ = false;
    stepAcc_ = 0.0f;
    startAtPath_ = startAt > 0.0 ? path : std::string();
    startAt_ = startAt;
    auto inGallery = [](const std::string &k) { return k == "image" || k == "animated" || k == "video"; };  // a fresh open (not a next/previous file): grow from the tile
    open_ = true;
    exiting_ = false;
    currentPath_ = path;
    mediaOnly_ = mediaOnly;
    wakeChrome();

    // Build navList_
    navList_.clear();
    navMime_.clear();
    for (const auto &item : allFolderItems)
        if (!item.isDir && !item.mime.empty()) navMime_[item.path] = item.mime;
    if (!activeSelection.empty()) {
        for (const auto &p : activeSelection) {
            std::string k = kindOf(p);
            if (gallery_) {
                if (inGallery(k)) navList_.push_back(p);
            } else if (mediaOnly_) {
                if (isSupported(k)) {
                    navList_.push_back(p);
                }
            } else {
                navList_.push_back(p);
            }
        }
    } else {
        for (const auto &item : allFolderItems) {
            if (item.isDir) continue;
            std::string k = detectViewerKind(item.path, item.mime);
            if (gallery_) {
                if (inGallery(k)) navList_.push_back(item.path);
            } else if (mediaOnly_) {
                if (isSupported(k)) {
                    navList_.push_back(item.path);
                }
            } else {
                navList_.push_back(item.path);
            }
        }
    }

    if (navList_.empty() && !path.empty()) {
        navList_.push_back(path);
    }

    navIndex_ = -1;
    for (size_t i = 0; i < navList_.size(); ++i) {
        if (navList_[i] == currentPath_) {
            navIndex_ = int(i);
            break;
        }
    }

    // Build playlist_ (playable video/audio)
    playlist_.clear();
    for (const auto &p : navList_) {
        std::string k = kindOf(p);
        if (k == "video" || k == "audio") {
            playlist_.push_back(p);
        }
    }

    loadCurrentFile();
}

void MediaViewer::close() {
    if (!open_) return;
    open_ = false;
    exiting_ = true;  // paint() slides the viewer out, then finishClose() tears the content down
    if (fullscreen_ && onFullscreenToggle_) {
        onFullscreenToggle_(false);
    }
    fullscreen_ = false;
    if (player_) player_->setPaused(true);
    syncInhibitors();
    stopMpris();
    if (wakeFn_) wakeFn_();
}

void MediaViewer::openInPip() {
    if (!open_ || kind_ != "video" || currentPath_.empty()) return;
    const std::string path = currentPath_;
    const std::string title = std::filesystem::path(currentPath_).filename().string();
    const double startPos = player_ ? std::max(0.0, player_->state().position) : 0.0;
    const double vol = audioOutputMuted_ ? 0.0 : std::clamp(double(volume_) * 100.0, 0.0, 100.0);
    const bool startPaused = player_ ? player_->state().paused : false;
    const double speed = videoSpeed_;

    // Return to folder view immediately (pauses/stops local playback so audio never doubles).
    close();

    // Launch the system PiP player (org.myshell.Player) on a background thread so D-Bus
    // activation never stalls the UI thread. `detached = true` keeps it running independently.
    std::thread([path, title, startPos, vol, startPaused, speed] {
        sd_bus *bus = nullptr;
        if (sd_bus_open_user(&bus) < 0 || !bus) return;
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(bus, &m,
                                           "org.myshell.Player",
                                           "/org/myshell/Player",
                                           "org.myshell.Player",
                                           "Open") >= 0 && m) {
            auto appendStr = [&](const char *k, const char *v) {
                sd_bus_message_open_container(m, 'e', "sv");
                sd_bus_message_append_basic(m, 's', k);
                sd_bus_message_open_container(m, 'v', "s");
                sd_bus_message_append_basic(m, 's', v);
                sd_bus_message_close_container(m);
                sd_bus_message_close_container(m);
            };
            auto appendDbl = [&](const char *k, double v) {
                sd_bus_message_open_container(m, 'e', "sv");
                sd_bus_message_append_basic(m, 's', k);
                sd_bus_message_open_container(m, 'v', "d");
                sd_bus_message_append_basic(m, 'd', &v);
                sd_bus_message_close_container(m);
                sd_bus_message_close_container(m);
            };
            auto appendBool = [&](const char *k, bool v) {
                int b = v ? 1 : 0;
                sd_bus_message_open_container(m, 'e', "sv");
                sd_bus_message_append_basic(m, 's', k);
                sd_bus_message_open_container(m, 'v', "b");
                sd_bus_message_append_basic(m, 'b', &b);
                sd_bus_message_close_container(m);
                sd_bus_message_close_container(m);
            };
            sd_bus_message_open_container(m, 'a', "{sv}");
            appendStr("videoUrl", path.c_str());
            appendStr("title", title.c_str());
            appendStr("appId", "myshell-files-neo");
            appendStr("identity", "Files");
            appendDbl("start", startPos);
            appendDbl("volume", vol);
            appendBool("paused", startPaused);
            appendBool("detached", true);
            if (std::abs(speed - 1.0) > 0.01) {
                char opt[64];
                std::snprintf(opt, sizeof opt, "speed=%g", speed);
                sd_bus_message_open_container(m, 'e', "sv");
                sd_bus_message_append_basic(m, 's', "mpvOptions");
                sd_bus_message_open_container(m, 'v', "as");
                sd_bus_message_open_container(m, 'a', "s");
                sd_bus_message_append_basic(m, 's', opt);
                sd_bus_message_close_container(m);
                sd_bus_message_close_container(m);
                sd_bus_message_close_container(m);
            }
            sd_bus_message_close_container(m);
            sd_bus_error err = SD_BUS_ERROR_NULL;
            sd_bus_call(bus, m, 5000000, &err, nullptr);
            sd_bus_error_free(&err);
            sd_bus_message_unref(m);
        }
        sd_bus_unref(bus);
    }).detach();
}

void MediaViewer::finishClose() {
    exiting_ = false;
    if (player_) player_->stop();
    loadedImage_.reset();
    neighborPrevImage_.reset();
    neighborNextImage_.reset();
    ocrPanelOpen_ = false;
    ocrSelecting_ = false;
    docContent_.clear();
    docTextArea_.setText("");
    docCopiedToast_ = false;
    dropPdfCache();
}

void MediaViewer::refreshNeighbors() {
    if (navIndex_ >= 0 && navIndex_ < int(navList_.size())) {
        prevPath_ = (navIndex_ > 0) ? navList_[size_t(navIndex_ - 1)] : "";
        nextPath_ = (navIndex_ + 1 < int(navList_.size())) ? navList_[size_t(navIndex_ + 1)] : "";
    } else {
        prevPath_ = "";
        nextPath_ = "";
    }
}

void MediaViewer::loadCurrentFile() {
    if (currentPath_.empty()) return;
    kind_ = kindOf(currentPath_);
    refreshNeighbors();

    // Reset image transform
    scale_ = 1.0f;
    fitScale_ = 1.0f;
    fitted_ = true;
    panX_ = 0.0f;
    panY_ = 0.0f;
    turns_ = 0;
    ocrSelecting_ = false;
    ocrDragging_ = false;
    ocrPanelOpen_ = false;

    if (kind_ == "image" || kind_ == "animated") {
        if (player_) player_->stop();

        loadedImage_.reset();
        neighborPrevImage_.reset();
        neighborNextImage_.reset();
        contentLoading_ = true;
        const uint64_t gen = ++loadGen_;
        auto shared = imgShared_;
        auto wake = wakeFn_;
        const std::string cur = currentPath_;
        const std::string pp = (!prevPath_.empty() && kindOf(prevPath_) == "image") ? prevPath_ : "";
        const std::string np = (!nextPath_.empty() && kindOf(nextPath_) == "image") ? nextPath_ : "";
        std::thread([shared, wake, gen, cur, pp, np] {
            auto decode = [](const std::string &p) -> sk_sp<SkImage> {
                if (p.empty()) return nullptr;
                auto data = SkData::MakeFromFileName(p.c_str());
                if (!data) return nullptr;
                auto img = SkImages::DeferredFromEncodedData(data);
                if (!img) return nullptr;
                // Decode here, not on the first draw, and cap the size: the first GPU upload of a
                // 50-megapixel texture is what stalls the frame.
                constexpr int kMax = 3072;
                const int w = img->width(), h = img->height();
                if (std::max(w, h) > kMax) {
                    const float s = float(kMax) / float(std::max(w, h));
                    SkBitmap bm;
                    if (bm.tryAllocN32Pixels(std::max(1, int(w * s)), std::max(1, int(h * s))) &&
                        img->scalePixels(bm.pixmap(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear))) {
                        bm.setImmutable();
                        return bm.asImage();
                    }
                }
                auto raster = img->makeRasterImage(nullptr);
                return raster ? raster : img;
            };
            auto r = std::make_shared<MediaViewer::ImgResult>();
            r->gen = gen;
            r->path = cur;
            r->img = decode(cur);
            {
                std::lock_guard lk(shared->mu);
                shared->result = r;
            }
            if (wake) wake();
            auto r2 = std::make_shared<MediaViewer::ImgResult>(*r);
            r2->prev = decode(pp);
            r2->next = decode(np);
            {
                std::lock_guard lk(shared->mu);
                if (!shared->result || shared->result->gen <= gen) shared->result = r2;
            }
            if (wake) wake();
        }).detach();
        syncMprisOrDefer();
    } else if (kind_ == "pdf") {
        if (player_) player_->stop();
        neighborPrevImage_.reset();
        neighborNextImage_.reset();

        syncMprisOrDefer();

        loadPdfInfo(currentPath_);  // also picks the page cache folder
        setPdfPage(1);
    } else if (kind_ == "text" || kind_ == "markdown") {
        if (player_) player_->stop();
        neighborPrevImage_.reset();
        neighborNextImage_.reset();
        loadedImage_.reset();

        syncMprisOrDefer();

        loadDocumentFile(currentPath_);
    } else if (kind_ == "video" || kind_ == "audio") {
        loadedImage_.reset();
        neighborPrevImage_.reset();
        neighborNextImage_.reset();
        contentLoading_ = true;
        ++loadGen_;  // drop a decode still running for an image
        if (!player_) {
            videoPending_ = true;  // the mpv instance is made on the prep thread
            startPrepThread(true, false);
        } else {
            beginVideoLoad();
        }
        syncMprisOrDefer();
    }

    if (selSyncFn_) selSyncFn_(currentPath_);
    wakeChrome();
}

void MediaViewer::beginVideoLoad() {
    if (!player_) return;
    videoPending_ = false;
    // From an item's page: on from where the page had it
    const double at = (!startAtPath_.empty() && startAtPath_ == currentPath_) ? startAt_ : 0.0;
    startAtPath_.clear();
    // Subtitle files beside it (movie.srt, movie.en.srt, ...) load with it: mpv's sub-files list
    // (':'-separated, so a path with ':' is left out).
    std::string subFiles;
    sideSubs_ = 0;
    if (kind_ == "video") {
        for (const auto &t : media::sideSubtitles(currentPath_, 1)) {
            if (t.file.empty() || t.file.find(':') != std::string::npos) continue;
            if (!subFiles.empty()) subFiles += ':';
            subFiles += t.file;
            ++sideSubs_;
        }
    }
    player_->setProperty("sub-files", subFiles);
    subSid_ = subsOn_ ? "auto" : "no";
    aid_ = 0;
    trackMenu_ = 0;
    player_->setProperty("sid", subSid_);
    player_->setProperty("aid", "auto");
    probe_.reset();
    if (kind_ == "video") {
        auto box = std::make_shared<TrackProbe>();
        box->path = currentPath_;
        probe_ = box;
        std::thread([box, wake = wakeFn_] {
            media::Video v = media::readVideo(box->path);
            {
                std::lock_guard lk(box->mu);
                box->v = std::move(v);
                box->done = true;
            }
            if (wake) wake();
        }).detach();
    }
    player_->load(currentPath_, at, false);
    player_->setVolume(volume_ * 100.0f);
    player_->setSpeed(videoSpeed_);
    syncInhibitors();
}

// mpv's init and the MPRIS bus connection are slow: do them off the UI thread, once.
void MediaViewer::startPrepThread(bool wantPlayer, bool wantMpris) {
    if (prepRunning_) return;
    prepRunning_ = true;
    prepDone_ = false;
    if (prepThread_.joinable()) prepThread_.join();
    wantMpris = wantMpris && !mprisRunning_;
    prepThread_ = std::thread([this, wantPlayer, wantMpris] {
        if (wantMpris) mpris_.start(mprisCallbacks_);
        if (wantPlayer) {
            auto p = std::make_unique<stillwater::video::Player>();
            p->start();
            pendingPlayer_ = std::move(p);
        }
        prepDone_ = true;
        if (wakeFn_) wakeFn_();
    });
    mprisStartQueued_ = wantMpris;
}

// MPRIS is for playback only: an image, PDF or text has no use for it. For audio and video it starts
// (off the UI thread) once playback has begun, never during the open animation.
void MediaViewer::syncMprisOrDefer() {
    if (kind_ != "video" && kind_ != "audio") {
        mprisDirty_ = false;
        stopMpris();
        return;
    }
    mprisDirty_ = true;
}

void MediaViewer::pollAsync() {
    // finished prep thread: adopt mpris and the player
    if (prepRunning_ && prepDone_) {
        prepThread_.join();
        prepRunning_ = false;
        if (mprisStartQueued_) { mprisRunning_ = true; mprisStartQueued_ = false; }
        if (pendingPlayer_) {
            player_ = std::move(pendingPlayer_);
            player_->initRender();
        }
        if (videoPending_ && (kind_ == "video" || kind_ == "audio")) beginVideoLoad();
        if (mprisDirty_ && mprisRunning_) { mprisDirty_ = false; syncMpris(); }
        if (!open_ && !exiting_) stopMpris();
    }
    if (mprisDirty_ && open_ && player_ && (kind_ == "video" || kind_ == "audio")) {
        const auto &st = player_->state();
        const bool playing = player_->hasFrame() || (kind_ == "audio" && !st.loading && st.duration > 0.0);
        if (playing) {
            if (mprisRunning_) { mprisDirty_ = false; syncMpris(); }
            else if (!prepRunning_) startPrepThread(false, true);
        }
    }
    std::shared_ptr<ImgResult> r;
    {
        std::lock_guard lk(imgShared_->mu);
        r = imgShared_->result;
        imgShared_->result.reset();
    }
    if (r && r->gen == loadGen_ && r->path == currentPath_ && (kind_ == "image" || kind_ == "animated")) {
        if (r->img) loadedImage_ = r->img;
        loadedImagePath_ = r->path;
        if (r->prev || r->next) { neighborPrevImage_ = r->prev; neighborNextImage_ = r->next; }
        contentLoading_ = false;
        if (wakeFn_) wakeFn_();
    }
    if (contentLoading_ && (kind_ == "video" || kind_ == "audio") && player_ && player_->hasFrame()) contentLoading_ = false;

    if (kind_ == "pdf" && open_) {
        bool info = false;
        sk_sp<SkImage> page;
        {
            std::lock_guard lock(pdf_->mu);
            if (pdf_->infoReady && pdf_->gen.load() == pdfGen_) {
                pdf_->infoReady = false;
                info = true;
                pdfPageCount_ = pdf_->pages;
                pdfPageWidthPts_ = pdf_->pageW;
                pdfPageHeightPts_ = pdf_->pageH;
                pdfToc_ = pdf_->toc;
            }
            if (pdfShownPage_ != pdfCurrentPage_) {
                auto it = pdf_->cache.find(pdfCurrentPage_);
                if (it != pdf_->cache.end()) page = it->second;
            }
        }
        if (info) {
            if (pdfCurrentPage_ > pdfPageCount_) setPdfPage(pdfPageCount_);
            else prefetchPdfNeighborPages();  // the real page count is known now
            if (wakeFn_) wakeFn_();
        }
        if (page) {
            loadedImage_ = page;
            pdfShownPage_ = pdfCurrentPage_;
            if (wakeFn_) wakeFn_();
        }
    }
}

sk_sp<SkImage> MediaViewer::placeholderThumb() {
    bool nw = false;
    auto t = thumbCache_.get(currentPath_, kind_ == "video" ? "video/mp4" : "image/jpeg", 0, 0, nw);
    return t.image;
}

void MediaViewer::syncMpris() {
    if (!mprisRunning_) return;
    const std::string fname = std::filesystem::path(currentPath_).filename().string();
    if (kind_ == "video" || kind_ == "audio") {
        int pIndex = -1;
        for (size_t i = 0; i < playlist_.size(); ++i)
            if (playlist_[i] == currentPath_) { pIndex = int(i); break; }
        std::string artUri;
        bool needWake = false;
        auto thumbInfo = thumbCache_.get(currentPath_, (kind_ == "video" ? "video/mp4" : "audio/mpeg"), 0, 0, needWake);
        if (thumbInfo.image) {
            std::string md5 = ThumbnailCache::uriMd5(ThumbnailCache::canonicalUri(currentPath_));
            for (const char *flavor : {"large", "xx-large", "x-large", "normal"}) {
                std::string cacheFile = ThumbnailCache::cacheRoot() + "/" + flavor + "/" + md5 + ".png";
                if (std::filesystem::exists(cacheFile)) { artUri = "file://" + cacheFile; break; }
            }
            if (artUri.empty()) {
                std::string v2Poster = ThumbnailCache::cacheRoot() + "/myshell-v2/" + md5 + "-poster.webp";
                if (std::filesystem::exists(v2Poster)) artUri = "file://" + v2Poster;
            }
        }
        mpris_.updateTrack(currentPath_, fname, "", "", artUri, player_ ? player_->state().duration : 0.0, true, kind_ == "video");
        mpris_.updatePlaylist(playlist_, pIndex);
        syncInhibitors();
        return;
    }
    mpris_.updateTrack(currentPath_, fname, "", "", (kind_ == "image" || kind_ == "animated") ? "file://" + currentPath_ : "", 0.0, false, false);
    mpris_.updateState(false, 0.0, volume_);
    mpris_.updatePlaylist(navList_, navIndex_);
    mpris_.setScreenSaverInhibit(false);
    mpris_.setSuspendInhibit(false);
}

// The rendered pages of the document being left: removed, so they don't pile up
void MediaViewer::dropPdfCache() {
    ++pdf_->gen;  // threads still rendering for it drop their result
    pdfGen_ = pdf_->gen.load();
    {
        std::lock_guard lock(pdf_->mu);
        pdf_->cache.clear();
        pdf_->inflight.clear();
        pdf_->infoReady = false;
    }
    if (!pdfCacheDir_.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(pdfCacheDir_, ec);
        pdfCacheDir_.clear();
    }
    pdfShownPage_ = 0;
}

void MediaViewer::loadPdfInfo(const std::string &path) {
    dropPdfCache();
    pdfPageCount_ = 1;
    pdfCurrentPage_ = 1;
    pdfPageWidthPts_ = 612.0f;
    pdfPageHeightPts_ = 792.0f;
    pdfToc_.clear();
    pdfTocOpen_ = false;
    pdfTocScrollY_ = 0.0f;

    // Pages are cached per version of the file (an edited PDF gets fresh ones), in the user's
    // runtime directory (private, and cleared at logout) rather than a guessable name in /tmp
    struct stat st{};
    std::string version = path;
    if (stillwater::fsguard::statPath(path, &st, true, 500))
        version += "|" + std::to_string(st.st_mtim.tv_sec) + "." + std::to_string(st.st_mtim.tv_nsec) + "|" + std::to_string(st.st_size);
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    const char *home = std::getenv("HOME");
    const std::string base = (rt && *rt == '/') ? std::string(rt) + "/myshell-files-pdf"
                                                : std::string(home ? home : "/tmp") + "/.cache/myshell/files-pdf";
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    ::chmod(base.c_str(), 0700);
    pdfCacheDir_ = base + "/" + std::to_string(std::hash<std::string>{}(version)) + "-" + std::to_string(::getpid());
    std::filesystem::create_directories(pdfCacheDir_, ec);

    // The page count, page size and outline: pdfinfo and pdftohtml read the whole document,
    // which takes seconds on a big one, so on a thread; page 1 renders meanwhile
    const uint64_t gen = pdfGen_;
    std::thread([sh = pdf_, gen, path] {
        int pages = 1;
        float pw0 = 612.f, ph0 = 792.f;
        std::vector<PdfTocItem> toc;
        std::string infoOut;
        if (runCommandSync({"pdfinfo", path}, &infoOut)) {
            std::istringstream iss(infoOut);
            std::string line;
            while (std::getline(iss, line)) {
                if (line.rfind("Pages:", 0) == 0) {
                    try { pages = std::max(1, std::stoi(trimStr(line.substr(6)))); } catch (...) {}
                } else if (line.rfind("Page size:", 0) == 0) {
                    float pw = 0, ph = 0;
                    if (std::sscanf(line.c_str(), "Page size: %f x %f", &pw, &ph) == 2 && pw > 0 && ph > 0) {
                        pw0 = pw;
                        ph0 = ph;
                    }
                }
            }
        }
        if (sh->gen.load() != gen) return;
        std::string xmlOut;
        if (runCommandSync({"pdftohtml", "-xml", "-i", "-noframes", "-stdout", path}, &xmlOut)) {
            size_t oStart = xmlOut.find("<outline>");
            if (oStart != std::string::npos) {
                size_t oEnd = xmlOut.find("</outline>", oStart);
                std::string outlineBlock = (oEnd != std::string::npos)
                                           ? xmlOut.substr(oStart, oEnd - oStart + 10)
                                           : xmlOut.substr(oStart);
                std::regex itemRegex(R"(<item[^>]*page=\"(\d+)\"[^>]*>([^<]*))");
                for (std::sregex_iterator i(outlineBlock.begin(), outlineBlock.end(), itemRegex), e; i != e; ++i) {
                    int page = 1;
                    try { page = std::stoi((*i)[1].str()); } catch (...) { continue; }
                    std::string title = trimStr(unescapeXml((*i)[2].str()));
                    if (!title.empty()) toc.push_back({title, page, 0});
                }
            }
        }
        std::lock_guard lock(sh->mu);
        if (sh->gen.load() != gen) return;
        sh->pages = pages;
        sh->pageW = pw0;
        sh->pageH = ph0;
        sh->toc = std::move(toc);
        sh->infoReady = true;
    }).detach();
}

// Renders a page on a thread (pdftoppm, then the decode); pollAsync() shows it when it's in
void MediaViewer::requestPdfPage(int page) {
    if (page < 1 || page > pdfPageCount_ || pdfCacheDir_.empty()) return;
    {
        std::lock_guard lock(pdf_->mu);
        if (pdf_->cache.count(page) || pdf_->inflight.count(page)) return;
        pdf_->inflight.insert(page);
    }
    std::thread([sh = pdf_, gen = pdfGen_, page, path = currentPath_, dir = pdfCacheDir_] {
        const std::string prefix = dir + "/p_" + std::to_string(page);
        const std::string png = prefix + ".png";
        std::error_code ec;
        if (!std::filesystem::exists(png, ec) && sh->gen.load() == gen)
            runCommandSync({"pdftoppm", "-png", "-r", "150", "-f", std::to_string(page), "-l", std::to_string(page), "-singlefile", path, prefix});
        sk_sp<SkImage> img;
        if (sh->gen.load() == gen) {
            if (auto data = SkData::MakeFromFileName(png.c_str())) {
                if (auto lazy = SkImages::DeferredFromEncodedData(data)) img = lazy->makeRasterImage();  // decoded here, not at draw
            }
        }
        std::lock_guard lock(sh->mu);
        if (sh->gen.load() != gen) return;
        sh->inflight.erase(page);
        if (img) sh->cache[page] = img;
    }).detach();
}

sk_sp<SkImage> MediaViewer::getPdfPage(int page) {
    if (page < 1 || page > pdfPageCount_) return nullptr;
    {
        std::lock_guard lock(pdf_->mu);
        auto it = pdf_->cache.find(page);
        if (it != pdf_->cache.end() && it->second) return it->second;
    }
    requestPdfPage(page);
    return nullptr;  // "Loading page N…" until pollAsync() adopts it
}

void MediaViewer::setPdfPage(int page) {
    if (page < 1) page = 1;
    if (page > pdfPageCount_) page = pdfPageCount_;
    pdfCurrentPage_ = page;

    // Reset pan when flipping pages
    panX_ = 0.0f;
    panY_ = 0.0f;

    // Load page SkImage into loadedImage_ (used for paint, clampPan, and OCR); a page not
    // rendered yet arrives through pollAsync()
    loadedImage_ = getPdfPage(pdfCurrentPage_);
    pdfShownPage_ = loadedImage_ ? pdfCurrentPage_ : 0;
    loadedImagePath_ = currentPath_;

    // Prefetch neighbor pages in background
    prefetchPdfNeighborPages();

    if (wakeFn_) wakeFn_();
}

void MediaViewer::prefetchPdfNeighborPages() {
    const int cur = pdfCurrentPage_;
    if (cur + 1 <= pdfPageCount_) requestPdfPage(cur + 1);
    if (cur - 1 >= 1) requestPdfPage(cur - 1);
    if (cur + 2 <= pdfPageCount_) requestPdfPage(cur + 2);
}

void MediaViewer::stepPdfFile(int dir) {
    if (navList_.empty() || navIndex_ < 0) return;
    int target = -1;
    if (dir < 0) {
        for (int i = navIndex_ - 1; i >= 0; --i) {
            if (detectViewerKind(navList_[size_t(i)]) == "pdf") { target = i; break; }
        }
    } else {
        for (size_t i = size_t(navIndex_ + 1); i < navList_.size(); ++i) {
            if (detectViewerKind(navList_[i]) == "pdf") { target = int(i); break; }
        }
    }
    if (target >= 0 && target < int(navList_.size())) {
        navIndex_ = target;
        currentPath_ = navList_[size_t(navIndex_)];
        loadCurrentFile();
    }
}

void MediaViewer::loadDocumentFile(const std::string &path) {
    docContent_.clear();
    docLineCount_ = 0;
    docScrollY_ = 0.0f;
    docMaxScrollY_ = 0.0f;
    docCopiedToast_ = false;
    docMdBlocks_.clear();
    docMdTotalH_ = 0.0f;
    docMdLaidW_ = -1.0f;
    docMdLaidFontSize_ = -1.0f;
    docMdFormatted_ = (kind_ == "markdown");

    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        docContent_ = "Unable to open file: " + path;
        docLineCount_ = 1;
        docTextArea_.setText(docContent_);
        return;
    }

    // Read up to 10MB to avoid stalling on accidental giant binary dumps
    const size_t maxSize = 10 * 1024 * 1024;
    file.seekg(0, std::ios::end);
    std::streampos endPos = file.tellg();
    size_t fileSize = (endPos > 0) ? size_t(endPos) : 0;
    file.seekg(0, std::ios::beg);

    bool truncated = false;
    size_t bytesToRead = fileSize;
    if (bytesToRead > maxSize) {
        bytesToRead = maxSize;
        truncated = true;
    }

    docContent_.resize(bytesToRead);
    if (bytesToRead > 0) {
        file.read(&docContent_[0], static_cast<std::streamsize>(bytesToRead));
    }

    if (truncated) {
        docContent_ += "\n\n... [File truncated at 10 MB] ...";
    }

    // Count lines
    docLineCount_ = 1;
    for (char ch : docContent_) {
        if (ch == '\n') docLineCount_++;
    }

    docTextArea_.setText(docContent_);
}

void MediaViewer::stepDocFile(int dir) {
    if (navList_.empty() || navIndex_ < 0) return;
    int target = -1;
    if (dir < 0) {
        for (int i = navIndex_ - 1; i >= 0; --i) {
            if (isDocument(detectViewerKind(navList_[size_t(i)]))) { target = i; break; }
        }
    } else {
        for (size_t i = size_t(navIndex_ + 1); i < navList_.size(); ++i) {
            if (isDocument(detectViewerKind(navList_[i]))) { target = int(i); break; }
        }
    }
    if (target >= 0 && target < int(navList_.size())) {
        navIndex_ = target;
        currentPath_ = navList_[size_t(navIndex_)];
        loadCurrentFile();
    }
}

void MediaViewer::renderPlainText(SkCanvas *canvas, kit::Ui &ui, const kit::Palette &P, const SkRect &cardRect) {
    int digits = std::max(2, int(std::to_string(docLineCount_).size()));
    float gutterW = 24.0f + float(digits) * 9.0f;
    SkRect gutterRect = SkRect::MakeLTRB(cardRect.fLeft, cardRect.fTop, cardRect.fLeft + gutterW, cardRect.fBottom);

    // Gutter background
    SkPaint gutterPaint;
    gutterPaint.setColor(SkColorSetARGB(255, 18, 19, 21));
    canvas->drawRect(gutterRect, gutterPaint);

    // Divider line between gutter and code
    SkPaint divPaint;
    divPaint.setColor(SkColorSetARGB(35, 255, 255, 255));
    canvas->drawLine(gutterRect.fRight, cardRect.fTop, gutterRect.fRight, cardRect.fBottom, divPaint);

    // Text area bounds
    docContentRect_ = SkRect::MakeLTRB(cardRect.fLeft + gutterW + 12.0f, cardRect.fTop + 12.0f, cardRect.fRight - 16.0f, cardRect.fBottom - 12.0f);

    // Clip gutter and draw line numbers
    canvas->save();
    canvas->clipRect(gutterRect);
    Font f = type::bodyMedium.px(int(docFontSize_));
    float fontLineH = lineHeight(ui, f);
    float scrollY = docTextArea_.scroll();

    int startLine = std::max(1, int(scrollY / fontLineH));
    int visibleCount = int(docContentRect_.height() / fontLineH) + 3;
    int endLine = std::min(int(docLineCount_), startLine + visibleCount);

    for (int l = startLine; l <= endLine; ++l) {
        float lineY = docContentRect_.fTop - scrollY + float(l - 1) * fontLineH;
        float base = lineY + fontLineH * 0.75f;
        text(ui, std::to_string(l), gutterRect.fRight - 10.0f, base, type::labelSmall.tnum(), Rgba{1.f, 1.f, 1.f, 0.35f}, Align::Right);
    }
    canvas->restore();

    // Draw text area
    docTextArea_.draw(ui, Box{docContentRect_.fLeft, docContentRect_.fTop, docContentRect_.width(), docContentRect_.height()},
                      TextAreaSpec{ .font = f, .focused = true, .persistentSelection = true });

    // Scrollbar
    float totalH = docTextArea_.contentHeight();
    if (totalH > docContentRect_.height() && totalH > 0.0f) {
        float trackH = docContentRect_.height();
        float thumbH = std::max(28.0f, trackH * (trackH / totalH));
        float maxScroll = totalH - trackH;
        float thumbY = docContentRect_.fTop + (maxScroll > 0.0f ? (docTextArea_.scroll() / maxScroll) * (trackH - thumbH) : 0.0f);
        SkRect thumbRect = SkRect::MakeXYWH(cardRect.fRight - 6.0f, thumbY, 3.0f, thumbH);
        SkPaint thumbPaint;
        thumbPaint.setAntiAlias(true);
        thumbPaint.setColor(SkColorSetARGB(80, 255, 255, 255));
        canvas->drawRoundRect(thumbRect, 1.5f, 1.5f, thumbPaint);
    }
}

void MediaViewer::layoutMarkdown(kit::Ui &ui, float availW, float fontSize) {
    docMdBlocks_.clear();
    docMdTotalH_ = 0.0f;
    docMdLaidW_ = availW;
    docMdLaidFontSize_ = fontSize;

    if (docContent_.empty()) return;

    Font h1Font = type::headlineSmall.px(24.0f).bold(700);
    Font h2Font = type::titleLarge.px(20.0f).bold(700);
    Font h3Font = type::titleMedium.px(17.0f).bold(600);
    Font h4Font = type::titleSmall.px(15.0f).bold(600);
    Font bodyFont = type::bodyMedium.px(fontSize);
    Font codeFont = type::labelMedium.px(std::max(11.0f, fontSize - 1.0f));

    float bodyLineH = lineHeight(ui, bodyFont);
    float codeLineH = lineHeight(ui, codeFont);
    float h1H = lineHeight(ui, h1Font);
    float h2H = lineHeight(ui, h2Font);
    float h3H = lineHeight(ui, h3Font);
    float h4H = lineHeight(ui, h4Font);

    float curY = 0.0f;
    std::istringstream stream(docContent_);
    std::string line;
    bool inCodeBlock = false;
    std::string codeLang;
    std::vector<std::string> codeLines;

    auto flushCodeBlock = [&]() {
        if (codeLines.empty() && codeLang.empty()) return;
        MdBlock b;
        b.type = MdBlock::CodeBlock;
        b.extra = codeLang;
        b.lines = std::move(codeLines);
        b.relY = curY;
        b.height = 20.0f + float(b.lines.size()) * codeLineH + 16.0f;
        curY += b.height;
        docMdBlocks_.push_back(std::move(b));
        codeLines.clear();
        codeLang.clear();
        inCodeBlock = false;
    };

    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();

        if (line.rfind("```", 0) == 0 || line.rfind("~~~", 0) == 0) {
            if (!inCodeBlock) {
                inCodeBlock = true;
                codeLang = trimStr(line.substr(3));
                continue;
            } else {
                flushCodeBlock();
                continue;
            }
        }

        if (inCodeBlock) {
            codeLines.push_back(line);
            continue;
        }

        if (line.empty()) {
            curY += bodyLineH * 0.7f;
            continue;
        }

        if (line == "---" || line == "***" || line == "___") {
            MdBlock b;
            b.type = MdBlock::HorizontalRule;
            b.relY = curY;
            b.height = 24.0f;
            curY += b.height;
            docMdBlocks_.push_back(std::move(b));
            continue;
        }

        if (line.rfind("# ", 0) == 0) {
            MdBlock b;
            b.type = MdBlock::Heading1;
            b.text = line.substr(2);
            b.relY = curY;
            b.height = h1H + 28.0f;
            curY += b.height;
            docMdBlocks_.push_back(std::move(b));
            continue;
        }
        if (line.rfind("## ", 0) == 0) {
            MdBlock b;
            b.type = MdBlock::Heading2;
            b.text = line.substr(3);
            b.relY = curY;
            b.height = h2H + 24.0f;
            curY += b.height;
            docMdBlocks_.push_back(std::move(b));
            continue;
        }
        if (line.rfind("### ", 0) == 0) {
            MdBlock b;
            b.type = MdBlock::Heading3;
            b.text = line.substr(4);
            b.relY = curY;
            b.height = h3H + 18.0f;
            curY += b.height;
            docMdBlocks_.push_back(std::move(b));
            continue;
        }
        if (line.rfind("#### ", 0) == 0) {
            MdBlock b;
            b.type = MdBlock::Heading4;
            b.text = line.substr(5);
            b.relY = curY;
            b.height = h4H + 14.0f;
            curY += b.height;
            docMdBlocks_.push_back(std::move(b));
            continue;
        }

        if (line.rfind("> ", 0) == 0 || line == ">") {
            MdBlock b;
            b.type = MdBlock::Quote;
            std::string qContent = (line.size() > 2) ? line.substr(2) : "";
            b.lines = wrap(ui, qContent, bodyFont, availW - 32.0f, -1);
            if (b.lines.empty()) b.lines.push_back("");
            b.relY = curY;
            b.height = float(b.lines.size()) * bodyLineH + 8.0f;
            curY += b.height;
            docMdBlocks_.push_back(std::move(b));
            continue;
        }

        bool isCheckbox = false;
        bool isChecked = false;
        std::string taskContent;
        if (line.rfind("- [ ] ", 0) == 0 || line.rfind("* [ ] ", 0) == 0) {
            isCheckbox = true;
            isChecked = false;
            taskContent = line.substr(6);
        } else if (line.rfind("- [x] ", 0) == 0 || line.rfind("- [X] ", 0) == 0 ||
                   line.rfind("* [x] ", 0) == 0 || line.rfind("* [X] ", 0) == 0) {
            isCheckbox = true;
            isChecked = true;
            taskContent = line.substr(6);
        }

        if (isCheckbox) {
            MdBlock b;
            b.type = MdBlock::Checkbox;
            b.checked = isChecked;
            b.lines = wrap(ui, taskContent, bodyFont, availW - 36.0f, -1);
            if (b.lines.empty()) b.lines.push_back("");
            b.relY = curY;
            b.height = float(b.lines.size()) * bodyLineH + 6.0f;
            curY += b.height;
            docMdBlocks_.push_back(std::move(b));
            continue;
        }

        if (line.rfind("- ", 0) == 0 || line.rfind("* ", 0) == 0) {
            MdBlock b;
            b.type = MdBlock::Bullet;
            std::string itemContent = line.substr(2);
            b.lines = wrap(ui, itemContent, bodyFont, availW - 28.0f, -1);
            if (b.lines.empty()) b.lines.push_back("");
            b.relY = curY;
            b.height = float(b.lines.size()) * bodyLineH + 6.0f;
            curY += b.height;
            docMdBlocks_.push_back(std::move(b));
            continue;
        }

        size_t dotPos = line.find(". ");
        if (dotPos != std::string::npos && dotPos > 0 && dotPos <= 4) {
            bool allDigits = true;
            for (size_t di = 0; di < dotPos; ++di) {
                if (!std::isdigit(static_cast<unsigned char>(line[di]))) { allDigits = false; break; }
            }
            if (allDigits) {
                MdBlock b;
                b.type = MdBlock::Numbered;
                b.extra = line.substr(0, dotPos + 1);
                std::string itemContent = line.substr(dotPos + 2);
                b.lines = wrap(ui, itemContent, bodyFont, availW - 32.0f, -1);
                if (b.lines.empty()) b.lines.push_back("");
                b.relY = curY;
                b.height = float(b.lines.size()) * bodyLineH + 6.0f;
                curY += b.height;
                docMdBlocks_.push_back(std::move(b));
                continue;
            }
        }

        MdBlock b;
        b.type = MdBlock::Paragraph;
        b.lines = wrap(ui, line, bodyFont, availW, -1);
        if (b.lines.empty()) b.lines.push_back("");
        b.relY = curY;
        b.height = float(b.lines.size()) * bodyLineH + 6.0f;
        curY += b.height;
        docMdBlocks_.push_back(std::move(b));
    }

    if (inCodeBlock) {
        flushCodeBlock();
    }

    docMdTotalH_ = curY;
}

void MediaViewer::renderMarkdown(SkCanvas *canvas, kit::Ui &ui, const kit::Palette &P, const SkRect &cardRect) {
    docContentRect_ = SkRect::MakeLTRB(cardRect.fLeft + 36.0f, cardRect.fTop + 24.0f, cardRect.fRight - 36.0f, cardRect.fBottom - 24.0f);
    float availW = docContentRect_.width();

    if (availW != docMdLaidW_ || docFontSize_ != docMdLaidFontSize_ || docMdBlocks_.empty()) {
        layoutMarkdown(ui, availW, docFontSize_);
    }

    docMaxScrollY_ = std::max(0.0f, docMdTotalH_ - docContentRect_.height());
    docScrollY_ = std::clamp(docScrollY_, 0.0f, docMaxScrollY_);

    canvas->save();
    canvas->clipRect(docContentRect_);

    Font h1Font = type::headlineSmall.px(24.0f).bold(700);
    Font h2Font = type::titleLarge.px(20.0f).bold(700);
    Font h3Font = type::titleMedium.px(17.0f).bold(600);
    Font h4Font = type::titleSmall.px(15.0f).bold(600);
    Font bodyFont = type::bodyMedium.px(docFontSize_);
    Font codeFont = type::labelMedium.px(std::max(11.0f, docFontSize_ - 1.0f));

    float bodyLineH = lineHeight(ui, bodyFont);
    float codeLineH = lineHeight(ui, codeFont);
    float h1H = lineHeight(ui, h1Font);
    float h2H = lineHeight(ui, h2Font);
    float h3H = lineHeight(ui, h3Font);
    float h4H = lineHeight(ui, h4Font);

    SkPaint hrPaint;
    hrPaint.setColor(SkColorSetARGB(40, 255, 255, 255));
    hrPaint.setStrokeWidth(1.0f);

    SkPaint codeBg;
    codeBg.setColor(SkColorSetARGB(220, 16, 17, 20));
    codeBg.setAntiAlias(true);

    SkPaint codeBorder;
    codeBorder.setStyle(SkPaint::kStroke_Style);
    codeBorder.setStrokeWidth(1.0f);
    codeBorder.setColor(SkColorSetARGB(40, 255, 255, 255));
    codeBorder.setAntiAlias(true);

    SkPaint quoteBar;
    quoteBar.setColor(SkColorSetARGB(220, 64, 150, 255));
    quoteBar.setAntiAlias(true);

    for (const auto &b : docMdBlocks_) {
        float blockY = docContentRect_.fTop - docScrollY_ + b.relY;
        if (blockY + b.height < docContentRect_.fTop) continue; // culled above
        if (blockY > docContentRect_.fBottom) break; // culled below

        switch (b.type) {
        case MdBlock::HorizontalRule:
            canvas->drawLine(docContentRect_.fLeft, blockY + 12.0f, docContentRect_.fRight, blockY + 12.0f, hrPaint);
            break;
        case MdBlock::Heading1:
            text(ui, b.text, docContentRect_.fLeft, blockY + 14.0f + h1H * 0.8f, h1Font, Rgba{1.f, 1.f, 1.f, 0.98f});
            canvas->drawLine(docContentRect_.fLeft, blockY + 14.0f + h1H + 6.0f, docContentRect_.fRight, blockY + 14.0f + h1H + 6.0f, hrPaint);
            break;
        case MdBlock::Heading2:
            text(ui, b.text, docContentRect_.fLeft, blockY + 12.0f + h2H * 0.8f, h2Font, Rgba{1.f, 1.f, 1.f, 0.96f});
            canvas->drawLine(docContentRect_.fLeft, blockY + 12.0f + h2H + 4.0f, docContentRect_.fRight, blockY + 12.0f + h2H + 4.0f, hrPaint);
            break;
        case MdBlock::Heading3:
            text(ui, b.text, docContentRect_.fLeft, blockY + 10.0f + h3H * 0.8f, h3Font, Rgba{1.f, 1.f, 1.f, 0.94f});
            break;
        case MdBlock::Heading4:
            text(ui, b.text, docContentRect_.fLeft, blockY + 8.0f + h4H * 0.8f, h4Font, Rgba{1.f, 1.f, 1.f, 0.92f});
            break;
        case MdBlock::CodeBlock: {
            float codeBoxH = b.height - 16.0f;
            SkRect codeBox = SkRect::MakeXYWH(docContentRect_.fLeft, blockY, availW, codeBoxH);
            SkRRect rcode = SkRRect::MakeRectXY(codeBox, 8.0f, 8.0f);
            canvas->drawRRect(rcode, codeBg);
            canvas->drawRRect(rcode, codeBorder);

            if (!b.extra.empty()) {
                float langW = textWidth(ui, b.extra, type::labelSmall) + 16.0f;
                SkRect langRect = SkRect::MakeXYWH(codeBox.fRight - langW - 10.0f, codeBox.fTop + 6.0f, langW, 18.0f);
                SkPaint langBg;
                langBg.setColor(SkColorSetARGB(60, 255, 255, 255));
                langBg.setAntiAlias(true);
                canvas->drawRoundRect(langRect, 4.0f, 4.0f, langBg);
                const float langBase = midBaseline(ui, type::labelSmall, langRect.fTop, langRect.height());
                text(ui, b.extra, langRect.centerX(), langBase, type::labelSmall, Rgba{1.f, 1.f, 1.f, 0.70f}, Align::Center);
            }

            float lineY = codeBox.fTop + 12.0f;
            for (size_t i = 0; i < b.lines.size(); ++i) {
                float numBase = lineY + codeLineH * 0.75f;
                text(ui, std::to_string(i + 1), codeBox.fLeft + 32.0f, numBase, type::labelSmall.tnum(), Rgba{1.f, 1.f, 1.f, 0.30f}, Align::Right);
                text(ui, b.lines[i], codeBox.fLeft + 44.0f, numBase, codeFont, Rgba{0.9f, 0.92f, 0.95f, 0.95f});
                lineY += codeLineH;
            }
            break;
        }
        case MdBlock::Quote: {
            float quoteH = b.height - 8.0f;
            canvas->drawRoundRect(SkRect::MakeXYWH(docContentRect_.fLeft, blockY, 3.5f, quoteH), 1.75f, 1.75f, quoteBar);
            float lineY = blockY;
            for (const auto &wl : b.lines) {
                text(ui, wl, docContentRect_.fLeft + 16.0f, lineY + bodyLineH * 0.75f, bodyFont, Rgba{1.f, 1.f, 1.f, 0.80f});
                lineY += bodyLineH;
            }
            break;
        }
        case MdBlock::Checkbox: {
            SkRect boxRect = SkRect::MakeXYWH(docContentRect_.fLeft + 2.0f, blockY + (bodyLineH - 16.0f) / 2.0f, 16.0f, 16.0f);
            SkPaint cbP;
            cbP.setAntiAlias(true);
            if (b.checked) {
                cbP.setColor(SkColorSetARGB(240, 64, 150, 255));
                canvas->drawRoundRect(boxRect, 4.0f, 4.0f, cbP);
                glyph(ui, "check", boxRect.centerX(), boxRect.centerY(), 14.0f, Rgba{1.f, 1.f, 1.f, 1.f});
            } else {
                cbP.setStyle(SkPaint::kStroke_Style);
                cbP.setStrokeWidth(1.5f);
                cbP.setColor(SkColorSetARGB(140, 255, 255, 255));
                canvas->drawRoundRect(boxRect, 4.0f, 4.0f, cbP);
            }
            float lineY = blockY;
            for (const auto &wl : b.lines) {
                text(ui, wl, docContentRect_.fLeft + 28.0f, lineY + bodyLineH * 0.75f, bodyFont,
                     b.checked ? Rgba{1.f, 1.f, 1.f, 0.60f} : Rgba{1.f, 1.f, 1.f, 0.92f});
                lineY += bodyLineH;
            }
            break;
        }
        case MdBlock::Bullet: {
            SkPaint bulletP;
            bulletP.setColor(SkColorSetARGB(180, 255, 255, 255));
            bulletP.setAntiAlias(true);
            canvas->drawCircle(docContentRect_.fLeft + 8.0f, blockY + bodyLineH * 0.5f, 2.5f, bulletP);

            float lineY = blockY;
            for (const auto &wl : b.lines) {
                text(ui, wl, docContentRect_.fLeft + 22.0f, lineY + bodyLineH * 0.75f, bodyFont, Rgba{1.f, 1.f, 1.f, 0.92f});
                lineY += bodyLineH;
            }
            break;
        }
        case MdBlock::Numbered: {
            text(ui, b.extra, docContentRect_.fLeft + 22.0f, blockY + bodyLineH * 0.75f, type::labelSmall.tnum(), Rgba{1.f, 1.f, 1.f, 0.55f}, Align::Right);
            float lineY = blockY;
            for (const auto &wl : b.lines) {
                text(ui, wl, docContentRect_.fLeft + 28.0f, lineY + bodyLineH * 0.75f, bodyFont, Rgba{1.f, 1.f, 1.f, 0.92f});
                lineY += bodyLineH;
            }
            break;
        }
        case MdBlock::Paragraph: {
            float lineY = blockY;
            for (const auto &wl : b.lines) {
                text(ui, wl, docContentRect_.fLeft, lineY + bodyLineH * 0.75f, bodyFont, Rgba{1.f, 1.f, 1.f, 0.92f});
                lineY += bodyLineH;
            }
            break;
        }
        }
    }

    canvas->restore();

    if (docMaxScrollY_ > 0.0f && docMdTotalH_ > 0.0f) {
        float trackH = docContentRect_.height();
        float thumbH = std::max(28.0f, trackH * (trackH / docMdTotalH_));
        float thumbY = docContentRect_.fTop + (docScrollY_ / docMaxScrollY_) * (trackH - thumbH);
        SkRect thumbRect = SkRect::MakeXYWH(cardRect.fRight - 6.0f, thumbY, 3.0f, thumbH);
        SkPaint thumbPaint;
        thumbPaint.setAntiAlias(true);
        thumbPaint.setColor(SkColorSetARGB(80, 255, 255, 255));
        canvas->drawRoundRect(thumbRect, 1.5f, 1.5f, thumbPaint);
    }
}

void MediaViewer::step(int dir) {
    if (navList_.empty()) return;
    int nextIdx = navIndex_ + dir;
    if (nextIdx >= 0 && nextIdx < int(navList_.size())) {
        navIndex_ = nextIdx;
        currentPath_ = navList_[size_t(navIndex_)];
        loadCurrentFile();
    }
}

std::vector<media::Track> MediaViewer::subTracks() const {
    std::vector<media::Track> out;
    if (!probe_) return out;
    std::lock_guard lk(probe_->mu);
    if (!probe_->done || probe_->path != currentPath_) return out;
    for (const auto &t : probe_->v.subs)
        if (t.file.find(':') == std::string::npos) out.push_back(t);  // a file with ':' isn't loaded (sub-files)
    return out;
}

std::vector<media::Track> MediaViewer::audioTracks() const {
    if (!probe_) return {};
    std::lock_guard lk(probe_->mu);
    if (!probe_->done || probe_->path != currentPath_) return {};
    return probe_->v.audio;
}

namespace {
std::string viewerTrackName(const media::Track &t, const char *noun) {
    std::string n = media::languageName(t.lang);
    if (!t.title.empty() && t.title != n) n = n.empty() ? t.title : n + " · " + t.title;
    if (n.empty() && !t.file.empty()) n = std::filesystem::path(t.file).filename().string();
    if (n.empty()) n = std::string(noun) + " " + std::to_string(t.id);
    if (!t.file.empty() && n.find('.') == std::string::npos) {
        const std::string ext = std::filesystem::path(t.file).extension().string();
        if (!ext.empty()) n += " (" + ext.substr(1) + ")";
    }
    if (t.channels > 0 && t.file.empty()) n += " · " + media::channelsText(t.channels);
    return n;
}
}  // namespace

bool MediaViewer::pointerHidden() const {
    return open_ && fullscreen_ && kind_ == "video" && player_ && !player_->state().paused && !chromeVisible_;
}

void MediaViewer::stepVideo(int dir) {
    for (int i = navIndex_ + dir; i >= 0 && i < int(navList_.size()); i += dir) {
        if (detectViewerKind(navList_[size_t(i)]) != "video") continue;
        navIndex_ = i;
        currentPath_ = navList_[size_t(i)];
        loadCurrentFile();
        return;
    }
    // No other video that way: the start (left) or stay put (right)
    if (dir < 0 && player_) player_->seek(0, true);
}

void MediaViewer::firstFile(bool last) {
    if (navList_.empty()) return;
    navIndex_ = last ? int(navList_.size() - 1) : 0;
    currentPath_ = navList_[size_t(navIndex_)];
    loadCurrentFile();
}

void MediaViewer::syncFullscreen(bool fs) {
    // The gallery is full screen only: once it had full screen, losing it (from outside too) ends it
    const bool lost = gallery_ && open_ && galleryFsSeen_ && !fs;
    if (fs) galleryFsSeen_ = true;
    fullscreen_ = fs;
    if (lost) close();
}

void MediaViewer::toggleFullscreen() {
    if (gallery_ && open_ && fullscreen_) {  // leaving the gallery's full screen leaves the gallery
        close();
        return;
    }
    fullscreen_ = !fullscreen_;
    if (onFullscreenToggle_) onFullscreenToggle_(fullscreen_);
    wakeChrome();
}

void MediaViewer::trashCurrent() {
    if (currentPath_.empty()) return;
    std::string toTrash = currentPath_;
    int nextIdx = (navIndex_ + 1 < int(navList_.size())) ? navIndex_ : navIndex_ - 1;

    if (trashFn_) trashFn_(toTrash);

    navList_.erase(std::remove(navList_.begin(), navList_.end(), toTrash), navList_.end());
    playlist_.erase(std::remove(playlist_.begin(), playlist_.end(), toTrash), playlist_.end());

    if (navList_.empty()) {
        close();
        return;
    }

    if (nextIdx >= int(navList_.size())) nextIdx = int(navList_.size()) - 1;
    if (nextIdx < 0) nextIdx = 0;

    navIndex_ = nextIdx;
    currentPath_ = navList_[size_t(navIndex_)];
    loadCurrentFile();
}

void MediaViewer::startOcrAsync() {
    if (!loadedImage_ || ocrSelectionRect_.isEmpty()) return;
    if (ocrThread_.joinable()) ocrThread_.join();

    ocrInProgress_ = true;
    ocrPanelOpen_ = true;
    ocrRecognizedText_ = "Recognizing text…";
    ocrCopied_ = false;

    // Crop selection from loadedImage_ taking into account zoom (scale_), pan, rotation, and window bounds
    const float selW = ocrSelectionRect_.width();
    const float selH = ocrSelectionRect_.height();
    if (selW < 5.0f || selH < 5.0f || winW_ <= 0 || winH_ <= 0) return;

    const float imgW = float(loadedImage_->width());
    const float imgH = float(loadedImage_->height());

    // Use full native resolution of image, or screen resolution if zoomed in,
    // ensuring Tesseract always receives crisp, high-DPI text:
    const float scaleFactor = (scale_ > 0.001f) ? std::max(1.0f, 1.0f / scale_) : 1.0f;
    const int outW = std::clamp(int(std::round(selW * scaleFactor)), 16, 4096);
    const int outH = std::clamp(int(std::round(selH * scaleFactor)), 16, 4096);

    SkBitmap bm;
    if (!bm.tryAllocN32Pixels(outW, outH)) {
        ocrRecognizedText_ = "Could not allocate image buffer for OCR.";
        ocrInProgress_ = false;
        return;
    }

    SkCanvas canvas(bm);
    canvas.clear(SK_ColorWHITE);

    // Map screen window coordinates to bitmap coordinates
    canvas.scale(float(outW) / selW, float(outH) / selH);
    canvas.translate(-ocrSelectionRect_.fLeft, -ocrSelectionRect_.fTop);

    // Apply the exact transform used on screen during paint (including PDF centering offset)
    float stageCx = float(winW_) / 2.0f;
    if (kind_ == "pdf" && pdfTocOpen_ && !pdfToc_.empty()) {
        const float tocW = std::clamp(float(winW_) * 0.28f, 320.0f, 440.0f);
        stageCx += (tocW + 28.0f) / 2.0f;
    }
    canvas.translate(stageCx + panX_, float(winH_) / 2.0f + panY_);
    canvas.rotate(float(turns_ * 90));
    canvas.scale(scale_, scale_);

    SkRect dst = SkRect::MakeXYWH(-imgW / 2.0f, -imgH / 2.0f, imgW, imgH);
    SkPaint p;
    p.setAntiAlias(true);
    canvas.drawImageRect(loadedImage_, dst, SkSamplingOptions(SkFilterMode::kLinear), &p);

    // The tesseract program, as the shell's screenshot OCR runs it: optional (a machine without it
    // says so), any version, and a crash in it can't take files-neo down. The PNG goes in on stdin.
    ocrThread_ = std::thread([this, bm = std::move(bm)]() mutable {
        SkPixmap pm;
        sk_sp<SkData> png = bm.peekPixels(&pm) ? SkPngEncoder::Encode(pm, {}) : nullptr;
        if (!png) {
            ocrRecognizedText_ = "Could not prepare the image for OCR.";
            ocrInProgress_ = false;
            if (wakeFn_) wakeFn_();
            return;
        }
        const std::string in(static_cast<const char *>(png->data()), png->size());
        std::string result, err;
        const int status = runWait({"tesseract", "stdin", "stdout", "-l", "eng"}, &result, &in, &err);
        if (status != 0) {
            if (status == 127) {
                result = "Tesseract is not installed (tesseract, tesseract-langpack-eng).";
            } else {
                const std::string first = err.substr(0, err.find('\n'));
                result = "OCR failed" + (first.empty() ? std::string(".") : ": " + first);
            }
            ocrRecognizedText_ = std::move(result);
            ocrInProgress_ = false;
            if (wakeFn_) wakeFn_();
            return;
        }

        while (!result.empty() && (result.back() == '\n' || result.back() == '\r' || result.back() == ' '))
            result.pop_back();

        if (result.empty()) result = "No text found in the selection.";
        ocrRecognizedText_ = std::move(result);
        ocrInProgress_ = false;
        if (wakeFn_) wakeFn_();
    });
}

bool MediaViewer::key(uint32_t sym, uint32_t mods, const std::string &utf8) {
    if (!open_) return false;
    wakeChrome();

    if (isDocument(kind_)) {
        if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_c || sym == XKB_KEY_C)) {
            std::string toCopy = docTextArea_.hasSelection() ? docTextArea_.selected() : docContent_;
            if (!toCopy.empty()) {
                copyToClipboard(toCopy);
                docCopiedToast_ = true;
                docCopiedToastMs_ = monoMs();
                if (wakeFn_) wakeFn_();
            }
            return true;
        }
        if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_a || sym == XKB_KEY_A)) {
            if (!docMdFormatted_ || kind_ == "text") {
                docTextArea_.select(0, docContent_.size());
                if (wakeFn_) wakeFn_();
            }
            return true;
        }
        if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_m || sym == XKB_KEY_M) && kind_ == "markdown") {
            docMdFormatted_ = !docMdFormatted_;
            if (wakeFn_) wakeFn_();
            return true;
        }
    }

    switch (sym) {
    case XKB_KEY_Left:
        if (kind_ == "pdf") {
            if (pdfCurrentPage_ > 1) {
                setPdfPage(pdfCurrentPage_ - 1);
            } else {
                stepPdfFile(-1);
            }
            return true;
        } else if (isDocument(kind_)) {
            stepDocFile(-1);
            return true;
        } else if (kind_ == "video" && player_) {
            // Within 3 s of the start: the previous video; within 10 s: the start again; else back 10 s
            const double pos = player_->state().position;
            if (pos <= 3.0) stepVideo(-1);
            else if (pos <= 10.0) player_->seek(0, true);
            else player_->seek(-10.0, false);
            wakeChrome();
            return true;
        }
        step(-1);
        return true;
    case XKB_KEY_Right:
        if (kind_ == "pdf") {
            if (pdfCurrentPage_ < pdfPageCount_) {
                setPdfPage(pdfCurrentPage_ + 1);
            } else {
                stepPdfFile(1);
            }
            return true;
        } else if (isDocument(kind_)) {
            stepDocFile(1);
            return true;
        } else if (kind_ == "video" && player_) {
            // Within 10 s of the end: the next video; else on 10 s
            const auto &st = player_->state();
            if (st.duration > 0.0 && st.position >= st.duration - 10.0) stepVideo(1);
            else player_->seek(10.0, false);
            wakeChrome();
            return true;
        }
        step(1);
        return true;
    case XKB_KEY_Up:
    case XKB_KEY_Page_Up:
        if (kind_ == "pdf") {
            setPdfPage(pdfCurrentPage_ - 1);
            return true;
        } else if (isDocument(kind_)) {
            float scrollDelta = (sym == XKB_KEY_Page_Up) ? (docContentRect_.height() * 0.8f) : (docFontSize_ * 2.5f);
            if (kind_ == "markdown" && docMdFormatted_) {
                docScrollY_ = std::clamp(docScrollY_ - scrollDelta, 0.0f, docMaxScrollY_);
            } else {
                docTextArea_.scrollBy(-scrollDelta);
            }
            if (wakeFn_) wakeFn_();
            return true;
        }
        break;
    case XKB_KEY_Down:
    case XKB_KEY_Page_Down:
        if (kind_ == "pdf") {
            setPdfPage(pdfCurrentPage_ + 1);
            return true;
        } else if (isDocument(kind_)) {
            float scrollDelta = (sym == XKB_KEY_Page_Down) ? (docContentRect_.height() * 0.8f) : (docFontSize_ * 2.5f);
            if (kind_ == "markdown" && docMdFormatted_) {
                docScrollY_ = std::clamp(docScrollY_ + scrollDelta, 0.0f, docMaxScrollY_);
            } else {
                docTextArea_.scrollBy(scrollDelta);
            }
            if (wakeFn_) wakeFn_();
            return true;
        }
        break;
    case XKB_KEY_bracketleft:
        if (kind_ == "pdf") {
            stepPdfFile(-1);
            return true;
        } else if (isDocument(kind_)) {
            stepDocFile(-1);
            return true;
        }
        break;
    case XKB_KEY_bracketright:
        if (kind_ == "pdf") {
            stepPdfFile(1);
            return true;
        } else if (isDocument(kind_)) {
            stepDocFile(1);
            return true;
        }
        break;
    case XKB_KEY_Home:
        if (kind_ == "pdf") {
            setPdfPage(1);
            return true;
        } else if (isDocument(kind_)) {
            if (kind_ == "markdown" && docMdFormatted_) {
                docScrollY_ = 0.0f;
            } else {
                docTextArea_.scrollBy(-9999999.0f);
            }
            if (wakeFn_) wakeFn_();
            return true;
        }
        firstFile(false);
        return true;
    case XKB_KEY_End:
        if (kind_ == "pdf") {
            setPdfPage(pdfPageCount_);
            return true;
        } else if (isDocument(kind_)) {
            if (kind_ == "markdown" && docMdFormatted_) {
                docScrollY_ = docMaxScrollY_;
            } else {
                docTextArea_.scrollBy(9999999.0f);
            }
            if (wakeFn_) wakeFn_();
            return true;
        }
        firstFile(true);
        return true;
    case XKB_KEY_Escape:
        if (speedMenuOpen_ || trackMenu_) {
            speedMenuOpen_ = false;
            trackMenu_ = 0;
            if (wakeFn_) wakeFn_();
            return true;
        }
        if (ocrSelecting_ || ocrPanelOpen_) {
            ocrSelecting_ = false;
            ocrPanelOpen_ = false;
            ocrSelectionRect_.setEmpty();
            return true;
        }
        if (pdfTocOpen_) {
            pdfTocOpen_ = false;
            return true;
        }
        if (fullscreen_) {
            toggleFullscreen();
            return true;
        }
        close();
        return true;
    case XKB_KEY_space:
        if (kind_ == "video" || kind_ == "audio") {
            if (player_) player_->setPaused(!player_->state().paused);
        } else if (kind_ == "pdf") {
            if (pdfCurrentPage_ < pdfPageCount_) {
                setPdfPage(pdfCurrentPage_ + 1);
            } else {
                close();
            }
        } else if (isDocument(kind_)) {
            float scrollDelta = docContentRect_.height() * 0.8f;
            if (kind_ == "markdown" && docMdFormatted_) {
                docScrollY_ = std::clamp(docScrollY_ + scrollDelta, 0.0f, docMaxScrollY_);
            } else {
                docTextArea_.scrollBy(scrollDelta);
            }
            if (wakeFn_) wakeFn_();
            return true;
        } else {
            close();
        }
        return true;
    case XKB_KEY_plus:
    case XKB_KEY_equal:
        if (isDocument(kind_)) {
            docFontSize_ = std::clamp(docFontSize_ + 1.0f, 10.0f, 28.0f);
            if (wakeFn_) wakeFn_();
            return true;
        }
        scale_ = std::clamp(scale_ * 1.25f, 0.05f, 8.0f);
        fitted_ = (std::abs(scale_ - fitScale_) < 0.01f);
        return true;
    case XKB_KEY_minus:
        if (isDocument(kind_)) {
            docFontSize_ = std::clamp(docFontSize_ - 1.0f, 10.0f, 28.0f);
            if (wakeFn_) wakeFn_();
            return true;
        }
        scale_ = std::clamp(scale_ / 1.25f, 0.05f, 8.0f);
        fitted_ = (std::abs(scale_ - fitScale_) < 0.01f);
        return true;
    case XKB_KEY_0:
        if (isDocument(kind_)) {
            docFontSize_ = 14.0f;
            if (wakeFn_) wakeFn_();
            return true;
        }
        if (fitted_) {
            scale_ = 1.0f;
            fitted_ = false;
        } else {
            scale_ = fitScale_;
            fitted_ = true;
            panX_ = panY_ = 0.0f;
        }
        return true;
    case XKB_KEY_r:
    case XKB_KEY_R:
        turns_ = (turns_ + 1) % 4;
        panX_ = panY_ = 0.0f;
        return true;
    case XKB_KEY_t:
    case XKB_KEY_T:
        if (kind_ == "image" || kind_ == "pdf") {
            ocrSelecting_ = !ocrSelecting_;
            if (!ocrSelecting_) ocrSelectionRect_.setEmpty();
        }
        return true;
    case XKB_KEY_j:
    case XKB_KEY_J:
        if (player_) player_->seek(-10.0, false);
        return true;
    case XKB_KEY_l:
    case XKB_KEY_L:
        if (player_) player_->seek(10.0, false);
        return true;
    case XKB_KEY_f:
    case XKB_KEY_F:
    case XKB_KEY_F11:
        toggleFullscreen();
        return true;
    case XKB_KEY_Delete:
        trashCurrent();
        return true;
    }
    return true; // consume all keys while viewer is open
}

void MediaViewer::clampPan() {
    if (!loadedImage_ || winW_ <= 0 || winH_ <= 0) {
        panX_ = panY_ = 0.0f;
        return;
    }
    const float imgW = float(loadedImage_->width());
    const float imgH = float(loadedImage_->height());
    const bool sideways = (turns_ % 2 == 1);
    const float curW = (sideways ? imgH : imgW) * scale_;
    const float curH = (sideways ? imgW : imgH) * scale_;

    float availW = float(winW_);
    if (kind_ == "pdf" && pdfTocOpen_ && !pdfToc_.empty()) {
        const float tocW = std::clamp(float(winW_) * 0.28f, 320.0f, 440.0f);
        availW -= (tocW + 28.0f);
    }

    const float maxPanX = std::max(0.0f, (curW - availW) / 2.0f);
    const float maxPanY = std::max(0.0f, (curH - float(winH_)) / 2.0f);

    panX_ = std::clamp(panX_, -maxPanX, maxPanX);
    panY_ = std::clamp(panY_, -maxPanY, maxPanY);
}

bool MediaViewer::pointerMove(double x, double y) {
    if (!open_) return false;
    const double dx = std::abs(x - lastPx_);
    const double dy = std::abs(y - lastPy_);
    if (dx + dy > 2.0) {
        lastPx_ = x;
        lastPy_ = y;
        wakeChrome();
    }
    px_ = x;
    py_ = y;

    if (draggingImage_) {
        panX_ = dragStartPanX_ + float(x - dragStartX_);
        panY_ = dragStartPanY_ + float(y - dragStartY_);
        clampPan();
        return true;
    }

    if (ocrDragging_) {
        float minX = float(std::min(dragStartX_, x));
        float minY = float(std::min(dragStartY_, y));
        float maxX = float(std::max(dragStartX_, x));
        float maxY = float(std::max(dragStartY_, y));
        ocrSelectionRect_.setLTRB(minX, minY, maxX, maxY);
        return true;
    }

    if (docDragging_ && isDocument(kind_) && (!docMdFormatted_ || kind_ == "text") && lastUi_) {
        docTextArea_.drag(*lastUi_, float(x - docContentRect_.fLeft), float(y - docContentRect_.fTop));
        if (wakeFn_) wakeFn_();
        return true;
    }

    return true;
}

bool MediaViewer::handleUiEvent(const kit::Event &e) {
    if (!open_ || !e) return false;
    wakeChrome();

    if (e.is("viewer/transport/seek")) {
        if (player_ && player_->state().duration > 0.0) {
            double targetPos = double(e.ratio()) * player_->state().duration;
            if (e.kind == kit::Event::Drag || e.kind == kit::Event::Press) {
                seeking_ = true;
                player_->seek(targetPos, true);
            } else if (e.kind == kit::Event::Release || e.kind == kit::Event::Click) {
                seeking_ = false;
                player_->seek(targetPos, true);
            }
        }
        return true;
    }

    if (e.kind != kit::Event::Click) return false;

    if (e.is("viewer/tb/back")) {
        close();
        return true;
    }
    if (e.is("viewer/tb/prev_pdf")) {
        stepPdfFile(-1);
        return true;
    }
    if (e.is("viewer/tb/next_pdf")) {
        stepPdfFile(1);
        return true;
    }
    if (e.is("viewer/tb/prev_doc")) {
        stepDocFile(-1);
        return true;
    }
    if (e.is("viewer/tb/next_doc")) {
        stepDocFile(1);
        return true;
    }
    if (e.is("viewer/tb/md_view_mode")) {
        docMdFormatted_ = !docMdFormatted_;
        return true;
    }
    if (e.is("viewer/tb/doc_zoom_out")) {
        docFontSize_ = std::clamp(docFontSize_ - 1.0f, 10.0f, 28.0f);
        return true;
    }
    if (e.is("viewer/tb/doc_zoom_in")) {
        docFontSize_ = std::clamp(docFontSize_ + 1.0f, 10.0f, 28.0f);
        return true;
    }
    if (e.is("viewer/tb/doc_zoom_reset")) {
        docFontSize_ = 14.0f;
        return true;
    }
    if (e.is("viewer/tb/doc_copy")) {
        std::string toCopy = docTextArea_.hasSelection() ? docTextArea_.selected() : docContent_;
        if (!toCopy.empty()) {
            copyToClipboard(toCopy);
            docCopiedToast_ = true;
            docCopiedToastMs_ = monoMs();
        }
        return true;
    }
    if (e.is("viewer/tb/page_prev")) {
        setPdfPage(pdfCurrentPage_ - 1);
        return true;
    }
    if (e.is("viewer/tb/page_next")) {
        setPdfPage(pdfCurrentPage_ + 1);
        return true;
    }
    if (e.is("viewer/tb/contents")) {
        pdfTocOpen_ = !pdfTocOpen_;
        return true;
    }
    if (e.is("viewer/toc/close")) {
        pdfTocOpen_ = false;
        return true;
    }
    if (e.id.rfind("viewer/toc/i", 0) == 0) {
        try {
            size_t idx = std::stoul(e.id.substr(12));
            if (idx < pdfToc_.size()) {
                setPdfPage(pdfToc_[idx].page);
            }
        } catch (...) {}
        return true;
    }
    if (e.is("viewer/transport/back10")) {
        if (player_) player_->seek(-10.0, false);
        if (wakeFn_) wakeFn_();
        return true;
    }
    if (e.is("viewer/transport/fwd10")) {
        if (player_) player_->seek(10.0, false);
        if (wakeFn_) wakeFn_();
        return true;
    }
    if (e.is("viewer/transport/pip")) {
        openInPip();
        return true;
    }
    if (e.is("viewer/tb/fill") || e.is("viewer/transport/fill")) {
        videoFill_ = !videoFill_;
        if (wakeFn_) wakeFn_();
        return true;
    }
    if (e.is("viewer/tb/subs")) {
        if (subTracks().size() > 1 || sideSubs_ > 1) {
            trackMenu_ = trackMenu_ == 1 ? 0 : 1;
            speedMenuOpen_ = false;
        } else {
            subsOn_ = !subsOn_;
            subSid_ = subsOn_ ? "auto" : "no";
            if (player_) player_->setSubtitle(subSid_);
        }
        if (wakeFn_) wakeFn_();
        return true;
    }
    if (e.is("viewer/tb/audio")) {
        trackMenu_ = trackMenu_ == 2 ? 0 : 2;
        speedMenuOpen_ = false;
        if (wakeFn_) wakeFn_();
        return true;
    }
    if (e.id.rfind("viewer/sid/", 0) == 0) {
        subSid_ = e.id.substr(11);
        subsOn_ = subSid_ != "no";
        if (player_) player_->setSubtitle(subSid_);
        trackMenu_ = 0;
        if (wakeFn_) wakeFn_();
        return true;
    }
    if (e.id.rfind("viewer/aid/", 0) == 0) {
        aid_ = std::atoi(e.id.c_str() + 11);
        if (player_) player_->setProperty("aid", std::to_string(aid_));
        trackMenu_ = 0;
        if (wakeFn_) wakeFn_();
        return true;
    }
    if (e.is("viewer/transport/speed")) {
        speedMenuOpen_ = !speedMenuOpen_;
        trackMenu_ = 0;
        if (wakeFn_) wakeFn_();
        return true;
    }
    if (e.id.rfind("viewer/speed/", 0) == 0) {
        videoSpeed_ = std::clamp(std::atof(e.id.c_str() + 13), 0.25, 4.0);
        if (player_) player_->setSpeed(videoSpeed_);
        speedMenuOpen_ = false;
        if (wakeFn_) wakeFn_();
        return true;
    }
    if (e.is("viewer/tb/fs") || e.is("viewer/transport/fs")) {
        toggleFullscreen();
        return true;
    }
    if (e.is("viewer/tb/zoom_out")) {
        scale_ = std::clamp(scale_ / 1.25f, 0.05f, 8.0f);
        fitted_ = false;
        clampPan();
        return true;
    }
    if (e.is("viewer/tb/zoom_in")) {
        scale_ = std::clamp(scale_ * 1.25f, 0.05f, 8.0f);
        fitted_ = false;
        clampPan();
        return true;
    }
    if (e.is("viewer/tb/zoom_reset")) {
        scale_ = fitScale_;
        fitted_ = true;
        panX_ = panY_ = 0.0f;
        return true;
    }
    if (e.is("viewer/tb/rotate")) {
        turns_ = (turns_ + 1) % 4;
        panX_ = panY_ = 0.0f;
        clampPan();
        return true;
    }
    if (e.is("viewer/tb/ocr")) {
        ocrSelecting_ = !ocrSelecting_;
        if (!ocrSelecting_) ocrSelectionRect_.setEmpty();
        return true;
    }
    if (e.is("viewer/edge/prev")) {
        step(-1);
        return true;
    }
    if (e.is("viewer/edge/next")) {
        step(1);
        return true;
    }
    if (e.is("viewer/transport/play")) {
        if (player_) player_->setPaused(!player_->state().paused);
        return true;
    }
    if (e.is("viewer/transport/vol")) {
        audioOutputMuted_ = !audioOutputMuted_;
        if (player_) player_->setVolume(audioOutputMuted_ ? 0.0f : volume_ * 100.0f);
        return true;
    }
    if (e.is("viewer/ocr/copy")) {
        copyToClipboard(ocrRecognizedText_);
        ocrCopied_ = true;
        return true;
    }
    if (e.is("viewer/ocr/close")) {
        ocrPanelOpen_ = false;
        ocrSelecting_ = false;
        ocrSelectionRect_.setEmpty();
        return true;
    }

    return false;
}

bool MediaViewer::button(uint32_t b, bool down, uint32_t serial) {
    if (!open_) return false;
    wakeChrome();

    // A press outside the speed menu (and its pill) only closes it
    if (trackMenu_ && down && !trackMenuBox_.contains(float(px_), float(py_)) && !trackBtnBox_.contains(float(px_), float(py_))) {
        trackMenu_ = 0;
        if (wakeFn_) wakeFn_();
        return true;
    }
    if (speedMenuOpen_ && down && !speedMenuBox_.contains(float(px_), float(py_)) && !speedPillBox_.contains(float(px_), float(py_))) {
        speedMenuOpen_ = false;
        if (wakeFn_) wakeFn_();
        return true;
    }

    if (b == 0x110) { // BTN_LEFT
        if (down) {
            // INTENTIONAL DESIGN / UX CONTRACT:
            // Double-click gesture:
            // - When image is fitted, zooms to 100% scale (or 200% if already 1:1) centered at cursor.
            // - When zoomed, double-clicking again returns to window fit (centered).
            // - On video, double-clicking toggles fullscreen.
            const uint64_t now = monoMs();
            const double clickDist = std::hypot(px_ - lastClickPx_, py_ - lastClickPy_);
            const bool isDoubleClick = (now - lastClickMs_ < 400 && clickDist < 25.0);

            if (isDoubleClick) {
                lastClickMs_ = 0;
                draggingImage_ = false;
                if ((kind_ == "image" || kind_ == "pdf") && loadedImage_) {
                    if (fitted_ || std::abs(scale_ - fitScale_) < 0.01f) {
                        float targetScale = (std::abs(fitScale_ - 1.0f) < 0.02f) ? 2.0f : 1.0f;
                        zoomAt(float(px_), float(py_), targetScale);
                        clampPan();
                        fitted_ = false;
                    } else {
                        scale_ = fitScale_;
                        panX_ = panY_ = 0.0f;
                        fitted_ = true;
                    }
                    if (wakeFn_) wakeFn_();
                    return true;
                } else if (kind_ == "video") {
                    toggleFullscreen();
                    return true;
                }
            } else {
                lastClickMs_ = now;
                lastClickPx_ = px_;
                lastClickPy_ = py_;
            }

            const float tocW = std::clamp(float(winW_) * 0.28f, 320.0f, 440.0f);
            const bool insideToc = (kind_ == "pdf" && pdfTocOpen_ && !pdfToc_.empty() && px_ <= (tocW + 24.0f));

            if (!insideToc) {
                if (isDocument(kind_) && docCardRect_.contains(float(px_), float(py_))) {
                    if ((!docMdFormatted_ || kind_ == "text") && lastUi_) {
                        docDragging_ = true;
                        docTextArea_.press(*lastUi_, float(px_ - docContentRect_.fLeft), float(py_ - docContentRect_.fTop), false, isDoubleClick ? 2 : 1);
                        if (wakeFn_) wakeFn_();
                        return true;
                    }
                }

                // OCR selection drag start
                if (ocrSelecting_ && (kind_ == "image" || kind_ == "pdf")) {
                    ocrDragging_ = true;
                    dragStartX_ = px_;
                    dragStartY_ = py_;
                    ocrSelectionRect_.setLTRB(float(px_), float(py_), float(px_), float(py_));
                    return true;
                }

                // Image/PDF panning: only start if image is larger than the available bounds
                if ((kind_ == "image" || kind_ == "pdf") && loadedImage_) {
                    const float imgW = float(loadedImage_->width());
                    const float imgH = float(loadedImage_->height());
                    const bool sideways = (turns_ % 2 == 1);
                    const float curW = (sideways ? imgH : imgW) * scale_;
                    const float curH = (sideways ? imgW : imgH) * scale_;
                    float availW = float(winW_);
                    if (kind_ == "pdf" && pdfTocOpen_ && !pdfToc_.empty()) {
                        availW -= (tocW + 28.0f);
                    }
                    if (curW > availW || curH > float(winH_)) {
                        draggingImage_ = true;
                        dragStartX_ = px_;
                        dragStartY_ = py_;
                        dragStartPanX_ = panX_;
                        dragStartPanY_ = panY_;
                        return true;
                    }
                }
            }

            // Video/audio surface tap: toggle play if not on toolbar or transport
            if ((kind_ == "video" || kind_ == "audio") && py_ > (chromeVisible_ ? kit::kBarH : 0.0f) && py_ < float(winH_ - 90)) {
                if (player_) player_->setPaused(!player_->state().paused);
                return true;
            }
        } else { // mouse release
            if (draggingImage_) draggingImage_ = false;
            if (docDragging_) docDragging_ = false;
            if (ocrDragging_) {
                ocrDragging_ = false;
                if (ocrSelectionRect_.width() > 10 && ocrSelectionRect_.height() > 10) {
                    startOcrAsync();
                } else {
                    ocrSelectionRect_.setEmpty();
                }
                return true;
            }
        }
    }
    return true;
}

void MediaViewer::zoomAt(float x, float y, float newScale) {
    if (scale_ <= 0.0001f || winW_ <= 0 || winH_ <= 0) {
        scale_ = newScale;
        return;
    }
    float cx = float(winW_) / 2.0f;
    if (kind_ == "pdf" && pdfTocOpen_ && !pdfToc_.empty()) {
        const float tocW = std::clamp(float(winW_) * 0.28f, 320.0f, 440.0f);
        cx += (tocW + 28.0f) / 2.0f;
    }
    const float cy = float(winH_) / 2.0f;
    const float relX = x - cx - panX_;
    const float relY = y - cy - panY_;
    const float ratio = newScale / scale_;
    panX_ = x - cx - relX * ratio;
    panY_ = y - cy - relY * ratio;
    scale_ = newScale;
    fitted_ = (std::abs(scale_ - fitScale_) < 0.01f);
}

void MediaViewer::pinchBegin() {
    pinchBeginAt(px_, py_);
}

void MediaViewer::pinchBeginAt(double x, double y) {
    if (!open_ || (kind_ != "image" && kind_ != "pdf")) return;
    wakeChrome();
    pinchStartScale_ = scale_;
    pinchStartPanX_ = panX_;
    pinchStartPanY_ = panY_;
    pinchAnchorX_ = float(x);
    pinchAnchorY_ = float(y);
    float cx = float(winW_) / 2.0f;
    if (kind_ == "pdf" && pdfTocOpen_ && !pdfToc_.empty()) {
        const float tocW = std::clamp(float(winW_) * 0.28f, 320.0f, 440.0f);
        cx += (tocW + 28.0f) / 2.0f;
    }
    const float cy = float(winH_) / 2.0f;
    const float safeScale = std::max(0.0001f, scale_);
    pinchImgX_ = (pinchAnchorX_ - cx - panX_) / safeScale;
    pinchImgY_ = (pinchAnchorY_ - cy - panY_) / safeScale;
}

void MediaViewer::pinchUpdate(double scale, double dx, double dy) {
    pinchAnchorX_ += float(dx);
    pinchAnchorY_ += float(dy);
    pinchUpdateAt(pinchAnchorX_, pinchAnchorY_, scale);
}

void MediaViewer::pinchUpdateAt(double x, double y, double scale) {
    if (!open_ || (kind_ != "image" && kind_ != "pdf")) return;
    wakeChrome();
    const float minScale = std::min(fitScale_, 0.25f);
    const float targetScale = std::clamp(float(pinchStartScale_ * scale), std::max(0.05f, minScale), 8.0f);
    float cx = float(winW_) / 2.0f;
    if (kind_ == "pdf" && pdfTocOpen_ && !pdfToc_.empty()) {
        const float tocW = std::clamp(float(winW_) * 0.28f, 320.0f, 440.0f);
        cx += (tocW + 28.0f) / 2.0f;
    }
    const float cy = float(winH_) / 2.0f;
    scale_ = targetScale;
    panX_ = float(x) - cx - pinchImgX_ * scale_;
    panY_ = float(y) - cy - pinchImgY_ * scale_;
    clampPan();
    fitted_ = (std::abs(scale_ - fitScale_) < 0.01f);
    if (wakeFn_) wakeFn_();
}

void MediaViewer::pinchEnd(bool cancelled) {
    if (!open_ || (kind_ != "image" && kind_ != "pdf")) return;
    if (cancelled) {
        scale_ = pinchStartScale_;
        panX_ = pinchStartPanX_;
        panY_ = pinchStartPanY_;
        fitted_ = (std::abs(scale_ - fitScale_) < 0.01f);
    }
    if (wakeFn_) wakeFn_();
}

bool MediaViewer::scroll(double dx, double dy, int value120x, int value120y, uint32_t source, bool stop, bool ctrlHeld) {
    if (!open_) return false;
    wakeChrome();

    // The gallery: the wheel and a sideways scroll go to the previous or next one (a zoomed-in
    // picture still pans with the wheel; Ctrl still zooms)
    if (gallery_ && !ctrlHeld) {
        const bool sideways = value120x != 0 || std::abs(dx) > std::abs(dy);
        const bool zoomedIn = kind_ == "image" && loadedImage_ && !fitted_;
        if (sideways || !zoomedIn) {
            // A notch is a step; a touchpad's pixels add up to one (value120 > 0 is up/left, as dy < 0)
            const float d = sideways ? (value120x != 0 ? -float(value120x) / 120.f * 60.f : float(dx))
                                     : (value120y != 0 ? -float(value120y) / 120.f * 60.f : float(dy));
            stepAcc_ += d;
            if (stepAcc_ >= 60.f) { stepAcc_ = 0.f; step(1); }
            else if (stepAcc_ <= -60.f) { stepAcc_ = 0.f; step(-1); }
            if (stop) stepAcc_ = 0.f;
            if (wakeFn_) wakeFn_();
            return true;
        }
    }

    if ((kind_ == "image" || kind_ == "pdf") && loadedImage_) {
        if (ctrlHeld) {
            // Ctrl + Scroll: Zoom in / out centered around cursor
            float factor = (value120y > 0 || dy < 0) ? 1.12f : 0.88f;
            float newScale = std::clamp(scale_ * factor, 0.05f, 8.0f);
            zoomAt(float(px_), float(py_), newScale);
            clampPan();
            return true;
        } else {
            // If TOC drawer is open and cursor is inside it, scroll TOC list
            const float tocW = std::clamp(float(winW_) * 0.28f, 320.0f, 440.0f);
            if (kind_ == "pdf" && pdfTocOpen_ && !pdfToc_.empty() && px_ <= (tocW + 24.0f)) {
                const float listH = std::max(100.0f, float(winH_) - 160.0f);
                const float totalH = float(pdfToc_.size()) * 42.0f;
                const float maxScroll = std::max(0.0f, totalH - listH);
                pdfTocScrollY_ = std::clamp(pdfTocScrollY_ - float(dy), 0.0f, maxScroll);
                return true;
            }

            // Normal scroll: Pan image/page only if larger than window
            const float imgW = float(loadedImage_->width());
            const float imgH = float(loadedImage_->height());
            const bool sideways = (turns_ % 2 == 1);
            const float curW = (sideways ? imgH : imgW) * scale_;
            const float curH = (sideways ? imgW : imgH) * scale_;

            float availW = float(winW_);
            if (kind_ == "pdf" && pdfTocOpen_ && !pdfToc_.empty()) {
                availW -= (tocW + 28.0f);
            }

            bool canPanX = (curW > availW);
            bool canPanY = (curH > float(winH_));

            if (canPanX) {
                panX_ -= float(dx);
            }
            if (canPanY) {
                panY_ -= float(dy);
            }
            clampPan();
            fitted_ = (std::abs(scale_ - fitScale_) < 0.01f && panX_ == 0.0f && panY_ == 0.0f);

            // In PDF view, scrolling vertically when at page boundary flips to previous/next page
            if (kind_ == "pdf") {
                if (!canPanY || std::abs(panY_) >= (curH - float(winH_)) / 2.0f - 1.0f) {
                    pageScrollAcc_ += float(dy);
                    if (pageScrollAcc_ > 60.0f) {
                        pageScrollAcc_ = 0.0f;
                        setPdfPage(pdfCurrentPage_ + 1);
                    } else if (pageScrollAcc_ < -60.0f) {
                        pageScrollAcc_ = 0.0f;
                        setPdfPage(pdfCurrentPage_ - 1);
                    }
                }
            }
            return true;
        }
    } else if (isDocument(kind_)) {
        if (ctrlHeld) {
            float factor = (value120y > 0 || dy < 0) ? 1.0f : -1.0f;
            docFontSize_ = std::clamp(docFontSize_ + factor, 10.0f, 28.0f);
            if (wakeFn_) wakeFn_();
            return true;
        } else {
            if (kind_ == "markdown" && docMdFormatted_) {
                docScrollY_ = std::clamp(docScrollY_ + float(dy), 0.0f, docMaxScrollY_);
            } else {
                docTextArea_.scrollBy(float(dy));
            }
            if (wakeFn_) wakeFn_();
            return true;
        }
    } else if (kind_ == "video" || kind_ == "audio") {
        float step = (value120y > 0 || dy < 0) ? 0.05f : -0.05f;
        volume_ = std::clamp(volume_ + step, 0.0f, 1.0f);
        if (player_) player_->setVolume(volume_ * 100.0f);
        return true;
    }
    return true;
}

void MediaViewer::update() {
    pollAsync();
    if (mprisRunning_) {
        mpris_.processRequests();
    }

    if (player_ && (kind_ == "video" || kind_ == "audio")) {
        const auto d = player_->drain();
        if (d.redraw && wakeFn_) wakeFn_();
        if (d.ended || player_->state().ended) {
            // Auto advance playlist (not in the gallery: the wheel moves on there)
            if (!gallery_ && !playlist_.empty()) {
                int pIdx = -1;
                for (size_t i = 0; i < playlist_.size(); ++i) {
                    if (playlist_[i] == currentPath_) { pIdx = int(i); break; }
                }
                if (pIdx >= 0 && pIdx + 1 < int(playlist_.size())) {
                    open(playlist_[size_t(pIdx + 1)], {}, playlist_, true);
                }
            }
        }

        const auto &st = player_->state();
        if (mprisRunning_) {
            mpris_.updateState(!st.paused, st.position, volume_);
        }
    }
    syncInhibitors();

    // Auto-hide chrome after 2.5s of inactivity
    const uint64_t now = monoMs();
    bool shouldAutoHide = !speedMenuOpen_ && !trackMenu_ && (fullscreen_ || ((kind_ == "video" || kind_ == "audio") && player_ && !player_->state().paused));
    if (shouldAutoHide) {
        if (chromeVisible_ && now - lastPointerMoveMs_ > 2500) {
            chromeVisible_ = false;
            if (wakeFn_) wakeFn_();
        }
    } else {
        chromeVisible_ = true;
    }
}

// Hero transition: the picture grows from the file's tile in the folder view to the stage and
// shrinks back into it on close (the selection follows the viewed file). Kinds without a picture
// (text, pdf, audio) open and close at once.
void MediaViewer::paint(SkCanvas *canvas, kit::Ui &ui, const stillwater::ui::Theme &theme,
                        double scale, int winW, int winH, uint64_t nowMs,
                        stillwater::ui::Gpu &gpu) {
    pollAsync();
    if (!open_ && !exiting_) return;
    const bool heroKind = (kind_ == "image" || kind_ == "animated" || kind_ == "video");
    if (!heroKind) {
        heroT_ = 1.0f;
        if (!open_) { finishClose(); return; }
    } else {
        // Ui drops an ease nobody touched for a frame, so a reopen would start at its target: restart at 0.
        // The first frames are slow (lazy image decode and upload, the mpv render context), and the
        // animation clock must not run through them: hold at 0 until the content has drawn once.
        if (heroOpening_) {
            heroOpening_ = false;
            heroHold_ = true;
            heroHoldFrames_ = 0;
            heroHoldSince_ = monoMs();
        }
        if (heroHold_) {
            // An image waits, as its thumbnail in the tile, until the full picture has arrived and
            // drawn once (its upload is the slow part): then the zoom to the stage starts.
            const bool isImg = (kind_ == "image" || kind_ == "animated");
            const bool ready = heroHoldFrames_ >= 1;
            if (ready || monoMs() - heroHoldSince_ > (isImg ? 3000 : 1500)) {
                heroHold_ = false;
            } else {
                if (!isImg || loadedImage_) ++heroHoldFrames_;
                ui.snap("viewer/hero/t", 0.0f);
                if (wakeFn_) wakeFn_();
            }
            if (!heroHold_) ui.snap("viewer/hero/t", 0.0f);  // the clock starts now
        }
        heroT_ = ui.easeHero("viewer/hero/t", (open_ && !heroHold_) ? 1.0f : 0.0f);
        if (!open_ && heroT_ < 0.01f) { finishClose(); return; }
    }
    heroSrcValid_ = heroRectFn_ && heroRectFn_(currentPath_, heroSrc_);
    paintContent(canvas, ui, theme, scale, winW, winH, nowMs, gpu);
}

void MediaViewer::paintContent(SkCanvas *canvas, kit::Ui &ui, const stillwater::ui::Theme &theme,
                               double scale, int winW, int winH, uint64_t nowMs,
                               stillwater::ui::Gpu &gpu) {
    if (!open_ && !exiting_) return;
    winW_ = winW;
    winH_ = winH;
    lastUi_ = &ui;
    const auto &P = ui.pal();

    const float chromeT = ui.ease("viewer/chrome/t", chromeVisible_ ? 1.0f : 0.0f, "emphasized", true) *
                          std::clamp((heroT_ - 0.6f) / 0.4f, 0.0f, 1.0f);
    const float tocT = ui.ease("viewer/pdf/toc_t", (kind_ == "pdf" && pdfTocOpen_ && !pdfToc_.empty()) ? 1.0f : 0.0f, "emphasized", true);
    const float tocW = std::clamp(float(winW) * 0.28f, 320.0f, 440.0f);
    const float tocOpenOffset = (kind_ == "pdf") ? (tocW + 28.0f) * tocT : 0.0f;

    // 1. Background (extend bounds slightly past window edge to eliminate fractional DPI rounding gaps)
    SkPaint bgPaint;
    bgPaint.setColor(fullscreen_ ? SkColorSetARGB(uint8_t(255.0f * heroT_), 0, 0, 0) : SkColorSetARGB(uint8_t(245.0f * heroT_), 18, 18, 20));
    canvas->drawRect(SkRect::MakeLTRB(-4.0f, -4.0f, float(winW) + 4.0f, float(winH) + 4.0f), bgPaint);

    const SkRect stageRect = SkRect::MakeLTRB(-4.0f, -4.0f, float(winW) + 4.0f, float(winH) + 4.0f);

    // Hero rect: from the folder tile to `to` as heroT_ goes 0 -> 1
    auto heroRect = [&](const SkRect &to) {
        SkRect from = heroSrcValid_ ? heroSrc_.sk()
                                    : SkRect::MakeXYWH(to.centerX() - to.width() * 0.3f, to.centerY() - to.height() * 0.3f,
                                                       to.width() * 0.6f, to.height() * 0.6f);
        const float k = heroT_;
        return SkRect::MakeLTRB(from.fLeft + (to.fLeft - from.fLeft) * k, from.fTop + (to.fTop - from.fTop) * k,
                                from.fRight + (to.fRight - from.fRight) * k, from.fBottom + (to.fBottom - from.fBottom) * k);
    };
    const bool heroing = heroT_ < 0.999f;

    // While the file loads on a worker thread, its folder-view thumbnail stands in (and takes the hero
    // flight), with a spinner once it has landed.
    auto drawPlaceholder = [&]() {
        const bool vid = kind_ == "video";
        sk_sp<SkImage> th = placeholderThumb();
        SkRect target = stageRect;
        if (th && th->width() > 0 && th->height() > 0) {
            const float pad = (fullscreen_ || vid) ? 0.0f : 32.0f;
            const float aw = stageRect.width() - pad, ah = stageRect.height() - pad;
            const float s = std::min(aw / float(th->width()), ah / float(th->height()));
            const float w = float(th->width()) * (vid ? s : std::min(1.0f, s)), h = float(th->height()) * (vid ? s : std::min(1.0f, s));
            target = SkRect::MakeXYWH(stageRect.centerX() - w / 2.0f, stageRect.centerY() - h / 2.0f, w, h);
            const SkRect r = heroing ? heroRect(target) : target;
            canvas->save();
            canvas->clipRRect(SkRRect::MakeRectXY(r, 6.0f * (1.0f - heroT_), 6.0f * (1.0f - heroT_)), true);
            SkPaint hp;
            hp.setAntiAlias(true);
            canvas->drawImageRect(th, r, SkSamplingOptions(SkFilterMode::kLinear), &hp);
            canvas->restore();
        }
        if (open_ && (!heroing || (heroHold_ && monoMs() - heroHoldSince_ > 300))) {
            const float cx = stageRect.centerX(), cy = stageRect.centerY(), rad = 22.0f;
            SkPaint bgc;
            bgc.setAntiAlias(true);
            bgc.setColor(SkColorSetARGB(130, 0, 0, 0));
            canvas->drawCircle(cx, cy, rad + 10.0f, bgc);
            SkPaint arc;
            arc.setAntiAlias(true);
            arc.setStyle(SkPaint::kStroke_Style);
            arc.setStrokeWidth(3.0f);
            arc.setStrokeCap(SkPaint::kRound_Cap);
            arc.setColor(SkColorSetARGB(230, 255, 255, 255));
            const float a0 = float(nowMs % 1000) * 0.36f;
            canvas->drawArc(SkRect::MakeLTRB(cx - rad, cy - rad, cx + rad, cy + rad), a0, 100.0f, false, arc);
        }
        if (wakeFn_) wakeFn_();  // keep animating until the content arrives
    };

    // 2. Main Content (Image / Video / Audio / PDF)
    if (kind_ == "image" || kind_ == "animated" || kind_ == "pdf") {
        if (loadedImage_) {
            const float imgW = float(loadedImage_->width());
            const float imgH = float(loadedImage_->height());
            const bool sideways = (turns_ % 2 == 1);
            const float rotW = sideways ? imgH : imgW;
            const float rotH = sideways ? imgW : imgH;

            const float availW = stageRect.width() - (fullscreen_ ? 0.0f : (kind_ == "pdf" ? 48.0f : 32.0f)) - tocOpenOffset;
            const float availH = stageRect.height() - (fullscreen_ ? 0.0f : (kind_ == "pdf" ? 48.0f : 32.0f));

            fitScale_ = (rotW > 0 && rotH > 0) ? std::min({1.0f, availW / rotW, availH / rotH}) : 1.0f;
            if (fitted_) scale_ = fitScale_;

            const float pdfCenterX = stageRect.centerX() + (tocOpenOffset / 2.0f);
            const float drawCenterX = (kind_ == "pdf") ? pdfCenterX : stageRect.centerX();

            if (heroing && (kind_ == "image" || kind_ == "animated")) {
                const float fs = fitScale_ > 0 ? fitScale_ : 1.0f;
                const SkRect target = SkRect::MakeXYWH(stageRect.centerX() - imgW * fs / 2.0f, stageRect.centerY() - imgH * fs / 2.0f, imgW * fs, imgH * fs);
                const SkRect r = heroRect(target);
                canvas->save();
                canvas->clipRRect(SkRRect::MakeRectXY(r, 6.0f * (1.0f - heroT_), 6.0f * (1.0f - heroT_)), true);
                SkPaint hp;
                hp.setAntiAlias(true);
                canvas->drawImageRect(loadedImage_, r, SkSamplingOptions(SkFilterMode::kLinear), &hp);
                canvas->restore();
            } else {
            canvas->save();
            canvas->clipRect(stageRect);
            canvas->translate(drawCenterX + panX_, stageRect.centerY() + panY_);
            canvas->rotate(float(turns_ * 90));
            canvas->scale(scale_, scale_);

            SkRect dst = SkRect::MakeXYWH(-imgW / 2.0f, -imgH / 2.0f, imgW, imgH);
            SkPaint p;
            p.setAntiAlias(true);

            if (kind_ == "pdf") {
                // Drop shadow & subtle document border
                SkPaint shadowP;
                shadowP.setColor(SkColorSetARGB(70, 0, 0, 0));
                shadowP.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, 8.0f));
                canvas->drawRect(dst.makeOffset(0.0f, 4.0f), shadowP);

                canvas->drawImageRect(loadedImage_, dst, SkSamplingOptions(SkFilterMode::kLinear), &p);

                SkPaint borderP;
                borderP.setStyle(SkPaint::kStroke_Style);
                borderP.setStrokeWidth(1.0f / scale_);
                borderP.setColor(SkColorSetARGB(60, 255, 255, 255));
                canvas->drawRect(dst, borderP);
            } else {
                canvas->drawImageRect(loadedImage_, dst, SkSamplingOptions(SkFilterMode::kLinear), &p);
            }
            canvas->restore();
            }
        } else if (kind_ != "pdf") {
            if (contentLoading_) drawPlaceholder();
            else if (open_ && !heroing)  // a raw photo, HEIC...: say so rather than a black screen
                text(ui, "Files can't draw this picture; Open shows it in its app.", stageRect.centerX(), stageRect.centerY(),
                     type::titleMedium, Rgba{1.f, 1.f, 1.f, 0.75f}, Align::Center);
        } else if (kind_ == "pdf") {
            std::string msg = "Loading page " + std::to_string(pdfCurrentPage_) + "…";
            const float pdfCenterX = stageRect.centerX() + (tocOpenOffset / 2.0f);
            text(ui, msg, pdfCenterX, stageRect.centerY(), type::titleMedium, Rgba{1.f, 1.f, 1.f, 0.75f}, Align::Center);
        }
    } else if (kind_ == "video") {
        if (!(player_ && player_->hasFrame()) && contentLoading_) drawPlaceholder();
        if (player_ && player_->state().videoW > 0 && player_->state().videoH > 0) {
            const auto &st = player_->state();
            int vidW = st.videoW > 0 ? st.videoW : 1280;
            int vidH = st.videoH > 0 ? st.videoH : 720;

            GLint prevFbo = 0;
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
            GLint prevVp[4];
            glGetIntegerv(GL_VIEWPORT, prevVp);

            videoSurface_.resize(vidW, vidH);

            const auto tr0 = std::chrono::steady_clock::now();
            player_->render(videoSurface_.fbo(), vidW, vidH);
            if (std::getenv("MYSHELL_FILES_TRACE")) {
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tr0).count();
                if (ms > 20.0) std::fprintf(stderr, "[files-trace] player render %.0f ms\n", ms);
            }

            glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
            glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
            gpu.resetContext();

            if (player_->hasFrame() && videoSurface_.ready()) {
                sk_sp<SkImage> vidImg = gpu.borrow(videoSurface_.texture(), 0x8058, vidW, vidH);
                if (vidImg) {
                    float aspect = float(vidW) / float(vidH);
                    float stageAspect = stageRect.width() / stageRect.height();
                    SkRect dst = stageRect;
                    if (videoFill_ && !heroing) {
                        // Cover the stage, cropped (clipped below)
                        const float sc = std::max(stageRect.width() / float(vidW), stageRect.height() / float(vidH));
                        const float w = float(vidW) * sc, h = float(vidH) * sc;
                        dst = SkRect::MakeXYWH(stageRect.centerX() - w / 2.0f, stageRect.centerY() - h / 2.0f, w, h);
                    } else if (aspect > stageAspect) {
                        float h = stageRect.width() / aspect;
                        dst.fTop = stageRect.centerY() - h / 2.0f;
                        dst.fBottom = dst.fTop + h;
                    } else {
                        float w = stageRect.height() * aspect;
                        dst.fLeft = stageRect.centerX() - w / 2.0f;
                        dst.fRight = dst.fLeft + w;
                    }

                    SkPaint p;
                    p.setAntiAlias(true);
                    if (heroing) {
                        dst = heroRect(dst);
                        canvas->save();
                        canvas->clipRRect(SkRRect::MakeRectXY(dst, 6.0f * (1.0f - heroT_), 6.0f * (1.0f - heroT_)), true);
                        canvas->drawImageRect(vidImg, dst, SkSamplingOptions(SkFilterMode::kLinear), &p);
                        canvas->restore();
                    } else {
                        canvas->save();
                        canvas->clipRect(stageRect);
                        canvas->drawImageRect(vidImg, dst, SkSamplingOptions(SkFilterMode::kLinear), &p);
                        canvas->restore();
                    }
                }
            }
        }
    } else if (kind_ == "audio") {
        // Centered album art card
        float cardSize = std::min(float(winW), float(winH)) * 0.38f;
        cardSize = std::clamp(cardSize, 180.0f, 340.0f);
        SkRect cardRect = SkRect::MakeXYWH(stageRect.centerX() - cardSize / 2.0f,
                                           stageRect.centerY() - cardSize / 2.0f - 24.0f,
                                           cardSize, cardSize);

        SkRRect rcard = SkRRect::MakeRectXY(cardRect, 24.0f, 24.0f);
        SkPaint cardBg;
        cardBg.setAntiAlias(true);
        cardBg.setColor(SkColorSetARGB(180, 36, 36, 40));
        canvas->drawRRect(rcard, cardBg);

        // Thumbnail artwork
        bool needWake = false;
        auto thumbInfo = thumbCache_.get(currentPath_, "audio/mpeg", 0, 0, needWake);
        if (thumbInfo.image) {
            canvas->save();
            canvas->clipRRect(rcard, true);
            SkPaint p;
            p.setAntiAlias(true);
            canvas->drawImageRect(thumbInfo.image, cardRect, SkSamplingOptions(SkFilterMode::kLinear), &p);
            canvas->restore();
        } else {
            // Icon glyph fallback
            glyph(ui, "music_note", cardRect.centerX(), cardRect.centerY(), 72, P.colorOnSurfaceVariant);
        }

        // Title and artist
        std::string fname = std::filesystem::path(currentPath_).filename().string();
        const float titleY = midBaseline(ui, type::titleLarge, cardRect.fBottom + 20.0f, 32.0f);
        text(ui, fname, stageRect.centerX(), titleY, type::titleLarge, Rgba{1.f, 1.f, 1.f, 0.95f}, Align::Center);
    } else if (kind_ == "text" || kind_ == "markdown") {
        float cardW = std::clamp(float(winW) - (fullscreen_ ? 32.0f : 120.0f), 540.0f, 1140.0f);
        float cardTop = fullscreen_ ? 24.0f : (kit::kBarH + 16.0f);
        float cardBottom = float(winH) - (fullscreen_ ? 24.0f : 32.0f);
        docCardRect_ = SkRect::MakeXYWH((float(winW) - cardW) / 2.0f, cardTop, cardW, std::max(100.0f, cardBottom - cardTop));

        // Drop shadow
        SkPaint shadowP;
        shadowP.setColor(SkColorSetARGB(90, 0, 0, 0));
        shadowP.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, 16.0f));
        canvas->drawRoundRect(docCardRect_, 12.0f, 12.0f, shadowP);

        // Card sheet background
        SkRRect rcard = SkRRect::MakeRectXY(docCardRect_, 12.0f, 12.0f);
        SkPaint cardBg;
        cardBg.setColor(SkColorSetARGB(255, 23, 24, 27));
        cardBg.setAntiAlias(true);
        canvas->drawRRect(rcard, cardBg);

        SkPaint cardBorder;
        cardBorder.setStyle(SkPaint::kStroke_Style);
        cardBorder.setStrokeWidth(1.0f);
        cardBorder.setColor(SkColorSetARGB(40, 255, 255, 255));
        cardBorder.setAntiAlias(true);
        canvas->drawRRect(rcard, cardBorder);

        canvas->save();
        canvas->clipRRect(rcard, true);
        if (kind_ == "markdown" && docMdFormatted_) {
            renderMarkdown(canvas, ui, P, docCardRect_);
        } else {
            renderPlainText(canvas, ui, P, docCardRect_);
        }
        canvas->restore();
    }

    // 3. OCR Selection Overlay & Panel
    if (ocrSelecting_ && !ocrSelectionRect_.isEmpty()) {
        SkPaint selFill;
        selFill.setColor(SkColorSetARGB(50, 64, 150, 255));
        canvas->drawRect(ocrSelectionRect_, selFill);

        SkPaint selStroke;
        selStroke.setStyle(SkPaint::kStroke_Style);
        selStroke.setStrokeWidth(2.0f);
        selStroke.setColor(SkColorSetARGB(220, 64, 150, 255));
        canvas->drawRect(ocrSelectionRect_, selStroke);
    }

    if (ocrPanelOpen_) {
        float panelW = std::min(360.0f, float(winW) * 0.4f);
        SkRect panelRect = SkRect::MakeLTRB(float(winW) - panelW - 16.0f, 72.0f, float(winW) - 16.0f, float(winH) - 80.0f);
        SkRRect rpanel = SkRRect::MakeRectXY(panelRect, 16.0f, 16.0f);

        SkPaint panelBg;
        panelBg.setColor(SkColorSetARGB(240, 28, 28, 32));
        panelBg.setAntiAlias(true);
        canvas->drawRRect(rpanel, panelBg);

        // Header: "Recognized Text" + Copy button
        const float headerBase = midBaseline(ui, type::titleMedium, panelRect.fTop + 14.0f, 28.0f);
        text(ui, "Recognized Text", panelRect.fLeft + 16.0f, headerBase, type::titleMedium, Rgba{1.f, 1.f, 1.f, 0.95f});

        pillButton(ui, "viewer/ocr/copy", panelRect.fRight - 100.0f, panelRect.fTop + 14.0f,
                   {.text = ocrCopied_ ? "Copied" : "Copy", .variant = PillVariant::Filled, .compact = true});
        iconButton(ui, "viewer/ocr/close", panelRect.fRight - 36.0f, panelRect.fTop + 14.0f,
                   {.icon = "close", .size = 28, .iconColor = Rgba{1.f, 1.f, 1.f, 0.95f}});

        // Body text
        float curY = panelRect.fTop + 64.0f;
        std::istringstream stream(ocrRecognizedText_);
        std::string line;
        while (std::getline(stream, line)) {
            if (curY > panelRect.fBottom - 20.0f) break;
            text(ui, line, panelRect.fLeft + 16.0f, curY, type::bodyMedium, Rgba{1.f, 1.f, 1.f, 0.85f});
            curY += 20.0f;
        }
    }

    // 4. Edge Chevrons (Previous / Next)
    if (chromeT > 0.01f) {
        bool showLeft = (navIndex_ > 0);
        bool showRight = (navIndex_ >= 0 && navIndex_ + 1 < int(navList_.size()));

        if (showLeft) {
            float alpha = ((px_ < 140.0f) ? 1.0f : 0.0f) * chromeT;
            if (alpha > 0.01f) {
                iconButton(ui, "viewer/edge/prev", 24.0f, stageRect.centerY() - 24.0f,
                           {.icon = "chevron_left", .size = 48, .radius = 24.0f,
                            .iconColor = Rgba{1.f, 1.f, 1.f, 0.95f * alpha}, .zoomHover = true, .tip = "Previous (Left)"});
            }
        }
        if (showRight) {
            float alpha = ((px_ > float(winW) - 140.0f) ? 1.0f : 0.0f) * chromeT;
            if (alpha > 0.01f) {
                iconButton(ui, "viewer/edge/next", float(winW) - 72.0f, stageRect.centerY() - 24.0f,
                           {.icon = "chevron_right", .size = 48, .radius = 24.0f,
                            .iconColor = Rgba{1.f, 1.f, 1.f, 0.95f * alpha}, .zoomHover = true, .tip = "Next (Right)"});
            }
        }
    }

    // The glass panels' ink: black on light glass, white on dark
    const Rgba ink = theme.dark ? Rgba{1.f, 1.f, 1.f, 1.f} : Rgba{0.f, 0.f, 0.f, 1.f};
    const U8CPU inkC = theme.dark ? 255 : 0;
    // Shared glass preset:
    // - Both modes apply a brightness lift (so glass stays visible over pure black video bars)
    //   and a chroma boost (so lifted/tinted glass stays vibrant instead of washing out).
    // - Light mode uses a lighter blur and stronger brightness + chroma lift.
    auto viewerGlass = [&](float opacity, float tint, float ring = 1.0f) -> stillwater::ui::GlassPanel {
        return {
            .opacity = opacity,
            .blur = theme.dark ? 10.0f : 6.0f,
            .tint = theme.dark ? std::min(0.55f, tint + 0.06f) : tint * 0.82f,
            .ring = ring,
            .chroma = theme.dark ? 1.40f : 1.75f,
            .brightness = theme.dark ? 0.14f : 0.36f,
        };
    };
    // 5. Overlaid Player Controls (PiP-style layout: glassy Play button, luminous glass seek tube,
    //    and two rounded glassy control islands below it) - slides off screen to bottom.
    if ((kind_ == "video" || kind_ == "audio") && chromeT > 0.001f) {
        const bool isCompact = winW < 480;
        const bool isWide = winW > 860;
        const float pad = isCompact ? 14.0f : isWide ? 24.0f : 18.0f;
        const float gap = isCompact ? 12.0f : isWide ? 20.0f : 14.0f;
        const float islandH = isCompact ? 38.0f : isWide ? 44.0f : 40.0f;
        const float rowGap = isCompact ? 5.0f : 6.0f;
        const float tubeHitH = isCompact ? 16.0f : 18.0f;
        // Bottom aligns with the islands while center aligns with the seek bar:
        // playD = 2 * (islandBottom - barMidY) = 2 * (islandH + rowGap + tubeHitH / 2)
        const float playD = 2.0f * (islandH + rowGap + tubeHitH / 2.0f);
        const float btnSz = isCompact ? 30.0f : isWide ? 36.0f : 32.0f;
        const float islandPadX = 6.0f;
        const float islandGap = 2.0f;

        const float islandRestY = float(winH) - pad - islandH;
        const float barRestY = islandRestY - rowGap - tubeHitH;
        const float barRestMidY = barRestY + tubeHitH / 2.0f;
        const float playRestTop = barRestMidY - playD / 2.0f;
        const float slideOff = (float(winH) - playRestTop + 28.0f) * (1.0f - chromeT);

        const float islandY = islandRestY + slideOff;
        const float barY = barRestY + slideOff;
        const float barMidY = barY + tubeHitH / 2.0f;
        const float playCx = pad + playD / 2.0f;
        const float playCy = barMidY;  // center == seek bar center; bottom == islands' bottom

        const float seekX = pad + playD + gap;
        const float seekRight = float(winW) - pad;
        const float seekW = std::max(40.0f, seekRight - seekX);

        const double curPos = player_ ? player_->state().position : 0.0;
        const double dur = player_ ? player_->state().duration : 0.0;
        const bool playing = player_ ? !player_->state().paused : false;
        const bool speedPill = (kind_ == "video");
        const Rgba borderCol = theme.dark ? Rgba{1.f, 1.f, 1.f, 0.18f * chromeT}
                                          : Rgba{0.f, 0.f, 0.f, 0.13f * chromeT};
        const Rgba iconCol{ink.r, ink.g, ink.b, 0.95f * chromeT};

        const Rgba accent = P.primary;
        const Rgba white{1.f, 1.f, 1.f, 1.f};
        const float bloomScale = std::clamp(0.75f + theme.ringLight() * 1.1f, 0.75f, 1.8f);
        const SkPoint ptr = ui.pointer();

        // Organic leaking glow helper: tracks pointer position subtly and blooms outward past the button edge.
        auto drawButtonGlow = [&](const Box &hitBox, float radius, float glowT, bool large) {
            if (glowT <= 0.004f) return;
            const float cx = hitBox.cx(), cy = hitBox.cy();
            // Bias glow center softly toward pointer inside the button for an organic feel.
            const float maxOx = hitBox.w * 0.28f;
            const float maxOy = hitBox.h * 0.28f;
            const float gx = cx + std::clamp((ptr.fX - cx) * 0.45f, -maxOx, maxOx);
            const float gy = cy + std::clamp((ptr.fY - cy) * 0.45f, -maxOy, maxOy);

            // Outer additive leaking bloom that spills beyond the button (and beyond island border)
            const float outerR = (large ? std::max(hitBox.w, hitBox.h) * 0.92f
                                        : std::max(hitBox.w, hitBox.h) * 1.05f) * std::clamp(bloomScale, 0.85f, 1.35f);
            SkColor4f ocols[4] = {
                sk(fade(mix(accent, white, 0.74f), (large ? 0.50f : 0.46f) * glowT * chromeT)),
                sk(fade(mix(accent, white, 0.35f), (large ? 0.28f : 0.25f) * glowT * chromeT)),
                sk(fade(accent, (large ? 0.11f : 0.10f) * glowT * chromeT)),
                SkColor4f{0, 0, 0, 0}
            };
            float opos[4] = {0.0f, 0.30f, 0.62f, 1.0f};
            SkPaint op;
            op.setBlendMode(SkBlendMode::kPlus);
            op.setShader(SkShaders::RadialGradient({gx, gy}, outerR,
                SkGradient(SkGradient::Colors(ocols, opos, SkTileMode::kClamp), {})));
            canvas->drawCircle(gx, gy, outerR, op);

            // Soft luminous highlight pool inside the button shape itself
            const float innerR = std::max(hitBox.w, hitBox.h) * 0.72f;
            SkColor4f icols[3] = {
                sk(fade(white, (large ? 0.24f : 0.28f) * glowT * chromeT)),
                sk(fade(mix(accent, white, 0.55f), 0.12f * glowT * chromeT)),
                SkColor4f{1, 1, 1, 0}
            };
            float ipos[3] = {0.0f, 0.50f, 1.0f};
            SkPaint ip;
            ip.setAntiAlias(true);
            ip.setBlendMode(SkBlendMode::kPlus);
            ip.setShader(SkShaders::RadialGradient({gx, gy}, innerR,
                SkGradient(SkGradient::Colors(icols, ipos, SkTileMode::kClamp), {})));
            canvas->drawRoundRect(hitBox.sk(), radius, radius, ip);
        };

        auto playerIconBtn = [&](const std::string &id, float x, float y, float sz,
                                 const std::string &iconName, const std::string &tip) -> float {
            const Box b{x, y, sz, sz};
            const bool hov = ui.hit(id, b, sz / 2.0f, kClick);
            const bool prs = ui.pressed(id);
            ui.tip(id, tip);
            if (ui.access()) ui.describe(id, b, {.role = kit::Role::Button, .name = tip});
            const float gt = ui.ease(id + "#lglow", prs ? 1.0f : hov ? 0.85f : 0.0f, "quick");
            const float sc = ui.ease(id + "#sc", prs ? 0.92f : hov ? 1.10f : 1.0f, "quick");
            drawButtonGlow(b, sz / 2.0f, gt, false);
            if (!iconName.empty()) {
                const float gsz = std::round(sz * 0.56f);
                glyph(ui, iconName, b.cx(), b.cy(), gsz, iconCol, 0.0f, 400, 0.0f, sc);
            }
            return gt;
        };

        // ── Large circular glassy Play / Pause button ──
        {
            const Box playHit{playCx - playD / 2.0f, playCy - playD / 2.0f, playD, playD};
            const bool pHov = ui.hit("viewer/transport/play", playHit, playD / 2.0f, kClick);
            const bool pPrs = ui.pressed("viewer/transport/play");
            ui.tip("viewer/transport/play", playing ? "Pause (Space)" : "Play (Space)");
            if (ui.access())
                ui.describe("viewer/transport/play", playHit,
                            {.role = kit::Role::Button, .name = playing ? "Pause" : "Play"});
            const float pGlow = ui.ease("viewer/transport/play#lglow", pPrs ? 1.0f : pHov ? 0.88f : 0.0f, "quick");
            const float pk = ui.ease("viewer/transport/play#k", pPrs ? 0.94f : pHov ? 1.05f : 1.0f, "quick");
            const float sd = playD * pk;
            const Box scaledBox{playCx - sd / 2.0f, playCy - sd / 2.0f, sd, sd};
            const SkRect pr = scaledBox.sk();
            const SkRRect pro = SkRRect::MakeOval(pr);

            // Outer leaking glow behind the frosted glass circle
            if (pGlow > 0.004f) {
                const float maxOx = sd * 0.22f, maxOy = sd * 0.22f;
                const float gx = playCx + std::clamp((ptr.fX - playCx) * 0.40f, -maxOx, maxOx);
                const float gy = playCy + std::clamp((ptr.fY - playCy) * 0.40f, -maxOy, maxOy);
                const float outerR = sd * 0.98f * std::clamp(bloomScale, 0.85f, 1.35f);
                SkColor4f ocols[4] = {
                    sk(fade(mix(accent, white, 0.72f), 0.56f * pGlow * chromeT)),
                    sk(fade(mix(accent, white, 0.30f), 0.30f * pGlow * chromeT)),
                    sk(fade(accent, 0.12f * pGlow * chromeT)),
                    SkColor4f{0, 0, 0, 0}
                };
                float opos[4] = {0.0f, 0.32f, 0.64f, 1.0f};
                SkPaint op;
                op.setBlendMode(SkBlendMode::kPlus);
                op.setShader(SkShaders::RadialGradient({gx, gy}, outerR,
                    SkGradient(SkGradient::Colors(ocols, opos, SkTileMode::kClamp), {})));
                canvas->drawCircle(gx, gy, outerR, op);
            }

            drawGlassPanel(canvas, pro, theme, viewerGlass(chromeT, 0.38f, 1.0f));
            // Organic inner sheen following the pointer over the glass circle
            if (pGlow > 0.004f) {
                const float maxOx = sd * 0.24f, maxOy = sd * 0.24f;
                const float gx = playCx + std::clamp((ptr.fX - playCx) * 0.45f, -maxOx, maxOx);
                const float gy = playCy + std::clamp((ptr.fY - playCy) * 0.45f, -maxOy, maxOy);
                SkColor4f icols[3] = {
                    sk(fade(white, 0.30f * pGlow * chromeT)),
                    sk(fade(mix(accent, white, 0.55f), 0.14f * pGlow * chromeT)),
                    SkColor4f{1, 1, 1, 0}
                };
                float ipos[3] = {0.0f, 0.48f, 1.0f};
                SkPaint ip;
                ip.setAntiAlias(true);
                ip.setBlendMode(SkBlendMode::kPlus);
                ip.setShader(SkShaders::RadialGradient({gx, gy}, sd * 0.68f,
                    SkGradient(SkGradient::Colors(icols, ipos, SkTileMode::kClamp), {})));
                canvas->drawOval(pr, ip);
            }
            const Rgba playRim = mix(borderCol, fade(mix(accent, white, 0.70f), 0.68f * chromeT), pGlow);
            SkPaint bp;
            bp.setAntiAlias(true);
            bp.setStyle(SkPaint::kStroke_Style);
            bp.setStrokeWidth(1.0f + 0.5f * pGlow);
            bp.setColor4f(sk(playRim));
            canvas->drawOval(pr, bp);

            const float ppProg = ui.ease("viewer/transport/pp", playing ? 1.0f : 0.0f, "emphasized", true);
            const float ppGlyphSize = std::round(sd * 0.40f);
            const Box ppBox{playCx - ppGlyphSize / 2.0f, playCy - ppGlyphSize / 2.0f, ppGlyphSize, ppGlyphSize};
            drawPlayPause(ui, ppBox, ppProg, false, iconCol);
        }

        // ── Glassy seek tube with fill, reverse-fill, and luminous transmissive bloom ──
        const float seekProgress = (dur > 0.0) ? std::clamp(float(curPos / dur), 0.0f, 1.0f) : 0.0f;
        const bool seekEnabled = dur > 0.0;
        const bool seekHov = seekEnabled && ui.hit("viewer/transport/seek",
                                                   {seekX, barY - 4.0f, seekW, tubeHitH + 8.0f},
                                                   tubeHitH / 2.0f, kDrag | kGrabX);
        if (ui.access())
            ui.describe("viewer/transport/seek", {seekX, barY, seekW, tubeHitH},
                        {.role = kit::Role::Slider, .name = "Seek",
                         .range = {.from = 0.0f, .to = 1.0f, .step = 0.05f, .value = seekProgress}});
        const bool seekPrs = seekEnabled && ui.pressed("viewer/transport/seek");
        const bool seekMoving = seekEnabled && ui.dragging("viewer/transport/seek");
        auto ratioAt = [&](float px) { return std::clamp((px - seekX) / std::max(1.0f, seekW), 0.0f, 1.0f); };
        const float curPtrX = ui.pointer().fX;

        // Track hover/drag ratio for smooth fill and reverse-fill
        kit::Ui::Memo &sm = ui.memo("viewer/transport/seek#m");
        if (seekPrs) {
            if (!sm.i[0]) sm.t = 0;
            sm.f[0] = ratioAt(curPtrX);
        } else if (sm.i[0]) {
            sm.t = ui.now() ? ui.now() : 1;
        }
        if (seekHov) sm.f[1] = ratioAt(curPtrX);
        else if (sm.i[1] && !seekPrs && !sm.t) sm.f[0] = sm.f[1];
        sm.i[0] = seekPrs;
        sm.i[1] = seekHov;

        const bool seekActive = seekHov || seekPrs;
        const float at = seekMoving ? (ui.snap("viewer/transport/seek#at", sm.f[0]), sm.f[0])
                                    : ui.easeLinear("viewer/transport/seek#at", seekProgress, 120);
        const float reach = ui.ease("viewer/transport/seek#reach", seekActive ? 1.0f : 0.0f, "quick");
        const float targetEdge = seekActive ? ratioAt(curPtrX) : sm.f[0];
        const float edge = at + (targetEdge - at) * reach;
        const float fillLo = std::clamp(std::min(at, edge), 0.0f, 1.0f);
        const float fillHi = std::clamp(std::max(at, edge), 0.0f, 1.0f);
        const float headX = seekX + at * seekW;

        const float th = ui.ease("viewer/transport/seek#h", seekActive ? 14.0f : 10.0f, "quick");
        const SkRect tubeRect = SkRect::MakeXYWH(seekX, barMidY - th / 2.0f, seekW, th);
        const SkRRect tubeRR = SkRRect::MakeRectXY(tubeRect, th / 2.0f, th / 2.0f);

        // Glass tube body (same material as the rest of the glass surfaces)
        drawGlassPanel(canvas, tubeRR, theme, viewerGlass(chromeT, 0.28f, 1.0f));

        // Fill & reverse-fill inside the glass tube
        canvas->save();
        canvas->clipRRect(tubeRR, true);
        if (fillHi > 0.001f) {
            SkPaint previewP;
            previewP.setAntiAlias(true);
            previewP.setColor4f(sk(fade(accent, 0.30f * chromeT)));
            canvas->drawRect(SkRect::MakeXYWH(seekX, tubeRect.fTop, fillHi * seekW, th), previewP);
        }
        if (fillLo > 0.001f) {
            const float fw = fillLo * seekW;
            SkPoint fpts[2] = {{seekX, barMidY}, {seekX + fw, barMidY}};
            SkColor4f fcols[2] = {sk(fade(accent, 0.62f * chromeT)),
                                  sk(fade(mix(accent, white, 0.26f), 0.96f * chromeT))};
            SkPaint fp;
            fp.setAntiAlias(true);
            fp.setShader(SkShaders::LinearGradient(fpts, SkGradient(SkGradient::Colors(fcols, SkTileMode::kClamp), {})));
            canvas->drawRect(SkRect::MakeXYWH(seekX, tubeRect.fTop, fw, th), fp);
        }
        // Transmissive bloom travelling through the glass tube from the seek position
        if (seekEnabled && (at > 0.001f || seekActive)) {
            const float innerR = std::min(std::max(40.0f, seekW * 0.42f), 64.0f * bloomScale);
            SkColor4f icols[4] = {sk(fade(mix(accent, white, 0.85f), 0.55f * chromeT)),
                                  sk(fade(accent, 0.32f * chromeT)),
                                  sk(fade(accent, 0.10f * chromeT)),
                                  SkColor4f{0, 0, 0, 0}};
            float ipos[4] = {0.0f, 0.24f, 0.58f, 1.0f};
            SkPaint ip;
            ip.setBlendMode(SkBlendMode::kPlus);
            ip.setShader(SkShaders::RadialGradient({headX, barMidY}, innerR,
                SkGradient(SkGradient::Colors(icols, ipos, SkTileMode::kClamp), {})));
            canvas->drawRect(tubeRect, ip);
        }
        // Subtle cylindrical specular sheen along the top inner wall of the tube
        {
            SkPoint hpts[2] = {{seekX, tubeRect.fTop}, {seekX, tubeRect.fTop + th * 0.55f}};
            SkColor4f hcols[2] = {sk(fade(white, (theme.dark ? 0.24f : 0.38f) * chromeT)),
                                  SkColor4f{1, 1, 1, 0}};
            SkPaint hp;
            hp.setShader(SkShaders::LinearGradient(hpts, SkGradient(SkGradient::Colors(hcols, SkTileMode::kClamp), {})));
            canvas->drawRect(SkRect::MakeXYWH(seekX, tubeRect.fTop, seekW, th * 0.55f), hp);
        }
        canvas->restore();

        // Crisp rounded glass tube border
        {
            SkPaint bp;
            bp.setAntiAlias(true);
            bp.setStyle(SkPaint::kStroke_Style);
            bp.setStrokeWidth(1.0f);
            bp.setColor4f(sk(borderCol));
            canvas->drawRRect(tubeRR, bp);
        }

        // Outer luminous transmissive-bloom glow around the seek position
        if (seekEnabled && (at > 0.001f || seekActive)) {
            const float bloomR = (seekActive ? 34.0f : 22.0f) * bloomScale;
            SkColor4f gcols[4] = {sk(fade(mix(accent, white, 0.80f), (seekActive ? 0.72f : 0.52f) * chromeT)),
                                  sk(fade(accent, (seekActive ? 0.42f : 0.28f) * chromeT)),
                                  sk(fade(accent, (seekActive ? 0.14f : 0.09f) * chromeT)),
                                  SkColor4f{0, 0, 0, 0}};
            float gpos[4] = {0.0f, 0.24f, 0.58f, 1.0f};
            SkPaint gp;
            gp.setBlendMode(SkBlendMode::kPlus);
            gp.setShader(SkShaders::RadialGradient({headX, barMidY}, bloomR,
                SkGradient(SkGradient::Colors(gcols, gpos, SkTileMode::kClamp), {})));
            canvas->drawCircle(headX, barMidY, bloomR, gp);
        }

        // Luminous meniscus at rest, glowing glass knob when hovered/dragged
        const float grip = ui.ease("viewer/transport/seek#grip", seekPrs ? 9.0f : seekActive ? 7.5f : 0.0f, "quick");
        if (grip > 0.25f) {
            const SkRect kr = SkRect::MakeXYWH(headX - grip, barMidY - grip, grip * 2.0f, grip * 2.0f);
            SkPaint kp;
            kp.setAntiAlias(true);
            kp.setColor4f(sk(fade(mix(accent, white, 0.78f), 0.96f * chromeT)));
            canvas->drawOval(kr, kp);
            SkPaint krm;
            krm.setAntiAlias(true);
            krm.setStyle(SkPaint::kStroke_Style);
            krm.setStrokeWidth(1.2f);
            krm.setColor4f(sk(fade(white, 0.90f * chromeT)));
            canvas->drawOval(kr, krm);
        } else if (seekEnabled && at > 0.002f) {
            const SkRect cap = SkRect::MakeXYWH(headX - 2.0f, barMidY - (th * 0.42f), 4.0f, th * 0.84f);
            SkPaint cp;
            cp.setAntiAlias(true);
            cp.setColor4f(sk(fade(mix(accent, white, 0.82f), 0.90f * chromeT)));
            canvas->drawRoundRect(cap, 2.0f, 2.0f, cp);
        }

        // Storyboard Preview Bubble / Hover Time Tooltip above the seek tube
        if (seekActive && dur > 0.0) {
            hoverSeekFraction_ = double(ratioAt(curPtrX));
            double hoverTime = hoverSeekFraction_ * dur;
            bool needWake = false;
            auto thumb = thumbCache_.get(currentPath_, "video/mp4", 0, 0, needWake);
            if (thumb.story && thumb.story->valid()) {
                int frameIdx = std::clamp(int(hoverSeekFraction_ * thumb.story->frames), 0, thumb.story->frames - 1);
                SkIRect srcRect = thumb.story->frameRect(frameIdx);

                float bubbleW = float(thumb.story->frameW > 0 ? thumb.story->frameW : 160);
                float bubbleH = float(thumb.story->frameH > 0 ? thumb.story->frameH : 90);
                SkRect bubbleRect = SkRect::MakeXYWH(float(px_) - bubbleW / 2.0f, barY - bubbleH - 14.0f, bubbleW, bubbleH);
                bubbleRect.fLeft = std::clamp(bubbleRect.fLeft, seekX, std::max(seekX, seekRight - bubbleW));
                bubbleRect.fRight = bubbleRect.fLeft + bubbleW;

                SkRRect rbubble = SkRRect::MakeRectXY(bubbleRect, 10.0f, 10.0f);
                canvas->save();
                canvas->clipRRect(rbubble, true);
                canvas->drawImageRect(thumb.story->sprite, SkRect::Make(srcRect), bubbleRect,
                                      SkSamplingOptions(SkFilterMode::kLinear), nullptr, SkCanvas::kFast_SrcRectConstraint);
                canvas->restore();
                SkPaint br;
                br.setAntiAlias(true);
                br.setStyle(SkPaint::kStroke_Style);
                br.setStrokeWidth(1.0f);
                br.setColor4f(sk(fade(white, 0.32f * chromeT)));
                canvas->drawRRect(rbubble, br);

                std::string hTimeStr = formatTime(hoverTime);
                SkPaint badgeBg;
                badgeBg.setAntiAlias(true);
                badgeBg.setColor(SkColorSetARGB(185, 0, 0, 0));
                SkRect badgeRect = SkRect::MakeXYWH(bubbleRect.centerX() - 28.0f, bubbleRect.fBottom - 22.0f, 56.0f, 17.0f);
                canvas->drawRoundRect(badgeRect, 8.5f, 8.5f, badgeBg);
                const float badgeBaseline = midBaseline(ui, type::labelSmall.tnum(), badgeRect.fTop, badgeRect.height());
                text(ui, hTimeStr, badgeRect.centerX(), badgeBaseline, type::labelSmall.tnum(), white, Align::Center);
            } else {
                const std::string tipStr = formatTime(hoverTime);
                const float tipW = std::max(52.0f, textWidth(ui, tipStr, type::labelSmall.tnum()) + 16.0f);
                const float tipH = 24.0f;
                SkRect tip = SkRect::MakeXYWH(float(px_) - tipW / 2.0f, barY - tipH - 10.0f, tipW, tipH);
                tip.offset(std::clamp(tip.fLeft, seekX, std::max(seekX, seekRight - tipW)) - tip.fLeft, 0.0f);
                SkRRect tipRR = SkRRect::MakeRectXY(tip, tipH / 2.0f, tipH / 2.0f);
                drawGlassPanel(canvas, tipRR, theme, viewerGlass(chromeT, 0.45f, 1.0f));
                const float tipBaseline = midBaseline(ui, type::labelSmall.tnum(), tip.fTop, tip.height());
                text(ui, tipStr, tip.centerX(), tipBaseline, type::labelSmall.tnum(), iconCol, Align::Center);
            }
        } else {
            hoverSeekFraction_ = -1.0;
        }

        // ── Bottom row: two glassy islands with rounded borders (left & right) ──
        const float islandRadius = islandH / 2.0f;
        const float btnY = islandY + (islandH - btnSz) / 2.0f;
        auto drawGlassIsland = [&](const SkRect &r) {
            const SkRRect rr = SkRRect::MakeRectXY(r, islandRadius, islandRadius);
            drawGlassPanel(canvas, rr, theme, viewerGlass(chromeT, 0.35f, 1.0f));
            SkPaint bp;
            bp.setAntiAlias(true);
            bp.setStyle(SkPaint::kStroke_Style);
            bp.setStrokeWidth(1.0f);
            bp.setColor4f(sk(borderCol));
            canvas->drawRRect(rr, bp);
        };

        // Measure right island first so left island can gracefully adapt when narrow.
        char sp[16];
        std::snprintf(sp, sizeof sp, "%g×", videoSpeed_);
        const float speedPillW = 46.0f;
        const float rightVolW = btnSz;
        const float rightFsW = btnSz;
        const float rightPipW = speedPill ? btnSz : 0.0f;
        const float rightFillW = speedPill ? btnSz : 0.0f;
        const float rightSpeedW = speedPill ? speedPillW : 0.0f;

        bool showRightSpeed = speedPill;
        bool showRightPip = speedPill;
        bool showRightFill = speedPill;
        auto calcRightW = [&]() {
            float w = islandPadX * 2.0f + rightVolW + islandGap + rightFsW;
            if (showRightSpeed) w += rightSpeedW + islandGap;
            if (showRightPip) w += rightPipW + islandGap;
            if (showRightFill) w += rightFillW + islandGap;
            return w;
        };

        // Widest time text so left island width stays rock-solid as digits tick.
        const std::string timeStr = formatTime(curPos) + " / " + formatTime(dur);
        std::string widestTime = formatTime(dur) + " / " + formatTime(dur);
        for (char &ch : widestTime) if (ch >= '0' && ch <= '9') ch = '0';
        const float timeTextW = textWidth(ui, widestTime, type::labelMedium.tnum()) + 16.0f;

        bool showLeftSteps = true;
        bool showLeftTime = true;
        auto calcLeftW = [&]() {
            float w = islandPadX * 2.0f;
            if (showLeftSteps) w += btnSz * 2.0f + islandGap;
            if (showLeftTime) w += timeTextW;
            return w;
        };

        const float minBetween = 12.0f;
        while (calcLeftW() + minBetween + calcRightW() > seekW) {
            if (showRightSpeed) showRightSpeed = false;
            else if (showRightFill) showRightFill = false;
            else if (showRightPip) showRightPip = false;
            else if (showLeftSteps) showLeftSteps = false;
            else if (showLeftTime) showLeftTime = false;
            else break;
        }

        // Left glassy island: -10s, +10s, Time
        const float leftW = calcLeftW();
        if (leftW > islandPadX * 2.0f + 4.0f) {
            const SkRect leftRect = SkRect::MakeXYWH(seekX, islandY, leftW, islandH);
            drawGlassIsland(leftRect);

            float lx = leftRect.fLeft + islandPadX;
            if (showLeftSteps) {
                playerIconBtn("viewer/transport/back10", lx, btnY, btnSz, "replay_10", "Back 10 s (←)");
                lx += btnSz + islandGap;
                playerIconBtn("viewer/transport/fwd10", lx, btnY, btnSz, "forward_10", "Forward 10 s (→)");
                lx += btnSz + islandGap;
            }
            if (showLeftTime) {
                const float timeBase = midBaseline(ui, type::labelMedium.tnum(), islandY, islandH);
                text(ui, timeStr, lx + 6.0f, timeBase, type::labelMedium.tnum(), Rgba{ink.r, ink.g, ink.b, 0.90f * chromeT});
            }
        }

        // Right glassy island: Mute (morph), Speed, Fill, Fullscreen
        const float rightW = calcRightW();
        const SkRect rightRect = SkRect::MakeXYWH(seekRight - rightW, islandY, rightW, islandH);
        drawGlassIsland(rightRect);

        float rx = rightRect.fLeft + islandPadX;
        const bool isMuted = audioOutputMuted_ || volume_ <= 0.001f;
        const float volX = rx;
        playerIconBtn("viewer/transport/vol", volX, btnY, btnSz, "", isMuted ? "Unmute" : "Mute");
        const float muteT = ui.ease("viewer/transport/vol_mute_t", isMuted ? 0.0f : 1.0f, "emphasized", true);
        const float volGlyphSize = std::round(btnSz * 0.56f);
        const Box volBox{volX + (btnSz - volGlyphSize) / 2.0f, btnY + (btnSz - volGlyphSize) / 2.0f, volGlyphSize, volGlyphSize};
        if (muteT < 0.5f) {
            drawMorph(ui, Morph::MuteUnmute, volBox, std::clamp(muteT * 2.0f, 0.0f, 1.0f), iconCol);
        } else {
            drawMorph(ui, Morph::VolumeLevel, volBox, std::clamp((muteT - 0.5f) * 2.0f, 0.0f, 1.0f), iconCol);
        }
        rx += btnSz + islandGap;

        if (showRightSpeed) {
            const float pillY = islandY + (islandH - 30.0f) / 2.0f;
            speedPillBox_ = SkRect::MakeXYWH(rx, pillY, speedPillW, 30.0f);
            const Box sBox{rx, pillY, speedPillW, 30.0f};
            const bool sHov = ui.hit("viewer/transport/speed", sBox, 15.0f, kClick);
            const bool sPrs = ui.pressed("viewer/transport/speed");
            if (ui.access()) ui.describe("viewer/transport/speed", sBox, {.role = kit::Role::Button, .name = "Playback speed"});
            const float sGlow = ui.ease("viewer/transport/speed#lglow", (speedMenuOpen_ || sPrs) ? 1.0f : sHov ? 0.85f : 0.0f, "quick");
            drawButtonGlow(sBox, 15.0f, sGlow, false);
            const Rgba sCol = (speedMenuOpen_ || std::abs(videoSpeed_ - 1.0) > 0.01)
                ? Rgba{mix(P.primary, ink, 0.25f).r, mix(P.primary, ink, 0.25f).g, mix(P.primary, ink, 0.25f).b, chromeT}
                : iconCol;
            const float sBase = midBaseline(ui, type::labelMedium.tnum(), pillY, 30.0f);
            text(ui, sp, sBox.cx(), sBase, type::labelMedium.tnum(), sCol, Align::Center);
            if (!speedMenuOpen_) ui.tip("viewer/transport/speed", "Playback speed");
            rx += speedPillW + islandGap;
        } else {
            speedMenuOpen_ = false;
            speedPillBox_.setEmpty();
        }

        if (showRightPip) {
            playerIconBtn("viewer/transport/pip", rx, btnY, btnSz,
                          "picture_in_picture_alt", "Open in PiP player");
            rx += btnSz + islandGap;
        }

        if (showRightFill) {
            playerIconBtn("viewer/transport/fill", rx, btnY, btnSz,
                          videoFill_ ? "fit_screen" : "aspect_ratio",
                          videoFill_ ? "Fit the video" : "Fill the screen (crops)");
            rx += btnSz + islandGap;
        }

        playerIconBtn("viewer/transport/fs", rx, btnY, btnSz,
                      fullscreen_ ? "fullscreen_exit" : "fullscreen",
                      gallery_ ? "Leave full screen (Esc)" : fullscreen_ ? "Exit fullscreen (F)" : "Fullscreen (F)");

        // The speed menu, above its pill in the right island
        if (speedMenuOpen_ && showRightSpeed && !speedPillBox_.isEmpty()) {
            static constexpr double kSpeeds[] = {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.0};
            const float rowH = 36.0f, menuW = 120.0f, mpad = 6.0f;
            const float menuH = rowH * float(std::size(kSpeeds)) + 2.0f * mpad;
            const float mx = std::min(speedPillBox_.centerX() - menuW / 2.0f, rightRect.fRight - menuW);
            const float my = islandY - 8.0f - menuH;
            speedMenuBox_ = SkRect::MakeXYWH(mx, my, menuW, menuH);
            menuCard(ui, "viewer/speed_menu", {mx, my, menuW, menuH}, radiusMd);
            for (size_t i = 0; i < std::size(kSpeeds); ++i) {
                char id[40], lbl[16];
                std::snprintf(id, sizeof id, "viewer/speed/%g", kSpeeds[i]);
                std::snprintf(lbl, sizeof lbl, kSpeeds[i] == 1.0 ? "Normal" : "%g×", kSpeeds[i]);
                menuRow(ui, {mx + mpad, my + mpad + rowH * float(i), menuW - 2.0f * mpad, rowH},
                        {.id = id, .label = lbl, .checked = std::abs(kSpeeds[i] - videoSpeed_) < 1e-6});
            }
        } else {
            speedMenuBox_.setEmpty();
        }
    }

    // 6. Overlaid edge-to-edge glass top bar - slides off the top edge when auto-hiding
    const float tbH = kit::kBarH;
    const float tbTargetY = 0.0f;
    const float tbHiddenY = -tbH - 4.0f;
    const float tbY = tbHiddenY + (tbTargetY - tbHiddenY) * chromeT;
    const SkRect tbRect = SkRect::MakeXYWH(0.0f, tbY, float(winW), tbH);
    if (chromeT > 0.001f) {
        // The system's glass across the full top edge, media stays underneath and shows through.
        drawGlassPanel(canvas, SkRRect::MakeRect(tbRect), theme, viewerGlass(chromeT, 0.35f, 0.f));
        fill(ui, {0.0f, tbRect.fBottom - 1.0f, float(winW), 1.0f}, 0.0f, fade(kit::barSeam(ui, 0.45f), chromeT));

        kit::Ui::Scope tbScope(ui, {0.0f, tbY, float(winW), tbH}, 0.0f, tbY, true);

        // Free space on the bar drags the window (double-click toggles maximize).
        ui.hit("viewer/tb/drag", {0.0f, 0.0f, float(winW), tbH}, 0.0f, kClick | kNoHover | kGrab);

        // Window controls on the left, right, or split per theme UI mode, with a separator.
        const float leadWin = kit::windowButtonsEnd(theme, true);
        const float trailWin = kit::windowButtonsEnd(theme, false);
        const bool hasLeftWin = leadWin > 0.0f;
        const bool hasRightWin = trailWin > 0.0f;
        kit::windowButtons(ui, float(winW), {
            .minimize = "viewer/win/minimize",
            .maximize = "viewer/win/maximize",
            .close = "viewer/win/close",
            .maximized = winMaximized_,
            .focused = winFocused_
        });
        const float sepY = (tbH - 22.0f) / 2.0f;
        const Rgba sepCol = fade(ink, 0.20f * chromeT);
        float mainLeft = 8.0f;
        float mainRight = float(winW) - 8.0f;
        if (hasLeftWin) {
            const float sepX = leadWin + 10.0f;
            fill(ui, {sepX, sepY, 1.0f, 22.0f}, 0.5f, sepCol);
            mainLeft = sepX + 1.0f + 9.0f;
        }
        if (hasRightWin) {
            const float sepX = float(winW) - trailWin - 11.0f;
            fill(ui, {sepX, sepY, 1.0f, 22.0f}, 0.5f, sepCol);
            mainRight = sepX - 9.0f;
        }
        const float cy = tbH / 2.0f;

        // Back button
        iconButton(ui, "viewer/tb/back", mainLeft, cy - 18.0f,
                   {.icon = "arrow_back", .size = 36, .radius = 18.0f,
                    .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true, .tip = "Back (Esc)"});

        // Left / right buttons to navigate previous or next PDF document (when viewing PDF)
        float leftOffset = 44.0f;
        if (kind_ == "pdf") {
            int prevPdfIdx = -1;
            for (int i = navIndex_ - 1; i >= 0; --i) {
                if (detectViewerKind(navList_[size_t(i)]) == "pdf") { prevPdfIdx = i; break; }
            }
            int nextPdfIdx = -1;
            for (size_t i = size_t(navIndex_ + 1); i < navList_.size(); ++i) {
                if (detectViewerKind(navList_[i]) == "pdf") { nextPdfIdx = int(i); break; }
            }

            iconButton(ui, "viewer/tb/prev_pdf", mainLeft + 40.0f, cy - 18.0f,
                       {.icon = "chevron_left", .size = 36, .radius = 18.0f,
                        .iconColor = (prevPdfIdx >= 0) ? Rgba{ink.r, ink.g, ink.b, 0.95f} : Rgba{ink.r, ink.g, ink.b, 0.30f},
                        .zoomHover = (prevPdfIdx >= 0), .tip = (prevPdfIdx >= 0) ? "Previous PDF ([)" : "No previous PDF"});

            iconButton(ui, "viewer/tb/next_pdf", mainLeft + 80.0f, cy - 18.0f,
                       {.icon = "chevron_right", .size = 36, .radius = 18.0f,
                        .iconColor = (nextPdfIdx >= 0) ? Rgba{ink.r, ink.g, ink.b, 0.95f} : Rgba{ink.r, ink.g, ink.b, 0.30f},
                        .zoomHover = (nextPdfIdx >= 0), .tip = (nextPdfIdx >= 0) ? "Next PDF (])" : "No next PDF"});
            leftOffset = 124.0f;
        } else if (isDocument(kind_)) {
            int prevDocIdx = -1;
            for (int i = navIndex_ - 1; i >= 0; --i) {
                if (isDocument(detectViewerKind(navList_[size_t(i)]))) { prevDocIdx = i; break; }
            }
            int nextDocIdx = -1;
            for (size_t i = size_t(navIndex_ + 1); i < navList_.size(); ++i) {
                if (isDocument(detectViewerKind(navList_[i]))) { nextDocIdx = int(i); break; }
            }

            iconButton(ui, "viewer/tb/prev_doc", mainLeft + 40.0f, cy - 18.0f,
                       {.icon = "chevron_left", .size = 36, .radius = 18.0f,
                        .iconColor = (prevDocIdx >= 0) ? Rgba{ink.r, ink.g, ink.b, 0.95f} : Rgba{ink.r, ink.g, ink.b, 0.30f},
                        .zoomHover = (prevDocIdx >= 0), .tip = (prevDocIdx >= 0) ? "Previous Document ([)" : "No previous document"});

            iconButton(ui, "viewer/tb/next_doc", mainLeft + 80.0f, cy - 18.0f,
                       {.icon = "chevron_right", .size = 36, .radius = 18.0f,
                        .iconColor = (nextDocIdx >= 0) ? Rgba{ink.r, ink.g, ink.b, 0.95f} : Rgba{ink.r, ink.g, ink.b, 0.30f},
                        .zoomHover = (nextDocIdx >= 0), .tip = (nextDocIdx >= 0) ? "Next Document (])" : "No next document"});
            leftOffset = 124.0f;
        }

        // Right tools: for a video, subtitles and sound tracks (fill & fullscreen live in bottom-right island)
        SkRect subsBtn = SkRect::MakeEmpty(), audioBtn = SkRect::MakeEmpty();
        std::vector<media::Track> subTracks, audTracks;
        float rightToolsLeft = mainRight;
        if (kind_ == "video") {
            subTracks = this->subTracks();
            audTracks = audioTracks();
            float bx = mainRight - 36.0f;
            if (sideSubs_ > 0 || !subTracks.empty()) {
                const std::string sid = player_ ? player_->state().sid : std::string();
                const bool showing = subsOn_ && !sid.empty() && sid != "no" && sid != "false";
                const bool menu = subTracks.size() > 1 || sideSubs_ > 1;
                subsBtn = SkRect::MakeXYWH(bx, tbY + cy - 18.0f, 36.0f, 36.0f);
                iconButton(ui, "viewer/tb/subs", bx, cy - 18.0f,
                           {.icon = showing ? "subtitles" : "subtitles_off",
                            .variant = (showing || trackMenu_ == 1) ? Variant::Filled : Variant::Standard, .size = 36, .radius = 18.0f,
                            .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true,
                            .tip = trackMenu_ == 1 ? "" : menu ? "Subtitles" : (subsOn_ ? "Hide subtitles" : "Show subtitles")});
                bx -= 40.0f;
            }
            if (audTracks.size() > 1) {
                audioBtn = SkRect::MakeXYWH(bx, tbY + cy - 18.0f, 36.0f, 36.0f);
                iconButton(ui, "viewer/tb/audio", bx, cy - 18.0f,
                           {.icon = "audiotrack", .variant = trackMenu_ == 2 ? Variant::Filled : Variant::Standard,
                            .size = 36, .radius = 18.0f, .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true,
                            .tip = trackMenu_ == 2 ? "" : "Sound track"});
                bx -= 40.0f;
            }
            rightToolsLeft = bx + 40.0f;
            trackBtnBox_ = trackMenu_ == 1 ? subsBtn : trackMenu_ == 2 ? audioBtn : SkRect::MakeEmpty();
            if (trackMenu_ && trackBtnBox_.isEmpty()) trackMenu_ = 0;
        } else if (kind_ != "audio") {
            // Fullscreen button in the top bar for images/PDFs/documents
            rightToolsLeft = mainRight - 36.0f;
            iconButton(ui, "viewer/tb/fs", mainRight - 36.0f, cy - 18.0f,
                       {.icon = fullscreen_ ? "fullscreen_exit" : "fullscreen", .size = 36, .radius = 18.0f,
                        .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true,
                        .tip = gallery_ ? "Leave full screen (Esc)" : fullscreen_ ? "Exit fullscreen (F)" : "Fullscreen (F)"});
        }

        // Center tools (Zoom & Rotate & OCR for image / PDF / documents)
        float titleMaxRight = rightToolsLeft - 12.0f;
        if (kind_ == "image") {
            const float toolsW = 220.0f;
            float toolX = std::clamp(float(winW) / 2.0f - toolsW / 2.0f, mainLeft + leftOffset + 80.0f, rightToolsLeft - 8.0f - toolsW);
            titleMaxRight = std::min(titleMaxRight, toolX - 12.0f);
            iconButton(ui, "viewer/tb/zoom_out", toolX, cy - 18.0f,
                       {.icon = "zoom_out", .size = 36, .radius = 18.0f,
                        .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true, .tip = "Zoom out (-)"});

            std::string zoomStr = std::to_string(int(std::round(scale_ * 100.0f))) + "%";
            pillButton(ui, "viewer/tb/zoom_reset", toolX + 40.0f, cy - 16.0f,
                       {.text = zoomStr, .variant = PillVariant::Tonal, .compact = true});

            iconButton(ui, "viewer/tb/zoom_in", toolX + 104.0f, cy - 18.0f,
                       {.icon = "zoom_in", .size = 36, .radius = 18.0f,
                        .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true, .tip = "Zoom in (+)"});

            iconButton(ui, "viewer/tb/rotate", toolX + 144.0f, cy - 18.0f,
                       {.icon = "rotate_right", .size = 36, .radius = 18.0f,
                        .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true, .tip = "Rotate (R)"});

            iconButton(ui, "viewer/tb/ocr", toolX + 184.0f, cy - 18.0f,
                       {.icon = "document_scanner", .variant = ocrSelecting_ ? Variant::Filled : Variant::Standard,
                        .size = 36, .radius = 18.0f, .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f},
                        .zoomHover = true, .tip = "OCR Text (T)"});
        } else if (kind_ == "pdf") {
            const bool hasToc = !pdfToc_.empty();
            float toolsW = 340.0f + (hasToc ? 40.0f : 0.0f);
            float toolX = std::clamp(float(winW) / 2.0f - toolsW / 2.0f, mainLeft + leftOffset + 60.0f, rightToolsLeft - 8.0f - toolsW);
            titleMaxRight = std::min(titleMaxRight, toolX - 12.0f);

            // Page navigation
            iconButton(ui, "viewer/tb/page_prev", toolX, cy - 18.0f,
                       {.icon = "keyboard_arrow_left", .size = 36, .radius = 18.0f,
                        .iconColor = (pdfCurrentPage_ > 1) ? Rgba{ink.r, ink.g, ink.b, 0.95f} : Rgba{ink.r, ink.g, ink.b, 0.30f},
                        .zoomHover = (pdfCurrentPage_ > 1), .tip = "Previous page (PgUp / Up)"});
            toolX += 40.0f;

            std::string pagePillStr = std::to_string(pdfCurrentPage_) + " / " + std::to_string(pdfPageCount_);
            pillButton(ui, "viewer/tb/page_num", toolX, cy - 16.0f,
                       {.text = pagePillStr, .variant = PillVariant::Tonal, .compact = true});
            toolX += 68.0f;

            iconButton(ui, "viewer/tb/page_next", toolX, cy - 18.0f,
                       {.icon = "keyboard_arrow_right", .size = 36, .radius = 18.0f,
                        .iconColor = (pdfCurrentPage_ < pdfPageCount_) ? Rgba{ink.r, ink.g, ink.b, 0.95f} : Rgba{ink.r, ink.g, ink.b, 0.30f},
                        .zoomHover = (pdfCurrentPage_ < pdfPageCount_), .tip = "Next page (PgDn / Down)"});
            toolX += 44.0f;

            // Zoom out, Zoom pill, Zoom in
            iconButton(ui, "viewer/tb/zoom_out", toolX, cy - 18.0f,
                       {.icon = "zoom_out", .size = 36, .radius = 18.0f,
                        .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true, .tip = "Zoom out (-)"});
            toolX += 40.0f;

            std::string zoomStr = std::to_string(int(std::round(scale_ * 100.0f))) + "%";
            pillButton(ui, "viewer/tb/zoom_reset", toolX, cy - 16.0f,
                       {.text = zoomStr, .variant = PillVariant::Tonal, .compact = true});
            toolX += 64.0f;

            iconButton(ui, "viewer/tb/zoom_in", toolX, cy - 18.0f,
                       {.icon = "zoom_in", .size = 36, .radius = 18.0f,
                        .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true, .tip = "Zoom in (+)"});
            toolX += 40.0f;

            // Rotate
            iconButton(ui, "viewer/tb/rotate", toolX, cy - 18.0f,
                       {.icon = "rotate_right", .size = 36, .radius = 18.0f,
                        .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true, .tip = "Rotate (R)"});
            toolX += 40.0f;

            // Contents (if present)
            if (hasToc) {
                iconButton(ui, "viewer/tb/contents", toolX, cy - 18.0f,
                           {.icon = "menu_book", .variant = pdfTocOpen_ ? Variant::Filled : Variant::Standard,
                            .size = 36, .radius = 18.0f, .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f},
                            .zoomHover = true, .tip = "Table of Contents"});
                toolX += 40.0f;
            }

            // OCR
            iconButton(ui, "viewer/tb/ocr", toolX, cy - 18.0f,
                       {.icon = "document_scanner", .variant = ocrSelecting_ ? Variant::Filled : Variant::Standard,
                        .size = 36, .radius = 18.0f, .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f},
                        .zoomHover = true, .tip = "OCR Text (T)"});
        } else if (isDocument(kind_)) {
            const float toolsW = (kind_ == "markdown" ? 220.0f : 180.0f);
            float toolX = std::clamp(float(winW) / 2.0f - toolsW / 2.0f, mainLeft + leftOffset + 60.0f, rightToolsLeft - 8.0f - toolsW);
            titleMaxRight = std::min(titleMaxRight, toolX - 12.0f);

            if (kind_ == "markdown") {
                iconButton(ui, "viewer/tb/md_view_mode", toolX, cy - 18.0f,
                           {.icon = docMdFormatted_ ? "code" : "menu_book",
                            .variant = docMdFormatted_ ? Variant::Filled : Variant::Standard,
                            .size = 36, .radius = 18.0f, .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f},
                            .zoomHover = true,
                            .tip = docMdFormatted_ ? "View Raw Source (Ctrl+M)" : "View Formatted Markdown (Ctrl+M)"});
                toolX += 40.0f;
            }

            iconButton(ui, "viewer/tb/doc_zoom_out", toolX, cy - 18.0f,
                       {.icon = "zoom_out", .size = 36, .radius = 18.0f,
                        .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true, .tip = "Decrease font size (-)"});
            toolX += 40.0f;

            std::string fontPillStr = std::to_string(int(docFontSize_)) + " px";
            pillButton(ui, "viewer/tb/doc_zoom_reset", toolX, cy - 16.0f,
                       {.text = fontPillStr, .variant = PillVariant::Tonal, .compact = true});
            toolX += 64.0f;

            iconButton(ui, "viewer/tb/doc_zoom_in", toolX, cy - 18.0f,
                       {.icon = "zoom_in", .size = 36, .radius = 18.0f,
                        .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true, .tip = "Increase font size (+)"});
            toolX += 40.0f;

            iconButton(ui, "viewer/tb/doc_copy", toolX, cy - 18.0f,
                       {.icon = "content_copy", .size = 36, .radius = 18.0f,
                        .iconColor = Rgba{ink.r, ink.g, ink.b, 0.95f}, .zoomHover = true,
                        .tip = "Copy text / selection (Ctrl+C)"});
        }

        // Filename and counter (clipped cleanly before center/right tools)
        const float titleX = mainLeft + leftOffset;
        const float titleAvailW = std::max(0.0f, titleMaxRight - titleX);
        if (titleAvailW > 12.0f) {
            std::string fname = std::filesystem::path(currentPath_).filename().string();
            std::string counterStr = "";
            if (isDocument(kind_)) {
                counterStr = std::to_string(docLineCount_) + " lines";
                std::error_code ec;
                auto fsz = std::filesystem::file_size(currentPath_, ec);
                if (!ec) {
                    if (fsz < 1024) counterStr += " • " + std::to_string(fsz) + " B";
                    else if (fsz < 1024 * 1024) counterStr += " • " + std::to_string(fsz / 1024) + " KB";
                    else counterStr += " • " + std::to_string(fsz / (1024 * 1024)) + " MB";
                }
                if (kind_ == "markdown") {
                    counterStr += (docMdFormatted_ ? " • Formatted" : " • Raw");
                }
            } else if (navIndex_ >= 0 && !navList_.empty()) {
                counterStr = std::to_string(navIndex_ + 1) + " of " + std::to_string(navList_.size());
            }
            const float titleBase = midBaseline(ui, type::titleSmall, 6.0f, 20.0f);
            text(ui, elided(ui, fname, type::titleSmall, titleAvailW), titleX, titleBase, type::titleSmall, Rgba{ink.r, ink.g, ink.b, 0.95f});

            if (!counterStr.empty()) {
                const float counterBase = midBaseline(ui, type::labelSmall, 26.0f, 16.0f);
                text(ui, elided(ui, counterStr, type::labelSmall, titleAvailW), titleX, counterBase, type::labelSmall, Rgba{ink.r, ink.g, ink.b, 0.65f});
            }
        }
    }

    // The subtitles / sound tracks menu, under its toolbar button
    if (trackMenu_ && kind_ == "video" && chromeT > 0.001f && !trackBtnBox_.isEmpty()) {
        struct Row { std::string id, label; bool checked; };
        std::vector<Row> rows;
        if (trackMenu_ == 1) {
            const bool off = subSid_ == "no";
            rows.push_back({"viewer/sid/no", "Off", off});
            const auto subs = subTracks();
            const std::string cur = player_ ? player_->state().sid : std::string();
            for (size_t i = 0; i < subs.size(); ++i) {
                const std::string sid = std::to_string(subs[i].id);
                rows.push_back({"viewer/sid/" + sid, viewerTrackName(subs[i], "Subtitles"), !off && cur == sid});
            }
        } else {
            const auto aud = audioTracks();
            for (size_t i = 0; i < aud.size(); ++i) {
                const bool cur = aid_ ? aud[i].id == aid_ : (i == 0);
                rows.push_back({"viewer/aid/" + std::to_string(aud[i].id), viewerTrackName(aud[i], "Track"), cur});
            }
        }
        const float rowH = 36.0f, menuW = 240.0f, pad = 6.0f;
        const float menuH = rowH * float(rows.size()) + 2.0f * pad;
        const float mx = std::clamp(trackBtnBox_.centerX() - menuW / 2.0f, 16.0f, float(winW) - 16.0f - menuW);
        const float my = std::max(tbRect.fBottom + 8.0f, trackBtnBox_.fBottom + 8.0f);
        trackMenuBox_ = SkRect::MakeXYWH(mx, my, menuW, menuH);
        menuCard(ui, "viewer/track_menu", {mx, my, menuW, menuH}, radiusMd);
        for (size_t i = 0; i < rows.size(); ++i)
            menuRow(ui, {mx + pad, my + pad + rowH * float(i), menuW - 2.0f * pad, rowH},
                    {.id = rows[i].id, .label = rows[i].label, .checked = rows[i].checked});
    } else {
        trackMenuBox_.setEmpty();
    }

    // 7. Table of Contents drawer for PDF (if open and TOC present)
    if (kind_ == "pdf" && !pdfToc_.empty() && tocT > 0.001f && chromeT > 0.001f) {
        const float tocTop = tbY + tbH + 12.0f;
        const float tocH = float(winH) - tocTop - 24.0f;

        // Slide in from left with tocT
        const float closedX = -tocW - 16.0f;
        const float openX = 16.0f;
        const float curX = closedX + (openX - closedX) * tocT;

        SkRect tocRect = SkRect::MakeXYWH(curX, tocTop, tocW, tocH);
        const float tocRadius = std::min(ui.windowRadius(), 16.0f);
        SkRRect rtoc = SkRRect::MakeRectXY(tocRect, tocRadius, tocRadius);

        // The system's glass, with the theme's lens (ui/glass_panel.hpp).
        drawGlassPanel(canvas, rtoc, theme, viewerGlass(tocT, 0.55f));

        // Header: "Contents" + count badge + close button
        const float hBase = midBaseline(ui, type::titleSmall, tocRect.fTop + 10.0f, 26.0f);
        text(ui, "Contents", tocRect.fLeft + 16.0f, hBase, type::titleSmall, Rgba{ink.r, ink.g, ink.b, 0.95f});

        std::string countStr = std::to_string(pdfToc_.size()) + " sections";
        SkRect countPill = SkRect::MakeXYWH(tocRect.fLeft + 94.0f, tocRect.fTop + 13.0f, 78.0f, 20.0f);
        SkPaint countPillBg;
        countPillBg.setAntiAlias(true);
        countPillBg.setColor(SkColorSetARGB(40, inkC, inkC, inkC));
        canvas->drawRoundRect(countPill, 10.0f, 10.0f, countPillBg);
        const float countBase = midBaseline(ui, type::labelSmall, countPill.fTop, countPill.height());
        text(ui, countStr, countPill.centerX(), countBase, type::labelSmall, Rgba{ink.r, ink.g, ink.b, 0.70f}, Align::Center);

        iconButton(ui, "viewer/toc/close", tocRect.fRight - 38.0f, tocRect.fTop + 8.0f,
                   {.icon = "close", .size = 30, .radius = 15.0f, .iconColor = Rgba{ink.r, ink.g, ink.b, 0.85f},
                    .zoomHover = true, .tip = "Close outline (Esc)"});

        SkPaint sepPaint;
        sepPaint.setColor(SkColorSetARGB(30, inkC, inkC, inkC));
        canvas->drawLine(tocRect.fLeft + 14.0f, tocRect.fTop + 46.0f, tocRect.fRight - 14.0f, tocRect.fTop + 46.0f, sepPaint);

        SkRect listClip = SkRect::MakeLTRB(tocRect.fLeft, tocRect.fTop + 50.0f, tocRect.fRight, tocRect.fBottom - 10.0f);
        canvas->save();
        canvas->clipRect(listClip);

        float itemY = listClip.fTop - pdfTocScrollY_;
        const float rowH = 42.0f;
        for (size_t i = 0; i < pdfToc_.size(); ++i) {
            const auto &item = pdfToc_[i];
            if (itemY + rowH >= listClip.fTop && itemY <= listClip.fBottom) {
                SkRect rowRect = SkRect::MakeXYWH(tocRect.fLeft + 8.0f, itemY, tocRect.width() - 16.0f, rowH);
                bool isCurrent = (item.page == pdfCurrentPage_);
                std::string itemId = "viewer/toc/i" + std::to_string(i);

                bool hovered = ui.hit(itemId, Box{rowRect.fLeft, rowRect.fTop, rowRect.width(), rowRect.height()}, 8.0f);
                if (hovered || isCurrent) {
                    SkRRect rrow = SkRRect::MakeRectXY(rowRect, 8.0f, 8.0f);
                    SkPaint rowBg;
                    rowBg.setAntiAlias(true);
                    if (isCurrent) {
                        rowBg.setColor(SkColorSetARGB(60, 64, 150, 255));
                    } else {
                        rowBg.setColor(SkColorSetARGB(30, inkC, inkC, inkC));
                    }
                    canvas->drawRRect(rrow, rowBg);
                }

                // Active section accent bar on left edge
                if (isCurrent) {
                    SkRect activeBar = SkRect::MakeXYWH(rowRect.fLeft + 3.0f, rowRect.fTop + 8.0f, 3.5f, rowH - 16.0f);
                    SkPaint activeP;
                    activeP.setAntiAlias(true);
                    activeP.setColor(SkColorSetARGB(240, 64, 150, 255));
                    canvas->drawRoundRect(activeBar, 1.75f, 1.75f, activeP);
                }

                // Page badge pill on right edge
                SkRect badgeRect = SkRect::MakeXYWH(rowRect.fRight - 46.0f, rowRect.centerY() - 11.0f, 38.0f, 22.0f);
                SkPaint badgeBg;
                badgeBg.setAntiAlias(true);
                badgeBg.setColor(isCurrent ? SkColorSetARGB(80, 64, 150, 255) : SkColorSetARGB(30, inkC, inkC, inkC));
                canvas->drawRoundRect(badgeRect, 6.0f, 6.0f, badgeBg);

                const float badgeBase = midBaseline(ui, type::labelSmall.tnum(), badgeRect.fTop, badgeRect.height());
                std::string pStr = std::to_string(item.page);
                text(ui, pStr, badgeRect.centerX(), badgeBase, type::labelSmall.tnum(),
                     isCurrent ? Rgba{0.45f, 0.75f, 1.0f, 1.0f} : Rgba{ink.r, ink.g, ink.b, 0.80f}, Align::Center);

                // Section title with indentation and safe clipping so it never bleeds over page badge
                float indent = std::clamp(float(item.level) * 14.0f, 0.0f, 42.0f);
                float titleX = rowRect.fLeft + 14.0f + indent;
                if (badgeRect.fLeft - 8.0f > titleX) {
                    SkRect titleClip = SkRect::MakeLTRB(titleX, rowRect.fTop, badgeRect.fLeft - 8.0f, rowRect.fBottom);
                    canvas->save();
                    canvas->clipRect(titleClip);
                    const float textBase = midBaseline(ui, type::bodyMedium, rowRect.fTop, rowRect.height());
                    text(ui, item.title, titleX, textBase,
                         type::bodyMedium, isCurrent ? Rgba{0.5f, 0.8f, 1.0f, 1.0f} : Rgba{ink.r, ink.g, ink.b, 0.92f});
                    canvas->restore();
                }
            }
            itemY += rowH;
        }

        // Custom subtle scrollbar indicator
        const float totalListH = float(pdfToc_.size()) * rowH;
        if (totalListH > listClip.height()) {
            const float maxScroll = totalListH - listClip.height();
            const float trackH = listClip.height();
            const float thumbH = std::max(28.0f, trackH * (trackH / totalListH));
            const float thumbY = listClip.fTop + (pdfTocScrollY_ / maxScroll) * (trackH - thumbH);
            SkRect thumbRect = SkRect::MakeXYWH(tocRect.fRight - 6.0f, thumbY, 3.0f, thumbH);
            SkPaint thumbPaint;
            thumbPaint.setAntiAlias(true);
            thumbPaint.setColor(SkColorSetARGB(80, inkC, inkC, inkC));
            canvas->drawRoundRect(thumbRect, 1.5f, 1.5f, thumbPaint);
        }

        canvas->restore();
    }

    // 8. "Copied to clipboard" Toast notification
    if (docCopiedToast_ && nowMs - docCopiedToastMs_ < 2000) {
        const float toastW = 180.0f;
        const float toastH = 38.0f;
        const float toastX = (float(winW) - toastW) / 2.0f;
        const float toastY = float(winH) - 80.0f;
        SkRect toastRect = SkRect::MakeXYWH(toastX, toastY, toastW, toastH);
        SkPaint toastBg;
        toastBg.setColor(SkColorSetARGB(235, 30, 31, 35));
        toastBg.setAntiAlias(true);
        canvas->drawRoundRect(toastRect, 19.0f, 19.0f, toastBg);

        SkPaint toastStroke;
        toastStroke.setStyle(SkPaint::kStroke_Style);
        toastStroke.setStrokeWidth(1.0f);
        toastStroke.setColor(SkColorSetARGB(60, 255, 255, 255));
        canvas->drawRoundRect(toastRect, 19.0f, 19.0f, toastStroke);

        glyph(ui, "check", toastX + 22.0f, toastY + 19.0f, 18.0f, Rgba{0.3f, 0.85f, 0.45f, 1.0f});
        const float toastBase = midBaseline(ui, type::labelMedium, toastY, toastH);
        text(ui, "Copied to clipboard", toastX + 38.0f, toastBase, type::labelMedium, Rgba{1.f, 1.f, 1.f, 0.95f});
    }
}

} // namespace files
