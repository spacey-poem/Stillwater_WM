//! What stands on the light: the clock, the field, the accounts, what plays, the menus. One frame of one monitor, and what a
//! press on it means. Where things go is the look's (its layout); what they are and what they do is here, the same in every look.
//!
//! Nothing here unlocks, and nothing here has the password: it says what was pressed, and the lock decides.

use std::collections::HashMap;
use std::rc::Rc;

use zeroize::Zeroizing;

use crate::light::{Backdrop, ClockShape};
use crate::look::{Align, Anchor, ClockStyle, Drives, Item as Place, Look, Rgb, TextStyle};
use crate::paint::{rect, Canvas, Glyph, Image, Rect};
use crate::text::{style, Style, Text};

const TRACKS: usize = 4; // of the queue, in view
const APPS: usize = 6; // of the open apps, in view
const TAU: f32 = std::f32::consts::TAU;

// ---- what the lock says --------------------------------------------------------------------------

#[derive(Default, Clone)]
pub struct Item {
    pub id: String,
    pub f: HashMap<String, String>,
}
impl Item {
    pub fn get(&self, k: &str) -> &str {
        self.f.get(k).map_or("", |v| v.as_str())
    }
    pub fn on(&self, k: &str) -> bool {
        self.get(k) == "true"
    }
    pub fn num(&self, k: &str) -> f32 {
        self.get(k).parse().ok().filter(|v: &f32| v.is_finite()).unwrap_or(0.0)
    }
    pub fn set(&mut self, k: &str, v: &str) {
        self.f.insert(k.into(), v.into());
    }
}
#[derive(Default)]
pub struct State {
    pub lock: Item,
    /// The typed text, only while the eye is open.
    pub text: Zeroizing<String>,
    pub accounts: Vec<Item>,
    pub players: Vec<Item>,
    pub players_ms: u64, // CLOCK_MONOTONIC when their positions were read
    pub next: Vec<Item>,
    pub battery: Item,
    pub apps: Vec<Item>,
    pub art: HashMap<String, Rc<Image>>,
}

#[derive(Clone, PartialEq, Debug)]
pub enum Id {
    Ground, // a menu's own: a press there does nothing
    Power,
    Switch,
    Apps,
    Row(usize),
    Eye,
    Field,
    Account(String),
    Media(&'static str),
    Seek,
    Queue,
    Track(String),
    Small(String), // close-all, close-app ID
    Unlock,
    Card(String),
    Back,
}
#[derive(Clone)]
pub struct Hit {
    pub r: Rect,
    pub id: Id,
}

/// (action, target, value)
pub type Act = (String, String, f32);

#[derive(Clone, Copy, PartialEq, Default)]
enum Menu {
    #[default]
    None,
    Power,
    Apps,
}

/// One monitor's: its open menu, where its lists are, how its light is.
#[derive(Default)]
pub struct Ui {
    pub hits: Vec<Hit>,
    pub at: Option<(f32, f32)>, // the pointer
    menu: Menu,
    row: Option<usize>,
    pub main: bool, // the monitor the power key's menu comes up on
    queue: bool,
    from: usize,
    first: usize,
    seeking: Option<f32>,
    lists: [(Rect, usize); 2], // apps, tracks: where, and the most they can be scrolled
    bar: (Rect, f32, String),  // the seek bar: where, how long the track is, the player
    seen: Option<(i32, i32, i32)>, // presses, tries, power-key
    now: f64,
    wrong_at: f64,
    key_at: f64,
    dot_at: f64,
    dots: usize,
    breath: f64,
    left: f32,
    d: Drives,
    busy: f32,
}

/// The last only where there is a login screen to go to (`can-switch`).
const POWER: [(&str, Glyph, &str); 5] = [
    ("suspend", Glyph::Sleep, "Sleep"),
    ("screen-off", Glyph::ScreenOff, "Turn off the screen"),
    ("restart", Glyph::Restart, "Restart"),
    ("shut-down", Glyph::Power, "Shut down"),
    ("switch-user", Glyph::People, "Switch user"),
];
fn act(a: &str, to: &str, v: f32) -> Vec<Act> {
    vec![(a.into(), to.into(), v)]
}

impl Ui {
    fn over(&self) -> Option<&Id> {
        let (x, y) = self.at?;
        self.hits.iter().rev().find(|h| h.r.has(x, y)).map(|h| &h.id)
    }
    fn open(&mut self, m: Menu) {
        self.menu = m;
        self.row = None;
    }
    pub fn close(&mut self) {
        self.open(Menu::None);
    }
    pub fn menu_open(&self) -> bool {
        self.menu != Menu::None
    }
    /// Which menu is open and the entry the keys are on, from 1 (0: none yet): the lock has it said to somebody who can't see it.
    pub fn menu_row(&self) -> (&'static str, usize) {
        let row = self.row.map_or(0, |r| r + 1);
        match self.menu {
            Menu::None => ("", 0),
            Menu::Power => ("power", row),
            Menu::Apps => ("apps", row),
        }
    }
    /// It is seen again: what was counted meanwhile happened to another.
    pub fn back(&mut self) {
        self.close();
        self.seen = None;
    }
    fn rows(&self, s: &State) -> usize {
        match self.menu {
            Menu::Power => POWER.len() - usize::from(!s.lock.on("can-switch")),
            Menu::Apps => 2,
            Menu::None => 0,
        }
    }
    fn pick(&mut self, row: usize) -> Vec<Act> {
        match self.menu {
            Menu::Power if row < POWER.len() => {
                if row != 2 && row != 3 {
                    self.open(Menu::None);
                }
                act(POWER[row].0, "", 1.0)
            }
            Menu::Apps if row == 0 => {
                self.open(Menu::None);
                act("show-apps", "", 1.0)
            }
            Menu::Apps => act("close-all", "", 1.0),
            _ => Vec::new(),
        }
    }
    /// A key the lock had no use for: the menus'.
    pub fn key(&mut self, sym: u32, s: &State) -> Vec<Act> {
        let n = self.rows(s);
        if n == 0 {
            return Vec::new();
        }
        match sym {
            0xff52 => self.row = Some(self.row.map_or(n - 1, |r| (r + n - 1) % n)),
            0xff54 => self.row = Some(self.row.map_or(0, |r| (r + 1) % n)),
            0xff1b => self.open(Menu::None),
            0xff0d | 0xff8d => {
                if let Some(r) = self.row {
                    return self.pick(r);
                }
            }
            _ => {}
        }
        Vec::new()
    }
    /// The pointer went somewhere. True: something looks different for it.
    pub fn moved(&mut self, to: Option<(f32, f32)>) -> bool {
        let was = self.over().cloned();
        self.at = to;
        if let (Some(_), Some((x, _))) = (self.seeking, to) {
            self.seeking = Some(self.along(x));
            return true;
        }
        self.over() != was.as_ref()
    }
    pub fn hovered_card(&self) -> Option<String> {
        match self.over() {
            Some(Id::Card(uid)) => Some(uid.clone()),
            _ => None,
        }
    }
    fn along(&self, x: f32) -> f32 {
        ((x - self.bar.0.x) / self.bar.0.w.max(1.0)).clamp(0.0, 1.0) * self.bar.1
    }
    pub fn wheel(&mut self, dy: f32) -> bool {
        let Some((x, y)) = self.at else { return false };
        let step = |at: &mut usize, most: usize| {
            let was = *at;
            *at = if dy > 0.0 { (*at + 1).min(most) } else { at.saturating_sub(1) };
            *at != was
        };
        let [apps, tracks] = self.lists;
        if dy == 0.0 {
            false
        } else if apps.0.has(x, y) {
            step(&mut self.from, apps.1)
        } else if tracks.0.has(x, y) {
            step(&mut self.first, tracks.1)
        } else {
            false
        }
    }
    pub fn release(&mut self) -> Vec<Act> {
        self.seeking.take().map_or(Vec::new(), |to| act("seek", &self.bar.2.clone(), to))
    }
    pub fn press(&mut self, s: &State) -> Vec<Act> {
        let id = self.over().cloned();
        if self.menu != Menu::None && !matches!(id, Some(Id::Ground | Id::Row(_) | Id::Power | Id::Apps | Id::Switch)) {
            self.open(Menu::None); // a press anywhere else puts it away
            return Vec::new();
        }
        let toggle = |ui: &mut Ui, m: Menu| ui.open(if ui.menu == m { Menu::None } else { m });
        let player = s.players.first().map_or("", |p| p.id.as_str());
        match id {
            Some(Id::Power) => toggle(self, Menu::Power),
            Some(Id::Apps) => toggle(self, Menu::Apps),
            Some(Id::Switch) => {
                self.open(Menu::None);
                return act("switch-user", "", 1.0);
            }
            Some(Id::Row(i)) => return self.pick(i),
            Some(Id::Eye) => return act("reveal", "", 1.0),
            Some(Id::Field) => return act("field", "", 1.0),
            Some(Id::Account(uid)) => return act("pick-account", &uid, 1.0),
            Some(Id::Media(what)) => return act(what, player, 1.0),
            Some(Id::Seek) => self.seeking = self.at.map(|(x, _)| self.along(x)),
            Some(Id::Queue) => (self.queue, self.first) = (!self.queue, 0),
            Some(Id::Track(t)) => return act("play-item", &t, 1.0),
            Some(Id::Small(what)) => {
                let (a, to) = what.split_once(' ').unwrap_or((&what, ""));
                return act(a, to, 1.0);
            }
            Some(Id::Unlock) => return act("unlock", "", 1.0),
            Some(Id::Card(uid)) => return act("page-pick", &uid, 1.0),
            Some(Id::Back) => return act("page-back", "", 1.0),
            Some(Id::Ground) | None => {}
        }
        Vec::new()
    }

