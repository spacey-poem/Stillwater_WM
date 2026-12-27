//! The launcher, the notifications and the menus: the popouts that need the apps, not the machine.
//!
//! The launcher is a pool: the pinned apps float on it as buoys, every app lies under them, and typing brings
//! up what fits. A menu is the same everywhere (an app's on the bar, a tray icon's, one of the launcher's, as
//! a sheet that rises in it): the host says what is in it (`system.read("menu")`) and does what is picked.

use super::*;
use stillwater_egui::egui::ScrollArea;

const COLS: usize = 5;
const HEAD: f32 = 74.0; // the menu's header (and foot), its strip, a row, a line: as the manifest says them to the host
const STRIP: f32 = 66.0;
const FOOT: f32 = 10.0;
const ROW: f32 = 40.0;
const LINE: f32 = 9.0;

fn scroll(name: &str, h: f32) -> ScrollArea {
    ScrollArea::vertical().id_salt(name).max_height(h).auto_shrink([false, false]).scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysHidden)
}

// ---- the launcher -------------------------------------------------------------------------------

#[derive(Default)]
pub struct Launcher {
    pub query: String,
    /// Which of `ids` the keys are on.
    picked: Option<usize>,
    /// What can be picked, in order: what fits the query, or the buoys and then every app.
    ids: Vec<String>,
    buoys: usize,
    /// The keys moved: bring it into view.
    follow: bool,
    /// The app a menu was asked for, and the menu's generation then: it is another app's until it changes.
    asked: Option<u32>,
    menu: Option<Menu>,
}

/// How well an app fits what is typed; less is better.
fn fit(app: &Item, q: &str) -> Option<u8> {
    let name = app.get("name").to_lowercase();
    let word = |s: &str| s.split(|c: char| !c.is_alphanumeric()).any(|w| w.starts_with(q));
    let generic = app.get("generic").to_lowercase();
    if name.starts_with(q) {
        Some(0)
    } else if word(&name) {
        Some(1)
    } else if name.contains(q) {
        Some(2)
    } else if word(&generic) || generic.starts_with(q) {
        Some(3)
    } else if q.chars().count() > 2 && word(&app.get("comment").to_lowercase()) {
        Some(4)
    } else {
        None
    }
}

fn found<'a>(apps: &'a [Item], query: &str) -> Vec<&'a Item> {
    let q = query.trim().to_lowercase();
    let mut v: Vec<(u8, &Item)> = apps.iter().filter_map(|a| fit(a, &q).map(|f| (f, a))).collect();
    v.sort_by(|(f, a), (g, b)| f.cmp(g).then(b.num("launches").total_cmp(&a.num("launches"))).then_with(|| a.get("name").cmp(b.get("name"))));
    v.into_iter().map(|(_, a)| a).collect()
}

impl Launcher {
    fn ask(&mut self, id: &str) {
        act("menu-for", id, 0.0);
        self.asked = Some(generation());
        self.menu = None;
    }
    /// A key the search field doesn't get. None: it does.
    pub fn key(&mut self, sym: u32, ctrl: bool) -> Option<bool> {
        const ESCAPE: u32 = 0xff1b;
        if let Some(m) = &mut self.menu {
            if sym == ESCAPE && !m.back() {
                self.menu = None;
            }
            return Some(true);
        }
        let searching = !self.query.trim().is_empty();
        let n = self.ids.len();
        let row = if searching { 1 } else { COLS };
        let last = n.saturating_sub(1);
        let to = |p: usize| Some(p.min(last));
        let now = self.picked;
        self.picked = match sym {
            ESCAPE if !self.query.is_empty() => {
                self.query.clear();
                None
            }
            ESCAPE => return Some(false),
            0xff0d | 0xff8d => {
                if let Some(id) = now.and_then(|p| self.ids.get(p)) {
                    act("launch", id, if ctrl { 1.0 } else { 0.0 });
                }
                now
            }
            0xff67 => {
                if let Some(id) = now.and_then(|p| self.ids.get(p)).cloned() {
                    self.ask(&id);
                }
                now
            }
            _ if n == 0 => return None,
            0xff54 => match now {
                None => Some(0),
                // From the buoys' last row to the apps under it.
                Some(p) if !searching && p < self.buoys => to((p + COLS).min(self.buoys.max(p + 1))),
                Some(p) => to(p + row),
            },
            0xff52 => match now {
                Some(p) if p < row && searching => to(0),
                Some(p) if !searching && p >= self.buoys && p - self.buoys < COLS => self.buoys.checked_sub(1),
                Some(p) => p.checked_sub(row),
                None => None,
            },
            0xff53 if !searching => to(now.map_or(0, |p| p + 1)),
            0xff51 if !searching => now.and_then(|p| p.checked_sub(1)),
            _ => return None,
        };
        self.follow = true;
        Some(true)
    }

