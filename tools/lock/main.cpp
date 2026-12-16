// myshell-lock: the session's lock screen and the user switch prompt, an
// ext-session-lock client (the original compositor drew it itself:
// compositor/src/lock_screen.cpp; the smithay core draws no roles).
//
//   myshell-lock [--daemonize]
//       Locks; PAM (or the lock PIN, Tab swaps) for this account unlocks.
//       --daemonize: the first process exits 0 once the screen is locked
//       (what the interface layer's LOCK waits for, as swaylock -f).
//   myshell-lock --switch NAME UID [--no-prompt] [--title TEXT]
//       A user switch (roles/user_switch.cpp): NAME's password — checked by
//       myshell-userswitchd for another account, PAM/PIN for our own — then
//       SWITCH_READY UID on myshell-wm.sock; the swap happens behind the
//       lock, and SWITCH_GO plays the exit. --no-prompt: no password (a
//       remembered account). Escape on an empty field cancels (exit 2).
//
//   myshell-lock --greeter [--daemonize]
//       The compositor account's lock (docs/updates.md, phase 7): its UI is this screen.
//       That account has no tile and is never unlocked into; every tile is a person,
//       and each asks for its password (the helper), remembered or not.
//
// Always on myshell-wm.sock (HELLO lock <pid>): LOCK_REAL turns a switch
// prompt into a real lock (the idle lock fired meanwhile).
//
// The real lock is also the switch screen (docs/updates.md, phase 4): it asks
// LIST_USERS and, with more than one account, shows a tile per account above
// the title. Left/Right (with the field empty) picks one: the account on
// screen unlocks (its own password: PAM/PIN for ours, the helper for
// another's), any other is switched to behind the lock (SWITCH_READY, which
// the plugin takes only from the lock it started). Escape goes back to the
// account on screen; a failed switch comes back here, still locked.
//
// The look is the boot splash's in the shell's theme (art.cpp): the ring
// settles in, each key lights a random stretch of it, and a dot lands in the
// field below (no characters; a PIN shows its slots). Enter sets the comet
// orbiting while the check runs, a wrong answer flushes ring and field red
// and shakes them, the right one expands the ring away.
//
// The reveal: on the theme's motion curve (Theme.motion "emphasized", as
// every element here), a hole opens from the middle of the screen, a circle
// that flattens against each edge it reaches and fuses with the screen's
// rectangle. Unlocking opens it over the desktop (unlock_and_destroy first,
// then the hole; the core keeps drawing an unlocked lock's surfaces over the
// desktop until they go). Locking is the inverse: the screen starts all
// hole and closes to the middle; once it has, the surface is opaque, its
// opaque region says so, and the core covers the screen and sends `locked`.
//
// A fingerprint unlocks too (util/fprint.hpp: fprintd over the system bus, enrolled in Settings >
// Lock screen): for this account's own lock only (not the greeter, not a switch to another
// account), once the screen is locked (after --daemonize's fork: the reader's thread starts
// there). The hint line says to touch the reader; a match unlocks as the password does, a miss
// shakes the ring, and after kFingerTries misses the password is asked (the reader stays claimed,
// so a pam_fprintd in the PAM stack the password goes through finds it busy and lets it by).
//
// Exit: 0 unlocked, 2 cancelled, 1 failed (a switch that couldn't start),
// 3 the compositor refused the lock.

#include "art.hpp"
#include "pin.hpp"
#include "status.hpp"
#include "util/fprint.hpp"
#include "util/json.hpp"
#include "util/time_format.hpp"

#include "ext-session-lock-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <random>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

using namespace lock;

namespace {

// Timeline, in seconds (lock_screen.cpp's). The intro, the exit and the
// reveal run on the theme's curve and duration (palette().duration).
constexpr float kFlashLife = 0.6f;
constexpr float kClearDip = 0.35f;
constexpr float kCometFade = 0.3f;
constexpr float kShake = 0.5f;
constexpr float kWrongDuration = 1.6f;
constexpr float kStatusFade = 0.25f;
constexpr float kStatusAlpha = 0.8f;
constexpr float kDotPop = 0.18f;         // a dot landing in (or leaving) the field
constexpr float kArcSpan = 0.9f;
constexpr float kFailHold = 2.5f;        // a switch that failed: its message, then back
constexpr size_t kMaxPassword = 1024;
constexpr size_t kMaxPin = 8;
constexpr int kArcSlots = 24;
constexpr int kMaxFlashes = 8;
constexpr int kPinTries = 2;
constexpr int kFingerTries = 5;
constexpr int kUnlockTimeoutMs = 120000;  // the helper may open their session

// Layout, logical px: the clock at the top, the ring's centre at kCenterY
// of the height, and at the bottom the title, the field, the hint line.
constexpr float kClockTop = 0.09f;       // of the height
constexpr float kClockPx = 96.0f;
constexpr int kClockWeight = 200;        // thin (Pango's ultralight)
constexpr float kCenterY = 0.45f;
constexpr float kBottomPad = 72.0f;      // the hint line's bottom from the screen's
constexpr float kTitlePx = 18.0f;
constexpr float kFieldGap = 14.0f;       // title to field
constexpr float kFieldW = 288.0f, kFieldH = 46.0f;
constexpr float kFieldPad = 22.0f;
constexpr float kDotSize = 9.0f, kDotPitch = 16.0f;
constexpr float kHintGap = 14.0f;        // field to hint line
constexpr float kHintPx = 13.0f;

enum class Phase { Input, Verifying, Waiting, Unlocking };
enum PaletteIdx { PaletteKey, PaletteCaps, PaletteBackspace, PaletteCount };

struct Flash {
    int slot;
    PaletteIdx palette;
    float start;
};

struct Buffer {
    wl_buffer *wl = nullptr;
    void *data = nullptr;
    size_t size = 0;
    int w = 0, h = 0;
    bool busy = false;
};

struct Lock;

struct Output {
    Lock *lock = nullptr;
    wl_output *wl = nullptr;
    uint32_t name = 0;
    int32_t intScale = 1;
    wl_surface *surface = nullptr;
    ext_session_lock_surface_v1 *lockSurface = nullptr;
    wp_viewport *viewport = nullptr;
    wp_fractional_scale_v1 *fractional = nullptr;
    double fracScale = 0;  // 0: none announced
    int w = 0, h = 0;      // logical
    bool configured = false;
    wl_callback *frame = nullptr;
    float frameAt = 0;     // when `frame` was asked for
    bool redraw = false;   // a redraw was asked for while `frame` was out: drawn when it comes back
    Buffer buffers[2];
    bool opaque = false;   // the opaque region set: the surface covers the output
    // Rendered at `artScale` with the theme of `artGen`.
    float artScale = 0;
    int artGen = -1;
    cairo_surface_t *bg = nullptr, *ring = nullptr, *wrongRing = nullptr, *dot = nullptr;
    struct Text {
        cairo_surface_t *img = nullptr;
        int w = 0, h = 0;
        std::string text;
    };
    Text clock, title, placeholder, status[3];
    Text battery, network, power[3];  // the greeter's status row and power menu
    std::vector<Text> tiles;  // per account: its initial, then its name
    Arc arcs[PaletteCount][kArcSlots] = {};

    double scale() const { return fracScale > 0 ? fracScale : intScale; }
    void freeArt();
    ~Output();
};

struct Lock {
    // Wayland.
    wl_display *display = nullptr;
    wl_registry *registry = nullptr;
    wl_compositor *compositor = nullptr;
    wl_shm *shm = nullptr;
    wl_seat *seat = nullptr;
    wl_keyboard *keyboard = nullptr;
    ext_session_lock_manager_v1 *manager = nullptr;
    ext_session_lock_v1 *session = nullptr;
    wp_viewporter *viewporter = nullptr;
    wp_fractional_scale_manager_v1 *fractionalManager = nullptr;
    std::vector<std::unique_ptr<Output>> outputs;
    xkb_context *xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    xkb_keymap *keymap = nullptr;
    xkb_state *xkbState = nullptr;
    bool locked = false, refused = false;
    bool unlocked = false;  // unlock_and_destroy sent: the reveal runs

    // What it's for.
    bool daemonize = false;
    bool switching = false, prompt = true;
    std::string switchName;
    uint32_t switchUid = 0;
    std::string title = "Locked";
    // The account tiles (EVENT:USERS): the real lock only, with more than one account.
    struct Account {
        std::string name, display;
        uint32_t uid = 0;
        bool unlocked = false;
    };
    std::vector<Account> accounts;
    int selected = -1;
    uint32_t activeUid = getuid();  // the account on screen: what a plain unlock is for
    std::string activeName;
    bool remember = false;
    bool greeter = false;  // --greeter: this account is the compositor's, not a person's
    // The greeter's own bits: the status row (battery, network) and the power menu.
    lockstatus::Status sys;
    float sysReadAt = -100;
    bool powerOpen = false;
    int powerHover = -1;  // the menu row under the pointer (-1 none, 3 the button)
    wl_pointer *pointer = nullptr;
    Output *pointerOn = nullptr;
    float px = -1, py = -1;
    bool tilesShown() const { return (greeter ? !accounts.empty() : accounts.size() > 1) && !switchArg; }
    bool switchArg = false;  // started as --switch (no tiles)
    uint32_t targetUid() const { return switching ? switchUid : activeUid; }
    bool ownAccount() const { return targetUid() == getuid(); }

    // myshell-wm.sock.
    int ipc = -1;
    std::string ipcIn;

