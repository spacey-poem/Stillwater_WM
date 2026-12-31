// The keys Interface::onKey() may take, said to the core before they are pressed (ms_host.key_rules):
// a key no rule names doesn't wait for this layer. A rule may name more than onKey() takes (it then
// answers no); one too few is a key that does nothing. So whoever adds a key to onKey()'s chain adds it
// here: a session with STILLWATER_KEY_CHECK=1 logs "key rules: taken, and no rule names it"
// (scripts/probe/key_rules.sh).
#include "interface.hpp"

#include "ext/ext_host.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"
#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/popouts/calendar_popout.hpp"
#include "shell_ui/launcher/command_palette.hpp"
#include "shell_ui/bar/control_popout.hpp"
#include "shell_ui/popouts/media_popout.hpp"
#include "shell_ui/bar/menu_pill.hpp"
#include "shell_ui/prompts/notify_ui.hpp"
#include "shell_ui/capture/screencast.hpp"
#include "shell_ui/capture/screenshot.hpp"
#include "shell_ui/bar/shortcut_menu.hpp"
#include "shell_ui/capture/scroll_capture.hpp"
#include "shell_ui/launcher/start_panel.hpp"
#include "shell_ui/bar/topbar.hpp"
#include "shell_ui/bar/tray_menu.hpp"
#include "shell_ui/popouts/widgets_popout.hpp"
#endif

