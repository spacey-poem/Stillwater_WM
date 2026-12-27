//! The capture, step by step: what each settled picture says, and the next scroll. It does no I/O (the
//! session in main.rs does), so it can be run on made-up windows (tests.rs).
//!
//! - probe: picture A, a small scroll down at the point, picture B: find_container(A, B) is the area that
//!   scrolls, framed first (and what is live in it); back scrolls back.
//! - probe-h: the same to the right. In a framed area that moved as a whole: 2D. Only something inside it did (a
//!   carousel, a wide table): an inner one, noted; asked again at a point away from it. No area framed: what
//!   moved sideways is the area. back-h scrolls back.
//! - home: to the start, left then up, a measured step at a time (`here`: not).
//! - capture: down only: step by the area's height less an overlap, picture, register_vertical against the
//!   last one, the new rows appended (Stitcher); ends when two steps don't move, at the cap, or when lost.
//! - tiles: sideways (and down): Scan's serpentine into a Mosaic.
//!
//! Every scroll is checked for who took it (who_took): content of the area that stayed in place says it was
//! something inside it that came under the point (a list, a code box, a map, a carousel). That scroll is taken
//! back, the inner one noted (it moves with the content) and the step asked again at a point away from it
//! (dodge). The other way round, an area at its start or end passes the scroll on to what it is in (a list in a
//! page: moved_around): that is taken back out there, and it's the start or the end (outer). A step that can't be
//! measured (what the two pictures share changed meanwhile: a banner that turns, a picture that loads) is taken
//! half back and measured there, once.

use std::fmt::Write;

use crate::container::{find_container, find_container_h, moved_around, outside_went, scroll_point, still_cells, who_took, Container, Took, Who, CELL, INNER_SURE};
use crate::image::{Image, Rect};
use crate::mosaic::{combine_areas, Bands};
use crate::scan::{Fed, Move, Scan, OVERLAP};
use crate::shift::{register_horizontal, register_vertical, Shift};
use crate::stitch::{Patch, Stitcher};

/// The probe's scroll (logical px): small, as clients scale it as they like (Chrome x12); what it moved gives
/// the gain every later scroll is divided by.
const PROBE: f64 = 24.0;
/// Sideways, smaller: a push past a page's side is "back" or "forward" to a browser.
const PROBE_X: f64 = 8.0;
const MAX_TOP_STEPS: i32 = 200;
/// Scrolls taken back from inner areas, in one capture.
const MAX_DODGES: i32 = 24;
/// Points asked whether the area moves sideways.
const MAX_SIDE_PROBES: i32 = 3;
/// A 2D picture's most.
const MAX_PIXELS: i64 = 64 << 20;

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Phase {
    Probe,
    Back,
    ProbeH,
    BackH,
    HomeLeft,
    HomeUp,
    Capture,
    Tiles,
}

impl Phase {
    pub fn name(self) -> &'static str {
        ["probe", "back", "probe-h", "back-h", "home-left", "home-up", "capture", "tiles"][self as usize]
    }
}

/// What to do next.
#[derive(Clone, Debug, PartialEq)]
pub enum Next {
    /// Scroll at (Capture::x, y) by this much (logical px), then feed the settled picture.
    Scroll(f64, f64),
    /// It is over: why. What is stitched is the picture.
    End(String),
}

fn end(why: impl Into<String>) -> Next {
    Next::End(why.into())
}

/// What happens once a scroll was taken back.
#[derive(Clone, Copy)]
enum Then {
    /// the step again (logical px), at this point
    Again(f64, f64),
    Home,
    End,
}

/// An area inside that took a scroll: where (picture px) when the content was at (at_x, at_y).
struct Inner {
    r: Rect,
    at_x: i32,
    at_y: i32,
    sideways: bool,
}

/// Picture px the window moves per logical px asked, one way: as measured so far (the probe first).
struct Gain {
    value: f64,
    px: f64,
    asked: f64,
}

impl Gain {
    fn new() -> Gain {
        Gain { value: 1.0, px: 0.0, asked: 0.0 }
    }
    fn probed(px: i32, asked: f64, scale: f64) -> Gain {
        Gain { value: px as f64 / (asked * scale), px: px as f64, asked }
    }
    /// A step measured `px` after `asked` logical px: what the gain is learned from. Not a step that came up
    /// short (the page's end: anything under 90% of what the gain says), nor a tiny one.
    fn learn(&mut self, px: i32, asked: f64, scale: f64) {
        let asked = asked.abs();
        if px <= 0 || asked * scale < 48.0 || (px as f64) < 0.9 * asked * self.value * scale {
            return;
        }
        self.px += px as f64;
        self.asked += asked;
        self.value = self.px / (self.asked * scale);
    }
}

