//! Tidebar: a whole bar drawn by the plugin with egui (docs/plugins.md "Bars that draw their content").
//!
//! The host says what is on the bar (`bar_layout::slots`) and how each piece is now (`looks`); Tidebar
//! decides where it goes (`place`), and draws and animates all of it: the band, the tide, the
//! workspaces' capsules, the focused app's title, the marks, the clock, the weather. Only the pictures
//! that belong to someone else, app and tray icons, and the system's glyphs come from the host
//! (`draw_slot`). The host still runs every click, menu and popout, at the rects given to `place`.
//!
//! It is confined (docs/plugins.md "Confined bars"): it sees apps and titles and has no way out.
//!
//! The tide rests: something happening (the pointer coming in, a press, another app in front) stirs it, and
//! once calm no frame is asked for.
//!
//! `state` (a command, for tests) reports the layout and the frames since the last time it was asked.

use std::cell::{Cell, RefCell};
use std::collections::HashMap;

wit_bindgen::generate!({
    path: "wit",
    world: "shell",
});
stillwater_egui::bridge!(crate::stillwater::plugin);

mod flight;
mod popouts;

use stillwater_egui::egui::{self, pos2, vec2, Color32, FontId, Rect, Stroke};
use stillwater_egui::{argb, color};

use exports::stillwater::plugin::{bar_style, bar_widget, desktop_widget, palette, plugin, wm_events};
use stillwater::plugin::bar_layout::{self, Axis, Flow, FrameKind, Look, Placement, Slot, SlotKind};
use stillwater::plugin::bar_model::BarState;
use stillwater::plugin::draw::{Blend, Canvas, Paint, Radii, Sampling, Vertex};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Rect as HostRect, Value};
use stillwater::plugin::{feeds, host, settings, theme, window_motion, wm};

const EDGE: f32 = 12.0; // off the screen's sides
const CELL: f32 = 42.0; // an app's side
const ICON: f32 = 28.0;
const GAP: f32 = 4.0; // between apps
const INSET: f32 = 3.0; // a capsule's rim around its apps
const APART: f32 = 12.0; // between capsules
const SMALL: f32 = 34.0; // a status icon, a shortcut
const GLYPH: f32 = 20.0;
const TITLE: f32 = 170.0; // a title's width at most
const LEAD: f32 = 17.0; // a workspace's number before its apps
const GAMES: u32 = 11; // the game workspace's number: a gamepad
const AGENT: u32 = 12; // the agent's: its icon

thread_local! {
    static REPORT: RefCell<String> = RefCell::new(String::from("no bar yet"));
    // Paints of the bar, their time together, the longest (ms), and of its frames (launcher, popout, card).
    static FRAMES: Cell<(u32, u64, u64, u32)> = Cell::new((0, 0, 0, 0));
    /// How high the waves go (the setting "water"); below 0: just chosen, the next frame stirs the water to show it.
    static LIVELY: Cell<f32> = Cell::new(liveliness());
    // The tide's energy, for the report.
    static STIR: Cell<f32> = Cell::new(0.0);
    // The last paint left something on its way: another must follow.
    static MOVING: Cell<bool> = Cell::new(false);
}

fn host_rect(r: Rect) -> HostRect {
    HostRect { x: r.min.x, y: r.min.y, w: r.width(), h: r.height() }
}
fn boxed(x: f32, y: f32, w: f32, h: f32) -> Rect {
    Rect::from_min_size(pos2(x, y), vec2(w, h))
}
fn round(k: f32) -> Radii {
    Radii { tl: k, tr: k, br: k, bl: k }
}
/// `c` (0xAARRGGBB) this opaque.
fn faded(c: u32, a: f32) -> Color32 {
    color((((a.clamp(0.0, 1.0) * 255.0) as u32) << 24) | (c & 0x00ff_ffff))
}
fn title_font() -> FontId {
    FontId::proportional(14.0)
}
fn clock_font() -> FontId {
    FontId::proportional(16.0)
}
fn date_font() -> FontId {
    FontId::proportional(11.5)
}

/// Text on one line, cut with an ellipsis at `width`.
fn one_line(ctx: &egui::Context, text: &str, font: FontId, width: f32, ink: Color32) -> std::sync::Arc<egui::Galley> {
    let mut job = egui::text::LayoutJob::simple_singleline(text.replace(['\n', '\r', '\t'], " "), font, ink);
    job.wrap = egui::text::TextWrapping { max_width: width, max_rows: 1, break_anywhere: true, overflow_character: Some('…') };
    ctx.fonts_mut(|f| f.layout_job(job))
}

/// One line of text, `align`ed at `x`, its capitals centred on `y` (as the system's own labels are).
fn say(on: &egui::Painter, text: &str, x: f32, y: f32, align: egui::Align, font: FontId, width: f32, ink: Color32) {
    if text.is_empty() || width < 4.0 {
        return;
    }
    let size = font.size;
    let g = one_line(on.ctx(), text, font, width, ink);
    let Some(first) = g.rows.first() else { return };
    let base = first.pos.y + first.row.glyphs.first().map_or(size, |c| c.pos.y);
    let left = x - g.size().x * match align {
        egui::Align::Min => 0.0,
        egui::Align::Center => 0.5,
        egui::Align::Max => 1.0,
    };
    on.galley(pos2(left, y + size * 0.357 - base), g, ink);
}

// ---- the tide ----------------------------------------------------------------------------------

