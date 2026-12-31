//! What a window shows, as text: the lines read in its picture (tesseract), empty fields and buttons seen by their
//! outline, icons, and what became different since the picture before. The web agent sees with this (glue/web_agent_glue.cpp), so a
//! word costs less than a picture of it.
//!
//! - `look SCALE W H CX CY CW CH HAVE` + picture [+ the picture before, the text of the answer to it: HAVE 1]: the part C of the
//!   picture is read whatever was known of it (CW 0: none); the rest only where it isn't what the picture before showed, in its
//!   place or scrolled. Without one before, all is read.
//!   Answer: `looked N DY` + text, N rows of `WAS KIND X Y W H CONFIDENCE WORDS`: WAS the row of the text before this one is (-1: new),
//!   KIND `line`, `button` (a line in an outline of its own), `field` (an outline with little or nothing in it), `icon` (something small drawn by
//!   itself that isn't text: a button without words, most often; its WORDS are what it looks like, if that is known: `three lines`, `three dots`, `cross`, `plus`) or `changed` (a part that
//!   looks different, whatever is in it); in the picture's px. DY: how far the page moved up.
//! - `view MOST GRAY PICTURE` + picture (still.rs): the part wanted as a PNG, no side longer than MOST: `viewed W H` + PNG. With a text after the
//!   picture, `N X Y W H` a line (its px), each of these is marked with a frame and its number

use std::process::Command;

use crate::image::{alike, pixel, Image, Rect, View};
use crate::pack::{self, Gray};
use crate::still::{self, Outcome};
use crate::wire::{Over, Said, Sheet, Wire, SIDE};

/// Two pixels closer than this (a channel) are the same: antialiasing, a video's noise.
const TOL: u8 = 12;
/// The side of the squares that are compared.
const CELL: i32 = 16;
/// More rows than this and the answer is cut: no screen has as many.
const ROWS: usize = 600;
/// Pale words in fields that are read by themselves, a start of tesseract each.
const HINTS: usize = 3;
/// Icons, at most: a photo can be full of what looks like one.
const ICONS: usize = 80;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Line,
    Button,
    Field,
    Icon,
    Changed,
}

impl Kind {
    fn name(self) -> &'static str {
        match self {
            Kind::Line => "line",
            Kind::Button => "button",
            Kind::Field => "field",
            Kind::Icon => "icon",
            Kind::Changed => "changed",
        }
    }
    fn of(name: &str) -> Option<Kind> {
        [Kind::Line, Kind::Button, Kind::Field, Kind::Icon, Kind::Changed].into_iter().find(|k| k.name() == name)
    }
}

#[derive(Clone, Debug)]
pub struct Row {
    pub was: i32,
    pub kind: Kind,
    pub at: Rect,
    pub confidence: i32,
    pub words: String,
}

/// One word tesseract found.
struct Word {
    line: (i32, i32, i32),
    at: Rect,
    confidence: f32,
    text: String,
}

/// tesseract's table (`tsv`), its words only.
fn words(tsv: &str) -> Vec<Word> {
    let mut out = Vec::new();
    for row in tsv.lines().skip(1) {
        let c: Vec<&str> = row.splitn(12, '\t').collect();
        if c.len() < 12 || c[0] != "5" {
            continue;
        }
        let n = |i: usize| c[i].parse::<i32>().unwrap_or(0);
        let text: String = c[11].trim().chars().filter(|c| !c.is_control()).take(200).collect();
        if !text.is_empty() {
            out.push(Word { line: (n(2), n(3), n(4)), at: Rect::new(n(6), n(7), n(8), n(9)), confidence: c[10].parse().unwrap_or(0.0), text });
        }
    }
    out
}

/// The words as lines: one that is far from the last is the next column's. What is no word but an icon read as one goes.
fn lines(words: Vec<Word>) -> Vec<Row> {
    let mut out: Vec<(Row, f32, i32)> = Vec::new();
    let mut last = None;
    for w in words {
        let real = w.text.chars().any(char::is_alphanumeric);
        // Something short is doubted, unless it goes on a line of words: a number in it.
        let goes_on = |row: &Row| last == Some(w.line) && w.at.x >= row.at.x && w.at.x - row.at.right() <= row.at.h.min(w.at.h).max(8) * 3 / 2 && row.words.chars().filter(|c| c.is_alphanumeric()).count() > 1;
        let short = w.text.chars().count() < 3 && !(w.text.contains(|c: char| c.is_ascii_digit()) && out.last().is_some_and(|o| goes_on(&o.0)));
        if w.confidence < if short { 60.0 } else { 30.0 } || (!real && w.confidence < 80.0) {
            continue;
        }
        if let Some((row, sum, n)) = out.last_mut() {
            let high = row.at.h.min(w.at.h).max(8);
            if last == Some(w.line) && w.at.x >= row.at.x && w.at.x - row.at.right() <= high * 3 / 2 {
                row.at = row.at.unite(w.at);
                row.words.push(' ');
                row.words.push_str(&w.text);
                *sum += w.confidence;
                *n += 1;
                continue;
            }
        }
        last = Some(w.line);
        out.push((Row { was: -1, kind: Kind::Line, at: w.at, confidence: 0, words: w.text }, w.confidence, 1));
    }
    out.retain(|(r, ..)| r.words.chars().any(char::is_alphanumeric));
    out.into_iter().map(|(r, sum, n)| Row { confidence: (sum / n as f32) as i32, ..r }).collect()
}

