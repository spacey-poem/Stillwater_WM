//! The panels under the strip: the control centre and its pages, the calendar, what plays, the notifications.
//! Each is as high as what is in it (`fit-popout`).

use std::cell::RefCell;
use std::collections::HashSet;

use stillwater_egui::egui::{self, pos2, vec2, Align2, Color32, FontId, Pos2, Rect, Sense, Stroke};
use stillwater_egui::{color, Picture};

use crate::egui_picture;
use crate::kit::{boxed, chevron, disc, line, list, lit, plain, row, slider, toggle, wheel, Pen};
use crate::stillwater::plugin::{host, system};
use crate::sys::{act, date_of, day_number, is_on, level, parse_day, part, seconds, set, shown, span, spot, switch, timed, today, weekday, Item, Part, DAYS, MONTHS};

thread_local! {
    // The cover shown now and whether there is one; the notifications' pictures asked for.
    static COVER: RefCell<(String, bool)> = const { RefCell::new((String::new(), false)) };
    static NOTES: RefCell<HashSet<String>> = RefCell::new(HashSet::new());
}

/// The popout is gone: its pictures too.
pub fn forget() {
    COVER.with(|c| *c.borrow_mut() = (String::new(), false));
    egui_picture("cover shown", None);
    NOTES.with(|s| s.borrow_mut().drain().for_each(|p| egui_picture(&p, None)));
}
pub fn covered() -> bool {
    COVER.with(|c| c.borrow().1)
}

const FOOT: f32 = 40.0; // a page's last line and the hairline over it

// ---- the control centre -------------------------------------------------------------------------

pub const PAGES: [&str; 5] = ["overview", "audio", "wifi", "bluetooth", "battery"];

pub fn control(ui: &mut egui::Ui, pen: &Pen, page: &mut String) {
    match page.as_str() {
        "audio" => audio(ui, pen, page),
        "wifi" => wifi(ui, pen, page),
        "bluetooth" => bluetooth(ui, pen, page),
        "battery" => battery(ui, pen, page),
        _ => overview(ui, pen, page),
    }
}

/// A page's title, the way back beside it, a switch at its end.
fn head(ui: &mut egui::Ui, pen: &Pen, page: &mut String, title: &str, on: Option<bool>) {
    let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 30.0), Sense::hover());
    let b = boxed(r.min.x, r.min.y, 24.0, 28.0);
    let back = ui.interact(b, ui.scope_id().with("back"), Sense::click());
    spot(ui, "back", b);
    ui.painter().rect_filled(b, 7.0, pen.shade(0.12 * lit(ui, &back)));
    chevron(ui.painter(), b.center(), -1.0, pen.ink());
    pen.say(ui.painter(), title, pos2(r.min.x + 30.0, r.min.y + 14.0), 14.5, r.width() - 80.0, pen.ink(), Align2::LEFT_CENTER, true);
    if let Some(on) = on {
        if toggle(ui, pen, page, pos2(r.max.x - 2.0, r.min.y + 14.0), on) {
            switch(page, !on);
        }
    }
    if back.clicked() {
        *page = "overview".into();
        pen.more.set(true);
    }
}
fn foot(ui: &mut egui::Ui, pen: &Pen, page: &str, text: &str) {
    pen.hairline(ui);
    if plain(ui, pen, "settings", text) {
        act("settings", page, 0.0);
    }
}
fn note(ui: &mut egui::Ui, pen: &Pen, s: &str) {
    let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 24.0), Sense::hover());
    pen.text(ui.painter(), s, r.min.x + 6.0, r.center().y, 12.5, r.width() - 12.0, pen.dim());
}

