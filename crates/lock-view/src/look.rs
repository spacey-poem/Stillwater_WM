//! A look: the JSON file and the person's colours, as what screen.rs and light.rs draw from (docs/lock-themes.md).
//!
//! A theme is data. Nothing in it is a name of code here, a path, an address or anything to work out: a number, a colour, one
//! of the words below. `{"dark": x, "light": y}` and `{"wide": x, "narrow": y}` may stand anywhere for one of the two: they are
//! chosen before anything else is read (`choose`).

use std::collections::HashMap;

use serde::Deserialize;
use serde_json::Value;

pub type Rgb = [f32; 3]; // 0-255

/// The largest file, and the most of anything in one.
pub const MOST: usize = 64 * 1024;
const LAYERS: usize = 24;
const TERMS: usize = 6;

// ---- what the file says --------------------------------------------------------------------------

/// A length: a plain number is in units; the fields of an object add up, then the limits hold (`min`, `max` in px).
#[derive(Deserialize, Clone, Copy, Debug, Default)]
#[serde(deny_unknown_fields, rename_all = "kebab-case", default)]
pub struct Sum {
    w: f32,
    h: f32,
    long: f32,
    short: f32,
    unit: f32,
    px: f32,
    min: Option<f32>,
    max: Option<f32>,
    min_h: Option<f32>,
    max_w: Option<f32>,
}
#[derive(Deserialize, Clone, Copy, Debug)]
#[serde(untagged)]
pub enum Len {
    Units(f32),
    Sum(Sum),
}
impl Default for Len {
    fn default() -> Self {
        Len::Units(0.0)
    }
}
/// What lengths are measured by: the screen, and the theme's unit, in logical px.
#[derive(Clone, Copy, Debug, Default)]
pub struct Measure {
    pub w: f32,
    pub h: f32,
    pub unit: f32,
}
impl Len {
    pub fn px(&self, m: &Measure) -> f32 {
        let v = match *self {
            Len::Units(n) => n * m.unit,
            Len::Sum(s) => {
                let mut v = s.w * m.w + s.h * m.h + s.long * m.w.max(m.h) + s.short * m.w.min(m.h) + s.unit * m.unit + s.px;
                v = v.max(s.min.unwrap_or(f32::MIN)).max(s.min_h.map_or(f32::MIN, |k| k * m.h));
                v.min(s.max.unwrap_or(f32::MAX)).min(s.max_w.map_or(f32::MAX, |k| k * m.w))
            }
        };
        if v.is_finite() { v.clamp(-100_000.0, 100_000.0) } else { 0.0 }
    }
}

#[derive(Deserialize, Debug, Clone)]
#[serde(deny_unknown_fields, rename_all = "kebab-case")]
struct File {
    format: u32,
    name: String,
    #[serde(default)]
    description: String,
    #[serde(default)]
    unit: Option<Value>,
    #[serde(default)]
    colors: HashMap<String, Value>,
    #[serde(default)]
    shapes: HashMap<String, ShapeFile>,
    #[serde(default)]
    layers: Vec<LayerFile>,
    #[serde(default)]
    motion: Motion,
    #[serde(default)]
    style: StyleFile,
    #[serde(default)]
    edge: Option<Len>,
    layout: Vec<Stack>,
    #[serde(default)]
    clock: TextFile,
    #[serde(default)]
    date: TextFile,
    #[serde(default)]
    title: TextFile,
}
#[derive(Deserialize, Debug, Clone)]
#[serde(deny_unknown_fields)]
struct ShapeFile {
    circle: Option<[Len; 2]>,
    rect: Option<[Len; 4]>,
    #[serde(default)]
    radius: Len,
}
#[derive(Deserialize, Debug, Clone)]
#[serde(deny_unknown_fields)]
struct LayerFile {
    fill: Option<Value>,
    shape: Option<String>,
    color: Option<Value>,
    wrong: Option<Value>,
    outside: Option<String>,
    #[serde(default)]
    falloff: Vec<Term>,
    blur: Option<Len>,
    #[serde(default)]
    opacity: Drive,
}
#[derive(Deserialize, Debug, Clone, Copy, PartialEq, Default)]
#[serde(rename_all = "kebab-case")]
pub enum Side {
    #[default]
    Both,
    Out,
    In,
    Edge,
}
#[derive(Deserialize, Debug, Clone, Copy, PartialEq, Default)]
#[serde(rename_all = "kebab-case")]
pub enum Curve {
    Exp,
    Gauss,
    Fade,
    Smooth,
    #[default]
    Flat,
}
#[derive(Deserialize, Debug, Clone, Copy)]
#[serde(deny_unknown_fields)]
pub struct Term {
    #[serde(default)]
    pub side: Side,
    #[serde(default)]
    pub curve: Curve,
    #[serde(default)]
    pub reach: Len,
    pub strength: f32,
    #[serde(default = "one")]
    pub power: f32,
}
fn one() -> f32 {
    1.0
}

