//! Topics: watch and send MQTT messages (docs/apps.md "Talking to a server in its own protocol"). It shows the `sockets`
//! interface: the manifest names two endpoints whose address the person gives, one for a broker at home (plain) and one for a
//! broker on the internet (the system does its TLS). The protocol, src/mqtt.rs, is the app's own and the same for both.
//!
//!   Messages   the topic it listens to, what came (newest first), and a line to send
//!   Broker     which of the two, its address (the system's card asks), a user and password

use std::cell::RefCell;
use std::collections::VecDeque;
use std::rc::Rc;

mod mqtt;

wit_bindgen::generate!({
    path: "wit", // build-app.sh links ./wit to the SDK's WIT folder
    world: "standalone",
});
stillwater_sockets::stream!(crate::stillwater::plugin); // `Stream`: a socket as std::io's Read and Write

use exports::stillwater::plugin::{app, plugin};
use stillwater::plugin::controls::{Emphasis, Segment};
use stillwater::plugin::draw::{Align, Canvas, TextStyle, Weight};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Point, Rect, Severity, Value};
use stillwater::plugin::{app_host, controls, frame, host, sockets, storage, theme};

const KEEP_ALIVE_S: u16 = 60;
const KEPT: usize = 100; // messages

struct State {
    endpoint: String, // "home" or "internet"
    user: String,
    password: String,
    filter: String,
    topic: String,
    text: String,
    status: String,
    client: Option<mqtt::Client<Stream>>,
    ready: bool,        // the broker said hello back
    retry_s: u32,       // the next try's wait; 0: the person hung up
    timer: Option<u32>, // the next ping, or the next try
    messages: VecDeque<(String, String)>,
    surface: Option<Rc<Surface>>,
}

thread_local! {
    static S: RefCell<State> = RefCell::new(State {
        endpoint: "home".into(), user: String::new(), password: String::new(), filter: "#".into(), topic: String::new(), text: String::new(),
        status: String::new(), client: None, ready: false, retry_s: 0, timer: None, messages: VecDeque::new(), surface: None,
    });
}
fn with<T>(f: impl FnOnce(&mut State) -> T) -> T {
    S.with(|s| f(&mut s.borrow_mut()))
}

fn load(key: &str, into: &mut String) {
    if let Some(t) = storage::get(key).and_then(|b| String::from_utf8(b).ok()) {
        *into = t;
    }
}

