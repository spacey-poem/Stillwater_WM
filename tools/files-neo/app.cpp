#include "util/config.hpp"
#include "app.hpp"
#include "ui/kit/menu_motion.hpp"
#include "fsguard.hpp"
#include "spawn.hpp"
#include "stall_reporter.hpp"
#include "tracker_index.hpp"
#include "util/appimage.hpp"
#include <functional>
#include <fcntl.h>
#include "include/core/SkFont.h"
#include <cstring>
#include <thread>
#include <sys/stat.h>
#include "include/gpu/ganesh/GrDirectContext.h"
#include "include/core/SkRRect.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkSurface.h"
#include "include/core/SkImage.h"

#include <chrono>
#include <cstdio>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <stdexcept>
#include <unordered_map>

namespace files {
using namespace kit;

namespace {
void timer(int fd, int ms, bool repeat = false) {
    itimerspec t{};
    if (ms) t.it_value = {ms / 1000, (ms % 1000) * 1000000L};
    if (repeat) t.it_interval = t.it_value;
    timerfd_settime(fd, 0, &t, nullptr);
}
void drain(int fd) {
    uint64_t n;
    while (read(fd, &n, sizeof(n)) > 0) {}
}
// dir is ancestor or inside it (a path-component boundary: /run/media/usb is not under /run/media/us)
bool isUnder(const std::string &dir, const std::string &ancestor) {
    if (ancestor.empty()) return false;
    return dir == ancestor || (dir.size() > ancestor.size() && dir.compare(0, ancestor.size(), ancestor) == 0 &&
                               (ancestor.back() == '/' || dir[ancestor.size()] == '/'));
}

bool itemOrFsIsDir(const std::vector<FileItem> &items, const std::string &p) {
    for (const auto &it : items) {
        if (it.path == p) return it.isDir;
    }
    return fsguard::isDir(p, 500);
}
}  // namespace

App::App(bool debug, StartOptions opts)
    : wl_(opts.pick ? opts.pick->parent : std::string()), egl_(wl_), input_(wl_), dnd_(wl_),
      registry_(createPluginRegistry()),
      waker_([] {
          auto w = std::make_shared<Waker>();
          w->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
          return w;
      }()),
      mediaViewer_(thumbCache_,
                   wakeFn(),
                   [this](const std::string &path) {
                       clearSelection();
                       selectedPaths_.insert(path);
                       const auto &items = fsModel_.items();
                       for (size_t i = 0; i < items.size(); ++i) {
                           if (items[i].path == path) {
                               selectedItem_ = int(i);
                               break;
                           }
                       }
                       dirty_ = true;
                   },
                   [this](const std::string &path) { trashPaths({path}); }),
      transfers_(wakeFn()),
      debug_(debug) {
    caretFd_ = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (caretFd_ < 0) throw std::runtime_error("Cannot create caret timer");

    wakeFd_ = waker_->fd;  // owned by waker_
    if (wakeFd_ >= 0) thumbCache_.setWakeCallback(wakeFn());

    setupInotify();
    loadThemeConfig();
    installer_.sync();  // AppImages put into ~/Applications while no window was open, or gone from it

    automounter_ = std::make_unique<Automounter>(wakeFn());
    registry_.setWakeCallback(wakeFn());
    registry_.setNavigateCallback([this](const std::string &path) { navigateTo(path); });
    fsModel_.setWakeCallback(wakeFn());
    navTree_ = std::make_unique<NavTree>(wakeFn());
    fsModel_.setPluginRegistry(&registry_);
    fsModel_.setArchiveWasm(&archiveWasm_);
    fsModel_.setStacks(&stacks_);
    auto initialPages = registry_.allSettingsPages();
    if (!initialPages.empty()) activeSettingsPage_ = initialPages[0].second.id;

    applyPrefs();
    savedPrefs_ = currentPrefs().serialize();
    // Where the window's thread is stuck if it stops answering (stall_reporter.hpp)
    stall::start("files-neo", 3000, 10000);

    pick_ = std::move(opts.pick);
    pickFd_ = opts.pickFd;
    std::string start = opts.path.empty() ? "recent:///" : FsModel::expandHome(opts.path);
    if (pick_) start = pick_->folder.empty() ? FsModel::getHomeDir() : pick_->folder;
    else if (!opts.select.empty()) start = std::filesystem::path(opts.select[0]).parent_path().string();
    navigateTo(start);
    if (pick_ && currentPath_.empty()) navigateTo(FsModel::getHomeDir());
    if (!opts.select.empty()) selectPaths(opts.select);
    if (opts.details && selectedItem_ >= 0) openPage(selectedItem_, false);  // its page holds what it is
    if (pick_) setupPicker();

    wl_.changed = [this] {
        mediaViewer_.syncFullscreen(wl_.fullscreen);
        dirty_ = true;
        frameDamage_.invalidate();
    };
    mediaViewer_.setHeroRectCallback([this](const std::string &path, kit::Box &out) {
        auto it = heroRects_.find(path);
        if (it == heroRects_.end()) return false;
        out = it->second;
        return true;
    });
    mediaViewer_.setFullscreenToggleCallback([this](bool) {
        wl_.fullscreenToggle();
    });
    mediaViewer_.setIdleInhibitCallback([this](bool on) {
        wl_.inhibitIdle(on);
    });
    wmMenu_.setCallbacks(
        [this](const std::string &id) { runInternalMenuAction(id); },
        [this](const std::string &query) {
            filterEdit_.text = query;
            filterEdit_.cursor = query.size();
            filterEdit_.all = false;
            dirty_ = true;
        });

    input_.motion = [this](double x, double y) {
        onMotion(x, y, true);
    };

    dnd_.enter = [this](double, double) { dropOver_ = true; dirty_ = true; };
    dnd_.motion = [this](double x, double y) -> uint32_t {
        px_ = x; py_ = y;
        if (mediaViewer_.isOpen() || settingsOpen_) { dropTarget_ = {}; return 0; }
        const bool effectiveOpen = sidebarOpen_ && !sidebarAutoCollapsed();
        const bool hover = !effectiveOpen && x >= 0 && x < sidebarW_ && y >= kTitlebarH && y < wl_.height;
        if (hover != sidebarHover_) { sidebarHover_ = hover; dirty_ = true; }
        const auto t = dropTargetAt(float(x), float(y));
        if (t.kind != dropTarget_.kind || t.path != dropTarget_.path) { dropTarget_ = t; dirty_ = true; }
        return dropAction(t);
    };
    dnd_.leave = [this] {
        dropOver_ = false;
        dropTarget_ = {};
        if (sidebarHover_) sidebarHover_ = false;
        dirty_ = true;
    };
    dnd_.drop = [this](double, double, std::vector<std::string> paths, uint32_t action) {
        const auto t = dropTarget_;
        dropOver_ = false;
        dropTarget_ = {};
        if (sidebarHover_) sidebarHover_ = false;
        dirty_ = true;
        return performDrop(t, std::move(paths), action == wl::Dnd::kMove);
    };
    dnd_.sourceEnded = [this] {
        dragOut_ = false;
        dragPending_ = false;
        dragPaths_.clear();
        dropTarget_ = {};
        dirty_ = true;
    };

    input_.leave = [this] {
        ui_.pointerLeave();
        sidebarSuppressHover_ = false;
        if (sidebarHover_) { sidebarHover_ = false; dirty_ = true; }
        if (panelDragging_) { panelDragging_ = false; panelDragMoved_ = false; dirty_ = true; }
        if (folderScrollDragging_) {
            folderScrollDragging_ = false;
            folderScrollTarget_ = snapFolderScroll(folderScroll_);
            folderScrollAnimating_ = (std::abs(folderScrollTarget_ - folderScroll_) > 0.001f);
            dirty_ = true;
        }
        if (banding_ || bandDragPending_) { banding_ = false; bandDragPending_ = false; dirty_ = true; }
        dirty_ = true;
    };

    input_.button = [this](uint32_t b, bool down, uint32_t serial) {
        if (Ui::setTouchOnly(false)) dirty_ = true;
        if (down) kbPointer();
        onButton(b, down, serial);
    };
    input_.scroll = [this](double dx, double dy, int vx, int vy, uint32_t src, bool stop) {
        scroll(dx, dy, vx, vy, src, stop);
    };
    input_.touchDown = [this](int32_t id, double x, double y, uint32_t serial) {
        if (Ui::setTouchOnly(true)) dirty_ = true;
        if (sidebarHover_) { sidebarHover_ = false; dirty_ = true; }
        applyTouch(touchHand_.down(id, x, y, monoMs(), serial, touchGrabAt(x, y)));
    };
    input_.touchMotion = [this](int32_t id, double x, double y) {
        applyTouch(touchHand_.motion(id, x, y, monoMs()));
    };
    input_.touchUp = [this](int32_t id) {
        applyTouch(touchHand_.up(id, monoMs()));
    };
    input_.touchCancel = [this] {
        applyTouch(touchHand_.cancel());
    };
    input_.pinchBegin = [this](uint32_t) {
        if (mediaViewer_.isOpen()) {
            mediaViewer_.pinchBegin();
            dirty_ = true;
        }
    };
    input_.pinchUpdate = [this](double scale, double dx, double dy) {
        if (mediaViewer_.isOpen()) {
            mediaViewer_.pinchUpdate(scale, dx, dy);
            dirty_ = true;
        }
    };
    input_.pinchEnd = [this](bool cancelled) {
        if (mediaViewer_.isOpen()) {
            mediaViewer_.pinchEnd(cancelled);
            dirty_ = true;
        }
    };
    input_.modsChanged = [this] { if (contextMenuOpen_ || selectionCount() > 0 || page_.open) dirty_ = true; };  // Move to trash / Delete permanently follow Shift
    input_.key = [this](uint32_t sym, uint32_t mods, const std::string &s) { key(sym, mods, s); };

    input_.edit = [this](const std::string &s, const std::string &, uint32_t before, uint32_t after) {
        if (!registry_.empty() && registry_.hasOverlay()) {
            if (registry_.textInput(s)) {
                dirty_ = true;
                return;
            }
        }
        if (settingsOpen_) {
            if (auto *p = registry_.findPluginForPage(activeSettingsPage_)) {
                if (p->settingsTextInput(s, activeSettingsPage_)) {
                    dirty_ = true;
                    return;
                }
            }
        }
        if (!focus_) return;
        if (focus_ == 3) {
            if (!s.empty()) commentEdit_.insert(s, monoMs());
            dirty_ = true;
            return;
        }
        if (focus_ == 10) {
            if (!s.empty()) page_.docUi.note.insert(s, monoMs());
            dirty_ = true;
            return;
        }
        auto &e = editFor(focus_);
        const size_t start = e.cursor - std::min(size_t(before), e.cursor);
        const size_t end = std::min(e.text.size(), e.cursor + size_t(after));
        e.text.erase(start, end - start); e.cursor = start;
        if (!s.empty()) e.insert(s, monoMs());
        dirty_ = true;
    };
}

App::~App() {
    finishPick(false);  // closed without an answer (a picker): cancelled
    commitComment();
    if (focus_ == 10) docCommitNote();  // a document page's note being written
    pageVideoStop(true);                // where a video on its page was left
    if (const Prefs p = currentPrefs(); p.serialize() != savedPrefs_) p.save();
    // Running copies stop at their next block (~Transfers; their threads hold only their job and waker_)
    if (caretFd_ >= 0) close(caretFd_);
    if (inotifyWd_ >= 0 && inotifyFd_ >= 0) inotify_rm_watch(inotifyFd_, inotifyWd_);
    if (inotifyFd_ >= 0) close(inotifyFd_);
    if (inotifyDebounceFd_ >= 0) close(inotifyDebounceFd_);
    if (mountsFd_ >= 0) close(mountsFd_);
}

void App::commitComment() {
    if (!commentTargetFile_.empty() && commentEdit_.text() != currentComment_) {
        if (FsModel::writeComment(commentTargetFile_, commentEdit_.text())) {
            currentComment_ = commentEdit_.text();
            details_.invalidate();  // its cached comment is the old one
        }
    }
}

// ── Preferences ──
Prefs App::currentPrefs() const {
    Prefs p;
    p.viewMode = viewMode_;
    p.recentViewMode = recentViewMode_;
    p.zoom = zoom_;
    p.showHidden = showHidden_;
    switch (fsModel_.sortKey()) {
    case FsModel::SortKey::Modified: p.sortKey = "modified"; break;
    case FsModel::SortKey::Size: p.sortKey = "size"; break;
    case FsModel::SortKey::Kind: p.sortKey = "kind"; break;
    default: p.sortKey = "name"; break;
    }
    p.sortDescending = fsModel_.isDescending();
    switch (groupMode_) {
    case GroupMode::Modified: p.groupBy = "modified"; break;
    case GroupMode::Size: p.groupBy = "size"; break;
    case GroupMode::Type: p.groupBy = "type"; break;
    default: p.groupBy = "none"; break;
    }
    p.detailsPane = panelOpen_;
    p.paneWidth = panelTargetW_;
    p.sidebar = sidebarOpen_;
    p.toggleSelect = toggleSelect_;
    p.extractToFolder = extractToFolder_;
    p.windowsRunner = windowsRunner_;
    p.currentStack = currentStack_;
    return p;
}

void App::applyPrefs() {
    const Prefs p = Prefs::load();
    viewMode_ = p.viewMode;
    recentViewMode_ = p.recentViewMode;
    zoom_ = p.zoom;
    showHidden_ = p.showHidden;
    const FsModel::SortKey key = p.sortKey == "modified" ? FsModel::SortKey::Modified
                               : p.sortKey == "size" ? FsModel::SortKey::Size
                               : p.sortKey == "kind" ? FsModel::SortKey::Kind : FsModel::SortKey::Name;
    fsModel_.setSort(key, p.sortDescending);
    groupMode_ = p.groupBy == "modified" ? GroupMode::Modified : p.groupBy == "size" ? GroupMode::Size
               : p.groupBy == "type" ? GroupMode::Type : GroupMode::None;
    panelOpen_ = p.detailsPane;
    panelW_ = panelTargetW_ = p.paneWidth;
    sidebarOpen_ = p.sidebar;
    extractToFolder_ = p.extractToFolder;
    windowsRunner_ = p.windowsRunner;
    currentStack_ = p.currentStack;
    toggleSelect_ = p.toggleSelect;
    sidebarW_ = contentLeft_ = sidebarOpen_ ? kSidebarFull : kSidebarRail;
}

// A change is written a second after it settles (a pane being dragged wider writes once)
void App::notePrefs() {
    // Settings writes toggleSelect into the same file: pick it up so our save never undoes it
    static int64_t checked = 0;
    if (const auto t = monoMs(); t - checked > 500) {
        checked = t;
        const bool v = Prefs::load().toggleSelect;
        if (v != toggleSelect_) { toggleSelect_ = v; savedPrefs_ = currentPrefs().serialize(); }
    }
    const std::string now = currentPrefs().serialize();
    if (now == savedPrefs_) { prefsDue_ = 0; return; }
    static std::string pending;
    if (now != pending) { pending = now; prefsDue_ = monoMs() + 1000; return; }
    if (prefsDue_ && monoMs() >= prefsDue_ && !panelDragging_) {
        if (currentPrefs().save()) savedPrefs_ = now;
        prefsDue_ = 0;
    }
}

void App::zoomBy(float step) {
    const float z = std::clamp(std::round((zoom_ + step) * 10.f) / 10.f, 0.6f, 2.4f);
    if (z == zoom_) return;
    zoom_ = z;
    if (selectedItem_ >= 0) ensureItemVisible(selectedItem_);
    setFolderScrollImmediate(folderScroll_);
    dirty_ = true;
}

// Another window, on this folder: a process of its own, as a stuck mount should cost one window
void App::newWindow() {
    char exe[4096];
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return;
    exe[n] = 0;
    const std::string where = fsModel_.isRecent() ? std::string("recent") : currentPath_;  // a stack: its address
    if (!spawnDetached({exe, where})) toastError("Couldn’t open a new window");
}

void App::openFolderWindow(const std::string &path, const char *placement) {
    char exe[4096];
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return;
    exe[n] = 0;
    if (std::strcmp(placement, "auto") != 0) setLaunchPlacement(placement);  // once, for the window about to map
    if (!spawnDetached({exe, path})) toastError("Couldn’t open a new window");
}

// ── Archives ──
bool App::allArchives(const std::vector<std::string> &paths) const {
    if (paths.empty()) return false;
    for (const auto &p : paths) if (!Archives::isArchive(p)) return false;
    return true;
}

void App::browseArchive(const std::string &archive, const std::string &inner) {
    if (archiveWasm_.supports(archive)) {
        std::string cleanInner = inner;
        while (!cleanInner.empty() && cleanInner.front() == '/') cleanInner.erase(0, 1);
        pendingOpens_[archive] = {PendingOpen::Browse, cleanInner, true};
        archiveWasm_.open(archive, {ArchiveWasmHost::PendingAction::Browse, cleanInner, true, {}});
        return;
    }
    if (!Archives::available()) {
        toastError("Archives need myshell-archive (install.sh, with libfuse3) and 7-Zip (the 7zip package).");
        return;
    }
    pendingOpens_[archive] = {PendingOpen::Browse, inner, true};
    archives_.open(archive);
}

void App::extractArchives(const std::vector<std::string> &archives, bool toFolder, const std::string &dest) {
    bool anyFallback = false;
    for (const auto &a : archives) {
        if (archiveWasm_.supports(a)) {
            archiveWasm_.extract(a, "", dest, toFolder);
            continue;
        }
        anyFallback = true;
    }
    if (!anyFallback) return;
    if (!Archives::available()) {
        toastError("Extracting needs myshell-archive (install.sh, with libfuse3) and 7-Zip (the 7zip package).");
        return;
    }
    for (const auto &a : archives) {
        if (archiveWasm_.supports(a)) continue;
        pendingOpens_[a] = {PendingOpen::Extract, {}, toFolder, dest};
        archives_.open(a);
    }
}

// Extracting is copying out of the archive's folder (as the original does): the copy job's
// card, prompts, never-overwrite names and stall handling come with it
void App::extractFrom(const std::string &archive, const std::string &root, bool toFolder, const std::string &dest) {
    // "here": beside the archive, or the folder picked
    const std::string parent = !dest.empty() ? dest : std::filesystem::path(archive).parent_path().string();
    auto list = fsguard::call<std::shared_ptr<std::vector<std::string>>>(root, nullptr,
        [root] { return std::make_shared<std::vector<std::string>>(Archives::entries(root)); }, 5000);
    if (!list) { toastError("“" + std::filesystem::path(archive).filename().string() + "” isn’t responding."); return; }
    if (list->empty()) { toastInfo("“" + std::filesystem::path(archive).filename().string() + "” is empty"); return; }
    std::string into = parent;
    if (toFolder) {
        std::string made;
        if (std::string err = ops::makeFolder(parent, Archives::stem(archive), &made); !err.empty()) { toastError(err); return; }
        into = made;
    }
    transfers_.copy(*list, into, true);
    if (toFolder && parent == currentPath_) {
        fsModel_.refresh();
        selectPaths({into});
    }
    dirty_ = true;
}

void App::adoptArchives() {
    for (auto &r : archives_.poll()) {
        const std::string name = std::filesystem::path(r.archive).filename().string();
        switch (r.kind) {
        case Archives::Result::Opened: {
            if (pwDlg_.open && pwDlg_.archive == r.archive) closePasswordDialog(false);
            auto it = pendingOpens_.find(r.archive);
            if (it == pendingOpens_.end()) break;
            const PendingOpen po = it->second;
            pendingOpens_.erase(it);
            if (po.what == PendingOpen::Browse) navigateTo(r.root + po.inner);
            else extractFrom(r.archive, r.root, po.toFolder, po.dest);
            break;
        }
        case Archives::Result::OpenFailed:
            if (r.code == "password" && pendingOpens_.count(r.archive)) {
                // One dialog at a time: another archive waiting on its password is asked next
                if (pwDlg_.open && pwDlg_.archive != r.archive) {
                    if (std::find(pwWaiting_.begin(), pwWaiting_.end(), r.archive) == pwWaiting_.end()) pwWaiting_.push_back(r.archive);
                    break;
                }
                // Asked for (again, with what was wrong, when one was typed)
                if (!pwDlg_.open || pwDlg_.archive != r.archive) {
                    pwDlg_ = {};
                    pwDlg_.open = true;
                    pwDlg_.archive = r.archive;
                }
                pwDlg_.error = r.typed ? r.message : std::string();
                pwDlg_.edit.clear(monoMs());
                contextMenuOpen_ = false;
                focus(5);
                break;
            }
            pendingOpens_.erase(r.archive);
            if (pwDlg_.open && pwDlg_.archive == r.archive) closePasswordDialog(false);
            toastError(r.message);
            break;
        case Archives::Result::CloseFailed:
            toastError(r.message);
            break;
        case Archives::Result::Compressed:
            if (!r.message.empty()) { toastError(r.message); break; }
            fsModel_.refresh();
            if (std::filesystem::path(r.archive).parent_path() == std::filesystem::path(currentPath_)) selectPaths({r.archive});
            toastInfo("Made “" + name + "”");
            break;
        }
        dirty_ = true;
    }
}

void App::submitPassword() {
    if (pwDlg_.edit.text.empty()) { pwDlg_.error = "Type the archive’s password."; dirty_ = true; return; }
    pwDlg_.error.clear();
    // Kept for the archive (in the keyring) once it opens with it
    archives_.open(pwDlg_.archive, pwDlg_.edit.text);
    std::fill(pwDlg_.edit.text.begin(), pwDlg_.edit.text.end(), '\0');
    pwDlg_.edit.clear(monoMs());
    dirty_ = true;
}

void App::closePasswordDialog(bool cancelled) {
    if (cancelled) pendingOpens_.erase(pwDlg_.archive);
    pwDlg_.open = false;
    focus(0);
    dirty_ = true;
    // The next archive that wanted its password: asked again (its keyring candidates already failed)
    while (!pwWaiting_.empty()) {
        const std::string next = pwWaiting_.front();
        pwWaiting_.erase(pwWaiting_.begin());
        if (!pendingOpens_.count(next)) continue;
        pwDlg_ = {};
        pwDlg_.open = true;
        pwDlg_.archive = next;
        focus(5);
        break;
    }
}

void App::adoptWasmArchives() {
    for (auto &r : archiveWasm_.poll()) {
        const std::string name = std::filesystem::path(r.archive).filename().string();
        switch (r.kind) {
        case ArchiveWasmHost::Result::Opened: {
            auto it = pendingOpens_.find(r.archive);
            if (it == pendingOpens_.end()) break;
            const PendingOpen po = it->second;
            pendingOpens_.erase(it);
            if (po.what == PendingOpen::Browse) navigateTo(r.uri);
            break;
        }
        case ArchiveWasmHost::Result::Listed:
            if (pendingWasmListUri_ == r.uri) {
                pendingWasmListUri_.clear();
                navigateTo(r.uri);
            } else if (currentPath_ == r.uri) {
                fsModel_.load(r.uri, showHidden_);
                dirty_ = true;
            }
            break;
        case ArchiveWasmHost::Result::Peeked: {
            const std::string tmpPath = r.bytes;
            if (tmpPath.empty()) break;
            const std::string k = MediaViewer::detectViewerKind(tmpPath);
            if (MediaViewer::isSupported(k)) {
                mediaViewer_.open(tmpPath, {}, {}, false);
                dirty_ = true;
            } else {
                FsModel::openWithDefault(tmpPath);
            }
            break;
        }
        case ArchiveWasmHost::Result::Extracted:
            if (!r.ok) {
                toastError(r.message.empty() ? ("Couldn’t extract “" + name + "”.") : r.message);
            } else {
                const std::string parent = std::filesystem::path(r.bytes).parent_path().string();
                if (r.bytes == currentPath_ || parent == currentPath_) fsModel_.refresh();
                std::string note = "Extracted “" + name + "”";
                if (!r.skipped.empty()) note += " (" + std::to_string(r.skipped.size()) + " skipped)";
                toastInfo(note);
            }
            break;
        case ArchiveWasmHost::Result::Fallback: {
            // Transparent fallback to myshell-archive (encrypted, unsupported codec, trap, etc.)
            if (!Archives::available()) {
                pendingOpens_.erase(r.archive);
                toastError("“" + name + "” needs myshell-archive and 7-Zip (" + r.message + ").");
                break;
            }
            if (r.action.kind == ArchiveWasmHost::PendingAction::Browse) {
                const std::string inner = r.action.inner.empty() ? std::string() : ("/" + r.action.inner);
                pendingOpens_[r.archive] = {PendingOpen::Browse, inner, true};
                archives_.open(r.archive);
            } else {
                pendingOpens_[r.archive] = {PendingOpen::Extract, {}, r.action.toFolder, r.action.dest};
                archives_.open(r.archive);
            }
            break;
        }
        case ArchiveWasmHost::Result::Error:
            pendingOpens_.erase(r.archive);
            toastError(r.message.empty() ? ("Couldn’t read “" + name + "”.") : r.message);
            break;
        case ArchiveWasmHost::Result::Toast:
            if (r.severity >= 3) toastError(r.message);
            else toastInfo(r.message);
            break;
        case ArchiveWasmHost::Result::Verified:
            if (r.ok) toastInfo(r.message);
            else toastError(r.message);
            break;
        case ArchiveWasmHost::Result::Inspected:
            dirty_ = true;
            break;
        }
        dirty_ = true;
    }
}

void App::closeArchive() {
    if (ArchiveWasmHost::isUri(currentPath_)) {
        uint32_t h = 0;
        std::string inner;
        if (ArchiveWasmHost::parseUri(currentPath_, &h, &inner)) {
            const std::string source = archiveWasm_.sourcePathFor(h);
            archiveWasm_.close(h);
            if (!source.empty()) {
                navigateTo(std::filesystem::path(source).parent_path().string());
                selectPaths({source});
                return;
            }
        }
    }
    const std::string root = Archives::rootFor(currentPath_);
    const std::string source = Archives::sourceFor(root);
    if (root.empty() || source.empty()) return;
    navigateTo(std::filesystem::path(source).parent_path().string());
    selectPaths({source});
    archives_.close(source);
}

void App::compressPaths(const std::vector<std::string> &paths) {
    if (paths.empty()) return;
    const std::string dir = std::filesystem::path(paths[0]).parent_path().string();
    for (const auto &p : paths) {
        if (std::filesystem::path(p).parent_path().string() != dir) { toastError("Compress takes items from one folder."); return; }
    }
    // "photos.zip" for one item, "Archive.zip" for several; numbered when taken
    std::string base = paths.size() == 1 ? std::filesystem::path(paths[0]).filename().string() : std::string("Archive");
    if (paths.size() == 1) {
        if (!itemOrFsIsDir(fsModel_.items(), paths[0])) {
            const auto stemName = std::filesystem::path(paths[0]).stem().string();
            if (!stemName.empty()) base = stemName;
        }
    }
    const std::string target = dir + "/" + ops::freeName(dir, base + ".zip");
    archives_.compress(paths, target);
    toastInfo("Compressing into “" + std::filesystem::path(target).filename().string() + "”…");
}

void App::openExtractDialog(const std::vector<std::string> &archives) {
    if (archives.empty()) return;
    extractDlg_ = {};
    extractDlg_.open = true;
    extractDlg_.archives = archives;
    extractDlg_.toFolder = extractToFolder_;
    contextMenuOpen_ = false;
    dirty_ = true;
}

void App::confirmExtract() {
    extractDlg_.open = false;
    extractToFolder_ = extractDlg_.toFolder;  // the pick is kept (prefs)
    extractArchives(extractDlg_.archives, extractDlg_.toFolder);
    dirty_ = true;
}

void App::setupInotify() {
    inotifyFd_ = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    inotifyDebounceFd_ = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    mountsFd_ = ::open("/proc/self/mounts", O_RDONLY | O_CLOEXEC);
    drainMounts();
}

// The mount table has to be read to the end for the next change to raise POLLPRI again
void App::drainMounts() {
    if (mountsFd_ < 0) return;
    char buf[4096];
    ::lseek(mountsFd_, 0, SEEK_SET);
    while (::read(mountsFd_, buf, sizeof(buf)) > 0) {}
}

void App::refreshPlacesIfChanged() {
    const auto before = fsModel_.places();
    fsModel_.refreshPlaces();
    if (fsModel_.places() != before) {
        navTree_->changedAll();  // a mount came or went: folders read before may hold other things
        dirty_ = true;
    }
}

void App::startEject(const std::string &path) {
    std::string name = std::filesystem::path(path).filename().string();
    for (const auto &pl : fsModel_.places()) if (pl.path == path) { name = pl.name; break; }
    // gio straight from exec, never through a shell: the mount point carries the volume label
    std::thread([box = ejects_, wake = wakeFn(), path, name] {
        std::string err;
        const int rc = runWait({"gio", "mount", "-e", path}, nullptr, nullptr, &err);
        while (!err.empty() && (err.back() == '\n' || err.back() == ' ')) err.pop_back();
        if (const size_t c = err.rfind(": "); c != std::string::npos) err = err.substr(c + 2);  // gio's "gio: file:///…: reason"
        if (rc != 0 && err.empty()) err = rc < 0 ? "gio isn’t installed" : "it is busy";
        { std::lock_guard lk(box->mu); box->done.push_back({path, name, err, rc == 0}); }
        wake();
    }).detach();
}

void App::adoptEjects() {
    std::vector<EjectResult> done;
    { std::lock_guard lk(ejects_->mu); done.swap(ejects_->done); }
    for (const auto &r : done) {
        if (r.ok) {
            if (isUnder(currentPath_, r.path)) navigateTo(FsModel::getHomeDir());
        } else {
            toastError("Couldn’t eject “" + r.name + "”: " + r.error);
        }
        refreshPlacesIfChanged();
        dirty_ = true;
    }
}

void App::updateInotifyWatch() {
    if (inotifyFd_ < 0) return;
    if (inotifyWd_ >= 0) {
        inotify_rm_watch(inotifyFd_, inotifyWd_);
        inotifyWd_ = -1;
    }
    if (fsModel_.isRecent()) {
        const std::string dls = FsModel::xdgDir("DOWNLOAD");
        if (std::filesystem::exists(dls)) {
            inotifyWd_ = inotify_add_watch(inotifyFd_, dls.c_str(),
                                           IN_CREATE | IN_DELETE | IN_MODIFY | IN_MOVED_FROM | IN_MOVED_TO | IN_ATTRIB);
        }
    } else if (!currentPath_.empty() && currentPath_[0] == '/' && !fsguard::slowReads(currentPath_) &&
               !fsguard::stuck(currentPath_)) {
        // Not on a network mount or a FUSE vault/archive (no change events there anyway), and
        // not on one that stopped answering: inotify_add_watch would hang with it
        inotifyWd_ = inotify_add_watch(inotifyFd_, currentPath_.c_str(),
                                       IN_CREATE | IN_DELETE | IN_MODIFY | IN_MOVED_FROM | IN_MOVED_TO | IN_ATTRIB);
    }
}

void App::drainInotify() {
    if (inotifyFd_ < 0) return;
    char buf[4096];
    bool changed = false;
    while (true) {
        ssize_t len = read(inotifyFd_, buf, sizeof(buf));
        if (len <= 0) break;
        changed = true;
    }
    // One reload 250 ms after the first change, not one per event: a file being written
    // (a download, a copy) sends IN_MODIFY many times a second. While changes keep coming,
    // at most one reload every 1.5 s: the list and the details pane stay still meanwhile
    if (changed && !inotifyArmed_) {
        if (inotifyDebounceFd_ >= 0) {
            inotifyArmed_ = true;
            const uint64_t now = monoMs(), next = lastInotifyReload_ + 1500;
            timer(inotifyDebounceFd_, int(std::max<uint64_t>(250, next > now ? next - now : 0)));
        } else {
            fsModel_.refresh();
            dirty_ = true;
        }
    }
}

namespace {
bool treeIsUnderOrEqual(const std::string &path, const std::string &root) {
    if (root.empty() || path.empty()) return false;
    if (path == root) return true;
    if (root == "/") return path[0] == '/';
    return path.size() > root.size() && path.compare(0, root.size(), root) == 0 && path[root.size()] == '/';
}

bool treeSameBranch(const std::string &a, const std::string &b) {
    return treeIsUnderOrEqual(a, b) || treeIsUnderOrEqual(b, a);
}
}  // namespace

void App::onTreeNavigate(const std::string &newPath) {
    if (newPath.empty() || newPath[0] != '/') {
        treeRevealCurrent_ = true;
        return;
    }
    for (auto it = treeCollapsed_.begin(); it != treeCollapsed_.end();) {
        if (treeIsUnderOrEqual(newPath, *it)) it = treeCollapsed_.erase(it);
        else ++it;
    }
    if (treeActiveBranch_.empty()) {
        treeActiveBranch_ = newPath;
    } else {
        const bool inActive = treeSameBranch(newPath, treeActiveBranch_);
        const bool inPinned = !treePinnedBranch_.empty() && treeSameBranch(newPath, treePinnedBranch_);
        if (inActive) {
            treeActiveBranch_ = newPath;
        } else if (inPinned) {
            std::string prevActive = treeActiveBranch_;
            treeActiveBranch_ = newPath;
            treePinnedBranch_ = std::move(prevActive);
        } else {
            treePinnedBranch_.clear();
            treeActiveBranch_ = newPath;
        }
    }
    navTree_->changed(newPath);  // its arrow and folders may be older than what is about to be shown
    treeRevealCurrent_ = true;
}

void App::toggleTreeBranch(const std::string &dirPath) {
    if (dirPath.empty()) return;
    const bool open = isTreeNodeOpen(dirPath, dirPath == "/");
    if (open) {
        const bool onActive = !treeActiveBranch_.empty() && treeIsUnderOrEqual(treeActiveBranch_, dirPath);
        const bool onPinned = !treePinnedBranch_.empty() && treeIsUnderOrEqual(treePinnedBranch_, dirPath);
        if (onPinned && !onActive) {
            const std::string parent = std::filesystem::path(dirPath).parent_path().string();
            if (dirPath == "/" || parent.empty() || (!treeActiveBranch_.empty() && treeIsUnderOrEqual(treeActiveBranch_, parent))) {
                treePinnedBranch_.clear();
            } else {
                treePinnedBranch_ = parent;
            }
        } else {
            treeCollapsed_.insert(dirPath);
        }
    } else {
        for (auto it = treeCollapsed_.begin(); it != treeCollapsed_.end();) {
            if (treeIsUnderOrEqual(dirPath, *it)) it = treeCollapsed_.erase(it);
            else ++it;
        }
        const bool onActive = !treeActiveBranch_.empty() && treeIsUnderOrEqual(treeActiveBranch_, dirPath);
        if (!onActive) {
            // Opening another branch manually: keeps active + this one open, closing any previous third branch.
            treePinnedBranch_ = dirPath;
        }
    }
}

bool App::isTreeNodeOpen(const std::string &dirPath, bool isComputerRoot) const {
    if (treeCollapsed_.count(dirPath)) return false;
    const std::string home = FsModel::getHomeDir();
    auto branchAllows = [&](const std::string &branch) {
        if (branch.empty()) return false;
        if (isComputerRoot && treeIsUnderOrEqual(branch, home)) {
            return branch == "/";
        }
        // A branch in a named folder (an unlocked vault) opens that folder's own root, not Home or Computer
        if (NamedRoot nr; registry_.namedRootFor(branch, &nr)) {
            if (!treeIsUnderOrEqual(dirPath, nr.path)) return false;
        }
        // A branch on a removable, network or cloud mount opens that mount's own root, not Home or Computer
        if (const std::string root = fsModel_.treeRootFor(branch); !root.empty()) {
            if (!treeIsUnderOrEqual(dirPath, root)) return false;
        }
        return treeIsUnderOrEqual(branch, dirPath);
    };
    return branchAllows(treeActiveBranch_) || branchAllows(treePinnedBranch_);
}

bool App::treeShows(const NavTree::Entry &e) const {
    return showHidden_ || e.name[0] != '.' || treeIsUnderOrEqual(currentPath_, e.path) ||
           treeIsUnderOrEqual(treeActiveBranch_, e.path) || treeIsUnderOrEqual(treePinnedBranch_, e.path);
}

bool App::treeHasArrow(const NavTree::Entry &e) const {
    if (!e.known) return NavTree::slow(e.path);  // not looked for there: every folder has one
    if (e.visibleSubs || (showHidden_ && e.hiddenSubs)) return true;
    // A hidden folder on the way to what is open shows, so its parent has something to unfold
    return e.hiddenSubs && (currentPath_.rfind(e.path + "/.", 0) == 0 || treeActiveBranch_.rfind(e.path + "/.", 0) == 0 ||
                            treePinnedBranch_.rfind(e.path + "/.", 0) == 0);
}

float App::navAnimStep() {
    if (navKind_ == NavKind::None) return 1.f;
    if (navHold_ > 0) {
        --navHold_;
        ui_.snap("nav/t", 0.f);
        dirty_ = true;
        return 0.f;
    }
    const float t = ui_.easeHero("nav/t", 1.f);
    if (t >= 0.999f) {
        navKind_ = NavKind::None;
        navOld_.reset();
        navOldSnap_.reset();
        return 1.f;
    }
    return t;
}

void App::navigateTo(const std::string &path, bool pushHistory) {
    commitComment();
    const std::string leftPath = currentPath_;
    const auto leftTiles = tileRects_;
    const auto leftIcons = folderIcons_;  // last painted frame's tiles of the folder being left
    if (!fsModel_.load(path, showHidden_)) {
        // Subfolder inside a WASM-opened archive not cached yet: ask worker thread, navigate on Listed.
        if (ArchiveWasmHost::isUri(path)) {
            uint32_t h = 0;
            std::string inner;
            if (ArchiveWasmHost::parseUri(path, &h, &inner)) {
                pendingWasmListUri_ = ArchiveWasmHost::makeUri(h, inner);
                archiveWasm_.listDir(h, inner, showHidden_);
                return;
            }
        }
        // "~/photos.zip/2019" typed or asked for: the archive on the way opens, then its folder
        std::string archive, inner;
        if (Archives::split(FsModel::expandHome(path), &archive, &inner)) { browseArchive(archive, inner); return; }
        if (!fsModel_.lastError().empty()) toastError(fsModel_.lastError());
        return;
    }
    navKind_ = NavKind::None;
    navHasFromIcon_ = false;
    currentPath_ = fsModel_.currentPath();
    shownStackId_.clear();
    if (const auto *st = stacks_.forUri(currentPath_); st && fsModel_.isStack()) shownStackId_ = currentStack_ = st->id;
    if (currentPath_ == AppInstaller::applicationsDir()) installer_.sync();
    crumbs_ = fsModel_.crumbs();
    std::string shownPath = Archives::displayPath(currentPath_);
    if (ArchiveWasmHost::isUri(currentPath_)) {
        uint32_t h = 0;
        std::string inner;
        if (ArchiveWasmHost::parseUri(currentPath_, &h, &inner)) {
            const std::string src = archiveWasm_.sourcePathFor(h);
            if (!src.empty()) shownPath = inner.empty() ? src : (src + "/" + inner);
        }
    }
    pathEdit_.set(FsModel::collapseHome(shownPath), monoMs());
    setFolderScrollImmediate(0.f);
    clearSelection();
    lastItemClick_ = 0;
    lastClickedItem_ = -1;

    // Keep the folder on the way to where we came from, or (history navigation) to where Forward
    // would go, selected and in view: the first of those that is inside this folder
    {
        std::string base = currentPath_;
        if (base.empty() || base.back() != '/') base += '/';
        std::vector<std::string> targets;
        if (!pushHistory && historyIndex_ + 1 < int(history_.size())) targets.push_back(history_[size_t(historyIndex_ + 1)]);
        if (!leftPath.empty()) targets.push_back(leftPath);
        for (const auto &t : targets) {
            if (t == currentPath_ || t.rfind(base, 0) != 0) continue;
            const bool fromLeft = (t == leftPath);
            const size_t end = t.find('/', base.size());
            const std::string child = t.substr(0, end);
            const auto &items = fsModel_.items();
            bool found = false;
            for (size_t i = 0; i < items.size(); ++i) {
                if (items[i].path == child) {
                    selectedPaths_.insert(child);
                    selectedItem_ = int(i);
                    lastClickedItem_ = int(i);
                    ensureItemVisible(int(i));
                    if (fromLeft) { navKind_ = NavKind::Back; navPath_ = child; }
                    found = true;
                    break;
                }
            }
            if (found) break;
        }
    }

    // Transition kind: into a folder (hero from its tile), back to an ancestor (set above), else push
    if (!leftPath.empty() && leftPath != currentPath_) {
        std::string lbase = leftPath;
        if (lbase.back() != '/') lbase += '/';
        if (navKind_ != NavKind::Back && currentPath_.rfind(lbase, 0) == 0) {
            const size_t end = currentPath_.find('/', lbase.size());
            const std::string child = currentPath_.substr(0, end);
            auto tile = leftTiles.find(child);
            if (tile != leftTiles.end()) {
                navKind_ = NavKind::Into;
                navFrom_ = tile->second;
            }
            auto fi = leftIcons.find(child);
            navHasFromIcon_ = fi != leftIcons.end();
            if (navHasFromIcon_) navFromIcon_ = fi->second;
        }
        if (navKind_ == NavKind::None) navKind_ = NavKind::Push;
        navHold_ = 1;
        navOld_ = frameDamage_.lastPicture();
        navOldSnap_.reset();
        navOldView_ = folderViewRect_;
        navOldCropped_ = false;
        navOldW_ = float(wl_.width);
        navOldH_ = float(wl_.height);
    }

    selectedPlace_ = "";
    for (const auto &pl : fsModel_.places()) {
        if (pl.path == currentPath_) {
            selectedPlace_ = pl.name;
            break;
        }
    }

    if (pushHistory) {
        if (historyIndex_ >= 0 && historyIndex_ < int(history_.size())) {
            history_.erase(history_.begin() + historyIndex_ + 1, history_.end());
        }
        history_.push_back(currentPath_);
        historyIndex_ = int(history_.size()) - 1;
    }

    onTreeNavigate(currentPath_);
    updateInotifyWatch();
    dirty_ = true;
}

// INTENTIONAL DESIGN / UX CONTRACT:
// When opening an item via double-click or Enter, ALWAYS pass visibleItems()
// and an EMPTY activeSelection ({}).
// - If search/filter is active in the search box, visibleItems() restricts navigation
//   strictly to the files matching the active filter query.
// - If no search filter is active, it includes all media in the folder.
// - Multi-item selections in the folder view are INTENTIONALLY ignored here so that
//   double-clicking an image starts a normal browse session through all visible media.
// - Selection-restricted navigation is ONLY activated via the bottom selection bar ("View selection").
// MYSHELL_FILES_TRACE=1: frames and handlers that held the UI thread, with where the time went.
static double traceNow() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static bool traceOn() {
    static const bool on = std::getenv("MYSHELL_FILES_TRACE") != nullptr;
    return on;
}

void App::openItem(int itemIndex) {
    const auto &items = fsModel_.items();
    if (itemIndex < 0 || itemIndex >= int(items.size())) return;
    if (pick_) { pickActivate(itemIndex); return; }
    const auto &item = items[itemIndex];
    if (item.isDir) {
        navigateTo(item.path);
    } else if (ArchiveWasmHost::isUri(item.path)) {
        uint32_t h = 0;
        std::string inner;
        if (ArchiveWasmHost::parseUri(item.path, &h, &inner)) {
            archiveWasm_.peekToTemp(h, inner, item.name);
        }
    } else if (isSwPackage(item.path) && !inArchive() && !inTrashView()) {
        openSwPackage(item.path, true);  // installed: its app (or its Settings page); else offered to install
    } else if (Archives::isArchive(item.path) && (archiveWasm_.supports(item.path) || Archives::available())) {
        browseArchive(item.path);  // an archive opens as a folder (WASM plugin first, myshell-archive fallback)
    } else if (AppInstaller::isAppImage(item.path)) {
        openAppImage(item.path, true);  // installed: runs; else offered to install (or updates)
    } else if (Packages::formatOf(item.path) != Packages::Format::None && !inArchive() && !inTrashView()) {
        openPackage(item.path);         // installs (asked), updates, or starts what it installed
    } else if (!inArchive() && !inTrashView() && windowsProgram(item)) {
        runWindowsProgram(item.path);   // Wine or Proton, in its prefix (windows_apps.hpp)
    } else if (const auto pk = (inArchive() || inTrashView()) ? programs::Kind::None : programKind(item); pk != programs::Kind::None) {
        runProgram(item.path, pk);      // a binary runs, a script in a terminal (not executable yet: asked)
    } else {
        std::string k = MediaViewer::detectViewerKind(item.path, item.mime);
        if (MediaViewer::isSupported(k)) {
            const double t0 = traceNow();
            mediaViewer_.open(item.path, visibleItems(), {}, true);
            if (traceOn()) std::fprintf(stderr, "[files-trace] open() %.0f ms\n", traceNow() - t0);
            dirty_ = true;
            return;
        }
        if (!item.stackKey.empty() && !item.editing) askEditStackItem(item);
        else FsModel::openWithDefault(item.path);
    }
}

bool App::isSelected(int index) const {
    const auto &items = fsModel_.items();
    if (index >= 0 && index < int(items.size())) {
        return selectedPaths_.count(items[size_t(index)].path) > 0;
    }
    return false;
}

int64_t App::selectionSizeBytes() const {
    int64_t total = 0;
    for (const auto &it : fsModel_.items()) {
        if (selectedPaths_.count(it.path)) {
            total += it.sizeBytes;
        }
    }
    return total;
}

std::string App::selectionSummary() const {
    const int n = selectionCount();
    if (n == 0) return "";
    std::string s = std::to_string(n) + (n == 1 ? " item selected" : " items selected");
    const int64_t bytes = selectionSizeBytes();
    if (bytes > 0) {
        s += " · " + FsModel::formatSize(bytes, false);
    }
    return s;
}

void App::clearSelection() {
    commitComment();
    selectedPaths_.clear();
    selectedItem_ = -1;
    selectAnchor_ = -1;
    lastToggledItem_ = -1;
    dirty_ = true;
}

void App::selectAll() {
    selectedPaths_.clear();
    for (const auto &it : fsModel_.items()) {
        selectedPaths_.insert(it.path);
    }
    if (!fsModel_.items().empty()) {
        selectedItem_ = 0;
    }
    dirty_ = true;
}

void App::selectRange(int fromIdx, int toIdx) {
    const auto &items = fsModel_.items();
    const auto vis = visualIndices();
    if (vis.empty()) return;

    int fromPos = -1, toPos = -1;
    for (size_t i = 0; i < vis.size(); ++i) {
        if (vis[i] == size_t(fromIdx)) fromPos = int(i);
        if (vis[i] == size_t(toIdx)) toPos = int(i);
    }
    if (fromPos >= 0 && toPos >= 0) {
        int lo = std::min(fromPos, toPos);
        int hi = std::max(fromPos, toPos);
        for (int i = lo; i <= hi; ++i) {
            selectedPaths_.insert(items[vis[size_t(i)]].path);
        }
    } else {
        int lo = std::max(0, std::min(fromIdx, toIdx));
        int hi = std::min(int(items.size()) - 1, std::max(fromIdx, toIdx));
        for (int i = lo; i <= hi; ++i) {
            selectedPaths_.insert(items[size_t(i)].path);
        }
    }
    selectedItem_ = toIdx;
    dirty_ = true;
}

std::vector<std::string> App::getSelectedPaths() const {
    std::vector<std::string> out;
    out.reserve(selectedPaths_.size());
    for (const auto &it : fsModel_.items()) {
        if (selectedPaths_.count(it.path)) {
            out.push_back(it.path);
        }
    }
    return out;
}

void App::openSelected() {
    const auto paths = getSelectedPaths();
    if (pick_) {
        // Enter: into a lone folder (unless folders are what's picked), else accept what's chosen
        if (paths.size() == 1 && itemOrFsIsDir(fsModel_.items(), paths[0]) && !pick_->folderPick()) navigateTo(paths[0]);
        else if (paths.empty() && selectedItem_ >= 0) pickActivate(selectedItem_);
        else pickAccept();
        return;
    }
    if (paths.empty()) {
        if (selectedItem_ >= 0) openItem(selectedItem_);
        return;
    }
    if (paths.size() == 1) {
        if (itemOrFsIsDir(fsModel_.items(), paths[0])) {
            navigateTo(paths[0]);
            return;
        }
        if (isSwPackage(paths[0]) && !inArchive() && !inTrashView()) {
            openSwPackage(paths[0], true);
            return;
        }
        if (Archives::isArchive(paths[0]) && (archiveWasm_.supports(paths[0]) || Archives::available())) {
            browseArchive(paths[0]);
            return;
        }
        if (AppInstaller::isAppImage(paths[0])) {
            openAppImage(paths[0], true);
            return;
        }
        if (!inArchive() && !inTrashView()) {
            if (Packages::formatOf(paths[0]) != Packages::Format::None) {
                openPackage(paths[0]);
                return;
            }
            for (const auto &it : fsModel_.items()) {
                if (it.path != paths[0]) continue;
                if (windowsProgram(it)) {
                    runWindowsProgram(it.path);
                    return;
                }
                if (const auto pk = programKind(it); pk != programs::Kind::None) {
                    runProgram(it.path, pk);
                    return;
                }
                break;
            }
        }
        std::string k = MediaViewer::detectViewerKind(paths[0]);
        if (MediaViewer::isSupported(k)) {
            mediaViewer_.open(paths[0], visibleItems(), paths, true);
            dirty_ = true;
            return;
        }
        FsModel::openWithDefault(paths[0]);
        return;
    }
    bool allMedia = true;
    for (const auto &p : paths) {
        if (itemOrFsIsDir(fsModel_.items(), p)) { allMedia = false; break; }
        std::string k = MediaViewer::detectViewerKind(p);
        if (!MediaViewer::isSupported(k)) {
            allMedia = false;
            break;
        }
    }
    if (allMedia) {
        mediaViewer_.open(paths[0], visibleItems(), paths, true);
        dirty_ = true;
        return;
    }
    for (const auto &p : paths) {
        if (!itemOrFsIsDir(fsModel_.items(), p)) {
            FsModel::openWithDefault(p);
        }
    }
}

void App::copySelected(bool isCut) {
    copyPaths(getSelectedPaths(), isCut);
}

// On the seat's clipboard, so a paste in Nautilus, Dolphin or the original Files takes them too
void App::copyPaths(const std::vector<std::string> &paths, bool cut) {
    if (paths.empty()) return;
    if (inAppStack()) cut = false;
    clipboardPaths_ = paths;
    clipboardIsCut_ = cut;
    dnd_.setClipboard(paths, cut, input_.serial());
    dirty_ = true;
}

void App::pasteClipboard() {
    if (fsModel_.isStack()) {
        // Into a stack: the files are named in it, not copied (a cut stays on the clipboard)
        bool cut = false;
        std::vector<std::string> paths = dnd_.clipboardFiles(&cut);
        if (paths.empty() && !dnd_.available()) paths = clipboardPaths_;
        std::erase_if(paths, [](const std::string &p) { return p.empty() || p[0] != '/'; });
        if (const auto *st = shownStack(); st && !paths.empty()) addToStack(st->id, paths);
        return;
    }
    if (fsModel_.isRecent() || inTrashView() || currentPath_.empty() || currentPath_[0] != '/') return;
    bool cut = false;
    std::vector<std::string> paths = dnd_.clipboardFiles(&cut);
    if (paths.empty() && !dnd_.available()) { paths = clipboardPaths_; cut = clipboardIsCut_; }
    if (paths.empty()) return;
    startTransfer(paths, currentPath_, cut);
    if (cut) {  // a cut is used up by its paste
        dnd_.clearClipboard(input_.serial());
        clipboardPaths_.clear();
        clipboardIsCut_ = false;
    }
}

void App::trashSelected() {
    trashPaths(getSelectedPaths());
}

void App::trashPaths(const std::vector<std::string> &paths) {
    if (paths.empty() || inAppStack()) return;  // an app's stack is the app's: what isn't in it any more is said there
    // Already in a trash: the only way on is deleting them for good (asked first)
    if (ops::isTrashItem(paths[0])) { deletePaths(paths); return; }
    std::vector<std::string> errors;
    bool any = false;
    ops::UndoStep step{ops::UndoStep::Trash, {}};
    for (const auto &p : paths) {
        std::string err, at;
        if (FsModel::moveToTrash(p, &err, &at)) {
            any = true;
            selectedPaths_.erase(p);
            step.moves.push_back({at, p});
        } else {
            errors.push_back(std::move(err));
        }
    }
    if (!step.moves.empty()) {
        std::vector<std::string> gone;
        for (const auto &m : step.moves) gone.push_back(m.second);
        undo_.push_back(std::move(step));
        if (undo_.size() > 50) undo_.erase(undo_.begin());
        toastInfo("Moved " + ops::names(gone) + " to the trash", "undo", "Undo");
    }
    if (!errors.empty()) {
        std::string m = errors[0];
        if (errors.size() > 1) m += "  (+" + std::to_string(errors.size() - 1) + " more)";
        toastError(m);
    }
    if (any) {
        commitComment();
        selectedItem_ = -1;  // an index into the list that is about to be rebuilt
        selectAnchor_ = -1;
        lastToggledItem_ = -1;
        fsModel_.refresh();
    }
    dirty_ = true;
}

// ── Drag and drop ──

App::DropTarget App::dropTargetAt(float x, float y) const {
    auto inDrag = [&](const std::string &p) {
        for (const auto &d : dragPaths_) if (d == p) return true;
        return false;
    };
    bool allDirs = true;  // unknown (an outside drag) counts as possible; filtered at the drop
    for (const auto &d : dragPaths_) {
        if (!itemOrFsIsDir(fsModel_.items(), d)) { allDirs = false; break; }
    }
    auto isProtectedRoot = [&](const std::string &p) {
        if (p.empty() || p == "/") return true;
        for (const auto &pl : fsModel_.places()) {
            if ((pl.section == "Cloud" || pl.section == "Vaults" || pl.id == "computer") && pl.path == p)
                return true;
        }
        for (const auto &nr : registry_.namedRoots()) {
            if (nr.path == p) return true;
        }
        return false;
    };
    if (x < sidebarW_ && y >= kTitlebarH) {
        if (const auto *pl = placeAt(x, y)) {
            if (pl->id == "trash") return {DropTarget::Trash, pl->path};
            if (pl->id == "recent" || pl->id == "computer" || pl->section == "Cloud" || pl->section == "Vaults")
                return {};
            if (!pl->path.empty() && pl->path[0] == '/' && pl->path != "/" && ::access(pl->path.c_str(), W_OK) == 0)
                return {DropTarget::Place, pl->path};
            return {};
        }
        if (allDirs && shortcutsZone_.w > 0.f && shortcutsZone_.contains(x, y)) return {DropTarget::Bookmark, ""};
        return {};
    }
    // The navigation tree's folders. Whether they take files is asked at the drop (performDrop)
    for (const auto &[box, path] : treeRects_) {
        if (!box.contains(x, y)) continue;
        if (ops::isTrashFolder(path)) return {DropTarget::Trash, path};
        if (isProtectedRoot(path) && path != "/") return {};
        if (inDrag(path)) return {};
        return {DropTarget::Tree, path};
    }
    // The status bar's stacks button: into the last stack, else a new one
    if (!pick_ && stackBtnBox_.w > 0.f && stackBtnBox_.inset(-4.f, -4.f).contains(x, y)) return {DropTarget::Stack, ""};
    const float panelX = float(wl_.width) - folderPanelW();
    const float statusY = float(wl_.height) - statusBarH();
    if (x < contentLeft_ || x >= panelX || y < kTitlebarH || y >= statusY) return {};
    const int i = itemAt(x, y);
    const auto &items = fsModel_.items();
    if (i >= 0 && size_t(i) < items.size() && items[size_t(i)].isDir && !items[size_t(i)].path.empty() &&
        items[size_t(i)].path[0] == '/' && !isProtectedRoot(items[size_t(i)].path) && !inDrag(items[size_t(i)].path)) {
        return {DropTarget::Folder, items[size_t(i)].path};
    }
    if (!currentPath_.empty() && currentPath_[0] == '/' && !fsModel_.isRecent() && !inTrashView() &&
        !isProtectedRoot(currentPath_) && ::access(currentPath_.c_str(), W_OK) == 0) {
        return {DropTarget::View, currentPath_};
    }
    if (fsModel_.isStack() && !dragOut_) return {DropTarget::Stack, currentPath_};  // into the stack shown
    return {};
}

uint32_t App::dropAction(const DropTarget &t) const {
    using D = wl::Dnd;
    if (t.kind == DropTarget::None) return 0;
    if (t.kind == DropTarget::Bookmark || t.kind == DropTarget::Stack) return D::kCopy;  // a stack only names them
    if (t.kind == DropTarget::Trash) return dragPaths_.empty() ? 0 : D::kMove;
    for (const auto &src : dragPaths_) {  // never into itself, nor a no-op move into the same folder
        if (isUnder(t.path, src)) return 0;
    }
    bool allHere = !dragPaths_.empty();
    for (const auto &src : dragPaths_) {
        if (std::filesystem::path(src).parent_path() != std::filesystem::path(t.path)) { allHere = false; break; }
    }
    uint32_t act = D::kCopy;
    if (!dragPaths_.empty()) {
        struct stat a{}, b{};
        if (fsguard::statPath(dragPaths_[0], &a, true, 300) &&
            fsguard::statPath(t.path, &b, true, 300) && a.st_dev == b.st_dev) act = D::kMove;
    }
    const uint32_t m = input_.mods();
    if (m & 2) act = D::kCopy;        // Ctrl copies
    else if (m & 1) act = D::kMove;   // Shift moves
    if (allHere && act == D::kMove) return 0;
    return act;
}

void App::startDrag() {
    if (dragPressItem_ < 0 || size_t(dragPressItem_) >= fsModel_.items().size()) return;
    const auto &it = fsModel_.items()[size_t(dragPressItem_)];
    std::vector<std::string> paths;
    if (isSelected(it.path)) {
        for (const auto &p : getSelectedPaths()) if (!p.empty() && p[0] == '/') paths.push_back(p);
    }
    if (paths.empty()) paths.push_back(it.path);

    // The icon under the pointer: a chip with the name (or the count)
    const auto &P = ui_.pal();
    const int S = std::max(1, int(std::ceil(wl_.scale)));
    const std::string label = paths.size() == 1 ? it.name : std::to_string(paths.size()) + " items";
    auto toC = [](stillwater::ui::Rgba c) { return SkColor4f{c.r, c.g, c.b, c.a}; };
    SkFont font(egl_.gpu().ui(500), 13.f * float(S));
    const std::string shown = egl_.gpu().elide(label, font, 200.f * float(S));
    const float textW = font.measureText(shown.data(), shown.size(), SkTextEncoding::kUTF8);
    const int w = std::max(64, int(std::ceil(textW / float(S))) + 28);
    const int h = 34;
    SkBitmap bm;
    bm.allocPixels(SkImageInfo::Make(w * S, h * S, kBGRA_8888_SkColorType, kPremul_SkAlphaType));
    bm.eraseColor(SK_ColorTRANSPARENT);
    {
        SkCanvas c(bm);
        SkPaint p;
        p.setAntiAlias(true);
        const SkRect r = SkRect::MakeXYWH(1.f * float(S), 1.f * float(S), float(w - 2) * float(S), float(h - 2) * float(S));
        p.setColor4f(toC(P.secondaryContainer));
        c.drawRRect(SkRRect::MakeRectXY(r, float(h) * 0.5f * float(S), float(h) * 0.5f * float(S)), p);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.f * float(S));
        p.setColor4f(toC(P.outline));
        c.drawRRect(SkRRect::MakeRectXY(r, float(h) * 0.5f * float(S), float(h) * 0.5f * float(S)), p);
        SkPaint tp;
        tp.setAntiAlias(true);
        tp.setColor4f(toC(P.colorOnSecondaryContainer));
        c.drawSimpleText(shown.data(), shown.size(), SkTextEncoding::kUTF8, 14.f * float(S),
                         float(h) * 0.5f * float(S) + 4.5f * float(S), font, tp);
    }
    std::vector<uint32_t> px(size_t(w) * size_t(h) * size_t(S) * size_t(S));
    std::memcpy(px.data(), bm.getPixels(), px.size() * 4);