fn overview(ui: &mut egui::Ui, pen: &Pen, page: &mut String) {
    const GAP: f32 = 10.0;
    let (net, bt, ts, notes) = (part("network"), part("bluetooth"), part("tailscale"), part("notifications"));
    let mut links: Vec<(&str, &str, &str, String, bool, bool)> = Vec::new();
    if let Some(n) = net.iter().find(|i| i.id == "wifi") {
        let on = is_on("wifi", n.on("on"));
        let sub = if !on { "Off" } else if n.on("connecting") { "Connecting..." } else if n.on("connected") { n.get("name") } else { "Not connected" };
        links.push(("wifi", if on { "wifi" } else { "wifi_off" }, "Wi-Fi", sub.into(), on, true));
    }
    if let Some(b) = bt.first() {
        let on = is_on("bluetooth", b.on("on"));
        let n = b.num("connected");
        links.push(("bluetooth", "bluetooth", "Bluetooth", if !on { "Off".into() } else if n > 0.0 { format!("{n:.0} connected") } else { "On".into() }, on, true));
    }
    if let Some(t) = ts.first() {
        let on = is_on("tailscale", t.on("on"));
        links.push(("tailscale", "vpn_key", "Tailscale", if t.get("state") == "NeedsLogin" { "Sign in needed".into() } else if on { format!("{:.0} online", t.num("online")) } else { "Off".into() }, on, false));
    }
    let quiet = is_on("do-not-disturb", notes.iter().any(|n| n.id == "settings" && n.on("do-not-disturb")));
    links.push(("do-not-disturb", if quiet { "do_not_disturb_on" } else { "notifications" }, "Do not disturb", if quiet { "On".into() } else { "Off".into() }, quiet, false));

    // The links on the left, what plays on the right.
    let w = ui.available_width();
    let high = (links.len() as f32 * 42.0 + 12.0).max(138.0);
    let (r, _) = ui.allocate_exact_size(vec2(w, high), Sense::hover());
    let half = (w - GAP) / 2.0;
    let left = boxed(r.min.x, r.min.y, half, high);
    pen.group(ui.painter(), left);
    for (i, (key, glyph, name, sub, on, goes)) in links.iter().enumerate() {
        let y = left.min.y + 6.0 + 42.0 * (i as f32 + 0.5);
        let mut over = disc(ui, pen, key, glyph, pos2(left.min.x + 23.0, y), 14.0, *on);
        let words = Rect::from_min_max(pos2(left.min.x + 40.0, y - 19.0), pos2(left.max.x - 4.0, y + 19.0));
        let more = ui.interact(words, ui.scope_id().with(("words", key)), Sense::click());
        ui.painter().rect_filled(words, 8.0, pen.shade(0.07 * lit(ui, &more)));
        pen.text(ui.painter(), name, words.min.x + 5.0, y - 7.5, 13.0, words.width() - 8.0, pen.ink());
        pen.text(ui.painter(), sub, words.min.x + 5.0, y + 8.5, 11.0, words.width() - 8.0, pen.dim());
        if *goes {
            spot(ui, &format!("page/{key}"), words);
            if more.clicked() {
                *page = (*key).to_owned();
                pen.more.set(true);
            }
        } else {
            over |= more;
        }
        if over.clicked() {
            switch(key, !on);
        }
    }
    let right = boxed(left.max.x + GAP, r.min.y, half, high);
    pen.group(ui.painter(), right);
    playing_tile(ui, pen, right);
    ui.add_space(GAP);

    // The levels.
    let (light, sound) = (part("brightness"), part("sound"));
    for (id, key, glyph, name) in [("screen", "brightness", "brightness_high", "Display"), ("keyboard", "keyboard-light", "keyboard", "Keyboard light")] {
        if let Some(l) = light.iter().find(|i| i.id == id) {
            if let Some(v) = tile(ui, pen, name, false, |ui| slider(ui, pen, key, glyph, shown(key, l.num("percent")), false)).0 {
                level(key, key, "", v);
            }
            ui.add_space(GAP);
        }
    }
    if let Some(s) = sound.iter().find(|i| i.id == "output") {
        let off = is_on("mute", s.on("muted"));
        let (to, more) = tile(ui, pen, "Sound", true, |ui| slider(ui, pen, "volume", if off { "volume_off" } else { "volume_up" }, shown("volume", s.num("volume")), off));
        if let Some(v) = to {
            level("volume", "volume", "", v);
        }
        if more {
            *page = "audio".into();
            pen.more.set(true);
        }
        ui.add_space(GAP);
    }
    modes(ui, pen);

    let (r, _) = ui.allocate_exact_size(vec2(w, 32.0), Sense::hover());
    for (i, (key, glyph, name)) in [("power", "power_settings_new", "Power"), ("settings", "settings", "Settings")].into_iter().enumerate() {
        let b = boxed(r.min.x + (half + GAP) * i as f32, r.min.y, half, r.height());
        let over = ui.interact(b, ui.scope_id().with(key), Sense::click());
        spot(ui, key, b);
        pen.group(ui.painter(), b);
        ui.painter().rect_filled(b, 14.0, pen.shade(0.08 * lit(ui, &over)));
        let wide = pen.width(ui, name, 13.0) + 22.0;
        pen.glyph(ui.painter(), glyph, pos2(b.center().x - wide / 2.0 + 8.0, b.center().y), 16.0, pen.ink());
        pen.text(ui.painter(), name, b.center().x - wide / 2.0 + 22.0, b.center().y, 13.0, half, pen.ink());
        if over.clicked() {
            if i == 0 { act("power-menu", "", 0.0) } else { act("settings", "display", 0.0) }
        }
    }
}

/// A group with a name over a slider; true when its name (the way to its page) was clicked.
fn tile<R>(ui: &mut egui::Ui, pen: &Pen, name: &str, goes: bool, inside: impl FnOnce(&mut egui::Ui) -> R) -> (R, bool) {
    let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 62.0), Sense::hover());
    pen.group(ui.painter(), r);
    let top = Rect::from_min_size(r.min, vec2(r.width(), 26.0));
    let over = ui.interact(top, ui.scope_id().with(("tile", name)), if goes { Sense::click() } else { Sense::hover() });
    pen.say(ui.painter(), name, pos2(r.min.x + 12.0, r.min.y + 15.0), 12.5, r.width() - 40.0, pen.ink(), Align2::LEFT_CENTER, true);
    if goes {
        spot(ui, &format!("page/{name}"), top);
        chevron(ui.painter(), pos2(r.max.x - 16.0, r.min.y + 15.0), 1.0, if over.hovered() { pen.ink() } else { pen.dim() });
    }
    let mut child = ui.new_child(egui::UiBuilder::new().max_rect(Rect::from_min_max(pos2(r.min.x + 10.0, r.min.y + 28.0), pos2(r.max.x - 10.0, r.max.y))).id_salt(name));
    (inside(&mut child), over.clicked())
}

