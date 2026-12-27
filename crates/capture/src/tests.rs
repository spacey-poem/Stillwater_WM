//! The measuring on made-up windows: a sidebar that stays, a panel that scrolls with a sticky header and
//! footer, light and dark, a short last step, a blinking box, a page with nothing on it. And whole captures,
//! the window played by a test.

use crate::capture::{Capture, Next, Start};
use crate::container::*;
use crate::image::*;
use crate::mosaic::{combine_areas, Bands};
use crate::scan::{Fed, Scan};
use crate::shift::*;
use crate::stitch::Stitcher;

/// Numbers that are the same every time (xorshift).
pub struct Rng(pub u64);
impl Rng {
    pub fn next(&mut self) -> u32 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        (self.0 >> 24) as u32
    }
    pub fn below(&mut self, n: i32) -> i32 {
        (self.next() % n as u32) as i32
    }
}

pub fn fill(img: &mut Image, r: Rect, c: [u8; 3]) {
    let r = r.intersect(img.view().rect());
    for y in r.y..r.bottom() {
        for p in img.row_mut(y)[r.x as usize * 4..r.right() as usize * 4].chunks_exact_mut(4) {
            p.copy_from_slice(&[c[0], c[1], c[2], 255]);
        }
    }
}

/// `from` of `src` at (x, y) of `img`, what fits.
pub fn blit(img: &mut Image, x: i32, y: i32, src: &Image, from: Rect) {
    let from = from.intersect(src.view().rect());
    for r in 0..from.h {
        if y + r >= 0 && y + r < img.h {
            img.row_mut(y + r)[x as usize * 4..][..from.w as usize * 4].copy_from_slice(src.view().span(from.y + r, from.x, from.right()));
        }
    }
}

/// A long page: lines of "text" (random dark/light blocks) with gaps, on bg.
pub fn page(w: i32, h: i32, dark: bool, seed: u64) -> Image {
    let mut p = Image::new(w, h);
    let (bg, ink) = if dark { (24, 220) } else { (245, 30) };
    fill(&mut p, Rect::new(0, 0, w, h), [bg; 3]);
    let mut rng = Rng(seed * 0x9E37_79B9 + 1);
    let mut y = 6;
    while y + 12 < h {
        let mut x = 12 + rng.below(10);
        while x + 40 < w - 12 {
            let word = 10 + rng.below(40);
            for yy in 0..12 {
                for xx in 0..word {
                    if rng.below(4) != 0 {
                        let v = (ink + rng.below(20) - 10) as u8;
                        fill(&mut p, Rect::new(x + xx, y + yy, 1, 1), [v, v / 2 + 40, v]);
                    }
                }
            }
            x += word + 8;
        }
        y += 22;
    }
    p
}

struct Window {
    w: i32,
    h: i32,
    /// right of a 100 px sidebar, under a 20 px title bar
    panel: Rect,
    /// the panel's sticky ones
    header: i32,
    footer: i32,
    dark: bool,
    /// what scrolls (panel.w x anything)
    content: Image,
    offset: i32,
}

impl Window {
    fn new(dark: bool, content: Image) -> Window {
        Window { w: 400, h: 300, panel: Rect::new(100, 20, 300, 280), header: 24, footer: 16, dark, content, offset: 0 }
    }
    fn of_page(dark: bool, h: i32, seed: u64) -> Window {
        Window::new(dark, page(300, h, dark, seed))
    }
    /// The part between the sticky bars.
    fn body(&self) -> Rect {
        let p = self.panel;
        Rect::new(p.x, p.y + self.header, p.w, p.h - self.header - self.footer)
    }
    fn max_offset(&self) -> i32 {
        self.content.h - self.body().h
    }
    fn at(&mut self, offset: i32) -> Image {
        self.offset = offset;
        self.render(0)
    }
    fn render(&self, blink: u8) -> Image {
        let (mut img, p, b) = (Image::new(self.w, self.h), self.panel, self.body());
        fill(&mut img, Rect::new(0, 0, self.w, self.h), [if self.dark { 40 } else { 230 }; 3]);
        fill(&mut img, Rect::new(0, 0, self.w, 20), [90, 90, 140]);
        for y in (30..280).step_by(30) {
            fill(&mut img, Rect::new(10, y, 70, 10), [120, 60, 60]); // sidebar items
        }
        fill(&mut img, Rect::new(p.x, p.y, p.w, self.header), [60, 140, 60]);
        fill(&mut img, Rect::new(p.x + 8, p.y + 6, 80, 10), [250; 3]);
        blit(&mut img, b.x, b.y, &self.content, Rect::new(0, self.offset, b.w, b.h));
        fill(&mut img, Rect::new(p.x, b.bottom(), p.w, self.footer), [140, 60, 140]);
        fill(&mut img, Rect::new(p.x + 200, b.bottom() + 4, 60, 8), [250; 3]);
        if blink != 0 {
            fill(&mut img, Rect::new(p.x + 260, b.y + 40, 24, 24), [blink * 50, 0, 200]);
        }
        img
    }
}

