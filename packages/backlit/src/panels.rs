//! What stands beside the numerals: the date, the accounts, the field, what plays; the battery at the top
//! right; the open apps and the power button at the bottom right, each with its menu.

use stillwater_egui::egui::{self, pos2, vec2, Align2, Color32, FontFamily, FontId, Pos2, Rect, Response, Sense, Shape, Stroke, StrokeKind};
use stillwater_egui::{color, Picture};

use crate::stillwater::plugin::{system, theme};
use crate::{act, egui_picture, local, part, seconds, timed, Item};

const TRACKS: usize = 4; // of the queue, in view
const APPS: usize = 6; // of the open apps, in view

// ---- sizes, colours and the smallest pieces ------------------------------------------------------

pub struct Pen {
    pub w: f32,
    pub h: f32,
    pub em: f32,
    pub narrow: bool,
    pub column: f32,
    pub dark: bool,
    pub half_day: bool,
    pub glow: [u32; 3],
    pub wall: u32,
    pub numerals: u32,
    pub red: u32, // the light's, after a wrong password
    p: theme::Palette,
}

fn hex(s: &str, or: u32) -> u32 {
    u32::from_str_radix(s.trim_start_matches('#'), 16).map_or(or, |c| c | 0xff00_0000)
}
/// The theme's error colour as light: a dark theme's is pastel, for text, and lights the wall brown.
fn lamp_red(c: u32) -> u32 {
    let v = [16, 8, 0].map(|s| (c >> s & 255) as f32);
    let pale = v.iter().copied().fold(255.0, f32::min) * 0.85;
    let top = v.iter().copied().fold(1.0, f32::max) - pale;
    v.iter().fold(0xff, |a, x| a << 8 | ((x - pale) / top * 255.0) as u32)
}
fn shade(a: u32, b: u32, t: f32) -> u32 {
    let one = |s: u32| (((a >> s & 255) as f32 * (1.0 - t) + (b >> s & 255) as f32 * t) as u32) << s;
    one(16) | one(8) | one(0) | 0xff00_0000
}
fn faded(c: u32, a: f32) -> Color32 {
    color(((a.clamp(0.0, 1.0) * 255.0) as u32) << 24 | c & 0xff_ffff)
}

impl Pen {
    pub fn new(w: f32, h: f32, lock: &Item) -> Self {
        let p = theme::current_palette();
        let dark = theme::is_dark();
        let narrow = w < 860.0 || h > w * 1.1;
        let em = (w.max(h) * 0.0112).clamp(13.0, 26.0);
        Pen {
            w,
            h,
            em,
            narrow,
            column: if narrow { (w * 0.9).min(em * 34.0) } else { (em * 27.0).min(w * 0.42) },
            dark,
            half_day: lock.on("clock-12h"),
            glow: [hex(lock.get("glow-1"), p.primary), hex(lock.get("glow-2"), p.accent), hex(lock.get("glow-3"), p.primary)],
            wall: if dark { shade(p.background, 0xff00_0000, 0.25) } else { shade(p.background, 0xff00_0000, 0.08) },
            numerals: if dark { shade(p.background, 0xff00_0000, 0.65) } else { 0xffff_ffff },
            red: lamp_red(p.error),
            p,
        }
    }
    fn ink(&self) -> Color32 {
        color(self.p.on_surface)
    }
    fn dim(&self) -> Color32 {
        color(self.p.on_surface_variant)
    }
    fn main(&self, a: f32) -> Color32 {
        faded(self.p.primary, a)
    }
    fn on_main(&self) -> Color32 {
        color(self.p.on_primary)
    }
    fn bad(&self, a: f32) -> Color32 {
        faded(self.p.error, a)
    }
    fn field(&self, a: f32) -> Color32 {
        faded(if self.dark { shade(self.p.surface, self.p.on_surface, 0.08) } else { 0xffff_ffff }, a)
    }
    fn line(&self) -> Color32 {
        faded(self.p.outline, 0.55)
    }
    fn glyph(&self, ui: &egui::Ui, name: &str, at: Pos2, side: f32, ink: Color32) {
        ui.painter().add(Picture::glyph(name, ink).at(Rect::from_center_size(at, vec2(side, side))));
    }
    /// One line, its capitals centred on `at`'s height, cut at `width`. How wide it is.
    fn text(&self, ui: &egui::Ui, s: &str, at: Pos2, size: f32, width: f32, ink: Color32, align: Align2, strong: bool) -> f32 {
        if s.is_empty() || width < 8.0 {
            return 0.0;
        }
        let font = FontId::new(size, if strong { FontFamily::Name("medium".into()) } else { FontFamily::Proportional });
        let mut job = egui::text::LayoutJob::simple_singleline(s.replace(['\n', '\r', '\t'], " "), font, ink);
        job.wrap = egui::text::TextWrapping { max_width: width, max_rows: 1, break_anywhere: true, overflow_character: Some('…') };
        let g = ui.ctx().fonts_mut(|f| f.layout_job(job));
        let Some(first) = g.rows.first() else { return 0.0 };
        let base = first.pos.y + first.row.glyphs.first().map_or(size, |c| c.pos.y);
        let wide = g.size().x;
        ui.painter().galley(pos2(at.x - wide * align.x().to_factor(), at.y + size * 0.357 - base), g, ink);
        wide
    }
    fn panel(&self, ui: &egui::Ui, r: Rect, k: f32, a: f32) {
        ui.painter().rect_filled(r, k, self.field(a));
        ui.painter().rect_stroke(r, k, Stroke::new(1.0, self.line()), StrokeKind::Inside);
    }
}

