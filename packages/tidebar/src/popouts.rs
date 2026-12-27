//! Tidebar's popouts: the control panel, the calendar, what plays (and in `desk` the launcher, the
//! notifications and the menus), drawn with egui like the bar, not from
//! the system's kit. The levels are tanks of water to fill, a slider is a river, the seek line is a wave.
//!
//! What they show comes from `system.read`, by part, kept until `setting-changed` says a part changed. What
//! they do goes through `system.act`, which the host takes only as the answer to a click, a drag, the wheel
//! or a key; a plugin that tries by itself is refused.

use std::cell::{Cell, RefCell};
use std::collections::{HashMap, HashSet};
use std::rc::{Rc, Weak};

use stillwater_egui::egui::{self, pos2, vec2, Align2, Color32, FontId, Pos2, Rect, Response, Sense, Stroke};
use stillwater_egui::{color, Picture};

use crate::exports::stillwater::plugin::bar_widget;
use crate::stillwater::plugin::draw::Canvas;
use crate::stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use crate::stillwater::plugin::surface::Surface;
use crate::stillwater::plugin::{host, system, theme};
use crate::{boxed, egui_picture, faded, one_line, say, EguiSurface};

mod desk;

const PAD: f32 = 18.0;

// ---- the system's state -------------------------------------------------------------------------

struct Item {
    id: String,
    fields: HashMap<String, String>,
}

impl Item {
    fn get(&self, k: &str) -> &str {
        self.fields.get(k).map_or("", |v| v.as_str())
    }
    fn on(&self, k: &str) -> bool {
        self.get(k) == "true"
    }
    fn num(&self, k: &str) -> f32 {
        self.get(k).parse().unwrap_or(0.0)
    }
}

type Part = Rc<Vec<Item>>;

thread_local! {
    static PARTS: RefCell<HashMap<String, (Part, f64)>> = RefCell::new(HashMap::new());
    static OPEN: RefCell<Vec<Weak<EguiSurface>>> = RefCell::new(Vec::new());
    static BAR: RefCell<Weak<EguiSurface>> = RefCell::new(Weak::new());
    // The cover shown now, and whether there is one.
    static COVER: RefCell<(String, bool)> = RefCell::new((String::new(), false));
    // The notifications' pictures asked for.
    static SEEN: RefCell<HashSet<String>> = RefCell::new(HashSet::new());
    // How often the menu changed.
    static MENUS: Cell<u32> = const { Cell::new(0) };
    // What the person just set, shown until the system says it is so (or a moment passes).
    static SET: RefCell<HashMap<String, (f32, f64)>> = RefCell::new(HashMap::new());
    // For the tests: what is up, where its controls are, the frames.
    static SHOWN: RefCell<String> = RefCell::new(String::new());
    static SPOTS: RefCell<String> = RefCell::new(String::new());
    static ACTS: RefCell<String> = RefCell::new(String::new());
    static FRAMES: Cell<(u32, u64, u64)> = Cell::new((0, 0, 0));
}

fn seconds() -> f64 {
    host::now_ms() as f64 / 1000.0
}

/// A part of the system, as last read.
fn part(name: &str) -> Part {
    timed(name).0
}
/// And when that was (a player's position moves on from then).
fn timed(name: &str) -> (Part, f64) {
    if let Some(p) = PARTS.with(|p| p.borrow().get(name).cloned()) {
        return p;
    }
    let read = system::read(name).into_iter().map(|i| Item { id: i.id, fields: i.fields.into_iter().collect() }).collect();
    let p = (Rc::new(read), seconds());
    PARTS.with(|all| all.borrow_mut().insert(name.to_owned(), p.clone()));
    p
}

/// The bar: repainted when the running timers change.
pub fn watch(bar: &Rc<EguiSurface>) {
    BAR.with(|b| *b.borrow_mut() = Rc::downgrade(bar));
}

/// The first running settings timer's icon (started from the command palette), for the clock.
/// The first running timer's icon ("timer" when it has none) and how many are running.
pub fn timer_icon() -> Option<(String, usize)> {
    let p = part("timers");
    (!p.is_empty()).then(|| (if p[0].get("icon").is_empty() { "timer".to_owned() } else { p[0].get("icon").to_owned() }, p.len()))
}

pub fn glyph_at(paint: &egui::Painter, name: &str, at: Pos2, side: f32, ink: Color32) {
    paint.add(Picture::glyph(name, ink).at(Rect::from_center_size(at, vec2(side, side))));
}

/// `plugin.setting-changed`: "system:<part>" is read again when next drawn.
pub fn redraw_bar() {
    BAR.with(|b| b.borrow().upgrade().map(|s| s.invalidate()));
}

pub fn changed(key: &str) {
    let Some(name) = key.strip_prefix("system:") else { return };
    PARTS.with(|p| p.borrow_mut().remove(name));
    if name == "timers" {
        BAR.with(|b| b.borrow().upgrade().map(|s| s.invalidate()));
    }
    if name == "menu" {
        MENUS.with(|m| m.set(m.get() + 1));
    }
    OPEN.with(|o| o.borrow().iter().filter_map(Weak::upgrade).for_each(|s| s.invalidate()));
}

fn generation() -> u32 {
    MENUS.with(Cell::get)
}

fn act(action: &str, target: &str, value: f32) {
    let done = system::act(action, target, f64::from(value));
    ACTS.with(|a| *a.borrow_mut() = format!("{action} {value:.0} {}", if done { "done" } else { "refused" }));
}

/// The value to show for `key`: the one just set, until the system has it or it has had its time.
fn shown(key: &str, real: f32) -> f32 {
    let now = seconds();
    SET.with(|s| {
        let mut s = s.borrow_mut();
        match s.get(key) {
            Some((v, until)) if now < *until && (*v - real).abs() > 0.5 => *v,
            Some(_) => {
                s.remove(key);
                real
            }
            None => real,
        }
    })
}
fn set(key: &str, value: f32) {
    SET.with(|s| s.borrow_mut().insert(key.to_owned(), (value, seconds() + 1.5)));
}
fn level(key: &str, action: &str, target: &str, value: f32) {
    set(key, value);
    act(action, target, value);
}
fn switch(key: &str, action: &str, target: &str, on: bool) {
    level(key, action, target, if on { 1.0 } else { 0.0 });
}
fn is_on(key: &str, real: bool) -> bool {
    shown(key, if real { 1.0 } else { 0.0 }) > 0.5
}

/// Where something can be clicked (what of it shows).
fn spot(ui: &egui::Ui, name: &str, r: Rect) {
    let r = r.intersect(ui.clip_rect());
    if !r.is_positive() {
        return;
    }
    SPOTS.with(|s| s.borrow_mut().push_str(&format!("{name}={:.0},{:.0} ", r.center().x, r.center().y)));
}

/// The `popout` command, for the tests.
pub fn report() -> String {
    let (n, sum, max) = FRAMES.with(|f| f.replace((0, 0, 0)));
    format!(
        "{}\nlast act: {}\nspots {}\nframes={n} mean={:.2}ms max={max}ms",
        SHOWN.with(|s| s.borrow().clone()),
        ACTS.with(|s| s.borrow().clone()),
        SPOTS.with(|s| s.borrow().clone()),
        sum as f64 / n.max(1) as f64
    )
}

/// `system.act` with no input at all behind it: what a plugin acting by itself gets.
pub fn unasked() -> String {
    format!("unasked: {}", system::act("volume", "", 1.0))
}

// ---- drawing ------------------------------------------------------------------------------------

struct Pen {
    p: theme::Palette,
    more: Cell<bool>,
    t: f32,
}

