#pragma once

#include "nav_tree.hpp"
#include "app_installer.hpp"
#include "archive_info.hpp"
#include "doc_info.hpp"
#include "folder_style.hpp"
#include "folder_survey.hpp"
#include "folder_project.hpp"
#include "folder_wine.hpp"
#include "packages.hpp"
#include "programs.hpp"
#include "windows_apps.hpp"
#include "win_info.hpp"
#include "archives.hpp"
#include "plugins/archive_wasm_plugin.hpp"
#include "desktop_apps.hpp"
#include "file_ops.hpp"
#include "fs_model.hpp"
#include "picker.hpp"
#include "prefs.hpp"
#include "stacks.hpp"
#include "wm_room.hpp"
#include "details.hpp"
#include "transfers.hpp"
#include "udisks.hpp"
#include "media_viewer.hpp"
#include "wm_menu.hpp"
#include "plugin_registry.hpp"
#include "ui/thumbnail.hpp"
#include "wl/display.hpp"
#include "wl/egl.hpp"
#include "wl/input.hpp"
#include "wl/dnd.hpp"
#include "ui/bar_theme.hpp"
#include "ui/a11y/access_window.hpp"
#include "ui/kit/focus_map.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/frame_damage.hpp"
#include "ui/kit/fx.hpp"
#include "ui/kit/glyphs.hpp"
#include "ui/kit/lottie_glyphs.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/terminal.hpp"
#include "ui/kit/text_area.hpp"
#include "ui/kit/touch_hand.hpp"
#include "ui/kit/ui.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <memory>
#include <cstdint>
#include <ctime>
#include <string>
#include <unordered_set>
#include <vector>
#include <unordered_map>
#include <deque>
#include <map>
#include <set>
#include <unistd.h>
#include <functional>
#include <optional>

namespace files {
namespace kit = stillwater::ui::kit;

inline uint64_t monoMs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec) / 1000000;
}

// What a window starts on (main.cpp): a folder, items shown selected in theirs (FileManager1's
// ShowItems), or, with pick, a file picker for the portal (service.cpp) answering on pickFd
struct StartOptions {
    std::string path;
    std::vector<std::string> select;
    bool details = false;                 // the first item's page open (ShowItemProperties)
    std::optional<picker::Request> pick;
    int pickFd = -1;
};

class App {
public:
    App(bool debug, StartOptions opts = {});
    ~App();
    int run();

    void navigateHistory(int dir);  // -1 back, +1 forward
    void navigateTo(const std::string &path, bool pushHistory = true);
    void openItem(int itemIndex);
    std::vector<size_t> filteredIndices() const;
    std::vector<FileItem> visibleItems() const;

    PluginRegistry &pluginRegistry() { return registry_; }
    const PluginRegistry &pluginRegistry() const { return registry_; }

private:
    static constexpr float kTitlebarH   = 52.f;
    static constexpr float kSidebarFull = 250.f;
    static constexpr float kSidebarRail = 68.f;
    static constexpr float kPanelFull   = 280.f;
    static constexpr float kMinFolderW  = 300.f;
    static constexpr float kStatusBarH  = 44.f;
    static constexpr float kPickerBarH  = 112.f;
    float statusBarH() const { return pick_ ? kPickerBarH : kStatusBarH; }

    void paint();
    void titlebar();
    void filterPopout();
    void sidebar();
    void folderView();
    void settingsView();
    void panel();
    void contextMenu();
    // Internal helper menu connection to myshell-wm.sock (wm_menu.hpp)
    stillwater::svc::InternalMenuState buildInternalMenuState();
    void runInternalMenuAction(const std::string &id);
    bool handleMenuClick(const kit::Event &e);
    void mockupSkeleton(kit::Box b, const std::string &label, int rows,
                        stillwater::ui::Rgba accent, float shimmerPhase);

    bool sidebarAutoCollapsed() const {
        const int threshold = wl_.outputWidth > 0 ? wl_.outputWidth / 2 : 960;
        return wl_.width <= threshold;
    }
    bool panelAutoHidden() const { return wl_.width < 720; }
    bool inMainFolderView() const {
        return !settingsOpen_ && !page_.open && !mediaViewer_.isOpen() &&
               !openWithDialogOpen_ && !errDialogOpen_ && !nameDlg_.open &&
               !conflictDlg_.open && !confirm_.open && !extractDlg_.open &&
               !pwDlg_.open && (registry_.empty() || !registry_.hasOverlay()) &&
               !contextMenuOpen_;
    }
    float folderPanelW() const {
        if (panelDragging_) return panelW_;
        const bool panelEffectiveOpen = panelOpen_ && !panelAutoHidden();
        return panelEffectiveOpen ? panelTargetW_ : 0.f;
    }

    void focus(int f);
    kit::LineEdit &editFor(int f);
    void onMotion(double x, double y, bool fromPointer);
    void onButton(uint32_t b, bool down, uint32_t serial);
    kit::TouchHand::Grab touchGrabAt(double x, double y) const;
    void applyTouch(const kit::TouchHand::Out &actions);
    void key(uint32_t sym, uint32_t mods, const std::string &utf8);
    void scroll(double dx, double dy, int v120x, int v120y, uint32_t source, bool stop);
    void cursor();
    uint32_t edges() const;
    void loadThemeConfig();

    void setupInotify();
    void updateInotifyWatch();
    void drainInotify();
    int inotifyDebounceFd_ = -1;   // a burst of changes is one reload, 250 ms after the first
    bool inotifyArmed_ = false;
    uint64_t lastInotifyReload_ = 0;  // monoMs of the last one: a steady stream reloads every 1.5 s
    int mountsFd_ = -1;            // /proc/self/mounts: POLLPRI when the mount table changes
    void drainMounts();
    void refreshPlacesIfChanged();

    // Eject runs gio on a thread; the outcome comes back here (UI thread) on a wake
    struct EjectResult { std::string path, name, error; bool ok = false; };
    struct EjectBox { std::mutex mu; std::vector<EjectResult> done; };
    std::shared_ptr<EjectBox> ejects_ = std::make_shared<EjectBox>();
    void startEject(const std::string &path);
    void adoptEjects();

    bool glass() const { return wl_.blur && theme_.glassWindows; }

    wl::Display wl_;
    wl::Egl egl_;
    wl::Input input_;
    kit::TouchHand touchHand_;
    bool touchDragging_ = false;
    wl::Dnd dnd_;
    stillwater::ui::Theme theme_;
    kit::Ui ui_;
    // The accessibility bus (access.cpp): what the window shows, and presses from there.
    std::unique_ptr<stillwater::ui::AccessWindow> access_;
    void accessStart();
    void accessReplaceText(const std::string &text);
    bool accessOwn(const stillwater::ui::AccessServer::Request &r, const kit::AccessNode &n);

    // The keyboard through the window's controls (keyboard_focus.cpp).
    struct KbFocus {
        std::string key;        // the control that has it (AccessNode::key); "": the files, or the item's page
        bool shown = false;     // by the keyboard: the ring is drawn
        bool field = false;     // `key` is a plugin's text field: it has the keys itself
        std::string region;     // where it was, for when its control goes
        float x = 0, y = 0;
        std::string file;       // Tab came into the folder with nothing selected: the one with the ring
        std::string scope;      // the dialog or menu open in the last frame, and what each covered
        std::vector<std::pair<std::string, std::string>> back;  // (scope, key)
        kit::FocusMap::Memory last;
        int entry = 0;          // frames left to find the first control of a menu just opened
        bool entryLast = false;
        int tries = 0;          // frames a Tab has waited for something to go to
        bool shade = false;     // it unfolded the sidebar
        struct Key { uint32_t sym = 0, mods = 0; std::string utf8; };
        std::deque<Key> queue;  // wait for the frame that shows what the last one did
        bool replay = false;
    } kb_;
    std::string kbScope() const;
    std::string kbHome() const;
    std::string kbFileKey() const;
    kit::FocusMap kbMap() const;
    bool kbHeld() const;
    int kbCurrent(const kit::FocusMap &map) const;
    bool kbKey(uint32_t sym, uint32_t mods, const std::string &utf8);
    bool kbArrow(const kit::FocusMap &map, int cur, uint32_t sym);
    void kbTo(const kit::FocusMap &map, int i);
    void kbReveal(const kit::FocusMap &map, int i);
    void kbPress(const std::string &id, uint32_t button = kit::Ui::kLeftButton, float along = -1.f, const kit::AccessRange &range = {});
    void kbSync();
    void kbPainted();
    void kbPointer();
    bool kbGrab(const kit::AccessNode &n);
    stillwater::ui::kit::FrameDamage frameDamage_;