/// Pieces of one line that tesseract took for several (monospaced text has wide gaps): beside one another, as high, no further apart than words are.
fn joined(mut rows: Vec<Row>) -> Vec<Row> {
    rows.sort_by_key(|r| r.at.x);
    let mut out: Vec<Row> = Vec::new();
    for r in rows {
        let beside = |o: &Row| {
            let (high, low) = (o.at.h.max(r.at.h), o.at.h.min(r.at.h));
            let gap = r.at.x - o.at.right();
            // (Without tall letters a word is lower, and stands on the same line still.)
            let both = o.at.bottom().min(r.at.bottom()) - o.at.y.max(r.at.y);
            low * 2 >= high && both * 10 >= low * 8 && gap >= 0 && gap <= high.max(8) * 5 / 4
        };
        match out.iter_mut().rev().find(|o| beside(o)) {
            Some(o) => {
                let (a, b) = (o.words.chars().count() as i32, r.words.chars().count() as i32);
                o.confidence = (o.confidence * a + r.confidence * b) / (a + b).max(1);
                o.at = o.at.unite(r.at);
                o.words = format!("{} {}", o.words, r.words);
            }
            None => out.push(r),
        }
    }
    out.sort_by_key(|r| (r.at.y, r.at.x));
    out
}

fn luma(p: [u8; 4]) -> i32 {
    (299 * p[0] as i32 + 587 * p[1] as i32 + 114 * p[2] as i32) / 1000
}

/// Outlined or filled boxes the size of a field or button: a straight edge above and one below it, as long and in line.
pub fn boxes(v: View, scale: f64) -> Vec<Rect> {
    outlined(v, scale, 32.0, 1100.0, 84.0)
}

/// Larger ones: a banner, a shop's coloured strip. Not things to press, but light words on them are read only turned round.
pub fn plates(v: View, scale: f64) -> Vec<Rect> {
    outlined(v, scale, 160.0, f64::MAX, 420.0).into_iter().filter(|b| b.h as f64 > 60.0 * scale).collect()
}

/// `long` to `wide`, up to `high` logical px.
fn outlined(v: View, scale: f64, long: f64, wide: f64, high: f64) -> Vec<Rect> {
    let s = |px: f64| (px * scale).round() as i32;
    let (long, wide, low, high) = (s(long), s(wide.min(1e6)), s(20.0), s(high));
    // Straight edges: (y, x0, x1), y the first row under it. The row on one side at least is plain all along.
    let mut edges: Vec<(i32, i32, i32)> = Vec::new();
    for y in 1..v.h {
        let (up, down) = (v.row(y - 1), v.row(y));
        let mut from = 0;
        while from < v.w {
            let (a, b) = (pixel(up, from as usize), pixel(down, from as usize));
            if alike(a, b, 3) {
                from += 1;
                continue;
            }
            let (mut plain_up, mut plain_down) = (true, true);
            let mut to = from + 1;
            while to < v.w {
                let (p, q) = (pixel(up, to as usize), pixel(down, to as usize));
                let (pu, pd) = (plain_up && alike(p, a, 3), plain_down && alike(q, b, 3));
                if alike(p, q, 3) || !(pu || pd) {
                    break;
                }
                (plain_up, plain_down) = (pu, pd);
                to += 1;
            }
            if to - from >= long {
                edges.push((y, from, to));
            }
            from = to;
        }
    }
    let mut out: Vec<Rect> = Vec::new();
    for (i, &(y0, a0, a1)) in edges.iter().enumerate() {
        if a1 - a0 > wide {
            continue;
        }
        // In line, but for round corners: one of the two edges may go further into them.
        let near = |e: &&(i32, i32, i32)| {
            let round = s(4.0) + (e.0 - y0) / 4;
            (e.1 - a0).abs() <= round && (e.2 - a1).abs() <= round
        };
        let under = edges[i + 1..].iter().take_while(|e| e.0 <= y0 + high).filter(|e| e.0 >= y0 + low).find(near);
        let Some(&(y1, b0, b1)) = under else { continue };
        let r = Rect::new(a0.min(b0), y0, a1.max(b1) - a0.min(b0), y1 - y0);
        // Two dividers of a menu have no sides. A box with round ends has them further out, but only halfway down: sides
        // that go all the way are of what the dividers are in.
        let side = |x: i32, out: i32| {
            let turns = |x: i32, y: i32| x > 0 && x < v.w && y >= 0 && y < v.h && !alike(v.at(x - 1, y), v.at(x, y), 3);
            let (y, far) = ((y0 + y1) / 2, s(5.0) + r.h / 2);
            (-s(5.0)..=s(5.0)).any(|d| turns(x + d, y))
                || (s(5.0)..=far).any(|d| turns(x + out * d, y) && ![y0 + 1, y1 - 2].iter().all(|&y| (-1..=1).any(|i| turns(x + out * d + i, y))))
        };
        // (A banner may go from side to side of the window.)
        let whole = |far: i32| wide >= v.w && far <= s(5.0);
        if !(whole(r.x) || side(r.x, -1)) || !(whole(v.w - r.right()) || side(r.right(), 1)) {
            continue;
        }
        // The same outline's inner and outer edge.
        if !out.iter().any(|o| same_place(*o, r, s(5.0))) && out.len() < 200 {
            out.push(r);
        }
    }
    out
}

/// Where light meets dark, or one colour another, going right or down from there. (Not a window's own round corners.)
fn drawn(v: View, x: i32, y: i32) -> bool {
    let differ = |a: [u8; 4], b: [u8; 4]| a[3].min(b[3]) > 200 && (0..3).any(|i| a[i].abs_diff(b[i]) >= 44);
    let p = v.at(x, y);
    (x + 1 < v.w && differ(p, v.at(x + 1, y))) || (y + 1 < v.h && differ(p, v.at(x, y + 1)))
}

