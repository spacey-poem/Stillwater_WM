//! Skiff: a bar to start your own from (docs: skills/stillwater-bar/SKILL.md).
//!
//! `lib.rs` is the bar: where each slot goes (`relayout`) and what it looks like (`build`).
//! `popouts.rs` is what opens from it, `flight.rs` how windows and popouts travel to and from it.
//!
//! The host says what is on the bar and runs every click, at the rects given to `place`. All the
//! drawing is ours, with egui; app icons and glyphs are the host's, put where we want them.

use std::cell::{Cell, RefCell};
use std::collections::HashMap;

wit_bindgen::generate!({ path: "wit", world: "shell" });
stillwater_egui::bridge!(crate::stillwater::plugin);

mod flight;
mod popouts;

use stillwater_egui::color;
use stillwater_egui::egui::{self, pos2, vec2, Align2, Color32, FontId, Rect};

use exports::stillwater::plugin::{bar_style, bar_widget, desktop_widget, palette, plugin, wm_events};
use stillwater::plugin::bar_layout::{self, Axis, Flow, FrameKind, Look, Placement, Slot, SlotKind};
use stillwater::plugin::bar_model::BarState;
use stillwater::plugin::draw::{Canvas, Radii};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Rect as HostRect, Value};
use stillwater::plugin::{host, theme, window_motion, wm};

const EDGE: f32 = 10.0; // off the screen's sides
const CELL: f32 = 40.0; // an app, the start button
const ICON: f32 = 26.0;
const SMALL: f32 = 32.0; // a status icon, a shortcut, the bell
const GLYPH: f32 = 19.0;
const GAP: f32 = 4.0;
const APART: f32 = 14.0; // between workspaces

thread_local! {
    /// The bar's paints since `state` was asked, their time together and the longest, in ms.
    static FRAMES: Cell<(u32, u64, u64)> = const { Cell::new((0, 0, 0)) };
    static LAYOUT: RefCell<String> = RefCell::new(String::from("no bar yet"));
}

/// `c` (0xAARRGGBB, from the theme) this opaque.
fn faded(c: u32, a: f32) -> Color32 {
    color((((a.clamp(0.0, 1.0) * 255.0) as u32) << 24) | (c & 0x00ff_ffff))
}
fn host_rect(r: Rect) -> HostRect {
    HostRect { x: r.min.x, y: r.min.y, w: r.width(), h: r.height() }
}
fn clock_font() -> FontId {
    FontId::proportional(15.0)
}

/// One thing on the bar: what it is, how it is now, and where it rests.
struct Item {
    slot: Slot,
    look: Option<Look>,
    rect: Rect,
    scrolls: bool,
}

/// A picture of the host's, put over egui's.
struct Put {
    handle: u32,
    rect: Rect,
    tint: Option<u32>,
    opacity: f32,
    scrolls: bool,
}

struct Bar {
    egui: EguiSurface,
    items: RefCell<Vec<Item>>,
    /// Where the apps go; they scroll in it when they don't fit.
    area: Cell<Rect>,
}

