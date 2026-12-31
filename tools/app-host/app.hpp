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
//   background  "background" in the manifest: started by the interface layer with no window, kept running
//               or ended by quit (2 minutes at most); it shows nothing by itself (mayShow)
//   no reentry  open-window and surface.close are recorded during a call and done after it
#pragma once

#include "plugins/draw.hpp"
#include "ui/kit/touch_hand.hpp"
#include "plugins/feeds.hpp"
#include "plugins/package.hpp"
#include "ui/bar_theme.hpp"
#include "endpoint_card.hpp"
#include "folders.hpp"
#include "sockets.hpp"
#include "frame.hpp"
#include "media.hpp"
#include "montage.hpp"
#include "player.hpp"
#include "net.hpp"
#include "outside.hpp"
#include "reach.hpp"
#include "resolver.hpp"
#include "video.hpp"
#include "wl.hpp"

#include <csignal>
#include <deque>
#include <sstream>
#include <map>
#include <memory>
#include <set>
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
    uint64_t repaintAt = 0;  // not at the next frame but then: a caret, slow animations (Ui::wakeIn), frames that change nothing
    std::unique_ptr<Frame> frame;  // the manifest's frame (none: the app draws all of it)
    bool framePress = false;       // the press is the frame's (a move): its release isn't the app's
    kit::TouchHand touchHand;
    bool touchDragging = false;
    std::unique_ptr<Reach> reach;  // Tab and the accessibility bus
    std::string title;
    std::string scope;             // the app's dialog or menu in the last frame (draw::Surface::scope)
    uint32_t cursor = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;  // frame.set-cursor: over the app's own drawing
};

