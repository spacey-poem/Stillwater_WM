//! The tall picture: the container's rows of the first frame, then each step's newly shown rows, then the
//! last frame's footer.

use crate::container::{cells_of, popup_boxes, CELL};
use crate::image::{alike, difference, pixel, Rect, View};
use crate::segment::Grid;

/// What the rows a frame shows again say was wrong in what is kept.
#[derive(Clone, Debug, Default)]
pub struct Patch {
    /// it was plain (a picture that loaded once it was in view); else a pop-up that was there for one picture
    pub loaded: bool,
    /// frame row y (from the area's top) is kept row y + up
    pub up: i32,
    /// from the area's corner, in the frame, with their pixels
    pub at: Vec<(Rect, Vec<u8>)>,
}

impl Patch {
    fn take(&mut self, f: View, area: Rect, r: Rect) {
        let mut px = Vec::with_capacity(r.w as usize * r.h as usize * 4);
        for y in r.y..r.bottom() {
            px.extend_from_slice(f.span(area.y + y, area.x + r.x, area.x + r.right()));
        }
        self.at.push((r, px));
    }
    /// Its highest row.
    pub fn top(&self) -> i32 {
        self.at.iter().map(|(r, _)| r.y).min().unwrap_or(i32::MAX)
    }
}

#[derive(Default)]
pub struct Stitcher {
    rect: Rect,
    bottom: i32,
    cap: i32,
    capped: bool,
    rows: Vec<u8>,
    /// Kept rows changed since taken by changed(): from this one on.
    dirty: i32,
}

impl Stitcher {
    /// `bottom`: the container's footer rows (left for finish()). `cap`: the most rows kept.
    pub fn new(first: View, rect: Rect, bottom: i32, cap: i32) -> Stitcher {
        let rect = rect.intersect(first.rect());
        let bottom = bottom.clamp(0, (rect.h - 1).max(0));
        let mut s = Stitcher { rect, bottom, cap: cap.max(1), ..Default::default() };
        s.append(first, 0, rect.h - bottom);
        s
    }
    pub fn width(&self) -> i32 {
        self.rect.w
    }
    pub fn height(&self) -> i32 {
        match self.row_bytes() {
            0 => 0,
            n => (self.rows.len() / n) as i32,
        }
    }
    /// The kept rows from `y` on.
    pub fn rows_from(&self, y: i32) -> &[u8] {
        &self.rows[y as usize * self.row_bytes()..]
    }
    /// The first row changed or added since the last time this was asked.
    pub fn changed(&mut self) -> i32 {
        let h = self.height();
        std::mem::replace(&mut self.dirty, h)
    }
    /// Appends the rows a step of `dy` showed. False once the cap is reached.
    pub fn add(&mut self, frame: View, dy: i32) -> bool {
        let end = self.rect.h - self.bottom;
        self.append(frame, end - dy.clamp(0, end), end);
        !self.capped
    }
    /// Appends the footer from the last frame (past the cap too).
    pub fn finish(&mut self, last: View) {
        let (capped, cap) = (self.capped, self.cap);
        self.cap = self.height() + self.bottom;
        self.append(last, self.rect.h - self.bottom, self.rect.h);
        (self.capped, self.cap) = (capped, cap);
    }

    fn row_bytes(&self) -> usize {
        self.rect.w as usize * 4
    }
    /// Whether `f` shows all of the area.
    fn shown(&self, f: View) -> bool {
        f.w >= self.rect.right() && f.h >= self.rect.bottom()
    }
    fn append(&mut self, f: View, y0: i32, y1: i32) {
        if !self.shown(f) {
            return;
        }
        for y in y0..y1 {
            if self.height() >= self.cap {
                self.capped = true;
                return;
            }
            self.rows.extend_from_slice(f.span(self.rect.y + y, self.rect.x, self.rect.right()));
        }
    }

