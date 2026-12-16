//! The scratchpad (app.wasm, world `standalone`): a notepad of pages in a window of its own,
//! run by stillwater-app. It replaces the interface layer's built-in scratchpad (no cloud sync).
//!
//!   header  "Scratchpad", Find, New page, the page before, "n / N", the page after, Delete this
//!           page, Close; a press on the header (not a button) moves the window
//!   find    (Find or Ctrl+F) a field searching every page: Enter or Down the next match, Up the
//!           one before, Escape closes it; the match is selected in the page while the field types
//!   text    the page (the host's editor: wrap, selection, undo, lists, the clipboard, IME)
//!   keys    Ctrl+N a new page, Ctrl+PageUp / Ctrl+PageDown the page before / after, Escape closes
//!           (the find bar or the delete question first)
//!
//! Storage: ../common/pages.rs, written 300 ms after typing pauses, and at once on a page change
//! or a close. Started with args by the palette (shell.wasm): `new`, `page <id>`, `find <text>`.

use std::cell::RefCell;
use std::rc::Rc;

wit_bindgen::generate!({
    path: "../../../sdk/wit",
    world: "standalone",
});

#[path = "../../common/pages.rs"]
mod pages;

use exports::stillwater::plugin::{app, plugin};
use stillwater::plugin::draw::{Align, Canvas, Paint, Radii, TextStyle, Weight};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, MouseButton, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Point, Rect, Severity, Value};
use stillwater::plugin::{app_host, controls, draw, host, theme};

const HEADER: f32 = 48.0;
const PAD: f32 = 12.0;
const BTN: f32 = 32.0;
const FIND_H: f32 = 38.0;
const SAVE_MS: u32 = 300;

const ESCAPE: u32 = 0xff1b;
const UP: u32 = 0xff52;
const DOWN: u32 = 0xff54;
const PAGE_UP: u32 = 0xff55;
const PAGE_DOWN: u32 = 0xff56;

fn log(s: &str) {
    host::log(Severity::Info, s);
}

struct Page {
    id: String,
    text: String,
}

#[derive(Default)]
struct State {
    pages: Vec<Page>,
    cur: usize,
    unsaved: bool,           // the page shown was typed in, not written yet
    save_timer: Option<u32>,
    finding: bool,
    query: String,
    matches: Vec<(usize, usize)>, // (page, byte offset)
    match_i: Option<usize>,
    confirm_delete: bool,
    surface: Option<Rc<Surface>>,
    next_id: u32,
    indexed: bool, // the page list in storage is this one (a first page is only listed once written)
}

thread_local! {
    static S: RefCell<State> = RefCell::new(State::default());
}

impl State {
    fn load(&mut self) {
        let ix = pages::load_index();
        self.pages = ix.ids.iter().map(|id| Page { id: id.clone(), text: pages::read(id) }).collect();
        if self.pages.is_empty() {
            let id = self.new_id();
            self.pages.push(Page { id, text: String::new() });
        }
        self.cur = self.pages.iter().position(|p| p.id == ix.current).unwrap_or(0);
        self.indexed = !ix.ids.is_empty();
    }

    fn new_id(&mut self) -> String {
        self.next_id += 1;
        let (secs, _) = host::wall_clock();
        format!("p{:x}{:x}{:x}", secs, host::now_ms() & 0xffff, self.next_id)
    }

    fn save_index(&mut self) {
        self.indexed = true;
        let ix = pages::Index { ids: self.pages.iter().map(|p| p.id.clone()).collect(), current: self.pages[self.cur].id.clone() };
        if let Err(e) = pages::save_index(&ix) {
            host::log(Severity::Warn, &format!("the page list wasn't saved: {e}"));
        }
    }

    /// What was typed reaches storage.
    fn flush(&mut self) {
        if let Some(t) = self.save_timer.take() {
            host::timer_cancel(t);
        }
        if !self.unsaved {
            return;
        }
        self.unsaved = false;
        let p = &self.pages[self.cur];
        if let Err(e) = pages::write(&p.id, &p.text) {
            host::log(Severity::Warn, &format!("page not saved: {e}"));
        }
        if !self.indexed {
            self.save_index();
        }
    }

    fn repaint(&self) {
        if let Some(s) = &self.surface {
            s.invalidate();
        }
    }

    fn go_to(&mut self, i: usize) {
        if i >= self.pages.len() || i == self.cur {
            return;
        }
        self.flush();
        self.cur = i;
        self.confirm_delete = false;
        self.save_index();
        self.repaint();
    }

