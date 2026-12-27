//! The launcher over the dock, and the menus: a window's, a pin's, a tray icon's, an app's in the launcher. What
//! is in a menu the host says (`system.read("menu")`), and it does what is picked.

use stillwater_egui::egui::{self, pos2, vec2, Align2, Color32, FontId, Pos2, Rect, Response, Sense, Stroke, StrokeKind, Vec2};
use stillwater_egui::color;

use crate::kit::{boxed, chevron, lit, Pen};
use crate::sys::{act, menus, part, spot, Item};

const ESCAPE: u32 = 0xff1b;

// ---- a menu -------------------------------------------------------------------------------------

// As the manifest says them to the host, which makes the menu's height of them.
const HEAD: f32 = 34.0;
const FOOT: f32 = 6.0;
const STRIP: f32 = 40.0;
const LINE: f32 = 26.0;
const RULE: f32 = 9.0;
pub const MENU_W: f32 = 250.0;

/// Between a label and its shortcut, and the widest an app's menu gets.
const GAP: f32 = 26.0;
const LEAD: f32 = 27.0;

/// The menu of something on the bar or in the launcher (`menu`), or one of the menus of the app in front, under its
/// title on the strip (`app-menu`): that has no header, and is as large as what is in it.
#[derive(Default)]
pub struct Menu {
    app: bool,
    /// The submenus gone into.
    pages: Vec<String>,
    /// The item the keys are on; the pointer moving takes it away.
    picked: Option<String>,
    /// The keys moved: bring it into view.
    follow: bool,
    size: Vec2,
}

/// The items on the page `here`: a separator is only between two others.
fn on_page<'a>(all: &'a [Item], here: &str) -> Vec<&'a Item> {
    let mut out: Vec<&Item> = Vec::new();
    for i in all.iter().skip(1).filter(|i| i.get("parent") == here) {
        if i.get("kind") != "separator" || out.last().is_some_and(|l| l.get("kind") != "separator") {
            out.push(i);
        }
    }
    if out.last().is_some_and(|l| l.get("kind") == "separator") {
        out.pop();
    }
    out
}

