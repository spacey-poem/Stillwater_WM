// The multiwidget popout drawn by the plugin with Skia: shell/UI/AppWidgetsPopout.qml
// with full visual and functional parity.
//
// Per-app widgets:
//   clipboard  clipboardHistory — copied text, images & files; click to copy again, drop to copy,
//              drag one out to drop it in an app
//   shelf      desktopShelf — files pinned to the desktop; thumbnails, filetype badges, comments
//   files      appFiles — downloads, documents, pictures, screenshots and recordings of this app
//
// Spawned right next to its button with the detached hero transition (hero::Sheet),
// draggable like a window by its header, and closes like a window (zooming out and fading).
#pragma once

#include "shell_ui/base/popout_frame.hpp"
#include "stillwater/plugin.hpp"
#include "services/clipboard_history.hpp"
#include "services/desktop_files.hpp"
#include "shell_ui/base/app_icons.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/dnd.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/text_area.hpp"
#include "ui/kit/ui.hpp"
#include "ui/thumbnail.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkPicture.h"
#include "include/core/SkRefCnt.h"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace stillwater::ui {

class Gpu;

struct WidgetsConfig : PopoutFrame {
    bool operator==(const WidgetsConfig &) const = default;
};

struct FileItem {
    std::string path;
    std::string name;
    std::string icon;        // mime/file icon key or path
    std::string source;      // "Screenshot", "Recording", "Downloads", "Documents", "Pictures", or app name
    std::string comment;     // user.xdg.comment xattr
    std::string mime;
    int64_t modified = 0;    // ms since epoch
    int64_t mtimeSec = 0;
    int64_t size = 0;
    bool isImage = false;    // thumbable
    bool exists = true;
    bool onShelf = false;
};

// The clipboard history's entry (services/clipboard_history.hpp: the store the plugin records into).
using ClipEntry = svc::clip::Entry;

class WidgetsPopout final : public DropTarget, public DragSource {
public:
    using IconPath = std::function<std::string(const std::string &)>;
    using ActionHandler = std::function<void(const std::string &verb, const std::string &arg1, const std::string &arg2)>;
    using AppResolver = std::function<void(const std::string &appId, std::string &name, std::string &icon)>;

    WidgetsPopout(const Host &host, Gpu &gpu, IconPath iconPath);
    ~WidgetsPopout() override;

    void setDnd(Dnd *dnd) { dnd_ = dnd; }
    uint32_t dndOver(double x, double y, const std::vector<std::string_view> &mimes, uint32_t actions, bool own, uint32_t &mime) override;
    void dndLeave() override;
    void dndDrop(double x, double y, std::string_view mime, std::string_view data, uint32_t action, bool own) override;
    void dndEnd(bool dropped, uint32_t action) override;

    void setHandler(ActionHandler h) { handler_ = std::move(h); }
    void setAppResolver(AppResolver r) { appResolver_ = std::move(r); }

    bool isOpen() const { return open_; }
    void open(const hero::Launch &l);
    void close();
    void toggle(const hero::Launch &l) { open_ ? close() : open(l); }
    void request(const hero::Launch &l, const std::string &tab);

    void update(const WidgetsConfig &cfg);
    void setGlass(uint32_t material);
    ms_rect box() const;

    void setApp(const std::string &appId, const std::string &appName, const std::string &iconName);
    void setShelfEntries(const std::vector<svc::ShelfEntry> &shelf);
    void onClipboardOwner();

    bool contains(double x, double y) const;
    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    bool axis(double dy, int32_t v120y, uint32_t source);
    bool key(uint32_t sym, uint32_t mods);
    void keyUp(uint32_t sym);
    bool grabEnd();
    bool timer(ms_handle t);
    bool settled(ms_handle node);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }

    // Poured out of its button and back in by the bar in force (set by the interface layer: ext::Host::pour).
    // False: its own way (the hero sheet). Opening, it stays hidden until landed().
    std::function<bool(bool opening)> pours;
    sk_sp<SkPicture> picture();  // what it shows now, its box's size
    sk_sp<SkPicture> lastPicture() const { return last_; }
    void landed();
    const hero::Launch &launch() const { return launch_; }
    uint32_t glass() const { return material_; }
    float radius() const { return cfg_.radius; }
    float z() const { return cfg_.z; }

