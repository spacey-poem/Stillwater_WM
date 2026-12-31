//! egui in a Stillwater plugin's surface: a popout, a card, an app's window.
//!
//! egui lays out everything inside the plugin and puts out textured triangles; the host draws those
//! with `canvas.draw-mesh`. No GPU, window or browser is needed.
//!
//! Text is the host's: its UI font, shaping, hinting and fallback fonts, so it looks as text does in the
//! rest of the system. egui asks the host how wide each character is and lays text out by that, and the
//! host draws the words where egui put them (`Target::text`). `FontFamily::Name("medium")` and `"bold"`
//! are the UI font's heavier weights; `Monospace` is the system's.
//!
//! The types wit-bindgen makes belong to the plugin's own crate, so the glue between them and egui is
//! made there, by a macro:
//!
//! ```ignore
//! wit_bindgen::generate!({ path: "wit", world: "shell" });
//! stillwater_egui::bridge!(crate::stillwater::plugin);   // makes EguiSurface and egui_timer
//!
//! // in the popout: EguiSurface::new("control", host), then
//! //   paint(c)   -> self.egui.paint(c, |ui| { ui.label("Hello"); })
//! //   pointer(e) -> self.egui.pointer(&e)
//! //   key(e)     -> self.egui.key(&e)
//! // and in plugin.timer: egui_timer(id)
//! ```
//!
//! The host's own pictures (`Picture`) lie among egui's shapes, in the order they were painted: a glyph of the
//! system's (`home`), an app's icon (`app:org.x`), a file of the package (`assets/...`), or an image given a
//! name with `egui_picture` (a cover, a photograph).
//!
//! Not there: the clipboard (shell parts have none), IME composition, other paint callbacks, cursor shapes.

use std::collections::HashMap;
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::Arc;
use std::time::Duration;

pub use egui;
use egui::epaint::text::{FontPriority, GlyphBitmap, GlyphRasterizer, RasterizedGlyph};
use egui::epaint::{ClippedShape, ImageData, Primitive, TextShape, Vertex};
use egui::{Color32, FontFamily, Shape};
use egui::{Event, Key, Modifiers, MouseWheelUnit, PointerButton, Pos2, Rect, TextureId, TouchPhase, Vec2};

/// A font of the host's.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Face {
    pub size: f32,
    /// 400, 500 or 700.
    pub weight: u16,
    pub mono: bool,
}

impl Face {
    fn of(family: &FontFamily, size: f32) -> Self {
        let weight = match family {
            FontFamily::Name(n) if &**n == "medium" => 500,
            FontFamily::Name(n) if &**n == "bold" => 700,
            _ => 400,
        };
        Face { size, weight, mono: *family == FontFamily::Monospace }
    }
}

/// A word (or a line, when it reads right to left) for the host to draw.
pub struct Run {
    pub text: String,
    /// Its left end, on the baseline.
    pub at: Pos2,
    pub face: Face,
    pub color: Color32,
    /// Turned by this many radians about a point.
    pub turn: Option<(f32, Pos2)>,
}

/// A picture of the host's: `painter.add(Picture::glyph("home", ink).at(rect))`.
#[derive(Clone, Debug)]
pub struct Picture {
    pub name: String,
    pub tint: Option<Color32>,
    /// Round corners (images only).
    pub round: f32,
}

impl Picture {
    pub fn glyph(name: impl Into<String>, ink: Color32) -> Self {
        Picture { name: name.into(), tint: Some(ink), round: 0.0 }
    }
    /// In its own colours.
    pub fn new(name: impl Into<String>) -> Self {
        Picture { name: name.into(), tint: None, round: 0.0 }
    }
    pub fn round(mut self, round: f32) -> Self {
        self.round = round;
        self
    }
    pub fn at(self, rect: Rect) -> Shape {
        Shape::Callback(egui::epaint::PaintCallback { rect, callback: Arc::new(self) })
    }
}

/// What the bridge draws with.
pub trait Target {
    type Image;
    /// RGBA, not premultiplied.
    fn image(&self, width: u32, height: u32, rgba: &[u8]) -> Option<Self::Image>;
    /// Draws one mesh clipped to `clip`. Positions are in the surface's logical pixels.
    fn mesh(&self, clip: Rect, image: &Self::Image, nearest: bool, vertices: &[Vertex], indices: &[u16]);
    /// Draws one piece of text clipped to `clip`.
    fn text(&self, clip: Rect, run: &Run);
    /// Draws a picture of the host's into `at`, clipped to `clip`.
    fn picture(&self, clip: Rect, at: Rect, picture: &Picture);
}

