//! The four app window frames (sdk/wit/frame.wit). stillwater-app draws each window's frame: the
//! glass, the title, the window buttons and the left pane's pages. This app only draws in the areas
//! the frame gives it, asked for in each paint:
//!
//!   sheet, titlebar, sidebar   each area outlined with its name and size
//!   player                     a player's layout on all four pieces: a search field in the header,
//!                              the pages in the left pane (the frame's), the page in the content,
//!                              what plays next in the right pane, the track and the controls on
//!                              the bottom bar
//!
//! Each area is logged when it changes ("area <window> <name> x y w h"), and each page change
//! ("page <id>"): the headless probe reads them (scripts/probe/plugin_frames.sh).

use std::cell::RefCell;
use std::collections::HashMap;

wit_bindgen::generate!({
    path: "../../wit",
    world: "standalone",
});

use exports::stillwater::plugin::{app, plugin};
use stillwater::plugin::draw::{Align, Canvas, Paint, Radii, TextStyle, Weight};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Point, Rect, Severity, Value};
use stillwater::plugin::{app_host, controls, frame, host, theme};

const AREAS: [&str; 5] = ["content", "header", "left", "right", "bottom"];

fn log(s: &str) {
    host::log(Severity::Info, s);
}

#[derive(Default)]
struct State {
    logged: HashMap<String, String>, // "<window>/<area>" -> what was logged last
    playing: bool,
    position: f32,
    query: String,
}

thread_local! {
    static S: RefCell<State> = RefCell::new(State::default());
}

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(_id: u32) {}
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        Err(format!("no command {id}"))
    }
}

impl app::Guest for Guest {
    type Window = Window;
    // Each app has one window of the same id.
    fn activate(app_id: String, _args: Vec<String>) {
        if let Err(e) = app_host::open_window(&app_id) {
            log(&format!("open {app_id}: {e}"));
        }
    }
}

struct Window {
    id: String,
    surface: Surface,
}

fn style(size: f32, weight: Weight, color: u32, align: Align) -> TextStyle {
    TextStyle { size, weight, color, align, max_width: None, max_lines: 1 }
}

fn alpha(c: u32, a: u8) -> u32 {
    (c & 0x00ff_ffff) | (u32::from(a) << 24)
}

fn radii(r: f32) -> Radii {
    Radii { tl: r, tr: r, br: r, bl: r }
}

impl Window {
    fn area(&self, name: &str) -> Option<Rect> {
        let r = frame::area(&self.surface, name)?;
        let line = format!("{} {} {} {}", r.x, r.y, r.w, r.h);
        S.with(|s| {
            let key = format!("{}/{}", self.id, name);
            if s.borrow().logged.get(&key) != Some(&line) {
                log(&format!("area {} {} {}", self.id, name, line));
                s.borrow_mut().logged.insert(key, line);
            }
        });
        Some(r)
    }

    // An area outlined, its name and size in its top-left corner.
    fn outline(&self, c: &Canvas, name: &str, r: Rect) {
        if r.w < 8.0 || r.h < 8.0 {
            return;
        }
        let p = theme::current_palette();
        let b = Rect { x: r.x + 4.0, y: r.y + 4.0, w: r.w - 8.0, h: r.h - 8.0 };
        c.rect(b, radii(8.0), Paint { color: alpha(p.primary, 0x22), stroke_width: 0.0 });
        c.rect(b, radii(8.0), Paint { color: alpha(p.primary, 0xaa), stroke_width: 1.5 });
        if b.w > 60.0 && b.h > 20.0 {
            let t = format!("{name} {}x{}", r.w.round(), r.h.round());
            let mut st = style(12.0, Weight::Medium, p.on_surface, Align::Start);
            st.max_width = Some(b.w - 16.0);
            c.text(&t, Point { x: b.x + 8.0, y: b.y + 18.0 }, st);
        }
    }

