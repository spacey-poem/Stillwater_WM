//! Hello: a sample plugin for the `shell` world (sdk/wit). It
//! - floats `probe-float` windows (a manifest rule) and counts the windows it sees open;
//! - draws a desktop card: a greeting (the `greeting` setting), the counts, a button and a toggle;
//! - shows a bar widget whose face carries the count, and a popout with a text field;
//! - has commands: float (the focused window, Super+Alt+H), count, status.
//! It asks for `desktop.read`, so it is confined: no notifications, links or network (docs/plugins.md
//! "Connected and confined packages"). Tidegauge (../bar-feed) is the connected counterpart.
//! The count survives reloads through the stash.

use std::cell::RefCell;

wit_bindgen::generate!({
    path: "../../wit",
    world: "shell",
});

use exports::stillwater::plugin::{bar_style, bar_widget, desktop_widget, palette, plugin, wm_events};
use stillwater::plugin::bar_model::BarState;
use stillwater::plugin::draw::{Align, Canvas, Paint, Radii, TextStyle, Weight};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Point, Rect, Severity, Value};
use stillwater::plugin::{bar_widget_host, controls, host, settings, theme, wm};

#[derive(Default)]
struct State {
    count: u32,
    opened: u32,
    focused: Option<u64>,
    accent: bool,
    note: String,
    surfaces: Vec<Surface>, // to repaint on changes (the plugin's own cards and popouts)
}

thread_local! {
    static S: RefCell<State> = RefCell::new(State::default());
}

fn log(s: &str) {
    host::log(Severity::Info, s);
}

fn repaint() {
    S.with(|s| s.borrow().surfaces.iter().for_each(|h| h.invalidate()));
}

fn greeting() -> String {
    match settings::get("greeting") {
        Some(Value::Text(t)) if !t.is_empty() => t,
        _ => "Hello".into(),
    }
}

fn r(x: f32, y: f32, w: f32, h: f32) -> Rect {
    Rect { x, y, w, h }
}

fn round(k: f32) -> Radii {
    Radii { tl: k, tr: k, br: k, bl: k }
}

fn style(size: f32, weight: Weight, color: u32) -> TextStyle {
    TextStyle { size, weight, color, align: Align::Start, max_width: None, max_lines: 1 }
}

/// What the card and the popout share: the greeting, the counts, a button and a toggle.
fn paint_body(c: &Canvas, prefix: &str) {
    let e = c.extent();
    let p = theme::current_palette();
    let (count, opened, accent) = S.with(|s| {
        let s = s.borrow();
        (s.count, s.opened, s.accent)
    });
    let pad = 16.0;
    c.icon("assets/hand.svg", r(pad, pad, 28.0, 28.0), None);
    c.text(&format!("{}!", greeting()), Point { x: pad + 38.0, y: pad + 2.0 }, style(18.0, Weight::Bold, p.on_surface));
    let line = format!("{count} clicks · {opened} windows opened");
    c.text(&line, Point { x: pad, y: pad + 40.0 }, style(13.0, Weight::Regular, p.on_surface_variant));
    if accent {
        c.rect(r(pad, pad + 64.0, e.w - 2.0 * pad, 4.0), round(2.0), Paint { color: p.accent, stroke_width: 0.0 });
    }
    let row = (e.h - pad - 40.0).max(pad + 76.0);
    controls::button(c, &format!("{prefix}inc"), r(pad, row, 110.0, 36.0), "Count", Some("add"), controls::Emphasis::Filled);
    controls::toggle(c, &format!("{prefix}accent"), r(e.w - pad - 60.0, row, 60.0, 36.0), accent);
}

fn on_control(id: &str, v: &ControlValue) {
    let base = id.rsplit(':').next().unwrap_or(id);
    match (base, v) {
        ("inc", ControlValue::Clicked) => count_up(),
        ("accent", ControlValue::Toggled(on)) => {
            S.with(|s| s.borrow_mut().accent = *on);
            log(&format!("accent {on}"));
        }
        ("note", ControlValue::Edited(t)) => S.with(|s| s.borrow_mut().note = t.clone()),
        ("zone", ControlValue::Edited(t)) => {
            log(&format!("dropped: {t}"));
            S.with(|s| s.borrow_mut().note = t.clone());
        }
        ("note", ControlValue::Submitted(t)) => log(&format!("note submitted: {t}")),
        _ => {}
    }
    repaint();
}

fn count_up() {
    let n = S.with(|s| {
        let mut s = s.borrow_mut();
        s.count += 1;
        s.count
    });
    log(&format!("count {n}"));
    bar_widget_host::refresh_face("hello");
}

struct Guest;

impl plugin::Guest for Guest {
    fn init(stash: Option<Vec<u8>>) -> Result<(), String> {
        let count = stash
            .and_then(|b| String::from_utf8(b).ok())
            .and_then(|s| s.parse().ok())
            .unwrap_or(0);
        let windows = wm::windows().len();
        S.with(|s| s.borrow_mut().count = count);
        log(&format!("hello: init, count {count}, {windows} windows"));
        Ok(())
    }