fn down(a: &Image, b: &Image, band: Rect, max: i32, expect: i32) -> Shift {
    register_vertical(a.view(), b.view(), band, max, expect, &[])
}

const BOTH: [bool; 2] = [false, true];

#[test]
fn registers_a_scroll() {
    for dark in BOTH {
        let mut w = Window::of_page(dark, 2000, 7);
        let (a, b) = (w.at(0), w.at(137));
        let s = down(&a, &b, w.panel, w.panel.h - 8, 0);
        assert_eq!(s.dy, 137);
        // Plain rows next to them count too (they didn't change either).
        assert!((w.header..=w.header + 8).contains(&s.top) && (w.footer..=w.footer + 8).contains(&s.bottom), "{s:?}");
        assert!(s.confidence > 0.95);
        let same = down(&b, &b, w.panel, 200, 0);
        assert!(same.same && same.dy == 0);
        // Sideways as down: turned on its side.
        let (ta, tb) = (transposed(a.view(), a.view().rect()), transposed(b.view(), b.view().rect()));
        assert_eq!(register_horizontal(ta.view(), tb.view(), w.panel.transposed(), w.panel.h - 8, 0, &[]).dy, 137);
    }
}

/// Every line starts with the same label ("Line 1:", "Line 2:"), and the probe moves whole lines: the label's
/// columns don't change, yet they are the area's (Chrome's list cut them off).
#[test]
fn same_labels_belong() {
    for dark in BOTH {
        let mut w = Window::of_page(dark, 1500, 5);
        let (bg, ink) = if dark { (24, 220) } else { (245, 30) };
        fill(&mut w.content, Rect::new(0, 0, 44, 1500), [bg; 3]);
        for y in (6..1488).step_by(22) {
            fill(&mut w.content, Rect::new(4, y, 14, 12), [ink; 3]);
            fill(&mut w.content, Rect::new(24, y + 2, 8, 8), [ink; 3]);
        }
        let (a, b) = (w.at(44), w.at(44 + 5 * 22)); // five whole lines
        let c = find_container(a.view(), b.view(), 250, 150).unwrap();
        assert_eq!((c.dy, c.rect.x, c.rect.right()), (110, w.body().x, w.body().right()));
    }
}

/// A long page of alike lines, a big step: few rows overlap, all of them alike; a wrong shift matches more
/// rows but a smaller share of them.
#[test]
fn big_step_over_alike_lines() {
    for dark in BOTH {
        let mut w = Window::of_page(dark, 1500, 9);
        for y in (6..1488).step_by(22) {
            fill(&mut w.content, Rect::new(4, y, 200, 12), [if dark { 220 } else { 30 }, 40, 40]);
        }
        let body = w.body().h;
        let (a, b) = (w.at(0), w.at(body - 24));
        assert_eq!(down(&a, &b, w.panel, body, body - 24).dy, body - 24);
    }
}