fn press(ui: &egui::Ui, key: impl std::hash::Hash + std::fmt::Debug, r: Rect) -> Response {
    ui.interact(r, ui.scope_id().with(key), Sense::click())
}
fn boxed(x: f32, y: f32, w: f32, h: f32) -> Rect {
    Rect::from_min_size(pos2(x, y), vec2(w, h))
}

/// "Monday, 21 December".
fn date(day: i64) -> String {
    const DAYS: [&str; 7] = ["Thursday", "Friday", "Saturday", "Sunday", "Monday", "Tuesday", "Wednesday"];
    const MONTHS: [&str; 12] = ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"];
    // Civil from days (Howard Hinnant's).
    let z = day + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z.rem_euclid(146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let _ = era;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 2 } else { mp - 10 };
    format!("{}, {} {}", DAYS[day.rem_euclid(7) as usize], d, MONTHS[m as usize])
}

// ---- the screen's state --------------------------------------------------------------------------

#[derive(Clone, Copy, PartialEq, Default)]
enum Menu {
    #[default]
    None,
    Power,
    Apps,
}

#[derive(Default)]
pub struct Panels {
    menu: Menu,
    row: Option<usize>, // the keys are on
    queue: bool,
    from: usize,     // the first app in view
    first: usize,    // the first track in view
    seeking: Option<f32>,
    cover: (String, bool),
    power_keys: Option<i32>,
    wrong_at: f64,
    tries: i32,
    others: bool, // can-switch
}

/// The last only where there is a login screen to go to (`can-switch`).
const POWER: [(&str, &str, &str); 5] =
    [("suspend", "bedtime", "Sleep"), ("screen-off", "desktop_windows", "Turn off the screen"), ("restart", "restart_alt", "Restart"), ("shut-down", "power_settings_new", "Shut down"), ("switch-user", "group", "Switch user")];

impl Panels {
    fn powers(&self) -> usize {
        POWER.len() - usize::from(!self.others)
    }

    /// A key the lock had no use for: the menus'.
    pub fn key(&mut self, sym: u32) -> bool {
        const UP: u32 = 0xff52;
        const DOWN: u32 = 0xff54;
        const ENTER: [u32; 2] = [0xff0d, 0xff8d];
        const ESCAPE: u32 = 0xff1b;
        if self.menu == Menu::None {
            return false;
        }
        let n = if self.menu == Menu::Power { self.powers() } else { 2 };
        match sym {
            UP => self.row = Some(self.row.map_or(n - 1, |r| (r + n - 1) % n)),
            DOWN => self.row = Some(self.row.map_or(0, |r| (r + 1) % n)),
            ESCAPE => self.open(Menu::None),
            _ if ENTER.contains(&sym) => {
                if let Some(r) = self.row {
                    self.pick(r);
                }
            }
            _ => return false,
        }
        true
    }

    fn open(&mut self, menu: Menu) {
        self.menu = menu;
        self.row = None;
    }

    fn pick(&mut self, row: usize) {
        match self.menu {
            Menu::Power => {
                act(POWER[row].0, "", 1.0);
                if row != 2 && row != 3 {
                    self.open(Menu::None);
                }
            }
            Menu::Apps if row == 0 => {
                act("show-apps", "", 1.0);
                self.open(Menu::None);
            }
            Menu::Apps => act("close-all", "", 1.0),
            Menu::None => {}
        }
    }

    pub fn show(&mut self, ui: &mut egui::Ui, pen: &Pen, lock: &Item) {
        let (tries, keys) = (lock.num("tries") as i32, lock.num("power-key") as i32);
        if tries != self.tries {
            self.tries = tries;
            self.wrong_at = seconds();
        }
        if self.power_keys.is_some_and(|k| k != keys) {
            self.open(Menu::Power);
            self.row = Some(0);
        }
        self.power_keys = Some(keys);
        self.others = lock.on("can-switch");
        let phase = lock.get("phase").to_owned();
        let leaving = phase == "unlocking";
        if leaving {
            self.open(Menu::None);
        }
        // Everything but the light goes as the lock opens.
        let left = ui.ctx().animate_bool_with_time(ui.scope_id().with("leaving"), leaving, 0.25);
        ui.set_opacity(1.0 - left);
        self.status(ui, pen, lock);
        self.column(ui, pen, lock, &phase);
        let right = self.switch(ui, pen);
        if phase != "open" {
            self.apps_chip(ui, pen, lock, right);
        }
        self.power(ui, pen, lock);
        // A press on nothing puts the menu away.
        if self.menu != Menu::None && ui.input(|i| i.pointer.any_pressed()) {
            let at = ui.input(|i| i.pointer.interact_pos()).unwrap_or_default();
            if !self.menu_rect(ui, pen, lock).contains(at) && at.y < pen.h - self.foot(pen) - self.button(pen) {
                self.open(Menu::None);
                ui.ctx().request_repaint();
            }
        }
    }

