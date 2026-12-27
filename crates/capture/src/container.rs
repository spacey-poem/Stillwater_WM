//! Which area under a point scrolls at all, who took a scroll, and where to scroll next.

use std::collections::HashMap;

use crate::frame::row_hashes;
use crate::image::{alike, pixel, transposed, Rect, View};
use crate::segment::{col_flat, row_flat, snap_to_edges, Grid, TOL};
use crate::shift::{register_vertical, Shift, MIN_ROWS};

/// Cells of the change grids (px).
pub const CELL: i32 = 8;

/// How many cells cover `px`.
pub fn cells_of(px: i32) -> i32 {
    (px + CELL - 1) / CELL
}

/// The scrolling area found under a point.
#[derive(Clone, Debug, Default)]
pub struct Container {
    /// in the picture's px
    pub rect: Rect,
    /// how far the probe's scroll moved it
    pub dy: i32,
    /// its rows that stay put (sticky header and footer); a sideways find: its columns at the left and right
    pub top: i32,
    pub bottom: i32,
    /// what changed but didn't move with it (video, spinner, caret)
    pub live: Vec<Rect>,
}

impl Container {
    /// The rows that move.
    pub fn body_h(&self) -> i32 {
        self.rect.h - self.top - self.bottom
    }
    /// A sideways find's columns that move.
    pub fn body_w(&self) -> i32 {
        self.rect.w - self.top - self.bottom
    }
}

/// How far a point is outside a box, along the axis where it is further (0: in it).
fn outside(r: Rect, x: i32, y: i32) -> i32 {
    let along = |p: i32, a: i32, b: i32| if p < a { a - p } else if p >= b { p - b + 1 } else { 0 };
    along(x, r.x, r.right()).max(along(y, r.y, r.bottom()))
}

/// The group of set cells at (or nearest, up to 4 cells away) a point; text leaves gaps.
fn nearest(groups: &[Rect], cx: i32, cy: i32) -> Option<Rect> {
    let mut pick = None;
    let mut dist = 5;
    for &g in groups {
        let d = outside(g, cx, cy);
        if d < dist {
            (dist, pick) = (d, Some(g));
        }
    }
    pick
}

fn cells_to_px(g: Rect) -> Rect {
    Rect::new(g.x * CELL, g.y * CELL, g.w * CELL, g.h * CELL)
}

/// The same for a scroll to the right: `dy` is how far it moved sideways, `top`/`bottom` the columns at
/// its left/right that stay put.
pub fn find_container_h(a: View, b: View, x: i32, y: i32) -> Result<Container, &'static str> {
    if a.w != b.w || a.h != b.h || a.w <= 0 {
        return Err("the window changed size");
    }
    let (ta, tb) = (transposed(a, a.rect()), transposed(b, b.rect()));
    let mut c = find_container(ta.view(), tb.view(), y, x)?;
    c.rect = c.rect.transposed();
    for l in &mut c.live {
        *l = l.transposed();
    }
    Ok(c)
}