    if (dnd_.start(paths, dragSerial_, px, w * S, h * S, S, -12, -8)) {
        dragOut_ = true;
        dragPaths_ = std::move(paths);
        ui_.release(0x110);  // the compositor owns the pointer now: no release will reach us
        dirty_ = true;
    }
}

bool App::performDrop(const DropTarget &t, std::vector<std::string> paths, bool move) {
    if (t.kind == DropTarget::None || paths.empty()) return false;
    if (t.kind == DropTarget::Stack) {
        std::erase_if(paths, [](const std::string &p) { return p.empty() || p[0] != '/'; });
        if (paths.empty()) return false;
        if (const auto *st = t.path.empty() ? lastStack() : stacks_.forUri(t.path)) addToStack(st->id, paths);
        else makeStack(paths);
        return true;
    }
    if (t.kind == DropTarget::Bookmark) {
        for (const auto &p : paths) {
            if (itemOrFsIsDir(fsModel_.items(), p)) fsModel_.addBookmark(p);
        }
        dirty_ = true;
        return true;
    }
    // Onto the Trash place, or into the open Trash folder: trashed (with their records), not copied in
    if (t.kind == DropTarget::Trash || ops::isTrashFolder(t.path)) {
        if (!paths.empty() && !ops::isTrashItem(paths[0])) trashPaths(paths);
        return true;
    }
    // Permissions and read-only mounts; a mount that doesn't answer counts as not writable
    const std::string dest = t.path;
    const bool writable = fsguard::call<bool>(dest, false, [dest] {
        struct stat st{};
        return ::stat(dest.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && ::access(dest.c_str(), W_OK | X_OK) == 0;
    }, 1500);
    if (!writable) {
        std::string name = std::filesystem::path(dest).filename().string();
        toastError("Can’t " + std::string(move ? "move" : "copy") + " here: “" + (name.empty() ? dest : name) + "” isn’t writable");
        return false;
    }
    startTransfer(std::move(paths), t.path, move);
    return true;
}

bool App::canPasteHere() const {
    if (!canPaste()) return false;
    if (fsModel_.isRecent() || inTrashView() || fsModel_.isStack() || inArchive()) return false;
    if (currentPath_.empty() || currentPath_[0] != '/') return false;
    return ::access(currentPath_.c_str(), W_OK) == 0;
}

// Copies or moves `paths` into `dest` (transfers.hpp); checks for name conflicts first
void App::startTransfer(std::vector<std::string> paths, std::string dest, bool move) {
    if (paths.empty() || dest.empty()) return;
    conflictDlg_ = {};
    conflictDlg_.dest = std::move(dest);
    conflictDlg_.move = move;
    conflictDlg_.sources = std::move(paths);
    conflictDlg_.index = 0;
    advanceConflicts();
}

void App::advanceConflicts() {
    namespace fs = std::filesystem;
    const std::string destNorm = fs::path(conflictDlg_.dest).lexically_normal().string();
    while (conflictDlg_.index < conflictDlg_.sources.size()) {
        const std::string &src = conflictDlg_.sources[conflictDlg_.index];
        const std::string srcNorm = fs::path(src).lexically_normal().string();
        const std::string parentNorm = fs::path(srcNorm).parent_path().string();
        // Same-folder move is a no-op; same-folder copy is an intentional duplicate ("name (2).ext")
        if (parentNorm != destNorm) {
            const std::string name = fs::path(srcNorm).filename().string();
            const std::string target = (destNorm == "/" ? "" : destNorm) + "/" + name;
            std::error_code ec;
            if (fs::symlink_status(target, ec).type() != fs::file_type::not_found) {
                const bool isDir = fs::is_directory(srcNorm, ec);
                conflictDlg_.open = true;
                conflictDlg_.error.clear();
                conflictDlg_.edit.set(ops::freeName(destNorm, name, !isDir), monoMs());
                conflictDlg_.edit.all = true;
                focus(10);
                dirty_ = true;
                return;
            }
        }
        ++conflictDlg_.index;
    }

    std::vector<std::string> remaining;
    remaining.reserve(conflictDlg_.sources.size());
    for (const auto &s : conflictDlg_.sources) {
        if (!conflictDlg_.skipped.count(s)) remaining.push_back(s);
    }
    const bool move = conflictDlg_.move;
    std::string dest = std::move(conflictDlg_.dest);
    auto options = std::move(conflictDlg_.options);
    conflictDlg_ = {};
    focus(0);
    if (!remaining.empty()) {
        if (move) transfers_.move(std::move(remaining), std::move(dest), std::move(options));
        else transfers_.copy(std::move(remaining), std::move(dest), false, std::move(options));
    }
    dirty_ = true;
}

void App::resolveConflictReplace() {
    if (!conflictDlg_.open || conflictDlg_.index >= conflictDlg_.sources.size()) return;
    const std::string &src = conflictDlg_.sources[conflictDlg_.index];
    conflictDlg_.options[src].replace = true;
    ++conflictDlg_.index;
    advanceConflicts();
}

void App::resolveConflictKeepBoth() {
    if (!conflictDlg_.open || conflictDlg_.index >= conflictDlg_.sources.size()) return;
    const std::string &src = conflictDlg_.sources[conflictDlg_.index];
    std::error_code ec;
    const bool isDir = std::filesystem::is_directory(src, ec);
    const std::string name = std::filesystem::path(src).filename().string();
    conflictDlg_.options[src].targetName = ops::freeName(conflictDlg_.dest, name, !isDir);
    ++conflictDlg_.index;
    advanceConflicts();
}

void App::resolveConflictRename() {
    if (!conflictDlg_.open || conflictDlg_.index >= conflictDlg_.sources.size()) return;
    const std::string err = ops::checkName(conflictDlg_.dest, conflictDlg_.edit.text);
    if (!err.empty()) {
        conflictDlg_.error = err;
        dirty_ = true;
        return;
    }
    const std::string &src = conflictDlg_.sources[conflictDlg_.index];
    conflictDlg_.options[src].targetName = conflictDlg_.edit.text;
    ++conflictDlg_.index;
    advanceConflicts();
}

void App::resolveConflictSkip() {
    if (!conflictDlg_.open || conflictDlg_.index >= conflictDlg_.sources.size()) return;
    conflictDlg_.skipped.insert(conflictDlg_.sources[conflictDlg_.index]);
    ++conflictDlg_.index;
    advanceConflicts();
}

void App::collectTransfers() {
    bool reload = false;
    for (const auto &v : transfers_.tick(monoMs())) {
        reload = true;
        xferEnded_[v.id] = monoMs();
        // Watched folders tell the tree themselves; this is for arrows and mounts without events
        navTree_->changed(v.dest);
        // What the job made here is selected, as after a paste anywhere
        if (v.dest == currentPath_ && (v.state == Transfers::State::Done || v.state == Transfers::State::Partial))
            pendingSelect_ = v.created;
    }
    // A clean finish (or a cancel) goes by itself after a moment; one with skips waits to be read
    const uint64_t now = monoMs();
    for (const auto &v : transfers_.jobs()) {
        auto it = xferEnded_.find(v.id);
        if (it == xferEnded_.end()) continue;
        if ((v.state == Transfers::State::Done || v.state == Transfers::State::Cancelled) && now - it->second > kXferDoneMs) {
            transfers_.dismiss(v.id);
            xferEnded_.erase(it);
        }
    }
    if (reload) {
        fsModel_.refresh();
        if (!pendingSelect_.empty()) { selectPaths(pendingSelect_); pendingSelect_.clear(); }
    }
}

void App::selectPaths(const std::vector<std::string> &paths) {
    clearSelection();
    const auto &items = fsModel_.items();
    int first = -1;
    for (const auto &p : paths) {
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].path != p) continue;
            selectedPaths_.insert(p);
            if (first < 0) first = int(i);
            break;
        }
    }
    if (first >= 0) {
        selectedItem_ = first;
        selectAnchor_ = first;
        lastClickedItem_ = first;
        ensureItemVisible(first);
    }
    dirty_ = true;
}