impl State {
    fn say(&mut self, s: impl Into<String>) {
        self.status = s.into();
        host::log(Severity::Info, &self.status);
    }
    fn wake_in(&mut self, seconds: u32) {
        if let Some(t) = self.timer.take() {
            host::timer_cancel(t);
        }
        if seconds > 0 {
            self.timer = Some(host::timer_start(seconds * 1000, false));
        }
    }
    fn connect(&mut self) {
        self.hang_up();
        let Some(at) = sockets::address(&self.endpoint) else {
            // None yet: the system's card asks for it, and setting-changed("endpoint:...") goes on from there.
            if let Err(e) = sockets::ask(&self.endpoint) {
                self.say(e);
            }
            return;
        };
        self.retry_s = 2;
        match Stream::connect(&self.endpoint) {
            Ok(s) => {
                let id: String = host::random_bytes(8).iter().map(|b| format!("{b:02x}")).collect();
                let mut c = mqtt::Client::new(s, &format!("topics-{id}"), &self.user, &self.password, KEEP_ALIVE_S);
                c.subscribe(&self.filter);
                self.client = Some(c);
                self.say(format!("Connecting to {at}"));
                self.pump(); // the hello waits in the socket until it is open
            }
            Err(e) => self.say(e),
        }
    }
    fn hang_up(&mut self) {
        if let Some(mut c) = self.client.take() {
            c.disconnect(); // dropping the stream closes it once this has gone out
        }
        self.ready = false;
        self.retry_s = 0;
        self.wake_in(0);
    }
    // The socket has something to say.
    fn pump(&mut self) {
        let Some(c) = &mut self.client else { return };
        match c.pump() {
            Ok(events) => {
                for e in events {
                    match e {
                        mqtt::Event::Connected => {
                            self.ready = true;
                            self.retry_s = 2;
                            self.wake_in(KEEP_ALIVE_S as u32 / 2);
                            let at = sockets::address(&self.endpoint).unwrap_or_default();
                            self.say(format!("Connected to {at}"));
                        }
                        mqtt::Event::Subscribed(true) => {}
                        mqtt::Event::Subscribed(false) => self.say(format!("The broker doesn't let you listen to {}", self.filter)),
                        mqtt::Event::Message { topic, payload } => {
                            let text = String::from_utf8_lossy(&payload[..payload.len().min(2000)]).into_owned();
                            self.messages.push_front((topic, text));
                            self.messages.truncate(KEPT);
                        }
                    }
                }
            }
            Err(why) => {
                self.client = None;
                self.ready = false;
                // Again by itself, later each time; not when there is no address any more.
                if sockets::address(&self.endpoint).is_some() && self.retry_s > 0 {
                    let wait = self.retry_s;
                    self.retry_s = (wait * 2).min(300);
                    self.wake_in(wait);
                    self.say(format!("Not connected: {why}. Again in {wait} s"));
                } else {
                    self.wake_in(0);
                    self.say(format!("Not connected: {why}"));
                }
            }
        }
    }
    fn listen_to(&mut self, filter: String) {
        if filter.is_empty() || filter == self.filter {
            return;
        }
        let old = std::mem::replace(&mut self.filter, filter);
        let _ = storage::set("filter", self.filter.as_bytes());
        if let Some(c) = &mut self.client {
            c.unsubscribe(&old);
            c.subscribe(&self.filter);
        }
        self.pump();
    }
    fn send(&mut self) {
        if self.topic.is_empty() || !self.ready {
            return;
        }
        if let Some(c) = &mut self.client {
            c.publish(&self.topic, self.text.as_bytes());
        }
        self.pump();
    }
    fn redraw(&self) {
        if let Some(s) = &self.surface {
            s.invalidate();
        }
    }
}

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        with(|s| {
            load("endpoint", &mut s.endpoint);
            load("filter", &mut s.filter);
            load("user", &mut s.user);
            load("password", &mut s.password);
        });
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(id: u32) {
        with(|s| {
            if s.timer != Some(id) {
                return;
            }
            s.timer = None;
            if s.ready {
                if let Some(c) = &mut s.client {
                    c.ping();
                }
                s.wake_in(KEEP_ALIVE_S as u32 / 2);
                s.pump();
            } else if s.client.is_none() && s.retry_s > 0 {
                let wait = s.retry_s;
                s.connect();
                s.retry_s = wait;
            }
            s.redraw();
        });
    }
    fn setting_changed(key: String, v: Value) {
        with(|s| {
            if let Some(id) = key.strip_prefix("socket:") {
                if s.client.as_ref().is_some_and(|c| c.stream().id().to_string() == id) {
                    s.pump();
                }
            } else if let Some(e) = key.strip_prefix("endpoint:") {
                if e == s.endpoint {
                    match v {
                        Value::Boolean(true) => s.connect(),
                        _ => {
                            s.hang_up();
                            s.say("No broker chosen");
                        }
                    }
                }
            }
            s.redraw();
        });
    }
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        Err(format!("no command {id}"))
    }
}

impl app::Guest for Guest {
    type Window = Window;
    fn activate(_app_id: String, _args: Vec<String>) {
        if let Err(e) = app_host::open_window("main") {
            host::log(Severity::Warn, &e);
        }
        with(|s| {
            if s.client.is_none() && sockets::address(&s.endpoint).is_some() {
                s.connect();
            }
        });
    }
}

struct Window {
    surface: Rc<Surface>,
}

impl Drop for Window {
    fn drop(&mut self) {
        with(|s| s.surface = None);
    }
}

fn style(size: f32, weight: Weight, color: u32, width: f32) -> TextStyle {
    TextStyle { size, weight, color, align: Align::Start, max_width: Some(width), max_lines: 1 }
}

