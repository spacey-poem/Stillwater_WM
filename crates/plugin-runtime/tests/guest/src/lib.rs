//! The runtime test's plugin (world `shell`). Each export does something the C harness
//! (../harness.c) can observe through its callbacks; `run-command` triggers the rest.

use std::cell::RefCell;

wit_bindgen::generate!({
    path: "../../../../sdk/wit",
    world: "shell",
});

use exports::stillwater::plugin::{bar_style, bar_widget, desktop_widget, palette, plugin, wm_events};
use stillwater::plugin::bar_model::BarState;
use stillwater::plugin::draw::{Align, Canvas, Paint, Path, Radii, TextStyle, Weight};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Point, Rect, Severity, Value};
use stillwater::plugin::{controls, draw, host, launch, notify, settings, storage, wm};

fn log(s: &str) {
    host::log(Severity::Info, s);
}

const R0: Radii = Radii { tl: 0.0, tr: 0.0, br: 0.0, bl: 0.0 };

struct Guest;

impl plugin::Guest for Guest {
    fn init(stash: Option<Vec<u8>>) -> Result<(), String> {
        if stash.as_deref() == Some(b"fail") {
            return Err("asked to fail".into());
        }
        match stash {
            Some(s) => log(&format!("init stash={}", String::from_utf8_lossy(&s))),
            None => log("init"),
        }
        if let Some(Value::Integer(m)) = settings::get("minutes") {
            log(&format!("minutes={m}"));
        }
        let t = host::timer_start(1000, true);
        log(&format!("timer={t}"));
        log(&format!("windows={}", wm::windows().len()));
        Ok(())
    }

    fn stash() -> Vec<u8> {
        b"stash-v1".to_vec()
    }

    fn timer(id: u32) {
        log(&format!("tick {id}"));
    }

    fn setting_changed(key: String, v: Value) {
        log(&format!("setting {key}={v:?}"));
    }

    fn run_command(id: String, args: Vec<String>) -> Result<String, String> {
        let arg = |i: usize| args.get(i).cloned().unwrap_or_default();
        match id.as_str() {
            "echo" => Ok(args.join(" ")),
            "fail" => Err("command failed".into()),
            "float" => {
                let w: u64 = arg(0).parse().map_err(|_| "bad id")?;
                wm::set_floating(w, true).map(|_| "floated".into()).map_err(|e| format!("{e:?}"))
            }
            "focused" => Ok(format!("{:?}", wm::focused())),
            "rule" => wm::add_rule(
                &wm::RuleMatch { app_id: Some("calc*".into()), title: None },
                &wm::RuleEffect {
                    workspace_index: None,
                    output_name: None,
                    floating: Some(true),
                    size: None,
                    maximized: None,
                },
            )
            .map(|id| format!("rule {id}"))
            .map_err(|e| format!("{e:?}")),
            "launch" => launch::app(&arg(0)).map(|_| "launched".into()),
            "url" => host::open_url(&arg(0)).map(|_| "opened".into()),
            "notify" => Ok(format!("notified {}", notify::send("Hi", "body", None))),
            "storage" => {
                storage::set("a/../../b", b"value")?;
                let got = storage::get("a/../../b").ok_or("missing")?;
                let keys = storage::keys();
                storage::remove("a/../../b");
                Ok(format!("{} {:?} {}", String::from_utf8_lossy(&got), keys, storage::get("a/../../b").is_none()))
            }
            "storage-keep" => {
                storage::set("secret", b"plain-secret-value")?;
                Ok("kept".into())
            }
            "quota" => storage::set("big", &vec![0u8; 2 << 20]).map(|_| "stored".into()),
            "asset" => Ok(format!(
                "{} {}",
                draw::asset("icon.svg").map_or(0, |b| b.len()),
                draw::asset("../Cargo.toml").is_none()
            )),
            "set" => settings::set(&arg(0), &Value::Integer(arg(1).parse().unwrap_or(0))).map(|_| "set".into()),
            "clock" => {
                let (secs, off) = host::wall_clock();
                Ok(format!("{} {}", secs > 1_700_000_000, off.abs() <= 14 * 3600))
            }
            "spin" => loop {
                std::hint::black_box(());
            },
            "boom" => {
                let v: Vec<u8> = Vec::new();
                Ok(format!("{}", v[std::hint::black_box(3)]))
            }
            "eat" => {
                let v = vec![1u8; 512 << 20];
                Ok(format!("{}", v.len()))
            }
            _ => Err(format!("unknown command {id}")),
        }
    }
}

impl wm_events::Guest for Guest {
    fn window_opened(w: wm::Window) {
        log(&format!("opened {} {}", w.id, w.title));
    }
    fn window_closed(id: u64) {
        log(&format!("closed {id}"));
    }
    fn window_changed(w: wm::Window) {
        log(&format!("changed {} {:?}", w.id, w.state));
    }
    fn focus_changed(id: Option<u64>) {
        log(&format!("focus {id:?}"));
    }
    fn workspace_changed(active: u64) {
        log(&format!("workspace {active}"));
    }
}

fn style() -> TextStyle {
    TextStyle { size: 14.0, weight: Weight::Medium, color: 0xffffffff, align: Align::Start, max_width: None, max_lines: 1 }
}

// ---- bar widget --------------------------------------------------------------------------------

struct Popout {
    host: Surface,
    clicks: RefCell<u32>,
}