pub struct Start {
    pub win: u64,
    /// where the person pointed (window-local logical px)
    pub x: f64,
    pub y: f64,
    /// picture px per logical px
    pub scale: f64,
    /// rows of the tall picture, at most
    pub cap: i32,
    /// no trip to the start
    pub here: bool,
    /// log every step
    pub debug: bool,
}

pub struct Capture {
    pub start: Start,
    pub phase: Phase,
    /// where it scrolls (window-local logical px)
    pub x: f64,
    pub y: f64,
    gain: Gain,
    gain_x: Gain,
    /// the last scroll asked (logical px)
    asked: f64,
    asked_x: f64,
    /// the last picture kept (before this scroll), and the newest
    before: Image,
    cur: Image,
    /// what moved down, sideways
    area: Option<Container>,
    area_h: Option<Container>,
    /// why nothing moved down
    why: &'static str,
    inner: Vec<Inner>,
    dodges: i32,
    probes: i32,
    side_probes: i32,
    pictures: i32,
    /// a scroll is being taken back; then this, from this point
    undo: Option<(Then, (f64, f64))>,
    /// what is around the area moved in the probe too: not told from it
    open: bool,
    /// its pictures load as they come into view: more waiting, more overlap
    pub lazy: bool,
    /// for what is kept, until the next picture says they are content
    patches: Vec<Patch>,
    /// the step is being taken half back, to measure it there; what is left of it then (picture px)
    rescue: Option<Move>,
    /// the probes' pictures, until the area is known
    down: Option<(Image, Image)>,
    side: Option<(Image, Image)>,
    /// what never moves in the area (a sticky bar, a frozen column), from the probes: who_took's `fixed`
    fixed_down: Vec<u8>,
    fixed_side: Vec<u8>,
    /// a last step not measured: about where it went
    lost: Move,
    /// 2D: the two areas as one
    tile_area: Rect,
    bands: Bands,
    pub scan: Scan,
    pub stitch: Stitcher,
    steps: Vec<i32>,
    still: i32,
    home_steps: i32,
    /// px the trip to the start went left, up
    home_x: i32,
    home_y: i32,
    /// a step of it wasn't measured: the way back is unknown
    home_lost: bool,
    probe: f64,
    probe_x: f64,
    /// for the journal, taken by the session
    pub log: Vec<String>,
}

impl Capture {
    /// `first`: the window as it is. The first scroll is probe().
    pub fn new(start: Start, first: Image) -> Capture {
        let probe = PROBE.min(0.25 * first.h as f64 / start.scale);
        let probe_x = PROBE_X.min(0.25 * first.w as f64 / start.scale);
        Capture {
            phase: Phase::Probe,
            x: start.x,
            y: start.y,
            start,
            gain: Gain::new(),
            gain_x: Gain::new(),
            asked: 0.0,
            asked_x: 0.0,
            cur: first.clone(),
            before: first,
            area: None,
            area_h: None,
            why: "",
            inner: Vec::new(),
            dodges: 0,
            probes: 0,
            side_probes: 0,
            pictures: 0,
            undo: None,
            open: false,
            lazy: false,
            patches: Vec::new(),
            rescue: None,
            down: None,
            side: None,
            fixed_down: Vec::new(),
            fixed_side: Vec::new(),
            lost: Move::default(),
            tile_area: Rect::default(),
            bands: Bands::default(),
            scan: Scan::default(),
            stitch: Stitcher::default(),
            steps: Vec::new(),
            still: 0,
            home_steps: 0,
            home_x: 0,
            home_y: 0,
            home_lost: false,
            probe,
            probe_x,
            log: Vec::new(),
        }
    }
    pub fn probe(&mut self) -> Next {
        self.scroll(0.0, self.probe)
    }

    // --- what is known

