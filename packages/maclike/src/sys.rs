//! What the system says (`system.read`, by part, kept until `setting-changed` says it changed) and what is asked
//! of it (`system.act`, taken only as the answer to a click, a drag, the wheel or a key in a popout of ours).
//! And what the tests ask: where a control is, what was asked last.

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::rc::{Rc, Weak};

use stillwater_egui::egui::{self, Rect};

use crate::stillwater::plugin::{host, system};
use crate::EguiSurface;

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
pub type Part = Rc<Vec<Item>>;

thread_local! {
    static PARTS: RefCell<HashMap<String, (Part, f64)>> = RefCell::new(HashMap::new());
    static OPEN: RefCell<Vec<Weak<EguiSurface>>> = const { RefCell::new(Vec::new()) };
    static MENUS: Cell<u32> = const { Cell::new(0) };
    // What the person just set, shown until the system says it is so (or a moment passes).
    static SET: RefCell<HashMap<String, (f32, f64)>> = RefCell::new(HashMap::new());
    static SPOTS: RefCell<String> = const { RefCell::new(String::new()) };
    static ASKED: RefCell<String> = const { RefCell::new(String::new()) };
}

pub fn seconds() -> f64 {
    host::now_ms() as f64 / 1000.0
}
pub fn part(name: &str) -> Part {
    timed(name).0
}
/// And when it was read (a player's position moves on from then).
pub fn timed(name: &str) -> (Part, f64) {
    if let Some(p) = PARTS.with(|p| p.borrow().get(name).cloned()) {
        return p;
    }
    let read = system::read(name).into_iter().map(|i| Item { id: i.id, fields: i.fields.into_iter().collect() }).collect();
    let p = (Rc::new(read), seconds());
    PARTS.with(|all| all.borrow_mut().insert(name.to_owned(), p.clone()));
    p
}

/// "system:<part>" changed: read again when next drawn, and drawn now where something is open.
pub fn changed(name: &str) {
    PARTS.with(|p| p.borrow_mut().remove(name));
    if name == "menu" {
        MENUS.with(|m| m.set(m.get() + 1));
    }
    OPEN.with(|o| o.borrow().iter().filter_map(Weak::upgrade).for_each(|s| s.invalidate()));
}
/// How often the menu changed: `menu-for` is answered by the next one.
pub fn menus() -> u32 {
    MENUS.with(Cell::get)
}

/// A popout came up: what was read for the last one may be long past.
pub fn opened(s: &Rc<EguiSurface>) {
    PARTS.with(|p| p.borrow_mut().clear());
    SET.with(|s| s.borrow_mut().clear());
    OPEN.with(|o| {
        let mut o = o.borrow_mut();
        o.retain(|w| w.strong_count() > 0);
        o.push(Rc::downgrade(s));
    });
}

pub fn act(action: &str, target: &str, value: f32) {
    let done = system::act(action, target, f64::from(value));
    ASKED.with(|a| *a.borrow_mut() = format!("{action} {value:.0} {}", if done { "done" } else { "refused" }));
}
/// The value to show for `key`: the one just set, until the system has it or it has had its time.
pub fn shown(key: &str, real: f32) -> f32 {
    let now = seconds();
    SET.with(|s| match s.borrow().get(key) {
        Some((v, until)) if now < *until && (*v - real).abs() > 0.5 => *v,
        _ => real,
    })
}
pub fn set(key: &str, value: f32) {
    SET.with(|s| s.borrow_mut().insert(key.to_owned(), (value, seconds() + 1.5)));
}
pub fn level(key: &str, action: &str, target: &str, value: f32) {
    set(key, value);
    act(action, target, value);
}
pub fn switch(key: &str, on: bool) {
    level(key, key, "", f32::from(u8::from(on)));
}
pub fn is_on(key: &str, real: bool) -> bool {
    shown(key, f32::from(u8::from(real))) > 0.5
}

/// Where something can be clicked (what of it shows).
pub fn spot(ui: &egui::Ui, name: &str, r: Rect) {
    let r = r.intersect(ui.clip_rect());
    if r.is_positive() {
        SPOTS.with(|s| s.borrow_mut().push_str(&format!("{name}={:.0},{:.0} ", r.center().x, r.center().y)));
    }
}
pub fn forget_spots() {
    SPOTS.with(|s| s.borrow_mut().clear());
}
pub fn report() -> String {
    format!("last act: {}\nspots {}", ASKED.with(|s| s.borrow().clone()), SPOTS.with(|s| s.borrow().clone()))
}

// ---- days (the proleptic Gregorian calendar; H. Hinnant's) ----

pub const MONTHS: [&str; 12] = ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"];
pub const DAYS: [&str; 7] = ["Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"];

/// Days since the epoch.
pub fn day_number(y: i64, m: i64, d: i64) -> i64 {
    let y = if m <= 2 { y - 1 } else { y };
    let era = y.div_euclid(400);
    let yoe = y - era * 400;
    let doy = (153 * (m + if m > 2 { -3 } else { 9 }) + 2) / 5 + d - 1;
    era * 146_097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719_468
}
pub fn date_of(n: i64) -> (i64, i64, i64) {
    let z = n + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    (yoe + era * 400 + i64::from(m <= 2), m, doy - (153 * mp + 2) / 5 + 1)
}
/// "2026-12-22"; the far past for anything else.
pub fn parse_day(s: &str) -> i64 {
    let v: Vec<i64> = s.splitn(3, '-').map(|v| v.parse().unwrap_or(0)).collect();
    if v.len() == 3 && v[1] > 0 { day_number(v[0], v[1], v[2]) } else { i64::MIN }
}
pub fn today() -> i64 {
    let (s, off) = host::wall_clock();
    (s + i64::from(off)).div_euclid(86_400)
}
pub fn weekday(n: i64) -> &'static str {
    DAYS[(n + 3).rem_euclid(7) as usize] // the epoch was a Thursday
}
/// "1 h 5 min", "12 min", "40 s".
pub fn span(s: i64) -> String {
    match s {
        s if s >= 3600 => format!("{} h {} min", s / 3600, s % 3600 / 60),
        s if s >= 60 => format!("{} min", (s + 59) / 60),
        s => format!("{s} s"),
    }
}