/// What moves a layer's opacity: `base`, and so much more as each of these goes from 0 to 1.
#[derive(Deserialize, Debug, Clone, Copy)]
#[serde(from = "DriveFile")]
pub struct Drive {
    pub base: f32,
    pub typed: f32,
    pub key: f32,
    pub wrong: f32,
    pub checking: f32,
    pub breath: f32,
    pub leaving: f32,
}
#[derive(Deserialize)]
#[serde(untagged)]
enum DriveFile {
    Still(f32),
    Moving(DriveParts),
}
#[derive(Deserialize, Default)]
#[serde(deny_unknown_fields, default)]
struct DriveParts {
    base: f32,
    typed: f32,
    key: f32,
    wrong: f32,
    checking: f32,
    breath: f32,
    leaving: f32,
}
impl From<DriveFile> for Drive {
    fn from(f: DriveFile) -> Self {
        let p = match f {
            DriveFile::Still(base) => DriveParts { base, ..Default::default() },
            DriveFile::Moving(p) => p,
        };
        Drive { base: p.base, typed: p.typed, key: p.key, wrong: p.wrong, checking: p.checking, breath: p.breath, leaving: p.leaving }
    }
}
impl Default for Drive {
    fn default() -> Self {
        DriveFile::Still(1.0).into()
    }
}
impl Drive {
    pub fn moves(&self) -> bool {
        [self.typed, self.key, self.wrong, self.checking, self.breath, self.leaving].iter().any(|v| *v != 0.0)
    }
    pub fn at(&self, d: &Drives) -> f32 {
        (self.base + self.typed * d.typed + self.key * d.key + self.wrong * d.wrong + self.checking * d.checking + self.breath * d.breath + self.leaving * d.leaving).clamp(0.0, 1.0)
    }
}
/// Each from 0 to 1.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Drives {
    pub typed: f32,
    pub key: f32,
    pub wrong: f32,
    pub checking: f32,
    pub breath: f32,
    pub leaving: f32,
}

/// How long things take, in seconds.
#[derive(Deserialize, Debug, Clone, Copy)]
#[serde(deny_unknown_fields, rename_all = "kebab-case", default)]
pub struct Motion {
    /// So many characters are `typed` = 1.
    pub typed_full: f32,
    pub typed_time: f32,
    pub key_fade: f32,
    pub wrong_hold: f32,
    pub wrong_fade: f32,
    pub breath: f32,
    pub leaving: f32,
}
impl Default for Motion {
    fn default() -> Self {
        Motion { typed_full: 12.0, typed_time: 0.17, key_fade: 0.9, wrong_hold: 0.6, wrong_fade: 1.0, breath: 1.6, leaving: 0.6 }
    }
}
impl Motion {
    fn checked(self) -> Self {
        let t = |v: f32, least: f32| if v.is_finite() { v.clamp(least, 10.0) } else { 1.0 };
        Motion {
            typed_full: if self.typed_full.is_finite() { self.typed_full.clamp(1.0, 64.0) } else { 12.0 },
            typed_time: t(self.typed_time, 0.01),
            key_fade: t(self.key_fade, 0.05),
            wrong_hold: t(self.wrong_hold, 0.0),
            wrong_fade: t(self.wrong_fade, 0.05),
            breath: t(self.breath, 0.4),
            leaving: t(self.leaving, 0.05),
        }
    }
}