    // ---- top right ----

    fn status(&self, ui: &egui::Ui, pen: &Pen, lock: &Item) {
        let (y, mut x) = (pen.h * 0.034 + pen.em * 0.7, pen.w - (pen.w * 0.024).max(16.0));
        let size = pen.em * 0.95;
        let all = part("battery");
        if let Some(b) = all.first().filter(|b| b.on("present")) {
            x -= pen.text(ui, &format!("{:.0}%", b.num("percent")), pos2(x, y), size, 90.0, pen.ink(), Align2::RIGHT_CENTER, true) + pen.em * 0.45;
            // The battery itself, filled as it is.
            let r = Rect::from_min_max(pos2(x - pen.em * 1.55, y - pen.em * 0.42), pos2(x - pen.em * 0.12, y + pen.em * 0.42));
            let level = (b.num("percent") / 100.0).clamp(0.0, 1.0);
            let on = ui.painter();
            on.rect_stroke(r, pen.em * 0.2, Stroke::new(1.5, pen.ink()), StrokeKind::Inside);
            on.rect_filled(Rect::from_min_max(pos2(r.max.x + 1.5, y - pen.em * 0.17), pos2(r.max.x + pen.em * 0.12 + 1.0, y + pen.em * 0.17)), 1.0, pen.ink());
            let full = r.shrink(3.0);
            let fill = if b.on("charging") { pen.main(1.0) } else if level < 0.15 { pen.bad(1.0) } else { pen.ink() };
            on.rect_filled(Rect::from_min_size(full.min, vec2((full.width() * level).max(1.5), full.height())), 1.5, fill);
            x = r.min.x - pen.em * 1.2;
        }
        if lock.on("awake") {
            x -= pen.text(ui, "Staying awake", pos2(x, y), size, 200.0, pen.ink(), Align2::RIGHT_CENTER, true) + pen.em * 0.4;
            pen.glyph(ui, "coffee", pos2(x - pen.em * 0.6, y - 1.0), pen.em * 1.2, pen.ink());
        }
    }

    // ---- the column ----

    fn column(&mut self, ui: &mut egui::Ui, pen: &Pen, lock: &Item, phase: &str) {
        let em = pen.em;
        let accounts = part("accounts");
        let players = part("players");
        let next = part("up-next");
        let open = phase == "open";
        let apps = part("open-apps");
        let gap = em * 1.1;
        let date_h = em * 2.2;
        let who_h = if accounts.len() > 1 && !open { em * 2.9 + gap } else { 0.0 };
        let main_h = if open { self.list_height(pen, &apps) } else { (em * 3.5).max(46.0) + em * 2.2 };
        let tracks = if self.queue { next.len().min(TRACKS) } else { 0 };
        let card_h = if players.is_empty() { 0.0 } else { em * (1.6 + 3.7 + 1.3) + if next.is_empty() { 0.0 } else { em * 2.0 } + tracks as f32 * em * 2.1 + gap };
        let total = date_h + gap * 0.6 + who_h + main_h + card_h;
        let w = pen.column;
        let x = if pen.narrow { (pen.w - w) / 2.0 } else { pen.w - pen.w * 0.07 - w };
        // Centred beside the numerals; the queue opening mustn't move what is over it.
        let still = total - tracks as f32 * em * 2.1;
        let (lo, hi) = if pen.narrow { (pen.h * 0.42, pen.h * 0.86) } else { (pen.h * 0.09, pen.h * 0.91) };
        let mut y = ((lo + hi - still) / 2.0).max(lo).min((hi - total).max(lo));

        let (day, hour, _) = local();
        let mut today = date(day);
        if pen.half_day {
            today += if hour < 12 { " · AM" } else { " · PM" };
        }
        pen.text(ui, &today, pos2(x + em * 0.2, y + date_h / 2.0), em * 1.7, w, pen.ink(), Align2::LEFT_CENTER, false);
        y += date_h + gap * 0.6;

        if who_h > 0.0 {
            self.accounts(ui, pen, &accounts, x, y);
            y += who_h;
        }
        if open {
            self.list(ui, pen, lock, &apps, boxed(x, y, w, main_h));
        } else {
            self.password(ui, pen, lock, phase, x, y);
        }
        y += main_h + gap;
        if let Some(p) = players.first() {
            self.media(ui, pen, p, &next, tracks, boxed(x, y, w, card_h - gap));
        }
    }