    float barOpacity_ = 0.76f;
    float shelfOpacity_ = 0.50f;
    float cornerRadius_ = 18.f;

    // Layout animation state
    bool sidebarOpen_ = true;
    bool sidebarHover_ = false;
    bool sidebarSuppressHover_ = false;
    float sidebarW_ = kSidebarFull;
    float contentLeft_ = kSidebarFull;

    bool panelOpen_ = true;
    float panelW_ = kPanelFull;
    float panelTargetW_ = kPanelFull;
    bool panelDragging_ = false;
    bool panelDragMoved_ = false;
    float panelDragStartX_ = 0.f;
    float panelDragStartW_ = 0.f;
    float panelScroll_ = 0.f;
    float sidebarScroll_ = 0.f, sidebarMaxScroll_ = 0.f;  // the sidebar's places list
    float panelMaxScroll_ = 0.f;
    std::string panelLocationPath_;

    // Navigation tree state (details pane Tab 2)
    std::unique_ptr<NavTree> navTree_;  // its folders, read off this thread
    std::string treeActiveBranch_;
    std::string treePinnedBranch_;
    std::unordered_set<std::string> treeCollapsed_;
    float treeScroll_ = 0.f;
    float treeMaxScroll_ = 0.f;
    bool treeRevealCurrent_ = false;
    void onTreeNavigate(const std::string &newPath);
    void toggleTreeBranch(const std::string &dirPath);
    bool isTreeNodeOpen(const std::string &dirPath, bool isComputerRoot = false) const;
    bool treeShows(const NavTree::Entry &e) const;       // hidden ones only on the way to what is open
    bool treeHasArrow(const NavTree::Entry &e) const;

    // Real Filesystem Model & Inotify
    PluginRegistry registry_;
    FsModel fsModel_;
    stillwater::ui::ThumbnailCache thumbCache_;
    // The eventfd that wakes the loop. Shared, so a worker thread holds the fd and not the App:
    // one still running after the window closed writes to a live fd, not into freed memory.
    struct Waker {
        int fd = -1;
        ~Waker() { if (fd >= 0) ::close(fd); }
        void wake() const { if (fd >= 0) { uint64_t one = 1; ssize_t n = ::write(fd, &one, sizeof(one)); (void)n; } }
    };
    std::shared_ptr<Waker> waker_;
    std::function<void()> wakeFn() const { return [w = waker_] { if (w) w->wake(); }; }
    MediaViewer mediaViewer_;
    WmMenuClient wmMenu_;
    int wakeFd_ = -1;
    int inotifyFd_ = -1;
    int inotifyWd_ = -1;

    // Navigation & address state
    std::vector<Crumb> crumbs_;
    std::string currentPath_;
    bool editingPath_ = false;
    kit::LineEdit pathEdit_;
    kit::LineEdit filterEdit_;
    bool filterCompact_ = false;
    bool filterPopoutOpen_ = false;
    float filterBtnX_ = 0.f;
    float filterBtnW_ = 36.f;
    float filterPopBoxX_ = 0.f, filterPopBoxY_ = 0.f, filterPopBoxW_ = 0.f, filterPopBoxH_ = 0.f;
    bool filterPopBoxValid_ = false;
    int focus_ = 0; // 0: none, 1: filter, 2: path, 3: comment, 4: name dialog, 5: password, 6: picker's name

    // Comment state (for details pane)
    kit::TextArea commentEdit_;
    kit::Box commentEditBox_{};
    std::string currentComment_;
    std::string commentTargetFile_;
    void commitComment();

    std::vector<std::string> history_;
    // Folder navigation transition (see navigateTo / folderView)
    enum class NavKind { None, Into, Back, Push };
    struct FolderIcon { kit::Box tile, icon; bool selected = false; std::string iconName; };  // a folder's tile and icon square (layout coords)
    FolderIcon navFromIcon_{}, navAnchorIcon_{};
    bool navHasFromIcon_ = false;
    std::unordered_map<std::string, FolderIcon> folderIcons_, folderIconsPrev_;
    NavKind navKind_ = NavKind::None;
    std::string navPath_;       // Back: the folder we came from (selected in the new view)
    kit::Box navFrom_{};        // Into: the clicked folder's tile
    // While the viewer opens, the folder view beneath is replayed from one raster snapshot of the
    // last frame before it, not re-recorded and replayed every frame of the hero.
    sk_sp<SkPicture> viewerPre_;
    sk_sp<SkImage> viewerSnap_;
    bool viewerSnapTaken_ = false;
    bool warmed_ = false;   // the throwaway frame that compiles the viewer's draw shaders
    int warmFrames_ = 0;
    sk_sp<SkPicture> navOld_;   // the last frame before navigating: rasterized once into navOldSnap_
    sk_sp<SkImage> navOldSnap_; // offscreen FBO snapshot of navOld_ (cropped to viewport, with mipmaps)
    SkRect folderViewRect_ = SkRect::MakeEmpty(); // last painted folder viewport (layout coords)
    SkRect navOldView_ = SkRect::MakeEmpty();     // folder viewport when navOld_ was captured
    bool navOldCropped_ = false;                  // true when navOldSnap_ holds only navOldView_
    float navOldW_ = 0.f, navOldH_ = 0.f;
    int navHold_ = 0;           // frames to hold at t=0 so slow first paints don't eat the animation
    std::unordered_map<std::string, kit::Box> tileRects_, tileRectsPrev_;  // item tiles (layout coords): this / last frame
    float navAnimStep();
    std::unordered_map<std::string, kit::Box> heroRects_;  // file path -> its thumbnail/icon box this frame
    int historyIndex_ = -1;

    // Settings view state
    bool settingsOpen_ = false;
    std::string activeSettingsPage_;
    float settingsScroll_ = 0.f;
    float settingsMaxScroll_ = 0.f;

    // View mode state
    std::string viewMode_ = "grid"; // "grid" | "list"
    std::string recentViewMode_ = "list";
    std::string currentViewMode() const { return fsModel_.isRecent() ? recentViewMode_ : viewMode_; }
    void toggleViewMode() {
        if (fsModel_.isRecent()) {
            recentViewMode_ = (recentViewMode_ == "grid") ? "list" : "grid";
        } else {
            viewMode_ = (viewMode_ == "grid") ? "list" : "grid";
        }
    }
    void setViewMode(const std::string &m) {
        if (fsModel_.isRecent()) recentViewMode_ = m;
        else viewMode_ = m;
    }
    bool showHidden_ = false;

    // Selection & files state
    std::string selectedPlace_ = "Home";
    int selectedItem_ = -1;
    std::unordered_set<std::string> selectedPaths_;
    int selectAnchor_ = -1;
    int lastToggledItem_ = -1;
    uint64_t lastItemClick_ = 0;
    int lastClickedItem_ = -1;
    std::vector<std::string> clipboardPaths_;
    bool clipboardIsCut_ = false;

    // Selection helpers
    bool isSelected(const std::string &path) const { return selectedPaths_.count(path) > 0; }
    bool isSelected(int index) const;
    int selectionCount() const { return int(selectedPaths_.size()); }
    int64_t selectionSizeBytes() const;
    std::string selectionSummary() const;
    void clearSelection();
    void selectAll();
    void selectRange(int fromIdx, int toIdx);
    std::vector<std::string> getSelectedPaths() const;
    void openSelected();
    void copySelected(bool isCut);
    void pasteClipboard();
    void trashSelected();
    // Trashes them, says what couldn't go (a toast), drops them from the selection, reloads
    void trashPaths(const std::vector<std::string> &paths);
    void wake();

    // Grouping & layout state
    enum class GroupMode {
        None,
        Modified,
        Size,
        Type
    };
    GroupMode groupMode_ = GroupMode::None;
    GroupMode effectiveGroupMode() const {
        if (fsModel_.isRecent() && groupMode_ == GroupMode::None) {
            return GroupMode::Modified;
        }
        return groupMode_;
    }
    float sortButtonX_ = 0.f;
    float groupButtonX_ = 0.f;
    float folderScroll_ = 0.f;
    float folderScrollTarget_ = 0.f;
    bool folderScrollAnimating_ = false;
    float folderMaxScroll_ = 0.f;

