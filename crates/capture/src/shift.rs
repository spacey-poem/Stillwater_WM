//! How far a scrolled area moved between two pictures. The pixels decide; what clients say they
//! redrew is only a hint for when to look (the glue).

use crate::frame::row_hashes;
use crate::image::{transposed, Rect, View};
use crate::segment::{row_flat, TOL};

/// Fewer matched rows than this and a shift isn't believed.
pub const MIN_ROWS: i32 = 8;
/// Left out of the measuring at each side of a wide area.
const SCROLLBAR_PX: i32 = 16;
/// Column strips a row is matched in.
const STRIPS: i32 = 4;

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Shift {
    /// b's row y shows what a's row y+dy showed (scrolled down by dy)
    pub dy: i32,
    /// rows at the top that didn't move (a sticky header)
    pub top: i32,
    /// rows at the bottom that didn't move (a sticky footer)
    pub bottom: i32,
    /// detailed rows that matched at dy
    pub matched: i32,
    /// detailed rows looked at
    pub compared: i32,
    /// every row of the band is unchanged
    pub same: bool,
    /// matched / compared
    pub confidence: f64,
}

#[derive(Default)]
struct Vote {
    dy: i32,
    votes: i32,
    rival: i32,
    compared: i32,
}

/// How far it moved by a vote of small pieces: each row cut in 48 px pieces, one that has detail in
/// both pictures votes for the shifts that bring it onto its like. For pages that change as they
/// scroll: pictures that load (plain in one of the two: no vote), videos, a header that slides in.
/// `rival`: the votes of the best other shift.
fn vote_shift(a: View, b: View, band: Rect, max_shift: i32, expect: i32, mask: &[Rect]) -> Vote {
    const PIECE: i32 = 48;
    let n = (band.w / PIECE).max(1);
    let h = band.h.max(0) as usize;
    let pieces = n as usize;
    let fill = |v: View| {
        let mut out = vec![0u64; pieces * h]; // 0: no vote
        for k in 0..n {
            let x0 = band.w * k / n;
            let piece = Rect::new(band.x + x0, band.y, band.w * (k + 1) / n - x0, band.h);
            let row = row_hashes(v, piece, mask);
            for y in 0..h {
                let alone = y > 0 && row[y - 1] != row[y] && (y + 1 >= h || row[y + 1] != row[y]);
                if alone && !row_flat(v, band.y + y as i32, piece.x, piece.right(), TOL) {
                    out[y * pieces + k as usize] = row[y] | 1;
                }
            }
        }
        out
    };
    let (mut ha, mut hb) = (fill(a), fill(b));
    // What stays in its place is no part of the move.
    for (p, q) in ha.iter_mut().zip(&mut hb) {
        if p == q {
            (*p, *q) = (0, 0);
        }
    }
    let mut votes = vec![0i32; max_shift.max(0) as usize + 1];
    let mut seen = votes.clone();
    for dy in 1..votes.len() {
        let Some(from) = ha.get(dy * pieces..) else { break };
        for (&p, &q) in hb.iter().zip(from) {
            seen[dy] += (p != 0 && q != 0) as i32;
            votes[dy] += (p != 0 && p == q) as i32;
        }
    }
    let mut v = Vote::default();
    for dy in 1..=max_shift {
        if votes[dy as usize] > v.votes {
            (v.votes, v.dy) = (votes[dy as usize], dy);
        }
    }
    // Nearly as many where the move was asked to go: there (rows of the same cards).
    if expect > 0 {
        for dy in (expect - 3).max(1)..=max_shift.min(expect + 3) {
            if votes[dy as usize] * 10 >= v.votes * 8 && (v.dy - expect).abs() > 3 {
                (v.votes, v.dy) = (votes[dy as usize], dy);
            }
        }
    }
    v.rival = (1..=max_shift).filter(|dy| (dy - v.dy).abs() > 3).map(|dy| votes[dy as usize]).max().unwrap_or(0);
    v.compared = if v.dy != 0 { seen[v.dy as usize] } else { 0 };
    if expect > 0 && (v.dy - expect).abs() <= 3 {
        v.rival /= 2;
    }
    v
}