/// Lines alike but for a number, and a scrollbar shown at the right while it scrolls: its rows look the same
/// at any shift and mustn't make a small one match.
#[test]
fn scrollbar_doesnt_count() {
    for dark in BOTH {
        let line = page(300, 26, dark, 5);
        let mut content = Image::new(300, 1612);
        for i in 0..62 {
            blit(&mut content, 0, i * 26, &line, line.view().rect());
            for d in (0..4).filter(|d| (i >> d) & 1 == 1) {
                let fg = if dark { 220 } else { 20 };
                fill(&mut content, Rect::new(250 + d * 8, i * 26 + 8 + (d % 2) * 3, 6, 9), [fg, fg, 200]);
            }
        }
        let mut w = Window::new(dark, content);
        let body = w.body();
        let mut shot = |offset| {
            let mut img = w.at(offset);
            fill(&mut img, Rect::new(body.right() - 8, body.y, 6, 120), [128; 3]);
            img
        };
        let (a, b) = (shot(0), shot(body.h - 40));
        assert_eq!(down(&a, &b, body, body.h, body.h - 40).dy, body.h - 40);
    }
}

#[test]
fn finds_the_container() {
    for dark in BOTH {
        let mut w = Window::of_page(dark, 1500, 11);
        let a = w.at(50);
        w.offset = 50 + 112;
        let b = w.render(2); // the box blinks too
        let c = find_container(a.view(), b.view(), 250, 150).unwrap();
        // Between the sticky bars, its margins included (snapped).
        assert_eq!((c.dy, c.rect), (112, w.body()));
        // The blinking box is live and nothing else is.
        let blink = Rect::new(w.panel.x + 260, w.body().y + 40, 24, 24);
        assert!(c.live.iter().any(|l| !l.intersect(blink).empty()));
        assert!(c.live.iter().all(|l| l.w * l.h <= 48 * 48), "{:?}", c.live);
        // The sidebar doesn't scroll.
        assert!(find_container(a.view(), a.view(), 40, 100).is_err());
    }
}

#[test]
fn a_flat_page_says_nothing() {
    let mut content = Image::new(300, 1500);
    fill(&mut content, Rect::new(0, 0, 300, 1500), [245; 3]);
    let mut w = Window::new(false, content);
    let (a, b) = (w.at(0), w.at(100));
    assert!(find_container(a.view(), b.view(), 250, 150).is_err());
}

/// A pop-up (a link's status bubble) in one step's picture, at the area's bottom: the next step shows those rows
/// again without it, and the tall picture has none of it.
#[test]
fn a_popup_is_mended() {
    for dark in BOTH {
        let mut w = Window::of_page(dark, 900, 31);
        let body = w.body();
        let mut prev = w.at(0);
        let mut st = Stitcher::new(prev.view(), body, 0, 1 << 20);
        let (mut mended, mut first) = (0, true);
        while w.offset < w.max_offset() {
            let was = w.offset;
            let mut cur = w.at((was + body.h - 64).min(w.max_offset()));
            if std::mem::take(&mut first) {
                fill(&mut cur, Rect::new(body.x + 4, body.bottom() - 22, 140, 18), [60, 60, 64]);
            }
            let s = down(&prev, &cur, body, body.h, body.h - 64);
            assert_eq!(s.dy, w.offset - was);
            for p in st.patches(cur.view(), s.dy, 0).iter().filter(|p| !p.loaded) {
                st.apply(p);
                mended += 1;
            }
            st.add(cur.view(), s.dy);
            prev = cur;
        }
        assert_eq!(mended, 1);
        assert!(st.rows_from(0) == w.content.px);
    }
}