void App::toastInfo(std::string text, std::string action, std::string actionLabel) {
    Toast t{++toastSeq_, std::move(text), monoMs()};
    t.error = false;
    t.action = std::move(action);
    t.actionLabel = std::move(actionLabel);
    toasts_.push_back(std::move(t));
    if (toasts_.size() > 3) toasts_.erase(toasts_.begin());
    dirty_ = true;
}

void App::undoLast() {
    if (undo_.empty()) return;
    const ops::UndoStep step = undo_.back();
    undo_.pop_back();
    std::vector<std::string> back;
    for (const auto &m : step.moves) back.push_back(m.second);
    if (std::string err = ops::undo(step); !err.empty()) toastError(err);
    std::erase_if(toasts_, [](const Toast &t) { return t.action == "undo"; });
    for (const auto &p : back) if (AppInstaller::isInApplications(p)) { installer_.sync(); break; }  // an uninstall undone
    fsModel_.refresh();
    selectPaths(back);
}

// ── Rename / New folder ──
void App::openRename(const std::string &path) {
    // A trashed item keeps its name: its .trashinfo is found by it
    if (path.empty() || path[0] != '/' || ops::isTrashItem(path) || inAppStack()) return;
    nameDlg_ = {};
    nameDlg_.open = true;
    nameDlg_.mode = NameDialog::Rename;
    nameDlg_.path = path;
    nameDlg_.dir = std::filesystem::path(path).parent_path().string();
    const std::string name = std::filesystem::path(path).filename().string();
    nameDlg_.edit.set(name, monoMs());
    // The caret before the extension, so typing changes the name and keeps the type
    const size_t dot = name.rfind('.');
    if (!itemOrFsIsDir(fsModel_.items(), path) && dot != std::string::npos && dot > 0) nameDlg_.edit.cursor = dot;
    contextMenuOpen_ = false;
    focus(4);
    dirty_ = true;
}

void App::openNewFolder() {
    if (fsModel_.isRecent() || inTrashView() || currentPath_.empty() || currentPath_[0] != '/') return;
    nameDlg_ = {};
    nameDlg_.open = true;
    nameDlg_.mode = NameDialog::NewFolder;
    nameDlg_.dir = currentPath_;
    nameDlg_.edit.set(ops::freeName(currentPath_, "New folder", false), monoMs());
    nameDlg_.edit.all = true;
    contextMenuOpen_ = false;
    focus(4);
    dirty_ = true;
}

void App::confirmName() {
    std::string made, err;
    if (nameDlg_.mode == NameDialog::StackName) {
        err = stacks_.rename(nameDlg_.path, nameDlg_.edit.text);
        if (!err.empty()) { nameDlg_.error = err; dirty_ = true; return; }
        nameDlg_.open = false;
        focus(0);
        stacksChanged();
        return;
    }
    if (nameDlg_.mode == NameDialog::Rename) {
        err = ops::rename(nameDlg_.path, nameDlg_.edit.text, &made);
        if (err.empty() && made != nameDlg_.path) {
            undo_.push_back({ops::UndoStep::Rename, {{made, nameDlg_.path}}});
            if (undo_.size() > 50) undo_.erase(undo_.begin());
        }
    } else {
        err = ops::checkName(nameDlg_.dir, nameDlg_.edit.text);
        if (err.empty()) err = ops::makeFolder(nameDlg_.dir, nameDlg_.edit.text, &made);
    }
    if (!err.empty()) { nameDlg_.error = err; dirty_ = true; return; }
    nameDlg_.open = false;
    focus(0);
    fsModel_.refresh();
    if (!made.empty()) selectPaths({made});
    dirty_ = true;
}

// ── AppImages ──

void App::openAppImage(const std::string &path, bool opened) {
    if (opened && AppInstaller::isInApplications(path)) { runAppImage(path); return; }
    appImageAsks_[path] = opened;
    installer_.inspect(path);  // the answer: adoptInstaller
}

void App::runAppImage(const std::string &path) {
    struct stat st;
    if (::stat(path.c_str(), &st) == 0 && !(st.st_mode & S_IXUSR)) ::chmod(path.c_str(), st.st_mode | S_IXUSR);
    if (!spawnDetached({path}, std::filesystem::path(path).parent_path().string()))
        toastError("Couldn’t start “" + std::filesystem::path(path).filename().string() + "”");
}

void App::uninstallAppImage(const std::string &path) {
    const std::string name = std::filesystem::path(path).stem().string();
    askConfirm("Uninstall “" + name + "”?",
               "It moves to the trash and leaves your apps. Its settings stay.", "Uninstall", [this, path] {
        trashPaths({path});        // Undo puts it back, and sync adds it again
        installer_.sync();         // its entry and icon go
    });
}

void App::adoptInstaller() {
    for (auto &r : installer_.poll()) {
        const std::string label = "“" + r.name + "”";
        switch (r.kind) {
        case AppInstaller::Result::Inspected: {
            const auto ask = appImageAsks_.find(r.source);
            const bool opened = ask == appImageAsks_.end() || ask->second;
            if (ask != appImageAsks_.end()) appImageAsks_.erase(ask);
            const std::string src = r.source;
            if (!r.installed) {
                if (!opened) { installer_.install(src); break; }
                askConfirm("Install " + label + "?",
                           "“" + std::filesystem::path(src).filename().string() + "” moves to Applications and " + r.name +
                           " joins your apps. Nothing in it runs until you open it.",
                           "Install", [this, src] { installer_.install(src); });
                break;
            }
            // Installed already: a newer (or unknown) version updates it at once, the same one
            // opens the installed app, an older one asks first
            const int cmp = (!r.version.empty() && !r.oldVersion.empty()) ? stillwater::appimage::compareVersions(r.version, r.oldVersion) : 1;
            if (cmp > 0) installer_.install(src);
            else if (cmp == 0) {
                if (opened) runAppImage(r.appImage);
                toastInfo(label + " " + r.version + " is installed already");
            } else {
                askConfirm("Replace " + label + " " + r.oldVersion + " with " + r.version + "?",
                           "The installed version is newer.", "Replace", [this, src] { installer_.install(src); });
            }
            break;
        }
        case AppInstaller::Result::Installed:
            toastInfo("Installed " + label + (r.version.empty() ? "" : " " + r.version), "run:" + r.appImage, "Open");
            fsModel_.refresh();
            break;
        case AppInstaller::Result::Updated:
            toastInfo("Updated " + label + (r.version.empty() ? "" : r.oldVersion.empty() ? " to " + r.version : " from " + r.oldVersion + " to " + r.version),
                      "run:" + r.appImage, "Open");
            fsModel_.refresh();
            break;
        case AppInstaller::Result::Failed:
            if (!r.message.empty()) toastError(r.message);
            break;
        case AppInstaller::Result::Synced:
            if (r.changed && currentPath_ == AppInstaller::applicationsDir()) fsModel_.refresh();
            break;
        }
        dirty_ = true;
    }
}

// ── Packages ──

void App::openPackage(const std::string &path) {
    const Packages::Info *pi = packages_.info(path);
    if (!pi) {  // read first: what it does depends on its standing
        packageAsks_.insert(path);
        packages_.inspect(path);
        return;
    }
    // Installed at this version or newer: what it brought opens; anything else, its page says what it is
    if (pi->installed && pi->compare <= 0) {
        if (Packages::isFlatpak(pi->format) && pi->format != Packages::Format::FlatpakRepo && !pi->isRuntime) {
            if (!Packages::launchFlatpak(pi->id)) toastError("Couldn’t start “" + pi->name + "”");
            return;
        }
        if (!pi->apps.empty()) {
            if (!Packages::launchApp(pi->apps.front())) toastError("Couldn’t start “" + pi->name + "”");
            return;
        }
    }
    const auto &items = fsModel_.items();
    for (size_t i = 0; i < items.size(); ++i)
        if (items[i].path == path) { openPage(int(i), false); return; }
}

void App::packageRun(const std::string &path, bool remove) {
    const auto &items = fsModel_.items();
    if (!page_.open || page_.selection || page_.path != path) {
        for (size_t i = 0; i < items.size(); ++i)
            if (items[i].path == path) { openPage(int(i), false); break; }
        if (!page_.open || page_.path != path) return;
    }
    const Packages::Info *pi = packages_.info(path);
    if (!pi) return;
    const std::string cmd = remove ? Packages::removeCommand(*pi) : Packages::installCommand(*pi);
    if (cmd.empty()) {
        toastError(pi->note.empty() ? std::string(remove ? "It can’t be uninstalled from here" : "It can’t be installed here") : pi->note);
        return;
    }
    if (term_ && term_->busy()) { toastInfo("The terminal is busy: try again when it’s at its prompt"); return; }
    pkgRun_ = {};
    pkgRun_.path = path;
    pkgRun_.remove = remove;
    pkgRun_.wasInstalled = pi->installed;
    pkgRun_.wasVersion = pi->installedVersion;
    pkgRun_.sent = pkgRun_.waiting = true;
    pageTermRun(cmd);
    dirty_ = true;
}

void App::packageTermIdle(const std::string &path) {
    if (!pkgRun_.waiting || pkgRun_.path != path) return;
    pkgRun_.waiting = false;
    packages_.inspect(path, true);  // its standing now (adoptPackages says what changed)
}

void App::adoptPackages() {
    for (auto &r : packages_.poll()) {
        if (packageAsks_.erase(r.source)) openPackage(r.source);
        if (r.source == pkgRun_.path && pkgRun_.sent && !pkgRun_.waiting && !pkgRun_.done) {
            pkgRun_.done = true;
            const auto &in = r.info;
            const bool repo = in.format == Packages::Format::FlatpakRepo;
            if (pkgRun_.remove) pkgRun_.outcome = pkgRun_.wasInstalled && !in.installed ? (repo ? "Removed" : "Uninstalled") : "";
            else if (!pkgRun_.wasInstalled && in.installed) pkgRun_.outcome = repo ? "Added" : "Installed";
            else if (pkgRun_.wasInstalled && in.installed && in.installedVersion != pkgRun_.wasVersion) pkgRun_.outcome = "Updated to " + in.installedVersion;
            const std::string label = "“" + in.name + "”";
            if (pkgRun_.outcome.empty()) {
                toastInfo(label + " is as it was: the terminal says why");
            } else if (!pkgRun_.remove && Packages::isFlatpak(in.format) && !repo && !in.isRuntime) {
                toastInfo(pkgRun_.outcome + " " + label, "flatpak:" + in.id, "Open");
            } else if (!pkgRun_.remove && !in.apps.empty()) {
                toastInfo(pkgRun_.outcome + " " + label, "launch:" + in.apps.front(), "Open");
            } else {
                toastInfo(pkgRun_.outcome + " " + label);
            }
        }
        dirty_ = true;
    }
}

// ── Programs ──

programs::Kind App::programKind(const FileItem &f) {
    if (f.isDir || f.path.empty() || f.path[0] != '/') return programs::Kind::None;
    auto &k = programKinds_[f.path];
    if (k.mtime != f.mtimeSec + 1) {  // +1: an unread entry (0) is never a match
        k.mtime = f.mtimeSec + 1;
        k.kind = programs::kindOf(f.path);
    }
    return k.kind;
}

void App::runProgram(const std::string &path, programs::Kind kind, bool inTerminal) {
    const std::string name = std::filesystem::path(path).filename().string();
    auto go = [this, path, kind, inTerminal, name] {
        const bool ok = inTerminal ? programs::runInTerminal(path) : programs::run(path, kind);
        if (!ok) toastError(kind == programs::Kind::Script || inTerminal ? "No terminal is installed to run “" + name + "” in (set $TERMINAL to choose one)"
                                                                        : "Couldn’t start “" + name + "”");
    };
    if (programs::isExecutable(path)) { go(); return; }
    // Not marked as a program yet: making it one is the question
    askConfirm("Run “" + name + "”?",
               std::string(kind == programs::Kind::Script ? "A script (" + programs::interpreter(path) + ")" : "A program") +
                   " that isn’t marked as one yet. Running it marks it executable. Run only what you trust.",
               "Run", [this, path, go, name] {
        if (!programs::makeExecutable(path)) { toastError("Couldn’t make “" + name + "” executable"); return; }
        go();
    });
}

bool App::windowsProgram(const FileItem &f) {
    if (f.isDir || f.path.empty() || f.path[0] != '/') return false;
    auto &k = windowsKinds_[f.path];
    if (k.mtime != f.mtimeSec + 1) {  // +1: an unread entry (0) is never a match
        k.mtime = f.mtimeSec + 1;
        k.is = winapps::isWindowsProgram(f.path);
    }
    return k.is;
}

void App::runWindowsProgram(const std::string &path, const std::string &runner, bool shared, bool isolated) {
    const std::string name = std::filesystem::path(path).filename().string();
    winapps::Plan pl;
    if (!winapps::plan(path, runner.empty() ? windowsRunner_ : runner, !runner.empty(), shared, &pl)) {
        toastError(runner == "proton" ? "Proton needs umu-run and a Proton build (Lutris or Steam installs both)"
                 : runner == "wine"   ? "Wine isn’t installed"
                                      : "Running Windows programs needs Wine, or Proton with umu-run (Lutris installs both)");
        return;
    }
    pl.isolated = isolated && pl.runner.kind == winapps::RunnerKind::Wine;
    auto go = [this, path, pl, name] {
        if (!winapps::run(path, pl)) { toastError("Couldn’t start “" + name + "”"); return; }
        std::string msg = "Starting “" + name + "” with " + pl.runner.label + (pl.isolated ? ", isolated" : "");
        if (pl.newPrefix) msg += pl.runner.kind == winapps::RunnerKind::Proton ? ": the first start sets up its prefix and takes a while"
                                                                               : ": the first start sets up its prefix";
        toastInfo(msg);
    };
    const bool trusted = programs::isExecutable(path);
    if (trusted && !(pl.ownPrefix && pl.newPrefix)) { go(); return; }
    std::string message = "A Windows program, run with " + pl.runner.label + ". ";
    if (pl.ownPrefix && pl.newPrefix)
        message += "It looks like an installer, so it gets a prefix of its own (" + FsModel::collapseHome(pl.prefix) +
                   "): what it installs is kept apart. “Run in the shared prefix” in its menu puts it with the others. ";
    if (pl.isolated)
        message += "Isolated, it sees only its prefix, its own folder (read-only), the display, sound and the network: "
                   "not your home folder or the rest of the session. ";
    if (!trusted) message += pl.isolated ? "Running it marks it executable." : "Running it marks it executable. Run only what you trust.";
    askConfirm((pl.ownPrefix ? "Install “" : "Run “") + name + "”?", message, pl.ownPrefix ? "Install" : "Run",
               [this, path, go, name, trusted] {
        if (!trusted && !programs::makeExecutable(path)) { toastError("Couldn’t make “" + name + "” executable"); return; }
        go();
    });
}

void App::addToLutris(const std::string &path) {
    std::string err;
    if (!winapps::addToLutris(path, &err)) { toastError(err); return; }
    toastInfo("Opening Lutris to add “" + std::filesystem::path(path).stem().string() + "”");
}

void App::toggleFullscreen() {
    wl_.fullscreenToggle();
    dirty_ = true;
}

void App::askConfirm(std::string title, std::string message, std::string yes, std::function<void()> onYes) {
    confirm_.open = true;
    confirm_.title = std::move(title);
    confirm_.message = std::move(message);
    confirm_.yes = std::move(yes);
    confirm_.onYes = std::move(onYes);
    contextMenuOpen_ = false;
    dirty_ = true;
}

void App::runOp(std::function<std::string()> op) {
    std::thread([box = ops_, wake = wakeFn(), op = std::move(op)] {
        std::string err = op();
        {
            std::lock_guard lk(box->mu);
            if (!err.empty()) box->errors.push_back(std::move(err));
            box->done++;
        }
        wake();
    }).detach();
}

void App::adoptOps() {
    std::vector<std::string> errors;
    int done = 0;
    {
        std::lock_guard lk(ops_->mu);
        errors.swap(ops_->errors);
        std::swap(done, ops_->done);
    }
    if (!done) return;
    for (const auto &e : errors) toastError(e);
    fsModel_.refresh();
    dirty_ = true;
}

// ── The trash ──
void App::deletePaths(const std::vector<std::string> &paths) {
    if (paths.empty() || inAppStack()) return;
    askConfirm("Delete " + ops::names(paths) + " permanently?",
               "This can’t be undone.", "Delete", [this, paths] {
        for (const auto &p : paths) selectedPaths_.erase(p);
        selectedItem_ = -1;
        runOp([paths] {
            std::vector<std::string> failed;
            std::string last;
            for (const auto &p : paths) if (std::string e = ops::deletePermanently(p); !e.empty()) { failed.push_back(p); last = e; }
            if (failed.empty()) return std::string();
            return failed.size() == 1 ? last : "Couldn’t delete " + ops::names(failed) + ".";
        });
    });
}

void App::restorePaths(const std::vector<std::string> &paths) {
    std::vector<std::string> errors;
    for (const auto &p : paths) {
        if (!ops::isTrashItem(p)) continue;
        if (std::string e = ops::restore(p); !e.empty()) errors.push_back(e);
        selectedPaths_.erase(p);
    }
    for (const auto &e : errors) toastError(e);
    selectedItem_ = -1;
    fsModel_.refresh();
    dirty_ = true;
}

void App::askEmptyTrash() {
    const int n = ops::trashCount();
    if (n == 0) { toastInfo("The trash is empty"); return; }
    askConfirm("Empty the trash?", "The " + (n == 1 ? std::string("item") : std::to_string(n) + " items") +
               " in it will be deleted permanently. This can’t be undone.", "Empty trash", [this] {
        clearSelection();
        runOp([] { return ops::emptyTrash(); });
    });
}

// The drop target's highlight, over everything
void App::dropOverlay() {
    const auto &P = ui_.pal();
    auto ring = [&](kit::Box b, float radius) {
        fill(ui_, b, radius, fade(P.primary, 0.14f));
        stroke(ui_, b, radius, 2.f, fade(P.primary, 0.85f));
    };
    switch (dropTarget_.kind) {
    case DropTarget::Folder: {
        auto it = tileRects_.find(dropTarget_.path);
        if (it != tileRects_.end()) {
            const float panelX = float(wl_.width) - folderPanelW();
            const float statusY = float(wl_.height) - statusBarH();
            kit::Ui::Scope clip(ui_, {contentLeft_, kTitlebarH, std::max(0.f, panelX - contentLeft_), std::max(0.f, statusY - kTitlebarH)});
            ring(it->second, 12.f);
        }
        break;
    }
    case DropTarget::Tree:
        for (const auto &[box, path] : treeRects_)
            if (path == dropTarget_.path) { ring(box, radiusSm); break; }
        break;
    case DropTarget::Place:
    case DropTarget::Trash: {
        // The trash folder's row in the navigation tree
        if (dropTarget_.kind == DropTarget::Trash && px_ >= sidebarW_) {
            for (const auto &[box, path] : treeRects_)
                if (path == dropTarget_.path) { ring(box, radiusSm); break; }
            break;
        }
        auto it = placeRects_.find(dropTarget_.kind == DropTarget::Trash ? std::string("trash:") : dropTarget_.path);
        if (it == placeRects_.end() && dropTarget_.kind == DropTarget::Trash) {
            for (const auto &pl : fsModel_.places()) if (pl.id == "trash") { it = placeRects_.find(pl.path); break; }
        }
        if (it != placeRects_.end()) ring(it->second, radiusSm);
        break;
    }
    case DropTarget::Bookmark:
        if (shortcutsZone_.w > 0.f) {
            ring(shortcutsZone_, radiusSm);
            label(ui_, "Add to shortcuts", {shortcutsZone_.x, shortcutsZone_.y + shortcutsZone_.h * 0.5f - 10.f, shortcutsZone_.w, 20.f},
                  type::labelMedium, P.primary, kit::Align::Center);
        }
        break;
    case DropTarget::Stack:
        if (dropTarget_.path.empty()) {  // the status bar's button
            ring(stackBtnBox_.inset(-3.f, -3.f), ui_.shapeRadius(stackBtnBox_.h + 6.f));
            break;
        }
        [[fallthrough]];
    case DropTarget::View: {
        const float panelX = float(wl_.width) - folderPanelW();
        const float top = kTitlebarH + 4.f;
        const float bottom = float(wl_.height) - statusBarH() - 4.f;
        ring({contentLeft_ + 4.f, top, panelX - contentLeft_ - 8.f, bottom - top}, 14.f);
        break;
    }
    default: break;
    }
}

void App::toastError(std::string text) {
    toasts_.push_back({++toastSeq_, std::move(text), monoMs()});
    if (toasts_.size() > 3) toasts_.erase(toasts_.begin());
    dirty_ = true;
}

void App::showErrorDialog(std::string title, std::string msg) {
    errTitle_ = std::move(title);
    errMsg_ = std::move(msg);
    errDialogOpen_ = true;
    dirty_ = true;
}

// Any thread: wakes the loop, which marks the frame dirty itself (dirty_ is the UI thread's)
void App::wake() {
    if (waker_) waker_->wake();
}

std::vector<size_t> App::filteredIndices() const {
    const auto &items = fsModel_.items();
    std::vector<size_t> res;
    res.reserve(items.size());
    const std::string query = filterEdit_.text;
    if (query.empty()) {
        for (size_t i = 0; i < items.size(); ++i)
            if (pickShows(items[i])) res.push_back(i);
        return res;
    }
    std::string lquery;
    lquery.reserve(query.size());
    for (char c : query) lquery.push_back(char(std::tolower(static_cast<unsigned char>(c))));

    for (size_t i = 0; i < items.size(); ++i) {
        std::string lname;
        lname.reserve(items[i].name.size());
        for (char c : items[i].name) lname.push_back(char(std::tolower(static_cast<unsigned char>(c))));
        if (lname.find(lquery) != std::string::npos && pickShows(items[i])) {
            res.push_back(i);
        }
    }
    return res;
}

std::vector<FileItem> App::visibleItems() const {
    const auto &items = fsModel_.items();
    const auto indices = filteredIndices();
    std::vector<FileItem> res;
    res.reserve(indices.size());
    for (size_t i : indices) {
        if (i < items.size()) res.push_back(items[i]);
    }
    return res;
}