impl Bar {
    /// Where everything goes, told to the host. The final rects, at once: clicks, popouts and
    /// minimizing windows go by them. Only the drawing takes its time to get there.
    fn relayout(&self) {
        let host = self.egui.surface();
        let e = host.extent();
        let (w, h) = (e.w, e.h);
        if w <= 0.0 || h <= 0.0 {
            return;
        }
        let mut looks: HashMap<u32, Look> = bar_layout::looks(host).into_iter().map(|l| (l.handle, l)).collect();
        let slots = bar_layout::slots(host);
        let mid = |x: f32, wide: f32, high: f32| Rect::from_min_size(pos2(x, ((h - high) / 2.0).round()), vec2(wide, high));
        let mut items = Vec::new();
        let mut add = |s: &Slot, look: Option<Look>, rect: Rect, scrolls: bool| items.push(Item { slot: s.clone(), look, rect, scrolls });

        let mut left = EDGE;
        for s in slots.iter().filter(|s| s.kind == SlotKind::Start) {
            add(s, looks.remove(&s.handle), mid(left, CELL, CELL), false);
            left += CELL + APART;
        }
        // From the right edge inwards.
        let mut right = w - EDGE;
        for kind in [SlotKind::Clock, SlotKind::Notifications, SlotKind::Shortcut, SlotKind::Status] {
            for s in slots.iter().rev().filter(|s| s.kind == kind) {
                let look = looks.remove(&s.handle);
                // The clock, and what has letters for a glyph (an input source): as wide as its text.
                let wide = match &look {
                    Some(l) if kind == SlotKind::Clock || l.icon.is_empty() && !l.label.is_empty() => self.width_of(&l.label) + 20.0,
                    _ => SMALL,
                };
                right -= wide;
                add(s, look, mid(right, wide, SMALL), false);
            }
        }
        // The apps in the middle, a wider gap where another workspace starts.
        let area = Rect::from_min_max(pos2(left, 0.0), pos2((right - APART).max(left), h));
        let apps: Vec<&Slot> = slots.iter().filter(|s| s.kind == SlotKind::App).collect();
        let gap = |i: usize| match i {
            0 => 0.0,
            i if apps[i].group != apps[i - 1].group => APART,
            _ => GAP,
        };
        let total: f32 = (0..apps.len()).map(|i| gap(i) + CELL).sum();
        let scroll = total > area.width();
        let mut x = if scroll { area.min.x } else { ((w - total) / 2.0).clamp(area.min.x, area.max.x - total).round() };
        for (i, s) in apps.iter().enumerate() {
            x += gap(i);
            add(s, looks.remove(&s.handle), mid(x, CELL, CELL), scroll);
            x += CELL;
        }

        let placed: Vec<Placement> = items
            .iter()
            .map(|i| Placement {
                handle: i.slot.handle,
                rect: host_rect(i.rect),
                icon_size: if i.slot.kind == SlotKind::App { ICON } else { GLYPH },
                opacity: 1.0,
                scrolls: i.scrolls,
            })
            .collect();
        bar_layout::place(host, Flow { axis: Axis::Horizontal, scroll, scroll_area: host_rect(area) }, &placed);
        LAYOUT.with(|l| {
            let kinds: Vec<String> = items.iter().map(|i| format!("{}={:.0},{:.0}", format!("{:?}", i.slot.kind).replace("SlotKind::", ""), i.rect.center().x, i.rect.center().y)).collect();
            *l.borrow_mut() = format!("bar {w:.0}x{h:.0} draws={} scrolls={scroll} {}", bar_layout::draws_content(host), kinds.join(" "));
        });
        self.area.set(area);
        *self.items.borrow_mut() = items;
    }

    fn width_of(&self, text: &str) -> f32 {
        use stillwater::plugin::draw::{measure_text, Align, TextStyle, Weight};
        measure_text(text, TextStyle { size: clock_font().size, weight: Weight::Regular, color: 0, align: Align::Start, max_width: None, max_lines: 1 }).w.ceil()
    }