    /// Time goes on. Answered: when to draw again (0: the next frame), if at all.
    pub fn step(&mut self, s: &State, look: &Look, now: f64) -> Option<f64> {
        let l = &s.lock;
        let dt = if self.now > 0.0 { (now - self.now).clamp(0.0, 0.1) as f32 } else { 0.0 };
        let m = &look.motion;
        let seen = (l.num("presses") as i32, l.num("tries") as i32, l.num("power-key") as i32);
        let first = self.seen.is_none();
        if let Some(was) = self.seen {
            if was.0 != seen.0 {
                self.key_at = now;
            }
            if was.1 != seen.1 {
                self.wrong_at = now;
            }
            if was.2 != seen.2 && self.main {
                self.open(Menu::Power);
                self.row = Some(0);
            }
        }
        self.seen = Some(seen);
        let n = l.num("length") as usize;
        if n != self.dots {
            self.dot_at = now;
            self.dots = n;
        }
        let phase = l.get("phase");
        let (busy, leaving) = (phase == "checking", phase == "unlocking");
        if leaving {
            self.menu = Menu::None;
        }
        let to = |a: f32, b: f32, time: f32| if (b - a).abs() < 0.004 { b } else { a + (b - a) * (1.0 - (-dt / time).exp()) };
        let typed = (n as f32 / m.typed_full).min(1.0);
        self.d.typed = if first { typed } else { to(self.d.typed, typed, m.typed_time) };
        self.busy = to(self.busy, if busy { 1.0 } else { 0.0 }, 0.125);
        self.breath = if self.busy > 0.0 { self.breath + dt as f64 } else { 0.0 };
        self.d.checking = self.busy;
        self.d.breath = self.busy * (0.5 - 0.5 * (self.breath as f32 * TAU / m.breath).cos());
        let since = |at: f64| if at > 0.0 { (now - at) as f32 } else { f32::MAX };
        self.d.key = (1.0 - since(self.key_at) / m.key_fade).max(0.0);
        let red = since(self.wrong_at);
        self.d.wrong = if red < 0.12 { (red / 0.12).max(0.02) } else { (1.0 - (red - m.wrong_hold) / m.wrong_fade).clamp(0.0, 1.0) };
        self.d.leaving = if leaving { (self.d.leaving + dt / m.leaving).min(1.0) } else { 0.0 };
        self.left = if leaving { (self.left + dt / 0.25).min(1.0) } else { 0.0 };
        self.now = now;

        let uses = |f: fn(&crate::look::Drive) -> f32| look.layers.iter().any(|x| f(&x.opacity) != 0.0);
        let moving = (self.d.typed != typed && uses(|o| o.typed))
            || (self.d.key > 0.0 && uses(|o| o.key))
            || self.d.wrong > 0.0
            || (self.busy > 0.0 && uses(|o| o.checking.abs() + o.breath.abs()))
            || self.busy != if busy { 1.0 } else { 0.0 }
            || (leaving && (self.d.leaving < 1.0 || self.left < 1.0))
            || since(self.dot_at) < 0.2
            || since(self.wrong_at) < 0.5;
        if moving {
            return Some(0.0);
        }
        let plays = s.players.first().is_some_and(|p| p.on("playing") && p.num("length") > 0.0) && phase != "unlocking";
        plays.then_some(1.0)
    }
}

// ---- a frame -------------------------------------------------------------------------------------

struct Pen<'a> {
    c: &'a mut Canvas,
    t: &'a Text,
    look: &'a Look,
    hits: Vec<Hit>,
    over: Option<Id>,
    /// A card's picture: nothing of it can be pressed.
    small: bool,
}
#[derive(Clone, Copy, PartialEq)]
enum To {
    Left,
    Mid,
    Right,
}