    fn accounts(&self, ui: &egui::Ui, pen: &Pen, all: &[Item], x: f32, y: f32) {
        let em = pen.em;
        let mut x = x;
        for a in all.iter().take(8) {
            let on = a.on("current");
            let name = a.get("name");
            let r0 = boxed(x, y, em * 2.9 + em * 0.6 * name.chars().count() as f32 + em * 0.8, em * 2.9);
            let over = press(ui, ("account", &a.id), r0);
            let strong = on || over.hovered();
            let mid = pos2(x + em * 1.45, r0.center().y);
            ui.painter().circle_filled(mid, em * 1.25, if on { pen.main(1.0) } else { pen.field(0.9) });
            let first = name.chars().next().map(|c| c.to_uppercase().to_string()).unwrap_or_default();
            pen.text(ui, &first, mid, em * 1.1, em * 2.0, if on { pen.on_main() } else { pen.ink() }, Align2::CENTER_CENTER, true);
            let wide = pen.text(ui, name, pos2(x + em * 3.1, mid.y), em, em * 10.0, if strong { pen.ink() } else { pen.dim() }, Align2::LEFT_CENTER, on);
            if over.clicked() && !on {
                act("pick-account", &a.id, 1.0);
            }
            x += em * 3.1 + wide + em * 1.3;
            if x > pen.w - em * 5.0 {
                break;
            }
        }
    }

    fn password(&mut self, ui: &mut egui::Ui, pen: &Pen, lock: &Item, phase: &str, x: f32, y: f32) {
        let em = pen.em;
        let bad = phase == "wrong";
        let age = (seconds() - self.wrong_at) as f32;
        let mut dx = 0.0;
        if bad && (0.0..0.5).contains(&age) {
            let k = 1.0 - age / 0.5;
            dx = (age * std::f32::consts::TAU * 6.0).sin() * 9.0 * k * k;
            ui.ctx().request_repaint();
        }
        let r = boxed(x + dx, y, pen.column.min(em * 23.0), (em * 3.5).max(46.0));
        let n = lock.num("length") as usize;
        let busy = phase == "checking";
        ui.painter().rect_filled(r, r.height() / 2.0, pen.field(0.74));
        let edge = if bad { Stroke::new(2.0, pen.bad(1.0)) } else if n > 0 || busy { Stroke::new(2.0, pen.main(1.0)) } else { Stroke::new(1.0, pen.line()) };
        ui.painter().rect_stroke(r, r.height() / 2.0, edge, StrokeKind::Inside);

        let eye = lock.on("can-reveal");
        let left = r.min.x + em * 1.6;
        let room = r.max.x - if eye { r.height() + 4.0 } else { em * 1.4 } - left;
        let mid = r.center().y;
        let shown = lock.get("text");
        let slots = lock.num("pin-length") as usize;
        if !shown.is_empty() {
            // The newest stays in view.
            let size = em * 1.15;
            let mut from = 0;
            let ends: Vec<usize> = shown.char_indices().map(|(i, _)| i).collect();
            let wide = |s: &str| ui.ctx().fonts_mut(|f| f.layout_no_wrap(s.to_owned(), FontId::proportional(size), Color32::WHITE).size().x);
            while from + 1 < ends.len() && wide(&shown[ends[from]..]) > room {
                from += 1;
            }
            pen.text(ui, &shown[ends[from]..], pos2(left, mid), size, room + 4.0, pen.ink(), Align2::LEFT_CENTER, false);
        } else if n == 0 && slots == 0 {
            let say = if !lock.on("prompt") { "Press Enter" } else if lock.on("pin") { "PIN" } else { "Password" };
            pen.text(ui, say, pos2(left, mid), em * 1.05, room, pen.dim(), Align2::LEFT_CENTER, false);
        } else {
            let (d, step) = (em * 0.62, em * 1.07);
            let fit = (room / step).floor().max(1.0) as usize;
            let total = n.max(slots);
            let skip = n.saturating_sub(fit);
            let pop = ui.ctx().animate_value_with_time(ui.scope_id().with("dots"), n as f32, 0.14);
            for i in skip..total.min(skip + fit) {
                let at = pos2(left + d / 2.0 + (i - skip) as f32 * step, mid);
                let k = (pop - i as f32).clamp(0.0, 1.0);
                if i < slots {
                    ui.painter().circle_stroke(at, d / 2.0 - 0.6, Stroke::new(1.2, pen.dim()));
                }
                if i < n {
                    let grown = if i + 1 == n { 0.3 + 0.7 * k + 0.35 * (k * std::f32::consts::PI).sin() } else { 1.0 };
                    ui.painter().circle_filled(at, d / 2.0 * grown, if busy { pen.ink().gamma_multiply(0.5) } else { pen.ink() });
                }
            }
        }
        if eye {
            let b = Rect::from_center_size(pos2(r.max.x - r.height() / 2.0 - 1.0, mid), vec2(r.height(), r.height()));
            let over = press(ui, "eye", b);
            let on = !shown.is_empty();
            pen.glyph(ui, if on { "visibility_off" } else { "visibility" }, b.center(), em * 1.4, if on || over.hovered() { pen.main(1.0) } else { pen.dim() });
            if over.clicked() {
                act("reveal", "", 1.0);
            }
        }
        let wants = lock.on("wants-apps");
        let message = lock.get("message");
        let (say, ink) = if message.is_empty() || (wants && phase == "idle") { (if wants { "Your password shows which apps are open" } else { "" }, pen.dim()) } else { (message, if bad { pen.bad(1.0) } else { pen.dim() }) };
        pen.text(ui, say, pos2(x + em * 0.4, r.max.y + em * 1.4), em, pen.column, ink, Align2::LEFT_CENTER, bad);
    }

