// What plugins draw with (WIT theme, surface, draw, controls) on the kit, for every host that
// shows a plugin's surfaces: the interface layer (cards, popouts, bars), stillwater-app (an app's
// windows), Settings (drawn pages). A host implements Owner for each loaded plugin, passes the
// Owner as the swr_plugin's ctx, and fills its swr_host with fillCallbacks().
//
//   paint     a canvas is lent for one paint: its calls go straight to the frame's SkCanvas; (0, 0) is
//             the surface's top-left (a kit Scope); the plugin's translate and scale move what it draws
//   controls  the kit's own, drawn and hit-tested where the plugin's transform puts their rect; their
//             use comes back by id (surfaceEvent -> swr_obj_control)
//   fields    a text field or text area being typed in is the host's (caret, selection, undo, the
//             clipboard); the plugin's text stands otherwise. A text area scrolls on the pixel grid
//             (kit::pixelOffset): text never jitters against its box
//   text drags  a field or area takes dropped text, an area's selection drags out, and a plugin's
//             own regions do either (controls drag-text, drop-text). The host brings the drag
//             (surfaceDragOver/Drop/Leave) and starts one (Owner::startTextDrag)
//
// Nothing here is reentrant: a plugin is called through Owner::call, which refuses a nested call.
#pragma once

#include "stillwater/swr.h"
#include "ui/bar_theme.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/text_area.hpp"
#include "ui/kit/ui.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkM44.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkSurface.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class SkCanvas;

namespace stillwater::ui {
class Gpu;
}