/// Whether b's row shows a's row.
#[derive(Clone, Copy, PartialEq)]
enum Alike {
    No,
    Yes,
    /// alike, but only flat agrees: says nothing
    Flat,
}

/// The two bands' rows as column strips. A row matches another when at most `allowed` strips differ
/// (a caret, a spinner, a video beside the text) and a strip with detail is among those that agree.
struct Rows {
    strips: usize,
    a: Vec<u64>,
    b: Vec<u64>,
    detail: Vec<bool>,
}

impl Rows {
    fn of(v: &[u64], strips: usize, y: i32) -> &[u64] {
        &v[y as usize * strips..][..strips]
    }
    #[inline]
    fn alike(&self, yb: i32, ya: i32, allowed: i32) -> Alike {
        let (b, a) = (Self::of(&self.b, self.strips, yb), Self::of(&self.a, self.strips, ya));
        let detail = &self.detail[yb as usize * self.strips..][..self.strips];
        let (mut differ, mut detailed) = (0, false);
        for k in 0..self.strips {
            if b[k] != a[k] {
                differ += 1;
                if differ > allowed {
                    return Alike::No;
                }
            } else {
                detailed |= detail[k];
            }
        }
        if detailed {
            Alike::Yes
        } else {
            Alike::Flat
        }
    }
}

struct Best {
    dy: i32,
    matched: i32,
    compared: i32,
    any_matched: i32,
    any_compared: i32,
}