    // ---- what plays ----

    fn media(&mut self, ui: &mut egui::Ui, pen: &Pen, p: &Item, next: &[Item], tracks: usize, card: Rect) {
        let em = pen.em;
        pen.panel(ui, card, em * 1.4, 0.70);
        let inner = card.shrink(em * 0.8);
        let art = Rect::from_min_size(inner.min, vec2(em * 3.7, em * 3.7));
        let key = format!("{} {}", p.id, p.get("cover"));
        if self.cover.0 != key {
            let image = if p.get("cover").is_empty() { None } else { system::cover(&p.id) };
            self.cover = (key, image.is_some());
            egui_picture("cover", image);
        }
        if self.cover.1 {
            ui.painter().add(Picture::new("cover").round(em * 0.8).at(art));
        } else {
            ui.painter().rect_filled(art, em * 0.8, pen.main(0.22));
            pen.glyph(ui, "music_note", art.center(), em * 1.7, pen.main(1.0));
        }
        // The buttons, from the right.
        let mid = art.center().y;
        let mut x = inner.max.x - em * 1.4;
        let playing = p.on("playing");
        let k = (em * 1.4).max(18.0);
        for (name, can) in [("next", p.on("can-next")), ("play-pause", p.on("can-toggle")), ("previous", p.on("can-previous"))] {
            let at = pos2(x, mid);
            let over = press(ui, name, Rect::from_center_size(at, vec2(k * 2.0, k * 2.0)));
            let on = ui.painter();
            let ink = if name == "play-pause" {
                on.circle_filled(at, k * if over.hovered() { 1.06 } else { 1.0 }, pen.main(1.0));
                pen.on_main()
            } else {
                if over.hovered() && can {
                    on.circle_filled(at, k, pen.main(0.18));
                }
                if can { pen.ink() } else { pen.dim().gamma_multiply(0.4) }
            };
            let s = em * 0.8;
            let tri = |c: Pos2, d: f32| Shape::convex_polygon(vec![pos2(c.x - s * 0.5 * d, c.y - s * 0.62), pos2(c.x + s * 0.62 * d, c.y), pos2(c.x - s * 0.5 * d, c.y + s * 0.62)], ink, Stroke::NONE);
            match name {
                "play-pause" if playing => {
                    for d in [-0.24, 0.24] {
                        on.rect_filled(Rect::from_center_size(pos2(at.x + em * d, at.y), vec2(em * 0.24, em * 1.0)), em * 0.08, ink);
                    }
                }
                "play-pause" => {
                    on.add(tri(pos2(at.x + em * 0.05, at.y), 1.2));
                }
                _ => {
                    let d = if name == "next" { 1.0 } else { -1.0 };
                    on.add(tri(at, d));
                    on.rect_filled(Rect::from_center_size(pos2(at.x + s * 0.72 * d, at.y), vec2(em * 0.15, s * 1.2)), 1.0, ink);
                }
            }
            if over.clicked() && can {
                act(name, &p.id, 1.0);
            }
            x -= k * 2.0 + em * 0.15;
        }
        let tx = art.max.x + em * 0.8;
        let tw = x + k - tx - em * 0.2;
        let title = if p.get("title").is_empty() { "Playing" } else { p.get("title") };
        let by = match (p.get("artist"), p.get("album")) {
            ("", "") => p.get("app").to_owned(),
            ("", a) | (a, "") => a.to_owned(),
            (a, b) => format!("{a}, {b}"),
        };
        pen.text(ui, title, pos2(tx, mid - em * 0.72), em * 1.02, tw, pen.ink(), Align2::LEFT_CENTER, true);
        pen.text(ui, &by, pos2(tx, mid + em * 0.72), em * 0.95, tw, pen.dim(), Align2::LEFT_CENTER, false);

        // How far it is; a press or a drag seeks.
        let len = p.num("length");
        let bar = boxed(inner.min.x + em * 0.2, art.max.y + em * 0.8, inner.width() - em * 0.4, em * 0.28);
        ui.painter().rect_filled(bar, bar.height() / 2.0, pen.line());
        if len > 0.0 {
            let (_, read) = timed("players");
            let mut now = p.num("position") + if playing { (seconds() - read) as f32 } else { 0.0 };
            let can = p.on("can-seek");
            let over = ui.interact(bar.expand2(vec2(0.0, em * 0.5)), ui.scope_id().with("seek"), if can { Sense::click_and_drag() } else { Sense::hover() });
            if let Some(at) = over.interact_pointer_pos().filter(|_| over.dragged() || over.drag_stopped() || over.clicked()) {
                self.seeking = Some(((at.x - bar.min.x) / bar.width()).clamp(0.0, 1.0) * len);
            }
            if let Some(to) = self.seeking {
                now = to;
                if over.drag_stopped() || over.clicked() {
                    act("seek", &p.id, to);
                    self.seeking = None;
                }
            }
            let x = bar.min.x + bar.width() * (now / len).clamp(0.0, 1.0);
            ui.painter().rect_filled(Rect::from_min_max(bar.min, pos2(x.max(bar.min.x + bar.height()), bar.max.y)), bar.height() / 2.0, pen.main(1.0));
            if can && (over.hovered() || over.dragged()) {
                ui.painter().circle_filled(pos2(x, bar.center().y), em * 0.42, pen.main(1.0));
            }
            if playing {
                ui.ctx().request_repaint_after(std::time::Duration::from_millis(1000));
            }
        }
        if next.is_empty() {
            self.queue = false;
            return;
        }
        // Up next, and the queue.
        let row = boxed(inner.min.x, bar.max.y + em * 0.55, inner.width(), em * 1.9);
        let over = press(ui, "queue", row);
        let ink = if over.hovered() { pen.main(1.0) } else { pen.dim() };
        let say = if self.queue { "Up next".to_owned() } else { format!("Up next: {}", next[0].get("title")) };
        pen.text(ui, &say, pos2(row.min.x + em * 0.2, row.center().y), em * 0.95, row.width() - em * 2.0, ink, Align2::LEFT_CENTER, false);
        pen.glyph(ui, if self.queue { "expand_less" } else { "expand_more" }, pos2(row.max.x - em * 0.7, row.center().y), em * 1.2, ink);
        if over.clicked() {
            self.queue = !self.queue;
            self.first = 0;
            ui.ctx().request_repaint();
        }
        if tracks == 0 {
            return;
        }
        let list = boxed(inner.min.x, row.max.y, inner.width(), tracks as f32 * em * 2.1);
        self.first = scrolled(ui, list, self.first, next.len(), tracks);
        for (i, t) in next.iter().skip(self.first).take(tracks).enumerate() {
            let r = boxed(list.min.x, list.min.y + i as f32 * em * 2.1, list.width(), em * 2.1);
            let over = press(ui, ("track", i), r);
            if over.hovered() {
                ui.painter().rect_filled(r, em * 0.6, pen.main(0.16));
            }
            let y = r.center().y;
            let by = pen.text(ui, t.get("artist"), pos2(r.max.x - em * 0.4, y), em * 0.95, r.width() * 0.4, pen.dim(), Align2::RIGHT_CENTER, false);
            pen.text(ui, t.get("title"), pos2(r.min.x + em * 0.4, y), em * 0.95, r.width() - by - em * 1.8, pen.ink(), Align2::LEFT_CENTER, false);
            if over.clicked() {
                act("play-item", &t.id, 1.0);
            }
        }
    }

