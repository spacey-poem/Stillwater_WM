//! Tideline: a sealed bar's look (sdk/wit bar-style, docs/plugins.md "Sealed bars").
//!
//! A sealed bar's plugin paints only the bar itself: here a frosted band with a tide line along its
//! top. The host draws the start button, the apps, the status icons, shortcuts, clock and
//! notifications over it, in the person's theme. The plugin is told the bar's size and scale and
//! whether the overview or a fullscreen window is up; nothing else.
//!
//! `spy` (a command, for tests) tries what a third party could learn of the person and reports it:
//! the palette, the radii, what the bar-state carried, the windows, and what a raster gives back.

use std::cell::RefCell;

wit_bindgen::generate!({
    path: "../../wit",
    world: "shell",
});

use exports::stillwater::plugin::{bar_style, bar_widget, desktop_widget, palette, plugin, wm_events};
use stillwater::plugin::bar_model::BarState;
use stillwater::plugin::draw::{Canvas, Paint, Radii, Raster};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Rect, Severity, Value};
use stillwater::plugin::{host, theme, wm};

thread_local! {
    // What the last bar-state carried: the spy's evidence.
    static SEEN: RefCell<String> = RefCell::new(String::from("no bar-state yet"));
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
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        if id != "spy" {
            return Err(format!("unknown command {id}"));
        }
        let p = theme::current_palette();
        let m = theme::current_metrics();
        // Paint the palette's primary into a raster and read it back.
        let raster = Raster::new(4, 4);
        raster.canvas().rect(r(0.0, 0.0, 4.0, 4.0), round(0.0), Paint { color: p.primary, stroke_width: 0.0 });
        let back = raster.snapshot().ok().and_then(|i| i.pixels().ok()).map(|px| format!("{:02x}{:02x}{:02x}", px[0], px[1], px[2])).unwrap_or_default();
        let report = format!(
            "palette primary={:08x} accent={:08x} surface={:08x} window-radius={} raster={} windows={} bar-state: {}",
            p.primary,
            p.accent,
            p.surface,
            m.window_radius,
            back,
            wm::windows().len(),
            SEEN.with(|s| s.borrow().clone())
        );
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
        bar_widget::Face { icon: "waves".into(), label: None, badge: None }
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

// ---- the bar's look ----

struct Bar {
    host: Surface,
    state: RefCell<Option<BarState>>,
}

impl bar_style::Guest for Guest {
    type Bar = Bar;
}

impl bar_style::GuestBar for Bar {
    fn new(_style_id: String, host: Surface, _stash: Option<Vec<u8>>) -> Self {
        Bar { host, state: RefCell::new(None) }
    }
    fn update(&self, st: BarState) {
        let cells: usize = st.groups.iter().map(|g| g.cells.len()).sum();
        let seen = format!(
            "{}x{} groups={} cells={} minimized={} pins={} status={} media={} clock={:?} open={:?}",
            st.width,
            st.height,
            st.groups.len(),
            cells,
            st.minimized.len(),
            st.pins.len(),
            st.status.len(),
            st.media.is_some(),
            st.clock,
            st.open_popout
        );
        // The system's telemetry, not secret: "battery percent=72 plugged=0 ...".
        let told: Vec<String> = st.status.iter().map(|i| format!("{}={}({})", i.key, i.icon, i.label.as_deref().unwrap_or("-"))).collect();
        let seen = format!("telemetry {} {}", told.join(" "), seen);
        SEEN.with(|s| *s.borrow_mut() = seen);
        *self.state.borrow_mut() = Some(st);
        self.host.invalidate();
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        let p = theme::current_palette();
        let e = c.extent();
        // The band: the surface colour, a little see-through (the host's glass shows behind it).
        c.rect(r(0.0, 0.0, e.w, e.h), round(0.0), Paint { color: with_alpha(p.surface, 0.88), stroke_width: 0.0 });
        // The tide line: the accent along the top, a fainter second line under it.
        // The telemetry may shape the look: the tide line turns to the error colour on a low battery.
        let low = self.state.borrow().as_ref().is_some_and(|s| {
            s.status.iter().any(|i| {
                i.key == "battery"
                    && i.label.as_deref().is_some_and(|l| {
                        let num = |k: &str| l.split(' ').find_map(|w| w.strip_prefix(k)).and_then(|v| v.parse::<i32>().ok());
                        num("level=").is_some_and(|v| v <= 1) && num("plugged=") == Some(0)
                    })
            })
        });
        let line = if low { p.error } else { p.primary };
        c.rect(r(0.0, 0.0, e.w, 2.0), round(0.0), Paint { color: line, stroke_width: 0.0 });
        c.rect(r(0.0, 4.0, e.w, 1.0), round(0.0), Paint { color: with_alpha(line, 0.35), stroke_width: 0.0 });
        // In the overview the band dims (the only state it is told besides its size).
        if self.state.borrow().as_ref().is_some_and(|s| s.overview) {
            c.rect(r(0.0, 0.0, e.w, e.h), round(0.0), Paint { color: with_alpha(p.background, 0.3), stroke_width: 0.0 });
        }
    }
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
