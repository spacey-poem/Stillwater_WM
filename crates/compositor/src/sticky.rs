//! Sticky modifiers and modifier double taps (ms_host.key_modes).
//!
//! A modifier tapped alone (pressed and let go with nothing else in
//! between) stays down for the next key: its release is held back, so the
//! client and the bindings still see it held, until a key is pressed (the
//! release follows that key's press), a button is clicked, the same
//! modifier is tapped again (that cancels) or `sticky_ms` passes. Another
//! modifier tapped meanwhile joins the hold and restarts the wait. A
//! modifier held down while another key is pressed is an ordinary hold:
//! nothing is held back.
//!
//! Two lone taps of one modifier within `double_ms` are a double tap:
//! Shift's toggles Caps Lock (with `shift_caps`), and every one is told to
//! the plugin (Super's opens the launcher there).
//!
//! In C terms this is a plain struct with press/release/click/timeout
//! functions that return what the caller does with the event; the caller
//! (input.rs, key_input) feeds the keyboard. No I/O here, so it is tested
//! on its own below.

/// The plugin's ms_mods bits, plus AltGr.
pub const MOD_SHIFT: u32 = 1 << 0;
pub const MOD_CTRL: u32 = 1 << 1;
pub const MOD_ALT: u32 = 1 << 2;
pub const MOD_LOGO: u32 = 1 << 3;
pub const MOD_ALTGR: u32 = 1 << 5;
/// With a double-tapped Shift: Caps Lock is on now.
pub const MOD_CAPS: u32 = 1 << 6;

/// A tap held longer than this is a hold given up, not a tap.
const TAP_MAX_MS: u32 = 1000;

