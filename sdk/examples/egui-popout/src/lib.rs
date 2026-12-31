//! Tidepool: a bar widget whose popout is drawn by egui, a UI library of its own (docs/plugins.md
//! "UI libraries"). Nothing in it is the system's: egui lays out, shapes and animates everything, in
//! the person's colours; the host draws the triangles.
//!
//! `state` (a command, for tests) reports what the controls hold and the frames drawn; `bench` times
//! frames.

use std::cell::{Cell, RefCell};

wit_bindgen::generate!({
    path: "../../wit",
    world: "shell",
});
stillwater_egui::bridge!(crate::stillwater::plugin);

use stillwater_egui::{color, egui};

use exports::stillwater::plugin::{bar_style, bar_widget, desktop_widget, palette, plugin, wm_events};
use stillwater::plugin::bar_model::BarState;
use stillwater::plugin::draw::Canvas;
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Rect, Value};
use stillwater::plugin::{host, theme, wm};

struct Pool {
    level: f32,
    note: String,
    secret: String,
    waves: bool,
    picked: usize,
    clicks: u32,
    scrolled: f32,
    row: String,
}

thread_local! {
    static POOL: RefCell<Pool> = RefCell::new(Pool { level: 0.4, note: String::new(), secret: String::new(), waves: true, picked: 0, clicks: 0, scrolled: 0.0, row: String::new() });
    // Paints, their time together and the longest, in ms.
    static FRAMES: Cell<(u32, u64, u64)> = Cell::new((0, 0, 0));
    // Where the controls are, for the probe's clicks.
    static SPOTS: RefCell<String> = RefCell::new(String::new());
}

fn style(ctx: &egui::Context) {
    let p = theme::current_palette();
    let (ink, dim, main, field) = (color(p.on_surface), color(p.on_surface_variant), color(p.primary), color(p.surface_variant));
    ctx.all_styles_mut(|s| {
        s.spacing.item_spacing = egui::vec2(10.0, 10.0);
        s.spacing.button_padding = egui::vec2(14.0, 8.0);
        s.spacing.slider_width = 210.0;
        let v = &mut s.visuals;
        v.dark_mode = theme::is_dark();
        v.override_text_color = Some(ink);
        v.weak_text_color = Some(dim);
        v.panel_fill = egui::Color32::TRANSPARENT; // the popout's own glass shows
        v.extreme_bg_color = field;
        v.selection.bg_fill = main.gamma_multiply(0.45);
        v.selection.stroke.color = ink;
        v.slider_trailing_fill = true;
        v.text_cursor.stroke.color = main;
        for (w, k) in [(&mut v.widgets.inactive, 0.55), (&mut v.widgets.hovered, 0.8), (&mut v.widgets.active, 1.0), (&mut v.widgets.open, 0.8)] {
            w.corner_radius = egui::CornerRadius::same(10);
            w.bg_fill = field.gamma_multiply(k);
            w.weak_bg_fill = field.gamma_multiply(k);
            w.fg_stroke.color = ink;
            w.bg_stroke = egui::Stroke::NONE;
        }
    });
}

/// The water: a filled wave, `level` of the way up, as a mesh of its own.
fn water(ui: &mut egui::Ui, level: f32, moving: bool) {
    let main = color(theme::current_palette().primary);
    let (r, _) = ui.allocate_exact_size(egui::vec2(ui.available_width(), 84.0), egui::Sense::hover());
    let t = if moving { ui.input(|i| i.time) as f32 } else { 0.0 };
    for (k, a) in [(0.0f32, 0.28), (1.7, 0.5)] {
        let mut m = egui::Mesh::default();
        let n = 48;
        for i in 0..=n {
            let u = i as f32 / n as f32;
            let y = r.bottom() - level * (r.height() - 14.0) - 7.0 + ((u * 9.0 + t * 1.6 + k).sin() + (u * 5.0 - t + k).cos()) * 3.0;
            let x = r.left() + u * r.width();
            m.colored_vertex(egui::pos2(x, y), main.gamma_multiply(a));
            m.colored_vertex(egui::pos2(x, r.bottom()), main.gamma_multiply(a * 0.25));
            if i > 0 {
                let b = i as u32 * 2;
                m.add_triangle(b - 2, b - 1, b);
                m.add_triangle(b - 1, b + 1, b);
            }
        }
        ui.painter().add(m);
    }
    if moving {
        ui.ctx().request_repaint();
    }
}