/// Small things drawn by themselves, with nothing close by, that aren't among the text `rows`.
pub fn icons(v: View, rows: &[Row], scale: f64) -> Vec<Rect> {
    // On squares of 2 logical px; strokes up to 4 px apart are one thing's (a menu button's three lines).
    let side = ((2.0 * scale).round() as i32).max(1);
    let (cols, lines) = (v.w / side, v.h / side);
    let mut ink = vec![false; (cols.max(0) * lines.max(0)) as usize];
    for y in 0..lines * side {
        for x in 0..cols * side {
            if drawn(v, x, y) {
                ink[(y / side * cols + x / side) as usize] = true;
            }
        }
    }
    let px = |n: f64| (n * scale).round() as i32;
    let mut out = Vec::new();
    for start in 0..ink.len() {
        if !std::mem::take(&mut ink[start]) {
            continue;
        }
        let (mut found, mut open) = (Rect::default(), vec![start as i32]);
        while let Some(i) = open.pop() {
            let (c, r) = (i % cols, i / cols);
            found = found.unite(Rect::new(c * side, r * side, side, side));
            for (nc, nr) in (r - 2..=r + 2).flat_map(|nr| (c - 2..=c + 2).map(move |nc| (nc, nr))) {
                if nc >= 0 && nr >= 0 && nc < cols && nr < lines && std::mem::take(&mut ink[(nr * cols + nc) as usize]) {
                    open.push(nr * cols + nc);
                }
            }
        }
        let (long, short) = (found.w.max(found.h), found.w.min(found.h));
        // (A caret, a scroll bar, a divider are thin; three dots are too, but not as long.)
        let size = long >= px(7.0) && long <= px(48.0) && (short * 3 >= long || (short >= px(3.0) && long <= px(20.0)));
        // One stroke is a caret or a divider's end; three dots have gaps.
        let gap = |i: i32| {
            let line = if found.h > found.w { (found.x..found.right()).map(|x| (x, found.y + i)).collect::<Vec<_>>() } else { (found.y..found.bottom()).map(|y| (found.x + i, y)).collect() };
            line.iter().all(|&(x, y)| !drawn(v, x, y))
        };
        let size = size && (short * 3 >= long || (long / 4..long * 3 / 4).any(gap));
        if size && rows.iter().all(|r| r.kind == Kind::Field || area(r.at.intersect(found)) * 4 < area(found)) {
            out.push(found);
        }
    }
    out.truncate(ICONS);
    out
}

/// What the few signs that mean the same everywhere look like: a menu's three lines or dots, a cross, a plus. "": another.
fn shape(v: View, at: Rect) -> &'static str {
    let ground = v.at((at.x - 1).max(0), (at.y - 1).max(0));
    let on = |x: i32, y: i32| x >= 0 && y >= 0 && x < v.w && y < v.h && crate::image::difference(v.at(x, y), ground) >= 60;
    let mut r = Rect::default();
    for y in at.y..at.bottom() {
        for x in at.x..at.right() {
            if on(x, y) {
                r = r.unite(Rect::new(x, y, 1, 1));
            }
        }
    }
    if r.w < 2 || r.h < 2 || r.w.max(r.h) < 6 {
        return "";
    }
    // How often something is drawn along a line of `n` lines, and how much of each is.
    let runs = |n: i32, across: i32, is: &dyn Fn(i32, i32) -> bool| {
        let mut out: Vec<(i32, i32)> = Vec::new();  // (as wide as, how thick)
        let mut open = false;
        for i in 0..n {
            let wide = (0..across).filter(|&j| is(i, j)).count() as i32;
            match (wide > 0, open) {
                (true, true) => out.last_mut().map(|o| *o = (o.0.max(wide), o.1 + 1)).unwrap_or(()),
                (true, false) => out.push((wide, 1)),
                _ => (),
            }
            open = wide > 0;
        }
        out
    };
    let down = runs(r.h, r.w, &|i, j| on(r.x + j, r.y + i));
    let along = runs(r.w, r.h, &|i, j| on(r.x + i, r.y + j));
    if down.len() == 3 && along.len() == 1 && down.iter().all(|&(w, t)| w * 10 >= r.w * 8 && t * 3 <= r.w) {
        return "three lines";
    }
    let dots = |d: &[(i32, i32)], other: usize| d.len() == 3 && other == 1 && d.iter().all(|&(w, t)| (w - t).abs() <= 1 + w / 3);
    if dots(&down, along.len()) || dots(&along, down.len()) {
        return "three dots";
    }
    if (r.w - r.h).abs() * 5 > r.w.max(r.h) || r.w < 7 {
        return "";
    }
    let n = 16;
    let spot = |i: i32, j: i32| on(r.x + (r.w - 1) * i / n, r.y + (r.h - 1) * j / n);
    let near = |i: i32, j: i32| (-1..=1).any(|d| spot((i + d).clamp(0, n), j));
    let slants = (0..=n).filter(|&i| near(i, i)).count() + (0..=n).filter(|&i| near(n - i, i)).count();
    let straight = (0..=n).filter(|&i| spot(i, n / 2) || spot(i, n / 2 + 1)).count() + (0..=n).filter(|&i| near(n / 2, i)).count();
    let (sides, corners) = ([(n / 2, 0), (n / 2, n), (0, n / 2), (n, n / 2)], [(1, 1), (n - 1, 1), (1, n - 1), (n - 1, n - 1)]);
    let whole = 2 * (n as usize + 1);
    match () {
        _ if slants * 10 >= whole * 9 && !sides.iter().any(|&(i, j)| spot(i, j)) => "cross",
        _ if straight * 10 >= whole * 9 && !corners.iter().any(|&(i, j)| spot(i, j)) && !spot(n / 4, n / 4) && !spot(3 * n / 4, n / 4) => "plus",
        _ => "",
    }
}