fn modes(ui: &mut egui::Ui, pen: &Pen) {
    const ALL: [(&str, &str, &str); 3] = [("power-saver", "energy_savings_leaf", "Saver"), ("balanced", "balance", "Balanced"), ("performance", "speed", "Fast")];
    let b = part("battery");
    let Some(b) = b.first().filter(|b| !b.get("mode").is_empty()) else { return };
    let real = ALL.iter().position(|m| m.0 == b.get("mode")).unwrap_or(1);
    let now = shown("power-mode", real as f32).round() as usize;
    let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 34.0), Sense::hover());
    pen.group(ui.painter(), r);
    let each = (r.width() - 6.0) / 3.0;
    let x = ui.ctx().animate_value_with_time(ui.scope_id().with("mode"), now as f32, 0.18);
    ui.painter().rect_filled(boxed(r.min.x + 3.0 + each * x, r.min.y + 3.0, each, 28.0), 11.0, pen.main(1.0));
    for (i, (mode, glyph, name)) in ALL.iter().enumerate() {
        let c = boxed(r.min.x + 3.0 + each * i as f32, r.min.y + 3.0, each, 28.0);
        let over = ui.interact(c, ui.scope_id().with(mode), Sense::click());
        spot(ui, &format!("mode/{mode}"), c);
        let ink = if (x - i as f32).abs() < 0.5 { pen.on_main() } else { pen.ink() };
        let wide = pen.width(ui, name, 12.5) + 20.0;
        pen.glyph(ui.painter(), glyph, pos2(c.center().x - wide / 2.0 + 7.0, c.center().y), 15.0, ink);
        pen.text(ui.painter(), name, c.center().x - wide / 2.0 + 20.0, c.center().y, 12.5, each, ink);
        if over.clicked() && i != now {
            set("power-mode", i as f32);
            act("power-mode", mode, 0.0);
        }
    }
    ui.add_space(10.0);
}

fn audio(ui: &mut egui::Ui, pen: &Pen, page: &mut String) {
    let sound = part("sound");
    head(ui, pen, page, "Sound", None);
    list(ui, "audio", FOOT, |ui| {
        for (id, key, mute, name, on, off) in [("output", "volume", "mute", "Output", "volume_up", "volume_off"), ("input", "mic-volume", "mic-mute", "Microphone", "mic", "mic_off")] {
            let Some(s) = sound.iter().find(|i| i.id == id) else { continue };
            let muted = is_on(mute, s.on("muted"));
            let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 30.0), Sense::hover());
            pen.say(ui.painter(), name, pos2(r.min.x + 6.0, r.center().y), 12.0, 120.0, pen.dim(), Align2::LEFT_CENTER, true);
            if toggle(ui, pen, mute, pos2(r.max.x - 2.0, r.center().y), !muted) {
                switch(mute, !muted);
            }
            if let Some(v) = slider(ui, pen, key, if muted { off } else { on }, shown(key, s.num("volume")), muted) {
                level(key, key, "", v);
            }
            ui.add_space(4.0);
            let all = part(if id == "output" { "outputs" } else { "inputs" });
            for d in all.iter().filter(|_| all.len() > 1) {
                let glyph = match d.get("kind") { "headphones" => "headphones", "hdmi" => "tv", "laptop" => "laptop_windows", "mic" => "mic", _ => "speaker" };
                if row(ui, pen, &format!("{id}/{}", d.get("name")), glyph, d.get("name"), "", d.on("default")).clicked() && !d.on("default") {
                    act(id, &d.id, 0.0);
                }
            }
        }
        let streams = part("streams");
        if !streams.is_empty() {
            pen.heading(ui, "Apps");
        }
        for s in streams.iter() {
            let off = s.on("muted");
            if row(ui, pen, &format!("stream/{}", s.get("app")), if off { "volume_off" } else { "graphic_eq" }, s.get("app"), s.get("title"), false).clicked() {
                act("stream-mute", &s.id, f32::from(u8::from(!off)));
            }
            let key = format!("stream {}", s.id);
            if let Some(v) = slider(ui, pen, &key, "volume_up", shown(&key, s.num("volume")), off) {
                level(&key, "stream-volume", &s.id, v);
            }
        }
    });
    foot(ui, pen, "sound", "Sound settings...");
}

fn wifi(ui: &mut egui::Ui, pen: &Pen, page: &mut String) {
    let net = part("network");
    let Some(n) = net.iter().find(|i| i.id == "wifi") else {
        head(ui, pen, page, "Wi-Fi", None);
        note(ui, pen, "No Wi-Fi here");
        return foot(ui, pen, "wifi", "Network settings...");
    };
    let on = is_on("wifi", n.on("on"));
    head(ui, pen, page, "Wi-Fi", Some(on));
    if !n.get("failed").is_empty() {
        note(ui, pen, &format!("{}: {}", n.get("failed"), n.get("reason")));
    }
    if on {
        list(ui, "wifi", FOOT, |ui| {
            for w in part("networks").iter() {
                let g = match w.num("strength") as i32 { 67.. => "wifi", 34..=66 => "wifi_2_bar", _ => "wifi_1_bar" };
                let sub = if w.on("active") {
                    match n.get("internet") { "none" | "limited" => "No internet", "sign-in" => "Sign-in needed", _ => "Connected" }
                } else if w.on("known") || !w.on("secure") { "" } else { "Needs its password: opens Settings" };
                if row(ui, pen, &format!("network/{}", w.get("name")), g, w.get("name"), sub, w.on("active")).clicked() {
                    if w.on("active") { act("wifi-disconnect", "", 0.0) } else { act("wifi-connect", &w.id, 0.0) }
                }
            }
        });
    }
    foot(ui, pen, "wifi", "Network settings...");
}