impl Pen<'_> {
    /// One line, its capitals centred on `y`, cut at `width`. How wide it is.
    #[allow(clippy::too_many_arguments)]
    fn text(&mut self, say: &str, x: f32, y: f32, s: Style, width: f32, c: Rgb, a: f32, to: To) -> f32 {
        if say.is_empty() || width < 8.0 {
            return 0.0;
        }
        let run = self.t.line(say, &s, self.c.scale, width);
        let left = match to {
            To::Left => x,
            To::Mid => x - run.w / 2.0,
            To::Right => x - run.w,
        };
        self.c.mask(&run.mask, left, y + s.px * 0.357, c, a);
        run.w
    }
    fn glyph(&mut self, g: Glyph, x: f32, y: f32, side: f32, c: Rgb, a: f32) {
        let m = self.t.glyph(g, side * self.c.scale);
        self.c.mask(&m, x, y, c, a);
    }
    fn panel(&mut self, r: Rect, k: f32, a: f32) {
        let s = &self.look.style;
        self.c.fill(r, k, s.panel, a);
        self.c.ring(r, k, 1.0, s.line, s.line_opacity);
    }
    fn hit(&mut self, r: Rect, id: Id) -> bool {
        let over = !self.small && self.over.as_ref() == Some(&id);
        self.hits.push(Hit { r, id });
        over
    }
}

fn strong(px: f32) -> Style {
    style(px, 600.0)
}
fn plain(px: f32) -> Style {
    style(px, 400.0)
}

/// The clock where it goes: its digits (or line) on their baselines, logical px.
struct Clock {
    parts: Vec<(String, f32, f32)>,
    s: Style,
    bounds: Rect,
}
fn clock_size(t: &Text, look: &Look, say: &str) -> (Style, f32, f32) {
    let c: &TextStyle = &look.clock;
    let mut s = Style { px: c.size, weight: c.weight, stretch: c.stretch };
    match c.style {
        ClockStyle::Line => {
            let w = t.wide(say, &s).max(1.0);
            if w > c.max_width {
                s.px *= c.max_width / w;
            }
            (s, t.wide(say, &s), s.px * 1.3)
        }
        ClockStyle::Stacked => {
            let cell = (0..10).map(|d| t.wide(&d.to_string(), &s)).fold(1.0, f32::max) * 0.96;
            let mut w = cell * 2.0;
            if w > c.max_width {
                s.px *= c.max_width / w;
                w = c.max_width;
            }
            (s, w, s.px * 0.84 + t.digit_height(&s))
        }
    }
}
fn clock_at(t: &Text, look: &Look, say: &str, r: Rect) -> Clock {
    let (s, _, _) = clock_size(t, look, say);
    let cap = t.digit_height(&s);
    if look.clock.style == ClockStyle::Line {
        let y = r.y + r.h / 2.0 + cap / 2.0;
        return Clock { parts: vec![(say.into(), r.x, y)], s, bounds: rect(r.x, y - cap, r.w, cap) };
    }
    let (h, m) = say.split_once(':').unwrap_or((say, ""));
    let digits: Vec<char> = format!("{h:0>2}{m:0>2}").chars().take(4).collect();
    let cell = r.w / 2.0;
    let parts = digits
        .iter()
        .enumerate()
        .map(|(i, c)| {
            let d = c.to_string();
            let own = t.wide(&d, &s);
            (d, r.x + cell * (i % 2) as f32 + (cell - own) / 2.0, r.y + cap + s.px * 0.84 * (i / 2) as f32)
        })
        .collect();
    Clock { parts, s, bounds: r }
}
impl Clock {
    fn shape(&self, t: &Text, scale: f32) -> ClockShape {
        let parts = self.parts.iter().map(|(d, x, y)| (t.line(d, &self.s, scale, f32::MAX).mask, (x * scale).round(), (y * scale).round())).collect();
        ClockShape { parts, bounds: self.bounds }
    }
}

struct Placed {
    item: Place,
    r: Rect,
    align: Align,
}

/// How large each thing is in this state, and so where all of it goes.
fn arrange(t: &Text, look: &Look, s: &State, ui: &Ui, small: bool) -> Vec<Placed> {
    let (w, h, em) = (look.m.w, look.m.h, look.m.unit);
    let open = s.lock.get("phase") == "open";
    let tracks = if ui.queue { s.next.len().min(TRACKS) } else { 0 };
    let mut out = Vec::new();
    for st in &look.layout {
        let width = st.width.map(|v| v.px(&look.m)).unwrap_or(w * 0.94).clamp(60.0, w);
        let gap = st.gap.px(&look.m).clamp(0.0, h * 0.2);
        let mut all: Vec<(Place, f32, f32)> = Vec::new();
        let mut later = 0.0; // what may open mustn't move what is over it
        for i in &st.items {
            let (iw, ih) = match i {
                Place::Clock => {
                    let (_, cw, ch) = clock_size(t, look, s.lock.get("clock"));
                    (cw, ch)
                }
                Place::Date => (width, look.date.size * 1.3),
                Place::Title if !open && !s.lock.get("title").is_empty() => (width, look.title.size * 1.3),
                Place::Accounts if !open && s.accounts.len() > 1 => (width, em * 2.9),
                Place::Field if open => (width, em * (3.0 + 3.0 * s.apps.iter().filter(|a| a.id != "all").count().clamp(1, APPS) as f32 + 4.6)),
                Place::Field => (width.min(em * 23.0), (em * 3.5).max(44.0)),
                Place::Message if !open => (width, em * 1.3),
                Place::Media if !s.players.is_empty() && !small => {
                    later = tracks as f32 * em * 2.1;
                    (width, em * 6.6 + if s.next.is_empty() { 0.0 } else { em * 2.0 } + later)
                }
                _ => continue,
            };
            all.push((*i, iw, ih));
        }
        if all.is_empty() {
            continue;
        }
        let total: f32 = all.iter().map(|i| i.2).sum::<f32>() + gap * (all.len() - 1) as f32;
        let (x, y) = (st.at[0].px(&look.m), st.at[1].px(&look.m));
        let top = match st.anchor {
            Anchor::Top => y,
            Anchor::Middle => y - (total - later) / 2.0,
            Anchor::Bottom => y - total,
            Anchor::First => y - all[0].2 / 2.0,
        };
        let mut y = top.min(h - look.edge * 0.5 - total).max(look.edge * 0.5);
        let wide = if st.width.is_some() { width } else { all.iter().map(|i| i.1).fold(0.0, f32::max) };
        let left = match st.from.unwrap_or(st.align) {
            Align::Left => x,
            Align::Center => x - wide / 2.0,
            Align::Right => x - wide,
        };
        let left = left.min(w - wide).max(0.0);
        for (item, iw, ih) in all {
            let at = match st.align {
                Align::Left => left,
                Align::Center => left + (wide - iw) / 2.0,
                Align::Right => left + wide - iw,
            };
            out.push(Placed { item, r: rect(at, y, iw, ih), align: st.align });
            y += ih + gap;
        }
    }
    out
}