impl Pen {
    fn ink(&self) -> Color32 {
        color(self.p.on_surface)
    }
    fn dim(&self) -> Color32 {
        color(self.p.on_surface_variant)
    }
    fn main(&self, a: f32) -> Color32 {
        faded(self.p.primary, a)
    }
    fn field(&self, a: f32) -> Color32 {
        faded(self.p.surface_variant, a)
    }
    /// One of the system's glyphs.
    fn glyph(&self, ui: &egui::Ui, name: &str, at: Pos2, side: f32, ink: Color32) {
        ui.painter().add(Picture::glyph(name, ink).at(Rect::from_center_size(at, vec2(side, side))));
    }
    /// An app's icon, in its own colours.
    fn app(&self, ui: &egui::Ui, icon: &str, at: Pos2, side: f32) {
        if !icon.is_empty() {
            ui.painter().add(Picture::new(icon).at(Rect::from_center_size(at, vec2(side, side))));
        }
    }
    /// The same, or its first letter afloat when it has none.
    fn app_of(&self, ui: &egui::Ui, app: &Item, at: Pos2, side: f32) {
        if !app.get("icon").is_empty() {
            return self.app(ui, app.get("icon"), at, side);
        }
        let Some(first) = app.get("name").chars().find(|c| c.is_alphanumeric()) else { return };
        let r = Rect::from_center_size(at, vec2(side, side));
        ui.painter().rect_filled(r, side * 0.32, self.main(0.22));
        fill(ui.painter(), r, side * 0.32, 0.5, side * 0.05, at.x, self.main(0.55), self.main(0.35));
        self.text(ui, &first.to_uppercase().to_string(), at, side * 0.48, side, self.ink(), Align2::CENTER_CENTER);
    }
    fn width(&self, ui: &egui::Ui, s: &str, size: f32) -> f32 {
        one_line(ui.ctx(), s, FontId::proportional(size), 400.0, Color32::WHITE).size().x
    }
    /// One line at `at` (its middle's height), cut at `width`.
    fn text(&self, ui: &egui::Ui, s: &str, at: Pos2, size: f32, width: f32, ink: Color32, align: Align2) {
        if s.is_empty() || width < 8.0 {
            return;
        }
        say(ui.painter(), s, at.x, at.y, align.x(), FontId::proportional(size), width, ink);
    }
    fn heading(&self, ui: &mut egui::Ui, s: &str) {
        let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 24.0), Sense::hover());
        self.text(ui, s, pos2(r.min.x + 2.0, r.center().y), 13.0, r.width(), self.main(1.0), Align2::LEFT_CENTER);
    }
}

/// A box of round corners filled with water up to `level` (0..1), its surface moved by `amp`.
fn fill(on: &egui::Painter, r: Rect, k: f32, level: f32, amp: f32, phase: f32, crest: Color32, deep: Color32) {
    if level <= 0.0 {
        return;
    }
    let n = ((r.width() / 3.0).ceil() as u32).clamp(8, 160);
    let mut m = egui::Mesh::default();
    let top = r.max.y - level * r.height();
    for i in 0..=n {
        let x = r.min.x + r.width() * i as f32 / n as f32;
        let edge = (x - r.min.x).min(r.max.x - x);
        let bite = if edge < k { k - (k * k - (k - edge).powi(2)).max(0.0).sqrt() } else { 0.0 };
        let (hi, lo) = (r.min.y + bite, r.max.y - bite);
        let y = (top + amp * ((x * 0.07 + phase).sin() * 0.6 + (x * 0.13 - phase * 1.4).sin() * 0.4)).clamp(hi, lo);
        m.colored_vertex(pos2(x, y), crest);
        m.colored_vertex(pos2(x, lo), deep);
        if i > 0 {
            let b = i * 2;
            m.add_triangle(b - 2, b - 1, b);
            m.add_triangle(b - 1, b + 1, b);
        }
    }
    on.add(m);
}

/// The wheel's whole steps over `r`, up positive (egui smooths its own over frames after the event).
fn wheel(ui: &egui::Ui, over: &Response) -> f32 {
    if !over.contains_pointer() {
        return 0.0;
    }
    ui.input(|i| i.events.iter().map(|e| if let egui::Event::MouseWheel { delta, .. } = e { delta.y.signum() } else { 0.0 }).sum())
}

/// A tank: a level to fill by dragging, the wheel, or a click at the height wanted. Its glyph is a button.
fn tank(ui: &egui::Ui, pen: &Pen, r: Rect, key: &str, glyph: &'static str, name: &str, value: f32, off: bool) -> (Option<f32>, bool) {
    let foot = 40.0;
    let glass = Rect::from_min_max(r.min, pos2(r.max.x, r.max.y - foot));
    let over = ui.interact(glass, ui.scope_id().with(key), Sense::click_and_drag());
    let button = ui.interact(Rect::from_min_max(pos2(r.min.x, glass.max.y), r.max), ui.scope_id().with((key, "b")), Sense::click());
    spot(ui, key, glass);
    spot(ui, &format!("{key}/button"), button.rect);
    let mut to = None;
    if over.dragged() || over.clicked() {
        if let Some(at) = over.interact_pointer_pos() {
            to = Some((((glass.max.y - at.y) / glass.height()) * 100.0).round().clamp(0.0, 100.0));
        }
    }
    let steps = wheel(ui, &over);
    if steps != 0.0 {
        to = Some((value + steps * 5.0).clamp(0.0, 100.0));
    }
    let to = to.filter(|v| (*v - value).abs() >= 1.0);
    let live = over.hovered() || over.dragged();
    let stir = ui.ctx().animate_bool_with_time(ui.scope_id().with((key, "s")), live, 0.35);
    let at = ui.ctx().animate_value_with_time(ui.scope_id().with((key, "v")), to.unwrap_or(value) / 100.0, if over.dragged() { 0.05 } else { 0.25 });
    let on = ui.painter();
    let k = 22.0;
    on.rect_filled(glass, k, pen.field(0.55));
    let strong = if off { 0.25 } else { 0.85 };
    fill(on, glass, k, at.min(1.0), 1.5 + 3.0 * stir, pen.t * 3.0 * stir + r.min.x, pen.main(strong * 0.55), pen.main(strong * 0.35));
    fill(on, glass, k, (at - 0.03).clamp(0.0, 1.0), 1.5 + 3.0 * stir, 2.0 - pen.t * 2.2 * stir + r.min.x, pen.main(strong), pen.main(strong * 0.7));
    on.rect_stroke(glass, k, Stroke::new(1.5, pen.main(0.30 + 0.35 * stir)), egui::StrokeKind::Inside);
    if stir > 0.02 {
        pen.more.set(true);
    }
    // The number floats just over the surface, or under it when there's no room.
    let y = glass.max.y - at * glass.height();
    let (ny, ink) = if y - 16.0 > glass.min.y + 6.0 { (y - 16.0, pen.ink()) } else { (y + 20.0, if off { pen.ink() } else { color(pen.p.on_primary) }) };
    pen.text(ui, &format!("{:.0}", to.unwrap_or(value)), pos2(glass.center().x, ny), 17.0, glass.width(), ink, Align2::CENTER_CENTER);
    let b = button.rect;
    if button.hovered() {
        on.rect_filled(b.shrink2(vec2(2.0, 3.0)), 14.0, pen.main(0.12));
    }
    pen.glyph(ui, glyph, pos2(b.center().x, b.min.y + 14.0), 18.0, if off { pen.dim() } else { pen.main(1.0) });
    pen.text(ui, name, pos2(b.center().x, b.max.y - 8.0), 11.5, b.width(), pen.dim(), Align2::CENTER_CENTER);
    (to, button.clicked())
}

/// A river: a level along a line.
fn river(ui: &mut egui::Ui, pen: &Pen, key: &str, value: f32, off: bool) -> Option<f32> {
    let (r, over) = ui.allocate_exact_size(vec2(ui.available_width(), 26.0), Sense::click_and_drag());
    spot(ui, key, r);
    let bed = Rect::from_center_size(r.center(), vec2(r.width(), 14.0));
    let mut to = None;
    if over.dragged() || over.clicked() {
        to = over.interact_pointer_pos().map(|p| (((p.x - bed.min.x) / bed.width()) * 100.0).round().clamp(0.0, 100.0));
    }
    let steps = wheel(ui, &over);
    if steps != 0.0 {
        to = Some((value + steps * 5.0).clamp(0.0, 100.0));
    }
    let to = to.filter(|v| (*v - value).abs() >= 1.0);
    let at = ui.ctx().animate_value_with_time(over.id.with("v"), to.unwrap_or(value) / 100.0, if over.dragged() { 0.04 } else { 0.2 });
    let lit = ui.ctx().animate_bool_with_time(over.id.with("h"), over.hovered() || over.dragged(), 0.15);
    let on = ui.painter();
    on.rect_filled(bed, 7.0, pen.field(0.8));
    let x = bed.min.x + 7.0 + (bed.width() - 14.0) * at.min(1.0);
    let wet = Rect::from_min_max(bed.min, pos2(x + 7.0, bed.max.y));
    on.rect_filled(wet, 7.0, if off { pen.dim().gamma_multiply(0.4) } else { pen.main(0.85) });
    on.circle_filled(pos2(x, r.center().y), 8.0 + 2.0 * lit, if off { pen.dim() } else { pen.main(1.0) });
    on.circle_filled(pos2(x, r.center().y), 3.5, color(pen.p.on_primary));
    to
}