struct Texture<I> {
    size: [usize; 2],
    pixels: Vec<u8>,
    nearest: bool,
    image: Option<I>,
}

/// One egui context with its input and its textures. It outlives the surface it is shown on: making
/// one means laying out the fonts again.
pub struct Core<I> {
    pub ctx: egui::Context,
    scale: Arc<AtomicU32>,
    events: Vec<Event>,
    textures: HashMap<TextureId, Texture<I>>,
    modifiers: Modifiers,
    typed: Option<(Rect, bool)>,
}

impl<I> Core<I> {
    /// `measure`: how wide the host draws a piece of text, in logical pixels.
    pub fn new(measure: fn(&str, Face) -> f32) -> Self {
        let ctx = egui::Context::default();
        let mut fonts = egui::FontDefinitions::default();
        let usual = fonts.families.get(&FontFamily::Proportional).cloned().unwrap_or_default();
        for name in ["medium", "bold"] {
            fonts.families.insert(FontFamily::Name(name.into()), usual.clone());
        }
        ctx.set_fonts(fonts);
        let scale = Arc::new(AtomicU32::new(1f32.to_bits()));
        let seen = scale.clone();
        // egui's glyphs are invisible and as wide as the host's.
        ctx.add_glyph_rasterizer(
            GlyphRasterizer::new("stillwater/host-text", move |r| {
                if r.cluster.chars().all(char::is_control) {
                    return None;
                }
                let scale = f32::from_bits(seen.load(Ordering::Relaxed));
                Some(RasterizedGlyph {
                    bitmap: GlyphBitmap {
                        image: egui::ColorImage::new([1, 1], vec![Color32::TRANSPARENT]),
                        offset_px: Vec2::ZERO,
                        is_color: true,
                    },
                    advance_px: measure(r.cluster, Face::of(r.family, r.font_size_px / scale)) * scale,
                })
            })
            .with_priority(FontPriority::Highest),
        );
        Core { ctx, scale, events: Vec::new(), textures: HashMap::new(), modifiers: Modifiers::NONE, typed: None }
    }
}

/// What the host draws over what was tessellated so far.
struct Said {
    clip: Rect,
    bounds: Rect,
    what: What,
}
enum What {
    Text(Vec<Run>),
    Picture(Arc<dyn std::any::Any + Send + Sync>),
}

fn rtl(c: char) -> bool {
    matches!(c as u32, 0x0590..=0x08ff | 0xfb1d..=0xfdff | 0xfe70..=0xfeff | 0x10800..=0x10fff | 0x1e800..=0x1efff)
}

/// The words of a text, where egui put them.
fn runs_of(t: &TextShape) -> Vec<Run> {
    let mut out: Vec<Run> = Vec::new();
    let job = &t.galley.job;
    let sizes: Vec<usize> = job.text.chars().map(char::len_utf8).collect();
    let (mut at, mut byte, mut section) = (0, 0, 0);
    for row in &t.galley.rows {
        let whole = row.row.glyphs.iter().any(|g| rtl(g.chr));
        let mut open = false; // the last run goes on
        let mut last = usize::MAX;
        for g in &row.row.glyphs {
            while section + 1 < job.sections.len() && job.sections[section].byte_range.end.0 <= byte {
                section += 1;
            }
            byte += sizes.get(at).copied().unwrap_or(0);
            at += 1;
            let Some(s) = job.sections.get(section) else { continue };
            if (g.chr.is_whitespace() && !whole) || g.chr.is_control() {
                open = false;
                continue;
            }
            if !open || last != section {
                let mut color = t.override_text_color.unwrap_or(s.format.color);
                if color == Color32::PLACEHOLDER {
                    color = t.fallback_color;
                }
                out.push(Run {
                    text: String::new(),
                    at: t.pos + row.pos.to_vec2() + g.pos.to_vec2(),
                    face: Face::of(&s.format.font_id.family, s.format.font_id.size),
                    color: color.gamma_multiply(t.opacity_factor),
                    turn: (t.angle != 0.0).then_some((t.angle, t.pos)),
                });
                (open, last) = (true, section);
            }
            if let Some(r) = out.last_mut() {
                r.text.push(g.chr);
            }
        }
        if row.ends_with_newline {
            byte += sizes.get(at).copied().unwrap_or(0);
            at += 1;
        }
    }
    out.retain(|r| r.color.a() > 0);
    out
}