/// What is kept of a monitor between its frames: the light behind it, for this clock.
#[derive(Default)]
pub struct Kept {
    light: Option<(String, Backdrop)>,
}

/// A frame of somebody's lock screen, onto all of `c`.
#[allow(clippy::too_many_arguments)]
pub fn draw(c: &mut Canvas, t: &Text, look: &Look, s: &State, ui: &mut Ui, kept: &mut Kept, now_ms: u64, small: bool) {
    let scale = c.scale;
    let places = arrange(t, look, s, ui, small);
    let clock = places.iter().find(|p| p.item == Place::Clock).map(|p| clock_at(t, look, s.lock.get("clock"), p.r));
    behind(c, t, look, clock.as_ref(), s.lock.get("clock"), &ui.d, kept, scale);
    let over = ui.over().cloned();
    let stay = 1.0 - ui.left;
    let mut p = Pen { c, t, look, hits: Vec::new(), over, small };
    if let Some(k) = &clock {
        for (d, x, y) in &k.parts {
            let run = p.t.line(d, &k.s, scale, f32::MAX);
            p.c.mask(&run.mask, *x, *y, look.clock.color, look.clock.opacity);
        }
    }
    p.c.alpha = stay;
    ui.lists = Default::default();
    ui.bar.0 = Rect::default();
    let open = s.lock.get("phase") == "open";
    for i in &places {
        match i.item {
            Place::Clock => {}
            Place::Date => {
                let half = s.lock.get("half");
                let say = if half.is_empty() { s.lock.get("date").to_owned() } else { format!("{} · {half}", s.lock.get("date")) };
                words(&mut p, &say, i, &look.date);
            }
            Place::Title => words(&mut p, s.lock.get("title"), i, &look.title),
            Place::Accounts => accounts(&mut p, s, i),
            Place::Field if open => apps(&mut p, s, ui, i.r),
            Place::Field => field(&mut p, s, ui, i.r),
            Place::Message => message(&mut p, s, i),
            Place::Media => media(&mut p, s, ui, i.r, now_ms),
        }
    }
    if !small {
        status(&mut p, s);
        corner(&mut p, s, ui, false);
    }
    p.c.alpha = 1.0;
    ui.hits = p.hits;
    if ui.seeking.is_some() && ui.bar.0.w == 0.0 {
        ui.seeking = None;
    }
}

#[allow(clippy::too_many_arguments)]
fn behind(c: &mut Canvas, t: &Text, look: &Look, clock: Option<&Clock>, say: &str, d: &Drives, kept: &mut Kept, scale: f32) {
    let none = || ClockShape { parts: Vec::new(), bounds: rect(0.0, 0.0, look.m.w, look.m.h) };
    let lit = look.layers.iter().any(|l| matches!(l.shape, Some(crate::look::Shape::Clock)) || l.color.over == crate::look::Over::Clock);
    let of = if lit { format!("{say} {:?}", clock.map(|c| c.bounds)) } else { String::new() };
    if kept.light.as_ref().is_none_or(|(k, _)| *k != of) {
        let shape = clock.filter(|_| lit).map_or_else(none, |k| k.shape(t, scale));
        kept.light = Some((of, Backdrop::new(look, c.w, c.h, scale, &shape)));
    }
    if let Some((_, b)) = &mut kept.light {
        c.px.copy_from_slice(b.at(look, d, scale, clock.map_or(rect(0.0, 0.0, look.m.w, look.m.h), |k| k.bounds)));
        if d.wrong <= 0.0 {
            b.rest();
        }
    }
}

fn words(p: &mut Pen, say: &str, i: &Placed, s: &TextStyle) {
    let (x, to) = match i.align {
        Align::Left => (i.r.x + p.look.m.unit * 0.2, To::Left),
        Align::Center => (i.r.mid().0, To::Mid),
        Align::Right => (i.r.right() - p.look.m.unit * 0.2, To::Right),
    };
    p.text(say, x, i.r.mid().1, Style { px: s.size, weight: s.weight, stretch: s.stretch }, i.r.w, s.color, s.opacity, to);
}

fn accounts(p: &mut Pen, s: &State, i: &Placed) {
    let (em, st) = (p.look.m.unit, p.look.style.clone());
    let all: Vec<(&Item, f32)> = s.accounts.iter().take(8).map(|a| (a, p.t.wide(a.get("name"), &strong(em)).min(em * 10.0) + em * 3.1)).collect();
    let total: f32 = all.iter().map(|a| a.1).sum::<f32>() + em * 1.3 * (all.len() - 1) as f32;
    let mut x = if i.align == Align::Center { (i.r.mid().0 - total / 2.0).max(em) } else { i.r.x };
    let y = i.r.mid().1;
    for (a, w) in all {
        if x + em * 3.0 > p.look.m.w {
            break;
        }
        let on = a.on("current");
        let over = p.hit(rect(x, i.r.y, w + em * 0.6, i.r.h), Id::Account(a.id.clone()));
        let (ground, k) = if on { (st.accent, 1.0) } else { (st.panel, 0.9) };
        p.c.disc(x + em * 1.45, y, em * 2.5, ground, k);
        let first: String = a.get("name").chars().next().map(|c| c.to_uppercase().to_string()).unwrap_or_default();
        p.text(&first, x + em * 1.45, y, strong(em * 1.1), em * 2.4, if on { st.on_accent } else { st.ink }, 1.0, To::Mid);
        p.text(a.get("name"), x + em * 3.1, y, if on { strong(em) } else { plain(em) }, em * 10.0, if on || over { st.ink } else { st.dim }, 1.0, To::Left);
        x += w + em * 1.3;
    }
}

