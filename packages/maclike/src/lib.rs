//! Mac-like: a bar in two parts (docs/plugins.md "Bars in two parts").
//!
//! The host gives it one surface: its first `STRIP` px are shown along the top of the screen, bare on the
//! wallpaper; the rest is the dock at the bottom. `relayout` says where each slot goes, `strip` and `dock` draw.
//! The dock's glass is the system's own, inside the outline given to `draw_glass`.
//!
//! The icons swell under the pointer as a lens does: what is under it stays under it (`Lens`), so the
//! places told to the host once, at rest, are right for clicks too.
//!
//! Its popouts and menus are in `popouts` (`panels`, `apps`), the way windows and popouts go in `flight`.
//!
//! `state` (a command, for tests) reports the layout and the frames since the last time it was asked.

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::f32::consts::PI;
use std::rc::{Rc, Weak};

mod apps;
mod flight;
mod kit;
mod panels;
mod popouts;
mod sys;

wit_bindgen::generate!({ path: "wit", world: "shell" });
stillwater_egui::bridge!(crate::stillwater::plugin);

use stillwater_egui::{color, Picture};
use stillwater_egui::egui::{self, pos2, vec2, Color32, FontId, Rect};

use exports::stillwater::plugin::{bar_style, bar_widget, desktop_widget, palette, plugin, wm_events};
use stillwater::plugin::bar_layout::{self, Axis, Flow, FrameKind, Look, MenuKind, MenuTitle, Placement, Slot, SlotKind};
use stillwater::plugin::bar_model::BarState;
use stillwater::plugin::draw::Canvas;
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Point, Rect as HostRect, Value};
use stillwater::plugin::{host, settings, system, theme, window_motion, wm};

const STRIP: f32 = 30.0; // as the manifest's "strip"
const HEAD: f32 = 40.0; // and its "headroom": the icons grow into it, under the strip's part of the surface
const EDGE: f32 = 14.0; // the strip's ends
const SMALL: f32 = 28.0; // a status icon's room
const GLYPH: f32 = 17.0;
const COVER: f32 = 20.0;
const SONG: f32 = 300.0; // the most of a song's name
const TIMER: f32 = 24.0; // a running timer's room before the date
const TITLE: f32 = 9.0; // round a menu's title

const FLOOR: f32 = 6.0; // under the dock
const PAD: f32 = 9.0; // the dock's rim round its icons
const ROUND: f32 = 22.0;
const GAP: f32 = 8.0; // between icons, of ICON's size
const ICON: f32 = 46.0;
const APART: f32 = 17.0; // between what isn't open, what is, and what is put away: a hairline in it
const ROOM: f32 = 5.0; // a workspace's ground beside its apps
const LEAD: f32 = 15.0; // a workspace's number before its apps
const LONE: f32 = 26.0; // one with none
const GAMES: u32 = 11; // the game workspace's number: a gamepad
const AGENT: u32 = 12; // the agent's: its icon
const REACH: f32 = 120.0; // the lens's radius

thread_local! {
    static REPORT: RefCell<String> = RefCell::new(String::from("no bar yet"));
    // Paints since `state` was asked, their time together and the longest (ms).
    static BAR: RefCell<Weak<Face>> = const { RefCell::new(Weak::new()) };
    static FRAMES: Cell<(u32, u64, u64)> = const { Cell::new((0, 0, 0)) };
}

/// `c` (0xAARRGGBB) this opaque.
fn faded(c: u32, a: f32) -> Color32 {
    color((((a.clamp(0.0, 1.0) * 255.0) as u32) << 24) | (c & 0x00ff_ffff))
}
fn host_rect(r: Rect) -> HostRect {
    HostRect { x: r.min.x, y: r.min.y, w: r.width(), h: r.height() }
}
fn strip_font() -> FontId {
    FontId::proportional(14.0)
}

/// "Tue 22 Dec".
fn date() -> String {
    let n = sys::today();
    let (_, m, d) = sys::date_of(n);
    format!("{} {d} {}", &sys::weekday(n)[..3], &sys::MONTHS[m as usize - 1][..3])
}

/// The settings timers running: the first one's glyph, and how many (docs: the command palette starts them).
fn timers() -> Option<(String, usize)> {
    let p = sys::part("timers");
    p.first().map(|t| (if t.get("icon").is_empty() { "timer".to_owned() } else { t.get("icon").to_owned() }, p.len()))
}

/// An app's name from its id, until the app menu says it: "org.gnome.TextEditor" is "TextEditor".
fn name_of(app_id: &str) -> String {
    let last = app_id.trim_end_matches(".desktop").rsplit('.').next().unwrap_or("").replace(['-', '_'], " ");
    let mut c = last.chars();
    c.next().map_or(String::new(), |f| f.to_uppercase().chain(c).collect())
}

/// What plays, or was paused last.
#[derive(Clone, Default, PartialEq)]
struct Song {
    id: String,
    title: String,
    artist: String,
    playing: bool,
    toggles: bool,
    next: bool,
    cover: String, // another word for another cover
}