impl Window {
    fn messages(&self, c: &Canvas, r: Rect, s: &State) {
        let p = theme::current_palette();
        let (x, w) = (r.x + 24.0, r.w - 48.0);
        c.text("Listen to", Point { x, y: r.y + 20.0 }, style(13.0, Weight::Medium, p.on_surface_variant, w));
        controls::text_field(c, "filter", Rect { x, y: r.y + 42.0, w, h: 44.0 }, &s.filter, "home/# (then Enter)");
        c.text(&s.status, Point { x, y: r.y + 98.0 }, style(13.0, Weight::Regular, if s.ready { p.primary } else { p.on_surface_variant }, w));
        let (mut y, bottom) = (r.y + 128.0, r.y + r.h - 76.0);
        for (topic, text) in &s.messages {
            if y + 44.0 > bottom {
                break;
            }
            c.text(topic, Point { x, y }, style(12.0, Weight::Medium, p.primary, w));
            c.text(&text.replace('\n', " "), Point { x, y: y + 17.0 }, style(14.0, Weight::Regular, p.on_surface, w));
            y += 46.0;
        }
        let (tw, y) = ((w * 0.36).max(120.0), r.y + r.h - 64.0);
        controls::text_field(c, "topic", Rect { x, y, w: tw, h: 44.0 }, &s.topic, "Topic");
        controls::text_field(c, "text", Rect { x: x + tw + 8.0, y, w: w - tw - 8.0 - 104.0, h: 44.0 }, &s.text, "Message");
        controls::button(c, "send", Rect { x: x + w - 96.0, y: y + 2.0, w: 96.0, h: 40.0 }, "Send", Some("send"), Emphasis::Filled);
    }
    fn server(&self, c: &Canvas, r: Rect, s: &State) {
        let p = theme::current_palette();
        let (x, w) = (r.x + 24.0, (r.w - 48.0).min(460.0));
        let seg = |value: &str, label: &str, icon: &str| Segment { value: value.into(), label: label.into(), icon: Some(icon.into()) };
        controls::segmented(c, "where", Rect { x, y: r.y + 24.0, w, h: 36.0 }, &[seg("home", "At home", "home"), seg("internet", "On the internet", "public")], &s.endpoint);
        let at = sockets::address(&s.endpoint);
        c.text(at.as_deref().unwrap_or("No address yet"), Point { x, y: r.y + 84.0 }, style(16.0, Weight::Medium, p.on_surface, w));
        c.text(&s.status, Point { x, y: r.y + 108.0 }, style(13.0, Weight::Regular, p.on_surface_variant, w));
        let (go, icon) = if s.client.is_some() || s.retry_s > 0 { ("Disconnect", "link_off") } else { ("Connect", "link") };
        controls::button(c, "go", Rect { x, y: r.y + 138.0, w: 150.0, h: 40.0 }, go, Some(icon), Emphasis::Filled);
        controls::button(c, "change", Rect { x: x + 158.0, y: r.y + 138.0, w: 170.0, h: 40.0 }, "Change address", Some("edit"), Emphasis::Tonal);
        c.text("If the broker asks who you are", Point { x, y: r.y + 206.0 }, style(13.0, Weight::Medium, p.on_surface_variant, w));
        controls::text_field(c, "user", Rect { x, y: r.y + 230.0, w, h: 44.0 }, &s.user, "User");
        controls::text_field(c, "password", Rect { x, y: r.y + 282.0, w, h: 44.0 }, &s.password, "Password");
    }
}

impl app::GuestWindow for Window {
    fn new(_window_id: String, host: Surface) -> Self {
        let surface = Rc::new(host);
        with(|s| s.surface = Some(surface.clone()));
        Window { surface }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        let Some(r) = frame::area(&self.surface, "content") else { return };
        with(|s| match frame::page(&self.surface).as_str() {
            "server" => self.server(c, r, s),
            _ => self.messages(c, r, s),
        });
    }
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn control(&self, id: String, v: ControlValue) {
        with(|s| match (id.as_str(), v) {
            ("filter", ControlValue::Submitted(t)) => s.listen_to(t),
            ("topic", ControlValue::Edited(t)) => s.topic = t,
            ("text", ControlValue::Edited(t)) => s.text = t,
            ("text", ControlValue::Submitted(_)) | ("send", ControlValue::Clicked) => s.send(),
            ("user", ControlValue::Edited(t)) => {
                let _ = storage::set("user", t.as_bytes());
                s.user = t;
            }
            ("password", ControlValue::Edited(t)) => {
                let _ = storage::set("password", t.as_bytes());
                s.password = t;
            }
            ("where", ControlValue::Edited(t)) if t != s.endpoint => {
                s.hang_up();
                s.status.clear();
                let _ = storage::set("endpoint", t.as_bytes());
                s.endpoint = t;
            }
            ("go", ControlValue::Clicked) if s.client.is_some() || s.retry_s > 0 => {
                s.hang_up();
                s.say("Disconnected");
            }
            ("go", ControlValue::Clicked) => s.connect(),
            ("change", ControlValue::Clicked) => {
                if let Err(e) = sockets::ask(&s.endpoint) {
                    s.say(e);
                }
            }
            _ => {}
        });
        self.surface.invalidate();
    }
    fn close_requested(&self) -> bool {
        with(|s| s.hang_up());
        true
    }
}

export!(Guest);