namespace stillwater::plugins::draw {

namespace kit = ui::kit;
class Owner;

// Something a plugin draws: a desktop card, a popout, a bar, an app window, a settings page.
struct Surface {
    enum Kind { Card, Popout, Bar, Window, Page } kind = Card;
    Owner *owner = nullptr;
    std::string widget;          // the manifest's id for it (widget, style, window, page)
    swr_obj obj = 0;             // 0 until made
    bool failed = false;         // making it failed: never retried
    float w = 0, h = 0;          // the size last painted at
    bool wantsFrame = false;     // request-frame since the last frame
    bool closeAsked = false;     // surface.close
    uint32_t serial = 0;         // unique: the hit ids' prefix "x|<serial>|"
    std::function<void()> wake;  // repaint
    void *user = nullptr;        // the host's own
    // The controls the last paint drew, by id: how a use of one is told to the plugin.
    struct Control {
        enum Kind { Button, Toggle, Slider, Field, Row, Area, Segmented, SearchField, ScrollBar, Parts, Rating, DragText, DropText, Region } kind = Button;
        bool on = false;
        float min = 0, max = 1;
        kit::Box box;  // where it was drawn (the surface's coordinates)
        std::string text;  // DragText: what it drags
    };
    std::map<std::string, Control> controls;
    // Text fields and areas: the host keeps their editing state between paints.
    std::map<std::string, kit::LineEdit> edits;
    std::map<std::string, kit::TextArea> areas;
    std::map<std::string, std::string> areaText;  // what the plugin last passed (a change replaces the area's)
    std::string focusedField;                     // a field's or an area's id: it has the keyboard
    std::string preedit;                          // an input method's composition in it ("" none)
    int preeditCursor = -1;                       // its caret, bytes into it (-1 its end)
    // A field the plugin draws itself that has the keyboard, as the last paint said (controls.text-input).
    struct OwnField { bool on = false, secret = false; kit::Box box; } ownField;
    float pressX = 0, pressY = 0;                 // the last press, until it is known whether a field had it
    uint64_t pressAt = 0;                         // 0: known
    uint32_t fieldPresses = 0;                    // presses on the field that has the keyboard, since it has
    kit::Ui *ui = nullptr;                        // the ui of the last paint (text areas lay out with it)
    // Drag and drop of text. A press that becomes a drag once it moves (on a selection, a drag-text
    // region), the drag of its own in flight, and the control a drag is over now.
    struct TextDrag {
        std::string id;          // the control's ("" none)
        std::string text;
        float x = 0, y = 0;      // the press, in the control's box
        size_t from = 0, to = 0; // an area's: the selection
    };
    TextDrag textPress, textDrag;
    std::string dropId;
    // The dialog or menu the last paint left open (controls.begin-group): its group's key, "" none.
    std::string scope;
    bool scopeIsMenu = false;
    struct ScrollTile {
        uint64_t hash = 0;
        float w = 0.f, h = 0.f, scale = 0.f;
        sk_sp<SkImage> image;
        uint64_t lastUsedFrame = 0;
    };
    struct ScrollBoxCache {
        uint64_t hash = 0;
        float w = 0.f, contentH = 0.f;
        float bandTop = 0.f, bandBot = 0.f;
        sk_sp<SkPicture> picture;
        float prevScroll = 0.f;
        float recordScroll = 0.f;
        bool hasPrevScroll = false;
        uint64_t frame = 0;
        std::map<std::string, Surface::Control> controls;
        std::vector<kit::Ui::Hit> hits;
        std::unordered_map<int, ScrollTile> tiles;
    };
    struct PendingScrollTile {
        std::string boxId;
        int tileIndex = 0;
        uint64_t hash = 0;
        float w = 0.f, h = 0.f, scale = 0.f;
        sk_sp<SkPicture> picture;
    };
    std::map<std::string, ScrollBoxCache> scrollBoxes;
    std::vector<PendingScrollTile> pendingScrollTiles;
    std::string prefix() const { return "x|" + std::to_string(serial) + "|"; }
};

// One paint: what the canvas callbacks draw into.
struct Canvas {
    Owner *owner = nullptr;
    Surface *surface = nullptr;
    kit::Ui *ui = nullptr;
    SkCanvas *c = nullptr;
    SkM44 base;  // the canvas matrix at the paint's start (the surface's top-left at 0,0)
    float w = 0, h = 0;
    // Per plugin save, the canvas saves it stands for (an opacity adds a layer to the current one).
    std::vector<int> stack{0};
    struct ActiveScrollBox {
        std::string id;
        kit::Box viewport;
        float contentH = 0.f;
        float scrollY = 0.f;
        uint64_t hash = 0;
        bool handover = false;
        bool recording = false;
        SkCanvas *savedCanvas = nullptr;
        SkM44 savedBase;
        std::vector<int> savedStack;
        std::map<std::string, Surface::Control> savedControls;
        size_t hitMark = 0;
        size_t easeMark = 0;
        std::unique_ptr<kit::Ui::Scope> recordScope;
        std::unique_ptr<SkPictureRecorder> recorder;
    };
    std::vector<ActiveScrollBox> scrollStack;
    std::vector<std::unique_ptr<kit::Ui::Group>> groups;  // controls.begin-group, open ones
};

// Pictures decoded on worker threads (draw image.decode-later), so a paint never waits for a JPEG:
// submit() returns a ticket at once; fd() turns readable when one is done; the host drains
// finished() on its own thread and tells the plugin (setting-changed "image:<ticket>"), which then
// takes the image (take(), once). Finished pictures no one takes go after kMaxDone newer ones.
class Decoder {
public:
    Decoder();
    ~Decoder();  // stops the workers (a decode in progress finishes first)
    Decoder(const Decoder &) = delete;
    Decoder &operator=(const Decoder &) = delete;

    uint32_t submit(std::vector<uint8_t> bytes, uint32_t maxSide);
    int fd() const { return fd_; }
    std::vector<std::pair<uint32_t, bool>> finished();  // the tickets done since the last call, and whether each decoded
    sk_sp<SkImage> take(uint32_t ticket);               // null: unknown, failed or taken

private:
    static constexpr size_t kMaxDone = 1024;
    struct Job {
        uint32_t ticket;
        std::vector<uint8_t> bytes;
        uint32_t maxSide;
    };
    void work();

    int fd_ = -1;  // an eventfd
    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    uint32_t next_ = 1;
    std::deque<Job> jobs_;
    std::vector<std::pair<uint32_t, bool>> finished_;
    std::map<uint32_t, sk_sp<SkImage>> done_;  // tickets are increasing: begin() is the oldest
    std::vector<std::thread> workers_;
};

// One loaded plugin as the drawing callbacks see it. The swr_plugin's ctx must be this (an Owner*).
class Owner {
public:
    virtual ~Owner();

