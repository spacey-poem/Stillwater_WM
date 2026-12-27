//! Flat-region segmentation: a UI is mostly areas of one colour bounded by edges (borders, the
//! start of text). A container is grown over its plain margins up to its border.

use crate::image::{alike, pixel, Rect, View};

/// The tolerance the measuring asks with.
pub const TOL: u8 = 6;

/// Every pixel of row y between x0 and x1 (exclusive) within `tol` of the first.
pub fn row_flat(img: View, y: i32, x0: i32, x1: i32, tol: u8) -> bool {
    if y < 0 || y >= img.h {
        return false;
    }
    let (x0, x1) = (x0.max(0), x1.min(img.w));
    if x1 <= x0 {
        return false;
    }
    let row = img.span(y, x0, x1);
    let first = pixel(row, 0);
    row.chunks_exact(4).all(|p| alike(first, [p[0], p[1], p[2], 0], tol))
}

/// Every pixel of column x between y0 and y1 within `tol` of the first.
pub fn col_flat(img: View, x: i32, y0: i32, y1: i32, tol: u8) -> bool {
    if x < 0 || x >= img.w {
        return false;
    }
    let (y0, y1) = (y0.max(0), y1.min(img.h));
    if y1 <= y0 {
        return false;
    }
    let first = img.at(x, y0);
    (y0 + 1..y1).all(|y| alike(first, img.at(x, y), tol))
}

/// `r` grown over the flat rows and columns of `img` beside it, as long as each is the same colour
/// as the one before it (a margin, not a border), staying inside `limit`.
pub fn snap_to_edges(img: View, r: Rect, limit: Rect, tol: u8) -> Rect {
    let limit = limit.intersect(img.rect());
    let mut r = r.intersect(limit);
    if r.empty() {
        return r;
    }
    // The area's background: the colour of its first flat row (between lines of text), else of its
    // first flat column. None: margins can't be told.
    let bg = (r.y..r.bottom())
        .find(|&y| row_flat(img, y, r.x, r.right(), tol))
        .map(|y| img.at(r.x, y))
        .or_else(|| (r.x..r.right()).find(|&x| col_flat(img, x, r.y, r.bottom(), tol)).map(|x| img.at(x, r.y)));
    // A flat line joins when it continues the flat line inside it (same colour), or when the line
    // inside has detail and it is the background: a margin. A border (another colour) stops it.
    let col_joins = |r: Rect, x: i32, inner: i32| {
        if !col_flat(img, x, r.y, r.bottom(), tol) {
            return false;
        }
        if col_flat(img, inner, r.y, r.bottom(), tol) {
            return alike(img.at(x, r.y), img.at(inner, r.y), tol);
        }
        bg.is_some_and(|bg| alike(img.at(x, r.y), bg, tol))
    };
    let row_joins = |r: Rect, y: i32, inner: i32| {
        if !row_flat(img, y, r.x, r.right(), tol) {
            return false;
        }
        if row_flat(img, inner, r.x, r.right(), tol) {
            return alike(img.at(r.x, y), img.at(r.x, inner), tol);
        }
        bg.is_some_and(|bg| alike(img.at(r.x, y), bg, tol))
    };
    // Columns first (rows then span the final width).
    while r.x > limit.x && col_joins(r, r.x - 1, r.x) {
        r.x -= 1;
        r.w += 1;
    }
    while r.right() < limit.right() && col_joins(r, r.right(), r.right() - 1) {
        r.w += 1;
    }
    while r.y > limit.y && row_joins(r, r.y - 1, r.y) {
        r.y -= 1;
        r.h += 1;
    }
    while r.bottom() < limit.bottom() && row_joins(r, r.bottom(), r.bottom() - 1) {
        r.h += 1;
    }
    r
}

/// A grid of cells over a picture's area, `gw` x `gh`, a byte each.
#[derive(Clone)]
pub struct Grid {
    pub gw: i32,
    pub gh: i32,
    pub cell: Vec<u8>,
}

impl Grid {
    pub fn new(gw: i32, gh: i32) -> Grid {
        let (gw, gh) = (gw.max(0), gh.max(0));
        Grid { gw, gh, cell: vec![0; gw as usize * gh as usize] }
    }
    pub fn index(&self, x: i32, y: i32) -> usize {
        y as usize * self.gw as usize + x as usize
    }
    /// The cell `i`'s place.
    pub fn place(&self, i: usize) -> (i32, i32) {
        ((i % self.gw as usize) as i32, (i / self.gw as usize) as i32)
    }
    /// Takes the group of cells of value `from` that touch cell `i` (8 ways, up to `gap` cells
    /// between), making them `to`: their indices, `i` first.
    pub fn flood(&mut self, i: usize, from: u8, to: u8, gap: i32) -> Vec<usize> {
        let mut group = Vec::new();
        let mut stack = vec![i];
        self.cell[i] = to;
        while let Some(c) = stack.pop() {
            group.push(c);
            let (cx, cy) = self.place(c);
            for ny in (cy - 1 - gap).max(0)..=(cy + 1 + gap).min(self.gh - 1) {
                for nx in (cx - 1 - gap).max(0)..=(cx + 1 + gap).min(self.gw - 1) {
                    let n = self.index(nx, ny);
                    if self.cell[n] == from {
                        self.cell[n] = to;
                        stack.push(n);
                    }
                }
            }
        }
        group
    }
    /// The box around some cells, in cells.
    pub fn bounds(&self, group: &[usize]) -> Rect {
        group.iter().fold(Rect::default(), |r, &c| {
            let (x, y) = self.place(c);
            r.unite(Rect::new(x, y, 1, 1))
        })
    }
    /// Bounding boxes of the 8-connected groups of set cells (1), in cells. Cells up to `gap` apart
    /// count as touching.
    pub fn groups(&self, gap: i32) -> Vec<Rect> {
        let mut g = self.clone();
        let mut out = Vec::new();
        for i in 0..g.cell.len() {
            if g.cell[i] == 1 {
                let group = g.flood(i, 1, 2, gap);
                out.push(g.bounds(&group));
            }
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::image::Image;

    fn fill(img: &mut Image, r: Rect, v: u8) {
        for y in r.y..r.bottom() {
            img.row_mut(y)[r.x as usize * 4..r.right() as usize * 4].fill(v);
        }
    }

    #[test]
    fn grows_to_the_border() {
        let mut img = Image::new(100, 50);
        fill(&mut img, Rect::new(0, 0, 100, 50), 200);
        fill(&mut img, Rect::new(20, 0, 1, 50), 0); // a border at x 20
        fill(&mut img, Rect::new(50, 10, 10, 10), 10);
        let r = snap_to_edges(img.view(), Rect::new(45, 5, 20, 20), img.view().rect(), TOL);
        assert_eq!((r.x, r.right()), (21, 100));
    }

    #[test]
    fn groups_join_over_a_gap() {
        let mut g = Grid::new(10, 3);
        for x in [0, 2, 9] {
            g.cell[10 + x] = 1;
        }
        assert_eq!(g.groups(1), [Rect::new(0, 1, 3, 1), Rect::new(9, 1, 1, 1)]);
        assert_eq!(g.groups(0).len(), 3);
    }
}