fn bluetooth(ui: &mut egui::Ui, pen: &Pen, page: &mut String) {
    let bt = part("bluetooth");
    let Some(b) = bt.first() else {
        head(ui, pen, page, "Bluetooth", None);
        note(ui, pen, "No Bluetooth here");
        return foot(ui, pen, "bluetooth", "Bluetooth settings...");
    };
    let on = is_on("bluetooth", b.on("on"));
    head(ui, pen, page, "Bluetooth", Some(on));
    if on {
        list(ui, "bluetooth", FOOT, |ui| {
            for d in part("devices").iter() {
                let c = d.on("connected");
                let glyph = match d.get("icon") {
                    i if i.starts_with("audio") => "headphones",
                    "input-mouse" => "mouse",
                    "input-keyboard" => "keyboard",
                    "input-gaming" => "sports_esports",
                    "phone" => "smartphone",
                    _ => "bluetooth",
                };
                let sub = match d.get("state") {
                    _ if !d.get("error").is_empty() => d.get("error").to_owned(),
                    "connecting" => "Connecting...".to_owned(),
                    "disconnecting" => "Disconnecting...".to_owned(),
                    _ if c && !d.get("battery").is_empty() => format!("{}%", d.get("battery")),
                    _ => String::new(),
                };
                if row(ui, pen, &format!("device/{}", d.get("name")), glyph, d.get("name"), &sub, c).clicked() {
                    act(if c { "device-disconnect" } else { "device-connect" }, &d.id, 0.0);
                }
            }
        });
    }
    foot(ui, pen, "bluetooth", "Bluetooth settings...");
}

fn battery(ui: &mut egui::Ui, pen: &Pen, page: &mut String) {
    let all = part("battery");
    head(ui, pen, page, "Battery", None);
    if let Some(b) = all.first().filter(|b| b.on("present")) {
        let pct = b.num("percent");
        let left = |s: f32| span((s as i64).max(60));
        let say = if b.on("held") {
            "Held here to spare the battery".to_owned()
        } else if b.on("full") {
            "Full".to_owned()
        } else if b.on("charging") {
            if b.num("to-full") > 0.0 { format!("Full in {}", left(b.num("to-full"))) } else { "Charging".to_owned() }
        } else if b.on("plugged") {
            "Plugged in".to_owned()
        } else if b.num("to-empty") > 0.0 {
            format!("{} left", left(b.num("to-empty")))
        } else {
            "On battery".to_owned()
        };
        let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 74.0), Sense::hover());
        pen.group(ui.painter(), r);
        let p = ui.painter();
        pen.say(p, &format!("{pct:.0}%"), pos2(r.min.x + 12.0, r.min.y + 22.0), 22.0, 100.0, pen.ink(), Align2::LEFT_CENTER, true);
        pen.say(p, &say, pos2(r.max.x - 12.0, r.min.y + 16.0), 12.5, r.width() - 100.0, pen.ink(), Align2::RIGHT_CENTER, false);
        if b.num("watts") > 0.05 {
            pen.say(p, &format!("{:.1} W", b.num("watts")), pos2(r.max.x - 12.0, r.min.y + 32.0), 11.5, 100.0, pen.dim(), Align2::RIGHT_CENTER, false);
        }
        let bar = boxed(r.min.x + 12.0, r.max.y - 24.0, r.width() - 24.0, 10.0);
        p.rect_filled(bar, 5.0, pen.shade(0.14));
        let ink = if pct <= 15.0 && !b.on("plugged") { color(pen.p.error) } else { pen.main(1.0) };
        p.rect_filled(boxed(bar.min.x, bar.min.y, (bar.width() * pct / 100.0).max(10.0), 10.0), 5.0, ink);
        ui.add_space(10.0);
    } else {
        note(ui, pen, "No battery here");
    }
    modes(ui, pen);
    foot(ui, pen, "battery", "Battery settings...");
}

// ---- what plays ---------------------------------------------------------------------------------

fn player(all: &Part, chosen: &str) -> Option<usize> {
    all.iter().position(|p| p.id == chosen).or_else(|| all.iter().position(|p| p.on("active"))).or(if all.is_empty() { None } else { Some(0) })
}
fn cover(on: &egui::Painter, pen: &Pen, p: &Item, at: Rect, round: f32) {
    COVER.with(|c| {
        let mut c = c.borrow_mut();
        let key = format!("{} {}", p.id, p.get("cover"));
        if c.0 != key {
            let image = if p.get("cover").is_empty() { None } else { system::cover(&p.id) };
            *c = (key, image.is_some());
            egui_picture("cover shown", image);
        }
        if c.1 {
            on.add(Picture::new("cover shown").round(round).at(at));
        } else {
            on.rect_filled(at, round, pen.shade(0.12));
            pen.glyph(on, "music_note", at.center(), at.width() * 0.5, pen.dim());
        }
    });
}
/// Previous, play or pause, next, round `c`.
fn transport(ui: &egui::Ui, pen: &Pen, p: &Item, c: Pos2, apart: f32, size: f32) {
    let key = format!("play {}", p.id);
    let playing = is_on(&key, p.on("playing"));
    for (what, glyph, x, can, k) in [("previous", "skip_previous", -apart, p.on("can-previous"), 1.0), ("play-pause", if playing { "pause" } else { "play_arrow" }, 0.0, p.on("can-toggle"), 1.3), ("next", "skip_next", apart, p.on("can-next"), 1.0)] {
        let at = pos2(c.x + x, c.y);
        let b = Rect::from_center_size(at, vec2(size * 1.5 * k, size * 1.5 * k));
        let over = ui.interact(b, ui.scope_id().with(what), if can { Sense::click() } else { Sense::hover() });
        spot(ui, what, b);
        if can {
            ui.painter().circle_filled(at, b.width() / 2.0, pen.shade(0.10 * lit(ui, &over)));
        }
        pen.glyph(ui.painter(), glyph, at, size * k, if can { pen.ink() } else { pen.shade(0.3) });
        if over.clicked() {
            if x == 0.0 {
                set(&key, f32::from(u8::from(!playing)));
            }
            act(what, &p.id, 0.0);
        }
    }
}