/// Read again when `setting-changed` says so.
fn song() -> Option<Song> {
    let all = system::read("players");
    let get = |i: &system::Item, k: &str| i.fields.iter().find(|f| f.0 == k).map_or(String::new(), |f| f.1.clone());
    let i = all.iter().find(|i| get(i, "active") == "true").or(all.first())?;
    let on = |k: &str| get(i, k) == "true";
    let line = |s: String| s.replace(['\n', '\r', '\t'], " ").trim().to_owned();
    let name = line(get(i, "title"));
    Some(Song {
        id: i.id.clone(),
        title: if name.is_empty() { get(i, "app") } else { name },
        artist: line(get(i, "artist")),
        playing: on("playing"),
        toggles: on("can-toggle"),
        next: on("can-next"),
        cover: get(i, "cover"),
    })
}

/// The song on the strip: its cover and name are the `media` slot, a button beside it.
struct Playing {
    song: Song,
    rect: Rect,
    /// The name's and the artist's room (0: only the cover).
    title: f32,
    artist: f32,
}

/// One thing on the bar, where it rests.
struct Item {
    slot: Slot,
    look: Option<Look>,
    rect: Rect,
}

#[derive(Default)]
struct Plan {
    strip: Vec<Item>,
    dock: Vec<Item>,
    timers: Option<(String, usize)>, // beside the clock
    lines: Vec<f32>, // the hairlines: before what is open, and before what is put away
    grounds: Vec<Ground>,
    numbers: Vec<Number>,
    /// What the host was told, but for the icon grown out of the dock (`raise`).
    placed: Vec<Placement>,
    pill: Option<Rect>,
    icon: f32,
    /// The app in front: its name, then its menus.
    menus: Vec<Title>,
    song: Option<Playing>,
    /// Its slots: the song's own, then its buttons.
    song_slots: Vec<Item>,
    /// Without `menus.read`, only the name.
    front: String,
}

/// A numbered workspace's number, before its apps.
struct Number {
    x: f32,
    is: u32,
    active: bool,
}

/// What the apps of one workspace stand on, a numbered one's number too. One app alone needs none.
struct Ground {
    key: (u32, usize), // the number, or which of the others: it moves as the same one
    from: f32,
    to: f32,
    active: bool,
}

/// A menu's title on the strip.
struct Title {
    is: MenuTitle,
    rect: Rect,
}

/// The swelling under the pointer. A point at rest `d` from it is drawn `d` and what the icons between grew.
#[derive(Clone, Copy)]
struct Lens {
    at: f32,
    amount: f32, // 0: none
    swell: f32,  // the icon under the pointer, this much larger
}
impl Lens {
    fn scale(&self, x: f32) -> f32 {
        let d = ((x - self.at) / REACH).abs();
        if d >= 1.0 { 1.0 } else { 1.0 + self.swell * self.amount * (0.5 + 0.5 * (PI * d).cos()) }
    }
    fn moved(&self, x: f32) -> f32 {
        let d = (x - self.at).clamp(-REACH, REACH);
        x + self.swell * self.amount * (d / 2.0 + REACH / (2.0 * PI) * (PI * d / REACH).sin())
    }
}

/// A picture of the host's, put over egui's.
struct Put {
    handle: u32,
    rect: Rect,
    tint: Option<u32>,
    opacity: f32,
}

/// The bar the host holds: `Face`, that `setting-changed` finds too.
struct Bar(Rc<Face>);
impl std::ops::Deref for Bar {
    type Target = Face;
    fn deref(&self) -> &Face {
        &self.0
    }
}

struct Face {
    egui: EguiSurface,
    song: RefCell<Option<Song>>,
    /// The cover held, and whether there is a picture of it.
    cover: RefCell<(String, bool)>,
    plan: RefCell<Plan>,
    /// Where the pointer is over the dock, and where it last was.
    pointer: Cell<Option<f32>>,
    last: Cell<f32>,
    /// The setting "magnification", 0 to 1, and the icon that sticks out of the dock with it (by handle).
    swell: Cell<f32>,
    raised: Cell<Option<u32>>,
    outline: RefCell<Vec<Point>>,
}

/// The setting "magnification": 0, the icons stand still, to 1, twice their size.
fn magnification() -> f32 {
    match settings::get("magnification") {
        Some(Value::Integer(n)) => (n as f32 / 100.0).clamp(0.0, 1.0),
        _ => 0.3,
    }
}

impl Face {
    /// The dock's icon at `x`: what is under the pointer is what rests there.
    fn icon_at(&self, plan: &Plan, x: f32) -> Option<(u32, f32)> {
        let i = plan.dock.iter().find(|i| i.rect.x_range().expand(plan.icon * GAP / ICON / 2.0).contains(x))?;
        Some((i.slot.handle, i.rect.max.y - i.rect.height() * (1.0 + self.swell.get())))
    }

    /// The icon under the pointer takes clicks up to its top, as far as it has grown; the others only on the dock.
    fn raise(&self) {
        let plan = self.plan.borrow();
        let over = self.pointer.get().and_then(|x| self.icon_at(&plan, x));
        if self.raised.replace(over.map(|o| o.0)) == over.map(|o| o.0) {
            return;
        }
        let mut placed = plan.placed.clone();
        if let Some((handle, top)) = over {
            if let Some(p) = placed.iter_mut().find(|p| p.handle == handle && p.rect.y > top) {
                p.rect.h += p.rect.y - top;
                p.rect.y = top;
            }
        }
        bar_layout::place(self.egui.surface(), Flow { axis: Axis::Horizontal, scroll: false, scroll_area: host_rect(Rect::ZERO) }, &placed);
    }