/// A page whose pictures load late, with a header that begins to stick: measured by its small pieces, the
/// pictures mended, the header told from them.
#[test]
fn late_pictures_and_a_header() {
    const W: i32 = 640;
    for dark in BOTH {
        let (text, pics, head) = (page(W, 1600, dark, 51), page(W, 1600, !dark, 52), page(W, 40, !dark, 53));
        let render = |off: i32, loaded: bool, stuck: bool| {
            let mut img = Image::new(W, 400);
            blit(&mut img, 0, 0, &text, Rect::new(0, off, W, 400));
            for k in 0..4 {
                let at = Rect::new(20 + k * 155, 250, 130, 120); // a row of four pictures
                if loaded {
                    blit(&mut img, at.x, at.y - off, &pics, at);
                } else {
                    fill(&mut img, Rect::new(at.x, at.y - off, at.w, at.h), [240; 3]);
                }
            }
            if stuck {
                blit(&mut img, 0, 0, &head, head.view().rect());
            }
            img
        };
        let area = Rect::new(0, 0, W, 400);
        let (a, b, c) = (render(0, false, false), render(200, true, true), render(400, true, true));
        let s = down(&a, &b, area, 400, 0);
        assert!(s.dy == 200 && s.confidence >= 0.8, "{s:?}");
        let mut st = Stitcher::new(a.view(), area, 0, 10000);
        let (stuck, put): (Vec<_>, Vec<_>) = st.patches(b.view(), 200, 0).into_iter().partition(|p| st.sticks(c.view(), p));
        assert!(put.len() >= 4, "{} {}", put.len(), stuck.len());
        for p in &put {
            st.apply(p);
        }
        st.add(b.view(), 200);
        let want = render(0, true, false);
        let got = st.rows_from(0);
        for y in 200..370 {
            let row = &got[y as usize * W as usize * 4..][..W as usize * 4];
            if y < 240 {
                assert!(row == want.view().row(y), "the header is in row {y}");
            } else if y >= 250 {
                // As the eye sees it: a placeholder's grey may be near the picture's own.
                assert!((0..W as usize).all(|x| alike(pixel(row, x), want.view().at(x as i32, y), 10)), "row {y}");
            }
        }
    }
}

/// A page with a carousel across it and a list in it: who took a scroll.
#[test]
fn who_took_it() {
    const W: i32 = 640;
    const H: i32 = 480;
    for dark in BOTH {
        let (text, cards) = (page(W, 2000, dark, 31), page(3000, 120, !dark, 32));
        let (rows, left) = (page(200, 1200, !dark, 33), page(60, H, dark, 34));
        let render = |off: i32, car: i32, list: i32| {
            let mut img = Image::new(W, H);
            blit(&mut img, 0, 0, &text, Rect::new(0, off, W, H));
            blit(&mut img, 100, 60 - off, &cards, Rect::new(car, 0, 500, 120));
            blit(&mut img, 300, 240 - off, &rows, Rect::new(0, list, 200, 200));
            blit(&mut img, 0, 0, &left, left.view().rect());
            img
        };
        let (area, all) = (Rect::new(0, 0, W, H), Rect::default());
        let took = |a: &Image, b: &Image, side, x, y, fixed: &[u8]| who_took(a.view(), b.view(), area, side, x, y, fixed, all);
        let a = render(0, 0, 0);
        // The page: the still column is the only thing that stays, known from the first probe.
        let (first, step) = (render(37, 0, 0), render(337, 0, 0));
        let fixed = still_cells(a.view(), first.view(), area, false);
        let t = took(&first, &step, false, 350, 100, &fixed);
        assert!(t.who == Who::Area && t.part() < 3, "{t:?}");
        assert_eq!(took(&step, &first, false, 350, 100, &fixed).who, Who::Area); // and up
        // The carousel, sideways; the list, down.
        let t = took(&a, &render(0, 41, 0), true, 350, 100, &[]);
        assert!(t.who == Who::Inner && t.inner.w > 400 && t.inner.intersect(Rect::new(92, 52, 516, 136)) == t.inner, "{t:?}");
        let t = took(&a, &render(0, 0, 90), false, 400, 340, &fixed);
        assert!(t.who == Who::Inner && t.inner.intersect(Rect::new(292, 232, 216, 216)) == t.inner, "{t:?}");
        // The list as the area: the page around it moved (it was at its end), or not.
        let list = Rect::new(300, 240, 200, 200);
        let (x, y) = moved_around(a.view(), first.view(), list, false).unwrap();
        assert!(!list.contains(x, y));
        assert!(outside_went(a.view(), first.view(), list, 37) && !outside_went(a.view(), first.view(), list, 50));
        assert!(moved_around(a.view(), render(0, 0, 90).view(), list, false).is_none());
        // Nothing; and something that changes by itself away from the point.
        assert_eq!(took(&a, &a, false, 400, 340, &fixed).who, Who::Nothing);
        assert_eq!(took(&a, &render(0, 90, 0), false, 400, 400, &fixed).who, Who::Nothing);
        // A point away from both, off the sides.
        let avoid = [Rect::new(100, 60, 500, 120), list];
        let (x, y) = scroll_point(a.view(), area, &avoid, (350, 100)).unwrap();
        assert!(avoid.iter().all(|r| !r.grown(8).contains(x, y)) && area.grown(-24).contains(x, y));
        assert!(scroll_point(a.view(), area, &[area], (x, y)).is_none());
    }
}