impl Menu {
    /// One of the app's in front.
    pub fn of_app() -> Self {
        Menu { app: true, ..Menu::default() }
    }
    fn part(&self) -> &'static str {
        if self.app { "app-menu" } else { "menu" }
    }
    /// What an app's menu came to (`fit-popout`).
    pub fn size(&self) -> Vec2 {
        self.size
    }
    /// Escape, or the arrow: a step back. False: there is none.
    pub fn back(&mut self) -> bool {
        let Some(left) = self.pages.pop() else { return false };
        if self.app {
            act("app-menu-leave", &left, 0.0);
        }
        self.picked = Some(left);
        self.follow = true;
        true
    }
    fn into(&mut self, id: String) {
        act(if self.app { "app-menu-open" } else { "menu-open" }, &id, 0.0);
        self.pages.push(id);
        self.picked = None;
    }
    fn pick(&mut self, i: &Item) {
        if i.on("submenu") { self.into(i.id.clone()) } else { act(self.part(), &i.id, 0.0) }
    }
    /// None: not a key of its. Some(false): it goes on to the host (Escape: closed; left and right: the title beside).
    pub fn key(&mut self, sym: u32) -> Option<bool> {
        const LEFT: u32 = 0xff51;
        const UP: u32 = 0xff52;
        const RIGHT: u32 = 0xff53;
        const DOWN: u32 = 0xff54;
        let all = part(self.part());
        let here = self.pages.last().cloned().unwrap_or_default();
        let items: Vec<&Item> = on_page(&all, &here).into_iter().filter(|i| i.on("enabled") && i.get("kind") != "separator").collect();
        let at = self.picked.as_ref().and_then(|p| items.iter().position(|i| i.id == *p));
        match sym {
            ESCAPE => Some(self.back()),
            LEFT => Some(self.back()),
            UP | DOWN if !items.is_empty() => {
                let n = items.len();
                let to = match (at, sym) {
                    (Some(k), DOWN) => (k + 1) % n,
                    (None, DOWN) => 0,
                    (Some(k), _) => (k + n - 1) % n,
                    (None, _) => n - 1,
                };
                self.picked = Some(items[to].id.clone());
                self.follow = true;
                Some(true)
            }
            RIGHT => match at.map(|k| items[k]).filter(|i| i.on("submenu")) {
                Some(i) => {
                    self.into(i.id.clone());
                    Some(true)
                }
                None => Some(false),
            },
            0xff0d | 0xff8d => {
                if let Some(k) = at {
                    self.pick(items[k]);
                }
                Some(true)
            }
            _ => None,
        }
    }
    pub fn moved(&mut self) {
        self.picked = None;
    }
    pub fn state(&self) -> String {
        let all = part(self.part());
        let on = self.picked.as_ref().and_then(|p| all.iter().find(|i| i.id == *p)).map_or("", |i| i.get("label"));
        format!("{} '{}' items {} page {} on '{on}'", self.part(), all.first().map_or("", |a| a.get("name")), all.len().saturating_sub(1), self.pages.len())
    }
    fn height(&self) -> f32 {
        let all = part("menu");
        let of = |kind: &str| all.iter().skip(1).filter(|i| i.get("parent").is_empty() && (i.get("kind") == kind)).count() as f32;
        let items = all.iter().skip(1).filter(|i| i.get("parent").is_empty()).count() as f32;
        HEAD + FOOT + if of("window") > 0.0 { STRIP } else { 0.0 } + of("separator") * RULE + (items - of("window") - of("separator")) * LINE
    }

    pub fn show(&mut self, ui: &mut egui::Ui, pen: &Pen) {
        let all = part(self.part());
        let Some(about) = all.first() else { return };
        self.pages.retain(|p| all.iter().any(|i| i.id == *p));
        ui.spacing_mut().item_spacing = vec2(0.0, 0.0); // as `height` and the host count it
        let page = self.pages.last().cloned();
        let here = page.clone().unwrap_or_default();
        let items = on_page(&all, &here);
        let title = page.as_ref().and_then(|p| all.iter().find(|i| i.id == *p));
        let bottom = ui.max_rect().max.y;
        let mut w = ui.available_width();
        if self.app {
            // As wide as its longest line, within the most there can be.
            let line = |i: &&Item| {
                let keys = if i.get("shortcut").is_empty() { 0.0 } else { GAP + pen.width(ui, i.get("shortcut"), 12.0) };
                LEAD + pen.width(ui, i.get("label"), 13.5) + keys + if i.on("submenu") { 24.0 } else { 12.0 }
            };
            let head = title.map_or(0.0, |t| 40.0 + pen.width(ui, t.get("label"), 13.5) * 1.1);
            w = items.iter().map(line).fold(head.max(150.0), f32::max).ceil().min(w);
        }
        let on = ui.painter().clone();
        let mut high = 0.0;
        if !self.app || title.is_some() {
            let (r, over) = ui.allocate_exact_size(vec2(w, HEAD), if title.is_some() { Sense::click() } else { Sense::hover() });
            high += HEAD;
            if let Some(t) = title {
                spot(ui, "menu/back", r);
                on.rect_filled(r.shrink2(vec2(0.0, 4.0)), 7.0, pen.shade(0.10 * lit(ui, &over)));
                chevron(&on, pos2(r.min.x + 12.0, r.center().y), -1.0, pen.ink());
                pen.say(&on, t.get("label"), pos2(r.min.x + 24.0, r.center().y), 13.5, w - 30.0, pen.ink(), Align2::LEFT_CENTER, true);
                if over.clicked() {
                    self.back();
                    self.picked = None;
                    pen.more.set(true);
                }
            } else {
                let hung = about.on("not-responding");
                pen.say(&on, about.get("name"), pos2(r.min.x + 8.0, r.center().y + 1.0), 12.5, w - if hung { 110.0 } else { 16.0 }, pen.dim(), Align2::LEFT_CENTER, true);
                if hung {
                    pen.say(&on, "Not responding", pos2(r.max.x - 8.0, r.center().y + 1.0), 11.5, 100.0, color(pen.p.error), Align2::RIGHT_CENTER, false);
                }
            }
        } else {
            ui.add_space(FOOT);
            high += FOOT;
        }
        // What can be done with the window: buttons in a row.
        let strip: Vec<&&Item> = items.iter().filter(|i| i.get("kind") == "window").collect();
        if !strip.is_empty() {
            let (r, _) = ui.allocate_exact_size(vec2(w, STRIP), Sense::hover());
            let each = (w - 8.0) / strip.len() as f32;
            for (k, i) in strip.iter().enumerate() {
                let b = boxed(r.min.x + 4.0 + each * k as f32, r.min.y + 2.0, each, 32.0).shrink2(vec2(2.0, 0.0));
                let can = i.on("enabled");
                let over = ui.interact(b, ui.scope_id().with(&i.id), if can { Sense::click() } else { Sense::hover() });
                spot(ui, &format!("menu/{}", i.get("label")), b);
                let hot = if !can { 0.0 } else if self.picked.as_ref() == Some(&i.id) { 1.0 } else { lit(ui, &over) };
                let shut = i.get("glyph") == "close";
                on.rect_filled(b, 8.0, pen.shade(0.08 + 0.06 * hot));
                if shut {
                    on.rect_filled(b, 8.0, color(pen.p.error).gamma_multiply(0.85 * hot));
                }
                pen.glyph(&on, i.get("glyph"), b.center(), 17.0, if !can { pen.shade(0.3) } else if shut && hot > 0.5 { color(pen.p.surface | 0xff00_0000) } else { pen.ink() });
                if over.clicked() {
                    act("menu", &i.id, 0.0);
                }
            }
        }
        let rows: Vec<&&Item> = items.iter().filter(|i| i.get("kind") != "window").collect();
        if rows.is_empty() && self.app {
            let (r, _) = ui.allocate_exact_size(vec2(w, LINE), Sense::hover());
            pen.text(ui.painter(), if about.on("reading") { "Reading…" } else { "Nothing in it" }, r.min.x + LEAD, r.center().y, 13.5, w - LEAD, pen.dim());
            high += LINE;
        }
        high += rows.iter().map(|i| if i.get("kind") == "separator" { RULE } else { LINE }).sum::<f32>() + FOOT;
        self.size = vec2(w, high);
        let mut into = None;
        let mut chosen = None;
        let room = (bottom - FOOT - ui.cursor().min.y).max(LINE);
        egui::ScrollArea::vertical().id_salt(("menu", &here)).max_height(room).max_width(w).auto_shrink([false, false]).scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysHidden).show(ui, |ui| {
            for i in rows {
                if i.get("kind") == "separator" {
                    ui.scope(|ui| {
                        ui.set_max_width(w);
                        pen.hairline(ui);
                    });
                    continue;
                }
                let can = i.on("enabled");
                let (r, over) = ui.allocate_exact_size(vec2(w, LINE), if can { Sense::click() } else { Sense::hover() });
                let keyed = self.picked.as_ref() == Some(&i.id);
                if keyed && self.follow {
                    ui.scroll_to_rect(r, None);
                }
                if !ui.is_rect_visible(r) {
                    continue;
                }
                spot(ui, &format!("menu/{}{}", i.get("label"), if self.app && i.on("submenu") { " >" } else { "" }), r);
                let (hot, risky, more) = (can && (keyed || (self.picked.is_none() && over.hovered())), i.on("confirm"), i.on("submenu"));
                if hot {
                    ui.painter().rect_filled(r, 7.0, if risky { color(pen.p.error) } else { pen.main(1.0) });
                }
                let ink = match (can, hot, risky) {
                    (false, ..) => pen.shade(0.35),
                    (_, true, true) => color(pen.p.surface | 0xff00_0000),
                    (_, true, _) => pen.on_main(),
                    (_, _, true) => color(pen.p.error),
                    _ => pen.ink(),
                };
                // A tick for what is on, else the item's own glyph; a switch that is off has neither.
                let mark = if i.on("on") { "check" } else if i.get("kind") == "toggle" { "" } else { i.get("glyph") };
                if !mark.is_empty() {
                    pen.glyph(ui.painter(), mark, pos2(r.min.x + 14.0, r.center().y), 15.0, ink);
                }
                let tail = if more { 24.0 } else { 8.0 };
                let short = if i.get("shortcut").is_empty() { 0.0 } else { pen.width(ui, i.get("shortcut"), 12.0) + 10.0 };
                pen.text(ui.painter(), i.get("label"), r.min.x + LEAD, r.center().y, 13.5, w - LEAD - tail - short, ink);
                pen.say(ui.painter(), i.get("shortcut"), pos2(r.max.x - tail, r.center().y), 12.0, w * 0.5, if hot || !can { ink } else { pen.dim() }, Align2::RIGHT_CENTER, false);
                if more {
                    chevron(ui.painter(), pos2(r.max.x - 12.0, r.center().y), 1.0, ink);
                }
                if over.clicked() {
                    if more { into = Some(i.id.clone()) } else { chosen = Some(i.id.clone()) }
                }
            }
        });
        self.follow = false;
        if let Some(id) = chosen {
            act(self.part(), &id, 0.0);
        }
        if let Some(id) = into {
            self.into(id);
            pen.more.set(true);
        }
    }
}