    pub fn state(&self) -> String {
        let apps = part("apps");
        let name = |i: usize| apps.iter().find(|a| self.ids.get(i) == Some(&a.id)).map_or("", |a| a.get("name")).to_owned();
        format!(
            "launcher apps {} pinned {} query '{}' shown {} picked '{}' sheet {}",
            apps.len(),
            self.buoys,
            self.query,
            self.ids.len(),
            self.picked.map(name).unwrap_or_default(),
            self.menu.as_ref().map_or("none".into(), Menu::state)
        )
    }

    pub fn show(&mut self, ui: &mut egui::Ui, pen: &Pen) {
        let whole = ui.max_rect().expand(PAD);
        let apps = part("apps");
        let w = ui.available_width();
        // The field, over a wave that runs higher as you type.
        let (r, _) = ui.allocate_exact_size(vec2(w, 46.0), Sense::hover());
        power(ui, pen, pos2(r.max.x - 23.0, r.center().y), 23.0);
        let r = Rect::from_min_max(r.min, pos2(r.max.x - 56.0, r.max.y));
        spot(ui, "search", r);
        ui.painter().rect_filled(r, 23.0, pen.field(0.6));
        let typed = ui.ctx().animate_bool_with_time(ui.scope_id().with("typed"), !self.query.is_empty(), 0.4);
        fill(ui.painter(), r, 23.0, 0.22 + 0.10 * typed, 1.0 + 2.5 * typed, self.query.len() as f32 * 1.7, pen.main(0.30), pen.main(0.16));
        pen.glyph(ui, "search", pos2(r.min.x + 25.0, r.center().y), 20.0, pen.main(1.0));
        let was = self.query.clone();
        let field = Rect::from_min_max(pos2(r.min.x + 46.0, r.min.y + 13.0), pos2(r.max.x - 16.0, r.max.y - 7.0));
        ui.visuals_mut().text_cursor.blink = false;
        ui.visuals_mut().text_cursor.stroke = Stroke::new(2.0, pen.main(1.0));
        ui.visuals_mut().selection.bg_fill = pen.main(0.35);
        let edit = egui::TextEdit::singleline(&mut self.query)
            .id(egui::Id::unique("launcher search"))
            .frame(egui::Frame::NONE)
            .margin(egui::Margin::ZERO)
            .font(FontId::proportional(16.0))
            .text_color(pen.ink())
            .hint_text(egui::RichText::new("Search apps").color(pen.dim()))
            .desired_width(field.width());
        let edit = ui.put(field, edit);
        if self.menu.is_some() {
            edit.surrender_focus();
        } else {
            edit.request_focus();
        }
        if self.query != was {
            self.picked = None;
            self.follow = true;
        }
        ui.add_space(8.0);

        let searching = !self.query.trim().is_empty();
        let mut order: Vec<&Item> = Vec::new();
        if searching {
            order = found(&apps, &self.query);
            self.buoys = 0;
            if self.picked.is_none() && !order.is_empty() {
                self.picked = Some(0);
            }
        } else {
            let mut slots: Vec<&Item> = apps.iter().filter(|a| !a.get("slot").is_empty()).collect();
            slots.sort_by(|a, b| a.num("slot").total_cmp(&b.num("slot")));
            self.buoys = slots.len();
            order.extend(slots);
            order.extend(apps.iter());
        }
        self.ids = order.iter().map(|a| a.id.clone()).collect();
        let mut menu_of = None;
        let mut launch = None;
        let mut area = scroll(if searching { "found" } else { "apps" }, ui.available_height() + PAD);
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
                    menu_of = Some(order[i].id.clone());
                }
            };
            if searching {
                for (i, a) in order.iter().enumerate() {
                    let (r, over) = ui.allocate_exact_size(vec2(w, 54.0), Sense::click());
                    one(ui, i, &over);
                    if !ui.is_rect_visible(r) {
                        continue;
                    }
                    spot(ui, &format!("app/{}", a.get("name")), r);
                    let k = ui.ctx().animate_bool_with_time(over.id.with("k"), self.picked == Some(i), 0.14);
                    ui.painter().rect_filled(r.shrink2(vec2(0.0, 1.0)), 18.0, pen.main(0.20 * k + if over.hovered() { 0.08 } else { 0.0 }));
                    pen.app_of(ui, a, pos2(r.min.x + 29.0, r.center().y), 36.0);
                    let about = if a.get("generic").is_empty() { a.get("comment") } else { a.get("generic") };
                    let y = if about.is_empty() { r.center().y } else { r.center().y - 9.0 };
                    pen.text(ui, a.get("name"), pos2(r.min.x + 58.0, y), 15.0, w - 90.0, pen.ink(), Align2::LEFT_CENTER);
                    pen.text(ui, about, pos2(r.min.x + 58.0, r.center().y + 11.0), 12.0, w - 90.0, pen.dim(), Align2::LEFT_CENTER);
                    if a.on("running") {
                        ui.painter().circle_filled(pos2(r.max.x - 16.0, r.center().y), 3.5, pen.main(1.0));
                    }
                }
                if order.is_empty() {
                    let (r, _) = ui.allocate_exact_size(vec2(w, 140.0), Sense::hover());
                    pen.glyph(ui, "waves", pos2(r.center().x, r.center().y - 14.0), 34.0, pen.main(0.6));
                    pen.text(ui, "Nothing by that name", pos2(r.center().x, r.center().y + 22.0), 14.0, w, pen.dim(), Align2::CENTER_CENTER);
                }
                ui.add_space(PAD);
                return;
            }
            let each = w / COLS as f32;
            // The buoys, on their own water; every second one rides a little lower.
            if self.buoys > 0 {
                let rows = self.buoys.div_ceil(COLS);
                let (sea, _) = ui.allocate_exact_size(vec2(w, rows as f32 * 98.0 + 12.0), Sense::hover());
                fill(ui.painter(), sea, 22.0, 0.80, 4.0, 1.0, pen.main(0.20), pen.main(0.05));
                fill(ui.painter(), sea, 22.0, 0.42, 4.0, 3.0, pen.main(0.16), pen.main(0.05));
                for i in 0..self.buoys {
                    let (row, col) = (i / COLS, i % COLS);
                    let count = (self.buoys - row * COLS).min(COLS);
                    let left = sea.min.x + (w - each * count as f32) / 2.0;
                    let r = boxed(left + each * col as f32, sea.min.y + 4.0 + 98.0 * row as f32 + if col % 2 == 1 { 8.0 } else { 0.0 }, each, 94.0);
                    let over = ui.interact(r, ui.scope_id().with(("buoy", i)), Sense::click());
                    one(ui, i, &over);
                    let a = order[i];
                    spot(ui, &format!("pinned/{}", a.get("name")), r);
                    let up = ui.ctx().animate_bool_with_time(over.id.with("h"), over.hovered() || self.picked == Some(i), 0.16);
                    let c = pos2(r.center().x, r.min.y + 36.0 - 4.0 * up);
                    ui.painter().circle_filled(c, 30.0, pen.main(0.14 + 0.14 * up));
                    ui.painter().circle_stroke(c, 30.0, Stroke::new(1.0 + up, pen.main(0.30 + 0.6 * up)));
                    pen.app_of(ui, a, c, 38.0);
                    pen.text(ui, a.get("name"), pos2(r.center().x, r.min.y + 78.0), 12.0, each - 8.0, pen.ink(), Align2::CENTER_CENTER);
                    if a.on("running") || a.get("slot-kind") == "new" {
                        ui.painter().circle_filled(pos2(c.x + 22.0, c.y - 22.0), 4.0, pen.main(if a.on("running") { 1.0 } else { 0.5 }));
                    }
                }
                ui.add_space(8.0);
            }
            pen.heading(ui, "Every app");
            for row in 0..apps.len().div_ceil(COLS) {
                let (line, _) = ui.allocate_exact_size(vec2(w, 88.0), Sense::hover());
                let first = self.buoys + row * COLS;
                let followed = self.follow && self.picked.is_some_and(|p| (first..first + COLS).contains(&p));
                if !ui.is_rect_visible(line) && !followed {
                    continue;
                }
                for i in first..(first + COLS).min(order.len()) {
                    let r = boxed(line.min.x + each * (i - first) as f32, line.min.y, each, 86.0);
                    let over = ui.interact(r, ui.scope_id().with(("app", i)), Sense::click());
                    one(ui, i, &over);
                    let a = order[i];
                    spot(ui, &format!("app/{}", a.get("name")), r);
                    let k = ui.ctx().animate_bool_with_time(over.id.with("h"), over.hovered() || self.picked == Some(i), 0.12);
                    ui.painter().rect_filled(r.shrink(2.0), 18.0, pen.main(0.15 * k));
                    pen.app_of(ui, a, pos2(r.center().x, r.min.y + 33.0 - 2.0 * k), 40.0);
                    pen.text(ui, a.get("name"), pos2(r.center().x, r.min.y + 70.0), 12.0, each - 8.0, pen.ink(), Align2::CENTER_CENTER);
                    if a.on("running") {
                        ui.painter().circle_filled(pos2(r.center().x, r.min.y + 81.0), 2.0, pen.main(1.0));
                    }
                }
            }
            ui.add_space(PAD);
        });
        self.follow = false;
        if self.menu.is_none() {
            if let Some(id) = launch {
                act("launch", &id, 0.0);
            } else if let Some(id) = menu_of {
                self.ask(&id);
            }
        }
        if self.asked.is_some_and(|g| g != generation()) {
            self.asked = None;
            self.menu = Some(Menu::default());
        }
        // The app's menu rises over it.
        if let Some(menu) = &mut self.menu {
            let up = menu.rise(pen);
            let behind = ui.interact(whole, ui.scope_id().with("behind"), Sense::click_and_drag());
            ui.painter().with_clip_rect(whole).rect_filled(whole, 0.0, Color32::from_black_alpha((110.0 * up) as u8));
            let h = menu.height().min(whole.height() - 70.0);
            let sheet = boxed(whole.min.x + 8.0, whole.max.y - (h + 8.0) * up, whole.width() - 16.0, h);
            ui.interact(sheet, ui.scope_id().with("sheet"), Sense::click_and_drag());
            let on = ui.painter().with_clip_rect(whole);
            on.rect_filled(sheet, 24.0, color(pen.p.surface | 0xff00_0000));
            on.rect_filled(sheet, 24.0, pen.main(0.10));
            on.rect_stroke(sheet, 24.0, Stroke::new(1.0, pen.main(0.35)), egui::StrokeKind::Inside);
            let mut inner = ui.new_child(egui::UiBuilder::new().max_rect(sheet.shrink2(vec2(10.0, 0.0))).id_salt("menu"));
            inner.set_clip_rect(sheet.intersect(whole));
            menu.show(&mut inner, pen);
            if behind.clicked() || behind.secondary_clicked() {
                self.menu = None;
                pen.more.set(true);
            }
        }
    }
}