/// The setting "water": how high its waves go (the page in settings/ shows the same).
fn liveliness() -> f32 {
    match settings::get("water") {
        Some(Value::Choice(s) | Value::Text(s)) if s == "calm" => 0.35,
        Some(Value::Choice(s) | Value::Text(s)) if s == "lively" => 1.7,
        _ => 1.0,
    }
}

struct Tide {
    phase: f32,
    energy: f32,
    /// Where it swells: under the pointer, and under the app in front.
    pointer: Option<f32>,
    lift: (f32, f32), // x, how much
    front: Option<(f32, f32)>,
}

impl Tide {
    fn stir(&mut self, by: f32) {
        self.energy = (self.energy + by).min(1.0);
    }
    /// Moves on by `dt`; true while it still moves.
    fn step(&mut self, dt: f32) -> bool {
        self.phase += dt * (0.8 + 2.4 * self.energy);
        self.energy *= (-dt * 1.1).exp();
        if self.energy < 0.015 {
            self.energy = 0.0;
        }
        let to = if self.pointer.is_some() { 1.0 } else { 0.0 };
        let k = 1.0 - (-dt * 10.0).exp();
        if let Some(x) = self.pointer {
            self.lift.0 = if self.lift.1 < 0.05 { x } else { self.lift.0 + (x - self.lift.0) * k };
        }
        self.lift.1 += (to - self.lift.1) * k;
        let arrived = (self.lift.1 - to).abs() < 0.01 && self.pointer.is_none_or(|x| (x - self.lift.0).abs() < 0.5);
        if arrived {
            self.lift.1 = to;
        }
        self.energy > 0.0 || !arrived
    }
    /// The surface's height over its rest line at `x`, up positive.
    fn at(&self, x: f32, layer: f32) -> f32 {
        let amp = LIVELY.with(Cell::get).abs() * (1.4 + 5.0 * self.energy);
        let p = self.phase + layer * 2.1;
        let swell = |c: f32, wide: f32, k: f32| k * (-((x - c) / wide).powi(2)).exp();
        amp * ((x * 0.017 + p).sin() * 0.6 + (x * 0.031 - p * 1.3 + layer).sin() * 0.4)
            + swell(self.lift.0, 70.0, 7.0 * self.lift.1)
            + self.front.map_or(0.0, |(c, w)| swell(c, w.max(40.0) * 0.8, 4.0))
    }
}

/// Water between a surface line and `bottom`, thinning downwards.
fn water(left: f32, right: f32, bottom: f32, surface: impl Fn(f32) -> f32, crest: Color32, deep: Color32) -> (egui::Mesh, Vec<egui::Pos2>) {
    let n = (((right - left) / 14.0).ceil() as u32).clamp(8, 400);
    let (mut m, mut line) = (egui::Mesh::default(), Vec::with_capacity(n as usize + 1));
    for i in 0..=n {
        let x = left + (right - left) * i as f32 / n as f32;
        let y = surface(x).min(bottom);
        line.push(pos2(x, y));
        m.colored_vertex(pos2(x, y), crest);
        m.colored_vertex(pos2(x, bottom), deep);
        if i > 0 {
            let b = i * 2;
            m.add_triangle(b - 2, b - 1, b);
            m.add_triangle(b - 1, b + 1, b);
        }
    }
    (m, line)
}

// ---- the bar -----------------------------------------------------------------------------------

/// One slot: what it is, how it is, and where it rests (content coordinates: the scroll not taken off).
struct Item {
    slot: Slot,
    look: Option<Look>,
    rect: Rect,
    /// How much of the title shows (0: none).
    title: f32,
    scrolls: bool,
}

/// What of a slot moves, on its way to where it should be.
#[derive(Clone, Copy)]
struct Moving {
    x: f32,
    w: f32,
    hover: f32,
    press: f32,
    front: f32,
    open: f32,
    here: f32,
}

/// Round a workspace's apps, its number at the start when it has one; also round the idle pins and the
/// minimized windows.
struct Capsule {
    from: f32,
    to: f32,
    active: bool,
    number: u32,
    /// The number's room.
    lead: f32,
}

#[derive(Default)]
struct Plan {
    items: Vec<Item>,
    /// The apps' run on the bar, and whether they scroll in it.
    area: Option<Rect>,
    scroll: bool,
    capsules: Vec<Capsule>,
    status: Option<Rect>,
    weather: Option<(Rect, String, String)>,
}

struct Ripple {
    x: f32,
    at: f64,
}

struct Bar {
    egui: std::rc::Rc<EguiSurface>,
    plan: RefCell<Plan>,
    tide: RefCell<Tide>,
    moving: RefCell<HashMap<u32, Moving>>,
    capsules: RefCell<HashMap<usize, (f32, f32)>>,
    ripple: RefCell<Option<Ripple>>,
    /// The battery is low and not plugged in.
    low: Cell<bool>,
    last: Cell<f64>,
    /// egui has its fonts (after its first pass): text can be measured.
    fonts: Cell<bool>,
    /// The flight now drawn has stirred the tide already.
    splashed: Cell<bool>,
}

impl Bar {
    fn width_of(&self, text: &str, font: FontId, most: f32) -> f32 {
        if text.is_empty() || most <= 0.0 {
            return 0.0;
        }
        if !self.fonts.get() {
            return (text.chars().count() as f32 * font.size * 0.55).min(most);
        }
        let ctx = self.egui.context();
        one_line(&ctx, text, font, most, Color32::WHITE).size().x.ceil().min(most)
    }