    swr_plugin *p = nullptr;
    std::string packageDir;  // draw.asset and "assets/..." icons read under <packageDir>/assets
    std::map<uint64_t, sk_sp<SkImage>> images;
    uint64_t nextImage = 1;
    Canvas *painting = nullptr;  // the canvas lent for the paint in progress
    // controls.focus / controls.select, applied when a paint next draws that control.
    struct FocusAsk {
        std::string id;
        bool select = false;  // select [start, end) and reveal it, the keyboard staying put
        uint32_t start = 0, end = 0;
    };
    std::vector<FocusAsk> focusAsks;
    // Offscreen rasters (draw.raster), by cookie: drawn into any time, never with controls or kit text.
    struct Raster {
        sk_sp<SkSurface> surface;
        Canvas canvas;
    };
    std::map<uint64_t, std::unique_ptr<Raster>> rasters;
    uint64_t nextRaster = 1;
    // Background decoding (image.decode-later), made at its first use; only hosts that drain it.
    std::unique_ptr<Decoder> decoder;
    virtual bool decodesLater() const { return false; }

    bool alive() const;
    Canvas *canvas(uint64_t cookie) const;  // the paint in progress or a raster; null otherwise
    Canvas *paintCanvas(uint64_t cookie) const;  // the paint in progress only (controls, kit text)
    // How many images (and rasters) it may hold at once: an app's tiles need more than a widget's.
    virtual size_t maxImages() const { return 256; }
    // One of its surfaces by cookie (the Surface's address), null if not its own.
    virtual Surface *surface(uint64_t cookie) const = 0;

    virtual const ui::Theme &theme() const = 0;
    // Blinded: the plugin is told a fixed reference palette instead of the person's (theme.wit), and
    // its reference colours become the real ones only on the paint canvas, which it can't read back
    // (rasters keep them). What a third party could fingerprint someone by. True unless the host
    // knows the package is the system's own (Package::system).
    virtual bool blinded() const { return true; }
    virtual float windowRadius() const = 0;
    virtual float scale() const = 0;
    virtual ui::Gpu *gpu() const = 0;  // for measure-text outside a paint (null: an estimate)
    virtual uint64_t nowMs() const = 0;
    virtual std::string appIconPath(const std::string &appId) const { return {}; }

    // Every call into the plugin goes through here: never nested; a trap is the host's to handle.
    virtual swr_status call(const char *what, const std::function<swr_status()> &f) = 0;
    virtual void log(int severity, const std::string &line) = 0;

