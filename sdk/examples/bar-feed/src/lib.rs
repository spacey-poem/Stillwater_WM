//! Tidegauge: a bar widget that may use the network and shares what it shows with offline bars
//! (docs/plugins.md "Bar widgets in an offline bar").
//!
//! Every second it publishes a made-up reading (`level`, `trend`, `count`) with
//! `bar-widget-host.publish`. An offline bar (Driftdock) finds it in the widget's slot. Nothing comes
//! back: the widget isn't told whether any bar reads it, where its slot is, or how big it is drawn.
//! Its popout counts clicks so a probe can see the host routes them to it.

use std::cell::Cell;

wit_bindgen::generate!({
    path: "../../wit",
    world: "shell",
});

use exports::stillwater::plugin::{bar_style, bar_widget, desktop_widget, palette, plugin, wm_events};
use stillwater::plugin::bar_model::BarState;
use stillwater::plugin::draw::{Canvas, Paint, Radii};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Rect, Severity, Value};
use stillwater::plugin::{bar_widget_host, host, theme, wm};

thread_local! {
    static TICKS: Cell<u32> = Cell::new(0);
    static CLICKS: Cell<u32> = Cell::new(0);
    static OPENED: Cell<u32> = Cell::new(0);
}

fn reading() -> Vec<(String, String)> {
    let t = TICKS.with(|c| c.get());
    let level = 120 + (t % 24) * 5;
    vec![
        ("level".into(), format!("{level}cm")),
        ("trend".into(), if (t / 12) % 2 == 0 { "rising".into() } else { "falling".into() }),
        ("count".into(), t.to_string()),
    ]
}

fn publish() {
    bar_widget_host::publish("gauge", &reading());
}

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        host::timer_start(1000, true);
        publish();
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(_id: u32) {
        TICKS.with(|c| c.set(c.get() + 1));
        publish();
    }
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        if id != "status" {
            return Err(format!("unknown command {id}"));
        }
        let r: Vec<String> = reading().iter().map(|(k, v)| format!("{k}={v}")).collect();
        let s = format!("published {} popouts={} clicks={}", r.join(" "), OPENED.with(|c| c.get()), CLICKS.with(|c| c.get()));
        host::log(Severity::Info, &s);
        Ok(s)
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
    host: Surface,
}
impl bar_widget::Guest for Guest {
    type Popout = Popout;
    fn get_face(_widget_id: String) -> bar_widget::Face {
        bar_widget::Face { icon: "waves".into(), label: None, badge: None }
    }
}
impl bar_widget::GuestPopout for Popout {
    fn new(_widget_id: String, host: Surface) -> Self {
        OPENED.with(|c| c.set(c.get() + 1));
        Popout { host }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        // Only a small mark: the popout's frame (the host's, or the bar style's) shows round it.
        let p = theme::current_palette();
        let e = c.extent();
        let k = 6.0;
        c.rect(Rect { x: e.w / 2.0 - 40.0, y: e.h / 2.0 - 6.0, w: 80.0, h: 12.0 }, Radii { tl: k, tr: k, br: k, bl: k }, Paint { color: p.primary, stroke_width: 0.0 });
        let _ = &self.host;
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        if let PointerEvent::Press(_) = e {
            CLICKS.with(|c| c.set(c.get() + 1));
        }
        true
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
