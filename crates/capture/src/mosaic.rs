//! The 2D picture, for an area that scrolls sideways (and maybe down too).

use crate::container::{cells_of, popup_boxes, Container, CELL};
use crate::image::{difference, pixel, Image, Rect, View};
use crate::segment::Grid;

/// Who may write a pixel of a canvas.
#[derive(Clone, Copy)]
enum Rank {
    /// the first picture to show it wins (as the Stitcher keeps rows it has)
    First,
    /// the picture that ranks highest there (a tie: the later)
    Of(i32),
}

/// A growing picture, each pixel with the rank it was written at.
#[derive(Default)]
struct Canvas {
    /// in use
    w: i32,
    h: i32,
    /// held
    cw: i32,
    ch: i32,
    px: Vec<u8>,
    rank: Vec<i32>,
}

/// No picture showed this pixel yet.
const NOTHING: i32 = i32::MIN;

impl Canvas {
    fn index(&self, x: i32, y: i32) -> usize {
        y as usize * self.cw as usize + x as usize
    }
    fn grow(&mut self, w: i32, h: i32) {
        if w <= self.cw && h <= self.ch {
            return;
        }
        let more = |want: i32, have: i32| if want > have { want.max(have + have / 2) } else { have };
        let (nw, nh) = (more(w, self.cw), more(h, self.ch));
        let mut px = vec![0u8; nw as usize * nh as usize * 4];
        let mut rank = vec![NOTHING; nw as usize * nh as usize];
        for y in 0..self.h as usize {
            let (from, to, n) = (y * self.cw as usize, y * nw as usize, self.w as usize);
            px[to * 4..][..n * 4].copy_from_slice(&self.px[from * 4..][..n * 4]);
            rank[to..][..n].copy_from_slice(&self.rank[from..][..n]);
        }
        (self.px, self.rank, self.cw, self.ch) = (px, rank, nw, nh);
    }
    fn covered(&self, x: i32, y: i32) -> bool {
        x >= 0 && y >= 0 && x < self.w && y < self.h && self.rank[self.index(x, y)] != NOTHING
    }
    fn at(&self, x: i32, y: i32) -> [u8; 4] {
        pixel(&self.px, self.index(x, y))
    }
    /// Pixels x0..x1 of row y.
    fn span(&self, y: i32, x0: i32, x1: i32) -> &[u8] {
        &self.px[self.index(x0, y) * 4..self.index(x1, y) * 4]
    }
    fn set(&mut self, x: i32, y: i32, p: [u8; 4]) {
        let i = self.index(x, y) * 4;
        self.px[i..i + 4].copy_from_slice(&p);
    }
    /// f's `src` at (x, y); grows to fit.
    fn put(&mut self, f: View, src: Rect, x: i32, y: i32, rank: Rank) {
        let src = src.intersect(f.rect());
        if src.empty() || x < 0 || y < 0 {
            return;
        }
        self.grow(x + src.w, y + src.h);
        let n = src.w as usize;
        for r in 0..src.h {
            let from = f.span(src.y + r, src.x, src.right());
            let i = self.index(x, y + r);
            let (to, ranks) = (&mut self.px[i * 4..][..n * 4], &mut self.rank[i..][..n]);
            for ((to, from), have) in to.chunks_exact_mut(4).zip(from.chunks_exact(4)).zip(ranks) {
                let mine = match rank {
                    Rank::First if *have == NOTHING => NOTHING + 1,
                    Rank::Of(k) if *have == NOTHING || k >= *have => k,
                    _ => continue,
                };
                *have = mine;
                to.copy_from_slice(from);
            }
        }
        self.w = self.w.max(x + src.w);
        self.h = self.h.max(y + src.h);
    }
}

/// The area's edges that stay put.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Bands {
    pub top: i32,
    pub bottom: i32,
    pub left: i32,
    pub right: i32,
}