/// The same drawing in both, whatever is behind it: a button lit up under the pointer has its icon still.
fn same_drawing(now: View, was: View, at: Rect, before: Rect) -> bool {
    let (mut both, mut any) = (0, 0);
    for y in 0..at.h.min(before.h) {
        for x in 0..at.w.min(before.w) {
            let a = drawn(now, at.x + x, at.y + y);
            // (A pixel off is still it.)
            let near = |d: i32| (at.x + x + d >= 0 && at.x + x + d < now.w) && drawn(now, at.x + x + d, at.y + y);
            if drawn(was, before.x + x, before.y + y) {
                any += 1;
                both += (a || near(1) || near(-1)) as i32;
            }
        }
    }
    any > 0 && both * 100 >= any * 85
}

fn same_place(a: Rect, b: Rect, near: i32) -> bool {
    (a.x - b.x).abs() <= near && (a.y - b.y).abs() <= near && (a.right() - b.right()).abs() <= near && (a.bottom() - b.bottom()).abs() <= near
}

fn area(r: Rect) -> i64 {
    r.w.max(0) as i64 * r.h.max(0) as i64
}

/// How many of a hundred pixels of `r` in `a` are what `b` has `dy` rows further down.
fn agreement(a: View, b: View, r: Rect, dy: i32) -> i64 {
    let r = r.intersect(a.rect());
    let from = Rect::new(r.x, r.y + dy, r.w, r.h);
    if r.empty() || from.intersect(b.rect()) != from {
        return 0;
    }
    let mut same = 0i64;
    for y in 0..r.h {
        let (p, q) = (a.span(r.y + y, r.x, r.right()), b.span(from.y + y, r.x, r.right()));
        same += p.chunks_exact(4).zip(q.chunks_exact(4)).filter(|(p, q)| alike(pixel(p, 0), pixel(q, 0), TOL)).count() as i64;
    }
    same * 100 / area(r)
}

/// The squares of `now` that aren't what `was` had there, nor `dy` further down, as boxes round those that lie together.
pub fn changed(now: View, was: View, dy: i32) -> Vec<Rect> {
    let (cols, rows) = ((now.w + CELL - 1) / CELL, (now.h + CELL - 1) / CELL);
    let cell = |c: i32, r: i32| Rect::new(c * CELL, r * CELL, CELL, CELL).intersect(now.rect());
    let mut other: Vec<bool> = Vec::with_capacity((cols * rows) as usize);
    for r in 0..rows {
        for c in 0..cols {
            let at = cell(c, r);
            other.push(agreement(now, was, at, 0) < 98 && (dy == 0 || agreement(now, was, at, dy) < 98));
        }
    }
    let mut out = Vec::new();
    for start in 0..other.len() {
        if !std::mem::take(&mut other[start]) {
            continue;
        }
        let mut found = Rect::default();
        let mut open = vec![start as i32];
        while let Some(i) = open.pop() {
            let (c, r) = (i % cols, i / cols);
            found = found.unite(cell(c, r));
            for (nc, nr) in (r - 1..=r + 1).flat_map(|nr| (c - 2..=c + 2).map(move |nc| (nc, nr))) {
                if nc >= 0 && nr >= 0 && nc < cols && nr < rows && std::mem::take(&mut other[(nr * cols + nc) as usize]) {
                    open.push(nr * cols + nc);
                }
            }
        }
        out.push(found);
    }
    out
}

/// How far the page moved up (down: below 0) between the two; 0: it didn't, or it can't be told. By the edges of what is drawn, points where
/// light meets dark: a page's sides may stay in their place, and so may a faint shade behind it, which no whole row would match over
/// (shift.rs, exact, is for stitching).
fn moved(now: View, was: View) -> i32 {
    const POINTS: usize = 6000;
    const LEAST: usize = 60;
    let edge = |v: View, x: i32, y: i32| (luma(v.at(x, y)) - luma(v.at(x + 1, y))).abs() >= 48;
    let same = |x: i32, y: i32, to: i32| alike(now.at(x, to), was.at(x, y), TOL) && alike(now.at(x + 1, to), was.at(x + 1, y), TOL);
    let mut points = Vec::new();
    for y in 0..was.h.min(now.h) {
        points.extend((0..was.w.min(now.w) - 1).filter(|&x| edge(was, x, y) && !same(x, y, y)).map(|x| (x, y)));
    }
    if points.len() > POINTS {
        points = (0..POINTS).map(|i| points[i * points.len() / POINTS]).collect();
    }
    // Only what lands where the page is, not under a bar that stays, could be seen again.
    let (Some(top), Some(bottom)) = (points.first().map(|p| p.1), points.last().map(|p| p.1)) else { return 0 };
    let most = was.h.min(now.h) * 9 / 10;
    let mut scores = Vec::new();
    for dy in (1..=most).flat_map(|d| [d, -d]) {
        let (mut hit, mut seen) = (0usize, 0usize);
        for &(x, y) in points.iter().filter(|p| (top..=bottom).contains(&(p.1 - dy))) {
            seen += 1;
            hit += same(x, y, y - dy) as usize;
        }
        // Weighted steeply by how many of those that could did: lines much like one another match many points at a wrong place, never nearly all.
        let part = hit as f64 / seen.max(1) as f64;
        if hit >= LEAST {
            scores.push((hit as f64 * part.powi(6), part, dy));
        }
    }
    let Some(&(best, part, dy)) = scores.iter().max_by(|a, b| a.0.total_cmp(&b.0)) else { return 0 };
    let rival = scores.iter().filter(|s| (s.2 - dy).abs() > 3).map(|s| s.0).fold(0.0, f64::max);
    if part >= 0.5 && best >= 1.5 * rival { dy } else { 0 }
}

