//! The system's video player (app.wasm, world `standalone`), run by stillwater-app: the picture and the controls over
//! it. What it plays, where that comes from and mpv itself are the host's (sdk/wit/player.wit); here is only what is
//! drawn and what a click means.
//!
//!   window    small, over everything, in the film's shape (the interface layer's PiP role keeps both), or full screen;
//!             a drag anywhere but on a control moves it, its edges resize it
//!   controls  come with the pointer and go 2.5 s after it rests on the picture; they stay while paused, loading, over a
//!             control or with something open. The title is top left, the app's buttons, subtitles, chapters and close top
//!             right; at the bottom the play button, the seek bar through its centre and the other controls under the
//!             bar. What there is no room for in a small window is left out (`Painter::top`, `Painter::row`)
//!   click     pauses; twice: full screen
//!   keys      in full screen only (else they are the app's that the person is in): Space, Left, Right, Escape

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::Rc;

wit_bindgen::generate!({
    path: "../../sdk/wit",
    world: "standalone",
});

mod look;
use look::*;

use exports::stillwater::plugin::{app, plugin};
use stillwater::plugin::controls::Curve;
use stillwater::plugin::draw::{Canvas, Path};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, Modifiers, MouseButton, PointerEvent};
use stillwater::plugin::player::{self, Command, Cover, FilmInfo, PlayStatus};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Point, Rect, Severity, Value};
use stillwater::plugin::{app_host, frame, host, theme};

const COMPACT: f32 = 440.0;
const WIDE: f32 = 860.0;
const STEP_S: f64 = 10.0;
const HIDE_MS: u64 = 2500;
const PREVIEW_W: f32 = 168.0;
const SPEEDS: [f32; 8] = [0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0];

const ESCAPE: u32 = 0xff1b;
const LEFT: u32 = 0xff51;
const RIGHT: u32 = 0xff53;
const SPACE: u32 = 0x20;

/// What is under the pointer. `Card`: a card's own ground, where a click does nothing.
#[derive(Clone, Copy, PartialEq, Debug)]
enum At {
    Picture,
    Card,
    Play,
    Previous,
    Next,
    Back,
    Forward,
    Seek,
    Mute,
    Fullscreen,
    Fill,
    Close,
    Info,
    Subtitles,
    Subtitle(usize), // 0: off
    Speed,
    SpeedOf(usize),
    TabChapters,
    TabDetails,
    Chapter(usize),
    Act(usize),
}

#[derive(Clone, Copy, PartialEq)]
enum Open {
    Nothing,
    Subtitles,
    Speed,
    Chapters,
    Details,
}

struct State {
    surface: Option<Rc<Surface>>,
    film: Option<FilmInfo>,
    hits: Vec<(At, Rect)>,
    pointer: Option<(f32, f32)>,
    over: Option<At>,
    pressed: Option<At>,
    /// A press on the picture: where, and that it may still become a move of the window.
    grab: Option<(f32, f32)>,
    last_activity: u64,
    hide_timer: Option<u32>,
    last_click: u64,
    last_restart: u64,
    open: Open,
    scroll: f32,     // the open list's
    scroll_max: f32,
    seek_to: Option<f32>, // the held seek bar's, 0..1
    /// Where along the seek bar (0..1) the pointer was last, and since when a released one waits for the film to get there.
    seek_seen: f32,
    seek_wait: Option<u64>,
    pointer_shown: bool,
    cursor: Option<frame::Cursor>,
    before_mute: f32,
    texts: Texts,
}

thread_local! {
    static S: RefCell<State> = RefCell::new(State {
        surface: None, film: None, hits: Vec::new(), pointer: None, over: None, pressed: None, grab: None, last_activity: 0,
        hide_timer: None, last_click: 0, last_restart: 0, open: Open::Nothing, scroll: 0.0, scroll_max: 0.0, seek_to: None, seek_seen: 0.0, seek_wait: None,
        pointer_shown: true, cursor: None, before_mute: 100.0, texts: Texts::default(),
    });
}

fn inside(r: &Rect, x: f32, y: f32) -> bool {
    x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h
}

fn clock(seconds: f64) -> String {
    let t = seconds.max(0.0) as u64;
    if t >= 3600 {
        format!("{}:{:02}:{:02}", t / 3600, t / 60 % 60, t % 60)
    } else {
        format!("{}:{:02}", t / 60, t % 60)
    }
}

fn speed_name(s: f32) -> String {
    let t = format!("{:.2}", s);
    format!("{}\u{d7}", t.trim_end_matches('0').trim_end_matches('.'))
}

fn views(n: u64) -> String {
    match n {
        1_000_000.. => format!("{}.{}M views", n / 1_000_000, n % 1_000_000 / 100_000),
        1_000.. => format!("{}K views", n / 1_000),
        _ => format!("{n} views"),
    }
}

impl State {
    fn repaint(&self) {
        if let Some(s) = &self.surface {
            s.invalidate();
        }
    }

    fn activity(&mut self) {
        self.last_activity = host::now_ms();
        if let Some(t) = self.hide_timer.take() {
            host::timer_cancel(t);
        }
        self.hide_timer = Some(host::timer_start(HIDE_MS as u32 + 50, false));
        self.repaint();
    }

    fn find(&self) -> Option<At> {
        let (x, y) = self.pointer?;
        self.hits.iter().rev().find(|(_, r)| inside(r, x, y)).map(|h| h.0)
    }

    fn set_open(&mut self, what: Open) {
        self.open = if self.open == what { Open::Nothing } else { what };
        self.scroll = 0.0;
    }

    /// How far along the seek bar the pointer is.
    fn along(&self, r: &Rect) -> f32 {
        let x = self.pointer.map_or(r.x, |p| p.0);
        ((x - r.x) / r.w.max(1.0)).clamp(0.0, 1.0)
    }