class App final : public draw::Owner {
public:
    App(Display &d, stillwater::plugins::Package pkg, uint32_t perms, Outside &outside);
    Outside &outside() { return outside_; }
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
    std::unique_ptr<Sockets> sockets;   // connections of the app's own protocol, with the sockets permission
    bool asksEndpoint() const { return card_ || !sockets->request.empty(); }
    std::unique_ptr<Resolver> resolver; // web-resolver, with the net permission (resolver.hpp)
    std::unique_ptr<Media> media;       // playback, with the media permission (media.hpp)
    std::unique_ptr<Video> video;       // system video player (video.hpp)
    std::unique_ptr<montage::Montage> montage;  // editing, with the media permission (montage.hpp)
    std::unique_ptr<SystemPlayer> player;       // this is the system's video player (player.hpp)
    void useWasm(std::string path) { wasm_ = std::move(path); }
    const stillwater::plugins::Manifest &manifest() const { return pkg_.manifest; }
    // frame.wit (swr_host.frame): -1 when the window has no frame.
    int32_t frameCall(const swr_frame_call &c, swr_out *out);
    int32_t feedsCall(uint32_t op, swr_bytes in);  // feeds.wit
    void quitFromApp();                            // app-host.quit
    // Windows, pickers, links, launches, the clipboard: false in a background run with no window open and
    // no start by the person in the last 30 s.
    bool mayShow() const;
    static inline volatile std::sig_atomic_t leaveAsked = 0;  // SIGUSR1 (main.cpp --service)
    // stacks.wit (stacks.cpp): SWR_STACK_PUBLISH, WITHDRAW, ANSWER, PUBLISH_LIBRARY.
    int32_t stacksCall(uint32_t op, swr_bytes data, swr_out *err);
    int32_t kvStorageKey(uint8_t *out);
    // Where the answers of the next activate's offer (--offer) go: the connection of the process
    // that handed it over. Taken by it.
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
    void reachWindow(AppWindow &w);
    // `made`: by the keyboard or a screen reader, not the mouse.
    void button(AppWindow *w, uint32_t button, bool down, uint32_t serial, bool made);
    void key(AppWindow *w, uint32_t sym, uint32_t mods, const std::string &utf8, bool again);
    bool reaching() const;              // no window may go now (Reach::acting)
    void openPicker(const std::string &folder);
    void openFilePicker(FolderPicker::FileMode mode);
    void filesPicked(const std::string &paths);  // to the app's front window: control "files.picked"
    std::vector<std::string> openedArgs(const std::vector<std::string> &args);  // --files PATH... -> opened ids
    // stacks.cpp: the published stacks and the offers waiting for the app's answers.
    struct SourcePub {
        std::string key, folder, path, name;  // key "": a plain publish's
        bool editable = false;
    };
    struct StackPub {
        std::string id, title;
        std::vector<std::string> accepts;
        std::vector<SourcePub> items;
        bool withdrawn = false;  // by the app, with something of it still out
    };
    // An item edited in another app (--stack edit).
    struct Edit {
        std::string stack, copy, stamp;  // stamp: the copy as handed out
        SourcePub item;
        uint64_t since = 0, deadline = 0;
        std::string asked;               // the opened id the app has to answer
        int fd = -1;                     // whoever waits for that
        std::string why;                 // the app's last refusal
    };
    struct Offer {
        int fd = -1;                       // the answers go here (-1: nowhere)
        std::vector<std::string> ids;      // per path given: its opened id ("" couldn't be opened)
        std::vector<bool> answered;
        std::vector<std::string> answers;  // "1\t<reason>" or "0\t<reason>"
        uint64_t deadline = 0;
    };
    std::vector<StackPub> stacks_;
    std::vector<Edit> edits_;
    std::vector<std::pair<std::string, std::string>> stackSay_;  // setting-changed keys and texts to tell
    std::vector<Offer> offers_;
    std::string stacksFile() const;
    void clearStacks();
    static void dropCopy(const Edit &e);
    Edit *editOf(const std::string &stack, const std::string &key);
    static void replyEdit(Edit &e, const std::string &line);
    void endEdit(size_t i, const std::string &said);
    void stackAsked(const std::vector<std::string> &args, int fd);
    void stackEvents();
    void writeStacks();
    std::vector<std::string> offerArgs(const std::vector<std::string> &raw);  // --offer: opened ids, the offer kept
    void offersDue(uint64_t now, bool all = false);                          // answered or overdue: reply
    uint64_t nextOfferDue() const;
    HostWindow *hostWindow(const Window *w) const;
    void openCard(const std::string &endpoint);
    void cardAnswered();
    void endpointChanged(const std::string &endpoint, bool has);
    void tellBoolean(const std::string &key, bool yes);  // setting-changed
    void pickerAnswered();             // the picker's answer: grant, tell the app, close it
    void folderChanged(const std::string &folder, bool granted);
    void netFinished();
    void imagesDecoded();                 // requests ended: tell the app (setting-changed "http:<id>")
    void mediaEvents();
    void videoEvents();
    void montageEvents();
    void playerEvents();                  // "player:...", and what the film wants of its window
    AppWindow *playerWindow() const;
    void resolverEvents();                 // "media:status", "media:queue", "media:scan", "media:cover"
    bool keepForMedia(uint64_t now);    // no window, but the media plays (or paused a short while)
    void frameAct(AppWindow *w, Frame::Act act);  // a click on the frame's chrome
    Frame::Look frameLook(const AppWindow &w) const;
    uint32_t resizeEdge(const AppWindow &w, double x, double y) const;
    static uint32_t resizeCursor(uint32_t edge);
    // A CSS cursor name as a cursor-shape-v1 shape (0: unknown).
    static uint32_t cursorShape(const std::string &name);
    kit::TouchHand::Grab touchGrabAt(AppWindow &w, double x, double y) const;
    void applyTouch(AppWindow &w, const kit::TouchHand::Out &actions);
    void onMotion(Window *wl, double x, double y, bool fromPointer);
    std::map<Window *, kit::TouchHand> hostTouch_;
    static bool overApp(AppWindow &w);

    Outside &outside_;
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
    std::unique_ptr<EndpointCard> card_;     // sockets.ask
    std::optional<std::string> cardAnswer_;
    bool pickerDone_ = false;
    std::string pickerPath_;
    bool inCall_ = false;
    bool dead_ = false;
    std::string deadWhy_;
    int exitCode_ = 0;
    int64_t enabledStamp_ = -2;
    int64_t langConfigStamp_ = -2;
    std::string uiLocale_ = "default";
    enum class Background { None, Interval, Always };
    Background background_ = Background::None;
    uint64_t backgroundUntil_ = 0;  // an interval run's end at the latest
    uint64_t personUntil_ = 0;      // the person's start counts until then (mayShow)
    std::string hostsText_;         // the hosts approved at the start
    bool regranted_ = false;        // the permissions or hosts are others now
    bool activateBackground();
    stillwater::plugins::FeedMap feeds_;
    std::set<std::string> feedNoted_;
    bool feedsRead_ = false;
    uint64_t feedsDue_ = 0, feedsWritten_ = 0;
    void flushFeeds(bool now);
    uint64_t mediaIdleUntil_ = 0;  // with no window and paused: ends then
    uint8_t kvKey_[32]{};
    bool haveKvKey_ = false;
    uint64_t kvRetryAt_ = 0;
    std::string kvWhy_;
};

}  // namespace swapp