std::string App::itemGroupName(const FileItem &it) const {
    if (it.isDir) return "Folders";

    const GroupMode eff = effectiveGroupMode();
    switch (eff) {
        case GroupMode::None:
            return "";
        case GroupMode::Modified: {
            const int64_t nowSec = int64_t(std::time(nullptr));
            std::tm nowTm{};
            localtime_r(&nowSec, &nowTm);
            nowTm.tm_hour = 0; nowTm.tm_min = 0; nowTm.tm_sec = 0;
            const int64_t midnightToday = int64_t(std::mktime(&nowTm));
            const int64_t midnightYesterday = midnightToday - 86400;
            const int64_t thisWeekStart = midnightToday - nowTm.tm_wday * 86400;
            const int64_t lastWeekStart = thisWeekStart - 7 * 86400;
            nowTm.tm_mday = 1;
            const int64_t thisMonthStart = int64_t(std::mktime(&nowTm));
            nowTm.tm_mon = 0;
            const int64_t thisYearStart = int64_t(std::mktime(&nowTm));

            const int64_t t = it.mtimeSec;
            if (t >= midnightToday) return "Today";
            if (t >= midnightYesterday) return "Yesterday";
            if (t >= thisWeekStart) return "Earlier this week";
            if (t >= lastWeekStart) return "Last week";
            if (t >= thisMonthStart) return "Earlier this month";
            if (t >= thisYearStart) return "Earlier this year";
            return "Older";
        }
        case GroupMode::Size: {
            const uint64_t sz = static_cast<uint64_t>(std::max<int64_t>(0, it.sizeBytes));
            if (sz >= 1024ULL * 1024 * 1024) return "Gigantic (> 1 GB)";
            if (sz >= 100ULL * 1024 * 1024) return "Huge (100 MB – 1 GB)";
            if (sz >= 10ULL * 1024 * 1024) return "Large (10 – 100 MB)";
            if (sz >= 1024ULL * 1024) return "Medium (1 – 10 MB)";
            if (sz >= 100ULL * 1024) return "Small (100 KB – 1 MB)";
            return "Tiny (< 100 KB)";
        }
        case GroupMode::Type: {
            if (it.mime.rfind("image/", 0) == 0) return "Images";
            if (it.mime.rfind("video/", 0) == 0) return "Videos";
            if (it.mime.rfind("audio/", 0) == 0) return "Audio";
            if (it.mime == "application/pdf" || it.mime.rfind("text/", 0) == 0 || it.kind == "Document") return "Documents";
            if (it.mime.find("zip") != std::string::npos || it.mime.find("tar") != std::string::npos || it.mime.find("archive") != std::string::npos) return "Archives";
            if (it.kind == "Source code" || it.kind == "Code") return "Code";
            return "Other files";
        }
    }
    return "";
}

std::vector<App::FolderGroup> App::buildGroups(const std::vector<size_t> &indices) const {
    std::vector<FolderGroup> groups;
    if (indices.empty()) return groups;

    const GroupMode eff = effectiveGroupMode();
    if (eff == GroupMode::None) {
        groups.push_back({"", indices});
        return groups;
    }

    const auto &items = fsModel_.items();
    std::unordered_map<std::string, std::vector<size_t>> bucketMap;
    for (size_t idx : indices) {
        if (idx >= items.size()) continue;
        const std::string gName = itemGroupName(items[idx]);
        bucketMap[gName].push_back(idx);
    }

    std::vector<std::string> order;
    if (eff == GroupMode::Modified) {
        order = {"Folders", "Today", "Yesterday", "Earlier this week", "Last week",
                 "Earlier this month", "Earlier this year", "Older"};
    } else if (eff == GroupMode::Size) {
        order = {"Folders", "Gigantic (> 1 GB)", "Huge (100 MB – 1 GB)", "Large (10 – 100 MB)",
                 "Medium (1 – 10 MB)", "Small (100 KB – 1 MB)", "Tiny (< 100 KB)"};
    } else if (eff == GroupMode::Type) {
        order = {"Folders", "Images", "Videos", "Audio", "Documents", "Archives", "Code", "Other files"};
    }

    for (const auto &name : order) {
        auto it = bucketMap.find(name);
        if (it != bucketMap.end() && !it->second.empty()) {
            groups.push_back({name, std::move(it->second)});
            bucketMap.erase(it);
        }
    }

    // Catch any leftover buckets not in predefined list
    for (auto &pair : bucketMap) {
        if (!pair.second.empty()) {
            groups.push_back({pair.first, std::move(pair.second)});
        }
    }

    return groups;
}

std::vector<size_t> App::visualIndices() const {
    const auto indices = filteredIndices();
    const auto groups = buildGroups(indices);
    std::vector<size_t> visual;
    visual.reserve(indices.size());
    for (const auto &grp : groups) {
        for (size_t idx : grp.indices) {
            visual.push_back(idx);
        }
    }
    return visual;
}

void App::ensureItemVisible(int itemIndex) {
    if (itemIndex < 0) return;
    const auto &items = fsModel_.items();
    if (size_t(itemIndex) >= items.size()) return;

    const float left = contentLeft_;
    const float pw = folderPanelW();
    const float panelX = float(wl_.width) - pw;
    const float w = std::max(1.f, panelX - left);
    const float statusH = statusBarH();
    const float statusY = float(wl_.height) - statusH;
    const std::string curView = currentViewMode();
    const float headerH = (curView == "list") ? 34.f : 0.f;
    const float viewTop = kTitlebarH + stripH_ + headerH;  // the downloads strip, then the column header
    const float viewH = statusY - viewTop;
    if (viewH <= 0.f) return;

    const auto indices = filteredIndices();
    const auto groups = buildGroups(indices);
    const GroupMode eff = effectiveGroupMode();

    float itemY = -1.f;
    float itemH = 0.f;
    float totalH = 0.f;

    if (curView == "grid") {
        const float cellW = gridCellW();
        const float cellH = gridCellH();
        const int cols = std::max(1, int((w - 24.f) / cellW));

        float curY = viewTop;
        for (const auto &grp : groups) {
            if (eff != GroupMode::None && !grp.name.empty()) {
                curY += 34.f;
                totalH += 34.f;
            }
            const int groupRows = int((grp.indices.size() + cols - 1) / cols);
            for (size_t k = 0; k < grp.indices.size(); ++k) {
                if (grp.indices[k] == size_t(itemIndex)) {
                    const int row = int(k / cols);
                    itemY = curY + float(row) * cellH;
                    itemH = cellH;
                }
            }
            curY += float(groupRows) * cellH + (eff != GroupMode::None ? 8.f : 0.f);
            totalH += float(groupRows) * cellH + (eff != GroupMode::None ? 8.f : 0.f);
        }
    } else {
        const float rowH = listRowH();
        float curY = viewTop;
        for (const auto &grp : groups) {
            if (eff != GroupMode::None && !grp.name.empty()) {
                curY += 34.f;
                totalH += 34.f;
            }
            for (size_t idx : grp.indices) {
                if (idx == size_t(itemIndex)) {
                    itemY = curY;
                    itemH = rowH;
                }
                curY += rowH;
            }
            totalH += float(grp.indices.size()) * rowH + (eff != GroupMode::None ? 6.f : 0.f);
            if (eff != GroupMode::None) curY += 6.f;
        }
    }

    folderMaxScroll_ = std::max(0.f, totalH - viewH + 24.f);

    if (itemY >= 0.f) {
        float target = folderScroll_;
        if (itemY - target < viewTop + 8.f) {
            target = std::max(0.f, itemY - viewTop - 8.f);
        } else if (itemY + itemH - target > viewTop + viewH - 8.f) {
            target = std::min(folderMaxScroll_, itemY + itemH - viewTop - viewH + 8.f);
        }
        setFolderScrollImmediate(target);
        dirty_ = true;
    }
}

int App::itemAt(double x, double y) const {
    const float left = contentLeft_;
    const float pw = folderPanelW();
    const float panelX = float(wl_.width) - pw;
    const float w = std::max(1.f, panelX - left);
    const float statusH = statusBarH();
    const float statusY = float(wl_.height) - statusH;
    const std::string curView = currentViewMode();
    const float headerH = (curView == "list") ? 34.f : 0.f;
    const float viewTop = kTitlebarH + stripH_ + headerH;  // the downloads strip, then the column header
    const float viewH = statusY - viewTop;

    if (inStrip(x, y)) {
        for (const auto &[box, idx] : stripRects_)
            if (x >= box.x && x < box.right() && y >= box.y && y < box.bottom()) return int(idx);
        return -1;
    }
    if (x < left || x > panelX || y < viewTop || y > viewTop + viewH) return -1;

    const auto indices = filteredIndices();
    const auto groups = buildGroups(indices);
    const GroupMode eff = effectiveGroupMode();

    if (curView == "grid") {
        const float cellW = gridCellW();
        const float cellH = gridCellH();
        const int cols = std::max(1, int((w - 24.f) / cellW));
        const float actualCellW = (w - 24.f) / float(cols);

        float curY = viewTop - folderScroll_;
        for (const auto &grp : groups) {
            if (eff != GroupMode::None && !grp.name.empty()) {
                curY += 34.f;
            }
            const int groupRows = int((grp.indices.size() + cols - 1) / cols);
            for (size_t k = 0; k < grp.indices.size(); ++k) {
                const int col = int(k % cols);
                const int row = int(k / cols);
                const float cx = left + 12.f + float(col) * actualCellW;
                const float cy = curY + float(row) * cellH;
                if (x >= cx && x <= cx + actualCellW && y >= cy && y <= cy + cellH) {
                    return int(grp.indices[k]);
                }
            }
            curY += float(groupRows) * cellH + (eff != GroupMode::None ? 8.f : 0.f);
        }
    } else {
        const float rowH = listRowH();
        float curY = viewTop - folderScroll_;
        for (const auto &grp : groups) {
            if (eff != GroupMode::None && !grp.name.empty()) {
                curY += 34.f;
            }
            for (size_t idx : grp.indices) {
                const float ry = curY;
                curY += rowH;
                if (x >= left + 12.f && x <= left + w - 12.f && y >= ry && y <= ry + rowH) {
                    return int(idx);
                }
            }
            if (eff != GroupMode::None) curY += 6.f;
        }
    }
    return -1;
}

std::vector<size_t> App::indicesIn(kit::Box r) const {
    std::vector<size_t> hits;
    const float left = contentLeft_;
    const float pw = folderPanelW();
    const float panelX = float(wl_.width) - pw;
    const float w = std::max(1.f, panelX - left);
    const std::string curView = currentViewMode();
    const float headerH = (curView == "list") ? 34.f : 0.f;
    const float viewTop = kTitlebarH + stripH_ + headerH;  // the downloads strip, then the column header

    const auto indices = filteredIndices();
    const auto groups = buildGroups(indices);
    const GroupMode eff = effectiveGroupMode();

    auto intersects = [](kit::Box a, kit::Box b) {
        return !(a.right() < b.x || a.x > b.right() || a.bottom() < b.y || a.y > b.bottom());
    };

    if (curView == "grid") {
        const float cellW = gridCellW();
        const float cellH = gridCellH();
        const int cols = std::max(1, int((w - 24.f) / cellW));
        const float actualCellW = (w - 24.f) / float(cols);

        float curY = viewTop - folderScroll_;
        for (const auto &grp : groups) {
            if (eff != GroupMode::None && !grp.name.empty()) {
                curY += 34.f;
            }
            const int groupRows = int((grp.indices.size() + cols - 1) / cols);
            for (size_t k = 0; k < grp.indices.size(); ++k) {
                const int col = int(k % cols);
                const int row = int(k / cols);
                const float cx = left + 12.f + float(col) * actualCellW;
                const float cy = curY + float(row) * cellH;
                const Box itemBox{cx + 4.f, cy + 4.f, actualCellW - 8.f, cellH - 8.f};
                if (intersects(r, itemBox)) {
                    hits.push_back(grp.indices[k]);
                }
            }
            curY += float(groupRows) * cellH + (eff != GroupMode::None ? 8.f : 0.f);
        }
    } else {
        const float rowH = listRowH();
        float curY = viewTop - folderScroll_;
        for (const auto &grp : groups) {
            if (eff != GroupMode::None && !grp.name.empty()) {
                curY += 34.f;
            }
            for (size_t idx : grp.indices) {
                const float ry = curY;
                curY += rowH;
                const Box rowBox{left + 12.f, ry, w - 24.f, rowH};
                if (intersects(r, rowBox)) {
                    hits.push_back(idx);
                }
            }
            if (eff != GroupMode::None) curY += 6.f;
        }
    }
    return hits;
}

const PlaceItem *App::placeAt(double x, double y) const {
    if (x < 0 || x > sidebarW_ || y < kTitlebarH + 12.f || y >= float(wl_.height) - 46.f) {
        return nullptr;
    }
    const float sw = sidebarW_;
    const float itemW = sw - 16.f;
    const float groupH = 30.f;
    if (y >= float(wl_.height) - 46.f - 6.f) return nullptr;  // below the list (Settings)
    float curY = kTitlebarH + 12.f - sidebarScroll_;
    std::string currentSec;

    for (const auto &pl : fsModel_.places()) {
        if (pl.section != currentSec) {
            currentSec = pl.section;
            if (curY + sidebarScroll_ > kTitlebarH + 16.f) {
                curY += 16.f;
            }
            curY += groupH;
        }
        const bool isDevice = (pl.section == "Devices");
        const float rH = (isDevice || !pl.subtitle.empty()) ? 48.f : 36.f;
        const Box rb{8.f, curY, itemW, rH};
        if (rb.contains(float(x), float(y))) {
            return &pl;
        }
        curY += rH + 2.f;
    }
    return nullptr;
}

void App::focus(int f) {
    if (focus_ == f) return;
    if (focus_ == 3 && f != 3) {
        commitComment();
    }
    if (focus_ == 10 && f != 10) docCommitNote();
    if (focus_ == 1 && f != 1 && filterEdit_.text.empty()) filterPopoutOpen_ = false;
    if (f) kb_.key.clear();  // a field has the keyboard now, not a control
    focus_ = f;
    if (focus_) timer(caretFd_, 500, true);
    else timer(caretFd_, 0);
    dirty_ = true;
}

kit::LineEdit &App::editFor(int f) {
    if (f == 2) return pathEdit_;
    if (f == 4) return nameDlg_.edit;
    if (f == 5) return pwDlg_.edit;
    if (f == 6) return pickName_;
    if (f == 7) return page_.docUi.find;
    if (f == 8) return page_.docUi.props[std::clamp(page_.docUi.propFocus, 0, 11)];
    if (f == 9) return page_.docUi.tagIn;
    if (f == 10) return conflictDlg_.edit;
    return filterEdit_;
}

void App::loadThemeConfig() {
    stillwater::ui::loadTheme(theme_);
    themeStamp_ = stillwater::ui::themeStamp();
    nextTheme_ = monoMs() + 2000;

    barOpacity_ = 0.76f;
    shelfOpacity_ = (theme_.sheetOpacity >= 0) ? theme_.sheetOpacity : 0.50f;
    cornerRadius_ = 18.f;

    auto parseJsonFile = [this](const std::string &path) {
        std::ifstream in(path);
        if (!in) return;
        std::string line;
        bool inSurf = false;
        while (std::getline(in, line)) {
            auto r = line.find("\"frameRadiusPx\"");
            if (r != std::string::npos) {
                auto colon = line.find(':', r);
                if (colon != std::string::npos) {
                    float v = 18.f;
                    if (std::sscanf(line.c_str() + colon + 1, "%f", &v) == 1) {
                        cornerRadius_ = std::clamp(v, 0.f, 40.f);
                    }
                }
            }
            if (line.find("\"surfaceOpacity\"") != std::string::npos) inSurf = true;
            if (inSurf) {
                auto p = line.find("\"bar\"");
                if (p != std::string::npos) {
                    auto colon = line.find(':', p);
                    if (colon != std::string::npos) {
                        float v = 76.f;
                        if (std::sscanf(line.c_str() + colon + 1, "%f", &v) == 1) {
                            barOpacity_ = std::clamp(v / 100.f, 0.f, 1.f);
                        }
                    }
                }
                auto s = line.find("\"shelf\"");
                if (s != std::string::npos) {
                    auto colon = line.find(':', s);
                    if (colon != std::string::npos) {
                        float v = 50.f;
                        if (std::sscanf(line.c_str() + colon + 1, "%f", &v) == 1) {
                            shelfOpacity_ = std::clamp(v / 100.f, 0.f, 1.f);
                        }
                    }
                }
                if (line.find('}') != std::string::npos) inSurf = false;
            }
        }
    };

    const std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
    const std::string xdg = std::getenv("XDG_CONFIG_HOME") ? std::getenv("XDG_CONFIG_HOME") : (home + "/.config");
    parseJsonFile(xdg + "/myshell/theme.json");
    parseJsonFile(stillwater::iface::accountConfigPath("app_theme.json"));
}

int App::run() {
    accessStart();
    while (wl_.running) {
        stall::tick();
        mediaViewer_.update();
        pageVideoUpdate();
        if (galleryFromPage_ && !mediaViewer_.isOpen()) {
            // The gallery is going: the page follows to the one it ended on (and it shrinks back into it)
            galleryFromPage_ = false;
            const std::string p = mediaViewer_.currentPath();
            const auto &items = fsModel_.items();
            if (page_.open && p != page_.path)
                for (size_t i = 0; i < items.size(); ++i)
                    if (items[i].path == p) {
                        page_.path = page_.shownPath = p;
                        page_.scroll = 0.f;
                        pageResetFolder();
                        if (!pagePooled()) {
                            selectedPaths_ = {p};
                            selectedItem_ = selectAnchor_ = lastToggledItem_ = int(i);
                        }
                        requestPeek(items[i]);
                        break;
                    }
            dirty_ = true;
        }
        if (!registry_.empty()) {
            registry_.tick();
        }
        if (touchHand_.active()) applyTouch(touchHand_.tick(monoMs()));
        if (wl_display_dispatch_pending(wl_.display) < 0) return 1;
        const uint64_t now = monoMs();
        if (now >= nextTheme_) {
            nextTheme_ = now + 2000;
            const auto stamp = stillwater::ui::themeStamp();
            if (stamp != themeStamp_) {
                loadThemeConfig();
                dirty_ = true;
            }
            // The file tracker learned who wrote something (a download finishing, the browser
            // history naming its app): Recent's Source column and the cards follow.
            if (TrackerIndex::instance().poll()) {
                if (fsModel_.isRecent()) fsModel_.refresh();
                dirty_ = true;
            }
            // Free space and the plugins' places (Drive's state): no longer on every reload
            refreshPlacesIfChanged();
            // Stacks another window (or the agents) changed; the shown stack's files looked at
            // again (one gone, back, renamed elsewhere): no inotify reaches across folders
            if (stacks_.reloadIfChanged()) stacksChanged();
            else if (fsModel_.isStack() && !page_.open && !dragOut_) { fsModel_.refresh(); dirty_ = true; }
            // Archives no window shows close after a few minutes (one being copied from stays)
            if (now >= nextIdleCheck_) {
                nextIdleCheck_ = now + 30000;
                archives_.closeIdle({currentPath_}, transfers_.running());
            }
        }
        if (dirty_ && wl_.configured && wl_.ready) {
            paint();
            kbPainted();
        }
        access_->window(pick_ && !pick_->title.empty() ? pick_->title : "Files", wl_.width, wl_.height, wl_.activated);
        while (wl_display_prepare_read(wl_.display) != 0)
            if (wl_display_dispatch_pending(wl_.display) < 0) return 1;
        const int flushed = wl_display_flush(wl_.display);
        if (flushed < 0 && errno != EAGAIN) { wl_display_cancel_read(wl_.display); return 1; }

        int mpvFd = mediaViewer_.eventFd();
        const int pageMpvFd = pageVideoFd();
        wmMenu_.ensureConnected(monoMs());
        wmMenu_.publish(buildInternalMenuState());
        pollfd fds[] = {
            {wl_display_get_fd(wl_.display), short(POLLIN | (flushed < 0 ? POLLOUT : 0)), 0},
            {input_.repeatFd(), POLLIN, 0},
            {caretFd_, POLLIN, 0},
            {inotifyFd_ >= 0 ? inotifyFd_ : -1, POLLIN, 0},
            {wakeFd_ >= 0 ? wakeFd_ : -1, POLLIN, 0},
            {mpvFd >= 0 ? mpvFd : -1, POLLIN, 0},
            {inotifyDebounceFd_, POLLIN, 0},
            {mountsFd_, POLLPRI, 0},
            {pageMpvFd, POLLIN, 0},
            {wmMenu_.fd(), POLLIN, 0},
            {access_->fd(), POLLIN, 0},
            {navTree_->watchFd(), POLLIN, 0},
        };
        uint64_t deadline = nextTheme_;
        if (toastExpiry_ && toastExpiry_ < deadline) deadline = toastExpiry_;
        const auto beforePoll = monoMs();
        // At most a second asleep: the stall reporter takes 3 s of silence as a stall
        int wait = int(std::min(uint64_t(1000), deadline > beforePoll ? deadline - beforePoll : 0));
        if (prefsDue_ && prefsDue_ > beforePoll) wait = std::min(wait, int(prefsDue_ - beforePoll) + 1);
        if (const uint64_t t = touchHand_.nextMs(); t)
            wait = std::min(wait, int(t > beforePoll ? t - beforePoll : 0));
        if (dirty_ || mediaViewer_.isOpen()) wait = 16;
        const int result = poll(fds, std::size(fds), wait);
        if (result < 0) { wl_display_cancel_read(wl_.display); if (errno == EINTR) continue; return 1; }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(wl_.display) < 0) return 1; }
        else wl_display_cancel_read(wl_.display);
        if (fds[0].revents & (POLLERR | POLLHUP)) return 1;
        if (fds[1].revents & POLLIN) input_.repeat();
        if (fds[10].revents & POLLIN && access_->take()) dirty_ = true;
        if (fds[11].revents & POLLIN) navTree_->drainWatches();
        if (navTree_->take()) dirty_ = true;
        if (fds[2].revents & POLLIN) { drain(caretFd_); if (focus_) dirty_ = true; }
        if (fds[3].revents & POLLIN) { drainInotify(); }
        if (fds[4].revents & POLLIN) {
            drain(wakeFd_);
            dirty_ = true;
            if (term_) term_->pump();  // what the page's shell wrote
            fsModel_.adoptCounts();
            adoptEjects();
            adoptOffers();
            adoptOps();
            adoptArchives();
            adoptWasmArchives();
            for (ArchiveWasmHost *host : {&pkgInspectorWasm_, &winInspectorWasm_, &folderCardsWasm_, &docCardsWasm_, &mediaCardsWasm_}) {
                for (auto &r : host->poll()) {
                    if (r.kind == ArchiveWasmHost::Result::Inspected || r.kind == ArchiveWasmHost::Result::Fallback) dirty_ = true;
                    else if (r.kind == ArchiveWasmHost::Result::Toast) {
                        if (r.severity >= 3) toastError(r.message);
                        else toastInfo(r.message);
                    }
                }
            }
            adoptInstaller();
            adoptPackages();
        }
        if (fds[5].revents & POLLIN) { dirty_ = true; }
        if (fds[8].revents & POLLIN) { dirty_ = true; }
        if (fds[6].revents & POLLIN) {
            drain(inotifyDebounceFd_);
            inotifyArmed_ = false;
            lastInotifyReload_ = monoMs();
            if (currentPath_ == AppInstaller::applicationsDir()) installer_.sync();  // added, trashed, deleted
            fsModel_.refresh();
            if (NavTree::slow(currentPath_)) navTree_->changed(currentPath_);
            details_.invalidate();  // the folder's totals, an item's times
            dirty_ = true;
        }
        notePrefs();
        if (fds[7].revents & (POLLPRI | POLLERR)) {
            drainMounts();
            refreshPlacesIfChanged();
        }
        if (fds[9].revents & (POLLIN | POLLERR | POLLHUP)) {
            wmMenu_.pump();
            dirty_ = true;
        }
        if (toastExpiry_ && monoMs() >= toastExpiry_) dirty_ = true;
    }
    return 0;
}