    fn drag_seek(&mut self) {
        if self.pressed != Some(At::Seek) {
            return;
        }
        let Some((_, r)) = self.hits.iter().find(|h| h.0 == At::Seek).copied() else { return };
        let to = self.along(&r);
        self.seek_to = Some(to);
        if let Some(st) = player::status() {
            player::send(&Command::Seek(to as f64 * st.duration));
        }
        self.repaint();
    }

    fn toggle_pause(&mut self) {
        let Some(st) = player::status() else { return };
        if st.paused && st.duration > 1.0 && st.position > st.duration - 0.6 {
            player::send(&Command::Seek(0.0)); // it had ended: from the start
        }
        player::send(&Command::Paused(!st.paused));
    }

    fn clicked(&mut self, what: At) {
        let Some(st) = player::status() else { return };
        let now = host::now_ms();
        match what {
            At::Picture => {
                if self.open != Open::Nothing {
                    self.open = Open::Nothing;
                    return;
                }
                // A click pauses; the second of a double click takes that back and changes the size.
                self.toggle_pause();
                if now - self.last_click < 300 {
                    player::send(&Command::Fullscreen(!st.fullscreen));
                    self.last_click = 0;
                } else {
                    self.last_click = now;
                }
            }
            At::Play => self.toggle_pause(),
            At::Previous => {
                let there = self.film.as_ref().is_some_and(|f| f.previous.is_some());
                if there && (st.position <= 3.0 || now - self.last_restart < 2000) {
                    self.last_restart = 0;
                    player::send(&Command::Previous);
                } else {
                    self.last_restart = now;
                    player::send(&Command::Seek(0.0));
                }
            }
            At::Next => player::send(&Command::Next),
            At::Back => player::send(&Command::Step(-STEP_S)),
            At::Forward => player::send(&Command::Step(STEP_S)),
            At::Fullscreen => player::send(&Command::Fullscreen(!st.fullscreen)),
            At::Fill => player::send(&Command::Fill(!st.fill)),
            At::Close => player::send(&Command::Close),
            At::Mute => {
                if st.volume > 0.0 {
                    self.before_mute = st.volume;
                    player::send(&Command::Volume(0.0));
                } else {
                    player::send(&Command::Volume(self.before_mute.max(5.0)));
                }
            }
            At::Subtitles => self.set_open(Open::Subtitles),
            At::Subtitle(i) => {
                let id = match i {
                    0 => Some("no".to_string()),
                    _ => self.film.as_ref().and_then(|f| f.subtitles.get(i - 1)).map(|s| s.id.clone()),
                };
                if let Some(id) = id {
                    player::send(&Command::Subtitle(id));
                }
            }
            At::Speed => self.set_open(Open::Speed),
            At::SpeedOf(i) => {
                player::send(&Command::Speed(SPEEDS[i]));
                self.open = Open::Nothing;
            }
            At::Info => {
                let chapters = self.film.as_ref().is_some_and(|f| !f.chapters.is_empty());
                let on = matches!(self.open, Open::Chapters | Open::Details);
                self.open = if on { Open::Nothing } else if chapters { Open::Chapters } else { Open::Details };
                self.scroll = 0.0;
            }
            At::TabChapters => (self.open, self.scroll) = (Open::Chapters, 0.0),
            At::TabDetails => (self.open, self.scroll) = (Open::Details, 0.0),
            At::Chapter(i) => {
                if let Some(c) = self.film.as_ref().and_then(|f| f.chapters.get(i)) {
                    player::send(&Command::Seek(c.start));
                }
            }
            At::Act(i) => {
                if let Some(a) = self.film.as_ref().and_then(|f| f.actions.get(i)) {
                    player::send(&Command::Act(a.id.clone()));
                }
            }
            At::Seek | At::Card => {}
        }
    }

    fn pointer_event(&mut self, e: PointerEvent) {
        match e {
            PointerEvent::Enter(p) | PointerEvent::Motion(p) => {
                let moved = self.pointer.map_or(true, |(x, y)| (x - p.x).abs() > 0.5 || (y - p.y).abs() > 0.5);
                self.pointer = Some((p.x, p.y));
                if moved {
                    self.activity();
                }
                self.over = self.find();
                self.drag_seek();
                if let (Some((x, y)), Some(s)) = (self.grab, &self.surface) {
                    if (p.x - x).hypot(p.y - y) >= 4.0 {
                        self.grab = None;
                        self.pressed = None;
                        s.begin_move();
                    }
                }
            }
            PointerEvent::Leave => {
                self.pointer = None;
                self.over = None;
                self.pressed = None;
                self.grab = None;
                self.seek_to = None;
                self.repaint();
            }
            PointerEvent::Press((p, MouseButton::Left)) => {
                self.pointer = Some((p.x, p.y));
                self.activity();
                self.over = self.find();
                self.pressed = self.over;
                let full = player::status().is_some_and(|s| s.fullscreen);
                self.grab = (self.over == Some(At::Picture) && !full).then_some((p.x, p.y));
                self.drag_seek();
            }
            PointerEvent::Release((p, MouseButton::Left)) => {
                self.pointer = Some((p.x, p.y));
                self.over = self.find();
                self.grab = None;
                if self.seek_to.take().is_some() {
                    self.seek_wait = Some(host::now_ms());
                }
                if let Some(what) = self.pressed.take() {
                    if self.over == Some(what) {
                        self.clicked(what);
                    }
                }
                self.repaint();
            }
            PointerEvent::Scroll((p, _, dy)) => {
                if self.open != Open::Nothing && self.scroll_max > 0.0 {
                    self.scroll = (self.scroll + dy).clamp(0.0, self.scroll_max);
                    self.pointer = Some((p.x, p.y));
                    self.activity();
                }
            }
            _ => {}
        }
        // A hand over what can be pressed.
        let hand = !matches!(self.over, None | Some(At::Picture) | Some(At::Card));
        let cursor = if hand { frame::Cursor::Pointer } else { frame::Cursor::Default };
        if self.cursor != Some(cursor) {
            if let Some(s) = &self.surface {
                frame::set_cursor(s, cursor);
                self.cursor = Some(cursor);
            }
        }
    }