    /// What plays changed: laid out again, as another name is another width. The time that runs is not told here.
    fn listen(&self) {
        let now = song();
        if *self.song.borrow() == now {
            return;
        }
        let cover = now.as_ref().map_or(String::new(), |s| if s.cover.is_empty() { String::new() } else { format!("{} {}", s.id, s.cover) });
        if self.cover.borrow().0 != cover {
            let image = now.as_ref().filter(|_| !cover.is_empty()).and_then(|s| system::cover(&s.id));
            *self.cover.borrow_mut() = (cover, image.is_some());
            egui_picture("cover", image);
        }
        *self.song.borrow_mut() = now;
    }

    /// The song's place on the strip, between `lo` and `hi`: in the screen's middle if it can be. The menus were
    /// there first: with less room the name is cut, then goes, then all of it.
    fn place_song(&self, plan: &mut Plan, slots: &[Slot], looks: &mut HashMap<u32, Look>, middle: f32, lo: f32, hi: f32) {
        let song = self.song.borrow();
        let find = |key: &str| slots.iter().find(|s| s.status == key);
        let (Some(song), Some(slot)) = (song.as_ref(), find("media")) else { return };
        const BUTTON: f32 = 24.0;
        const LEAST: f32 = 60.0;
        const AIR: f32 = 7.0;
        let mut buttons: Vec<&Slot> = Vec::new();
        buttons.extend(find("media-play").filter(|_| song.toggles));
        buttons.extend(find("media-next").filter(|_| song.next));
        let bare = 2.0 * AIR + COVER;
        let all = hi - lo - bare - BUTTON * buttons.len() as f32 - AIR;
        let (mut title, mut artist) = (self.width_of(&song.title, false) + 1.0, if song.artist.is_empty() { 0.0 } else { self.width_of(&song.artist, false) + 1.0 });
        let most = all.min(SONG);
        if most < LEAST.min(title) {
            (title, artist) = (0.0, 0.0);
            buttons.truncate(1);
        } else if title + AIR + artist > most {
            title = title.min(most);
            artist = if most - title - AIR >= LEAST { most - title - AIR } else { 0.0 };
        }
        let words = title + if artist > 0.0 { AIR + artist } else { 0.0 };
        let own = bare + if words > 0.0 { AIR + words } else { 0.0 };
        let wide = own + BUTTON * buttons.len() as f32;
        if wide > hi - lo {
            return;
        }
        let x = (middle - wide / 2.0).clamp(lo, hi - wide).round();
        let part = |x: f32, w: f32| Rect::from_min_size(pos2(x, 3.0), vec2(w, STRIP - 6.0));
        plan.song = Some(Playing { song: song.clone(), rect: part(x, own), title, artist });
        for (k, s) in std::iter::once(slot).chain(buttons).enumerate() {
            let rect = if k == 0 { part(x, own) } else { part(x + own + BUTTON * (k - 1) as f32, BUTTON) };
            plan.song_slots.push(Item { slot: s.clone(), look: looks.remove(&s.handle), rect });
        }
    }