// ---- the launcher -------------------------------------------------------------------------------

const COLS: usize = 7;
const CELL: f32 = 96.0;
const FOUND: f32 = 48.0;

#[derive(Default)]
pub struct Launcher {
    query: String,
    /// Which of `ids` the keys are on.
    picked: Option<usize>,
    /// What can be picked, in order: what fits the query, or the favourites and then every app.
    ids: Vec<String>,
    first: usize,
    /// The keys moved: bring it into view.
    follow: bool,
    /// An app's menu was asked for, here: it is another app's until `menus()` changes.
    asked: Option<(u32, Pos2)>,
    menu: Option<(Menu, Pos2)>,
}

/// How well an app fits what is typed; less is better.
fn fit(app: &Item, q: &str) -> Option<u8> {
    let name = app.get("name").to_lowercase();
    let word = |s: &str| s.split(|c: char| !c.is_alphanumeric()).any(|w| w.starts_with(q));
    let generic = app.get("generic").to_lowercase();
    match () {
        () if name.starts_with(q) => Some(0),
        () if word(&name) => Some(1),
        () if name.contains(q) => Some(2),
        () if generic.starts_with(q) || word(&generic) => Some(3),
        () if q.chars().count() > 2 && word(&app.get("comment").to_lowercase()) => Some(4),
        () => None,
    }
}