    fn key(&mut self, e: KeyEvent) -> bool {
        let full = player::status().is_some_and(|s| s.fullscreen);
        if !e.pressed || !full || e.mods.intersects(Modifiers::CTRL | Modifiers::ALT | Modifiers::SUPER) {
            return false;
        }
        match e.sym {
            ESCAPE if self.open != Open::Nothing => self.open = Open::Nothing,
            ESCAPE => player::send(&Command::Fullscreen(false)),
            LEFT => player::send(&Command::Step(-STEP_S)),
            RIGHT => player::send(&Command::Step(STEP_S)),
            SPACE => self.toggle_pause(),
            _ => return false,
        }
        self.activity();
        true
    }

    fn paint(&mut self, c: &Canvas) {
        let e = c.extent();
        let whole = rect(0.0, 0.0, e.w, e.h);
        c.rect(whole, round(0.0), fill(rgba(0.0, 0.0, 0.0, 1.0)));
        self.hits.clear();
        self.hits.push((At::Picture, whole));
        let Some(st) = player::status() else { return };
        if let Some(img) = player::frame() {
            // As large as the window shows it: put down pixel on pixel, in the middle.
            let px = img.extent();
            let k = theme::current_metrics().scale.max(0.1);
            let (w, h) = (px.w / k, px.h / k);
            let at = if (w - e.w).abs() < 1.5 && (h - e.h).abs() < 1.5 {
                whole
            } else {
                rect(((e.w * k - px.w) / 2.0).round() / k, ((e.h * k - px.h) / 2.0).round() / k, w, h)
            };
            c.draw_image(&img, rect(0.0, 0.0, px.w, px.h), at, 1.0, stillwater::plugin::draw::Sampling::Linear);
        }
        self.controls(c, e.w, e.h, &st);
        let over = self.find();
        if over != self.over {
            self.over = over; // what is under a resting pointer changed
            self.repaint();
        }
    }

    fn controls(&mut self, c: &Canvas, w: f32, h: f32, st: &PlayStatus) {
        let film = self.film.take();
        // The controls are on dark in either theme: a light theme's own primary would be lost there.
        let p = theme::current_palette();
        let (primary, on_primary) = if theme::is_dark() { (p.primary, p.on_primary) } else { (mixed(p.primary, WHITE, 0.55), rgba(0.08, 0.09, 0.1, 1.0)) };
        let mut p = Painter { c, s: self, st, film: film.as_ref(), w, h, z: Sizes::of(w), vis: 1.0, primary, on_primary };
        p.all();
        self.film = film;
    }
}

/// The measures of the controls, by the window's width.
struct Sizes {
    pad: f32,    // from the window's edge to what is at the bottom, and to the title
    top: f32,    // to the buttons at the top
    button: f32,
    play: f32,   // the play button; the seek bar runs through its centre
    gap: f32,    // between it and the bar
    title: f32,
    text: f32,
    subtitle: bool,
}

impl Sizes {
    fn of(w: f32) -> Sizes {
        if w < COMPACT {
            Sizes { pad: 12.0, top: 6.0, button: 32.0, play: 44.0, gap: 10.0, title: 14.0, text: 13.0, subtitle: false }
        } else if w > WIDE {
            Sizes { pad: 28.0, top: 20.0, button: 44.0, play: 88.0, gap: 20.0, title: 20.0, text: 16.0, subtitle: true }
        } else {
            Sizes { pad: 16.0, top: 10.0, button: 32.0, play: 64.0, gap: 14.0, title: 15.0, text: 13.0, subtitle: true }
        }
    }
}

struct Painter<'a> {
    c: &'a Canvas,
    s: &'a mut State,
    st: &'a PlayStatus,
    film: Option<&'a FilmInfo>,
    w: f32,
    h: f32,
    z: Sizes,
    vis: f32,
    primary: u32,
    on_primary: u32,
}