    /// Where everything goes, told to the host: the places at rest.
    fn relayout(&self) {
        let host = self.egui.surface();
        let e = host.extent();
        let (w, h) = (e.w, e.h);
        if w <= 0.0 || h <= STRIP + HEAD {
            return;
        }
        let mut looks: HashMap<u32, Look> = bar_layout::looks(host).into_iter().map(|l| (l.handle, l)).collect();
        let slots = bar_layout::slots(host);
        let mut plan = Plan { timers: timers(), ..Plan::default() };

        // The strip, from its right end: the clock, the bell, the shortcuts, the status icons.
        let mut right = w - EDGE;
        for kind in [SlotKind::Clock, SlotKind::Notifications, SlotKind::Shortcut, SlotKind::Status] {
            for s in slots.iter().rev().filter(|s| s.kind == kind && !s.status.starts_with("media")) {
                let look = looks.remove(&s.handle);
                let wide = match &look {
                    Some(l) if kind == SlotKind::Clock => self.width_of(&format!("{}  {}", date(), l.label), false) + 16.0 + if plan.timers.is_some() { TIMER } else { 0.0 },
                    Some(l) if l.icon.is_empty() && !l.label.is_empty() => self.width_of(&l.label, false) + 14.0,
                    _ => SMALL,
                };
                right -= wide;
                plan.strip.push(Item { slot: s.clone(), look, rect: Rect::from_min_size(pos2(right, 3.0), vec2(wide, STRIP - 6.0)) });
            }
        }

        // From its left end: the app's name and its menus, as many as there is room for; the rest are under the last one.
        let titles = bar_layout::menus(host);
        let room = right - APART;
        let wide = |t: &MenuTitle| self.width_of(&t.label, t.kind == MenuKind::App) + 2.0 * TITLE;
        let more = titles.iter().find(|t| t.kind == MenuKind::More).map_or(0.0, wide);
        let all: f32 = titles.iter().filter(|t| t.kind != MenuKind::More).map(wide).sum();
        let whole = EDGE - TITLE + 4.0 + all <= room;
        let mut x = EDGE - TITLE + 4.0;
        for t in titles {
            let w = wide(&t);
            let fits = match t.kind {
                MenuKind::App => true,
                MenuKind::Menu => whole || x + w + more <= room,
                MenuKind::More => !whole,
            };
            if !fits {
                if t.kind == MenuKind::Menu {
                    x = x.max(room - more); // none after the first that doesn't: their order says what is where
                }
                continue;
            }
            let at = if t.kind == MenuKind::More { plan.menus.last().map_or(x, |l: &Title| l.rect.max.x) } else { x };
            plan.menus.push(Title { is: t, rect: Rect::from_min_size(pos2(at, 3.0), vec2(w, STRIP - 6.0)) });
            x += w;
        }

        plan.front = slots.iter().find(|s| s.kind == SlotKind::App && s.focused && s.running).map_or("Desktop".into(), |s| name_of(&s.app_id));
        let taken = plan.menus.last().map_or_else(|| EDGE + 4.0 + self.width_of(&plan.front, true), |t| t.rect.max.x);
        self.place_song(&mut plan, &slots, &mut looks, w / 2.0, taken + APART, right - APART);

        // The dock: what isn't open (the start button, the idle pins), a hairline, Home and each workspace's apps, a
        // numbered one's after its number, a hairline, what is put away.
        const IDLE: u32 = 0;
        const HOME: u32 = 1;
        const AWAY: u32 = u32::MAX;
        let of = |group: u32| group + 2;
        let class = |s: &Slot| match s {
            s if s.kind != SlotKind::App => IDLE,
            s if s.minimized => AWAY,
            s if s.running => of(s.group),
            s if s.pinned => IDLE,
            _ => HOME,
        };
        let mut apps: Vec<&Slot> = slots.iter().filter(|s| matches!(s.kind, SlotKind::Start | SlotKind::App)).collect();
        apps.sort_by_key(|s| class(s));
        enum What<'a> {
            Icon(&'a Slot),
            Number { is: u32, active: bool, lone: bool },
        }
        struct Step<'a> {
            what: What<'a>,
            class: u32,
        }
        let spaces = bar_layout::workspaces(host);
        let mut waiting = spaces.iter().filter(|w| w.number > 0).peekable();
        let mut steps: Vec<Step> = Vec::new();
        for s in &apps {
            // Those before this one's have nothing on them: one that is on screen all the same.
            while let Some(n) = waiting.next_if(|n| of(n.group) <= class(s)) {
                steps.push(Step { what: What::Number { is: n.number, active: n.active, lone: of(n.group) != class(s) }, class: of(n.group) });
            }
            steps.push(Step { what: What::Icon(s), class: class(s) });
        }
        steps.extend(waiting.map(|n| Step { what: What::Number { is: n.number, active: n.active, lone: true }, class: of(n.group) }));
        // The workspace whose ground a step is on, if it has one.
        let grounded = |class: u32| spaces.iter().position(|w| of(w.group) == class && (w.number > 0 || apps.iter().filter(|s| s.running && of(s.group) == class && !s.minimized).count() > 1));
        // What is before a step: a gap or none, and px that stay whatever the icons' size; and whether a hairline is in it.
        let before: Vec<(bool, f32, bool)> = steps.iter().enumerate().map(|(i, s)| {
            let Some(was) = i.checked_sub(1).map(|i| &steps[i]) else { return (false, 0.0, false) };
            if was.class == s.class {
                return (!matches!(was.what, What::Number { .. }), 0.0, false);
            }
            let line = (was.class == IDLE) != (s.class == IDLE) || s.class == AWAY;
            let room = [was.class, s.class].into_iter().filter(|c| grounded(*c).is_some()).count() as f32 * ROOM;
            (!line, room + if line { APART } else { 0.0 }, line)
        }).collect();
        let lead = |s: &Step| if let What::Number { lone, .. } = s.what { if lone { LONE } else { LEAD } } else { 0.0 };
        let fixed: f32 = steps.iter().map(lead).sum::<f32>() + before.iter().map(|b| b.1).sum::<f32>();
        let gaps = before.iter().filter(|b| b.0).count() as f32;
        let n = apps.len().max(1) as f32;
        // Too many for the screen: smaller ones, not fewer.
        let room = w - 2.0 * (EDGE + PAD) - fixed - self.swell.get() * REACH;
        let most = (h - STRIP - HEAD - FLOOR - 2.0 * PAD - 7.0).min(ICON);
        let icon = most.min(room / (n + gaps * GAP / ICON)).max(18.0).floor();
        let gap = (icon * GAP / ICON).round();
        let total = n * icon + gaps * gap + fixed;
        let bottom = h - FLOOR;
        let high = icon + 2.0 * PAD + 5.0; // the marks have their room under the icons
        let mut x = ((w - total) / 2.0).round();
        plan.pill = Some(Rect::from_min_max(pos2(x - PAD - 3.0, bottom - high), pos2(x + total + PAD + 3.0, bottom)));
        let mut on: Option<usize> = None; // the workspace whose ground was made last
        for (s, (gapped, more, line)) in steps.iter().zip(&before) {
            let air = more + if *gapped { gap } else { 0.0 };
            let own = grounded(s.class);
            if *line {
                // In the middle of what is seen as empty: a ground beside it is not.
                let (left, right) = (if on.is_some() { ROOM } else { 0.0 }, if own.is_some() { ROOM } else { 0.0 });
                plan.lines.push((x + left + x + air - right) / 2.0);
            }
            x += air;
            let wide = match &s.what {
                What::Icon(s) => {
                    plan.dock.push(Item { slot: (*s).clone(), look: looks.remove(&s.handle), rect: Rect::from_min_size(pos2(x, bottom - high + PAD), vec2(icon, icon)) });
                    icon
                }
                What::Number { is, active, lone } => {
                    let wide = lead(s);
                    plan.numbers.push(Number { x: x + wide / 2.0 - if *lone { 0.0 } else { 1.0 }, is: *is, active: *active });
                    wide
                }
            };
            if let Some(k) = own {
                if on != own {
                    let others = spaces[..k].iter().filter(|w| w.number == 0).count();
                    let key = if spaces[k].number > 0 { (spaces[k].number, 0) } else { (0, others) };
                    plan.grounds.push(Ground { key, from: x - ROOM, to: 0.0, active: spaces[k].active });
                }
                if let Some(g) = plan.grounds.last_mut() {
                    g.to = x + wide + ROOM;
                }
            }
            on = own;
            x += wide;
        }
        plan.icon = icon;