/// Two columns of text a wide plain gap apart are one area; a panel that moves otherwise isn't.
#[test]
fn gaps_are_crossed() {
    for dark in BOTH {
        let (l, m, o) = (page(160, 900, dark, 41), page(160, 900, dark, 42), page(100, 900, dark, 43));
        let render = |off: i32, other: i32| {
            let mut img = Image::new(700, 400);
            fill(&mut img, Rect::new(0, 0, 700, 400), [if dark { 30 } else { 250 }; 3]);
            blit(&mut img, 20, 20, &l, Rect::new(0, off + 20, 160, 360));
            blit(&mut img, 280, 20, &m, Rect::new(0, off + 20, 160, 360));
            blit(&mut img, 590, 20, &o, Rect::new(0, other + 20, 100, 360));
            img
        };
        let a = render(0, 0);
        for to in [render(40, 0), render(40, 17)] {
            let c = find_container(a.view(), to.view(), 60, 200).unwrap();
            assert_eq!(c.dy, 40);
            // The panel's plain margin may join, not its text.
            assert!(c.rect.x <= 40 && (420..=604).contains(&c.rect.right()), "{:?}", c.rect);
        }
    }
}

/// A window whose panel scrolls both ways: a 40 px column at its left that moves down only (a frozen first
/// column), a 24 px header that moves sideways only, a plain footer that stays.
struct Window2D {
    panel: Rect,
    left: i32,
    header: i32,
    footer: i32,
    content: Image,
    side: Image,
    head: Image,
    x: i32,
    y: i32,
}

impl Window2D {
    fn new(dark: bool, w: i32, h: i32) -> Window2D {
        Window2D {
            panel: Rect::new(100, 20, 300, 280),
            left: 40,
            header: 24,
            footer: 16,
            content: page(w, h, dark, 11),
            side: page(40, h, dark, 12),
            head: page(w, 24, !dark, 13),
            x: 0,
            y: 0,
        }
    }
    fn body(&self) -> (i32, i32) {
        (self.panel.w - self.left, self.panel.h - self.header - self.footer)
    }
    fn scroll(&mut self, dx: i32, dy: i32) {
        let (w, h) = self.body();
        self.x = (self.x + dx).clamp(0, self.content.w - w);
        self.y = (self.y + dy).clamp(0, self.content.h - h);
    }
    fn draw(&self, img: &mut Image, p: Rect, from: Rect) {
        fill(img, Rect::new(p.x, p.y, self.left, self.header), [200, 120, 40]);
        blit(img, p.x + self.left, p.y, &self.head, Rect::new(from.x, 0, from.w, self.header));
        blit(img, p.x, p.y + self.header, &self.side, Rect::new(0, from.y, self.left, from.h));
        blit(img, p.x + self.left, p.y + self.header, &self.content, from);
        fill(img, Rect::new(p.x, p.y + self.header + from.h, p.w, self.footer), [140, 60, 140]);
    }
    /// The whole of the panel as it should come out.
    fn full(&self) -> Image {
        let mut img = Image::new(self.left + self.content.w, self.header + self.content.h + self.footer);
        let all = img.view().rect();
        self.draw(&mut img, all, self.content.view().rect());
        img
    }
    fn render(&self) -> Image {
        let mut img = Image::new(420, 320);
        fill(&mut img, Rect::new(0, 0, 420, 320), [230; 3]);
        fill(&mut img, Rect::new(0, 0, 420, 20), [90, 90, 140]);
        for y in (30..280).step_by(30) {
            fill(&mut img, Rect::new(10, y, 70, 10), [120, 60, 60]);
        }
        let (w, h) = self.body();
        self.draw(&mut img, self.panel, Rect::new(self.x, self.y, w, h));
        img
    }
}