#[derive(Deserialize, Debug, Clone, Default)]
#[serde(deny_unknown_fields, rename_all = "kebab-case", default)]
struct StyleFile {
    panel: Option<Value>,
    panel_opacity: Option<f32>,
    line: Option<Value>,
    line_opacity: Option<f32>,
    ink: Option<Value>,
    dim: Option<Value>,
    accent: Option<Value>,
    on_accent: Option<Value>,
    field_align: Align,
}
#[derive(Deserialize, Debug, Clone, Copy, PartialEq, Default)]
#[serde(rename_all = "kebab-case")]
pub enum Align {
    #[default]
    Left,
    Center,
    Right,
}
#[derive(Deserialize, Debug, Clone, Copy, PartialEq, Default)]
#[serde(rename_all = "kebab-case")]
pub enum Anchor {
    #[default]
    Top,
    Middle,
    Bottom,
    /// The first item's middle is at the place, the rest below it.
    First,
}
#[derive(Deserialize, Debug, Clone, Copy, PartialEq)]
#[serde(rename_all = "kebab-case")]
pub enum Item {
    Clock,
    Date,
    Title,
    Accounts,
    Field,
    Message,
    Media,
}
#[derive(Deserialize, Debug, Clone)]
#[serde(deny_unknown_fields)]
pub struct Stack {
    pub at: [Len; 2],
    #[serde(default)]
    pub anchor: Anchor,
    #[serde(default)]
    pub align: Align,
    /// Which part of the stack `at` is, sideways; as `align` when not said.
    pub from: Option<Align>,
    #[serde(default)]
    pub width: Option<Len>,
    #[serde(default)]
    pub gap: Len,
    pub items: Vec<Item>,
}
#[derive(Deserialize, Debug, Clone, Default)]
#[serde(deny_unknown_fields, rename_all = "kebab-case", default)]
struct TextFile {
    style: ClockStyle,
    size: Option<Len>,
    max_width: Option<Len>,
    weight: Option<f32>,
    stretch: Option<f32>,
    color: Option<Value>,
    opacity: Option<f32>,
}
#[derive(Deserialize, Debug, Clone, Copy, PartialEq, Default)]
#[serde(rename_all = "kebab-case")]
pub enum ClockStyle {
    #[default]
    Line,
    Stacked,
}

// ---- what is drawn from --------------------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Over {
    Screen,
    Clock,
}
/// A colour, or several across the screen (premultiplied by nothing: `[r, g, b, alpha]`).
#[derive(Clone, Debug, PartialEq)]
pub struct Paint {
    pub stops: Vec<[f32; 4]>,
    pub angle: f32,
    pub over: Over,
}
#[derive(Clone, Copy, Debug)]
pub enum Shape {
    Circle { x: f32, y: f32, r: f32 },
    Rect { x: f32, y: f32, w: f32, h: f32, r: f32 },
    Clock,
}
#[derive(Clone, Debug)]
pub struct Layer {
    /// None: the whole screen.
    pub shape: Option<Shape>,
    pub outside: Option<Shape>,
    pub color: Paint,
    pub wrong: Option<Paint>,
    pub falloff: Vec<(Side, Curve, f32, f32, f32)>, // reach (px), strength, power
    pub blur: f32,
    pub opacity: Drive,
}
#[derive(Clone, Debug)]
pub struct TextStyle {
    pub style: ClockStyle,
    pub size: f32,
    pub max_width: f32,
    pub weight: f32,
    pub stretch: f32,
    pub color: Rgb,
    pub opacity: f32,
}
#[derive(Clone, Debug)]
pub struct Style {
    pub panel: Rgb,
    pub panel_opacity: f32,
    pub line: Rgb,
    pub line_opacity: f32,
    pub ink: Rgb,
    pub dim: Rgb,
    pub accent: Rgb,
    pub on_accent: Rgb,
    pub bad: Rgb,
    pub field_align: Align,
}
/// A theme on a screen of one size, in one person's colours.
#[derive(Clone, Debug)]
pub struct Look {
    #[cfg_attr(not(test), allow(dead_code))]
    pub name: String,
    pub m: Measure,
    pub narrow: bool,
    pub layers: Vec<Layer>,
    pub motion: Motion,
    pub style: Style,
    pub edge: f32,
    pub layout: Vec<Stack>,
    pub clock: TextStyle,
    pub date: TextStyle,
    pub title: TextStyle,
}

/// The person's: what the lock says of them (`LOOK`).
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Person {
    pub dark: bool,
    pub colors: HashMap<String, Rgb>,
    pub radius: f32,
    pub theme: String,
}

