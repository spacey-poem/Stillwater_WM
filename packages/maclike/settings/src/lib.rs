//! Mac-like's page in Settings > Desktop: a small screen that shows what the settings under it do, as they are dragged: the
//! dock's height, how far its icons grow round the pointer, and the dock put away.

use std::cell::{Cell, RefCell};

wit_bindgen::generate!({ path: "../wit", world: "settings-ui" });

use exports::stillwater::plugin::{plugin, settings_page};
use stillwater::plugin::bar_settings::{self, BarNow};
use stillwater::plugin::controls;
use stillwater::plugin::draw::{Align, Canvas, TextStyle, Weight};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::theme::{self, Palette};
use stillwater::plugin::types::{Point, Rect, Value};
use stillwater::plugin::draw::{Paint, Radii};
use stillwater::plugin::settings;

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

const SCREEN: f32 = 168.0;
const EASE_MS: f32 = 180.0;

fn round(r: f32) -> Radii {
    Radii { tl: r, tr: r, br: r, bl: r }
}
fn solid(color: u32) -> Paint {
    Paint { color, stroke_width: 0.0 }
}
fn faded(c: u32, a: f32) -> u32 {
    (((a.clamp(0.0, 1.0) * 255.0) as u32) << 24) | (c & 0x00ff_ffff)
}
fn magnification() -> f32 {
    match settings::get("magnification") {
        Some(Value::Integer(n)) => (n as f32).clamp(0.0, 100.0),
        _ => 30.0,
    }
}

fn icons() -> bool {
    !matches!(settings::get("app-icons"), Some(Value::Boolean(false)))
}
fn glass() -> bool {
    !matches!(settings::get("glass-menus"), Some(Value::Boolean(false)))
}

struct Page {
    host: Surface,
    /// How far the little dock is put away, 0 to 1 (below 0: not drawn yet), and when that last moved.
    away: Cell<f32>,
    last: Cell<u64>,
    said: RefCell<String>, // why the last change was refused
}

impl Page {
    fn screen(&self, c: &Canvas, p: &Palette, r: Rect, bar: &BarNow, swell: f32) {
        c.save();
        c.clip(r, round(14.0));
        c.rect(r, round(0.0), solid(faded(p.primary, 0.16)));
        // A window, the strip over it.
        let win = at(r.x + r.w * 0.2, r.y + 30.0, r.w * 0.6, r.h);
        c.rect(win, round(8.0), solid(p.surface));
        c.rect(at(win.x, win.y + 20.0, win.w, 1.0), round(0.0), solid(faded(p.outline, 0.4)));
        for (i, dot) in [p.error, p.accent, p.primary].into_iter().enumerate() {
            c.oval(at(win.x + 9.0 + 11.0 * i as f32, win.y + 7.0, 7.0, 7.0), solid(dot));
        }
        for (i, wide) in [26.0, 18.0, 22.0].into_iter().enumerate() {
            c.rect(at(r.x + 12.0 + 34.0 * i as f32, r.y + 8.0, wide, 4.0), round(2.0), solid(faded(p.on_surface, 0.6)));
        }
        c.rect(at(r.x + r.w - 46.0, r.y + 8.0, 34.0, 4.0), round(2.0), solid(faded(p.on_surface, 0.6)));
        // The dock, half its size: its icons grown round a pointer over the fourth.
        let high = bar.thickness as f32 * 0.5;
        let icon = (high * 0.62).max(8.0);
        let sizes: Vec<f32> = (0..7).map(|i| icon * (1.0 + swell / 100.0 * (-((i as f32 - 3.0) / 1.25).powi(2)).exp())).collect();
        let wide = sizes.iter().sum::<f32>() + 6.0 * 5.0 + 20.0;
        let (x, y) = (r.x + (r.w - wide) / 2.0, r.y + r.h - 8.0 - high + self.away.get().max(0.0) * (high + 14.0));
        c.rect(at(x, y, wide, high), round(high * 0.28), solid(faded(p.surface_variant, 0.94)));
        c.rect(at(x, y, wide, high), round(high * 0.28), Paint { color: faded(p.outline, 0.45), stroke_width: 1.0 });
        let inks = [p.primary, p.accent, p.on_surface_variant, p.primary, p.accent, p.primary, p.on_surface_variant];
        let mut ix = x + 10.0;
        for (side, ink) in sizes.iter().zip(inks) {
            c.rect(at(ix, y + high - (high - icon) / 2.0 - side, *side, *side), round(side * 0.24), solid(ink));
            ix += side + 5.0;
        }
        c.restore();
    }
}

