//! Tidebar's page in Settings > Desktop: a stretch of its water, as high as the bar and as lively as chosen, over the
//! settings. The water moves for a few seconds after a change and then rests, as the bar's does.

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
use stillwater::plugin::controls::Segment;
use stillwater::plugin::draw::{Paint, Path, Radii};
use stillwater::plugin::{host, settings};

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

const SCREEN: f32 = 132.0;
const STIRS_MS: u64 = 3500;

fn faded(c: u32, a: f32) -> u32 {
    (((a.clamp(0.0, 1.0) * 255.0) as u32) << 24) | (c & 0x00ff_ffff)
}
fn water() -> String {
    match settings::get("water") {
        Some(Value::Choice(s) | Value::Text(s)) => s,
        _ => "gentle".into(),
    }
}
/// As the bar has it (../src/lib.rs, `liveliness`).
fn liveliness(water: &str) -> f32 {
    match water {
        "calm" => 0.35,
        "lively" => 1.7,
        _ => 1.0,
    }
}

struct Page {
    host: Surface,
    phase: Cell<f32>,
    last: Cell<u64>,
    until: Cell<u64>, // when the water has come to rest
    said: RefCell<String>, // why the last change was refused
}

impl Page {
    fn stir(&self) {
        self.until.set(host::now_ms() + STIRS_MS);
        self.host.request_frame();
    }
    fn sea(&self, c: &Canvas, p: &Palette, r: Rect, bar: &BarNow, lively: f32) {
        let all = |r: f32| Radii { tl: r, tr: r, br: r, bl: r };
        let solid = |color| Paint { color, stroke_width: 0.0 };
        c.save();
        c.clip(r, all(14.0));
        c.rect(r, all(0.0), solid(faded(p.primary, 0.12)));
        let high = bar.thickness as f32;
        let band = at(r.x + 14.0, r.y + r.h - 14.0 - high, r.w - 28.0, high);
        c.rect(band, all(18.0), solid(p.surface));
        c.clip(band, all(18.0));
        // Most of its energy when stirred, dying down to a ripple.
        let left = self.until.get().saturating_sub(self.last.get()) as f32 / STIRS_MS as f32;
        let amp = lively * (1.4 + 5.0 * left.clamp(0.0, 1.0));
        for (layer, alpha, off) in [(1.0_f32, 0.16, -4.0), (0.0, 0.30, 3.0)] {
            let t = self.phase.get() + layer * 2.1;
            let line = |x: f32| band.y + high * 0.55 + off - amp * ((x * 0.017 + t).sin() * 0.6 + (x * 0.031 - t * 1.3 + layer).sin() * 0.4);
            let shape = Path::new();
            shape.move_to(Point { x: band.x, y: band.y + high });
            let mut x = 0.0;
            while x < band.w + 8.0 {
                shape.line_to(Point { x: band.x + x, y: line(x) });
                x += 8.0;
            }
            shape.line_to(Point { x: band.x + band.w + 8.0, y: band.y + high });
            shape.close();
            c.path(&shape, solid(faded(p.primary, alpha)));
        }
        // The start button, some apps, a clock.
        let side = (high * 0.5).min(30.0);
        let y = band.y + (high - side) / 2.0;
        c.oval(at(band.x + 14.0, y, side, side), solid(p.primary));
        for i in 0..5 {
            let x = band.x + band.w / 2.0 + (i as f32 - 2.5) * (side + 8.0);
            c.rect(at(x, y, side, side), all(side * 0.3), solid(if i == 1 { p.accent } else { faded(p.on_surface_variant, 0.55) }));
        }
        c.rect(at(band.x + band.w - 62.0, band.y + high / 2.0 - 6.0, 44.0, 5.0), all(2.5), solid(faded(p.on_surface, 0.75)));
        c.rect(at(band.x + band.w - 52.0, band.y + high / 2.0 + 3.0, 34.0, 4.0), all(2.0), solid(faded(p.on_surface, 0.4)));
        c.restore();
    }
}

impl settings_page::GuestPage for Page {
    fn new(_page_id: String, host: Surface) -> Self {
        let p = Page { host, phase: Cell::new(0.0), last: Cell::new(host::now_ms()), until: Cell::new(0), said: RefCell::default() };
        p.stir();
        p
    }
    fn height(&self, _width: f32) -> f32 {
        PAD + SCREEN + 6.0 + ROW + SLIDER + bar_settings::current().map_or(0.0, |b| ROW * f32::from(b.can_shrink)) + 8.0
    }
    fn frame(&self, now_ms: u64) {
        let dt = now_ms.saturating_sub(self.last.replace(now_ms)).min(50) as f32 / 1000.0;
        let left = self.until.get().saturating_sub(now_ms) as f32 / STIRS_MS as f32;
        self.phase.set(self.phase.get() + dt * 3.2 * left.clamp(0.0, 1.0));
    }
    fn paint(&self, c: &Canvas) {
        let Some(bar) = bar_settings::current() else { return };
        let (p, w, now) = (theme::current_palette(), c.extent().w, water());
        self.sea(c, &p, at(PAD, PAD, w - 2.0 * PAD, SCREEN), &bar, liveliness(&now));
        let mut rows = Rows { c, p, w, y: PAD + SCREEN + 6.0 };
        let said = self.said.borrow();
        rows.title("Water", if said.is_empty() { "How high its waves go when something stirs them" } else { &said }, 260.0);
        let options = [("calm", "Calm"), ("gentle", "Gentle"), ("lively", "Lively")].map(|(v, l)| Segment { value: v.into(), label: l.into(), icon: None });
        let wide = controls::segmented_width(c, &options);
        controls::segmented(c, "water", at(w - PAD - wide, rows.y + 14.0, wide, 36.0), &options, &now);
        rows.y += ROW;
        rows.slider("height", "Height", &format!("{} px", bar.thickness), bar.thickness as f32, bar.min_thickness as f32, bar.max_thickness as f32);
        if bar.can_shrink {
            rows.switch("shrink", "Shrink windows to their icon", "Straight into it, instead of pouring in like water", bar.shrinks);
        }
        if self.until.get() > self.last.get() {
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
            ("water", ControlValue::Edited(s)) => settings::set("water", &Value::Choice(s)),
            ("height", ControlValue::Changed(px)) => bar_settings::set_thickness(px.round() as u32),
            ("shrink", ControlValue::Toggled(on)) => bar_settings::set_shrinks(on),
            _ => return,
        };
        *self.said.borrow_mut() = did.err().unwrap_or_default();
        self.stir();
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