    // ---- the open apps, past the password ----

    fn list_height(&self, pen: &Pen, apps: &[Item]) -> f32 {
        let n = apps.iter().filter(|a| a.id != "all").count().clamp(1, APPS);
        pen.em * (3.0 + 3.0 * n as f32 + 4.6)
    }

    fn list(&mut self, ui: &mut egui::Ui, pen: &Pen, lock: &Item, all: &[Item], card: Rect) {
        let em = pen.em;
        pen.panel(ui, card, em * 1.4, 0.86);
        let apps: Vec<&Item> = all.iter().filter(|a| a.id != "all").collect();
        let head = if apps.is_empty() { "No apps are open".to_owned() } else { count(apps.len()) };
        pen.text(ui, &head, pos2(card.min.x + em * 1.2, card.min.y + em * 1.6), em * 1.05, card.width() * 0.6, pen.ink(), Align2::LEFT_CENTER, true);
        let armed = lock.get("armed");
        if !apps.is_empty() && self.small(ui, pen, "close-all", if armed == "close-all" { "Click again" } else { "Close all" }, pos2(card.max.x - em * 0.8, card.min.y + em * 1.6), armed == "close-all") {
            act("close-all", "", 1.0);
        }
        let shown = apps.len().min(APPS);
        let area = boxed(card.min.x + em * 0.5, card.min.y + em * 3.0, card.width() - em, shown.max(1) as f32 * em * 3.0);
        self.from = scrolled(ui, area, self.from, apps.len(), shown);
        for (i, a) in apps.iter().skip(self.from).take(shown).enumerate() {
            let r = boxed(area.min.x, area.min.y + i as f32 * em * 3.0, area.width(), em * 3.0);
            let y = r.center().y;
            let icon = Rect::from_center_size(pos2(r.min.x + em * 1.7, y), vec2(em * 2.0, em * 2.0));
            if a.get("icon").is_empty() {
                pen.glyph(ui, "apps", icon.center(), em * 1.5, pen.dim());
            } else {
                ui.painter().add(Picture::new(a.get("icon")).at(icon));
            }
            let ask = armed == format!("close-app {}", a.id);
            if self.small(ui, pen, &format!("close {}", a.id), if ask { "Click again" } else { "Close" }, pos2(r.max.x - em * 0.3, y), ask) {
                act("close-app", &a.id, 1.0);
            }
            let n = a.num("windows") as i32;
            let name = if n > 1 { format!("{} ({n} windows)", a.get("name")) } else { a.get("name").to_owned() };
            pen.text(ui, &name, pos2(r.min.x + em * 3.3, y), em, r.width() - em * 10.5, pen.ink(), Align2::LEFT_CENTER, false);
        }
        // Out: to the desktop.
        let go = boxed(card.min.x + em * 0.9, card.max.y - em * 3.7, card.width() - em * 1.8, em * 2.9);
        let over = press(ui, "unlock", go);
        ui.painter().rect_filled(go, go.height() / 2.0, pen.main(if over.hovered() { 1.0 } else { 0.92 }));
        pen.text(ui, "Unlock", go.center(), em * 1.05, go.width(), pen.on_main(), Align2::CENTER_CENTER, true);
        if over.clicked() {
            act("unlock", "", 1.0);
        }
    }