    // State (lock_screen.cpp's).
    Phase phase = Phase::Input;
    bool pinMode = false;
    int pinFailures = 0;
    size_t pinLength = 0;
    bool authWasPin = false;
    bool showWrong = false;
    std::string busyText = "Verifying…";
    std::string wrongText = "Incorrect password — try again";
    float statusLevel[3] = {1, 0, 0};
    float focusLevel = 0, placeholderLevel = 1;
    float statusT = 0;
    timespec start{};
    // introStart: the first frame (the reveal closes from there);
    // revealStart: the unlock sent (it opens from there).
    float introStart = -1, verifyStart = -100, verifyEnd = -100, wrongStart = -100, clearStart = -100, revealStart = -1;
    // The field's dots: when each landed; the last one taken back; the
    // dots a clear (or a wrong answer) took, fading out.
    std::vector<float> dots;
    float poppedAt = -100;
    size_t clearedDots = 0;
    int themeGen = 0;
    std::string clockText;  // "HH:MM", local time
    int64_t themeStamp = 0;
    float failAt = -1;  // a failed switch unlocks at this time
    int exitCode = 0;
    std::vector<Flash> flashes;
    int lastSlot = -1;
    std::mt19937 rng{std::random_device{}()};
    std::string password;

    std::thread authThread;
    int authPipe[2] = {-1, -1};

    // The fingerprint reader (fprintd): a verify running while this account's own lock is up.
    fprint::Worker finger;
    bool fingerGone = false;      // no reader, no prints, or fprintd refused: not tried again
    bool fingerScanning = false;  // the reader is scanning: the hint says so
    bool fingerSwipe = false;     // a swipe reader (else press)
    int fingerMisses = 0;
    float fingerRetryAt = 0;      // the reader was busy (another program): try again from then

    float now() const {
        timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        return static_cast<float>(t.tv_sec - start.tv_sec) + static_cast<float>(t.tv_nsec - start.tv_nsec) / 1e9f;
    }
    // The PIN file for the account the field is for: ours, or (the greeter) a person's in their
    // mirror once they're signed in this boot; "" when no PIN can be offered.
    std::string pinFile() const {
        if (ownAccount()) return lockpin::path();
        if (!greeter) return "";
        const uint32_t uid = targetUid();
        bool in = false;
        for (const auto &a : accounts) in = in || (a.uid == uid && a.unlocked);
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (!in || !rt || !*rt) return "";
        return std::string(rt) + "/myshell-accounts/" + std::to_string(uid) + "/home/.config/stillwater/lock-pin";
    }
    bool pinOffered() const {
        const std::string f = pinFile();
        return !f.empty() && lockpin::isSetAt(f) && pinFailures < kPinTries;
    }
    bool capsLock() const { return xkbState && xkb_state_mod_name_is_active(xkbState, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0; }
    std::string hintLine() const {
        std::string line;
        if (capsLock() && !pinMode) line = "Caps Lock is on";
        if (fingerScanning)
            line = std::string(fingerSwipe ? "Swipe your finger" : "Touch the fingerprint reader") + (line.empty() ? "" : " \xc2\xb7 ") + line;
        if (pinOffered()) line += std::string(line.empty() ? "" : " · ") + (pinMode ? "Tab for password" : "Tab for PIN");
        return line;
    }
};

Lock g;

// ---- buffers ----------------------------------------------------------------

void bufferRelease(void *data, wl_buffer *) { static_cast<Buffer *>(data)->busy = false; }
const wl_buffer_listener kBufferListener = {bufferRelease};

void destroyBuffer(Buffer &b) {
    if (b.wl) wl_buffer_destroy(b.wl);
    if (b.data) munmap(b.data, b.size);
    b = Buffer{};
}

Buffer *freeBuffer(Output &o, int w, int h) {
    for (Buffer &b : o.buffers) {
        if (b.busy) continue;
        if (b.wl && (b.w != w || b.h != h)) destroyBuffer(b);
        if (!b.wl) {
            const int stride = w * 4;
            b.size = static_cast<size_t>(stride) * h;
            int fd = memfd_create("myshell-lock", MFD_CLOEXEC);
            if (fd < 0 || ftruncate(fd, static_cast<off_t>(b.size)) != 0) {
                if (fd >= 0) close(fd);
                return nullptr;
            }
            b.data = mmap(nullptr, b.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (b.data == MAP_FAILED) {
                b.data = nullptr;
                close(fd);
                return nullptr;
            }
            wl_shm_pool *pool = wl_shm_create_pool(g.shm, fd, static_cast<int32_t>(b.size));
            b.wl = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
            wl_shm_pool_destroy(pool);
            close(fd);
            wl_buffer_add_listener(b.wl, &kBufferListener, &b);
            b.w = w;
            b.h = h;
        }
        return &b;
    }
    return nullptr;
}

void Output::freeArt() {
    for (cairo_surface_t **s : {&bg, &ring, &wrongRing, &dot})
        if (*s) cairo_surface_destroy(*s), *s = nullptr;
    for (Text *x : {&clock, &title, &placeholder, &status[0], &status[1], &status[2]}) {
        if (x->img) cairo_surface_destroy(x->img);
        *x = Text{};
    }
    for (Text &x : tiles)
        if (x.img) cairo_surface_destroy(x.img);
    tiles.clear();
    for (auto &row : arcs)
        for (auto &a : row)
            if (a.image) cairo_surface_destroy(a.image), a = Arc{};
    artScale = 0;
}

Output::~Output() {
    freeArt();
    for (Buffer &b : buffers) destroyBuffer(b);
    if (frame) wl_callback_destroy(frame);
    if (fractional) wp_fractional_scale_v1_destroy(fractional);
    if (viewport) wp_viewport_destroy(viewport);
    if (lockSurface) ext_session_lock_surface_v1_destroy(lockSurface);
    if (surface) wl_surface_destroy(surface);
    if (wl) wl_output_release(wl);
}

// ---- drawing ------------------------------------------------------------------

// `img` stretched over the logical rect (x, y, w, h) at `alpha`.
void blit(cairo_t *cr, cairo_surface_t *img, double x, double y, double w, double h, double alpha) {
    if (!img || alpha <= 0.0) return;
    const int iw = cairo_image_surface_get_width(img), ih = cairo_image_surface_get_height(img);
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, w / iw, h / ih);
    cairo_set_source_surface(cr, img, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint_with_alpha(cr, std::min(1.0, alpha));
    cairo_restore(cr);
}

void blitCentered(cairo_t *cr, cairo_surface_t *img, float cx, float cy, float size, float alpha) {
    blit(cr, img, cx - size * 0.5f, cy - size * 0.5f, size, size, alpha);
}

const Arc &arcFor(Output &o, PaletteIdx p, int slot) {
    Arc &a = o.arcs[p][slot];
    if (!a.image) {
        const Rgb colors[] = {palette().flashKey, palette().flashCaps, palette().flashBackspace};
        a = renderArc(o.artScale, slot * kTau / kArcSlots - kTau * 0.25f, kArcSpan, colors[p]);
    }
    return a;
}

void ensureText(Output::Text &x, float scale, const std::string &text, float px, int weight, Rgb color) {
    if (x.img && x.text == text) return;
    if (x.img) cairo_surface_destroy(x.img);
    x.img = renderText(text, scale, px, weight, color, &x.w, &x.h);
    x.text = text;
}

void ensureArt(Output &o, int pw, int ph) {
    const float s = static_cast<float>(o.scale());
    if (o.artScale != s || o.artGen != g.themeGen || !o.bg || cairo_image_surface_get_width(o.bg) != pw ||
        cairo_image_surface_get_height(o.bg) != ph) {
        o.freeArt();
        o.artScale = s;
        o.artGen = g.themeGen;
        o.bg = renderBackground(pw, ph);
        const int ringPx = static_cast<int>(std::ceil(kRingBox * s));
        o.ring = renderRing(ringPx, s, RingStyle::Normal);
        o.wrongRing = renderRing(ringPx, s, RingStyle::Wrong);
        o.dot = renderDot(static_cast<int>(std::ceil(kDotBox * s)), s);
    }
    const Palette &p = palette();
    ensureText(o.clock, s, g.clockText, kClockPx, kClockWeight, p.text);
    ensureText(o.title, s, g.title, kTitlePx, 500, p.text);
    ensureText(o.placeholder, s, g.pinMode ? "Enter PIN" : "Enter password", 15.0f, 400, p.textDim);
    ensureText(o.status[0], s, g.hintLine(), kHintPx, 400, p.textDim);
    ensureText(o.status[1], s, g.busyText, kHintPx, 400, p.textDim);
    ensureText(o.status[2], s, g.wrongText, kHintPx, 500, p.error);
    if (g.greeter) {
        ensureText(o.battery, s, g.sys.text(), kHintPx, 500, p.text);
        const std::string net = g.sys.net == lockstatus::Status::Wired ? "Wired"
                              : g.sys.net == lockstatus::Status::Wifi ? (g.sys.netName.empty() ? "Wi-Fi" : g.sys.netName)
                                                                      : "Offline";
        ensureText(o.network, s, net, kHintPx, 500, p.text);
        static const char *kPowerText[3] = {"Suspend", "Restart", "Power off"};
        for (int i = 0; i < 3; ++i) ensureText(o.power[i], s, kPowerText[i], 14.0f, i == g.powerHover ? 600 : 400, p.text);
    }
    if (g.tilesShown()) {
        o.tiles.resize(g.accounts.size() * 2);
        for (size_t i = 0; i < g.accounts.size(); ++i) {
            const std::string &d = g.accounts[i].display.empty() ? g.accounts[i].name : g.accounts[i].display;
            std::string initial = d.substr(0, 1);
            if (!initial.empty() && initial[0] >= 'a' && initial[0] <= 'z') initial[0] = static_cast<char>(initial[0] - 32);
            ensureText(o.tiles[i * 2], s, initial, 22.0f, 500, p.text);
            ensureText(o.tiles[i * 2 + 1], s, d, kHintPx, static_cast<int>(i) == g.selected ? 600 : 400, p.text);
        }
    }
}

// The account tiles: a row of circles with an initial, the name under each; the
// selected one ringed in the focus colour. Above the title.
constexpr float kTileD = 56.0f, kTilePitch = 104.0f, kTileGap = 26.0f;
void drawTiles(cairo_t *cr, Output &o, float titleY, float content) {
    if (!g.tilesShown() || o.tiles.size() < g.accounts.size() * 2) return;
    const Palette &p = palette();
    const float nameH = static_cast<float>(o.tiles[1].h);
    const float top = titleY - kTileGap - nameH - 8.0f - kTileD;
    const float n = static_cast<float>(g.accounts.size());
    for (size_t i = 0; i < g.accounts.size(); ++i) {
        const bool sel = static_cast<int>(i) == g.selected;
        const float cx = o.w * 0.5f + (static_cast<float>(i) - (n - 1) * 0.5f) * kTilePitch, cy = top + kTileD * 0.5f;
        const float a = content * (sel ? 1.0f : 0.55f);
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy, kTileD * 0.5f, 0, kTau);
        setSource(cr, p.field, a * p.fieldAlpha);
        cairo_fill_preserve(cr);
        setSource(cr, sel ? p.focus : p.fieldEdge, a);
        cairo_set_line_width(cr, sel ? 2.5 : 1.0);
        cairo_stroke(cr);
        const Output::Text &ini = o.tiles[i * 2], &name = o.tiles[i * 2 + 1];
        blit(cr, ini.img, std::lround(cx - ini.w * 0.5f), std::lround(cy - ini.h * 0.5f), ini.w, ini.h, a);
        blit(cr, name.img, std::lround(cx - name.w * 0.5f), std::lround(top + kTileD + 8.0f), name.w, name.h, a);
    }
}

// The greeter's bottom edge: the status row in the middle (battery, network), the power
// button at the right with its menu opening above it. Logical px.
constexpr float kEdge = 28.0f, kPowerD = 44.0f, kMenuW = 172.0f, kMenuRow = 42.0f, kMenuPad = 6.0f;
struct Box { float x, y, w, h; bool in(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; } };
Box powerButton(const Output &o) { return {o.w - kEdge - kPowerD, o.h - kEdge - kPowerD, kPowerD, kPowerD}; }
Box powerMenu(const Output &o) {
    const Box b = powerButton(o);
    const float h = 3 * kMenuRow + 2 * kMenuPad;
    return {b.x + b.w - kMenuW, b.y - 10.0f - h, kMenuW, h};
}
Box powerRow(const Output &o, int i) {
    const Box m = powerMenu(o);
    return {m.x + kMenuPad, m.y + kMenuPad + i * kMenuRow, m.w - 2 * kMenuPad, kMenuRow};
}

void roundRect(cairo_t *cr, float x, float y, float w, float h, float r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -kTau / 4, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, kTau / 4);
    cairo_arc(cr, x + r, y + h - r, r, kTau / 4, kTau / 2);
    cairo_arc(cr, x + r, y + r, r, kTau / 2, kTau * 0.75);
    cairo_close_path(cr);
}

// The power symbol: an open ring with a bar through its gap.
void powerGlyph(cairo_t *cr, float cx, float cy, float r, Rgb c, float a) {
    cairo_save(cr);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_width(cr, 2.0);
    setSource(cr, c, a);
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, r, -kTau / 4 + 0.75, -kTau / 4 - 0.75 + kTau);
    cairo_stroke(cr);
    cairo_move_to(cr, cx, cy - r - 1.5f);
    cairo_line_to(cr, cx, cy - r * 0.2f);
    cairo_stroke(cr);
    cairo_restore(cr);
}