/// A row of a list: a glyph, a name, a line under it, a mark when it is the one in use.
fn row(ui: &mut egui::Ui, pen: &Pen, key: &str, glyph: &'static str, title: &str, sub: &str, lit: bool) -> Response {
    let (r, over) = ui.allocate_exact_size(vec2(ui.available_width(), 44.0), Sense::click());
    if ui.is_rect_visible(r) {
        spot(ui, key, r);
        let h = ui.ctx().animate_bool_with_time(over.id.with("h"), over.hovered(), 0.12);
        let on = ui.painter();
        on.rect_filled(r, 14.0, pen.main(if lit { 0.20 } else { 0.0 } + 0.10 * h));
        pen.glyph(ui, glyph, pos2(r.min.x + 22.0, r.center().y), 20.0, if lit { pen.main(1.0) } else { pen.ink() });
        let w = r.width() - 44.0 - if lit { 26.0 } else { 10.0 };
        let y = if sub.is_empty() { r.center().y } else { r.center().y - 8.0 };
        pen.text(ui, title, pos2(r.min.x + 44.0, y), 14.0, w, pen.ink(), Align2::LEFT_CENTER);
        pen.text(ui, sub, pos2(r.min.x + 44.0, r.center().y + 10.0), 11.5, w, pen.dim(), Align2::LEFT_CENTER);
        if lit {
            on.circle_filled(pos2(r.max.x - 14.0, r.center().y), 4.0, pen.main(1.0));
        }
    }
    over
}

/// A switch: a pool a ball floats in, to the right when on. The whole line is the target.
fn toggle(ui: &mut egui::Ui, pen: &Pen, key: &str, title: &str, sub: &str, on: bool) -> bool {
    let (r, over) = ui.allocate_exact_size(vec2(ui.available_width(), 48.0), Sense::click());
    spot(ui, key, r);
    let to = if over.clicked() { !on } else { on };
    let k = ui.ctx().animate_bool_with_time(over.id.with("on"), to, 0.18);
    let y = if sub.is_empty() { r.center().y } else { r.center().y - 9.0 };
    pen.text(ui, title, pos2(r.min.x + 2.0, y), 16.0, r.width() - 70.0, pen.ink(), Align2::LEFT_CENTER);
    pen.text(ui, sub, pos2(r.min.x + 2.0, r.center().y + 11.0), 12.0, r.width() - 70.0, pen.dim(), Align2::LEFT_CENTER);
    let pool = Rect::from_center_size(pos2(r.max.x - 26.0, r.center().y), vec2(48.0, 26.0));
    let p = ui.painter();
    p.rect_filled(pool, 13.0, pen.field(0.9));
    p.rect_filled(pool, 13.0, pen.main(0.85 * k));
    p.circle_filled(pos2(pool.min.x + 13.0 + 22.0 * k, pool.center().y), 9.0, if k > 0.5 { color(pen.p.on_primary) } else { pen.dim() });
    over.clicked()
}

// ---- the control panel --------------------------------------------------------------------------

const TABS: [(&str, &str); 5] = [("overview", "tune"), ("audio", "volume_up"), ("wifi", "wifi"), ("bluetooth", "bluetooth"), ("battery", "battery_full")];

fn device_glyph(kind: &str) -> &'static str {
    match kind {
        "headphones" => "headphones",
        "hdmi" => "tv",
        "laptop" => "laptop_windows",
        "mic" => "mic",
        _ => "speaker",
    }
}
fn paired_glyph(icon: &str) -> &'static str {
    match icon {
        i if i.starts_with("audio") => "headphones",
        "input-mouse" => "mouse",
        "input-keyboard" => "keyboard",
        "input-gaming" => "sports_esports",
        "phone" => "smartphone",
        _ => "bluetooth",
    }
}
fn duration(s: f32) -> String {
    let m = (s / 60.0).round() as i32;
    if m >= 60 { format!("{} h {:02} min", m / 60, m % 60) } else { format!("{m} min") }
}

/// The way to the system's own power menu: it logs out, restarts and shuts down, never the bar.
fn power(ui: &mut egui::Ui, pen: &Pen, at: Pos2, r: f32) {
    let b = Rect::from_center_size(at, vec2(2.0 * r, 2.0 * r));
    let over = ui.interact(b, ui.scope_id().with("power"), Sense::click());
    spot(ui, "power", b);
    let h = ui.ctx().animate_bool_with_time(over.id.with("h"), over.hovered(), 0.12);
    ui.painter().circle_filled(at, r, pen.main(0.12 + 0.16 * h));
    pen.glyph(ui, "power_settings_new", at, r * 0.9, if h > 0.5 { pen.ink() } else { pen.main(1.0) });
    if over.clicked() {
        act("power-menu", "", 0.0);
    }
}

fn control(ui: &mut egui::Ui, pen: &Pen, tab: &mut String) {
    // The tabs, and a wave that runs to the one shown; the power button after them.
    let full = ui.available_width();
    let w = full - 44.0;
    let (strip, _) = ui.allocate_exact_size(vec2(full, 40.0), Sense::hover());
    power(ui, pen, pos2(strip.max.x - 17.0, strip.min.y + 17.0), 17.0);
    let each = w / TABS.len() as f32;
    let mut here = 0;
    for (i, (key, glyph)) in TABS.iter().enumerate() {
        let r = boxed(strip.min.x + each * i as f32, strip.min.y, each, 34.0);
        let over = ui.interact(r, ui.scope_id().with(("tab", i)), Sense::click());
        spot(ui, &format!("tab/{key}"), r);
        if over.clicked() {
            *tab = (*key).to_owned();
        }
        if *tab == *key {
            here = i;
        }
        pen.glyph(ui, glyph, r.center(), 21.0, if *tab == *key { pen.main(1.0) } else if over.hovered() { pen.ink() } else { pen.dim() });
    }
    let x = ui.ctx().animate_value_with_time(ui.scope_id().with("wave"), here as f32, 0.28);
    let c = strip.min.x + each * (x + 0.5);
    let line: Vec<Pos2> = (0..=48)
        .map(|i| {
            let px = strip.min.x + w * i as f32 / 48.0;
            pos2(px, strip.max.y - 3.0 - 5.0 * (-((px - c) / 20.0).powi(2)).exp())
        })
        .collect();
    ui.painter().line(line, Stroke::new(1.8, pen.main(0.7)));
    ui.add_space(8.0);
    match tab.as_str() {
        "audio" => audio(ui, pen),
        "wifi" => wifi(ui, pen),
        "bluetooth" => bluetooth(ui, pen),
        "battery" => battery(ui, pen),
        _ => overview(ui, pen, tab),
    }
}

