//! Weathervane: an app part that runs in the background (docs/apps.md "Running in the background").
//!
//! The manifest's `"background": {"run": "interval", "everyMinutes": 30}` has the system start this app
//! every half hour with the arguments `--background interval` and no window. It asks Open-Meteo for the
//! weather, publishes it as a `weather` feed, and quits; a bar or a lock screen with `feeds.read` shows
//! it until the next run. With `"run": "always"` the same process stays and asks again on a timer.
//! Opened by the person, it shows its last reading in a window.

use std::cell::{Cell, RefCell};

wit_bindgen::generate!({
    path: "wit", // build-app.sh links ./wit to the SDK's WIT folder
    world: "standalone",
});

use exports::stillwater::plugin::{app, plugin};
use stillwater::plugin::draw::{Align, Canvas, TextStyle, Weight};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Point, Severity, Value};
use stillwater::plugin::{app_host, feeds, host, http, settings, storage, theme};

thread_local! {
    static REQUEST: Cell<u32> = Cell::new(0);
    static BACKGROUND: Cell<bool> = Cell::new(false); // a background run is on
    static ALWAYS: Cell<bool> = Cell::new(false); // and the system keeps it running
    static SURFACE: RefCell<Option<Surface>> = RefCell::new(None);
}

fn log(s: &str) {
    host::log(Severity::Info, s);
}

fn text(key: &str) -> String {
    match settings::get(key) {
        Some(Value::Text(t)) => t,
        _ => String::new(),
    }
}

/// Seconds between readings when the app is kept running.
fn every() -> u32 {
    match settings::get("every-seconds") {
        Some(Value::Integer(n)) => n as u32,
        _ => 900,
    }
}

/// Starts the request; `setting_changed("http:<id>")` says when it is done.
fn fetch() {
    let url = format!(
        "{}/v1/forecast?latitude={}&longitude={}&current=temperature_2m,relative_humidity_2m,is_day,weather_code",
        text("server"),
        text("latitude"),
        text("longitude")
    );
    let req = http::HttpRequest { method: "GET".into(), url, headers: vec![], body: vec![], timeout_ms: 20000 };
    match http::send(&req) {
        Ok(id) => REQUEST.with(|r| r.set(id)),
        Err(e) => done(&format!("no request: {e}")),
    }
}

/// One reading is over, well or not. An interval run ends here; a kept one asks again later.
fn done(what: &str) {
    log(what);
    if !BACKGROUND.with(|b| b.get()) {
        return;
    }
    if ALWAYS.with(|a| a.get()) {
        host::timer_start(every().saturating_mul(1000), false);
    } else {
        app_host::quit(); // done: don't wait for the 2 minutes
    }
}

/// The number after `"key":` inside `"current":{...}` (no JSON library, to keep the sample small).
fn number(body: &str, key: &str) -> Option<String> {
    let cur = &body[body.find("\"current\":")?..];
    let k = format!("\"{key}\":");
    let v = &cur[cur.find(&k)? + k.len()..];
    let end = v.find([',', '}'])?;
    Some(v[..end].trim().to_string())
}

/// A WMO weather code as the feed's `condition`.
fn condition(code: u32) -> &'static str {
    match code {
        0 | 1 => "clear",
        2 => "partly-cloudy",
        3 => "cloudy",
        45 | 48 => "fog",
        51..=55 => "drizzle",
        56 | 57 | 66 | 67 => "sleet",
        61..=65 | 80..=82 => "rain",
        71..=77 | 85 | 86 => "snow",
        95..=99 => "thunderstorm",
        _ => "unknown",
    }
}

fn publish(body: &str) -> Option<()> {
    let code: u32 = number(body, "weather_code")?.parse().ok()?;
    let mut d = vec![
        ("condition".to_string(), condition(code).to_string()),
        ("temperature".to_string(), number(body, "temperature_2m")?),
        ("place".to_string(), text("place")),
    ];
    if let Some(h) = number(body, "relative_humidity_2m") {
        d.push(("humidity".into(), h));
    }
    if let Some(day) = number(body, "is_day") {
        d.push(("night".into(), (day == "0").to_string()));
    }
    feeds::publish("weather", &d);
    let line = format!("{}: {}°, {}", text("place"), d[1].1, d[0].1);
    let _ = storage::set("last", line.as_bytes());
    Some(())
}

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(_id: u32) {
        fetch();
    }
    fn setting_changed(key: String, _v: Value) {
        let Some(id) = key.strip_prefix("http:").and_then(|n| n.parse::<u32>().ok()) else { return };
        if id != REQUEST.with(|r| r.get()) {
            return;
        }
        let said = match http::take(id) {
            Some(Ok(r)) if r.status == 200 => match publish(&String::from_utf8_lossy(&r.body)) {
                Some(()) => "published".into(),
                None => "an answer without the weather".into(),
            },
            Some(Ok(r)) => format!("the server said {}", r.status),
            Some(Err(e)) => format!("failed: {e}"),
            None => return,
        };
        SURFACE.with(|s| {
            if let Some(s) = &*s.borrow() {
                s.invalidate();
            }
        });
        done(&said);
    }
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        Err(format!("no command {id}"))
    }
}

impl app::Guest for Guest {
    type Window = Window;
    fn activate(_app_id: String, args: Vec<String>) {
        if args.iter().any(|a| a == "--background") {
            // The run's mode follows: "always" or "interval".
            BACKGROUND.with(|b| b.set(true));
            ALWAYS.with(|a| a.set(args.iter().any(|a| a == "always")));
        } else if let Err(e) = app_host::open_window("main") {
            log(&format!("no window: {e}"));
        }
        fetch();
    }
}

struct Window;
impl Drop for Window {
    fn drop(&mut self) {
        SURFACE.with(|s| s.borrow_mut().take());
    }
}
impl app::GuestWindow for Window {
    fn new(_window_id: String, host: Surface) -> Self {
        SURFACE.with(|s| *s.borrow_mut() = Some(host));
        Window
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        let e = c.extent();
        let last = storage::get("last").and_then(|b| String::from_utf8(b).ok()).unwrap_or("No reading yet".into());
        let color = theme::current_palette().on_surface;
        let st = TextStyle { size: 20.0, weight: Weight::Medium, color, align: Align::Center, max_width: Some(e.w), max_lines: 1 };
        c.text(&last, Point { x: 0.0, y: e.h / 2.0 - 12.0 }, st);
    }
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn control(&self, _id: String, _v: ControlValue) {}
    fn close_requested(&self) -> bool {
        true
    }
}

export!(Guest);