// A battery 22x11 at (x, y): its outline, the charge, a bolt while charging.
void batteryGlyph(cairo_t *cr, float x, float y, const lockstatus::Status &st, const Palette &p, float a) {
    cairo_save(cr);
    const float w = 22, h = 11;
    cairo_set_line_width(cr, 1.4);
    setSource(cr, p.text, a * 0.9f);
    roundRect(cr, x + 0.7f, y + 0.7f, w - 1.4f, h - 1.4f, 2.5f);
    cairo_stroke(cr);
    cairo_rectangle(cr, x + w + 1, y + 3.5f, 1.8f, h - 7);
    cairo_fill(cr);
    const float f = std::clamp(st.percent / 100.0f, 0.0f, 1.0f);
    const Rgb fill = st.charging ? p.focus : st.percent <= 15 ? p.error : p.text;
    setSource(cr, fill, a);
    roundRect(cr, x + 2.5f, y + 2.5f, std::max(1.5f, (w - 5) * f), h - 5, 1.2f);
    cairo_fill(cr);
    if (st.charging) {  // a bolt over the charge, cut out in the background's tone
        cairo_move_to(cr, x + 12.5f, y + 1.0f);
        cairo_line_to(cr, x + 8.0f, y + 6.2f);
        cairo_line_to(cr, x + 11.0f, y + 6.2f);
        cairo_line_to(cr, x + 9.5f, y + 10.0f);
        cairo_line_to(cr, x + 14.0f, y + 4.8f);
        cairo_line_to(cr, x + 11.0f, y + 4.8f);
        cairo_close_path(cr);
        setSource(cr, p.base, a);
        cairo_fill_preserve(cr);
        setSource(cr, p.text, a);
        cairo_set_line_width(cr, 0.8);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
}

// Wi-Fi: three arcs and a dot, 18 wide, bottom at y + 14; wired: a plug; offline: the
// arcs dim and struck through.
void networkGlyph(cairo_t *cr, float x, float y, lockstatus::Status::Net net, const Palette &p, float a) {
    cairo_save(cr);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    if (net == lockstatus::Status::Wired) {
        setSource(cr, p.text, a);
        cairo_set_line_width(cr, 1.6);
        roundRect(cr, x + 3, y + 1, 12, 8, 1.5f);  // the plug's body
        cairo_stroke(cr);
        cairo_move_to(cr, x + 7, y + 4); cairo_line_to(cr, x + 7, y + 6);
        cairo_move_to(cr, x + 11, y + 4); cairo_line_to(cr, x + 11, y + 6);
        cairo_move_to(cr, x + 9, y + 9); cairo_line_to(cr, x + 9, y + 14);  // the cable
        cairo_stroke(cr);
    } else {
        const float cx = x + 9, cy = y + 13;
        const float alpha = net == lockstatus::Status::Wifi ? a : a * 0.45f;
        setSource(cr, p.text, alpha);
        cairo_set_line_width(cr, 1.7);
        for (float r : {4.5f, 8.5f, 12.5f}) {
            cairo_new_path(cr);
            cairo_arc(cr, cx, cy, r, -kTau / 4 - 0.75f, -kTau / 4 + 0.75f);
            cairo_stroke(cr);
        }
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy, 1.4, 0, kTau);
        cairo_fill(cr);
        if (net == lockstatus::Status::None) {
            setSource(cr, p.text, a);
            cairo_move_to(cr, x + 1, y + 1);
            cairo_line_to(cr, x + 17, y + 14);
            cairo_stroke(cr);
        }
    }
    cairo_restore(cr);
}

void drawGreeterEdge(cairo_t *cr, Output &o, float content) {
    if (!g.greeter) return;
    const Palette &p = palette();
    // The status row, centred on the power button's line.
    const Box btn = powerButton(o);
    const float midY = btn.y + btn.h * 0.5f;
    const float gap = 7.0f, sep = 22.0f;
    float w = 0;
    if (g.sys.hasBattery) w += 25 + gap + o.battery.w + sep;
    w += 18 + gap + o.network.w;
    float x = o.w * 0.5f - w * 0.5f;
    const float a = content * 0.9f;
    if (g.sys.hasBattery) {
        batteryGlyph(cr, x, midY - 5.5f, g.sys, p, a);
        x += 25 + gap;
        blit(cr, o.battery.img, std::lround(x), std::lround(midY - o.battery.h * 0.5f), o.battery.w, o.battery.h, a);
        x += o.battery.w + sep;
    }
    networkGlyph(cr, x, midY - 7.5f, g.sys.net, p, a);
    x += 18 + gap;
    blit(cr, o.network.img, std::lround(x), std::lround(midY - o.network.h * 0.5f), o.network.w, o.network.h, a);

    // The power button.
    const bool hot = g.powerOpen || (g.pointerOn == &o && g.powerHover == 3);
    cairo_new_path(cr);
    cairo_arc(cr, btn.x + btn.w * 0.5f, midY, btn.w * 0.5f, 0, kTau);
    setSource(cr, p.field, content * p.fieldAlpha * (hot ? 1.0f : 0.7f));
    cairo_fill_preserve(cr);
    setSource(cr, hot ? p.focus : p.fieldEdge, content);
    cairo_set_line_width(cr, hot ? 2.0 : 1.0);
    cairo_stroke(cr);
    powerGlyph(cr, btn.x + btn.w * 0.5f, midY + 1.0f, 8.0f, p.text, content);

    if (!g.powerOpen) return;
    const Box m = powerMenu(o);
    roundRect(cr, m.x, m.y, m.w, m.h, 16.0f);
    setSource(cr, p.field, content * std::max(0.92f, p.fieldAlpha));
    cairo_fill_preserve(cr);
    setSource(cr, p.fieldEdge, content);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    for (int i = 0; i < 3; ++i) {
        const Box r = powerRow(o, i);
        if (i == g.powerHover && g.pointerOn == &o) {
            roundRect(cr, r.x, r.y, r.w, r.h, 11.0f);
            setSource(cr, i == 2 ? p.error : p.focus, content * 0.18f);
            cairo_fill(cr);
        }
        const Output::Text &t = o.power[i];
        blit(cr, t.img, std::lround(r.x + 16), std::lround(r.y + r.h * 0.5f - t.h * 0.5f), t.w, t.h, content);
    }
}

void requestFrame(Output &o);

// The clock's text now (24-hour or 12-hour per settings).
std::string clockNow() {
    return stillwater::timefmt::formatTimeNow();
}