fn build(ui: &mut egui::Ui, s: &mut Pool) {
    let spot = |name: &str, r: egui::Rect| SPOTS.with(|o| o.borrow_mut().push_str(&format!("{name}={:.0},{:.0},{:.0},{:.0} ", r.min.x, r.min.y, r.width(), r.height())));
    SPOTS.with(|o| o.borrow_mut().clear());
    egui::Frame::NONE.inner_margin(18.0).show(ui, |ui| {
        ui.label(egui::RichText::new("Tidepool").size(24.0));
        ui.label(egui::RichText::new("Every pixel here is egui's").weak());
        water(ui, s.level, s.waves);
        ui.horizontal(|ui| {
            spot("slider", ui.add(egui::Slider::new(&mut s.level, 0.0..=1.0).show_value(false)).rect);
            ui.label(format!("{:.0} %", s.level * 100.0));
        });
        ui.horizontal(|ui| {
            let b = ui.button("Drop a pebble");
            spot("button", b.rect);
            if b.clicked() {
                s.clicks += 1;
                s.level = (s.level + 0.1).min(1.0);
            }
            spot("check", ui.checkbox(&mut s.waves, "Waves").rect);
        });
        spot("field", ui.add(egui::TextEdit::singleline(&mut s.note).hint_text("Write in the sand").desired_width(f32::INFINITY).margin(egui::Margin::symmetric(12, 9))).rect);
        spot("secret", ui.add(egui::TextEdit::singleline(&mut s.secret).password(true).hint_text("A secret").desired_width(f32::INFINITY).margin(egui::Margin::symmetric(12, 9))).rect);
        ui.separator();
        let out = egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
            for i in 0..200 {
                let r = ui.selectable_label(s.picked == i, format!("Shell {:03}   {}", i + 1, ["cockle", "whelk", "limpet", "razor", "mussel"][i % 5]));
                if r.clicked() {
                    s.picked = i;
                    s.row = format!("row {i}");
                }
            }
        });
        s.scrolled = out.state.unclamped_offset().y;
        spot("list", out.inner_rect);
    });
}

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(id: u32) {
        egui_timer(id);
    }
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(id: String, args: Vec<String>) -> Result<String, String> {
        match id.as_str() {
            "state" => {
                let (n, sum, max) = FRAMES.with(|f| f.replace((0, 0, 0)));
                Ok(POOL.with(|p| {
                    let p = p.borrow();
                    format!(
                        "level={:.2} note={:?} secret={} waves={} clicks={} picked={} scrolled={:.0} {}\nframes={n} mean={:.2}ms max={max}ms\nspots {}",
                        p.level, p.note, p.secret.chars().count(), p.waves, p.clicks, p.picked, p.scrolled, p.row,
                        sum as f64 / n.max(1) as f64,
                        SPOTS.with(|s| s.borrow().clone())
                    )
                }))
            }
            // Whole frames without a screen: layout, tessellation, and handing the triangles over.
            "bench" => {
                let n: u32 = args.first().and_then(|a| a.parse().ok()).unwrap_or(20).clamp(1, 60);
                thread_local!(static BENCH: RefCell<stillwater_egui::Core<()>> = RefCell::new(stillwater_egui::Core::new(|s, f| s.chars().count() as f32 * f.size * 0.55)));
                struct Count(Cell<usize>);
                impl stillwater_egui::Target for Count {
                    type Image = ();
                    fn image(&self, _: u32, _: u32, _: &[u8]) -> Option<()> {
                        Some(())
                    }
                    fn mesh(&self, _: egui::Rect, _: &(), _: bool, v: &[egui::epaint::Vertex], _: &[u16]) {
                        self.0.set(self.0.get() + v.len());
                    }
                    fn text(&self, _: egui::Rect, _: &stillwater_egui::Run) {}
                    fn picture(&self, _: egui::Rect, _: egui::Rect, _: &stillwater_egui::Picture) {}
                }
                let count = Count(Cell::new(0));
                let t0 = host::now_ms();
                BENCH.with(|b| {
                    let mut b = b.borrow_mut();
                    style(&b.ctx);
                    let first = host::now_ms();
                    for i in 0..n {
                        b.paint(&count, egui::vec2(380.0, 460.0), 1.5, first as f64 / 1000.0 + i as f64 / 60.0, |ui| {
                            POOL.with(|p| build(ui, &mut p.borrow_mut()))
                        });
                    }
                });
                Ok(format!("{n} frames in {} ms, {} vertices a frame", host::now_ms() - t0, count.0.get() / n as usize))
            }
            _ => Err(format!("unknown command {id}")),
        }
    }
}