fn playing_tile(ui: &egui::Ui, pen: &Pen, r: Rect) {
    let all = part("players");
    let on = ui.painter();
    let Some(p) = player(&all, "").map(|i| &all[i]) else {
        pen.glyph(on, "music_note", r.center() - vec2(0.0, 12.0), 26.0, pen.shade(0.35));
        return pen.say(on, "Not playing", r.center() + vec2(0.0, 16.0), 12.5, r.width() - 16.0, pen.dim(), Align2::CENTER_CENTER, false);
    };
    let side = 44.0;
    let top = r.center().y - 58.0;
    let art = boxed(r.min.x + 12.0, top, side, side);
    cover(on, pen, p, art, 8.0);
    let w = r.width() - 24.0;
    pen.say(on, p.get("title"), pos2(r.min.x + 12.0, top + side + 14.0), 13.0, w, pen.ink(), Align2::LEFT_CENTER, true);
    pen.text(on, if p.get("artist").is_empty() { p.get("app") } else { p.get("artist") }, r.min.x + 12.0, top + side + 30.0, 11.5, w, pen.dim());
    transport(ui, pen, p, pos2(r.center().x, top + side + 56.0), 38.0, 19.0);
}

#[derive(Default)]
pub struct Media {
    chosen: String,
    seeking: Option<f32>,
}