    float snapFolderScroll(float y) const {
        const float s = std::max(0.5f, float(wl_.scale));
        return std::clamp(std::round(y * s) / s, 0.f, std::max(0.f, folderMaxScroll_));
    }
    void setFolderScrollImmediate(float y) {
        folderScroll_ = std::clamp(y, 0.f, std::max(0.f, folderMaxScroll_));
        folderScrollTarget_ = folderScroll_;
        folderScrollAnimating_ = false;
        ui_.snap("folder/scroll", folderScroll_);
    }

    struct FolderTile {
        uint64_t hash = 0;
        float w = 0.f;
        float h = 0.f;
        double scale = 1.0;
        sk_sp<SkImage> image;
        uint64_t lastUsedFrame = 0;
    };
    struct PendingFolderTile {
        int index = 0;
        uint64_t hash = 0;
        float w = 0.f;
        float h = 0.f;
        double scale = 1.0;
        sk_sp<SkPicture> pic;
    };
    static constexpr float kFolderTileH = 512.f;
    static constexpr size_t kMaxFolderTiles = 20;
    std::unordered_map<int, FolderTile> folderTiles_;
    std::vector<PendingFolderTile> pendingFolderTiles_;
    uint64_t folderTileFrame_ = 0;
    float folderScrollPrev_ = 0.f;
    float folderLeftPrev_ = 0.f;

    // The top of the Recent page (NewDownloadsStrip.qml): what arrived in Downloads in the last
    // day, as large cards, newest first, the last hour's marked New, each with the app that
    // downloaded it. Above the view, scrolled sideways; stripH_ is 0 when it's not shown.
    static constexpr float kStripH = 220.f;
    float stripH_ = 0.f;
    float stripScroll_ = 0.f, stripMaxScroll_ = 0.f;
    std::vector<size_t> stripCards_;                          // indices into fsModel_.items()
    std::vector<std::pair<kit::Box, size_t>> stripRects_;     // this frame's cards, for itemAt
    void layoutStrip();
    void drawStrip(float left, float w);
    bool inStrip(double x, double y) const {
        return stripH_ > 0.f && y >= kTitlebarH && y < kTitlebarH + stripH_ && x >= contentLeft_ && x < float(wl_.width) - folderPanelW();
    }
    bool folderScrollDragging_ = false;
    float folderDragStartY_ = 0.f;
    float folderDragStartScroll_ = 0.f;

    struct FolderGroup {
        std::string name;
        std::vector<size_t> indices;
    };
    std::string itemGroupName(const FileItem &it) const;
    std::vector<FolderGroup> buildGroups(const std::vector<size_t> &indices) const;
    std::vector<size_t> visualIndices() const;
    void ensureItemVisible(int itemIndex);
    int itemAt(double x, double y) const;
    std::vector<size_t> indicesIn(kit::Box r) const;
    const PlaceItem *placeAt(double x, double y) const;

    // Drag and drop (files out of the window, files in from anywhere, folders onto the sidebar shortcuts)
    struct DropTarget {
        enum Kind { None, Folder, Tree, Place, Trash, Bookmark, View, Stack } kind = None;  // Stack: path its address, "" the status bar button (the last stack, else a new one)
        std::string path;
    };
    bool dragPending_ = false;              // button down on an item, not yet moved far enough
    float dragPressX_ = 0.f, dragPressY_ = 0.f;
    uint32_t dragSerial_ = 0;
    int dragPressItem_ = -1;
    bool dragOut_ = false;                  // our drag is in flight
    std::vector<std::string> dragPaths_;
    bool dropOver_ = false;
    DropTarget dropTarget_;
    kit::Box shortcutsZone_{};              // sidebar area that takes folders as new shortcuts (last frame)
    std::unordered_map<std::string, kit::Box> placeRects_;  // sidebar rows by path (last frame)
    std::vector<std::pair<kit::Box, std::string>> treeRects_;  // navigation tree rows in view (last frame)
    DropTarget dropTargetAt(float x, float y) const;
    uint32_t dropAction(const DropTarget &t) const;
    void startDrag();
    bool performDrop(const DropTarget &t, std::vector<std::string> paths, bool move);  // false: refused
    void dropOverlay();

    // File transfers (drops, paste): worked on a thread, shown as a progress bar in the status bar
    // Copy and move jobs (transfers.hpp): their cards sit above the toasts
    Transfers transfers_;
    std::unordered_map<uint64_t, uint64_t> xferEnded_;  // finished job -> when (a clean finish goes by itself)
    static constexpr uint64_t kXferDoneMs = 4000;
    void collectTransfers();           // jobs that ended: reload, select what they made here
    void transferCards(float x, float W, float &y);
    // Toasts: errors that can wait, and notes with an action ("Moved to the trash · Undo")
    struct Toast {
        uint64_t id; std::string text; uint64_t born;
        bool error = true;
        std::string action, actionLabel;   // a button: "undo"
    };
    std::vector<Toast> toasts_;
    uint64_t toastSeq_ = 0;
    uint64_t toastExpiry_ = 0;            // when the next toast or finished card goes (the loop wakes for it); 0 none
    static constexpr uint64_t kToastMs = 7000;
    void toastError(std::string text);
    void toastInfo(std::string text, std::string action = {}, std::string actionLabel = {});
    void toasts();

    // Undo: the last trashes and renames (file_ops.hpp), newest last
    std::vector<ops::UndoStep> undo_;
    void undoLast();

    // Paths to select once the folder has reloaded (a renamed item, a new folder, a job's copies)
    std::vector<std::string> pendingSelect_;
    void selectPaths(const std::vector<std::string> &paths);

    // The name dialog: Rename and New folder (NameDialog.qml)
    struct NameDialog {
        bool open = false;
        enum Mode { Rename, NewFolder, StackName } mode = Rename;
        std::string dir, path;     // the folder; the item being renamed (StackName: the stack's id)
        kit::LineEdit edit;
        std::string error;         // shown under the field (checkName, or why it failed)
    } nameDlg_;
    void openRename(const std::string &path);
    void openNewFolder();
    void confirmName();
    void nameDialog();

    // Name conflict resolution before a copy/move transfer
    struct ConflictDialog {
        bool open = false;
        std::string dest;
        bool move = false;
        std::vector<std::string> sources;
        size_t index = 0;
        std::unordered_map<std::string, Transfers::ItemOptions> options;
        std::unordered_set<std::string> skipped;
        kit::LineEdit edit;
        std::string error;
    } conflictDlg_;
    void advanceConflicts();
    void resolveConflictReplace();
    void resolveConflictKeepBoth();
    void resolveConflictRename();
    void resolveConflictSkip();
    void conflictDialog();

    // ── File stacks (stacks.hpp) ──
    // A stack is a location (stack://<slug>): the folder view of its files with the stack's
    // toolbar above them (in the strip's place: stripH_). The status bar's stacks button is the
    // menu of stacks (menuTargetItem_ -8): open one, make one of the selection, add to the last;
    // an item's "Add to stack…" is the menu of where to (-9).
    StackStore stacks_;
    std::string currentStack_;                 // prefs: the stack last shown or made (the menu's "Add to “…”")
    std::string shownStackId_;                 // the stack this window shows, followed across renames
    std::vector<std::string> stackAddPaths_;   // what the Add to stack menu adds
    std::optional<StackStore::Stack> stackUndo_;  // the last removal, for its toast's Undo
    kit::Box stackBtnBox_{};                   // the status bar's button (last frame): a drop there adds
    kit::Box stackBarTitleBox_{};              // the toolbar's name (last frame): the menu hangs from it
    static constexpr float kStackBarH = 64.f;
    const StackStore::Stack *shownStack() const { return fsModel_.isStack() ? stacks_.forUri(currentPath_) : nullptr; }
    const StackStore::Stack *lastStack() const { return stacks_.find(currentStack_); }
    void openStacksMenu(float anchorX, float anchorY, bool below);  // below: hangs from anchorY (the toolbar), else grows up to it
    void openAddToStackMenu(std::vector<std::string> paths);
    void openStack(const std::string &id);
    void makeStack(const std::vector<std::string> &paths);              // then names it (the name dialog)
    void addToStack(const std::string &id, const std::vector<std::string> &paths);
    void removeFromStack(const std::string &id, const std::vector<std::string> &paths);  // with an Undo
    void openStackRename(const std::string &id);
    void stacksChanged();                      // after any change, here or in another window
    void drawStackBar(float left, float w);
    // An app's stack (stacks.hpp, fromApp): files are offered to the app, which takes them in or
    // turns them down. stillwater-app runs on a thread; the answers come back on a wake
    struct OfferResult {
        std::string stackName, appName;
        std::vector<std::string> names;  // per file offered
        std::vector<int> taken;          // 1 taken, 0 turned down, -1 no answer
        std::vector<std::string> why;
        bool started = false;
        uint64_t toast = 0;              // the "Offering…" toast, which the answers replace
    };
    struct OfferBox { std::mutex mu; std::vector<OfferResult> done; };
    std::shared_ptr<OfferBox> offers_ = std::make_shared<OfferBox>();
    int offersRunning_ = 0;
    void offerToAppStack(const StackStore::Stack &st, const std::vector<std::string> &paths);
    void adoptOffers();
    // An item of an app's stack edited in another app (stacks_ui.cpp): a copy goes to the other app, the
    // stack's app keeps the item read-only until it is back
    struct EditBox { std::mutex mu; std::vector<std::pair<bool, std::string>> done; };  // error, what to say ("" nothing)
    std::shared_ptr<EditBox> stackEdits_ = std::make_shared<EditBox>();
    std::string openWithStackKey_;                       // the Open with dialog is for editing this item
    void askEditStackItem(const FileItem &item);         // which app: the Open with dialog
    void editStackItem(const std::string &path, const std::string &desktop);
    void endStackEdits(bool discard);                    // Done, or Discard: the selected ones that are out, else all
    std::vector<const FileItem *> stackItemsOut() const;
    bool inAppStack() const { const auto *st = shownStack(); return st && st->fromApp(); }  // read-only here
    void openStackApp(const StackStore::Stack &st);  // stillwater-app <package> <app>
    std::vector<std::string> stackActionPaths();  // a menu's paths for "Add to stack…" (the item and the selection with it)