/// From the pictures before (a) and after (b) a downward scroll at (x, y): the area that moved there, or
/// why there is none.
pub fn find_container(a: View, b: View, x: i32, y: i32) -> Result<Container, &'static str> {
    const NO_SCROLL: &str = "it changed but didn't scroll";
    if a.w != b.w || a.h != b.h || a.w <= 0 {
        return Err("the window changed size");
    }
    let mut changed = Grid::new(cells_of(a.w), cells_of(a.h));
    for py in 0..a.h {
        let (ra, rb) = (a.row(py), b.row(py));
        let cells = changed.index(0, py / CELL);
        for px in 0..a.w as usize {
            if !alike(pixel(ra, px), pixel(rb, px), 8) {
                changed.cell[cells + px / CELL as usize] = 1;
            }
        }
    }
    let groups = changed.groups(3);
    let pick = nearest(&groups, x / CELL, y / CELL).ok_or("nothing under the point moved")?;
    // To the pixel: the cells reach into what stayed (a header's rows).
    let differs = |x: i32, y: i32| !alike(a.at(x, y), b.at(x, y), 8);
    let trim = |mut r: Rect| {
        let row = |r: Rect, y: i32| (r.x..r.right()).any(|x| differs(x, y));
        let col = |r: Rect, x: i32| (r.y..r.bottom()).any(|y| differs(x, y));
        while r.h > 0 && !row(r, r.y) {
            r.y += 1;
            r.h -= 1;
        }
        while r.h > 0 && !row(r, r.bottom() - 1) {
            r.h -= 1;
        }
        while r.w > 0 && !col(r, r.x) {
            r.x += 1;
            r.w -= 1;
        }
        while r.w > 0 && !col(r, r.right() - 1) {
            r.w -= 1;
        }
        r
    };
    let mut r = trim(cells_to_px(pick).intersect(a.rect()));
    if r.h < 2 * MIN_ROWS {
        return Err("too little moved under the point");
    }
    let lost = |s: &Shift| s.dy <= 0 || s.confidence < 0.6;
    let mut s = register_vertical(a, b, r, r.h - MIN_ROWS, 0, &[]);
    if lost(&s) {
        return Err(NO_SCROLL);
    }
    let all = moved_along(a, b, r, s.dy, &groups);
    if all != r {
        let wider = trim(all);
        let t = register_vertical(a, b, wider, wider.h - MIN_ROWS, s.dy, &[]);
        if t.dy == s.dy && t.confidence >= 0.6 {
            (r, s) = (wider, t);
        }
    }
    r = widen(a, b, r, &s);
    r = drop_live_sides(a, b, r, s.dy);
    r = snap_to_edges(a, r, a.rect(), TOL);
    s = register_vertical(a, b, r, r.h - MIN_ROWS, s.dy, &[]);
    if lost(&s) {
        return Err(NO_SCROLL);
    }
    Ok(Container { rect: r, dy: s.dy, top: s.top, bottom: s.bottom, live: live_in(a, b, r, &s) })
}

/// What else moved by as much at the same time is the same area's, past a wide plain gap (a page's
/// blocks, a row of cards): `r` with all that.
fn moved_along(a: View, b: View, r: Rect, dy: i32, groups: &[Rect]) -> Rect {
    #[derive(PartialEq)]
    enum Too {
        No,
        /// only plain where something was (a label's old place, a group of its own when it moved past its height)
        Plain,
        /// with detail that says so
        Yes,
    }
    // Most of a group's changed pixels are a's, dy below.
    let moved_too = |g: Rect| {
        let (mut n, mut ok, mut detail) = (0, 0, 0);
        for py in g.y..g.bottom().min(a.h - dy) {
            for px in g.x.max(1)..g.right() {
                let q = b.at(px, py);
                if alike(a.at(px, py), q, 8) {
                    continue;
                }
                let with = alike(a.at(px, py + dy), q, 8);
                if !with && py + dy >= g.bottom() {
                    continue; // perhaps newly shown: nothing to compare with
                }
                n += 1;
                ok += with as i32;
                detail += (with && !alike(q, b.at(px - 1, py), 24)) as i32;
            }
        }
        if ok * 10 < n * 8 || n < 16 {
            Too::No
        } else if detail >= 16 {
            Too::Yes
        } else {
            Too::Plain
        }
    };
    let mut all = r;
    let (mut with, mut plain) = (vec![r], Vec::new());
    for &g in groups {
        let q = cells_to_px(g).intersect(a.rect());
        if q.intersect(r) == q {
            continue;
        }
        match moved_too(q) {
            Too::Yes => {
                with.push(q);
                all = all.unite(q);
            }
            Too::Plain => plain.push(q),
            Too::No => {}
        }
    }
    for q in plain {
        if with.iter().any(|w| !Rect::new(q.x, q.y - dy, q.w, q.h).intersect(*w).empty()) {
            all = all.unite(q);
        }
    }
    all
}