// ---- a menu -------------------------------------------------------------------------------------

pub struct Menu {
    /// The submenus gone into.
    pages: Vec<String>,
    born: f64,
}

impl Default for Menu {
    fn default() -> Self {
        Menu { pages: Vec::new(), born: seconds() }
    }
}

impl Menu {
    /// Escape, or the arrow: a step back. False: there is none.
    pub fn back(&mut self) -> bool {
        self.pages.pop().is_some()
    }
    pub fn state(&self) -> String {
        let all = part("menu");
        format!(
            "menu '{}' items {} page {}",
            all.first().map_or("", |a| a.get("name")),
            all.len().saturating_sub(1),
            self.pages.len()
        )
    }
    fn rise(&self, pen: &Pen) -> f32 {
        let t = ((seconds() - self.born) / 0.22).clamp(0.0, 1.0) as f32;
        if t < 1.0 {
            pen.more.set(true);
        }
        1.0 - (1.0 - t).powi(3)
    }
    fn height(&self) -> f32 {
        let all = part("menu");
        let mut h = HEAD + FOOT;
        let mut strip = false;
        for i in all.iter().skip(1).filter(|i| i.get("parent").is_empty()) {
            match i.get("kind") {
                "window" => strip = true,
                "separator" => h += LINE,
                _ => h += ROW,
            }
        }
        h + if strip { STRIP } else { 0.0 }
    }