    /// Where every slot goes, told to the host at once (its clicks and popouts go by it); what is drawn
    /// follows in its own time.
    fn relayout(&self) {
        let host = self.egui.surface();
        let e = host.extent();
        let (w, h) = (e.w, e.h);
        if w <= 0.0 || h <= 0.0 {
            return;
        }
        let mut looks: HashMap<u32, Look> = bar_layout::looks(host).into_iter().map(|l| (l.handle, l)).collect();
        let mut plan = Plan::default();
        let (mut apps, mut rest): (Vec<Slot>, Vec<Slot>) = (Vec::new(), Vec::new());
        for s in bar_layout::slots(host) {
            if s.kind == SlotKind::App { apps.push(s) } else { rest.push(s) }
        }
        let cy = |side: f32| ((h - side) / 2.0).round();

        // Left: the start button, the weather when a feed has it.
        let mut left = EDGE;
        for s in rest.iter().filter(|s| s.kind == SlotKind::Start) {
            plan.items.push(Item { slot: s.clone(), look: looks.remove(&s.handle), rect: boxed(left, cy(CELL), CELL, CELL), title: 0.0, scrolls: false });
            left += CELL + APART;
        }
        if let Some((cond, temp)) = weather() {
            let tw = self.width_of(&temp, title_font(), 60.0);
            let r = boxed(left, cy(SMALL), 34.0 + tw + 10.0, SMALL);
            left = r.max.x + APART;
            plan.weather = Some((r, cond, temp));
        }
        // Right, from the edge: the bell, the clock, shortcuts, status.
        let mut right = w - EDGE;
        for kind in [SlotKind::Notifications, SlotKind::Clock, SlotKind::Shortcut, SlotKind::Status] {
            let from = right;
            for s in rest.iter().rev().filter(|s| s.kind == kind) {
                let look = looks.remove(&s.handle);
                let label = look.as_ref().map_or("", |l| l.label.as_str());
                let sw = match kind {
                    SlotKind::Clock => self.width_of(label, clock_font(), 220.0).max(self.width_of(&popouts::day_and_date(), date_font(), 220.0)) + 24.0,
                    _ if look.as_ref().is_some_and(|l| l.icon.is_empty() && !l.label.is_empty()) => self.width_of(label, title_font(), 60.0) + 16.0,
                    _ => SMALL,
                };
                right -= sw;
                let sh = if kind == SlotKind::Clock { CELL } else { SMALL }; // two lines
                plan.items.push(Item { slot: s.clone(), look, rect: boxed(right, cy(sh), sw, sh), title: 0.0, scrolls: false });
            }
            if right < from {
                if kind == SlotKind::Status {
                    plan.status = Some(boxed(right - 4.0, cy(SMALL), from - right + 8.0, SMALL));
                    right -= 4.0;
                }
                right -= 6.0;
            }
        }
        // Between: the apps in the bar's middle when there is room, in the order given: the pins with nothing
        // open, a capsule for each workspace, the minimized. The title of the one in front gives way first,
        // then they scroll.
        let area = boxed(left, 0.0, (right - APART - left).max(0.0), h);
        let spaces = bar_layout::workspaces(host);
        let space = |s: &Slot| if s.running && !s.minimized { spaces.iter().position(|w| w.group == s.group) } else { None };
        let mut runs: Vec<(Option<usize>, Vec<Slot>)> = Vec::new();
        for s in apps {
            let at = space(&s);
            match runs.last_mut() {
                Some((was, v)) if *was == at && v.last().is_some_and(|l| (l.group, l.running, l.minimized) == (s.group, s.running, s.minimized)) => v.push(s),
                _ => runs.push((at, vec![s])),
            }
        }
        // A numbered workspace on screen with nothing on it: its number alone.
        for (n, _) in spaces.iter().enumerate().filter(|(_, w)| w.number > 0) {
            if !runs.iter().any(|r| r.0 == Some(n)) {
                let at = runs.iter().position(|r| r.0.is_some_and(|m| m > n)).or_else(|| runs.iter().rposition(|r| r.0.is_some()).map(|i| i + 1));
                let at = at.unwrap_or_else(|| runs.iter().position(|r| r.1.iter().any(|s| s.running)).unwrap_or(runs.len()));
                runs.insert(at, (Some(n), Vec::new()));
            }
        }
        let number = |at: Option<usize>| at.map_or(0, |n| spaces[n].number);
        let lead = |at: Option<usize>, empty: bool| match number(at) {
            0 => 0.0,
            _ if empty => CELL,
            n if n >= 10 => LEAD + 6.0,
            _ => LEAD,
        };
        let bare: f32 = runs
            .iter()
            .map(|(at, v)| lead(*at, v.is_empty()) + v.len() as f32 * CELL + v.len().saturating_sub(1) as f32 * GAP + INSET * 2.0)
            .sum::<f32>()
            + runs.len().saturating_sub(1) as f32 * APART;
        let room = (area.width() - bare - 14.0).clamp(0.0, TITLE);
        let title_of = |s: &Slot| if s.focused && room > 36.0 { self.width_of(&s.title, title_font(), room) } else { 0.0 };
        let total = bare + runs.iter().flat_map(|r| &r.1).map(|s| title_of(s)).map(|t| if t > 0.0 { t + 14.0 } else { 0.0 }).sum::<f32>();
        plan.scroll = total > area.width() + 0.5;
        let mut x = if plan.scroll { area.min.x } else { ((w - total) / 2.0).clamp(area.min.x, area.max.x - total) }.round();
        for (at, slots) in runs {
            x += INSET;
            let (from, lead) = (x, lead(at, slots.is_empty()));
            x += lead;
            for (k, s) in slots.into_iter().enumerate() {
                if k > 0 {
                    x += GAP;
                }
                let title = title_of(&s);
                let sw = CELL + if title > 0.0 { title + 14.0 } else { 0.0 };
                plan.items.push(Item { look: looks.remove(&s.handle), rect: boxed(x, cy(CELL), sw, CELL), title, scrolls: plan.scroll, slot: s });
                x += sw;
            }
            plan.capsules.push(Capsule { from, to: x, active: at.is_some_and(|n| spaces[n].active), number: number(at), lead });
            x += INSET + APART;
        }
        plan.area = Some(area);
        let placed: Vec<Placement> = plan
            .items
            .iter()
            .map(|i| Placement { handle: i.slot.handle, rect: host_rect(i.rect), icon_size: if i.slot.kind == SlotKind::App { ICON } else { GLYPH }, opacity: 1.0, scrolls: i.scrolls })
            .collect();
        bar_layout::place(host, Flow { axis: Axis::Horizontal, scroll: plan.scroll, scroll_area: host_rect(area) }, &placed);
        self.report(&plan, w, h);
        *self.plan.borrow_mut() = plan;
    }