impl Painter<'_> {
    fn ease(&self, key: &str, to: f32, how: Curve) -> f32 {
        stillwater::plugin::controls::ease(self.c, key, to, how)
    }

    fn is(&self, what: At) -> bool {
        self.s.over == Some(what) && (self.s.pressed.is_none() || self.s.pressed == Some(what))
    }

    fn held(&self, what: At) -> bool {
        self.s.pressed == Some(what)
    }

    fn hit(&mut self, what: At, r: Rect) {
        self.s.hits.push((what, r));
    }

    fn text(&mut self, t: &str, x: f32, baseline: f32, size: f32, weight: u16, color: u32) {
        self.s.texts.draw(self.c, t, x, baseline, size, weight, color);
    }

    fn width(&mut self, t: &str, size: f32, weight: u16) -> f32 {
        self.s.texts.width(t, size, weight)
    }

    fn elided(&mut self, t: &str, size: f32, weight: u16, most: f32) -> String {
        self.s.texts.elided(t, size, weight, most)
    }

    /// The light under a pressed or hovered control.
    fn glow(&mut self, what: At, key: &str, r: Rect, radius: f32) {
        self.hit(what, r);
        let to = if self.held(what) { 0.18 } else if self.is(what) { 0.12 } else { 0.0 };
        let l = self.ease(&format!("{key}#glow"), to, Curve::Quick);
        if l > 0.002 {
            self.c.rect(r, round(radius), fill(rgba(1.0, 1.0, 1.0, l * self.vis)));
        }
    }

    fn button(&mut self, what: At, key: &str, x: f32, y: f32, size: f32, icon: &str, color: u32) {
        let r = rect(x, y, size, size);
        self.glow(what, key, r, size / 2.0);
        let g = (size * 0.6).round();
        self.c.icon(icon, rect(x + (size - g) / 2.0, y + (size - g) / 2.0, g, g), Some(color));
    }

    fn picture(&self, img: &stillwater::plugin::draw::Image, r: Rect, radius: f32, alpha: f32) {
        self.c.save();
        self.c.clip(r, round(radius));
        self.c.draw_image(img, crop(img.extent(), r.w / r.h), r, alpha, stillwater::plugin::draw::Sampling::Smooth);
        self.c.restore();
        self.c.rect(r, round(radius), stroke(rgba(1.0, 1.0, 1.0, 0.15 * alpha), 1.0));
    }

    fn all(&mut self) {
        let (w, h) = (self.w, self.h);
        let now = host::now_ms();
        let on_control = !matches!(self.s.over, None | Some(At::Picture));
        let want = self.st.paused
            || self.st.loading
            || on_control
            || self.held(At::Seek)
            || self.s.open != Open::Nothing
            || now - self.s.last_activity < HIDE_MS;
        self.vis = self.ease("vis", if want { 1.0 } else { 0.0 }, Curve::Fade);
        // The pointer goes with the controls and comes back with them.
        let show = want || self.s.pointer.is_none() || self.s.pressed.is_some();
        if show != self.s.pointer_shown {
            self.s.pointer_shown = show;
            player::show_pointer(show);
        }

        if let (false, Some(img)) = (self.st.has_video, player::art(Cover::Current)) {
            let side = (w.min(h) * 0.46).clamp(120.0_f32.min(h * 0.7), 320.0);
            self.picture(&img, rect((w - side) / 2.0, (h - side) / 2.0, side, side), 14.0, 1.0);
        }
        if self.vis < 0.01 {
            return;
        }
        let vis = self.vis;
        let ink = rgba(1.0, 1.0, 1.0, vis);
        let bar = self.bar();
        let deep = h - bar.y + 72.0;
        scrim(self.c, rect(0.0, h - deep, w, deep), 0.0, 0.72 * vis);
        scrim(self.c, rect(0.0, 0.0, w, 76.0), 0.5 * vis, 0.0);

        let subtitles_x = self.top(ink);
        self.play(&bar, now);
        self.row(&bar, ink);
        self.seek_bar(&bar, ink, now);
        match self.s.open {
            Open::Subtitles => self.subtitle_card(subtitles_x, ink),
            Open::Speed => self.speed_card(&bar, ink),
            Open::Chapters | Open::Details => self.info_card(ink),
            Open::Nothing => {}
        }
    }

    /// The seek bar's box; the buttons' row is right under it.
    fn bar(&self) -> Rect {
        let z = &self.z;
        let x = z.pad + z.play + z.gap;
        rect(x, self.h - z.pad - z.button - 20.0, (self.w - z.pad - x).max(1.0), 20.0)
    }

    /// The title at the left, the buttons at the right, as many as leave the title its room; where the subtitles' is.
    fn top(&mut self, ink: u32) -> f32 {
        let (y, b) = (self.z.top, self.z.button);
        let mut x = self.w - self.z.top - b;
        let mut subtitles_x = x;
        self.button(At::Close, "close", x, y, b, "close", ink);
        let Some(film) = self.film else { return subtitles_x };
        let lit = |on: bool| if on { faded(self.primary, self.vis) } else { ink };
        let mut buttons = Vec::new();
        if film.details.is_some() || !film.chapters.is_empty() {
            buttons.push((At::Info, "info", "info", lit(matches!(self.s.open, Open::Chapters | Open::Details))));
        }
        if !film.subtitles.is_empty() {
            buttons.push((At::Subtitles, "subtitles", "subtitles", lit(film.subtitle_shown != "no" || self.s.open == Open::Subtitles)));
        }
        for (i, a) in film.actions.iter().enumerate() {
            buttons.push((At::Act(i), a.id.as_str(), a.icon.as_str(), lit(a.checked)));
        }
        for (what, key, icon, color) in buttons {
            if x - b < self.z.pad + 150.0 {
                break;
            }
            x -= b;
            if what == At::Subtitles {
                subtitles_x = x;
            }
            self.button(what, key, x, y, b, icon, color);
        }
        let (left, most, size) = (self.z.pad, (x - self.z.pad - 12.0).max(40.0), self.z.title);
        let title = self.elided(&film.title, size, 600, most);
        if self.z.subtitle && !film.subtitle.is_empty() {
            let line = y + b / 2.0 - 1.0;
            self.text(&title, left, line, size, 600, ink);
            let sub = self.elided(&film.subtitle, 12.0, 400, most);
            self.text(&sub, left, line + 15.0, 12.0, 400, faded(ink, 0.82));
        } else {
            self.text(&title, left, middle(y, b, size), size, 600, ink);
        }
        subtitles_x
    }

    /// The play button; while the film loads a ring runs round it.
    fn play(&mut self, bar: &Rect, now: u64) {
        let d = self.z.play;
        let (cx, cy) = (self.z.pad + d / 2.0, bar.y + bar.h / 2.0);
        self.hit(At::Play, rect(cx - d / 2.0, cy - d / 2.0, d, d));
        let to = if self.held(At::Play) { 0.97 } else if self.is(At::Play) { 1.05 } else { 1.0 };
        let k = self.ease("play#size", to, Curve::Quick);
        let r = rect(cx - d * k / 2.0, cy - d * k / 2.0, d * k, d * k);
        self.c.oval(r, fill(rgba(1.0, 1.0, 1.0, self.vis)));
        let playing = self.ease("pp", if self.st.paused { 0.0 } else { 1.0 }, Curve::Emphasized);
        play_pause(self.c, inset(r, r.w * 0.24), playing, rgba(0.08, 0.09, 0.1, self.vis));
        if !self.st.loading {
            return;
        }
        let from = (now % 1100) as f32 / 1100.0 * std::f32::consts::TAU;
        let path = Path::new();
        for i in 0..=24 {
            let a = from + i as f32 / 24.0 * std::f32::consts::TAU * 0.3;
            let p = Point { x: cx + (d / 2.0 + 4.5) * a.cos(), y: cy + (d / 2.0 + 4.5) * a.sin() };
            if i == 0 { path.move_to(p) } else { path.line_to(p) }
        }
        self.c.draw_path(&path, &pen(faded(self.primary, self.vis), 3.0));
        self.again();
    }

    fn again(&self) {
        if let Some(s) = &self.s.surface {
            s.request_frame();
        }
    }

    /// As the kit's thinSlider: the pointer ahead of the film, a faint part reaches on to it; behind it, the solid part
    /// draws back to it and what would play again stays faint. Off the bar both go back from where the pointer left.
    fn seek_bar(&mut self, bar: &Rect, ink: u32, now: u64) {
        let duration = self.st.duration;
        if duration > 0.0 {
            self.hit(At::Seek, rect(bar.x, bar.y - 2.0, bar.w, bar.h + 2.0));
        }
        let held = self.held(At::Seek);
        let active = duration > 0.0 && (held || self.is(At::Seek));
        if active {
            self.s.seek_seen = self.s.along(bar);
        }
        let film = if duration > 0.0 { (self.st.position / duration).clamp(0.0, 1.0) as f32 } else { 0.0 };
        // Let go: it stays there until the film has come to it.
        if let Some(since) = self.s.seek_wait {
            if held || now - since >= 1000 || (film - self.s.seek_seen).abs() < 0.02 {
                self.s.seek_wait = None;
            } else {
                self.again();
            }
        }
        let waits = self.s.seek_wait.is_some() && !active;
        let at = match self.s.seek_to {
            Some(to) if held => to,
            _ if waits => self.s.seek_seen,
            _ => film,
        };
        let mid = bar.y + bar.h / 2.0;
        let th = self.ease("seek#h", if active { 7.0 } else { 5.0 }, Curve::Quick);
        let reach = self.ease("seek#reach", if active { 1.0 } else { 0.0 }, Curve::Quick);
        let edge = at + (self.s.seek_seen - at) * reach;
        let part = |to: f32, a: f32| self.c.rect(rect(bar.x, mid - th / 2.0, to * bar.w, th), round(th / 2.0), fill(rgba(1.0, 1.0, 1.0, a * self.vis)));
        part(1.0, 0.28);
        if at.max(edge) > 0.0 {
            part(at.max(edge), 0.34);
        }
        if at.min(edge) > 0.0 {
            part(at.min(edge), 1.0);
        }
        if let (Some(film), true) = (self.film, duration > 0.0) {
            for ch in film.chapters.iter().filter(|c| c.start > 1.0) {
                let r = (ch.start / duration) as f32;
                if r > 0.01 && r < 0.99 {
                    self.c.rect(rect(bar.x + r * bar.w - 1.0, mid - th / 2.0, 2.0, th), round(0.0), fill(rgba(0.0, 0.0, 0.0, 0.75 * self.vis)));
                }
            }
        }
        let grip = self.ease("seek#grip", if held { 9.0 } else if active { 7.0 } else { 0.0 }, Curve::Quick);
        if grip > 0.2 {
            self.c.oval(rect(bar.x + at * bar.w - grip, mid - grip, 2.0 * grip, 2.0 * grip), fill(ink));
        }
        if active {
            self.seek_card(bar, self.s.seek_seen);
        }
    }

    /// Over the bar, where the pointer is: the frame there and its time, or the time alone.
    fn seek_card(&mut self, bar: &Rect, pointer: f32) {
        let seconds = pointer as f64 * self.st.duration;
        let time = clock(seconds);
        let tw = self.width(&time, 12.0, 600) + 14.0;
        let x = bar.x + pointer * bar.w;
        let within = |x: f32, w: f32| x.clamp(bar.x, (bar.x + bar.w - w).max(bar.x));
        // (In the smallest window a picture would be a stamp over the title.)
        let img = if bar.y >= 80.0 { player::preview(seconds) } else { None };
        if let Some(img) = img {
            let e = img.extent();
            // No taller than what is over the bar (a phone's upright film).
            let mut cw = PREVIEW_W.min(bar.w);
            let most = (bar.y - 12.0).max(40.0);
            if cw * e.h / e.w.max(1.0) > most {
                cw = most * e.w / e.h.max(1.0);
            }
            let ch = cw * e.h / e.w.max(1.0);
            let r = rect(within(x - cw / 2.0, cw), bar.y - ch - 4.0, cw, ch);
            self.c.save();
            self.c.clip(r, round(10.0));
            self.c.draw_image(&img, rect(0.0, 0.0, e.w, e.h), r, 1.0, stillwater::plugin::draw::Sampling::Smooth);
            self.c.restore();
            self.c.rect(r, round(10.0), stroke(rgba(1.0, 1.0, 1.0, 0.35), 1.0));
            let pill = rect(r.x + (cw - tw) / 2.0, r.y + ch - 26.0, tw, 20.0);
            self.c.rect(pill, round(10.0), fill(rgba(0.0, 0.0, 0.0, 0.62)));
            self.text(&time, pill.x + 7.0, middle(pill.y, 20.0, 12.0), 12.0, 600, WHITE);
        } else {
            let pill = rect(within(x - tw / 2.0, tw), bar.y - 26.0, tw, 24.0);
            self.c.rect(pill, round(12.0), fill(rgba(0.08, 0.08, 0.09, 0.94)));
            self.text(&time, pill.x + 7.0, middle(pill.y, 24.0, 12.0), 12.0, 600, WHITE);
        }
    }

    /// Under the seek bar: previous, 10 s back and on, next and the time; mute, speed and full screen at the right.
    /// In a small window the last to find room are previous and next, then the speed.
    fn row(&mut self, bar: &Rect, ink: u32) {
        let (y, b, size) = (bar.y + bar.h, self.z.button, self.z.text);
        let film = self.film;
        let previous = film.and_then(|f| f.previous.as_ref());
        let next = film.and_then(|f| f.next.as_ref());
        let time = format!("{} / {}", clock(self.st.position), clock(self.st.duration));
        // (As wide as it gets, so that no button comes and goes with a digit.)
        let widest: String = format!("{0} / {0}", clock(self.st.duration)).chars().map(|c| if c.is_ascii_digit() { '0' } else { c }).collect();
        let time_w = self.width(&widest, size, 500) + 16.0;
        let speed = speed_name(self.st.speed);
        let glyph = (b * 0.6).round();
        let speed_w = self.width(&speed, size, 600) + glyph + 21.0;

        let mut room = bar.w + 12.0; // (the outer buttons' glyphs line up with the bar's ends)
        let mut fits = |w: f32| {
            let yes = w <= room;
            room -= if yes { w } else { 0.0 };
            yes
        };
        fits(b * if self.st.fullscreen { 2.0 } else { 1.0 });
        let steps = fits(2.0 * b);
        let mute = fits(b);
        let shows_time = fits(time_w);
        let queue = (previous.is_some() || next.is_some()) && fits(2.0 * b);
        let shows_speed = fits(speed_w);

        let mut x = bar.x - 6.0;
        let (mut previous_x, mut next_x) = (None, None);
        if queue {
            previous_x = Some(x + b / 2.0);
            self.button(At::Previous, "previous", x, y, b, "skip_previous", ink);
            x += b;
        }
        if steps {
            self.button(At::Back, "back", x, y, b, "replay_10", ink);
            self.button(At::Forward, "forward", x + b, y, b, "forward_10", ink);
            x += 2.0 * b;
        }
        if queue {
            if next.is_some() {
                next_x = Some(x + b / 2.0);
                self.button(At::Next, "next", x, y, b, "skip_next", ink);
                x += b;
            }
        }
        if shows_time {
            self.text(&time, x + 8.0, middle(y, b, size), size, 500, faded(ink, 0.9));
        }

        // From the right.
        let mut right = bar.x + bar.w + 6.0 - b;
        self.button(At::Fullscreen, "fullscreen", right, y, b, if self.st.fullscreen { "fullscreen_exit" } else { "fullscreen" }, ink);
        if self.st.fullscreen {
            right -= b;
            self.button(At::Fill, "fill", right, y, b, if self.st.fill { "fit_screen" } else { "crop_free" }, ink);
        }
        if shows_speed {
            right -= speed_w;
            let r = rect(right, y, speed_w, b);
            self.glow(At::Speed, "speed", r, b / 2.0);
            let on = self.s.open == Open::Speed || (self.st.speed - 1.0).abs() > 0.01;
            let color = if on { faded(self.primary, self.vis) } else { ink };
            self.c.icon("speed", rect(right + 8.0, y + (b - glyph) / 2.0, glyph, glyph), Some(color));
            self.text(&speed, right + 13.0 + glyph, middle(y, b, size), size, 600, color);
        }
        if mute {
            right -= b;
            self.button(At::Mute, "mute", right, y, b, if self.st.volume < 0.5 { "volume_off" } else { "volume_up" }, ink);
        }

        // What the buttons beside Play lead to.
        let a = self.ease("peek-previous", if self.is(At::Previous) { 1.0 } else { 0.0 }, Curve::Fade);
        if let (Some(at), Some(film), true) = (previous_x, film, a > 0.01) {
            let mut cards = Vec::new();
            if self.st.position > 3.0 || previous.is_none() {
                cards.push(("Restart", Some("replay"), film.title.as_str(), film.subtitle.as_str(), Cover::Current));
            }
            if let Some(t) = previous {
                let label = if cards.is_empty() { "Previous" } else { "Press again" };
                cards.push((label, None, t.title.as_str(), t.subtitle.as_str(), Cover::Previous));
            }
            self.tracks(at, bar, a, &cards);
        }
        let a = self.ease("peek-next", if self.is(At::Next) { 1.0 } else { 0.0 }, Curve::Fade);
        if let (Some(at), Some(t), true) = (next_x, next, a > 0.01) {
            self.tracks(at, bar, a, &[("Up next", None, t.title.as_str(), t.subtitle.as_str(), Cover::Next)]);
        }
    }

    fn card(&mut self, r: Rect) {
        self.hit(At::Card, r);
        self.c.rect(r, round(10.0), fill(rgba(0.08, 0.08, 0.09, 0.95 * self.vis)));
        self.c.rect(r, round(10.0), stroke(rgba(1.0, 1.0, 1.0, 0.15 * self.vis), 1.0));
    }

    fn tracks(&mut self, at: f32, bar: &Rect, alpha: f32, cards: &[(&str, Option<&str>, &str, &str, Cover)]) {
        let cw = 260.0_f32.min(bar.w);
        let (ch, gap) = (54.0, 6.0);
        let a = alpha * self.vis;
        let x = (at - cw / 2.0).clamp(bar.x, (bar.x + bar.w - cw).max(bar.x));
        let mut y = (bar.y - 4.0 - cards.len() as f32 * (ch + gap) + gap).max(8.0);
        for (label, icon, title, subtitle, cover) in cards {
            let r = rect(x, y, cw, ch);
            self.c.rect(r, round(10.0), fill(rgba(0.08, 0.08, 0.09, 0.94 * a)));
            self.c.rect(r, round(10.0), stroke(rgba(1.0, 1.0, 1.0, 0.12 * a), 1.0));
            let art = rect(x + 8.0, y + 8.0, 38.0, 38.0);
            let img = player::art(*cover);
            if let Some(img) = &img {
                self.picture(img, art, 6.0, a);
            }
            if img.is_none() || icon.is_some() {
                self.c.rect(art, round(6.0), fill(if img.is_some() { rgba(0.0, 0.0, 0.0, 0.45 * a) } else { rgba(1.0, 1.0, 1.0, 0.08 * a) }));
                self.c.icon(icon.unwrap_or("movie"), inset(art, 9.0), Some(rgba(1.0, 1.0, 1.0, if img.is_some() { a } else { 0.6 * a })));
            }
            let (tx, tw) = (x + 56.0, cw - 64.0);
            self.text(label, tx, y + 16.0, 10.0, 600, faded(self.primary, a));
            let t = self.elided(title, 12.0, 600, tw);
            self.text(&t, tx, y + 32.0, 12.0, 600, rgba(1.0, 1.0, 1.0, a));
            let t = self.elided(subtitle, 11.0, 400, tw);
            self.text(&t, tx, y + 46.0, 11.0, 400, rgba(1.0, 1.0, 1.0, 0.65 * a));
            y += ch + gap;
        }
    }

    /// One choice of a list, ticked when it is the one.
    fn choice(&mut self, what: At, r: Rect, label: &str, on: bool, ink: u32) {
        self.hit(what, r);
        if on {
            self.c.rect(r, round(6.0), fill(faded(self.primary, 0.25 * self.vis)));
        } else if self.is(what) {
            self.c.rect(r, round(6.0), fill(faded(ink, 0.08)));
        }
        let label = self.elided(label, 12.0, 500, r.w - 44.0);
        let color = if on { faded(self.primary, self.vis) } else { ink };
        self.text(&label, r.x + 12.0, middle(r.y, r.h, 12.0), 12.0, 500, color);
        if on {
            self.c.icon("check", rect(r.x + r.w - 27.0, r.y + r.h / 2.0 - 9.0, 18.0, 18.0), Some(color));
        }
    }

    /// Rows `each` high in `r`, as many as there are, scrolled; `row` draws one.
    fn list(&mut self, r: Rect, each: f32, n: usize, mut row: impl FnMut(&mut Self, usize, Rect)) {
        self.s.scroll_max = (n as f32 * each - r.h).max(0.0);
        self.s.scroll = self.s.scroll.min(self.s.scroll_max);
        let off = self.ease(&format!("scroll{}", self.s.open as u8), self.s.scroll, Curve::Quick);
        self.c.save();
        self.c.clip(r, round(0.0));
        for i in (off / each) as usize..n {
            let y = r.y + i as f32 * each - off;
            if y >= r.y + r.h {
                break;
            }
            let before = self.s.hits.len();
            row(self, i, rect(r.x, y, r.w, each));
            for h in &mut self.s.hits[before..] {
                // (Only what shows can be pressed.)
                let (top, bottom) = (h.1.y.max(r.y), (h.1.y + h.1.h).min(r.y + r.h));
                (h.1.y, h.1.h) = (top, (bottom - top).max(0.0));
            }
        }
        self.c.restore();
        if self.s.scroll_max > 0.0 {
            let whole = n as f32 * each;
            let th = (r.h * r.h / whole).max(24.0);
            let y = r.y + (r.h - th) * off / self.s.scroll_max;
            self.c.rect(rect(r.x + r.w - 3.0, y, 3.0, th), round(1.5), fill(rgba(1.0, 1.0, 1.0, 0.3 * self.vis)));
        }
    }

    /// Under the buttons at the top: a card's place, `ch` high if there is room for it.
    fn under_top(&self, x: f32, cw: f32, ch: f32) -> Rect {
        let pad = self.z.pad;
        let y = self.z.top + self.z.button + 6.0;
        let over_bar = self.bar().y - 4.0 - y;
        // (Too little over the bar: down to the window's edge.)
        let most = if over_bar >= ch.min(150.0) { over_bar } else { self.h - y - 8.0 };
        rect(x.clamp(pad, (self.w - pad - cw).max(pad)), y, cw, ch.min(most))
    }

    fn subtitle_card(&mut self, button_x: f32, ink: u32) {
        let Some(film) = self.film.filter(|f| !f.subtitles.is_empty()) else { return };
        let cw = 220.0_f32.min(self.w - 2.0 * self.z.pad);
        let n = film.subtitles.len() + 1;
        let r = self.under_top(button_x + (self.z.button - cw) / 2.0, cw, 12.0 + n as f32 * 32.0);
        self.card(r);
        self.list(inset(r, 6.0), 32.0, n, |p, i, r| {
            let (label, on) = match i {
                0 => ("Off", film.subtitle_shown == "no"),
                _ => (film.subtitles[i - 1].name.as_str(), film.subtitle_shown == film.subtitles[i - 1].id),
            };
            p.choice(At::Subtitle(i), r, label, on, ink);
        });
    }

    /// Over the bar's right end, four speeds to a line.
    fn speed_card(&mut self, bar: &Rect, ink: u32) {
        let (cw, ch) = (236.0_f32.min(bar.w), 84.0);
        let r = rect(bar.x + bar.w - cw, (bar.y - 4.0 - ch).max(4.0), cw, ch);
        self.card(r);
        self.s.scroll_max = 0.0;
        let each = (cw - 16.0 - 12.0) / 4.0;
        let on_primary = self.on_primary;
        for (i, v) in SPEEDS.iter().enumerate() {
            let b = rect(r.x + 8.0 + (i % 4) as f32 * (each + 4.0), r.y + 8.0 + (i / 4) as f32 * 36.0, each, 32.0);
            let on = (self.st.speed - v).abs() < 0.05;
            self.hit(At::SpeedOf(i), b);
            let ground = if on { faded(self.primary, self.vis) } else { faded(ink, if self.is(At::SpeedOf(i)) { 0.2 } else { 0.1 }) };
            self.c.rect(b, round(16.0), fill(ground));
            let name = speed_name(*v);
            let tw = self.width(&name, 13.0, 600);
            self.text(&name, b.x + (each - tw) / 2.0, middle(b.y, b.h, 13.0), 13.0, 600, if on { faded(on_primary, self.vis) } else { ink });
        }
    }

    /// Chapters and details.
    fn info_card(&mut self, ink: u32) {
        let Some(film) = self.film.filter(|f| f.details.is_some() || !f.chapters.is_empty()) else { return };
        let pw = 300.0_f32.min(self.w - 2.0 * self.z.pad);
        let listed = !film.chapters.is_empty() && self.s.open == Open::Chapters;
        let r = self.under_top(self.w, pw, if listed { 56.0 + film.chapters.len() as f32 * 34.0 } else { 260.0 });
        self.card(r);
        let chapters = !film.chapters.is_empty() && self.s.open == Open::Chapters;
        let mut x = r.x + 14.0;
        let on_primary = self.on_primary;
        let tabs = [
            (At::TabChapters, "Chapters", chapters, !film.chapters.is_empty()),
            (At::TabDetails, "Details", !chapters, film.details.is_some()),
        ];
        for (what, name, on, there) in tabs {
            if !there {
                continue;
            }
            let tw = self.width(name, 12.0, 600) + 24.0;
            let t = rect(x, r.y + 10.0, tw, 28.0);
            self.hit(what, t);
            let hover = if self.is(what) { 0.18 } else { 0.1 };
            self.c.rect(t, round(14.0), fill(if on { faded(self.primary, self.vis) } else { faded(ink, hover) }));
            self.text(name, x + 12.0, middle(t.y, 28.0, 12.0), 12.0, 600, if on { faded(on_primary, self.vis) } else { faded(ink, 0.75) });
            x += tw + 8.0;
        }

        let mut y = r.y + 46.0;
        let end = r.y + r.h - 10.0;
        if chapters {
            let area = rect(r.x + 10.0, y, pw - 20.0, end - y);
            let position = self.st.position;
            self.list(area, 34.0, film.chapters.len(), |p, i, r| {
                let ch = &film.chapters[i];
                let current = position >= ch.start && film.chapters.get(i + 1).map_or(true, |n| position < n.start);
                let r = rect(r.x, r.y, r.w, 32.0);
                p.hit(At::Chapter(i), r);
                if current {
                    p.c.rect(r, round(6.0), fill(faded(p.primary, 0.22 * p.vis)));
                } else if p.is(At::Chapter(i)) {
                    p.c.rect(r, round(6.0), fill(faded(ink, 0.08)));
                }
                let color = if current { faded(p.primary, p.vis) } else { faded(ink, 0.6) };
                p.text(&clock(ch.start), r.x + 8.0, middle(r.y, r.h, 11.0), 11.0, 500, color);
                let title = p.elided(&ch.title, 12.0, 500, r.w - 68.0);
                p.text(&title, r.x + 56.0, middle(r.y, r.h, 12.0), 12.0, 500, faded(ink, if current { 1.0 } else { 0.9 }));
            });
        } else if let Some(d) = &film.details {
            let most = pw - 28.0;
            if !d.channel.is_empty() {
                let t = self.elided(&d.channel, 14.0, 600, most);
                self.text(&t, r.x + 14.0, y + 14.0, 14.0, 600, ink);
                y += 26.0;
            }
            let mut line = if d.views > 0 { views(d.views) } else { String::new() };
            if !d.published.is_empty() {
                if !line.is_empty() {
                    line += "  \u{2022}  ";
                }
                line += &d.published;
            }
            if !line.is_empty() {
                let t = self.elided(&line, 11.0, 500, most);
                self.text(&t, r.x + 14.0, y + 12.0, 11.0, 500, faded(ink, 0.65));
                y += 24.0;
            }
            if !d.description.is_empty() {
                paragraph(self.c, &d.description, Point { x: r.x + 14.0, y: y + 4.0 }, most, ((end - y - 4.0) / 16.0).max(1.0) as u32, faded(ink, 0.8));
            }
            self.s.scroll_max = 0.0;
        }
    }
}