/// Boxes that touch are one; more than four are read as one, as each costs a start of tesseract.
fn few(mut boxes: Vec<Rect>) -> Vec<Rect> {
    let mut i = 0;
    while i < boxes.len() {
        match (i + 1..boxes.len()).find(|&j| !boxes[i].grown(4).intersect(boxes[j]).empty()) {
            Some(j) => {
                boxes[i] = boxes[i].unite(boxes[j]);
                boxes.swap_remove(j);
                i = 0;
            }
            None => i += 1,
        }
    }
    if boxes.len() > 4 {
        boxes = vec![boxes.iter().fold(Rect::default(), |a, b| a.unite(*b))];
    }
    boxes
}

/// The part `r` of `p` as tesseract reads it best, and how much larger: light words in a dark box on a light page are turned round.
fn for_reading(p: &Image, r: Rect, boxes: &[Rect], scale: f64) -> (Gray, f64) {
    let mut part = Image::new(r.w, r.h);
    for y in 0..r.h {
        part.row_mut(y).copy_from_slice(p.view().span(r.y + y, r.x, r.right()));
    }
    let mean = |v: View, r: Rect| {
        let sum: i64 = (r.y..r.bottom()).map(|y| v.span(y, r.x, r.right()).chunks_exact(4).map(|c| luma(pixel(c, 0)) as i64).sum::<i64>()).sum();
        sum / area(r).max(1)
    };
    let light = mean(part.view(), Rect::new(0, 0, r.w, r.h)) >= 128;
    for b in boxes {
        let b = b.intersect(r);
        let b = Rect::new(b.x - r.x, b.y - r.y, b.w, b.h);
        if b.empty() || (mean(part.view(), b) >= 128) == light {
            continue;
        }
        // The box's own colour (what most of it is) becomes the page's side of gray; its round ends too.
        let mut much = [0u32; 256];
        (b.y..b.bottom()).for_each(|y| part.view().span(y, b.x, b.right()).chunks_exact(4).for_each(|c| much[luma(pixel(c, 0)).clamp(0, 255) as usize] += 1));
        let ground = (0..256).max_by_key(|&i| much[i]).unwrap_or(0) as i32;
        let far = if light { 255 - ground } else { ground }.max(1);
        let dark = |p: [u8; 4]| (luma(p) >= 128) != light;
        for y in b.y..b.bottom() {
            let row = part.view().row(y);
            let from = (0..=b.h / 2).take_while(|i| b.x - i >= 0 && dark(pixel(row, (b.x - i) as usize))).last().map_or(b.x, |i| b.x - i);
            let to = (0..=b.h / 2).take_while(|i| b.right() + i < r.w && dark(pixel(row, (b.right() + i) as usize))).last().map_or(b.right(), |i| b.right() + i + 1);
            for c in part.row_mut(y)[from as usize * 4..to as usize * 4].chunks_exact_mut(4) {
                let v = luma(pixel(c, 0));
                let v = if light { (255 - v) * 255 / far } else { 255 - (v * 255 / far).min(255) };
                c[..3].fill(v.clamp(0, 255) as u8);
            }
        }
    }
    let gray = pack::for_reading(&part, scale).0;
    let factor = gray.w as f64 / r.w as f64;
    (gray, factor)
}

/// The inside of a wide, low box that has something pale drawn in it, up to where that ends.
fn hint(p: &Image, b: Rect, scale: f64) -> Option<Rect> {
    if (b.w as f64) < 120.0 * scale || b.w < b.h * 3 || b.h as f64 > 90.0 * scale {
        return None;
    }
    let edge = (4.0 * scale) as i32 + b.h / 12;
    let inside = Rect::new(b.x + edge, b.y + edge, b.w - 2 * edge, b.h - 2 * edge).intersect(p.view().rect());
    if inside.empty() {
        return None;
    }
    let ground = luma(p.view().at(inside.right() - 1, inside.y));
    let inked = |x: i32| (inside.y..inside.bottom()).any(|y| (luma(p.view().at(x, y)) - ground).abs() > 24);
    let columns: Vec<i32> = (inside.x..inside.right()).filter(|&x| inked(x)).collect();
    // (A caret is a column or two.)
    if columns.len() < (12.0 * scale) as usize {
        return None;
    }
    let (from, to) = (columns[0], columns[columns.len() - 1]);
    Some(Rect::new(from - edge, inside.y, to - from + 2 * edge, inside.h).intersect(inside))
}

/// From its lightest to its darkest made from white to black.
fn stretched(g: &mut Gray) {
    let (low, high) = g.px.iter().fold((255u8, 0u8), |(l, h), &v| (l.min(v), h.max(v)));
    let span = (high - low).max(1) as u32;
    g.px.iter_mut().for_each(|v| *v = ((*v - low) as u32 * 255 / span) as u8);
}

/// The rows of an answer of ours, as the shell kept them.
fn rows_of(text: &str) -> Vec<Row> {
    let row = |l: &str| {
        let mut w = l.splitn(8, ' ');
        w.next()?;
        let kind = Kind::of(w.next()?)?;
        let mut n = || w.next()?.parse::<i32>().ok();
        let (at, confidence) = (Rect::new(n()?, n()?, n()?, n()?), n()?);
        Some(Row { was: -1, kind, at, confidence, words: w.next().unwrap_or("").into() })
    };
    text.lines().take(ROWS).map(|l| row(l).unwrap_or(Row { was: -1, kind: Kind::Changed, at: Rect::default(), confidence: 0, words: String::new() })).collect()
}