fn overview(ui: &mut egui::Ui, pen: &Pen, tab: &mut String) {
    // The levels there are, as tanks beside each other.
    let (sound, light) = (part("sound"), part("brightness"));
    let find = |p: &Part, id: &str| p.iter().position(|i| i.id == id);
    let mut tanks: Vec<(&str, &'static str, &str, f32, bool, &str)> = Vec::new();
    if let Some(i) = find(&sound, "output") {
        let off = is_on("mute", sound[i].on("muted"));
        tanks.push(("volume", if off { "volume_off" } else { "volume_up" }, "Sound", sound[i].num("volume"), off, "mute"));
    }
    if let Some(i) = find(&sound, "input") {
        let off = is_on("mic-mute", sound[i].on("muted"));
        tanks.push(("mic-volume", if off { "mic_off" } else { "mic" }, "Microphone", sound[i].num("volume"), off, "mic-mute"));
    }
    if let Some(i) = find(&light, "screen") {
        tanks.push(("brightness", "brightness_high", "Screen", light[i].num("percent"), false, ""));
    }
    if let Some(i) = find(&light, "keyboard") {
        tanks.push(("keyboard-light", "keyboard", "Keys", light[i].num("percent"), false, ""));
    }
    let w = ui.available_width();
    if !tanks.is_empty() {
        let (r, _) = ui.allocate_exact_size(vec2(w, 196.0), Sense::hover());
        let gap = 10.0;
        let each = ((w - gap * (tanks.len() as f32 - 1.0)) / tanks.len() as f32).min(110.0);
        let left = r.min.x + (w - each * tanks.len() as f32 - gap * (tanks.len() as f32 - 1.0)) / 2.0;
        for (i, (key, glyph, name, real, off, mute)) in tanks.into_iter().enumerate() {
            let (to, pressed) = tank(ui, pen, boxed(left + (each + gap) * i as f32, r.min.y, each, r.height()), key, glyph, name, shown(key, real), off);
            if let Some(v) = to {
                level(key, key, "", v);
            }
            if pressed && !mute.is_empty() {
                switch(mute, mute, "", !off);
            }
        }
        ui.add_space(10.0);
    }
    // The links: a click switches one, its arrow opens its tab.
    let (net, bt, ts) = (part("network"), part("bluetooth"), part("tailscale"));
    if let Some(n) = net.iter().find(|i| i.id == "wifi") {
        let on = is_on("wifi", n.on("on"));
        let sub = if !on { "Off" } else if n.on("connecting") { "Connecting..." } else if n.on("connected") { n.get("name") } else { "Not connected" };
        link(ui, pen, "wifi", if on { "wifi" } else { "wifi_off" }, "Wi-Fi", sub, on, Some(tab));
    }
    if let Some(b) = bt.first() {
        let on = is_on("bluetooth", b.on("on"));
        let n = b.num("connected");
        let sub = if !on { "Off".to_owned() } else if n > 0.0 { format!("{n:.0} connected") } else { "On".to_owned() };
        link(ui, pen, "bluetooth", "bluetooth", "Bluetooth", &sub, on, Some(tab));
    }
    if let Some(t) = ts.first() {
        let on = is_on("tailscale", t.on("on"));
        let sub = if t.get("state") == "NeedsLogin" { "Sign in needed".to_owned() } else if on { format!("{:.0} online", t.num("online")) } else { "Off".to_owned() };
        link(ui, pen, "tailscale", "vpn_key", "Tailscale", &sub, on, None);
    }
    ui.add_space(4.0);
    modes(ui, pen);
}

fn link(ui: &mut egui::Ui, pen: &Pen, key: &str, glyph: &'static str, name: &str, sub: &str, on: bool, tab: Option<&mut String>) {
    let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 50.0), Sense::hover());
    let go = if tab.is_some() { 44.0 } else { 0.0 };
    let body = Rect::from_min_max(r.min, pos2(r.max.x - go, r.max.y));
    let over = ui.interact(body, ui.scope_id().with(("link", key)), Sense::click());
    spot(ui, &format!("link/{key}"), body);
    let k = ui.ctx().animate_bool_with_time(over.id.with("on"), on, 0.3);
    let p = ui.painter();
    p.rect_filled(r, 18.0, pen.field(0.5));
    // Switched on, water runs in from the left.
    let wet = Rect::from_min_max(r.min, pos2(r.min.x + r.width() * k, r.max.y));
    if k > 0.02 {
        ui.painter().with_clip_rect(wet.intersect(ui.clip_rect())).rect_filled(r, 18.0, pen.main(0.26));
    }
    if over.hovered() {
        p.rect_filled(r, 18.0, pen.main(0.08));
    }
    pen.glyph(ui, glyph, pos2(r.min.x + 26.0, r.center().y), 21.0, if on { pen.main(1.0) } else { pen.dim() });
    let w = body.width() - 58.0;
    pen.text(ui, name, pos2(r.min.x + 50.0, r.center().y - 9.0), 14.0, w, pen.ink(), Align2::LEFT_CENTER);
    pen.text(ui, sub, pos2(r.min.x + 50.0, r.center().y + 10.0), 12.0, w, pen.dim(), Align2::LEFT_CENTER);
    if over.clicked() {
        switch(key, key, "", !on);
    }
    if let Some(tab) = tab {
        let b = Rect::from_min_max(pos2(body.max.x, r.min.y), r.max);
        let more = ui.interact(b, ui.scope_id().with(("more", key)), Sense::click());
        spot(ui, &format!("more/{key}"), b);
        let (c, d) = (b.center(), if more.hovered() { 2.0 } else { 0.0 });
        ui.painter().line(vec![pos2(c.x - 3.0 + d, c.y - 5.0), pos2(c.x + 2.0 + d, c.y), pos2(c.x - 3.0 + d, c.y + 5.0)], Stroke::new(2.0, pen.ink()));
        if more.clicked() {
            *tab = key.to_owned();
        }
    }
    ui.add_space(8.0);
}

fn modes(ui: &mut egui::Ui, pen: &Pen) {
    let b = part("battery");
    let Some(b) = b.first().filter(|b| !b.get("mode").is_empty()) else { return };
    const ALL: [(&str, &str, &str); 3] = [("power-saver", "energy_savings_leaf", "Calm"), ("balanced", "balance", "Steady"), ("performance", "speed", "Swift")];
    let real = ALL.iter().position(|m| m.0 == b.get("mode")).unwrap_or(1);
    let now = shown("power-mode", real as f32).round() as usize;
    let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 40.0), Sense::hover());
    ui.painter().rect_filled(r, 20.0, pen.field(0.5));
    let each = r.width() / 3.0;
    let x = ui.ctx().animate_value_with_time(ui.scope_id().with("mode"), now as f32, 0.22);
    ui.painter().rect_filled(boxed(r.min.x + each * x, r.min.y, each, r.height()).shrink(3.0), 17.0, pen.main(0.85));
    for (i, (mode, glyph, name)) in ALL.iter().enumerate() {
        let c = boxed(r.min.x + each * i as f32, r.min.y, each, r.height());
        let over = ui.interact(c, ui.scope_id().with(mode), Sense::click());
        spot(ui, &format!("mode/{mode}"), c);
        let ink = if (x - i as f32).abs() < 0.5 { color(pen.p.on_primary) } else { pen.ink() };
        pen.glyph(ui, glyph, pos2(c.center().x - 26.0, c.center().y), 17.0, ink);
        pen.text(ui, name, pos2(c.center().x - 12.0, c.center().y), 13.0, each * 0.6, ink, Align2::LEFT_CENTER);
        if over.clicked() && i != now {
            set("power-mode", i as f32);
            act("power-mode", mode, 0.0);
        }
    }
}

fn list(ui: &mut egui::Ui, name: &str, inside: impl FnOnce(&mut egui::Ui)) {
    let h = (ui.available_height() - 40.0).max(60.0);
    egui::ScrollArea::vertical()
        .id_salt(name)
        .max_height(h)
        .auto_shrink([false, false])
        .scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysHidden)
        .show(ui, inside);
}

fn footer(ui: &mut egui::Ui, pen: &Pen, page: &str, text: &str) {
    let all = ui.max_rect();
    let r = boxed(all.min.x, all.max.y - 32.0, all.width(), 32.0);
    let over = ui.interact(r, ui.scope_id().with("settings"), Sense::click());
    spot(ui, "settings", r);
    if over.hovered() {
        ui.painter().rect_filled(r, 16.0, pen.main(0.10));
    }
    pen.text(ui, text, r.center(), 13.0, r.width(), pen.main(1.0), Align2::CENTER_CENTER);
    if over.clicked() {
        act("settings", page, 0.0);
    }
}

fn audio(ui: &mut egui::Ui, pen: &Pen) {
    let sound = part("sound");
    list(ui, "audio", |ui| {
        for (id, action, mute, title) in [("output", "volume", "mute", "Sound"), ("input", "mic-volume", "mic-mute", "Microphone")] {
            let Some(s) = sound.iter().find(|i| i.id == id) else { continue };
            let off = is_on(mute, s.on("muted"));
            let v = shown(action, s.num("volume"));
            if toggle(ui, pen, mute, &if off { format!("{title}  off") } else { format!("{title}  {v:.0}") }, s.get("name"), !off) {
                switch(mute, mute, "", !off);
            }
            if let Some(v) = river(ui, pen, action, v, off) {
                level(action, action, "", v);
            }
            ui.add_space(6.0);
        }
        for (name, action, title) in [("outputs", "output", "Play through"), ("inputs", "input", "Listen with")] {
            let all = part(name);
            if all.len() < 2 {
                continue;
            }
            pen.heading(ui, title);
            for d in all.iter() {
                if row(ui, pen, &format!("{action}/{}", d.get("name")), device_glyph(d.get("kind")), d.get("name"), "", d.on("default")).clicked() && !d.on("default") {
                    act(action, &d.id, 0.0);
                }
            }
        }
        let streams = part("streams");
        if !streams.is_empty() {
            pen.heading(ui, "Apps");
        }
        for s in streams.iter() {
            let off = s.on("muted");
            if row(ui, pen, &format!("stream/{}", s.get("app")), if off { "volume_off" } else { "graphic_eq" }, s.get("app"), s.get("title"), false).clicked() {
                act("stream-mute", &s.id, if off { 0.0 } else { 1.0 });
            }
            let key = format!("stream {}", s.id);
            if let Some(v) = river(ui, pen, &key, shown(&key, s.num("volume")), off) {
                level(&key, "stream-volume", &s.id, v);
            }
        }
    });
    footer(ui, pen, "sound", "Sound settings");
}