impl settings_page::GuestPage for Page {
    fn new(_page_id: String, host: Surface) -> Self {
        Page { host, away: Cell::new(-1.0), last: Cell::new(0), said: RefCell::default() }
    }
    fn height(&self, _width: f32) -> f32 {
        PAD + SCREEN + 6.0 + 2.0 * SLIDER + 2.0 * ROW + bar_settings::current().map_or(0.0, |b| ROW * (f32::from(b.can_float) + f32::from(b.can_shrink))) + 8.0
    }
    fn frame(&self, now_ms: u64) {
        let to = if bar_settings::current().is_some_and(|b| b.floats) { 1.0 } else { 0.0 };
        let dt = now_ms.saturating_sub(self.last.replace(now_ms)).min(32) as f32;
        let a = self.away.get();
        self.away.set(if a < to { (a + dt / EASE_MS).min(to) } else { (a - dt / EASE_MS).max(to) });
    }
    fn paint(&self, c: &Canvas) {
        let Some(bar) = bar_settings::current() else { return };
        let (p, w, swell) = (theme::current_palette(), c.extent().w, magnification());
        let to = if bar.floats { 1.0 } else { 0.0 };
        if self.away.get() < 0.0 {
            self.away.set(to);
        }
        self.screen(c, &p, at(PAD, PAD, w - 2.0 * PAD, SCREEN), &bar, swell);
        let mut rows = Rows { c, p, w, y: PAD + SCREEN + 6.0 };
        rows.slider("size", "Dock size", &format!("{} px", bar.thickness), bar.thickness as f32, bar.min_thickness as f32, bar.max_thickness as f32);
        rows.slider("magnification", "Magnification", &if swell < 0.5 { "Off".to_string() } else { format!("{swell:.0}%") }, swell, 0.0, 100.0);
        let said = self.said.borrow();
        rows.switch("glass", "Glass menus", "Menus and panels bend and tint what is behind them", glass());
        if bar.can_float {
            let about = if said.is_empty() { "Windows use its room; it comes out at the screen's edge" } else { &said };
            rows.switch("hide", "Hide the dock until needed", about, bar.floats);
        }
        if bar.can_shrink {
            rows.switch("shrink", "Shrink windows to their icon", "Straight into the dock, without its own animation", bar.shrinks);
        }
        rows.switch("icons", "Matching app icons", "All on rounded tiles; an app without one here keeps its own picture", icons());
        if self.away.get() != to {
            self.host.request_frame();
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
            ("size", ControlValue::Changed(px)) => bar_settings::set_thickness(px.round() as u32),
            ("magnification", ControlValue::Changed(n)) => settings::set("magnification", &Value::Integer(n.round() as i64)),
            ("icons", ControlValue::Toggled(on)) => settings::set("app-icons", &Value::Boolean(on)),
            ("glass", ControlValue::Toggled(on)) => settings::set("glass-menus", &Value::Boolean(on)),
            ("hide", ControlValue::Toggled(on)) => bar_settings::set_floats(on),
            ("shrink", ControlValue::Toggled(on)) => bar_settings::set_shrinks(on),
            _ => return,
        };
        *self.said.borrow_mut() = did.err().unwrap_or_default();
        self.host.request_frame();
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