    pub fn show(&mut self, ui: &mut egui::Ui, pen: &Pen) {
        let all = part("menu");
        let Some(about) = all.first() else { return };
        self.pages.retain(|p| all.iter().any(|i| i.id == *p));
        let w = ui.available_width();
        let space = ui.max_rect();
        ui.spacing_mut().item_spacing = vec2(0.0, 0.0);
        // Whose it is, or the submenu gone into.
        let (r, over) = ui.allocate_exact_size(vec2(w, HEAD), if self.pages.is_empty() { Sense::hover() } else { Sense::click() });
        let page = self.pages.last().cloned();
        if let Some(p) = page.as_ref().and_then(|p| all.iter().find(|i| i.id == *p)) {
            spot(ui, "menu/back", r);
            let c = pos2(r.min.x + 20.0, r.center().y);
            ui.painter().circle_filled(c, 16.0, pen.main(if over.hovered() { 0.26 } else { 0.14 }));
            ui.painter().line(vec![pos2(c.x + 2.5, c.y - 5.5), pos2(c.x - 3.0, c.y), pos2(c.x + 2.5, c.y + 5.5)], Stroke::new(2.0, pen.ink()));
            pen.text(ui, p.get("label"), pos2(r.min.x + 48.0, r.center().y), 16.0, w - 60.0, pen.ink(), Align2::LEFT_CENTER);
            if over.clicked() {
                self.pages.pop();
                pen.more.set(true);
            }
        } else {
            let left = if about.get("name").is_empty() { 8.0 } else { 54.0 };
            pen.app_of(ui, about, pos2(r.min.x + 26.0, r.center().y), 38.0);
            let hung = about.on("not-responding");
            let sub = if hung { "Not responding" } else { about.get("subtitle") };
            pen.text(ui, about.get("name"), pos2(r.min.x + left, r.center().y - if sub.is_empty() { 0.0 } else { 9.0 }), 16.0, w - left - 6.0, pen.ink(), Align2::LEFT_CENTER);
            pen.text(ui, sub, pos2(r.min.x + left, r.center().y + 12.0), 12.0, w - left - 6.0, if hung { color(pen.p.error) } else { pen.dim() }, Align2::LEFT_CENTER);
        }
        let here = page.unwrap_or_default();
        let items: Vec<&Item> = all.iter().skip(1).filter(|i| i.get("parent") == here).collect();
        // What can be done with the window: drops in a row.
        let strip: Vec<&&Item> = items.iter().filter(|i| i.get("kind") == "window").collect();
        if !strip.is_empty() {
            let (r, _) = ui.allocate_exact_size(vec2(w, STRIP), Sense::hover());
            let each = w / strip.len() as f32;
            for (k, i) in strip.iter().enumerate() {
                let b = boxed(r.min.x + each * k as f32, r.min.y, each, STRIP - 4.0);
                let can = i.on("enabled");
                let over = ui.interact(b, ui.scope_id().with(&i.id), if can { Sense::click() } else { Sense::hover() });
                spot(ui, &format!("menu/{}", i.get("label")), b);
                let h = ui.ctx().animate_bool_with_time(over.id.with("h"), over.hovered() && can, 0.12);
                let c = pos2(b.center().x, b.min.y + 20.0);
                let shut = i.get("glyph") == "close";
                let main = if shut { color(pen.p.error) } else { pen.main(1.0) };
                ui.painter().circle_filled(c, 18.0 + 1.5 * h, main.gamma_multiply(0.14 + 0.16 * h));
                pen.glyph(ui, i.get("glyph"), c, 19.0, if can { main } else { pen.dim().gamma_multiply(0.4) });
                pen.text(ui, i.get("label"), pos2(c.x, b.min.y + 50.0), 12.0, each - 4.0, if can { pen.ink() } else { pen.dim().gamma_multiply(0.5) }, Align2::CENTER_CENTER);
                if over.clicked() {
                    act("menu", &i.id, 0.0);
                }
            }
        }
        let room = (space.max.y - ui.cursor().min.y).max(ROW);
        let mut into = None;
        scroll("menu", room).id_salt(("menu", &here)).show(ui, |ui| {
            for i in items.iter().filter(|i| i.get("kind") != "window") {
                if i.get("kind") == "separator" {
                    let (r, _) = ui.allocate_exact_size(vec2(w, LINE), Sense::hover());
                    ui.painter().line_segment([pos2(r.min.x + 12.0, r.center().y), pos2(r.max.x - 12.0, r.center().y)], Stroke::new(1.0, pen.dim().gamma_multiply(0.3)));
                    continue;
                }
                let can = i.on("enabled");
                let (r, over) = ui.allocate_exact_size(vec2(w, ROW), if can { Sense::click() } else { Sense::hover() });
                if !ui.is_rect_visible(r) {
                    continue;
                }
                spot(ui, &format!("menu/{}", i.get("label")), r);
                let h = ui.ctx().animate_bool_with_time(over.id.with("h"), over.hovered() && can, 0.10);
                let risky = i.on("confirm");
                let ink = if !can { pen.dim().gamma_multiply(0.5) } else if risky { color(pen.p.error) } else { pen.ink() };
                ui.painter().rect_filled(r.shrink2(vec2(0.0, 1.0)), 14.0, if risky { color(pen.p.error).gamma_multiply(0.12 * h) } else { pen.main(0.13 * h) });
                let left = if i.get("glyph").is_empty() { 14.0 } else { 44.0 };
                if left > 20.0 {
                    pen.glyph(ui, i.get("glyph"), pos2(r.min.x + 24.0, r.center().y), 19.0, if risky { ink } else { pen.main(if can { 1.0 } else { 0.4 }) });
                }
                let (toggle, more) = (i.get("kind") == "toggle", i.on("submenu"));
                let tail = if toggle { 56.0 } else if more { 30.0 } else { 10.0 };
                pen.text(ui, i.get("label"), pos2(r.min.x + left, r.center().y), 14.0, w - left - tail, ink, Align2::LEFT_CENTER);
                if !i.get("shortcut").is_empty() && !toggle {
                    pen.text(ui, i.get("shortcut"), pos2(r.max.x - tail, r.center().y), 12.0, w * 0.4, pen.dim(), Align2::RIGHT_CENTER);
                }
                if toggle {
                    let k = ui.ctx().animate_bool_with_time(over.id.with("on"), i.on("on"), 0.16);
                    let pool = Rect::from_center_size(pos2(r.max.x - 28.0, r.center().y), vec2(38.0, 22.0));
                    ui.painter().rect_filled(pool, 11.0, pen.field(0.9));
                    ui.painter().rect_filled(pool, 11.0, pen.main(0.85 * k));
                    ui.painter().circle_filled(pos2(pool.min.x + 11.0 + 16.0 * k, pool.center().y), 7.5, if k > 0.5 { color(pen.p.on_primary) } else { pen.dim() });
                } else if more {
                    let c = pos2(r.max.x - 18.0, r.center().y);
                    ui.painter().line(vec![pos2(c.x - 2.5, c.y - 5.0), pos2(c.x + 2.5, c.y), pos2(c.x - 2.5, c.y + 5.0)], Stroke::new(1.8, pen.dim()));
                } else if i.on("on") {
                    ui.painter().circle_filled(pos2(r.max.x - 14.0, r.center().y), 4.0, pen.main(1.0));
                }
                if over.clicked() {
                    if more {
                        into = Some(i.id.clone());
                    } else {
                        // (One that loses work: the host asks, on a card of its own.)
                        act("menu", &i.id, 0.0);
                    }
                }
            }
        });
        if let Some(id) = into {
            act("menu-open", &id, 0.0);
            self.pages.push(id);
            pen.more.set(true);
        }
    }
}