/// Both probes, the area from the two, then the serpentine to the end: the picture is the panel's whole, pixel
/// for pixel; the same with a panel as tall as its view (sideways only).
#[test]
fn scans_both_ways() {
    for (dark, w, h) in [(false, 900, 700), (true, 900, 700), (false, 1000, 240), (true, 1000, 240)] {
        let mut win = Window2D::new(dark, w, h);
        let vertical = h > win.body().1;
        let a = win.render();
        win.scroll(37, 0);
        let b = win.render();
        win.scroll(-37, 0);
        let hc = find_container_h(a.view(), b.view(), 250, 150).unwrap();
        assert_eq!((hc.dy, hc.rect.right()), (37, win.panel.right()));
        assert!((win.panel.x + 40..=win.panel.x + 56).contains(&(hc.rect.x + hc.top)));
        let (mut area, mut bands) = (hc.rect, Bands { left: hc.top, right: hc.bottom, ..Default::default() });
        if vertical {
            win.scroll(0, 53);
            let d = win.render();
            win.scroll(0, -53);
            let vc = find_container(a.view(), d.view(), 250, 150).unwrap();
            assert_eq!(vc.dy, 53);
            (area, bands) = combine_areas(&vc, &hc).unwrap();
        }
        let mut scan = Scan::new(a.view(), area, bands, vertical, 100000, Vec::new());
        let mut r = Fed::More;
        for _ in 0..400 {
            if r != Fed::More {
                break;
            }
            let m = scan.next();
            win.scroll(m.dx, m.dy);
            r = scan.feed(win.render().view(), m);
        }
        assert_eq!(r, Fed::End, "at {},{}: {:?}", scan.x, scan.y, scan.last);
        assert!(!vertical || scan.columns >= 3);
        // The panel's part the area covers, all of its content.
        let (out, full) = (scan.mosaic.whole(), win.full());
        let (x0, y0) = (area.x - win.panel.x, area.y - win.panel.y);
        assert_eq!((out.w, out.h), (full.w - x0 - (win.panel.right() - area.right()), full.h - y0 - (win.panel.bottom() - area.bottom())));
        assert!((0..out.h).all(|y| out.view().row(y) == full.view().span(y0 + y, x0, x0 + out.w)));
    }
}

/// A capture from the first probe to the end, the window played here: `gain` picture px a logical px.
fn play(mut c: Capture, gain: f64, mut scroll: impl FnMut(i32, i32) -> Image) -> (Capture, String) {
    let mut next = c.probe();
    for _ in 0..500 {
        match next {
            Next::End(why) => {
                c.finish();
                return (c, why);
            }
            Next::Scroll(dx, dy) => next = c.feed(scroll((dx * gain).round() as i32, (dy * gain).round() as i32)),
        }
    }
    panic!("no end: {}", c.status());
}

fn start(x: f64, y: f64, cap: i32) -> Start {
    Start { win: 1, x, y, scale: 1.0, cap, here: false, debug: true }
}

#[test]
fn captures_a_page_from_its_middle() {
    for (dark, h, gain) in [(false, 1000, 1.0), (true, 1234, 2.5), (false, 3000, 4.0)] {
        let mut w = Window::of_page(dark, h, 23);
        let mut blink = 0;
        let first = w.at(300);
        let (c, why) = play(Capture::new(start(250.0, 150.0, 30000), first), gain, |_, dy| {
            w.offset = (w.offset + dy).clamp(0, w.max_offset());
            blink = (blink + 1) % 3; // the box blinks between pictures
            w.render(blink)
        });
        assert_eq!(why, "the end", "{:#?}", c.log);
        assert_eq!((c.stitch.width(), c.stitch.height()), (300, h), "{:#?} {}", c.log, c.json(0, 0, ""));
        let got = c.stitch.rows_from(0);
        // Left of the blinking box.
        assert!((0..h).all(|y| got[y as usize * 1200..][..150 * 4] == *w.content.view().span(y, 0, 150)));
        // The way back is to where it was.
        assert_eq!((c.way_back().1 * gain).round() as i32, 300 - w.offset);
        assert!(c.json(300, h, &why).contains("\"mode\":\"down\""));
    }
}

