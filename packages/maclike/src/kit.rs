//! What the panels are made of: groups on the glass, round switches, thick sliders, plain rows.

use std::cell::Cell;

use stillwater_egui::egui::{self, pos2, vec2, Align2, Color32, FontFamily, FontId, Pos2, Rect, Response, Sense, Stroke, StrokeKind};
use stillwater_egui::{color, Picture};

use crate::faded;
use crate::stillwater::plugin::theme;
use crate::sys::{spot, Item};

pub const ROW: f32 = 40.0;

pub fn boxed(x: f32, y: f32, w: f32, h: f32) -> Rect {
    Rect::from_min_size(pos2(x, y), vec2(w, h))
}

pub struct Pen {
    pub p: theme::Palette,
    pub dark: bool,
    /// Something still moves: another frame.
    pub more: Cell<bool>,
}

impl Pen {
    pub fn now() -> Self {
        Pen { p: theme::current_palette(), dark: theme::is_dark(), more: Cell::new(false) }
    }
    pub fn ink(&self) -> Color32 {
        color(self.p.on_surface)
    }
    pub fn dim(&self) -> Color32 {
        color(self.p.on_surface_variant)
    }
    pub fn shade(&self, a: f32) -> Color32 {
        faded(self.p.on_surface, a)
    }
    pub fn main(&self, a: f32) -> Color32 {
        faded(self.p.primary, a)
    }
    pub fn on_main(&self) -> Color32 {
        color(self.p.on_primary)
    }
    /// A group: a paler pane on the glass.
    pub fn group(&self, on: &egui::Painter, r: Rect) {
        on.rect_filled(r, 14.0, if self.dark { Color32::from_white_alpha(18) } else { Color32::from_white_alpha(120) });
        on.rect_stroke(r, 14.0, Stroke::new(1.0, self.shade(0.06)), StrokeKind::Inside);
    }
    pub fn glyph(&self, on: &egui::Painter, name: &str, at: Pos2, side: f32, ink: Color32) {
        on.add(Picture::glyph(name, ink).at(Rect::from_center_size(at, vec2(side, side))));
    }
    /// An app's icon, or its first letter on a tile.
    pub fn app(&self, on: &egui::Painter, app: &Item, at: Pos2, side: f32) {
        let r = Rect::from_center_size(at, vec2(side, side));
        if !app.get("icon").is_empty() {
            on.add(Picture::new(app.get("icon")).at(r));
        } else if let Some(c) = app.get("name").chars().find(|c| c.is_alphanumeric()) {
            on.rect_filled(r.shrink(side * 0.06), side * 0.24, self.main(0.8));
            self.say(on, &c.to_uppercase().to_string(), at, side * 0.46, side, self.on_main(), Align2::CENTER_CENTER, true);
        }
    }
    /// One line, `at` its middle's height, cut at `width`.
    #[allow(clippy::too_many_arguments)]
    pub fn say(&self, on: &egui::Painter, s: &str, at: Pos2, size: f32, width: f32, ink: Color32, align: Align2, strong: bool) {
        if s.is_empty() || width < 8.0 {
            return;
        }
        let g = line(on.ctx(), s, size, width, ink, strong);
        let x = at.x - g.size().x * match align.x() { egui::Align::Min => 0.0, egui::Align::Center => 0.5, egui::Align::Max => 1.0 };
        on.galley(pos2(x, at.y - g.size().y / 2.0), g, ink);
    }
    pub fn text(&self, on: &egui::Painter, s: &str, x: f32, y: f32, size: f32, width: f32, ink: Color32) {
        self.say(on, s, pos2(x, y), size, width, ink, Align2::LEFT_CENTER, false);
    }
    pub fn width(&self, ui: &egui::Ui, s: &str, size: f32) -> f32 {
        line(ui.ctx(), s, size, 600.0, Color32::WHITE, false).size().x
    }
    pub fn hairline(&self, ui: &mut egui::Ui) {
        let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 9.0), Sense::hover());
        ui.painter().hline(r.x_range().shrink(4.0), r.center().y, Stroke::new(1.0, self.shade(0.12)));
    }
    pub fn heading(&self, ui: &mut egui::Ui, s: &str) {
        let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 24.0), Sense::hover());
        self.say(ui.painter(), s, pos2(r.min.x + 6.0, r.center().y), 12.0, r.width() - 12.0, self.dim(), Align2::LEFT_CENTER, true);
    }
}