    fn stash() -> Vec<u8> {
        S.with(|s| s.borrow().count.to_string().into_bytes())
    }

    fn timer(_id: u32) {}

    fn setting_changed(key: String, v: Value) {
        log(&format!("setting {key} = {v:?}"));
        repaint();
    }

    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        match id.as_str() {
            "float" => {
                let w = wm::focused().ok_or("no focused window")?;
                let win = wm::get_window(w).ok_or("no such window")?;
                let on = !win.state.contains(wm::WindowState::FLOATING);
                wm::set_floating(w, on).map_err(|e| format!("{e:?}"))?;
                Ok(format!("window {w} floating {on}"))
            }
            "count" => {
                count_up();
                repaint();
                Ok(S.with(|s| s.borrow().count.to_string()))
            }
            "status" => Ok(S.with(|s| {
                let s = s.borrow();
                format!("count={} opened={} focused={:?} accent={} note={:?}", s.count, s.opened, s.focused, s.accent, s.note)
            })),
            "trap" => panic!("asked to trap (the fallback test)"),
            _ => Err(format!("unknown command {id}")),
        }
    }
}

impl wm_events::Guest for Guest {
    fn window_opened(w: wm::Window) {
        S.with(|s| s.borrow_mut().opened += 1);
        log(&format!("opened {} {} floating={}", w.id, w.app_id, w.state.contains(wm::WindowState::FLOATING)));
        repaint();
    }
    fn window_closed(id: u64) {
        log(&format!("closed {id}"));
    }
    fn window_changed(_w: wm::Window) {}
    fn focus_changed(id: Option<u64>) {
        S.with(|s| s.borrow_mut().focused = id);
    }
    fn workspace_changed(_active: u64) {}
}

// ---- bar widget ----

struct Popout;

impl bar_widget::Guest for Guest {
    type Popout = Popout;
    fn get_face(_widget_id: String) -> bar_widget::Face {
        let n = S.with(|s| s.borrow().count);
        bar_widget::Face { icon: "waving_hand".into(), label: Some(n.to_string()), badge: None }
    }
}

impl bar_widget::GuestPopout for Popout {
    fn new(_widget_id: String, host: Surface) -> Self {
        S.with(|s| s.borrow_mut().surfaces.push(host));
        Popout
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        paint_body(c, "pop:");
        let e = c.extent();
        let note = S.with(|s| s.borrow().note.clone());
        controls::text_field(c, "pop:note", r(16.0, e.h - 100.0, e.w - 32.0, 40.0), &note, "A note");
        // Drag the greeting out of the popout; drop text on the line of counts to make it the note.
        controls::drag_text(c, "pop:greeting", r(16.0, 12.0, e.w - 32.0, 36.0), &format!("{}!", greeting()));
        let zone = r(12.0, 52.0, e.w - 24.0, 26.0);
        if controls::drop_text(c, "pop:zone", zone) {
            c.rect(zone, round(8.0), Paint { color: theme::current_palette().accent, stroke_width: 2.0 });
        }
    }
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn control(&self, id: String, v: ControlValue) {
        on_control(&id, &v);
    }
}

// ---- desktop widget ----

struct Card;

impl desktop_widget::Guest for Guest {
    type Card = Card;
}

impl desktop_widget::GuestCard for Card {
    fn new(widget_id: String, instance: u32, host: Surface) -> Self {
        log(&format!("card {widget_id} #{instance}"));
        S.with(|s| s.borrow_mut().surfaces.push(host));
        Card
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        paint_body(c, "card:");
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        log(&format!("card pointer {e:?}"));
        false
    }
    fn control(&self, id: String, v: ControlValue) {
        on_control(&id, &v);
    }
}

// ---- bar style: a slim top bar ("hello-bar") ----
//
// The start button at the left, each workspace's windows as app icons, the clock in the middle,
// the status icons at the right. The target under the pointer is lit, fading in over 150 ms
// (frames requested while it moves). Its stash keeps how many times it was clicked.

struct Bar {
    host: Surface,
    b: RefCell<BarLocal>,
}

#[derive(Default)]
struct BarLocal {
    state: Option<BarState>,
    pointer: Option<Point>,
    lit: Option<String>,
    lit_since: u64,
    glow: f32,
    clicks: u32,
}

/// Where everything is: (target key, rect, icon or text).
fn bar_layout(st: &BarState) -> Vec<(String, Rect, String)> {
    let (w, h) = (st.width, st.height);
    let cell = h - 8.0;
    let mut out = vec![("start".to_string(), r(6.0, 4.0, cell + 12.0, cell), "apps".to_string())];
    let mut x = 6.0 + cell + 20.0;
    for g in &st.groups {
        for c in &g.cells {
            out.push((format!("cell:{}", c.window), r(x, 4.0, cell, cell), format!("app:{}", c.app_id)));
            x += cell + 4.0;
        }
        x += 8.0;
    }
    out.push(("clock".to_string(), r(w / 2.0 - 40.0, 4.0, 80.0, cell), st.clock.clone()));
    let mut x = w - 6.0;
    for s in st.status.iter().rev() {
        x -= cell + 4.0;
        out.push((format!("status:{}", s.key), r(x, 4.0, cell, cell), s.icon.clone()));
    }
    out
}