/// What a modifier key is, from its unshifted keysym; None for any other key.
pub fn mod_kind(keysym: u32) -> Option<u32> {
    match keysym {
        0xffe1 | 0xffe2 => Some(MOD_SHIFT),          // Shift_L/R
        0xffe3 | 0xffe4 => Some(MOD_CTRL),           // Control_L/R
        0xffe9 | 0xffea => Some(MOD_ALT),            // Alt_L/R
        0xffe7 | 0xffe8 | 0xffeb..=0xffee => Some(MOD_LOGO), // Meta, Super, Hyper
        0xfe03 => Some(MOD_ALTGR),                   // ISO_Level3_Shift
        _ => None,
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Modes {
    pub sticky: bool,
    pub sticky_ms: u32,
    pub double_ms: u32,
    pub shift_caps: bool,
}

impl Default for Modes {
    fn default() -> Self {
        Modes { sticky: false, sticky_ms: 3000, double_ms: 400, shift_caps: false }
    }
}

impl Modes {
    /// Anything to watch at all (else keys pass untouched).
    pub fn active(&self) -> bool {
        self.sticky || self.shift_caps
    }
}

#[derive(Debug, Clone, Copy)]
struct Down {
    code: u32,
    kind: u32,
    at: u32,
    /// Another key or a button came while it was down: an ordinary hold.
    spoiled: bool,
    /// Its press cancelled a hold of the same modifier: its tap holds nothing.
    cancels: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Latched {
    pub code: u32,
    pub kind: u32,
}

/// What to do with a press: feed `before` released first (a cancelled
/// hold), then the press, then `after` released (the hold it used up).
#[derive(Debug, Default, PartialEq, Eq)]
pub struct Press {
    pub before: Vec<u32>,
    pub after: Vec<u32>,
}

/// What to do with a release.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct Release {
    /// Hold the release back (the modifier stays down); start the wait.
    pub hold: bool,
    /// A double tap of this modifier (one bit).
    pub double_tap: u32,
    /// Toggle Caps Lock after the release.
    pub toggle_caps: bool,
}

#[derive(Debug, Default)]
pub struct Sticky {
    pub modes: Modes,
    down: Vec<Down>,
    latched: Vec<Latched>,
    /// The last lone tap: its modifier and when it was let go.
    last_tap: Option<(u32, u32)>,
    /// Bumped whenever the wait restarts; a timer for an older one is stale.
    pub gen: u64,
}

impl Sticky {
    /// The modifiers held for the next key now.
    pub fn latched_mask(&self) -> u32 {
        self.latched.iter().fold(0, |m, l| m | l.kind)
    }

    fn take_latched(&mut self) -> Vec<u32> {
        self.gen = self.gen.wrapping_add(1);
        self.latched.drain(..).map(|l| l.code).collect()
    }

    /// A key pressed (`kind` from mod_kind of its keysym), at `now` ms.
    pub fn press(&mut self, code: u32, kind: Option<u32>, now: u32) -> Press {
        for d in &mut self.down {
            d.spoiled = true;
        }
        match kind {
            Some(kind) => {
                let mut out = Press::default();
                let cancels = self.latched.iter().any(|l| l.kind == kind);
                if cancels {
                    out.before = self.take_latched();
                }
                let spoiled = !self.down.is_empty();
                self.down.retain(|d| d.code != code);
                self.down.push(Down { code, kind, at: now, spoiled, cancels });
                out
            }
            None => {
                self.last_tap = None;
                Press { before: Vec::new(), after: self.take_latched() }
            }
        }
    }

    /// A key let go, at `now` ms.
    pub fn release(&mut self, code: u32, now: u32) -> Release {
        let Some(i) = self.down.iter().position(|d| d.code == code) else { return Release::default() };
        let d = self.down.remove(i);
        if d.spoiled || now.wrapping_sub(d.at) > TAP_MAX_MS {
            self.last_tap = None;
            return Release::default();
        }
        if let Some((kind, at)) = self.last_tap {
            if kind == d.kind && now.wrapping_sub(at) <= self.modes.double_ms {
                self.last_tap = None;
                return Release { hold: false, double_tap: d.kind, toggle_caps: d.kind == MOD_SHIFT && self.modes.shift_caps };
            }
        }
        if d.cancels {
            // The same modifier again: the hold is over, nothing new held.
            self.last_tap = Some((d.kind, now));
            return Release::default();
        }
        self.last_tap = Some((d.kind, now));
        if self.modes.sticky {
            self.latched.retain(|l| l.code != code);
            self.latched.push(Latched { code, kind: d.kind });
            self.gen = self.gen.wrapping_add(1);
            return Release { hold: true, ..Default::default() };
        }
        Release::default()
    }

    /// A pointer button pressed: held modifiers make it a chord, not taps.
    pub fn button_press(&mut self) {
        for d in &mut self.down {
            d.spoiled = true;
        }
        self.last_tap = None;
    }

    /// A pointer button let go: the hold is used up.
    pub fn button_release(&mut self) -> Vec<u32> {
        if self.latched.is_empty() {
            return Vec::new();
        }
        self.take_latched()
    }

    /// The wait ran out (`gen` the one it was started for).
    pub fn timeout(&mut self, gen: u64) -> Vec<u32> {
        if gen != self.gen || self.latched.is_empty() {
            return Vec::new();
        }
        self.take_latched()
    }

    /// Every held release, now (the setting turned off, the keymap changed).
    pub fn release_all(&mut self) -> Vec<u32> {
        self.down.clear();
        self.last_tap = None;
        self.take_latched()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const LSHIFT: u32 = 50;
    const RSHIFT: u32 = 62;
    const LCTRL: u32 = 37;
    const SUPER: u32 = 133;
    const A: u32 = 38;

    fn sticky() -> Sticky {
        Sticky { modes: Modes { sticky: true, shift_caps: true, ..Default::default() }, ..Default::default() }
    }

    #[test]
    fn tap_holds_until_the_next_key() {
        let mut s = sticky();
        assert_eq!(s.press(LSHIFT, Some(MOD_SHIFT), 0), Press::default());
        assert!(s.release(LSHIFT, 80).hold);
        assert_eq!(s.latched_mask(), MOD_SHIFT);
        let p = s.press(A, None, 900);
        assert_eq!(p.after, vec![LSHIFT]);
        assert_eq!(s.latched_mask(), 0);
        assert_eq!(s.release(A, 950), Release::default());
    }

    #[test]
    fn a_held_modifier_is_an_ordinary_hold() {
        let mut s = sticky();
        s.press(LSHIFT, Some(MOD_SHIFT), 0);
        assert_eq!(s.press(A, None, 50), Press::default());
        s.release(A, 90);
        assert!(!s.release(LSHIFT, 120).hold);
        assert_eq!(s.latched_mask(), 0);
    }

    #[test]
    fn another_modifier_joins_and_restarts_the_wait() {
        let mut s = sticky();
        s.press(LCTRL, Some(MOD_CTRL), 0);
        assert!(s.release(LCTRL, 50).hold);
        let g = s.gen;
        s.press(LSHIFT, Some(MOD_SHIFT), 500);
        assert!(s.release(LSHIFT, 550).hold);
        assert_ne!(s.gen, g);
        assert!(s.timeout(g).is_empty(), "the old wait is stale");
        assert_eq!(s.latched_mask(), MOD_CTRL | MOD_SHIFT);
        let mut out = s.timeout(s.gen);
        out.sort();
        assert_eq!(out, vec![LCTRL, LSHIFT]);
    }

    #[test]
    fn the_same_modifier_again_cancels() {
        let mut s = sticky();
        s.press(SUPER, Some(MOD_LOGO), 0);
        s.release(SUPER, 50);
        // Slower than a double tap: just the cancel.
        let p = s.press(SUPER, Some(MOD_LOGO), 1500);
        assert_eq!(p.before, vec![SUPER]);
        assert_eq!(s.release(SUPER, 1550), Release::default());
        assert_eq!(s.latched_mask(), 0);
    }

    #[test]
    fn double_tap_shift_toggles_caps() {
        let mut s = sticky();
        s.press(LSHIFT, Some(MOD_SHIFT), 0);
        s.release(LSHIFT, 60);
        // The other Shift counts as the same modifier.
        let p = s.press(RSHIFT, Some(MOD_SHIFT), 200);
        assert_eq!(p.before, vec![LSHIFT]);
        let r = s.release(RSHIFT, 260);
        assert_eq!(r, Release { hold: false, double_tap: MOD_SHIFT, toggle_caps: true });
        assert_eq!(s.latched_mask(), 0);
        // A third tap starts afresh.
        s.press(LSHIFT, Some(MOD_SHIFT), 400);
        assert!(s.release(LSHIFT, 450).hold);
    }

    #[test]
    fn double_tap_without_sticky() {
        let mut s = Sticky { modes: Modes { shift_caps: true, ..Default::default() }, ..Default::default() };
        s.press(LSHIFT, Some(MOD_SHIFT), 0);
        assert_eq!(s.release(LSHIFT, 60), Release::default());
        s.press(LSHIFT, Some(MOD_SHIFT), 200);
        assert!(s.release(LSHIFT, 260).toggle_caps);
        // A key between two taps is no double tap.
        s.press(LSHIFT, Some(MOD_SHIFT), 1000);
        s.release(LSHIFT, 1050);
        s.press(A, None, 1100);
        s.release(A, 1150);
        s.press(LSHIFT, Some(MOD_SHIFT), 1200);
        assert!(!s.release(LSHIFT, 1250).toggle_caps);
    }

    #[test]
    fn clicks_use_the_hold_and_spoil_taps() {
        let mut s = sticky();
        s.press(SUPER, Some(MOD_LOGO), 0);
        s.release(SUPER, 50);
        s.button_press();
        assert_eq!(s.button_release(), vec![SUPER]);
        // Super held through a drag: no tap.
        s.press(SUPER, Some(MOD_LOGO), 1000);
        s.button_press();
        s.button_release();
        assert!(!s.release(SUPER, 1500).hold);
    }

    #[test]
    fn a_long_press_is_no_tap() {
        let mut s = sticky();
        s.press(LSHIFT, Some(MOD_SHIFT), 0);
        assert!(!s.release(LSHIFT, 1500).hold);
    }
}