    fn report(&self, plan: &Plan, w: f32, h: f32) {
        let host = self.egui.surface();
        let caps: Vec<String> = plan.capsules.iter().map(|c| format!("{:.0}-{:.0}#{}{}", c.from, c.to, c.number, if c.active { "*" } else { "" })).collect();
        let mut s = format!("{w:.0}x{h:.0} draws={} scrolls={} offset={:.0} capsules={}", bar_layout::draws_content(host), plan.scroll, bar_layout::scroll_offset(host), caps.join(","));
        if let Some((_, cond, temp)) = &plan.weather {
            s += &format!(" weather={cond},{temp}");
        }
        for i in &plan.items {
            let (r, l) = (i.rect, i.look.as_ref());
            let flag = |on: bool, c: &str| if on { c.to_owned() } else { String::new() };
            s += &format!(
                "\n{:?}#{} {:.0},{:.0},{:.0},{:.0} {}{}{}{}{}{}",
                i.slot.kind, i.slot.handle, r.min.x, r.min.y, r.width(), r.height(),
                flag(i.slot.running, "r"), flag(i.slot.focused, "f"), flag(i.slot.minimized, "m"),
                flag(l.is_some_and(|l| l.hovered), "h"), flag(l.is_some_and(|l| l.open), "o"),
                match l {
                    Some(l) => format!(" icon={} label={:?} app={} title={:?}", l.icon, l.label, i.slot.app_id, i.slot.title),
                    None => " no look".into(),
                }
            );
        }
        REPORT.with(|r| *r.borrow_mut() = s);
    }

