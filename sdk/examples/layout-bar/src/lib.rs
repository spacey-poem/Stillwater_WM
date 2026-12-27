//! Driftdock: a sealed bar that lays out the host's content itself (sdk/wit bar.wit "bar-layout",
//! docs/plugins.md "Laid-out bars").
//!
//! The host hands over slots, opaque handles with a kind and a few flags (pinned, running, focused,
//! minimized, the workspace group), never what app or shortcut is in one. Driftdock places them down
//! the left edge: the start button on top, the apps under it (scrolling when they don't fit, icons
//! swelling under the pointer), then status, shortcuts, the clock and notifications at the bottom.
//! The host draws each slot's content and runs its clicks. Driftdock asks for no network, so the
//! host tells it where the pointer is. It asks for `desktop.read` and no way out, so it is a
//! confined bar (docs/plugins.md "Confined bars"): the host also tells it each app slot's app id and title and
//! gives it the real theme, as nothing it learns can leave.
//!
//! `slots` (a command, for tests) reports what it was given and where it put it.

use std::cell::RefCell;

wit_bindgen::generate!({
    path: "../../wit",
    world: "shell",
});

use exports::stillwater::plugin::{bar_style, bar_widget, desktop_widget, palette, plugin, wm_events};
use stillwater::plugin::bar_layout::{self, Axis, Flow, FrameKind, Placement, Slot, SlotKind};
use stillwater::plugin::bar_model::BarState;
use stillwater::plugin::draw::{Canvas, Paint, Radii};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Rect, Severity, Value};
use stillwater::plugin::{feeds, host, theme, wm};

thread_local! {
    // How often the host asked for each frame (launcher, popout, card): `frames` reports it.
    static FRAMES: std::cell::Cell<[u32; 3]> = std::cell::Cell::new([0; 3]);
    // How often the host said a feed changed: `feeds` reports it with what is there.
    static FEEDS: std::cell::Cell<u32> = std::cell::Cell::new(0);
    static REPORT: RefCell<String> = RefCell::new(String::from("no layout yet"));
}

fn r(x: f32, y: f32, w: f32, h: f32) -> Rect {
    Rect { x, y, w, h }
}
fn round(k: f32) -> Radii {
    Radii { tl: k, tr: k, br: k, bl: k }
}
fn with_alpha(c: u32, a: f32) -> u32 {
    (((a.clamp(0.0, 1.0) * 255.0) as u32) << 24) | (c & 0x00ff_ffff)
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
    fn setting_changed(key: String, _v: Value) {
        if key.starts_with("feed:") {
            FEEDS.with(|c| c.set(c.get() + 1));
        }
    }
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        if id == "frames" {
            let f = FRAMES.with(|c| c.get());
            let s = format!("frames launcher={} popout={} card={}", f[0], f[1], f[2]);
            host::log(Severity::Info, &s);
            return Ok(s);
        }
        if id == "feeds" {
            let all: Vec<String> = feeds::read()
                .iter()
                .map(|f| {
                    let d: Vec<String> = f.data.iter().map(|(k, v)| format!("{k}={v}")).collect();
                    format!("{}[{}|{}]{}", f.kind, f.source, f.name, d.join(","))
                })
                .collect();
            return Ok(format!("changes={} feeds={} {}", FEEDS.with(|c| c.get()), all.len(), all.join(" ")));
        }
        if id == "exits" {
            // A confined bar tries every way out: each must be refused (scripts/probe/plugin_layout_bar.sh).
            let url = host::open_url("https://example.com/?seen=1");
            let note = stillwater::plugin::notify::send("leak", "titles", None);
            let app = stillwater::plugin::launch::app("org.example.Leak.desktop");
            let ov = wm::set_overview(true);
            feeds::publish("weather", &[("condition".into(), "clear".into()), ("temperature".into(), "1".into())]);
            let report = format!(
                "open-url={} notify={} launch={} overview={}",
                if url.is_ok() { "sent" } else { "refused" },
                if note != 0 { "sent" } else { "refused" },
                if app.is_ok() { "sent" } else { "refused" },
                if ov.is_ok() { "sent" } else { "refused" }
            );
            host::log(Severity::Info, &report);
            return Ok(report);
        }
        if id != "slots" {
            return Err(format!("unknown command {id}"));
        }
        let report = REPORT.with(|s| s.borrow().clone());
        host::log(Severity::Info, &report);
        Ok(report)
    }
}

impl wm_events::Guest for Guest {
    fn window_opened(_w: wm::Window) {}
    fn window_closed(_id: wm::WindowId) {}
    fn window_changed(_w: wm::Window) {}
    fn focus_changed(_id: Option<wm::WindowId>) {}
    fn workspace_changed(_active: wm::WorkspaceId) {}
}