    /// The bar's picture. Returns the host's pictures to put over it.
    fn build(&self, ui: &mut egui::Ui, content: bool) -> Vec<Put> {
        let p = theme::current_palette();
        let ctx = ui.ctx().clone();
        let full = ctx.content_rect();
        let on = ui.painter().with_clip_rect(full);
        on.rect_filled(full, 0.0, faded(p.surface, 0.80));
        on.rect_filled(Rect::from_min_size(full.min, vec2(full.width(), 1.0)), 0.0, faded(p.on_surface, 0.10));
        if !content {
            return Vec::new(); // the person took `desktop.read` back: the host draws the slots
        }
        let scroll = bar_layout::scroll_offset(self.egui.surface());
        let mut puts = Vec::new();
        for i in self.items.borrow().iter() {
            let is = |f: fn(&Look) -> bool| i.look.as_ref().is_some_and(f);
            // Each value on its way to where it should be. egui asks for frames while one moves, and only then.
            let id = egui::Id::unique(i.slot.handle);
            let x = ctx.animate_value_with_time(id.with("x"), i.rect.min.x, 0.18) - if i.scrolls { scroll } else { 0.0 };
            let hover = ctx.animate_bool_with_time(id.with("hover"), is(|l| l.hovered), 0.12);
            let press = ctx.animate_bool_with_time(id.with("press"), is(|l| l.pressed), 0.06);
            let lit = ctx.animate_bool_with_time(id.with("lit"), i.slot.focused || is(|l| l.open), 0.15);
            let r = Rect::from_min_size(pos2(x, i.rect.min.y), i.rect.size());
            let on = if i.scrolls { on.with_clip_rect(self.area.get()) } else { on.clone() };
            on.rect_filled(r, 12.0, faded(p.primary, 0.10 * hover + 0.24 * lit));

            if i.slot.kind == SlotKind::App {
                let side = ICON * (1.0 + 0.12 * hover - 0.10 * press);
                let away = i.slot.minimized || !i.slot.running;
                puts.push(Put { handle: i.slot.handle, rect: Rect::from_center_size(r.center(), vec2(side, side)), tint: None, opacity: if away { 0.6 } else { 1.0 }, scrolls: i.scrolls });
                if i.slot.running {
                    let mark = vec2(5.0 + 11.0 * lit, 3.0);
                    on.rect_filled(Rect::from_center_size(pos2(r.center().x, r.max.y - 2.5), mark), 1.5, faded(if i.slot.focused { p.primary } else { p.on_surface_variant }, 1.0));
                }
                continue;
            }
            let Some(look) = &i.look else { continue };
            if i.slot.kind == SlotKind::Clock || look.icon.is_empty() && !look.label.is_empty() {
                on.text(r.center(), Align2::CENTER_CENTER, &look.label, clock_font(), color(p.on_surface));
            } else {
                let side = if i.slot.kind == SlotKind::Start { 24.0 } else { GLYPH } * (1.0 - 0.10 * press);
                puts.push(Put { handle: i.slot.handle, rect: Rect::from_center_size(r.center(), vec2(side, side)), tint: Some(look.color.unwrap_or(p.on_surface)), opacity: 1.0, scrolls: false });
            }
        }
        puts
    }
}

struct Guest;

impl bar_style::Guest for Guest {
    type Bar = Bar;
}
impl bar_style::GuestBar for Bar {
    fn new(style_id: String, host: Surface, _stash: Option<Vec<u8>>) -> Self {
        Bar { egui: EguiSurface::new(&style_id, host), items: RefCell::default(), area: Cell::new(Rect::NOTHING) }
    }
    /// Something on the bar changed: a slot, a look, its size.
    fn update(&self, _state: BarState) {
        self.relayout();
        self.egui.invalidate();
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        let host = self.egui.surface();
        // One export, three pictures. A window or popout on its way first...
        if let Some(f) = window_motion::flying(host) {
            return flight::paint(host, c, &f);
        }
        // ... then the frames the manifest lists under "frames" (none here) ...
        if bar_layout::painting(host) != FrameKind::Bar {
            return;
        }
        // ... else the bar.
        let t0 = host::now_ms();
        let content = bar_layout::draws_content(host);
        let mut puts = Vec::new();
        self.egui.paint(c, |ui| puts = self.build(ui, content));
        for p in &puts {
            c.save();
            if p.scrolls {
                c.clip(host_rect(self.area.get()), Radii { tl: 0.0, tr: 0.0, br: 0.0, bl: 0.0 });
            }
            if p.opacity < 1.0 {
                c.opacity(p.opacity);
            }
            bar_layout::draw_slot(host, c, p.handle, host_rect(p.rect), p.tint);
            c.restore();
        }
        let ms = host::now_ms() - t0;
        FRAMES.with(|f| f.set((f.get().0 + 1, f.get().1 + ms, f.get().2.max(ms))));
    }
    /// The host already knows what is hovered and pressed (`looks`), and runs the clicks. This is for
    /// drawing that follows the pointer: enter, motion and leave come, presses don't.
    fn pointer(&self, _e: PointerEvent) -> bool {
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
        popouts::changed(&key);
    }
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        if id != "state" {
            return Err(format!("unknown command {id}"));
        }
        let (n, sum, max) = FRAMES.with(|f| f.replace((0, 0, 0)));
        let layout = LAYOUT.with(|l| l.borrow().clone());
        Ok(format!("paints={n} mean={:.2}ms max={max}ms\n{layout}\n{}\n{}", sum as f64 / f64::from(n.max(1)), popouts::report(), flight::report()))
    }
}

impl bar_widget::Guest for Guest {
    type Popout = popouts::Popout;
    /// What the bar shows for a widget of ours (`contributes.barWidgets`).
    fn get_face(_widget_id: String) -> bar_widget::Face {
        bar_widget::Face { icon: "add_circle".into(), label: None, badge: None }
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