/// Whether there's more to a text than its glyphs: a selection, a background, a line through or under it.
fn decorated(t: &TextShape) -> bool {
    !t.underline.is_empty() || t.galley.rows.iter().any(|r| r.row.visuals.mesh.vertices.len() > r.row.visuals.glyph_vertex_range.len())
}

fn flatten(s: ClippedShape, out: &mut Vec<ClippedShape>) {
    let ClippedShape { clip_rect, shape, transform_after_tessellation } = s;
    match shape {
        Shape::Noop => {}
        Shape::Vec(v) => v.into_iter().for_each(|shape| flatten(ClippedShape { clip_rect, shape, transform_after_tessellation }, out)),
        shape => out.push(ClippedShape { clip_rect, shape, transform_after_tessellation }),
    }
}

/// 0xAARRGGBB, not premultiplied, as the host takes colours.
pub fn argb(c: egui::Color32) -> u32 {
    if c.a() == 255 {
        return 0xff00_0000 | (c.r() as u32) << 16 | (c.g() as u32) << 8 | c.b() as u32;
    }
    let [r, g, b, a] = if c.a() == 0 { c.to_array() } else { c.to_srgba_unmultiplied() };
    (a as u32) << 24 | (r as u32) << 16 | (g as u32) << 8 | b as u32
}

/// The other way: a colour of the host's palette for egui.
pub fn color(c: u32) -> egui::Color32 {
    egui::Color32::from_rgba_unmultiplied((c >> 16) as u8, (c >> 8) as u8, c as u8, (c >> 24) as u8)
}

/// The host blends colours that aren't premultiplied, and egui's edges fade to transparent black: they fade to
/// their own colour, transparent, or a thin dark line would run along them.
fn keep_hue(mesh: &mut egui::Mesh) {
    for t in mesh.indices.chunks_exact(3) {
        let c = [0, 1, 2].map(|k| mesh.vertices[t[k] as usize].color);
        let Some(full) = c.iter().max_by_key(|c| c.a()).filter(|c| c.a() > 0) else { continue };
        for k in 0..3 {
            if c[k] == Color32::TRANSPARENT {
                let [r, g, b, _] = full.to_srgba_unmultiplied();
                // Not a premultiplied colour: `argb` passes it on as it is.
                mesh.vertices[t[k] as usize].color = Color32::from_rgba_premultiplied(r, g, b, 0);
            }
        }
    }
}

impl<I> Core<I> {
    pub fn moved(&mut self, x: f32, y: f32) {
        self.events.push(Event::PointerMoved(Pos2::new(x, y)));
    }
    pub fn gone(&mut self) {
        self.events.push(Event::PointerGone);
    }
    pub fn button(&mut self, x: f32, y: f32, button: PointerButton, pressed: bool) {
        let (pos, modifiers) = (Pos2::new(x, y), self.modifiers);
        self.events.push(Event::PointerMoved(pos));
        self.events.push(Event::PointerButton { pos, button, pressed, modifiers });
    }
    /// The host's scroll: positive moves the view down, egui's moves the content down.
    pub fn wheel(&mut self, dx: f32, dy: f32) {
        self.events.push(Event::MouseWheel {
            unit: MouseWheelUnit::Point,
            delta: Vec2::new(-dx, -dy),
            phase: TouchPhase::Move,
            source: egui::MouseWheelSource::Unknown,
            modifiers: self.modifiers,
        });
    }
    /// A key press (`sym` an XKB keysym). True: egui takes it (a field has the keyboard).
    pub fn key(&mut self, sym: u32, modifiers: Modifiers, pressed: bool, releases: bool, text: Option<&str>) -> bool {
        self.modifiers = modifiers;
        let wants = self.ctx.egui_wants_keyboard_input();
        if let Some(key) = key_of(sym) {
            let ev = |pressed| Event::Key { key, physical_key: None, pressed, repeat: false, modifiers };
            self.events.push(ev(pressed));
            if pressed && !releases {
                self.events.push(ev(false)); // the host tells popouts of presses only
            }
        }
        if pressed && !modifiers.ctrl && !modifiers.alt {
            if let Some(t) = text.filter(|t| !t.is_empty() && !t.chars().any(char::is_control)) {
                self.events.push(Event::Text(t.to_owned()));
            }
        }
        wants
    }