impl Launcher {
    fn ask(&mut self, id: &str, at: Pos2) {
        act("menu-for", id, 0.0);
        self.asked = Some((menus(), at));
        self.menu = None;
    }
    pub fn state(&self) -> String {
        let apps = part("apps");
        let name = self.picked.and_then(|p| self.ids.get(p)).and_then(|id| apps.iter().find(|a| a.id == *id)).map_or("", |a| a.get("name"));
        format!("launcher apps {} pinned {} query '{}' shown {} picked '{name}' menu {}", apps.len(), self.first, self.query, self.ids.len(), self.menu.as_ref().map_or("none".into(), |m| m.0.state()))
    }
    /// A key the search field doesn't get. None: it does.
    pub fn key(&mut self, sym: u32, ctrl: bool) -> Option<bool> {
        if let Some((m, _)) = &mut self.menu {
            if sym == ESCAPE && !m.back() {
                self.menu = None;
            }
            return Some(true);
        }
        let searching = !self.query.trim().is_empty();
        let n = self.ids.len();
        let step = if searching { 1 } else { COLS };
        let now = self.picked;
        self.picked = match sym {
            ESCAPE if !self.query.is_empty() => {
                self.query.clear();
                None
            }
            ESCAPE => return Some(false),
            0xff0d | 0xff8d => {
                if let Some(id) = now.and_then(|p| self.ids.get(p)) {
                    act("launch", id, f32::from(u8::from(ctrl)));
                }
                now
            }
            _ if n == 0 => return None,
            0xff54 => Some(match now {
                None => 0,
                // From the favourites' last row to the apps under it.
                Some(p) if !searching && p < self.first => (p + step).min(self.first.max(p + 1)).min(n - 1),
                Some(p) => (p + step).min(n - 1),
            }),
            0xff52 => match now {
                Some(p) if searching => Some(p.saturating_sub(1)),
                Some(p) if p >= self.first && p - self.first < COLS => self.first.checked_sub(1),
                Some(p) => p.checked_sub(step),
                None => None,
            },
            0xff53 if !searching => Some(now.map_or(0, |p| p + 1).min(n - 1)),
            0xff51 if !searching => now.and_then(|p| p.checked_sub(1)),
            _ => return None,
        };
        self.follow = true;
        Some(true)
    }