// ---- exports ----

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(id: u32) {
        S.with(|s| {
            let mut s = s.borrow_mut();
            if s.hide_timer == Some(id) {
                s.hide_timer = None;
                s.repaint(); // finds the stillness, and fades
            }
        });
    }
    fn setting_changed(key: String, v: Value) {
        let yes = matches!(v, Value::Boolean(true));
        match key.as_str() {
            "player:open" if yes => {
                S.with(|s| s.borrow_mut().film = player::film());
                if let Err(e) = app_host::open_window("main") {
                    host::log(Severity::Error, &format!("no window: {e}"));
                    player::send(&Command::Close);
                }
            }
            "player:open" => {
                let surface = S.with(|s| s.borrow_mut().surface.take());
                if let Some(s) = surface {
                    s.close();
                }
            }
            "player:film" => S.with(|s| {
                let mut s = s.borrow_mut();
                let film = player::film();
                if film.as_ref().map(|f| f.serial) != s.film.as_ref().map(|f| f.serial) {
                    s.open = Open::Nothing; // another film's lists
                    s.last_restart = 0;
                }
                s.film = film;
                s.repaint();
            }),
            _ => S.with(|s| s.borrow().repaint()),
        }
    }
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        Err(format!("no command {id}"))
    }
}

struct Window;

impl app::Guest for Guest {
    type Window = Window;
    /// D-Bus started the player: the window comes with the film.
    fn activate(_app_id: String, _args: Vec<String>) {}
}

impl app::GuestWindow for Window {
    fn new(_window_id: String, surface: Surface) -> Self {
        S.with(|s| {
            let mut s = s.borrow_mut();
            s.surface = Some(Rc::new(surface));
            s.pointer = None;
            s.over = None;
            s.pressed = None;
            s.grab = None;
            s.open = Open::Nothing;
            s.cursor = None;
            s.activity();
        });
        Window
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        S.with(|s| s.borrow_mut().paint(c));
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        S.with(|s| s.borrow_mut().pointer_event(e));
        true
    }
    fn key(&self, e: KeyEvent) -> bool {
        S.with(|s| s.borrow_mut().key(e))
    }
    fn control(&self, _id: String, _v: ControlValue) {}
    fn close_requested(&self) -> bool {
        true // the host ends the film with it
    }
}

export!(Guest);