    /// Runs `ui` over a surface of `size` logical pixels and draws what it made. Returns how long the
    /// picture stands: zero, the next frame is wanted; `Duration::MAX`, until something happens.
    pub fn paint<T: Target<Image = I>>(&mut self, to: &T, size: Vec2, scale: f32, now: f64, ui: impl FnMut(&mut egui::Ui)) -> Duration {
        self.ctx.set_pixels_per_point(scale);
        self.scale.store(scale.to_bits(), Ordering::Relaxed);
        let input = egui::RawInput {
            screen_rect: Some(Rect::from_min_size(Pos2::ZERO, size)),
            max_texture_side: Some(4096), // the host's images
            time: Some(now),
            events: std::mem::take(&mut self.events),
            focused: true,
            ..Default::default()
        };
        let mut out = self.ctx.run_ui(input, ui);
        self.typed = out.platform_output.ime.as_ref().map(|i| {
            // (Its rect is as wide as the text only: the whole field's is its response's.)
            let field = self.ctx.memory(|m| m.focused()).and_then(|id| self.ctx.read_response(id));
            (field.map_or(i.rect, |f| f.rect.union(i.rect)), i.purpose == egui::IMEPurpose::Password)
        });
        for (id, deltas) in std::mem::take(&mut out.textures_delta.set) {
            for d in deltas {
                self.update(id, d);
            }
        }
        // Shapes and text in egui's order, but in as few turns as it allows: text waits until a shape
        // comes that lies over it.
        let mut shapes = Vec::with_capacity(out.shapes.len());
        for s in out.shapes {
            flatten(s, &mut shapes);
        }
        let (mut batch, mut said): (Vec<ClippedShape>, Vec<Said>) = (Vec::new(), Vec::new());
        for s in shapes {
            if !s.clip_rect.is_positive() {
                continue;
            }
            let text = matches!(s.shape, Shape::Text(_));
            let moved = s.transform_after_tessellation;
            let bounds = (moved * s.shape.visual_bounding_rect()).intersect(s.clip_rect);
            if !bounds.is_positive() && text {
                continue; // scrolled away
            }
            if let Shape::Callback(c) = s.shape {
                if bounds.is_positive() {
                    said.push(Said { clip: s.clip_rect, bounds: moved * c.rect, what: What::Picture(c.callback) });
                }
                continue;
            }
            let paints = !matches!(&s.shape, Shape::Text(t) if !decorated(t));
            if paints && said.iter().any(|t| t.bounds.intersects(bounds)) {
                self.flush(to, &mut batch, &mut said, out.pixels_per_point);
            }
            if let Shape::Text(t) = &s.shape {
                let mut runs = runs_of(t);
                for r in &mut runs {
                    r.at = moved * r.at;
                    r.face.size *= moved.scaling;
                }
                said.push(Said { clip: s.clip_rect, bounds, what: What::Text(runs) });
            }
            if paints {
                batch.push(s);
            }
        }
        self.flush(to, &mut batch, &mut said, out.pixels_per_point);
        for id in std::mem::take(&mut out.textures_delta.free) {
            self.textures.remove(&id);
        }
        out.viewport_output.values().map(|v| v.repaint_delay).min().unwrap_or(Duration::MAX)
    }

    /// The text field that had the keyboard in the last paint, and whether it is a password's.
    pub fn typed(&self) -> Option<(Rect, bool)> {
        self.typed
    }

    fn flush<T: Target<Image = I>>(&mut self, to: &T, batch: &mut Vec<ClippedShape>, said: &mut Vec<Said>, scale: f32) {
        for p in self.ctx.tessellate(std::mem::take(batch), scale) {
            let Primitive::Mesh(mut mesh) = p.primitive else { continue };
            keep_hue(&mut mesh);
            if mesh.is_empty() || !p.clip_rect.is_positive() {
                continue;
            }
            let Some(tex) = self.textures.get_mut(&mesh.texture_id) else { continue };
            if tex.image.is_none() {
                tex.image = to.image(tex.size[0] as u32, tex.size[1] as u32, &tex.pixels);
            }
            let Some(image) = &tex.image else { continue };
            for m in mesh.split_to_u16() {
                to.mesh(p.clip_rect, image, tex.nearest, &m.vertices, &m.indices);
            }
        }
        for t in said.drain(..) {
            match &t.what {
                What::Text(runs) => runs.iter().for_each(|r| to.text(t.clip, r)),
                What::Picture(p) => {
                    if let Some(p) = p.downcast_ref::<Picture>() {
                        to.picture(t.clip, t.bounds, p);
                    }
                }
            }
        }
    }