fn wifi(ui: &mut egui::Ui, pen: &Pen) {
    let net = part("network");
    let Some(n) = net.iter().find(|i| i.id == "wifi") else {
        pen.heading(ui, "No network here");
        return footer(ui, pen, "wifi", "Network settings");
    };
    let on = is_on("wifi", n.on("on"));
    let sub = if !on {
        "Off".to_owned()
    } else if !n.get("failed").is_empty() {
        format!("{}: {}", n.get("failed"), n.get("reason"))
    } else if n.on("connecting") {
        format!("Connecting to {}", n.get("name"))
    } else if n.on("connected") {
        let reach = match n.get("internet") {
            "none" | "limited" => ", no internet",
            "sign-in" => ", sign-in needed",
            _ => "",
        };
        format!("{}{reach}", n.get("name"))
    } else {
        "Not connected".to_owned()
    };
    if toggle(ui, pen, "wifi", "Wi-Fi", &sub, on) {
        switch("wifi", "wifi", "", !on);
    }
    if on {
        list(ui, "wifi", |ui| {
            for w in part("networks").iter() {
                let g = match w.num("strength") as i32 { 67.. => "wifi", 34..=66 => "wifi_2_bar", _ => "wifi_1_bar" };
                let sub = if w.on("active") { "Connected" } else if w.on("known") { "Saved" } else if w.on("secure") { "Needs its password: opens Settings" } else { "Open" };
                if row(ui, pen, &format!("network/{}", w.get("name")), g, w.get("name"), sub, w.on("active")).clicked() {
                    if w.on("active") { act("wifi-disconnect", "", 0.0) } else { act("wifi-connect", &w.id, 0.0) }
                }
            }
        });
    }
    footer(ui, pen, "wifi", "Network settings");
}

fn bluetooth(ui: &mut egui::Ui, pen: &Pen) {
    let bt = part("bluetooth");
    let Some(b) = bt.first() else {
        pen.heading(ui, "No Bluetooth here");
        return footer(ui, pen, "bluetooth", "Bluetooth settings");
    };
    let on = is_on("bluetooth", b.on("on"));
    if toggle(ui, pen, "bluetooth", "Bluetooth", if on { "On" } else { "Off" }, on) {
        switch("bluetooth", "bluetooth", "", !on);
    }
    if on {
        list(ui, "bluetooth", |ui| {
            for d in part("devices").iter() {
                let c = d.on("connected");
                let sub = match d.get("state") {
                    _ if !d.get("error").is_empty() => d.get("error").to_owned(),
                    "connecting" => "Connecting...".to_owned(),
                    "disconnecting" => "Disconnecting...".to_owned(),
                    _ if c && !d.get("battery").is_empty() => format!("Connected, battery {}%", d.get("battery")),
                    _ if c => "Connected".to_owned(),
                    _ => String::new(),
                };
                if row(ui, pen, &format!("device/{}", d.get("name")), paired_glyph(d.get("icon")), d.get("name"), &sub, c).clicked() {
                    act(if c { "device-disconnect" } else { "device-connect" }, &d.id, 0.0);
                }
            }
        });
    }
    footer(ui, pen, "bluetooth", "Pair a device in Settings");
}

fn battery(ui: &mut egui::Ui, pen: &Pen) {
    let all = part("battery");
    let w = ui.available_width();
    if let Some(b) = all.first().filter(|b| b.on("present")) {
        let pct = b.num("percent");
        let (r, _) = ui.allocate_exact_size(vec2(w, 210.0), Sense::hover());
        let cell = Rect::from_center_size(pos2(r.center().x, r.center().y + 4.0), vec2(132.0, 184.0));
        let on = ui.painter();
        on.rect_filled(Rect::from_center_size(pos2(cell.center().x, cell.min.y - 5.0), vec2(44.0, 12.0)), 5.0, pen.main(0.35));
        on.rect_filled(cell, 26.0, pen.field(0.6));
        let low = pct <= 15.0 && !b.on("plugged");
        let sea = |a: f32| if low { faded(pen.p.error, a) } else { pen.main(a) };
        let t = if b.on("charging") { pen.t } else { 0.0 };
        fill(on, cell, 26.0, pct / 100.0, 3.0, t * 2.0, sea(0.5), sea(0.3));
        fill(on, cell, 26.0, (pct / 100.0 - 0.03).max(0.0), 3.0, 2.0 - t * 1.6, sea(0.85), sea(0.6));
        on.rect_stroke(cell, 26.0, Stroke::new(1.5, sea(0.5)), egui::StrokeKind::Inside);
        if b.on("charging") {
            pen.more.set(true);
        }
        let ink = if pct > 55.0 { color(pen.p.on_primary) } else { pen.ink() };
        pen.text(ui, &format!("{pct:.0}%"), cell.center(), 30.0, cell.width(), ink, Align2::CENTER_CENTER);
        let say = if b.on("held") {
            "Held here to spare the battery".to_owned()
        } else if b.on("full") {
            "Full".to_owned()
        } else if b.on("charging") {
            if b.num("to-full") > 0.0 { format!("Full in {}", duration(b.num("to-full"))) } else { "Charging".to_owned() }
        } else if b.on("plugged") {
            "Plugged in".to_owned()
        } else if b.num("to-empty") > 0.0 {
            format!("{} left", duration(b.num("to-empty")))
        } else {
            "On battery".to_owned()
        };
        let (r, _) = ui.allocate_exact_size(vec2(w, 46.0), Sense::hover());
        pen.text(ui, &say, pos2(r.center().x, r.min.y + 16.0), 16.0, w, pen.ink(), Align2::CENTER_CENTER);
        if b.num("watts") > 0.05 {
            pen.text(ui, &format!("{:.1} W", b.num("watts")), pos2(r.center().x, r.min.y + 36.0), 12.5, w, pen.dim(), Align2::CENTER_CENTER);
        }
        ui.add_space(10.0);
    } else {
        pen.heading(ui, "No battery here");
    }
    modes(ui, pen);
    footer(ui, pen, "battery", "Battery settings");
}

// ---- the calendar -------------------------------------------------------------------------------

/// Days since the epoch, and back (the proleptic Gregorian calendar).
fn day_number(y: i64, m: i64, d: i64) -> i64 {
    let y = if m <= 2 { y - 1 } else { y };
    let era = y.div_euclid(400);
    let yoe = y - era * 400;
    let doy = (153 * (m + if m > 2 { -3 } else { 9 }) + 2) / 5 + d - 1;
    era * 146_097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719_468
}
fn date_of(n: i64) -> (i64, i64, i64) {
    let z = n + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    (yoe + era * 400 + i64::from(m <= 2), m, doy - (153 * mp + 2) / 5 + 1)
}
fn parse_day(s: &str) -> i64 {
    let mut p = s.splitn(3, '-').map(|v| v.parse::<i64>().unwrap_or(0));
    let mut next = || p.next().unwrap_or(0);
    let (y, m, d) = (next(), next(), next());
    if m == 0 { i64::MIN } else { day_number(y, m, d) }
}
/// "Mon 21 Dec".
pub fn day_and_date() -> String {
    let n = today();
    let (_, m, d) = date_of(n);
    format!("{} {d} {}", &DAYS[(n + 3).rem_euclid(7) as usize][..3], &MONTHS[m as usize - 1][..3])
}
fn today() -> i64 {
    let (s, off) = host::wall_clock();
    (s + i64::from(off)).div_euclid(86_400)
}
/// "#rrggbb" as a colour.
fn hex(s: &str) -> Option<u32> {
    u32::from_str_radix(s.strip_prefix('#')?, 16).ok().filter(|_| s.len() == 7).map(|c| 0xff00_0000 | c)
}

const MONTHS: [&str; 12] = ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"];
const DAYS: [&str; 7] = ["Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"];

