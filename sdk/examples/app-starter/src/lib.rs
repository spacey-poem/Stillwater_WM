//! A small Stillwater app to start from (see docs/apps.md in the SDK). One framed window:
//!
//!   the frame       the host draws the title bar (glass), the window buttons and an opaque tool strip
//!                   on the left holding this app's three pages (icons with tooltips)
//!   Counter         a number kept in the app's storage, − and + with tooltips, Reset
//!   Sketch          dots where you click, the crosshair cursor over the pad
//!   Note            a text field and a button that sends it as a notification (permission "notify")
//!   Inbox           text files kept in the app's storage and shown in Files as a stack people can
//!                   add to (src/inbox.rs)
//!
//! The model is immediate: the host calls `paint` and the app draws everything again from its state;
//! controls report back through `control(id, value)`. After a change, call `surface.invalidate()`.

use std::cell::RefCell;
use std::rc::Rc;

mod inbox;

wit_bindgen::generate!({
    path: "wit", // build-app.sh links ./wit to the SDK's WIT folder
    world: "standalone",
});

use exports::stillwater::plugin::{app, plugin};
use stillwater::plugin::controls::{Emphasis, TipSide};
use stillwater::plugin::draw::{Align, Canvas, Paint, Radii, TextStyle, Weight};
use stillwater::plugin::frame::Cursor;
use stillwater::plugin::input_types::{ControlValue, KeyEvent, MouseButton, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Point, Rect, Severity, Value};
use stillwater::plugin::{app_host, controls, frame, host, notify, storage, theme};

// The app's state. One thread, so a thread_local RefCell is enough (like a static in C).
#[derive(Default)]
struct State {
    count: i64,
    dots: Vec<Point>,
    note: String,
    over_pad: bool,
    inbox: Vec<String>, // the inbox's file names, read again after each change
    show_inbox: bool,   // turn to the Inbox page at the next paint (files were just added)
    // The open window's surface, to redraw from outside its callbacks (`activate`). Rc: shared
    // with the Window (like a shared_ptr); the host's resource is dropped with the last one.
    surface: Option<Rc<Surface>>,
}

thread_local! {
    static S: RefCell<State> = RefCell::new(State::default());
}

pub(crate) fn log(s: &str) {
    host::log(Severity::Info, s); // stderr of stillwater-app: run it from a terminal to see it
}

fn style(size: f32, weight: Weight, color: u32, align: Align) -> TextStyle {
    TextStyle { size, weight, color, align, max_width: None, max_lines: 1 }
}

fn radii(r: f32) -> Radii {
    Radii { tl: r, tr: r, br: r, bl: r }
}

fn inside(r: Rect, p: Point) -> bool {
    p.x >= r.x && p.y >= r.y && p.x < r.x + r.w && p.y < r.y + r.h
}

fn save_count(n: i64) {
    if let Err(e) = storage::set("count", &n.to_le_bytes()) {
        log(&format!("couldn't save the count: {e}"));
    }
}

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        // The count from the last run (storage outlives the process and survives updates).
        if let Some(b) = storage::get("count") {
            if let Ok(a) = <[u8; 8]>::try_from(b.as_slice()) {
                S.with(|s| s.borrow_mut().count = i64::from_le_bytes(a));
            }
        }
        // The stack in Files outlives the process, but publish it at each start so it matches storage.
        inbox::publish();
        S.with(|s| s.borrow_mut().inbox = inbox::names());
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
    // Called at start and again when the app is opened while it runs (one process per app).
    // Files adding to the app's stack: args `--offer <stack> --files <id>...` (src/inbox.rs).
    fn activate(app_id: String, args: Vec<String>) {
        if let Err(e) = app_host::open_window("main") {
            log(&format!("open {app_id}: {e}"));
        }
        if let Some(stack) = inbox::offered(&args) {
            let ids = inbox::opened(&args);
            let n = inbox::offer(&stack, &ids);
            log(&format!("offer to {stack}: took {n} of {}", ids.len()));
            S.with(|s| {
                let mut s = s.borrow_mut();
                s.inbox = inbox::names();
                s.show_inbox = true;
                if let Some(w) = &s.surface {
                    w.invalidate(); // a running instance; on a first start the window paints anyway
                }
            });
        }
    }
}