#[test]
fn stops_at_the_cap() {
    let mut w = Window::of_page(false, 3000, 23);
    let first = w.at(0);
    let (c, why) = play(Capture::new(start(250.0, 150.0, 700), first), 1.0, |_, dy| {
        w.offset = (w.offset + dy).clamp(0, w.max_offset());
        w.render(0)
    });
    // The area's own still rows at the bottom always go on.
    assert!(why == "the cap" && (700..=708).contains(&c.stitch.height()), "{why} {}", c.stitch.height());
}

#[test]
fn captures_both_ways() {
    let mut w = Window2D::new(false, 900, 700);
    w.scroll(90, 120);
    let first = w.render();
    let (c, why) = play(Capture::new(start(250.0, 150.0, 30000), first), 3.0, |dx, dy| {
        w.scroll(dx, dy);
        w.render()
    });
    assert_eq!(why, "the end", "{:#?}", c.log);
    let (out, full) = (c.scan.mosaic.whole(), w.full());
    // The area leaves out the header's plain corner and what is still below it: compared from its own corner.
    let find = (0..=full.h - out.h).flat_map(|y| (0..=full.w - out.w).map(move |x| (x, y)));
    assert!(find.into_iter().any(|(x, y)| (0..out.h).all(|r| out.view().row(r) == full.view().span(y + r, x, x + out.w))), "{}x{}", out.w, out.h);
}

#[test]
fn a_sidebar_isnt_scrollable() {
    let w = Window::of_page(false, 1000, 3);
    let first = w.render(0);
    let (c, why) = play(Capture::new(start(50.0, 100.0, 30000), first), 1.0, |_, _| w.render(0));
    assert!(why.starts_with("not scrollable here"), "{why}");
    assert!(!c.has_picture());
}

/// Pictures that make no sense at all: it may lose track, never fall over.
#[test]
fn noise_ends_quietly() {
    let mut rng = Rng(77);
    for (w, h) in [(1, 1), (3, 200), (200, 3), (64, 64), (257, 131)] {
        for round in 0..20 {
            let mut noise = || {
                let mut img = Image::new(w, h);
                for p in &mut img.px {
                    *p = if round % 2 == 0 { rng.next() as u8 } else { rng.below(2) as u8 * 90 };
                }
                img
            };
            let first = noise();
            let mut n = 0;
            play(Capture::new(start(w as f64 / 2.0, h as f64 / 2.0, 500), first.clone()), 1.0, |_, _| {
                n += 1;
                if n % 3 == 0 { first.clone() } else { noise() }
            });
        }
    }
}

// ---- screenshots ----

fn unpacked(data: &[u8]) -> (u32, u32, usize, Vec<u8>) {
    let mut r = png::Decoder::new(std::io::Cursor::new(data)).read_info().unwrap();
    let mut px = vec![0; r.output_buffer_size().unwrap()];
    let i = r.next_frame(&mut px).unwrap();
    (i.width, i.height, i.color_type.samples(), px)
}

#[test]
fn a_png_is_the_picture() {
    let p = page(337, 211, false, 5);
    let (w, h, n, px) = unpacked(&crate::pack::png(&p, png::Compression::Balanced).unwrap());
    assert_eq!((w, h, n), (337, 211, 3));
    assert!(px.chunks_exact(3).zip(p.px.chunks_exact(4)).all(|(a, b)| a == &b[..3]));
    // Half clear: the colours come out as they were before they were multiplied.
    let mut p = Image::new(2, 1);
    p.px.copy_from_slice(&[100, 50, 0, 128, 0, 0, 0, 0]);
    let (_, _, n, px) = unpacked(&crate::pack::png(&p, png::Compression::Balanced).unwrap());
    assert_eq!((n, &px[..]), (4, &[199, 100, 0, 128, 0, 0, 0, 0][..]));
}