fn clock(s: f32) -> String {
    let s = s.max(0.0) as i32;
    if s >= 3600 { format!("{}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60) } else { format!("{}:{:02}", s / 60, s % 60) }
}

impl Media {
    pub fn show(&mut self, ui: &mut egui::Ui, pen: &Pen) {
        let (all, read) = timed("players");
        let w = ui.available_width();
        let Some(p) = player(&all, &self.chosen).map(|i| &all[i]) else { return note(ui, pen, "Nothing is playing") };
        let (r, _) = ui.allocate_exact_size(vec2(w, 76.0), Sense::hover());
        let art = boxed(r.min.x, r.min.y, 72.0, 72.0);
        cover(ui.painter(), pen, p, art, 10.0);
        let show = ui.interact(art, ui.scope_id().with("art"), Sense::click());
        spot(ui, "cover", art);
        if show.clicked() {
            act("show-player", &p.id, 0.0);
        }
        let (x, room) = (art.max.x + 14.0, w - 88.0);
        pen.text(ui.painter(), p.get("app"), x, r.min.y + 13.0, 11.5, room, pen.dim());
        pen.say(ui.painter(), if p.get("title").is_empty() { "Unknown title" } else { p.get("title") }, pos2(x, r.min.y + 33.0), 15.5, room, pen.ink(), Align2::LEFT_CENTER, true);
        pen.text(ui.painter(), p.get("artist"), x, r.min.y + 54.0, 13.0, room, pen.dim());

        let len = p.num("length");
        let key = format!("seek {}", p.id);
        let mut pos = p.num("position");
        if p.on("playing") {
            pos += (seconds() - read) as f32 * p.num("rate");
        }
        pos = shown(&key, pos).clamp(0.0, len.max(0.0));
        if len > 0.0 {
            let (r, over) = ui.allocate_exact_size(vec2(w, 34.0), if p.on("can-seek") { Sense::click_and_drag() } else { Sense::hover() });
            spot(ui, "seek", r);
            if let Some(at) = over.interact_pointer_pos().filter(|_| over.dragged() || over.drag_stopped() || over.clicked()) {
                self.seeking = Some(((at.x - r.min.x) / r.width()).clamp(0.0, 1.0) * len);
            }
            if let Some(to) = self.seeking {
                pos = to;
                if over.drag_stopped() || over.clicked() {
                    level(&key, "seek", &p.id, to);
                    self.seeking = None;
                }
            }
            let k = ui.ctx().animate_bool_with_time(over.id.with("k"), over.hovered() || over.dragged(), 0.12);
            let thick = 5.0 + 3.0 * k;
            let bar = Rect::from_center_size(pos2(r.center().x, r.min.y + 11.0), vec2(w, thick));
            ui.painter().rect_filled(bar, thick / 2.0, pen.shade(0.14));
            ui.painter().rect_filled(boxed(bar.min.x, bar.min.y, (w * pos / len).clamp(thick, w), thick), thick / 2.0, pen.main(1.0));
            pen.text(ui.painter(), &clock(pos), r.min.x, r.max.y - 7.0, 11.0, 80.0, pen.dim());
            pen.say(ui.painter(), &format!("-{}", clock(len - pos)), pos2(r.max.x, r.max.y - 7.0), 11.0, 80.0, pen.dim(), Align2::RIGHT_CENTER, false);
        }
        let (r, _) = ui.allocate_exact_size(vec2(w, 48.0), Sense::hover());
        transport(ui, pen, p, r.center(), 60.0, 24.0);
        if ui.input(|i| i.key_pressed(egui::Key::Space)) && p.on("can-toggle") {
            act("play-pause", &p.id, 0.0);
        }
        let next = part("up-next");
        if let Some(n) = next.iter().find(|n| n.get("player") == p.id) {
            pen.hairline(ui);
            if row(ui, pen, "up-next", "queue_music", n.get("title"), &if n.get("artist").is_empty() { "Up next".to_owned() } else { format!("Up next, by {}", n.get("artist")) }, false).clicked() {
                act("play-item", &n.id, 0.0);
            }
        }
        if all.len() > 1 {
            pen.hairline(ui);
            for q in all.iter().filter(|q| q.id != p.id).take(4) {
                if row(ui, pen, &format!("player/{}", q.get("app")), if q.on("playing") { "graphic_eq" } else { "music_note" }, q.get("title"), q.get("app"), false).clicked() {
                    self.chosen = q.id.clone();
                    pen.more.set(true);
                }
            }
        }
        // The time beside the line.
        if p.on("playing") {
            ui.ctx().request_repaint_after(std::time::Duration::from_millis(500));
        }
    }
}

// ---- the calendar -------------------------------------------------------------------------------

pub struct Month {
    y: i64,
    m: i64,
    day: i64,
}
impl Default for Month {
    fn default() -> Self {
        let day = today();
        let (y, m, _) = date_of(day);
        Month { y, m, day }
    }
}
impl Month {
    pub fn state(&self) -> String {
        let (y, m, d) = date_of(self.day);
        format!("calendar {}-{:02} day {y}-{m:02}-{d:02} events {} timers {}", self.y, self.m, part("events").len(), part("timers").len())
    }
    fn by(&mut self, n: i64) {
        let k = self.y * 12 + self.m - 1 + n;
        (self.y, self.m) = (k.div_euclid(12), k.rem_euclid(12) + 1);
    }
    fn pick(&mut self, day: i64) {
        self.day = day;
        (self.y, self.m, _) = date_of(day);
    }

    pub fn show(&mut self, ui: &mut egui::Ui, pen: &Pen) {
        let now = today();
        let w = ui.available_width();
        for (key, by) in [(egui::Key::ArrowLeft, -1), (egui::Key::ArrowRight, 1), (egui::Key::ArrowUp, -7), (egui::Key::ArrowDown, 7)] {
            if ui.input(|i| i.key_pressed(key)) {
                self.pick(self.day + by);
            }
        }
        let (r, _) = ui.allocate_exact_size(vec2(w, 32.0), Sense::hover());
        pen.say(ui.painter(), &format!("{} {}", MONTHS[self.m as usize - 1], self.y), pos2(r.min.x + 6.0, r.min.y + 14.0), 15.5, w - 100.0, pen.ink(), Align2::LEFT_CENTER, true);
        for (what, d, x) in [("next", 1, 14.0), ("today", 0, 40.0), ("previous", -1, 66.0)] {
            let c = pos2(r.max.x - x, r.min.y + 14.0);
            let b = Rect::from_center_size(c, vec2(26.0, 26.0));
            let over = ui.interact(b, ui.scope_id().with(what), Sense::click());
            spot(ui, what, b);
            ui.painter().circle_filled(c, 13.0, pen.shade(0.12 * lit(ui, &over)));
            if d == 0 {
                ui.painter().circle_filled(c, 3.5, pen.main(1.0));
            } else {
                chevron(ui.painter(), c, d as f32, pen.ink());
            }
            if over.clicked() {
                if d == 0 { self.pick(now) } else { self.by(d) }
            }
        }
        let each = w / 7.0;
        let (head, _) = ui.allocate_exact_size(vec2(w, 18.0), Sense::hover());
        for (i, d) in DAYS.iter().enumerate() {
            pen.say(ui.painter(), &d[..1], pos2(head.min.x + each * (i as f32 + 0.5), head.center().y), 11.0, each, pen.dim(), Align2::CENTER_CENTER, true);
        }
        let events = part("events");
        let on_day = |d: i64| events.iter().filter(move |e| parse_day(e.get("first-day")) <= d && d <= parse_day(e.get("last-day")));
        let ink_of = |e: &Item| e.get("color").strip_prefix('#').filter(|c| c.len() == 6).and_then(|c| u32::from_str_radix(c, 16).ok()).map_or(pen.main(1.0), |c| color(0xff00_0000 | c));
        const CELL: f32 = 32.0;
        let (grid, over) = ui.allocate_exact_size(vec2(w, CELL * 6.0), Sense::hover());
        let turn = wheel(ui, &over);
        if turn != 0.0 {
            self.by(-turn as i64);
        }
        let first = day_number(self.y, self.m, 1);
        let start = first - (first + 3).rem_euclid(7);
        for i in 0..42 {
            let d = start + i;
            let (y, m, n) = date_of(d);
            let c = pos2(grid.min.x + each * ((i % 7) as f32 + 0.5), grid.min.y + CELL * ((i / 7) as f32 + 0.5));
            let hit = ui.interact(Rect::from_center_size(c, vec2(each, CELL)), ui.scope_id().with(("d", i)), Sense::click());
            let mine = (y, m) == (self.y, self.m);
            let p = ui.painter();
            if d == now {
                p.circle_filled(c, 14.0, pen.main(if mine { 1.0 } else { 0.4 }));
                spot(ui, "day/today", hit.rect);
            } else {
                p.circle_filled(c, 14.0, pen.shade(if d == self.day { 0.16 } else { 0.08 * lit(ui, &hit) }));
            }
            if d == self.day && d == now {
                p.circle_stroke(c, 15.5, Stroke::new(1.2, pen.main(0.6)));
            }
            let ink = if d == now { pen.on_main() } else if mine { pen.ink() } else { pen.shade(0.3) };
            pen.say(p, &n.to_string(), c - vec2(0.0, 1.0), 13.0, each, ink, Align2::CENTER_CENTER, d == now);
            let marks: Vec<Color32> = on_day(d).take(3).map(ink_of).collect();
            for (k, m) in marks.iter().enumerate() {
                p.circle_filled(c + vec2((k as f32 - (marks.len() - 1) as f32 / 2.0) * 4.5, 10.0), 1.6, if d == now { pen.on_main() } else { *m });
            }
            if hit.clicked() {
                self.pick(d);
                pen.more.set(true);
            }
        }
        pen.hairline(ui);
        let (_, m, d) = date_of(self.day);
        pen.heading(ui, &match self.day - now {
            0 => "Today".to_owned(),
            1 => "Tomorrow".to_owned(),
            -1 => "Yesterday".to_owned(),
            _ => format!("{} {d} {}", weekday(self.day), MONTHS[m as usize - 1]),
        });
        list(ui, "agenda", 0.0, |ui| {
            timers(ui, pen);
            let mut any = false;
            for e in on_day(self.day) {
                any = true;
                let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 38.0), Sense::hover());
                let p = ui.painter();
                p.rect_filled(boxed(r.min.x + 6.0, r.min.y + 4.0, 3.0, 30.0), 1.5, ink_of(e));
                pen.text(p, e.get("title"), r.min.x + 17.0, r.min.y + 12.0, 13.5, r.width() - 20.0, pen.ink());
                pen.text(p, &if e.on("all-day") { "All day".to_owned() } else { format!("{} to {}", e.get("from"), e.get("to")) }, r.min.x + 17.0, r.min.y + 28.0, 11.5, r.width() - 20.0, pen.dim());
            }
            if !any {
                note(ui, pen, "No events");
            }
        });
    }
}