    fn scale(&self) -> f64 {
        self.start.scale
    }
    fn point(&self) -> (i32, i32) {
        ((self.x * self.scale()).round() as i32, (self.y * self.scale()).round() as i32)
    }
    fn move_to(&mut self, at: (i32, i32)) {
        (self.x, self.y) = (at.0 as f64 / self.scale(), at.1 as f64 / self.scale());
    }
    /// The area that moves down. Only asked where there is one (vert).
    fn down_area(&self) -> Container {
        self.area.clone().unwrap_or_default()
    }
    fn side_area(&self) -> Container {
        self.area_h.clone().unwrap_or_default()
    }
    fn vert(&self) -> bool {
        self.area.is_some()
    }
    fn horiz(&self) -> bool {
        self.area_h.is_some()
    }
    /// The area as a whole (empty: not known yet).
    pub fn whole(&self) -> Rect {
        if self.phase == Phase::Tiles || (self.horiz() && !self.tile_area.empty()) {
            self.tile_area
        } else {
            self.area.as_ref().map_or(Rect::default(), |a| a.rect)
        }
    }
    /// Where the content is, px right and down of where the capture found it.
    fn at_x(&self) -> i32 {
        self.lost.dx - self.home_x + if self.phase == Phase::Tiles { self.scan.x } else { 0 }
    }
    fn at_y(&self) -> i32 {
        self.lost.dy - self.home_y
            + match self.phase {
                Phase::Tiles => self.scan.y,
                Phase::Capture => self.steps.iter().sum(),
                _ => 0,
            }
    }
    /// What is live in an area (as its probe found it), where the content has it now.
    fn live_now(&self, k: &Container) -> Vec<Rect> {
        let (dx, dy) = (self.at_x(), self.at_y());
        k.live.iter().map(|l| Rect::new(l.x - dx, l.y - dy, l.w, l.h).intersect(k.rect)).filter(|l| !l.empty()).collect()
    }
    pub fn live_down(&self) -> Vec<Rect> {
        self.area.as_ref().map_or(Vec::new(), |a| self.live_now(a))
    }
    /// The inner areas as they are now; only those that take a scroll that way, or all.
    fn inner_now(&self, sideways: Option<bool>) -> Vec<Rect> {
        let (dx, dy) = (self.at_x(), self.at_y());
        self.inner.iter().filter(|i| sideways.is_none_or(|s| s == i.sideways)).map(|i| Rect::new(i.r.x - (dx - i.at_x), i.r.y - (dy - i.at_y), i.r.w, i.r.h)).collect()
    }
    /// The area less its still bars: where a scroll's point may go.
    fn body(&self) -> Rect {
        let mut r = self.whole();
        if let Some(a) = &self.area {
            r = r.intersect(Rect::new(0, a.rect.y + a.top, self.cur.w, a.body_h()));
        }
        if let Some(h) = &self.area_h {
            r = r.intersect(Rect::new(h.rect.x + h.top, 0, h.body_w(), self.cur.h));
        }
        r
    }
    /// A step down, picture px: the body less what is kept of it.
    fn step(&self) -> i32 {
        let body = self.down_area().body_h();
        (body - OVERLAP.max(if self.lazy { body / 3 } else { body / 8 })).max(16)
    }
    /// The rows it has, and whether there is a picture to give.
    pub fn has_picture(&self) -> bool {
        match self.phase {
            Phase::Tiles => self.scan.mosaic.width() > 0,
            Phase::Capture => self.stitch.height() > 0,
            _ => false,
        }
    }
    /// A scroll is being taken back: its picture isn't a step's.
    pub fn taking_back(&self) -> bool {
        self.undo.is_some()
    }
    pub fn status(&self) -> String {
        if self.phase == Phase::Tiles {
            let m = &self.scan.mosaic;
            return format!("tiles, {} pictures, {} columns, {}x{}", self.scan.pictures, self.scan.columns, m.width(), m.height());
        }
        format!("{}, {} steps, {} rows", self.phase.name(), self.steps.len(), self.stitch.height())
    }
    /// The scroll that takes it back to where the person had it, by what it measurably went (the trip to the
    /// start too): logical px, sideways and down.
    pub fn way_back(&self) -> (f64, f64) {
        if self.home_lost {
            return (0.0, 0.0);
        }
        (-self.at_x() as f64 / (self.gain_x.value * self.scale()), -self.at_y() as f64 / (self.gain.value * self.scale()))
    }

    // --- moving

    fn debug(&mut self, text: impl FnOnce(&Capture) -> String) {
        if self.start.debug {
            let t = text(self);
            self.log.push(t);
        }
    }
    fn scroll(&mut self, dx: f64, dy: f64) -> Next {
        (self.asked_x, self.asked) = (dx, dy);
        Next::Scroll(dx, dy)
    }
    fn keep(&mut self) {
        self.before.copy_from(self.cur.view());
    }
    /// The settled picture after the scroll asked for.
    pub fn feed(&mut self, picture: Image) -> Next {
        self.cur = picture;
        self.settled()
    }