pub fn line(ctx: &egui::Context, s: &str, size: f32, width: f32, ink: Color32, strong: bool) -> std::sync::Arc<egui::Galley> {
    let font = if strong { FontId::new(size, FontFamily::Name("bold".into())) } else { FontId::proportional(size) };
    let mut job = egui::text::LayoutJob::simple_singleline(s.replace('\n', " "), font, ink);
    job.wrap = egui::text::TextWrapping { max_width: width, max_rows: 1, break_anywhere: true, overflow_character: Some('…') };
    ctx.fonts_mut(|f| f.layout_job(job))
}

/// The wheel's whole steps over `r`, up positive.
pub fn wheel(ui: &egui::Ui, over: &Response) -> f32 {
    if !over.contains_pointer() {
        return 0.0;
    }
    ui.input(|i| i.events.iter().map(|e| if let egui::Event::MouseWheel { delta, .. } = e { delta.y.signum() } else { 0.0 }).sum())
}

pub fn lit(ui: &egui::Ui, over: &Response) -> f32 {
    ui.ctx().animate_bool_with_time(over.id.with("lit"), over.hovered(), 0.1)
}

/// A round switch: filled while on.
pub fn disc(ui: &egui::Ui, pen: &Pen, key: &str, glyph: &str, at: Pos2, r: f32, on: bool) -> Response {
    let b = Rect::from_center_size(at, vec2(2.0 * r, 2.0 * r));
    let over = ui.interact(b, ui.scope_id().with(("disc", key)), Sense::click());
    spot(ui, key, b);
    let k = ui.ctx().animate_bool_with_time(over.id.with("on"), on, 0.16);
    let h = lit(ui, &over);
    let p = ui.painter();
    p.circle_filled(at, r, pen.shade(0.10 + 0.08 * h));
    p.circle_filled(at, r, pen.main(k * (0.9 + 0.1 * h)));
    pen.glyph(p, glyph, at, r * 1.16, if k > 0.5 { pen.on_main() } else { pen.ink() });
    over
}

/// A thick slider with its glyph in it: 0 to 100 by a drag, a click or the wheel.
pub fn slider(ui: &mut egui::Ui, pen: &Pen, key: &str, glyph: &str, value: f32, off: bool) -> Option<f32> {
    let (r, over) = ui.allocate_exact_size(vec2(ui.available_width(), 26.0), Sense::click_and_drag());
    spot(ui, key, r);
    let k = r.height() / 2.0;
    let mut to = None;
    if over.dragged() || over.clicked() {
        to = over.interact_pointer_pos().map(|at| ((at.x - r.min.x - k) / (r.width() - 2.0 * k) * 100.0).round().clamp(0.0, 100.0));
    }
    let steps = wheel(ui, &over);
    if steps != 0.0 {
        to = Some((value + steps * 5.0).clamp(0.0, 100.0));
    }
    let to = to.filter(|v| (*v - value).abs() >= 1.0);
    let v = ui.ctx().animate_value_with_time(over.id.with("v"), to.unwrap_or(value).min(100.0) / 100.0, if over.dragged() { 0.03 } else { 0.18 });
    let p = ui.painter();
    p.rect_filled(r, k, pen.shade(0.12));
    let x = r.min.x + 2.0 * k + v * (r.width() - 2.0 * k);
    p.rect_filled(Rect::from_min_max(r.min, pos2(x, r.max.y)), k, if off { pen.shade(0.25) } else if pen.dark { Color32::from_white_alpha(225) } else { pen.main(0.95) });
    let knob = pos2(x - k, r.center().y);
    p.circle_filled(knob + vec2(0.0, 1.0), k - 0.5, Color32::from_black_alpha(50));
    p.circle_filled(knob, k - 1.5, Color32::WHITE);
    // The glyph, once the knob is off it.
    if x > r.min.x + 3.2 * k {
        pen.glyph(p, glyph, pos2(r.min.x + k + 2.0, r.center().y), 15.0, if off { pen.ink() } else if pen.dark { Color32::from_black_alpha(190) } else { pen.on_main() });
    }
    to
}