namespace stillwater::iface {

namespace {
constexpr uint32_t kShift = MS_MOD_SHIFT, kCtrl = MS_MOD_CTRL, kAlt = MS_MOD_ALT, kLogo = MS_MOD_LOGO, kMain = MS_MOD_MAIN;
constexpr uint32_t kFour = kShift | kCtrl | kAlt | kLogo;
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kKpEnter = 0xff8d, kBackSpace = 0xff08, kTab = 0xff09, kIsoLeftTab = 0xfe20;
constexpr uint32_t kLeft = 0xff51, kUp = 0xff52, kRight = 0xff53, kDown = 0xff54;

// What is open or going on, as far as keys go.
enum Has : uint32_t {
    kEvery = 1u << 0,      // every key asked about: a popout, a card, the palette, Alt+Tab...
    kEsc = 1u << 1,        // Escape only: a menu, a sheet or a drag to end
    kOverview = 1u << 2,
    kUndo = 1u << 3,       // autocorrect: Backspace takes the correction back
    kChoices = 1u << 4,    // its bubble: Alt+1..9, Escape
    kGame = 1u << 5,
    kMonitors = 1u << 6,   // more than one
};
}  // namespace

uint32_t Interface::keyHas() const {
    uint32_t has = 0;
    if (gameMode_) has |= kGame;
    if (world.outputs.size() > 1) has |= kMonitors;
    if (const Window *w = veil_.node ? world.focused() : nullptr; w && webAgentVeiled(w->id)) return has | kEvery;
    if (keyCapture_ || heldAlt_ || switcher_.active) return has | kEvery;
#ifdef MYSHELL_HAVE_SKIA
    if (overlay_ && overlay_->isOpen()) return has | kEvery;
#endif
    // In game mode no key goes to these (gameModeKey), but scrolls do: kEsc says that much.
    const uint32_t every = gameMode_ ? kEsc : kEvery;
    if (ext_ && ext_->popoutOpen()) return has | every;
#ifdef MYSHELL_HAVE_SKIA
    const auto open = [](const auto *p) { return p && p->isOpen(); };
    if (open(skiaPalette_) || open(skiaMenu_) || open(skiaStart_) || open(skiaCal_) || open(stripMenu_) || open(skiaControl_) || open(notifyCenter_) || open(shortcutsUi_) || open(skiaTrayMenu_) || open(skiaWidgets_) ||
        open(shotEditor_) || (skiaBar_ && skiaBar_->menuOpen()) || (castOverlay_ && castOverlay_->selecting()))
        return has | every;
    if (osk_.emojiMode()) return has | every;
    if (open(skiaMedia_) || open(shotMenu_) || osk_.menuOpen() || (rotationMenu_ && rotationMenu_->isOpen()) || open(iconMenu_) || (scrollCapUi_ && scrollCapUi_->picking())) has |= kEsc;
#endif
    if (freeGrab_.win || (drag_.phase != Drag::Idle && drag_.phase != Drag::Landing)) has |= kEsc;
    if (ownsOverview_ && ov_.open) has |= kOverview;
    for (const auto &[obj, armed] : undoArmed_)
        if (armed) has |= kUndo;
    for (const auto &[obj, n] : choices_)
        if (n) has |= kChoices;
    return has;
}

std::string Interface::keysMsg() const {
    static constexpr const char *kNames[] = {"every", "escape", "overview", "undo", "choices", "game", "monitors"};
    std::string out = host.canKeyRules() ? "rules" : "asked";
    const uint32_t has = keyHas();
    for (size_t i = 0; i < std::size(kNames); ++i)
        if (has & (1u << i)) out += std::string(" ") + kNames[i];
    return out;
}

// After every hook (onHookDone): said again only when it changed.
void Interface::keyRulesSync() {
    if (keyRulesOff_ || !host.canKeyRules()) return;
    const std::array<uint32_t, 4> now{1, keyHas(), shortcutsGen_, ext_ ? ext_->keysGen() + 1 : 0};
    if (now == keyRulesSaid_) return;
    keyRulesSaid_ = now;
    const uint32_t has = now[1];

    // Swipes of 3 and 4 fingers (onGesture). Every scroll while something is open or carried: the strip
    // steps under the overview and a drag, a card's list scrolls beside its own node (onAxis).
    host.inputRules((1u << 3) | (1u << 4), has & (kEvery | kEsc | kOverview));

    std::vector<ms_key_rule> r;
    const auto add = [&](uint32_t sym, uint32_t mods, uint32_t mask) { r.push_back({shortcuts::normalizeSym(sym), mods, mask, 0}); };
    if (has & kEvery) {
        add(0, 0, 0);
        host.keyRules(r);
        return;
    }
    // Hardware keys, whatever is held with them: power, media, volume, brightness (XF86, mediaKey).
    for (uint32_t sym : {0x1008ff2au, 0x1008ff14u, 0x1008ff31u, 0x1008ff17u, 0x1008ff16u, 0x1008ff15u, 0x1008ffb2u, 0x1008ff02u, 0x1008ff03u, 0x1008ff05u,
                         0x1008ff06u, 0x1008ff11u, 0x1008ff12u, 0x1008ff13u, 0x100812aau, 0x100812abu})
        add(sym, 0, 0);
    // Super+1..0, Super+`, Super+- and Super+= (with Shift the digits move a window): fixedKey.
    const uint32_t shiftToo = has & kGame ? kShift : 0;
    for (uint32_t d = '0'; d <= '9'; ++d) add(d, kMain, kMain | kCtrl | kAlt | shiftToo);
    for (uint32_t sym : {'`', '-', '='}) add(sym, kMain, kMain | kCtrl | kAlt | kShift);
    if (has & kGame) {
        host.keyRules(r);
        return;
    }

    for (const shortcuts::Binding &b : shortcuts_)
        if (b.sym) add(b.sym, b.mods & kFour, kFour);
    if (ext_)
        for (const auto &[mods, sym] : ext_->boundKeys()) add(sym, mods & kFour, kFour);
    add('l', kLogo, kFour);                                             // lock
    for (uint32_t sym : {'a', 'n', 'x'}) add(sym, kLogo, kFour);         // popoutByKey
    add('s', kLogo | kAlt, kFour);                                      // the screen reader
    add('.', kLogo, kFour);                                             // the emoji picker
    add(0xff61, 0, kCtrl | kLogo);                                      // Print
    for (uint32_t sym : {0x1008ff2du, 0x1008ffb8u, 0x1008ff4au}) add(sym, 0, 0);  // XF86ScreenSaver, FullScreen, LaunchA
    for (uint32_t sym : {kTab, kIsoLeftTab}) {
        add(sym, kAlt, kAlt | kLogo | kCtrl);                           // the window switcher
        add(sym, kLogo, kLogo | kAlt | kCtrl);                          // the launcher
    }
    if (has & kMonitors)
        for (uint32_t sym : {kLeft, kUp, kRight, kDown, uint32_t('h'), uint32_t('j'), uint32_t('k'), uint32_t('l')})
            add(sym, kMain | kCtrl | kAlt, kMain | kCtrl | kAlt);
    add('r', kLogo | kCtrl | kShift, kLogo | kCtrl | kShift);           // every component again
    add('q', kMain, kMain | kCtrl | kAlt | kShift);                     // close
    add(0xffc2, kMain | kShift, kMain | kShift);                        // F5: reload

    if (has & (kEsc | kOverview | kChoices)) add(kEscape, 0, 0);
    if (has & kOverview)
        for (uint32_t sym : {kLeft, kUp, kRight, kDown, kReturn, kKpEnter}) add(sym, 0, kFour);
    if (has & kUndo) add(kBackSpace, 0, kAlt | kCtrl | kLogo);
    if (has & kChoices) {
        for (uint32_t sym : {0xffe9u, 0xffeau}) add(sym, 0, kCtrl | kLogo | kShift);  // Alt, held back for a digit
        for (uint32_t d = '1'; d <= '9'; ++d) add(d, kAlt, kFour);
    }
    host.keyRules(r);
}

void Interface::onHookDone() {
    xPlaces();
    spatialDrag();
    speechSync();
    oskLook();
    webAgentVeil();
    keyRulesSync();
    houseSync();
    if (!std::exchange(quiet_, false)) stashStale_ = true;
    stashSync();
}

// A press on its way to the window (or the core's own binding): what onKey() notes on every key.
void Interface::onKeyPassed(uint32_t sym, uint32_t) {
    kbdActivity();
    if (gameMode_) return;
    if (!shortcuts::isModifierSym(sym))
        for (auto &[obj, armed] : undoArmed_) armed = false;  // typing moved on (autocorrectKey)
    superTap_ = isSuper(sym);                                 // a tap begins, or is spoilt (launcherKey)
}

}  // namespace stillwater::iface
