//! What opens from the bar: the control panel and the calendar, in place of the system's (manifest
//! `sealed.popouts`), and the popout of our own widget (`contributes.barWidgets`). The host makes
//! the card, places it, opens and closes it; we draw what is in it.
//!
//! What they show is `system::read(part)`, kept until the host says the part changed. What they do is
//! `system::act`, which the host takes only as the answer to the person's own click, drag, wheel or key.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::{Rc, Weak};

use stillwater_egui::egui::{self, vec2, RichText};
use stillwater_egui::{color, Picture};

use crate::exports::stillwater::plugin::bar_widget;
use crate::stillwater::plugin::draw::Canvas;
use crate::stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use crate::stillwater::plugin::surface::Surface;
use crate::stillwater::plugin::{host, storage, system, theme};
use crate::EguiSurface;

// ---- the system's state -------------------------------------------------------------------------

struct Item {
    id: String,
    fields: HashMap<String, String>,
}
impl Item {
    fn get(&self, k: &str) -> &str {
        self.fields.get(k).map_or("", String::as_str)
    }
    fn on(&self, k: &str) -> bool {
        self.get(k) == "true"
    }
    fn num(&self, k: &str) -> f32 {
        self.get(k).parse().unwrap_or(0.0)
    }
}

thread_local! {
    static PARTS: RefCell<HashMap<String, Rc<Vec<Item>>>> = RefCell::default();
    static OPEN: RefCell<Vec<Weak<EguiSurface>>> = RefCell::default();
    /// What the person just set, shown until the system says so too, or 1.5 s pass.
    static SET: RefCell<HashMap<&'static str, (f32, u64)>> = RefCell::default();
    // For the tests: what is up, where its controls are.
    static SHOWN: RefCell<String> = RefCell::new("closed".into());
    static SPOTS: RefCell<String> = RefCell::default();
}

/// A part of the system ("sound", "events", ...: docs/apps.md "System popouts"), as last read.
fn part(name: &str) -> Rc<Vec<Item>> {
    if let Some(p) = PARTS.with(|p| p.borrow().get(name).cloned()) {
        return p;
    }
    let p: Rc<Vec<Item>> = Rc::new(system::read(name).into_iter().map(|i| Item { id: i.id, fields: i.fields.into_iter().collect() }).collect());
    PARTS.with(|all| all.borrow_mut().insert(name.to_owned(), p.clone()));
    p
}

/// `plugin.setting-changed` with "system:<part>": read again when next drawn.
pub fn changed(key: &str) {
    let Some(name) = key.strip_prefix("system:") else { return };
    PARTS.with(|p| p.borrow_mut().remove(name));
    OPEN.with(|o| o.borrow().iter().filter_map(Weak::upgrade).for_each(|s| s.invalidate()));
}

fn shown(key: &'static str, real: f32) -> f32 {
    SET.with(|s| s.borrow().get(key).filter(|(v, until)| host::now_ms() < *until && (v - real).abs() > 0.5).map_or(real, |(v, _)| *v))
}
fn set(action: &'static str, value: f32) {
    SET.with(|s| s.borrow_mut().insert(action, (value, host::now_ms() + 1500)));
    system::act(action, "", f64::from(value));
}

pub fn report() -> String {
    format!("popout {}\nspots {}", SHOWN.with(|s| s.borrow().clone()), SPOTS.with(|s| s.borrow().clone()))
}
fn spot(name: &str, r: &egui::Response) {
    SPOTS.with(|s| s.borrow_mut().push_str(&format!("{name}={:.0},{:.0} ", r.rect.center().x, r.rect.center().y)));
}

// ---- drawing ------------------------------------------------------------------------------------

/// egui's own widgets in the person's colours, light or dark, on the popout's glass.
fn style(ctx: &egui::Context) {
    let p = theme::current_palette();
    let (ink, main, field) = (color(p.on_surface), color(p.primary), color(p.surface_variant));
    ctx.all_styles_mut(|s| {
        s.spacing.item_spacing = vec2(10.0, 10.0);
        s.spacing.button_padding = vec2(14.0, 8.0);
        s.spacing.slider_width = 220.0;
        let v = &mut s.visuals;
        v.dark_mode = theme::is_dark();
        v.override_text_color = Some(ink);
        v.weak_text_color = Some(color(p.on_surface_variant));
        v.panel_fill = egui::Color32::TRANSPARENT; // the card's glass shows
        v.extreme_bg_color = field;
        v.selection.bg_fill = main;
        v.selection.stroke.color = ink;
        v.slider_trailing_fill = true;
        for (w, k) in [(&mut v.widgets.inactive, 0.55), (&mut v.widgets.hovered, 0.8), (&mut v.widgets.active, 1.0)] {
            w.corner_radius = egui::CornerRadius::same(10);
            w.bg_fill = field.gamma_multiply(k);
            w.weak_bg_fill = field.gamma_multiply(k);
            w.fg_stroke.color = ink;
            w.bg_stroke = egui::Stroke::NONE;
        }
    });
}