fn message(p: &mut Pen, s: &State, i: &Placed) {
    let l = &s.lock;
    let (em, bad) = (p.look.m.unit, l.get("phase") == "wrong");
    let wants = l.on("wants-apps") && l.get("phase") == "idle";
    let say = if wants { "Your password shows which apps are open" } else { l.get("message") };
    let st = &p.look.style;
    let (c, s) = if bad { (st.bad, strong(em)) } else { (st.dim, plain(em)) };
    let (x, to) = match i.align {
        Align::Left => (i.r.x + em * 0.4, To::Left),
        Align::Center => (i.r.mid().0, To::Mid),
        Align::Right => (i.r.right() - em * 0.4, To::Right),
    };
    p.text(say, x, i.r.mid().1, s, i.r.w * 1.3, c, 1.0, to);
}

fn field(p: &mut Pen, s: &State, ui: &Ui, r: Rect) {
    let (em, st, l) = (p.look.m.unit, p.look.style.clone(), &s.lock);
    let phase = l.get("phase");
    let (bad, busy) = (phase == "wrong", phase == "checking");
    let mut r = r;
    let age = (ui.now - ui.wrong_at) as f32;
    if ui.wrong_at > 0.0 && (0.0..0.5).contains(&age) {
        let k = 1.0 - age / 0.5;
        r.x += (age * TAU * 6.0).sin() * 9.0 * k * k;
    }
    let n = l.num("length").clamp(0.0, 4096.0) as usize;
    let mid = r.mid().1;
    p.c.fill(r, r.h / 2.0, st.panel, st.panel_opacity);
    if bad {
        p.c.ring(r, r.h / 2.0, 2.0, st.bad, 1.0);
    } else if n > 0 || busy {
        p.c.ring(r, r.h / 2.0, 2.0, st.accent, 1.0);
    } else {
        p.c.ring(r, r.h / 2.0, 1.0, st.line, st.line_opacity);
    }
    if l.on("prompt") {
        p.hit(r, Id::Field); // for the lock's keyboard on the screen
    }
    let eye = l.on("can-reveal");
    let centre = st.field_align == Align::Center;
    let pad = em * 1.6;
    let left = r.x + pad;
    let right = r.right() - if eye { r.h + 4.0 } else { pad };
    let room = (right - left).max(1.0);
    let slots = l.num("pin-length").clamp(0.0, 16.0) as usize;
    // Centred on the field, or as near it as the eye lets it.
    let start = |w: f32| if centre { (r.mid().0 - w / 2.0).min(right - w).max(left) } else { left };
    if !s.text.is_empty() {
        let size = plain(em * 1.15);
        let (m, w) = p.t.secret(&s.text, &size, p.c.scale, room);
        p.c.mask(&m, start(w), mid + size.px * 0.357, st.ink, 1.0);
    } else if n == 0 && slots == 0 {
        let say = if !l.on("prompt") { "Press Enter to continue" } else if l.on("pin") { "Enter PIN" } else { "Enter password" };
        let size = plain(em * 1.08);
        let w = p.t.wide(say, &size).min(room);
        p.text(say, start(w), mid, size, room, st.dim, 0.85, To::Left);
    } else {
        let (d, step) = (em * 0.66, em * 1.15);
        let fit = ((room + step - d) / step).floor().max(1.0) as usize;
        let total = n.max(slots);
        let skip = n.saturating_sub(fit);
        let shown = total.min(skip + fit) - skip;
        let x0 = start(shown as f32 * step - (step - d)) + d / 2.0;
        let k = ((ui.now - ui.dot_at) as f32 / 0.18).clamp(0.0, 1.0);
        for i in 0..shown {
            let (x, i) = (x0 + i as f32 * step, i + skip);
            if i < slots {
                p.c.ring(Rect::around(x, mid, d), d / 2.0, 1.2, st.dim, 0.6);
            }
            if i < n {
                let grown = if i + 1 == n { 0.3 + 0.7 * k + 0.3 * (k * std::f32::consts::PI).sin() } else { 1.0 };
                p.c.disc(x, mid, d * grown, if bad { st.bad } else { st.ink }, if busy { 0.5 } else { 1.0 });
            }
        }
    }
    if eye {
        let b = rect(r.right() - r.h - 1.0, r.y, r.h, r.h);
        let on = !s.text.is_empty();
        let over = p.hit(b, Id::Eye);
        p.glyph(if on { Glyph::EyeOff } else { Glyph::Eye }, b.mid().0, mid, em * 1.5, if on || over { st.accent } else { st.dim }, 1.0);
    }
}

