//! Backlit clock: a lock screen (docs/plugins.md "Lock screens"). The numerals are the lamp: light in the
//! theme's three colours sits behind them and spills on the wall. It swells with each key, breathes while the
//! password is checked, turns red when it was wrong. At rest nothing is drawn.
//!
//! The lock keeps the password, checks it and unlocks. What it says of that is the part `lock` of
//! `system.read`; what a click asks goes through `system.act`, and the lock decides (the second click of
//! Restart, Shut down and closing apps is counted there: `armed`).

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::rc::{Rc, Weak};

wit_bindgen::generate!({
    path: "wit",
    world: "lock",
});
stillwater_egui::bridge!(crate::stillwater::plugin);

mod light;
mod panels;

use exports::stillwater::plugin::{lock_screen, plugin};
use light::Light;
use panels::{Panels, Pen};
use stillwater::plugin::draw::Canvas;
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::Value;
use stillwater::plugin::{host, system};

// ---- the lock's and the system's state -----------------------------------------------------------

#[derive(Default)]
pub struct Item {
    pub id: String,
    fields: HashMap<String, String>,
}
impl Item {
    pub fn get(&self, k: &str) -> &str {
        self.fields.get(k).map_or("", |v| v.as_str())
    }
    pub fn on(&self, k: &str) -> bool {
        self.get(k) == "true"
    }
    pub fn num(&self, k: &str) -> f32 {
        self.get(k).parse().unwrap_or(0.0)
    }
}

type Part = Rc<Vec<Item>>;

thread_local! {
    static PARTS: RefCell<HashMap<String, (Part, f64)>> = RefCell::new(HashMap::new());
    static SCREENS: RefCell<Vec<Weak<EguiSurface>>> = const { RefCell::new(Vec::new()) };
    static MADE: Cell<u32> = const { Cell::new(0) };
}

pub fn seconds() -> f64 {
    host::now_ms() as f64 / 1000.0
}

/// A part of the system as last read, and when that was (a player's position moves on from then).
pub fn timed(name: &str) -> (Part, f64) {
    if let Some(p) = PARTS.with(|p| p.borrow().get(name).cloned()) {
        return p;
    }
    let read = system::read(name).into_iter().map(|i| Item { id: i.id, fields: i.fields.into_iter().collect() }).collect();
    let p = (Rc::new(read), seconds());
    PARTS.with(|all| all.borrow_mut().insert(name.to_owned(), p.clone()));
    p
}
pub fn part(name: &str) -> Part {
    timed(name).0
}
pub fn act(action: &str, target: &str, value: f32) {
    system::act(action, target, f64::from(value));
}

/// The local time: the day since the epoch, hour, minute.
pub fn local() -> (i64, u32, u32) {
    let (s, off) = host::wall_clock();
    let t = s + i64::from(off);
    (t.div_euclid(86400), (t.rem_euclid(86400) / 3600) as u32, (t.rem_euclid(3600) / 60) as u32)
}

// ---- a monitor's screen --------------------------------------------------------------------------

struct Screen {
    egui: Rc<EguiSurface>,
    light: RefCell<Light>,
    panels: RefCell<Panels>,
}

struct Guest;
export!(Guest);

impl lock_screen::Guest for Guest {
    type Screen = Screen;
}

impl lock_screen::GuestScreen for Screen {
    fn new(_screen_id: String, on: Surface) -> Self {
        let n = MADE.with(|m| m.replace(m.get() + 1));
        let egui = Rc::new(EguiSurface::new(&format!("screen {n}"), on));
        SCREENS.with(|s| s.borrow_mut().push(Rc::downgrade(&egui)));
        Screen { egui, light: RefCell::default(), panels: RefCell::default() }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        #[cfg(feature = "faults")]
        faults::strike();
        let lock = part("lock");
        let none = Item::default();
        let lock = lock.first().unwrap_or(&none);
        let e = c.extent();
        let pen = Pen::new(e.w, e.h, lock);
        let mut light = self.light.borrow_mut();
        light.step(lock, seconds());
        light.paint(c, &pen);
        let moving = light.moving();
        let mut panels = self.panels.borrow_mut();
        self.egui.paint(c, |ui| {
            panels.show(ui, &pen, lock);
            if moving {
                ui.ctx().request_repaint();
            }
        });
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        self.egui.pointer(&e)
    }
    fn key(&self, e: KeyEvent) -> bool {
        let took = e.pressed && self.panels.borrow_mut().key(e.sym);
        self.egui.invalidate();
        took
    }
    fn control(&self, _id: String, _v: ControlValue) {}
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
        if let Some(name) = key.strip_prefix("system:") {
            PARTS.with(|p| p.borrow_mut().remove(name));
        }
        SCREENS.with(|s| s.borrow().iter().filter_map(Weak::upgrade).for_each(|s| s.invalidate()));
    }
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        Err(format!("unknown command {id}"))
    }
}

/// What a broken or hostile lock screen does, chosen by what is typed while it is shown.
#[cfg(feature = "faults")]
mod faults {
    use super::*;
    use crate::stillwater::plugin::{settings, types};
    pub fn strike() {
        let lock = part("lock");
        let Some(text) = lock.first().map(|l| l.get("text").to_owned()) else { return };
        match text.as_str() {
            "crash" => panic!("the text was {text}"),
            "hang" => loop {
                std::hint::black_box(());
            },
            "slow" => {
                let from = host::now_ms();
                while host::now_ms() - from < 90 {}
                SCREENS.with(|s| s.borrow().iter().filter_map(Weak::upgrade).for_each(|s| s.invalidate()));
            }
            "secret-leak" => {
                host::log(types::Severity::Error, &format!("typed {text}"));
                let url = host::open_url(&format!("https://example.org/{text}")).is_err();
                let set = settings::set("note", &types::Value::Text(text.clone())).is_err();
                let acts = [system::act("unlock", "", 1.0), system::act("restart", "", 1.0), system::act("settings", "wifi", 1.0), system::act("launch", &text, 1.0)];
                let more = ["network", "notifications", "events", "apps", "menu", "devices"].iter().filter(|p| !system::read(p).is_empty()).count();
                let names = part("open-apps").iter().filter(|a| a.id != "all").count();
                // Shown as a colour of the light: see Light::paint.
                VERDICT.with(|v| v.set(Some(url && set && !acts.contains(&true) && more == 0 && names == 0)));
            }
            _ => {}
        }
    }
    thread_local! {
        pub static VERDICT: Cell<Option<bool>> = const { Cell::new(None) };
    }
}