    /// A small button of text, its right end and middle at `at`. True: clicked.
    fn small(&self, ui: &egui::Ui, pen: &Pen, key: &str, say: &str, at: Pos2, ask: bool) -> bool {
        let em = pen.em;
        let wide = ui.ctx().fonts_mut(|f| f.layout_no_wrap(say.to_owned(), FontId::new(em * 0.92, FontFamily::Name("medium".into())), Color32::WHITE).size().x) + em * 1.8;
        let r = Rect::from_min_max(pos2(at.x - wide, at.y - em * 1.05), pos2(at.x, at.y + em * 1.05));
        let over = press(ui, key.to_owned(), r);
        ui.painter().rect_filled(r, r.height() / 2.0, if ask { pen.bad(0.22) } else { pen.main(if over.hovered() { 0.28 } else { 0.14 }) });
        pen.text(ui, say, r.center(), em * 0.92, wide, if ask { pen.bad(1.0) } else { pen.ink() }, Align2::CENTER_CENTER, true);
        over.clicked()
    }

    // ---- bottom right ----

    fn foot(&self, pen: &Pen) -> f32 {
        (pen.h * 0.034).max(18.0)
    }
    fn button(&self, pen: &Pen) -> f32 {
        (pen.em * 3.0).max(44.0)
    }

    /// "Switch user", beside the power button, where there is a login screen to go to. Answered: where the next one ends.
    fn switch(&mut self, ui: &mut egui::Ui, pen: &Pen) -> f32 {
        let (em, d) = (pen.em, self.button(pen));
        let right = pen.w - (pen.w * 0.022).max(16.0) - d - em * 0.7;
        if !self.others {
            return right;
        }
        // (A narrow screen has no room for the words beside the apps' button.)
        let say = "Switch user";
        let wide = if pen.narrow { d } else { ui.ctx().fonts_mut(|f| f.layout_no_wrap(say.to_owned(), FontId::proportional(em), Color32::WHITE).size().x) + em * 4.2 };
        let r = Rect::from_min_max(pos2(right - wide, pen.h - self.foot(pen) - d), pos2(right, pen.h - self.foot(pen)));
        let over = press(ui, "switch-user", r);
        pen.panel(ui, r, d / 2.0, 0.70);
        if over.hovered() {
            ui.painter().rect_stroke(r, d / 2.0, Stroke::new(2.0, pen.main(1.0)), StrokeKind::Inside);
        }
        let ink = if over.hovered() { pen.main(1.0) } else { pen.ink() };
        if pen.narrow {
            pen.glyph(ui, "group", r.center(), em * 1.5, ink);
        } else {
            pen.glyph(ui, "group", pos2(r.min.x + em * 1.7, r.center().y), em * 1.35, ink);
            pen.text(ui, say, pos2(r.min.x + em * 2.8, r.center().y), em, wide, pen.ink(), Align2::LEFT_CENTER, false);
        }
        if over.clicked() {
            self.open(Menu::None);
            act("switch-user", "", 1.0);
            ui.ctx().request_repaint();
        }
        r.min.x - em * 0.7
    }

    fn apps_chip(&mut self, ui: &mut egui::Ui, pen: &Pen, lock: &Item, right: f32) {
        let all = part("open-apps");
        let n = all.iter().find(|a| a.id == "all").map_or(0, |a| a.num("count") as usize);
        if n == 0 {
            if self.menu == Menu::Apps {
                self.open(Menu::None);
            }
            return;
        }
        let em = pen.em;
        let d = self.button(pen);
        let say = count(n);
        let wide = ui.ctx().fonts_mut(|f| f.layout_no_wrap(say.clone(), FontId::proportional(em), Color32::WHITE).size().x) + em * 4.2;
        let r = Rect::from_min_max(pos2(right - wide, pen.h - self.foot(pen) - d), pos2(right, pen.h - self.foot(pen)));
        let over = press(ui, "apps", r);
        let on = self.menu == Menu::Apps;
        pen.panel(ui, r, d / 2.0, 0.70);
        if on || over.hovered() {
            ui.painter().rect_stroke(r, d / 2.0, Stroke::new(2.0, pen.main(1.0)), StrokeKind::Inside);
        }
        pen.glyph(ui, "apps", pos2(r.min.x + em * 1.7, r.center().y), em * 1.35, if on { pen.main(1.0) } else { pen.ink() });
        pen.text(ui, &say, pos2(r.min.x + em * 2.8, r.center().y), em, wide, pen.ink(), Align2::LEFT_CENTER, false);
        if over.clicked() {
            self.open(if on { Menu::None } else { Menu::Apps });
            ui.ctx().request_repaint();
        }
        if self.menu == Menu::Apps {
            let ask = lock.get("armed") == "close-all";
            let rows = [("visibility", "See which apps", false), ("close", if ask { "Click again to close all" } else { "Close all" }, ask)];
            self.rows(ui, pen, lock, &rows, "Closing asks each app. One with unsaved work stays open.");
        }
    }