    /// The bar itself, by egui. Returns the host's pictures to put on top.
    fn build(&self, ui: &mut egui::Ui, content: bool) -> Vec<Picture> {
        let p = theme::current_palette();
        let ctx = ui.ctx().clone();
        let full = ctx.content_rect();
        let (w, h) = (full.width(), full.height());
        let paint = ui.painter().with_clip_rect(full);
        let now = ui.input(|i| i.time);
        let dt = (now - self.last.replace(now)) as f32;
        let dt = if dt > 0.5 || dt <= 0.0 { 1.0 / 60.0 } else { dt.min(0.1) }; // (the first after a rest: a frame's)
        let plan = self.plan.borrow();
        let mut more = false;

        // The band and the tide. A battery running low turns the water its colour.
        paint.rect_filled(full, 0.0, faded(p.surface, 0.86));
        let sea = if self.low.get() { p.error } else { p.primary };
        let mut tide = self.tide.borrow_mut();
        if LIVELY.with(Cell::get) < 0.0 {
            LIVELY.with(|l| l.set(-l.get()));
            tide.stir(0.6);
        }
        let scroll = if plan.scroll { bar_layout::scroll_offset(self.egui.surface()) } else { 0.0 };
        tide.front = plan
            .items
            .iter()
            .filter(|i| i.slot.focused)
            .map(|i| (i.rect.center().x - if i.scrolls { scroll } else { 0.0 }, i.rect.width()))
            .find(|(x, _)| plan.area.is_some_and(|a| a.x_range().contains(*x)));
        more |= tide.step(dt);
        STIR.with(|s| s.set(tide.energy));
        let wet = plan.weather.as_ref().is_some_and(|(_, c, _)| c.contains("rain") || c.contains("storm") || c.contains("thunder") || c.contains("drizzle"));
        let rest = h * if wet { 0.48 } else { 0.6 };
        let (back, _) = water(0.0, w, h, |x| rest - 4.0 - tide.at(x, 1.0), faded(sea, 0.13), faded(sea, 0.04));
        let (front, crest) = water(0.0, w, h, |x| rest + 3.0 - tide.at(x, 0.0), faded(sea, 0.26), faded(sea, 0.10));
        paint.add(back);
        paint.add(front);
        paint.line(crest, Stroke::new(1.5, faded(sea, 0.55)));
        paint.rect_filled(boxed(0.0, 0.0, w, 1.0), 0.0, faded(p.on_surface, 0.10));
        // A press: a ring on the water.
        if let Some(r) = self.ripple.borrow().as_ref() {
            let t = (now - r.at) as f32 / 0.6;
            if t < 1.0 {
                more = true;
                let k = 1.0 - (1.0 - t).powi(3);
                paint.circle_stroke(pos2(r.x, h * 0.55), 14.0 + 60.0 * k, Stroke::new(2.0, faded(sea, 0.45 * (1.0 - t))));
            }
        }
        drop(tide);
        if !content {
            if more {
                ctx.request_repaint();
            }
            return Vec::new();
        }

        // Where each piece is on its way to.
        let mut moving = self.moving.borrow_mut();
        moving.retain(|h, _| plan.items.iter().any(|i| i.slot.handle == *h));
        let ease = |v: &mut f32, to: f32, speed: f32, near: f32| {
            *v += (to - *v) * (1.0 - (-dt * speed).exp());
            let there = (*v - to).abs() < near;
            if there {
                *v = to;
            }
            !there
        };
        let on = |b: bool| if b { 1.0 } else { 0.0 };
        let is = |i: &Item, f: fn(&Look) -> bool| on(i.look.as_ref().is_some_and(f));
        for i in &plan.items {
            // A new one starts where it will be, small.
            let m = moving.entry(i.slot.handle).or_insert(Moving { x: i.rect.min.x, w: i.rect.width(), hover: 0.0, press: 0.0, front: 0.0, open: 0.0, here: 0.0 });
            more |= ease(&mut m.x, i.rect.min.x, 16.0, 0.2);
            more |= ease(&mut m.w, i.rect.width(), 16.0, 0.2);
            more |= ease(&mut m.hover, is(i, |l| l.hovered), 18.0, 0.01);
            more |= ease(&mut m.press, is(i, |l| l.pressed), 30.0, 0.01);
            more |= ease(&mut m.front, on(i.slot.focused), 14.0, 0.01);
            more |= ease(&mut m.open, is(i, |l| l.open), 14.0, 0.01);
            more |= ease(&mut m.here, 1.0, 12.0, 0.01);
        }

        let mut pictures = Vec::new();
        let ink = color(p.on_surface);
        let clip = plan.area.filter(|_| plan.scroll).unwrap_or(full);
        let apps = paint.with_clip_rect(clip);
        // Past an end of a scrolling run there are more: they fade out towards it, and a chevron says so.
        let end = plan.items.iter().filter(|i| i.scrolls).map(|i| i.rect.max.x + INSET).fold(0.0, f32::max) - scroll;
        let (before, after) = (plan.scroll && scroll > 0.5, end > clip.max.x + 0.5);
        let near = |x: f32| {
            let a = if before { ((x - clip.min.x) / 44.0).clamp(0.0, 1.0) } else { 1.0 };
            let b = if after { ((clip.max.x - x) / 44.0).clamp(0.0, 1.0) } else { 1.0 };
            a.min(b)
        };
        for (there, x, d) in [(before, clip.min.x + 3.0, 1.0), (after, clip.max.x - 3.0, -1.0)] {
            if there {
                let y = h / 2.0;
                paint.line(vec![pos2(x + 5.0 * d, y - 6.0), pos2(x, y), pos2(x + 5.0 * d, y + 6.0)], Stroke::new(2.0, faded(p.primary, 0.9)));
            }
        }

        // A capsule under each workspace's apps, the one on screen brighter.
        {
            let mut caps = self.capsules.borrow_mut();
            caps.retain(|n, _| *n < plan.capsules.len());
            for (n, cap) in plan.capsules.iter().enumerate() {
                let c = caps.entry(n).or_insert((cap.from, cap.to));
                more |= ease(&mut c.0, cap.from, 16.0, 0.2);
                more |= ease(&mut c.1, cap.to, 16.0, 0.2);
                let top = ((h - CELL) / 2.0).round();
                let r = Rect::from_min_max(pos2(c.0 - INSET - scroll, top - INSET), pos2(c.1 + INSET - scroll, top + CELL + INSET));
                let seen = near(r.center().x).max(0.4);
                apps.rect_filled(r, 17.0, faded(p.surface_variant, seen * if cap.active { 0.72 } else { 0.38 }));
                if cap.active {
                    apps.rect_stroke(r, 17.0, Stroke::new(1.0, faded(p.primary, 0.35)), egui::StrokeKind::Inside);
                }
                if cap.number > 0 {
                    let at = pos2(c.0 - scroll + cap.lead / 2.0 + if cap.to - cap.from > cap.lead { 1.5 } else { 0.0 }, r.center().y);
                    let ink = faded(if cap.active { p.primary } else { p.on_surface_variant }, near(at.x));
                    if cap.number >= GAMES {
                        let side = if cap.lead < CELL { 14.0 } else { GLYPH };
                        apps.add(stillwater_egui::Picture::glyph(if cap.number == AGENT { "smart_toy" } else { "sports_esports" }, ink).at(Rect::from_center_size(at, vec2(side, side))));
                    } else {
                        say(&apps, &cap.number.to_string(), at.x, at.y, egui::Align::Center, FontId::proportional(13.0), 40.0, ink);
                    }
                }
            }
        }
        if let Some(r) = plan.status {
            paint.rect_filled(r, SMALL / 2.0, faded(p.surface_variant, 0.45));
        }
        if let Some((r, cond, temp)) = &plan.weather {
            paint.rect_filled(*r, SMALL / 2.0, faded(p.surface_variant, 0.45));
            sky(&paint, pos2(r.min.x + 19.0, r.center().y), cond, &p);
            say(&paint, temp, r.min.x + 34.0, r.center().y, egui::Align::Min, title_font(), 200.0, ink);
        }

        for i in &plan.items {
            let m = moving[&i.slot.handle];
            let r = Rect::from_min_size(pos2(m.x - if i.scrolls { scroll } else { 0.0 }, i.rect.min.y), vec2(m.w, i.rect.height()));
            let squeeze = 1.0 - 0.12 * m.press;
            match i.slot.kind {
                SlotKind::App => {
                    let lit = 0.10 * m.hover;
                    if m.front > 0.0 || lit > 0.0 {
                        apps.rect_filled(r, 14.0, faded(p.primary, 0.24 * m.front + lit));
                    }
                    let c = pos2(r.min.x + CELL / 2.0, r.center().y - 1.0 - 2.5 * m.hover);
                    let side = ICON * (1.0 + 0.16 * m.hover) * squeeze * (0.4 + 0.6 * m.here) * if i.slot.minimized { 0.86 } else { 1.0 };
                    let seen = if i.scrolls { near(c.x) } else { 1.0 };
                    let home = !i.slot.running && !i.slot.pinned && !i.slot.minimized; // the desktop's tile
                    let dim = seen * if !home && (i.slot.minimized || !i.slot.running) { 0.6 + 0.3 * m.hover } else { 1.0 };
                    pictures.push(Picture { handle: i.slot.handle, rect: Rect::from_center_size(c, vec2(side, side)), tint: None, opacity: dim * m.here, apps: true });
                    if i.slot.running {
                        let mw = 5.0 + 13.0 * m.front;
                        let mark = if i.slot.minimized { faded(p.on_surface_variant, 0.5 * seen) } else { faded(if m.front > 0.5 { p.primary } else { p.on_surface_variant }, seen) };
                        apps.rect_filled(Rect::from_center_size(pos2(c.x, r.max.y - 3.5), vec2(mw, 3.0)), 1.5, mark);
                    }
                    if i.title > 0.0 && m.front > 0.05 {
                        // As much as the pill has room for on its way out.
                        let inside = apps.with_clip_rect(clip.intersect(Rect::from_min_max(r.min, pos2(r.max.x - 6.0, r.max.y))));
                        let at = pos2(r.min.x + CELL, r.center().y);
                        say(&inside, &i.slot.title, at.x, at.y, egui::Align::Min, title_font(), i.title, ink.gamma_multiply(m.front));
                    }
                }
                SlotKind::Start => {
                    // A drop of the sea, its own little waves inside.
                    let c = r.center();
                    let rad = (r.height() / 2.0 - 3.0) * (1.0 + 0.06 * m.hover) * squeeze;
                    paint.circle_filled(c, rad, faded(p.primary, 0.85 + 0.15 * m.open));
                    for (k, a) in [(-6.0f32, 0.95f32), (0.0, 0.75), (6.0, 0.55)] {
                        let half = (rad * rad - k * k).max(0.0).sqrt() * 0.62;
                        let turn = m.hover * 1.6 + m.open * 3.1;
                        let line: Vec<egui::Pos2> = (0..=16)
                            .map(|n| {
                                let u = n as f32 / 8.0 - 1.0;
                                pos2(c.x + u * half, c.y + k + (u * 4.2 + turn + k * 0.1).sin() * 2.0)
                            })
                            .collect();
                        paint.line(line, Stroke::new(2.0, faded(p.on_primary, a)));
                    }
                }
                kind => {
                    let at = r.shrink2(vec2(1.0, 0.0));
                    if m.open > 0.0 || m.hover > 0.0 {
                        paint.rect_filled(at, if kind == SlotKind::Clock { 14.0 } else { SMALL / 2.0 }, faded(p.primary, 0.12 * m.hover + 0.26 * m.open));
                    }
                    let Some(l) = &i.look else { continue };
                    let tint = l.color.map_or(p.on_surface, |c| c);
                    if kind == SlotKind::Clock {
                        // A settings timer is running: its icon in the slot's corner.
                        if let Some((icon, n)) = popouts::timer_icon() {
                            let at = pos2(r.max.x - 9.0, r.min.y + 9.0);
                            popouts::glyph_at(&paint, &icon, at, 13.0, color(p.primary));
                            if n > 1 {
                                // More than one: a small count on the icon's lower right.
                                let c = at + vec2(6.0, 5.0);
                                paint.circle_filled(c, 5.5, color(p.primary));
                                say(&paint, &n.min(9).to_string(), c.x, c.y, egui::Align::Center, egui::FontId::proportional(8.0), 20.0, color(p.on_primary));
                            }
                        }
                        say(&paint, &l.label, r.center().x, r.center().y - 8.0, egui::Align::Center, clock_font(), 300.0, ink);
                        say(&paint, &popouts::day_and_date(), r.center().x, r.center().y + 10.0, egui::Align::Center, date_font(), 300.0, color(p.on_surface_variant));
                    } else if l.icon.is_empty() && !l.label.is_empty() {
                        say(&paint, &l.label, r.center().x, r.center().y, egui::Align::Center, title_font(), 300.0, ink);
                    } else {
                        let side = GLYPH * (1.0 + 0.10 * m.hover) * squeeze;
                        pictures.push(Picture { handle: i.slot.handle, rect: Rect::from_center_size(r.center(), vec2(side, side)), tint: Some(tint), opacity: m.here, apps: false });
                    }
                }
            }
        }
        MOVING.with(|m| m.set(more));
        if more {
            ctx.request_repaint();
        }
        pictures
    }

}