/// How far `band`'s content moved up from `a` to `b`, trying shifts 1..max_shift. Flat rows can't tell
/// one shift from another and are left out; at an equal score the shift nearest `expect` wins (0: the
/// smallest). Where the page itself changed on the way (pictures loaded, a video) and few whole rows
/// agree, small pieces of them vote. `mask`: live regions left out of both pictures.
pub fn register_vertical(a: View, b: View, band: Rect, max_shift: i32, expect: i32, mask: &[Rect]) -> Shift {
    let mut s = Shift::default();
    let mut band = band.intersect(a.rect()).intersect(b.rect());
    // Not the area's sides: an overlay scrollbar shows there while it scrolls, in the same place in
    // every picture (it would match at any shift and spoil the true one).
    if band.w >= 200 {
        band.x += SCROLLBAR_PX;
        band.w -= 2 * SCROLLBAR_PX;
    }
    let h = band.h;
    if h <= 0 {
        return s;
    }
    let strips = if band.w >= 64 { STRIPS } else { 1 };
    // Strips that may differ (the sticky bands; the search tries 0 first).
    let tolerant = if strips > 1 { 1 } else { 0 };
    let n = strips as usize;
    let len = n * h as usize;
    let mut rows = Rows { strips: n, a: vec![0; len], b: vec![0; len], detail: vec![false; len] };
    for k in 0..strips {
        let (x0, x1) = (band.x + band.w * k / strips, band.x + band.w * (k + 1) / strips);
        let sb = Rect::new(x0, band.y, x1 - x0, h);
        let (ha, hb) = (row_hashes(a, sb, mask), row_hashes(b, sb, mask));
        for y in 0..h as usize {
            let at = y * n + k as usize;
            (rows.a[at], rows.b[at]) = (ha[y], hb[y]);
            // Detail that tells rows apart: not flat, and not the same as the rows above and below
            // (a scrollbar, a border, a vertical rule looks the same at any shift).
            let alone = (y > 0 && hb[y - 1] != hb[y]) || (y + 1 < h as usize && hb[y + 1] != hb[y]);
            rows.detail[at] = alone && !row_flat(b, band.y + y as i32, x0, x1, TOL);
        }
    }
    let stays = |y: i32| rows.alike(y, y, tolerant) != Alike::No;
    let top = (0..h).take_while(|&y| stays(y)).count() as i32;
    if top == h {
        return Shift { same: true, confidence: 1.0, top: h, ..s };
    }
    let bottom = (0..h - top).take_while(|&y| stays(h - 1 - y)).count() as i32;
    // The moving part's detailed rows (in b).
    let detailed: Vec<i32> = (top..h - bottom).filter(|&y| rows.detail[y as usize * n..][..n].contains(&true)).collect();
    let max_shift = max_shift.min(h - bottom - top - 1);
    let search = |min_conf: f64, allowed: i32| {
        let mut r = Best { dy: 0, matched: -1, compared: 0, any_matched: 0, any_compared: 0 };
        let mut best_score = -1.0;
        for dy in 1..=max_shift {
            let (mut matched, mut compared) = (0, 0);
            for &y in detailed.iter().take_while(|&&y| y + dy < h - bottom) {
                // Alike only where it's plain (its detail under a live strip): says nothing.
                match rows.alike(y, y + dy, allowed) {
                    Alike::Flat => {}
                    m => {
                        compared += 1;
                        matched += (m == Alike::Yes) as i32;
                    }
                }
            }
            // By matched rows weighted by how many of the compared matched: a long page of alike
            // lines (a list, a log) matches many rows at a wrong shift, but only some of them; a big
            // step leaves few rows to compare, all alike.
            let (m, c) = (matched as f64, compared as f64);
            let score = if compared != 0 { m * m / c * m / c } else { 0.0 };
            let better = matched >= MIN_ROWS
                && m >= min_conf * c
                && (score > best_score + 1e-9 || (score > best_score - 1e-9 && expect > 0 && (dy - expect).abs() < (r.dy - expect).abs()));
            if better {
                (r.dy, r.matched, r.compared) = (dy, matched, compared);
                best_score = score;
            }
            if r.matched < 0 && matched > r.any_matched {
                (r.any_matched, r.any_compared) = (matched, compared);
            }
        }
        r
    };
    // Every strip alike first, and nearly every row: lines that differ only in one strip (a list's
    // numbers, beside a scrollbar) are told apart. Else a strip may differ (a caret or a spinner
    // beside the text, in what's left of a big step).
    let mut best = search(0.9, 0);
    if best.matched < MIN_ROWS && tolerant > 0 {
        best = search(0.0, tolerant);
    }
    s.top = top;
    s.bottom = bottom;
    // Few of the rows agree: what the small pieces say, if they say it clearly.
    if best.matched < MIN_ROWS || best.matched * 10 < best.compared * 9 {
        const MIN_VOTES: i32 = 40;
        let v = vote_shift(a, b, Rect::new(band.x, band.y + top, band.w, h - top - bottom), max_shift, expect, mask);
        if v.votes >= MIN_VOTES && v.votes >= 2 * v.rival && v.votes * 5 >= v.compared {
            return Shift { dy: v.dy, matched: v.votes, compared: v.compared, confidence: v.votes as f64 / (v.votes + v.rival) as f64, ..s };
        }
    }
    if best.matched < MIN_ROWS {
        return Shift { compared: best.any_compared, matched: best.any_matched, ..s }; // dy 0, not same: lost
    }
    let confidence = if best.compared != 0 { best.matched as f64 / best.compared as f64 } else { 0.0 };
    Shift { dy: best.dy, matched: best.matched, compared: best.compared, confidence, ..s }
}

/// The same sideways: b's column x shows what a's column x+dy showed (scrolled right by dy); top/bottom
/// are the columns at the left/right that didn't move. (register_vertical on the band turned on its side.)
pub fn register_horizontal(a: View, b: View, band: Rect, max_shift: i32, expect: i32, mask: &[Rect]) -> Shift {
    let band = band.intersect(a.rect()).intersect(b.rect());
    if band.empty() {
        return Shift::default();
    }
    let (ta, tb) = (transposed(a, band), transposed(b, band));
    let mask: Vec<Rect> = mask.iter().map(|r| r.intersect(band)).filter(|q| !q.empty()).map(|q| Rect::new(q.y - band.y, q.x - band.x, q.h, q.w)).collect();
    register_vertical(ta.view(), tb.view(), Rect::new(0, 0, band.h, band.w), max_shift, expect, &mask)
}