private:
    void spawn(const hero::Launch &l);
    void destroyNode();
    void damageAll();
    void moveTo(float x, float y);
    void syncLiveFiles();

    void loadWidgetsConfig();
    void saveWidgetsConfig();
    std::vector<std::string> widgetsForApp(const std::string &appId) const;
    void addWidget(const std::string &widgetId);
    void removeWidget(const std::string &widgetId);
    void selectTab(const std::string &tabId);

    void loadClipboard();
    void saveClipboard();
    int insertClip(ClipEntry entry);
    void copyClip(const ClipEntry &c);
    std::vector<Host::DndItem> clipItems(const ClipEntry &c) const;
    void loadRemoteClipboard();
    void loadShelfFromDisk();
    void loadFiles();

    std::string appNameFor(const std::string &appId) const;
    std::string appIconFor(const std::string &appId) const;
    sk_sp<SkImage> mimeIconImage(const std::string &nameOrPath);
    sk_sp<SkImage> clipImage(const std::string &path);

    void onEvent(const kit::Event &e);
    void draw();
    float drawClipboard(kit::Box view, float &scrollY);
    float drawShelf(kit::Box view, float &scrollY);
    float drawFiles(kit::Box view, float &scrollY);
    float drawFileRows(const std::vector<FileItem> &items, const std::string &prefix,
                       kit::Box view, float startY, bool onShelf);

    void openContextMenu(const FileItem &item, float x, float y);
    void closeContextMenu();
    void openCommentEditor(const FileItem &item);
    void closeCommentEditor();
    void saveComment(const std::string &text);

    const Host &host_;
    Gpu &gpu_;
    AppIcons icons_;
    ThumbnailCache thumbs_;
    Dnd *dnd_ = nullptr;
    ActionHandler handler_;
    AppResolver appResolver_;
    hero::Sheet heroSheet_;
    hero::Launch launch_;      // the button it last opened out of
    sk_sp<SkPicture> last_;    // picture()'s latest
    bool poured_ = false;      // coming out by the bar's pour: hidden until landed()

    WidgetsConfig cfg_;
    uint32_t material_ = 0;
    ms_handle canvas_ = 0;
    ms_handle closeTimer_ = 0;
    ms_handle blinkTimer_ = 0;
    ms_handle refreshTimer_ = 0;
    uint64_t closeAt_ = 0;

    float x_ = 0, y_ = 0;
    bool open_ = false;
    bool closing_ = false;
    bool placed_ = false;
    // Beside the islands (up out of water): the card's colour is its own, painted always, never the
    // sheet's box (which goes at rest), so its look doesn't change when the sheet lets it go.
    bool ownFill_ = false;
    bool focused_ = false;
    bool moving_ = false;
    bool grabbed_ = false;
    float grabX_ = 0, grabY_ = 0;
    double px_ = 0, py_ = 0;

    // Focused app
    std::string appId_;
    std::string appName_ = "Desktop";
    std::string appIcon_ = "user-desktop";

    // Widgets per app
    std::map<std::string, std::vector<std::string>> appWidgets_;
    std::map<std::string, std::string> lastTab_;
    std::string currentWidget_;
    bool addMenuOpen_ = false;

    // Clipboard state
    bool clipAll_ = true;
    bool clipRemote_ = false;
    std::string activeClipHash_;
    std::vector<ClipEntry> clips_;
    std::vector<ClipEntry> remoteClips_;
    float clipScroll_ = 0;
    float clipContentH_ = 0;

    // Shelf & Files state
    std::vector<svc::ShelfEntry> shelf_;
    float shelfScroll_ = 0;
    float shelfContentH_ = 0;

    std::vector<FileItem> files_;
    float filesScroll_ = 0;
    float filesContentH_ = 0;

    // Disk mtime tracking for live updates
    int64_t clipStamp_ = -1;
    int64_t remoteClipStamp_ = -1;
    int64_t widgetsStamp_ = -1;
    int64_t shelfStamp_ = -1;

    // Image/icon caches
    std::map<std::string, sk_sp<SkImage>> mimeIcons_;
    std::map<std::string, sk_sp<SkImage>> clipImages_;
    int mimeBudget_ = 8;

    // Row click / drag tracking
    struct RowPress {
        bool active = false;
        bool isShelf = false;
        size_t index = 0;
        std::optional<ClipEntry> clip;  // a clipboard row: the entry as it was pressed
        double startX = 0, startY = 0;
        kit::Box box{};
        bool dragging = false;
    } rowPress_;
    bool clipDrag_ = false;  // one of the clipboard's rows is being dragged
    std::string lastClickKey_;
    uint64_t lastClickMs_ = 0;
    std::vector<std::pair<std::string, kit::Box>> rowBoxes_;

    // Tab drag-hover auto-switch
    struct TabRect {
        std::string id;
        kit::Box box;
    };
    std::vector<TabRect> tabRects_;
    std::string dragHoverTab_;
    uint64_t dragHoverSince_ = 0;

    // Overlays
    bool menuOpen_ = false;
    float menuX_ = 0, menuY_ = 0;
    FileItem menuItem_;

    bool commentEditorOpen_ = false;
    FileItem commentItem_;
    kit::TextArea commentEdit_;
    kit::Box commentEditBox_;
    bool commentDrag_ = false;
    std::string commentError_;

    bool dropHover_ = false;

    kit::Ui ui_;
};

}  // namespace stillwater::ui