/// Something of the host's to draw over egui's picture.
struct Picture {
    handle: u32,
    rect: Rect,
    tint: Option<u32>,
    opacity: f32,
    /// Clipped to the apps' run.
    apps: bool,
}

/// The weather from whichever feed was published last: its condition and temperature.
fn weather() -> Option<(String, String)> {
    let f = feeds::read().into_iter().filter(|f| f.kind == "weather").max_by_key(|f| f.published)?;
    let get = |k: &str| f.data.iter().find(|(n, _)| n == k).map(|(_, v)| v.clone());
    let t: f32 = get("temperature")?.parse().ok()?;
    let mut cond = get("condition")?;
    if get("night").as_deref() == Some("true") {
        cond += " night";
    }
    Some((cond, format!("{t:.0}°")))
}

/// A small sky: a sun or a moon, a cloud, rain or snow.
fn sky(on: &egui::Painter, c: egui::Pos2, cond: &str, p: &theme::Palette) {
    let bare = cond.contains("clear") || cond.contains("sun");
    let sun = if bare { c } else { pos2(c.x + 4.0, c.y - 4.0) };
    if bare || cond.contains("partly") {
        on.circle_filled(sun, 5.0, color(p.accent));
        if cond.contains("night") {
            on.circle_filled(pos2(sun.x + 3.0, sun.y - 1.5), 4.2, color(p.surface_variant));
        } else {
            for k in 0..8 {
                let d = egui::Vec2::angled(k as f32 * std::f32::consts::TAU / 8.0);
                on.line_segment([sun + d * 6.8, sun + d * 8.6], Stroke::new(1.4, color(p.accent)));
            }
        }
    }
    if bare {
        return;
    }
    let cloud = color(p.on_surface_variant);
    on.circle_filled(pos2(c.x - 3.5, c.y + 1.5), 3.8, cloud);
    on.circle_filled(pos2(c.x + 1.5, c.y - 0.5), 4.8, cloud);
    on.rect_filled(boxed(c.x - 7.0, c.y + 1.0, 14.0, 4.5), 2.2, cloud);
    if cond.contains("rain") || cond.contains("drizzle") || cond.contains("storm") || cond.contains("thunder") || cond.contains("snow") {
        for k in [-4.0, 0.0, 4.0] {
            on.line_segment([pos2(c.x + k, c.y + 7.0), pos2(c.x + k - 1.0, c.y + 10.0)], Stroke::new(1.5, color(p.primary)));
        }
    }
}