    /// A new page at the end, or the last one if it is blank already.
    fn new_page(&mut self) {
        self.flush();
        if self.pages.last().is_some_and(|p| p.text.trim().is_empty()) {
            self.cur = self.pages.len() - 1;
        } else {
            let id = self.new_id();
            self.pages.push(Page { id, text: String::new() });
            self.cur = self.pages.len() - 1;
        }
        self.confirm_delete = false;
        self.save_index();
        controls::focus("text");
        self.repaint();
    }

    fn delete_page(&mut self) {
        if let Some(t) = self.save_timer.take() {
            host::timer_cancel(t);
        }
        self.unsaved = false;
        let gone = self.pages.remove(self.cur);
        pages::remove(&gone.id);
        if self.pages.is_empty() {
            let id = self.new_id();
            self.pages.push(Page { id, text: String::new() });
        }
        self.cur = self.cur.min(self.pages.len() - 1);
        self.confirm_delete = false;
        self.save_index();
        if self.finding {
            self.find(false);
        }
        self.repaint();
    }

    fn edited(&mut self, text: String) {
        if self.pages[self.cur].text == text {
            return;
        }
        self.pages[self.cur].text = text;
        self.unsaved = true;
        if self.save_timer.is_none() {
            self.save_timer = Some(host::timer_start(SAVE_MS, false));
        }
        if self.finding {
            self.find(false); // a recount: the match stays unselected until the next step
        }
    }

    // ---- find: every page, in page order, case-insensitive (ASCII) ----

    fn open_find(&mut self, text: Option<String>) {
        self.finding = true;
        self.confirm_delete = false;
        if let Some(t) = text {
            self.query = t;
        }
        controls::focus("find-field");
        self.find(true);
        self.repaint();
    }

    fn close_find(&mut self) {
        self.finding = false;
        self.matches.clear();
        self.match_i = None;
        controls::focus("text");
        self.repaint();
    }

    /// Every match again. `show`: select the first one on or after the page shown.
    fn find(&mut self, show: bool) {
        self.matches.clear();
        self.match_i = None;
        let q = self.query.as_bytes();
        if q.is_empty() {
            return;
        }
        for (pi, p) in self.pages.iter().enumerate() {
            let t = p.text.as_bytes();
            let mut i = 0;
            while i + q.len() <= t.len() {
                if t[i..i + q.len()].eq_ignore_ascii_case(q) && p.text.is_char_boundary(i) {
                    self.matches.push((pi, i));
                    i += q.len();
                } else {
                    i += 1;
                }
            }
        }
        if show && !self.matches.is_empty() {
            let first = self.matches.iter().position(|m| m.0 >= self.cur).unwrap_or(0);
            self.show_match(first);
        }
    }

    fn step(&mut self, by: i32) {
        if self.matches.is_empty() {
            return;
        }
        let n = self.matches.len() as i32;
        let i = match self.match_i {
            Some(i) => (i as i32 + by).rem_euclid(n),
            None => {
                // From the page shown: the first match on it or after (or before, going back).
                let at = if by > 0 {
                    self.matches.iter().position(|m| m.0 >= self.cur).unwrap_or(0)
                } else {
                    self.matches.iter().rposition(|m| m.0 <= self.cur).unwrap_or(self.matches.len() - 1)
                };
                at as i32
            }
        };
        self.show_match(i as usize);
    }

    fn show_match(&mut self, i: usize) {
        let (page, pos) = self.matches[i];
        self.match_i = Some(i);
        if page != self.cur {
            self.flush();
            self.cur = page;
            self.save_index();
        }
        let len = self.query.len() as u32;
        controls::select("text", pos as u32, pos as u32 + len);
        self.repaint();
    }

    /// The palette's args: `new`, `page <id>`, `find <text>` (none: just open).
    fn apply_args(&mut self, args: &[String]) {
        match args.first().map(String::as_str) {
            Some("new") => self.new_page(),
            Some("page") => {
                if let Some(i) = args.get(1).and_then(|id| self.pages.iter().position(|p| &p.id == id)) {
                    self.go_to(i);
                }
                controls::focus("text");
            }
            Some("find") => self.open_find(Some(args.get(1).cloned().unwrap_or_default())),
            _ => {
                if !self.finding {
                    controls::focus("text");
                }
            }
        }
    }
}

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        S.with(|s| s.borrow_mut().load());
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(id: u32) {
        S.with(|s| {
            let mut s = s.borrow_mut();
            if s.save_timer == Some(id) {
                s.save_timer = None;
                s.flush();
            }
        });
    }
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        Err(format!("no command {id}"))
    }
}