/// What is still there of what was known, and where; and the parts to read.
pub fn carried(now: View, was: View, known: &[Row], again: Rect) -> (Vec<Row>, Vec<Rect>, i32) {
    let band = now.rect();
    let dy = moved(now, was);
    let parts = changed(now, was, dy);
    let mut kept = Vec::new();
    for (i, k) in known.iter().enumerate() {
        if k.at.empty() || matches!(k.kind, Kind::Changed | Kind::Icon) {
            continue;
        }
        for by in if dy != 0 { vec![dy, 0] } else { vec![0] } {
            let at = Rect::new(k.at.x, k.at.y - by, k.at.w, k.at.h);
            // A little of it may differ: the caret in a field, the line under a link.
            if at.intersect(band) == at && agreement(now, was, at, by) >= 97 && at.intersect(again).empty() {
                kept.push(Row { was: i as i32, at, ..k.clone() });
                break;
            }
        }
    }
    (kept, parts, dy)
}

/// Lines and outlines together: what lies in what.
fn arranged(mut rows: Vec<Row>, outlines: &[Rect], known: &[Row], scale: f64) -> Vec<Row> {
    rows.iter_mut().filter(|r| r.kind == Kind::Button).for_each(|r| r.kind = Kind::Line);
    let still: Vec<Row> = rows.iter().filter(|r| r.kind == Kind::Field).cloned().collect();
    rows.retain(|r| r.kind == Kind::Line);
    let mut fields = Vec::new();
    for b in outlines {
        // A box in it: this is what holds them. But a field may have a button or two at its end.
        let within: Vec<&Rect> = outlines.iter().filter(|o| *o != b && area(o.intersect(*b)) * 10 >= area(**o) * 9 && area(**o) * 10 < area(*b) * 9).collect();
        if !within.is_empty() && (b.w < b.h * 6 || b.h as f64 > 72.0 * scale || within.iter().map(|o| o.w).sum::<i32>() * 10 > b.w * 3 || within.iter().any(|o| o.x < b.x + b.w / 2)) {
            continue;
        }
        let mine = |r: &Row| area(r.at.intersect(*b)) * 10 >= area(r.at) * 7 && within.iter().all(|o| area(r.at.intersect(**o)) * 2 < area(r.at));
        let inside: Vec<usize> = (0..rows.len()).filter(|&i| mine(&rows[i])).collect();
        let text: i32 = inside.iter().map(|&i| rows[i].at.w).sum();
        let wide = b.w as f64 >= 120.0 * scale && b.w >= b.h * 3;
        let was = known.iter().position(|k| k.kind == Kind::Field && same_place(k.at, *b, (6.0 * scale) as i32));
        // A button's words are in its middle, a field's begin at its left.
        let middle = inside.first().is_some_and(|&i| ((rows[i].at.x - b.x) - (b.right() - rows[i].at.right())).abs() * 10 <= b.w * 2);
        if inside.len() == 1 && was.is_none() && (!wide || (middle && within.is_empty() && text * 4 >= b.w)) {
            rows[inside[0]].kind = Kind::Button;
        } else if wide {
            // What is in it says what it is for, or was typed; a letter or two is an icon.
            let said = |r: &Row| r.words.chars().filter(|c| c.is_alphanumeric()).count() > 2;
            let mut words: Vec<String> = inside.iter().map(|&i| &rows[i]).filter(|r| said(r)).map(|r| r.words.clone()).collect();
            if inside.is_empty() {
                words.extend(still.iter().find(|f| same_place(f.at, *b, (6.0 * scale) as i32)).map(|f| f.words.clone()));
            }
            fields.push(Row { was: was.map_or(-1, |i| i as i32), kind: Kind::Field, at: *b, confidence: 100, words: words.join(" ") });
            inside.iter().rev().for_each(|&i| drop(rows.remove(i)));
        }
    }
    rows.extend(fields);
    rows.sort_by_key(|r| (r.at.y + r.at.h / 2, r.at.x));
    rows
}