    // What the plugin asked of a surface.
    virtual void frameWanted(Surface &s) = 0;  // request-frame (s.wantsFrame is set)
    virtual void closeWanted(Surface &s) = 0;  // close (s.closeAsked is set): act after the call
    virtual void moveWanted(Surface &s) {}     // begin-move (an app window)
    // A press in the surface became a drag of `text` (a copy). `box`: what is dragged, in the ui's
    // coordinates, the pointer at hotX, hotY in it. False: this host has no drag and drop. When it
    // ends, surfaceDragEnded().
    virtual bool startTextDrag(Surface &s, const std::string &text, const kit::Box &box, float hotX, float hotY) { return false; }
    // A field or area took or let go of the keyboard (s.focusedField).
    virtual void keyboardChanged(Surface &s) {}
    // The clipboard for text fields and areas ("" / false: none here).
    virtual void copyText(const std::string &text) {}
    virtual std::string pasteText() { return {}; }
};

// The reference palette a blinded plugin is given (dark or light, by the theme's darkness), as
// swr_palette's ten colours in order, and the person's colour for one of them (`c` with its own
// alpha), or `c` itself when it isn't one.
const uint32_t *referencePalette(bool dark);
uint32_t unblind(const ui::Theme &theme, uint32_t c);

// The drawing callbacks (theme, surface, draw, images, controls) into a host's table.
void fillCallbacks(swr_host &h);

// One paint of s (already made: s.obj) into ui at box (ui's coordinates). Calls frame first if the
// surface asked for one. False if the plugin is dead or the paint failed.
bool paintSurface(Surface &s, kit::Ui &ui, const kit::Box &box);
// A kit event for one of the surface's hits: a control's use, a press on the surface, a text area's
// press or drag; true if it was one of the surface's.
bool surfaceEvent(Surface &s, const kit::Event &e);
// A key for the surface: its focused field or area first, else the plugin. True if taken.
bool surfaceKey(Surface &s, uint32_t sym, uint32_t mods, const std::string &text);
// A field or an area of it, drawn in the last paint, has the keyboard; `area`: a text area (Tab is its own).
bool typing(const Surface &s, bool *area = nullptr);
// What is typed into: such a field, or one the plugin draws itself (controls.text-input). `presses` counts the
// presses on it, 0 while nobody pressed it (it took the keyboard by itself).
struct Typed { bool on = false, secret = false; uint32_t presses = 0; };
Typed typed(Surface &s);
// It lets go, keeping its text.
void stopTyping(Surface &s);
// All of a field's text selected, as when Tab comes to it.
void selectField(Surface &s);
// The kit region `id` is where the plugin draws by itself (the surface, or a controls.region): the pointer there is its own.
bool ownDrawing(const Surface &s, const std::string &id);
// A wheel over the surface at (x, y) (its coordinates): a text area under it scrolls. True if one did.
bool surfaceScroll(Surface &s, float x, float y, float dy);

// A drag of text over the surface, at its ui's pointer (the host has moved it there): true where
// something takes it (a field, an area, a drop-text region), which is then shown.
bool surfaceDragOver(Surface &s);
void surfaceDragLeave(Surface &s);
// Dropped there: inserted into the field or area, or told to the plugin (edited(text)). False if
// nothing took it.
bool surfaceDrop(Surface &s, const std::string &text);
// The drag startTextDrag began is over, dropped or not.
void surfaceDragEnded(Surface &s);

// Rasterizes any scroll-box FBO tiles queued while recording onto `gpuSurface` (with GL current).
void flushScrollTiles(Surface &s, SkSurface *gpuSurface);
// A unique serial for a new surface (the hit ids' prefix).
uint32_t nextSurfaceSerial();

// An input method (zwp_text_input_v3, for a host that has one: stillwater-app). What the focused
// field or area holds now, for set_surrounding_text and set_cursor_rectangle; false when nothing
// has the keyboard. `surrounding` is at most ~4000 bytes around the caret (the protocol's limit),
// `cursor` and `anchor` bytes into it; `caret` in the surface's coordinates.
struct TextState {
    bool multiline = false;
    std::string surrounding;
    uint32_t cursor = 0, anchor = 0;
    kit::Box caret;
};
bool textState(const Surface &s, TextState &out);
// The composition (preedit_string), shown at the caret of the focused field until committed.
void imePreedit(Surface &s, const std::string &text, int cursor);
// What the input method committed: `before`/`after` bytes around the caret deleted first
// (delete_surrounding_text), then the text inserted; the plugin hears the edit.
void imeCommit(Surface &s, const std::string &text, uint32_t before, uint32_t after);

// Triangles of a plugin's (canvas.draw-mesh; window-motion.draw-window, whose picture the plugin never holds):
// checked, false when refused. `tn`: a blinded plugin's colours (empty: as they are).
bool drawMesh(SkCanvas *c, const swr_vertex *vertices, size_t nVertices, const uint16_t *indices, size_t nIndices, const sk_sp<SkImage> &img,
              float alpha, uint32_t blend, uint32_t sampling, const std::function<swr_color(swr_color)> &tn);

// The host's own picture handed to the plugin (a cover): its cookie, 0 with too many images.
swr_cookie giveImage(Owner &o, sk_sp<SkImage> img);

// swr_str helpers.
inline swr_str S(const std::string &s) { return {s.data(), s.size()}; }
inline std::string str(swr_str s) { return s.ptr ? std::string(s.ptr, s.len) : std::string(); }

}  // namespace stillwater::plugins::draw
