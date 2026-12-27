//! The runtime test's lock screen (world `lock`): what it can do is said in the log, which ../harness.c reads.

wit_bindgen::generate!({
    path: "../../../../sdk/wit",
    world: "lock",
});

use exports::stillwater::plugin::{lock_screen, plugin};
use stillwater::plugin::draw::Canvas;
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Severity, Value};
use stillwater::plugin::{host, settings};

struct Guest;
struct Screen(String);

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        let set = settings::set("note", &Value::Text("typed".into())).is_err();
        let url = host::open_url("https://example.org/typed").is_err();
        host::log(Severity::Info, &format!("lock init refused set={set} url={url}"));
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(_id: u32) {}
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(_id: String, _args: Vec<String>) -> Result<String, String> {
        Err("none".into())
    }
}

impl lock_screen::Guest for Guest {
    type Screen = Screen;
}
impl lock_screen::GuestScreen for Screen {
    fn new(id: String, _host: Surface) -> Self {
        host::log(Severity::Info, &format!("screen {id}"));
        Screen(id)
    }
    fn frame(&self, _now: u64) {}
    fn paint(&self, _c: &Canvas) {
        host::log(Severity::Info, &format!("paint {}", self.0));
    }
    fn pointer(&self, _e: PointerEvent) -> bool {
        true
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn control(&self, _id: String, _v: ControlValue) {}
}

export!(Guest);