fn media(p: &mut Pen, s: &State, ui: &mut Ui, card: Rect, now_ms: u64) {
    let Some(m) = s.players.first() else { return };
    let (em, st, glow) = (p.look.m.unit, p.look.style.clone(), p.look.style.accent);
    p.panel(card, em * 1.4, st.panel_opacity);
    let inner = card.grown(-em * 0.9);
    let art = rect(inner.x, inner.y, em * 3.7, em * 3.7);
    match s.art.get(m.get("cover")) {
        Some(i) => p.c.image(i, art, em * 0.8, 1.0),
        None => {
            p.c.fill(art, em * 0.8, glow, 0.22);
            p.glyph(Glyph::Note, art.mid().0, art.mid().1, em * 1.8, glow, 1.0);
        }
    }
    // The buttons, from the right.
    let mid = art.mid().1;
    let (d, mut x) = ((em * 2.8).max(34.0), 0.0);
    x += inner.right() - d / 2.0;
    let playing = m.on("playing");
    let play = if playing { Glyph::Pause } else { Glyph::Play };
    for (name, g, can) in [("next", Glyph::Next, m.on("can-next")), ("play-pause", play, m.on("can-toggle")), ("previous", Glyph::Previous, m.on("can-previous"))] {
        let over = can && p.hit(Rect::around(x, mid, d), Id::Media(name));
        if name == "play-pause" {
            p.c.disc(x, mid, d * if over { 1.06 } else { 1.0 }, st.accent, if can { 1.0 } else { 0.5 });
            p.glyph(g, x, mid, em * 1.6, st.on_accent, 1.0);
        } else {
            if over {
                p.c.disc(x, mid, d, st.accent, 0.18);
            }
            p.glyph(g, x, mid, em * 1.6, st.ink, if can { 1.0 } else { 0.35 });
        }
        x -= d + em * 0.15;
    }
    let tx = art.right() + em * 0.8;
    let tw = x + d / 2.0 - tx - em * 0.2;
    let title = if m.get("title").is_empty() { "Playing" } else { m.get("title") };
    let by = match (m.get("artist"), m.get("album")) {
        ("", "") => m.get("app").to_owned(),
        ("", a) | (a, "") => a.to_owned(),
        (a, b) => format!("{a}, {b}"),
    };
    p.text(title, tx, mid - em * 0.75, strong(em * 1.05), tw, st.ink, 1.0, To::Left);
    p.text(&by, tx, mid + em * 0.75, plain(em * 0.95), tw, st.dim, 1.0, To::Left);

    // How far it is; a press or a drag seeks.
    let len = m.num("length");
    let bar = rect(inner.x + em * 0.1, art.bottom() + em * 0.8, inner.w - em * 0.2, (em * 0.28).max(3.0));
    p.c.fill(bar, bar.h, st.line, 0.9);
    if len > 0.0 {
        let gone = if playing { now_ms.saturating_sub(s.players_ms) as f32 / 1000.0 } else { 0.0 };
        let now = ui.seeking.unwrap_or(m.num("position") + gone);
        let can = m.on("can-seek");
        let over = can && p.hit(rect(bar.x, bar.y - em * 0.5, bar.w, bar.h + em), Id::Seek);
        let w = (bar.w * (now / len).clamp(0.0, 1.0)).max(bar.h);
        p.c.fill(rect(bar.x, bar.y, w, bar.h), bar.h, st.accent, 1.0);
        if over || ui.seeking.is_some() {
            p.c.disc(bar.x + w, bar.mid().1, em * 0.84, st.accent, 1.0);
        }
        ui.bar = (bar, len, m.id.clone());
    }
    if s.next.is_empty() {
        ui.queue = false;
        return;
    }
    let row = rect(inner.x, bar.bottom() + em * 0.55, inner.w, em * 1.9);
    let c = if p.hit(row, Id::Queue) { st.accent } else { st.dim };
    let say = if ui.queue { "Up next".to_owned() } else { format!("Up next: {}", s.next[0].get("title")) };
    p.text(&say, row.x + em * 0.2, row.mid().1, plain(em * 0.95), row.w - em * 2.0, c, 1.0, To::Left);
    p.glyph(if ui.queue { Glyph::Up } else { Glyph::Down }, row.right() - em * 0.7, row.mid().1, em * 1.3, c, 1.0);
    if !ui.queue {
        return;
    }
    let shown = s.next.len().min(TRACKS);
    let list = rect(inner.x, row.bottom(), inner.w, shown as f32 * em * 2.1);
    ui.lists[1] = (list, s.next.len() - shown);
    ui.first = ui.first.min(s.next.len() - shown);
    for (i, t) in s.next.iter().skip(ui.first).take(shown).enumerate() {
        let r = rect(list.x, list.y + i as f32 * em * 2.1, list.w, em * 2.1);
        if p.hit(r, Id::Track(t.id.clone())) {
            p.c.fill(r, em * 0.6, st.accent, 0.16);
        }
        let y = r.mid().1;
        let by = p.text(t.get("artist"), r.right() - em * 0.4, y, plain(em * 0.95), r.w * 0.4, st.dim, 1.0, To::Right);
        p.text(t.get("title"), r.x + em * 0.4, y, plain(em * 0.95), r.w - by - em * 1.8, st.ink, 1.0, To::Left);
    }
}

// ---- the open apps, past the password ----

fn count(n: usize) -> String {
    if n == 1 { "1 app open".into() } else { format!("{n} apps open") }
}
/// A small button of text, its right end and middle at (x, y).
fn button(p: &mut Pen, id: String, say: &str, x: f32, y: f32, ask: bool) {
    let (em, st) = (p.look.m.unit, p.look.style.clone());
    let w = p.t.wide(say, &strong(em * 0.92)) + em * 1.8;
    let r = rect(x - w, y - em * 1.05, w, em * 2.1);
    let over = p.hit(r, Id::Small(id));
    p.c.fill(r, r.h / 2.0, if ask { st.bad } else { st.accent }, if ask { 0.22 } else if over { 0.28 } else { 0.14 });
    p.text(say, r.mid().0, y, strong(em * 0.92), w, if ask { st.bad } else { st.ink }, 1.0, To::Mid);
}
fn apps(p: &mut Pen, s: &State, ui: &mut Ui, card: Rect) {
    let (em, st) = (p.look.m.unit, p.look.style.clone());
    p.panel(card, em * 1.4, st.panel_opacity.max(0.86));
    let all: Vec<&Item> = s.apps.iter().filter(|a| a.id != "all").collect();
    let head = if all.is_empty() { "No apps are open".to_owned() } else { count(all.len()) };
    p.text(&head, card.x + em * 1.2, card.y + em * 1.6, strong(em * 1.05), card.w * 0.6, st.ink, 1.0, To::Left);
    let armed = s.lock.get("armed");
    if !all.is_empty() {
        let ask = armed == "close-all";
        button(p, "close-all".into(), if ask { "Click again" } else { "Close all" }, card.right() - em * 0.8, card.y + em * 1.6, ask);
    }
    let shown = all.len().min(APPS);
    let area = rect(card.x + em * 0.5, card.y + em * 3.0, card.w - em, shown.max(1) as f32 * em * 3.0);
    ui.lists[0] = (area, all.len() - shown);
    ui.from = ui.from.min(all.len() - shown);
    for (i, a) in all.iter().skip(ui.from).take(shown).enumerate() {
        let r = rect(area.x, area.y + i as f32 * em * 3.0, area.w, em * 3.0);
        let y = r.mid().1;
        match s.art.get(a.get("icon")) {
            Some(i) => p.c.image(i, Rect::around(r.x + em * 1.7, y, em * 2.0), 0.0, 1.0),
            None => p.glyph(Glyph::Apps, r.x + em * 1.7, y, em * 1.6, st.dim, 1.0),
        }
        let ask = armed == format!("close-app {}", a.id);
        button(p, format!("close-app {}", a.id), if ask { "Click again" } else { "Close" }, r.right() - em * 0.3, y, ask);
        let n = a.num("windows") as i32;
        let name = if n > 1 { format!("{} ({n} windows)", a.get("name")) } else { a.get("name").to_owned() };
        p.text(&name, r.x + em * 3.3, y, plain(em), r.w - em * 10.5, st.ink, 1.0, To::Left);
    }
    // Out: to the desktop.
    let go = rect(card.x + em * 0.9, card.bottom() - em * 3.7, card.w - em * 1.8, em * 2.9);
    let over = p.hit(go, Id::Unlock);
    p.c.fill(go, go.h / 2.0, st.accent, if over { 1.0 } else { 0.92 });
    p.text("Unlock", go.mid().0, go.mid().1, strong(em * 1.05), go.w, st.on_accent, 1.0, To::Mid);
}

