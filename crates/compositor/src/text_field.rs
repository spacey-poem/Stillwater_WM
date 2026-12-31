//! What the on-screen keyboard comes by itself for: whether an app's text field has the keyboard, and whether a finger (or a pen, or
//! the mouse) put it there. Fields are what apps say by text-input-v3, which they do while an input method is running; an X11 app says
//! nothing. ms_module.text_field tells the interface.
//!
//! A tap counts for a field that is enabled soon after it, before the mouse or a key was used. A field that has the keyboard already is
//! tapped again when its app enables it anew (GTK 4, Chrome), or when its cursor comes to be where the tap was.

use std::time::{Duration, Instant};

use smithay::reexports::wayland_protocols::wp::text_input::zv3::server::zwp_text_input_v3::{ContentHint, ContentPurpose};
use smithay::utils::{Logical, Point};
use smithay::wayland::text_input::TextInputSeat;

use crate::plugin::abi::{MS_FIELD_CLICKED, MS_FIELD_ON, MS_FIELD_SECRET, MS_FIELD_TOUCHED};
use crate::state::State;

/// An app may load what the field is in first.
const ANSWERS: Duration = Duration::from_secs(3);
/// Its cursor is there at once.
const CURSOR: Duration = Duration::from_millis(700);
/// Further than this and the finger scrolled.
const MOVED: f64 = 14.0;
/// How far from the cursor a tap is still on its text.
const BESIDE: f64 = 60.0;
/// And to its right in an empty field, where the cursor can't follow the tap.
const EMPTY: f64 = 250.0;
const ABOVE: f64 = 10.0;

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum By {
    Finger,
    Mouse,
}

struct Tap {
    at: Point<f64, Logical>,
    when: Instant,
    by: By,
    /// TextField::enables before it.
    enables: Option<u32>,
    moved: bool,
    lifted: bool,
}

#[derive(Default)]
pub struct Fields {
    tap: Option<Tap>,
    /// Another number each time a field was tapped, and by what.
    serial: u32,
    by: Option<By>,
    /// The serial of the last press an interface was told of.
    told: u32,
    /// The last press was this, and no key since.
    last: Option<By>,
}

/// What the plugin was told: flags without how it was pressed, and Fields::serial.
#[derive(Default, Clone, Copy, PartialEq)]
pub struct Said {
    pub flags: u32,
    pub serial: u32,
}

/// A tap at `at` is on the text the cursor (x, y, w, h) is in.
fn on_text(at: (f64, f64), c: (f64, f64, f64, f64), empty: bool) -> bool {
    at.0 >= c.0 - BESIDE && at.0 <= c.0 + c.2 + if empty { EMPTY } else { BESIDE } && at.1 >= c.1 - ABOVE && at.1 <= c.1 + c.3 + ABOVE
}

pub fn secret(hint: ContentHint, purpose: ContentPurpose) -> bool {
    matches!(purpose, ContentPurpose::Password | ContentPurpose::Pin) || hint.intersects(ContentHint::HiddenText | ContentHint::SensitiveData)
}

impl State {
    pub fn field_press(&mut self, at: Point<f64, Logical>, by: By) {
        let enables = self.seat.text_input().field().map(|f| f.enables);
        self.fields.last = Some(by);
        self.fields.tap = Some(Tap { at, when: Instant::now(), by, enables, moved: false, lifted: false });
    }

    pub fn field_moved(&mut self, at: Point<f64, Logical>) {
        if let Some(t) = self.fields.tap.as_mut().filter(|t| !t.lifted) {
            t.moved |= (at.x - t.at.x).hypot(at.y - t.at.y) > MOVED;
        }
    }

    pub fn field_lifted(&mut self) {
        if let Some(t) = self.fields.tap.as_mut() {
            t.lifted = true;
        }
    }

    /// A key of a real keyboard: what a field is entered by from here on.
    pub fn field_key(&mut self) {
        self.fields.last = None;
        self.fields.tap = None;
    }

    /// ms_now_input's part of it.
    pub fn field_last(&self) -> Option<By> {
        self.fields.last
    }

    /// Looked at every loop: what there is to tell.
    pub fn field_now(&mut self) -> Said {
        let field = if self.wm.locked { None } else { self.seat.text_input().field() };
        let Some(f) = field else { return Said { flags: 0, serial: self.fields.serial } };
        let empty = self.seat.text_input().surrounding_text().is_some_and(|t| t.0.is_empty());
        let hit = self.fields.tap.as_ref().is_some_and(|t| {
            let age = t.when.elapsed();
            if t.enables != Some(f.enables) {
                return age < ANSWERS;
            }
            let Some(c) = f.cursor.filter(|_| t.lifted && !t.moved && age < CURSOR) else { return false };
            let Some((s, origin)) = self.surface_under(t.at) else { return false };
            let p = t.at - origin;
            s == f.surface && on_text((p.x, p.y), (c.loc.x as f64, c.loc.y as f64, c.size.w as f64, c.size.h as f64), empty)
        });
        if hit {
            self.fields.by = self.fields.tap.take().map(|t| t.by);
            self.fields.serial += 1;
        }
        let hidden = f.content_type.is_some_and(|(h, p)| secret(h, p));
        Said { flags: MS_FIELD_ON | if hidden { MS_FIELD_SECRET } else { 0 }, serial: self.fields.serial }
    }

    /// ms_module.text_field's flags for it.
    pub fn field_flags(&mut self, now: Said) -> u32 {
        // (Said once: an interface loaded anew hears of the field, not of the press before its time.)
        let pressed = now.flags & MS_FIELD_ON != 0 && std::mem::replace(&mut self.fields.told, now.serial) != now.serial;
        now.flags
            | match self.fields.by {
                Some(By::Finger) if pressed => MS_FIELD_TOUCHED,
                Some(By::Mouse) if pressed => MS_FIELD_CLICKED,
                _ => 0,
            }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_tap_beside_the_cursor_is_on_its_text() {
        let c = (100.0, 40.0, 1.0, 18.0);
        assert!(on_text((100.0, 50.0), c, false));
        assert!(on_text((150.0, 35.0), c, false));
        assert!(!on_text((300.0, 50.0), c, false)); // a button in the same row
        assert!(on_text((300.0, 50.0), c, true));
        assert!(!on_text((100.0, 90.0), c, true));
    }

    #[test]
    fn what_is_secret() {
        assert!(secret(ContentHint::None, ContentPurpose::Password));
        assert!(secret(ContentHint::None, ContentPurpose::Pin));
        assert!(secret(ContentHint::HiddenText, ContentPurpose::Normal));
        assert!(!secret(ContentHint::Completion, ContentPurpose::Email));
    }
}