    /// What the rows `f` shows again (below the area's `top` sticky rows) say was wrong in what is kept:
    /// boxes that were plain then and have something now (a page's pictures load once they are in view),
    /// and small ones that differ (a pop-up, a tooltip, a link's status bubble that was there for one
    /// picture; none when much differs: the page changed). Before add().
    pub fn patches(&self, f: View, dy: i32, top: i32) -> Vec<Patch> {
        let mut out = Vec::new();
        let (area, end, kept_h) = (self.rect, self.rect.h - self.bottom, self.height());
        let dy = dy.clamp(0, end);
        if !self.shown(f) {
            return out;
        }
        let (y0, y1) = (top.max(end - dy - kept_h).max(0), end - dy);
        if y1 <= y0 {
            return out;
        }
        let up = kept_h - end + dy;
        let kept = |y: i32| &self.rows[(y + up) as usize * self.row_bytes()..][..self.row_bytes()];
        let frame = |y: i32| f.span(area.y + y, area.x, area.right());
        let cell = CELL as usize;
        // 1: it differs; and was plain there.
        let mut differs = Grid::new(cells_of(area.w), cells_of(y1 - y0));
        let mut plain = vec![true; differs.cell.len()];
        for y in y0..y1 {
            let cy = (y - y0) / CELL;
            let (k, q, corner) = (kept(y), frame(y), kept(y0 + cy * CELL));
            let cells = differs.index(0, cy);
            for x in 0..area.w as usize {
                let c = cells + x / cell;
                let p = pixel(k, x);
                if !alike(p, pixel(q, x), 8) {
                    differs.cell[c] = 1;
                }
                if plain[c] && !alike(p, pixel(corner, x / cell * cell), 6) {
                    plain[c] = false;
                }
            }
        }
        for i in 0..differs.cell.len() {
            if differs.cell[i] != 1 {
                continue;
            }
            let group = differs.flood(i, 1, 2, 0);
            // A box that was empty when it was kept (its edge may not have been).
            if group.iter().filter(|&&c| plain[c]).count() * 2 < group.len() {
                continue;
            }
            let mut p = Patch { loaded: true, up, at: Vec::with_capacity(group.len()) };
            for c in group {
                let (gx, gy) = differs.place(c);
                let (cx, cy) = (gx * CELL, y0 + gy * CELL);
                p.take(f, area, Rect::new(cx, cy, CELL.min(area.w - cx), CELL.min(y1 - cy)));
                differs.cell[c] = 3; // told: no pop-up
            }
            out.push(p);
        }
        // Pop-ups: clear differences only.
        const DIFF: i32 = 60;
        let mut clear = Grid::new(differs.gw, differs.gh);
        let mut count = 0;
        for y in y0..y1 {
            let (k, q) = (kept(y), frame(y));
            let cells = differs.index(0, (y - y0) / CELL);
            for x in 0..area.w as usize {
                let c = cells + x / cell;
                if clear.cell[c] == 0 && differs.cell[c] == 2 && difference(pixel(q, x), pixel(k, x)) > DIFF {
                    clear.cell[c] = 1;
                    count += 1;
                }
            }
        }
        if count == 0 || count * 4 > clear.cell.len() {
            return out; // nothing, or the page changed
        }
        for b in popup_boxes(&mut clear, area.w, y1 - y0, area.w, end - top).unwrap_or_default() {
            let mut p = Patch { loaded: false, up, at: Vec::new() };
            p.take(f, area, Rect::new(b.x, y0 + b.y, b.w, b.h));
            out.push(p);
        }
        out
    }
    /// Whether `f` shows the same in the same place of the view: no content, a bar that sticks there.
    pub fn sticks(&self, f: View, p: &Patch) -> bool {
        if !self.shown(f) {
            return false;
        }
        let (mut n, mut same) = (0i64, 0i64);
        for (r, px) in &p.at {
            for (y, row) in (r.y..r.bottom()).zip(px.chunks_exact(r.w as usize * 4)) {
                let q = f.span(self.rect.y + y, self.rect.x + r.x, self.rect.x + r.right());
                n += r.w as i64;
                same += (0..r.w as usize).filter(|&x| alike(pixel(row, x), pixel(q, x), 8)).count() as i64;
            }
        }
        n != 0 && same * 10 >= n * 8
    }
    pub fn apply(&mut self, p: &Patch) {
        let (n, kept_h) = (self.row_bytes(), self.height());
        for (r, px) in &p.at {
            for (y, row) in (r.y + p.up..r.bottom() + p.up).zip(px.chunks_exact(r.w as usize * 4)) {
                if y >= 0 && y < kept_h {
                    self.rows[y as usize * n + r.x as usize * 4..][..row.len()].copy_from_slice(row);
                    self.dirty = self.dirty.min(y);
                }
            }
        }
    }
}