fn inside(p: &Point, q: &Rect) -> bool {
    p.x >= q.x && p.y >= q.y && p.x < q.x + q.w && p.y < q.y + q.h
}

fn with_alpha(c: u32, a: f32) -> u32 {
    (((a.clamp(0.0, 1.0) * 255.0) as u32) << 24) | (c & 0x00ff_ffff)
}

impl Bar {
    fn relight(&self, now: u64) {
        let mut b = self.b.borrow_mut();
        let lit = match (&b.state, &b.pointer) {
            (Some(st), Some(p)) => bar_layout(st).into_iter().find(|(_, q, _)| inside(p, q)).map(|(k, _, _)| k),
            _ => None,
        };
        if lit != b.lit {
            b.lit = lit;
            b.lit_since = now;
            b.glow = 0.0;
            drop(b);
            self.host.request_frame();
        }
    }
}

impl bar_style::Guest for Guest {
    type Bar = Bar;
}

impl bar_style::GuestBar for Bar {
    fn new(style_id: String, host: Surface, stash: Option<Vec<u8>>) -> Self {
        let clicks = stash.and_then(|b| String::from_utf8(b).ok()).and_then(|s| s.parse().ok()).unwrap_or(0);
        log(&format!("bar {style_id}, {clicks} clicks before"));
        Bar { host, b: RefCell::new(BarLocal { clicks, ..Default::default() }) }
    }
    fn update(&self, state: BarState) {
        self.b.borrow_mut().state = Some(state);
        self.host.invalidate();
    }
    fn frame(&self, now_ms: u64) {
        let mut b = self.b.borrow_mut();
        if b.lit_since == 0 {
            b.lit_since = now_ms;
        }
        b.glow = ((now_ms.saturating_sub(b.lit_since)) as f32 / 150.0).min(1.0);
        let moving = b.glow < 1.0;
        drop(b);
        if moving {
            self.host.request_frame();
        }
    }
    fn paint(&self, c: &Canvas) {
        let b = self.b.borrow();
        let Some(st) = &b.state else { return };
        let p = theme::current_palette();
        let e = c.extent();
        c.rect(r(0.0, 0.0, e.w, e.h), round(0.0), Paint { color: with_alpha(p.surface, 0.92), stroke_width: 0.0 });
        c.rect(r(0.0, e.h - 2.0, e.w, 2.0), round(0.0), Paint { color: p.accent, stroke_width: 0.0 });
        for (key, q, what) in bar_layout(st) {
            if b.lit.as_deref() == Some(key.as_str()) {
                c.rect(q, round(8.0), Paint { color: with_alpha(p.on_surface, 0.14 * b.glow), stroke_width: 0.0 });
            }
            if key == "clock" {
                let ts = TextStyle { size: 14.0, weight: Weight::Bold, color: p.on_surface, align: Align::Center, max_width: Some(q.w), max_lines: 1 };
                c.text(&what, Point { x: q.x, y: q.y + 3.0 }, ts);
            } else {
                let inset = 3.0;
                c.icon(&what, r(q.x + inset + (q.w - q.h) / 2.0, q.y + inset, q.h - 2.0 * inset, q.h - 2.0 * inset), if key.starts_with("cell:") { None } else { Some(p.on_surface) });
            }
        }
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        let now = host::now_ms();
        match e {
            PointerEvent::Enter(pt) | PointerEvent::Motion(pt) => self.b.borrow_mut().pointer = Some(pt),
            PointerEvent::Leave => self.b.borrow_mut().pointer = None,
            PointerEvent::Release(_) => {
                let mut b = self.b.borrow_mut();
                b.clicks += 1;
                log(&format!("bar click {} on {:?}", b.clicks, b.lit));
            }
            _ => {}
        }
        self.relight(now);
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn hovered(&self) -> Option<String> {
        self.b.borrow().lit.clone()
    }
    fn target_rect(&self, target: String) -> Option<Rect> {
        let b = self.b.borrow();
        let st = b.state.as_ref()?;
        bar_layout(st).into_iter().find(|(k, _, _)| *k == target).map(|(_, q, _)| q)
    }
    fn stash(&self) -> Vec<u8> {
        self.b.borrow().clicks.to_string().into_bytes()
    }
}

// The palette (manifest "palette"): one row with the count; picking it logs.
impl palette::Guest for Guest {
    fn entries() -> Vec<palette::Entry> {
        let count = S.with(|s| s.borrow().count);
        vec![palette::Entry {
            id: "count".into(),
            title: "Hello: windows seen".into(),
            detail: format!("{count} so far"),
            icon: "waving_hand".into(),
            parent: String::new(),
            query: false,
        }]
    }
    fn activate(id: String, _query: String) -> palette::Outcome {
        log(&format!("palette pick {id}"));
        palette::Outcome::None
    }
}

export!(Guest);