/// A button that is one of the system's glyphs (Material Symbols names).
fn glyph_button(ui: &mut egui::Ui, name: &str, dim: bool) -> egui::Response {
    let (r, over) = ui.allocate_exact_size(vec2(34.0, 34.0), egui::Sense::click());
    let p = theme::current_palette();
    let h = ui.ctx().animate_bool_with_time(over.id, over.hovered(), 0.12);
    ui.painter().circle_filled(r.center(), 17.0, color(p.primary).gamma_multiply(0.14 * h));
    ui.painter().add(Picture::glyph(name, color(if dim { p.on_surface_variant } else { p.primary })).at(egui::Rect::from_center_size(r.center(), vec2(20.0, 20.0))));
    over
}

/// A level: its glyph, a slider, the percent. `mute`: what a click on the glyph turns off and on.
fn level(ui: &mut egui::Ui, action: &'static str, glyph: (&str, &str), real: f32, mute: Option<(&'static str, bool)>) {
    ui.horizontal(|ui| {
        let off = mute.is_some_and(|(m, on)| shown(m, if on { 1.0 } else { 0.0 }) > 0.5);
        let b = glyph_button(ui, if off { glyph.1 } else { glyph.0 }, off);
        spot(&format!("{action}/glyph"), &b);
        if let (true, Some((m, _))) = (b.clicked(), mute) {
            set(m, if off { 0.0 } else { 1.0 });
        }
        let was = shown(action, real);
        let mut v = was;
        let s = ui.add(egui::Slider::new(&mut v, 0.0..=100.0).step_by(1.0).show_value(false));
        spot(action, &s);
        if (v - was).abs() >= 1.0 {
            set(action, v);
        }
        ui.label(format!("{v:.0}"));
    });
}

fn control(ui: &mut egui::Ui) {
    ui.horizontal(|ui| {
        ui.label(RichText::new("Controls").size(20.0));
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            // Logging out and shutting down are the system's to ask about: we only open its menu.
            let b = glyph_button(ui, "power_settings_new", false);
            spot("power", &b);
            if b.clicked() {
                system::act("power-menu", "", 0.0);
            }
        });
    });
    let sound = part("sound");
    for (id, action, mute, glyphs) in [("output", "volume", "mute", ("volume_up", "volume_off")), ("input", "mic-volume", "mic-mute", ("mic", "mic_off"))] {
        if let Some(i) = sound.iter().find(|i| i.id == id) {
            level(ui, action, glyphs, i.num("volume"), Some((mute, i.on("muted"))));
        }
    }
    if let Some(i) = part("brightness").iter().find(|i| i.id == "screen") {
        level(ui, "brightness", ("brightness_high", ""), i.num("percent"), None);
    }
    // A machine without a battery, or offline: the line isn't there, or says so.
    let line = |ui: &mut egui::Ui, name: &str, value: String| {
        ui.horizontal(|ui| {
            ui.label(RichText::new(name).weak());
            ui.label(value);
        });
    };
    let net = part("network");
    let on = |id: &str| net.iter().find(|i| i.id == id && !i.get("name").is_empty()).map(|i| i.get("name").to_owned());
    line(ui, "Network", on("wired").or_else(|| on("wifi")).unwrap_or_else(|| "Not connected".into()));
    if let Some(b) = part("battery").iter().find(|b| b.on("present")) {
        line(ui, "Battery", format!("{:.0} %{}", b.num("percent"), if b.on("charging") { ", charging" } else { "" }));
    }
}

const MONTHS: [&str; 12] = ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"];
const DAYS: [&str; 7] = ["Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"];

/// Year, month, day, `n` days after 1 January 1970.
fn date_of(n: i64) -> (i64, usize, i64) {
    let z = n + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    (yoe + era * 400 + i64::from(m <= 2), m as usize, doy - (153 * mp + 2) / 5 + 1)
}