struct Month {
    y: i64,
    m: i64,
    day: i64,
    /// Sliding in from a side, -1..1.
    slide: f32,
}

impl Month {
    fn now() -> Self {
        let day = today();
        let (y, m, _) = date_of(day);
        Month { y, m, day, slide: 0.0 }
    }
    fn by(&mut self, n: i64) {
        let k = self.y * 12 + self.m - 1 + n;
        (self.y, self.m) = (k.div_euclid(12), k.rem_euclid(12) + 1);
        self.slide = n.signum() as f32;
    }
    fn pick(&mut self, day: i64) {
        self.day = day;
        let (y, m, _) = date_of(day);
        let n = (y * 12 + m) - (self.y * 12 + self.m);
        if n != 0 {
            self.by(n);
        }
    }
}

fn calendar(ui: &mut egui::Ui, pen: &Pen, at: &mut Month) {
    let now = today();
    let w = ui.available_width();
    let events: Vec<(i64, i64, Part, usize)> = {
        let p = part("events");
        (0..p.len()).map(|i| (parse_day(p[i].get("first-day")), parse_day(p[i].get("last-day")), p.clone(), i)).collect()
    };
    for (key, by) in [(egui::Key::ArrowLeft, -1), (egui::Key::ArrowRight, 1), (egui::Key::ArrowUp, -7), (egui::Key::ArrowDown, 7)] {
        if ui.input(|i| i.key_pressed(key)) {
            at.pick(at.day + by);
        }
    }
    // The month's name, its arrows; the name goes back to today.
    let (r, _) = ui.allocate_exact_size(vec2(w, 40.0), Sense::hover());
    let name = ui.interact(Rect::from_min_max(r.min, pos2(r.max.x - 84.0, r.max.y)), ui.scope_id().with("name"), Sense::click());
    pen.text(ui, MONTHS[at.m as usize - 1], pos2(r.min.x + 2.0, r.min.y + 13.0), 22.0, w - 90.0, pen.ink(), Align2::LEFT_CENTER);
    pen.text(ui, &if date_of(now).0 == at.y && date_of(now).1 == at.m { at.y.to_string() } else { format!("{}   back to today", at.y) }, pos2(r.min.x + 2.0, r.min.y + 33.0), 12.0, w - 90.0, if name.hovered() { pen.main(1.0) } else { pen.dim() }, Align2::LEFT_CENTER);
    spot(ui, "today", name.rect);
    if name.clicked() {
        at.pick(now);
    }
    for (i, d) in [(1, -1i64), (0, 1)] {
        let c = pos2(r.max.x - 18.0 - 40.0 * i as f32, r.center().y);
        let b = ui.interact(Rect::from_center_size(c, vec2(36.0, 36.0)), ui.scope_id().with(("go", d)), Sense::click());
        spot(ui, if d < 0 { "previous" } else { "next" }, b.rect);
        ui.painter().circle_filled(c, 17.0, pen.main(if b.hovered() { 0.24 } else { 0.10 }));
        let k = d as f32;
        ui.painter().line(vec![pos2(c.x - 3.0 * k, c.y - 6.0), pos2(c.x + 3.0 * k, c.y), pos2(c.x - 3.0 * k, c.y + 6.0)], Stroke::new(2.0, pen.ink()));
        if b.clicked() {
            at.by(d);
        }
    }
    ui.add_space(6.0);
    // The days, on water that stands as high as the month is far.
    let (head, _) = ui.allocate_exact_size(vec2(w, 18.0), Sense::hover());
    let each = w / 7.0;
    for (i, d) in DAYS.iter().enumerate() {
        pen.text(ui, &d[..2], pos2(head.min.x + each * (i as f32 + 0.5), head.center().y), 11.5, each, pen.dim(), Align2::CENTER_CENTER);
    }
    let cell = 34.0;
    let (grid, over) = ui.allocate_exact_size(vec2(w, cell * 6.0), Sense::hover());
    let turn = wheel(ui, &over);
    if turn != 0.0 {
        at.by(-turn.signum() as i64);
    }
    at.slide *= (-ui.input(|i| i.stable_dt).min(0.05) * 14.0).exp();
    if at.slide.abs() < 0.01 {
        at.slide = 0.0;
    } else {
        pen.more.set(true);
    }
    let first = day_number(at.y, at.m, 1);
    let start = first - (first + 3).rem_euclid(7); // the epoch was a Thursday
    let into = |d: i64| { let (y, m, _) = date_of(d); y == at.y && m == at.m };
    if into(now) {
        let days = day_number(if at.m == 12 { at.y + 1 } else { at.y }, at.m % 12 + 1, 1) - first;
        fill(ui.painter(), grid, 16.0, (now - first + 1) as f32 / days as f32, 2.5, at.m as f32, pen.main(0.10), pen.main(0.03));
    }
    let mut picked = None;
    for i in 0..42 {
        let d = start + i;
        let c = pos2(grid.min.x + each * ((i % 7) as f32 + 0.5) + at.slide * 40.0, grid.min.y + cell * ((i / 7) as f32 + 0.5));
        let hit = ui.interact(Rect::from_center_size(c, vec2(each, cell)), ui.scope_id().with(("d", i)), Sense::click());
        let seen = (1.0 - at.slide.abs()) * if into(d) { 1.0 } else { 0.35 };
        if d == at.day {
            ui.painter().circle_filled(c, 15.0, pen.main(0.9 * seen));
        } else if hit.hovered() {
            ui.painter().circle_filled(c, 15.0, pen.main(0.14));
        }
        if d == now {
            ui.painter().circle_stroke(c, 15.0, Stroke::new(1.6, pen.main(seen)));
            spot(ui, "day/today", hit.rect);
        }
        let ink = if d == at.day { color(pen.p.on_primary) } else { pen.ink() };
        pen.text(ui, &date_of(d).2.to_string(), pos2(c.x, c.y - 1.0), 13.5, each, ink.gamma_multiply(seen), Align2::CENTER_CENTER);
        let marks: Vec<Color32> = events.iter().filter(|e| e.0 <= d && d <= e.1).take(3).map(|e| hex(e.2[e.3].get("color")).map_or(pen.main(1.0), color)).collect();
        for (k, m) in marks.iter().enumerate() {
            let x = c.x + (k as f32 - (marks.len() - 1) as f32 / 2.0) * 5.0;
            ui.painter().circle_filled(pos2(x, c.y + 11.0), 1.8, if d == at.day { color(pen.p.on_primary) } else { m.gamma_multiply(seen) });
        }
        if hit.clicked() {
            picked = Some(d);
        }
    }
    if let Some(d) = picked {
        at.pick(d);
    }
    ui.add_space(8.0);
    // What the day picked has.
    let (_, m, d) = date_of(at.day);
    let what = match at.day - now {
        0 => "Today".to_owned(),
        1 => "Tomorrow".to_owned(),
        -1 => "Yesterday".to_owned(),
        _ => format!("{} {d} {}", DAYS[(at.day + 3).rem_euclid(7) as usize], MONTHS[m as usize - 1]),
    };
    pen.heading(ui, &what);
    list(ui, "agenda", |ui| {
        timers(ui, pen);
        let mut any = false;
        for (_, _, p, i) in events.iter().filter(|e| e.0 <= at.day && at.day <= e.1) {
            any = true;
            let e = &p[*i];
            let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 40.0), Sense::hover());
            ui.painter().rect_filled(boxed(r.min.x + 2.0, r.min.y + 5.0, 4.0, 30.0), 2.0, hex(e.get("color")).map_or(pen.main(1.0), color));
            let when = if e.on("all-day") { "All day".to_owned() } else { format!("{} to {}", e.get("from"), e.get("to")) };
            pen.text(ui, e.get("title"), pos2(r.min.x + 16.0, r.min.y + 12.0), 14.0, r.width() - 18.0, pen.ink(), Align2::LEFT_CENTER);
            pen.text(ui, &when, pos2(r.min.x + 16.0, r.min.y + 30.0), 11.5, r.width() - 18.0, pen.dim(), Align2::LEFT_CENTER);
        }
        if !any {
            let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 40.0), Sense::hover());
            pen.text(ui, "Nothing planned", pos2(r.min.x + 2.0, r.center().y), 13.5, r.width(), pen.dim(), Align2::LEFT_CENTER);
        }
    });
}