// ---- the corners ----

/// The top right: the battery, the login screen's network, staying awake.
fn status(p: &mut Pen, s: &State) {
    let (em, st, edge) = (p.look.m.unit, p.look.style.clone(), p.look.edge);
    let (y, mut x) = (edge + em * 0.6, p.look.m.w - edge);
    let size = strong(em * 0.97);
    let b = &s.battery;
    if b.on("present") {
        x -= p.text(&format!("{:.0}%", b.num("percent")), x, y, size, 90.0, st.ink, 0.9, To::Right) + em * 0.55;
        let r = rect(x - em * 1.75, y - em * 0.42, em * 1.6, em * 0.84);
        let level = (b.num("percent") / 100.0).clamp(0.0, 1.0);
        p.c.ring(r, em * 0.22, 1.4, st.ink, 0.9);
        p.c.fill(rect(r.right() + 1.2, y - em * 0.17, em * 0.13, em * 0.34), 1.0, st.ink, 0.9);
        let full = r.grown(-2.8);
        let c = if b.on("charging") { st.accent } else if level <= 0.15 { st.bad } else { st.ink };
        p.c.fill(rect(full.x, full.y, (full.w * level).max(1.5), full.h), 1.2, c, 0.95);
        if b.on("charging") {
            p.glyph(Glyph::Bolt, r.mid().0, y, em * 1.5, st.ink, 1.0);
        }
        x = r.x - em * 1.4;
    }
    let net = s.lock.get("network");
    if !net.is_empty() {
        x -= p.text(net, x, y, size, 220.0, st.ink, 0.9, To::Right) + em * 0.5;
        let kind = s.lock.get("network-kind");
        let g = if kind == "wired" { Glyph::Plug } else if kind == "wifi" { Glyph::Wifi } else { Glyph::NoWifi };
        p.glyph(g, x - em * 0.65, y, em * 1.35, st.ink, 0.9);
        x -= em * 2.7;
    }
    if s.lock.on("awake") {
        x -= p.text("Staying awake", x, y, size, 200.0, st.ink, 0.9, To::Right) + em * 0.4;
        p.glyph(Glyph::Cup, x - em * 0.65, y - 1.0, em * 1.4, st.ink, 0.9);
    }
}

/// A pill of a glyph and words, its right end at `right`. Where it is.
fn pill(p: &mut Pen, id: Id, g: Glyph, say: &str, right: f32, on: bool) -> Rect {
    let (em, st) = (p.look.m.unit, p.look.style.clone());
    let d = (em * 3.0).max(44.0);
    // (A narrow screen has no room for the words beside the others.)
    let bare = say.is_empty() || (p.look.narrow && id == Id::Switch);
    let w = if bare { d } else { p.t.wide(say, &plain(em)) + em * 4.2 };
    let r = rect(right - w, p.look.m.h - p.look.edge - d, w, d);
    let hot = p.hit(r, id) || on;
    p.panel(r, d / 2.0, st.panel_opacity);
    if hot {
        p.c.ring(r, d / 2.0, 2.0, st.accent, 1.0);
    }
    let c = if hot { st.accent } else { st.ink };
    let y = r.mid().1;
    if bare {
        p.glyph(g, r.mid().0, y, em * 1.6, c, 1.0);
    } else {
        p.glyph(g, r.x + em * 1.7, y, em * 1.45, c, 1.0);
        p.text(say, r.x + em * 2.8, y, plain(em), w, st.ink, 1.0, To::Left);
    }
    r
}

fn corner(p: &mut Pen, s: &State, ui: &mut Ui, page: bool) {
    let (em, l) = (p.look.m.unit, &s.lock);
    let armed = l.get("armed");
    let menu = ui.menu;
    let mut r = pill(p, Id::Power, Glyph::Power, "", p.look.m.w - p.look.edge, menu == Menu::Power);
    if l.on("can-switch") && !page {
        r = pill(p, Id::Switch, Glyph::People, "Switch user", r.x - em * 0.7, false);
    }
    let n = s.apps.iter().find(|a| a.id == "all").map_or(0, |a| a.num("count") as usize);
    let chip = n > 0 && l.get("phase") != "open" && !page;
    if chip {
        pill(p, Id::Apps, Glyph::Apps, &count(n), r.x - em * 0.7, menu == Menu::Apps);
    } else if menu == Menu::Apps {
        ui.open(Menu::None);
    }
    match ui.menu {
        Menu::None => {}
        Menu::Apps => {
            let ask = armed == "close-all";
            let rows = [(Glyph::Eye, "See which apps", false), (Glyph::Close, if ask { "Click again to close all" } else { "Close all" }, ask)];
            list(p, ui, &rows, "Closing asks each app. One with unsaved work stays open.");
        }
        Menu::Power => {
            let rows: Vec<_> = POWER[..ui.rows(s)]
                .iter()
                .map(|(a, g, name)| {
                    let ask = armed == *a;
                    (*g, if !ask { *name } else if *a == "restart" { "Press again to restart" } else { "Press again to shut down" }, ask)
                })
                .collect();
            list(p, ui, &rows, if l.on("closes-apps") { "Restarting closes any open apps." } else { "" });
        }
    }
}