    /// The trip to the start (left, then up) or, with `here`, the capture at once.
    fn home(&mut self) -> Next {
        self.keep();
        (self.home_steps, self.still) = (0, 0);
        let here = self.start.here;
        if !here && self.horiz() && self.phase != Phase::HomeLeft && self.phase != Phase::HomeUp {
            // The first step as small as the probe's: most pages are at their left side already, and a push
            // past it is a browser's "back".
            self.phase = Phase::HomeLeft;
            return self.scroll(-self.probe_x, 0.0);
        }
        if !here && self.vert() && self.phase != Phase::HomeUp {
            // Small too: at its start already, a list in a page scrolls the page.
            self.phase = Phase::HomeUp;
            return self.scroll(0.0, -self.probe);
        }
        let Some(side) = self.area_h.clone() else {
            let a = self.down_area();
            self.phase = Phase::Capture;
            self.stitch = Stitcher::new(self.cur.view(), a.rect, a.bottom, self.start.cap);
            return self.scroll(0.0, self.step() as f64 / (self.gain.value * self.scale()));
        };
        self.phase = Phase::Tiles;
        let mut live = self.live_now(&side);
        live.extend(self.live_down());
        self.scan = Scan::new(self.cur.view(), self.tile_area, self.bands, self.vert(), self.start.cap, live);
        let m = self.scan.next();
        self.scroll_px(m)
    }
    fn scroll_px(&mut self, m: Move) -> Next {
        self.scroll(m.dx as f64 / (self.gain_x.value * self.scale()), m.dy as f64 / (self.gain.value * self.scale()))
    }

    fn settled(&mut self) -> Next {
        if let Some((then, at)) = self.undo.take() {
            // It's back: the step again, away from what took it; or it was the start, or the end.
            (self.x, self.y) = at;
            self.keep();
            return match then {
                Then::Again(dx, dy) => self.scroll(dx, dy),
                Then::Home => self.home(),
                Then::End => end("the end"),
            };
        }
        self.pictures += 1;
        self.debug(|c| {
            let at = c.point();
            format!("picture {}: phase {} asked {:.3},{:.3} gain {:.4} at {},{}", c.pictures, c.phase.name(), c.asked_x, c.asked, c.gain.value, at.0, at.1)
        });
        match self.phase {
            Phase::Probe => self.on_probe(),
            Phase::Back => {
                self.keep();
                if !self.vert() {
                    self.phase = Phase::Probe;
                    return self.scroll(0.0, self.probe);
                }
                self.phase = Phase::ProbeH;
                self.scroll(self.probe_x, 0.0)
            }
            Phase::ProbeH => self.on_probe_h(),
            Phase::BackH => {
                self.keep();
                // An inner one took it: does the area itself go sideways? Asked away from what is known.
                if self.vert() && !self.horiz() && self.side_probes < MAX_SIDE_PROBES && !self.inner.is_empty() {
                    if let Some(at) = scroll_point(self.cur.view(), self.body(), &self.inner_now(None), self.point()) {
                        self.move_to(at);
                        self.phase = Phase::ProbeH;
                        return self.scroll(self.probe_x, 0.0);
                    }
                }
                self.framed()
            }
            Phase::HomeLeft | Phase::HomeUp => self.on_home(),
            Phase::Tiles => self.on_tile(),
            Phase::Capture => self.on_step(),
        }
    }

    fn on_probe(&mut self) -> Next {
        // Down first: the person pointed at what scrolls that way.
        let at = self.point();
        match find_container(self.before.view(), self.cur.view(), at.0, at.1) {
            Err(why) => {
                self.why = why;
                self.probes += 1;
                if self.probes == 1 && why.starts_with("it changed") {
                    // It went further than a small area is tall (Chrome's x12 of the probe is 288 px), or something
                    // large changed by itself meanwhile (a banner that turned): once more, a quarter as far.
                    self.phase = Phase::Back;
                    let back = -self.probe;
                    self.probe /= 4.0;
                    return self.scroll(0.0, back);
                }
                self.keep();
                self.phase = Phase::ProbeH;
                self.scroll(self.probe_x, 0.0)
            }
            Ok(found) => {
                self.gain = Gain::probed(found.dy, self.probe, self.scale());
                self.area = Some(found);
                self.down = Some((self.before.clone(), self.cur.clone()));
                self.phase = Phase::Back;
                self.scroll(0.0, -self.probe)
            }
        }
    }

    fn on_probe_h(&mut self) -> Next {
        self.side_probes += 1;
        let (px, py) = self.point();
        let (before, cur) = (self.before.view(), self.cur.view());
        let found = find_container_h(before, cur, px, py);
        let area = self.area.clone();
        let found = match (found, &area) {
            (Err(_), None) => return end(format!("not scrollable here: {}", self.why)),
            (Err(_), Some(a)) => {
                // Something at the point changed, though it couldn't be measured: it's taken back too.
                if who_took(before, cur, a.rect, true, px, py, &[], Rect::default()).who == Who::Nothing {
                    return self.framed();
                }
                self.phase = Phase::BackH;
                return self.scroll(-self.probe_x, 0.0);
            }
            (Ok(f), _) => f,
        };
        if let Some(a) = &area {
            // The framed area, or something in it? Its rows (not its own still bars), in the columns that moved.
            let rows = Rect::new(0, a.rect.y + a.top, cur.w, a.body_h());
            let cols = Rect::new(found.rect.x + found.top, 0, found.body_w(), cur.h);
            let t = who_took(before, cur, a.rect, true, px, py, &[], rows.intersect(cols));
            self.debug(|_| format!("sideways: {} px, {}% stayed ({} of {} cells)", found.dy, t.part(), t.still, t.still + t.moved));
            if t.who == Who::Inner {
                self.note_inner(found.rect.intersect(a.rect), true);
                self.phase = Phase::BackH;
                return self.scroll(-self.probe_x, 0.0);
            }
        }
        self.gain_x = Gain::probed(found.dy, self.probe_x, self.scale());
        self.area_h = Some(found);
        self.side = Some((self.before.clone(), self.cur.clone()));
        self.phase = Phase::BackH;
        self.scroll(-self.probe_x, 0.0)
    }