void App::paint() {
    const double tP0 = traceNow();
    double tViewer = tP0, tEnd = tP0;
    thumbCache_.frame(32);
    dirty_ = false;
    kbSync();
    collectTransfers();
    {
        const uint64_t nowMs = monoMs();
        std::erase_if(toasts_, [&](const Toast &t) { return nowMs - t.born > kToastMs; });
        // A toast needs no frames while it sits there: the loop wakes when the next one goes,
        // when a finished card goes, and each second while a job runs (its stall check)
        toastExpiry_ = 0;
        auto soonest = [&](uint64_t at) { if (!toastExpiry_ || at < toastExpiry_) toastExpiry_ = at; };
        for (const auto &t : toasts_) soonest(t.born + kToastMs + 1);
        for (const auto &[id, at] : xferEnded_) soonest(at + kXferDoneMs + 1);
        if (transfers_.running()) soonest(nowMs + 1000);
    }
    // A job that is copying: its thread wakes the loop with progress (every 80 ms); keep painting
    // so the bar eases between those. One waiting on a question needs no frames.
    for (const auto &v : transfers_.jobs())
        if (v.state == Transfers::State::Running && v.prompt.kind == Transfers::Prompt::None) { dirty_ = true; break; }
    egl_.gpu().setUiFamily(theme_.font);
    const auto now = monoMs();
    lastPaint_ = now;

    if (mediaViewer_.isVisible()) {
        if (!viewerSnapTaken_) {  // the frame before the viewer, still the last picture
            viewerSnapTaken_ = true;
            viewerPre_ = frameDamage_.lastPicture();
            viewerSnap_.reset();
        }
    } else {
        viewerSnapTaken_ = false;
        viewerPre_.reset();
        viewerSnap_.reset();
    }
    SkCanvas *recCanvas = frameDamage_.begin(wl_.width, wl_.height, wl_.scale);
    ui_.begin(recCanvas, egl_.gpu(), theme_, now, cornerRadius_, wl_.width, wl_.height);
    ui_.setPixelScale(float(wl_.scale));  // the frame records in logical px; snaps aim at device px
    // The snapshot frames don't record the folder view: keep the tile rectangles the hero flies from.
    if (!(mediaViewer_.isOpen() && viewerSnap_)) heroRects_.clear();
    tileRectsPrev_ = std::move(tileRects_);
    tileRects_.clear();
    folderIconsPrev_ = std::move(folderIcons_);
    folderIcons_.clear();

    // Fluid animations for sidebar and panel
    const bool sidebarEffectiveOpen = sidebarOpen_ && !sidebarAutoCollapsed();
    const bool panelEffectiveOpen = panelOpen_ && !panelAutoHidden();

    const bool shadeShown = sidebarEffectiveOpen || sidebarHover_;
    const float targetContentLeft = sidebarEffectiveOpen ? kSidebarFull : kSidebarRail;
    contentLeft_ = ui_.ease("sidebar/content", targetContentLeft, "emphasized", true);

    const float targetSidebarW = shadeShown ? kSidebarFull : kSidebarRail;
    sidebarW_ = ui_.ease("sidebar/width", targetSidebarW, "emphasized", true);

    if (!panelDragging_) {
        panelW_ = ui_.ease("panel/width", panelEffectiveOpen ? panelTargetW_ : 0.f, "emphasized", true);
    }

    const bool shadeOverPage = sidebarW_ > contentLeft_ + 0.5f && !wl_.fullscreen;
    bool pageDrawn = false;
    // Fully under the viewer nothing below is visible: don't record or replay it every frame.
    if (mediaViewer_.isOpen() && !mediaViewer_.covering() && viewerSnap_) {
        recCanvas->save();
        recCanvas->drawImageRect(viewerSnap_, SkRect::MakeWH(float(wl_.width), float(wl_.height)),
                                 SkSamplingOptions(), nullptr);
        recCanvas->restore();
    } else if (!mediaViewer_.covering()) {
        double t1 = traceNow(), t2 = t1, t3 = t1;
        if (settingsOpen_) {
            settingsView();
            t1 = t2 = traceNow();
        } else {
            {
                // Under an open page the folder isn't there to press
                std::optional<kit::Ui::Quiet> under;
                if (page_.open) under.emplace(ui_);
                folderView();
            }
            t1 = traceNow();
            // Under an open page the details pane isn't seen (and the page asks Details itself)
            if (panelW_ > 1.f && page_.shownPath.empty()) panel();
            t2 = traceNow();
        }
        // The narrow window's shade (wider than the content's left edge) lies over the item page too
        if (shadeOverPage && !settingsOpen_) { itemPage(); pageDrawn = true; }
        if (sidebarW_ > 0.5f) sidebar();
        t3 = traceNow();
        titlebar();
        if (dropTarget_.kind != DropTarget::None) dropOverlay();
        {
            const bool wantFilterPopout = !mediaViewer_.isOpen() && !settingsOpen_ && !page_.open &&
                                          filterCompact_ && (filterPopoutOpen_ || !filterEdit_.text.empty());
            const float ft = kit::menuProgress(ui_, "filterpop/t", wantFilterPopout);
            if (wantFilterPopout || ft > 0.004f) {
                if (wantFilterPopout && ft < 0.01f) filterPopBoxValid_ = false;
                const SkPoint origin{filterBtnX_ + filterBtnW_ / 2.f, kTitlebarH - 8.f};
                const auto motion = kit::beginMenuMotion(ui_, {filterPopBoxX_, filterPopBoxY_, filterPopBoxW_, filterPopBoxH_},
                                                         kit::menuCorner(ui_, radiusMd), origin, ft, filterPopBoxValid_);
                {
                    std::optional<kit::Ui::Quiet> gone;
                    if (!wantFilterPopout) gone.emplace(ui_);
                    filterPopout();
                }
                kit::endMenuMotion(ui_, motion);
            }
        }
        if (traceOn() && traceNow() - tP0 > 30.0)
            std::fprintf(stderr, "[files-trace]   folderView %.0f, panel %.0f, sidebar %.0f, titlebar %.0f\n",
                         t1 - tP0, t2 - t1, t3 - t2, traceNow() - t3);
    }
    {
        // On the system's hero spring or the style's curves; closing runs it backwards and keeps drawing until it is gone.
        const float mt = kit::menuProgress(ui_, "ctxmenu/t", contextMenuOpen_);
        if (contextMenuOpen_ || mt > 0.004f) {
            // Revealed from the point of the placed menu nearest the pointer / button (the menu
            // is moved to stay on screen, so the pointer is often outside it), as a window
            // spawns (kit/menu_motion.hpp). The last drawn box is used; the first frame of an
            // open has none yet, and shows nothing.
            if (contextMenuOpen_ && mt < 0.01f) menuBoxValid_ = false;
            float ox = menuX_, oy = menuY_;
            if (menuX_ == menuAnchorForX_ && menuY_ == menuAnchorForY_) ox = menuAnchorX_, oy = menuAnchorY_;
            const auto motion = kit::beginMenuMotion(ui_, {menuBoxX_, menuBoxY_, menuBoxW_, menuBoxH_}, kit::menuCorner(ui_, radiusMd), {ox, oy}, mt, menuBoxValid_);
            {
                // Closed, it isn't there any more to read or to Tab past, nor over what it covers
                std::optional<kit::Ui::Quiet> gone;
                if (!contextMenuOpen_) gone.emplace(ui_);
                contextMenu();
            }
            kit::endMenuMotion(ui_, motion);
        }
    }
    if (!settingsOpen_ && !mediaViewer_.covering() && !pageDrawn) itemPage();
    if (openWithDialogOpen_) openWithDialog();
    toasts();
    if (errDialogOpen_) errorDialog();
    if (nameDlg_.open) nameDialog();
    if (conflictDlg_.open) conflictDialog();
    if (confirm_.open) confirmDialog();
    if (extractDlg_.open) extractDialog();
    if (pwDlg_.open) passwordDialog();
    if (!registry_.empty() && registry_.hasOverlay()) {
        const kit::Ui::Group told(ui_, "pluginDialog", kit::Role::Dialog);
        registry_.renderOverlay(ui_, float(wl_.width), float(wl_.height));
    }

    const double tV0 = traceNow();
    if (mediaViewer_.isVisible()) {
        std::optional<kit::Ui::Quiet> gone;
        if (!mediaViewer_.isOpen()) gone.emplace(ui_);
        const kit::Ui::Group told(ui_, "viewer", kit::Role::Panel, "Viewer");
        mediaViewer_.setWindowState(wl_.maximized, wl_.activated);
        mediaViewer_.paint(recCanvas, ui_, theme_, wl_.scale, wl_.width, wl_.height, now, egl_.gpu());
    }
    tViewer = traceNow() - tV0;
    const double tRec = tV0 - tP0;

    ui_.end();
    wl_.touch(ui_);
    access_->painted(ui_.moving(), now);
    if (ui_.moving()) dirty_ = true;

    // Transparency: shelf (sidebar) and titlebar gain transparency via bounds.
    if (mediaViewer_.covering()) {
        wl_.geometry(false, 0, false, 0);
    } else {
        const float dockedT = std::clamp((contentLeft_ - kSidebarRail) / (kSidebarFull - kSidebarRail), 0.f, 1.f);
        wl_.geometry(glass() && dockedT > 0.001f, int(std::ceil(contentLeft_)), glass(), int(kTitlebarH));
    }

    const int age = egl_.bufferAge();
    const double tD0 = traceNow();
    const SkRegion &repaint = frameDamage_.end(age);
    const double tD1 = traceNow();
    double tG1 = tD1, tS1 = tD1;

    std::vector<EGLint> damageRects;
    if (!repaint.isEmpty() || !frameDamage_.enabled()) {
        auto *surface = egl_.begin();
        if (!warmed_ && surface && ++warmFrames_ >= 3) {
            // Warm-up: the first use of each draw the viewer makes (rounded image clip, layer alpha,
            // arcs, a texture upload) compiles a shader and stalls its frame. Do them once, off screen.
            warmed_ = true;
            if (sk_sp<SkSurface> off = surface->makeSurface(SkImageInfo::MakeN32Premul(96, 96))) {
                SkCanvas *oc = off->getCanvas();
                SkBitmap bm;
                bm.allocN32Pixels(16, 16);
                bm.eraseColor(0xff808080);
                bm.setImmutable();
                sk_sp<SkImage> img = bm.asImage();
                SkPaint p;
                p.setAntiAlias(true);
                const SkRect box = SkRect::MakeWH(80.f, 80.f);
                oc->save();
                oc->clipRRect(SkRRect::MakeRectXY(box, 6.f, 6.f), true);
                oc->drawImageRect(img, box, SkSamplingOptions(SkFilterMode::kLinear), &p);
                oc->restore();
                oc->saveLayerAlphaf(&box, 0.5f);
                oc->drawRRect(SkRRect::MakeRectXY(box, 12.f, 12.f), p);
                oc->restore();
                SkPaint arc = p;
                arc.setStyle(SkPaint::kStroke_Style);
                arc.setStrokeWidth(3.f);
                arc.setStrokeCap(SkPaint::kRound_Cap);
                oc->drawArc(box, 0.f, 100.f, false, arc);
                oc->drawCircle(40.f, 40.f, 20.f, p);
                if (auto *dc = GrAsDirectContext(off->recordingContext())) dc->flushAndSubmit(off.get());
            }
        }
        if (viewerPre_ && !viewerSnap_ && surface) {
            // One replay of the pre-viewer frame into an offscreen image
            SkImageInfo info = SkImageInfo::MakeN32Premul(surface->width(), surface->height());
            if (sk_sp<SkSurface> off = surface->makeSurface(info)) {
                off->getCanvas()->clear(SK_ColorTRANSPARENT);
                off->getCanvas()->scale(float(wl_.scale), float(wl_.scale));
                off->getCanvas()->drawPicture(viewerPre_);
                viewerSnap_ = off->makeImageSnapshot();
            }
            viewerPre_.reset();
        }
        if (navOld_ && !navOldSnap_ && surface) {
            // One replay of the pre-navigation frame into an offscreen FBO image cropped to the
            // folder viewport before generating mipmaps, so adjacent panes (titlebar, sidebar,
            // status bar, details panel) cannot bleed into the 4 edges while scaling down.
            const float s = std::max(0.5f, float(wl_.scale));
            const bool canCrop = !navOldView_.isEmpty() && navOldView_.width() >= 1.f && navOldView_.height() >= 1.f;
            if (canCrop) {
                const SkRect devV = SkRect::MakeLTRB(navOldView_.fLeft * s, navOldView_.fTop * s,
                                                     navOldView_.fRight * s, navOldView_.fBottom * s);
                const SkIRect pxV = devV.roundIn();
                if (pxV.width() > 0 && pxV.height() > 0) {
                    SkImageInfo info = SkImageInfo::MakeN32Premul(pxV.width(), pxV.height());
                    if (sk_sp<SkSurface> off = surface->makeSurface(info)) {
                        SkCanvas *oc = off->getCanvas();
                        oc->clear(SK_ColorTRANSPARENT);
                        oc->translate(-float(pxV.fLeft), -float(pxV.fTop));
                        oc->scale(s, s);
                        oc->clipRect(navOldView_);
                        oc->drawPicture(navOld_);
                        navOldSnap_ = off->makeImageSnapshot();
                        if (navOldSnap_) {
                            if (auto mm = navOldSnap_->withDefaultMipmaps()) navOldSnap_ = std::move(mm);
                        }
                        navOldCropped_ = (navOldSnap_ != nullptr);
                        navOldW_ = float(pxV.width()) / s;
                        navOldH_ = float(pxV.height()) / s;
                    }
                }
            }
            if (!navOldSnap_) {
                // Fallback: full-window snapshot without mipmaps so adjacent panes don't bleed in
                SkImageInfo info = SkImageInfo::MakeN32Premul(surface->width(), surface->height());
                if (sk_sp<SkSurface> off = surface->makeSurface(info)) {
                    off->getCanvas()->clear(SK_ColorTRANSPARENT);
                    off->getCanvas()->scale(s, s);
                    off->getCanvas()->drawPicture(navOld_);
                    navOldSnap_ = off->makeImageSnapshot();
                    navOldCropped_ = false;
                    navOldW_ = float(wl_.width);
                    navOldH_ = float(wl_.height);
                }
            }
            navOld_.reset();
        }
        if (!pendingFolderTiles_.empty() && surface) {
            for (auto &pt : pendingFolderTiles_) {
                const int pxW = std::max(1, int(std::ceil(pt.w * float(pt.scale))));
                const int pxH = std::max(1, int(std::ceil(pt.h * float(pt.scale))));
                SkImageInfo info = SkImageInfo::MakeN32Premul(pxW, pxH);
                if (sk_sp<SkSurface> off = surface->makeSurface(info)) {
                    off->getCanvas()->clear(SK_ColorTRANSPARENT);
                    off->getCanvas()->drawPicture(pt.pic);
                    folderTiles_[pt.index] = {pt.hash, pt.w, pt.h, pt.scale, off->makeImageSnapshot(), folderTileFrame_};
                }
            }
            pendingFolderTiles_.clear();
        }
        frameDamage_.paint(surface, damageRects);
        tG1 = traceNow();
        wl_.frame();
        if (!egl_.swap(surface, damageRects)) {
            frameDamage_.invalidate();
            dirty_ = true;
        }
        tS1 = traceNow();
    }
    cursor();
    tEnd = traceNow();
    if (traceOn() && tEnd - tP0 > 30.0)
        std::fprintf(stderr, "[files-trace] paint %.0f ms: record(ui) %.0f, viewer %.0f, damage-hash %.0f, gpu-replay %.0f, swap %.0f\n",
                     tEnd - tP0, tRec, tViewer, tD1 - tD0, tG1 - tD1, tS1 - tG1);
}

uint32_t App::edges() const {
    return 0;
}