fn calendar(ui: &mut egui::Ui) {
    let (seconds, zone) = host::wall_clock();
    let today = (seconds + i64::from(zone)).div_euclid(86_400);
    let (y, m, d) = date_of(today);
    ui.label(RichText::new(DAYS[(today + 3).rem_euclid(7) as usize]).weak());
    ui.label(RichText::new(format!("{d} {} {y}", MONTHS[m - 1])).size(24.0));
    ui.separator();
    let now = format!("{y:04}-{m:02}-{d:02}");
    let events = part("events");
    // The days are YYYY-MM-DD: as text they are in order.
    let coming: Vec<&Item> = events.iter().filter(|e| e.get("last-day") >= now.as_str()).collect();
    if coming.is_empty() {
        ui.label(RichText::new("Nothing coming up").weak());
    }
    egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
        for e in coming {
            let when = match (e.get("first-day") <= now.as_str(), e.on("all-day")) {
                (true, true) => "Today".to_owned(),
                (true, false) => format!("{} to {}", e.get("from"), e.get("to")),
                (false, _) => e.get("first-day").to_owned(),
            };
            ui.label(e.get("title"));
            ui.label(RichText::new(when).weak().size(12.0));
        }
    });
}

/// Our own widget: nothing of the system's, so nothing to ask for. It keeps its number in the package's storage.
fn tally(ui: &mut egui::Ui, count: &mut i64) {
    ui.vertical_centered(|ui| {
        ui.label(RichText::new("Tally").weak());
        ui.label(RichText::new(count.to_string()).size(44.0));
    });
    ui.columns(2, |half| {
        for (ui, (name, by)) in half.iter_mut().zip([("Less", -1), ("More", 1)]) {
            let b = ui.add_sized([ui.available_width(), 36.0], egui::Button::new(name));
            spot(name, &b);
            if b.clicked() {
                *count += by;
                if let Err(why) = storage::set("tally", count.to_string().as_bytes()) {
                    host::log(crate::stillwater::plugin::types::Severity::Warn, &format!("tally not kept: {why}"));
                }
            }
        }
    });
}

// ---- the popout ---------------------------------------------------------------------------------

enum View {
    Control,
    Calendar,
    Tally(i64),
}

pub struct Popout {
    egui: Rc<EguiSurface>,
    view: RefCell<View>,
}

impl bar_widget::GuestPopout for Popout {
    /// `bar:control:<tab>` (the tab of the icon clicked: audio, wifi, battery, ...), `bar:calendar`, or a widget's id.
    fn new(widget_id: String, host: Surface) -> Self {
        let view = match widget_id.as_str() {
            "bar:calendar" => View::Calendar,
            "tally" => View::Tally(storage::get("tally").and_then(|b| String::from_utf8(b).ok()?.parse().ok()).unwrap_or(0)),
            _ => View::Control,
        };
        PARTS.with(|p| p.borrow_mut().clear()); // read for the last one: may be old
        SHOWN.with(|s| *s.borrow_mut() = widget_id.clone());
        let egui = Rc::new(EguiSurface::new(widget_id.split(':').take(2).last().unwrap_or(""), host));
        OPEN.with(|o| {
            o.borrow_mut().retain(|w| w.strong_count() > 0);
            o.borrow_mut().push(Rc::downgrade(&egui));
        });
        Popout { egui, view: RefCell::new(view) }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        style(&self.egui.context());
        self.egui.paint(c, |ui| {
            SPOTS.with(|s| s.borrow_mut().clear());
            egui::Frame::NONE.inner_margin(18.0).show(ui, |ui| match &mut *self.view.borrow_mut() {
                View::Control => control(ui),
                View::Calendar => calendar(ui),
                View::Tally(n) => tally(ui, n),
            });
        });
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        self.egui.pointer(&e)
    }
    fn key(&self, e: KeyEvent) -> bool {
        const ESCAPE: u32 = 0xff1b;
        // Escape not taken: the host closes the popout.
        self.egui.key(&e, false) || e.sym != ESCAPE
    }
    fn control(&self, _id: String, _v: ControlValue) {}
}

impl Drop for Popout {
    fn drop(&mut self) {
        SHOWN.with(|s| *s.borrow_mut() = "closed".into());
    }
}