/// Columns beside the area that didn't change but moved with it all the same: the same text in every row
/// ("Line 1", "Line 2": "Line" didn't change). A column with detail whose rows are a's rows dy below
/// joins; flat ones are left to the snap to the border. Flat gaps between words (up to GAP, of the area's
/// own background) are crossed when such a column lies past them; a gap of another colour is a border (a
/// sidebar beyond it).
fn widen(a: View, b: View, mut r: Rect, s: &Shift) -> Rect {
    const GAP: i32 = 32;
    // The commonest colour, 5 bits a channel (of equals the first met).
    let mut seen: Vec<(u32, i32)> = Vec::new();
    let mut at: HashMap<u32, usize> = HashMap::new();
    for py in (r.y..r.bottom()).step_by(3) {
        for px in (r.x..r.right()).step_by(3) {
            let q = b.at(px, py);
            let k = (q[0] as u32 >> 3) << 10 | (q[1] as u32 >> 3) << 5 | q[2] as u32 >> 3;
            match at.get(&k) {
                Some(&i) => seen[i].1 += 1,
                None if seen.len() < 4096 => {
                    at.insert(k, seen.len());
                    seen.push((k, 1));
                }
                None => {}
            }
        }
    }
    let (mut bg, mut most) = (0, 0);
    for &(k, n) in &seen {
        if n > most {
            (most, bg) = (n, k);
        }
    }
    let part = |shift: u32| ((bg >> shift & 31) << 3 | 4) as u8;
    let want = [part(10), part(5), part(0), 0];
    #[derive(PartialEq)]
    enum With {
        No,
        Yes,
        /// a flat gap of the background
        Gap,
    }
    let moves_with = |r: Rect, px: i32| {
        if col_flat(b, px, r.y, r.bottom(), TOL) {
            return if alike(b.at(px, r.y + r.h / 2), want, 8) { With::Gap } else { With::No };
        }
        let rows = r.y + s.top..r.bottom() - s.bottom - s.dy;
        let n = rows.len() as i32;
        let ok = rows.filter(|&py| alike(b.at(px, py), a.at(px, py + s.dy), 8)).count() as i32;
        if n > 0 && ok * 10 >= n * 9 {
            With::Yes
        } else {
            With::No
        }
    };
    let (mut px, mut flat) = (r.x - 1, 0);
    while px >= 0 && flat <= GAP {
        match moves_with(r, px) {
            With::No => break,
            With::Gap => flat += 1,
            With::Yes => {
                flat = 0;
                r.w += r.x - px;
                r.x = px;
            }
        }
        px -= 1;
    }
    (px, flat) = (r.right(), 0);
    while px < a.w && flat <= GAP {
        match moves_with(r, px) {
            With::No => break,
            With::Gap => flat += 1,
            With::Yes => {
                flat = 0;
                r.w = px + 1 - r.x;
            }
        }
        px += 1;
    }
    r
}