/// The launcher's backdrop and the outlines of popouts and cards: the bar's glass, with its water
/// lapping at the launcher's foot.
fn frame(c: &Canvas, kind: FrameKind) {
    let p = theme::current_palette();
    let e = c.extent();
    let all = HostRect { x: 0.0, y: 0.0, w: e.w, h: e.h };
    let k = theme::current_metrics().window_radius; // the box the host cuts it to
    c.rect(all, round(k), Paint { color: argb(faded(p.surface, 0.95)), stroke_width: 0.0 });
    if kind == FrameKind::Launcher {
        c.save();
        c.clip(all, round(k));
        let calm = Tide { phase: 0.7, energy: 0.5, pointer: None, lift: (0.0, 0.0), front: None };
        for (layer, lift, a) in [(1.0, 64.0, 0.10), (0.0, 48.0, 0.16)] {
            let (m, _) = water(0.0, e.w, e.h, |x| e.h - lift - 2.0 * calm.at(x * 0.7, layer), faded(p.primary, a), faded(p.primary, a * 0.3));
            mesh(c, &m);
        }
        c.restore();
    }
    let line = HostRect { x: 0.75, y: 0.75, w: e.w - 1.5, h: e.h - 1.5 };
    c.rect(line, round(k - 0.75), Paint { color: argb(faded(p.primary, 0.40)), stroke_width: 1.5 });
}

fn mesh(c: &Canvas, m: &egui::Mesh) {
    let vs: Vec<Vertex> = m.vertices.iter().map(|v| Vertex { x: v.pos.x, y: v.pos.y, u: 0.0, v: 0.0, color: argb(v.color) }).collect();
    let is: Vec<u16> = m.indices.iter().map(|i| *i as u16).collect();
    c.draw_mesh(None, &vs, &is, 1.0, Blend::Normal, Sampling::Linear);
}

struct Guest;