void App::cursor() {
    if (mediaViewer_.pointerHidden()) {
        input_.hideCursor();
        return;
    }
    uint32_t e = edges();
    if (panelDragging_) {
        input_.cursor(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE);
        return;
    }
    const float pw = panelW_;
    const float panelX = float(wl_.width) - pw;
    const float statusH = statusBarH();
    const float panelH = std::max(0.f, float(wl_.height) - statusH - kTitlebarH);
    const float handleY = kTitlebarH + (panelH - 44.f) / 2.f;
    if (!panelAutoHidden() && pw > 0.5f &&
        px_ >= panelX - 8.f && px_ <= panelX + 8.f &&
        py_ >= handleY && py_ <= handleY + 44.f) {
        input_.cursor(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE);
        return;
    }
    if (ui_.hovered("panel/location") || ui_.under(0).rfind("crumb/", 0) == 0) {
        input_.cursor(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
        return;
    }
    if (!e) input_.cursor(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
    else if (e == XDG_TOPLEVEL_RESIZE_EDGE_TOP || e == XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM) input_.cursor(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE);
    else if (e == XDG_TOPLEVEL_RESIZE_EDGE_LEFT || e == XDG_TOPLEVEL_RESIZE_EDGE_RIGHT) input_.cursor(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE);
    else if (e == XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT || e == XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT) input_.cursor(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NWSE_RESIZE);
    else input_.cursor(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NESW_RESIZE);
}

// INTENTIONAL DESIGN / UX CONTRACT:
// When the media viewer is open, all pointer clicks that are not on viewer toolbar
// controls (widgets with IDs starting with "viewer/") MUST route directly to
// mediaViewer_.button(...). Never consume them as background folder clicks!
void App::onMotion(double x, double y, bool fromPointer) {
    if (fromPointer && Ui::setTouchOnly(false)) dirty_ = true;
    const double prevPx = px_;
    px_ = x; py_ = y;
    dirty_ |= ui_.pointerMove(x, y);
    if (fromPointer) dirty_ = true; // pointer motion smoothly drives video storyboard scrubbing & hover visuals
    if (mediaViewer_.isOpen()) {
        const auto dragEv = ui_.drag();
        if (dragEv) mediaViewer_.handleUiEvent(dragEv);
        if (fromPointer || dragEv) mediaViewer_.pointerMove(x, y);
        return;
    }

    if (page_.open && page_.mouseDown && !page_.selection) {
        // A drag across the page swipes it, as a finger would
        const float dx = float(x) - page_.mouseStartX;
        if (!page_.mouseMoved && std::abs(dx) >= 10.f) {
            page_.mouseMoved = true;
            page_.swiping = true;
        }
        if (page_.mouseMoved) {
            page_.swipe = page_.mouseStartSwipe + dx;
            dirty_ = true;
        }
        return;
    }

    if (panelDragging_) {
        const float delta = float(panelDragStartX_) - float(x);
        if (std::abs(delta) >= 3.f) panelDragMoved_ = true;
        const float maxW = std::min(480.f, float(wl_.width) * 0.45f);
        panelTargetW_ = std::clamp(panelDragStartW_ + delta, 200.f, maxW);
        ui_.snap("panel/width", panelTargetW_);
        panelW_ = panelTargetW_;
        dirty_ = true;
    }

    if (folderScrollDragging_) {
        const float viewTop = (currentViewMode() == "list") ? (kTitlebarH + 34.f) : kTitlebarH;
        const float statusH = statusBarH();
        const float statusY = float(wl_.height) - statusH;
        const float viewH = statusY - viewTop;
        const float trackH = std::max(10.f, viewH - 12.f);
        const float thumbH = std::max(28.f, trackH * (viewH / (viewH + folderMaxScroll_)));
        const float availTrack = std::max(1.f, trackH - thumbH);
        const float deltaY = float(y) - folderDragStartY_;
        setFolderScrollImmediate(folderDragStartScroll_ + deltaY * (folderMaxScroll_ / availTrack));
        dirty_ = true;
    }

    if (fromPointer && dragPending_ && !dragOut_ &&
        std::hypot(float(x) - dragPressX_, float(y) - dragPressY_) >= 8.f) {
        dragPending_ = false;
        startDrag();
        return;
    }

    if (bandDragPending_ || banding_) {
        bandCurrentX_ = float(x);
        bandCurrentY_ = float(y);
        const float dist = std::hypot(bandCurrentX_ - bandStartX_, bandCurrentY_ - bandStartY_);
        if (!banding_ && dist >= 5.f) {
            banding_ = true;
            bandDragPending_ = false;
            bandDragMoved_ = true;
            const bool additive = (input_.mods() & (1 | 2)) != 0;
            if (!additive) {
                clearSelection();
            }
        }
        if (banding_) {
            // Autoscroll near view edges
            const std::string curView = currentViewMode();
            const float headerH = (curView == "list") ? 34.f : 0.f;
            const float viewTop = kTitlebarH + stripH_ + headerH;  // the downloads strip, then the column header
            const float statusH = statusBarH();
            const float statusY = float(wl_.height) - statusH;
            const float viewH = statusY - viewTop;

            if (folderMaxScroll_ > 0.f) {
                if (bandCurrentY_ < viewTop + 36.f && folderScroll_ > 0.f) {
                    const float spd = std::clamp((viewTop + 36.f - bandCurrentY_) / 36.f, 0.f, 1.f) * 12.f;
                    setFolderScrollImmediate(folderScroll_ - spd);
                } else if (bandCurrentY_ > viewTop + viewH - 36.f && folderScroll_ < folderMaxScroll_) {
                    const float spd = std::clamp((bandCurrentY_ - (viewTop + viewH - 36.f)) / 36.f, 0.f, 1.f) * 12.f;
                    setFolderScrollImmediate(folderScroll_ + spd);
                }
            }

            const float bx = std::min(bandStartX_, bandCurrentX_);
            const float by = std::min(bandStartY_, bandCurrentY_);
            const float bw = std::abs(bandCurrentX_ - bandStartX_);
            const float bh = std::abs(bandCurrentY_ - bandStartY_);
            const Box selBox{bx, by, bw, bh};

            const auto hits = indicesIn(selBox);
            const auto &items = fsModel_.items();
            selectedPaths_ = bandBaseSelection_;
            for (size_t hIdx : hits) {
                if (hIdx < items.size()) {
                    selectedPaths_.insert(items[hIdx].path);
                    selectedItem_ = int(hIdx);
                }
            }
            dirty_ = true;
        }
    }

    if (page_.open && term_ && ui_.pressed("page/term/grid")) {
        term_->drag(float(x) - termGrid_.x, float(y) - termGrid_.y);
        dirty_ = true;
    }

    if (page_.open && fromPointer && !(sidebarHover_ && px_ < sidebarW_)) mediaPointer(x, y);

    if (focus_ == 10 && page_.open && ui_.pressed("page/doc/note")) {
        const kit::Box nb = page_.docUi.noteBox;
        page_.docUi.note.drag(ui_, float(x - nb.x - 10.f), float(y - nb.y - 8.f));
        dirty_ = true;
    }

    if (focus_ == 3 && ui_.pressed("details/comment")) {
        commentEdit_.drag(ui_, float(x - commentEditBox_.x - 10.f), float(y - commentEditBox_.y - 8.f));
        dirty_ = true;
    }

    if (fromPointer) {
        const bool effectiveOpen = sidebarOpen_ && !sidebarAutoCollapsed();
        const float guardW = std::max(kSidebarRail, sidebarW_);
        if (sidebarSuppressHover_ && (prevPx >= guardW || px_ >= guardW || py_ < kTitlebarH || py_ >= wl_.height)) {
            sidebarSuppressHover_ = false;
        }
        const bool hover = !effectiveOpen && !sidebarSuppressHover_ && px_ >= 0 && px_ < sidebarW_ && py_ >= kTitlebarH && py_ < wl_.height;
        if (hover != sidebarHover_) { sidebarHover_ = hover; dirty_ = true; }
        cursor();
    }
}

kit::TouchHand::Grab App::touchGrabAt(double x, double y) const {
    auto &ui = const_cast<kit::Ui &>(ui_);
    ui.pointerMove(x, y);
    const bool isTitle = ui.over("titlebar") || ui.over("shelf/header");
    const auto kind = ui.touchGrabAt(x, y, 0);
    ui.pointerLeave();
    if (isTitle) return kit::TouchHand::Grab::TitleBar;
    if (kind == Ui::TouchArea::Sideways) return kit::TouchHand::Grab::Sideways;
    if (kind == Ui::TouchArea::Any) return kit::TouchHand::Grab::Any;
    return kit::TouchHand::Grab::No;
}

void App::applyTouch(const kit::TouchHand::Out &actions) {
    for (const auto &a : actions) {
        switch (a.kind) {
        case kit::TouchHand::Action::Tap:
            px_ = a.x; py_ = a.y;
            ui_.pointerMove(a.x, a.y);
            onButton(Ui::kLeftButton, true, a.serial);
            onButton(Ui::kLeftButton, false, a.serial);
            ui_.pointerLeave();
            break;
        case kit::TouchHand::Action::RightClick:
            px_ = a.x; py_ = a.y;
            ui_.pointerMove(a.x, a.y);
            onButton(Ui::kRightButton, true, a.serial);
            onButton(Ui::kRightButton, false, a.serial);
            ui_.pointerLeave();
            break;
        case kit::TouchHand::Action::DragStart:
            if (a.titleBar) {
                touchDragging_ = false;
                wl_.move(a.serial);
            } else {
                touchDragging_ = true;
                px_ = a.fromX; py_ = a.fromY;
                ui_.pointerMove(a.fromX, a.fromY);
                onButton(Ui::kLeftButton, true, a.serial);
                onMotion(a.x, a.y, false);
            }
            break;
        case kit::TouchHand::Action::DragMove:
            if (touchDragging_) onMotion(a.x, a.y, false);
            break;
        case kit::TouchHand::Action::DragEnd:
            if (touchDragging_) {
                touchDragging_ = false;
                if (a.cancelled) {
                    ui_.cancelPress();
                    panelDragging_ = folderScrollDragging_ = banding_ = bandDragPending_ = false;
                } else {
                    onMotion(a.x, a.y, false);
                    onButton(Ui::kLeftButton, false, 0);
                }
                ui_.pointerLeave();
                dirty_ = true;
            }
            break;
        case kit::TouchHand::Action::Scroll:
            px_ = a.x; py_ = a.y;
            ui_.pointerMove(a.x, a.y);
            scroll(a.dx, a.dy, 0, 0, WL_POINTER_AXIS_SOURCE_FINGER, false);
            ui_.pointerLeave();
            break;
        case kit::TouchHand::Action::ScrollStop:
            scroll(0, 0, 0, 0, WL_POINTER_AXIS_SOURCE_FINGER, true);
            break;
        case kit::TouchHand::Action::PinchBegin:
            if (mediaViewer_.isOpen()) { mediaViewer_.pinchBeginAt(a.x, a.y); dirty_ = true; }
            break;
        case kit::TouchHand::Action::PinchUpdate:
            if (mediaViewer_.isOpen()) { mediaViewer_.pinchUpdateAt(a.x, a.y, a.scale); dirty_ = true; }
            break;
        case kit::TouchHand::Action::PinchEnd:
            if (mediaViewer_.isOpen()) { mediaViewer_.pinchEnd(a.cancelled); dirty_ = true; }
            break;
        }
    }
}

void App::onButton(uint32_t b, bool down, uint32_t serial) {
    // Mouse back / forward buttons (BTN_SIDE 0x113, BTN_EXTRA 0x114)
    if ((b == 0x113 || b == 0x114) && !mediaViewer_.isOpen()) {
        if (page_.open) { if (down && b == 0x113) closePage(); return; }  // back leaves the page first
        if (down) navigateHistory(b == 0x113 ? -1 : 1);
        return;
    }
    if (mediaViewer_.isOpen()) {
        const auto e = down ? ui_.press(b) : ui_.release(b);

    if (!registry_.empty() && registry_.hasOverlay()) {
        if (registry_.handleOverlayEvent(e, down)) {
            dirty_ = true;
            return;
        }
    }
        if (e && e.is("viewer/tb/drag")) {
            if (down && b == kit::Ui::kLeftButton) {
                const auto now = monoMs();
                if (now - lastViewerBarClick_ < 350) {
                    wl_.maximize();
                    lastViewerBarClick_ = 0;
                } else {
                    wl_.move(serial);
                    lastViewerBarClick_ = now;
                }
                ui_.release(b);
                dirty_ = true;
            }
            return;
        }
        if (e && e.is("viewer/win/minimize")) {
            if (e.kind == kit::Event::Click) xdg_toplevel_set_minimized(wl_.toplevel);
            return;
        }
        if (e && e.is("viewer/win/maximize")) {
            if (e.kind == kit::Event::Click) wl_.maximize();
            return;
        }
        if (e && e.is("viewer/win/close")) {
            if (e.kind == kit::Event::Click) wl_.running = false;
            return;
        }
        if (e && e.under("viewer/")) {
            if (mediaViewer_.handleUiEvent(e)) {
                dirty_ = true;
                return;
            }
            dirty_ = true;
            return;
        }
        if (mediaViewer_.button(b, down, serial)) {
            dirty_ = true;
            return;
        }
        return;
    }
    if (panelDragging_ && !down) {
        panelDragging_ = false;
        panelDragMoved_ = false;
        cursor();
        dirty_ = true;
    }
    if (folderScrollDragging_ && !down) {
        folderScrollDragging_ = false;
        folderScrollTarget_ = snapFolderScroll(folderScroll_);
        folderScrollAnimating_ = (std::abs(folderScrollTarget_ - folderScroll_) > 0.001f);
        dirty_ = true;
    }
    if (!down) dragPending_ = false;
    if ((banding_ || bandDragPending_) && !down) {
        banding_ = false;
        bandDragPending_ = false;
        dirty_ = true;
    }

    if (openWithDialogOpen_) {
        if (down && b == 0x111) {
            openWithDialogOpen_ = false;
            dirty_ = true;
            return;
        }
    }

    if (b == 0x111 && page_.open && !errDialogOpen_ && !confirm_.open && !nameDlg_.open && !conflictDlg_.open && !pwDlg_.open && !extractDlg_.open) {
        if (down) closePage();  // a right click on the page puts it away
        return;
    }
    if (b == 0x111 && down) {  // Right click
        contextMenuPlacePath_.clear();
        contextMenuPlaceId_.clear();

        if (const auto *pl = placeAt(px_, py_)) {
            menuTargetItem_ = -5;
            contextMenuPlacePath_ = pl->path;
            contextMenuPlaceId_ = pl->id;
            menuX_ = float(px_);
            menuY_ = float(py_);
            contextMenuOpen_ = true;
            dirty_ = true;
            return;
        }

        const float left = contentLeft_;
        const float pw = folderPanelW();
        const float panelX = float(wl_.width) - pw;
        const float statusH = statusBarH();
        const float statusY = float(wl_.height) - statusH;
        const std::string curView = currentViewMode();
        const float headerH = (curView == "list") ? 34.f : 0.f;
        const float viewTop = kTitlebarH + stripH_ + headerH;  // the downloads strip, then the column header
        const float viewH = statusY - viewTop;

        const bool inFolderView = (px_ >= left && px_ < panelX && py_ >= viewTop && py_ < viewTop + viewH) || inStrip(px_, py_);
        if (!inFolderView) {
            if (contextMenuOpen_) {
                contextMenuOpen_ = false;
                dirty_ = true;
            }
            return;
        }

        menuTargetItem_ = itemAt(px_, py_);
        const bool ctrlHeld = (input_.mods() & 2) != 0;
        if (menuTargetItem_ >= 0 && size_t(menuTargetItem_) < fsModel_.items().size()) {
            const auto &f = fsModel_.items()[size_t(menuTargetItem_)];
            // An item opens as its page (page.cpp); Ctrl on a selected one: the selection's page.
            // The picker keeps the plain menu (a dialog, not a browser).
            if (!pick_) {
                openPage(menuTargetItem_, ctrlHeld && selectionCount() > 1 && isSelected(f.path));
                return;
            }
            if (ctrlHeld && selectionCount() > 1 && isSelected(f.path)) {
                menuTargetItem_ = -2;
            }
        }
        menuX_ = float(px_);
        menuY_ = float(py_);
        menuScroll_ = 0.f;
        contextMenuOpen_ = true;
        dirty_ = true;
        return;
    }

    const auto e = down ? ui_.press(b) : ui_.release(b);

    if (!registry_.empty() && registry_.hasOverlay()) {
        if (registry_.handleOverlayEvent(e, down)) {
            dirty_ = true;
            return;
        }
    }

    if (errDialogOpen_) {
        if (e.is("errdlg/ok") || e.is("errdlg/scrim")) { errDialogOpen_ = false; dirty_ = true; }
        return;
    }
    if (confirm_.open) {
        if (e.is("confirm/no") || e.is("confirm/scrim")) { confirm_ = {}; dirty_ = true; }
        else if (e.is("confirm/yes")) {
            auto yes = std::move(confirm_.onYes);
            confirm_ = {};
            if (yes) yes();
            dirty_ = true;
        }
        return;
    }
    if (pwDlg_.open) {
        if (e.is("pwdlg/cancel") || e.is("pwdlg/scrim")) {
            closePasswordDialog(true);
        } else if (e.is("pwdlg/ok")) {
            submitPassword();
        } else if (e.is("pwdlg/field/reveal")) {
            pwDlg_.reveal = down;  // held: shown
            dirty_ = true;
        } else if (down && e.is("pwdlg/field")) {
            focus(5);
            dirty_ = true;
        }
        return;
    }
    if (extractDlg_.open) {
        if (e.is("extractdlg/cancel") || e.is("extractdlg/scrim")) { extractDlg_.open = false; dirty_ = true; }
        else if (e.is("extractdlg/ok")) confirmExtract();
        else if (e.is("extractdlg/here")) { extractDlg_.toFolder = false; dirty_ = true; }
        else if (e.is("extractdlg/folder")) { extractDlg_.toFolder = true; dirty_ = true; }
        return;
    }
    if (nameDlg_.open) {
        if (e.is("namedlg/cancel") || e.is("namedlg/scrim")) { nameDlg_.open = false; focus(0); dirty_ = true; }
        else if (e.is("namedlg/ok")) confirmName();
        else if (down && e.is("namedlg/field")) { focus(4); dirty_ = true; }
        return;
    }
    if (conflictDlg_.open) {
        if (e.is("conflictdlg/skip") || e.is("conflictdlg/scrim")) resolveConflictSkip();
        else if (e.is("conflictdlg/replace")) resolveConflictReplace();
        else if (e.is("conflictdlg/keepboth")) resolveConflictKeepBoth();
        else if (e.is("conflictdlg/rename")) resolveConflictRename();
        else if (down && e.is("conflictdlg/field")) { focus(10); dirty_ = true; }
        return;
    }
    if (openWithDialogOpen_) {
        if (e.is("openwith/scrim") || e.is("openwith/cancel")) {
            openWithDialogOpen_ = false;
            dirty_ = true;
            return;
        }
        if (e.is("openwith/confirm")) {
            confirmOpenWith();
            return;
        }
        if (down) {
            if (e.is("openwith/make_default")) {
                openWithMakeDefault_ = !openWithMakeDefault_;
                dirty_ = true;
                return;
            }
            std::string tail;
            if (e.under("openwith/app/", &tail)) {
                try {
                    size_t idx = std::stoul(tail);
                    if (idx < openWithApps_.size()) {
                        openWithChosenApp_ = int(idx);
                        const uint64_t now = monoMs();
                        if (lastOpenWithAppIndex_ == int(idx) && (now - lastOpenWithAppClick_) <= 400) {
                            confirmOpenWith();
                            return;
                        }
                        lastOpenWithAppIndex_ = int(idx);
                        lastOpenWithAppClick_ = now;
                        dirty_ = true;
                        return;
                    }
                } catch (...) {}
            }
        }
        return;
    }

    if (page_.open && pageButton(e, b, down)) return;

    if (down) {
        if (contextMenuOpen_ && !e.is("context_menu") &&
            !e.under("menu/") && !e.under("crumb/goto/")) {
            contextMenuOpen_ = false;
            dirty_ = true;
        }
        if (sidebarHover_ && e.x >= sidebarW_) {
            sidebarHover_ = false;
            sidebarSuppressHover_ = true;
            dirty_ = true;
        }
        if (e.is("panel/handle")) {
            panelDragging_ = true;
            panelDragMoved_ = false;
            panelDragStartX_ = float(px_);
            panelDragStartW_ = panelTargetW_;
            dirty_ = true;
            cursor();
            return;
        }
        if (e.is("folder/scrollbar")) {
            folderScrollDragging_ = true;
            folderDragStartY_ = float(py_);
            folderDragStartScroll_ = folderScroll_;
            const float viewTop = (currentViewMode() == "list") ? (kTitlebarH + 34.f) : kTitlebarH;
            const float statusH = statusBarH();
            const float statusY = float(wl_.height) - statusH;
            const float viewH = statusY - viewTop;
            const float trackH = std::max(10.f, viewH - 12.f);
            const float thumbH = std::max(28.f, trackH * (viewH / (viewH + folderMaxScroll_)));
            const float thumbY = viewTop + 6.f + (trackH - thumbH) * std::clamp(folderScroll_ / folderMaxScroll_, 0.f, 1.f);
            if (py_ < thumbY || py_ > thumbY + thumbH) {
                const float frac = std::clamp((float(py_) - viewTop - 6.f - thumbH / 2.f) / std::max(1.f, trackH - thumbH), 0.f, 1.f);
                setFolderScrollImmediate(frac * folderMaxScroll_);
                folderDragStartScroll_ = folderScroll_;
            }
            dirty_ = true;
            return;
        }

        {
            const float left = std::max(contentLeft_, sidebarW_);  // not under the shade
            const float pw = folderPanelW();
            const float panelX = float(wl_.width) - pw;
            const float statusH = statusBarH();
            const float statusY = float(wl_.height) - statusH;
            const std::string curView = currentViewMode();
            const float headerH = (curView == "list") ? 34.f : 0.f;
            const float viewTop = kTitlebarH + stripH_ + headerH;  // the downloads strip, then the column header
            const float viewH = statusY - viewTop;

            const bool onFilterPopout = e.is("filter/popout") || e.is("filter") || e.is("filter/clear");
            if (b == 0x110 && !page_.open && !onFilterPopout && px_ >= left && px_ < panelX && py_ >= viewTop && py_ < viewTop + viewH) {
                if (!e.is("folder/scrollbar") && itemAt(px_, py_) == -1) {
                    bandDragPending_ = true;
                    bandDragMoved_ = false;
                    banding_ = false;
                    bandStartX_ = float(px_);
                    bandStartY_ = float(py_);
                    bandCurrentX_ = float(px_);
                    bandCurrentY_ = float(py_);
                    const bool additive = (input_.mods() & (1 | 2)) != 0;
                    if (additive) {
                        bandBaseSelection_ = selectedPaths_;
                    } else {
                        bandBaseSelection_.clear();
                    }
                }
            }
            if (b == 0x110 && down && !page_.open && !onFilterPopout && px_ >= left && px_ < panelX && py_ >= viewTop && py_ < viewTop + viewH &&
                !e.is("folder/scrollbar") && !dnd_.dragging()) {
                const int it = itemAt(px_, py_);
                if (it >= 0 && size_t(it) < fsModel_.items().size() && !fsModel_.items()[size_t(it)].path.empty() &&
                    fsModel_.items()[size_t(it)].path[0] == '/') {
                    dragPending_ = true;
                    dragPressX_ = float(px_);
                    dragPressY_ = float(py_);
                    dragSerial_ = serial;
                    dragPressItem_ = it;
                }
            }
        }
        if (e.is("titlebar") || e.is("shelf/header")) {
            const auto now = monoMs();
            if (now - lastClick_ < 350) { wl_.maximize(); lastClick_ = 0; }
            else { wl_.move(serial); lastClick_ = now; }
            ui_.release(b); return;
        }
        if (e.is("address/area")) {
            const auto now = monoMs();
            if (now - lastAddrClick_ < 350) {
                editingPath_ = true;
                focus(2);
                pathEdit_.all = true;
                lastAddrClick_ = 0;
                dirty_ = true;
            } else {
                lastAddrClick_ = now;
                wl_.move(serial);
            }
            ui_.release(b); return;
        }
        if (e.is("filter") && !filterCompact_ && focus_ != 1) {
            if (serial == 0) {
                focus(1);
                if (!filterEdit_.text.empty()) filterEdit_.all = true;
                dirty_ = true;
                return;
            }
            const auto now = monoMs();
            if (now - lastFilterClick_ < 350) {
                focus(1);
                if (!filterEdit_.text.empty()) filterEdit_.all = true;
                lastFilterClick_ = 0;
                dirty_ = true;
            } else {
                lastFilterClick_ = now;
                wl_.move(serial);
            }
            ui_.release(b); return;
        }
        if (e.is("filter/icon")) {
            focus(1);
            if (!filterEdit_.text.empty()) filterEdit_.all = true;
            lastFilterClick_ = 0;
            dirty_ = true;
        } else if (e.is("filter") || e.is("filter/popout")) {
            focus(1);
        } else if (e.is("address/field")) {
            focus(2);
        } else if (e.is("picker/name")) {
            focus(6);
        } else if (e.is("details/comment")) {
            focus(3);
            commentEdit_.press(ui_, float(px_ - commentEditBox_.x - 10.f), float(py_ - commentEditBox_.y - 8.f), false, 1);
            dirty_ = true;
        } else if (!e.is("filter/clear") && !e.is("filter/compact_toggle") && !e.is("address/clear")) {
            if (focus_) focus(0);
        }
    }
    if (pick_ && e.kind == Event::Click) {
        std::string tail;
        if (e.is("picker/cancel")) { finishPick(false); return; }
        if (e.is("picker/accept")) { pickAccept(); return; }
        if (e.is("picker/filter")) {
            menuTargetItem_ = -6;
            menuX_ = float(px_) - 20.f;
            menuY_ = float(wl_.height) - kPickerBarH - std::min(460.f, 8.f + 34.f * float(pick_->filters.size()));
            menuScroll_ = 0.f;
            contextMenuOpen_ = true;
            dirty_ = true;
            return;
        }
        if (e.under("picker/choice/", &tail)) {
            const int i = std::atoi(tail.c_str());
            if (i >= 0 && i < int(pick_->choices.size())) {
                const auto &c = pick_->choices[size_t(i)];
                if (c.options.empty()) {
                    pickChoices_[c.id] = pickChoices_[c.id] == "true" ? "false" : "true";
                } else {
                    pickMenuChoice_ = i;
                    menuTargetItem_ = -7;
                    menuX_ = float(px_) - 20.f;
                    menuY_ = float(wl_.height) - kPickerBarH - std::min(460.f, 8.f + 34.f * float(c.options.size()));
                    menuScroll_ = 0.f;
                    contextMenuOpen_ = true;
                }
                dirty_ = true;
            }
            return;
        }
        if (e.under("menu/pick/filter/", &tail)) {
            pickSetFilter(std::atoi(tail.c_str()));
            contextMenuOpen_ = false;
            dirty_ = true;
            return;
        }
        if (e.under("menu/pick/opt/", &tail)) {
            const int j = std::atoi(tail.c_str());
            if (pickMenuChoice_ >= 0 && pickMenuChoice_ < int(pick_->choices.size())) {
                const auto &c = pick_->choices[size_t(pickMenuChoice_)];
                if (j >= 0 && j < int(c.options.size())) pickChoices_[c.id] = c.options[size_t(j)].id;
            }
            contextMenuOpen_ = false;
            dirty_ = true;
            return;
        }
    }
    // A page button is a menu entry for the page's item: aim the dispatch at it, and once it ran
    // let the page stay, move on (trash) or close (pageAfterAction), however the branch returns
    struct PageAfter {
        App *app = nullptr;
        std::string id, next;
        ~PageAfter() { if (app) app->pageAfterAction(id, next); }
    } pageAfter;
    if (page_.open && e.kind == Event::Click && e.is("menu/openwith")) {
        // On the page Open with unfolds in it, under its actions
        pageToggleOpenWith();
        return;
    }
    if (page_.open && e.kind == Event::Click && e.under("menu/")) {
        menuTargetItem_ = page_.selection ? -2 : pageIndex();
        pageAfter.app = this;
        pageAfter.id = e.id;
        if (e.is("menu/trash") && !page_.selection) {
            int n = pageNeighbour(1);
            if (n < 0) n = pageNeighbour(-1);
            if (n >= 0) pageAfter.next = fsModel_.items()[size_t(n)].path;
        }
    }
    if (e.kind == Event::Click) {
        std::string tail;
        if (handleMenuClick(e)) {
            // handled via shared menu action dispatcher
        }
        else if (e.is("minimize")) xdg_toplevel_set_minimized(wl_.toplevel);
        else if (e.is("maximize")) wl_.maximize();
        else if (e.is("close")) wl_.running = false;
        else if (e.is("shelf/toggle") || e.is("sidebar/close")) {
            if (!sidebarAutoCollapsed()) {
                if (sidebarOpen_) {
                    sidebarOpen_ = false;
                    sidebarHover_ = false;
                    sidebarSuppressHover_ = true;
                } else {
                    sidebarOpen_ = true;
                    sidebarHover_ = false;
                    sidebarSuppressHover_ = false;
                }
                dirty_ = true;
            }
        }
        else if (e.is("panel/toggle") || e.is("panel/info")) {
            if (!panelAutoHidden()) {
                panelOpen_ = !panelOpen_;
                if (panelOpen_) treeRevealCurrent_ = true;
                dirty_ = true;
            }
        }
        else if (std::string rest; e.under("xfer/cancel/", &rest)) {
            transfers_.cancel(std::strtoull(rest.c_str(), nullptr, 10));
            dirty_ = true;
        }
        else if (std::string rest; e.under("xfer/dismiss/", &rest)) {
            const uint64_t id = std::strtoull(rest.c_str(), nullptr, 10);
            transfers_.dismiss(id);
            xferEnded_.erase(id);
            dirty_ = true;
        }
        else if (std::string rest; e.under("xfer/answer/", &rest)) {
            // xfer/answer/<id>/<choice>
            const size_t sl = rest.find('/');
            if (sl != std::string::npos) transfers_.answer(std::strtoull(rest.substr(0, sl).c_str(), nullptr, 10), rest.substr(sl + 1));
            dirty_ = true;
        }
        else if (std::string rest; e.under("toast/action/", &rest)) {
            const uint64_t id = std::strtoull(rest.c_str(), nullptr, 10);
            std::string action;
            for (const auto &t : toasts_) if (t.id == id) action = t.action;
            std::erase_if(toasts_, [&](const Toast &t) { return t.id == id; });
            if (action == "undo") undoLast();
            else if (action == "stackundo" && stackUndo_) {
                const std::string id = stackUndo_->id;
                const bool hadGone = stacks_.find(id) == nullptr;
                stacks_.restore(*stackUndo_);
                stackUndo_.reset();
                stacksChanged();
                if (hadGone) openStack(id);  // the whole stack back: its page again
            }
            else if (action.rfind("run:", 0) == 0) runAppImage(action.substr(4));
            else if (action.rfind("launch:", 0) == 0) Packages::launchApp(action.substr(7));
            else if (action.rfind("flatpak:", 0) == 0) Packages::launchFlatpak(action.substr(8));
            else if (action.rfind("swpkg:", 0) == 0) startSwPackage(action.substr(6));
            else if (action.rfind("stack:", 0) == 0) openStack(action.substr(6));
            dirty_ = true;
        }
        else if (std::string rest; e.under("toast/close/", &rest)) {
            const uint64_t id = std::strtoull(rest.c_str(), nullptr, 10);
            std::erase_if(toasts_, [&](const Toast &t) { return t.id == id; });
            dirty_ = true;
        }
        else if (e.is("status/stacks")) {
            openStacksMenu(stackBtnBox_.right(), stackBtnBox_.y, false);
        }
        else if (e.is("status/paste")) {
            pasteClipboard();
        }
        else if (e.is("stackbar/switch")) {
            openStacksMenu(stackBarTitleBox_.x, stackBarTitleBox_.bottom(), true);
        }
        else if (e.is("stackbar/rename")) {
            if (const auto *st = shownStack()) openStackRename(st->id);
        }
        else if (e.is("stackbar/copy")) {
            if (const auto *st = shownStack()) { copyText(st->uri()); toastInfo("Copied " + st->uri()); }
            dirty_ = true;
        }
        else if (e.is("stackbar/remove")) {
            if (const auto *st = shownStack()) removeFromStack(st->id, getSelectedPaths());
        }
        else if (e.is("stackbar/delete")) {
            if (const auto *st = shownStack()) {
                std::vector<std::string> all;
                for (const auto &i : st->items) all.push_back(i.path);
                removeFromStack(st->id, all);
            }
        }
        else if (e.is("stackbar/editdone") || e.is("stackbar/editdiscard")) {
            endStackEdits(e.is("stackbar/editdiscard"));
            dirty_ = true;
        }
        else if (e.is("stackbar/openapp")) {
            if (const auto *st = shownStack(); st && st->fromApp()) openStackApp(*st);
            dirty_ = true;
        }
        else if (e.is("stackbar/paste")) {
            pasteClipboard();  // the clipboard's files, added
            dirty_ = true;
        }
        else if (e.is("panel/location")) {
            if (!panelLocationPath_.empty()) {
                if (fsguard::isDir(panelLocationPath_, 500)) {
                    navigateTo(panelLocationPath_);
                } else {
                    std::string parent = std::filesystem::path(panelLocationPath_).parent_path().string();
                    if (!parent.empty()) navigateTo(parent);
                }
            }
        }
        else if (e.is("nav/back")) {
            if (settingsOpen_) { settingsOpen_ = false; dirty_ = true; }
            else if (historyIndex_ > 0) {
                historyIndex_--;
                navigateTo(history_[historyIndex_], false);
            }
        }
        else if (e.is("nav/forward")) {
            if (historyIndex_ + 1 < int(history_.size())) {
                historyIndex_++;
                navigateTo(history_[historyIndex_], false);
            }
        }
        else if (e.is("nav/up")) {
            std::string parent = fsModel_.parentPath();
            if (!parent.empty() && parent != currentPath_) {
                navigateTo(parent);
            }
        }
        else if (e.is("nav/settings")) {
            settingsOpen_ = !settingsOpen_;
            if (settingsOpen_) {
                auto pages = registry_.allSettingsPages();
                if (!pages.empty()) {
                    bool found = false;
                    for (const auto &p : pages) {
                        if (p.second.id == activeSettingsPage_) { found = true; break; }
                    }
                    if (!found) activeSettingsPage_ = pages[0].second.id;
                }
            }
            dirty_ = true;
        }
        else if (e.under("settings/tab/", &tail)) {
            activeSettingsPage_ = tail;
            settingsScroll_ = 0.f;
            dirty_ = true;
        }
        else if (e.is("settings/close")) {
            settingsOpen_ = false;
            dirty_ = true;
        }
        else if (e.under("crumb/sep/", &tail)) {
            try {
                size_t idx = std::stoul(tail);
                if (idx < crumbs_.size()) {
                    crumbMenuBasePath_ = crumbs_[idx].path;
                    crumbMenuSubdirs_.clear();
                    const std::string base = crumbMenuBasePath_;
                    const bool showHidden = showHidden_;
                    auto subdirs = fsguard::call<std::shared_ptr<std::vector<std::string>>>(base, nullptr,
                        [base, showHidden] {
                            auto out = std::make_shared<std::vector<std::string>>();
                            std::error_code ec;
                            for (const auto &entry : std::filesystem::directory_iterator(base, ec)) {
                                if (entry.is_directory(ec)) {
                                    std::string fn = entry.path().filename().string();
                                    if (!fn.empty() && (fn[0] != '.' || showHidden)) {
                                        out->push_back(std::move(fn));
                                    }
                                }
                            }
                            std::sort(out->begin(), out->end());
                            return out;
                        }, 1000);
                    if (subdirs) crumbMenuSubdirs_ = std::move(*subdirs);
                    menuTargetItem_ = -100 - int(idx);
                    menuX_ = std::clamp(float(px_) - 10.f, 8.f, float(wl_.width) - 230.f);
                    menuY_ = kTitlebarH + 4.f;
                    menuScroll_ = 0.f;
                    contextMenuOpen_ = true;
                    dirty_ = true;
                }
            } catch (...) {}
        }
        else if (e.under("crumb/goto/", &tail)) {
            try {
                size_t s = std::stoul(tail);
                if (s < crumbMenuSubdirs_.size()) {
                    std::string target = crumbMenuBasePath_;
                    if (target.empty() || target.back() != '/') target += '/';
                    target += crumbMenuSubdirs_[s];
                    navigateTo(target);
                }
            } catch (...) {}
            contextMenuOpen_ = false;
            dirty_ = true;
        }
        else if (e.under("crumb/", &tail)) {
            try {
                size_t idx = std::stoul(tail);
                if (idx < crumbs_.size()) {
                    navigateTo(crumbs_[idx].path);
                }
            } catch (...) {}
        }
        else if (e.is("filter/compact_toggle")) {
            if (focus_ == 1) {
                if (filterEdit_.text.empty()) {
                    filterPopoutOpen_ = false;
                }
                focus(0);
            } else {
                filterPopoutOpen_ = true;
                focus(1);
                if (!filterEdit_.text.empty()) filterEdit_.all = true;
            }
            dirty_ = true;
        }
        else if (e.is("filter/clear")) {
            filterEdit_.clear(monoMs());
            if (filterCompact_) {
                filterPopoutOpen_ = false;
                if (focus_ == 1) focus(0);
            }
            dirty_ = true;
        }
        else if (e.is("address/clear")) {
            pathEdit_.clear(monoMs());
            dirty_ = true;
        }
        else if (e.is("view/mode")) {
            toggleViewMode();
            dirty_ = true;
        }
        else if (e.is("header/col/name")) {
            fsModel_.setSort(FsModel::SortKey::Name, fsModel_.sortKey() == FsModel::SortKey::Name ? !fsModel_.isDescending() : false);
            dirty_ = true;
        }
        else if (e.is("header/col/size")) {
            fsModel_.setSort(FsModel::SortKey::Size, fsModel_.sortKey() == FsModel::SortKey::Size ? !fsModel_.isDescending() : false);
            dirty_ = true;
        }
        else if (e.is("header/col/modified")) {
            fsModel_.setSort(FsModel::SortKey::Modified, fsModel_.sortKey() == FsModel::SortKey::Modified ? !fsModel_.isDescending() : false);
            dirty_ = true;
        }
        else if (e.is("header/col/kind")) {
            fsModel_.setSort(FsModel::SortKey::Kind, fsModel_.sortKey() == FsModel::SortKey::Kind ? !fsModel_.isDescending() : false);
            dirty_ = true;
        }
        else if (e.is("view/sort")) {
            menuTargetItem_ = -3;
            menuX_ = std::max(8.f, sortButtonX_ - 170.f);
            menuY_ = kTitlebarH + 4.f;
            anchorMenuAt(float(px_), kTitlebarH);  // grows down from the titlebar's edge
            contextMenuOpen_ = true;
            dirty_ = true;
        }
        else if (e.is("view/group")) {
            menuTargetItem_ = -4;
            menuX_ = std::max(8.f, groupButtonX_ - 170.f);
            menuY_ = kTitlebarH + 4.f;
            anchorMenuAt(float(px_), kTitlebarH);  // grows down from the titlebar's edge
            contextMenuOpen_ = true;
            dirty_ = true;
        }

        else if (e.under("tree/toggle/", &tail)) {
            toggleTreeBranch(tail);
            dirty_ = true;
        }
        else if (e.under("tree/nav/", &tail)) {
            navigateTo(tail);
            dirty_ = true;
        }
        else if (e.under("place/", &tail)) {
            settingsOpen_ = false;
            for (const auto &pl : fsModel_.places()) {
                if (pl.id == tail || pl.name == tail) {
                    navigateTo(pl.path);
                    break;
                }
            }
            editingPath_ = false;
            focus(0);
            if (!sidebarOpen_) {
                sidebarHover_ = false;
                sidebarSuppressHover_ = true;
                dirty_ = true;
            }
        }
        else if (e.under("file/", &tail) || e.under("dlcard/", &tail)) {  // a row, a tile or a New downloads card
            try {
                int idx = std::stoi(tail);
                const auto now = monoMs();
                const auto &items = fsModel_.items();
                if (idx < 0 || idx >= int(items.size())) return;
                const auto &item = items[size_t(idx)];

                // Check for double click on the same item within 350ms
                if (lastClickedItem_ == idx && (now - lastItemClick_ < 350)) {
                    // Double click: "double clicks open only the file that was double clicked"
                    // "The double-click's first click toggled it: put that back. lastToggled = -1; activate(index);"
                    if (lastToggledItem_ == idx) {
                        if (selectedPaths_.count(item.path)) {
                            selectedPaths_.erase(item.path);
                        } else {
                            selectedPaths_.insert(item.path);
                        }
                    }
                    lastToggledItem_ = -1;
                    lastClickedItem_ = -1;
                    lastItemClick_ = 0;
                    openItem(idx);
                } else {
                    // Single click: "A single click selects"
                    const bool shiftHeld = (input_.mods() & 1); // Shift
                    if (singlePick()) {
                        // A picker that takes one answer never holds two; saving takes a file's name
                        const bool was = selectedPaths_.count(item.path) > 0;
                        clearSelection();
                        if (!was) { selectedPaths_.insert(item.path); selectedItem_ = idx; }
                        selectAnchor_ = idx;
                        if (!was && !item.isDir) pickUseName(item.path);
                    } else if (shiftHeld && selectAnchor_ >= 0) {
                        selectRange(selectAnchor_, idx);
                    } else if (!toggleSelect_) {
                        // Regular: the clicked item is the selection, the others drop out
                        clearSelection();
                        selectedPaths_.insert(item.path);
                        selectedItem_ = idx;
                        selectAnchor_ = idx;
                    } else {
                        // Toggle this item's selection; nothing else changes
                        if (selectedPaths_.count(item.path)) {
                            selectedPaths_.erase(item.path);
                            if (selectedItem_ == idx) {
                                selectedItem_ = selectedPaths_.empty() ? -1 : idx;
                            }
                        } else {
                            selectedPaths_.insert(item.path);
                            selectedItem_ = idx;
                        }
                        selectAnchor_ = idx;
                    }
                    lastToggledItem_ = idx;
                    lastClickedItem_ = idx;
                    lastItemClick_ = now;
                }
                dirty_ = true;
            } catch (...) {}
        }
        else if (e.is("folder/bg")) {
            if (!bandDragMoved_) {
                clearSelection();
                if (focus_) focus(0);
                dirty_ = true;
            }
            bandDragMoved_ = false;
        }
        else if (e.is("selection/clear")) {
            clearSelection();
        }
        else if (e.is("selection/all")) {
            selectAll();
        }
        else if (e.is("selection/more")) {
            contextMenuOpen_ = true;
            menuScroll_ = 0.f;
            if (selectionCount() == 1) {
                int targetIdx = -1;
                if (!selectedPaths_.empty()) {
                    const std::string &path = *selectedPaths_.begin();
                    const auto &items = fsModel_.items();
                    for (size_t i = 0; i < items.size(); ++i) {
                        if (items[i].path == path) {
                            targetIdx = int(i);
                            break;
                        }
                    }
                }
                if (targetIdx == -1 && selectedItem_ >= 0 && selectedItem_ < int(fsModel_.items().size())) {
                    targetIdx = selectedItem_;
                }
                menuTargetItem_ = (targetIdx >= 0) ? targetIdx : -2;
            } else {
                menuTargetItem_ = -2;
            }
            menuX_ = float(px_) - 160.f;
            menuY_ = float(wl_.height) - statusBarH() - 380.f;
            anchorMenuAt(float(px_), float(wl_.height) - statusBarH());  // grows up from the status bar
            dirty_ = true;
        }
        // INTENTIONAL DESIGN / UX CONTRACT:
        // Clicking "View" / "View selection" on the bottom selection bar is the DEDICATED
        // mechanism to activate filtered navigation strictly across the selected items.
        // It passes getSelectedPaths() as activeSelection.
        else if (e.is("selection/act/view")) {
            const auto paths = getSelectedPaths();
            if (!paths.empty()) {
                std::string firstMedia;
                for (const auto &p : paths) {
                    std::string k = MediaViewer::detectViewerKind(p);
                    if (MediaViewer::isSupported(k)) {
                        firstMedia = p;
                        break;
                    }
                }
                if (firstMedia.empty()) firstMedia = paths[0];
                mediaViewer_.open(firstMedia, visibleItems(), paths, true);
                dirty_ = true;
            }
        }
        else if (e.is("selection/act/open")) {
            openSelected();
        }
        else if (e.is("selection/act/copy")) {
            copySelected(false);
        }
        else if (e.is("selection/act/cut")) {
            copySelected(true);
        }
        else if (e.is("selection/act/trash")) {
            trashSelected();
        }
        else if (e.is("selection/act/rename")) {
            if (selectionCount() == 1) openRename(getSelectedPaths()[0]);
        }
        else if (e.is("selection/act/restore")) {
            restorePaths(getSelectedPaths());
        }
        else if (e.is("selection/act/delete")) {
            deletePaths(getSelectedPaths());
        }
        else if (settingsOpen_) {
            if (auto *p = registry_.findPluginForPage(activeSettingsPage_)) {
                if (p->handleSettingsEvent(e, activeSettingsPage_)) {
                    dirty_ = true;
                }
            }
        }
        else if (!registry_.empty()) {
            std::vector<std::string> paths = (selectionCount() > 0) ? getSelectedPaths() : std::vector<std::string>{};
            if (registry_.executeAction(e.id, paths, currentPath_)) {
                dirty_ = true;
            }
        }
    }
}

// ── Picker mode ──

void App::setupPicker() {
    wl_.setTitle(pick_->title);  // its parent: set by wl_ before its first commit
    pickFilter_ = pick_->currentFilter;
    for (const auto &c : pick_->choices) pickChoices_[c.id] = c.value;
    if (pick_->saving()) {
        pickName_.set(pick_->currentName, monoMs());
        // The caret before the extension: typing renames, the type stays
        const size_t dot = pickName_.text.rfind('.');
        if (dot != std::string::npos && dot > 0) pickName_.cursor = dot;
        focus(6);
    }
}

bool App::pickShows(const FileItem &it) const {
    if (!pick_ || it.isDir) return true;
    if (pick_->folderPick()) return false;
    if (pickFilter_ < 0 || pickFilter_ >= int(pick_->filters.size())) return true;
    return picker::matches(pick_->filters[size_t(pickFilter_)], it.name, it.mime);
}

std::vector<std::string> App::pickChosen() const {
    if (!pick_) return {};
    // A folder to save in or to pick: a real one (not Recent, the trash or an archive, which is
    // gone once its mount closes)
    const bool realFolder = !currentPath_.empty() && currentPath_[0] == '/' && !inTrashView() && !inArchive();
    if (pick_->saving()) {
        std::string name = pickName_.text;
        while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) name.pop_back();
        while (!name.empty() && std::isspace(static_cast<unsigned char>(name.front()))) name.erase(0, 1);
        if (name.empty() || !realFolder) return {};
        return {(currentPath_ == "/" ? std::string() : currentPath_) + "/" + name};
    }
    std::vector<std::string> dirs, files;
    for (const auto &it : fsModel_.items()) {
        if (!selectedPaths_.count(it.path) || !pickShows(it)) continue;
        (it.isDir ? dirs : files).push_back(it.path);
    }
    if (pick_->folderPick()) {
        if (!dirs.empty()) return pick_->multiple && pick_->mode != "folder" ? dirs : std::vector<std::string>{dirs[0]};
        return realFolder ? std::vector<std::string>{currentPath_} : std::vector<std::string>{};
    }
    if (!pick_->multiple && files.size() > 1) files.resize(1);
    return files;
}

bool App::pickCanAccept() const {
    const auto chosen = pickChosen();
    if (chosen.empty()) return false;
    if (!pick_->saving()) return true;
    if (::access(currentPath_.c_str(), W_OK) != 0) return false;
    std::error_code ec;
    const std::string name = std::filesystem::path(chosen[0]).filename().string();
    return ops::checkName(currentPath_, name).empty() || std::filesystem::is_regular_file(chosen[0], ec);
}

void App::pickAccept() {
    if (!pick_ || !pickCanAccept()) return;
    std::vector<std::string> paths = pickChosen();
    if (pick_->mode == "folder" && !pick_->saveNames.empty()) {
        const std::string dir = paths[0];
        paths.clear();
        for (const auto &n : pick_->saveNames) paths.push_back(dir + "/" + n);
    }
    std::error_code ec;
    if (pick_->saving() && std::filesystem::is_regular_file(paths[0], ec)) {
        const std::string target = paths[0];
        const std::filesystem::path tp(target);
        askConfirm("Replace “" + tp.filename().string() + "”?",
                   "A file with this name is already in “" + FsModel::collapseHome(tp.parent_path().string()) +
                       "”. Saving replaces it.",
                   "Replace", [this, target] { finishPick(true, {target}); });
        return;
    }
    finishPick(true, paths);
}

void App::pickActivate(int itemIndex) {
    const auto &items = fsModel_.items();
    if (itemIndex < 0 || itemIndex >= int(items.size())) return;
    const FileItem item = items[size_t(itemIndex)];
    // Picking: folders open, a file is the answer
    if (item.isDir) { navigateTo(item.path); return; }
    if (pick_->saving()) { pickUseName(item.path); pickAccept(); return; }
    if (pick_->folderPick()) return;
    if (singlePick()) clearSelection();
    selectedPaths_.insert(item.path);
    selectedItem_ = itemIndex;
    pickAccept();
}

void App::pickUseName(const std::string &path) {
    if (!pick_ || !pick_->saving()) return;
    pickName_.set(std::filesystem::path(path).filename().string(), monoMs());
    dirty_ = true;
}

void App::pickSetFilter(int index) {
    if (!pick_ || index < 0 || index >= int(pick_->filters.size())) return;
    pickFilter_ = index;
    // A save type with one plain extension ("*.png") swaps the name's
    if (pick_->saving()) {
        const std::string ext = picker::plainExtension(pick_->filters[size_t(index)]);
        if (!ext.empty()) {
            std::string n = pickName_.text;
            const size_t dot = n.rfind('.');
            if (dot != std::string::npos && dot > 0) n.resize(dot);
            pickName_.set(n + ext, monoMs());
        }
    }
    // What the filter hides isn't chosen
    for (auto it = selectedPaths_.begin(); it != selectedPaths_.end();) {
        bool shown = true;
        for (const auto &f : fsModel_.items())
            if (f.path == *it) { shown = pickShows(f); break; }
        it = shown ? std::next(it) : selectedPaths_.erase(it);
    }
    dirty_ = true;
}

void App::finishPick(bool accepted, std::vector<std::string> paths) {
    if (!pick_ || pickDone_) return;
    pickDone_ = true;
    picker::Result r;
    r.accepted = accepted;
    r.paths = std::move(paths);
    r.filter = accepted ? pickFilter_ : -1;
    if (accepted)
        for (const auto &c : pick_->choices) r.choices.emplace_back(c.id, pickChoices_[c.id]);
    if (pickFd_ >= 0) {
        const std::string text = r.serialize();
        for (size_t at = 0; at < text.size();) {
            const ssize_t n = ::write(pickFd_, text.data() + at, text.size() - at);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            at += size_t(n);
        }
        ::close(pickFd_);
        pickFd_ = -1;
    }
    wl_.running = false;
}

void App::navigateHistory(int dir) {
    if (dir < 0 && settingsOpen_) { settingsOpen_ = false; dirty_ = true; return; }  // Back leaves Settings first
    const int next = historyIndex_ + dir;
    if (next < 0 || next >= int(history_.size())) return;
    historyIndex_ = next;
    navigateTo(history_[historyIndex_], false);
    dirty_ = true;
}

void App::key(uint32_t sym, uint32_t mods, const std::string &utf8) {
    if (kbKey(sym, mods, utf8)) return;
    if (mediaViewer_.isOpen()) {
        if (mediaViewer_.key(sym, mods, utf8)) {
            dirty_ = true;
            return;
        }
    }
    // The page's terminal, when it has the keyboard, takes every key (Escape and F11 too)
    if (page_.open && !mediaViewer_.isOpen() && pageTermKey(sym, mods, utf8)) return;
    if (sym == XKB_KEY_F11 && !mediaViewer_.isOpen()) {
        // On an item's page, as its button: the gallery for a picture or a video, nothing for the rest
        if (page_.open && !wl_.fullscreen) pageGallery();
        else toggleFullscreen();
        return;
    }
    if (sym == XKB_KEY_XF86Back || sym == XKB_KEY_XF86Forward) {
        if (page_.open) { if (sym == XKB_KEY_XF86Back) closePage(); return; }
        navigateHistory(sym == XKB_KEY_XF86Back ? -1 : 1);
        return;
    }
    if (settingsOpen_) {
        if (sym == XKB_KEY_Escape) {
            settingsOpen_ = false;
            dirty_ = true;
            return;
        }
        if (auto *p = registry_.findPluginForPage(activeSettingsPage_)) {
            if (p->settingsKey(sym, mods, utf8, activeSettingsPage_)) {
                dirty_ = true;
                return;
            }
        }
    }
    if (!registry_.empty() && registry_.hasOverlay()) {
        if (registry_.key(sym, mods, utf8)) {
            dirty_ = true;
            return;
        }
    }
    if (errDialogOpen_) {
        if (sym == XKB_KEY_Escape || sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { errDialogOpen_ = false; dirty_ = true; }
        return;
    }
    if (confirm_.open) {
        if (sym == XKB_KEY_Escape) { confirm_ = {}; dirty_ = true; }
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            auto yes = std::move(confirm_.onYes);
            confirm_ = {};
            if (yes) yes();
            dirty_ = true;
        }
        return;
    }
    if (pwDlg_.open) {
        if (sym == XKB_KEY_Escape) { closePasswordDialog(true); return; }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { submitPassword(); return; }
        if (pwDlg_.edit.key(sym, mods, monoMs())) { pwDlg_.error.clear(); dirty_ = true; }
        return;
    }
    if (extractDlg_.open) {
        if (sym == XKB_KEY_Escape) { extractDlg_.open = false; dirty_ = true; }
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) confirmExtract();
        else if (sym == XKB_KEY_Up || sym == XKB_KEY_Down) { extractDlg_.toFolder = !extractDlg_.toFolder; dirty_ = true; }
        return;
    }
    if (nameDlg_.open) {
        if (sym == XKB_KEY_Escape) { nameDlg_.open = false; focus(0); dirty_ = true; return; }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { confirmName(); return; }
        if (nameDlg_.edit.key(sym, mods, monoMs())) { nameDlg_.error.clear(); dirty_ = true; }
        return;
    }
    if (conflictDlg_.open) {
        if (sym == XKB_KEY_Escape) { resolveConflictSkip(); return; }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { resolveConflictRename(); return; }
        if (conflictDlg_.edit.key(sym, mods, monoMs())) { conflictDlg_.error.clear(); dirty_ = true; }
        return;
    }
    if (openWithDialogOpen_) {
        if (sym == XKB_KEY_Escape) {
            openWithDialogOpen_ = false;
            dirty_ = true;
            return;
        }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            confirmOpenWith();
            return;
        }
        if (sym == XKB_KEY_Up) {
            if (openWithChosenApp_ > 0) {
                --openWithChosenApp_;
                dirty_ = true;
            }
            return;
        }
        if (sym == XKB_KEY_Down) {
            if (openWithChosenApp_ + 1 < int(openWithApps_.size())) {
                ++openWithChosenApp_;
                dirty_ = true;
            }
            return;
        }
        return;
    }
    if (pick_ && focus_ == 6) {
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { pickAccept(); return; }
        if (sym == XKB_KEY_Escape && !contextMenuOpen_) { finishPick(false); return; }
    }
    if (focus_ >= 7 && focus_ <= 10 && pageDocKey(sym, mods)) return;
    if (focus_ == 3) {
        if (sym == XKB_KEY_Escape) {
            commentEdit_.setText(currentComment_);
            focus(0);
            return;
        }
        if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) && (mods & MS_MOD_CTRL)) {
            commitComment();
            focus(0);
            return;
        }
        const auto k = commentEdit_.key(ui_, sym, mods, monoMs());
        if (k != kit::TextArea::Key::No) {
            dirty_ = true;
            return;
        }
    }
    if (page_.open && !focus_ && pageDocNavKey(sym, mods)) return;
    if (page_.open && !focus_) {
        // The page's keys; Ctrl shortcuts go on to the folder's (they act on the page's item, the selection)
        const int idx = pageIndex();
        const auto &items = fsModel_.items();
        const bool shift = (mods & MS_MOD_SHIFT) != 0;
        const float stepY = 64.f, pageY = std::max(120.f, pageArea().h - 120.f);
        auto scrollBy = [&](float d) { page_.scroll = std::clamp(page_.scroll + d, 0.f, page_.maxScroll); dirty_ = true; };
        switch (sym) {
        case XKB_KEY_Escape: case XKB_KEY_BackSpace:
            if (page_.openWith) { page_.openWith = false; dirty_ = true; return; }
            closePage();
            return;
        case XKB_KEY_s: case XKB_KEY_S:
            if (mods & MS_MOD_CTRL) break;
            if (pagePooled()) { page_.selectedOnly = !page_.selectedOnly; dirty_ = true; }
            return;
        case XKB_KEY_Left: case XKB_KEY_KP_Left: pageStep(-1); return;
        case XKB_KEY_Right: case XKB_KEY_KP_Right: pageStep(1); return;
        case XKB_KEY_Up: scrollBy(-stepY); return;
        case XKB_KEY_Down: scrollBy(stepY); return;
        case XKB_KEY_Page_Up: scrollBy(-pageY); return;
        case XKB_KEY_Page_Down: scrollBy(pageY); return;
        case XKB_KEY_Home: scrollBy(-1e9f); return;
        case XKB_KEY_End: scrollBy(1e9f); return;
        case XKB_KEY_Return: case XKB_KEY_KP_Enter:
            if (idx >= 0) { closePage(); openItem(idx); }
            return;
        case XKB_KEY_space:
            if (idx >= 0 && !items[size_t(idx)].isDir &&
                MediaViewer::isSupported(MediaViewer::detectViewerKind(items[size_t(idx)].path, items[size_t(idx)].mime))) {
                const std::string p = items[size_t(idx)].path;
                closePage();
                mediaViewer_.open(p, visibleItems(), {}, false);
                dirty_ = true;
            }
            return;
        case XKB_KEY_Delete: case XKB_KEY_KP_Delete:
            if (page_.selection) {
                const auto paths = getSelectedPaths();
                closePage();
                if (shift) deletePaths(paths); else trashPaths(paths);
            } else if (idx >= 0) {
                const std::string p = items[size_t(idx)].path;
                if (shift || inTrashView()) { closePage(); deletePaths({p}); return; }
                // As the button: on to the next one
                int n = pageNeighbour(1);
                if (n < 0) n = pageNeighbour(-1);
                const std::string next = n >= 0 ? items[size_t(n)].path : std::string();
                trashPaths({p});
                pageAfterAction("menu/trash", next);
            }
            return;
        case XKB_KEY_F2:
            if (idx >= 0 && !page_.selection) { const std::string p = items[size_t(idx)].path; closePage(); openRename(p); }
            return;
        default:
            if (!(mods & MS_MOD_CTRL)) return;
        }
    }
    if (sym == XKB_KEY_Escape) {
        if (contextMenuOpen_) {
            contextMenuOpen_ = false;
            dirty_ = true;
            return;
        }
        if (selectionCount() > 0) {
            clearSelection();
            return;
        }
    }
    if (!focus_ && !pick_ && !page_.open && (sym == XKB_KEY_Menu || (sym == XKB_KEY_F10 && (mods & MS_MOD_SHIFT)))) {
        // The context keys open the page of the item the keyboard is on
        int idx = selectedItem_;
        if (idx < 0 && selectionCount() == 1) {
            const std::string p = *selectedPaths_.begin();
            for (size_t i = 0; i < fsModel_.items().size(); ++i) if (fsModel_.items()[i].path == p) { idx = int(i); break; }
        }
        if (idx < 0 && selectionCount() > 1) {
            for (size_t i : visualIndices()) if (isSelected(int(i))) { idx = int(i); break; }
        }
        // As a right click: the item's page (stepping through the selection); Ctrl: the selection's
        if (idx >= 0) openPage(idx, (mods & MS_MOD_CTRL) && selectionCount() > 1 && isSelected(idx));
        return;
    }
    if (!focus_ && sym == XKB_KEY_space) {
        auto sel = getSelectedPaths();
        if (!sel.empty()) {
            mediaViewer_.open(sel[0], visibleItems(), {}, false);
            dirty_ = true;
            return;
        } else if (selectedItem_ >= 0 && selectedItem_ < int(fsModel_.items().size())) {
            mediaViewer_.open(fsModel_.items()[selectedItem_].path, visibleItems(), {}, false);
            dirty_ = true;
            return;
        }
    }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_d || sym == XKB_KEY_D)) {
        std::string target;
        if (selectionCount() == 1) {
            auto paths = getSelectedPaths();
            if (!paths.empty() && itemOrFsIsDir(fsModel_.items(), paths[0])) {
                target = paths[0];
            }
        }
        if (target.empty() && !fsModel_.isRecent() && !fsModel_.isStack()) {
            target = currentPath_;
        }
        if (!target.empty()) {
            if (fsModel_.isBookmarked(target)) {
                fsModel_.removeBookmark(target);
            } else {
                fsModel_.addBookmark(target);
            }
            dirty_ = true;
        }
        return;
    }
    // Zoom: Ctrl + / Ctrl = (in), Ctrl - (out), Ctrl 0 (actual size)
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_plus || sym == XKB_KEY_equal || sym == XKB_KEY_KP_Add)) { zoomBy(0.2f); return; }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_minus || sym == XKB_KEY_underscore || sym == XKB_KEY_KP_Subtract)) { zoomBy(-0.2f); return; }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_0 || sym == XKB_KEY_KP_0 || sym == XKB_KEY_parenright)) { zoomBy(1.f - zoom_); return; }
    if ((mods & MS_MOD_CTRL) && !(mods & MS_MOD_SHIFT) && (sym == XKB_KEY_n || sym == XKB_KEY_N)) { newWindow(); return; }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_w || sym == XKB_KEY_W)) { wl_.running = false; return; }
    if ((mods & MS_MOD_ALT) && (sym == XKB_KEY_Home || sym == XKB_KEY_KP_Home)) { navigateTo(FsModel::getHomeDir()); return; }
    if ((mods & MS_MOD_CTRL) && (mods & MS_MOD_SHIFT) && (sym == XKB_KEY_i || sym == XKB_KEY_I)) {
        // The navigation tree, shown on the current folder
        if (!panelAutoHidden()) { panelOpen_ = true; treeRevealCurrent_ = true; dirty_ = true; }
        return;
    }
    if ((mods & MS_MOD_ALT) && (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter)) {
        // Properties: the item's page
        if (!page_.open && selectedItem_ >= 0) openPage(selectedItem_, selectionCount() > 1);
        return;
    }
    if (!focus_ && (mods & MS_MOD_CTRL) && (sym == XKB_KEY_z || sym == XKB_KEY_Z)) {
        undoLast();
        return;
    }
    if (!focus_ && (mods & MS_MOD_CTRL) && (mods & MS_MOD_SHIFT) && (sym == XKB_KEY_n || sym == XKB_KEY_N)) {
        openNewFolder();
        return;
    }
    if (!focus_ && sym == XKB_KEY_F2) {
        if (selectionCount() == 1) openRename(getSelectedPaths()[0]);
        else if (selectionCount() == 0 && selectedItem_ >= 0 && selectedItem_ < int(fsModel_.items().size()))
            openRename(fsModel_.items()[size_t(selectedItem_)].path);
        return;
    }
    if (!focus_ && (mods & MS_MOD_SHIFT) && sym == XKB_KEY_Delete) {
        auto paths = getSelectedPaths();
        if (paths.empty() && selectedItem_ >= 0 && selectedItem_ < int(fsModel_.items().size()))
            paths = {fsModel_.items()[size_t(selectedItem_)].path};
        deletePaths(paths);
        return;
    }
    // Select all, copy, cut, paste act on files only while no text field has the keyboard:
    // there Ctrl+A selects the text (LineEdit::key, below) and the others do nothing to files
    if (!focus_ && (mods & MS_MOD_CTRL) && (sym == XKB_KEY_a || sym == XKB_KEY_A)) {
        selectAll();
        return;
    }
    if (!focus_ && (mods & MS_MOD_CTRL) && (sym == XKB_KEY_c || sym == XKB_KEY_C)) {
        if (selectionCount() > 0) {
            copySelected(false);
            return;
        }
    }
    if (!focus_ && (mods & MS_MOD_CTRL) && (sym == XKB_KEY_x || sym == XKB_KEY_X)) {
        if (selectionCount() > 0) {
            copySelected(true);
            return;
        }
    }
    if (!focus_ && (mods & MS_MOD_CTRL) && (sym == XKB_KEY_v || sym == XKB_KEY_V)) {
        pasteClipboard();
        return;
    }
    if (focus_ && (mods & MS_MOD_CTRL) && (sym == XKB_KEY_c || sym == XKB_KEY_C || sym == XKB_KEY_x || sym == XKB_KEY_X ||
                                 sym == XKB_KEY_v || sym == XKB_KEY_V)) {
        return;
    }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_1 || sym == XKB_KEY_exclam)) {
        setViewMode("grid");
        dirty_ = true;
        return;
    }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_2 || sym == XKB_KEY_at)) {
        setViewMode("list");
        dirty_ = true;
        return;
    }
    if (sym == XKB_KEY_q && (mods & MS_MOD_CTRL)) { wl_.running = false; return; }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_f || sym == XKB_KEY_F)) {
        if (filterCompact_ && !settingsOpen_ && !page_.open) filterPopoutOpen_ = true;
        focus(1);
        filterEdit_.all = true;
        return;
    }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_l || sym == XKB_KEY_L)) {
        editingPath_ = true;
        focus(2);
        pathEdit_.all = true;
        return;
    }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_h || sym == XKB_KEY_H)) {
        showHidden_ = !showHidden_;
        fsModel_.load(currentPath_, showHidden_);
        dirty_ = true;
        return;
    }
    if (sym == XKB_KEY_F5 || ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_r || sym == XKB_KEY_R))) {
        stillwater::ui::ThumbnailCache::retryMisses();
        fsModel_.refresh();
        dirty_ = true;
        return;
    }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_i || sym == XKB_KEY_I)) {
        if (!panelAutoHidden()) {
            panelOpen_ = !panelOpen_;
            dirty_ = true;
        }
        return;
    }
    if (sym == XKB_KEY_F9) {
        if (!sidebarAutoCollapsed()) {
            sidebarOpen_ = !sidebarOpen_;
            dirty_ = true;
        }
        return;
    }
    if (sym == XKB_KEY_Escape) {
        if (contextMenuOpen_) {
            contextMenuOpen_ = false;
            dirty_ = true;
            return;
        }
        if (sidebarHover_) {
            sidebarHover_ = false;
            sidebarSuppressHover_ = true;
            dirty_ = true;
            return;
        }
        if (editingPath_) { editingPath_ = false; focus(0); return; }
        if (focus_) { focus(0); return; }
        if (pick_) { finishPick(false); return; }  // nothing else to take back: the dialog
    }
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        if (editingPath_) {
            editingPath_ = false;
            navigateTo(pathEdit_.text);
            focus(0);
            return;
        }
        if (pick_ && selectedItem_ < 0 && selectionCount() == 0) {
            pickAccept();  // a folder picker: the folder shown
            return;
        }
        if (selectedItem_ >= 0) {
            openItem(selectedItem_);
            return;
        } else if (selectionCount() > 0) {
            openSelected();
            return;
        }
    }
    if (sym == XKB_KEY_BackSpace && !focus_) {
        std::string parent = fsModel_.parentPath();
        if (!parent.empty() && parent != currentPath_) {
            navigateTo(parent);
            return;
        }
    }
    if (sym == XKB_KEY_Delete && !focus_) {
        if (selectionCount() > 0) {
            trashSelected();
            return;
        }
        const auto &items = fsModel_.items();
        if (selectedItem_ >= 0 && selectedItem_ < int(items.size())) {
            const std::string target = items[size_t(selectedItem_)].path;
            trashPaths({target});
            return;
        }
    }
    if (focus_) {
        auto &edit = editFor(focus_);
        if (edit.key(sym, mods, monoMs())) dirty_ = true;
        return;
    }

    // ── Navigation & History shortcuts (Alt + Arrow Keys) ──
    if (mods & MS_MOD_ALT) {
        if (sym == XKB_KEY_Up || sym == XKB_KEY_KP_Up) {
            std::string parent = fsModel_.parentPath();
            if (!parent.empty() && parent != currentPath_) {
                navigateTo(parent);
                return;
            }
        } else if (sym == XKB_KEY_Left || sym == XKB_KEY_KP_Left) {
            if (historyIndex_ > 0) {
                historyIndex_--;
                navigateTo(history_[historyIndex_], false);
                return;
            }
        } else if (sym == XKB_KEY_Right || sym == XKB_KEY_KP_Right) {
            if (historyIndex_ + 1 < int(history_.size())) {
                historyIndex_++;
                navigateTo(history_[historyIndex_], false);
                return;
            }
        }
    }

    // ── Keyboard navigation in folder view ──
    const bool isUp       = (sym == XKB_KEY_Up || sym == XKB_KEY_KP_Up);
    const bool isDown     = (sym == XKB_KEY_Down || sym == XKB_KEY_KP_Down);
    const bool isLeft     = (sym == XKB_KEY_Left || sym == XKB_KEY_KP_Left);
    const bool isRight    = (sym == XKB_KEY_Right || sym == XKB_KEY_KP_Right);
    const bool isHome     = (sym == XKB_KEY_Home || sym == XKB_KEY_KP_Home);
    const bool isEnd      = (sym == XKB_KEY_End || sym == XKB_KEY_KP_End);
    const bool isPageUp   = (sym == XKB_KEY_Page_Up || sym == XKB_KEY_KP_Page_Up);
    const bool isPageDown = (sym == XKB_KEY_Page_Down || sym == XKB_KEY_KP_Page_Down);

    if (!(mods & MS_MOD_ALT) && (isUp || isDown || isLeft || isRight || isHome || isEnd || isPageUp || isPageDown)) {
        const auto vis = visualIndices();
        if (vis.empty()) return;
        const auto &items = fsModel_.items();

        const std::string curView = currentViewMode();
        const float left = contentLeft_;
        const float pw = folderPanelW();
        const float panelX = float(wl_.width) - pw;
        const float w = std::max(1.f, panelX - left);
        const float statusH = statusBarH();
        const float statusY = float(wl_.height) - statusH;
        const float headerH = (curView == "list") ? 34.f : 0.f;
        const float viewTop = kTitlebarH + stripH_ + headerH;  // the downloads strip, then the column header
        const float viewH = std::max(100.f, statusY - viewTop);

        int nextItem = -1;

        if (isHome) {
            nextItem = int(vis.front());
        } else if (isEnd) {
            nextItem = int(vis.back());
        } else if (curView == "grid") {
            const float cellW = gridCellW();
            const float cellH = gridCellH();
            const int cols = std::max(1, int((w - 24.f) / cellW));
            const auto groups = buildGroups(filteredIndices());

            int curG = -1, curK = -1;
            for (size_t g = 0; g < groups.size(); ++g) {
                for (size_t k = 0; k < groups[g].indices.size(); ++k) {
                    if (groups[g].indices[k] == size_t(selectedItem_)) {
                        curG = int(g);
                        curK = int(k);
                        break;
                    }
                }
                if (curG >= 0) break;
            }

            if (curG < 0) {
                if (isDown || isRight || isPageDown) nextItem = int(vis.front());
                else nextItem = int(vis.back());
            } else {
                auto stepDown = [&](int &g, int &k) {
                    if (size_t(k + cols) < groups[g].indices.size()) {
                        k += cols;
                    } else if (size_t(g + 1) < groups.size()) {
                        int targetCol = k % cols;
                        size_t nextGSize = groups[g + 1].indices.size();
                        g += 1;
                        k = std::min(size_t(targetCol), nextGSize - 1);
                    }
                };
                auto stepUp = [&](int &g, int &k) {
                    if (k >= cols) {
                        k -= cols;
                    } else if (g > 0) {
                        int targetCol = k % cols;
                        size_t prevGSize = groups[g - 1].indices.size();
                        size_t numRows = (prevGSize + cols - 1) / cols;
                        size_t candidate = (numRows - 1) * cols + targetCol;
                        if (candidate >= prevGSize && numRows > 1) candidate -= cols;
                        if (candidate >= prevGSize) candidate = prevGSize - 1;
                        g -= 1;
                        k = int(candidate);
                    }
                };

                if (isRight) {
                    if (size_t(curK + 1) < groups[curG].indices.size()) {
                        nextItem = int(groups[curG].indices[curK + 1]);
                    } else if (size_t(curG + 1) < groups.size()) {
                        nextItem = int(groups[curG + 1].indices.front());
                    } else {
                        nextItem = int(groups[curG].indices[curK]);
                    }
                } else if (isLeft) {
                    if (curK > 0) {
                        nextItem = int(groups[curG].indices[curK - 1]);
                    } else if (curG > 0) {
                        nextItem = int(groups[curG - 1].indices.back());
                    } else {
                        nextItem = int(groups[curG].indices[curK]);
                    }
                } else if (isDown) {
                    int g = curG, k = curK;
                    stepDown(g, k);
                    nextItem = int(groups[g].indices[k]);
                } else if (isUp) {
                    int g = curG, k = curK;
                    stepUp(g, k);
                    nextItem = int(groups[g].indices[k]);
                } else if (isPageDown) {
                    int pageRows = std::max(1, int(viewH / cellH));
                    int g = curG, k = curK;
                    for (int r = 0; r < pageRows; ++r) stepDown(g, k);
                    nextItem = int(groups[g].indices[k]);
                } else if (isPageUp) {
                    int pageRows = std::max(1, int(viewH / cellH));
                    int g = curG, k = curK;
                    for (int r = 0; r < pageRows; ++r) stepUp(g, k);
                    nextItem = int(groups[g].indices[k]);
                }
            }
        } else { // List view
            int pos = -1;
            for (size_t i = 0; i < vis.size(); ++i) {
                if (vis[i] == size_t(selectedItem_)) {
                    pos = int(i);
                    break;
                }
            }
            if (pos < 0) {
                if (isDown || isRight || isPageDown) nextItem = int(vis.front());
                else nextItem = int(vis.back());
            } else {
                const float rowH = listRowH();
                int pageItems = std::max(1, int(viewH / rowH));
                if (isDown || isRight) {
                    nextItem = int(vis[std::min(int(vis.size()) - 1, pos + 1)]);
                } else if (isUp || isLeft) {
                    nextItem = int(vis[std::max(0, pos - 1)]);
                } else if (isPageDown) {
                    nextItem = int(vis[std::min(int(vis.size()) - 1, pos + pageItems)]);
                } else if (isPageUp) {
                    nextItem = int(vis[std::max(0, pos - pageItems)]);
                }
            }
        }

        if (nextItem >= 0) {
            const bool shiftHeld = (mods & MS_MOD_SHIFT) != 0;
            if (shiftHeld) {
                if (selectAnchor_ < 0) selectAnchor_ = (selectedItem_ >= 0 ? selectedItem_ : nextItem);
                selectRange(selectAnchor_, nextItem);
            } else {
                clearSelection();
                selectedPaths_.insert(items[size_t(nextItem)].path);
                selectedItem_ = nextItem;
                selectAnchor_ = nextItem;
            }
            ensureItemVisible(nextItem);
            dirty_ = true;
            return;
        }
    }

    // ── Type-to-filter in main folder view ──
    if (inMainFolderView() && !focus_ && !editingPath_ &&
        !(mods & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_LOGO)) && !utf8.empty() &&
        static_cast<unsigned char>(utf8[0]) >= 0x20 && utf8[0] != 0x7f &&
        sym != XKB_KEY_space && sym != XKB_KEY_Return && sym != XKB_KEY_KP_Enter &&
        sym != XKB_KEY_Escape && sym != XKB_KEY_BackSpace && sym != XKB_KEY_Delete &&
        sym != XKB_KEY_Tab && sym != XKB_KEY_ISO_Left_Tab) {
        if (filterCompact_) filterPopoutOpen_ = true;
        focus(1);
        filterEdit_.insert(utf8, monoMs());
        dirty_ = true;
        return;
    }
}