/// Columns (16 px strips) that changed but didn't move by dy are live, not the container's: trimmed off
/// at its sides.
fn drop_live_sides(a: View, b: View, r: Rect, dy: i32) -> Rect {
    const STRIP: i32 = 16;
    #[derive(Clone, Copy, PartialEq)]
    enum How {
        Nothing,
        Moved,
        /// it changed but isn't a's row dy below
        Changed,
    }
    let strips = (r.w + STRIP - 1) / STRIP;
    let h = r.h as usize;
    let mut how = vec![vec![How::Nothing; h]; strips as usize];
    let (mut moved_in, mut not_in) = (vec![0; h], vec![0; h]);
    for (i, w) in how.iter_mut().enumerate() {
        let x = r.x + i as i32 * STRIP;
        let band = Rect::new(x, r.y, STRIP.min(r.right() - x), r.h);
        let (ha, hb) = (row_hashes(a, band, &[]), row_hashes(b, band, &[]));
        for y in 0..h.saturating_sub(dy as usize) {
            if row_flat(b, band.y + y as i32, band.x, band.right(), TOL) {
                continue;
            }
            if hb[y] == ha[y + dy as usize] {
                w[y] = How::Moved;
                moved_in[y] += 1;
            } else if ha[y] != hb[y] {
                w[y] = How::Changed;
                not_in[y] += 1;
            }
        }
    }
    let moves: Vec<bool> = how
        .iter()
        .map(|w| {
            let (mut with, mut without) = (0, 0);
            for y in 0..h {
                // Rows live all the way across (a banner that turned) say nothing about one strip.
                if not_in[y] > moved_in[y] && not_in[y] * 2 > strips {
                    continue;
                }
                with += (w[y] == How::Moved) as i32;
                without += (w[y] == How::Changed) as i32;
            }
            // Unchanged strips (flat, or a still margin) are fine; changed ones must move.
            with >= without
        })
        .collect();
    let (mut first, mut last) = (0, strips - 1);
    while first < last && !moves[first as usize] {
        first += 1;
    }
    while last > first && !moves[last as usize] {
        last -= 1;
    }
    let (x0, x1) = (r.x + first * STRIP, r.right().min(r.x + (last + 1) * STRIP));
    Rect::new(x0, r.y, x1 - x0, r.h)
}

/// Live: cells of the container that changed and aren't a's cells moved up by dy.
fn live_in(a: View, b: View, r: Rect, s: &Shift) -> Vec<Rect> {
    let mut live = Grid::new(cells_of(r.w), cells_of(r.h));
    let end = r.bottom() - s.bottom;
    for py in r.y + s.top..end {
        let src = py + s.dy;
        if src >= end {
            break; // newly shown: nothing to compare with
        }
        for px in r.x..r.right() {
            let q = b.at(px, py);
            if !alike(a.at(px, py), q, 8) && !alike(a.at(px, src), q, 8) {
                let i = live.index((px - r.x) / CELL, (py - r.y) / CELL);
                live.cell[i] = 1;
            }
        }
    }
    // A few stray cells (antialiasing at a fractional scale) aren't live content.
    let groups = live.groups(1);
    groups.iter().filter(|g| g.w * g.h >= 2).map(|g| Rect::new(r.x + g.x * CELL, r.y + g.y * CELL, g.w * CELL, g.h * CELL).intersect(r)).collect()
}

/// Per cell of `area`: 0 the same and plain along the axis (says nothing), 1 the same with detail, 2 changed.
fn move_cells(a: View, b: View, area: Rect, sideways: bool) -> Grid {
    let mut out = Grid::new(cells_of(area.w), cells_of(area.h));
    let cell = CELL as usize;
    for y in 0..area.h {
        let ra = a.span(area.y + y, area.x, area.right());
        let rb = b.span(area.y + y, area.x, area.right());
        let up = (y % CELL != 0).then(|| b.span(area.y + y - 1, area.x, area.right()));
        let cells = out.index(0, y / CELL);
        for x in 0..area.w as usize {
            let c = &mut out.cell[cells + x / cell];
            if *c == 2 {
                continue;
            }
            let q = pixel(rb, x);
            if !alike(pixel(ra, x), q, 8) {
                *c = 2;
            } else if *c == 0 {
                let detail = if sideways { x % cell != 0 && !alike(q, pixel(rb, x - 1), 24) } else { up.is_some_and(|up| !alike(q, pixel(up, x), 24)) };
                *c = detail as u8;
            }
        }
    }
    out
}