    /// Both ways known: the area to take, what never moves in it, then the start.
    fn framed(&mut self) -> Next {
        (self.x, self.y) = (self.start.x, self.start.y); // it moves the area down there: the probe saw it
        match (&self.area, &self.area_h) {
            (None, Some(h)) => {
                self.tile_area = h.rect;
                self.bands = Bands { top: 0, bottom: 0, left: h.top, right: h.bottom };
            }
            (Some(v), Some(h)) => match combine_areas(v, h) {
                Some((area, bands)) => (self.tile_area, self.bands) = (area, bands),
                None => {
                    self.area_h = None;
                    self.tile_area = Rect::default();
                }
            },
            _ => {}
        }
        let whole = self.whole();
        let (down, side) = (self.down.take(), self.side.take());
        self.open = true;
        if let Some((a, b)) = &down {
            self.open = moved_around(a.view(), b.view(), whole, true).is_some();
            self.fixed_down = still_cells(a.view(), b.view(), whole, false);
        }
        if let (Some((a, b)), true) = (&side, self.horiz()) {
            self.fixed_side = still_cells(a.view(), b.view(), whole, true);
        }
        if !self.inner.is_empty() {
            let ways = if self.horiz() { "both ways" } else { "down only" };
            self.log.push(format!("{} area(s) inside scroll sideways by themselves; {ways}", self.inner.len()));
        }
        self.home()
    }

    fn on_home(&mut self) -> Next {
        // A step towards the start, measured (the way back adds it up): it came the other way, so the
        // pictures go in swapped. Done when it stops, or moves short of the step (at the edge: no push past it).
        let left = self.phase == Phase::HomeLeft;
        if !left {
            if let Some(next) = self.outer(false) {
                return next;
            }
        }
        let who = self.took(left);
        if who.who == Who::Inner {
            if let Some(next) = self.dodge(who.inner, left) {
                return next;
            }
        }
        let want = (-(if left { self.asked_x * self.gain_x.value } else { self.asked * self.gain.value }) * self.scale()).round() as i32;
        let s = self.measure(left, true, want);
        let stayed = s.same || who.who == Who::Nothing;
        let mut done = stayed;
        if stayed && !left {
            // Nothing moved up: the top, or something at the point keeps scrolls to itself. Once more elsewhere.
            self.still += 1;
            if self.still < 2 {
                self.elsewhere();
                return self.scroll(0.0, self.asked);
            }
        }
        if !stayed {
            self.still = 0;
            if s.dy > 0 && s.confidence >= 0.5 {
                let scale = self.scale();
                if left {
                    self.home_x += s.dy;
                    self.gain_x.learn(s.dy, self.asked_x, scale);
                } else {
                    self.home_y += s.dy;
                    self.gain.learn(s.dy, self.asked, scale);
                }
            } else {
                self.home_lost = true; // too far, or the page changed: still going, but not measured
            }
            done = s.dy > 0 && s.dy * 2 < want;
            if !done {
                self.home_steps += 1;
                done = self.home_steps >= MAX_TOP_STEPS;
            }
        }
        self.debug(|_| format!("home {}: {s:?} want {want}{}", if left { "left" } else { "up" }, if done { " done" } else { "" }));
        if done {
            return self.home();
        }
        self.keep();
        let far = |body: i32| -(body - OVERLAP).max(16) as f64;
        if left {
            self.scroll(far(self.side_area().body_w()) / (self.gain_x.value * self.scale()), 0.0)
        } else {
            self.scroll(0.0, far(self.down_area().body_h()) / (self.gain.value * self.scale()))
        }
    }