void App::scroll(double dx, double dy, int v120x, int v120y, uint32_t source, bool stop) {
    if (mediaViewer_.isOpen()) {
        const bool ctrlHeld = (input_.mods() & MS_MOD_CTRL) != 0;
        if (mediaViewer_.scroll(dx, dy, v120x, v120y, source, stop, ctrlHeld)) {
            dirty_ = true;
            return;
        }
    }
    // The shade over the content takes the wheel itself
    const bool overShade = sidebarHover_ && px_ < sidebarW_ && sidebarW_ > contentLeft_ + 0.5f;
    if (overShade && !openWithDialogOpen_ && !settingsOpen_ && !contextMenuOpen_) {
        if (sidebarMaxScroll_ > 0.f) sidebarScroll_ = std::clamp(sidebarScroll_ + float(dy), 0.f, sidebarMaxScroll_);
        dirty_ = true;
        return;
    }
    if (page_.open && !openWithDialogOpen_ && !settingsOpen_ && v120x == 0 && pageTermWheel(dy, v120y, source)) return;
    if (page_.open && !openWithDialogOpen_ && !settingsOpen_ && v120x == 0 && pageDocWheel(dx, dy, v120y, source)) return;
    if (page_.open && !openWithDialogOpen_ && !settingsOpen_) {
        // The page: up and down scrolls it; sideways (a touchpad, a tilted wheel) swipes to the next item
        if (v120x != 0) {
            static int acc = 0;
            acc += v120x;
            while (acc >= 120) { pageStep(1); acc -= 120; }
            while (acc <= -120) { pageStep(-1); acc += 120; }
        } else if (source == WL_POINTER_AXIS_SOURCE_FINGER || source == WL_POINTER_AXIS_SOURCE_CONTINUOUS) {
            if (page_.axis == 0 && (std::abs(dx) > 0.5 || std::abs(dy) > 0.5))
                page_.axis = (std::abs(dx) > std::abs(dy) * 1.2 && !page_.selection) ? 1 : 2;
            if (page_.axis == 1) {
                page_.swiping = true;
                page_.swipe -= float(dx);
            } else if (page_.axis == 2) {
                page_.scroll = std::clamp(page_.scroll + float(dy), 0.f, page_.maxScroll);
            }
            if (stop) {
                if (page_.swiping && page_.axis == 1) pageSwipeEnd();
                page_.axis = 0;
            }
        } else {
            page_.scroll = std::clamp(page_.scroll + float(dy), 0.f, page_.maxScroll);
        }
        dirty_ = true;
        return;
    }
    if (openWithDialogOpen_) {
        openWithScroll_ = std::clamp(openWithScroll_ + float(dy), 0.f, openWithMaxScroll_);
    } else if (settingsOpen_) {
        settingsScroll_ = std::clamp(settingsScroll_ + float(dy), 0.f, settingsMaxScroll_);
    } else if (contextMenuOpen_) {
        menuScroll_ = std::clamp(menuScroll_ + float(dy), 0.f, menuMaxScroll_);
    } else if (filterCompact_ && filterPopBoxValid_ && (filterPopoutOpen_ || !filterEdit_.text.empty()) &&
               !settingsOpen_ && !page_.open && !mediaViewer_.isOpen() &&
               kit::Box{filterPopBoxX_, filterPopBoxY_, filterPopBoxW_, filterPopBoxH_}.contains(float(px_), float(py_))) {
        return;
    } else if (px_ >= 0 && px_ < sidebarW_ && py_ >= kTitlebarH && sidebarMaxScroll_ > 0.f && !(input_.mods() & MS_MOD_CTRL)) {
        sidebarScroll_ = std::clamp(sidebarScroll_ + float(dy), 0.f, sidebarMaxScroll_);
    } else if (px_ >= float(wl_.width) - panelW_) {
        treeScroll_ = std::clamp(treeScroll_ + float(dy), 0.f, treeMaxScroll_);
        treeRevealCurrent_ = false;
    } else if (inStrip(px_, py_)) {
        // The New downloads row scrolls sideways, with either wheel axis.
        stripScroll_ = std::clamp(stripScroll_ + float(dx != 0.0 ? dx : dy), 0.f, stripMaxScroll_);
    } else if (input_.mods() & MS_MOD_CTRL) {
        // Ctrl + wheel zooms (a notch each 0.1; a touchpad adds up its small steps)
        static double acc = 0;
        acc += v120y ? double(v120y) / 120.0 : dy / 10.0;
        if (stop) acc = 0;
        while (acc <= -1.0) { zoomBy(0.1f); acc += 1.0; }
        while (acc >= 1.0) { zoomBy(-0.1f); acc -= 1.0; }
    } else {
        if (v120y != 0) {
            folderScrollTarget_ = snapFolderScroll(folderScrollTarget_ + float(dy));
            folderScrollAnimating_ = (std::abs(folderScrollTarget_ - folderScroll_) > 0.001f);
        } else {
            if (dy != 0.0) {
                setFolderScrollImmediate(folderScroll_ + float(dy));
            }
            if (stop) {
                folderScrollTarget_ = snapFolderScroll(folderScroll_);
                folderScrollAnimating_ = (std::abs(folderScrollTarget_ - folderScroll_) > 0.001f);
            }
        }
    }
    dirty_ = true;
}