/// Each picture's body (the area less its sticky bands) where its content sits; the header and footer along
/// the top and bottom (they move sideways only), the side columns that stay put (they move down only) at
/// the sides, the corners. A band may hold a few of the content's own plain rows next to it (they looked
/// still in the probe): so each band pixel is the one of the picture nearest that edge (the header's from
/// the topmost, the right side's from the rightmost), which shows them as they are there.
#[derive(Default)]
pub struct Mosaic {
    area: Rect,
    body_rect: Rect,
    bands: Bands,
    max_w: i32,
    max_h: i32,
    bg: [u8; 4],
    body: Canvas,
    top: Canvas,
    bottom: Canvas,
    left: Canvas,
    right: Canvas,
    /// top left, top right, bottom left, bottom right
    corners: [Canvas; 4],
}

impl Mosaic {
    /// `max_w`, `max_h`: the body's most px (the cap).
    pub fn new(first: View, area: Rect, bands: Bands, max_w: i32, max_h: i32) -> Mosaic {
        let area = area.intersect(first.rect());
        let left = bands.left.clamp(0, (area.w - 1).max(0));
        let right = bands.right.clamp(0, (area.w - left - 1).max(0));
        let top = bands.top.clamp(0, (area.h - 1).max(0));
        let bottom = bands.bottom.clamp(0, (area.h - top - 1).max(0));
        let body_rect = Rect::new(area.x + left, area.y + top, area.w - left - right, area.h - top - bottom);
        let mut bg = if body_rect.empty() { [0; 4] } else { first.at(body_rect.x, body_rect.y) };
        bg[3] = 255;
        let bands = Bands { top, bottom, left, right };
        let mut m = Mosaic { area, body_rect, bands, max_w: max_w.max(1), max_h: max_h.max(1), bg, ..Default::default() };
        m.add(first, 0, 0);
        m
    }
    pub fn width(&self) -> i32 {
        self.body.w
    }
    pub fn height(&self) -> i32 {
        self.body.h
    }
    /// The body's place in the pictures.
    pub fn body_rect(&self) -> Rect {
        self.body_rect
    }
    /// Pixels x0..x1 of the body's row y so far.
    pub fn span(&self, y: i32, x0: i32, x1: i32) -> &[u8] {
        self.body.span(y, x0, x1)
    }
    fn shown(&self, f: View) -> bool {
        f.w >= self.area.right() && f.h >= self.area.bottom() && !self.body_rect.empty()
    }
    /// A picture whose body shows the content at (ox, oy) (px right and down of the first's). What fits is
    /// kept; false when some of it was past the cap.
    pub fn add(&mut self, f: View, ox: i32, oy: i32) -> bool {
        if !self.shown(f) {
            return false;
        }
        let (ox, oy) = (ox.max(0), oy.max(0));
        let (a, r) = (self.area, self.body_rect);
        // What fits under the cap.
        let (w, h) = (r.w.min(self.max_w - ox), r.h.min(self.max_h - oy));
        if w <= 0 || h <= 0 {
            return false;
        }
        let Bands { top, bottom, left, right } = self.bands;
        self.body.put(f, Rect::new(r.x, r.y, w, h), ox, oy, Rank::First);
        // Each band from the picture nearest its edge (ranks: the topmost for the header, and so on). A
        // band that isn't there is an empty rectangle: nothing is put.
        self.top.put(f, Rect::new(r.x, a.y, w, top), ox, 0, Rank::Of(-oy));
        self.bottom.put(f, Rect::new(r.x, r.bottom(), w, bottom), ox, 0, Rank::Of(oy));
        self.left.put(f, Rect::new(a.x, r.y, left, h), 0, oy, Rank::Of(-ox));
        self.right.put(f, Rect::new(r.right(), r.y, right, h), 0, oy, Rank::Of(ox));
        let [tl, tr, bl, br] = &mut self.corners;
        tl.put(f, Rect::new(a.x, a.y, left, top), 0, 0, Rank::Of(-ox - oy));
        tr.put(f, Rect::new(r.right(), a.y, right, top), 0, 0, Rank::Of(ox - oy));
        bl.put(f, Rect::new(a.x, r.bottom(), left, bottom), 0, 0, Rank::Of(oy - ox));
        br.put(f, Rect::new(r.right(), r.bottom(), right, bottom), 0, 0, Rank::Of(ox + oy));
        w == r.w && h == r.h
    }
    /// Before add(): where f shows again what is kept, small boxes that differ (a pop-up one of them had) are
    /// taken from f. The boxes mended.
    pub fn repair(&mut self, f: View, ox: i32, oy: i32) -> usize {
        const DIFF: i32 = 60;
        let r = self.body_rect;
        if !self.shown(f) {
            return 0;
        }
        let (ox, oy) = (ox.max(0), oy.max(0));
        let mut cell = Grid::new(cells_of(r.w), cells_of(r.h));
        let mut seen = vec![false; cell.cell.len()];
        let (mut count, mut cells) = (0, 0);
        for y in 0..r.h {
            let row = f.span(r.y + y, r.x, r.right());
            let at = cell.index(0, y / CELL);
            for x in 0..r.w {
                if !self.body.covered(ox + x, oy + y) {
                    continue;
                }
                let c = at + (x / CELL) as usize;
                cells += !seen[c] as usize;
                seen[c] = true;
                if cell.cell[c] == 0 && difference(pixel(row, x as usize), self.body.at(ox + x, oy + y)) > DIFF {
                    cell.cell[c] = 1;
                    count += 1;
                }
            }
        }
        if count == 0 || count * 4 > cells {
            return 0; // nothing, or the page changed
        }
        let boxes = popup_boxes(&mut cell, r.w, r.h, r.w, r.h).unwrap_or_default();
        for b in &boxes {
            for y in b.y..b.bottom() {
                for x in b.x..b.right() {
                    if self.body.covered(ox + x, oy + y) {
                        self.body.set(ox + x, oy + y, f.at(r.x + x, r.y + y));
                    }
                }
            }
        }
        boxes.len()
    }
    /// The whole picture, bands and all.
    pub fn whole(&self) -> Image {
        let Bands { top, bottom, left, right } = self.bands;
        let (w, h) = (self.body.w, self.body.h);
        let mut out = Image::new(left + w + right, top + h + bottom);
        for p in out.px.chunks_exact_mut(4) {
            p.copy_from_slice(&self.bg);
        }
        let [tl, tr, bl, br] = &self.corners;
        for (c, dx, dy, max_w, max_h) in [
            (tl, 0, 0, left, top),
            (&self.top, left, 0, w, top),
            (tr, left + w, 0, right, top),
            (&self.left, 0, top, left, h),
            (&self.body, left, top, w, h),
            (&self.right, left + w, top, right, h),
            (bl, 0, top + h, left, bottom),
            (&self.bottom, left, top + h, w, bottom),
            (br, left + w, top + h, right, bottom),
        ] {
            for y in 0..c.h.min(max_h) {
                let row = out.row_mut(dy + y);
                for x in 0..c.w.min(max_w) {
                    if c.covered(x, y) {
                        row[(dx + x) as usize * 4..][..4].copy_from_slice(&c.at(x, y));
                    }
                }
            }
        }
        out
    }
}

/// One area from the vertical probe's (`v`) and the sideways probe's (`h`) finds: both rectangles, the header
/// and footer from v, the still side columns from h. None when they are other areas (a table that scrolls
/// sideways inside a page that scrolls down): little of them in common.
pub fn combine_areas(v: &Container, h: &Container) -> Option<(Rect, Bands)> {
    let size = |r: Rect| r.w as i64 * r.h as i64;
    let both = v.rect.intersect(h.rect);
    if both.empty() || size(both) * 2 < size(v.rect).min(size(h.rect)) {
        return None;
    }
    let area = v.rect.unite(h.rect);
    let bands = Bands {
        top: (v.rect.y + v.top - area.y).max(0),
        bottom: (area.bottom() - (v.rect.bottom() - v.bottom)).max(0),
        left: (h.rect.x + h.top - area.x).max(0),
        right: (area.right() - (h.rect.right() - h.bottom)).max(0),
    };
    (bands.left + bands.right < area.w && bands.top + bands.bottom < area.h).then_some((area, bands))
}