        // Clicks reach half the way to the next icon, and the whole height of the dock.
        let pill = plan.pill.unwrap_or(Rect::NOTHING);
        let place = |i: &Item, rect: Rect, size: f32| Placement { handle: i.slot.handle, rect: host_rect(rect), icon_size: size, opacity: 1.0, scrolls: false };
        let mut placed: Vec<Placement> = plan.strip.iter().map(|i| place(i, i.rect, GLYPH)).collect();
        placed.extend(plan.song_slots.iter().map(|i| place(i, i.rect, GLYPH)));
        placed.extend(plan.menus.iter().map(|t| Placement { handle: t.is.handle, rect: host_rect(t.rect), icon_size: 0.0, opacity: 1.0, scrolls: false }));
        placed.extend(plan.dock.iter().map(|i| place(i, Rect::from_x_y_ranges(i.rect.x_range().expand(gap / 2.0), pill.y_range()), icon)));
        bar_layout::place(host, Flow { axis: Axis::Horizontal, scroll: false, scroll_area: host_rect(Rect::ZERO) }, &placed);
        plan.placed = placed;
        self.raised.set(None);

        REPORT.with(|r| {
            let list = |v: &[Item]| v.iter().map(|i| format!("{:?}={:.0},{:.0}", i.slot.kind, i.rect.center().x, i.rect.center().y).replace("SlotKind::", "")).collect::<Vec<_>>().join(" ");
            let menus = plan.menus.iter().map(|t| format!("{}{}", t.is.label, if t.is.open { "*" } else { "" })).collect::<Vec<_>>().join("|");
            let numbers = plan.numbers.iter().map(|n| format!("{}{}={:.0}", n.is, if n.active { "*" } else { "" }, n.x)).collect::<Vec<_>>().join(" ");
            let song = plan.song.as_ref().map_or("none".into(), |p| {
                let last = plan.song_slots.last().map_or(p.rect.max.x, |i| i.rect.max.x);
                format!("{:.0}..{last:.0} buttons={} open={} title={:.0} artist={:.0} playing={} cover={} {} - {}", p.rect.min.x, plan.song_slots.len() - 1, plan.song_slots[0].look.as_ref().is_some_and(|l| l.open), p.title, p.artist, p.song.playing, self.cover.borrow().1, p.song.title, p.song.artist)
            });
            *r.borrow_mut() = format!("bar {w:.0}x{h:.0} draws={} front={} icon={icon:.0}\nmenus {menus}\nmenus-end {taken:.0}\nsong {song}\nstrip {}\ndock {}\nnumbers {numbers}\ngrounds {}\nline {} swell={:.2}", bar_layout::draws_content(host), plan.front, list(&plan.strip), list(&plan.dock), 
                plan.grounds.iter().map(|g| format!("{}{}={:.0}..{:.0}", g.key.0, if g.active { "*" } else { "" }, g.from, g.to)).collect::<Vec<_>>().join(" "),
                plan.lines.iter().map(|x| format!("{x:.0}")).collect::<Vec<_>>().join(" "), self.swell.get());
        });
        *self.plan.borrow_mut() = plan;
        self.raise();
    }

    fn width_of(&self, text: &str, strong: bool) -> f32 {
        use stillwater::plugin::draw::{measure_text, Align, TextStyle, Weight};
        measure_text(text, TextStyle { size: strip_font().size, weight: if strong { Weight::Bold } else { Weight::Medium }, color: 0, align: Align::Start, max_width: None, max_lines: 1 }).w.ceil()
    }

    /// The strip: light on a shade that fades into the wallpaper, whatever the theme, as it lies on a picture.
    fn strip(&self, on: &egui::Painter, plan: &Plan, w: f32, puts: &mut Vec<Put>) {
        const INK: u32 = 0xffff_ffff;
        let mut shade = egui::Mesh::default();
        // Eased: a straight fade shows its end as a line.
        const STEPS: u32 = 8;
        for i in 0..=STEPS {
            let t = i as f32 / STEPS as f32;
            let c = Color32::from_black_alpha((118.0 * (1.0 - t) * (1.0 - t)) as u8);
            shade.colored_vertex(pos2(0.0, t * STRIP), c);
            shade.colored_vertex(pos2(w, t * STRIP), c);
            if i > 0 {
                let b = i * 2;
                shade.add_triangle(b - 2, b - 1, b);
                shade.add_triangle(b - 1, b + 1, b);
            }
        }
        on.add(shade);
        let ctx = on.ctx();
        let say = |x: f32, align: egui::Align2, text: &str, strong: bool| {
            let at = pos2(x, STRIP / 2.0);
            on.text(at + vec2(0.0, 1.0), align, text, strip_font(), Color32::from_black_alpha(90));
            on.text(at, align, text, strip_font(), color(INK));
            if strong {
                on.text(at + vec2(0.35, 0.0), align, text, strip_font(), color(INK));
            }
        };
        let light = |id: egui::Id, r: Rect, open: bool, pressed: bool, hovered: bool| {
            let lit = ctx.animate_value_with_time(id.with("lit"), if open { 0.26 } else if pressed { 0.2 } else if hovered { 0.14 } else { 0.0 }, 0.12);
            if lit > 0.0 {
                on.rect_filled(r, 7.0, faded(INK, lit));
            }
        };
        if plan.menus.is_empty() {
            say(EDGE + 4.0, egui::Align2::LEFT_CENTER, &plan.front, true);
        }
        for t in &plan.menus {
            light(egui::Id::unique(t.is.handle), t.rect, t.is.open, t.is.pressed, t.is.hovered);
            say(t.rect.center().x, egui::Align2::CENTER_CENTER, &t.is.label, t.is.kind == MenuKind::App);
        }
        if let Some(p) = &plan.song {
            // It moves over as the menus beside it change.
            let slide = vec2(ctx.animate_value_with_time(egui::Id::unique("song"), p.rect.min.x, 0.22) - p.rect.min.x, 0.0);
            let strong = ctx.animate_value_with_time(egui::Id::unique("song on"), if p.song.playing { 1.0 } else { 0.74 }, 0.2);
            for i in &plan.song_slots {
                let Some(look) = &i.look else { continue };
                light(egui::Id::unique(i.slot.handle), i.rect.translate(slide), look.open, look.pressed, look.hovered);
            }
            for i in plan.song_slots.iter().skip(1) {
                puts.push(Put { handle: i.slot.handle, rect: Rect::from_center_size(i.rect.center() + slide, vec2(GLYPH, GLYPH)), tint: Some(INK), opacity: 0.9 });
            }
            let r = p.rect.translate(slide);
            let art = Rect::from_center_size(pos2(r.min.x + 7.0 + COVER / 2.0, r.center().y), vec2(COVER, COVER));
            if self.cover.borrow().1 {
                on.add(Picture::new("cover").round(5.0).at(art));
                on.rect_filled(art, 5.0, Color32::from_black_alpha(((1.0 - strong) * 150.0) as u8));
            } else {
                on.rect_filled(art, 5.0, faded(INK, 0.18));
                on.add(Picture::glyph("music_note", faded(INK, strong)).at(art.shrink(3.0)));
            }
            let mut x = art.max.x + 7.0;
            for (text, wide, ink) in [(&p.song.title, p.title, strong), (&p.song.artist, p.artist, strong * 0.8)] {
                if wide <= 0.0 {
                    continue;
                }
                for (down, c) in [(1.0, Color32::from_black_alpha((90.0 * strong) as u8)), (0.0, faded(INK, ink))] {
                    let mut job = egui::text::LayoutJob::simple_singleline(text.clone(), strip_font(), c);
                    job.wrap = egui::text::TextWrapping { max_width: wide + 1.0, max_rows: 1, break_anywhere: true, overflow_character: Some('…') };
                    let g = ctx.fonts_mut(|f| f.layout_job(job));
                    on.galley(pos2(x, STRIP / 2.0 - g.size().y / 2.0 + down), g, c);
                }
                x += wide + 7.0;
            }
        }
        for i in &plan.strip {
            let Some(look) = &i.look else { continue };
            let id = egui::Id::unique(i.slot.handle);
            light(id, i.rect, look.open, look.pressed, look.hovered);
            if i.slot.kind == SlotKind::Clock {
                say(i.rect.max.x - 8.0, egui::Align2::RIGHT_CENTER, &format!("{}  {}", date(), look.label), false);
                if let Some((glyph, n)) = &plan.timers {
                    let at = pos2(i.rect.min.x + 15.0, STRIP / 2.0);
                    on.add(Picture::glyph(glyph.as_str(), color(INK)).at(Rect::from_center_size(at, vec2(GLYPH, GLYPH))));
                    if *n > 1 {
                        on.circle_filled(at + vec2(7.0, -6.0), 5.5, color(INK));
                        on.text(at + vec2(7.0, -6.0), egui::Align2::CENTER_CENTER, n.to_string(), FontId::proportional(9.0), Color32::BLACK);
                    }
                }
            } else if look.icon.is_empty() && !look.label.is_empty() {
                say(i.rect.center().x, egui::Align2::CENTER_CENTER, &look.label, false);
            } else {
                puts.push(Put { handle: i.slot.handle, rect: Rect::from_center_size(i.rect.center(), vec2(GLYPH, GLYPH)), tint: Some(look.color.unwrap_or(INK)), opacity: 1.0 });
            }
        }
    }

    fn dock(&self, on: &egui::Painter, plan: &Plan, puts: &mut Vec<Put>) {
        let Some(pill) = plan.pill else { return };
        let p = theme::current_palette();
        let ctx = on.ctx();
        let id = egui::Id::unique("dock");
        let lens = Lens { at: self.last.get(), amount: ctx.animate_bool_with_time(id.with("lens"), self.pointer.get().is_some(), 0.16), swell: ctx.animate_value_with_time(id.with("swell"), self.swell.get(), 0.16) };
        let left = lens.moved(ctx.animate_value_with_time(id.with("left"), pill.min.x, 0.2));
        let right = lens.moved(ctx.animate_value_with_time(id.with("right"), pill.max.x, 0.2));
        let body = Rect::from_min_max(pos2(left, pill.min.y), pos2(right, pill.max.y));
        *self.outline.borrow_mut() = outline(body, ROUND.min(body.height() / 2.0));
        // A breath of the theme in the glass; the light along its edge is the system's.
        on.rect_filled(body, ROUND, faded(p.surface, if theme::is_dark() { 0.30 } else { 0.24 }));
        for (k, x) in plan.lines.iter().enumerate() {
            let x = lens.moved(ctx.animate_value_with_time(id.with(("line", k)), *x, 0.2));
            on.rect_filled(Rect::from_center_size(pos2(x, body.center().y), vec2(1.0, body.height() * 0.56)), 0.5, faded(p.on_surface, 0.22));
        }
        for g in &plan.grounds {
            let id = id.with(("ground", g.key));
            let side = |name: &str, x: f32| lens.moved(ctx.animate_value_with_time(id.with(name), x, 0.2));
            let r = Rect::from_min_max(pos2(side("from", g.from), body.min.y + 4.0), pos2(side("to", g.to), body.max.y - 3.0));
            let lit = ctx.animate_bool_with_time(id.with("active"), g.active, 0.2);
            on.rect_filled(r, ROUND - 8.0, faded(p.on_surface, 0.09 * (1.0 - lit)));
            on.rect_filled(r, ROUND - 8.0, faded(p.primary, 0.20 * lit));
        }
        for n in &plan.numbers {
            let at = pos2(lens.moved(ctx.animate_value_with_time(id.with(("number", n.is)), n.x, 0.2)), body.max.y - PAD - 5.0 - plan.icon / 2.0);
            let ink = if n.active { color(p.primary) } else { faded(p.on_surface, 0.72) };
            if n.is >= GAMES {
                on.add(Picture::glyph(if n.is == AGENT { "smart_toy" } else { "sports_esports" }, ink).at(Rect::from_center_size(at, vec2(15.0, 15.0))));
            } else {
                on.text(at, egui::Align2::CENTER_CENTER, n.is.to_string(), FontId::proportional(14.0), ink);
            }
        }
        for i in &plan.dock {
            let is = |f: fn(&Look) -> bool| i.look.as_ref().is_some_and(f);
            let id = egui::Id::unique(i.slot.handle);
            let rest = ctx.animate_value_with_time(id.with("x"), i.rect.center().x, 0.2);
            let here = ctx.animate_bool_with_time(id.with("here"), true, 0.2);
            let press = ctx.animate_bool_with_time(id.with("press"), is(|l| l.pressed), 0.07);
            let front = ctx.animate_bool_with_time(id.with("front"), i.slot.focused, 0.16);
            let x = lens.moved(rest);
            // It grows upwards, out of the dock.
            let side = i.rect.width() * lens.scale(rest) * (1.0 - 0.08 * press);
            let r = Rect::from_min_size(pos2(x - side / 2.0, i.rect.max.y - side), vec2(side, side));
            if i.slot.kind == SlotKind::Start {
                on.rect_filled(r.shrink(side * 0.04), side * 0.26, faded(p.on_surface, 0.12));
                puts.push(Put { handle: i.slot.handle, rect: r.shrink(side * 0.2), tint: Some(p.on_surface), opacity: here });
                continue;
            }
            puts.push(Put { handle: i.slot.handle, rect: r, tint: None, opacity: here * if i.slot.minimized { 0.6 } else { 1.0 } });
            if i.slot.running || front > 0.0 {
                let mark = Rect::from_center_size(pos2(x, body.max.y - 6.0), vec2(4.0 + 8.0 * front, 4.0));
                on.rect_filled(mark, 2.0, faded(if i.slot.focused { p.primary } else { p.on_surface }, 0.55 + 0.45 * front));
            }
        }
    }
}