    // A yes/no question before something that can't be undone (delete permanently, empty trash)
    struct Confirm {
        bool open = false;
        std::string title, message, yes;
        std::function<void()> onYes;
    } confirm_;
    void askConfirm(std::string title, std::string message, std::string yes, std::function<void()> onYes);
    void confirmDialog();

    // Deleting runs on a thread (a big folder takes a while); the outcome comes back on a wake
    struct OpBox { std::mutex mu; std::vector<std::string> errors; int done = 0; };
    std::shared_ptr<OpBox> ops_ = std::make_shared<OpBox>();
    void runOp(std::function<std::string()> op);
    void adoptOps();

    // The trash
    bool inTrashView() const { return ops::isTrashFolder(currentPath_); }
    void deletePaths(const std::vector<std::string> &paths);   // asks first
    void restorePaths(const std::vector<std::string> &paths);
    void askEmptyTrash();

    // Clipboard: our cut/copy, or what another app put there (wl/dnd.hpp)
    void copyPaths(const std::vector<std::string> &paths, bool cut);
    bool canPaste() const { return dnd_.available() ? dnd_.clipboardHasFiles() : !clipboardPaths_.empty(); }
    bool canPasteHere() const;

    std::unique_ptr<Automounter> automounter_;
    Details details_{[w = waker_] { if (w) w->wake(); }};  // the details pane's reading (details.hpp)

    // ── Preferences (prefs.hpp): applied at start, saved a moment after any change ──
    float zoom_ = 1.f;                       // grid icons and list rows (Ctrl +/-, Ctrl+wheel)
    float gridCellW() const { return std::round(116.f * zoom_); }
    float gridCellH() const { return std::round(124.f + 64.f * (zoom_ - 1.f)); }
    float listRowH() const { return std::round(40.f + 6.f * (zoom_ - 1.f)); }
    void zoomBy(float step);
    void applyPrefs();
    Prefs currentPrefs() const;
    std::string savedPrefs_;                 // what the file holds now
    uint64_t prefsDue_ = 0;                  // when a change gets written (0: none waiting)
    void notePrefs();                        // each frame: a change starts the 1 s wait
    void newWindow();
    // A folder in a window of its own; `placement`: "auto" | "here" | "new" (the workspace it opens on)
    void openFolderWindow(const std::string &path, const char *placement);
    files::WorkspaceRoom menuRoom_;           // the workspace room, read when a folder menu is built
    uint64_t menuRoomAt_ = 0;

    // ── Archives (archives.hpp + lazy off-thread WASM plugin archive_wasm_plugin.hpp) ──
    Archives archives_{[w = waker_] { if (w) w->wake(); }};
    ArchiveWasmHost archiveWasm_{[w = waker_] { if (w) w->wake(); }};
    ArchiveWasmHost pkgInspectorWasm_{[w = waker_] { if (w) w->wake(); },
                                      "dev.stillwater.pkg-inspector",
                                      {".deb", ".rpm", ".flatpakref", ".flatpakrepo"}};
    ArchiveWasmHost winInspectorWasm_{[w = waker_] { if (w) w->wake(); },
                                      "dev.stillwater.win-inspector",
                                      {".exe", ".msi", ".dll"}};
    ArchiveWasmHost folderCardsWasm_{[w = waker_] { if (w) w->wake(); },
                                     "dev.stillwater.folder-cards",
                                     {},
                                     true};
    ArchiveWasmHost docCardsWasm_{[w = waker_] { if (w) w->wake(); },
                                  "dev.stillwater.doc-cards",
                                  {".pdf", ".docx", ".xlsx", ".pptx", ".odt", ".ods", ".odp",
                                   ".md", ".markdown", ".mdown", ".mkd", ".txt", ".log",
                                   ".rs", ".c", ".cpp", ".h", ".hpp", ".py", ".js", ".ts",
                                   ".json", ".toml", ".yaml", ".yml", ".sh", ".csv", ".tsv"}};
    ArchiveWasmHost mediaCardsWasm_{[w = waker_] { if (w) w->wake(); },
                                    "dev.stillwater.media-cards",
                                    {".jpg", ".jpeg", ".png", ".gif", ".webp", ".bmp", ".tif", ".tiff",
                                     ".ico", ".heif", ".heic", ".avif", ".qoi",
                                     ".mp3", ".flac", ".ogg", ".oga", ".opus", ".m4a", ".wav",
                                     ".aif", ".aiff", ".ape", ".wv", ".spx", ".mpc",
                                     ".mp4", ".mov", ".m4v", ".mkv", ".webm"}};
    std::string pendingWasmListUri_;       // subfolder requested while worker lists it
    uint64_t nextIdleCheck_ = 0;             // closeIdle every 30 s
    // What to do once an archive is open (opening is a thread; the outcome comes on a wake)
    struct PendingOpen {
        enum What { Browse, Extract } what = Browse;
        std::string inner;                   // Browse: the folder inside it to show ("/2019")
        bool toFolder = true;                // Extract: into a folder named after it
        std::string dest;                    // Extract: there, not beside it ("Extract to…")
    };
    std::map<std::string, PendingOpen> pendingOpens_;
    void browseArchive(const std::string &archive, const std::string &inner = {});
    void extractArchives(const std::vector<std::string> &archives, bool toFolder, const std::string &dest = {});
    void extractFrom(const std::string &archive, const std::string &root, bool toFolder, const std::string &dest = {});
    void adoptArchives();
    void adoptWasmArchives();
    void closeArchive();                     // the one this window shows: back to its folder, unmounted
    void compressPaths(const std::vector<std::string> &paths);
    bool allArchives(const std::vector<std::string> &paths) const;
    bool inArchive() const { return Archives::isArchivePath(currentPath_) || ArchiveWasmHost::isUri(currentPath_); }

    // ── AppImages (app_installer.hpp): installed into ~/Applications as apps ──
    AppInstaller installer_{[w = waker_] { if (w) w->wake(); }};
    std::map<std::string, bool> appImageAsks_;  // inspected AppImage -> opened (true) or Install picked (false)
    void openAppImage(const std::string &path, bool opened);  // opened: double-click / Enter
    void runAppImage(const std::string &path);
    void uninstallAppImage(const std::string &path);
    void adoptInstaller();
    bool isAppImageItem(const std::string &path) const { return AppInstaller::isAppImage(path); }

