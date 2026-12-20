// stillwater-app: one package's app part (app.wasm, the WIT `standalone` world) in a process of
// its own (docs/plugins.md, "Apps: a plugin in its own process"). Each window the app opens is
// an xdg_toplevel with app id sw.<package id>.<app id>, drawn with the shared drawing library
// (plugins/draw.hpp) exactly as the interface layer draws a plugin's popout.
//
//   lifetime    the process ends when its last window closes, or at app-host.quit; while its media
//               plays it stays (paused with no window: 10 minutes more), and it ends when the
//               package is turned off
//   one only    a second start for the same package hands its app id and args to this one
//               ($XDG_RUNTIME_DIR/stillwater/app-<package id>.sock) and exits
//   grants      plugins.json: refused unless the package is enabled; it gets what its manifest asks
//               AND what was granted
//   storage     plugin-data/<id>, shared with the package's shell part
//   no reentry  open-window and surface.close are recorded during a call and done after it
#pragma once

#include "plugins/draw.hpp"
#include "plugins/package.hpp"
#include "ui/bar_theme.hpp"
#include "folders.hpp"
#include "frame.hpp"
#include "media.hpp"
#include "net.hpp"
#include "resolver.hpp"
#include "video.hpp"
#include "wl.hpp"

#include <deque>
#include <sstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace swapp {

namespace draw = stillwater::plugins::draw;
namespace kit = stillwater::ui::kit;

struct AppWindow {
    std::string id;     // the manifest's window id
    std::string appId;  // the manifest's app id it belongs to
    stillwater::plugins::AppWindowDecl decl;
    std::unique_ptr<Window> wl;
    draw::Surface s;
    kit::Ui ui;
    bool dirty = true;
    bool pressed = false, inside = false;
    double px = 0, py = 0;
    uint32_t pressSerial = 0;
    uint32_t edge = 0;     // the resize edge under the pointer (xdg resize_edge bits), 0 inside
    uint64_t blinkAt = 0;  // a focused field's caret: repaint then
    std::unique_ptr<Frame> frame;  // the manifest's frame (none: the app draws all of it)
    bool framePress = false;       // the press is the frame's (a move): its release isn't the app's
    uint32_t cursor = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;  // frame.set-cursor: over the app's own drawing
};

class App final : public draw::Owner {
public:
    App(Display &d, stillwater::plugins::Package pkg, uint32_t perms);
    ~App() override;

    // Loads app.wasm and runs init. "" on success, else why not.
    std::string load();
    // app.activate(app id, args); opens what it asked for. False if the plugin is dead.
    bool activate(const std::string &appId, const std::vector<std::string> &args);
    // The event loop until the last window goes or the app quits. `listenFd`: the single-instance
    // socket (-1 none). Returns the exit code.
    int run(int listenFd);

    // draw::Owner
    draw::Surface *surface(uint64_t cookie) const override;
    const stillwater::ui::Theme &theme() const override { return theme_; }
    bool blinded() const override { return !pkg_.system; }  // a third party: the reference palette (draw.hpp)
    float windowRadius() const override { return 12; }
    float scale() const override;
    stillwater::ui::Gpu *gpu() const override { return &d_.gpu(); }
    uint64_t nowMs() const override;
    swr_status call(const char *what, const std::function<swr_status()> &f) override;
    void log(int severity, const std::string &line) override;
    void frameWanted(draw::Surface &s) override;
    void closeWanted(draw::Surface &s) override;
    void moveWanted(draw::Surface &s) override;
    void keyboardChanged(draw::Surface &s) override;
    bool startTextDrag(draw::Surface &s, const std::string &text, const kit::Box &box, float hotX, float hotY) override;
    void copyText(const std::string &text) override;
    std::string pasteText() override;
    size_t maxImages() const override { return 4096; }  // an editor's tiles
    bool decodesLater() const override { return true; }  // its loop drains the decoder (imagesDecoded)

