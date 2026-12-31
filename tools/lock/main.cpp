// myshell-lock: the session's lock screen and the user switch prompt, an
// ext-session-lock client (the original compositor drew it itself:
// compositor/src/lock_screen.cpp; the smithay core draws no roles).
//
//   myshell-lock [--daemonize] [--awake]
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
//   myshell-lock --greeter [--people] [--daemonize]
//       The compositor account's lock (docs/updates.md, phase 7): its UI is this screen.
//       That account has no tile and is never unlocked into; every tile is a person,
//       and each asks for its password (the helper), remembered or not. On a core that is the display
//       manager it looks like the lock screen of whoever is picked (wearLook).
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
// The look is a theme (docs/lock-themes.md), drawn by stillwater-lock-view (view.hpp, view.md), a process shut off from everything:
// it is told what its parts say (viewSync) and asks for things (viewAct). The keys, the password, the checks and unlocking stay
// here, so typing and Enter unlock whatever it shows. It is started again when it goes (viewFailed), from the second time with
// our own theme in place of theirs. Until its first picture (kViewWait), while it is gone, and once Escape was held for kEscapeFor,
// the lock draws a plain screen itself (draw): the time, the field, the accounts, the power menu. That one must always work.
//
// The eye in the field (or Ctrl+R) shows what was typed, until kRevealFor
// seconds without a key, Enter, or a clear; it is in no cached image, and
// goes to the view only while it is shown.
//
// Power (the button at the bottom right, or the power key; the key again
// sleeps): Sleep, Turn off the screen, Restart, Shut down, the last two asked
// twice. POWER and SCREEN_OFF / SCREEN_ON on myshell-wm.sock; it says that
// restarting closes apps, never which are open.
//
// Media: EVENT:LOCK_MEDIA (plugin/stillwater/ipc/lock_controls.cpp) tells the
// player on; it shows while it plays, and when it was paused from here.
// LOCK_MEDIA play|next|previous|goto <track> goes back.
//
// --awake ("Lock and stay awake"): the screens go off after kAwakeScreenOff
// seconds without input, and while the lock is up the idle ladder's suspend
// waits ($XDG_RUNTIME_DIR/myshell/suspend-hold-lock, data/stillwater-autostart).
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
// account), once the screen is locked. The hint line says to touch the reader; a match unlocks as
// the password does, a miss says so, and after kFingerTries misses the password is
// asked (the reader stays claimed, so a pam_fprintd in the PAM stack the password goes through finds it busy and lets it by).
//
// A face unlocks too (util/face.hpp: Visage's visaged over the system bus, its IR camera), on the
// same terms as the fingerprint: a look only on a key press (never when the screen locks: the face would undo the lock before you are gone; the pre-dim check is tools/face-presence), kFaceTries
// misses and then only the password. No daemon (or one restarting after a resume): tried again
// every kFaceRetry seconds for a minute, then on a key press. No faces enrolled: not tried again.
//
// Past the password with "which apps" asked for (show-apps), the phase is Open: still locked, the apps by name, until
// Enter or `unlock`; Escape, the screens going off, sleep or kOpenFor seconds without input lock it again.
//
// Exit: 0 unlocked, 2 cancelled, 1 failed (a switch that couldn't start),
// 3 the compositor refused the lock.

#include "art.hpp"
#include "glyphs.hpp"
#include "keyboard.hpp"
#include "lock_words.hpp"
#include "look.hpp"
#include "pin.hpp"
#include "status.hpp"
#include "view.hpp"
#include "util/face.hpp"
#include "util/fprint.hpp"
#include "util/account.hpp"
#include "util/json.hpp"
#include "util/config.hpp"
#include "util/login_look.hpp"
#include "util/machine_config.hpp"
#include "util/time_format.hpp"

#include "ext-session-lock-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"

#include <atomic>
#include <pwd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <linux/input-event-codes.h>
#include <map>
#include <memory>
#include <optional>
#include <poll.h>
#include <set>
#include <string>
#include <sys/prctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

using namespace lock;

namespace {

// Timeline, in seconds (lock_screen.cpp's). The intro, the exit and the
// reveal run on the theme's curve and duration (palette().duration).
constexpr float kClearDip = 0.35f;
constexpr float kShake = 0.5f;
constexpr float kWrongDuration = 1.6f;
constexpr float kPageAfter = 60.0f;  // nothing typed there: the page again
constexpr float kStatusFade = 0.25f;
constexpr float kStatusAlpha = 0.8f;
constexpr float kDotPop = 0.18f;         // a dot landing in (or leaving) the field
constexpr float kRevealFor = 10.0f;      // the shown password hides again
constexpr float kAwakeScreenOff = 30.0f;  // --awake: without input
constexpr float kScreenOffDelay = 0.7f;  // from asking: the click's own release mustn't wake it
constexpr float kAskAgainFor = 4.0f;     // Restart / Shut down wait for their second press
constexpr float kPowerKeyGap = 0.4f;     // a bounce of the power key
constexpr float kFailHold = 2.5f;        // a switch that failed: its message, then back
constexpr float kViewWait = 0.7f;         // for the view's first frame; then the plain screen
constexpr float kUsersWait = 0.4f;        // for who there is
constexpr float kCovered = 1.35f;        // the opening reveal is over by then (the core waits 1.5 s)
constexpr float kEscapeFor = 3.0f;       // held: the plain screen
constexpr float kOpenFor = 60.0f;        // Open without input: locked again
constexpr float kOldMinute = 0.12f;      // after a wake, the view's frame of an earlier minute is covered by then
constexpr size_t kMaxPassword = 1024;
constexpr size_t kMaxPin = 8;
constexpr int kPinTries = 2;
constexpr int kFingerTries = 5;
constexpr int kFaceTries = 3;
constexpr float kFaceRetry = 5.0f;
constexpr float kFaceRetryFor = 60.0f;
constexpr int kUnlockTimeoutMs = 120000;  // the helper may open their session

// Layout, logical px: the clock and the date in the sky, and at the bottom the
// title, the field, the hint line.
constexpr float kClockMid = 0.24f;       // the clock's middle, of the height
constexpr float kDatePx = 18.0f;
constexpr int kClockWeight = 200;        // thin (Pango's ultralight)
constexpr float kBottomPad = 72.0f;      // the hint line's bottom from the screen's
constexpr float kTitlePx = 18.0f;
constexpr float kFieldGap = 14.0f;       // title to field
constexpr float kFieldW = 288.0f, kFieldH = 46.0f;
constexpr float kFieldPad = 22.0f, kEyeW = 46.0f;
constexpr float kDotSize = 9.0f, kDotPitch = 16.0f;
constexpr float kHintGap = 14.0f;        // field to hint line
constexpr float kHintPx = 13.0f;

enum class Phase { Input, Verifying, Waiting, Unlocking, Open };
struct Buffer {
    wl_buffer *wl = nullptr;
    void *data = nullptr;
    size_t size = 0;
    int w = 0, h = 0;
    bool busy = false;
};

struct Box {
    float x = 0, y = 0, w = 0, h = 0;
    bool in(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};
// What a click (or the menu's keys) can act on.
enum HitId {
    HitNone = -1,
    HitPower = 1, HitEye, HitField,
    HitSwitch,         // to the login screen, which has everybody (g.canSwitch)
    HitBack,           // the people page's: to the desk it was opened from
    HitMenu,           // the menu's own ground: a click there does nothing
    HitMenuRow = 10,   // + PowerRow
    HitAccount = 100,  // + the account's index
};
enum PowerRow { RowSleep, RowScreenOff, RowRestart, RowOff, PowerRows };
struct Hit {
    Box box;
    int id;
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
    int32_t atX = 0, atY = 0;  // the main monitor is at 0,0
    int w = 0, h = 0;      // logical
    bool configured = false;
    wl_callback *frame = nullptr;
    float frameAt = 0;     // when `frame` was asked for
    bool redraw = false;   // a redraw was asked for while `frame` was out: drawn when it comes back
    Buffer buffers[2];
    bool opaque = false;   // the opaque region set: the surface covers the output
    uint64_t viewSerial = 0;  // the view's frame on it (0: the lock's own drawing)
    bool viewTold = false;    // the view has this output's size
    float viewTurned = -100;  // the keyboard came or went: the last picture stays until the view has one that fits
    bool plain = false;       // the plain clock is up, waiting for the view's next frame
    // Rendered at `artScale` with the theme of `artGen`.
    float artScale = 0;
    int artGen = -1;
    struct Text {
        cairo_surface_t *img = nullptr;
        int w = 0, h = 0;
        std::string text;
    };
    Text clock, date, title, placeholder, status[3];
    std::map<std::string, Text> labels;  // the controls' texts, by what they are (label())
    std::vector<Text> tiles;  // per account: its initial, then its name
    std::vector<Hit> hits;  // what takes clicks, as last drawn; a later one is on top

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
    int lockedPipe = -1;  // its waiting parent's
    bool switching = false, prompt = true;
    std::string switchName;
    uint32_t switchUid = 0;
    std::string title = "Locked";
    // The account tiles (EVENT:USERS): the real lock only, with more than one account.
    struct Account {
        std::string name, display;
        uint32_t uid = 0;
        bool unlocked = false;
        bool here = false;  // signed in, on a core that is the display manager: their desktop waits
        bool kept = false;  // signed in, on the core before this one: it waits for their password
    };
    std::vector<Account> accounts;
    int selected = -1;
    uint32_t activeUid = getuid();  // the account on screen: what a plain unlock is for
    std::string activeName;
    bool remember = false;
    bool canSwitch = false;  // there is a login screen to go to (a core that is the display manager)
    bool greeter = false;  // --greeter: this account is the compositor's, not a person's
    lockstatus::Status sys;  // the battery; the greeter's network too
    float sysReadAt = -100;
    bool awake = false;      // --awake
    bool powerOpen = false;
    int dark = -1;           // EVENT:DARK
    bool away = false;       // EVENT:ON_SCREEN 0: somebody else has the screen (and the reader and the camera)
    float backAt = -100;
    // The greeter's: whose look is on, as their interface last gave it (util/login_look.hpp).
    uint32_t worn = 0;       // 0: nobody's
    std::string wornFile;    // which file of theirs
    int wornDark = -1;       // light or dark, as they have it
    int darkNow() const { return wornDark >= 0 ? wornDark : dark; }
    std::string wornHome;    // their small home folder ("": there is no look of theirs)
    // --people: the people page (drawPage), everybody on this computer. It is what the core that is the display manager shows
    // first; picking somebody who isn't signed in goes on to their login screen, somebody who is to their desk.
    bool people = false;
    bool page = false;       // it is up
    bool pageKnown = false;  // the first EVENT:USERS has come
    int pageAt = 0;          // the card the keys are on
    uint32_t from = 0;       // whose desk was on screen last
    std::string picturesTold;
    bool canPage() const {
        return people && !accounts.empty() && (accounts.size() > 1 || std::any_of(accounts.begin(), accounts.end(), [](const Account &a) { return a.here; }));
    }
    int fromAt() const {  // their card, if there is a desk to go back to
        for (size_t i = 0; i < accounts.size(); ++i)
            if (accounts[i].uid == from && accounts[i].here) return static_cast<int>(i);
        return -1;
    }
    int powerRow = -1;       // the row the keys are on
    int powerAsk = -1;       // a row waiting for its second press, until
    float powerAskUntil = 0;
    float powerKeyAt = -100, powerMenuAt = -100;
    int hover = HitNone;
    bool reveal = false;     // the typed password is shown
    float typedAt = -100;
    float inputAt = 0;       // the last key, button or motion
    float screenOffAt = -1;  // the screens were asked off then
    int64_t sleptMs = 0;     // CLOCK_BOOTTIME ahead of CLOCK_MONOTONIC: grows by each sleep
    float wokeAt = -100;
    // EVENT:LOCK_MEDIA.
    struct Media {
        std::string bus, title, artist, art;  // art: its cover's file
        std::string album, app;
        bool playing = false, previous = false, next = false, toggle = false, seek = false;
        int64_t positionUs = 0, lengthUs = 0;
        uint64_t stampMs = 0;  // CLOCK_MONOTONIC when positionUs was read
        struct Next { std::string id, title, artist; };
        std::vector<Next> upNext;
    } media;
    // What draws the screen, and what it was last told.
    View view;
    bool viewOn = false;      // it was started and hasn't failed
    float viewSince = 0;      // when it was
    int viewFails = 0;
    float viewAgainAt = -1;   // it is started again then
    bool viewPlain = false;   // their theme failed: ours, in their colours
    bool viewSent = false;    // sent away by Escape
    int viewMenu = -1;        // the output its open menu is on: that has the keys
    std::string viewRowOf;    // "power", "apps": which menu it is, and the entry the keys are on, from 1
    int viewRow = 0;
    // The keyboard on the screen (keyboard.hpp): on one output, which the rest makes room for.
    std::unique_ptr<Keyboard> keys;
    uint32_t keysOn = 0;     // that output's name, 0: it isn't there
    bool keysByMouse = false, keysShow = false, keysLeft = false, keysTop = false;  // input.conf
    bool ptrOnKeys = false, keysPad = false;
    // Fingers: one that isn't on the keyboard is a tap, or scrolls, or drags, as it goes.
    wl_touch *touch = nullptr;
    struct Finger { int id; uint32_t on; double x, y, lastY; enum { Down, Scrolls, Drags } does; };
    std::optional<Finger> finger1;
    std::map<int, uint32_t> keyFingers;
    std::map<int, std::pair<double, double>> keyAt;
    Output *mouseOn = nullptr;     // the mouse alone: pointerOn is whoever points
    double rawX = 0, rawY = 0;     // where it is on the keyboard
    bool byFinger = false;   // the last press was one
    uint32_t pressOn = 0;    // and on this output

    // The screen reader (lock_words.hpp): EVENT:READER.
    bool reader = false;
    int sayAgain = 0;         // counts: all of it is said again
    lockwords::Words words;
    std::string viewLook, viewFont, viewPage;
    std::set<std::string> viewArt;           // the pictures it has
    std::map<uint32_t, std::string> viewCards;  // whose look for their card, and which
    std::map<std::string, std::string> viewParts;
    bool appsWanted = false;  // the right password opens the list of apps
    struct Apps {
        int count = 0, windows = 0;
        struct App { std::string id, name, icon; int windows = 0; };
        std::vector<App> list;  // while Open only
    } apps;
    std::string armed;        // what waits for its second act: "<action> <target>"
    float armedUntil = 0;
    int presses = 0, tries = 0, powerKeys = 0;  // counted for the view: a change is an event
    float escapeAt = -1;      // Escape went down then
    float wantMinuteAt = -1;  // awake again: a frame of this minute is due
    std::string pausedHere;  // the player that was paused from the lock: its card stays
    // Someone's session is behind this lock (the greeter is also a person's lock while they're signed in).
    bool person() const { return !greeter || activeUid != getuid(); }
    bool appsOpen() const { return person() || std::any_of(accounts.begin(), accounts.end(), [](const auto &a) { return a.here || a.kept; }); }
    bool switchOffered() const { return canSwitch || (!page && canPage()); }
    bool mediaShown() const { return !media.bus.empty() && person() && (media.playing || media.bus == pausedHere); }
    wl_pointer *pointer = nullptr;
    Output *pointerOn = nullptr;
    float px = -1, py = -1;
    bool tilesShown() const { return (greeter ? !accounts.empty() : accounts.size() > 1) && !switchArg && !people; }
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
    bool pinUsable = false;  // one is set and may be tried (pinRefresh)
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
    std::string clockText, dateText;  // "HH:MM", local time
    int64_t themeStamp = 0;
    float failAt = -1;  // a failed switch unlocks at this time
    int exitCode = 0;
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