/// A small switch at `at` (its right end, its middle).
pub fn toggle(ui: &egui::Ui, pen: &Pen, key: &str, at: Pos2, on: bool) -> bool {
    let r = Rect::from_center_size(pos2(at.x - 19.0, at.y), vec2(38.0, 22.0));
    let over = ui.interact(r, ui.scope_id().with(("toggle", key)), Sense::click());
    spot(ui, key, r);
    let k = ui.ctx().animate_bool_with_time(over.id.with("on"), on, 0.16);
    let p = ui.painter();
    p.rect_filled(r, 11.0, pen.shade(0.18));
    p.rect_filled(r, 11.0, pen.main(k));
    p.circle_filled(pos2(r.min.x + 11.0 + 16.0 * k, r.center().y), 9.0, Color32::WHITE);
    over.clicked()
}

/// A line of a list: its glyph on a disc (filled: it is the one in use), a title, a word under it.
pub fn row(ui: &mut egui::Ui, pen: &Pen, key: &str, glyph: &str, title: &str, sub: &str, on: bool) -> Response {
    let (r, over) = ui.allocate_exact_size(vec2(ui.available_width(), ROW), Sense::click());
    spot(ui, key, r);
    if !ui.is_rect_visible(r) {
        return over;
    }
    let p = ui.painter();
    p.rect_filled(r, 9.0, pen.shade(0.08 * lit(ui, &over)));
    let c = pos2(r.min.x + 21.0, r.center().y);
    p.circle_filled(c, 14.0, if on { pen.main(1.0) } else { pen.shade(0.10) });
    pen.glyph(p, glyph, c, 16.0, if on { pen.on_main() } else { pen.ink() });
    let (x, w) = (r.min.x + 44.0, r.width() - 52.0);
    if sub.is_empty() {
        pen.text(p, title, x, r.center().y, 13.5, w, pen.ink());
    } else {
        pen.text(p, title, x, r.center().y - 8.0, 13.5, w, pen.ink());
        pen.text(p, sub, x, r.center().y + 9.0, 11.5, w, pen.dim());
    }
    over
}

/// A line of a menu, in the accent under the pointer.
pub fn plain(ui: &mut egui::Ui, pen: &Pen, key: &str, title: &str) -> bool {
    let (r, over) = ui.allocate_exact_size(vec2(ui.available_width(), 26.0), Sense::click());
    spot(ui, key, r);
    let hot = over.hovered();
    if hot {
        ui.painter().rect_filled(r, 7.0, pen.main(1.0));
    }
    pen.text(ui.painter(), title, r.min.x + 8.0, r.center().y, 13.5, r.width() - 16.0, if hot { pen.on_main() } else { pen.ink() });
    over.clicked()
}

/// A list as high as its lines, up to what is left above `foot`.
pub fn list(ui: &mut egui::Ui, name: &str, foot: f32, inside: impl FnOnce(&mut egui::Ui)) {
    let h = (ui.available_height() - foot).max(60.0);
    egui::ScrollArea::vertical()
        .id_salt(name)
        .max_height(h)
        .auto_shrink([false, true])
        .scroll_bar_visibility(egui::scroll_area::ScrollBarVisibility::AlwaysHidden)
        .show(ui, inside);
}

/// A chevron: `d` is where it points (-1 left, 1 right).
pub fn chevron(on: &egui::Painter, c: Pos2, d: f32, ink: Color32) {
    on.line(vec![pos2(c.x - 2.5 * d, c.y - 5.0), pos2(c.x + 2.5 * d, c.y), pos2(c.x - 2.5 * d, c.y + 5.0)], Stroke::new(1.8, ink));
}