    fn on_tile(&mut self) -> Next {
        let m = self.scan.next();
        let side = m.dx != 0;
        let rescued = self.rescue;
        let mut stayed = false;
        if rescued.is_none() {
            let who = self.took(side);
            if who.who == Who::Inner {
                if let Some(next) = self.dodge(who.inner, side) {
                    return next;
                }
            }
            // It stayed (or only what's inside it still moves): fed the picture it has, the walk counts it as an end.
            stayed = who.who != Who::Area;
        }
        if stayed {
            self.cur.copy_from(self.before.view());
        }
        let r = self.scan.feed(self.cur.view(), rescued.unwrap_or(m));
        let s = self.scan.last;
        if r == Fed::Lost && rescued.is_none() {
            return self.half_back(m);
        }
        self.rescue = None;
        if s.same {
            self.elsewhere();
        }
        self.debug(|c| format!("tile: move {},{} measured {s:?} at {},{}", m.dx, m.dy, c.scan.x, c.scan.y));
        if !s.same && rescued.is_none() && r != Fed::Lost {
            let scale = self.scale();
            if side {
                self.gain_x.learn(s.dy, self.asked_x, scale);
            } else {
                self.gain.learn(s.dy, self.asked, scale);
            }
        }
        if self.scan.mended > 0 {
            self.log.push(format!("mended {} pop-up box(es)", self.scan.mended));
        }
        let size = self.scan.mosaic.width() as i64 * self.scan.mosaic.height() as i64;
        match r {
            Fed::End => return end("the end"),
            Fed::Cap => return end("the cap"),
            _ if size > MAX_PIXELS => return end("the cap"),
            Fed::Lost => return self.lose(rescued.unwrap_or_default()),
            Fed::More => {}
        }
        self.keep();
        let n = self.scan.next();
        self.avoid(n.dx != 0);
        self.scroll_px(n)
    }

    fn on_step(&mut self) -> Next {
        let a = self.down_area();
        let body = a.body_h();
        let asked = ((self.asked * self.gain.value * self.scale()).round() as i32).min(body);
        let rescued = self.rescue;
        let mut stayed = false;
        if rescued.is_none() {
            if let Some(next) = self.outer(true) {
                return next;
            }
            let who = self.took(false);
            if who.who == Who::Inner {
                if let Some(next) = self.dodge(who.inner, false) {
                    return next;
                }
            }
            stayed = who.who != Who::Area; // what changes by itself elsewhere, or inside, isn't a step
        }
        let s = self.measure(false, false, rescued.map_or(asked, |m| m.dy));
        self.debug(|_| format!("step: {s:?} want {asked}{}", if stayed { ", it stayed" } else { "" }));
        let mut short = false; // it stopped on the way: its end, unless more of it loads
        if s.same || stayed {
            self.still += 1;
            if self.still >= 2 {
                return end("the end");
            }
            // The end, or something at the point keeps scrolls to itself: once more elsewhere.
            self.elsewhere();
        } else if s.dy <= 0 || s.confidence < 0.5 {
            return match rescued {
                None => self.half_back(Move { dx: 0, dy: asked }),
                Some(left) => self.lose(left),
            };
        } else {
            self.still = 0;
            short = rescued.is_none() && s.dy * 10 < asked * 9;
            if rescued.is_none() {
                let scale = self.scale();
                self.gain.learn(s.dy, self.asked, scale);
            }
            self.steps.push(s.dy);
            // A pop-up the last picture had (a tooltip, a status bubble) where these rows show again: mended. What
            // the last picture mended goes in unless this one shows it in the same place: a header that began to
            // stick there, not content. Nothing from one taken half back: scrolling up brings some down.
            self.patch(false);
            if rescued.is_none() {
                for p in self.stitch.patches(self.cur.view(), s.dy, a.top) {
                    if self.stitch.sticks(self.before.view(), &p) {
                        continue;
                    }
                    self.lazy |= p.loaded;
                    // Where headers are (one that slides isn't in the same place next time): not taken for content.
                    if p.top() >= a.top + ((body - s.dy) / 2).min(120) {
                        self.patches.push(p);
                    }
                }
            }
            let room = self.stitch.add(self.cur.view(), s.dy);
            self.keep();
            if !room {
                return end("the cap");
            }
        }
        self.rescue = None;
        self.avoid(false);
        // After a short one a small one: past its end a list in a page scrolls the page.
        let next = self.step() as f64 / (self.gain.value * self.scale());
        let next = if short || self.still > 0 { self.probe.min(next) } else { next };
        self.scroll(0.0, next)
    }