    // ── Stillwater package images (sw_packages.cpp): .swapp / .swplugin in ~/Applications, ~/Plugins ──
    static bool isSwPackage(const std::string &path);
    static bool isInstalledSwPackage(const std::string &path);  // in its folder
    void openSwPackage(const std::string &path, bool opened);   // opened: double-click / Enter
    void installSwPackage(const std::string &path);
    void uninstallSwPackage(const std::string &path);
    void startSwPackage(const std::string &id);
    // Plugins' entries in this menu (manifest contributes.fileActions, a package's "helper"): those
    // of enabled packages that the person left on, for a selection of regular files all of whose
    // types match. Each runs `stillwater-app <package> <app> --files PATH...`.
    struct FileAction {
        std::string pkg, app, id, title, titleMany, icon;
        std::vector<std::string> types;
        bool multiple = true;
        uint32_t max = 64;
    };
    std::vector<FileAction> fileActions_;
    int64_t fileActionsStamp_ = -2;   // plugins.json's mtime when read
    uint64_t fileActionsAt_ = 0;      // when read (package images are looked at again after 3 s)
    const std::vector<FileAction> &fileActions();
    std::vector<std::string> menuActionPaths();  // the paths the open menu is for
    void runFileAction(size_t index);

    // ── Packages (packages.hpp): .rpm / .deb read, installed and removed like AppImages ──
    Packages packages_{[w = waker_] { if (w) w->wake(); }};
    void openPackage(const std::string &path);   // double-click / Enter: its app when installed, else its page
    std::set<std::string> packageAsks_;          // opened, waiting for its inspection
    // Install / update / uninstall: the command goes to the package's page's terminal (package_page.cpp)
    void packageRun(const std::string &path, bool remove);
    void adoptPackages();
    // A command typed for a package, followed until the terminal is back at its prompt; then the package is
    // read again and what changed is said
    struct PkgRun {
        std::string path;
        bool remove = false, wasInstalled = false, sent = false, waiting = false, done = false;
        std::string wasVersion, outcome;  // outcome: "Installed" / "Updated to 1.2" / "Uninstalled", "" unchanged
    } pkgRun_;

    // ── Programs (programs.hpp): extensionless executables and .run / .bin installers ──
    struct ProgramKnown { int64_t mtime = 0; programs::Kind kind = programs::Kind::None; };
    std::unordered_map<std::string, ProgramKnown> programKinds_;   // read once per version of the file
    programs::Kind programKind(const FileItem &f);
    void runProgram(const std::string &path, programs::Kind kind, bool inTerminal = false);
    // Windows programs (windows_apps.hpp): .exe / .msi through Wine or Proton
    struct WindowsKnown { int64_t mtime = 0; bool is = false; };
    std::unordered_map<std::string, WindowsKnown> windowsKinds_;
    bool windowsProgram(const FileItem &f);
    // runner: "" = the preference (a program inside a prefix keeps its runner), "wine" / "proton" = that one.
    // shared: an installer runs in the shared prefix instead of its own
    void runWindowsProgram(const std::string &path, const std::string &runner = {}, bool shared = false, bool isolated = false);
    void addToLutris(const std::string &path);

    // The Extract dialog: "Extract here" or "Extract to “name/”" ("“*/”" for several)
    struct ExtractDialog {
        bool open = false;
        std::vector<std::string> archives;
        bool toFolder = true;
    } extractDlg_;
    void openExtractDialog(const std::vector<std::string> &archives);
    void confirmExtract();
    void extractDialog();

    // An archive's password, asked when none known opens it (ArchivePasswordDialog.qml)
    struct PasswordDialog {
        bool open = false;
        std::string archive;
        kit::LineEdit edit;
        std::string error;
        bool reveal = false;
    } pwDlg_;
    std::vector<std::string> pwWaiting_;     // other archives that need theirs, asked one after another
    void submitPassword();
    void closePasswordDialog(bool cancelled);
    void passwordDialog();
    bool toggleSelect_ = true;               // prefs (set in Settings > Options): the new click selection
    bool extractToFolder_ = true;            // prefs: the Extract dialog's last pick
    std::string windowsRunner_ = "auto";     // prefs: auto | wine | proton
    // The dialog for an error that needs an answer before anything goes on
    bool errDialogOpen_ = false;
    std::string errTitle_, errMsg_;
    void showErrorDialog(std::string title, std::string msg);
    void errorDialog();
    void startTransfer(std::vector<std::string> paths, std::string dest, bool move);

    // ── Picker mode (picker.hpp): the window as the portal's open / save dialog. The whole
    // browser, with the picker bar in place of the status line: what will be returned (chips,
    // or the name to save as), the type filter, the app's own choices, Cancel and accept ──
    std::optional<picker::Request> pick_;
    int pickFd_ = -1;                        // where the answer goes (service.cpp reads it)
    bool pickDone_ = false;
    int pickFilter_ = -1;                    // into pick_->filters
    std::map<std::string, std::string> pickChoices_;  // choice id -> value
    kit::LineEdit pickName_;
    int pickMenuChoice_ = -1;                // the choice whose options the menu shows (menuTargetItem_ -7)
    void setupPicker();
    bool singlePick() const { return pick_ && (pick_->saving() || !pick_->multiple); }
    bool pickShows(const FileItem &it) const;           // the type filter
    std::vector<std::string> pickChosen() const;         // what accepting returns
    bool pickCanAccept() const;
    void pickAccept();
    void pickActivate(int itemIndex);                    // a double-click or Enter on an item
    void pickUseName(const std::string &path);           // a file clicked while saving: its name
    void pickSetFilter(int index);
    void finishPick(bool accepted, std::vector<std::string> paths = {});
    void pickerBar(float left, float y, float w);

    // Rubber-band / Marquee drag selection
    bool banding_ = false;
    bool bandDragPending_ = false;
    bool bandDragMoved_ = false;
    float bandStartX_ = 0.f, bandStartY_ = 0.f;
    float bandCurrentX_ = 0.f, bandCurrentY_ = 0.f;
    std::unordered_set<std::string> bandBaseSelection_;

    // One row of a menu and one button of an item's page: the same list (menuEntries), for
    // menuTargetItem_, so a page offers exactly what the menu would and the clicks go one way
    struct MenuEntry {
        std::string id, label, icon, shortcut;
        bool destructive = false, separator = false, checked = false;
    };
    std::vector<MenuEntry> menuEntries();
    void addFileActionEntries(std::vector<MenuEntry> &menu, const std::vector<std::string> &paths);  // sw_packages.cpp