pub fn hex(s: &str) -> Option<Rgb> {
    let s = s.strip_prefix('#')?;
    if s.len() != 6 || !s.is_ascii() {
        return None;
    }
    let c = u32::from_str_radix(s, 16).ok()?;
    Some([(c >> 16 & 255) as f32, (c >> 8 & 255) as f32, (c & 255) as f32])
}
pub fn mix(a: Rgb, b: Rgb, t: f32) -> Rgb {
    std::array::from_fn(|i| a[i] + (b[i] - a[i]) * t)
}
/// A pale colour (a dark theme's error is, for text) as light of that colour.
fn vivid(c: Rgb) -> Rgb {
    let pale = c.iter().copied().fold(255.0, f32::min) * 0.85;
    let top = (c.iter().copied().fold(1.0, f32::max) - pale).max(1.0);
    c.map(|v| (v - pale) / top * 255.0)
}

/// `{"dark", "light"}` and `{"wide", "narrow"}` become the one that holds.
fn choose(v: Value, dark: bool, narrow: bool) -> Value {
    match v {
        Value::Object(mut o) => {
            for (yes, no, is) in [("dark", "light", dark), ("narrow", "wide", narrow)] {
                if o.len() == 2 && o.contains_key(yes) && o.contains_key(no) {
                    return choose(o.remove(if is { yes } else { no }).unwrap_or_default(), dark, narrow);
                }
            }
            Value::Object(o.into_iter().map(|(k, v)| (k, choose(v, dark, narrow))).collect())
        }
        Value::Array(a) => Value::Array(a.into_iter().map(|v| choose(v, dark, narrow)).collect()),
        v => v,
    }
}

struct Colors<'a> {
    person: &'a HashMap<String, Rgb>,
    own: &'a HashMap<String, Value>,
}
impl Colors<'_> {
    fn stops(&self, v: &Value, deep: u32) -> Result<Paint, String> {
        if deep > 8 {
            return Err("colours that lead to each other".into());
        }
        let plain = |c: Rgb, a: f32| Paint { stops: vec![[c[0], c[1], c[2], a]], angle: 0.0, over: Over::Screen };
        match v {
            Value::String(s) => match s.as_str() {
                "black" => Ok(plain([0.0; 3], 1.0)),
                "white" => Ok(plain([255.0; 3], 1.0)),
                s if s.starts_with('#') => hex(s).map(|c| plain(c, 1.0)).ok_or(format!("no colour: {s}")),
                s => match (self.own.get(s), self.person.get(s)) {
                    (Some(v), _) => self.stops(v, deep + 1),
                    (_, Some(c)) => Ok(plain(*c, 1.0)),
                    _ => Err(format!("no colour of that name: {s}")),
                },
            },
            Value::Object(o) => {
                let only = |keys: &[&str]| o.keys().find(|k| !keys.contains(&k.as_str())).map_or(Ok(()), |k| Err(format!("a colour has no \"{k}\"")));
                let num = |k: &str, or: f32| match o.get(k) {
                    None => Ok(or),
                    Some(v) => v.as_f64().map(|v| v as f32).ok_or(format!("\"{k}\" isn't a number")),
                };
                if let Some(Value::Array(of)) = o.get("mix") {
                    only(&["mix", "by"])?;
                    let [a, b] = &of[..] else { return Err("\"mix\" takes two colours".into()) };
                    let c = mix(self.one(a, deep + 1)?, self.one(b, deep + 1)?, num("by", 0.5)?.clamp(0.0, 1.0));
                    Ok(plain(c, 1.0))
                } else if let Some(c) = o.get("vivid") {
                    only(&["vivid"])?;
                    Ok(plain(vivid(self.one(c, deep + 1)?), 1.0))
                } else if let Some(c) = o.get("color") {
                    only(&["color", "alpha"])?;
                    Ok(plain(self.one(c, deep + 1)?, num("alpha", 1.0)?.clamp(0.0, 1.0)))
                } else if let Some(Value::Array(of)) = o.get("across") {
                    only(&["across", "angle", "over"])?;
                    if of.is_empty() || of.len() > 16 {
                        return Err("\"across\" takes 1 to 16 colours".into());
                    }
                    let mut stops = Vec::new();
                    for c in of {
                        let p = self.stops(c, deep + 1)?;
                        let [one] = p.stops[..] else { return Err("\"across\" within \"across\"".into()) };
                        stops.push(one);
                    }
                    let over = match o.get("over").and_then(Value::as_str) {
                        None | Some("screen") => Over::Screen,
                        Some("clock") => Over::Clock,
                        Some(s) => return Err(format!("\"over\" is screen or clock, not {s}")),
                    };
                    Ok(Paint { stops, angle: num("angle", 0.0)?, over })
                } else {
                    Err("a colour is a name, \"#rrggbb\", mix, vivid, color or across".into())
                }
            }
            _ => Err("a colour is a name or an object".into()),
        }
    }
    fn one(&self, v: &Value, deep: u32) -> Result<Rgb, String> {
        match self.stops(v, deep)?.stops[..] {
            [[r, g, b, _]] => Ok([r, g, b]),
            _ => Err("one colour is wanted there".into()),
        }
    }
}