impl app::Guest for Guest {
    type Window = Window;
    fn activate(_app_id: String, args: Vec<String>) {
        if let Err(e) = app_host::open_window("main") {
            log(&format!("open main: {e}"));
            return;
        }
        S.with(|s| s.borrow_mut().apply_args(&args));
    }
}

struct Window {
    surface: Rc<Surface>,
}

fn style(size: f32, weight: Weight, color: u32) -> TextStyle {
    TextStyle { size, weight, color, align: Align::Start, max_width: None, max_lines: 1 }
}

fn with_alpha(c: u32, a: u8) -> u32 {
    (c & 0x00ff_ffff) | (u32::from(a) << 24)
}

const R0: Radii = Radii { tl: 0.0, tr: 0.0, br: 0.0, bl: 0.0 };

impl app::GuestWindow for Window {
    fn new(_window_id: String, host: Surface) -> Self {
        let surface = Rc::new(host);
        S.with(|s| s.borrow_mut().surface = Some(surface.clone()));
        Window { surface }
    }

    fn frame(&self, _now_ms: u64) {}

    fn paint(&self, c: &Canvas) {
        let e = c.extent();
        let p = theme::current_palette();
        S.with(|s| {
            let s = s.borrow();
            let n = s.pages.len();
            let (w, h) = (e.w, e.h);
            let title = if s.confirm_delete { "Delete this page?" } else { "Scratchpad" };
            let ty = (HEADER - 20.0) / 2.0;
            c.text(title, Point { x: PAD + 4.0, y: ty }, style(15.0, Weight::Medium, p.on_surface));

            // The header's buttons, right to left.
            let by = (HEADER - BTN) / 2.0;
            let mut x = w - 8.0 - BTN;
            let button = |id: &str, icon: &str, x: f32| controls::icon_button(c, id, Rect { x, y: by, w: BTN, h: BTN }, icon);
            if s.confirm_delete {
                controls::button(c, "delete-cancel", Rect { x: w - 8.0 - 84.0, y: by, w: 84.0, h: BTN }, "Cancel", None, controls::Emphasis::Tonal);
                controls::button(c, "delete-confirm", Rect { x: w - 8.0 - 84.0 - 6.0 - 84.0, y: by, w: 84.0, h: BTN }, "Delete", Some("delete"), controls::Emphasis::Filled);
            } else {
                button("close", "close", x);
                x -= BTN + 2.0;
                if n > 1 {
                    button("delete", "delete", x);
                }
                x -= BTN + 2.0;
                if s.cur + 1 < n {
                    button("next", "chevron_right", x);
                }
                let count = format!("{} / {}", s.cur + 1, n.max(1));
                let ts = style(12.0, Weight::Medium, p.on_surface_variant);
                let cw = draw::measure_text(&count, ts).w;
                x -= cw + 8.0;
                c.text(&count, Point { x: x + 4.0, y: (HEADER - 16.0) / 2.0 }, ts);
                x -= BTN;
                if s.cur > 0 {
                    button("prev", "chevron_left", x);
                }
                x -= BTN + 2.0;
                button("add", "add", x);
                x -= BTN + 2.0;
                button("find", "search", x);
            }

            let mut top = HEADER;
            if s.confirm_delete {
                let band = Rect { x: PAD, y: top, w: w - 2.0 * PAD, h: 40.0 };
                let r = Radii { tl: 10.0, tr: 10.0, br: 10.0, bl: 10.0 };
                c.rect(band, r, Paint { color: with_alpha(p.error, 0x2a), stroke_width: 0.0 });
                let mut ts = style(12.5, Weight::Regular, p.on_surface);
                ts.max_width = Some(band.w - 20.0);
                ts.max_lines = 2;
                c.text("Its text will be lost, and this can't be undone.", Point { x: band.x + 10.0, y: band.y + 11.0 }, ts);
                top += 40.0 + 6.0;
            }
            if s.finding {
                let right = w - PAD - 2.0 * BTN - 4.0;
                let label = if s.query.is_empty() {
                    String::new()
                } else if s.matches.is_empty() {
                    "No matches".to_string()
                } else if let Some(i) = s.match_i {
                    format!("{} / {}", i + 1, s.matches.len())
                } else {
                    format!("{} {}", s.matches.len(), if s.matches.len() == 1 { "match" } else { "matches" })
                };
                let ts = style(12.0, Weight::Medium, p.on_surface_variant);
                let lw = if label.is_empty() { 0.0 } else { draw::measure_text(&label, ts).w + 8.0 };
                controls::text_field(c, "find-field", Rect { x: PAD, y: top, w: right - lw - PAD - 4.0, h: FIND_H }, &s.query, "Find on every page");
                if !label.is_empty() {
                    c.text(&label, Point { x: right - lw, y: top + (FIND_H - 16.0) / 2.0 }, ts);
                }
                let fy = top + (FIND_H - BTN) / 2.0;
                controls::icon_button(c, "find-prev", Rect { x: right, y: fy, w: BTN, h: BTN }, "keyboard_arrow_up");
                controls::icon_button(c, "find-next", Rect { x: right + BTN + 4.0, y: fy, w: BTN, h: BTN }, "keyboard_arrow_down");
                top += FIND_H + 6.0;
            }
            // A hairline under the header.
            c.rect(Rect { x: PAD, y: HEADER - 1.0, w: w - 2.0 * PAD, h: 1.0 }, R0, Paint { color: with_alpha(p.outline, 0x30), stroke_width: 0.0 });

            let text = &s.pages[s.cur].text;
            controls::text_area(c, "text", Rect { x: PAD, y: top + 4.0, w: w - 2.0 * PAD, h: (h - top - 4.0 - PAD).max(20.0) }, text, "Start typing…");
        });
    }