#[test]
fn what_was_drawn_lies_over() {
    let mut p = Image::new(4, 3);
    fill(&mut p, Rect::new(0, 0, 4, 3), [200; 3]);
    let mut layer = Image::new(3, 3);
    layer.px.chunks_exact_mut(4).for_each(|c| c.copy_from_slice(&[128, 0, 0, 128]));
    layer.px[..4].copy_from_slice(&[0; 4]);
    crate::pack::lay_over(&mut p, &layer, 2, -1); // hangs out on three sides
    let v = p.view();
    assert_eq!((v.at(1, 0), v.at(2, 0), v.at(3, 1), v.at(3, 2)), ([200, 200, 200, 255], [228, 100, 100, 255], [228, 100, 100, 255], [200, 200, 200, 255]));
    crate::pack::lay_over(&mut p, &layer, 900, 900);
}

#[test]
fn text_is_made_dark_on_light() {
    let mut p = Image::new(60, 20);
    fill(&mut p, Rect::new(0, 0, 60, 20), [20; 3]);
    fill(&mut p, Rect::new(10, 5, 4, 10), [240; 3]);
    let (g, line) = crate::pack::for_reading(&p, 1.0);
    assert_eq!((g.w, g.h, line), (180, 60, true));
    assert!(g.px[0] > 230 && g.px[30 * 180 + 36] < 25, "{} {}", g.px[0], g.px[30 * 180 + 36]);
    assert_eq!(unpacked(&g.png().unwrap()).2, 1);
    // A large one isn't blown up past what tesseract takes, nor is a sharp one.
    let (g, line) = crate::pack::for_reading(&Image::new(4000, 100), 1.0);
    assert_eq!((g.w, g.h, line), (8000, 200, false));
    assert_eq!(crate::pack::for_reading(&Image::new(50, 50), 3.0).0.w, 50);
}

#[test]
fn an_apps_name_is_no_path() {
    use crate::still::folder_name;
    for (raw, name) in [
        ("org.gnome.Nautilus", "org.gnome.Nautilus"),
        ("../../etc/passwd", "etc_passwd"),
        ("..", "Unknown"),
        ("/", "Unknown"),
        (".hidden", "hidden"),
        ("a//\0\nb", "a_b"),
        ("Éditeur de texte", "Éditeur de texte"),
    ] {
        assert_eq!(folder_name(raw), name);
    }
    assert!(folder_name(&"é".repeat(100)).len() <= 80);
}

#[test]
fn never_over_a_file_that_is_there() {
    use std::os::fd::AsFd;
    let at = std::env::temp_dir().join(format!("capture-test-{}", std::process::id()));
    std::fs::create_dir_all(&at).unwrap();
    let dir = std::fs::File::open(&at).unwrap();
    let sub = crate::still::folder_in(dir.as_fd(), "app").unwrap();
    let names: Vec<_> = (0..3).map(|_| crate::still::write_new(sub.as_fd(), "x", b"p").unwrap()).collect();
    assert_eq!(names, ["x", "x-1", "x-2"]);
    std::fs::remove_dir_all(&at).unwrap();
}

#[test]
fn ffmpegs_encoders() {
    use crate::record::{arguments, encoder_in};
    assert_eq!(encoder_in(" V....D libx264rgb  x\n V.S..D mpeg4  MPEG-4 part 2\n V....D h264_vaapi  H.264\n"), Some("h264_vaapi"));
    assert_eq!(encoder_in(" ------\n A....D aac  AAC"), None);
    let a = arguments("libx264", 641, 480, 30, true);
    assert!(a.contains(&"641x480".to_string()) && a.contains(&"pulse".to_string()) && a.last().unwrap() == "/proc/self/fd/1");
    assert!(!arguments("mpeg4", 640, 480, 30, false).contains(&"pulse".to_string()));
}