/// The settings timers running (the command palette starts them): what each holds, how long yet, and a way to end it.
fn timers(ui: &mut egui::Ui, pen: &Pen) {
    let p = part("timers");
    if p.is_empty() {
        return;
    }
    let (now, _) = host::wall_clock();
    let mut soonest = i64::MAX;
    for (n, t) in p.iter().enumerate() {
        let left = (t.get("end").parse::<i64>().unwrap_or(now) - now).max(0);
        soonest = soonest.min(left);
        let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 46.0), Sense::hover());
        ui.painter().rect_filled(r.shrink2(vec2(0.0, 3.0)), 12.0, pen.main(0.10));
        pen.glyph(ui, if t.get("icon").is_empty() { "timer" } else { t.get("icon") }, pos2(r.min.x + 20.0, r.center().y), 20.0, pen.main(1.0));
        let what = if t.get("value").is_empty() { t.get("name").to_owned() } else { format!("{}: {}", t.get("name"), t.get("value")) };
        let then = match (left, t.get("restore")) {
            (l, "") => format!("{} left", span(l)),
            (l, back) => format!("{} left, then {back}", span(l)),
        };
        pen.text(ui, &what, pos2(r.min.x + 40.0, r.min.y + 16.0), 13.5, r.width() - 84.0, pen.ink(), Align2::LEFT_CENTER);
        pen.text(ui, &then, pos2(r.min.x + 40.0, r.min.y + 32.0), 11.5, r.width() - 84.0, pen.dim(), Align2::LEFT_CENTER);
        let c = pos2(r.max.x - 22.0, r.center().y);
        let b = ui.interact(Rect::from_center_size(c, vec2(32.0, 32.0)), ui.scope_id().with(("cancel", &t.id)), Sense::click());
        spot(ui, &format!("timer/{n}"), b.rect);
        ui.painter().circle_filled(c, 15.0, pen.main(if b.hovered() { 0.26 } else { 0.0 }));
        pen.glyph(ui, "close", c, 18.0, pen.ink());
        if b.clicked() {
            act("timer-cancel", &t.id, 0.0);
        }
    }
    // The minutes left go on by themselves.
    if soonest < i64::MAX {
        ui.ctx().request_repaint_after(std::time::Duration::from_secs(if soonest < 120 { 1 } else { 20 }));
    }
    ui.add_space(4.0);
}

/// "1 h 5 min", "12 min", "40 s".
fn span(s: i64) -> String {
    match s {
        s if s >= 3600 => format!("{} h {} min", s / 3600, s % 3600 / 60),
        s if s >= 60 => format!("{} min", (s + 59) / 60),
        s => format!("{s} s"),
    }
}

// ---- what plays ---------------------------------------------------------------------------------