fn look(wire: &Wire, s: &Said) -> Result<Outcome<(Vec<Row>, i32)>, Over> {
    let bad = || Over::Gone("a look that makes no sense".into());
    let scale = s.word(1).filter(|v: &f64| (0.25..=8.0).contains(v)).ok_or_else(bad)?;
    let mut n = [0i32; 7];
    for (i, n) in n.iter_mut().enumerate() {
        *n = s.word(2 + i).filter(|v| (0..=SIDE).contains(v)).ok_or_else(bad)?;
    }
    let [w, h, cx, cy, cw, ch, have] = n;
    let picture = |i: usize| -> Result<Image, Over> {
        let whole = Rect::new(0, 0, w, h);
        if whole.empty() || area(whole) > 64 << 20 {
            return Err(bad());
        }
        Ok(pack::read(s.files.get(i).ok_or_else(bad)?, w as u64 * 4, whole)?)
    };
    let now = picture(0)?;
    let again = Rect::new(cx, cy, cw, ch).intersect(now.view().rect());
    let outlines = boxes(now.view(), scale);
    let dark: Vec<Rect> = plates(now.view(), scale).into_iter().chain(outlines.iter().copied()).collect();  // (what lies on a plate after it)
    let (mut rows, mut parts, mut dy, mut known, mut before) = (Vec::new(), vec![now.view().rect()], 0, Vec::new(), None);
    if have == 1 {
        let was = picture(1)?;
        known = rows_of(&still::text_of(s.files.get(2).ok_or_else(bad)?, 1 << 20)?);
        (rows, parts, dy) = carried(now.view(), was.view(), &known, again);
        before = Some(was);
    }
    let shown = if have == 1 { parts.clone() } else { Vec::new() };
    if !again.empty() {
        parts.push(again);
    }
    // Whole lines, and those that go on into a part are read again with it.
    let line = (10.0 * scale) as i32;
    let mut parts: Vec<Rect> = parts.into_iter().map(|p| p.grown(line).intersect(now.view().rect())).collect();
    for r in rows.iter().filter(|r| r.kind != Kind::Field || !r.words.is_empty()) {
        for p in parts.iter_mut().filter(|p| !p.intersect(r.at).empty()) {
            *p = p.unite(r.at.grown(3).intersect(now.view().rect()));
        }
    }
    let parts = few(parts);
    // (A field's words went into its row: read with it, or as they were.)
    rows.retain(|r| r.kind != Kind::Field || parts.iter().all(|p| p.intersect(r.at).empty()));
    for p in &parts {
        let (gray, factor) = for_reading(&now, *p, &dark, scale);

        let mut tesseract = Command::new("tesseract");
        // (One thread: its others only spin, and cost more than they bring for parts this small.)
        tesseract.env("OMP_THREAD_LIMIT", "1").args(["stdin", "stdout", "--psm", "11", "tsv"]);
        let sheet = match still::tesseract(wire, tesseract, &gray)? {
            Outcome::Got(sheet) => sheet,
            Outcome::Gone => return Ok(Outcome::Gone),
            Outcome::Failed(why) => return Ok(Outcome::Failed(why)),
        };
        let back = |v: i32| (v as f64 / factor).round() as i32;
        for mut l in joined(lines(words(&still::text_of(&sheet.file, 4 << 20)?))) {
            l.at = Rect::new(p.x + back(l.at.x), p.y + back(l.at.y), back(l.at.w).max(1), back(l.at.h).max(1)).intersect(now.view().rect());
            // One that was known, in its place and saying the same, is that one.
            match rows.iter().position(|r| area(r.at.intersect(l.at)) * 2 > area(r.at).min(area(l.at))) {
                Some(i) if rows[i].words == l.words => {}
                Some(_) => {
                    // (All that it is instead of: a line may have been read in pieces before.)
                    rows.retain(|r| area(r.at.intersect(l.at)) * 2 <= area(r.at).min(area(l.at)));
                    rows.push(l);
                }
                None => rows.push(l),
            }
        }
    }
    // Pale words alone in a field ("Search", until something is typed) are lost on a sheet with black ones: read by themselves.
    let read = |b: &Rect| parts.iter().any(|p| !p.intersect(*b).empty());
    let pale: Vec<Rect> = outlines.iter().filter(|b| read(b) && rows.iter().all(|r| r.at.intersect(**b).empty())).filter_map(|b| hint(&now, *b, scale)).take(HINTS).collect();
    for b in pale {
        let (mut gray, factor) = for_reading(&now, b, &[], scale);
        stretched(&mut gray);
        let mut tesseract = Command::new("tesseract");
        tesseract.env("OMP_THREAD_LIMIT", "1").args(["stdin", "stdout", "--psm", "7", "tsv"]);
        let sheet = match still::tesseract(wire, tesseract, &gray)? {
            Outcome::Got(sheet) => sheet,
            Outcome::Gone => return Ok(Outcome::Gone),
            Outcome::Failed(_) => continue,
        };
        let back = |v: i32| (v as f64 / factor).round() as i32;
        for mut l in lines(words(&still::text_of(&sheet.file, 4 << 20)?)) {
            l.at = Rect::new(b.x + back(l.at.x), b.y + back(l.at.y), back(l.at.w).max(1), back(l.at.h).max(1)).intersect(b);
            rows.push(l);
        }
    }
    let mut rows = arranged(rows, &outlines, &known, scale);
    let mut taken = vec![false; known.len()];
    let near = (3.0 * scale).ceil() as i32;
    for at in icons(now.view(), &rows, scale) {
        let same = |by: i32| {
            let old = |k: &Row| Rect::new(k.at.x, k.at.y - by, k.at.w, k.at.h);
            let was = before.as_ref()?.view();
            (0..known.len()).find(|&i| !taken[i] && known[i].kind == Kind::Icon && same_place(old(&known[i]), at, near) && same_drawing(now.view(), was, at, known[i].at))
        };
        let was = same(0).or_else(|| if dy != 0 { same(dy) } else { None });
        if let Some(i) = was {
            taken[i] = true;
        }
        rows.push(Row { was: was.map_or(-1, |i| i as i32), kind: Kind::Icon, at, confidence: 100, words: shape(now.view(), at).into() });
    }
    rows.sort_by_key(|r| (r.at.y + r.at.h / 2, r.at.x));
    rows.truncate(ROWS - 60);
    rows.extend(few(shown).into_iter().map(|at| Row { was: -1, kind: Kind::Changed, at, confidence: 100, words: String::new() }));
    Ok(Outcome::Got((rows, dy)))
}