impl wm_events::Guest for Guest {
    fn window_opened(_w: wm::Window) {}
    fn window_closed(_id: wm::WindowId) {}
    fn window_changed(_w: wm::Window) {}
    fn focus_changed(_id: Option<wm::WindowId>) {}
    fn workspace_changed(_active: wm::WorkspaceId) {}
}

struct Popout {
    egui: EguiSurface,
}
impl bar_widget::Guest for Guest {
    type Popout = Popout;
    fn get_face(_widget_id: String) -> bar_widget::Face {
        bar_widget::Face { icon: "water".into(), label: None, badge: None }
    }
}
impl bar_widget::GuestPopout for Popout {
    fn new(widget_id: String, host: Surface) -> Self {
        Popout { egui: EguiSurface::new(&widget_id, host) }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        let t0 = host::now_ms();
        style(&self.egui.context());
        self.egui.paint(c, |ui| POOL.with(|p| build(ui, &mut p.borrow_mut())));
        let ms = host::now_ms() - t0;
        FRAMES.with(|f| {
            let (n, sum, max) = f.get();
            f.set((n + 1, sum + ms, max.max(ms)));
        });
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        self.egui.pointer(&e)
    }
    fn key(&self, e: KeyEvent) -> bool {
        self.egui.key(&e, false)
    }
    fn control(&self, _id: String, _v: ControlValue) {}
}

// ---- the parts of the shell world this package doesn't use ----

struct Card;
impl desktop_widget::Guest for Guest {
    type Card = Card;
}
impl desktop_widget::GuestCard for Card {
    fn new(_widget_id: String, _instance: u32, _host: Surface) -> Self {
        Card
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, _c: &Canvas) {}
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn control(&self, _id: String, _v: ControlValue) {}
}

impl palette::Guest for Guest {
    fn entries() -> Vec<palette::Entry> {
        Vec::new()
    }
    fn activate(_id: String, _query: String) -> palette::Outcome {
        palette::Outcome::None
    }
}

struct Bar;
impl bar_style::Guest for Guest {
    type Bar = Bar;
}
impl bar_style::GuestBar for Bar {
    fn new(_style_id: String, _host: Surface, _stash: Option<Vec<u8>>) -> Self {
        Bar
    }
    fn update(&self, _st: BarState) {}
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, _c: &Canvas) {}
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn hovered(&self) -> Option<String> {
        None
    }
    fn target_rect(&self, _target: String) -> Option<Rect> {
        None
    }
    fn stash(&self) -> Vec<u8> {
        Vec::new()
    }
}

export!(Guest);