impl bar_style::Guest for Guest {
    type Bar = Bar;
}
impl bar_style::GuestBar for Bar {
    fn new(style_id: String, host: Surface, _stash: Option<Vec<u8>>) -> Self {
        let egui = std::rc::Rc::new(EguiSurface::new(&style_id, host));
        popouts::watch(&egui); // repainted when the running timers change
        Bar {
            egui,
            plan: RefCell::default(),
            tide: RefCell::new(Tide { phase: 0.0, energy: 1.0, pointer: None, lift: (0.0, 0.0), front: None }),
            moving: RefCell::default(),
            capsules: RefCell::default(),
            ripple: RefCell::new(None),
            low: Cell::new(false),
            last: Cell::new(0.0),
            fonts: Cell::new(false),
            splashed: Cell::new(false),
        }
    }
    fn update(&self, st: BarState) {
        // Its glyph's step of seven and whether it is plugged in (docs/plugins.md "Sealed bars").
        let battery = st.status.iter().find(|s| s.key == "battery").and_then(|s| s.label.clone()).unwrap_or_default();
        let says = |what: &str| battery.split(' ').any(|w| w == what);
        self.low.set((says("level=0") || says("level=1")) && says("plugged=0"));
        let look = |f: fn(&Item) -> bool| -> Option<(u32, f32)> { self.plan.borrow().items.iter().find(|i| f(i)).map(|i| (i.slot.handle, i.rect.center().x)) };
        let front = |i: &Item| i.slot.focused;
        let down = |i: &Item| i.look.as_ref().is_some_and(|l| l.pressed);
        let (was_front, was_down) = (look(front), look(down));
        self.relayout();
        let (is_front, is_down) = (look(front), look(down));
        if is_front.map(|f| f.0) != was_front.map(|f| f.0) {
            self.tide.borrow_mut().stir(0.45);
        }
        if let (Some((_, x)), None) = (is_down, was_down) {
            self.tide.borrow_mut().stir(0.35);
            *self.ripple.borrow_mut() = Some(Ripple { x, at: host::now_ms() as f64 / 1000.0 });
        }
        self.egui.invalidate();
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        if let Some(f) = window_motion::flying(self.egui.surface()) {
            flight::paint(self.egui.surface(), c, &f);
            // The water it lands in, or leaves, is stirred.
            if f.minimizing && f.progress > 0.7 || !f.minimizing && f.progress < 0.2 {
                let mut t = self.tide.borrow_mut();
                if !self.splashed.replace(true) {
                    t.stir(0.5);
                    self.egui.invalidate();
                }
            } else {
                self.splashed.set(false);
            }
            return;
        }
        let kind = bar_layout::painting(self.egui.surface());
        if kind != FrameKind::Bar {
            frame(c, kind);
            FRAMES.with(|f| {
                let mut v = f.get();
                v.3 += 1;
                f.set(v);
            });
            return;
        }
        let t0 = host::now_ms();
        let content = bar_layout::draws_content(self.egui.surface());
        let mut pictures = Vec::new();
        self.egui.paint(c, |ui| pictures = self.build(ui, content));
        let plan = self.plan.borrow();
        let area = plan.area.filter(|_| plan.scroll);
        for p in &pictures {
            c.save();
            match (p.handle, area) {
                (0, _) => c.clip(host_rect(p.rect), round(0.0)),
                (_, Some(a)) if p.apps => c.clip(host_rect(a), round(0.0)),
                _ => {}
            }
            if p.opacity < 1.0 {
                c.opacity(p.opacity);
            }
            if p.handle != 0 {
                bar_layout::draw_slot(self.egui.surface(), c, p.handle, host_rect(p.rect), p.tint);
            }
            c.restore();
        }
        drop(plan);
        if !self.fonts.replace(true) {
            self.relayout(); // measured now, not guessed
            self.egui.invalidate();
        }
        let ms = host::now_ms() - t0;
        FRAMES.with(|f| {
            let v = f.get();
            f.set((v.0 + 1, v.1 + ms, v.2.max(ms), v.3));
        });
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        let mut t = self.tide.borrow_mut();
        match &e {
            PointerEvent::Enter(p) => {
                t.pointer = Some(p.x);
                t.stir(0.3);
            }
            PointerEvent::Motion(p) => t.pointer = Some(p.x),
            PointerEvent::Leave => t.pointer = None,
            _ => {}
        }
        drop(t);
        self.egui.pointer(&e);
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn hovered(&self) -> Option<String> {
        None
    }
    fn target_rect(&self, _target: String) -> Option<HostRect> {
        None
    }
    fn stash(&self) -> Vec<u8> {
        Vec::new()
    }
}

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
    fn setting_changed(key: String, _v: Value) {
        if key == "water" {
            LIVELY.with(|l| l.set(-liveliness()));
            popouts::redraw_bar();
            return;
        }
        popouts::changed(&key);
    }
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        match id.as_str() {
            "state" => {}
            #[cfg(feature = "faults")]
            "flight" if !_args.is_empty() => {
                flight::faults::set(&_args[0]);
                return Ok(_args[0].clone());
            }
            "flight" => return Ok(flight::report()),
            "popout" => return Ok(popouts::report()),
            "unasked" => return Ok(popouts::unasked()),
            _ => return Err(format!("unknown command {id}")),
        }
        let (n, sum, max, frames) = FRAMES.with(|f| f.replace((0, 0, 0, 0)));
        Ok(format!(
            "paints={n} mean={:.2}ms max={max}ms frames={frames} stir={:.2} moving={} water={:.2}\n{}",
            sum as f64 / n.max(1) as f64,
            STIR.with(|s| s.get()),
            MOVING.with(|m| m.get()),
            LIVELY.with(Cell::get).abs(),
            REPORT.with(|r| r.borrow().clone())
        ))
    }
}

// ---- the parts of the shell world this package doesn't use ----

impl wm_events::Guest for Guest {
    fn window_opened(_w: wm::Window) {}
    fn window_closed(_id: wm::WindowId) {}
    fn window_changed(_w: wm::Window) {}
    fn focus_changed(_id: Option<wm::WindowId>) {}
    fn workspace_changed(_active: wm::WorkspaceId) {}
}

impl bar_widget::Guest for Guest {
    type Popout = popouts::Popout; // bar:control, bar:calendar, bar:media (manifest "popouts")
    fn get_face(_widget_id: String) -> bar_widget::Face {
        bar_widget::Face { icon: "water".into(), label: None, badge: None }
    }
}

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

export!(Guest);