    // ── The item page (page.cpp) ──
    // A right click opens the item as a page over the view, like a web page of it: a large preview,
    // what it is, its actions as buttons (the menu's own, menuEntries), the folder's look (colour,
    // symbol), a package's or a program's facts. Swiped sideways (touchpad, horizontal wheel, a drag
    // on the preview, Left / Right) to the next item of the view. Ctrl + right click on a selected
    // item: the page of the whole selection. Held by path, so a reload never moves it to another item.
    struct ItemPage {
        bool open = false;
        bool selection = false;          // the selection's page (no swiping)
        std::string path, shownPath;     // what it shows; shownPath also while closing
        kit::Box from{};                 // the tile it grew from (layout coords), w 0: none
        float scroll = 0.f, maxScroll = 0.f;
        // Swiping: the drag so far (px, + shows the previous item), and the gesture's axis lock
        float swipe = 0.f;
        bool swiping = false;
        int axis = 0;                    // 0 undecided, 1 sideways, 2 up/down
        bool mouseDown = false, mouseMoved = false;
        float mouseStartX = 0.f, mouseStartSwipe = 0.f;
        float width = 1.f;               // the page's width last frame (a swipe's commit distance)
        // Opened on an item of a selection of several: that selection, kept as it is. With
        // selectedOnly (the header's "Selected only", on at first) its neighbours are only those.
        std::set<std::string> pool;
        bool selectedOnly = true;
        // The Open with panel under its actions (the folder view's menu keeps the dialog)
        bool openWith = false, openWithReveal = false;
        // What's read for it off the window's thread: a text file's first lines, a folder's first entries
        struct Peek {
            std::string key;             // path + mtime
            bool ready = false;
            std::vector<std::string> lines;
            struct Entry { std::string name, icon, path; bool isDir = false; };
            std::vector<Entry> entries;
            size_t more = 0;             // entries past those listed
        };
        struct PeekBox { std::mutex mu; Peek peek; };
        std::shared_ptr<PeekBox> peek = std::make_shared<PeekBox>();
        // A folder's survey (folder_survey.hpp): what's in it, largest, recent, clean-up. One box
        // per walk; a new walk cancels the old one's. Until the new one is done it keeps the old
        // one's clean-up groups, so the card doesn't blink out after a trash.
        struct SurveyBox {
            std::mutex mu;
            std::string key;             // path + mtime
            survey::Result res;
            bool have = false;           // res holds something (a partial counts)
            std::atomic<bool> cancel{false};
        };
        std::shared_ptr<SurveyBox> survey;
        // A folder as a code project (folder_project.hpp): its build commands and its git status,
        // read again when the page's terminal goes back to its prompt (a command may have changed it)
        struct ProjectBox {
            std::mutex mu;
            std::string path;
            project::Info info;
            bool have = false;
            bool reading = false;
        };
        std::shared_ptr<ProjectBox> project;
        // A Wine prefix (folder_wine.hpp): its Windows, runner and programs
        struct WineBox {
            std::mutex mu;
            std::string path;
            wineprefix::Info info;
            bool have = false;
        };
        std::shared_ptr<WineBox> wine;
        bool lookOpen = false;           // the folder's Look popover, under its icon
        std::string cleanOpen;           // the clean-up group whose files are listed
        std::set<std::string> cleanSkip; // files unticked there: left out of its Move to trash
        bool tidyByDate = false;         // the tidy-up's plan: a folder per kind, or per month/year
        // A document's page (doc_page.cpp): what's read for it off the window's thread
        struct DocBox {
            std::mutex mu;
            std::string key;             // path, inode, ctime, size: a write anew reads it anew
            std::string path;
            doc::Kind kind = doc::Kind::None;
            doc::Info info;
            bool have = false;
            std::vector<std::string> lines;  // a text file's (the first 20,000)
            bool linesCut = false;
            // The pages: the PDF, or the one LibreOffice made of an Office file
            std::string pdf;
            bool converting = false;
            std::string convertErr;
            int pages = 0;
            float pageW = 612.f, pageH = 792.f;
            std::map<std::pair<int, int>, sk_sp<SkImage>> images;  // (page, width in px)
            std::set<std::pair<int, int>> asked;
            std::deque<std::pair<int, int>> queue;
            bool rendering = false;
            int lastPage = 0;            // the page asked for last: images far from it go first
            // Find in it: each page's words and their boxes, read on the first find
            bool wordsAsked = false, wordsReady = false;
            std::vector<std::vector<doc::Word>> words;
            int gen = 0;                 // 1 once this read is in (the fields take it then)
            std::atomic<bool> cancel{false};
        };
        std::shared_ptr<DocBox> doc;
        // Saving a document's properties: apart from the DocBox, which the save itself replaces
        // (the file changed: it is read anew)
        struct DocSave {
            std::mutex mu;
            std::string path;
            bool saving = false, done = false;
            std::string err, backup;
        };
        std::shared_ptr<DocSave> docSave = std::make_shared<DocSave>();
        // A picture's page: the picture, decoded off the window's thread (at most 4096 px a side)
        struct PicBox {
            std::mutex mu;
            std::string key;
            sk_sp<SkImage> img;
            bool done = false, failed = false;
            std::atomic<bool> cancel{false};
        };
        std::shared_ptr<PicBox> pic;
        // A frame of a video saved as a picture beside it (ffmpeg, off the window's thread)
        struct FrameSave {
            std::mutex mu;
            bool saving = false, done = false;
            std::string err, path;
        };
        std::shared_ptr<FrameSave> frameSave = std::make_shared<FrameSave>();
        // An audio file's page (audio_page.cpp): its cover's picture is `pic` (from the file, else the
        // picture beside it, else the one picked); its loudness, for the seek bar
        struct WaveBox {
            std::mutex mu;
            std::string key;
            std::vector<float> bars;
            bool done = false;
        };
        std::shared_ptr<WaveBox> wave;
        // Saving tags: the file, and the album's other tracks; each one's undo copy
        struct AudioSave {
            std::mutex mu;
            bool saving = false, done = false;
            int at = 0, of = 0;          // which file of how many
            std::string err, info;       // info: the toast's words
            std::vector<std::pair<std::string, std::string>> moves;  // {undo copy, the file}
        };
        std::shared_ptr<AudioSave> audioSave = std::make_shared<AudioSave>();
        // A cover picked with Files' own picker (another process)
        struct CoverPick {
            std::mutex mu;
            bool open = false, done = false;
            std::string path;
        };
        std::shared_ptr<CoverPick> coverPick = std::make_shared<CoverPick>();
        // An archive's page (archive_page.cpp): its listing (with the passwords tried), its checksum
        struct ArchBox {
            std::mutex mu;
            std::string key;             // path + mtime + size + the attempt
            std::string path;
            arch::Info info;
            bool have = false, reading = false;
            bool typed = false;          // read with a password typed on the page
            std::atomic<bool> cancel{false};
        };
        std::shared_ptr<ArchBox> arch;
        int archAttempt = 0;             // a typed password: read again with it
        std::string archTyped;           // that password (wiped once read)
        // A file inside it, peeked (a picture decoded, or text); a comic book's pages
        struct ArchPeek {
            std::mutex mu;
            std::string key;             // archive key + item path
            bool done = false;
            sk_sp<SkImage> img;
            std::string text, err;
            int w = 0, h = 0;
        };
        std::shared_ptr<ArchPeek> archPeek;
        struct ComicBox {
            std::mutex mu;
            std::string key;             // the archive's
            std::map<int, sk_sp<SkImage>> pages;  // page number -> picture (the strip's are small)
            std::set<int> asked;
            std::deque<int> queue;
            bool working = false;
        };
        std::shared_ptr<ComicBox> comic;
        // Test (7z t) and Extract to… (Files' folder picker)
        struct ArchJob {
            std::mutex mu;
            std::string path;
            bool running = false, done = false;
            arch::TestResult test;
            std::string picked;          // Extract to…: the folder, "" none
        };
        std::shared_ptr<ArchJob> archTest = std::make_shared<ArchJob>();
        std::shared_ptr<ArchJob> archPick = std::make_shared<ArchJob>();
        // The document page's own state: the preview's scroll, find, the fields being edited
        struct DocUi {
            std::string path;            // whose these are
            float pvScroll = 0.f, pvMax = 0.f, stripScroll = 0.f, stripMax = 0.f;
            bool mdRaw = false;
            kit::LineEdit find;
            std::string findFor;         // the query the matches are for
            struct Match {
                int row = -1;            // rows: the row, and where in its text
                size_t at = 0, len = 0;
                int page = -1;           // a PDF: the page and its words
                std::vector<int> words;
            };
            std::vector<Match> matches;
            int match = -1;
            bool reveal = false;         // scroll the current match into sight
            bool wordsPending = false;   // a PDF find waits for its words
            kit::LineEdit props[12];     // title, author, subject, keywords; an audio file's twelve tags
            doc::Props propsShown;       // what the file has (the fields start from it)
            std::string propsFrom;       // the read they came from (key + gen): a new one updates them
            int propFocus = 0;
            kit::LineEdit tagIn;
            kit::TextArea note;
            std::string noteShown;
            bool noteLoaded = false;
            kit::Box pvBox{}, bodyBox{}, stripBox{}, noteBox{};
            float headH = 160.f;         // the panel's first card, as last drawn
            // The preview's lines, laid out for a width (text, Markdown, an Office file's text)
            struct Row {
                int style = 0;           // DocRowStyle in doc_page.cpp
                std::string text, mark;  // mark: a list item's bullet or number
                int num = 0;             // a source line's number (0: a wrapped line's rest)
                float y = 0.f, h = 0.f;
            };
            std::vector<Row> rows;
            float rowsH = 0.f;
            std::string rowsKey;
            // A picture (media_page.cpp): zoom 0 is fit, else the original's pixels per screen pixel;
            // the pan is the picture's centre from the stage's, in points
            float zoom = 0.f, panX = 0.f, panY = 0.f;
            float picW = 0.f, picH = 0.f;  // the picture's own size (EXIF-upright), as last drawn
            int turns = 0;               // quarter turns, clockwise (the view only)
            bool panning = false;
            float panFromX = 0.f, panFromY = 0.f, pressX = 0.f, pressY = 0.f;
            uint64_t lastStageClick = 0;
            kit::Box stageBox{}, seekBox{};
            // An audio file: its tags shown, and being edited (props hold them); the cover's change
            bool audioEditing = false;
            media::AudioTags audioShown;
            std::string audioFrom;       // the read they came from
            int coverMode = 0;           // doc::CoverEdit::Mode
            std::string coverPicture;    // Set: the picture
            std::string coverShown;      // the picture `pic` holds (a set one, before it's saved)
            bool albumApply[12] = {};    // which album fields go to the album's other tracks
            bool albumCover = true;
            bool coverMenu = false;
            kit::Box coverBox{}, lyrBox{};
            float lyrScroll = 0.f, lyrMax = 0.f;
            // An archive: the folder shown inside it, the item picked, the list's scroll; a comic's view
            std::string archDir;
            int archSel = -1;
            float archScroll = 0.f, archMax = 0.f;
            kit::Box archListBox{};
            bool archBook = true;        // a comic book: its pages (else the list)
            int archPage = 0;            // the spread's first page
            bool archRemember = true;    // a typed password goes in the keyring
            uint64_t archLastClick = 0;
            int archLastRow = -1;
            // A package: what the left side shows (0 what it brings, 1 its files, 2 its scripts), its scroll
            int pkgView = 0;
            float pkgScroll = 0.f, pkgMax = 0.f;
            // A Windows program: what the left side shows (0 what it is, 1 what it printed), its scroll
            int winView = 0;
            float winScroll = 0.f, winMax = 0.f;
            // A video: where it was left, offered once
            bool resumeGone = false;
            double seekHover = -1.0;
        } docUi;
    } page_;
    bool pageOpen() const { return page_.open; }
    int pageIndex() const;               // into fsModel_.items(), -1 when it's gone
    void openPage(int itemIndex, bool selection);
    void closePage();
    void pageStep(int dir);              // to the neighbour in the view's order (1 next, -1 previous)
    int pageNeighbour(int dir) const;
    void pageSwipeEnd();                 // the finger lifted: on to the neighbour, or back
    kit::Box pageArea() const;
    void itemPage();                     // draws it (paint)
    void pageGrowTransform(float t);     // its open/close scale on the canvas
    void drawPage(const FileItem *f, kit::Box area, float scroll, bool live, bool front);  // live: takes clicks; front: the page's own item (its data is read)
    void requestPeek(const FileItem &f);
    void requestSurvey(const FileItem &f);   // a folder's: started when its key (path + mtime) changed
    void requestProject(const std::string &dir, bool again);  // a folder's project and git status (again: read anew)
    float drawProjectCards(const project::Info &pi, float x, float y, float w, bool live);  // returns the bottom
    void requestWine(const std::string &dir);  // a Wine prefix's card, read once per folder
    float drawWineCard(const std::string &dir, const wineprefix::Info &wi, float x, float y, float w, bool live);  // returns the bottom
    float drawPhotoCard(const survey::Media &m, float x, float y, float w, bool live, bool front);  // returns the bottom
    void openPhoto(size_t k);  // the page's latest photo k in the viewer, with the others
    float drawBigCard(const survey::Big &b, uint64_t total, float x, float y, float w, bool live);  // a size map; returns the bottom
    float drawTidyCard(const survey::Tidy &t, float x, float y, float w, bool live);  // returns the bottom
    void pageTidy(const std::string &dir);  // the tidy-up's plan, carried out (with an Undo)
    // ── A document's page (doc_page.cpp): the document itself on the left, a panel about it on the right ──
    doc::Kind pageDocKind(const FileItem &f) const;  // None: not a document page
    float drawDocPage(const FileItem *f, int idx, kit::Box area, float scroll, bool live, bool front);  // returns its bottom
    void requestDoc(const FileItem &f, doc::Kind kind);
    void docWantPage(int page, int px);
    void docPreview(const FileItem *f, kit::Box pv, bool live, bool front);
    float docPanel(const FileItem *f, int idx, float x, float y, float w, kit::Box area, bool live, bool front);
    float pageSourceCard(const std::string &path, const std::string &fileOrigin, const std::string &referrer,
                         float x, float y, float w, bool live);  // "Where it came from"; its height, 0: none
    std::string pageOriginUrl_;  // the link that card shows (live page)
    // "Owner and permissions" (page_perms.cpp): its height, 0 when not known; canEdit: chips and sudo
    float pagePermsCard(const std::string &path, const Details::Info &info, float x, float y, float w, bool live, bool canEdit);
    bool pagePermsButton(const kit::Event &e);
    std::string pagePermPath_;
    int pagePermPending_ = -1;  // a mode gathered for sudo, -1: none
    uint32_t pagePermMode_ = 0;
    bool pagePermMine_ = false, pagePermDir_ = false;
    void docLayoutRows(float w);
    void docFind();                      // the matches for the find field's text
    void docStepMatch(int dir);
    bool docPageButton(const kit::Event &e, uint32_t b, bool down, int idx);  // true: taken
    bool pageDocKey(uint32_t sym, uint32_t mods);     // a key while one of its fields has the focus
    bool pageDocNavKey(uint32_t sym, uint32_t mods);  // a key on the page (nothing focused)
    bool pageDocWheel(double dx, double dy, int v120y, uint32_t source);
    void docAddTags(const std::string &text);
    void docRemoveTag(size_t k);
    void docCommitNote();
    void docSaveProps();
    // ── A picture's or a video's page (media_page.cpp): the document page with the picture or a player ──
    void mediaPreview(const FileItem *f, const doc::Info &info, bool have, kit::Box pv, bool live, bool front);
    void mediaAboutRows(const FileItem &f, const doc::Info &info, std::vector<std::pair<std::string, std::string>> &bigs,
                        std::vector<std::pair<std::string, std::string>> &facts);
    float mediaCards(const doc::Info &info, float x, float y, float w, bool live);  // Camera, place, tracks, chapters; the bottom
    bool mediaPageButton(const kit::Event &e, uint32_t b, bool down, const FileItem &f);  // true: taken
    bool mediaPageKey(uint32_t sym, uint32_t mods, const FileItem &f);  // the page's keys (nothing focused)
    bool mediaPageWheel(double dy, int v120y);
    void mediaPointer(double x, double y);   // a drag on the picture pans it, on the seek bar seeks
    void mediaZoomTo(float zoom, float atX, float atY);
    float mediaFitZoom() const;           // the zoom "fit" is, for the picture shown
    void mediaSaveFrame();
    // ── An audio file's page (audio_page.cpp): its cover and a player; the panel's Track and album cards ──
    void audioPreview(const FileItem *f, const doc::Info &info, bool have, kit::Box pv, bool live, bool front);
    float audioCards(const FileItem &f, const doc::Info &info, float x, float y, float w, bool live);
    bool audioPageButton(const kit::Event &e, uint32_t b, bool down, const FileItem &f);
    bool audioPageKey(uint32_t sym, uint32_t mods);  // a tag field's keys (focus 8)
    bool audioPageWheel(double dy, int v120y);       // over the lyrics: scrolls them
    void audioEdit(bool on);                         // the Track card's fields, or back to the tags
    void audioSave();
    void audioPickCover();
    void audioPoll();                                // saves and picks that came back
    // An archive's page (archive_page.cpp)
    void archivePreview(const FileItem *f, kit::Box pv, bool live, bool front);
    void archiveAboutRows(const FileItem &f, std::vector<std::pair<std::string, std::string>> &bigs,
                          std::vector<std::pair<std::string, std::string>> &facts);
    float archiveCards(const FileItem &f, float x, float y, float w, bool live);
    bool archivePageButton(const kit::Event &e, uint32_t b, bool down, const FileItem &f);
    bool archivePageKey(uint32_t sym, uint32_t mods);  // the password field (focus 8); Backspace, ← →
    bool archivePageWheel(double dy, int v120y);       // over the list: scrolls it
    void archiveRequest(const FileItem &f);
    void archivePoll();
    // The lead buttons the page's actions start with (Extract, Browse as a folder, Extract to…)
    std::vector<MenuEntry> archiveLead(const FileItem &f);
    // A package's page (package_page.cpp)
    void packagePreview(const FileItem *f, kit::Box pv, bool live, bool front);
    void packageAboutRows(const FileItem &f, std::vector<std::pair<std::string, std::string>> &bigs,
                          std::vector<std::pair<std::string, std::string>> &facts);
    float packageCards(const FileItem &f, float x, float y, float w, bool live);
    bool packagePageButton(const kit::Event &e, uint32_t b, bool down, const FileItem &f);
    bool packagePageWheel(double dy, int v120y);
    void packageTermIdle(const std::string &path);   // the terminal is back at its prompt after a package's command
    // A Windows program's page (win_page.cpp): what it is (wininfo), how it runs (winapps::plan), its Windows
    // (wineprefix), what its last run printed; read on the window's thread, again when the log or prefix changes
    struct WinPage {
        std::string path;
        int64_t mtime = -1, size = -1;
        wininfo::Info info;
        bool planOk = false;
        winapps::Plan plan;
        std::string icon;            // its own icon, a PNG in the cache; "" when it has none
        std::string prefixDir;       // the Windows it runs in (or, with no runner, would)
        bool prefixExists = false;
        wineprefix::Info prefix;
        int64_t prefixStamp = -1;    // system.reg's mtime
        wininfo::LogInfo log;
        int64_t logStamp = -1;
        std::set<std::string> tricks;   // winetricks verbs the prefix has (its winetricks.log)
        int64_t tricksStamp = -1;
        std::chrono::steady_clock::time_point checked{};
    } winPage_;
    // A command typed for a Windows program (Install Wine, a winetricks fix), followed to its prompt
    struct WinRun {
        std::string path, what;
        bool waiting = false, done = false;
    } winRun_;
    const WinPage &winPageFor(const FileItem &f);
    std::string winKindLabel(const FileItem &f);
    std::string winIcon(const FileItem &f);
    void winPreview(const FileItem *f, kit::Box pv, bool live, bool front);
    void winAboutRows(const FileItem &f, std::vector<std::pair<std::string, std::string>> &bigs,
                      std::vector<std::pair<std::string, std::string>> &facts);
    bool winPageButton(const kit::Event &e, const FileItem &f);
    bool winPageWheel(double dy, int v120y);
    bool winPageKey(uint32_t sym, uint32_t mods);
    void winTermIdle(const std::string &path);
    // The page's own player: one mpv, made off the window's thread on the first video page, stopped
    // when the page moves off videos (where it was left is kept), gone with the page
    struct PageVideo {
        std::unique_ptr<stillwater::video::Player> player;
        struct Prep {
            std::mutex mu;
            std::unique_ptr<stillwater::video::Player> made;
            bool done = false;
        };
        std::shared_ptr<Prep> prep;      // set while one is being made
        VideoSurface surface;
        std::string want, loaded;        // the page's video, and the one mpv has
        double resumeAt = 0.0;           // where it was left, for the loaded one
        double lastPos = 0.0, lastDur = 0.0;
        int aid = 0;                     // the audio track picked here (0: mpv's own choice)
        bool muted = false, failed = false, inhibiting = false;
        bool moved = false;              // it played or was moved on this time: only then is where it is kept
        double speed = 1.0;
        std::string why;
    } pageVideo_;
    void pageVideoWant(const std::string &path);  // each frame: the front page's video, or "" for none
    void pageVideoStop(bool destroy);
    // Full screen from a picture's or a video's page: the viewer, through the folder's pictures and
    // videos only; when it goes, the page follows to the one it ended on
    void pageGallery();
    bool galleryFromPage_ = false;
    bool pageFullscreenable() const;      // the page in front is a picture's or a video's
    void pageVideoUpdate();               // the loop: a made player taken in, mpv's events read
    int pageVideoFd() const { return pageVideo_.player ? pageVideo_.player->eventFd() : -1; }
    float drawFolderPage(const FileItem *f, int idx, kit::Box area, float scroll, bool live, bool front);  // returns its bottom
    float drawInspectorPage(const FileItem *f, const InspectorDoc &doc, kit::Box area, float scroll, bool live);  // generic WASM plugin page
    float drawInspectorCards(const InspectorDoc &doc, float colX, float y, float colW, bool live);
    bool handleInspectorAction(const std::string &actionId, const std::string &path);
    float pageActions(const FileItem *f, int idx, bool sel, bool live, bool front, bool viewable, float ix, float iy, float iw,
                      kit::Box area, bool compact = false);  // the item's menu as buttons (and Open with), returns the bottom
    void pageScrollEnd(kit::Box area, float scroll, float y);
    bool folderPageButton(const kit::Event &e, int idx);   // the folder page's own clicks
    void pageOpenInside(const std::string &dir, const std::string &path);  // into dir, on path's page
    void pageResetFolder();              // a new item: the popover, the clean-up's open group and ticks