impl bar_widget::Guest for Guest {
    type Popout = Popout;
    fn get_face(widget_id: String) -> bar_widget::Face {
        bar_widget::Face { icon: "timer".into(), label: Some(format!("{widget_id} 25:00")), badge: None }
    }
}

impl bar_widget::GuestPopout for Popout {
    fn new(widget_id: String, host: Surface) -> Self {
        log(&format!("popout {widget_id}"));
        Popout { host, clicks: RefCell::new(0) }
    }
    fn frame(&self, now_ms: u64) {
        log(&format!("frame {}", now_ms > 0 || now_ms == 0));
    }
    fn paint(&self, c: &Canvas) {
        let e = c.extent();
        c.clear(0xff000000);
        c.rect(Rect { x: 0.0, y: 0.0, w: e.w, h: e.h }, R0, Paint { color: 0xff202020, stroke_width: 0.0 });
        let p = Path::new();
        p.move_to(Point { x: 0.0, y: 0.0 });
        p.line_to(Point { x: 10.0, y: 10.0 });
        p.cubic_to(Point { x: 1.0, y: 2.0 }, Point { x: 3.0, y: 4.0 }, Point { x: 5.0, y: 6.0 });
        p.close();
        c.path(&p, Paint { color: 0xffff0000, stroke_width: 2.0 });
        let t = style();
        let m = draw::measure_text("Focus", t);
        c.text(&format!("Focus {}", m.w), Point { x: 8.0, y: 20.0 }, style());
        c.icon("timer", Rect { x: 0.0, y: 0.0, w: 16.0, h: 16.0 }, Some(0xffffffff));
        controls::button(c, "go", Rect { x: 8.0, y: 40.0, w: 80.0, h: 32.0 }, "Start", None, controls::Emphasis::Filled);
        if let Ok(img) = draw::Image::from_rgba(1, 1, &[255, 0, 0, 255]) {
            c.image(&img, Rect { x: 0.0, y: 0.0, w: 1.0, h: 1.0 }, R0);
        }
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        matches!(e, PointerEvent::Press(_))
    }
    fn key(&self, e: KeyEvent) -> bool {
        log(&format!("key {} {:?}", e.sym, e.text));
        true
    }
    fn control(&self, id: String, v: ControlValue) {
        *self.clicks.borrow_mut() += 1;
        log(&format!("control {id} {v:?} {}", self.clicks.borrow()));
        self.host.invalidate();
    }
}

impl Drop for Popout {
    fn drop(&mut self) {
        log("popout dropped");
    }
}

// ---- desktop widget ------------------------------------------------------------------------------

struct Card {
    instance: u32,
    host: Surface,
}

impl desktop_widget::Guest for Guest {
    type Card = Card;
}

impl desktop_widget::GuestCard for Card {
    fn new(widget_id: String, instance: u32, host: Surface) -> Self {
        log(&format!("card {widget_id} {instance}"));
        Card { instance, host }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        c.glass(Rect { x: 0.0, y: 0.0, w: 10.0, h: 10.0 }, R0);
        c.text(&format!("card {}", self.instance), Point { x: 0.0, y: 0.0 }, style());
    }
    fn pointer(&self, _e: PointerEvent) -> bool {
        self.host.request_frame();
        false
    }
    fn control(&self, _id: String, _v: ControlValue) {}
}

// ---- bar style -----------------------------------------------------------------------------------

struct Bar {
    state: RefCell<Option<BarState>>,
}

impl bar_style::Guest for Guest {
    type Bar = Bar;
}

impl bar_style::GuestBar for Bar {
    fn new(style_id: String, _host: Surface, stash: Option<Vec<u8>>) -> Self {
        log(&format!("bar {style_id} stash={:?}", stash.map(|s| String::from_utf8_lossy(&s).into_owned())));
        Bar { state: RefCell::new(None) }
    }
    fn update(&self, state: BarState) {
        log(&format!(
            "bar update groups={} cells={} clock={} media={}",
            state.groups.len(),
            state.groups.iter().map(|g| g.cells.len()).sum::<usize>(),
            state.clock,
            state.media.as_ref().map_or("none".into(), |m| m.title.clone())
        ));
        *self.state.borrow_mut() = Some(state);
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        if let Some(s) = self.state.borrow().as_ref() {
            c.text(&s.clock, Point { x: 0.0, y: 0.0 }, style());
        }
    }
    fn pointer(&self, _e: PointerEvent) -> bool {
        true
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn hovered(&self) -> Option<String> {
        Some("clock".into())
    }
    fn target_rect(&self, target: String) -> Option<Rect> {
        (target == "clock").then_some(Rect { x: 100.0, y: 0.0, w: 60.0, h: 24.0 })
    }
    fn stash(&self) -> Vec<u8> {
        b"bar-stash".to_vec()
    }
}

// Two rows, one under the other; picking "open" asks for an app with the query as its arg.
impl palette::Guest for Guest {
    fn entries() -> Vec<palette::Entry> {
        let row = |id: &str, title: &str, parent: &str, query: bool| palette::Entry {
            id: id.into(),
            title: title.into(),
            detail: format!("detail of {id}"),
            icon: "search".into(),
            parent: parent.into(),
            query,
        };
        vec![row("open", "Open", "", true), row("child", "Child", "open", false)]
    }
    fn activate(id: String, query: String) -> palette::Outcome {
        log(&format!("palette {id} {query}"));
        if id == "open" {
            palette::Outcome::OpenApp(("notes".into(), vec!["find".into(), query]))
        } else {
            palette::Outcome::None
        }
    }
}

export!(Guest);