struct Window {
    surface: Rc<Surface>,
}

impl Drop for Window {
    fn drop(&mut self) {
        S.with(|s| s.borrow_mut().surface = None);
    }
}

impl Window {
    // The sketch pad's box inside the content area.
    fn pad(&self) -> Option<Rect> {
        let r = frame::area(&self.surface, "content")?;
        Some(Rect { x: r.x + 24.0, y: r.y + 64.0, w: r.w - 48.0, h: r.h - 88.0 })
    }

    fn counter(&self, c: &Canvas, r: Rect) {
        let p = theme::current_palette();
        let n = S.with(|s| s.borrow().count);
        let (cx, cy) = (r.x + r.w / 2.0, r.y + r.h / 2.0);
        let mut big = style(64.0, Weight::Bold, p.on_surface, Align::Center);
        big.max_width = Some(r.w);
        c.text(&n.to_string(), Point { x: r.x, y: cy - 80.0 }, big);
        let minus = Rect { x: cx - 64.0, y: cy + 10.0, w: 48.0, h: 48.0 };
        let plus = Rect { x: cx + 16.0, y: cy + 10.0, w: 48.0, h: 48.0 };
        controls::icon_button(c, "minus", minus, "remove");
        controls::tip(c, "minus", "Less\nTakes one off the count.", TipSide::Below);
        controls::icon_button(c, "plus", plus, "add");
        controls::tip(c, "plus", "More\nAdds one to the count. It is kept for the next start.", TipSide::Below);
        controls::button(c, "reset", Rect { x: cx - 60.0, y: cy + 76.0, w: 120.0, h: 40.0 }, "Reset", None, Emphasis::Tonal);
    }

    fn sketch(&self, c: &Canvas, r: Rect) {
        let p = theme::current_palette();
        let mut st = style(14.0, Weight::Regular, p.on_surface_variant, Align::Start);
        st.max_width = Some(r.w - 48.0);
        c.text("Click in the pad to put a dot. Right click clears it.", Point { x: r.x + 24.0, y: r.y + 24.0 }, st);
        let Some(pad) = self.pad() else { return };
        c.rect(pad, radii(12.0), Paint { color: p.surface_variant, stroke_width: 0.0 });
        c.rect(pad, radii(12.0), Paint { color: p.outline, stroke_width: 1.0 });
        S.with(|s| {
            for d in &s.borrow().dots {
                c.rect(Rect { x: d.x - 6.0, y: d.y - 6.0, w: 12.0, h: 12.0 }, radii(6.0), Paint { color: p.primary, stroke_width: 0.0 });
            }
        });
    }

    fn inbox(&self, c: &Canvas, r: Rect) {
        let p = theme::current_palette();
        let mut st = style(14.0, Weight::Regular, p.on_surface_variant, Align::Start);
        st.max_width = Some(r.w - 48.0);
        st.max_lines = 3;
        if !inbox::available() {
            let msg = "Install the Starter to give it storage (stillwater-app --install Starter.swapp); its inbox lives there.";
            c.text(msg, Point { x: r.x + 24.0, y: r.y + 24.0 }, st);
            return;
        }
        let msg = "Text files kept in the app's storage, shown in Files as the stack \"Starter inbox\". Drop or paste text files on it there to add them.";
        c.text(msg, Point { x: r.x + 24.0, y: r.y + 24.0 }, st);
        let names = S.with(|s| s.borrow().inbox.clone());
        let mut row = style(14.0, Weight::Medium, p.on_surface, Align::Start);
        row.max_width = Some(r.w - 48.0);
        let mut y = r.y + 92.0;
        if names.is_empty() {
            c.text("Empty", Point { x: r.x + 24.0, y }, row);
        }
        for n in names.iter().take(((r.h - 160.0) / 28.0).max(0.0) as usize) {
            c.text(n, Point { x: r.x + 24.0, y }, row);
            y += 28.0;
        }
        controls::button(c, "clear", Rect { x: r.x + 24.0, y: r.y + r.h - 64.0, w: 120.0, h: 40.0 }, "Clear", Some("delete_sweep"), Emphasis::Tonal);
        controls::tip(c, "clear", "Clear\nRemoves the inbox's files; the stack in Files empties too.", TipSide::Above);
    }

