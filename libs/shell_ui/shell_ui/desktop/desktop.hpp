// The desktop, drawn by the plugin with Skia in place of the shell's DesktopWindow.qml /
// DesktopArea.qml: one canvas over the free area (left of the sidebar's strip, under the top
// bar), above the core's wallpaper and under every window.
//
//   grid    one grid of 96 x 104 cells, centred, holds everything: a desktop-folder icon takes
//           a cell, the shelf card as many as it was resized to. Nothing overlaps: a move or
//           resize lands only if its cells are free and on screen, else it snaps back; while
//           dragging, the grid and the target cells are drawn.
//   icons   services/desktop_files.hpp's list (home, trash, then ~/Desktop): a click selects, a
//           double click opens, a drag moves it to another cell.
//   shelf   the one widget: the desktop shelf (the shell's desktop_shelf.json), a list read
//           down then across in as many columns as the card's width allows but no more than it
//           takes to fit every row; past that it scrolls. A row's ✕ unpins it, a double click
//           opens it, a drag hands the file to wherever it lands; files dropped on the card are
//           pinned. Hovering shows the card's chrome: move (top left), remove (top right) and
//           resize (bottom right). Removed, it comes back from the desktop menu.
//   menu    a right click on empty desktop: Add Shelf (when removed), Open Desktop folder,
//           Reset layout.
//   drops   files dropped on the desktop (not on the card) go into the desktop folder.
//
// Positions persist in the plugin's desktop_layout.json ($XDG_CONFIG_HOME/myshell) as the QML's
// did in the shell's settings: { "<key>": {x, y, w, h} } in cells, "f:<path>" for icons and
// "w:shelf" for the card (on the desktop iff it has a key). The first run takes the QML's
// layout from the shell's settings (DesktopLayout/layout). Icons without a saved spot take
// the first free cell, filling columns top to bottom from the left, and that spot is saved.
//
// The wallpaper is the core's (Host::wallpaperSet): the card's glass blurs it as the core's
// desktop picture. Pointer only (the desktop never takes the keyboard).
#pragma once

#include "stillwater/desktop_widget.hpp"
#include "stillwater/plugin.hpp"
#include "services/desktop_files.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/dnd.hpp"
#include "ui/kit/ui.hpp"
#include "ui/style.hpp"
#include "ui/thumbnail.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkRRect.h"
#include "include/core/SkRect.h"
#include "include/core/SkRefCnt.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace stillwater::ui {

class Gpu;

struct DesktopConfig {
    Theme theme;
    double scale = 1.0;
    float z = 0.01f;            // above the wallpaper's desktop, under every window
    bool camera = false;        // the plugin's overview: zoomed with the desktop (MS_SPACE_CAMERA)
    struct Area {
        float x = 0, y = 0, w = 0, h = 0;
        bool operator==(const Area &) const = default;
    } area;                     // the free area on the screen (logical px)
    float windowRadius = 18.f;
    bool showIcons = true, showWidgets = true;  // Settings > Desktop (DesktopDisplay/)
    float widgetOpacity = 1.f;  // the card's background alpha (its content stays opaque)
    bool visible = true;        // false: another account is on screen
    bool operator==(const DesktopConfig &) const = default;
};

// What it asks the glue to do.
struct DesktopAction {
    std::string verb;  // open | reveal | folder | shelf-add | shelf-remove | drop
    svc::DesktopEntry entry;         // open: what to open (a shelf row comes as a "file" or "dir")
    std::vector<std::string> paths;  // shelf-add, drop: the files; shelf-remove, reveal: [path]
    bool copy = false;               // drop: copy even on the same filesystem (a shelf entry)
};

class Desktop final : public DropTarget, public DragSource {
public:
    Desktop(const Host &host, Gpu &gpu, std::string layoutPath, std::string legacyLayout);
    ~Desktop() override;