    fn player(&self, c: &Canvas) {
        let p = theme::current_palette();
        let page = frame::page(&self.surface);
        if let Some(h) = self.area("header") {
            if h.w > 120.0 {
                let w = h.w.min(320.0);
                let q = S.with(|s| s.borrow().query.clone());
                controls::text_field(c, "search", Rect { x: h.x + h.w - w, y: h.y + 8.0, w, h: h.h - 16.0 }, &q, "Search music");
            }
        }
        if let Some(r) = self.area("content") {
            let rows: &[(&str, &str)] = match page.as_str() {
                "history" => &[("Yesterday", "12 tracks"), ("Monday", "30 tracks"), ("Last week", "84 tracks")],
                "playing" => &[("Up next", "Track 2"), ("Then", "Track 3")],
                _ => &[("Albums", "48"), ("Artists", "31"), ("Tracks", "612"), ("Playlists", "7")],
            };
            let mut y = r.y + 12.0;
            for (i, (title, sub)) in rows.iter().enumerate() {
                if y + 56.0 > r.y + r.h {
                    break;
                }
                controls::list_row(c, &format!("row/{i}"), Rect { x: r.x + 12.0, y, w: r.w - 24.0, h: 56.0 }, title, Some(sub), Some("album"));
                y += 60.0;
            }
        }
        if let Some(r) = self.area("right") {
            let mut st = style(14.0, Weight::Medium, p.on_surface, Align::Start);
            st.max_width = Some(r.w - 32.0);
            c.text("Up next", Point { x: r.x + 16.0, y: r.y + 28.0 }, st);
            let mut y = r.y + 44.0;
            for i in 2..6 {
                if y + 48.0 > r.y + r.h {
                    break;
                }
                controls::list_row(c, &format!("next/{i}"), Rect { x: r.x + 8.0, y, w: r.w - 16.0, h: 48.0 }, &format!("Track {i}"), None, Some("music_note"));
                y += 48.0;
            }
        }
        if let Some(b) = self.area("bottom") {
            let (playing, pos) = S.with(|s| (s.borrow().playing, s.borrow().position));
            // The track on the player bar's left: its art, then its name when there is room.
            let art = Rect { x: b.x + 16.0, y: b.y + (b.h - 56.0) / 2.0, w: 56.0, h: 56.0 };
            c.rect(art, radii(10.0), Paint { color: p.primary, stroke_width: 0.0 });
            c.icon("music_note", Rect { x: art.x + 14.0, y: art.y + 14.0, w: 28.0, h: 28.0 }, Some(p.on_primary));
            if b.w > 640.0 {
                let mut st = style(14.0, Weight::Medium, p.on_surface, Align::Start);
                st.max_width = Some(b.w / 2.0 - 180.0);
                c.text("Track 1", Point { x: art.x + 68.0, y: art.y + 24.0 }, st);
                let mut st2 = style(12.0, Weight::Regular, p.on_surface_variant, Align::Start);
                st2.max_width = Some(b.w / 2.0 - 180.0);
                c.text("An artist", Point { x: art.x + 68.0, y: art.y + 44.0 }, st2);
            }
            let cx = b.x + b.w / 2.0;
            let top = b.y + 10.0;
            controls::icon_button(c, "prev", Rect { x: cx - 76.0, y: top, w: 40.0, h: 40.0 }, "skip_previous");
            controls::icon_button(c, "play", Rect { x: cx - 24.0, y: top - 2.0, w: 48.0, h: 44.0 }, if playing { "pause" } else { "play_arrow" });
            controls::icon_button(c, "next", Rect { x: cx + 36.0, y: top, w: 40.0, h: 40.0 }, "skip_next");
            let sw = (b.w - 400.0).clamp(120.0, 520.0);
            controls::slider(c, "seek", Rect { x: cx - sw / 2.0, y: b.y + b.h - 34.0, w: sw, h: 24.0 }, pos, 0.0, 1.0);
        }
    }
}

impl app::GuestWindow for Window {
    fn new(window_id: String, host: Surface) -> Self {
        Window { id: window_id, surface: host }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        if self.id == "player" {
            self.player(c);
            return;
        }
        for name in AREAS {
            if let Some(r) = self.area(name) {
                self.outline(c, name, r);
            }
        }
    }
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn control(&self, id: String, v: ControlValue) {
        match (id.as_str(), v) {
            ("frame.page", ControlValue::Edited(page)) => log(&format!("page {page}")),
            ("play", ControlValue::Clicked) => S.with(|s| {
                let mut s = s.borrow_mut();
                s.playing = !s.playing;
                log(&format!("playing {}", s.playing));
            }),
            ("seek", ControlValue::Changed(v)) => S.with(|s| s.borrow_mut().position = v),
            ("search", ControlValue::Edited(t)) => S.with(|s| s.borrow_mut().query = t),
            (other, _) => log(&format!("control {other}")),
        }
        self.surface.invalidate();
    }
    fn close_requested(&self) -> bool {
        true
    }
}

export!(Guest);