/// `area`'s cells (8 px, from its corner) that show detail along the axis and are the same in both
/// pictures: 1. From the probe that found the area these are what never moves in it (a sticky bar, a
/// frozen column): who_took()'s `fixed`.
pub fn still_cells(a: View, b: View, area: Rect, sideways: bool) -> Vec<u8> {
    let mut g = move_cells(a, b, area.intersect(a.rect()).intersect(b.rect()), sideways);
    for c in &mut g.cell {
        *c = (*c == 1) as u8;
    }
    g.cell
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub enum Who {
    #[default]
    Nothing,
    Area,
    Inner,
}

/// Who took a scroll: the area as a whole, something smaller in it (a carousel, a list or a code box in a
/// page, a map), or nothing. An area that moves takes all of its content along: content that stayed in
/// place while something at the point changed says the scroll went to an inner one.
#[derive(Clone, Copy, Debug, Default)]
pub struct Took {
    pub who: Who,
    /// Inner: the box of what changed at the point (the pictures' px)
    pub inner: Rect,
    /// cells of the area that stayed though a move would show in them; that changed
    pub still: i32,
    pub moved: i32,
}

/// This much of an area's content in place (percent) and it wasn't the area that moved; below the second
/// it was; between them the measure decides (register_vertical: it found the move, or not).
pub const INNER_SURE: i32 = 25;
const INNER_MAYBE: i32 = 12;

impl Took {
    pub fn part(&self) -> i32 {
        match self.still + self.moved {
            0 => 0,
            n => self.still * 100 / n,
        }
    }
}

/// The pictures before and after a scroll at (x, y) (either way along the axis). `fixed`: still_cells() of
/// the same area, or empty. `within`: only this part of it is looked at (empty: all).
#[allow(clippy::too_many_arguments)]
pub fn who_took(a: View, b: View, area: Rect, sideways: bool, x: i32, y: i32, fixed: &[u8], within: Rect) -> Took {
    let mut t = Took::default();
    let area = area.intersect(a.rect()).intersect(b.rect());
    if area.empty() {
        return t;
    }
    let mut g = move_cells(a, b, area, sideways);
    let fixed = (fixed.len() == g.cell.len()).then_some(fixed);
    for i in 0..g.cell.len() {
        let (cx, cy) = g.place(i);
        let (mx, my) = (area.x + cx * CELL + CELL / 2, area.y + cy * CELL + CELL / 2);
        if within.empty() || within.contains(mx, my) {
            t.moved += (g.cell[i] == 2) as i32;
            t.still += (g.cell[i] == 1 && fixed.is_none_or(|f| f[i] == 0)) as i32;
        }
        g.cell[i] = (g.cell[i] == 2) as u8;
    }
    let Some(at) = nearest(&g.groups(3), (x - area.x) / CELL, (y - area.y) / CELL) else {
        return t; // nothing at the point: what changed elsewhere (a video, a caret) isn't the scroll's
    };
    let at = cells_to_px(at);
    t.inner = Rect::new(area.x + at.x, area.y + at.y, at.w, at.h).intersect(area);
    // A few cells of a move's own content may look alike by chance.
    t.who = if t.still >= 6 && t.part() >= INNER_MAYBE { Who::Inner } else { Who::Area };
    t
}

/// Whether what is around `area` (a list in a page) moved: at its start or end a scroll goes on to what it
/// is in. Gives a point out there that changed. A hint: find_container() at that point says for sure.
/// `any`: a few changed cells are enough, however much stayed (not where the area's scroll bar may be,
/// within 24 px).
pub fn moved_around(a: View, b: View, area: Rect, any: bool) -> Option<(i32, i32)> {
    let around = area.grown(48).intersect(a.rect()).intersect(b.rect());
    if around.empty() {
        return None;
    }
    let g = move_cells(a, b, around, false);
    let (mut still, mut moved, mut far) = (0, 0, -1);
    let mut at = (0, 0);
    for (i, &c) in g.cell.iter().enumerate() {
        let (cx, cy) = g.place(i);
        let mx = (around.x + cx * CELL + CELL / 2).min(around.right() - 1);
        let my = (around.y + cy * CELL + CELL / 2).min(around.bottom() - 1);
        let d = outside(area, mx, my);
        if d < if any { 3 * CELL } else { CELL } || c == 0 {
            continue; // the area's own: its frame, its scroll bar beside it
        }
        still += (c == 1) as i32;
        moved += (c == 2) as i32;
        if c == 2 && d > far {
            far = d;
            at = (mx, my);
        }
    }
    (moved >= 4 && (any || moved * 100 >= 30 * (moved + still))).then_some(at)
}

/// Whether what is outside `area` (its scroll bar's width aside) went up by `dy` from a to b: its detail is
/// found there, not just changed (a browser's button that folds away as the page scrolls).
pub fn outside_went(a: View, b: View, area: Rect, dy: i32) -> bool {
    if dy <= 0 || a.w != b.w || a.h != b.h {
        return false;
    }
    let inside = area.grown(24);
    let (mut with, mut without) = (0, 0);
    for y in 0..(b.h - dy).max(0) {
        let mut x = 1;
        while x < b.w {
            if inside.contains(x, y) {
                x = inside.right();
                continue;
            }
            let q = b.at(x, y);
            if !(alike(q, b.at(x - 1, y), 24) || alike(a.at(x, y), q, 8) || inside.contains(x, y + dy)) {
                if alike(a.at(x, y + dy), q, 8) {
                    with += 1;
                } else {
                    without += 1;
                }
            }
            x += 1;
        }
    }
    with >= 100 && with > without
}

/// A point of `area` to scroll at: far from the boxes in `avoid` and from the area's sides (scroll bars), on
/// plain background where there is some (no widget there), near `at` otherwise. None: no room.
pub fn scroll_point(v: View, area: Rect, avoid: &[Rect], at: (i32, i32)) -> Option<(i32, i32)> {
    const SIDE: i32 = 24;
    const GRID: usize = 16;
    const NEAR: i32 = 8;
    const FAR: i32 = 160;
    const PLAIN: i32 = 40;
    let area = area.intersect(v.rect());
    let (mx, my) = (SIDE.min(area.w / 4), SIDE.min(area.h / 4));
    let all = v.rect();
    let mut best = -1.0;
    let mut pick = None;
    for py in (area.y + my..area.bottom() - my).step_by(GRID) {
        for px in (area.x + mx..area.right() - mx).step_by(GRID) {
            let d = avoid.iter().map(|&r| outside(r, px, py)).fold(FAR, i32::min);
            if d <= NEAR {
                continue;
            }
            let c = v.at(px, py);
            let like = |x: i32, y: i32| all.contains(x, y) && alike(c, v.at(x, y), 6);
            let plain = (-NEAR..=NEAR).step_by(2).all(|k| like(px + k, py + k) && like(px + k, py - k));
            let away = ((px - at.0).abs() + (py - at.1).abs()) as f64;
            let score = (d + if plain { PLAIN } else { 0 }) as f64 + 40.0 / (1.0 + away / 100.0);
            if score > best {
                best = score;
                pick = Some((px, py));
            }
        }
    }
    pick
}

/// Pop-up boxes in a grid of changed cells (1: changed; the grid is used up): each group of touching cells
/// as a box in px from the grid's origin, grown by 2 px, within w x h. None when one is too big for a
/// pop-up (wider than 60% of max_w, taller than half of max_h) or there are more than 4: many boxes is a
/// page that changed (or a wrong shift), not something over it.
pub fn popup_boxes(g: &mut Grid, w: i32, h: i32, max_w: i32, max_h: i32) -> Option<Vec<Rect>> {
    const MAX_BOXES: usize = 4;
    let mut out = Vec::new();
    for i in 0..g.cell.len() {
        if g.cell[i] != 1 {
            continue;
        }
        let group = g.flood(i, 1, 2, 0);
        let b = cells_to_px(g.bounds(&group)).grown(2).intersect(Rect::new(0, 0, w, h));
        if b.w * 10 > max_w * 6 || b.h * 2 > max_h || out.len() == MAX_BOXES {
            return None;
        }
        out.push(b);
    }
    Some(out)
}