    fn update(&mut self, id: TextureId, d: egui::epaint::ImageDelta) {
        let ImageData::Color(img) = &d.image;
        let [w, h] = img.resolution();
        let nearest = d.options.magnification == egui::TextureFilter::Nearest;
        let bytes = || img.pixels().iter().flat_map(|c| c.to_srgba_unmultiplied());
        match d.pos {
            None => {
                self.textures.insert(id, Texture { size: [w, h], pixels: bytes().collect(), nearest, image: None });
            }
            // A patch: the host's images don't change, so the whole goes up again.
            Some([x, y]) => {
                let Some(t) = self.textures.get_mut(&id) else { return };
                if x + w > t.size[0] || y + h > t.size[1] {
                    return;
                }
                let patch: Vec<u8> = bytes().collect();
                if patch.iter().all(|b| *b == 0) {
                    return; // the invisible glyphs of the host's text
                }
                for row in 0..h {
                    let at = ((y + row) * t.size[0] + x) * 4;
                    t.pixels[at..at + w * 4].copy_from_slice(&patch[row * w * 4..(row + 1) * w * 4]);
                }
                t.image = None;
            }
        }
    }
}

fn key_of(sym: u32) -> Option<Key> {
    Some(match sym {
        0xff08 => Key::Backspace,
        0xff09 | 0xfe20 => Key::Tab,
        0xff0d | 0xff8d => Key::Enter,
        0xff1b => Key::Escape,
        0xff50 => Key::Home,
        0xff51 => Key::ArrowLeft,
        0xff52 => Key::ArrowUp,
        0xff53 => Key::ArrowRight,
        0xff54 => Key::ArrowDown,
        0xff55 => Key::PageUp,
        0xff56 => Key::PageDown,
        0xff57 => Key::End,
        0xff63 => Key::Insert,
        0xffff => Key::Delete,
        0x20 => Key::Space,
        0x30..=0x39 | 0x41..=0x5a | 0x61..=0x7a => return Key::from_name(&char::from_u32(sym)?.to_ascii_uppercase().to_string()),
        _ => return None,
    })
}

/// Makes `EguiSurface` and `egui_timer` in the calling module, over the wit-bindgen types at `$p`
/// (`crate::stillwater::plugin`).
#[macro_export]
macro_rules! bridge {
    ($($p:tt)+) => {
        $crate::__bridge!{ @use {$($p)+} }
    };
}