    /// The mended boxes that waited for the next picture (`last`: there is none, the capture ends, and what is
    /// near the top may be a header).
    fn patch(&mut self, last: bool) {
        let (mut loaded, mut popups, mut stuck) = (0, 0, 0);
        let near_top = self.down_area().body_h() / 4;
        for p in std::mem::take(&mut self.patches) {
            if if last { p.top() < near_top } else { self.stitch.sticks(self.cur.view(), &p) } {
                stuck += 1;
                continue;
            }
            self.stitch.apply(&p);
            if p.loaded {
                loaded += 1;
            } else {
                popups += 1;
            }
        }
        if loaded + popups + stuck > 0 {
            self.log.push(format!("mended {loaded} box(es) that loaded late, {popups} pop-up(s); left {stuck} that stick to the view"));
        }
    }
    /// The tall picture's end: what waited goes in, and the footer.
    pub fn finish(&mut self) {
        if self.phase == Phase::Capture {
            self.patch(true);
            self.stitch.finish(self.before.view());
        }
    }

    /// How far the area went between the two pictures (`back`: it went left or up).
    fn measure(&self, sideways: bool, back: bool, want: i32) -> Shift {
        let (a, b) = (self.before.view(), self.cur.view());
        let (from, to) = if back { (b, a) } else { (a, b) };
        if sideways {
            let k = self.side_area();
            register_horizontal(from, to, k.rect, k.body_w(), want, &self.live_now(&k))
        } else {
            let k = self.down_area();
            register_vertical(from, to, k.rect, k.body_h(), want, &self.live_now(&k))
        }
    }
    /// Who took the scroll between `before` and `cur`. Where the still part alone doesn't say, the measure does.
    fn took(&mut self, sideways: bool) -> Took {
        let (px, py) = self.point();
        let fixed = if sideways { &self.fixed_side } else { &self.fixed_down };
        let mut t = who_took(self.before.view(), self.cur.view(), self.whole(), sideways, px, py, fixed, Rect::default());
        if t.who == Who::Inner && t.part() < INNER_SURE {
            // It came the other way when going back or up: the pictures swapped.
            let (asked, gain) = if sideways { (self.asked_x, self.gain_x.value) } else { (self.asked, self.gain.value) };
            let want = ((asked * gain).abs() * self.scale()).round() as i32;
            let s = self.measure(sideways, asked < 0.0, want);
            let k = if sideways { self.side_area() } else { self.down_area() };
            if !s.same && s.dy > 0 && s.confidence >= 0.8 && s.top <= k.top + 8 && s.bottom <= k.bottom + 8 {
                t.who = Who::Area;
            }
        }
        // What is live there changes by itself (a caret, a spinner): it took no scroll, whether it lies
        // still in the window or moves with the page. Taken for a list, a scroll
        // that never went would be taken back, and what then moves is the area.
        let k = if sideways { &self.area_h } else { &self.area };
        if t.who == Who::Inner && k.as_ref().is_some_and(|k| k.live.iter().chain(&self.live_now(k)).any(|l| l.grown(CELL).intersect(t.inner) == t.inner)) {
            t.who = Who::Nothing;
        }
        self.debug(|_| format!("took: {:?}, {}% stayed, at {px},{py}", t.who, t.part()));
        t
    }
    fn note_inner(&mut self, r: Rect, sideways: bool) {
        let (at_x, at_y) = (self.at_x(), self.at_y());
        // Met before (its box as big as what changed that time): one, with both boxes.
        for i in &mut self.inner {
            let was = Rect::new(i.r.x - (at_x - i.at_x), i.r.y - (at_y - i.at_y), i.r.w, i.r.h);
            if i.sideways == sideways && !was.intersect(r).empty() {
                *i = Inner { r: was.unite(r), at_x, at_y, sideways };
                return;
            }
        }
        self.inner.push(Inner { r, at_x, at_y, sideways });
    }
    /// An inner area took the step: it is scrolled back, and the step asked again away from it. None: enough of
    /// that, or nowhere else to go.
    fn dodge(&mut self, inner: Rect, sideways: bool) -> Option<Next> {
        if self.dodges >= MAX_DODGES {
            return None;
        }
        self.note_inner(inner, sideways);
        let at = scroll_point(self.cur.view(), self.body(), &self.inner_now(None), self.point())?;
        self.dodges += 1;
        let to = (at.0 as f64 / self.scale(), at.1 as f64 / self.scale());
        self.undo = Some((Then::Again(self.asked_x, self.asked), to));
        self.log.push(format!("an area inside ({}x{}) took the scroll: back, and on from {},{}", inner.w, inner.h, at.0, at.1));
        Some(self.scroll(-self.asked_x, -self.asked))
    }
    /// At its start or end the area passed the scroll on to what it is in: that goes back by what it moved, from a
    /// point out there; then it was the start, or the end. None: it didn't.
    fn outer(&mut self, at_end: bool) -> Option<Next> {
        if self.open {
            return None;
        }
        let area = self.whole();
        let at = moved_around(self.before.view(), self.cur.view(), area, false)?;
        let up = self.asked < 0.0;
        let (from, to) = if up { (self.cur.view(), self.before.view()) } else { (self.before.view(), self.cur.view()) };
        let outer = find_container(from, to, at.0, at.1).ok()?;
        // Well past the area, or it is the area's own edge (plain in the probe, not now).
        if outer.rect.intersect(area.grown(40)) == outer.rect || !outside_went(from, to, area, outer.dy) {
            return None;
        }
        // Its own point: off the area, before and after.
        let moved = if up { outer.dy } else { -outer.dy };
        let mut avoid = self.inner_now(None);
        avoid.push(area.unite(Rect::new(area.x, area.y + moved, area.w, area.h)));
        let at = scroll_point(self.cur.view(), outer.rect, &avoid, at).unwrap_or(at);
        self.log.push(format!("the area is at its {}; what it is in moved {} px: back", if at_end { "end" } else { "start" }, outer.dy));
        self.undo = Some((if at_end { Then::End } else { Then::Home }, (self.x, self.y)));
        self.move_to(at);
        Some(self.scroll(0.0, moved as f64 / (self.gain.value * self.scale())))
    }
    /// The point leaves an inner area known to take such a scroll (the content moves under it).
    fn avoid(&mut self, sideways: bool) {
        let at = self.point();
        if self.inner_now(Some(sideways)).iter().any(|r| r.grown(8).contains(at.0, at.1)) {
            if let Some(to) = scroll_point(self.cur.view(), self.body(), &self.inner_now(None), at) {
                self.move_to(to);
            }
        }
    }
    /// Another point for a scroll that moved nothing.
    fn elsewhere(&mut self) {
        let at = self.point();
        let mut avoid = self.inner_now(None);
        avoid.push(Rect::new(at.0 - 64, at.1 - 64, 128, 128));
        if let Some(to) = scroll_point(self.cur.view(), self.body(), &avoid, at) {
            self.move_to(to);
        }
    }
    /// A step (picture px) that couldn't be measured: half of it back, where more of the two pictures is shared.
    fn half_back(&mut self, m: Move) -> Next {
        self.rescue = Some(Move { dx: m.dx - m.dx / 2, dy: m.dy - m.dy / 2 });
        self.log.push("a step that couldn't be measured; half of it back".into());
        self.scroll_px(Move { dx: -(m.dx / 2), dy: -(m.dy / 2) })
    }
    fn lose(&mut self, left: Move) -> Next {
        self.lost = left;
        end("lost track (the page changed as it scrolled)")
    }