impl Look {
    /// The theme for a screen of `w` x `h` logical px, or why it isn't one.
    pub fn new(person: &Person, w: f32, h: f32) -> Result<Look, String> {
        if person.theme.len() > MOST {
            return Err("too large".into());
        }
        let narrow = w < 860.0 || h > w * 1.1;
        let all: Value = serde_json::from_str(&person.theme).map_err(|e| e.to_string())?;
        let f: File = serde_json::from_value(choose(all, person.dark, narrow)).map_err(|e| e.to_string())?;
        if f.format != 1 {
            return Err(format!("format {} isn't known here", f.format));
        }
        let mut m = Measure { w, h, unit: 1.0 };
        m.unit = match f.unit {
            None => 14.0,
            Some(Value::Number(n)) => n.as_f64().unwrap_or(14.0) as f32,
            Some(v) => serde_json::from_value::<Sum>(v).map(|s| Len::Sum(Sum { unit: 0.0, ..s }).px(&m)).map_err(|e| format!("unit: {e}"))?,
        }
        .clamp(8.0, 48.0);
        let colors = Colors { person: &person.colors, own: &f.colors };
        let one = |v: &Option<Value>, or: &str| colors.one(v.as_ref().unwrap_or(&Value::String(or.into())), 0);

        let shape = |name: &str| -> Result<Shape, String> {
            if name == "clock" {
                return Ok(Shape::Clock);
            }
            let s = f.shapes.get(name).ok_or(format!("no shape of that name: {name}"))?;
            match (s.circle, s.rect) {
                (Some([x, y]), None) => Ok(Shape::Circle { x: x.px(&m), y: y.px(&m), r: s.radius.px(&m).max(0.0) }),
                (None, Some([x, y, w, h])) => Ok(Shape::Rect { x: x.px(&m), y: y.px(&m), w: w.px(&m).max(0.0), h: h.px(&m).max(0.0), r: s.radius.px(&m).max(0.0) }),
                _ => Err(format!("{name}: a circle or a rect")),
            }
        };
        if f.layers.len() > LAYERS {
            return Err(format!("more than {LAYERS} layers"));
        }
        let mut layers = Vec::new();
        for (i, l) in f.layers.iter().enumerate() {
            let layer = || -> Result<Layer, String> {
                let base = Layer { shape: None, outside: None, color: Paint { stops: vec![[0.0; 4]], angle: 0.0, over: Over::Screen }, wrong: None, falloff: Vec::new(), blur: 0.0, opacity: l.opacity };
                let wrong = l.wrong.as_ref().map(|c| colors.stops(c, 0)).transpose()?;
                if let Some(c) = &l.fill {
                    if l.shape.is_some() || l.color.is_some() || !l.falloff.is_empty() || l.blur.is_some() || l.outside.is_some() {
                        return Err("a fill is the whole screen".into());
                    }
                    return Ok(Layer { color: colors.stops(c, 0)?, wrong, ..base });
                }
                let s = shape(l.shape.as_deref().ok_or("neither fill nor shape")?)?;
                let clock = matches!(s, Shape::Clock);
                if clock != l.blur.is_some() || (clock && !l.falloff.is_empty()) {
                    return Err("\"blur\" is the clock's, \"falloff\" every other shape's".into());
                }
                if l.falloff.len() > TERMS {
                    return Err(format!("more than {TERMS} in a falloff"));
                }
                let outside = l.outside.as_deref().map(shape).transpose()?;
                if matches!(outside, Some(Shape::Clock)) {
                    return Err("\"outside\" is a circle or a rect".into());
                }
                Ok(Layer {
                    shape: Some(s),
                    outside,
                    color: colors.stops(l.color.as_ref().ok_or("no color")?, 0)?,
                    wrong,
                    falloff: l.falloff.iter().map(|t| (t.side, t.curve, t.reach.px(&m).max(0.5), t.strength.clamp(0.0, 1.0), t.power.clamp(0.25, 8.0))).collect(),
                    blur: l.blur.map_or(0.0, |b| b.px(&m).clamp(0.5, m.w.max(m.h) * 0.12)),
                    ..base
                })
            };
            layers.push(layer().map_err(|e| format!("layer {}: {e}", i + 1))?);
        }
        if f.layout.len() > 8 || f.layout.iter().any(|s| s.items.len() > 8) {
            return Err("more than 8 stacks, or items in one".into());
        }
        let count = |i: Item| f.layout.iter().flat_map(|s| &s.items).filter(|x| **x == i).count();
        for i in [Item::Clock, Item::Date, Item::Title, Item::Accounts, Item::Field, Item::Message, Item::Media] {
            if count(i) > 1 {
                return Err(format!("{i:?} is there twice"));
            }
        }
        // What nobody can do without: a theme can't hide where the password goes, nor what is said of it.
        if count(Item::Field) != 1 || count(Item::Message) != 1 {
            return Err("the layout needs the field and the message".into());
        }
        let text = |t: &TextFile, size: f32, weight: f32, what: &str| -> Result<TextStyle, String> {
            Ok(TextStyle {
                style: t.style,
                size: t.size.map_or(size, |s| s.px(&m)).clamp(8.0, m.w.max(m.h)),
                max_width: t.max_width.map_or(m.w, |s| s.px(&m)).clamp(40.0, m.w.max(40.0)),
                weight: t.weight.unwrap_or(weight).clamp(1.0, 1000.0),
                stretch: t.stretch.unwrap_or(100.0).clamp(25.0, 200.0),
                color: one(&t.color, "on-surface").map_err(|e| format!("{what}: {e}"))?,
                opacity: t.opacity.unwrap_or(1.0).clamp(0.2, 1.0),
            })
        };
        let s = &f.style;
        let style = || -> Result<Style, String> {
            Ok(Style {
                panel: one(&s.panel, if person.dark { "surface-high" } else { "surface-lowest" })?,
                panel_opacity: s.panel_opacity.unwrap_or(0.74).clamp(0.3, 1.0),
                line: one(&s.line, "outline-variant")?,
                line_opacity: s.line_opacity.unwrap_or(0.8).clamp(0.0, 1.0),
                ink: one(&s.ink, "on-surface")?,
                dim: one(&s.dim, "on-surface-variant")?,
                accent: one(&s.accent, "primary")?,
                on_accent: one(&s.on_accent, "on-primary")?,
                bad: one(&None, "error")?,
                field_align: s.field_align,
            })
        };
        let _ = &f.description;
        Ok(Look {
            name: f.name.clone(),
            narrow,
            layers,
            motion: f.motion.checked(),
            style: style().map_err(|e| format!("style: {e}"))?,
            edge: f.edge.map_or(24.0, |e| e.px(&m)).clamp(8.0, 200.0),
            clock: text(&f.clock, h * 0.19, 300.0, "clock")?,
            date: text(&f.date, m.unit * 1.4, 400.0, "date")?,
            title: text(&f.title, m.unit * 1.2, 500.0, "title")?,
            layout: f.layout,
            m,
        })
    }
}