void App::openOpenWith(const std::vector<std::string> &paths) {
    if (paths.empty()) return;
    prepareOpenWith(paths);
    openWithDialogOpen_ = true;
    contextMenuOpen_ = false;
    dirty_ = true;
}

std::vector<std::string> App::menuPathsFor(const std::string &p) const {
    if (page_.open && !page_.selection) return {p};
    return isSelected(p) ? getSelectedPaths() : std::vector<std::string>{p};
}

void App::prepareOpenWith(const std::vector<std::string> &paths) {
    if (paths.empty()) return;
    openWithTargetPaths_ = paths;
    openWithTargetMime_.clear();
    openWithTargetKind_.clear();

    const auto &items = fsModel_.items();
    for (const auto &it : items) {
        if (it.path == paths[0]) {
            openWithTargetMime_ = it.mime;
            openWithTargetKind_ = it.kind;
            break;
        }
    }
    if (openWithTargetMime_.empty()) {
        openWithTargetMime_ = FsModel::detectMime(paths[0]);
        openWithTargetKind_ = FsModel::detectKindAndIcon(paths[0], false, false, false).first;
    }

    openWithApps_ = DesktopApps::instance().appsFor(openWithTargetMime_, paths[0]);
    openWithChosenApp_ = 0;
    openWithMakeDefault_ = false;
    openWithScroll_ = 0.f;
    openWithMaxScroll_ = 0.f;
}

void App::confirmOpenWith() {
    if (openWithApps_.empty() || openWithChosenApp_ < 0 || size_t(openWithChosenApp_) >= openWithApps_.size()) {
        openWithDialogOpen_ = false;
        dirty_ = true;
        return;
    }
    const auto &app = openWithApps_[size_t(openWithChosenApp_)];
    if (openWithMakeDefault_ && !app.isDefault && !openWithTargetMime_.empty()) {
        DesktopApps::instance().setDefaultApp(openWithTargetMime_, app.id);
    }
    const std::string desktop = app.desktopPath.empty() ? app.id : app.desktopPath;
    if (!openWithStackKey_.empty()) editStackItem(openWithTargetPaths_.front(), desktop);
    else DesktopApps::launch(desktop, openWithTargetPaths_);
    openWithDialogOpen_ = false;
    dirty_ = true;
}


bool App::handleMenuClick(const kit::Event &e) {
    std::string tail;
    bool handled = true;
    if (false) {
    }
else if (e.is("menu/open")) {
        if (menuTargetItem_ >= 0) openItem(menuTargetItem_);
        else if (menuTargetItem_ == -5) {
            if (!contextMenuPlacePath_.empty()) navigateTo(contextMenuPlacePath_);
        } else if (menuTargetItem_ == -2) openSelected();
        contextMenuOpen_ = false; dirty_ = true;
    }
    // INTENTIONAL DESIGN / UX CONTRACT:
    // Right-clicking and selecting "View" intentionally opens across all visible items
    // (passing empty activeSelection), matching the double-click browse behavior.
    else if (e.is("menu/view")) {
        std::string targetPath;
        if (menuTargetItem_ >= 0 && size_t(menuTargetItem_) < fsModel_.items().size()) {
            targetPath = fsModel_.items()[size_t(menuTargetItem_)].path;
        } else if (selectedItem_ >= 0 && size_t(selectedItem_) < fsModel_.items().size()) {
            targetPath = fsModel_.items()[size_t(selectedItem_)].path;
        }
        if (!targetPath.empty()) {
            mediaViewer_.open(targetPath, visibleItems(), {}, true);
        }
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/stack/edit")) {
        contextMenuOpen_ = false;
        const auto &all = fsModel_.items();
        if (menuTargetItem_ >= 0 && size_t(menuTargetItem_) < all.size()) askEditStackItem(all[size_t(menuTargetItem_)]);
        dirty_ = true;
    }
    else if (e.is("menu/stack/editdone") || e.is("menu/stack/editdiscard")) {
        const auto &all = fsModel_.items();
        if (menuTargetItem_ >= 0 && size_t(menuTargetItem_) < all.size() && !isSelected(all[size_t(menuTargetItem_)].path)) {
            selectedPaths_ = {all[size_t(menuTargetItem_)].path};
            selectedItem_ = menuTargetItem_;
        }
        contextMenuOpen_ = false;
        endStackEdits(e.is("menu/stack/editdiscard"));
        dirty_ = true;
    }
    else if (e.is("menu/openwith")) {
        contextMenuOpen_ = false;
        openWithStackKey_.clear();
        std::vector<std::string> paths;
        if (menuTargetItem_ >= 0 && size_t(menuTargetItem_) < fsModel_.items().size()) {
            paths = {fsModel_.items()[size_t(menuTargetItem_)].path};
        } else if (menuTargetItem_ == -2 || selectionCount() > 0) {
            paths = getSelectedPaths();
        }
        if (!paths.empty()) {
            openOpenWith(paths);
        }
        dirty_ = true;
    }
    else if (e.under("device/eject/", &tail) || e.is("menu/device/eject")) {
        std::string ejectPath;
        if (e.is("menu/device/eject")) {
            ejectPath = contextMenuPlacePath_;
        } else {
            for (const auto &pl : fsModel_.places()) {
                if (pl.id == tail) {
                    ejectPath = pl.path;
                    break;
                }
            }
        }
        if (!ejectPath.empty()) {
            // The folder is left once the eject went through (adoptEjects), not before
            startEject(ejectPath);
            dirty_ = true;
        }
        contextMenuOpen_ = false;
    }
    else if (e.is("menu/bookmark/remove")) {
        if (!contextMenuPlacePath_.empty()) {
            fsModel_.removeBookmark(contextMenuPlacePath_);
            dirty_ = true;
        }
        contextMenuOpen_ = false;
    }
    else if (e.is("menu/bookmark/remove_item")) {
        const auto &items = fsModel_.items();
        if (menuTargetItem_ >= 0 && size_t(menuTargetItem_) < items.size()) {
            fsModel_.removeBookmark(items[size_t(menuTargetItem_)].path);
            dirty_ = true;
        }
        contextMenuOpen_ = false;
    }
    else if (e.is("menu/bookmark/add_item")) {
        const auto &items = fsModel_.items();
        if (menuTargetItem_ >= 0 && size_t(menuTargetItem_) < items.size()) {
            fsModel_.addBookmark(items[size_t(menuTargetItem_)].path);
            dirty_ = true;
        }
        contextMenuOpen_ = false;
    }
    else if (e.is("menu/bookmark/remove_curr")) {
        fsModel_.removeBookmark(currentPath_);
        dirty_ = true;
        contextMenuOpen_ = false;
    }
    else if (e.is("menu/bookmark/add_curr")) {
        fsModel_.addBookmark(currentPath_);
        dirty_ = true;
        contextMenuOpen_ = false;
    }
    else if (e.is("details/act/open")) {
        const auto &items = fsModel_.items();
        if (selectionCount() == 1) {
            auto sel = getSelectedPaths();
            if (!sel.empty()) FsModel::openWithDefault(sel[0]);
        } else if (selectedItem_ >= 0 && selectedItem_ < int(items.size())) {
            FsModel::openWithDefault(items[selectedItem_].path);
        }
    }
    else if (e.is("details/act/openwith")) {
        std::vector<std::string> paths = getSelectedPaths();
        if (paths.empty() && selectedItem_ >= 0 && selectedItem_ < int(fsModel_.items().size())) {
            paths = {fsModel_.items()[selectedItem_].path};
        }
        if (!paths.empty()) {
            openWithStackKey_.clear();
            openOpenWith(paths);
        }
    }
    else if (e.is("menu/terminal")) {
        const auto &items = fsModel_.items();
        std::string dir = currentPath_;
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            const auto &it = items[size_t(menuTargetItem_)];
            if (it.isDir) dir = it.path;
        }
        if (!openTerminal(dir)) toastError("No terminal is installed (set $TERMINAL to choose one)");
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/reveal")) {
        const auto &items = fsModel_.items();
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            const auto &it = items[size_t(menuTargetItem_)];
            std::string targetPath = it.path;
            std::string parentDir = std::filesystem::path(targetPath).parent_path().string();
            if (parentDir.empty()) parentDir = "/";
            if (std::filesystem::exists(parentDir)) {
                navigateTo(parentDir);
                selectedPaths_.insert(targetPath);
                const auto &newItems = fsModel_.items();
                for (size_t i = 0; i < newItems.size(); ++i) {
                    if (newItems[i].path == targetPath) {
                        selectedItem_ = int(i);
                        selectAnchor_ = int(i);
                        lastToggledItem_ = int(i);
                        break;
                    }
                }
            }
        }
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/copy") || e.is("menu/cut")) {
        const bool cut = e.is("menu/cut");
        const auto &items = fsModel_.items();
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            // The right-clicked item, with the rest of the selection when it is part of it
            const std::string p = items[size_t(menuTargetItem_)].path;
            copyPaths(menuPathsFor(p), cut);
        } else if (menuTargetItem_ == -2) {
            copySelected(cut);
        }
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/copypath")) {
        std::string toCopy;
        const auto &items = fsModel_.items();
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            toCopy = items[size_t(menuTargetItem_)].path;
        } else if (menuTargetItem_ == -5) {
            toCopy = contextMenuPlacePath_;
        } else if (menuTargetItem_ == -2) {
            const auto paths = getSelectedPaths();
            for (size_t i = 0; i < paths.size(); ++i) {
                if (i > 0) toCopy += "\n";
                toCopy += paths[i];
            }
        } else {
            toCopy = currentPath_;
        }
        if (!toCopy.empty()) copyText(toCopy);
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/paste")) {
        pasteClipboard();
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/selectall")) {
        selectAll();
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/clearselection")) {
        clearSelection();
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/rename")) {
        const auto &items = fsModel_.items();
        std::string target;
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) target = items[size_t(menuTargetItem_)].path;
        else if (selectionCount() == 1) target = getSelectedPaths()[0];
        contextMenuOpen_ = false; dirty_ = true;
        if (!target.empty()) openRename(target);
    }
    else if (e.is("menu/delete")) {
        const auto &items = fsModel_.items();
        std::vector<std::string> paths;
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) paths = {items[size_t(menuTargetItem_)].path};
        else paths = getSelectedPaths();
        contextMenuOpen_ = false; dirty_ = true;
        deletePaths(paths);
    }
    else if (e.is("menu/restore")) {
        const auto &items = fsModel_.items();
        std::vector<std::string> paths;
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) paths = {items[size_t(menuTargetItem_)].path};
        else paths = getSelectedPaths();
        contextMenuOpen_ = false; dirty_ = true;
        restorePaths(paths);
    }
    else if (e.is("menu/emptytrash")) {
        contextMenuOpen_ = false; dirty_ = true;
        askEmptyTrash();
    }
    else if (e.is("menu/extract") || e.is("selection/act/extract")) {
        const auto &items = fsModel_.items();
        std::vector<std::string> paths;
        if (e.is("menu/extract") && menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            const std::string p = items[size_t(menuTargetItem_)].path;
            paths = menuPathsFor(p);
        } else {
            paths = getSelectedPaths();
        }
        std::erase_if(paths, [](const std::string &p) { return !Archives::isArchive(p); });
        contextMenuOpen_ = false; dirty_ = true;
        openExtractDialog(paths);
    }
    else if (e.is("menu/appimage/install") || e.is("menu/appimage/run") || e.is("menu/appimage/uninstall")) {
        const auto &items = fsModel_.items();
        contextMenuOpen_ = false; dirty_ = true;
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            const std::string p = items[size_t(menuTargetItem_)].path;
            if (e.is("menu/appimage/install")) openAppImage(p, false);
            else if (e.is("menu/appimage/run")) runAppImage(p);
            else uninstallAppImage(p);
        }
    }
    else if (e.under("menu/fileaction/", &tail)) {
        runFileAction(size_t(std::atoi(tail.c_str())));
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/swpkg/install") || e.is("menu/swpkg/open") || e.is("menu/swpkg/uninstall")) {
        const auto &items = fsModel_.items();
        contextMenuOpen_ = false; dirty_ = true;
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            const std::string p = items[size_t(menuTargetItem_)].path;
            if (e.is("menu/swpkg/install")) openSwPackage(p, false);
            else if (e.is("menu/swpkg/open")) openSwPackage(p, true);
            else uninstallSwPackage(p);
        }
    }
    else if (e.under("menu/win/")) {
        const auto &items = fsModel_.items();
        contextMenuOpen_ = false; dirty_ = true;
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            const std::string p = items[size_t(menuTargetItem_)].path;
            if (e.is("menu/win/run")) runWindowsProgram(p);
            else if (e.is("menu/win/wine")) runWindowsProgram(p, "wine");
            else if (e.is("menu/win/proton")) runWindowsProgram(p, "proton");
            else if (e.is("menu/win/shared")) runWindowsProgram(p, {}, true);
            else if (e.is("menu/win/isolated")) runWindowsProgram(p, "wine", false, true);
            else if (e.is("menu/win/lutris")) addToLutris(p);
            else if (e.is("menu/win/prefix")) {
                winapps::Plan pl;
                if (winapps::plan(p, windowsRunner_, false, false, &pl)) {
                    std::error_code ec;
                    std::filesystem::create_directories(pl.prefix + "/drive_c", ec);
                    navigateTo(pl.prefix + "/drive_c");
                }
            }
        }
    }
    else if (e.is("menu/exec/run") || e.is("menu/exec/terminal")) {
        const auto &items = fsModel_.items();
        contextMenuOpen_ = false; dirty_ = true;
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            const FileItem it = items[size_t(menuTargetItem_)];
            if (const auto pk = programKind(it); pk != programs::Kind::None) runProgram(it.path, pk, e.is("menu/exec/terminal"));
        }
    }
    else if (e.under("menu/pkg/")) {
        const auto &items = fsModel_.items();
        contextMenuOpen_ = false; dirty_ = true;
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            const std::string p = items[size_t(menuTargetItem_)].path;
            if (e.is("menu/pkg/install")) packageRun(p, false);
            else if (e.is("menu/pkg/remove")) packageRun(p, true);
            else if (e.is("menu/pkg/open")) {
                if (const auto *pi = packages_.info(p)) {
                    const bool ok = Packages::isFlatpak(pi->format) ? Packages::launchFlatpak(pi->id)
                                                                     : !pi->apps.empty() && Packages::launchApp(pi->apps.front());
                    if (!ok) toastError("Couldn’t start “" + pi->name + "”");
                }
            }
        }
    }
    else if (e.is("menu/compress")) {
        const auto &items = fsModel_.items();
        std::vector<std::string> paths;
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            const std::string p = items[size_t(menuTargetItem_)].path;
            paths = menuPathsFor(p);
        } else {
            paths = getSelectedPaths();
        }
        contextMenuOpen_ = false; dirty_ = true;
        compressPaths(paths);
    }
    else if (e.is("menu/verifyarchive")) {
        contextMenuOpen_ = false;
        const auto &items = fsModel_.items();
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            archiveWasm_.verify(items[size_t(menuTargetItem_)].path);
            toastInfo("Verifying “" + items[size_t(menuTargetItem_)].name + "”…");
        }
        dirty_ = true;
    }
    else if (e.is("menu/closearchive")) { contextMenuOpen_ = false; dirty_ = true; closeArchive(); }
    else if (e.is("menu/forgetpassword")) {
        contextMenuOpen_ = false; dirty_ = true;
        const std::string source = Archives::sourceFor(Archives::rootFor(currentPath_));
        if (!source.empty()) { archives_.forgetPassword(source); toastInfo("The password of “" + std::filesystem::path(source).filename().string() + "” is forgotten"); }
    }
    else if (e.is("menu/zoomin")) { contextMenuOpen_ = false; zoomBy(0.2f); }
    else if (e.is("menu/zoomout")) { contextMenuOpen_ = false; zoomBy(-0.2f); }
    else if (e.is("menu/zoomreset")) { contextMenuOpen_ = false; zoomBy(1.f - zoom_); }
    else if (e.under("menu/foldernew/", &tail)) {
        contextMenuOpen_ = false; dirty_ = true;
        const auto &items = fsModel_.items();
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size()) && items[size_t(menuTargetItem_)].isDir)
            openFolderWindow(items[size_t(menuTargetItem_)].path, tail == "here" ? "here" : tail == "new" ? "new" : "auto");
    }
    else if (e.is("menu/newwindow")) { contextMenuOpen_ = false; dirty_ = true; newWindow(); }
    else if (e.is("menu/fullscreen")) { contextMenuOpen_ = false; toggleFullscreen(); }
    else if (e.is("menu/undo")) {
        contextMenuOpen_ = false; dirty_ = true;
        undoLast();
    }
    else if (e.is("menu/trash")) {
        const auto &items = fsModel_.items();
        if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            // The path is taken before anything reloads the list (an index into it goes stale)
            const std::string target = items[size_t(menuTargetItem_)].path;
            trashPaths({target});
        } else if (menuTargetItem_ == -2) {
            trashSelected();
        }
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/newfolder")) {
        contextMenuOpen_ = false; dirty_ = true;
        openNewFolder();
    }
    else if (e.is("menu/viewmode")) {
        toggleViewMode();
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/sort") || e.is("menu/sort/reversed")) {
        fsModel_.toggleSortOrder();
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/sort/name")) {
        fsModel_.setSort(FsModel::SortKey::Name, fsModel_.sortKey() == FsModel::SortKey::Name ? !fsModel_.isDescending() : false);
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/sort/modified")) {
        fsModel_.setSort(FsModel::SortKey::Modified, fsModel_.sortKey() == FsModel::SortKey::Modified ? !fsModel_.isDescending() : false);
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/sort/size")) {
        fsModel_.setSort(FsModel::SortKey::Size, fsModel_.sortKey() == FsModel::SortKey::Size ? !fsModel_.isDescending() : false);
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/sort/kind")) {
        fsModel_.setSort(FsModel::SortKey::Kind, fsModel_.sortKey() == FsModel::SortKey::Kind ? !fsModel_.isDescending() : false);
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/sort/hidden")) {
        showHidden_ = !showHidden_;
        fsModel_.load(currentPath_, showHidden_);
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/group/none")) {
        groupMode_ = GroupMode::None;
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/group/modified")) {
        groupMode_ = GroupMode::Modified;
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/group/size")) {
        groupMode_ = GroupMode::Size;
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/group/type")) {
        groupMode_ = GroupMode::Type;
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/groupmenu")) {
        menuTargetItem_ = -4;
        dirty_ = true;
    }
    else if (e.is("menu/hidden")) {
        showHidden_ = !showHidden_;
        fsModel_.load(currentPath_, showHidden_);
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (e.is("menu/sidebar")) {
        if (!sidebarAutoCollapsed()) {
            sidebarOpen_ = !sidebarOpen_;
        }
        contextMenuOpen_ = false; dirty_ = true;
    }
    else if (std::string id; e.under("menu/stack/open/", &id)) {
        contextMenuOpen_ = false;
        openStack(id);
    }
    else if (std::string id; e.under("menu/stack/addto/", &id)) {
        contextMenuOpen_ = false;
        if (!stackAddPaths_.empty()) addToStack(id, stackAddPaths_);
        stackAddPaths_.clear();
        dirty_ = true;
    }
    else if (e.is("menu/stack/new")) {
        contextMenuOpen_ = false;
        auto paths = menuTargetItem_ == -9 ? stackAddPaths_ : getSelectedPaths();
        stackAddPaths_.clear();
        makeStack(paths);
    }
    else if (e.is("menu/stack/addlast")) {
        contextMenuOpen_ = false;
        if (const auto *st = lastStack()) addToStack(st->id, getSelectedPaths());
        dirty_ = true;
    }
    else if (e.is("menu/stack/add")) {
        const auto paths = stackActionPaths();
        contextMenuOpen_ = false;
        openAddToStackMenu(paths);
    }
    else if (e.is("menu/stack/remove")) {
        const auto paths = stackActionPaths();
        contextMenuOpen_ = false;
        if (const auto *st = shownStack()) removeFromStack(st->id, paths);
    }
    else if (contextMenuOpen_ && !registry_.empty()) {
        std::vector<std::string> paths;
        if (menuTargetItem_ >= 0 && size_t(menuTargetItem_) < fsModel_.items().size()) {
            paths = {fsModel_.items()[size_t(menuTargetItem_)].path};
        } else if (selectionCount() > 0) {
            paths = getSelectedPaths();
        }
        if (registry_.executeAction(e.id, paths, currentPath_)) {
            contextMenuOpen_ = false;
            dirty_ = true;
        }
    }
    else {
        handled = false;
    }
    return handled;
}

stillwater::svc::InternalMenuState App::buildInternalMenuState() {
    using stillwater::svc::InternalMenuAction;
    using stillwater::svc::InternalMenuGroup;
    using stillwater::svc::InternalMenuState;
    InternalMenuState st;
    st.pid = uint32_t(::getpid());
    st.app = "stillwater-files-neo";

    const auto pushEntries = [](InternalMenuGroup &g, const std::vector<MenuEntry> &entries) {
        for (const MenuEntry &me : entries) {
            if (me.separator) {
                if (!g.items.empty() && !g.items.back().separator) {
                    InternalMenuAction sep;
                    sep.separator = true;
                    g.items.push_back(std::move(sep));
                }
                continue;
            }
            if (me.label.empty()) continue;
            InternalMenuAction a;
            a.id = me.id;
            a.label = me.label;
            a.icon = me.icon;
            a.shortcut = me.shortcut;
            a.destructive = me.destructive;
            a.toggleState = me.checked ? 1 : -1;
            a.enabled = !me.id.empty();
            g.items.push_back(std::move(a));
        }
        while (!g.items.empty() && g.items.back().separator) g.items.pop_back();
    };

    if (mediaViewer_.isOpen()) {
        st.context = "viewer";
        st.title = std::filesystem::path(mediaViewer_.currentPath()).filename().string();
        st.filter.supported = false;
        InternalMenuGroup g;
        g.title = "Viewer";
        g.items.push_back({"viewer/prev", "Previous", "chevron_left", "Left"});
        g.items.push_back({"viewer/next", "Next", "chevron_right", "Right"});
        g.items.push_back({"viewer/first", "First", "first_page", "Home"});
        g.items.push_back({"viewer/last", "Last", "last_page", "End"});
        g.items.push_back({.separator = true});
        g.items.push_back({"viewer/fullscreen", wl_.fullscreen ? "Leave full screen" : "Full screen",
                           wl_.fullscreen ? "fullscreen_exit" : "fullscreen", "F11", true, false, false,
                           wl_.fullscreen ? 1 : 0});
        g.items.push_back({"viewer/trash", "Move to trash", "delete", "Del", true, true});
        g.items.push_back({.separator = true});
        g.items.push_back({"viewer/close", "Close viewer", "close", "Esc"});
        st.menus.push_back(std::move(g));
        return st;
    }

    st.filter.supported = true;
    st.filter.value = filterEdit_.text;
    const std::string folderName = currentPath_.empty() ? std::string("folder") : std::filesystem::path(currentPath_).filename().string();
    st.filter.placeholder = "Filter " + (folderName.empty() ? std::string("files") : folderName) + "…";
    st.title = folderName.empty() ? currentPath_ : folderName;

    if (page_.open) {
        // Right-click item page (or selection's page): expose the page's own item actions plus
        // any additional functions the page provides (look, git, wine, tidy, pool nav, fullscreen).
        st.context = "page";
        const int idx = page_.selection ? -1 : pageIndex();
        const auto &items = fsModel_.items();
        const bool isDir = !page_.selection && idx >= 0 && size_t(idx) < items.size() && items[size_t(idx)].isDir;
        std::string itemTitle = page_.selection ? ("Selection (" + std::to_string(selectionCount()) + ")")
                              : (!page_.path.empty() ? std::filesystem::path(page_.path).filename().string() : std::string("Item"));
        if (itemTitle.empty()) itemTitle = "Item";
        st.title = itemTitle;
        st.filter.supported = false;

        const int savedTarget = menuTargetItem_;
        menuTargetItem_ = page_.selection ? -2 : idx;
        InternalMenuGroup itemGroup;
        itemGroup.title = itemTitle;
        pushEntries(itemGroup, menuEntries());
        menuTargetItem_ = savedTarget;
        if (!itemGroup.items.empty()) st.menus.push_back(std::move(itemGroup));

        InternalMenuGroup pageGroup;
        pageGroup.title = "Page";
        if (pageNeighbour(-1) >= 0) pageGroup.items.push_back({"page/prev", "Previous", "chevron_left", "Left"});
        if (pageNeighbour(1) >= 0) pageGroup.items.push_back({"page/next", "Next", "chevron_right", "Right"});
        if (pagePooled()) {
            pageGroup.items.push_back({"page/selonly", "Selected only", "filter_list", "", true, false, false,
                                       page_.selectedOnly ? 1 : 0});
        }
        if (isDir) {
            if (!pageGroup.items.empty() && !pageGroup.items.back().separator) pageGroup.items.push_back({.separator = true});
            pageGroup.items.push_back({"page/look", "Folder look…", "palette", ""});
            const std::string &dirPath = items[size_t(idx)].path;
            if (!dirPath.empty() && dirPath[0] == '/') pageGroup.items.push_back({"page/tidy/go", "Tidy folder", "auto_fix_high", ""});
            bool hasProj = false, hasGit = false;
            if (page_.project) {
                std::lock_guard<std::mutex> lk(page_.project->mu);
                hasProj = page_.project->have;
                hasGit = hasProj && page_.project->info.git.repo;
            }
            if (hasGit) {
                pageGroup.items.push_back({"page/git/status", "Git status", "terminal", ""});
                pageGroup.items.push_back({"page/git/refresh", "Refresh git status", "refresh", ""});
            }
            bool hasWine = false;
            if (page_.wine) {
                std::lock_guard<std::mutex> lk(page_.wine->mu);
                hasWine = page_.wine->have;
            }
            if (hasWine) {
                pageGroup.items.push_back({"page/wine/drive", "Open drive_c", "folder_open", ""});
            }
        }
        if (!pageGroup.items.empty() && !pageGroup.items.back().separator) pageGroup.items.push_back({.separator = true});
        pageGroup.items.push_back({"page/fullscreen", wl_.fullscreen ? "Leave full screen" : "Full screen",
                                   wl_.fullscreen ? "fullscreen_exit" : "fullscreen", "F11", true, false, false,
                                   wl_.fullscreen ? 1 : 0});
        pageGroup.items.push_back({"page/close", "Back to folder", "arrow_back", "Esc"});
        st.menus.push_back(std::move(pageGroup));
        return st;
    }

    if (contextMenuOpen_) {
        st.context = "context";
        InternalMenuGroup g;
        g.title = "Context";
        pushEntries(g, menuEntries());
        if (!g.items.empty()) st.menus.push_back(std::move(g));
        return st;
    }

    st.context = "folder";
    const int savedTarget = menuTargetItem_;
    // Folder + Edit + View derived directly from live menuEntries().
    menuTargetItem_ = -1;
    const auto bg = menuEntries();
    menuTargetItem_ = savedTarget;

    InternalMenuGroup folder, edit, view;
    folder.title = "Folder";
    edit.title = "Edit";
    view.title = "View";

    for (const MenuEntry &me : bg) {
        if (me.separator || me.label.empty()) continue;
        InternalMenuAction a;
        a.id = me.id;
        a.label = me.label;
        a.icon = me.icon;
        a.shortcut = me.shortcut;
        a.destructive = me.destructive;
        a.toggleState = me.checked ? 1 : -1;
        if (me.id == "menu/selectall" || me.id == "menu/clearselection" || me.id == "menu/paste" || me.id == "menu/undo") {
            edit.items.push_back(std::move(a));
        } else if (me.id == "menu/viewmode" || me.id == "menu/sort" || me.id == "menu/zoomin" || me.id == "menu/zoomout" ||
                   me.id == "menu/zoomreset" || me.id == "menu/groupmenu" || me.id == "menu/hidden" ||
                   me.id == "menu/fullscreen" || me.id == "menu/sidebar") {
            view.items.push_back(std::move(a));
        } else {
            folder.items.push_back(std::move(a));
        }
    }
    edit.items.push_back({"filter/focus", "Filter…", "search", "Ctrl+F"});
    if (!filterEdit_.text.empty()) {
        edit.items.push_back({"filter/clear", "Clear filter", "filter_alt_off", ""});
    }
    if (!folder.items.empty()) st.menus.push_back(std::move(folder));
    if (!edit.items.empty()) st.menus.push_back(std::move(edit));
    if (!view.items.empty()) st.menus.push_back(std::move(view));
    return st;
}

void App::runInternalMenuAction(const std::string &id) {
    if (id == "viewer/prev") { mediaViewer_.step(-1); dirty_ = true; return; }
    if (id == "viewer/next") { mediaViewer_.step(1); dirty_ = true; return; }
    if (id == "viewer/first") { mediaViewer_.firstFile(false); dirty_ = true; return; }
    if (id == "viewer/last") { mediaViewer_.firstFile(true); dirty_ = true; return; }
    if (id == "viewer/fullscreen") { mediaViewer_.toggleFullscreen(); dirty_ = true; return; }
    if (id == "viewer/trash") { mediaViewer_.trashCurrent(); dirty_ = true; return; }
    if (id == "viewer/close") { mediaViewer_.close(); dirty_ = true; return; }
    if (id == "filter/focus") {
        if (filterCompact_ && !settingsOpen_ && !page_.open) filterPopoutOpen_ = true;
        focus(1);
        filterEdit_.all = true;
        dirty_ = true;
        return;
    }
    if (id == "filter/clear") {
        filterEdit_.clear(monoMs());
        if (filterCompact_) {
            filterPopoutOpen_ = false;
            if (focus_ == 1) focus(0);
        }
        dirty_ = true;
        return;
    }
    if (id.rfind("page/", 0) == 0 && page_.open) {
        kit::Event pe;
        pe.kind = kit::Event::Click;
        pe.id = id;
        pageButton(pe, kit::Ui::kLeftButton, true);
        dirty_ = true;
        return;
    }

    const int savedTarget = menuTargetItem_;
    if (!contextMenuOpen_) {
        menuTargetItem_ = selectionCount() > 0 ? -2 : -1;
    }
    kit::Event fake;
    fake.kind = kit::Event::Click;
    fake.id = id;
    handleMenuClick(fake);
    if (!contextMenuOpen_) menuTargetItem_ = savedTarget;
    dirty_ = true;
}
}  // namespace files