// The intro (the desktop closing to the middle): the theme's curve, longer
// than its duration so the closing reads (within the core's 1.5 s limit
// for covering the screen).
float introDuration() { return std::clamp(palette().duration * 1.6f, 0.6f, 1.0f); }

// The reveal hole now: 1 all hole (the desktop), 0 none. Closing from the
// first frame, opening from the unlock.
float holeAt(float t) {
    if (g.phase == Phase::Unlocking && g.revealStart >= 0) {
        const float x = (t - g.revealStart) / palette().duration;
        return x >= 1.0f ? 1.0f : ease(x);
    }
    if (g.introStart < 0) return 1.0f;
    const float x = (t - g.introStart) / introDuration();
    return x >= 1.0f ? 0.0f : 1.0f - ease(x);
}

// The field: a pill under the title, a dot per character typed (or the
// PIN's slots, filling), the placeholder while empty.
void drawField(cairo_t *cr, Output &o, float t, float x, float y, float content, float wrongGlow, float pulse) {
    const Palette &p = palette();
    roundedRect(cr, x, y, kFieldW, kFieldH, kFieldH * 0.5f);
    setSource(cr, p.field, p.fieldAlpha * content);
    cairo_fill_preserve(cr);
    Rgb edge = mix(mix(p.fieldEdge, p.focus, g.focusLevel), p.error, wrongGlow);
    cairo_set_line_width(cr, 1.0 + 0.5 * std::max(g.focusLevel, wrongGlow));
    setSource(cr, edge, content * (0.75f + 0.25f * g.focusLevel));
    cairo_stroke(cr);

    if (g.placeholderLevel > 0 && o.placeholder.img)
        blit(cr, o.placeholder.img, std::lround(x + kFieldW * 0.5f - o.placeholder.w * 0.5f), std::lround(y + kFieldH * 0.5f - o.placeholder.h * 0.5f),
             o.placeholder.w, o.placeholder.h, content * g.placeholderLevel * 0.8f);

    // Slots, left to right: width (of kDotPitch), the filled dot's scale,
    // and whether an empty PIN slot shows under it.
    struct Slot { float width, fill; bool hollow; };
    std::vector<Slot> slots;
    const bool pinSlots = g.pinMode && g.pinLength > 0;
    const size_t total = pinSlots ? std::max(g.pinLength, g.dots.size()) : g.dots.size();
    slots.reserve(total + 1);
    auto pop = [&](float born) {
        const float k = clamp01((t - born) / kDotPop);
        return std::pair<float, float>{easeOutCubic(k), easeOutCubic(k) * (1.0f + 0.3f * std::sin(k * kTau * 0.5f))};
    };
    for (size_t i = 0; i < total; ++i) {
        if (i < g.dots.size()) {
            auto [w, sc] = pop(g.dots[i]);
            slots.push_back({pinSlots ? 1.0f : w, sc, pinSlots});
        } else {
            slots.push_back({1.0f, 0.0f, true});
        }
    }
    // The last dot taken back shrinks away (in its PIN slot, or with its room).
    const float back = clamp01((t - g.poppedAt) / kDotPop);
    if (back < 1.0f) {
        const float k = 1.0f - easeOutCubic(back);
        if (pinSlots && g.dots.size() < slots.size()) slots[g.dots.size()].fill = k;
        else if (!pinSlots) slots.push_back({k, k, false});
    }
    float width = 0;
    for (const Slot &sl : slots) width += sl.width * kDotPitch;
    const float innerL = x + kFieldPad, innerR = x + kFieldW - kFieldPad;
    // Centred while they fit; past that, the newest stay in view and the
    // oldest fade out at the left.
    float cx = width <= innerR - innerL ? x + kFieldW * 0.5f - width * 0.5f : innerR - width;
    const float cy = y + kFieldH * 0.5f;
    const Rgb dotColor = mix(p.text, p.error, wrongGlow);
    for (const Slot &sl : slots) {
        const float mid = cx + sl.width * kDotPitch * 0.5f;
        cx += sl.width * kDotPitch;
        const float edgeFade = clamp01((mid - innerL) / kDotPitch);
        if (edgeFade <= 0) continue;
        if (sl.hollow) {
            cairo_new_path(cr);
            cairo_arc(cr, mid, cy, kDotSize * 0.5f - 0.6f, 0, kTau);
            cairo_set_line_width(cr, 1.2);
            setSource(cr, p.textDim, content * edgeFade * 0.55f);
            cairo_stroke(cr);
        }
        if (sl.fill > 0) {
            cairo_new_path(cr);
            cairo_arc(cr, mid, cy, kDotSize * 0.5f * sl.fill, 0, kTau);
            setSource(cr, dotColor, content * edgeFade * pulse);
            cairo_fill(cr);
        }
    }
    // What a clear (or a wrong answer) took: fading where they were.
    const float c = t - g.clearStart;
    if (g.clearedDots > 0 && c >= 0 && c < kClearDip) {
        const float k = 1.0f - c / kClearDip;
        const size_t n = std::min<size_t>(g.clearedDots, static_cast<size_t>((innerR - innerL) / kDotPitch));
        float dx = x + kFieldW * 0.5f - n * kDotPitch * 0.5f + kDotPitch * 0.5f;
        for (size_t i = 0; i < n; ++i, dx += kDotPitch) {
            cairo_new_path(cr);
            cairo_arc(cr, dx, cy, kDotSize * 0.5f * (0.6f + 0.4f * k), 0, kTau);
            setSource(cr, dotColor, content * k * k);
            cairo_fill(cr);
        }
    }
}

// A frame callback the compositor never answered (the output off, the
// surface not on screen): drawing waits on it at most this long.
constexpr float kFrameStale = 1.0f;

bool frameStale(const Output &o) { return o.frame && g.now() - o.frameAt >= kFrameStale; }