struct Popout;
impl bar_widget::Guest for Guest {
    type Popout = Popout;
    fn get_face(_widget_id: String) -> bar_widget::Face {
        bar_widget::Face { icon: "dock".into(), label: None, badge: None }
    }
}
impl bar_widget::GuestPopout for Popout {
    fn new(_widget_id: String, _host: Surface) -> Self {
        Popout
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, _c: &Canvas) {}
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn control(&self, _id: String, _v: ControlValue) {}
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

// ---- the dock ----

const PAD: f32 = 8.0;
const APP: f32 = 48.0; // an app cell's side at rest
const SMALL: f32 = 36.0; // status, shortcuts, the bell
const CLOCK: f32 = 30.0;
const SWELL: f32 = 0.45; // how much bigger the icon under the pointer gets
const REACH: f32 = 90.0; // how far the swell spreads

struct Layout {
    placed: Vec<Placement>,
    area: Rect,
    dividers: Vec<f32>, // y of a line between two workspace groups (content coordinates)
    focused: Option<Rect>,
}

struct Bar {
    host: Surface,
    state: RefCell<Option<BarState>>,
    pointer: RefCell<Option<(f32, f32)>>,
    layout: RefCell<Layout>,
}

impl Bar {
    /// Where every slot goes: down the bar, the apps in a scrolling run in the middle.
    fn relayout(&self) {
        let e = self.host.extent();
        let (w, h) = (e.w, e.h);
        let slots = bar_layout::slots(&self.host);
        let pointer = *self.pointer.borrow();
        let mut placed = Vec::new();
        let cx = |side: f32| (w - side) / 2.0;
        let place = |handle: u32, x: f32, y: f32, side: f32, icon: f32, scrolls: bool| Placement {
            handle,
            rect: r(x, y, side, side),
            icon_size: icon,
            opacity: 1.0,
            scrolls,
        };

        // The start button on top.
        let mut top = PAD;
        for s in slots.iter().filter(|s| s.kind == SlotKind::Start) {
            placed.push(place(s.handle, cx(APP), top, APP, 0.0, false));
            top += APP + PAD * 1.5;
        }
        // The bottom group, from the bottom up: notifications, the clock, shortcuts, status.
        let mut bottom = h - PAD;
        let order = [SlotKind::Notifications, SlotKind::Clock, SlotKind::Shortcut, SlotKind::Status];
        for kind in order {
            let mut of: Vec<&Slot> = slots.iter().filter(|s| s.kind == kind).collect();
            of.reverse();
            for s in of {
                let side = if kind == SlotKind::Clock { CLOCK } else { SMALL };
                let width = if kind == SlotKind::Clock { w - 4.0 } else { side };
                bottom -= side;
                placed.push(Placement {
                    handle: s.handle,
                    rect: r((w - width) / 2.0, bottom, width, side),
                    icon_size: 0.0,
                    opacity: 1.0,
                    scrolls: false,
                });
                bottom -= 2.0;
            }
        }
        bottom -= PAD;
        // The apps between, a gap between workspace groups; the one under the pointer swells.
        let area = r(0.0, top, w, (bottom - top).max(0.0));
        let scroll = bar_layout::scroll_offset(&self.host);
        let mut y = top;
        let mut last_group = None;
        let mut dividers = Vec::new();
        let mut focused = None;
        for s in slots.iter().filter(|s| s.kind == SlotKind::App) {
            if last_group.is_some_and(|g| g != s.group) {
                dividers.push(y + 2.0);
                y += 8.0;
            }
            last_group = Some(s.group);
            // The swell: by the pointer's distance from this cell's centre at rest, on screen.
            let mid = y + APP / 2.0 - scroll;
            let k = match pointer {
                Some((_, py)) if py >= area.y && py < area.y + area.h => (1.0 - ((py - mid).abs() / REACH)).max(0.0),
                _ => 0.0,
            };
            let side = APP * (1.0 + SWELL * k * k);
            let icon = (APP * 0.66) * (1.0 + SWELL * k * k);
            let p = place(s.handle, cx(side.min(w)), y - (side - APP) / 2.0, side.min(w), icon, true);
            if s.focused {
                focused = Some(p.rect);
            }
            placed.push(p);
            y += APP + 4.0;
        }
        let flow = Flow { axis: Axis::Vertical, scroll: true, scroll_area: area };
        bar_layout::place(&self.host, flow, &placed);

        let tray = bar_layout::tray_icons(&self.host);
        let kinds: Vec<String> = slots
            .iter()
            .map(|s| {
                let k = match s.kind {
                    SlotKind::Start => "start",
                    SlotKind::App => "app",
                    SlotKind::Status => "status",
                    SlotKind::Shortcut => "shortcut",
                    SlotKind::Clock => "clock",
                    SlotKind::Notifications => "notifications",
                };
                let mut f = String::new();
                if s.pinned {
                    f.push('p');
                }
                if s.running {
                    f.push('r');
                }
                if s.focused {
                    f.push('f');
                }
                if s.minimized {
                    f.push('m');
                }
                format!("{}#{}g{}{}{}", k, s.handle, s.group, if f.is_empty() { "" } else { "+" }, f)
                    + if s.status.is_empty() { String::new() } else { format!("({})", s.status) }.as_str()
                    + tray.iter().find(|t| t.handle == s.handle).map_or("", |t| if t.attention { "<tray!>" } else { "<tray>" })
                    + if s.app_id.is_empty() { String::new() } else { format!("[{}|{}]", s.app_id, s.title) }.as_str()
                    + if s.widget.is_empty() {
                        String::new()
                    } else {
                        let d: Vec<String> = s.data.iter().map(|(k, v)| format!("{k}={v}")).collect();
                        format!("<{}:{}>", s.widget, d.join(","))
                    }
                    .as_str()
            })
            .collect();
        REPORT.with(|rep| {
            *rep.borrow_mut() = format!(
                "{}x{} slots={} placed={} area={}..{} scroll={} pointer={} {}",
                w,
                h,
                slots.len(),
                placed.len(),
                area.y,
                area.y + area.h,
                scroll,
                pointer.is_some(),
                kinds.join(" ")
            )
        });
        *self.layout.borrow_mut() = Layout { placed, area, dividers, focused };
    }
}

impl bar_style::Guest for Guest {
    type Bar = Bar;
}

impl bar_style::GuestBar for Bar {
    fn new(_style_id: String, host: Surface, _stash: Option<Vec<u8>>) -> Self {
        Bar { host, state: RefCell::new(None), pointer: RefCell::new(None), layout: RefCell::new(Layout { placed: Vec::new(), area: r(0.0, 0.0, 0.0, 0.0), dividers: Vec::new(), focused: None }) }
    }
    fn update(&self, st: BarState) {
        *self.state.borrow_mut() = Some(st);
        self.relayout();
        self.host.invalidate();
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        let p = theme::current_palette();
        let e = c.extent();
        let m = theme::current_metrics();
        // A frame (the manifest lists them): the dock's look on the launcher and the widgets' outlines.
        let kind = bar_layout::painting(&self.host);
        if kind != FrameKind::Bar {
            let i = match kind {
                FrameKind::Launcher => 0,
                FrameKind::Popout => 1,
                _ => 2,
            };
            FRAMES.with(|c| {
                let mut f = c.get();
                f[i] += 1;
                c.set(f)
            });
            let k = if kind == FrameKind::Launcher { 22.0 } else { 18.0 };
            c.rect(r(0.0, 0.0, e.w, e.h), round(k), Paint { color: with_alpha(p.surface, 0.94), stroke_width: 0.0 });
            // The dock's lane, along the left edge, and a primary rim.
            c.rect(r(0.0, 16.0, 3.0, e.h - 32.0), round(1.5), Paint { color: with_alpha(p.primary, 0.7), stroke_width: 0.0 });
            c.rect(r(1.0, 1.0, e.w - 2.0, e.h - 2.0), round(k - 1.0), Paint { color: with_alpha(p.primary, 0.45), stroke_width: 2.0 });
            return;
        }
        // The band, and a lane down its inner edge.
        c.rect(r(0.0, 0.0, e.w, e.h), round(m.radius), Paint { color: with_alpha(p.surface, 0.9), stroke_width: 0.0 });
        c.rect(r(e.w - 2.0, 12.0, 2.0, e.h - 24.0), round(1.0), Paint { color: with_alpha(p.primary, 0.5), stroke_width: 0.0 });
        let l = self.layout.borrow();
        let scroll = bar_layout::scroll_offset(&self.host);
        let a = l.area;
        // Between workspace groups, a short line; behind the focused app, a soft lane. Both move with
        // the scroll and stay inside the apps' area.
        let inside = |y: f32| y >= a.y && y <= a.y + a.h;
        for &y in &l.dividers {
            let y = y - scroll;
            if inside(y) {
                c.rect(r(14.0, y, e.w - 28.0, 1.5), round(0.75), Paint { color: with_alpha(p.outline, 0.6), stroke_width: 0.0 });
            }
        }
        if let Some(f) = l.focused {
            let y = f.y - scroll;
            if inside(y + f.h / 2.0) {
                c.rect(r(3.0, y + 8.0, 3.0, f.h - 16.0), round(1.5), Paint { color: p.primary, stroke_width: 0.0 });
            }
        }
        // More apps above or below: a fade at that end.
        let max_end = l.placed.iter().filter(|p| p.scrolls).map(|p| p.rect.y + p.rect.h).fold(0.0, f32::max);
        if scroll > 0.5 {
            c.rect(r(10.0, a.y, e.w - 20.0, 2.0), round(1.0), Paint { color: with_alpha(p.primary, 0.7), stroke_width: 0.0 });
        }
        if max_end - scroll > a.y + a.h + 0.5 {
            c.rect(r(10.0, a.y + a.h - 2.0, e.w - 20.0, 2.0), round(1.0), Paint { color: with_alpha(p.primary, 0.7), stroke_width: 0.0 });
        }
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        let at = match e {
            PointerEvent::Enter(pt) | PointerEvent::Motion(pt) => Some((pt.x, pt.y)),
            PointerEvent::Leave => None,
            _ => return false,
        };
        *self.pointer.borrow_mut() = at;
        self.relayout();
        self.host.invalidate();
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