    /// The picture's .json: the area, each step's shift, the sticky bands, the live regions and the areas inside
    /// that scroll by themselves.
    pub fn json(&self, w: i32, h: i32, why: &str) -> String {
        let tiles = self.phase == Phase::Tiles;
        let r = if tiles { self.tile_area } else { self.down_area().rect };
        let rect = |r: Rect| format!("\"x\":{},\"y\":{},\"w\":{},\"h\":{}", r.x, r.y, r.w, r.h);
        let list = |items: Vec<String>| items.join(",");
        let mode = if !tiles { "down" } else if self.vert() { "2d" } else { "sideways" };
        let mut j = format!("{{\"window\":{},\"scale\":{},\"mode\":\"{mode}\",\"container\":{{{}}},", self.start.win, self.scale(), rect(r));
        if tiles {
            let b = self.bands;
            let _ = write!(j, "\"bands\":{{\"top\":{},\"bottom\":{},\"left\":{},\"right\":{}}},", b.top, b.bottom, b.left, b.right);
            let _ = write!(j, "\"columns\":{},\"pictures\":{},", self.scan.columns, self.scan.pictures);
        } else {
            let a = self.down_area();
            let _ = write!(j, "\"top_static\":{},\"bottom_static\":{},", a.top, a.bottom);
        }
        let live = self.area.iter().chain(self.area_h.iter().filter(|_| tiles)).flat_map(|a| &a.live);
        // The inner ones in the picture's px (as they were left: unscrolled).
        let inner = self.inner.iter().map(|n| {
            let at = Rect::new(n.r.x - r.x + n.at_x + self.home_x, n.r.y - r.y + n.at_y + self.home_y, n.r.w, n.r.h);
            format!("{{{},\"axis\":\"{}\"}}", rect(at), if n.sideways { "x" } else { "y" })
        });
        let _ = writeln!(
            j,
            "\"steps\":[{}],\"live\":[{}],\"inner\":[{}],\"width\":{w},\"height\":{h},\"end\":\"{why}\"}}",
            list(self.steps.iter().map(i32::to_string).collect()),
            list(live.map(|l| format!("{{{}}}", rect(*l))).collect()),
            list(inner.collect())
        );
        j
    }
}