// ---- the notifications --------------------------------------------------------------------------

pub fn notes_state() -> String {
    let all = part("notifications");
    format!("notifications {} dnd {}", all.iter().filter(|n| n.id != "settings").count(), all.iter().any(|n| n.id == "settings" && n.on("do-not-disturb")))
}

pub fn notes(ui: &mut egui::Ui, pen: &Pen, open: &mut Vec<String>) {
    let all = part("notifications");
    let quiet = is_on("do-not-disturb", all.iter().any(|n| n.id == "settings" && n.on("do-not-disturb")));
    let any = all.iter().any(|n| n.id != "settings");
    let w = ui.available_width();
    let (r, _) = ui.allocate_exact_size(vec2(w, 40.0), Sense::hover());
    pen.text(ui, "Notifications", pos2(r.min.x + 2.0, r.center().y), 19.0, w - 160.0, pen.ink(), Align2::LEFT_CENTER);
    let bell = Rect::from_center_size(pos2(r.max.x - 18.0, r.center().y), vec2(36.0, 36.0));
    let over = ui.interact(bell, ui.scope_id().with("dnd"), Sense::click());
    spot(ui, "do-not-disturb", bell);
    ui.painter().circle_filled(bell.center(), 18.0, if quiet { pen.main(0.9) } else { pen.main(if over.hovered() { 0.24 } else { 0.10 }) });
    pen.glyph(ui, if quiet { "notifications_off" } else { "notifications" }, bell.center(), 19.0, if quiet { color(pen.p.on_primary) } else { pen.ink() });
    if over.clicked() {
        switch("do-not-disturb", "do-not-disturb", "", !quiet);
    }
    if any {
        let c = boxed(r.max.x - 128.0, r.center().y - 16.0, 82.0, 32.0);
        let over = ui.interact(c, ui.scope_id().with("clear"), Sense::click());
        spot(ui, "clear", c);
        ui.painter().rect_filled(c, 16.0, pen.main(if over.hovered() { 0.24 } else { 0.10 }));
        pen.text(ui, "Clear all", c.center(), 13.0, 78.0, pen.main(1.0), Align2::CENTER_CENTER);
        if over.clicked() {
            act("notes-clear", "", 0.0);
        }
    }
    if quiet {
        let (r, _) = ui.allocate_exact_size(vec2(w, 22.0), Sense::hover());
        pen.text(ui, "Do not disturb: they come here without a sound", pos2(r.min.x + 2.0, r.center().y), 12.0, w, pen.dim(), Align2::LEFT_CENTER);
    }
    if !any {
        // Still water.
        let (r, _) = ui.allocate_exact_size(vec2(w, ui.available_height()), Sense::hover());
        let sea = Rect::from_min_max(pos2(r.min.x - PAD, r.min.y), r.max + vec2(PAD, PAD));
        fill(ui.painter(), sea, 0.0, 0.40, 3.0, 0.5, pen.main(0.18), pen.main(0.03));
        fill(ui.painter(), sea, 0.0, 0.30, 3.0, 2.5, pen.main(0.18), pen.main(0.03));
        pen.glyph(ui, "sailing", pos2(r.center().x, sea.max.y - sea.height() * 0.40 - 16.0), 44.0, pen.main(0.9));
        pen.text(ui, "All calm", pos2(r.center().x, r.min.y + r.height() * 0.28), 17.0, w, pen.ink(), Align2::CENTER_CENTER);
        return;
    }
    ui.add_space(6.0);
    let now = day_text(today());
    let before = day_text(today() - 1);
    let mut day = String::new();
    scroll("notes", ui.available_height() + PAD).show(ui, |ui| {
        for n in all.iter().filter(|n| n.id != "settings") {
            if n.get("day") != day {
                day = n.get("day").to_owned();
                let said = if day == now { "Today" } else if day == before { "Yesterday" } else { &day };
                pen.heading(ui, said);
            }
            note(ui, pen, n, open);
            ui.add_space(6.0);
        }
        ui.add_space(PAD);
    });
}