#[doc(hidden)]
#[macro_export]
macro_rules! __bridge {
    (@use {$($p:tt)+}) => {
        mod stillwater_egui_bridge {
            use std::cell::{Cell, RefCell};
            use std::collections::HashMap;
            use std::rc::Rc;
            use $crate::egui;
            use $($p)+::{controls, draw, host, input_types, surface, theme, types};

            type Core = $crate::Core<draw::Image>;

            thread_local! {
                static CORES: RefCell<HashMap<String, Rc<RefCell<Core>>>> = RefCell::new(HashMap::new());
                static TIMERS: RefCell<HashMap<u32, Rc<surface::Surface>>> = RefCell::new(HashMap::new());
                static PICTURES: RefCell<HashMap<String, draw::Image>> = RefCell::new(HashMap::new());
            }

            struct Painter<'a>(&'a draw::Canvas);
            impl $crate::Target for Painter<'_> {
                type Image = draw::Image;
                fn image(&self, w: u32, h: u32, rgba: &[u8]) -> Option<draw::Image> {
                    match draw::Image::from_rgba(w, h, rgba) {
                        Ok(i) => Some(i),
                        Err(why) => {
                            host::log(types::Severity::Error, &format!("egui texture {w}x{h}: {why}"));
                            None
                        }
                    }
                }
                fn mesh(&self, clip: egui::Rect, image: &draw::Image, nearest: bool, vertices: &[egui::epaint::Vertex], indices: &[u16]) {
                    let vs: Vec<draw::Vertex> = vertices
                        .iter()
                        .map(|v| draw::Vertex { x: v.pos.x, y: v.pos.y, u: v.uv.x, v: v.uv.y, color: $crate::argb(v.color) })
                        .collect();
                    self.0.save();
                    self.0.clip(
                        types::Rect { x: clip.min.x, y: clip.min.y, w: clip.width(), h: clip.height() },
                        draw::Radii { tl: 0.0, tr: 0.0, br: 0.0, bl: 0.0 },
                    );
                    let s = if nearest { draw::Sampling::Nearest } else { draw::Sampling::Linear };
                    self.0.draw_mesh(Some(image), &vs, indices, 1.0, draw::Blend::Normal, s);
                    self.0.restore();
                }
                fn text(&self, clip: egui::Rect, run: &$crate::Run) {
                    let c = self.0;
                    c.save();
                    c.clip(
                        types::Rect { x: clip.min.x, y: clip.min.y, w: clip.width(), h: clip.height() },
                        draw::Radii { tl: 0.0, tr: 0.0, br: 0.0, bl: 0.0 },
                    );
                    if let Some((angle, about)) = run.turn {
                        c.translate(about.x, about.y);
                        c.rotate(angle.to_degrees());
                        c.translate(-about.x, -about.y);
                    }
                    let up = ascent(run.face);
                    if run.face.mono {
                        let pen = draw::Pen {
                            fill: draw::Fill::Solid($crate::argb(run.color)),
                            stroke_width: 0.0,
                            cap: draw::Cap::Butt,
                            join: draw::Join::Miter,
                            dash: Vec::new(),
                            dash_offset: 0.0,
                            blend: draw::Blend::Normal,
                            antialias: true,
                        };
                        c.draw_run(&run.text, types::Point { x: run.at.x, y: run.at.y }, &font(run.face), &pen);
                    } else {
                        // The kit's own text: hinted, its baseline on a whole pixel.
                        c.text(&run.text, types::Point { x: run.at.x, y: run.at.y - up }, style(run.face, $crate::argb(run.color)));
                    }
                    c.restore();
                }
                fn picture(&self, clip: egui::Rect, at: egui::Rect, p: &$crate::Picture) {
                    let c = self.0;
                    let k = |k: f32| draw::Radii { tl: k, tr: k, br: k, bl: k };
                    let r = |r: egui::Rect| types::Rect { x: r.min.x, y: r.min.y, w: r.width(), h: r.height() };
                    c.save();
                    c.clip(r(clip), k(0.0));
                    PICTURES.with(|all| match all.borrow().get(&p.name) {
                        Some(i) => c.image(i, r(at), k(p.round)),
                        None => c.icon(&p.name, r(at), p.tint.map($crate::argb)),
                    });
                    c.restore();
                }
            }

            /// Gives an image the name `Picture` finds it by, or (None) forgets it.
            #[allow(dead_code)]
            pub fn egui_picture(name: &str, image: Option<draw::Image>) {
                PICTURES.with(|p| match image {
                    Some(i) => p.borrow_mut().insert(name.to_owned(), i),
                    None => p.borrow_mut().remove(name),
                });
            }

            fn font(f: $crate::Face) -> draw::Font {
                draw::Font { family: if f.mono { "monospace" } else { "" }.into(), size: f.size, weight: f.weight, width: 5, italic: false }
            }
            fn style(f: $crate::Face, color: u32) -> draw::TextStyle {
                let weight = match f.weight {
                    700 => draw::Weight::Bold,
                    500 => draw::Weight::Medium,
                    _ => draw::Weight::Regular,
                };
                draw::TextStyle { size: f.size, weight, color, align: draw::Align::Start, max_width: None, max_lines: 1 }
            }
            fn measure(text: &str, f: $crate::Face) -> f32 {
                if f.mono {
                    draw::measure_run(text, &font(f)).last().copied().unwrap_or(0.0)
                } else {
                    draw::measure_text(text, style(f, 0)).w
                }
            }
            /// How far the host puts the baseline under a text's top. It is the font's, per size.
            fn ascent(f: $crate::Face) -> f32 {
                thread_local!(static KNOWN: RefCell<Vec<($crate::Face, f32)>> = RefCell::new(Vec::new()));
                KNOWN.with(|k| {
                    let mut k = k.borrow_mut();
                    if let Some((_, a)) = k.iter().find(|(g, _)| *g == f) {
                        return *a;
                    }
                    let a = draw::metrics_of(&font(f)).ascent;
                    if k.len() >= 64 {
                        k.clear();
                    }
                    k.push((f, a));
                    a
                })
            }

            /// egui on one of the plugin's surfaces.
            pub struct EguiSurface {
                host: Rc<surface::Surface>,
                core: Rc<RefCell<Core>>,
                timer: Cell<Option<u32>>,
            }

            impl EguiSurface {
                /// `name` keeps the egui context (its fonts, scroll positions, fields) between openings:
                /// one for each surface that can be up at the same time.
                pub fn new(name: &str, host: surface::Surface) -> Self {
                    let core = CORES.with(|c| c.borrow_mut().entry(name.to_owned()).or_insert_with(|| Rc::new(RefCell::new(Core::new(measure)))).clone());
                    EguiSurface { host: Rc::new(host), core, timer: Cell::new(None) }
                }
                pub fn context(&self) -> egui::Context {
                    self.core.borrow().ctx.clone()
                }
                /// The surface it is on (a laid-out bar hands it to `bar-layout`).
                pub fn surface(&self) -> &surface::Surface {
                    &self.host
                }
                pub fn invalidate(&self) {
                    self.host.invalidate();
                }
                pub fn paint(&self, c: &draw::Canvas, ui: impl FnMut(&mut egui::Ui)) {
                    self.cancel();
                    let e = c.extent();
                    let wait = self.core.borrow_mut().paint(
                        &Painter(c),
                        egui::vec2(e.w, e.h),
                        theme::current_metrics().scale.max(0.5),
                        host::now_ms() as f64 / 1000.0,
                        ui,
                    );
                    // The on-screen keyboard comes for it, as for the host's own fields.
                    if let Some((r, secret)) = self.core.borrow().typed() {
                        controls::text_input(c, types::Rect { x: r.min.x, y: r.min.y, w: r.width(), h: r.height() }, secret);
                    }
                    if wait.is_zero() {
                        self.host.request_frame();
                    } else if wait.as_secs() < 3600 {
                        let id = host::timer_start(wait.as_millis().max(1) as u32, false);
                        self.timer.set(Some(id));
                        TIMERS.with(|t| t.borrow_mut().insert(id, self.host.clone()));
                    }
                }
                pub fn pointer(&self, e: &input_types::PointerEvent) -> bool {
                    use input_types::{MouseButton, PointerEvent as P};
                    let b = |b: &MouseButton| match b {
                        MouseButton::Left => egui::PointerButton::Primary,
                        MouseButton::Right => egui::PointerButton::Secondary,
                        MouseButton::Middle => egui::PointerButton::Middle,
                    };
                    let mut core = self.core.borrow_mut();
                    match e {
                        P::Enter(p) | P::Motion(p) => core.moved(p.x, p.y),
                        P::Leave => core.gone(),
                        P::Press((p, k)) => core.button(p.x, p.y, b(k), true),
                        P::Release((p, k)) => core.button(p.x, p.y, b(k), false),
                        P::Scroll((_, dx, dy)) => core.wheel(*dx, *dy),
                    }
                    self.host.invalidate();
                    true
                }
                /// True: egui has the key. Popouts hear presses only; an app's window releases too
                /// (`releases`).
                pub fn key(&self, e: &input_types::KeyEvent, releases: bool) -> bool {
                    use input_types::Modifiers as M;
                    let ctrl = e.mods.contains(M::CTRL);
                    let m = egui::Modifiers { alt: e.mods.contains(M::ALT), ctrl, shift: e.mods.contains(M::SHIFT), mac_cmd: false, command: ctrl };
                    let took = self.core.borrow_mut().key(e.sym, m, e.pressed, releases, e.text.as_deref());
                    self.host.invalidate();
                    took
                }
                fn cancel(&self) {
                    if let Some(id) = self.timer.take() {
                        if TIMERS.with(|t| t.borrow_mut().remove(&id)).is_some() {
                            host::timer_cancel(id);
                        }
                    }
                }
            }
            impl Drop for EguiSurface {
                fn drop(&mut self) {
                    self.cancel();
                    self.core.borrow_mut().gone();
                }
            }

            /// Call from `plugin.timer`: true if the timer was egui's (a caret's blink, a tooltip).
            pub fn egui_timer(id: u32) -> bool {
                match TIMERS.with(|t| t.borrow_mut().remove(&id)) {
                    Some(s) => {
                        s.invalidate();
                        true
                    }
                    None => false,
                }
            }
        }
        #[allow(unused_imports)]
        pub use stillwater_egui_bridge::{egui_picture, egui_timer, EguiSurface};
    };
}