/// The settings timers that run (the command palette starts them): what each holds, how long yet, a way to end it.
fn timers(ui: &mut egui::Ui, pen: &Pen) {
    let (now, _) = host::wall_clock();
    let mut soonest = i64::MAX;
    for (n, t) in part("timers").iter().enumerate() {
        let left = (t.get("end").parse::<i64>().unwrap_or(now) - now).max(0);
        soonest = soonest.min(left);
        let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 42.0), Sense::hover());
        let p = ui.painter();
        pen.glyph(p, if t.get("icon").is_empty() { "timer" } else { t.get("icon") }, pos2(r.min.x + 18.0, r.center().y), 18.0, pen.main(1.0));
        let what = if t.get("value").is_empty() { t.get("name").to_owned() } else { format!("{}: {}", t.get("name"), t.get("value")) };
        let back = if t.get("restore").is_empty() { String::new() } else { format!(", then {}", t.get("restore")) };
        pen.text(p, &what, r.min.x + 36.0, r.min.y + 13.0, 13.0, r.width() - 72.0, pen.ink());
        pen.text(p, &format!("{} left{back}", span(left)), r.min.x + 36.0, r.min.y + 29.0, 11.5, r.width() - 72.0, pen.dim());
        if disc(ui, pen, &format!("timer/{n}"), "close", pos2(r.max.x - 16.0, r.center().y), 12.0, false).clicked() {
            act("timer-cancel", &t.id, 0.0);
        }
    }
    if soonest < i64::MAX {
        ui.ctx().request_repaint_after(std::time::Duration::from_secs(if soonest < 120 { 1 } else { 20 }));
    }
}

// ---- the notifications --------------------------------------------------------------------------

/// Those shown whole.
#[derive(Default)]
pub struct Notes(Vec<String>);