fn clock(s: f32) -> String {
    let s = s.max(0.0) as i32;
    if s >= 3600 { format!("{}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60) } else { format!("{}:{:02}", s / 60, s % 60) }
}

fn media(ui: &mut egui::Ui, pen: &Pen, chosen: &mut String, seeking: &mut Option<f32>) {
    let (all, read) = timed("players");
    let w = ui.available_width();
    let Some(p) = all.iter().find(|p| p.id == *chosen).or_else(|| all.iter().find(|p| p.on("active"))).or(all.first()) else {
        let (r, _) = ui.allocate_exact_size(vec2(w, 120.0), Sense::hover());
        return pen.text(ui, "Nothing is playing", r.center(), 15.0, w, pen.dim(), Align2::CENTER_CENTER);
    };
    let playing = is_on(&format!("play {}", p.id), p.on("playing"));
    // The players there are, when more than one.
    if all.len() > 1 {
        let (r, _) = ui.allocate_exact_size(vec2(w, 30.0), Sense::hover());
        let each = w / all.len().min(4) as f32;
        for (i, q) in all.iter().take(4).enumerate() {
            let c = boxed(r.min.x + each * i as f32, r.min.y, each, r.height()).shrink2(vec2(3.0, 1.0));
            let over = ui.interact(c, ui.scope_id().with(("player", &q.id)), Sense::click());
            spot(ui, &format!("player/{}", q.get("app")), c);
            ui.painter().rect_filled(c, 14.0, if q.id == p.id { pen.main(0.30) } else { pen.field(if over.hovered() { 0.9 } else { 0.5 }) });
            pen.text(ui, q.get("app"), c.center(), 12.5, c.width() - 12.0, pen.ink(), Align2::CENTER_CENTER);
            if over.clicked() {
                *chosen = q.id.clone();
                pen.more.set(true);
            }
        }
        ui.add_space(8.0);
    }
    // The cover, afloat: the water behind it moves while something plays.
    let side = (ui.available_height() - 190.0).clamp(120.0, 210.0);
    let (r, _) = ui.allocate_exact_size(vec2(w, side + 14.0), Sense::hover());
    let stir = ui.ctx().animate_bool_with_time(ui.scope_id().with("stir"), playing, 0.8);
    let sea = Rect::from_min_max(pos2(r.min.x - PAD, r.min.y + side * 0.45), pos2(r.max.x + PAD, r.max.y));
    for (k, a) in [(0.0, 0.16), (2.0, 0.26)] {
        fill(ui.painter(), sea, 0.0, 0.86 - 0.06 * k, 3.0 + 4.0 * stir, pen.t * (1.6 + 0.4 * k) + k, pen.main(a), pen.main(0.0));
    }
    if stir > 0.02 {
        pen.more.set(true);
    }
    let bob = stir * (pen.t * 1.6).sin() * 2.5;
    let art = Rect::from_center_size(pos2(r.center().x, r.min.y + side / 2.0 + 2.0 + bob), vec2(side, side));
    COVER.with(|c| {
        let mut c = c.borrow_mut();
        let key = format!("{} {}", p.id, p.get("cover"));
        if c.0 != key {
            let image = if p.get("cover").is_empty() { None } else { system::cover(&p.id) };
            *c = (key, image.is_some());
            egui_picture("cover", image);
        }
        if c.1 {
            ui.painter().add(Picture::new("cover").round(22.0).at(art));
        } else {
            ui.painter().rect_filled(art, 22.0, pen.field(1.0));
            pen.glyph(ui, "music_note", art.center(), side * 0.36, pen.main(0.8));
        }
    });
    let show = ui.interact(art, ui.scope_id().with("art"), Sense::click());
    spot(ui, "cover", art);
    if show.clicked() {
        act("show-player", &p.id, 0.0);
    }
    let (r, _) = ui.allocate_exact_size(vec2(w, 46.0), Sense::hover());
    pen.text(ui, if p.get("title").is_empty() { "Unknown title" } else { p.get("title") }, pos2(r.center().x, r.min.y + 14.0), 18.0, w, pen.ink(), Align2::CENTER_CENTER);
    pen.text(ui, if p.get("artist").is_empty() { p.get("app") } else { p.get("artist") }, pos2(r.center().x, r.min.y + 36.0), 13.0, w, pen.dim(), Align2::CENTER_CENTER);
    // The wave: played up to the drop, still water after it.
    let len = p.num("length");
    let mut pos = p.num("position");
    if p.on("playing") {
        pos += (seconds() - read) as f32 * p.num("rate");
    }
    pos = shown(&format!("seek {}", p.id), pos).clamp(0.0, len.max(0.0));
    let (r, over) = ui.allocate_exact_size(vec2(w, 40.0), if p.on("can-seek") { Sense::click_and_drag() } else { Sense::hover() });
    spot(ui, "seek", r);
    if len > 0.0 {
        let y = r.min.y + 13.0;
        if let Some(at) = over.interact_pointer_pos().filter(|_| over.dragged() || over.drag_stopped() || over.clicked()) {
            *seeking = Some(((at.x - r.min.x) / r.width()).clamp(0.0, 1.0) * len);
        }
        if let Some(to) = *seeking {
            pos = to;
            if over.drag_stopped() || over.clicked() {
                level(&format!("seek {}", p.id), "seek", &p.id, to);
                *seeking = None;
            }
        }
        let x = r.min.x + r.width() * (pos / len).clamp(0.0, 1.0);
        ui.painter().line_segment([pos2(x, y), pos2(r.max.x, y)], Stroke::new(3.0, pen.field(1.0)));
        let n = ((x - r.min.x) / 3.0).ceil().max(1.0) as usize;
        let wave: Vec<Pos2> = (0..=n)
            .map(|i| {
                let px = r.min.x + (x - r.min.x) * i as f32 / n as f32;
                pos2(px, y + (px * 0.16 - pen.t * 4.0).sin() * 4.0 * stir * ((x - px) / 14.0).min(1.0))
            })
            .collect();
        ui.painter().line(wave, Stroke::new(3.0, pen.main(1.0)));
        ui.painter().circle_filled(pos2(x, y), if over.hovered() || over.dragged() { 8.0 } else { 6.0 }, pen.main(1.0));
        pen.text(ui, &clock(pos), pos2(r.min.x, r.max.y - 6.0), 11.5, 80.0, pen.dim(), Align2::LEFT_CENTER);
        pen.text(ui, &clock(len), pos2(r.max.x, r.max.y - 6.0), 11.5, 80.0, pen.dim(), Align2::RIGHT_CENTER);
    }
    // Previous, play, next, drawn.
    let (r, _) = ui.allocate_exact_size(vec2(w, 58.0), Sense::hover());
    let c = r.center();
    let round = |ui: &egui::Ui, key: &str, x: f32, rad: f32, can: bool| {
        let at = pos2(c.x + x, c.y);
        let over = ui.interact(Rect::from_center_size(at, vec2(rad * 2.0, rad * 2.0)), ui.scope_id().with(key), if can { Sense::click() } else { Sense::hover() });
        spot(ui, key, over.rect);
        (at, over)
    };
    let (at, over) = round(ui, "play-pause", 0.0, 27.0, p.on("can-toggle"));
    let k = ui.ctx().animate_bool_with_time(over.id.with("h"), over.hovered(), 0.12);
    let go = ui.ctx().animate_bool_with_time(over.id.with("p"), playing, 0.16);
    ui.painter().circle_filled(at, 25.0 + 2.0 * k, pen.main(0.95));
    let ink = color(pen.p.on_primary);
    let tri = |c: Pos2, s: f32, d: f32, ink: Color32| egui::Shape::convex_polygon(vec![pos2(c.x - s * 0.5 * d, c.y - s * 0.62), pos2(c.x + s * 0.62 * d, c.y), pos2(c.x - s * 0.5 * d, c.y + s * 0.62)], ink, Stroke::NONE);
    if go > 0.5 {
        for x in [-5.0, 5.0] {
            ui.painter().rect_filled(Rect::from_center_size(pos2(at.x + x, at.y), vec2(5.0, 18.0)), 2.0, ink);
        }
    } else {
        ui.painter().add(tri(pos2(at.x + 1.0, at.y), 17.0, 1.0, ink));
    }
    if over.clicked() || (ui.input(|i| i.key_pressed(egui::Key::Space)) && p.on("can-toggle")) {
        set(&format!("play {}", p.id), if playing { 0.0 } else { 1.0 });
        act("play-pause", &p.id, 0.0);
    }
    for (key, x, d, can) in [("previous", -64.0, -1.0, p.on("can-previous")), ("next", 64.0, 1.0, p.on("can-next"))] {
        let (at, over) = round(ui, key, x, 20.0, can);
        if over.hovered() && can {
            ui.painter().circle_filled(at, 20.0, pen.main(0.14));
        }
        let ink = if can { pen.ink() } else { pen.dim().gamma_multiply(0.4) };
        ui.painter().add(tri(at, 14.0, d, ink));
        ui.painter().rect_filled(Rect::from_center_size(pos2(at.x + 9.5 * d, at.y), vec2(3.0, 16.0)), 1.5, ink);
        if over.clicked() {
            act(key, &p.id, 0.0);
        }
    }
    let next = part("up-next");
    if let Some(n) = next.iter().find(|n| n.get("player") == p.id).filter(|_| ui.available_height() > 40.0) {
        let say = if n.get("artist").is_empty() { "Next".to_owned() } else { format!("Next, by {}", n.get("artist")) };
        if row(ui, pen, "up-next", "queue_music", n.get("title"), &say, false).clicked() {
            act("play-item", &n.id, 0.0);
        }
    }
    // The clock beside the wave ticks even with the water at rest.
    if p.on("playing") {
        ui.ctx().request_repaint_after(std::time::Duration::from_millis(500));
    }
}

// ---- the popout ---------------------------------------------------------------------------------

enum View {
    Control(String),
    Calendar(Month),
    Media { chosen: String, seeking: Option<f32> },
    Launcher(desk::Launcher),
    /// The notifications shown whole.
    Notes(Vec<String>),
    Menu(desk::Menu),
}

pub struct Popout {
    egui: Rc<EguiSurface>,
    name: String,
    view: RefCell<View>,
}

impl bar_widget::GuestPopout for Popout {
    fn new(widget_id: String, host: Surface) -> Self {
        let mut parts = widget_id.split(':').skip(1);
        let kind = parts.next().unwrap_or("").to_owned();
        let view = match kind.as_str() {
            "calendar" => View::Calendar(Month::now()),
            "media" => View::Media { chosen: String::new(), seeking: None },
            "launcher" => View::Launcher(desk::Launcher::default()),
            "notifications" => View::Notes(Vec::new()),
            "menu" => View::Menu(desk::Menu::default()),
            _ => View::Control(parts.next().filter(|t| TABS.iter().any(|k| k.0 == *t)).unwrap_or("overview").to_owned()),
        };
        // What was read for the last one may be long past.
        PARTS.with(|p| p.borrow_mut().clear());
        SET.with(|s| s.borrow_mut().clear());
        let egui = Rc::new(EguiSurface::new(&kind, host));
        OPEN.with(|o| {
            let mut o = o.borrow_mut();
            o.retain(|w| w.strong_count() > 0);
            o.push(Rc::downgrade(&egui));
        });
        Popout { egui, name: kind, view: RefCell::new(view) }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        let t0 = host::now_ms();
        SPOTS.with(|s| s.borrow_mut().clear());
        let pen = Pen { p: theme::current_palette(), more: Cell::new(false), t: (seconds() % 3600.0) as f32 };
        let mut view = self.view.borrow_mut();
        self.egui.paint(c, |ui| {
            // egui may lay a frame out twice: only the last one's spots stand.
            SPOTS.with(|s| s.borrow_mut().clear());
            ui.spacing_mut().item_spacing = vec2(0.0, 2.0);
            let margin = if matches!(*view, View::Menu(_)) { egui::Margin::symmetric(10, 0) } else { egui::Margin::same(PAD as i8) };
            egui::Frame::NONE.inner_margin(margin).show(ui, |ui| match &mut *view {
                View::Control(tab) => control(ui, &pen, tab),
                View::Calendar(at) => calendar(ui, &pen, at),
                View::Media { chosen, seeking } => media(ui, &pen, chosen, seeking),
                View::Launcher(l) => l.show(ui, &pen),
                View::Notes(open) => desk::notes(ui, &pen, open),
                View::Menu(m) => m.show(ui, &pen),
            });
            if pen.more.get() {
                ui.ctx().request_repaint();
            }
        });
        SHOWN.with(|s| {
            *s.borrow_mut() = match &*view {
                View::Control(tab) => format!("{} {tab}", self.name),
                View::Calendar(at) => format!("{} {}-{:02} day {:?} events {}", self.name, at.y, at.m, date_of(at.day), part("events").len()) + &format!(" timers {}", part("timers").len()),
                View::Media { .. } => format!("{} players {} cover {}", self.name, part("players").len(), COVER.with(|c| c.borrow().1)),
                View::Launcher(l) => l.state(),
                View::Notes(_) => desk::notes_state(),
                View::Menu(m) => m.state(),
            }
        });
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
        const ESCAPE: u32 = 0xff1b;
        let ctrl = e.mods.contains(crate::stillwater::plugin::input_types::Modifiers::CTRL);
        let own = match &mut *self.view.borrow_mut() {
            View::Launcher(l) => l.key(e.sym, ctrl),
            View::Menu(m) if e.sym == ESCAPE => Some(m.back()),
            _ if e.sym == ESCAPE => Some(false), // the host closes it
            _ => None,
        };
        if let Some(took) = own {
            self.egui.invalidate();
            return took;
        }
        self.egui.key(&e, false);
        true
    }
    fn control(&self, _id: String, _v: ControlValue) {}
}

impl Drop for Popout {
    fn drop(&mut self) {
        SHOWN.with(|s| *s.borrow_mut() = "closed".into());
        COVER.with(|c| *c.borrow_mut() = (String::new(), false));
        egui_picture("cover", None);
        SEEN.with(|s| s.borrow_mut().drain().for_each(|p| egui_picture(&p, None)));
    }
}