    void setDnd(Dnd *dnd);
    void setHandler(std::function<void(const DesktopAction &)> h) { handler_ = std::move(h); }
    void setWidgetPlugins(std::vector<desktop::DesktopWidgetPlugin *> plugins);
    void tickWidgets(uint64_t nowMs);
    bool widgetsTick() const;  // one of them shown asks for it
    void update(const DesktopConfig &cfg);
    void setFiles(const svc::DesktopSnapshot &snap);

    ms_handle canvas() const { return canvas_; }
    ms_handle menuCanvas() const { return menuCanvas_; }
    ms_handle pickerCanvas() const { return pickerCanvas_; }
    // The pointer moved; `mine`: the core hit-tests the desktop there (nothing above it).
    void pointer(double x, double y, bool mine);
    // True when the press or release is the desktop's.
    bool button(uint32_t button, bool pressed, bool mine);
    bool axis(double dy, int32_t v120y, uint32_t source, bool mine);
    // The pointer grab of a drag ended elsewhere (true: it was ours).
    bool grabEnd();
    void paint(const ms_canvas_target &t);
    void paintMenu(const ms_canvas_target &t);
    void paintPicker(const ms_canvas_target &t);
    void openPicker(float lx, float ly, int cx, int cy);
    void dismissModal();
    // For `msg plugin desktop`.
    std::string describe() const;
    void resetLayout();

    uint32_t dndOver(double x, double y, const std::vector<std::string_view> &mimes, uint32_t actions, bool own, uint32_t &mime) override;
    void dndLeave() override;
    void dndDrop(double x, double y, std::string_view mime, std::string_view data, uint32_t action, bool own) override;
    void dndEnd(bool dropped, uint32_t action) override;

private:
    struct Cell {
        int x = 0, y = 0, w = 1, h = 1;
        bool operator==(const Cell &) const = default;
    };
    struct Preview {
        std::string key;
        Cell cell;
        bool ok = false;
    };
    // A press being followed: an icon, a shelf row, the card's grips.
    struct Press {
        std::string id;          // the region
        float x = 0, y = 0;      // where it went down (canvas px)
        bool moved = false;
        bool opened = false;     // a double click's second press: opened, never drags
    };

    void act(DesktopAction a);
    void openItem(const std::string &id);
    void place();
    void persist();
    void loadLayout(const std::string &legacy);
    void saveLayout();
    bool fits(const std::string &key, const Cell &c) const;
    Cell iconTarget(const std::string &key) const;
    Cell cardTarget() const;
    Cell widgetTarget(const std::string &key, int minW, int minH) const;
    void commit(const std::string &key, const Cell &c);
    void addShelf(int cx, int cy);
    void addWidget(const std::string &key, int defW, int defH, int minW, int minH, int cx, int cy);
    void damage(bool hard = false);
    void syncNode();
    void startShelfDrag(int index);
    bool overCard(float x, float y) const;
    kit::Box cellBox(const Cell &c) const;
    kit::Box cardBox() const;
    kit::Box widgetBox(const std::string &key, int minW, int minH) const;
    desktop::DesktopWidgetPlugin *findPlugin(const std::string &key) const;
    sk_sp<SkImage> image(const std::string &file);

    void onEvent(const kit::Event &e);
    void onMenuEvent(const kit::Event &e);
    void onPickerEvent(const kit::Event &e);
    struct MenuItem {
        std::string id, icon, label;
    };
    struct WidgetOption {
        std::string key, id, title, subtitle, icon;
        int defW = 3, defH = 2, minW = 2, minH = 2;
    };
    std::vector<MenuItem> menuItems() const;
    std::vector<WidgetOption> widgetOptions() const;
    void openMenu(float lx, float ly);
    void closeMenu();
    void destroyMenu();
    void closePicker(bool immediate = false);
    void destroyPicker();
    kit::Box pickerCardBox(float *listH = nullptr) const;
    void draw();
    void drawIcons();
    void drawCard();
    void drawPluginWidget(desktop::DesktopWidgetPlugin &plugin, const std::string &key);
    void drawWidgetChrome(const std::string &prefix, const kit::Box &card, bool chrome);
    void drawMenu(float corner, float tint);
    void menuGlass(const Style::Glass *g, const SkRRect &shown, float alpha);
    void drawPicker();
    void drawImage(const std::string &file, kit::Box b, float opacity = 1.f, bool shadow = false);