    // What the host callbacks reach (app.cpp's table).
    struct Timer {
        uint64_t due = 0;
        uint32_t interval = 0;
        bool repeat = false;
    };
    std::map<uint32_t, Timer> timers;
    uint32_t nextTimer = 1;
    std::unique_ptr<stillwater::plugins::SettingsStore> settings;
    std::vector<std::string> pendingOpen;  // open-window during a call
    bool quitAsked = false;
    std::string currentApp;  // the app the last activate was for (whose windows open-window finds first)
    std::unique_ptr<Folders> folders;  // files (docs/plugins.md "Access")
    std::string folderRequest;          // files.request during a call: the picker opens after it
    std::unique_ptr<FolderPicker::FileMode> fileRequest;
    uint64_t lastInputMs = 0;  // the person's last press or key in an app window (the clipboard's read gate)
    // clipboard.wit: SWR_CLIP_READ (0 none, 1 text, 2 PNG, 3 files ids with '\n' after each), WRITE_*.
    int32_t clipboardCall(uint32_t op, swr_bytes data, swr_out *out, swr_out *err);  // files.pick during a call: the file picker after it
    std::unique_ptr<Net> net;           // http, with the net permission (docs/plugins.md "Access")
    std::unique_ptr<Resolver> resolver; // web-resolver, with the net permission (resolver.hpp)
    std::unique_ptr<Media> media;       // playback, with the media permission (media.hpp)
    std::unique_ptr<Video> video;       // system video player (video.hpp)
    void useWasm(std::string path) { wasm_ = std::move(path); }
    const stillwater::plugins::Manifest &manifest() const { return pkg_.manifest; }
    // frame.wit (swr_host.frame): -1 when the window has no frame.
    int32_t frameCall(const swr_frame_call &c, swr_out *out);
    // stacks.wit (stacks.cpp): SWR_STACK_PUBLISH, WITHDRAW, ANSWER.
    int32_t stacksCall(uint32_t op, swr_bytes data, swr_out *err);
    // Where the answers of the next activate's offer (--offer) go: the connection of the process
    // that handed it over, or this process's stdout at its first start (main.cpp). Taken by it.
    int offerReplyFd = -1;

private:
    AppWindow *find(Window *w) const;
    AppWindow *find(const std::string &id) const;
    AppWindow *of(const draw::Surface &s) const;
    void afterCall();                   // pending opens and closes
    void openWindow(const std::string &id);
    void closeWindow(AppWindow *w);     // drop its object, destroy it
    void requestClose(AppWindow *w);    // the compositor's close or Escape: ask the plugin
    void paint(AppWindow &w);
    void syncTextInput(AppWindow &w);
    void pointerEvent(AppWindow &w, uint32_t kind, float x, float y, float dy = 0, float dx = 0);
    void accept(int listenFd);
    void tick();                        // timers, theme and settings files
    void wireInput();
    void openPicker(const std::string &folder);
    void openFilePicker(FolderPicker::FileMode mode);
    void filesPicked(const std::string &paths);  // to the app's front window: control "files.picked"
    std::vector<std::string> openedArgs(const std::vector<std::string> &args);  // --files PATH... -> opened ids
    // stacks.cpp: the published stacks and the offers waiting for the app's answers.
    struct StackPub {
        std::string id, title;
        std::vector<std::string> accepts;
        std::vector<std::pair<std::string, std::string>> items;  // path in "app", name
    };
    struct Offer {
        int fd = -1;                       // the answers go here (-1: nowhere)
        std::vector<std::string> ids;      // per path given: its opened id ("" couldn't be opened)
        std::vector<bool> answered;
        std::vector<std::string> answers;  // "1\t<reason>" or "0\t<reason>"
        uint64_t deadline = 0;
    };
    std::vector<StackPub> stacks_;
    bool stacksRead_ = false;
    std::vector<Offer> offers_;
    std::string stacksFile() const;
    void readStacks();
    void writeStacks();
    std::vector<std::string> offerArgs(const std::vector<std::string> &raw);  // --offer: opened ids, the offer kept
    void offersDue(uint64_t now, bool all = false);                          // answered or overdue: reply
    uint64_t nextOfferDue() const;
    void pickerAnswered();             // the picker's answer: grant, tell the app, close it
    void folderChanged(const std::string &folder, bool granted);
    void netFinished();
    void imagesDecoded();                 // requests ended: tell the app (setting-changed "http:<id>")
    void mediaEvents();
    void videoEvents();
    void resolverEvents();                 // "media:status", "media:queue", "media:scan", "media:cover"
    bool keepForMedia(uint64_t now);    // no window, but the media plays (or paused a short while)
    void frameAct(AppWindow *w, Frame::Act act);  // a click on the frame's chrome
    Frame::Look frameLook(const AppWindow &w) const;
    uint32_t resizeEdge(const AppWindow &w, double x, double y) const;
    static uint32_t resizeCursor(uint32_t edge);
    // A CSS cursor name as a cursor-shape-v1 shape (0: unknown).
    static uint32_t cursorShape(const std::string &name);
    static bool overApp(AppWindow &w);

    Display &d_;
    stillwater::plugins::Package pkg_;
    std::string wasm_;  // the code as checked (main.cpp), instead of the package folder's; "" that one
    uint32_t perms_ = 0;
    swr_host table_{};
    stillwater::ui::Theme theme_;
    int64_t themeStamp_ = -1;
    uint64_t nextFileCheck_ = 0;
    std::vector<std::unique_ptr<AppWindow>> windows_;
    std::vector<AppWindow *> pendingClose_;
    std::unique_ptr<FolderPicker> picker_;
    bool pickerDone_ = false;
    std::string pickerPath_;
    bool inCall_ = false;
    bool dead_ = false;
    std::string deadWhy_;
    int exitCode_ = 0;
    int64_t enabledStamp_ = -2;
    int64_t langConfigStamp_ = -2;
    std::string uiLocale_ = "default";
    uint64_t mediaIdleUntil_ = 0;  // with no window and paused: ends then
};

}  // namespace swapp