    fn power(&mut self, ui: &mut egui::Ui, pen: &Pen, lock: &Item) {
        let d = self.button(pen);
        let r = boxed(pen.w - (pen.w * 0.022).max(16.0) - d, pen.h - self.foot(pen) - d, d, d);
        let over = press(ui, "power", r);
        let on = self.menu == Menu::Power;
        pen.panel(ui, r, d / 2.0, 0.70);
        if on || over.hovered() {
            ui.painter().rect_stroke(r, d / 2.0, Stroke::new(2.0, pen.main(1.0)), StrokeKind::Inside);
        }
        pen.glyph(ui, "power_settings_new", r.center(), pen.em * 1.5, if on || over.hovered() { pen.main(1.0) } else { pen.ink() });
        if over.clicked() {
            self.open(if on { Menu::None } else { Menu::Power });
            ui.ctx().request_repaint();
        }
        if self.menu == Menu::Power {
            let armed = lock.get("armed").to_owned();
            let rows: Vec<(&str, &str, bool)> = POWER[..self.powers()]
                .iter()
                .map(|(action, glyph, name)| {
                    let ask = armed == *action;
                    (*glyph, if !ask { *name } else if *action == "restart" { "Press again to restart" } else { "Press again to shut down" }, ask)
                })
                .collect();
            self.rows(ui, pen, lock, &rows, "Restarting closes any open apps.");
        }
    }

    fn menu_rect(&self, _ui: &egui::Ui, pen: &Pen, _lock: &Item) -> Rect {
        let em = pen.em;
        let n = if self.menu == Menu::Power { self.powers() } else { 2 };
        let row = (em * 3.0).max(40.0);
        let note = em * if self.menu == Menu::Power { 2.3 } else { 3.6 };
        let (w, h) = (em * 19.0, n as f32 * row + em + note);
        let right = pen.w - (pen.w * 0.022).max(16.0);
        Rect::from_min_size(pos2(right - w, pen.h - self.foot(pen) - self.button(pen) - em * 0.7 - h), vec2(w, h))
    }

    fn rows(&mut self, ui: &mut egui::Ui, pen: &Pen, lock: &Item, rows: &[(&str, &str, bool)], note: &str) {
        let em = pen.em;
        let m = self.menu_rect(ui, pen, lock);
        let row = (em * 3.0).max(40.0);
        press(ui, "menu", m); // its ground: a click there does nothing
        ui.painter().rect_filled(m.translate(vec2(0.0, em * 0.3)).expand(em * 0.2), em * 1.6, Color32::from_black_alpha(40));
        pen.panel(ui, m, em * 1.4, 1.0);
        for (i, (glyph, say, ask)) in rows.iter().enumerate() {
            let r = boxed(m.min.x + em * 0.5, m.min.y + em * 0.5 + i as f32 * row, m.width() - em, row);
            let over = press(ui, ("row", i), r);
            let ink = if *ask { pen.bad(1.0) } else { pen.ink() };
            if over.hovered() || self.row == Some(i) || *ask {
                ui.painter().rect_filled(r, em, if *ask { pen.bad(0.16) } else { pen.main(0.20) });
            }
            pen.glyph(ui, glyph, pos2(r.min.x + em * 1.6, r.center().y), em * 1.4, ink);
            pen.text(ui, say, pos2(r.min.x + em * 3.1, r.center().y), em, r.width() - em * 3.6, ink, Align2::LEFT_CENTER, *ask);
            if over.clicked() {
                self.pick(i);
                ui.ctx().request_repaint();
            }
        }
        let top = m.min.y + em * 0.5 + rows.len() as f32 * row;
        let g = ui.ctx().fonts_mut(|f| f.layout(note.to_owned(), FontId::proportional(em * 0.88), pen.dim(), m.width() - em * 2.8));
        ui.painter().galley(pos2(m.min.x + em * 1.4, top + em * 0.45), g, pen.dim());
    }
}

fn count(n: usize) -> String {
    if n == 1 {
        "1 app open".into()
    } else {
        format!("{n} apps open")
    }
}

/// A list of `n` with `shown` in view from `first`: where the wheel over `r` takes it.
fn scrolled(ui: &egui::Ui, r: Rect, first: usize, n: usize, shown: usize) -> usize {
    let most = n.saturating_sub(shown);
    let over = ui.input(|i| i.pointer.hover_pos()).is_some_and(|p| r.contains(p));
    let steps: f32 = if over { ui.input(|i| i.events.iter().map(|e| if let egui::Event::MouseWheel { delta, .. } = e { delta.y.signum() } else { 0.0 }).sum()) } else { 0.0 };
    (first as f32 - steps).clamp(0.0, most as f32) as usize
}