    const Host &host_;
    Gpu &gpu_;
    Dnd *dnd_ = nullptr;
    std::function<void(const DesktopAction &)> handler_;
    std::vector<desktop::DesktopWidgetPlugin *> widgetPlugins_;
    std::string layoutPath_;
    DesktopConfig cfg_;
    bool configured_ = false;
    kit::Ui ui_;
    ms_handle canvas_ = 0;
    uint32_t material_ = MS_MATERIAL_NONE;
    std::vector<kit::Box> shapesShown_;  // the widget cards' glass shapes last sent

    // The grid (from the area).
    int cols_ = 1, rows_ = 1;
    float originX_ = 0, originY_ = 0;

    // What is there.
    svc::DesktopSnapshot files_;
    bool haveFiles_ = false;
    std::map<std::string, Cell> saved_;
    std::map<std::string, std::optional<Cell>> placed_;

    // Interaction.
    std::string selected_;           // the selected icon's path
    std::optional<Press> press_;
    bool held_ = false, grabbed_ = false;
    float dx_ = 0, dy_ = 0;          // the moved icon's or card's offset (move grip), px
    float sizeDx_ = 0, sizeDy_ = 0;  // the resize grip's
    std::optional<Preview> preview_;
    std::string lastClickId_;
    uint64_t lastClickAt_ = 0;
    float lastClickX_ = 0, lastClickY_ = 0;
    float scroll_ = 0, contentH_ = 0, viewH_ = 0;
    double px_ = -1e4, py_ = -1e4;   // the pointer (screen px)

    // The menu popup.
    bool menuOpen_ = false;
    bool menuClosing_ = false;
    float menuX_ = 0, menuY_ = 0;
    float menuW_ = 0, menuH_ = 0;
    float menuOriginX_ = 0, menuOriginY_ = 0;
    int menuCellX_ = 0, menuCellY_ = 0;
    ms_handle menuCanvas_ = 0;
    bool menuGlass_ = false;
    kit::Ui menuUi_;

    // The desktop-level modal widget picker.
    bool pickerOpen_ = false;
    bool pickerClosing_ = false;
    float pickerOriginX_ = 0, pickerOriginY_ = 0;
    int pickerCellX_ = 0, pickerCellY_ = 0;
    float pickerScroll_ = 0, pickerContentH_ = 0, pickerViewH_ = 0;
    ms_handle pickerCanvas_ = 0;
    kit::Ui pickerUi_;

    // Drag and drop.
    bool dropShelf_ = false, dropDesktop_ = false, dropFromShelf_ = false;
    bool draggingShelf_ = false;

    // Hover background blur nodes (MS_NODE_RECT with MS_MATERIAL_DESKTOP) for desktop icons.
    std::map<std::string, ms_handle> hoverNodes_;

    // MIME icons rasterized by the core (a few a frame; kept for home/trash/launchers).
    std::map<std::string, sk_sp<SkImage>> images_;
    int imageBudget_ = 0;
    // Thumbnails and storyboards (images, videos, PDFs) via freedesktop cache.
    ThumbnailCache thumbs_;
    // Storyboard hover cycling state for desktop icons.
    std::string storyIconPath_;   // the icon currently being hovered (or "")
    int         storyFrame_   = 0;
    uint64_t    storyTick_    = 0;
    SkIRect     storyFrameRect_ = SkIRect::MakeEmpty();
    sk_sp<SkImage> storySprite_;
};

}  // namespace stillwater::ui