    // ── The page's terminal (page_terminal.cpp): docked under a folder's page, one shell for the
    // window, following the folder shown while it sits at its prompt with nothing typed ──
    std::shared_ptr<kit::Terminal> term_;   // shared: a clipboard read in flight holds it weakly
    bool termOpen_ = false;              // unfolded (else just its bar)
    bool termTall_ = false;              // the page's whole body
    bool termFocus_ = false;             // the keyboard is its
    bool termUserFolded_ = false;        // folded by hand: a project's page doesn't unfold it again
    bool termWasBusy_ = false;           // a command was running at the last frame
    std::string termDir_;                // the folder it last went to for the page
    kit::Box termGrid_{};                // where its cells were drawn (layout coords)
    bool pageHasTerminal(const FileItem &f) const;   // a real folder's page, or a package's; not a selection's
    static std::string pageTermDirOf(const FileItem &f);  // the folder it works in: the folder, or the package's
    float pageTermHeight(float bodyH) const;          // the dock's height in a body that tall
    void pageTerminal(kit::Box dock, const FileItem &f);  // draws the dock (bar + grid)
    bool pageTermButton(const kit::Event &e, uint32_t b, bool down);  // true: taken
    bool pageTermKey(uint32_t sym, uint32_t mods, const std::string &utf8);
    bool pageTermWheel(double dy, int v120y, uint32_t source);  // true: over it, taken
    void pageTermStart(const std::string &dir);
    void pageTermRun(const std::string &command);    // types it at the prompt and runs it (unfolds)
    void pageSetStyle(const std::string &dir, folder_style::Style st);
    void pageAfterAction(const std::string &id, const std::string &next);  // after a page button's dispatch
    bool pageButton(const kit::Event &e, uint32_t b, bool down);            // the page's own clicks; true: taken
    void toggleFullscreen();
    bool pagePooled() const { return !page_.selection && page_.pool.size() > 1; }
    bool pageFiltered() const { return pagePooled() && page_.selectedOnly; }
    void pageToggleOpenWith();
    float pageOpenWithPanel(float x, float y, float w);  // draws it, returns its bottom
    // A menu action's paths for item path p: the selection with it when p is part of it, except on
    // an item's page (its buttons are that item's)
    std::vector<std::string> menuPathsFor(const std::string &p) const;