/// A box with round corners, as a line all the way round.
fn outline(r: Rect, k: f32) -> Vec<Point> {
    let corners = [(r.min.x + k, r.min.y + k), (r.max.x - k, r.min.y + k), (r.max.x - k, r.max.y - k), (r.min.x + k, r.max.y - k)];
    (0..4)
        .flat_map(|c| (0..=12).map(move |i| (c, (c as f32 + 2.0 + i as f32 / 12.0) * PI / 2.0)))
        .map(|(c, a)| Point { x: corners[c].0 + k * a.cos(), y: corners[c].1 + k * a.sin() })
        .collect()
}

struct Guest;

impl bar_style::Guest for Guest {
    type Bar = Bar;
}
impl bar_style::GuestBar for Bar {
    fn new(style_id: String, host: Surface, _stash: Option<Vec<u8>>) -> Self {
        let face = Rc::new(Face {
            egui: EguiSurface::new(&style_id, host),
            song: RefCell::default(),
            cover: RefCell::default(),
            plan: RefCell::default(),
            pointer: Cell::new(None),
            last: Cell::new(0.0),
            swell: Cell::new(magnification()),
            raised: Cell::new(None),
            outline: RefCell::default(),
        });
        face.listen();
        BAR.with(|b| *b.borrow_mut() = Rc::downgrade(&face));
        Bar(face)
    }
    fn update(&self, _state: BarState) {
        self.relayout();
        self.egui.invalidate();
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        let host = self.egui.surface();
        if let Some(f) = window_motion::flying(host) {
            return flight::paint(host, c, &f);
        }
        if bar_layout::painting(host) != FrameKind::Bar {
            return;
        }
        flight::dress(host);
        let t0 = host::now_ms();
        let mut puts = Vec::new();
        let content = bar_layout::draws_content(host);
        self.egui.paint(c, |ui| {
            puts.clear();
            let full = ui.ctx().content_rect();
            let on = ui.painter().with_clip_rect(full);
            let plan = self.plan.borrow();
            if content {
                self.strip(&on, &plan, full.width(), &mut puts);
                self.dock(&on, &plan, &mut puts);
            } else if let Some(pill) = plan.pill {
                // `desktop.read` was taken back: the host draws the slots.
                *self.outline.borrow_mut() = outline(pill, ROUND.min(pill.height() / 2.0));
            }
        });
        let line = self.outline.borrow();
        if line.len() >= 3 {
            window_motion::draw_glass(host, c, &line, 1.0);
        }
        for p in &puts {
            c.save();
            if p.opacity < 1.0 {
                c.opacity(p.opacity);
            }
            bar_layout::draw_slot(host, c, p.handle, host_rect(p.rect), p.tint);
            c.restore();
        }
        let ms = host::now_ms() - t0;
        FRAMES.with(|f| f.set((f.get().0 + 1, f.get().1 + ms, f.get().2.max(ms))));
    }
    /// The dock's lens follows it.
    fn pointer(&self, e: PointerEvent) -> bool {
        let at = match e {
            PointerEvent::Enter(p) | PointerEvent::Motion(p) => Some(p),
            _ => None,
        };
        let now = {
            let plan = self.plan.borrow();
            // On the dock, or, once there, on the icon that grew out of it.
            let on = |p: &Point| plan.pill.is_some_and(|b| b.expand(GAP).contains(pos2(p.x, p.y)))
                || (self.pointer.get().is_some() && p.y > STRIP && self.icon_at(&plan, p.x).is_some_and(|i| p.y >= i.1));
            at.filter(on).map(|p| p.x)
        };
        if now != self.pointer.get() {
            self.pointer.set(now);
            if let Some(x) = now {
                self.last.set(x);
            }
            self.raise();
            self.egui.invalidate();
        }
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn hovered(&self) -> Option<String> {
        None
    }
    fn target_rect(&self, _target: String) -> Option<HostRect> {
        None
    }
    fn stash(&self) -> Vec<u8> {
        Vec::new()
    }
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
        if key == "magnification" {
            if let Some(bar) = BAR.with(|b| b.borrow().upgrade()) {
                bar.swell.set(magnification());
                bar.relayout();
                bar.egui.invalidate();
            }
            return;
        }
        if key == "glass-menus" {
            if let Some(bar) = BAR.with(|b| b.borrow().upgrade()) {
                flight::dress(bar.egui.surface());
            }
            return;
        }
        let Some(part) = key.strip_prefix("system:") else { return };
        sys::changed(part);
        if part == "players" || part == "timers" {
            if let Some(bar) = BAR.with(|b| b.borrow().upgrade()) {
                bar.listen();
                bar.relayout();
                bar.egui.invalidate();
            }
        }
    }
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        match id.as_str() {
            "state" => {}
            "popout" => return Ok(popouts::report()),
            "flight" => return Ok(flight::report()),
            "unasked" => return Ok(format!("unasked: {}", system::act("volume", "", 1.0))),
            _ => return Err(format!("unknown command {id}")),
        }
        let (n, sum, max) = FRAMES.with(|f| f.replace((0, 0, 0)));
        Ok(format!("paints={n} mean={:.2}ms max={max}ms\n{}", sum as f64 / f64::from(n.max(1)), REPORT.with(|r| r.borrow().clone())))
    }
}

// ---- the parts of the shell world this package doesn't use ----

struct Unused;
impl bar_widget::Guest for Guest {
    type Popout = popouts::Popout;
    fn get_face(_widget_id: String) -> bar_widget::Face {
        bar_widget::Face { icon: String::new(), label: None, badge: None }
    }
}
impl desktop_widget::Guest for Guest {
    type Card = Unused;
}
impl desktop_widget::GuestCard for Unused {
    fn new(_widget_id: String, _instance: u32, _host: Surface) -> Self {
        Unused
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
impl wm_events::Guest for Guest {
    fn window_opened(_w: wm::Window) {}
    fn window_closed(_id: wm::WindowId) {}
    fn window_changed(_w: wm::Window) {}
    fn focus_changed(_id: Option<wm::WindowId>) {}
    fn workspace_changed(_active: wm::WorkspaceId) {}
}

export!(Guest);
