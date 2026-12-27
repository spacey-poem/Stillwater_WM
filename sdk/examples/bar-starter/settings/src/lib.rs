//! Skiff's page in Settings > Desktop, under the list of bars while it is in use. Settings gives it the width and asks for
//! the height; the card under it is Settings' own. What it shows is ours to choose: here the bar's height and the switch
//! the host has for a bar that draws its windows' flights. Settings of our own would be read and kept with `settings`.

use std::cell::RefCell;

wit_bindgen::generate!({ path: "../wit", world: "settings-ui" });

use exports::stillwater::plugin::{plugin, settings_page};
use stillwater::plugin::bar_settings;
use stillwater::plugin::controls;
use stillwater::plugin::draw::{Align, Canvas, TextStyle, Weight};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::theme::{self, Palette};
use stillwater::plugin::types::{Point, Rect, Value};
const PAD: f32 = 20.0;
const ROW: f32 = 64.0; // a title, a line about it, a control at the right
const SLIDER: f32 = 80.0; // a title and its value, the slider under them

fn at(x: f32, y: f32, w: f32, h: f32) -> Rect {
    Rect { x, y, w, h }
}

/// One line of text at x, y, cut at `w`.
#[allow(clippy::too_many_arguments)]
fn words(c: &Canvas, s: &str, x: f32, y: f32, w: f32, size: f32, weight: Weight, color: u32, align: Align) {
    c.text(s, Point { x, y }, TextStyle { size, weight, color, align, max_width: Some(w), max_lines: 1 });
}

/// The rows, from the top down.
struct Rows<'a> {
    c: &'a Canvas,
    p: Palette,
    w: f32,
    y: f32,
}

impl Rows<'_> {
    fn title(&self, title: &str, about: &str, room: f32) {
        let w = self.w - 2.0 * PAD - room;
        let top = if about.is_empty() { self.y + 22.0 } else { self.y + 13.0 };
        words(self.c, title, PAD, top, w, 14.0, Weight::Medium, self.p.on_surface, Align::Start);
        if !about.is_empty() {
            words(self.c, about, PAD, top + 20.0, w, 12.0, Weight::Regular, self.p.on_surface_variant, Align::Start);
        }
    }
    fn slider(&mut self, id: &str, title: &str, value: &str, v: f32, min: f32, max: f32) {
        words(self.c, title, PAD, self.y + 14.0, self.w - 2.0 * PAD - 90.0, 14.0, Weight::Medium, self.p.on_surface, Align::Start);
        words(self.c, value, self.w - PAD - 80.0, self.y + 14.0, 80.0, 13.0, Weight::Medium, self.p.primary, Align::End);
        controls::slider(self.c, id, at(PAD, self.y + 40.0, self.w - 2.0 * PAD, 28.0), v, min, max);
        self.y += SLIDER;
    }
    fn switch(&mut self, id: &str, title: &str, about: &str, on: bool) {
        self.title(title, about, 72.0);
        controls::toggle(self.c, id, at(self.w - PAD - 48.0, self.y + 18.0, 48.0, 28.0), on);
        self.y += ROW;
    }
}

struct Page {
    host: Surface,
    said: RefCell<String>, // why the last change was refused
}

impl settings_page::GuestPage for Page {
    fn new(_page_id: String, host: Surface) -> Self {
        Page { host, said: RefCell::default() }
    }
    fn height(&self, _width: f32) -> f32 {
        SLIDER + ROW + 8.0
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        let Some(bar) = bar_settings::current() else { return };
        let mut rows = Rows { c, p: theme::current_palette(), w: c.extent().w, y: 4.0 };
        rows.slider("height", "Height", &format!("{} px", bar.thickness), bar.thickness as f32, bar.min_thickness as f32, bar.max_thickness as f32);
        if bar.can_shrink {
            let said = self.said.borrow();
            let about = if said.is_empty() { "They go straight into it, instead of folding like a sail" } else { &said };
            rows.switch("shrink", "Shrink windows to their icon", about, bar.shrinks);
        }
    }
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn control(&self, id: String, v: ControlValue) {
        let did = match (id.as_str(), v) {
            ("height", ControlValue::Changed(px)) => bar_settings::set_thickness(px.round() as u32),
            ("shrink", ControlValue::Toggled(on)) => bar_settings::set_shrinks(on),
            _ => return,
        };
        *self.said.borrow_mut() = did.err().unwrap_or_default();
        self.host.invalidate();
    }
}

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(_id: u32) {}
    fn setting_changed(_key: String, _v: Value) {} // Settings paints the page again after it
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        Err(format!("unknown command {id}"))
    }
}

impl settings_page::Guest for Guest {
    type Page = Page;
}

export!(Guest);
