//! The 2D capture's walk, a serpentine: down the first column to its end, a step right, up the next column to
//! the top, a step right, down... (an area that scrolls only sideways: steps right). It starts where the
//! content starts (the capture scrolls left and up first). Each picture is fed after the move next() asked
//! for has settled.

use crate::image::{Image, Rect, View};
use crate::mosaic::{Bands, Mosaic};
use crate::shift::{register_horizontal, register_vertical, Shift};

/// Rows (or columns) each step keeps of the last.
pub const OVERLAP: i32 = 64;

/// Picture px to scroll by (right, down).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Move {
    pub dx: i32,
    pub dy: i32,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Fed {
    More,
    End,
    Cap,
    Lost,
}

#[derive(Clone, Copy, Default, PartialEq)]
enum Dir {
    Down,
    Up,
    #[default]
    Right,
}

#[derive(Default)]
pub struct Scan {
    dir: Dir,
    area: Rect,
    vertical: bool,
    last_column: bool,
    /// where the content is (px right and down of the start)
    pub x: i32,
    pub y: i32,
    max_y: Option<i32>,
    still: i32,
    step_x: i32,
    step_y: i32,
    /// pop-up boxes the last feed mended
    pub mended: usize,
    pub pictures: i32,
    pub columns: i32,
    /// the last feed's measure (dy: along the move)
    pub last: Shift,
    live: Vec<Rect>,
    prev: Image,
    pub mosaic: Mosaic,
}

impl Scan {
    /// `area`, `bands` as Mosaic's; `vertical`: it scrolls down too. `live`: masked when measuring (where
    /// `first` has it; it moves with the content).
    pub fn new(first: View, area: Rect, bands: Bands, vertical: bool, cap: i32, live: Vec<Rect>) -> Scan {
        let area = area.intersect(first.rect());
        let mosaic = Mosaic::new(first, area, bands, cap, cap);
        let body = mosaic.body_rect();
        let mut prev = Image::default();
        prev.copy_from(first);
        Scan {
            dir: if vertical { Dir::Down } else { Dir::Right },
            area,
            vertical,
            step_x: (body.w - OVERLAP).max(16),
            step_y: (body.h - OVERLAP).max(16),
            pictures: 1,
            columns: 1,
            live,
            prev,
            mosaic,
            ..Default::default()
        }
    }
    pub fn next(&self) -> Move {
        match self.dir {
            Dir::Down => Move { dx: 0, dy: self.max_y.map_or(self.step_y, |m| self.step_y.min(m - self.y).max(1)) },
            Dir::Up => Move { dx: 0, dy: -self.step_y.min(self.y).max(1) },
            Dir::Right => Move { dx: self.step_x, dy: 0 },
        }
    }
    /// A column is done.
    fn turn(&mut self) -> Fed {
        if !self.vertical || self.last_column {
            return Fed::End;
        }
        self.dir = Dir::Right;
        self.still = 0;
        Fed::More
    }
    /// `asked`: what was really asked (less than next() after a step taken half back).
    pub fn feed(&mut self, cur: View, asked: Move) -> Fed {
        self.mended = 0;
        let body = self.mosaic.body_rect();
        // It moved with the content.
        let live: Vec<Rect> = self.live.iter().map(|l| Rect::new(l.x - self.x, l.y - self.y, l.w, l.h)).collect();
        let prev = self.prev.view();
        let s = match self.dir {
            Dir::Down => register_vertical(prev, cur, self.area, body.h, asked.dy, &live),
            Dir::Up => register_vertical(cur, prev, self.area, body.h, -asked.dy, &live), // it came down: b, a swapped
            Dir::Right => register_horizontal(prev, cur, self.area, body.w, asked.dx, &live),
        };
        self.last = s;
        if s.same {
            // The end of the way: a column's bottom (twice, as a scroll may come late), the top, the right.
            if self.dir == Dir::Up {
                self.y = 0;
                return self.turn();
            }
            self.still += 1;
            if self.still < 2 {
                return Fed::More;
            }
            if self.dir == Dir::Down {
                self.max_y = Some(self.y);
                return self.turn();
            }
            return Fed::End;
        }
        if s.dy <= 0 || s.confidence < 0.5 {
            return Fed::Lost;
        }
        self.still = 0;
        let was = self.dir;
        match self.dir {
            Dir::Down => self.y += s.dy,
            // Asked to land on the top: a px off is the measure's.
            Dir::Up => self.y = if self.y - s.dy <= 2 { 0 } else { self.y - s.dy },
            Dir::Right => {
                self.x += s.dy;
                self.columns += 1;
                // Short of the step: the right end is in this column (no further scroll past it: a browser
                // takes a push past the side for "back" or "forward").
                if s.dy * 2 < asked.dx {
                    self.last_column = true;
                }
                if self.vertical {
                    self.dir = if self.y > 0 { Dir::Up } else { Dir::Down };
                }
            }
        }
        self.mended = self.mosaic.repair(cur, self.x, self.y);
        let room = self.mosaic.add(cur, self.x, self.y);
        self.prev.copy_from(cur);
        self.pictures += 1;
        if !room {
            return Fed::Cap;
        }
        match was {
            Dir::Right if !self.vertical && self.last_column => Fed::End,
            Dir::Down if self.max_y.is_some_and(|m| self.y >= m - 2) => self.turn(),
            Dir::Up if self.y == 0 => self.turn(),
            _ => Fed::More,
        }
    }
}