    // The face camera (Visage): one Verify at a time, started by syncFace.
    face::Worker face;
    bool faceGone = false;     // no faces enrolled, or not permitted: not tried again
    bool faceLooking = false;  // a Verify is out: the hint says so
    bool faceWant = false;     // a look is due (a key was pressed, a retry): never just because the lock came up
    int faceMisses = 0;
    float faceRetryAt = 0;     // the daemon was absent: the next try
    float faceAbsentSince = -1;

    float now() const {
        timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        return static_cast<float>(t.tv_sec - start.tv_sec) + static_cast<float>(t.tv_nsec - start.tv_nsec) / 1e9f;
    }
    // Whose PIN the field may take: ours, or (the greeter) a person's once they're signed in this
    // boot; "" when no PIN can be offered.
    std::string pinUser() const {
        if (ownAccount()) return lockpin::ownName();
        if (!greeter) return "";
        const uint32_t uid = targetUid();
        for (const auto &a : accounts)
            if (a.uid == uid && a.unlocked) return a.name;
        return "";
    }
    // Asks the service that keeps the PINs; when the lock comes up or its target changes.
    void pinRefresh() {
        const std::string user = pinUser();
        const lockpin::State st = user.empty() ? lockpin::State{} : lockpin::state(user);
        pinUsable = st.usable();
        pinLength = st.length;
        pinFailures = 0;
    }
    bool pinOffered() const { return pinUsable && pinFailures < kPinTries; }
    bool capsLock() const { return xkbState && xkb_state_mod_name_is_active(xkbState, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0; }
    std::string hintLine() const {
        std::string line;
        if (capsLock() && !pinMode) line = "Caps Lock is on";
        if (faceLooking) line = std::string("Looking for you\xe2\x80\xa6") + (line.empty() ? "" : " \xc2\xb7 ") + line;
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
    for (Text *x : {&clock, &date, &title, &placeholder, &status[0], &status[1], &status[2]}) {
        if (x->img) cairo_surface_destroy(x->img);
        *x = Text{};
    }
    for (Text &x : tiles)
        if (x.img) cairo_surface_destroy(x.img);
    tiles.clear();
    for (auto &[k, x] : labels)
        if (x.img) cairo_surface_destroy(x.img);
    labels.clear();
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

void ensureText(Output::Text &x, float scale, const std::string &text, float px, int weight, Rgb color, float maxW = 0) {
    if (x.img && x.text == text) return;
    if (x.img) cairo_surface_destroy(x.img);
    x.img = renderText(text, scale, px, weight, color, &x.w, &x.h, maxW);
    x.text = text;
}

// A control's text, kept under `key` until it says something else.
const Output::Text &label(Output &o, const std::string &key, const std::string &text, float px, int weight, Rgb color, float maxW = 0) {
    Output::Text &x = o.labels[key];
    ensureText(x, o.artScale, text, px, weight, color, maxW);
    return x;
}
void blitText(cairo_t *cr, const Output::Text &x, float left, float midY, float alpha) {
    blit(cr, x.img, std::lround(left), std::lround(midY - x.h * 0.5f), x.w, x.h, alpha);
}

float clockPx(const Output &o) { return std::clamp(std::min(o.h * 0.19f, o.w * 0.16f), 64.0f, 220.0f); }

std::string initialOf(const std::string &name) {
    size_t n = name.empty() ? 0 : 1;
    while (n < name.size() && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80) ++n;
    std::string i = name.substr(0, n);
    if (n == 1 && i[0] >= 'a' && i[0] <= 'z') i[0] = static_cast<char>(i[0] - 32);
    return i;
}

void ensureArt(Output &o) {
    const float s = static_cast<float>(o.scale());
    if (o.artScale != s || o.artGen != g.themeGen) {
        o.freeArt();
        o.artScale = s;
        o.artGen = g.themeGen;
    }
    const Palette &p = palette();
    ensureText(o.clock, s, g.clockText, clockPx(o), kClockWeight, p.text);
    ensureText(o.date, s, g.dateText, kDatePx, 400, p.text);
    ensureText(o.title, s, g.title, kTitlePx, 500, p.text);
    ensureText(o.placeholder, s, !g.prompt ? "Press Enter to continue" : g.pinMode ? "Enter PIN" : "Enter password", 15.0f, 400, p.textDim);
    ensureText(o.status[0], s, g.hintLine(), kHintPx, 400, p.textDim);
    ensureText(o.status[1], s, g.busyText, kHintPx, 400, p.textDim);
    ensureText(o.status[2], s, g.wrongText, kHintPx, 500, p.error);
    if (g.tilesShown()) {
        o.tiles.resize(g.accounts.size() * 2);
        for (size_t i = 0; i < g.accounts.size(); ++i) {
            const std::string &d = g.accounts[i].display.empty() ? g.accounts[i].name : g.accounts[i].display;
            ensureText(o.tiles[i * 2], s, initialOf(d), 22.0f, 500, p.text);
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
        const float a = content * (sel || g.hover == HitAccount + static_cast<int>(i) ? 1.0f : 0.55f);
        o.hits.push_back({{cx - kTilePitch * 0.5f, top - 4.0f, kTilePitch, kTileD + 12.0f + nameH}, HitAccount + static_cast<int>(i)});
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

// The corner: the power button and its menu. Logical px.
constexpr float kEdge = 28.0f, kPowerD = 46.0f, kMenuW = 248.0f, kMenuRow = 44.0f, kMenuPad = 7.0f;

void panel(cairo_t *cr, const Box &b, float r, float alpha) {
    const Palette &p = palette();
    roundedRect(cr, b.x, b.y, b.w, b.h, r);
    setSource(cr, p.field, alpha);
    cairo_fill_preserve(cr);
    setSource(cr, p.fieldEdge, alpha * 0.8f);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}
void drawPower(cairo_t *cr, Output &o, float content) {
    const Palette &p = palette();
    const Box btn{o.w - kEdge - kPowerD, o.h - kEdge - kPowerD, kPowerD, kPowerD};
    const float cx = btn.x + btn.w * 0.5f, cy = btn.y + btn.h * 0.5f;
    const bool hot = g.powerOpen || g.hover == HitPower;
    panel(cr, btn, kPowerD * 0.5f, content * p.fieldAlpha);
    if (hot) {
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy, kPowerD * 0.5f - 1.0f, 0, kTau);
        setSource(cr, p.focus, content);
        cairo_set_line_width(cr, 2.0);
        cairo_stroke(cr);
    }
    glyph(cr, Glyph::Power, cx, cy, 22.0f, hot ? p.focus : p.text, content);
    o.hits.push_back({btn, HitPower});
    if (g.switchOffered()) {
        const std::string words = "Switch user";
        const Output::Text &t = label(o, "switch", words, 13.5f, 500, p.text, 200.0f);
        const Box sw{btn.x - 12.0f - (t.w + 60.0f), btn.y, t.w + 60.0f, kPowerD};
        const bool on = g.hover == HitSwitch;
        panel(cr, sw, kPowerD * 0.5f, content * p.fieldAlpha);
        if (on) {
            roundedRect(cr, sw.x + 1, sw.y + 1, sw.w - 2, sw.h - 2, kPowerD * 0.5f - 1);
            setSource(cr, p.focus, content);
            cairo_set_line_width(cr, 2.0);
            cairo_stroke(cr);
        }
        glyph(cr, Glyph::People, sw.x + 25.0f, cy, 20.0f, on ? p.focus : p.text, content);
        blitText(cr, t, sw.x + 42.0f, cy, content);
        o.hits.push_back({sw, HitSwitch});
    }
    if (!g.powerOpen) return;

    const Output::Text *note = !g.appsOpen() ? nullptr : &label(o, "power:note", "Restarting closes any open apps.", 12.5f, 400, p.textDim, kMenuW - 36.0f);
    const float noteH = note ? note->h + 12.0f : 0.0f;
    const float h = PowerRows * kMenuRow + 2 * kMenuPad + noteH;
    const Box m{btn.x + btn.w - kMenuW, btn.y - 12.0f - h, kMenuW, h};
    panel(cr, m, 20.0f, content * 0.97f);
    o.hits.push_back({m, HitMenu});
    static const Glyph kIcons[PowerRows] = {Glyph::Sleep, Glyph::ScreenOff, Glyph::Restart, Glyph::Power};
    static const char *kText[PowerRows] = {"Sleep", "Turn off the screen", "Restart", "Shut down"};
    for (int i = 0; i < PowerRows; ++i) {
        const Box row{m.x + kMenuPad, m.y + kMenuPad + i * kMenuRow, m.w - 2 * kMenuPad, kMenuRow};
        const bool ask = g.powerAsk == i, on = g.hover == HitMenuRow + i || g.powerRow == i;
        const Rgb c = ask ? p.error : p.text;
        if (on || ask) {
            roundedRect(cr, row.x, row.y + 1, row.w, row.h - 2, 14.0f);
            setSource(cr, ask ? p.error : p.focus, content * 0.18f);
            cairo_fill(cr);
        }
        glyph(cr, kIcons[i], row.x + 24.0f, row.y + row.h * 0.5f, 20.0f, c, content);
        const std::string key = "power:" + std::to_string(i) + (ask ? "?" : "");
        const std::string text = !ask ? kText[i] : i == RowRestart ? "Press again to restart" : "Press again to shut down";
        blitText(cr, label(o, key, text, 14.5f, ask ? 600 : 400, c), row.x + 46.0f, row.y + row.h * 0.5f, content);
        o.hits.push_back({row, HitMenuRow + i});
    }
    if (note) blitText(cr, *note, m.x + 18.0f, m.y + h - kMenuPad - noteH * 0.5f - 1.0f, content);
}

// ---- the people page (g.page) ----

Output *mainOutput() {
    for (auto &o : g.outputs)
        if (o->atX == 0 && o->atY == 0) return o.get();
    return g.outputs.empty() ? nullptr : g.outputs.front().get();
}

std::string lookStamp(uint32_t uid) {
    struct stat st{};
    if (stat(stillwater::look::pathOf(uid).c_str(), &st) != 0) return std::to_string(uid) + " none";
    return std::to_string(uid) + ' ' + std::to_string(st.st_ino) + ' ' + std::to_string(st.st_mtim.tv_sec) + '.' + std::to_string(st.st_mtim.tv_nsec);
}
std::string looksDir(uint32_t uid, const char *what) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    return std::string(rt && *rt ? rt : "/tmp") + "/stillwater-looks/" + std::to_string(uid) + what;
}
void wearAccount() {
    namespace acc = stillwater::account;
    acc::setCurrent(g.wornHome.empty() ? acc::primary() : acc::mirrored(g.worn, g.wornHome));
    setDarkOverride(g.darkNow());
}

constexpr float kCardGap = 36.0f, kCardLabel = 58.0f, kPageMargin = 72.0f;
// Where each card's picture goes: whole px, as large as they fit between the date and the bottom.
std::vector<Box> pageCards(const Output &o) {
    const int n = static_cast<int>(g.accounts.size());
    std::vector<Box> out;
    if (!n || o.w <= 0 || o.h <= 0) return out;
    const float aspect = static_cast<float>(o.w) / o.h;
    const float top = o.h * kClockMid + clockPx(o) * 0.62f + 64.0f, bottom = o.h - kEdge - kPowerD - 28.0f;
    float best = 0;
    int cols = 1;
    for (int c = 1; c <= n; ++c) {
        const int rows = (n + c - 1) / c;
        const float w = std::min((o.w - 2 * kPageMargin - (c - 1) * kCardGap) / c, ((bottom - top - (rows - 1) * 20.0f) / rows - kCardLabel) * aspect);
        if (w > best + 0.5f) best = w, cols = c;
    }
    const float w = std::floor(std::clamp(best, 48.0f, o.w * 0.27f)), h = std::round(w / aspect);
    const int rows = (n + cols - 1) / cols;
    const float all = rows * (h + kCardLabel) + (rows - 1) * 20.0f, y0 = top + std::max(0.0f, (bottom - top - all) * 0.5f);
    for (int i = 0; i < n; ++i) {
        const int row = i / cols, in = row == rows - 1 ? n - row * cols : cols;
        const float x0 = (o.w - in * w - (in - 1) * kCardGap) * 0.5f;
        out.push_back({std::round(x0 + (i % cols) * (w + kCardGap)), std::round(y0 + row * (h + kCardLabel + 20.0f)), w, h});
    }
    return out;
}
int pageCols(const std::vector<Box> &cards) {
    int n = 0;
    while (n < static_cast<int>(cards.size()) && cards[static_cast<size_t>(n)].y == cards[0].y) ++n;
    return std::max(1, n);
}
float cardRadius(const Box &b) { return std::min(cornerRadius(), b.h * 0.12f); }

// Tells the core where to draw who is signed in (it does that, over ours: nothing of theirs comes here).
void ipcSend(const std::string &line);
void picturesTell() {
    if (!g.people || !g.pageKnown) return;
    std::string l = "PICTURES 0";
    const Output *o = mainOutput();
    if (g.page && o && o->configured) {
        const std::vector<Box> cards = pageCards(*o);
        l = "PICTURES " + std::to_string(cards.empty() ? 0.0f : cardRadius(cards[0]));
        for (size_t i = 0; i < cards.size(); ++i)
            if (g.accounts[i].here)
                l += ' ' + std::to_string(g.accounts[i].uid) + ' ' + std::to_string(static_cast<int>(cards[i].x)) + ' ' + std::to_string(static_cast<int>(cards[i].y)) + ' ' +
                     std::to_string(static_cast<int>(cards[i].w)) + ' ' + std::to_string(static_cast<int>(cards[i].h));
    }
    if (l != g.picturesTold) ipcSend(g.picturesTold = l);
}

void drawPage(cairo_t *cr, Output &o, float content) {
    if (&o != mainOutput()) return;
    const Palette &p = palette();
    const std::vector<Box> cards = pageCards(o);
    for (size_t i = 0; i < cards.size(); ++i) {
        const Box &c = cards[i];
        const auto &a = g.accounts[i];
        const bool sel = static_cast<int>(i) == g.pageAt;
        const float r = cardRadius(c);
        const std::string who = a.display.empty() ? a.name : a.display, k = "page:" + std::to_string(a.uid);
        roundedRect(cr, c.x, c.y, c.w, c.h, r);
        setSource(cr, p.field, content);
        cairo_fill(cr);
        const Output::Text &big = label(o, k + "*", initialOf(who), std::max(22.0f, c.h * 0.32f), 300, p.textDim);
        blitText(cr, big, c.x + (c.w - big.w) * 0.5f, c.y + c.h * 0.5f, content);
        const float gap = sel ? 5.0f : 0.5f;
        roundedRect(cr, c.x - gap, c.y - gap, c.w + 2 * gap, c.h + 2 * gap, r > 0 ? r + gap : 0);
        setSource(cr, sel ? p.focus : p.fieldEdge, content);
        cairo_set_line_width(cr, sel ? 3.0 : 1.0);
        cairo_stroke(cr);
        const Output::Text &name = label(o, k + (sel ? "!" : ""), who, 16.0f, sel ? 600 : 500, p.text, c.w + kCardGap - 8.0f);
        blitText(cr, name, c.x + (c.w - name.w) * 0.5f, c.y + c.h + 25.0f, content);
        const Output::Text &in = label(o, k + "?", a.here || a.kept ? "Signed in" : "Signed out", kHintPx, 400, p.textDim);
        blitText(cr, in, c.x + (c.w - in.w) * 0.5f, c.y + c.h + 46.0f, content * 0.9f);
        o.hits.push_back({{c.x - 6.0f, c.y - 6.0f, c.w + 12.0f, c.h + kCardLabel}, HitAccount + static_cast<int>(i)});
    }
    const float midY = o.h - kEdge - kPowerD * 0.5f;
    if (const int b = g.fromAt(); b >= 0) {
        const auto &a = g.accounts[static_cast<size_t>(b)];
        const Output::Text &t = label(o, "page:back", "Back to " + (a.display.empty() ? a.name : a.display), 13.5f, 500, p.text, 260.0f);
        const Box box{kEdge, midY - kPowerD * 0.5f, t.w + 44.0f, kPowerD};
        panel(cr, box, kPowerD * 0.5f, content * p.fieldAlpha);
        if (g.hover == HitBack) {
            roundedRect(cr, box.x + 1, box.y + 1, box.w - 2, box.h - 2, kPowerD * 0.5f - 1);
            setSource(cr, p.focus, content);
            cairo_set_line_width(cr, 2.0);
            cairo_stroke(cr);
        }
        blitText(cr, t, box.x + 22.0f, midY, content);
        o.hits.push_back({box, HitBack});
    }
    const bool wrong = g.showWrong;
    const Output::Text &h = label(o, wrong ? "page:wrong" : "page:hint", wrong ? g.wrongText : "Choose who is using this computer", kHintPx, wrong ? 500 : 400, wrong ? p.error : p.textDim, o.w * 0.45f);
    blitText(cr, h, (o.w - h.w) * 0.5f, midY, content);
}

void requestFrame(Output &o);

// The hole of size `hole` (holePath), its edge lit while it moves.
void cutHole(cairo_t *cr, const Output &o, float hole) {
    const Palette &p = palette();
    if (!holePath(cr, o.w, o.h, hole)) return;
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_fill_preserve(cr);
    cairo_restore(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    const float rim = (1.0f - hole) * std::min(1.0f, hole * 8.0f);
    cairo_set_line_width(cr, 7.0);
    setSource(cr, p.focus, 0.16f * rim);
    cairo_stroke_preserve(cr);
    cairo_set_line_width(cr, 1.75);
    setSource(cr, mix(p.focus, {255, 255, 255}, p.dark ? 0.3f : 0.0f), 0.7f * rim);
    cairo_stroke(cr);
}

// The clock's text now (24-hour or 12-hour per settings).
std::string clockNow() {
    return stillwater::timefmt::formatTimeNow();
}
std::string dateNow() {
    const time_t t = time(nullptr);
    tm now{};
    localtime_r(&t, &now);
    char buf[128];
    return std::string(buf, strftime(buf, sizeof buf, "%A, %-d %B", &now));
}

// The intro (the desktop closing to the middle): the theme's curve, longer
// than its duration so the closing reads (within the core's 1.5 s limit
// for covering the screen).
float introDuration() { return std::max(0.4f, std::min(std::clamp(palette().duration * 1.6f, 0.6f, 1.0f), kCovered - std::max(0.0f, g.introStart))); }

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

    if (g.prompt) o.hits.push_back({{x, y, kFieldW, kFieldH}, HitField});
    const bool eye = !g.password.empty() && g.phase == Phase::Input;
    if (eye) {
        const Box b{x + kFieldW - kEyeW - 2.0f, y, kEyeW, kFieldH};
        glyph(cr, g.reveal ? Glyph::EyeOff : Glyph::Eye, b.x + b.w * 0.5f, y + kFieldH * 0.5f, 21.0f,
              g.reveal || g.hover == HitEye ? p.focus : p.textDim, content);
        o.hits.push_back({b, HitEye});
    }
    if (eye && g.reveal) {
        drawSecret(cr, g.password, x + kFieldPad, x + kFieldW - kEyeW - 4.0f, x + kFieldW * 0.5f, y + kFieldH * 0.5f, 17.0f, p.text, content);
        return;
    }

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
    const float innerL = x + kFieldPad, innerR = x + kFieldW - (eye ? kEyeW + 4.0f : kFieldPad);
    // Centred while they fit; past that, the newest stay in view and the
    // oldest fade out at the left.
    float cx = width <= innerR - innerL ? std::min(x + kFieldW * 0.5f, innerR - width * 0.5f) - width * 0.5f : innerR - width;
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

// The view's frame for this output, when it's the one to show.
View::Buffer *viewFrame(Output &o) { return g.viewOn ? g.view.latest(static_cast<int>(o.name)) : nullptr; }

void present(Output &o, float hole, wl_buffer *b, int pw, int ph);

// What of an output isn't the keyboard's.
Keyboard::Look keysLookFor(const Output &o) { return {g.pinMode, g.keysLeft, g.keysTop, g.keysShow, g.reader, o.w, o.h}; }
bool keysAre(const Output &o) { return g.keysOn && g.keysOn == o.name; }
Keyboard::Area seen(const Output &o) { return keysAre(o) ? Keyboard::left(keysLookFor(o)) : Keyboard::Area{0, 0, o.w, o.h}; }

// A frame of the view's, as it is, or with the reveal's hole cut in a copy of it. False: no buffer free.
bool drawView(Output &o, float t, View::Buffer &f) {
    if (g.introStart < 0) g.introStart = t = g.now();
    const float hole = holeAt(t);
    const bool old = f.minute < time(nullptr) / 60 && g.wantMinuteAt >= 0;
    const bool plain = old && t - g.wantMinuteAt >= kOldMinute;
    if (!old) g.wantMinuteAt = -1;
    o.hits.clear();
    const bool keys = keysAre(o) && !plain;
    if (hole <= 0 && g.phase != Phase::Unlocking && !plain && !keys) {
        if (o.viewSerial == f.serial && o.opaque) return true;  // it's up
        o.viewSerial = f.serial;
        g.view.shown(f);
        present(o, hole, f.wl, f.w, f.h);
        return true;
    }
    const int pw = keys ? std::max(1, static_cast<int>(std::ceil(o.w * o.scale()))) : f.w, ph = keys ? std::max(1, static_cast<int>(std::ceil(o.h * o.scale()))) : f.h;
    Buffer *b = freeBuffer(o, pw, ph);
    if (!b) return false;
    o.viewSerial = 0;
    cairo_surface_t *to = cairo_image_surface_create_for_data(static_cast<unsigned char *>(b->data), CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_surface_t *from = cairo_image_surface_create_for_data(const_cast<unsigned char *>(f.data), CAIRO_FORMAT_RGB24, f.w, f.h, f.w * 4);
    cairo_t *cr = cairo_create(to);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    if (plain) {  // the time, and nothing that may be out of date
        setSource(cr, palette().base, 1.0f);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        cairo_scale(cr, f.w / static_cast<double>(o.w), f.h / static_cast<double>(o.h));
        o.artScale = static_cast<float>(o.scale());
        const Output::Text &c = label(o, "plain", g.clockText, std::min(o.h * 0.3f, o.w * 0.24f), 700, palette().text);
        blit(cr, c.img, std::lround(o.w * 0.5f - c.w * 0.5f), std::lround(o.h * 0.5f - c.h * 0.5f), c.w, c.h, 0.95);
        o.artScale = 0;
    } else {
        const Keyboard::Area a = seen(o);
        if (keys) setSource(cr, palette().base, 1.0f), cairo_paint(cr);
        cairo_set_source_surface(cr, from, std::round(a.x * o.scale()), std::round(a.y * o.scale()));
        if (keys) cairo_rectangle(cr, std::round(a.x * o.scale()), std::round(a.y * o.scale()), f.w, f.h), cairo_fill(cr);
        else cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        cairo_scale(cr, pw / static_cast<double>(o.w), ph / static_cast<double>(o.h));
        if (keys) g.keys->draw(cr);
        cutHole(cr, o, hole);
    }
    cairo_destroy(cr);
    cairo_surface_destroy(from);
    cairo_surface_destroy(to);
    present(o, hole, b->wl, pw, ph);
    b->busy = true;
    return true;
}

void draw(Output &o, float t) {
    if (frameStale(o)) {
        wl_callback_destroy(o.frame);
        o.frame = nullptr;
        // The view waits for that answer too, and would show nothing new (what is typed) before the next minute.
        if (g.viewOn) g.view.send("FRAME " + std::to_string(o.name));
    }
    if (o.frame) o.redraw = true;
    if (!o.configured || o.w <= 0 || o.h <= 0 || o.frame) return;
    o.redraw = false;
    if (View::Buffer *f = viewFrame(o)) {
        if (!drawView(o, t, *f)) o.redraw = true;
        return;
    }
    if (g.viewOn && g.introStart < 0 && g.now() < kViewWait) return;  // its first frame may still come
    if (g.viewOn && g.now() - o.viewTurned < 0.5f) return void(o.redraw = true);
    const double s = o.scale();
    o.viewSerial = 0;
    const int pw = std::max(1, static_cast<int>(std::ceil(o.w * s))), ph = std::max(1, static_cast<int>(std::ceil(o.h * s)));
    Buffer *b = freeBuffer(o, pw, ph);
    if (!b) {
        o.redraw = true;  // both buffers still the compositor's: the main loop tries again
        return;
    }
    const int fullW = o.w, fullH = o.h;
    const Keyboard::Area area = seen(o);
    o.w = area.w, o.h = area.h;  // everything but the keyboard and the hole goes there
    ensureArt(o);
    if (g.introStart < 0) g.introStart = t = g.now();
    const Palette &p = palette();
    const float hole = holeAt(t);

    cairo_surface_t *target = cairo_image_surface_create_for_data(static_cast<unsigned char *>(b->data), CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(target);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    if (hole >= 1.0f) {
        // All hole: nothing of the lock shows.
        cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
        cairo_paint(cr);
    } else {
        setSource(cr, p.base, 1.0f);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        cairo_scale(cr, pw / static_cast<double>(fullW), ph / static_cast<double>(fullH));
        cairo_save(cr);
        cairo_translate(cr, area.x, area.y);

        // lock_screen.cpp's layout(), every motion on the theme's curve.
        float intro = ease((t - g.introStart) / introDuration());
        float content = intro;
        if (g.phase == Phase::Unlocking && g.revealStart >= 0) content *= 1.0f - ease((t - g.revealStart) / p.duration);
        float w = t - g.wrongStart, shakeX = 0, wrongGlow = 0;
        if (w >= 0 && w < kShake) {
            float decay = 1.0f - w / kShake;
            shakeX = std::sin(w * kTau * 6.0f) * 9.0f * decay * decay;
        }
        if (w >= 0 && w < kWrongDuration) wrongGlow = w < 0.12f ? w / 0.12f : 1.0f - easeInOutCubic((w - 0.6f) / (kWrongDuration - 0.6f));
        const bool busy = g.phase == Phase::Verifying || g.phase == Phase::Waiting;
        const float breath = busy ? 0.8f + 0.2f * std::sin((t - g.verifyStart) * kTau / 1.2f) : 1.0f;

        // The intro settles everything a little into place: the clock down, the bottom group up.
        o.hits.clear();
        const float rise = 18.0f * (1.0f - intro);
        const float clockY = o.h * kClockMid - o.clock.h * 0.5f - rise, dateY = clockY + o.clock.h + 2.0f;
        blit(cr, o.clock.img, std::lround(o.w * 0.5f - o.clock.w * 0.5f), std::lround(clockY), o.clock.w, o.clock.h, content * 0.95f);
        blit(cr, o.date.img, std::lround(o.w * 0.5f - o.date.w * 0.5f), std::lround(dateY), o.date.w, o.date.h, content * 0.85f);
        const float lineH = static_cast<float>(o.status[1].h);
        const float hintY = o.h - kBottomPad - lineH + rise;
        const float fieldY = hintY - kHintGap - kFieldH;
        const float titleY = fieldY - kFieldGap - o.title.h;
        if (g.page) {
            drawPage(cr, o, content);
        } else {
            blit(cr, o.title.img, std::lround(o.w * 0.5f - o.title.w * 0.5f), std::lround(titleY), o.title.w, o.title.h, content * 0.92f);
            drawTiles(cr, o, titleY, content);
            drawField(cr, o, t, o.w * 0.5f - kFieldW * 0.5f + shakeX, fieldY, content, wrongGlow, busy ? 0.35f + 0.35f * breath : 1.0f);
            for (int i = 0; i < 3; ++i) {
                const Output::Text &x = o.status[i];
                blit(cr, x.img, std::lround(o.w * 0.5f - x.w * 0.5f), std::lround(hintY), x.w, x.h, clamp01(content * g.statusLevel[i] * kStatusAlpha));
            }
        }
        drawPower(cr, o, content);  // last: its menu is over the rest
        cairo_restore(cr);
        o.w = fullW, o.h = fullH;
        if (keysAre(o)) g.keys->draw(cr);

        // The reveal: the desktop shows through the hole (the core draws it
        // under us), its edge lit while it moves.
        cutHole(cr, o, hole);
    }

    o.w = fullW, o.h = fullH;
    cairo_destroy(cr);
    cairo_surface_flush(target);
    cairo_surface_destroy(target);
    present(o, hole, b->wl, pw, ph);
    b->busy = true;
}

// The surface's next state: this buffer.
void present(Output &o, float hole, wl_buffer *b, int pw, int ph) {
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
    else wl_surface_set_buffer_scale(o.surface, std::max(1, static_cast<int>(std::lround(o.scale()))));
    wl_surface_attach(o.surface, b, 0, 0);
    wl_surface_damage_buffer(o.surface, 0, 0, pw, ph);
    requestFrame(o);
    wl_surface_commit(o.surface);
}

// One tick: the plain screen's crossfades; true while anything moves.
bool tick(float t) {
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
    if (g.viewOn && std::all_of(g.outputs.begin(), g.outputs.end(), [](auto &o) { return viewFrame(*o) != nullptr; }))
        return opening || g.introStart < 0 || t - g.introStart < introDuration() || g.phase == Phase::Unlocking;  // the reveal: the rest is the view's
    return statusMoving || dotsMoving || opening || g.introStart < 0 || t - g.introStart < introDuration() || g.phase != Phase::Input ||
           t - g.wrongStart < kWrongDuration || t - g.clearStart < kClearDip;
}

void viewSync();
void viewLook();
void viewOutput(Output &o);
void keysSync();

void redrawAll() {
    keysSync();
    viewSync();
    for (auto &o : g.outputs)
        if (!o->viewTold) viewOutput(*o);
    const float t = g.now();
    tick(t);
    for (auto &o : g.outputs) draw(*o, t);
    picturesTell();
}

void frameDone(void *data, wl_callback *cb, uint32_t) {
    auto *o = static_cast<Output *>(data);
    wl_callback_destroy(cb);
    o->frame = nullptr;
    if (g.viewOn) g.view.send("FRAME " + std::to_string(o->name));
    const float t = g.now();
    if (tick(t) || o->redraw) draw(*o, t);
}
const wl_callback_listener kFrameListener = {frameDone};

// A timer that only reports the clock being set, which a resume from sleep counts as
// (TFD_TIMER_CANCEL_ON_SET): the main loop then wakes at once instead of at its next poll.
int clockWatchOpen() { return timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC); }
void clockWatchArm(int fd) {
    itimerspec far{};
    far.it_value.tv_sec = time(nullptr) + 10LL * 365 * 86400;
    timerfd_settime(fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &far, nullptr);
}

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
    g.reveal = false;
    g.clearedDots = g.dots.size();
    g.dots.clear();
    g.clearStart = g.now();
}

// The theme changed (the file, or the compositor's light/dark): new art.
void reloadTheme() {
    loadTheme();
    g.themeStamp = themeStamp();
    g.clockText = clockNow();
    g.dateText = dateNow();
    ++g.themeGen;
    if (g.keys) g.keys->themed();
    viewLook();
    redrawAll();
}

// myshell-userswitchd's token for the account whose password was just right ("OK <token>").
// Written by the check's thread, read once it's joined.
std::string g_helperToken;

void clearPassword();

// Past the password: a plain lock goes, a switch asks for the swap; or the apps are shown.
void authenticated() {
    if (!g.switching && g.appsWanted && g.viewOn && g.ownAccount()) {  // the apps first (viewAct "show-apps")
        g.appsWanted = false;
        g.phase = Phase::Open;
        g.inputAt = g.now();
        clearPassword();
        ipcSend("LOCK_APPS names");
        redrawAll();
        return;
    }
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
    // The helper's token for that account goes along: the compositor acts as it only with that.
    ipcSend("SWITCH_READY " + std::to_string(g.switchUid) + (g_helperToken.empty() ? "" : " " + g_helperToken));
    if (!g_helperToken.empty()) explicit_bzero(g_helperToken.data(), g_helperToken.size());
    g_helperToken.clear();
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
        char reply[128] = {};
        ok = ok && recv(s, reply, sizeof(reply) - 1, 0) >= 2 && strncmp(reply, "OK", 2) == 0;
        g_helperToken.clear();
        if (ok && strncmp(reply, "OK ", 3) == 0) g_helperToken.assign(reply + 3, strcspn(reply + 3, " \r\n"));
        if (!ok && strncmp(reply, "ERR wait ", 9) == 0) g_helperWait = atoi(reply + 9);
    }
    explicit_bzero(password.data(), password.size());
    close(s);
    return ok;
}

// The PIN check found no tries left (other programs may have used them up), or got no answer.
std::atomic<bool> g_pinSpent{false};

void startAuth() {
    if (pipe2(g.authPipe, O_CLOEXEC | O_NONBLOCK) != 0) return;
    std::string password(g.password);
    explicit_bzero(g.password.data(), g.password.size());
    g.password.clear();
    g.authWasPin = g.pinMode;
    const bool pin = g.pinMode, own = g.ownAccount();
    const std::string name = g.switching ? g.switchName : g.activeName;
    const int fd = g.authPipe[1];
    const std::string pinUser = g.pinUser();
    const bool hasPin = g.pinLength > 0;
#ifdef MYSHELL_DEV_OVERRIDES
    // Developer builds only: a run without the system's PAM (scripts/probe/lock_screen.sh).
    if (const char *test = getenv("STILLWATER_LOCK_TEST_PASSWORD"); test && *test && own && !pin) {
        g.authThread = std::thread([password = std::move(password), want = std::string(test), fd] {
            usleep(700 * 1000);
            const char byte = password == want ? 1 : 0;
            [[maybe_unused]] const ssize_t n = write(fd, &byte, 1);
        });
        return;
    }
#endif
    g.authThread = std::thread([password = std::move(password), pin, own, name, fd, pinUser, hasPin]() mutable {
        const lockpin::Answer pinSays = pin ? lockpin::check(pinUser, password) : lockpin::Answer::Wrong;
        g_pinSpent = pin && pinSays == lockpin::Answer::PasswordFirst;
        bool ok = pin ? pinSays == lockpin::Answer::Right : own ? lockpin::checkOwnPassword(password) : helperUnlock(name, password);
        if (ok && !pin && own && hasPin) lockpin::passwordWas(pinUser, password);  // its tries start over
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
        if (g_pinSpent.exchange(false)) g.pinFailures = kPinTries - 1;  // no tries left, or no answer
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
    ++g.tries;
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
    return g.locked && !g.away && !g.greeter && !g.switching && g.prompt && g.ownAccount() && !g.fingerGone && g.phase != Phase::Unlocking && g.phase != Phase::Open &&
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
        authenticated();
        return;
    }
    if (g.phase != Phase::Input) return;
    if (r == "verify-no-match") {
        g.wrongText = ++g.fingerMisses >= kFingerTries ? "Fingerprint not recognised \xe2\x80\x94 enter your password"
                                                       : "Fingerprint not recognised \xe2\x80\x94 try again";
        g.wrongStart = g.now();
        ++g.tries;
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
            if (g.now() - g.backAt < 10.0f && e.kind == fprint::Event::Error) {
                g.fingerRetryAt = g.now() + 0.5f;  // whoever left is letting go of it, and root says who may use it
            } else if (e.error == "net.reactivated.Fprint.Error.AlreadyInUse") {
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

// ---- the face camera -------------------------------------------------------------------

bool faceEligible() {
    return g.locked && !g.away && !g.greeter && !g.switching && g.prompt && g.ownAccount() && !g.faceGone && g.phase == Phase::Input &&
           g.failAt < 0;
}

std::string ownUserName() {
    static std::string name = [] {
        const passwd *pw = getpwuid(getuid());
        return std::string(pw && pw->pw_name ? pw->pw_name : "");
    }();
    return name;
}

// A key press: another look, if there are tries left.
void nudgeFace() {
    if (g.faceMisses < kFaceTries) g.faceWant = true;
}

void syncFace() {
    if (!faceEligible()) {
        if (g.face.running()) g.face.stop();
        if (g.faceLooking) redrawAll();
        g.faceLooking = false;
        if (!g.locked || g.switching || !g.ownAccount()) g.faceMisses = 0, g.faceWant = false;
        return;
    }
    if (g.faceWant && !g.face.running() && g.faceMisses < kFaceTries && g.now() >= g.faceRetryAt && !ownUserName().empty()) {
        g.faceWant = false;
        g.face.start(ownUserName());
    }
}

void faceEvents() {
    for (face::Event &e : g.face.take()) {
        switch (e.kind) {
        case face::Event::Looking:
            g.faceLooking = true;
            g.faceAbsentSince = -1;
            break;
        case face::Event::Match:
            g.faceLooking = false;
            if (!faceEligible()) break;
            g.showWrong = false;
            g.verifyStart = g.verifyEnd = g.now();
            authenticated();
            return;
        case face::Event::Miss:
            g.faceLooking = false;
            if (g.phase != Phase::Input) break;
            ++g.faceMisses;
            ++g.tries;
            g.wrongText = g.faceMisses >= kFaceTries ? "Face not recognised \xe2\x80\x94 enter your password"
                                                     : "Face not recognised \xe2\x80\x94 press a key to try again";
            g.wrongStart = g.now();
            g.showWrong = true;
            break;
        case face::Event::Error:
            g.faceLooking = false;
            if (face::errorIsFinal(e.error, e.message)) {
                g.faceGone = true;
            } else if (face::errorIsAbsent(e.error)) {
                if (g.faceAbsentSince < 0) g.faceAbsentSince = g.now();
                if (g.now() - g.faceAbsentSince < kFaceRetryFor) g.faceWant = true;  // e.g. visage-resume restarting it
                g.faceRetryAt = g.now() + kFaceRetry;
            } else {
                fprintf(stderr, "myshell-lock: face: %s (%s)\n", e.message.c_str(), e.error.c_str());
                g.faceRetryAt = g.now() + kFaceRetry;  // rate limited, camera busy: a key press tries again
            }
            break;
        }
    }
    redrawAll();
}

void clearPassword() {
    if (!g.password.empty()) explicit_bzero(g.password.data(), g.password.size());
    g.password.clear();
    g.showWrong = false;
    clearDots();
}

void selectAccount(int i);
void wearLook(uint32_t uid);
void pageOpen();
void pagePick(int i);
void pageBack();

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
    if (g.switching && !g.prompt && (g.tilesShown() || g.people)) {  // a remembered account: no password
        g.verifyStart = g.now();
        authenticated();
        return;
    }
    if (g.password.empty()) return;
    g.phase = Phase::Verifying;
    g.busyText = "Verifying…";
    g.showWrong = false;
    g.reveal = false;
    g.powerOpen = false;
    g.verifyStart = g.now();
    startAuth();
}

// ---- the screens, the power menu, the player ----------------------------------------------------

void lockAgain();
void screenOff() {
    if (g.screenOffAt >= 0) return;
    lockAgain();
    g.screenOffAt = g.now();
    ipcSend("SCREEN_OFF");
}
// Every key, button and motion. The core turns the outputs on itself; the plugin puts the
// panel's brightness back.
void noteInput() {
    g.inputAt = g.now();
    if (g.screenOffAt >= 0 && g.inputAt - g.screenOffAt > kScreenOffDelay) {
        g.screenOffAt = -1;
        ++g.sayAgain;
        ipcSend("SCREEN_ON");
    }
}

int64_t sleptMsNow() {
    timespec b, m;
    clock_gettime(CLOCK_BOOTTIME, &b);
    clock_gettime(CLOCK_MONOTONIC, &m);
    return (b.tv_sec - m.tv_sec) * 1000 + (b.tv_nsec - m.tv_nsec) / 1000000;
}
void noteSleep() {
    const int64_t s = sleptMsNow();
    if (s - g.sleptMs > 200) g.wokeAt = g.now();
    g.sleptMs = s;
}

// Locked again from the list of apps.
void lockAgain() {
    if (g.phase != Phase::Open) return;
    g.phase = Phase::Input;
    g.apps.list.clear();
    g.armed.clear();
    g.faceWant = false;
    ipcSend("LOCK_APPS count");
}
// Sleep, or the screens off: nobody is here.
void suspendNow() {
    lockAgain();
    ipcSend("POWER suspend");
}

void powerMenu(bool open) {
    g.powerOpen = open;
    g.powerAsk = -1;
    g.powerRow = open ? RowSleep : -1;
}
void powerAction(int row) {
    if (row == RowRestart || row == RowOff) {
        if (g.powerAsk != row || g.now() > g.powerAskUntil) {
            g.powerAsk = g.powerRow = row;
            g.powerAskUntil = g.now() + kAskAgainFor;
            return;
        }
    }
    powerMenu(false);
    if (row == RowSleep) suspendNow();
    else if (row == RowScreenOff) screenOff();
    else ipcSend(row == RowRestart ? "POWER reboot" : "POWER off");
}
// The power key opens the menu, and in the menu sleeps. The press that woke the machine or the
// screen only did that.
void powerKey(bool screenWasOff) {
    const float t = g.now();
    const bool bounce = t - g.powerKeyAt < kPowerKeyGap;
    g.powerKeyAt = t;
    noteSleep();
    if (bounce || screenWasOff || t - g.wokeAt < 2.0f) return;
    if (g.viewOn) {  // its own menu opens on the first press
        if (g.viewMenu >= 0 && t - g.powerMenuAt < 6.0f) g.powerMenuAt = -100, suspendNow();
        else g.powerMenuAt = t, ++g.powerKeys;
        return;
    }
    if (g.powerOpen) powerAction(RowSleep);
    else powerMenu(true);
}

void mediaDo(const std::string &what) {
    if (g.media.bus.empty() || !g.person()) return;
    if (what == "play") g.pausedHere = g.media.playing ? g.media.bus : "";
    ipcSend("LOCK_MEDIA " + what);
}

void toggleReveal() {
    if (g.password.empty()) return;
    g.reveal = !g.reveal;
    g.typedAt = g.now();
}

uint32_t viewMods() {
    auto on = [](const char *m) { return g.xkbState && xkb_state_mod_name_is_active(g.xkbState, m, XKB_STATE_MODS_EFFECTIVE) > 0; };
    return (on(XKB_MOD_NAME_SHIFT) ? 1u : 0u) | (on(XKB_MOD_NAME_CTRL) ? 2u : 0u) | (on(XKB_MOD_NAME_ALT) ? 4u : 0u);
}
// A key with nothing to do here: the view's, on the monitor the pointer is on (else the first). Never one that types.
bool viewKey(xkb_keysym_t sym) {
    static const xkb_keysym_t keys[] = {XKB_KEY_Escape, XKB_KEY_Return, XKB_KEY_KP_Enter, XKB_KEY_Tab, XKB_KEY_ISO_Left_Tab, XKB_KEY_Up, XKB_KEY_Down,
                                        XKB_KEY_Left, XKB_KEY_Right, XKB_KEY_Page_Up, XKB_KEY_Page_Down, XKB_KEY_Home, XKB_KEY_End};
    if (!g.viewOn || g.outputs.empty() || std::find(std::begin(keys), std::end(keys), sym) == std::end(keys)) return false;
    Output &o = g.pointerOn ? *g.pointerOn : *g.outputs.front();
    if (!viewFrame(o)) return false;
    g.view.send("KEY " + std::to_string(o.name) + ' ' + std::to_string(sym) + ' ' + std::to_string(viewMods()));
    return true;
}

void typeText(const char *buf, int len, int most);
constexpr xkb_keysym_t kMenuKeys[] = {XKB_KEY_Up, XKB_KEY_Down, XKB_KEY_Return, XKB_KEY_KP_Enter, XKB_KEY_Escape};

void handleKey(uint32_t keycode) {
    if (!g.xkbState) return;
    const xkb_keysym_t sym = xkb_state_key_get_one_sym(g.xkbState, keycode);
    const bool screenWasOff = g.screenOffAt >= 0;
    noteInput();
    if (g.phase == Phase::Unlocking) return;
    const auto held = [](const char *mod) { return xkb_state_mod_name_is_active(g.xkbState, mod, XKB_STATE_MODS_EFFECTIVE) > 0; };
    if ((sym == XKB_KEY_s || sym == XKB_KEY_S) && held(XKB_MOD_NAME_LOGO) && held(XKB_MOD_NAME_ALT)) return ipcSend("LOCK_READER");  // the screen reader, as on the desktop
    switch (sym) {
    case XKB_KEY_XF86PowerOff: powerKey(screenWasOff); return;
    case XKB_KEY_XF86AudioPlay:
    case XKB_KEY_XF86AudioPause: mediaDo("play"); return;
    case XKB_KEY_XF86AudioNext: mediaDo("next"); return;
    case XKB_KEY_XF86AudioPrev: mediaDo("previous"); return;
    default: break;
    }
    if (sym == XKB_KEY_Escape && g.viewOn) g.escapeAt = g.now();
    if (g.viewOn && g.viewMenu >= 0) {
        if (std::find(std::begin(kMenuKeys), std::end(kMenuKeys), sym) != std::end(kMenuKeys))
            return g.view.send("KEY " + std::to_string(g.viewMenu) + ' ' + std::to_string(sym) + " 0");
        char c[8];
        if (xkb_state_key_get_utf8(g.xkbState, keycode, c, sizeof c) > 0) g.view.send("CLOSE");  // typing goes on in the field
    }
    if (g.phase == Phase::Open) {
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) beginUnlock(0);
        else if (sym == XKB_KEY_Escape) lockAgain();
        else viewKey(sym);
        return;
    }
    if (g.phase != Phase::Input || g.failAt >= 0) return;
    if (g.powerOpen) {
        switch (sym) {
        case XKB_KEY_Up:
        case XKB_KEY_Down:
            g.powerRow = (std::max(g.powerRow, 0) + (sym == XKB_KEY_Down ? 1 : PowerRows - 1)) % PowerRows;
            g.powerAsk = -1;
            return;
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
            if (g.powerRow >= 0) powerAction(g.powerRow);
            return;
        case XKB_KEY_Escape: powerMenu(false); return;
        default: break;
        }
        char c[8];
        if (xkb_state_key_get_utf8(g.xkbState, keycode, c, sizeof c) > 0) powerMenu(false);  // typing goes on in the field
    }
    if (g.page) {
        const Output *o = mainOutput();
        const int n = static_cast<int>(g.accounts.size()), cols = o ? pageCols(pageCards(*o)) : 1;
        const auto go = [&](int to) { g.showWrong = false, g.pageAt = std::clamp(to, 0, std::max(0, n - 1)); };
        switch (sym) {
        case XKB_KEY_Left: case XKB_KEY_ISO_Left_Tab: go((g.pageAt + n - 1) % std::max(1, n)); return;
        case XKB_KEY_Right: case XKB_KEY_Tab: go((g.pageAt + 1) % std::max(1, n)); return;
        case XKB_KEY_Up: if (g.pageAt >= cols) go(g.pageAt - cols); return;
        case XKB_KEY_Down: if (g.pageAt / cols < (n - 1) / cols) go(g.pageAt + cols); return;
        case XKB_KEY_Home: go(0); return;
        case XKB_KEY_End: go(n - 1); return;
        case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_space: pagePick(g.pageAt); return;
        case XKB_KEY_Escape: pageBack(); return;
        default: return;
        }
    }
    if (sym == XKB_KEY_Escape && g.password.empty() && !g.showWrong && !g.switching) ++g.sayAgain;  // where am I
    nudgeFace();
    const bool ctrl = xkb_state_mod_name_is_active(g.xkbState, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    if (g.password.empty() && !(g.tilesShown() && (sym == XKB_KEY_Left || sym == XKB_KEY_Right)) && !((sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) && (g.pinOffered() || g.pinMode)) &&
        !(sym == XKB_KEY_Escape && (g.switching || g.showWrong || g.appsWanted || g.people)) && !(g.switching && !g.prompt) && viewKey(sym))
        return;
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
            g.poppedAt = g.typedAt = g.now();
            if (g.password.empty()) g.reveal = false;
            g.showWrong = false;
            ++g.presses;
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
        if (g.password.empty() && !g.showWrong && g.canPage()) return pageOpen();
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
        g.appsWanted = false;
        clearPassword();
        return;
    default:
        break;
    }
    if (ctrl && (sym == XKB_KEY_u || sym == XKB_KEY_U)) {
        clearPassword();
        return;
    }
    if (ctrl && (sym == XKB_KEY_r || sym == XKB_KEY_R)) {
        toggleReveal();
        return;
    }
    char buf[64];
    typeText(buf, xkb_state_key_get_utf8(g.xkbState, keycode, buf, sizeof(buf)), sizeof buf);
    explicit_bzero(buf, sizeof(buf));
}

// What a key types, into the field.
void typeText(const char *buf, int len, int most) {
    const bool typed = len > 0 && len < most && static_cast<unsigned char>(buf[0]) >= 0x20 && buf[0] != 0x7f;
    if (typed && g.pinMode && (len != 1 || buf[0] < '0' || buf[0] > '9' || g.password.size() >= kMaxPin)) {
        g.clearedDots = 0;  // nothing to take; the dots stay
        g.clearStart = g.now();
        return;
    }
    if (typed && g.password.size() + len <= kMaxPassword) {
        g.password.append(buf, len);
        g.dots.push_back(g.now());
        g.typedAt = g.now();
        g.showWrong = false;
        ++g.presses;
        if (g.pinMode && g.pinLength && g.password.size() == g.pinLength) submit();
    }
}

// ---- the keyboard on the screen (keyboard.hpp) ------------------------------------------

// input.conf's part of it: the person's (on the login screen what their look says), else the machine's.
void keysConf() {
    std::ifstream in(stillwater::iface::accountConfigPath("input.conf"));
    if (!in) in.open(stillwater::machineDir() + "/input.conf");
    g.keysByMouse = g.keysShow = g.keysLeft = g.keysTop = false;
    for (std::string l; std::getline(in, l);) {
        if (l == "osk_auto=2") g.keysByMouse = true;
        if (l == "osk_secret=1") g.keysShow = true;
        if (l == "osk_left=1") g.keysLeft = true;
        if (l == "osk_top=1") g.keysTop = true;
    }
}

Output *outputNamed(uint32_t name) {
    for (auto &o : g.outputs)
        if (o->name == name) return o.get();
    return nullptr;
}

void keysClose() {
    if (!g.keysOn) return;
    Output *o = outputNamed(g.keysOn);
    g.keys->off();
    g.keysOn = 0, g.ptrOnKeys = false;
    g.keyFingers.clear();
    if (o) o->viewTurned = g.now(), viewOutput(*o);
}

// A key of it, as if it were a keyboard's. (What the real one says next, kbModifiers, goes over it.)
void keysKey(uint32_t code, bool down) {
    if (!g.xkbState) return;
    if (down) handleKey(code + 8);
    else if (code == KEY_ESC) g.escapeAt = -1;
    xkb_state_update_key(g.xkbState, code + 8, down ? XKB_KEY_DOWN : XKB_KEY_UP);
}

// Each key's faces, as the core tells the desktop's (crates/compositor/src/osk.rs).
std::string keysFaces() {
    if (!g.keymap || !g.xkbState) return {};
    const xkb_layout_index_t layout = xkb_state_serialize_layout(g.xkbState, XKB_STATE_LAYOUT_EFFECTIVE);
    std::string out = std::string("caps ") + (g.capsLock() ? "1\n" : "0\n");
    for (uint32_t code = 2; code <= 86; ++code) {
        uint32_t f[4] = {};
        for (xkb_level_index_t l = 0; l < 4; ++l) {
            const xkb_keysym_t *syms = nullptr;
            if (xkb_keymap_key_get_syms_by_level(g.keymap, code + 8, layout, l, &syms) < 1) continue;
            static constexpr uint32_t kDead[] = {'`', 0xb4, '^', '~', 0xaf, 0x2d8, 0x2d9, 0xa8, 0x2da, 0x2dd, 0x2c7, 0xb8, 0x2db, 0x345};
            f[l] = syms[0] >= 0xfe50 && syms[0] <= 0xfe5d ? kDead[syms[0] - 0xfe50] : xkb_keysym_to_utf32(syms[0]);
            if (f[l] < 0x20 || (f[l] >= 0x7f && f[l] < 0xa0)) f[l] = 0;
        }
        if (f[0] | f[1] | f[2] | f[3]) {
            out += std::to_string(code);
            for (uint32_t c : f) out += ' ' + std::to_string(c);
            out += '\n';
        }
    }
    return out;
}

void keysSay(const std::string &s) {
    if (g.reader && g.ipc >= 0) ipcSend("LOCK_SAYS now " + s);
}

// Before anything is drawn: it is as things are now, or goes.
void keysSync() {
    if (!g.keysOn) return;
    const Output *o = outputNamed(g.keysOn);
    if (g.phase == Phase::Unlocking && o) return;  // it goes with the rest
    if (!o || !g.prompt || g.page || g.away || g.phase == Phase::Open) return keysClose();
    const bool pad = g.keysPad;
    g.keysPad = g.pinMode;
    g.keys->set(keysLookFor(*o));
    g.keys->faces(keysFaces());
    if (pad != g.keysPad) {  // it isn't as deep
        Output *at = outputNamed(g.keysOn);
        at->viewTurned = g.now(), viewOutput(*at);
        keysSay(g.pinMode ? "Number pad" : "Keyboard");
    }
}

// The field was pressed.
void fieldPressed() {
    Output *o = outputNamed(g.pressOn);
    if (!o || g.keysOn == o->name || !g.prompt || g.page || g.phase != Phase::Input) return;
    keysConf();
    if (!g.byFinger && !g.keysByMouse) return;
    keysClose();
    if (!g.keys)
        g.keys = std::make_unique<Keyboard>(Keyboard::Hooks{
            keysKey,
            [](char c) {
                noteInput();
                if (g.phase == Phase::Input && g.failAt < 0) typeText(&c, 1, 2);
            },
            [] {
                if (g.phase == Phase::Input && g.failAt < 0) g.pinMode = false, clearPassword();
            },
            keysClose,
            keysSay,
        });
    g.keysOn = o->name;
    g.keysPad = g.pinMode;
    g.keys->set(keysLookFor(*o));
    o->viewTurned = g.now();
    viewOutput(*o);
    keysSay(std::string(g.pinMode ? "Number pad" : "Keyboard") + (g.keysShow ? "" : ". Its keys aren't said. The on-screen keyboard's settings can turn that on"));
    redrawAll();
    if (getenv("STILLWATER_LOCK_TEST_PASSWORD")) fprintf(stderr, "stillwater-lock: keyboard %s\n", g.keys->describe().c_str());
}

bool keysAt(const Output *o, double x, double y) {
    if (!o || !keysAre(*o) || g.phase == Phase::Unlocking) return false;
    const Keyboard::Area a = g.keys->area();
    return x >= a.x && y >= a.y && x < a.x + a.w && y < a.y + a.h;
}

// The account tiles from EVENT:USERS (the plugin's usersJson()).
void usersLine(const std::string &json) {
    const stillwater::json::Value v = stillwater::json::parse(json);
    if (!v.isObject()) return;
    const stillwater::json::Value *users = v.get("users");
    if (!users || !users->isArray()) return;
    std::vector<std::string> names;
    for (const auto &a : g.accounts) names.push_back(a.name);
    g.accounts.clear();
    for (const auto &u : users->a) {
        Lock::Account a;
        a.name = u.str("name");
        a.display = u.str("display");
        a.uid = static_cast<uint32_t>(u.num("uid"));
        const auto *un = u.get("unlocked");
        a.unlocked = un && un->b;
        const auto *here = u.get("here");
        a.here = here && here->b;
        const auto *kept = u.get("kept");
        a.kept = kept && kept->b;
        if (g.greeter && a.uid == getuid()) continue;  // the compositor's own account: no tile
        if (!a.name.empty()) g.accounts.push_back(a);
    }
    g.activeUid = static_cast<uint32_t>(v.num("activeUid", getuid()));
    g.activeName = v.str("active");
    const auto *rem = v.get("remember");
    g.remember = rem && rem->b;
    const auto *sw = v.get("switch");
    g.canSwitch = sw && sw->b && !g.greeter;
    if (g.people) {
        const uint32_t was = g.from;
        const std::string at = g.pageAt < static_cast<int>(names.size()) ? names[static_cast<size_t>(g.pageAt)] : "";
        g.from = static_cast<uint32_t>(v.num("from"));
        const bool first = !std::exchange(g.pageKnown, true);
        if (first && g.canPage()) g.page = true;
        if (g.page && !g.canPage()) g.page = false;
        if (g.page) {
            // In the look of whoever was there last, whose card it starts on.
            const auto index = [](auto &&is) { return static_cast<int>(std::find_if(g.accounts.begin(), g.accounts.end(), is) - g.accounts.begin()); };
            const int n = static_cast<int>(g.accounts.size());
            const bool other = first || was != g.from;
            const int i = other ? index([](const auto &a) { return a.uid == g.from; }) : index([&](const auto &a) { return a.name == at; });
            g.pageAt = i < n ? i : 0;
            if (other) wearLook(i < n ? g.from : g.accounts[0].uid);
            g.picturesTold.clear();  // (asked again: whoever draws them may be new)
            g.title.clear();
            return redrawAll();
        }
    }
    if (g.phase == Phase::Input && g.password.empty() && !g.switching)
        for (size_t i = 0; i < g.accounts.size(); ++i)
            if (g.accounts[i].uid == g.activeUid) g.selected = static_cast<int>(i);
    // Whoever is picked signed out, or in, meanwhile: now a password is wanted, or not.
    if (g.greeter && g.switching && g.phase == Phase::Input)
        for (size_t i = 0; i < g.accounts.size(); ++i)
            if (g.accounts[i].uid == g.switchUid && g.accounts[i].here == g.prompt) return selectAccount(static_cast<int>(i));
    // The greeter with nobody on screen: the first person's tile (there is no "unlock" to go to).
    if (g.greeter && g.activeUid == getuid() && g.phase == Phase::Input && g.password.empty() && !g.accounts.empty() &&
        (!g.switching || g.selected < 0)) {
        selectAccount(0);
        return;
    }
    // The account on screen isn't ours: its own password unlocks (no PIN: the PIN is ours).
    if (g.pinUser().empty()) g.pinMode = false, g.pinUsable = false;
    g.title = g.ownAccount() || g.activeName.empty() ? g.title : "Locked \xc2\xb7 " + g.activeName;
    redrawAll();
}

// A tile picked: the account on screen unlocks, another is switched to.
void selectAccount(int i) {
    if (i < 0 || i >= static_cast<int>(g.accounts.size())) return;
    g.selected = i;
    const Lock::Account &a = g.accounts[static_cast<size_t>(i)];
    if (g.greeter && !g.page) wearLook(a.uid);
    if (a.uid == g.activeUid) {
        g.switching = false;
        g.prompt = true;
        g.title = a.uid == getuid() ? "Locked" : "Locked \xc2\xb7 " + (a.display.empty() ? a.name : a.display);
    } else {
        g.switching = true;
        g.switchName = a.name;
        g.switchUid = a.uid;
        g.prompt = g.greeter ? !a.here : !(g.remember && a.unlocked);
        const std::string who = a.display.empty() ? a.name : a.display;
        // The greeter with nobody on screen signs in (or back in); a person's lock switches.
        if (g.greeter && (a.here || a.kept)) g.title = who + " is signed in";
        else if (g.greeter && g.activeUid == getuid()) g.title = (a.unlocked ? "Welcome back, " : "Sign in as ") + who;
        else g.title = "Switch to " + who + (g.prompt ? "" : " \xc2\xb7 Enter");
    }
    g.pinRefresh();
    g.pinMode = g.prompt && g.pinOffered();
    clearPassword();
    redrawAll();
}

// The people page over somebody's login screen, in their look.
void pageOpen() {
    if (!g.canPage() || g.page || g.phase != Phase::Input) return;
    clearPassword();
    powerMenu(false);
    g.page = true;
    g.pageAt = std::max(0, g.selected);
    redrawAll();
}
// Their desk (their lock there asks, or nobody does), or their login screen.
void pagePick(int i) {
    if (!g.page || g.phase != Phase::Input || i < 0 || i >= static_cast<int>(g.accounts.size())) return;
    g.pageAt = i;
    if (!g.accounts[static_cast<size_t>(i)].here) g.page = false, g.inputAt = g.now();
    selectAccount(i);
    if (g.page) submit(), redrawAll();
}
void pageBack() {
    if (const int i = g.fromAt(); i >= 0) pagePick(i);
}

// EVENT:LOCK_MEDIA {...}: the player on, {} for none.
void mediaLine(const std::string &json) {
    const stillwater::json::Value v = stillwater::json::parse(json);
    if (!v.isObject()) return;
    auto flag = [&](const char *k) { const auto *x = v.get(k); return x && x->b; };
    Lock::Media m;
    m.bus = v.str("bus");
    m.title = v.str("title");
    m.artist = v.str("artist");
    m.album = v.str("album");
    m.app = v.str("app");
    m.toggle = flag("toggle");
    m.seek = flag("seek");
    m.art = v.str("art");
    m.playing = flag("playing");
    m.previous = flag("previous");
    m.next = flag("next");
    m.positionUs = static_cast<int64_t>(v.num("positionUs"));
    m.lengthUs = static_cast<int64_t>(v.num("lengthUs"));
    m.stampMs = static_cast<uint64_t>(v.num("stampMs"));
    if (const auto *n = v.get("upNext"); n && n->isArray())
        for (const auto &e : n->a) m.upNext.push_back({e.str("id"), e.str("title"), e.str("artist")});
    if (m.playing) g.pausedHere.clear();
    g.media = std::move(m);
    redrawAll();
}

// EVENT:LOCK_APPS {...}: how many apps have windows, and past the password which.
void appsLine(const std::string &json) {
    const stillwater::json::Value v = stillwater::json::parse(json);
    if (!v.isObject()) return;
    Lock::Apps a;
    a.count = static_cast<int>(v.num("count"));
    a.windows = static_cast<int>(v.num("windows"));
    if (const auto *l = v.get("apps"); l && l->isArray() && g.phase == Phase::Open)
        for (const auto &e : l->a) a.list.push_back({e.str("id"), e.str("name"), e.str("icon"), static_cast<int>(e.num("windows"))});
    g.apps = std::move(a);
    redrawAll();
}

// ---- the view (view.md) -------------------------------------------------------------------------------

// One item of a part.
struct ViewItem {
    std::string json;
    bool any = false;
    explicit ViewItem(const std::string &id) { json = "{\"id\":" + quoted(id) + ",\"f\":["; }
    void add(const char *k, const std::string &v) { json += (any ? ",[" : "[") + quoted(k) + ',' + quoted(v) + ']', any = true; }
    void flag(const char *k, bool v) { add(k, v ? "true" : "false"); }
    void num(const char *k, double v) {
        char b[32];
        snprintf(b, sizeof b, "%.3f", v);
        add(k, v == std::floor(v) ? std::to_string(static_cast<long long>(v)) : b);
    }
};
void viewPart(const char *name, const std::vector<ViewItem> &items, uint64_t stampMs = 0) {
    std::string m = "PART {\"part\":" + quoted(name) + ",\"stampMs\":" + std::to_string(stampMs) + ",\"items\":[";
    for (size_t i = 0; i < items.size(); ++i) m += (i ? "," : "") + items[i].json + "]}";
    m += "]}";
    std::string &last = g.viewParts[name];
    if (last == m) return;
    if (!last.empty()) explicit_bzero(last.data(), last.size());
    last = m;
    g.view.send(m);
}
std::string viewId(const std::string &real) { return std::to_string(std::hash<std::string>{}(real)); }
// A cover or an app's icon goes along open, once: the view can open nothing, and we decode nothing. Answered: what it is called there.
std::string viewPicture(const std::string &file) {
    if (file.empty()) return "";
    const std::string id = viewId(file);
    if (!g.viewArt.insert(id).second) return id;
    const int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    struct stat st{};
    if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) g.view.send("ART " + id, fd);
    else if (fd >= 0) close(fd);
    return id;
}

// The look on: theirs, or the one of whoever is picked. Again whenever something in it changed.
void viewLook() {
    if (!g.viewOn) return;
    if (palette().font != g.viewFont) g.viewFont = palette().font, sendFonts(g.view);
    if (std::string l = "LOOK 0 " + lookJson(g.viewPlain); l != g.viewLook) g.view.send(g.viewLook = std::move(l));
}

// The people page: where the cards are, and everybody's look for theirs. The theme's reader has one account at a time, so
// each is put in place for it.
void viewPageSync() {
    namespace acc = stillwater::account;
    if (!g.people || !g.pageKnown) return;
    std::string m = std::string("PAGE {\"on\":") + (g.page ? "true" : "false");
    if (const Output *o = mainOutput(); g.page && o) {
        bool other = false;
        for (const auto &a : g.accounts) {
            const std::string which = lookStamp(a.uid) + (g.dark ? " d" : " l"), home = looksDir(a.uid, "-small");
            std::string &told = g.viewCards[a.uid];
            if (told == which) continue;
            told = which, other = true;
            int dark = -1;
            const bool has = stillwater::look::layOut(stillwater::look::pathOf(a.uid), home, dark);
            acc::setCurrent(has ? acc::mirrored(a.uid, home) : acc::primary());
            setDarkOverride(dark >= 0 ? dark : g.dark);
            g.view.send("LOOK " + std::to_string(a.uid) + ' ' + lookJson(false));
        }
        if (other) wearAccount();
        const std::vector<Box> cards = pageCards(*o);
        const int from = g.fromAt();
        const auto name = [](const Lock::Account &a) { return a.display.empty() ? a.name : a.display; };
        const auto flag = [](bool v) { return v ? "true" : "false"; };
        m += ",\"at\":" + std::to_string(g.accounts[static_cast<size_t>(g.pageAt)].uid) + ",\"radius\":" + std::to_string(cards.empty() ? 0.0f : cardRadius(cards[0])) +
             ",\"back\":" + quoted(from >= 0 ? name(g.accounts[static_cast<size_t>(from)]) : "") +
             ",\"hint\":" + quoted(g.showWrong ? g.wrongText : "Choose who is using this computer") + ",\"wrong\":" + flag(g.showWrong) + ",\"cards\":[";
        for (size_t i = 0; i < cards.size(); ++i) {
            const auto &a = g.accounts[i];
            const Box &c = cards[i];
            char at[96];
            snprintf(at, sizeof at, "\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d}", static_cast<int>(c.x), static_cast<int>(c.y), static_cast<int>(c.w), static_cast<int>(c.h));
            m += std::string(i ? "," : "") + "{\"uid\":" + std::to_string(a.uid) + ",\"name\":" + quoted(name(a)) + ",\"in\":" + flag(a.here || a.kept) + ",\"live\":" + flag(a.here) + ',' + at;
        }
        m += ']';
    }
    m += '}';
    if (m != g.viewPage) g.view.send(g.viewPage = m);
}

// Tells the view what changed. The typed text goes along only while it is shown.
void viewSync() {
    if (!g.viewOn) return;
    if (g.viewArt.size() > 80) g.viewArt.clear(), g.view.send("ART ");
    viewPageSync();
    const bool busy = g.phase == Phase::Verifying || g.phase == Phase::Waiting;
    ViewItem l("lock");
    l.add("phase", g.phase == Phase::Unlocking ? "unlocking" : g.phase == Phase::Open ? "open" : busy ? "checking" : g.showWrong ? "wrong" : "idle");
    l.num("length", static_cast<double>(g.dots.size()));
    l.num("presses", g.presses);
    l.num("tries", g.tries);
    const bool mayReveal = !g.password.empty() && g.phase == Phase::Input;
    l.flag("can-reveal", mayReveal);
    if (mayReveal && g.reveal) l.add("text", g.password);
    l.add("message", busy ? g.busyText : g.showWrong ? g.wrongText : g.hintLine());
    l.flag("prompt", g.prompt);
    l.flag("pin", g.pinMode);
    l.flag("pin-offered", g.pinOffered());
    if (g.pinMode) l.num("pin-length", static_cast<double>(g.pinLength));
    l.flag("caps", g.capsLock() && !g.pinMode);
    l.flag("finger", g.fingerScanning);
    l.flag("face", g.faceLooking);
    l.add("title", g.title);
    l.flag("awake", g.awake);
    l.flag("can-switch", g.switchOffered());
    l.flag("closes-apps", g.appsOpen());
    l.add("armed", g.armed);
    l.num("power-key", g.powerKeys);
    l.flag("wants-apps", g.appsWanted);
    const size_t half = g.clockText.find(' ');
    l.add("clock", g.clockText.substr(0, half));
    l.add("half", half == std::string::npos ? "" : g.clockText.substr(half + 1));
    l.add("date", g.dateText);
    l.num("minute", static_cast<double>(time(nullptr) / 60));
    if (g.greeter) {
        const auto &n = g.sys;
        l.add("network", n.net == lockstatus::Status::Wired ? "Wired" : n.net == lockstatus::Status::Wifi ? (n.netName.empty() ? "Wi-Fi" : n.netName) : "Offline");
        l.add("network-kind", n.net == lockstatus::Status::Wired ? "wired" : n.net == lockstatus::Status::Wifi ? "wifi" : "other");
    }
    viewPart("lock", {l});

    std::vector<ViewItem> items;
    if (g.tilesShown())
        for (size_t i = 0; i < g.accounts.size(); ++i) {
            const auto &a = g.accounts[i];
            ViewItem v(std::to_string(a.uid));
            v.add("name", a.display.empty() ? a.name : a.display);
            v.flag("current", static_cast<int>(i) == g.selected);
            v.flag("on-screen", a.uid == g.activeUid);
            v.flag("signed-in", a.unlocked || a.kept);
            items.push_back(v);
        }
    viewPart("accounts", items);

    items.clear();
    std::vector<ViewItem> next;
    const auto &m = g.media;
    if (g.mediaShown()) {
        const std::string id = viewId(m.bus);
        ViewItem v(id);
        v.add("title", m.title), v.add("artist", m.artist), v.add("album", m.album), v.add("app", m.app);
        v.flag("playing", m.playing), v.flag("active", true), v.flag("can-toggle", m.toggle), v.flag("can-next", m.next), v.flag("can-previous", m.previous);
        v.flag("can-seek", m.seek);
        v.num("length", static_cast<double>(m.lengthUs) / 1e6);
        v.num("position", static_cast<double>(m.positionUs) / 1e6);
        v.num("rate", 1);
        v.add("cover", viewPicture(m.art));
        items.push_back(v);
        for (const auto &n : m.upNext) {
            ViewItem t(viewId(n.id));
            t.add("player", id), t.add("title", n.title), t.add("artist", n.artist);
            next.push_back(t);
        }
    }
    viewPart("players", items, m.stampMs);
    viewPart("up-next", next);

    ViewItem b("battery");
    b.flag("present", g.sys.hasBattery);
    if (g.sys.hasBattery) b.num("percent", g.sys.percent), b.flag("charging", g.sys.charging), b.flag("plugged", g.sys.onAc);
    viewPart("battery", {b});

    items.clear();
    ViewItem all("all");
    all.num("count", g.apps.count);
    all.num("windows", g.apps.windows);
    items.push_back(all);
    if (g.phase == Phase::Open)
        for (const auto &a : g.apps.list) {
            ViewItem v(a.id);
            v.add("name", a.name), v.add("icon", viewPicture(a.icon)), v.num("windows", a.windows);
            items.push_back(v);
        }
    viewPart("open-apps", items);
}

void viewOutput(Output &o) {
    if (g.people && !g.pageKnown && g.now() < kUsersWait) return;  // the page, or somebody's login screen: not one and then the other
    if (g.viewOn && o.configured && o.w > 0 && o.h > 0) {
        const Keyboard::Area a = seen(o);
        g.view.output(static_cast<int>(o.name), a.w, a.h, o.scale(), &o == mainOutput()), o.viewTold = true;
    }
}

void viewStop();

// The plain screen until it is back. What was typed stays; past the password, it's asked again.
void viewFailed(const char *why) {
    if (!g.viewOn) return;
    fprintf(stderr, "stillwater-lock: the lock screen's drawing is gone (%s): the plain one\n", why);
    const bool good = g.now() - g.viewSince > 60.0f;
    viewStop();
    g.viewFails = good ? 1 : g.viewFails + 1;
    static constexpr float kAgain[] = {1, 5, 30, 60, 120};
    g.viewAgainAt = !g.viewSent && g.viewFails <= static_cast<int>(std::size(kAgain)) ? g.now() + kAgain[g.viewFails - 1] : -1;
    if (g.viewFails >= 2) g.viewPlain = true;
    lockAgain();
    redrawAll();
}

void viewAct(const std::string &action, const std::string &target, double value);
void viewStart() {
    g.view.onAct = viewAct;
    g.view.onFrame = [](int id) {
        for (auto &o : g.outputs)
            if (static_cast<int>(o->name) == id) draw(*o, g.now());
    };
    g.viewAgainAt = -1;
    g.viewSince = g.now();
    g.viewOn = g.view.start(g.shm);
    if (!g.viewOn) return void(fprintf(stderr, "stillwater-lock: no stillwater-lock-view: the plain screen\n"));
    viewLook();
    viewSync();
    for (auto &o : g.outputs) viewOutput(*o);
    ipcSend("LOCK_APPS count");
}
void viewStop() {
    g.viewOn = false;
    g.view.stop();
    for (auto &[k, v] : g.viewParts) explicit_bzero(v.data(), v.size());
    g.viewParts.clear();
    g.viewLook.clear(), g.viewFont.clear(), g.viewPage.clear();
    g.viewArt.clear(), g.viewCards.clear();
    g.viewMenu = -1;
    g.appsWanted = false;
    g.escapeAt = g.wantMinuteAt = -1;
    for (auto &o : g.outputs) {
        o->viewSerial = 0;
        o->viewTold = false;
        if (o->frame) wl_callback_destroy(o->frame), o->frame = nullptr;
    }
}
// Another theme: whatever was wrong with the last one is over.
void viewForgive() {
    g.viewFails = 0;
    g.viewPlain = false;
    if (!g.viewOn && !g.viewSent && g.shm) viewStart();
}

// The greeter as the lock screen of whoever is picked: from here on everything that reads a setting reads theirs, out of what
// their interface left with the core. Nobody's yet: the look as shipped.
void wearLook(uint32_t uid) {
    const std::string which = lookStamp(uid);
    g.worn = uid;
    if (which == g.wornFile) return;
    g.wornFile = which;
    g.wornDark = -1;
    g.wornHome = looksDir(uid, "");
    if (!stillwater::look::layOut(stillwater::look::pathOf(uid), g.wornHome, g.wornDark)) g.wornHome.clear();
    wearAccount();
    viewForgive();
    reloadTheme();
}

// Restart, Shut down, closing: the first act only asks (the view is told: `armed`), a second one does it.
bool secondTime(const std::string &what) {
    if (g.armed == what && g.now() <= g.armedUntil) return g.armed.clear(), true;
    g.armed = what;
    g.armedUntil = g.now() + kAskAgainFor;
    return false;
}

// What the view asked, in answer to a click or a key.
void viewAct(const std::string &action, const std::string &target, double value) {
    if (!g.viewOn || g.phase == Phase::Unlocking) return;
    if (action == "menu") {
        const int id = atoi(target.c_str());
        if (value != 0) g.viewMenu = id;
        else if (g.viewMenu == id) g.viewMenu = -1;
        return;
    }
    if (action == "menu-row") {
        g.viewRowOf = target == "power" || target == "apps" ? target : "";
        g.viewRow = std::clamp(static_cast<int>(value), 0, 9);
        return;
    }
    if (action == "page-hover" || action == "page-pick") {
        for (size_t i = 0; g.page && g.phase == Phase::Input && i < g.accounts.size(); ++i)
            if (std::to_string(g.accounts[i].uid) == target) {
                if (action == "page-pick") return pagePick(static_cast<int>(i));
                g.pageAt = static_cast<int>(i);
                return redrawAll();
            }
        return;
    }
    if (action == "page-back") return pageBack();
    noteInput();
    const bool input = g.phase == Phase::Input && g.failAt < 0;
    if (action == "field") {
        if (input) fieldPressed();
    } else if (action == "reveal") {
        if (input) toggleReveal();
    } else if (action == "submit") {
        if (input) submit();
    } else if (action == "clear") {
        if (input) clearPassword();
    } else if (action == "use-pin") {
        if (input && (g.pinOffered() || g.pinMode)) g.pinMode = value != 0 && g.pinOffered(), clearPassword();
    } else if (action == "pick-account") {
        for (size_t i = 0; input && g.tilesShown() && i < g.accounts.size(); ++i)
            if (std::to_string(g.accounts[i].uid) == target && static_cast<int>(i) != g.selected) {
                g.appsWanted = false;
                selectAccount(static_cast<int>(i));
                if (g.greeter && g.switching && !g.prompt) submit();  // signed in: their own lock asks, or nobody
                break;
            }
    } else if (action == "show-apps") {
        if (input) g.appsWanted = value != 0;
    } else if (action == "unlock") {
        if (g.phase == Phase::Open) beginUnlock(0);
    } else if (action == "close-all") {
        if (secondTime("close-all")) ipcSend("LOCK_APPS close all");
    } else if (action == "close-app") {
        const bool listed = std::any_of(g.apps.list.begin(), g.apps.list.end(), [&](const auto &a) { return a.id == target; });
        if (g.phase == Phase::Open && listed && secondTime("close-app " + target)) ipcSend("LOCK_APPS close " + target);
    } else if (action == "suspend") {
        suspendNow();
    } else if (action == "screen-off") {
        screenOff();
    } else if (action == "switch-user") {
        if (input && g.canPage()) pageOpen();
        else if (input && g.canSwitch) ipcSend("SWITCH_USER");
    } else if (action == "restart" || action == "shut-down") {
        if (secondTime(action)) ipcSend(action == "restart" ? "POWER reboot" : "POWER off");
    } else if (g.mediaShown()) {
        if (action == "play-item") {
            for (const auto &n : g.media.upNext)
                if (viewId(n.id) == target) {
                    mediaDo("goto " + n.id);
                    break;
                }
        } else if (target == viewId(g.media.bus)) {
            if (action == "play-pause") mediaDo("play");
            else if (action == "next" || action == "previous") mediaDo(action);
            else if (action == "seek" && g.media.seek) mediaDo("seek " + std::to_string(std::max(0.0, value)));
        }
    }
    redrawAll();
}

// What the screen reader says now, if anything (parts/speech_part.* passes it on). The password isn't handed to what makes the words.
void speak() {
    lockwords::Scene s;
    s.on = g.reader && g.ipc >= 0 && g.locked && !g.away && !g.page && g.phase != Phase::Unlocking;
    if (s.on) {
        const bool busy = g.phase == Phase::Verifying || g.phase == Phase::Waiting;
        s.title = g.title, s.time = g.clockText, s.date = g.dateText, s.hint = g.hintLine();
        s.asks = g.prompt, s.pin = g.pinMode, s.pinLength = static_cast<int>(g.pinLength);
        s.empty = g.dots.empty(), s.shown = g.reveal, s.caps = g.capsLock() && !g.pinMode;
        if (g.fingerScanning) s.finger = g.fingerSwipe ? "Swipe your finger" : "Touch the fingerprint reader";
        s.message = busy ? g.busyText : g.showWrong ? g.wrongText : "";
        s.tries = g.tries, s.past = g.phase == Phase::Open, s.asked = g.sayAgain;
        // The menu's entries, in the words both screens draw.
        static const char *kPower[] = {"Sleep", "Turn off the screen", "Restart", "Shut down", "Switch user"}, *kApps[] = {"See which apps are open", "Close all"};
        const bool view = g.viewOn && g.viewMenu >= 0, apps = view && g.viewRowOf == "apps";
        if (g.powerOpen || view) {
            const int rows = apps ? 2 : view && g.switchOffered() ? 5 : PowerRows, row = view ? g.viewRow - 1 : g.powerRow;
            s.menu = apps ? "Open apps, menu" : "Power menu";
            if (row >= 0 && row < rows) s.row = std::string(apps ? kApps[row] : kPower[row]) + ", " + std::to_string(row + 1) + " of " + std::to_string(rows);
            const std::string armed = view ? g.armed : g.powerAsk == RowRestart ? "restart" : g.powerAsk == RowOff ? "shut-down" : "";
            if (!armed.empty())
                s.armed = std::string("Press Enter again to ") + (armed == "restart" ? "restart" : armed == "shut-down" ? "shut down" : "close them all") +
                          (armed != "close-all" && g.appsOpen() ? ". Open apps are closed" : "");
        }
    }
    const lockwords::Say say = g.words.look(s);
    if (!say.words.empty()) ipcSend((say.after ? "LOCK_SAYS after " : "LOCK_SAYS now ") + say.words);
}

void ipcLine(const std::string &line) {
    if (line.rfind("EVENT:USERS ", 0) == 0) {
        usersLine(line.substr(12));
    } else if (line.rfind("EVENT:READER ", 0) == 0) {
        g.reader = line == "EVENT:READER on";
    } else if (line.rfind("EVENT:DARK ", 0) == 0) {
        g.dark = line.size() > 11 && line[11] == '1' ? 1 : 0;
        setDarkOverride(g.darkNow());
        reloadTheme();
    } else if (line.rfind("EVENT:ON_SCREEN ", 0) == 0 && !g.greeter) {
        g.away = line[16] == '0';
        // Nothing half done is waiting on return: no menu, no half of a password, no list of apps.
        if (g.away && g.phase == Phase::Open) lockAgain();
        powerMenu(false);
        if (g.viewOn) g.view.send("CLOSE");
        if (g.phase == Phase::Input) clearPassword();
        if (!g.away) {
            g.backAt = g.now(), g.fingerRetryAt = g.faceRetryAt = 0;
            for (auto &o : g.outputs) o->frameAt = g.now() - kFrameStale;  // asked for while away: don't wait for it
        }
        redrawAll();
    } else if (line.rfind("EVENT:LOOK ", 0) == 0 && g.greeter) {  // somebody's is new
        const uint32_t uid = static_cast<uint32_t>(strtoul(line.c_str() + 11, nullptr, 10));
        if (uid && uid == g.worn) wearLook(uid);
        else if (g.page) redrawAll();
    } else if (line.rfind("EVENT:LOCK_MEDIA ", 0) == 0) {
        mediaLine(line.substr(17));
    } else if (line.rfind("EVENT:LOCK_APPS ", 0) == 0) {
        appsLine(line.substr(16));
    } else if (line.rfind("EVENT:POWER failed", 0) == 0 && g.phase == Phase::Input) {
        g.wrongText = "The system refused. Unlock and use the power menu";
        g.showWrong = true;
        redrawAll();
    } else if (line == "SWITCH_GO" && g.phase == Phase::Waiting) {
        beginUnlock(0);
    } else if (line.rfind("SWITCH_FAIL", 0) == 0 && g.phase == Phase::Waiting) {
        g.wrongText = line.size() > 12 ? line.substr(12) : "The switch failed";
        g.phase = Phase::Input;
        g.verifyEnd = g.wrongStart = g.now();
        g.showWrong = true;
        // A switch from the tiles fails back to the lock (still locked); a switch prompt goes.
        if (!g.tilesShown() && !g.people) g.failAt = g.now() + kFailHold;
        redrawAll();
    } else if (line == "LOCK_REAL" && g.switching && g.phase != Phase::Waiting && g.phase != Phase::Unlocking) {
        // The idle lock fired over a switch prompt: this is the lock now.
        g.switching = false;
        g.title = "Locked";
        g.pinRefresh();
        g.pinMode = g.pinOffered();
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
void kbLeave(void *, wl_keyboard *, uint32_t, wl_surface *) { g.escapeAt = -1; }
void kbKey(void *, wl_keyboard *, uint32_t, uint32_t, uint32_t key, uint32_t state) {
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) {
        if (g.xkbState && xkb_state_key_get_one_sym(g.xkbState, key + 8) == XKB_KEY_Escape) g.escapeAt = -1;
        return;
    }
    handleKey(key + 8);
    redrawAll();
}
void kbModifiers(void *, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t group) {
    if (g.xkbState) xkb_state_update_mask(g.xkbState, dep, lat, lck, 0, 0, group);
}
void kbRepeat(void *, wl_keyboard *, int32_t, int32_t) {}
const wl_keyboard_listener kKeyboardListener = {kbKeymap, kbEnter, kbLeave, kbKey, kbModifiers, kbRepeat};

// The pointer over the view's frame is the view's. False: the lock's own.
bool viewPointer(char kind, uint32_t button = 0, double dy = 0, double dx = 0) {
    if (!g.pointerOn || !viewFrame(*g.pointerOn) || g.phase == Phase::Unlocking) return false;
    char m[128];
    snprintf(m, sizeof m, "PTR %d %c %.2f %.2f %u %.2f %.2f", static_cast<int>(g.pointerOn->name), kind, g.px, g.py, button, dy, dx);
    g.view.send(m);
    return true;
}

// The pointer: what it is over is what the last frame drew there.
void pointerHover() {
    const int was = g.hover;
    g.hover = HitNone;
    if (g.pointerOn)
        for (const Hit &h : g.pointerOn->hits)
            if (h.box.in(g.px, g.py)) g.hover = h.id;
    if (g.page && g.phase == Phase::Input && g.hover != was && g.hover >= HitAccount) g.pageAt = g.hover - HitAccount;
    if (g.hover != was) redrawAll();
}
// Where the pointer (or a finger) is: on an output, less what the keyboard has of it.
void pointAt(Output *o, double x, double y) {
    const Keyboard::Area a = o ? seen(*o) : Keyboard::Area{};
    g.pointerOn = o;
    g.px = x - a.x, g.py = y - a.y;
}
constexpr int kMouseFinger = -1;
// The mouse over the keyboard is a finger of its. True: it has it.
bool pointerOnKeys(Output *o, double x, double y) {
    if (g.keysOn && g.keys->has(kMouseFinger)) return g.keys->finger(kMouseFinger, Keyboard::Moved, x, y), redrawAll(), true;
    const bool was = g.ptrOnKeys;
    g.ptrOnKeys = keysAt(o, x, y);
    if (g.ptrOnKeys) g.rawX = x, g.rawY = y;
    if (g.ptrOnKeys && !was) viewPointer('l'), g.pointerOn = nullptr, pointerHover();
    if (!g.ptrOnKeys && was) pointAt(o, x, y), viewPointer('e');
    return g.ptrOnKeys;
}
void ptrEnter(void *, wl_pointer *, uint32_t, wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    g.mouseOn = nullptr;
    for (auto &o : g.outputs)
        if (o->surface == s) g.mouseOn = o.get();
    const double px = wl_fixed_to_double(x), py = wl_fixed_to_double(y);
    if (pointerOnKeys(g.mouseOn, px, py)) return;
    pointAt(g.mouseOn, px, py);
    viewPointer('e');
    pointerHover();
}
void ptrLeave(void *, wl_pointer *, uint32_t, wl_surface *) {
    if (g.keysOn && g.keys->has(kMouseFinger)) g.keys->finger(kMouseFinger, Keyboard::Cancel, 0, 0);
    g.ptrOnKeys = false;
    g.mouseOn = nullptr;
    viewPointer('l');
    g.pointerOn = nullptr;
    pointerHover();
}
void ptrMotion(void *, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) {
    const double px = wl_fixed_to_double(x), py = wl_fixed_to_double(y);
    noteInput();
    if (pointerOnKeys(g.mouseOn, px, py)) return;
    pointAt(g.mouseOn, px, py);
    if (!viewPointer('m')) pointerHover();
}
void press(uint32_t button, uint32_t state) {
    if (g.pointerOn && state == WL_POINTER_BUTTON_STATE_PRESSED) g.pressOn = g.pointerOn->name;
    if (viewPointer(state == WL_POINTER_BUTTON_STATE_PRESSED ? 'p' : 'r', button)) return noteInput();
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    noteInput();
    if (!g.pointerOn || g.phase == Phase::Unlocking) return;
    pointerHover();
    const int h = g.hover;
    if (g.powerOpen && h != HitPower && h != HitMenu && (h < HitMenuRow || h >= HitMenuRow + PowerRows)) {
        powerMenu(false);  // a click anywhere else closes it
    } else if (h == HitPower) {
        powerMenu(!g.powerOpen);
        g.powerRow = -1;  // the pointer's: no row is marked until it's on one
    } else if (h >= HitMenuRow && h < HitMenuRow + PowerRows) {
        powerAction(h - HitMenuRow);
    } else if (h == HitEye) {
        toggleReveal();
    } else if (h == HitField) {
        fieldPressed();
    } else if (h == HitBack) {
        pageBack();
    } else if (h == HitSwitch) {
        if (g.canPage()) pageOpen();
        else ipcSend("SWITCH_USER");
    } else if (h >= HitAccount && g.page) {
        pagePick(h - HitAccount);
    } else if (h >= HitAccount && g.phase == Phase::Input) {
        if (h - HitAccount != g.selected) selectAccount(h - HitAccount);
        if (g.greeter && g.switching && !g.prompt) submit();  // signed in: their own lock asks, or nobody
    }
    redrawAll();
    pointerHover();  // what's under it now (a menu opened or closed)
}
void ptrButton(void *, wl_pointer *, uint32_t, uint32_t, uint32_t button, uint32_t state) {
    const bool down = state == WL_POINTER_BUTTON_STATE_PRESSED, held = g.keysOn && g.keys->has(kMouseFinger);
    if (g.ptrOnKeys || held) {
        noteInput();
        if (button == BTN_LEFT && down != held) g.keys->finger(kMouseFinger, down ? Keyboard::Down : Keyboard::Up, float(g.rawX), float(g.rawY)), redrawAll();
        return;
    }
    if (down) g.byFinger = false;
    press(button, state);
}

// Fingers. The core gives them as they are (we have a wl_touch): on the keyboard each is a finger of its; elsewhere one counts, and
// is the pointer: a tap presses, moved up or down it turns the wheel, sideways it drags (the media card's line).
void touchDown(void *, wl_touch *, uint32_t, uint32_t, wl_surface *s, int32_t id, wl_fixed_t fx, wl_fixed_t fy) {
    Output *o = nullptr;
    for (auto &out : g.outputs)
        if (out->surface == s) o = out.get();
    const bool dark = g.screenOffAt >= 0;
    noteInput();
    if (!o || dark) return;  // it only woke the screen
    const double x = wl_fixed_to_double(fx), y = wl_fixed_to_double(fy);
    if (keysAt(o, x, y)) {
        g.keyFingers[id] = o->name;
        g.keys->finger(id, Keyboard::Down, float(x), float(y));
        g.keyAt[id] = {x, y};
        redrawAll();
    } else if (!g.finger1) {
        g.finger1 = Lock::Finger{id, o->name, x, y, y, Lock::Finger::Down};
    }
}
void touchMotion(void *, wl_touch *, uint32_t, int32_t id, wl_fixed_t fx, wl_fixed_t fy) {
    const double x = wl_fixed_to_double(fx), y = wl_fixed_to_double(fy);
    if (g.keyFingers.count(id)) {
        g.keyAt[id] = {x, y};
        g.keys->finger(id, Keyboard::Moved, float(x), float(y));
        return redrawAll();
    }
    auto &f = g.finger1;
    Output *o = f && f->id == id ? outputNamed(f->on) : nullptr;
    if (!o) return;
    noteInput();
    if (f->does == Lock::Finger::Down && std::hypot(x - f->x, y - f->y) > 10) {
        f->does = std::fabs(y - f->y) >= std::fabs(x - f->x) ? Lock::Finger::Scrolls : Lock::Finger::Drags;
        g.byFinger = true;
        pointAt(o, f->x, f->y);
        viewPointer('e');
        if (f->does == Lock::Finger::Drags) pointerHover(), press(BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
    }
    if (f->does == Lock::Finger::Scrolls) viewPointer('s', 0, f->lastY - y, 0), f->lastY = y;
    if (f->does == Lock::Finger::Drags) {
        pointAt(o, x, y);
        if (!viewPointer('m')) pointerHover();
    }
}
void fingerGone(bool tap) {
    const Lock::Finger f = *g.finger1;
    g.finger1.reset();
    if (Output *o = outputNamed(f.on)) {
        if (tap && f.does == Lock::Finger::Down) {
            g.byFinger = true;
            pointAt(o, f.x, f.y);
            viewPointer('e');
            pointerHover();
            press(BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
        }
        if (f.does != Lock::Finger::Scrolls) press(BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
        viewPointer('l');
    }
    g.pointerOn = nullptr;
    pointerHover();
}
void touchUp(void *, wl_touch *, uint32_t, uint32_t, int32_t id) {
    if (g.keyFingers.erase(id)) {
        g.keys->finger(id, Keyboard::Up, float(g.keyAt[id].first), float(g.keyAt[id].second));
        g.keyAt.erase(id);
        redrawAll();
    } else if (g.finger1 && g.finger1->id == id) {
        fingerGone(true);
    }
}
void touchFrame(void *, wl_touch *) {}
void touchCancel(void *, wl_touch *) {
    for (const auto &[id, on] : std::exchange(g.keyFingers, {})) g.keys->finger(id, Keyboard::Cancel, 0, 0);
    g.keyAt.clear();
    if (g.finger1) fingerGone(false);
    redrawAll();
}
void touchShape(void *, wl_touch *, int32_t, wl_fixed_t, wl_fixed_t) {}
void touchOrientation(void *, wl_touch *, int32_t, wl_fixed_t) {}
const wl_touch_listener kTouchListener = {touchDown, touchUp, touchMotion, touchFrame, touchCancel, touchShape, touchOrientation};

void ptrAxis(void *, wl_pointer *, uint32_t, uint32_t axis, wl_fixed_t value) {
    const double d = wl_fixed_to_double(value) * 2;
    noteInput();
    viewPointer('s', 0, axis == WL_POINTER_AXIS_VERTICAL_SCROLL ? d : 0, axis == WL_POINTER_AXIS_VERTICAL_SCROLL ? 0 : d);
}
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
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !g.touch) {
        g.touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(g.touch, &kTouchListener, nullptr);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !g.keyboard) {
        g.keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(g.keyboard, &kKeyboardListener, nullptr);
    }
}
void seatName(void *, wl_seat *, const char *) {}
const wl_seat_listener kSeatListener = {seatCaps, seatName};

void outGeometry(void *data, wl_output *, int32_t x, int32_t y, int32_t, int32_t, int32_t, const char *, const char *, int32_t) { 
    auto *o = static_cast<Output *>(data);
    o->atX = x, o->atY = y;
    for (auto &other : g.outputs) other->viewTold = false;  // which is the main one may have changed
}
void outMode(void *, wl_output *, uint32_t, int32_t, int32_t, int32_t) {}
void outDone(void *, wl_output *) {}
void outScale(void *data, wl_output *, int32_t factor) { static_cast<Output *>(data)->intScale = std::max(1, factor); }
void outName(void *, wl_output *, const char *) {}
void outDescription(void *, wl_output *, const char *) {}
const wl_output_listener kOutputListener = {outGeometry, outMode, outDone, outScale, outName, outDescription};

void fracPreferred(void *data, wp_fractional_scale_v1 *, uint32_t scale120) {
    auto *o = static_cast<Output *>(data);
    o->fracScale = scale120 / 120.0;
    viewOutput(*o);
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
    o->viewSerial = 0;
    viewOutput(*o);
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

// The idle ladder's suspend waits while this file names a live process
// (data/stillwater-autostart's SUSPEND_CMD). A lid or the power menu still suspends.
void holdSuspend(bool on) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return;
    const std::string dir = std::string(rt) + "/myshell", file = dir + "/suspend-hold-lock";
    if (!on) {
        unlink(file.c_str());
        return;
    }
    mkdir(dir.c_str(), 0700);
    if (FILE *f = fopen(file.c_str(), "we")) {
        fprintf(f, "%d\nLocked, staying awake\n", getpid());
        fclose(f);
    }
}

void sessionLocked(void *, ext_session_lock_v1 *) {
    g.locked = true;
    if (g.lockedPipe >= 0) {  // --daemonize: the screen is locked, the asker may go on
        const char byte = 1;
        [[maybe_unused]] const ssize_t n = write(g.lockedPipe, &byte, 1);
        close(g.lockedPipe);
        g.lockedPipe = -1;
    }
    if (g.awake) holdSuspend(true);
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
    if (g.pointerOn && g.pointerOn->name == name) g.pointerOn = nullptr;
    if (g.mouseOn && g.mouseOn->name == name) g.mouseOn = nullptr;
    if (g.keysOn == name) keysClose();
    g.view.gone(static_cast<int>(name));
    g.outputs.erase(std::remove_if(g.outputs.begin(), g.outputs.end(), [name](const auto &o) { return o->name == name; }), g.outputs.end());
    for (auto &o : g.outputs) o->viewTold = false;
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

// --daemonize: this process waits, and ends with 0 once its child has the screen locked (with the
// child's status if it never does); the child is the lock. Forked before anything else, as threads
// don't cross a fork: Pango matches fonts on one of its own, and a lock forked later hangs at the
// first text in a font it hasn't used yet. The compositor's socket is connected before it: the
// plugin knows the lock it started by the pid that connected (greeterLockConn_).
void daemonize() {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return;
    const pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]), close(fds[1]);
        return;
    }
    if (pid == 0) {
        close(fds[0]);
        setsid();
        g.lockedPipe = fds[1];
        return;
    }
    close(fds[1]);
    char byte = 0;
    ssize_t n;
    do n = read(fds[0], &byte, 1);
    while (n < 0 && errno == EINTR);
    if (n == 1) _exit(0);
    int status = 0;
    waitpid(pid, &status, 0);
    _exit(WIFEXITED(status) ? WEXITSTATUS(status) : 1);
}

void usage() {
    fprintf(stderr, "usage: myshell-lock [--daemonize] [--awake] [--switch NAME UID [--no-prompt]] [--title TEXT]\n");
    exit(64);
}

}  // namespace

int main(int argc, char **argv) {
    // The typed password is in here: no other program of this account may read this memory (or a
    // core dump of it). Root's /etc/stillwater/allow-core-dumps keeps it open for debugging.
    if (access("/etc/stillwater/allow-core-dumps", F_OK) != 0) prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--daemonize" || a == "-f") g.daemonize = true;
        else if (a == "--no-prompt") g.prompt = false;
        else if (a == "--greeter") g.greeter = true;
        else if (a == "--people") g.people = true;  // (with it: the core is the display manager)
        else if (a == "--awake") g.awake = true;
        else if (a == "--title" && i + 1 < argc) g.title = argv[++i];
        else if (a == "--switch" && i + 2 < argc) {
            g.switching = true;
            g.switchArg = true;
            g.switchName = argv[++i];
            g.switchUid = static_cast<uint32_t>(strtoul(argv[++i], nullptr, 10));
        } else usage();
    }
    if (!g.prompt && !g.switching) usage();
    g.ipc = connectIpc();
    if (g.daemonize) daemonize();
    clock_gettime(CLOCK_MONOTONIC, &g.start);
    g.password.reserve(kMaxPassword + 8);
    g.sleptMs = sleptMsNow();
    g.dateText = dateNow();
    loadTheme();
    g.themeStamp = themeStamp();
    g.pinRefresh();
    g.pinMode = g.prompt && g.pinOffered();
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
    ipcSend("HELLO lock " + std::to_string(getpid()));
    ipcSend("GET_DARK");  // EVENT:DARK: the compositor's light/dark
    if (!g.switchArg) ipcSend("LIST_USERS");  // EVENT:USERS: the account tiles
    ipcSend("GET_LOCK_MEDIA");
    viewStart();

    g.session = ext_session_lock_manager_v1_lock(g.manager);
    ext_session_lock_v1_add_listener(g.session, &kSessionListener, nullptr);
    for (auto &o : g.outputs) makeLockSurface(*o);
    wl_display_roundtrip(g.display);

    const int wlFd = wl_display_get_fd(g.display);
    float themeCheck = 0;
    const int clockWatch = clockWatchOpen();
    if (clockWatch >= 0) clockWatchArm(clockWatch);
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
        syncFace();
        if (g.viewOn && !g.view.alive(t)) viewFailed("it doesn't answer");
        if (g.viewOn && g.escapeAt >= 0 && t - g.escapeAt >= kEscapeFor) g.viewSent = true, viewFailed("Escape held");
        // (The login screen goes on for days: it isn't sent away for good.)
        if (g.viewSent && g.greeter && t - g.inputAt >= kPageAfter) g.viewSent = false, viewStart(), redrawAll();
        if (!g.viewOn && g.viewAgainAt >= 0 && t >= g.viewAgainAt) viewStart(), redrawAll();
        if (g.viewOn && g.introStart < 0 && t >= kUsersWait) redrawAll();  // too long, past kViewWait: the plain screen first
        if (g.people && !g.page && g.phase == Phase::Input && g.password.empty() && t - g.inputAt >= kPageAfter) pageOpen();
        if (g.phase == Phase::Open && t - g.inputAt >= kOpenFor) lockAgain(), redrawAll();
        if (!g.armed.empty() && t > g.armedUntil) g.armed.clear(), redrawAll();
        if (g.viewOn && g.wantMinuteAt >= 0 && t - g.wantMinuteAt >= kOldMinute) redrawAll();
        // The reveal has opened all the way: nothing of ours shows; go.
        if (g.phase == Phase::Unlocking && g.unlocked && t - g.revealStart >= palette().duration + 0.02f) break;
        if (t - themeCheck >= 1.0f) {
            themeCheck = t;
            if (themeStamp() != g.themeStamp) viewForgive(), reloadTheme();
        }
        if (g.reveal && t - g.typedAt >= kRevealFor) {
            g.reveal = false;
            redrawAll();
        }
        if (g.powerAsk >= 0 && t > g.powerAskUntil) {
            g.powerAsk = -1;
            redrawAll();
        }
        if (g.awake && g.locked && g.phase == Phase::Input && t - g.inputAt >= kAwakeScreenOff) screenOff();
        if (t - g.sysReadAt >= 5.0f) {  // the battery; the network is the greeter's
            g.sysReadAt = t;
            if (lockstatus::Status st = lockstatus::read(g.greeter); !(st == g.sys)) {
                g.sys = std::move(st);
                redrawAll();
            }
        }
        if (std::string c = clockNow(); c != g.clockText) {
            g.clockText = std::move(c);
            g.dateText = dateNow();
            redrawAll();
        }

        speak();
        while (wl_display_prepare_read(g.display) != 0) wl_display_dispatch_pending(g.display);
        wl_display_flush(g.display);
        pollfd fds[7] = {{wlFd, POLLIN, 0}, {g.authPipe[0], POLLIN, 0}, {g.ipc, POLLIN, 0}, {g.finger.fd(), POLLIN, 0}, {g.face.fd(), POLLIN, 0},
                         {clockWatch, POLLIN, 0}, {g.viewOn ? g.view.fd() : -1, POLLIN, 0}};
        // Frame callbacks pace the animation; the timeout covers deadlines
        // (a failed switch's hold, the exit) and outputs without frames.
        const bool soon = g.viewOn && (g.introStart < 0 || g.wantMinuteAt >= 0 || g.escapeAt >= 0);
        timespec wall;
        clock_gettime(CLOCK_REALTIME, &wall);
        const int minute = static_cast<int>((60 - wall.tv_sec % 60) * 1000 - wall.tv_nsec / 1000000) + 5;
        const int timeout = g.phase == Phase::Unlocking || g.failAt >= 0 ? 16 : soon ? 50 : std::clamp(minute, 1, 1000);
        const int n = poll(fds, 7, timeout);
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
        if (fds[5].revents & POLLIN) {
            // Awake again, or the time was set. A frame asked for before the sleep may never be
            // answered (and CLOCK_MONOTONIC stood still meanwhile): don't wait for it.
            uint64_t n64;
            [[maybe_unused]] const ssize_t r = read(clockWatch, &n64, sizeof n64);  // ECANCELED: what we're told by
            clockWatchArm(clockWatch);
            noteSleep();
            for (auto &o : g.outputs) o->frameAt = g.now() - kFrameStale;
            if (g.viewOn) {
                g.wantMinuteAt = g.now();
                for (auto &o : g.outputs) g.view.send("FRAME " + std::to_string(o->name));
                lockAgain();
            }
            g.clockText = clockNow();
            g.dateText = dateNow();
            redrawAll();
        }
        if (g.viewOn && fds[6].revents && !g.view.read()) viewFailed("it ended");
        if (fds[3].revents & POLLIN) fingerEvents();
        if (fds[4].revents & POLLIN) faceEvents();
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
        } else {
            // Still, but a change (the clock's minute) couldn't be drawn when it came: the frame
            // before it was never answered, or no buffer was free. It isn't left for the next minute.
            for (auto &o : g.outputs)
                if (o->redraw && (!o->frame || frameStale(*o))) draw(*o, g.now());
        }
    }
    if (clockWatch >= 0) close(clockWatch);

    if (g.authThread.joinable()) g.authThread.join();
    g.finger.stop();  // the reader released
    g.face.stop();
    // Unlocking but the reveal never ran (the loop left early): unlock now.
    if (g.phase == Phase::Unlocking) startReveal();
    if (g.awake) holdSuspend(false);
    if (g.screenOffAt >= 0) ipcSend("SCREEN_ON");  // a finger or a face unlocked it in the dark
    g.view.stop();
    g.outputs.clear();  // our surfaces go: the core stops drawing them
    wl_display_roundtrip(g.display);
    return g.exitCode;
}