/// The colours a person has when nothing is known of them (the shell's own fallbacks).
pub fn default_colors(dark: bool) -> HashMap<String, Rgb> {
    const ALL: [(&str, u32, u32); 19] = [
        ("background", 0x1C1B1F, 0xDCDCE1),
        ("surface", 0x1C1B1F, 0xDCDCE1),
        ("surface-dim", 0x141218, 0xDED8E1),
        ("surface-high", 0x2B2930, 0xE5E4E9),
        ("surface-lowest", 0x0F0D13, 0xFFFFFF),
        ("on-surface", 0xE6E1E5, 0x1B1B1F),
        ("on-surface-variant", 0xCAC4D0, 0x46464F),
        ("primary", 0xD0BCFF, 0x6750A4),
        ("on-primary", 0x381E72, 0xFFFFFF),
        ("secondary", 0xCCC2DC, 0x625B71),
        ("tertiary", 0xEFB8C8, 0x7D5260),
        ("error", 0xF2B8B5, 0xB3261E),
        ("error-container", 0x8C1D18, 0xF9DEDC),
        ("outline", 0x938F99, 0x79747E),
        ("outline-variant", 0x49454F, 0xCAC4D0),
        ("inverse-surface", 0xE6E0E9, 0x322F35),
        ("glow-1", 0x89B4FA, 0x4A6FD0),
        ("glow-2", 0xCBA6F7, 0x8A5CC8),
        ("glow-3", 0xF5C2E7, 0xB8589A),
    ];
    ALL.iter()
        .map(|(n, d, l)| {
            let c = if dark { *d } else { *l };
            (n.to_string(), [(c >> 16) as f32, (c >> 8 & 255) as f32, (c & 255) as f32])
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    const OURS: [&str; 2] = [include_str!("../themes/horizon.json"), include_str!("../themes/backlit.json")];
    const LEAST: &str = r#"{"format":1,"name":"x","layout":[{"at":[{"w":0.5},{"h":0.5}],"items":["field","message"]}]}"#;

    fn of(theme: &str, dark: bool, w: f32, h: f32) -> Result<Look, String> {
        Look::new(&Person { dark, colors: default_colors(dark), radius: 14.0, theme: theme.into() }, w, h)
    }

    #[test]
    fn ours_are_themes_on_every_screen() {
        for t in OURS {
            for dark in [true, false] {
                for (w, h) in [(1920.0, 1080.0), (1080.0, 1920.0), (5120.0, 1440.0), (640.0, 480.0), (320.0, 180.0)] {
                    let l = of(t, dark, w, h).unwrap();
                    assert!(!l.name.is_empty() && !l.layers.is_empty());
                }
            }
        }
    }

    #[test]
    fn what_is_no_theme_is_refused() {
        of(LEAST, true, 1920.0, 1080.0).unwrap();
        let with = |k: &str, v: &str| LEAST.replacen("\"format\":1", &format!("\"format\":1,\"{k}\":{v}"), 1);
        for (bad, why) in [
            (LEAST.replace(":1,", ":2,"), "another format"),
            (LEAST.replace("\"field\",", ""), "no field"),
            (LEAST.replace(",\"message\"", ""), "no message"),
            (LEAST.replace("\"message\"", "\"message\",\"field\""), "the field twice"),
            (with("script", "\"x()\""), "a word it doesn't know"),
            (with("layers", r#"[{"fill":"file:///etc/passwd"}]"#), "no such colour"),
            (with("layers", r#"[{"shape":"sun","color":"white"}]"#), "no such shape"),
            (with("layers", &format!("[{}]", vec![r#"{"fill":"black"}"#; LAYERS + 1].join(","))), "too many layers"),
            (with("colors", r#"{"a":"b","b":"a"}"#).replace("\"layout\"", r#""layers":[{"fill":"a"}],"layout""#), "colours in a ring"),
            (format!("{LEAST}{}", " ".repeat(MOST)), "too large"),
            ("[".repeat(20000), "deep"),
            (String::new(), "nothing"),
        ] {
            assert!(of(&bad, true, 1920.0, 1080.0).is_err(), "{why}");
        }
    }

    /// Whatever stands in a theme: an error or a look, never a panic, and every number it is drawn by is one.
    #[test]
    fn odd_numbers_do_no_harm() {
        for t in OURS {
            let v: Value = serde_json::from_str(t).unwrap();
            let mut spots = Vec::new();
            fn walk(v: &Value, at: String, out: &mut Vec<String>) {
                match v {
                    Value::Object(o) => o.iter().for_each(|(k, v)| walk(v, format!("{at}/{k}"), out)),
                    Value::Array(a) => a.iter().enumerate().for_each(|(i, v)| walk(v, format!("{at}/{i}"), out)),
                    _ => out.push(at),
                }
            }
            walk(&v, String::new(), &mut spots);
            assert!(spots.len() > 50);
            for at in spots {
                for odd in [serde_json::json!(1e30), serde_json::json!(-1e30), serde_json::json!(0), Value::Null, serde_json::json!("x"), serde_json::json!([]), serde_json::json!({})] {
                    let mut w = v.clone();
                    *w.pointer_mut(&at).unwrap() = odd;
                    if let Ok(l) = of(&w.to_string(), true, 1440.0, 900.0) {
                        assert!(l.edge.is_finite() && l.m.unit >= 8.0 && l.m.unit <= 48.0, "{at}");
                    }
                }
            }
        }
    }
}
