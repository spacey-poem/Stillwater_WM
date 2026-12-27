//! See Cargo.toml. What it got is in its log lines (Settings' stderr): "<what>: ok" or "<what>: <why not>".
wit_bindgen::generate!({ path: "../../../../sdk/wit", world: "settings-ui" });

use exports::stillwater::plugin::{plugin, settings_page};
use stillwater::plugin::draw::Canvas;
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Rect, Severity, Value};
use stillwater::plugin::{bar_settings, controls, host, notify, storage};

struct Guest;
struct Page {
    hangs: bool,
    told: std::cell::Cell<bool>,
}

fn say(what: &str, r: Result<(), String>) {
    host::log(Severity::Info, &format!("{what}: {}", r.err().unwrap_or("ok".into())));
}
fn all(when: &str) {
    say(&format!("{when} url"), host::open_url("https://example.com/?window=secret"));
    say(&format!("{when} storage"), storage::set("k", b"v"));
    say(&format!("{when} notify"), if notify::send("title", "body", None) == 0 { Err("none".into()) } else { Ok(()) });
    say(&format!("{when} height"), bar_settings::set_thickness(60));
    say(&format!("{when} float"), bar_settings::set_floats(true));
}

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(_id: u32) {}
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(_id: String, _args: Vec<String>) -> Result<String, String> {
        Err(String::new())
    }
}
impl settings_page::Guest for Guest {
    type Page = Page;
}
impl settings_page::GuestPage for Page {
    fn new(id: String, _host: Surface) -> Self {
        Page { hangs: id == "hang", told: std::cell::Cell::new(false) }
    }
    fn height(&self, _width: f32) -> f32 {
        120.0
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        while self.hangs {
            std::hint::black_box(0);
        }
        if !self.told.replace(true) {
            all("unasked");
        }
        controls::button(c, "ask", Rect { x: 20.0, y: 40.0, w: 200.0, h: 40.0 }, "Ask", None, controls::Emphasis::Filled);
    }
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn control(&self, _id: String, _v: ControlValue) {
        all("asked");
    }
}
export!(Guest);