    fn note(&self, c: &Canvas, r: Rect) {
        let p = theme::current_palette();
        let text = S.with(|s| s.borrow().note.clone());
        let mut st = style(14.0, Weight::Medium, p.on_surface, Align::Start);
        st.max_width = Some(r.w - 48.0);
        c.text("A note to send to yourself", Point { x: r.x + 24.0, y: r.y + 24.0 }, st);
        let w = (r.w - 48.0).min(480.0);
        controls::text_field(c, "note", Rect { x: r.x + 24.0, y: r.y + 56.0, w, h: 44.0 }, &text, "Write something");
        controls::button(c, "send", Rect { x: r.x + 24.0, y: r.y + 116.0, w: 160.0, h: 40.0 }, "Notify me", Some("notifications"), Emphasis::Filled);
    }
}

impl app::GuestWindow for Window {
    fn new(_window_id: String, host: Surface) -> Self {
        let surface = Rc::new(host);
        S.with(|s| s.borrow_mut().surface = Some(surface.clone()));
        Window { surface }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        // Draw only inside the areas the frame gives; ask for them in every paint (they follow the size).
        if S.with(|s| std::mem::take(&mut s.borrow_mut().show_inbox)) {
            frame::set_page(&self.surface, "inbox");
        }
        let Some(r) = frame::area(&self.surface, "content") else { return };
        match frame::page(&self.surface).as_str() {
            "sketch" => self.sketch(c, r),
            "note" => self.note(c, r),
            "inbox" => self.inbox(c, r),
            _ => self.counter(c, r),
        }
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        let on_sketch = frame::page(&self.surface) == "sketch";
        let pad = self.pad().filter(|_| on_sketch);
        let over = |p: Point| pad.is_some_and(|r| inside(r, p));
        match e {
            PointerEvent::Enter(p) | PointerEvent::Motion(p) => {
                // The cursor stays until changed: set it as the pointer crosses the pad's edge.
                let now = over(p);
                if S.with(|s| std::mem::replace(&mut s.borrow_mut().over_pad, now)) != now {
                    frame::set_cursor(&self.surface, if now { Cursor::Crosshair } else { Cursor::Default });
                }
                false
            }
            PointerEvent::Press((p, MouseButton::Left)) if over(p) => {
                S.with(|s| s.borrow_mut().dots.push(p));
                self.surface.invalidate();
                true
            }
            PointerEvent::Press((p, MouseButton::Right)) if over(p) => {
                S.with(|s| s.borrow_mut().dots.clear());
                self.surface.invalidate();
                true
            }
            _ => false,
        }
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn control(&self, id: String, v: ControlValue) {
        match (id.as_str(), v) {
            ("plus", ControlValue::Clicked) | ("minus", ControlValue::Clicked) | ("reset", ControlValue::Clicked) => {
                let n = S.with(|s| {
                    let mut s = s.borrow_mut();
                    s.count = match id.as_str() { "plus" => s.count + 1, "minus" => s.count - 1, _ => 0 };
                    s.count
                });
                save_count(n);
            }
            ("clear", ControlValue::Clicked) => {
                inbox::clear();
                S.with(|s| s.borrow_mut().inbox = inbox::names());
            }
            ("note", ControlValue::Edited(t)) => S.with(|s| s.borrow_mut().note = t),
            ("send", ControlValue::Clicked) | ("note", ControlValue::Submitted(_)) => {
                let t = S.with(|s| s.borrow().note.clone());
                notify::send("Starter", if t.is_empty() { "(an empty note)" } else { &t }, Some("sticky_note_2"));
            }
            ("frame.page", ControlValue::Edited(page)) => {
                log(&format!("page {page}"));
                frame::set_cursor(&self.surface, Cursor::Default);
                S.with(|s| s.borrow_mut().over_pad = false);
            }
            _ => {}
        }
        self.surface.invalidate();
    }
    fn close_requested(&self) -> bool {
        true // false keeps the window open (to ask about unsaved work first)
    }
}

export!(Guest);
