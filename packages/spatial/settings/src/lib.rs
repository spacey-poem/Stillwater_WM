//! The engine's page in Settings > Sound: a picture of what height does to the tone, made with the very numbers the engine goes by,
//! and the sliders under it.

#[path = "../../src/height.rs"]
mod height;
#[path = "../../src/muffle.rs"]
mod muffle;

use std::cell::{Cell, RefCell};

wit_bindgen::generate!({ path: "../wit", world: "settings-ui" });

use exports::stillwater::plugin::{plugin, settings_page};
use stillwater::plugin::controls;
use stillwater::plugin::draw::{Align, Canvas, Paint, Radii, TextStyle, Weight};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::settings;
use stillwater::plugin::surface::Surface;
use stillwater::plugin::theme::{self, Palette};
use stillwater::plugin::types::{Point, Rect, Value};

const PAD: f32 = 20.0;
const PICTURE: f32 = 150.0;
const SLIDER: f32 = 98.0;
const EASE_MS: f32 = 70.0;

struct Knob {
    key: &'static str,
    title: &'static str,
    about: &'static str,
    usual: f32,
    most: f32,
}
const KNOBS: [Knob; 5] = [
    Knob { key: "strength", title: "Strength", about: "How far from the app's own sound to its window's place", usual: 100.0, most: 100.0 },
    Knob { key: "height", title: "Up and down", about: "Crisp and airy near the top, duller with a bounce off the chest near the bottom", usual: 70.0, most: 100.0 },
    Knob { key: "away", title: "Quieter out of sight", about: "For each screen a window is away along the strip", usual: 6.0, most: 20.0 },
    Knob { key: "room", title: "Room", about: "How much of a room is heard round it, on headphones and near the top", usual: 60.0, most: 100.0 },
    Knob { key: "minimized", title: "Muffle minimized windows", about: "Off: a minimized window sounds as its app made it", usual: 50.0, most: 100.0 },
];

fn at(x: f32, y: f32, w: f32, h: f32) -> Rect {
    Rect { x, y, w, h }
}
fn round(r: f32) -> Radii {
    Radii { tl: r, tr: r, br: r, bl: r }
}
fn solid(color: u32) -> Paint {
    Paint { color, stroke_width: 0.0 }
}
fn faded(c: u32, a: f32) -> u32 {
    (((a.clamp(0.0, 1.0) * 255.0) as u32) << 24) | (c & 0x00ff_ffff)
}
#[allow(clippy::too_many_arguments)]
fn words(c: &Canvas, s: &str, x: f32, y: f32, w: f32, size: f32, weight: Weight, color: u32, align: Align) {
    c.text(s, Point { x, y }, TextStyle { size, weight, color, align, max_width: Some(w), max_lines: 1 });
}

fn value(k: &Knob) -> f32 {
    match settings::get(k.key) {
        Some(Value::Integer(n)) => (n as f32).clamp(0.0, k.most),
        _ => k.usual,
    }
}
fn said(k: &Knob, v: f32) -> String {
    match k.key {
        _ if v < 0.5 => "Off".into(),
        "away" => format!("{v:.0} dB"),
        "minimized" => format!("{:.0} dB", -muffle::of(v / 100.0).0),
        _ => format!("{v:.0}%"),
    }
}

struct Page {
    host: Surface,
    much: Cell<f32>, // of the height, as drawn; below 0: not yet
    last: Cell<u64>,
    refused: RefCell<String>,
}

fn aim() -> f32 {
    value(&KNOBS[1]) / 100.0 * value(&KNOBS[0]) / 100.0
}