void draw(Output &o, float t) {
    if (frameStale(o)) {
        wl_callback_destroy(o.frame);
        o.frame = nullptr;
    }
    if (o.frame) o.redraw = true;
    if (!o.configured || o.w <= 0 || o.h <= 0 || o.frame) return;
    o.redraw = false;
    const double s = o.scale();
    const int pw = std::max(1, static_cast<int>(std::ceil(o.w * s))), ph = std::max(1, static_cast<int>(std::ceil(o.h * s)));
    Buffer *b = freeBuffer(o, pw, ph);
    if (!b) return;
    ensureArt(o, pw, ph);
    // The intro starts with the first frame shown, after its art is made
    // (the full-screen gradient alone takes a good part of the intro).
    if (g.introStart < 0) g.introStart = t = g.now();
    const Palette &p = palette();
    const float dur = p.duration;
    const float hole = holeAt(t);

    cairo_surface_t *target = cairo_image_surface_create_for_data(static_cast<unsigned char *>(b->data), CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(target);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    if (hole >= 1.0f) {
        // All hole: nothing of the lock shows.
        cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
        cairo_paint(cr);
    } else {
        cairo_set_source_surface(cr, o.bg, 0, 0);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        cairo_scale(cr, pw / static_cast<double>(o.w), ph / static_cast<double>(o.h));

        // lock_screen.cpp's layout(), every motion on the theme's curve.
        float intro = ease((t - g.introStart) / introDuration());
        float content = intro, ringGrow = 1.0f;
        if (g.phase == Phase::Unlocking) {
            float out = g.revealStart >= 0 ? ease((t - g.revealStart) / dur) : 0.0f;
            content *= 1.0f - out;
            ringGrow = 1.0f + 0.35f * out;
        }
        float w = t - g.wrongStart, shakeX = 0, wrongGlow = 0;
        if (w >= 0 && w < kShake) {
            float decay = 1.0f - w / kShake;
            shakeX = std::sin(w * kTau * 6.0f) * 9.0f * decay * decay;
        }
        if (w >= 0 && w < kWrongDuration) wrongGlow = w < 0.12f ? w / 0.12f : 1.0f - easeInOutCubic((w - 0.6f) / (kWrongDuration - 0.6f));
        float c = t - g.clearStart;
        float dip = (c >= 0 && c < kClearDip) ? 1.0f - c / kClearDip : 0.0f;
        const bool busy = g.phase == Phase::Verifying || g.phase == Phase::Waiting;
        float breath = busy ? 0.8f + 0.2f * std::sin((t - g.verifyStart) * kTau / 1.2f) : 1.0f;
        float comet = busy ? easeOutCubic((t - g.verifyStart) / kCometFade)
                           : g.phase == Phase::Unlocking ? (g.verifyStart > -100 ? 1.0f : 0.0f) : 1.0f - easeOutCubic((t - g.verifyEnd) / kCometFade);

        // The intro settles everything up a little into place.
        const float rise = 18.0f * (1.0f - intro);
        const float cx = o.w * 0.5f + shakeX, cy = o.h * kCenterY + rise * 0.5f;
        const float ringScale = (0.92f + 0.08f * intro) * ringGrow;
        const float ringSize = kRingBox * ringScale;
        blitCentered(cr, o.ring, cx, cy, ringSize, clamp01(content * (0.9f - 0.5f * dip) * (1.0f - 0.8f * wrongGlow) * breath));
        if (wrongGlow > 0) blitCentered(cr, o.wrongRing, cx, cy, ringSize, clamp01(content * wrongGlow));

        // The clock settles down into place, the bottom group up.
        blit(cr, o.clock.img, std::lround(o.w * 0.5f - o.clock.w * 0.5f), std::lround(o.h * kClockTop - rise), o.clock.w, o.clock.h,
             content * 0.92f);
        const float lineH = static_cast<float>(o.status[1].h);
        const float hintY = o.h - kBottomPad - lineH + rise;
        const float fieldY = hintY - kHintGap - kFieldH;
        const float titleY = fieldY - kFieldGap - o.title.h;
        blit(cr, o.title.img, std::lround(o.w * 0.5f - o.title.w * 0.5f), std::lround(titleY), o.title.w, o.title.h, content * 0.92f);
        drawTiles(cr, o, titleY, content);
        drawGreeterEdge(cr, o, content);
        drawField(cr, o, t, o.w * 0.5f - kFieldW * 0.5f + shakeX, fieldY, content, wrongGlow, busy ? 0.35f + 0.35f * breath : 1.0f);
        for (int i = 0; i < 3; ++i) {
            const Output::Text &x = o.status[i];
            float alpha = clamp01(content * g.statusLevel[i] * kStatusAlpha);
            blit(cr, x.img, std::lround(o.w * 0.5f - x.w * 0.5f), std::lround(hintY), x.w, x.h, alpha);
        }

        float cometAlpha = content * comet;
        if (cometAlpha > 0) {
            Dot dots[kTrail];
            layoutComet(dots, t - g.verifyStart, cx, cy, kRingRadius * ringScale, cometAlpha);
            for (const Dot &d : dots) blitCentered(cr, o.dot, d.x, d.y, d.size, d.alpha);
        }

        const float originX = cx - ringSize * 0.5f, originY = cy - ringSize * 0.5f;
        const float k = ringScale / o.artScale;
        for (const Flash &f : g.flashes) {
            const Arc &arc = arcFor(o, f.palette, f.slot);
            float age = t - f.start;
            float fade = 1.0f - clamp01(age / kFlashLife);
            float alpha = std::min(1.0f, age / 0.04f) * fade * fade * content;
            blit(cr, arc.image, originX + arc.x * k, originY + arc.y * k, arc.w * k, arc.h * k, clamp01(alpha));
        }

        // The reveal: the desktop shows through the hole (the core draws it
        // under us), its edge lit while it moves.
        if (holePath(cr, o.w, o.h, hole)) {
            cairo_save(cr);
            cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
            cairo_fill_preserve(cr);
            cairo_restore(cr);
            const float rim = (1.0f - hole) * std::min(1.0f, hole * 8.0f);
            cairo_set_line_width(cr, 7.0);
            setSource(cr, p.focus, 0.16f * rim);
            cairo_stroke_preserve(cr);
            cairo_set_line_width(cr, 1.75);
            setSource(cr, mix(p.focus, {255, 255, 255}, p.dark ? 0.3f : 0.0f), 0.7f * rim);
            cairo_stroke(cr);
        }
    }

    cairo_destroy(cr);
    cairo_surface_flush(target);
    cairo_surface_destroy(target);

    // Opaque once the opening reveal has closed (the core then covers the
    // screen and confirms the lock); see-through again for the unlock's.
    const bool opaque = hole <= 0.0f && g.phase != Phase::Unlocking;
    if (opaque != o.opaque) {
        if (opaque) {
            wl_region *r = wl_compositor_create_region(g.compositor);
            wl_region_add(r, 0, 0, o.w, o.h);
            wl_surface_set_opaque_region(o.surface, r);
            wl_region_destroy(r);
        } else {
            wl_surface_set_opaque_region(o.surface, nullptr);
        }
        o.opaque = opaque;
    }
    if (o.viewport) wp_viewport_set_destination(o.viewport, o.w, o.h);
    else wl_surface_set_buffer_scale(o.surface, std::max(1, static_cast<int>(std::lround(s))));
    wl_surface_attach(o.surface, b->wl, 0, 0);
    wl_surface_damage_buffer(o.surface, 0, 0, pw, ph);
    b->busy = true;
    requestFrame(o);
    wl_surface_commit(o.surface);
}

// One tick: the status crossfade and expired flashes; true while anything moves.
bool tick(float t) {
    g.flashes.erase(std::remove_if(g.flashes.begin(), g.flashes.end(), [t](const Flash &f) { return t - f.start >= kFlashLife; }),
                    g.flashes.end());
    const bool busy = g.phase == Phase::Verifying || g.phase == Phase::Waiting;
    const float wants[3] = {!busy && !g.showWrong ? 1.0f : 0.0f, busy ? 1.0f : 0.0f, !busy && g.showWrong ? 1.0f : 0.0f};
    const float step = std::clamp((t - g.statusT) / kStatusFade, 0.0f, 1.0f);
    g.statusT = t;
    bool statusMoving = false;
    auto approach = [&](float &level, float want) {
        float d = want - level;
        level = std::fabs(d) <= step ? want : level + (d > 0 ? step : -step);
        statusMoving |= level != want;
    };
    for (int i = 0; i < 3; ++i) approach(g.statusLevel[i], wants[i]);
    approach(g.focusLevel, busy || !g.dots.empty() ? 1.0f : 0.0f);
    // (A PIN of known length shows its empty slots instead.)
    const bool pinSlots = g.pinMode && g.pinLength > 0;
    approach(g.placeholderLevel,
             !busy && !pinSlots && g.dots.empty() && t - g.clearStart >= kClearDip * 0.5f && t - g.poppedAt >= kDotPop ? 1.0f : 0.0f);
    const bool dotsMoving = (!g.dots.empty() && t - g.dots.back() < kDotPop) || t - g.poppedAt < kDotPop;
    // The opening reveal's last frame (the one that says opaque, so the core
    // covers the screen and confirms the lock) must be drawn, not skipped.
    const bool opening = g.phase != Phase::Unlocking &&
                         std::any_of(g.outputs.begin(), g.outputs.end(), [](const auto &o) { return o->configured && !o->opaque; });
    return statusMoving || dotsMoving || opening || g.introStart < 0 || t - g.introStart < introDuration() || g.phase != Phase::Input ||
           !g.flashes.empty() || t - g.wrongStart < kWrongDuration || t - g.clearStart < kClearDip || t - g.verifyEnd < kCometFade;
}

void redrawAll() {
    const float t = g.now();
    tick(t);
    for (auto &o : g.outputs) draw(*o, t);
}

void frameDone(void *data, wl_callback *cb, uint32_t) {
    auto *o = static_cast<Output *>(data);
    wl_callback_destroy(cb);
    o->frame = nullptr;
    const float t = g.now();
    if (tick(t) || o->redraw) draw(*o, t);
}
const wl_callback_listener kFrameListener = {frameDone};

void requestFrame(Output &o) {
    o.frame = wl_surface_frame(o.surface);
    o.frameAt = g.now();
    wl_callback_add_listener(o.frame, &kFrameListener, &o);
}

// ---- the flow ---------------------------------------------------------------------

void ipcSend(const std::string &line) {
    if (g.ipc < 0) return;
    const std::string l = line + "\n";
    if (send(g.ipc, l.data(), l.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(l.size())) {
        close(g.ipc);
        g.ipc = -1;
    }
}

// The session unlocks now and the reveal opens over the desktop (the core
// keeps drawing our surfaces until we destroy them). Only once `locked`
// came: before it, unlock_and_destroy is a protocol error.
void startReveal() {
    if (g.unlocked || !g.locked || !g.session) return;
    ext_session_lock_v1_unlock_and_destroy(g.session);
    g.session = nullptr;
    g.unlocked = true;
    g.revealStart = g.now();
}

void beginUnlock(int code) {
    if (g.phase == Phase::Unlocking) return;
    g.exitCode = code;
    g.phase = Phase::Unlocking;
    if (!g.password.empty()) explicit_bzero(g.password.data(), g.password.size());
    g.password.clear();
    startReveal();
    redrawAll();
}

// The field's dots go (fading where they were).
void clearDots() {
    g.clearedDots = g.dots.size();
    g.dots.clear();
    g.clearStart = g.now();
}

// The theme changed (the file, or the compositor's light/dark): new art.
void reloadTheme() {
    loadTheme();
    g.themeStamp = themeStamp();
    g.clockText = clockNow();
    ++g.themeGen;
    redrawAll();
}

// Past the password: a plain lock goes, a switch asks for the swap.
void authenticated() {
    if (!g.switching) {
        beginUnlock(0);
        return;
    }
    g.phase = Phase::Waiting;
    g.busyText = "Switching to " + g.switchName + "…";
    if (g.ipc < 0) {
        g.wrongText = "Couldn't reach the compositor";
        g.phase = Phase::Input;
        g.showWrong = true;
        g.wrongStart = g.now();
        g.failAt = g.now() + kFailHold;
        return;
    }
    ipcSend("SWITCH_READY " + std::to_string(g.switchUid));
    redrawAll();
}

// The helper's "ERR wait <s>" (too many wrong passwords): how long, for the message.
std::atomic<int> g_helperWait{0};

bool helperUnlock(const std::string &name, std::string password) {
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;
    timeval tv{kUnlockTimeoutMs / 1000, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const char *path = getenv("MYSHELL_USER_SWITCH_SOCKET");
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path && *path ? path : "/run/myshell/user-switch.sock");
    bool ok = false;
    if (connect(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0) {
        std::string req = "UNLOCK " + name + " " + password + "\n";
        ok = send(s, req.data(), req.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(req.size());
        explicit_bzero(req.data(), req.size());
        char reply[64] = {};
        ok = ok && recv(s, reply, sizeof(reply) - 1, 0) >= 2 && strncmp(reply, "OK", 2) == 0;
        if (!ok && strncmp(reply, "ERR wait ", 9) == 0) g_helperWait = atoi(reply + 9);
    }
    explicit_bzero(password.data(), password.size());
    close(s);
    return ok;
}

void startAuth() {
    if (pipe2(g.authPipe, O_CLOEXEC | O_NONBLOCK) != 0) return;
    std::string password(g.password);
    explicit_bzero(g.password.data(), g.password.size());
    g.password.clear();
    g.authWasPin = g.pinMode;
    const bool pin = g.pinMode, own = g.ownAccount();
    const std::string name = g.switching ? g.switchName : g.activeName;
    const int fd = g.authPipe[1];
    const std::string pinFile = g.pinFile();
    g.authThread = std::thread([password = std::move(password), pin, own, name, fd, pinFile]() mutable {
        bool ok = pin ? lockpin::checkAt(password, pinFile) : own ? lockpin::checkOwnPassword(password) : helperUnlock(name, password);
        explicit_bzero(password.data(), password.size());
        char byte = ok ? 1 : 0;
        ssize_t n;
        do n = write(fd, &byte, 1);
        while (n < 0 && errno == EINTR);
    });
}

void finishAuth(bool ok) {
    if (g.authThread.joinable()) g.authThread.join();
    for (int &p : g.authPipe) {
        if (p >= 0) close(p);
        p = -1;
    }
    const float t = g.now();
    g.verifyEnd = t;
    if (ok) {
        authenticated();
        return;
    }
    if (g.authWasPin) {
        if (++g.pinFailures >= kPinTries) {
            g.wrongText = "Incorrect PIN — enter your password";
            g.pinMode = false;
        } else {
            g.wrongText = "Incorrect PIN — try again";
        }
    } else if (const int wait = g_helperWait.exchange(0); wait > 0) {
        g.wrongText = "Too many tries — wait " + std::to_string(wait) + " s";
    } else {
        g.wrongText = "Incorrect password — try again";
    }
    g.phase = Phase::Input;
    g.showWrong = true;
    g.wrongStart = t;
    clearDots();
    redrawAll();
}

// ---- the fingerprint reader -------------------------------------------------------------

// It unlocks this account's own lock, once the screen is locked: not the greeter (whose tiles are
// other people), not a switch to another account.
bool fingerEligible() {
    return g.locked && !g.greeter && !g.switching && g.prompt && g.ownAccount() && !g.fingerGone && g.phase != Phase::Unlocking &&
           g.failAt < 0;
}

// Each loop: the verify runs while it's eligible, scanning until kFingerTries misses.
void syncFinger() {
    const bool want = fingerEligible() && g.now() >= g.fingerRetryAt;
    if (want && !g.finger.running()) {
        g.finger.start(fprint::Worker::Op::Verify);
    } else if (!fingerEligible() && g.finger.running()) {
        g.finger.stop();
        g.fingerScanning = false;
        g.fingerMisses = 0;  // a new chance when it's this account's lock again
        redrawAll();
    }
    if (g.finger.running()) g.finger.setScanning(g.fingerMisses < kFingerTries);
}

void fingerStatus(const std::string &r) {
    if (r == "verify-match") {
        if (g.phase != Phase::Input || !fingerEligible()) return;
        g.fingerScanning = false;
        g.showWrong = false;
        g.verifyStart = g.verifyEnd = g.now();
        g.flashes.clear();
        authenticated();
        return;
    }
    if (g.phase != Phase::Input) return;
    if (r == "verify-no-match") {
        g.wrongText = ++g.fingerMisses >= kFingerTries ? "Fingerprint not recognised \xe2\x80\x94 enter your password"
                                                       : "Fingerprint not recognised \xe2\x80\x94 try again";
        g.wrongStart = g.now();
    } else {
        std::string text = fprint::statusText(r, g.fingerSwipe);
        if (text.empty()) return;
        g.wrongText = std::move(text);  // a scan to repeat: said, without the shake
    }
    g.showWrong = true;
}

void fingerEvents() {
    for (fprint::Event &e : g.finger.take()) {
        switch (e.kind) {
        case fprint::Event::Device:
            g.fingerSwipe = e.scanType == "swipe";
            break;
        case fprint::Event::NoDevice:
        case fprint::Event::Error:
            if (e.error == "net.reactivated.Fprint.Error.AlreadyInUse") {
                g.fingerRetryAt = g.now() + 5.0f;
            } else {
                g.fingerGone = true;
                if (e.error != "net.reactivated.Fprint.Error.NoSuchDevice" && e.error != "net.reactivated.Fprint.Error.NoEnrolledPrints" &&
                    e.error != "org.freedesktop.DBus.Error.ServiceUnknown")
                    fprintf(stderr, "myshell-lock: fingerprint: %s (%s)\n", fprint::errorText(e.error, e.message).c_str(), e.error.c_str());
            }
            g.fingerScanning = false;
            break;
        case fprint::Event::Scanning:
            g.fingerScanning = e.done;
            break;
        case fprint::Event::Status:
            fingerStatus(e.result);
            break;
        case fprint::Event::Finished:
            g.fingerScanning = false;
            break;
        case fprint::Event::Fingers:
            break;
        }
    }
    redrawAll();
}

void addFlash(PaletteIdx p) {
    std::uniform_int_distribution<int> dist(0, kArcSlots - 1);
    int slot = dist(g.rng);
    for (int tries = 0; g.lastSlot >= 0 && tries < 8; ++tries) {
        int gap = std::abs(slot - g.lastSlot);
        if (std::min(gap, kArcSlots - gap) > 2) break;
        slot = dist(g.rng);
    }
    g.lastSlot = slot;
    if (g.flashes.size() >= kMaxFlashes) g.flashes.erase(g.flashes.begin());
    g.flashes.push_back({slot, p, g.now()});
}

void clearPassword() {
    if (!g.password.empty()) explicit_bzero(g.password.data(), g.password.size());
    g.password.clear();
    g.showWrong = false;
    g.flashes.clear();
    clearDots();
}

void selectAccount(int i);

void submit() {
    // The greeter never unlocks into the compositor's own account: a person's tile only.
    if (g.greeter && g.targetUid() == getuid()) {
        g.wrongText = g.accounts.empty() ? "No accounts to sign in to" : "Pick an account";
        g.showWrong = true;
        g.wrongStart = g.now();
        clearPassword();
        redrawAll();
        return;
    }
    if (g.switching && !g.prompt && g.tilesShown()) {  // a remembered account: no password
        g.verifyStart = g.now();
        authenticated();
        return;
    }
    if (g.password.empty()) return;
    g.phase = Phase::Verifying;
    g.busyText = "Verifying…";
    g.showWrong = false;
    g.verifyStart = g.now();
    g.flashes.clear();
    startAuth();
}

void handleKey(uint32_t keycode) {
    if (g.phase != Phase::Input || !g.xkbState || g.failAt >= 0) return;
    const xkb_keysym_t sym = xkb_state_key_get_one_sym(g.xkbState, keycode);
    const bool ctrl = xkb_state_mod_name_is_active(g.xkbState, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    switch (sym) {
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        submit();
        return;
    case XKB_KEY_BackSpace:
        if (g.password.empty()) {
            clearPassword();
        } else {
            while (!g.password.empty() && (static_cast<unsigned char>(g.password.back()) & 0xC0) == 0x80) g.password.pop_back();
            if (!g.password.empty()) g.password.pop_back();
            if (!g.dots.empty()) g.dots.pop_back();
            g.poppedAt = g.now();
            g.showWrong = false;
            addFlash(PaletteBackspace);
        }
        return;
    case XKB_KEY_Tab:
    case XKB_KEY_ISO_Left_Tab:
        if (g.pinOffered() || g.pinMode) {
            g.pinMode = !g.pinMode && g.pinOffered();
            clearPassword();
        }
        return;
    case XKB_KEY_Left:
    case XKB_KEY_Right:
        if (g.tilesShown() && g.password.empty()) {
            const int n = static_cast<int>(g.accounts.size());
            selectAccount(((g.selected < 0 ? 0 : g.selected) + (sym == XKB_KEY_Right ? 1 : n - 1)) % n);
        }
        return;
    case XKB_KEY_Escape:
        if (g.powerOpen) {
            g.powerOpen = false;
            break;
        }
        if (g.greeter && g.activeUid == getuid()) {  // nobody on screen: nothing to go back to
            clearPassword();
            return;
        }
        if (g.password.empty() && g.switching && g.tilesShown()) {  // back to the account on screen
            for (size_t i = 0; i < g.accounts.size(); ++i)
                if (g.accounts[i].uid == g.activeUid) selectAccount(static_cast<int>(i));
            return;
        }
        if (g.password.empty() && g.switching) {
            beginUnlock(2);  // a switch prompt guards nothing
            return;
        }
        clearPassword();
        return;
    default:
        break;
    }
    if (ctrl && (sym == XKB_KEY_u || sym == XKB_KEY_U)) {
        clearPassword();
        return;
    }
    char buf[64];
    int len = xkb_state_key_get_utf8(g.xkbState, keycode, buf, sizeof(buf));
    const bool typed = len > 0 && len < static_cast<int>(sizeof(buf)) && static_cast<unsigned char>(buf[0]) >= 0x20 && buf[0] != 0x7f;
    if (typed && g.pinMode && (len != 1 || buf[0] < '0' || buf[0] > '9' || g.password.size() >= kMaxPin)) {
        explicit_bzero(buf, sizeof(buf));
        g.clearedDots = 0;  // the ring dips; the dots stay
        g.clearStart = g.now();
        return;
    }
    if (typed && g.password.size() + len <= kMaxPassword) {
        g.password.append(buf, len);
        g.dots.push_back(g.now());
        g.showWrong = false;
        const bool caps = xkb_state_mod_name_is_active(g.xkbState, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0;
        addFlash(caps ? PaletteCaps : PaletteKey);
        if (g.pinMode && g.pinLength && g.password.size() == g.pinLength) submit();
    }
    explicit_bzero(buf, sizeof(buf));
}

// The account tiles from EVENT:USERS (the plugin's usersJson()).
void usersLine(const std::string &json) {
    const stillwater::json::Value v = stillwater::json::parse(json);
    if (!v.isObject()) return;
    const stillwater::json::Value *users = v.get("users");
    if (!users || !users->isArray()) return;
    g.accounts.clear();
    for (const auto &u : users->a) {
        Lock::Account a;
        a.name = u.str("name");
        a.display = u.str("display");
        a.uid = static_cast<uint32_t>(u.num("uid"));
        const auto *un = u.get("unlocked");
        a.unlocked = un && un->b;
        if (g.greeter && a.uid == getuid()) continue;  // the compositor's own account: no tile
        if (!a.name.empty()) g.accounts.push_back(a);
    }
    g.activeUid = static_cast<uint32_t>(v.num("activeUid", getuid()));
    g.activeName = v.str("active");
    const auto *rem = v.get("remember");
    g.remember = rem && rem->b;
    if (g.phase == Phase::Input && g.password.empty() && !g.switching)
        for (size_t i = 0; i < g.accounts.size(); ++i)
            if (g.accounts[i].uid == g.activeUid) g.selected = static_cast<int>(i);
    // The greeter with nobody on screen: the first person's tile (there is no "unlock" to go to).
    if (g.greeter && g.activeUid == getuid() && g.phase == Phase::Input && g.password.empty() && !g.accounts.empty() &&
        (!g.switching || g.selected < 0)) {
        selectAccount(0);
        return;
    }
    // The account on screen isn't ours: its own password unlocks (no PIN: the PIN is ours).
    if (g.pinFile().empty()) g.pinMode = false;
    g.title = g.ownAccount() || g.activeName.empty() ? g.title : "Locked \xc2\xb7 " + g.activeName;
    redrawAll();
}

// A tile picked: the account on screen unlocks, another is switched to.
void selectAccount(int i) {
    if (i < 0 || i >= static_cast<int>(g.accounts.size())) return;
    g.selected = i;
    const Lock::Account &a = g.accounts[static_cast<size_t>(i)];
    if (a.uid == g.activeUid) {
        g.switching = false;
        g.prompt = true;
        g.title = a.uid == getuid() ? "Locked" : "Locked \xc2\xb7 " + (a.display.empty() ? a.name : a.display);
    } else {
        g.switching = true;
        g.switchName = a.name;
        g.switchUid = a.uid;
        g.prompt = g.greeter || !(g.remember && a.unlocked);
        const std::string who = a.display.empty() ? a.name : a.display;
        // The greeter with nobody on screen signs in (or back in); a person's lock switches.
        if (g.greeter && g.activeUid == getuid()) g.title = (a.unlocked ? "Welcome back, " : "Sign in as ") + who;
        else g.title = "Switch to " + who + (g.prompt ? "" : " \xc2\xb7 Enter");
    }
    g.pinFailures = 0;
    g.pinMode = g.prompt && g.pinOffered();
    g.pinLength = lockpin::lengthAt(g.pinFile());
    clearPassword();
    redrawAll();
}

void ipcLine(const std::string &line) {
    if (line.rfind("EVENT:USERS ", 0) == 0) {
        usersLine(line.substr(12));
    } else if (line.rfind("EVENT:DARK ", 0) == 0) {
        setDarkOverride(line.size() > 11 && line[11] == '1' ? 1 : 0);
        reloadTheme();
    } else if (line == "SWITCH_GO" && g.phase == Phase::Waiting) {
        beginUnlock(0);
    } else if (line.rfind("SWITCH_FAIL", 0) == 0 && g.phase == Phase::Waiting) {
        g.wrongText = line.size() > 12 ? line.substr(12) : "The switch failed";
        g.phase = Phase::Input;
        g.verifyEnd = g.wrongStart = g.now();
        g.showWrong = true;
        // A switch from the tiles fails back to the lock (still locked); a switch prompt goes.
        if (!g.tilesShown()) g.failAt = g.now() + kFailHold;
        redrawAll();
    } else if (line == "LOCK_REAL" && g.switching && g.phase != Phase::Waiting && g.phase != Phase::Unlocking) {
        // The idle lock fired over a switch prompt: this is the lock now.
        g.switching = false;
        g.title = "Locked";
        g.pinFailures = 0;
        g.pinMode = g.pinOffered();
        g.pinLength = lockpin::lengthAt(g.pinFile());
        if (g.phase == Phase::Verifying && g.authThread.joinable()) g.authWasPin = false;  // its answer is for the old target
        clearPassword();
        g.switchArg = false;
        ipcSend("LIST_USERS");  // the tiles, now that it's the real lock
        redrawAll();
    }
}

// ---- Wayland listeners ----------------------------------------------------------------

void kbKeymap(void *, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
        close(fd);
        return;
    }
    void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    xkb_keymap *km = xkb_keymap_new_from_string(g.xkb, static_cast<const char *>(map), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    if (!km) return;
    if (g.xkbState) xkb_state_unref(g.xkbState);
    if (g.keymap) xkb_keymap_unref(g.keymap);
    g.keymap = km;
    g.xkbState = xkb_state_new(km);
}
void kbEnter(void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {}
void kbLeave(void *, wl_keyboard *, uint32_t, wl_surface *) {}
void kbKey(void *, wl_keyboard *, uint32_t, uint32_t, uint32_t key, uint32_t state) {
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
    handleKey(key + 8);
    redrawAll();
}
void kbModifiers(void *, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t group) {
    if (g.xkbState) xkb_state_update_mask(g.xkbState, dep, lat, lck, 0, 0, group);
}
void kbRepeat(void *, wl_keyboard *, int32_t, int32_t) {}
const wl_keyboard_listener kKeyboardListener = {kbKeymap, kbEnter, kbLeave, kbKey, kbModifiers, kbRepeat};

// The pointer: only the greeter's power button and menu take clicks.
void powerAction(int i) {
    static const char *kWhat[3] = {"suspend", "reboot", "off"};
    g.powerOpen = false;
    ipcSend(std::string("POWER ") + kWhat[i]);
}
void pointerHover() {
    const int was = g.powerHover;
    g.powerHover = -1;
    if (Output *o = g.pointerOn; o && g.greeter) {
        if (powerButton(*o).in(g.px, g.py)) g.powerHover = 3;
        else if (g.powerOpen)
            for (int i = 0; i < 3; ++i)
                if (powerRow(*o, i).in(g.px, g.py)) g.powerHover = i;
    }
    if (g.powerHover != was) redrawAll();
}
void ptrEnter(void *, wl_pointer *, uint32_t, wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    g.pointerOn = nullptr;
    for (auto &o : g.outputs)
        if (o->surface == s) g.pointerOn = o.get();
    g.px = wl_fixed_to_double(x), g.py = wl_fixed_to_double(y);
    pointerHover();
}
void ptrLeave(void *, wl_pointer *, uint32_t, wl_surface *) {
    g.pointerOn = nullptr;
    pointerHover();
}
void ptrMotion(void *, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) {
    g.px = wl_fixed_to_double(x), g.py = wl_fixed_to_double(y);
    pointerHover();
}
void ptrButton(void *, wl_pointer *, uint32_t, uint32_t, uint32_t, uint32_t state) {
    if (state != WL_POINTER_BUTTON_STATE_PRESSED || !g.greeter || !g.pointerOn) return;
    if (g.phase == Phase::Unlocking) return;
    if (g.powerHover == 3) g.powerOpen = !g.powerOpen;
    else if (g.powerOpen && g.powerHover >= 0) powerAction(g.powerHover);
    else g.powerOpen = false;  // a click anywhere else closes it
    pointerHover();
    redrawAll();
}
void ptrAxis(void *, wl_pointer *, uint32_t, uint32_t, wl_fixed_t) {}
void ptrFrame(void *, wl_pointer *) {}
void ptrAxisSource(void *, wl_pointer *, uint32_t) {}
void ptrAxisStop(void *, wl_pointer *, uint32_t, uint32_t) {}
void ptrAxisDiscrete(void *, wl_pointer *, uint32_t, int32_t) {}
const wl_pointer_listener kPointerListener = {ptrEnter, ptrLeave, ptrMotion, ptrButton, ptrAxis, ptrFrame, ptrAxisSource, ptrAxisStop, ptrAxisDiscrete};

void seatCaps(void *, wl_seat *seat, uint32_t caps) {
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !g.pointer) {
        g.pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(g.pointer, &kPointerListener, nullptr);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !g.keyboard) {
        g.keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(g.keyboard, &kKeyboardListener, nullptr);
    }
}
void seatName(void *, wl_seat *, const char *) {}
const wl_seat_listener kSeatListener = {seatCaps, seatName};

void outGeometry(void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *, const char *, int32_t) {}
void outMode(void *, wl_output *, uint32_t, int32_t, int32_t, int32_t) {}
void outDone(void *, wl_output *) {}
void outScale(void *data, wl_output *, int32_t factor) { static_cast<Output *>(data)->intScale = std::max(1, factor); }
void outName(void *, wl_output *, const char *) {}
void outDescription(void *, wl_output *, const char *) {}
const wl_output_listener kOutputListener = {outGeometry, outMode, outDone, outScale, outName, outDescription};

void fracPreferred(void *data, wp_fractional_scale_v1 *, uint32_t scale120) {
    auto *o = static_cast<Output *>(data);
    o->fracScale = scale120 / 120.0;
    redrawAll();
}
const wp_fractional_scale_v1_listener kFractionalListener = {fracPreferred};

void lockSurfaceConfigure(void *data, ext_session_lock_surface_v1 *s, uint32_t serial, uint32_t w, uint32_t h) {
    auto *o = static_cast<Output *>(data);
    ext_session_lock_surface_v1_ack_configure(s, serial);
    o->w = static_cast<int>(w);
    o->h = static_cast<int>(h);
    o->configured = true;
    o->opaque = false;  // re-sent at the new size
    if (o->frame) {  // a resize: draw now, not after the frame in flight
        wl_callback_destroy(o->frame);
        o->frame = nullptr;
    }
    draw(*o, g.now());
}
const ext_session_lock_surface_v1_listener kLockSurfaceListener = {lockSurfaceConfigure};

void makeLockSurface(Output &o) {
    if (!g.session || o.surface) return;
    o.surface = wl_compositor_create_surface(g.compositor);
    if (g.viewporter) o.viewport = wp_viewporter_get_viewport(g.viewporter, o.surface);
    if (g.fractionalManager && g.viewporter) {
        o.fractional = wp_fractional_scale_manager_v1_get_fractional_scale(g.fractionalManager, o.surface);
        wp_fractional_scale_v1_add_listener(o.fractional, &kFractionalListener, &o);
    }
    o.lockSurface = ext_session_lock_v1_get_lock_surface(g.session, o.surface, o.wl);
    ext_session_lock_surface_v1_add_listener(o.lockSurface, &kLockSurfaceListener, &o);
}

void sessionLocked(void *, ext_session_lock_v1 *) {
    g.locked = true;
    if (g.daemonize) {
        g.daemonize = false;
        const pid_t pid = fork();
        if (pid > 0) _exit(0);  // the screen is locked: the asker may go on
        if (pid == 0) setsid();
    }
    if (g.phase == Phase::Unlocking) startReveal();  // asked before the lock was confirmed
    else if (g.switching && !g.prompt) authenticated();
}
void sessionFinished(void *, ext_session_lock_v1 *) {
    // Refused (already locked) or taken away: nothing of ours is on screen.
    if (!g.locked) g.refused = true;
    g.exitCode = g.locked ? g.exitCode : 3;
}
const ext_session_lock_v1_listener kSessionListener = {sessionLocked, sessionFinished};

void registryGlobal(void *, wl_registry *r, uint32_t name, const char *iface, uint32_t version) {
    const std::string i = iface;
    if (i == wl_compositor_interface.name) {
        g.compositor = static_cast<wl_compositor *>(wl_registry_bind(r, name, &wl_compositor_interface, std::min(version, 4u)));
    } else if (i == wl_shm_interface.name) {
        g.shm = static_cast<wl_shm *>(wl_registry_bind(r, name, &wl_shm_interface, 1));
    } else if (i == wl_seat_interface.name && !g.seat) {
        g.seat = static_cast<wl_seat *>(wl_registry_bind(r, name, &wl_seat_interface, std::min(version, 5u)));
        wl_seat_add_listener(g.seat, &kSeatListener, nullptr);
    } else if (i == wl_output_interface.name) {
        auto o = std::make_unique<Output>();
        o->lock = &g;
        o->name = name;
        o->wl = static_cast<wl_output *>(wl_registry_bind(r, name, &wl_output_interface, std::min(version, 4u)));
        wl_output_add_listener(o->wl, &kOutputListener, o.get());
        makeLockSurface(*o);
        g.outputs.push_back(std::move(o));
    } else if (i == ext_session_lock_manager_v1_interface.name) {
        g.manager = static_cast<ext_session_lock_manager_v1 *>(wl_registry_bind(r, name, &ext_session_lock_manager_v1_interface, 1));
    } else if (i == wp_viewporter_interface.name) {
        g.viewporter = static_cast<wp_viewporter *>(wl_registry_bind(r, name, &wp_viewporter_interface, 1));
    } else if (i == wp_fractional_scale_manager_v1_interface.name) {
        g.fractionalManager =
            static_cast<wp_fractional_scale_manager_v1 *>(wl_registry_bind(r, name, &wp_fractional_scale_manager_v1_interface, 1));
    }
}
void registryRemove(void *, wl_registry *, uint32_t name) {
    g.outputs.erase(std::remove_if(g.outputs.begin(), g.outputs.end(), [name](const auto &o) { return o->name == name; }), g.outputs.end());
}
const wl_registry_listener kRegistryListener = {registryGlobal, registryRemove};

int connectIpc() {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    const char *name = getenv("MYSHELL_WM_SOCKET");
    if (!runtime && !(name && name[0] == '/')) return -1;
    std::string path = name && *name ? (name[0] == '/' ? std::string(name) : std::string(runtime) + "/" + name) : std::string(runtime) + "/myshell-wm.sock";
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path.c_str());
    if (connect(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        close(s);
        return -1;
    }
    return s;
}

void usage() {
    fprintf(stderr, "usage: myshell-lock [--daemonize] [--switch NAME UID [--no-prompt]] [--title TEXT]\n");
    exit(64);
}

}  // namespace

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--daemonize" || a == "-f") g.daemonize = true;
        else if (a == "--no-prompt") g.prompt = false;
        else if (a == "--greeter") g.greeter = true;
        else if (a == "--title" && i + 1 < argc) g.title = argv[++i];
        else if (a == "--switch" && i + 2 < argc) {
            g.switching = true;
            g.switchArg = true;
            g.switchName = argv[++i];
            g.switchUid = static_cast<uint32_t>(strtoul(argv[++i], nullptr, 10));
        } else usage();
    }
    if (!g.prompt && !g.switching) usage();
    clock_gettime(CLOCK_MONOTONIC, &g.start);
    g.password.reserve(kMaxPassword + 8);
    loadTheme();
    g.themeStamp = themeStamp();
    g.pinMode = g.prompt && g.pinOffered();
    g.pinLength = lockpin::lengthAt(g.pinFile());
    g.placeholderLevel = g.pinMode && g.pinLength ? 0.0f : 1.0f;
    if (!g.prompt) {
        g.phase = Phase::Waiting;
        g.verifyStart = 0;
        g.busyText = "Switching to " + g.switchName + "…";
    }

    g.display = wl_display_connect(nullptr);
    if (!g.display) {
        fprintf(stderr, "myshell-lock: no Wayland display\n");
        return 1;
    }
    g.registry = wl_display_get_registry(g.display);
    wl_registry_add_listener(g.registry, &kRegistryListener, nullptr);
    wl_display_roundtrip(g.display);
    if (!g.compositor || !g.shm || !g.manager) {
        fprintf(stderr, "myshell-lock: the compositor offers no ext-session-lock (or no shm)\n");
        return 1;
    }
    g.ipc = connectIpc();
    ipcSend("HELLO lock " + std::to_string(getpid()));
    ipcSend("GET_DARK");  // EVENT:DARK: the compositor's light/dark
    if (!g.switchArg) ipcSend("LIST_USERS");  // EVENT:USERS: the account tiles

    g.session = ext_session_lock_manager_v1_lock(g.manager);
    ext_session_lock_v1_add_listener(g.session, &kSessionListener, nullptr);
    for (auto &o : g.outputs) makeLockSurface(*o);
    wl_display_roundtrip(g.display);

    const int wlFd = wl_display_get_fd(g.display);
    float themeCheck = 0;
    for (;;) {
        if (g.refused) {
            fprintf(stderr, "myshell-lock: the compositor refused the lock\n");
            return 3;
        }
        const float t = g.now();
        if (g.failAt >= 0 && t >= g.failAt) {
            g.failAt = -1;
            beginUnlock(1);
        }
        syncFinger();
        // The reveal has opened all the way: nothing of ours shows; go.
        if (g.phase == Phase::Unlocking && g.unlocked && t - g.revealStart >= palette().duration + 0.02f) break;
        if (t - themeCheck >= 1.0f) {
            themeCheck = t;
            if (themeStamp() != g.themeStamp) reloadTheme();
        }
        if (g.greeter && t - g.sysReadAt >= 5.0f) {  // the status row: battery, network
            g.sysReadAt = t;
            if (lockstatus::Status st = lockstatus::read(); !(st == g.sys)) {
                g.sys = std::move(st);
                redrawAll();
            }
        }
        if (std::string c = clockNow(); c != g.clockText) {
            g.clockText = std::move(c);
            redrawAll();
        }

        while (wl_display_prepare_read(g.display) != 0) wl_display_dispatch_pending(g.display);
        wl_display_flush(g.display);
        pollfd fds[4] = {{wlFd, POLLIN, 0}, {g.authPipe[0], POLLIN, 0}, {g.ipc, POLLIN, 0}, {g.finger.fd(), POLLIN, 0}};
        // Frame callbacks pace the animation; the timeout covers deadlines
        // (a failed switch's hold, the exit) and outputs without frames.
        const int timeout = g.phase == Phase::Unlocking || g.failAt >= 0 ? 16 : 1000;
        const int n = poll(fds, 4, timeout);
        if (n < 0 && errno != EINTR) {
            wl_display_cancel_read(g.display);
            break;
        }
        if (n > 0 && (fds[0].revents & POLLIN)) {
            if (wl_display_read_events(g.display) != 0) break;
        } else {
            wl_display_cancel_read(g.display);
        }
        if (wl_display_dispatch_pending(g.display) < 0) break;
        if (fds[1].revents & (POLLIN | POLLHUP)) {
            char ok = 0;
            const bool got = read(g.authPipe[0], &ok, 1) == 1;
            finishAuth(got && ok == 1);
        }
        if (fds[3].revents & POLLIN) fingerEvents();
        if (fds[2].revents & (POLLIN | POLLHUP)) {
            char buf[4096];
            ssize_t r = recv(g.ipc, buf, sizeof(buf), 0);
            if (r <= 0) {
                close(g.ipc);
                g.ipc = -1;
                if (g.phase == Phase::Waiting) ipcLine("SWITCH_FAIL The compositor's interface went away");
            } else {
                g.ipcIn.append(buf, static_cast<size_t>(r));
                size_t nl;
                while ((nl = g.ipcIn.find('\n')) != std::string::npos) {
                    ipcLine(g.ipcIn.substr(0, nl));
                    g.ipcIn.erase(0, nl + 1);
                }
            }
        }
        if (g.phase == Phase::Unlocking || g.failAt >= 0) {
            redrawAll();
        } else if (std::any_of(g.outputs.begin(), g.outputs.end(), [](const auto &o) { return frameStale(*o); }) && tick(g.now())) {
            // Moving, but waiting on a frame that isn't coming: draw anyway.
            for (auto &o : g.outputs) draw(*o, g.now());
        }
    }

    if (g.authThread.joinable()) g.authThread.join();
    g.finger.stop();  // the reader released
    // Unlocking but the reveal never ran (the loop left early): unlock now.
    if (g.phase == Phase::Unlocking) startReveal();
    g.outputs.clear();  // our surfaces go: the core stops drawing them
    wl_display_roundtrip(g.display);
    return g.exitCode;
}