fn list(p: &mut Pen, ui: &Ui, rows: &[(Glyph, &str, bool)], note: &str) {
    let (em, st, edge) = (p.look.m.unit, p.look.style.clone(), p.look.edge);
    let row = (em * 3.0).max(40.0);
    let w = (em * 19.0).min(p.look.m.w - edge * 2.0);
    // The note, on as many lines as it takes.
    let size = plain(em * 0.88);
    let mut lines: Vec<String> = Vec::new();
    for word in note.split_whitespace() {
        match lines.last_mut() {
            Some(l) if p.t.wide(&format!("{l} {word}"), &size) <= w - em * 2.8 => *l = format!("{l} {word}"),
            _ => lines.push(word.into()),
        }
    }
    let foot = if lines.is_empty() { 0.0 } else { lines.len() as f32 * em * 1.3 + em * 0.8 };
    let h = rows.len() as f32 * row + em + foot;
    let m = rect(p.look.m.w - edge - w, p.look.m.h - edge - (em * 3.0).max(44.0) - em * 0.7 - h, w, h);
    p.hit(m, Id::Ground);
    let under = rect(m.x, m.y + em * 0.3, m.w, m.h);
    for d in [0.9, 0.6, 0.3] {
        p.c.fill(under.grown(em * d), em * (1.4 + d), [0.0; 3], 0.06);
    }
    p.panel(m, em * 1.4, 1.0);
    for (i, (g, say, ask)) in rows.iter().enumerate() {
        let r = rect(m.x + em * 0.5, m.y + em * 0.5 + i as f32 * row, m.w - em, row);
        let over = p.hit(r, Id::Row(i));
        let c = if *ask { st.bad } else { st.ink };
        if over || ui.row == Some(i) || *ask {
            p.c.fill(r, em, if *ask { st.bad } else { st.accent }, if *ask { 0.16 } else { 0.20 });
        }
        p.glyph(*g, r.x + em * 1.6, r.mid().1, em * 1.5, c, 1.0);
        p.text(say, r.x + em * 3.1, r.mid().1, if *ask { strong(em) } else { plain(em) }, r.w - em * 3.6, c, 1.0, To::Left);
    }
    let mut y = m.y + em * 0.5 + rows.len() as f32 * row + em * 0.95;
    for l in &lines {
        p.text(l, m.x + em * 1.4, y, size, m.w, st.dim, 1.0, To::Left);
        y += em * 1.3;
    }
}

// ---- the people page -----------------------------------------------------------------------------

#[derive(serde::Deserialize, Clone, Debug, PartialEq, Default)]
pub struct Card {
    pub uid: u32,
    pub name: String,
    #[serde(rename = "in")]
    pub signed_in: bool,
    /// Their desk is drawn over it, live, by the core.
    pub live: bool,
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
}
#[derive(serde::Deserialize, Clone, Debug, PartialEq, Default)]
pub struct Page {
    pub on: bool,
    #[serde(default)]
    pub at: u32,
    #[serde(default)]
    pub radius: f32,
    #[serde(default)]
    pub back: String,
    #[serde(default)]
    pub hint: String,
    #[serde(default)]
    pub wrong: bool,
    #[serde(default)]
    pub cards: Vec<Card>,
}
impl Card {
    pub fn rect(&self) -> Rect {
        rect(self.x, self.y, self.w, self.h)
    }
}

/// Everybody on this computer, on the horizon in the colours of whoever was here last. `pictures`: each one's lock screen.
#[allow(clippy::too_many_arguments)]
pub fn draw_page(c: &mut Canvas, t: &Text, look: &Look, s: &State, page: &Page, pictures: &HashMap<u32, Rc<Canvas>>, ui: &mut Ui, kept: &mut Kept, main: bool) {
    let scale = c.scale;
    let bare = State { lock: s.lock.clone(), ..Default::default() };
    let places = arrange(t, look, &bare, ui, true);
    let clock = places.iter().find(|p| p.item == Place::Clock).map(|p| clock_at(t, look, s.lock.get("clock"), p.r));
    behind(c, t, look, clock.as_ref(), s.lock.get("clock"), &Drives::default(), kept, scale);
    let over = ui.over().cloned();
    let mut p = Pen { c, t, look, hits: Vec::new(), over, small: false };
    if let Some(k) = &clock {
        for (d, x, y) in &k.parts {
            let run = p.t.line(d, &k.s, scale, f32::MAX);
            p.c.mask(&run.mask, *x, *y, look.clock.color, look.clock.opacity);
        }
    }
    if let Some(i) = places.iter().find(|p| p.item == Place::Date) {
        let half = s.lock.get("half");
        words(&mut p, &if half.is_empty() { s.lock.get("date").to_owned() } else { format!("{} · {half}", s.lock.get("date")) }, i, &look.date);
    }
    if main {
        let st = look.style.clone();
        for card in &page.cards {
            let (r, on, k) = (card.rect(), card.uid == page.at, page.radius);
            match pictures.get(&card.uid) {
                Some(i) => p.c.picture(i, r, k, 1.0),
                None => p.c.fill(r, k, st.panel, 1.0),
            }
            let (gap, line) = if on { (6.5, 3.0) } else { (1.0, 1.0) };
            p.c.ring(r.grown(gap), if k > 0.0 { k + gap } else { 0.0 }, line, if on { st.accent } else { st.line }, 1.0);
            let size = if on { strong(16.0) } else { style(16.0, 500.0) };
            p.text(&card.name, r.mid().0, r.bottom() + 25.0, size, r.w + 28.0, st.ink, 1.0, To::Mid);
            p.text(if card.signed_in { "Signed in" } else { "Signed out" }, r.mid().0, r.bottom() + 46.0, plain(13.0), r.w, st.dim, 0.9, To::Mid);
            p.hit(rect(r.x - 6.0, r.y - 6.0, r.w + 12.0, r.h + 64.0), Id::Card(card.uid.to_string()));
        }
        let (em, d) = (look.m.unit, (look.m.unit * 3.0).max(44.0));
        let y = look.m.h - look.edge - d / 2.0;
        if !page.back.is_empty() {
            let say = format!("Back to {}", page.back);
            let w = p.t.wide(&say, &plain(em)).min(260.0) + 44.0;
            let r = rect(look.edge, y - d / 2.0, w, d);
            let hot = p.hit(r, Id::Back);
            p.panel(r, d / 2.0, st.panel_opacity);
            if hot {
                p.c.ring(r, d / 2.0, 2.0, st.accent, 1.0);
            }
            p.text(&say, r.x + 22.0, y, plain(em), 260.0, st.ink, 1.0, To::Left);
        }
        let (c, size) = if page.wrong { (st.bad, strong(em)) } else { (st.dim, plain(em)) };
        p.text(&page.hint, look.m.w / 2.0, y, size, look.m.w * 0.45, c, 1.0, To::Mid);
        status(&mut p, s);
        corner(&mut p, s, ui, true);
    }
    ui.hits = p.hits;
}

/// Somebody's lock screen as their card has it: as it will be when they are picked.
pub fn small(t: &Text, look: &Look, s: &Item, name: &str, w: usize, h: usize) -> Canvas {
    let mut c = Canvas::new(w, h, w as f32 / look.m.w);
    let mut lock = Item::default();
    for k in ["clock", "half", "date"] {
        lock.set(k, s.get(k));
    }
    lock.set("title", &format!("Sign in as {name}"));
    lock.set("phase", "idle");
    lock.set("prompt", "true");
    draw(&mut c, t, look, &State { lock, ..Default::default() }, &mut Ui::default(), &mut Kept::default(), 0, true);
    c
}