impl Notes {
    pub fn state() -> String {
        let all = part("notifications");
        format!("notifications {} dnd {}", all.iter().filter(|n| n.id != "settings").count(), all.iter().any(|n| n.id == "settings" && n.on("do-not-disturb")))
    }
    pub fn show(&mut self, ui: &mut egui::Ui, pen: &Pen) {
        let all = part("notifications");
        let quiet = is_on("do-not-disturb", all.iter().any(|n| n.id == "settings" && n.on("do-not-disturb")));
        let any = all.iter().any(|n| n.id != "settings");
        let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 34.0), Sense::hover());
        pen.say(ui.painter(), "Notifications", pos2(r.min.x + 6.0, r.min.y + 14.0), 15.5, r.width() - 80.0, pen.ink(), Align2::LEFT_CENTER, true);
        if disc(ui, pen, "do-not-disturb", if quiet { "do_not_disturb_on" } else { "notifications" }, pos2(r.max.x - 14.0, r.min.y + 14.0), 13.0, quiet).clicked() {
            switch("do-not-disturb", !quiet);
        }
        if any && disc(ui, pen, "clear", "clear_all", pos2(r.max.x - 46.0, r.min.y + 14.0), 13.0, false).clicked() {
            act("notes-clear", "", 0.0);
        }
        if !any {
            return note(ui, pen, if quiet { "None. They come here without a sound." } else { "No notifications" });
        }
        let mut day = String::new();
        list(ui, "notes", 0.0, |ui| {
            for n in all.iter().filter(|n| n.id != "settings") {
                if n.get("day") != day {
                    day = n.get("day").to_owned();
                    let at = parse_day(&day);
                    let (_, m, d) = date_of(at.max(0));
                    pen.heading(ui, &match today() - at { 0 => "Today".to_owned(), 1 => "Yesterday".to_owned(), _ => format!("{} {d} {}", weekday(at.max(0)), MONTHS[m as usize - 1]) });
                }
                self.one(ui, pen, n);
                ui.add_space(8.0);
            }
        });
    }

    fn one(&mut self, ui: &mut egui::Ui, pen: &Pen, n: &Item) {
        let w = ui.available_width();
        let whole = self.0.contains(&n.id);
        let picture = (!n.get("image").is_empty()).then(|| format!("note {}", n.get("image")));
        let side = if picture.is_some() { 48.0 } else { 0.0 };
        let wide = w - 24.0 - if side > 0.0 { side + 10.0 } else { 0.0 };
        let text = (!n.get("body").is_empty()).then(|| {
            let mut job = egui::text::LayoutJob::simple(n.get("body").to_owned(), FontId::proportional(12.5), pen.dim(), wide);
            job.wrap.max_rows = if whole { 14 } else { 2 };
            job.wrap.overflow_character = Some('…');
            ui.ctx().fonts_mut(|f| f.layout_job(job))
        });
        let cut = whole || text.as_ref().is_some_and(|t| t.elided);
        let actions: Vec<String> = (0..4).map(|k| n.get(&format!("action-{k}")).to_owned()).take_while(|a| !a.is_empty()).collect();
        let body = 44.0 + text.as_ref().map_or(0.0, |t| t.size().y + 2.0);
        let h = body.max(if side > 0.0 { 34.0 + side } else { 0.0 }) + if actions.is_empty() { 8.0 } else { 40.0 };
        let (r, over) = ui.allocate_exact_size(vec2(w, h), Sense::click());
        if !ui.is_rect_visible(r) {
            return;
        }
        let title = if n.get("title").is_empty() { n.get("app") } else { n.get("title") };
        spot(ui, &format!("note/{title}"), r);
        let on = ui.painter();
        pen.group(on, r);
        if n.get("urgency") == "critical" {
            on.rect_filled(boxed(r.min.x + 5.0, r.min.y + 12.0, 3.0, h - 24.0), 1.5, color(pen.p.error));
        }
        let (x, y) = (r.min.x + 12.0, r.min.y + 15.0);
        if !n.get("icon").is_empty() {
            on.add(Picture::new(n.get("icon")).at(Rect::from_center_size(pos2(x + 7.0, y), vec2(14.0, 14.0))));
        }
        pen.text(on, n.get("app"), x + if n.get("icon").is_empty() { 0.0 } else { 20.0 }, y, 11.5, w - 110.0, pen.dim());
        // The cross comes in the time's place.
        let shut = Rect::from_center_size(pos2(r.max.x - 18.0, y), vec2(22.0, 22.0));
        spot(ui, &format!("dismiss/{title}"), shut);
        if over.contains_pointer() {
            if disc(ui, pen, &format!("x {}", n.id), "close", shut.center(), 10.0, false).clicked() {
                act("note-dismiss", &n.id, 0.0);
            }
        } else {
            pen.say(on, n.get("time"), pos2(r.max.x - 12.0, y), 11.5, 80.0, pen.dim(), Align2::RIGHT_CENTER, false);
        }
        pen.say(on, title, pos2(x, y + 18.0), 13.5, wide, pen.ink(), Align2::LEFT_CENTER, true);
        if let Some(t) = text {
            on.galley(pos2(x, y + 28.0), t, pen.dim());
        }
        if let Some(name) = picture {
            if NOTES.with(|s| s.borrow_mut().insert(name.clone())) {
                egui_picture(&name, system::cover(&format!("note:{}", n.id)));
            }
            on.add(Picture::new(name).round(8.0).at(boxed(r.max.x - 12.0 - side, y + 14.0, side, side)));
        }
        let mut left = x;
        for (k, a) in actions.iter().enumerate() {
            let wide = (line(ui.ctx(), a, 12.5, 150.0, pen.ink(), false).size().x + 22.0).max(48.0);
            if left + wide > r.max.x - 8.0 {
                break;
            }
            let b = boxed(left, r.max.y - 34.0, wide, 26.0);
            left += wide + 6.0;
            let over = ui.interact(b, ui.scope_id().with(("a", &n.id, k)), Sense::click());
            spot(ui, &format!("action/{a}"), b);
            on.rect_filled(b, 8.0, pen.shade(0.10 + 0.08 * lit(ui, &over)));
            pen.say(on, a, b.center(), 12.5, wide - 8.0, pen.ink(), Align2::CENTER_CENTER, false);
            if over.clicked() {
                act("note-action", &n.id, k as f32);
            }
        }
        if over.clicked() {
            if n.on("opens") {
                act("note-open", &n.id, 0.0);
            } else if cut {
                if whole { self.0.retain(|i| *i != n.id) } else { self.0.push(n.id.clone()) }
                pen.more.set(true);
            }
        }
    }
}