fn day_text(d: i64) -> String {
    let (y, m, d) = date_of(d);
    format!("{y:04}-{m:02}-{d:02}")
}

fn note(ui: &mut egui::Ui, pen: &Pen, n: &Item, open: &mut Vec<String>) {
    let w = ui.available_width();
    let whole = open.contains(&n.id);
    let picture = (!n.get("image").is_empty()).then(|| format!("note {}", n.get("image")));
    let side = if picture.is_some() { 62.0 } else { 0.0 };
    let wide = w - 28.0 - if side > 0.0 { side + 10.0 } else { 0.0 };
    let body = |lines: usize| {
        let mut job = egui::text::LayoutJob::simple(n.get("body").to_owned(), FontId::proportional(13.0), pen.dim(), wide);
        job.wrap.max_rows = lines;
        job.wrap.overflow_character = Some('…');
        ui.ctx().fonts_mut(|f| f.layout_job(job))
    };
    let text = (!n.get("body").is_empty()).then(|| body(if whole { 14 } else { 3 }));
    let cut = text.as_ref().is_some_and(|t| t.elided) || whole;
    let actions: Vec<&str> = (0..8).map(|k| n.get(["action-0", "action-1", "action-2", "action-3", "action-4", "action-5", "action-6", "action-7"][k])).take_while(|a| !a.is_empty()).collect();
    let mut inner = 52.0 + text.as_ref().map_or(0.0, |t| t.size().y + 4.0);
    if side > 0.0 {
        inner = inner.max(28.0 + side);
    }
    let h = 10.0 + inner + if actions.is_empty() { 4.0 } else { 44.0 };
    let (r, over) = ui.allocate_exact_size(vec2(w, h), Sense::click());
    if !ui.is_rect_visible(r) {
        return;
    }
    let title = if n.get("title").is_empty() { n.get("app") } else { n.get("title") };
    spot(ui, &format!("note/{title}"), r);
    let critical = n.get("urgency") == "critical";
    let near = over.contains_pointer();
    let lit = ui.ctx().animate_bool_with_time(over.id.with("h"), near, 0.14);
    let on = ui.painter().clone();
    on.rect_filled(r, 20.0, pen.field(0.45));
    on.rect_filled(r, 20.0, pen.main(0.08 * lit));
    if critical {
        on.rect_stroke(r, 20.0, Stroke::new(1.5, color(pen.p.error)), egui::StrokeKind::Inside);
    }
    let head = r.min.y + 20.0;
    if n.get("icon").is_empty() {
        pen.glyph(ui, "notifications", pos2(r.min.x + 22.0, head), 16.0, pen.main(1.0));
    } else {
        pen.app(ui, n.get("icon"), pos2(r.min.x + 22.0, head), 18.0);
    }
    pen.text(ui, n.get("app"), pos2(r.min.x + 37.0, head), 12.0, w - 130.0, pen.dim(), Align2::LEFT_CENTER);
    let x = Rect::from_center_size(pos2(r.max.x - 20.0, head), vec2(28.0, 28.0));
    // It goes away by the cross that takes the time's place.
    if near {
        let shut = ui.interact(x, ui.scope_id().with(("x", &n.id)), Sense::click());
        on.circle_filled(x.center(), 12.0, pen.main(if shut.hovered() { 0.30 } else { 0.14 }));
        for d in [-1.0, 1.0] {
            on.line_segment([x.center() + vec2(-4.0, -4.0 * d), x.center() + vec2(4.0, 4.0 * d)], Stroke::new(1.8, pen.ink()));
        }
        if shut.clicked() {
            act("note-dismiss", &n.id, 0.0);
        }
    } else {
        pen.text(ui, n.get("time"), pos2(r.max.x - 14.0, head), 12.0, 70.0, pen.dim(), Align2::RIGHT_CENTER);
    }
    spot(ui, &format!("dismiss/{title}"), x);
    pen.text(ui, title, pos2(r.min.x + 14.0, head + 24.0), 14.5, wide, pen.ink(), Align2::LEFT_CENTER);
    if let Some(t) = text {
        on.galley(pos2(r.min.x + 14.0, head + 37.0), t, pen.dim());
    }
    if let Some(name) = picture {
        SEEN.with(|s| {
            if s.borrow_mut().insert(name.clone()) {
                egui_picture(&name, system::cover(&format!("note:{}", n.id)));
            }
        });
        let at = boxed(r.max.x - 14.0 - side, head + 14.0, side, side);
        on.add(Picture::new(name).round(14.0).at(at));
    }
    let mut left = r.min.x + 12.0;
    for (k, a) in actions.iter().enumerate() {
        let wide = (pen.width(ui, a, 13.0) + 26.0).min(160.0);
        if left + wide > r.max.x - 10.0 {
            break;
        }
        let b = boxed(left, r.max.y - 42.0, wide, 32.0);
        left += wide + 6.0;
        let over = ui.interact(b, ui.scope_id().with(("a", &n.id, k)), Sense::click());
        spot(ui, &format!("action/{a}"), b);
        on.rect_filled(b, 16.0, pen.main(if over.hovered() { 0.34 } else { 0.18 }));
        pen.text(ui, a, b.center(), 13.0, wide - 12.0, pen.ink(), Align2::CENTER_CENTER);
        if over.clicked() {
            act("note-action", &n.id, k as f32);
        }
    }
    if over.clicked() {
        if n.on("opens") {
            act("note-open", &n.id, 0.0);
        } else if cut {
            if whole {
                open.retain(|i| *i != n.id);
            } else {
                open.push(n.id.clone());
            }
            pen.more.set(true);
        }
    }
}