    fn pointer(&self, e: PointerEvent) -> bool {
        match e {
            // The header (not its buttons) moves the window.
            PointerEvent::Press((pt, MouseButton::Left)) if pt.y < HEADER => {
                self.surface.begin_move();
                true
            }
            _ => false,
        }
    }

    fn key(&self, e: KeyEvent) -> bool {
        if !e.pressed {
            return false;
        }
        let ctrl = e.mods.contains(stillwater::plugin::input_types::Modifiers::CTRL);
        S.with(|s| {
            let mut s = s.borrow_mut();
            let lower = if (0x41..=0x5a).contains(&e.sym) { e.sym + 32 } else { e.sym };
            match (ctrl, lower) {
                (true, 0x66) => s.open_find(None), // Ctrl+F
                (true, 0x6e) => s.new_page(),      // Ctrl+N
                (true, PAGE_UP) => {
                    let c = s.cur;
                    if c > 0 {
                        s.go_to(c - 1);
                    }
                }
                (true, PAGE_DOWN) => {
                    let c = s.cur;
                    s.go_to(c + 1);
                }
                (false, UP) if s.finding => s.step(-1),
                (false, DOWN) if s.finding => s.step(1),
                (_, ESCAPE) if s.confirm_delete => {
                    s.confirm_delete = false;
                    s.repaint();
                }
                (_, ESCAPE) if s.finding => s.close_find(),
                _ => return false,
            }
            true
        })
    }

    fn control(&self, id: String, v: ControlValue) {
        S.with(|s| {
            let mut s = s.borrow_mut();
            match (id.as_str(), v) {
                ("text", ControlValue::Edited(t)) => s.edited(t),
                ("find-field", ControlValue::Edited(q)) => {
                    s.query = q;
                    s.find(true);
                }
                ("find-field", ControlValue::Submitted(_)) | ("find-next", ControlValue::Clicked) => s.step(1),
                ("find-prev", ControlValue::Clicked) => s.step(-1),
                ("find", ControlValue::Clicked) => {
                    if s.finding {
                        s.close_find();
                    } else {
                        s.open_find(None);
                    }
                }
                ("add", ControlValue::Clicked) => s.new_page(),
                ("prev", ControlValue::Clicked) => {
                    let c = s.cur;
                    if c > 0 {
                        s.go_to(c - 1);
                    }
                }
                ("next", ControlValue::Clicked) => {
                    let c = s.cur;
                    s.go_to(c + 1);
                }
                ("delete", ControlValue::Clicked) => s.confirm_delete = true,
                ("delete-cancel", ControlValue::Clicked) => s.confirm_delete = false,
                ("delete-confirm", ControlValue::Clicked) => s.delete_page(),
                ("close", ControlValue::Clicked) => {
                    s.flush();
                    self.surface.close();
                }
                _ => {}
            }
            s.repaint();
        });
    }

    fn close_requested(&self) -> bool {
        S.with(|s| s.borrow_mut().flush());
        true
    }
}

impl Drop for Window {
    fn drop(&mut self) {
        S.with(|s| {
            let mut s = s.borrow_mut();
            s.flush();
            s.surface = None;
        });
    }
}

export!(Guest);