impl Page {
    /// A window at the top of the screen and one at its bottom, and what is done to the tone of each.
    fn picture(&self, c: &Canvas, p: &Palette, r: Rect) {
        c.rect(r, round(14.0), solid(faded(p.primary, 0.10)));
        let much = self.much.get().max(0.0);
        let (top, bottom) = (p.primary, p.accent);
        let screen = at(r.x + 16.0, r.y + 22.0, (r.h - 44.0) * 1.5, r.h - 44.0);
        c.rect(screen, round(8.0), Paint { color: faded(p.outline, 0.8), stroke_width: 1.5 });
        let (ww, wh) = (screen.w * 0.42, screen.h * 0.3);
        c.rect(at(screen.x + (screen.w - ww) / 2.0, screen.y + 7.0, ww, wh), round(5.0), solid(top));
        c.rect(at(screen.x + (screen.w - ww) / 2.0, screen.y + screen.h - 7.0 - wh, ww, wh), round(5.0), solid(bottom));

        let g = at(screen.x + screen.w + 28.0, r.y + 20.0, r.x + r.w - 16.0 - (screen.x + screen.w + 28.0), r.h - 54.0);
        if g.w < 90.0 {
            return;
        }
        let (low, high, most) = (100f32, 16000f32, 12.0);
        let x_of = |hz: f32| g.x + g.w * (hz / low).ln() / (high / low).ln();
        let y_of = |db: f32| g.y + g.h / 2.0 - g.h / 2.0 * (db / most).clamp(-1.0, 1.0);
        c.rect(at(g.x, y_of(0.0), g.w, 1.0), round(0.0), solid(faded(p.outline, 0.5)));
        for (hz, name) in [(500.0, "500 Hz"), (2000.0, "2 kHz"), (8000.0, "8 kHz")] {
            c.rect(at(x_of(hz), g.y, 1.0, g.h), round(0.0), solid(faded(p.outline, 0.25)));
            words(c, name, x_of(hz) - 30.0, g.y + g.h + 7.0, 60.0, 11.0, Weight::Regular, p.on_surface_variant, Align::Center);
        }
        let steps = (g.w / 3.0) as usize;
        for (h, ink) in [(-much, bottom), (much, top)] {
            let mut last: Option<Point> = None;
            for i in 0..=steps {
                let hz = low * (high / low).powf(i as f32 / steps as f32);
                let to = Point { x: x_of(hz), y: y_of(height::level(h, hz)) };
                if let Some(from) = last {
                    c.line(from, to, Paint { color: ink, stroke_width: 2.5 });
                }
                last = Some(to);
            }
        }
    }
}

impl settings_page::GuestPage for Page {
    fn new(_page_id: String, host: Surface) -> Self {
        Page { host, much: Cell::new(-1.0), last: Cell::new(0), refused: RefCell::default() }
    }
    fn height(&self, _width: f32) -> f32 {
        PAD + PICTURE + 6.0 + SLIDER * KNOBS.len() as f32 + 6.0
    }
    fn frame(&self, now_ms: u64) {
        let dt = now_ms.saturating_sub(self.last.replace(now_ms)).min(32) as f32;
        let (a, to) = (self.much.get(), aim());
        let next = a + (to - a) * (1.0 - (-dt / EASE_MS).exp());
        self.much.set(if (to - next).abs() < 0.004 { to } else { next });
    }
    fn paint(&self, c: &Canvas) {
        let (p, w) = (theme::current_palette(), c.extent().w);
        if self.much.get() < 0.0 {
            self.much.set(aim());
        }
        self.picture(c, &p, at(PAD, PAD, w - 2.0 * PAD, PICTURE));
        let mut y = PAD + PICTURE + 6.0;
        let refused = self.refused.borrow();
        for (i, k) in KNOBS.iter().enumerate() {
            let v = value(k);
            let about = if i == 0 && !refused.is_empty() { refused.as_str() } else { k.about };
            words(c, k.title, PAD, y + 14.0, w - 2.0 * PAD - 90.0, 14.0, Weight::Medium, p.on_surface, Align::Start);
            words(c, &said(k, v), w - PAD - 80.0, y + 14.0, 80.0, 13.0, Weight::Medium, p.primary, Align::End);
            words(c, about, PAD, y + 34.0, w - 2.0 * PAD - 90.0, 12.0, Weight::Regular, p.on_surface_variant, Align::Start);
            controls::slider(c, k.key, at(PAD, y + 56.0, w - 2.0 * PAD, 28.0), v, 0.0, k.most);
            y += SLIDER;
        }
        if self.much.get() != aim() {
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
        let (Some(k), ControlValue::Changed(n)) = (KNOBS.iter().find(|k| k.key == id), v) else { return };
        let did = settings::set(k.key, &Value::Integer(n.round() as i64));
        *self.refused.borrow_mut() = did.err().unwrap_or_default();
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