/// `p` no longer than `most` on any side: each pixel the mean of those it stands for.
pub fn smaller(p: &Image, most: i32) -> Image {
    let long = p.w.max(p.h);
    if long <= most {
        return p.clone();
    }
    let to = |v: i32| ((v as i64 * most as i64 / long as i64) as i32).max(1);
    let mut out = Image::new(to(p.w), to(p.h));
    let (w, h) = (out.w, out.h);
    for y in 0..h {
        let (y0, y1) = (y as i64 * p.h as i64 / h as i64, ((y as i64 + 1) * p.h as i64 / h as i64));
        for x in 0..w {
            let (x0, x1) = (x as i64 * p.w as i64 / w as i64, ((x as i64 + 1) * p.w as i64 / w as i64));
            let mut sum = [0u32; 4];
            let mut n = 0;
            for sy in y0..y1.max(y0 + 1) {
                for c in p.view().span(sy as i32, x0 as i32, x1.max(x0 + 1) as i32).chunks_exact(4) {
                    sum.iter_mut().zip(c).for_each(|(s, c)| *s += *c as u32);
                    n += 1;
                }
            }
            let to = &mut out.row_mut(y)[x as usize * 4..][..4];
            to.iter_mut().zip(sum).for_each(|(t, s)| *t = (s / n) as u8);
        }
    }
    out
}

/// 0 to 9, five columns by seven rows, a bit each from the top left.
const DIGITS: [[u8; 7]; 10] = [
    [14, 17, 19, 21, 25, 17, 14],
    [4, 12, 4, 4, 4, 4, 14],
    [14, 17, 1, 2, 4, 8, 31],
    [31, 2, 4, 2, 1, 17, 14],
    [2, 6, 10, 18, 31, 2, 2],
    [31, 16, 30, 1, 1, 17, 14],
    [6, 8, 16, 30, 17, 17, 14],
    [31, 1, 2, 4, 8, 8, 8],
    [14, 17, 17, 14, 17, 17, 14],
    [14, 17, 17, 15, 1, 2, 12],
];
const MARK: [u8; 4] = [214, 0, 110, 255];

fn fill(p: &mut Image, r: Rect, c: [u8; 4]) {
    let r = r.intersect(p.view().rect());
    for y in r.y..r.bottom() {
        p.row_mut(y)[r.x as usize * 4..r.right() as usize * 4].chunks_exact_mut(4).for_each(|d| d.copy_from_slice(&c));
    }
}

/// A frame round `r` and its number above it (below, at the top).
fn mark(p: &mut Image, r: Rect, number: u32) {
    let r = r.grown(3);
    for side in [Rect::new(r.x, r.y, r.w, 1), Rect::new(r.x, r.bottom() - 1, r.w, 1), Rect::new(r.x, r.y, 1, r.h), Rect::new(r.right() - 1, r.y, 1, r.h)] {
        fill(p, side, MARK);
    }
    let digits: Vec<usize> = number.to_string().bytes().map(|b| (b - b'0') as usize).collect();
    const BIG: i32 = 2;
    let (w, h) = (digits.len() as i32 * 6 * BIG + BIG, 9 * BIG);
    let tag = Rect::new((r.x + r.w / 2 - w / 2).clamp(0, (p.w - w).max(0)), if r.y >= h { r.y - h } else { r.bottom() }, w, h);
    fill(p, tag, MARK);
    for (i, d) in digits.iter().enumerate() {
        for (y, bits) in DIGITS[*d].iter().enumerate() {
            for x in (0..5).filter(|x| bits >> (4 - x) & 1 == 1) {
                fill(p, Rect::new(tag.x + BIG + (i as i32 * 6 + x) * BIG, tag.y + BIG + y as i32 * BIG, BIG, BIG), [255; 4]);
            }
        }
    }
}

fn view(s: &Said) -> Result<(Sheet, i32, i32), Over> {
    let bad = || Over::Gone("a view that makes no sense".into());
    let most: i32 = s.word(1).filter(|v| (32..=4096).contains(v)).ok_or_else(bad)?;
    let (whole, used) = still::picture(s, 3)?;
    let mut p = smaller(&whole, most);
    if s.word(2) == Some(1) {
        for c in p.px.chunks_exact_mut(4) {
            let v = luma(pixel(c, 0)) as u8;
            c[..3].fill(v);
        }
    }
    if let Some(marks) = s.files.get(used) {
        for l in still::text_of(marks, 1 << 16)?.lines().take(ROWS) {
            let n: Vec<i32> = l.split(' ').filter_map(|w| w.parse().ok()).collect();
            let [id @ 0..=999_999, x, y, w, h] = n[..] else { continue };
            if [x, y, w, h].iter().any(|v| !(0..=SIDE).contains(v)) {
                continue;
            }
            let wide = p.w as i64;
            let to = |v: i32| (v as i64 * wide / whole.w.max(1) as i64) as i32;
            mark(&mut p, Rect::new(to(x), to(y), to(w).max(1), to(h).max(1)), id as u32);
        }
    }
    Ok((Sheet::with(&pack::png(&p, png::Compression::Balanced)?)?, p.w, p.h))
}

pub fn job(wire: &Wire, s: &Said) -> Result<(), Over> {
    let failed = |o: Over| match o {
        Over::Gone(why) | Over::Stop { why, .. } => wire.say(&format!("failed {why}"), &[]),
    };
    if s.what() == "view" {
        return match view(s) {
            Ok((png, w, h)) => wire.say(&format!("viewed {w} {h}"), &[&png.file]),
            Err(o) => failed(o),
        };
    }
    match look(wire, s) {
        Ok(Outcome::Gone) => Ok(()),
        Ok(Outcome::Failed(why)) => wire.say(&format!("failed {why}"), &[]),
        Ok(Outcome::Got((rows, dy))) => {
            let mut text = String::new();
            for r in &rows {
                text += &format!("{} {} {} {} {} {} {} {}\n", r.was, r.kind.name(), r.at.x, r.at.y, r.at.w, r.at.h, r.confidence, r.words);
            }
            wire.say(&format!("looked {} {dy}", rows.len()), &[&Sheet::with(text.as_bytes())?.file])
        }
        Err(o) => failed(o),
    }
}

#[cfg(test)]
#[path = "look_tests.rs"]
mod tests;