    pub fn show(&mut self, ui: &mut egui::Ui, pen: &Pen) {
        let whole = ui.max_rect();
        let apps = part("apps");
        let w = ui.available_width();
        let (r, _) = ui.allocate_exact_size(vec2(w, 38.0), Sense::hover());
        spot(ui, "search", r);
        ui.painter().rect_filled(r, 19.0, pen.shade(0.09));
        pen.glyph(ui.painter(), "search", pos2(r.min.x + 21.0, r.center().y), 18.0, pen.dim());
        let was = self.query.clone();
        ui.visuals_mut().text_cursor.blink = false;
        ui.visuals_mut().text_cursor.stroke = Stroke::new(1.6, pen.main(1.0));
        ui.visuals_mut().selection.bg_fill = pen.main(0.35);
        let edit = egui::TextEdit::singleline(&mut self.query)
            .id(egui::Id::unique("launcher search"))
            .frame(egui::Frame::NONE)
            .margin(egui::Margin::ZERO)
            .font(FontId::proportional(15.0))
            .text_color(pen.ink())
            .hint_text(egui::RichText::new("Search").color(pen.dim()))
            .desired_width(w - 60.0);
        let edit = ui.put(Rect::from_min_max(pos2(r.min.x + 38.0, r.min.y + 10.0), pos2(r.max.x - 16.0, r.max.y - 6.0)), edit);
        if self.menu.is_some() { edit.surrender_focus() } else { edit.request_focus() }
        if self.query != was {
            self.picked = None;
            self.follow = true;
        }
        ui.add_space(8.0);

        let q = self.query.trim().to_lowercase();
        let mut order: Vec<&Item>;
        if q.is_empty() {
            order = apps.iter().filter(|a| !a.get("slot").is_empty()).collect();
            order.sort_by(|a, b| a.num("slot").total_cmp(&b.num("slot")));
            self.first = order.len();
            order.extend(apps.iter());
        } else {
            let mut v: Vec<(u8, &Item)> = apps.iter().filter_map(|a| fit(a, &q).map(|f| (f, a))).collect();
            v.sort_by(|(f, a), (g, b)| f.cmp(g).then(b.num("launches").total_cmp(&a.num("launches"))).then_with(|| a.get("name").cmp(b.get("name"))));
            order = v.into_iter().map(|(_, a)| a).collect();
            self.first = 0;
            self.picked = self.picked.or(if order.is_empty() { None } else { Some(0) });
        }
        self.ids = order.iter().map(|a| a.id.clone()).collect();

        let (mut launch, mut menu_of) = (None, None);
        let mut area = egui::ScrollArea::vertical().id_salt(q.is_empty()).max_height(ui.available_height()).auto_shrink([false, false]).scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysHidden);
        if self.menu.is_some() {
            area = area.scroll_source(egui::scroll_area::ScrollSource::NONE);
        }
        if self.query != was {
            area = area.vertical_scroll_offset(0.0);
        }
        area.show(ui, |ui| {
            let mut one = |ui: &mut egui::Ui, i: usize, over: &Response| {
                if self.follow && self.picked == Some(i) {
                    ui.scroll_to_rect(over.rect.expand(6.0), None);
                }
                if over.clicked() {
                    launch = Some(order[i].id.clone());
                }
                if over.secondary_clicked() {
                    menu_of = Some((order[i].id.clone(), over.interact_pointer_pos().unwrap_or(over.rect.center())));
                }
            };
            if !q.is_empty() {
                for (i, a) in order.iter().enumerate() {
                    let (r, over) = ui.allocate_exact_size(vec2(w, FOUND), Sense::click());
                    one(ui, i, &over);
                    if !ui.is_rect_visible(r) {
                        continue;
                    }
                    spot(ui, &format!("app/{}", a.get("name")), r);
                    let hot = self.picked == Some(i);
                    let p = ui.painter();
                    p.rect_filled(r, 11.0, if hot { pen.main(1.0) } else { pen.shade(0.07 * lit(ui, &over)) });
                    pen.app(p, a, pos2(r.min.x + 26.0, r.center().y), 32.0);
                    let about = if a.get("generic").is_empty() { a.get("comment") } else { a.get("generic") };
                    let up = if about.is_empty() { 0.0 } else { 8.0 };
                    pen.text(p, a.get("name"), r.min.x + 52.0, r.center().y - up, 14.0, w - 80.0, if hot { pen.on_main() } else { pen.ink() });
                    pen.text(p, about, r.min.x + 52.0, r.center().y + 9.0, 11.5, w - 80.0, if hot { pen.on_main().gamma_multiply(0.8) } else { pen.dim() });
                }
                if order.is_empty() {
                    let (r, _) = ui.allocate_exact_size(vec2(w, 160.0), Sense::hover());
                    pen.say(ui.painter(), "No results", r.center(), 15.0, w, pen.dim(), Align2::CENTER_CENTER, false);
                }
                return;
            }
            let each = w / COLS as f32;
            for (name, from, to) in [("Favourites", 0, self.first), ("All apps", self.first, order.len())] {
                if from == to {
                    continue;
                }
                pen.heading(ui, name);
                for row in (from..to).step_by(COLS) {
                    let (line, _) = ui.allocate_exact_size(vec2(w, CELL), Sense::hover());
                    let followed = self.follow && self.picked.is_some_and(|p| (row..row + COLS).contains(&p));
                    if !ui.is_rect_visible(line) && !followed {
                        continue;
                    }
                    for i in row..(row + COLS).min(to) {
                        let r = boxed(line.min.x + each * (i - row) as f32, line.min.y, each, CELL - 2.0);
                        let over = ui.interact(r, ui.scope_id().with(("app", i)), Sense::click());
                        one(ui, i, &over);
                        let a = order[i];
                        spot(ui, &format!("{}/{}", if i < self.first { "pinned" } else { "app" }, a.get("name")), r);
                        let p = ui.painter();
                        p.rect_filled(r.shrink(2.0), 14.0, if self.picked == Some(i) { pen.main(0.28) } else { pen.shade(0.08 * lit(ui, &over)) });
                        pen.app(p, a, pos2(r.center().x, r.min.y + 38.0), 50.0);
                        pen.say(p, a.get("name"), pos2(r.center().x, r.min.y + 77.0), 12.0, each - 10.0, pen.ink(), Align2::CENTER_CENTER, false);
                        if a.on("running") {
                            p.circle_filled(pos2(r.center().x, r.min.y + 88.5), 1.8, pen.main(1.0));
                        }
                    }
                }
            }
        });
        self.follow = false;
        if self.menu.is_none() {
            if let Some(id) = launch {
                act("launch", &id, 0.0);
            } else if let Some((id, at)) = menu_of {
                self.ask(&id, at);
            }
        }
        if let Some((_, at)) = self.asked.take_if(|a| a.0 != menus()) {
            self.menu = Some((Menu::default(), at));
        }
        // The app's menu, where it was asked for.
        let mut gone = false;
        if let Some((menu, at)) = &mut self.menu {
            let all = whole.expand(10.0);
            let behind = ui.interact(all, ui.scope_id().with("behind"), Sense::click_and_drag());
            let size = vec2(MENU_W, menu.height().min(all.height()));
            let r = Rect::from_min_size(pos2(at.x.min(all.max.x - size.x), at.y.min(all.max.y - size.y)), size);
            ui.interact(r, ui.scope_id().with("menu"), Sense::click_and_drag());
            let on = ui.painter();
            for i in 1..=6 {
                on.rect_filled(r.translate(vec2(0.0, 3.0)).expand(i as f32 * 1.5), 10.0 + i as f32 * 1.5, Color32::from_black_alpha(8));
            }
            on.rect_filled(r, 10.0, color(pen.p.surface | 0xff00_0000));
            on.rect_stroke(r, 10.0, Stroke::new(1.0, pen.shade(0.14)), StrokeKind::Inside);
            let mut inner = ui.new_child(egui::UiBuilder::new().max_rect(r.shrink2(vec2(6.0, 0.0))).id_salt("menu"));
            inner.set_clip_rect(r.intersect(ui.clip_rect()));
            menu.show(&mut inner, pen);
            gone = behind.clicked() || behind.secondary_clicked();
        }
        if gone {
            self.menu = None;
            pen.more.set(true);
        }
    }
}
