//! What an on-screen keyboard needs of the core (the keyboard itself is the interface's: plugin/stillwater/parts/osk_part.*):
//!   - room: ms_host.screen_inset takes an edge of the main monitor away from everything else, so the bars, the tiles, the
//!     strip and full screen all go by what is left (`Wm::output` is that; the interface is told no more). What it draws
//!     past that edge, at x < 0 or beyond the output's size, is on the monitor still: the keyboard;
//!   - fingers: ms_host.node_fingers, a node that gets each finger as it is (module finger()), not a mouse made of them, so
//!     two thumbs can type;
//!   - what the keys say: module keymap(), the characters each key of the layout in use has.
//! Its keys come in as MS_REMOTE_OWN_KEY (remote_input.rs): the person's own, as a real keyboard's.

use smithay::input::keyboard::{xkb, Keysym};
use smithay::utils::{Logical, Point, Rectangle};

use crate::plugin::abi::*;
use crate::state::State;
use crate::touch::Finger;

/// The keys told of: the letters' and digits' block, and the one more key ISO keyboards have (KEY_102ND).
const CODES: std::ops::RangeInclusive<u32> = 2..=86;

#[derive(Default)]
pub struct Osk {
    /// The layout and Caps Lock `text` was made for.
    made: Option<(u64, u32, bool)>,
    text: String,
    /// Goes up with every new `text`, and with every other keymap set.
    pub serial: u64,
    pub keymaps: u64,
    /// The fingers on nodes that take them, and which node.
    fingers: Vec<(u32, Handle)>,
}

/// What a keysym says on a key: a character, a dead key as the accent it adds; 0 for nothing.
fn face(sym: Keysym) -> u32 {
    if (0xfe50..=0xfe5d).contains(&sym.raw()) {
        const DEAD: [char; 14] = ['`', '´', '^', '~', '¯', '˘', '˙', '¨', '˚', '˝', 'ˇ', '¸', '˛', 'ͅ'];
        return DEAD[(sym.raw() - 0xfe50) as usize] as u32;
    }
    sym.key_char().filter(|c| !c.is_control()).map_or(0, |c| c as u32)
}

/// "caps 0|1", then a line a key: its evdev code and the character it types alone, with Shift, with AltGr, with both.
fn faces(keymap: &xkb::Keymap, layout: u32, caps: bool) -> String {
    let mut out = format!("caps {}\n", caps as u8);
    for code in CODES {
        let of = |level| keymap.key_get_syms_by_level((code + 8).into(), layout, level).first().map_or(0, |s| face(*s));
        let f = [of(0), of(1), of(2), of(3)];
        if f != [0; 4] {
            out += &format!("{code} {} {} {} {}\n", f[0], f[1], f[2], f[3]);
        }
    }
    out
}

impl State {
    /// Told to the interface when `serial` is a new one.
    pub fn osk_faces(&mut self) -> u64 {
        let Some(kb) = self.seat.get_keyboard() else { return self.osk.serial };
        let (caps, maps, made) = (kb.modifier_state().caps_lock, self.osk.keymaps, self.osk.made);
        let new = kb.with_xkb_state(self, |ctx| {
            let xkb = ctx.xkb().lock().unwrap();
            let layout = xkb.active_layout().0;
            let now = (maps, layout, caps);
            // SAFETY: borrowed only inside this closure, while `xkb` lives.
            (made != Some(now)).then(|| (now, faces(unsafe { xkb.keymap() }, layout, caps)))
        });
        if let Some((now, text)) = new {
            self.osk.made = Some(now);
            if text != self.osk.text {
                self.osk.text = text;
                self.osk.serial += 1;
            }
        }
        self.osk.serial
    }

    pub fn osk_tell_faces(&mut self) {
        let text = self.osk.text.clone();
        self.plugin_call(|m| {
            if let Some(f) = m.keymap {
                unsafe { f(m.this, MsStr::new(&text)) }
            }
        });
    }

    /// ms_host.screen_inset: top, right, bottom, left.
    pub fn osk_inset(&mut self, inset: [i32; 4]) {
        let inset = inset.map(|v| v.max(0));
        if self.wm.inset != inset {
            self.wm.inset = inset;
            self.update_usable_area();
            self.needs_redraw = true;
        }
    }

    /// The main monitor less its inset, in the layout.
    pub fn main_area(&self) -> Rectangle<i32, Logical> {
        let g = self.primary_output().map(|o| self.output_geometry(o)).unwrap_or_default();
        self.wm.inset_of(g)
    }

    /// Whether the finger is a node's own (then that is all it does).
    pub fn osk_finger(&mut self, id: u32, f: Finger) -> bool {
        let held = self.osk.fingers.iter().position(|(i, _)| *i == id);
        let (node, phase, at) = match (f, held) {
            (Finger::Down(p), _) => {
                if let Some(i) = held {
                    self.osk.fingers.remove(i);
                }
                if self.wm.locked {
                    return false;
                }
                let node = self.node_under(p);
                if node == 0 || !self.wm.nodes.get(&node).is_some_and(|n| n.fingers) {
                    return false;
                }
                self.osk.fingers.push((id, node));
                (node, FINGER_DOWN, Some(p))
            }
            (Finger::Moved(p), Some(i)) => (self.osk.fingers[i].1, FINGER_MOVED, Some(p)),
            (Finger::Up, Some(i)) => (self.osk.fingers.remove(i).1, FINGER_UP, None),
            _ => return false,
        };
        self.osk_tell(node, id, phase, at);
        true
    }

    /// Every such finger is let go of, without having meant anything.
    pub fn osk_fingers_off(&mut self) {
        for (id, node) in std::mem::take(&mut self.osk.fingers) {
            self.osk_tell(node, id, FINGER_CANCEL, None);
        }
    }

    fn osk_tell(&mut self, node: Handle, id: u32, phase: u32, at: Option<Point<f64, Logical>>) {
        let p = at.unwrap_or_default() - self.main_area().loc.to_f64();
        self.plugin_call(|m| {
            if let Some(f) = m.finger {
                unsafe { f(m.this, node, id, phase, p.x, p.y) }
            }
        });
        self.needs_redraw = true;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn lines(layout: &str) -> String {
        let ctx = xkb::Context::new(xkb::CONTEXT_NO_FLAGS);
        let map = xkb::Keymap::new_from_names(&ctx, "", "", layout, "", None, xkb::KEYMAP_COMPILE_NO_FLAGS).unwrap();
        faces(&map, 0, false)
    }

    #[test]
    fn keys_say_what_the_layout_has() {
        let us = lines("us");
        assert!(us.starts_with("caps 0\n"));
        assert!(us.contains(&format!("\n16 {} {} ", 'q' as u32, 'Q' as u32)), "{us}");
        assert!(us.contains(&format!("\n3 {} {} ", '2' as u32, '@' as u32)));
        let de = lines("de");
        assert!(de.contains(&format!("\n16 {} {} {} ", 'q' as u32, 'Q' as u32, '@' as u32)), "{de}");
        // A dead key shows its accent.
        assert!(de.contains(&format!("\n41 {} ", '^' as u32)) && de.contains(&format!("\n13 {} ", '´' as u32)), "{de}");
    }
}