    // Context menu & more menu state
    bool contextMenuOpen_ = false;
    float menuBoxX_ = 0, menuBoxY_ = 0, menuBoxW_ = 0, menuBoxH_ = 0;  // last drawn context menu (placed, clamped)
    bool menuBoxValid_ = false;
    // Where a menu opened from a button grows from (the button's edge), valid while menuX_/menuY_
    // are still the position it was set with; else the menu grows from menuX_/menuY_.
    float menuAnchorX_ = 0, menuAnchorY_ = 0, menuAnchorForX_ = -1, menuAnchorForY_ = -1;
    void anchorMenuAt(float x, float y) { menuAnchorX_ = x, menuAnchorY_ = y, menuAnchorForX_ = menuX_, menuAnchorForY_ = menuY_; }
    bool moreMenuOpen_ = false;
    std::string contextMenuPlacePath_;
    std::string contextMenuPlaceId_;
    float menuX_ = 0.f, menuY_ = 0.f;
    int menuTargetItem_ = -1; // -1: background, -2: selection more, -3: sort & show menu, -4: group menu, -5: sidebar place,
                              // -6/-7: the picker's, -8: stacks, -9: add to stack, <= -100: crumb chevron, >= 0: item index
    std::vector<std::string> crumbMenuSubdirs_;
    std::string crumbMenuBasePath_;
    float menuScroll_ = 0.f;
    float menuMaxScroll_ = 0.f;

    // Open with modal dialog state
    bool openWithDialogOpen_ = false;
    std::vector<std::string> openWithTargetPaths_;
    std::string openWithTargetKind_;
    std::string openWithTargetMime_;
    std::vector<AppInfo> openWithApps_;
    int openWithChosenApp_ = 0;
    bool openWithMakeDefault_ = false;
    float openWithScroll_ = 0.f;
    float openWithMaxScroll_ = 0.f;
    uint64_t lastOpenWithAppClick_ = 0;
    int lastOpenWithAppIndex_ = -1;
    void openOpenWith(const std::vector<std::string> &paths);   // the dialog
    void prepareOpenWith(const std::vector<std::string> &paths); // its apps, for the dialog or the page's panel
    void confirmOpenWith();
    void openWithDialog();

    bool dirty_ = true, debug_ = false;
    uint64_t lastPaint_ = 0, lastClick_ = 0, lastAddrClick_ = 0, lastFilterClick_ = 0, lastViewerBarClick_ = 0, nextTheme_ = 0;
    int64_t themeStamp_ = 0;
    int caretFd_ = -1;
    double px_ = 0, py_ = 0;
};
}  // namespace files
