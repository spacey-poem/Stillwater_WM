//! Plain RGBA pictures and rectangles: rows top first, 4 bytes a pixel.
//!
//! Every pixel is reached through a slice, so a wrong coordinate is a panic (this program
//! ends, and the capture with it), never a read or a write outside the picture.

/// A rectangle in a picture's px. Empty when `w` or `h` is 0 or less.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Rect {
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
}

impl Rect {
    pub const fn new(x: i32, y: i32, w: i32, h: i32) -> Rect {
        Rect { x, y, w, h }
    }
    pub fn empty(&self) -> bool {
        self.w <= 0 || self.h <= 0
    }
    pub fn right(&self) -> i32 {
        self.x + self.w
    }
    pub fn bottom(&self) -> i32 {
        self.y + self.h
    }
    pub fn contains(&self, px: i32, py: i32) -> bool {
        px >= self.x && py >= self.y && px < self.right() && py < self.bottom()
    }
    pub fn intersect(&self, o: Rect) -> Rect {
        let (x0, y0) = (self.x.max(o.x), self.y.max(o.y));
        let (x1, y1) = (self.right().min(o.right()), self.bottom().min(o.bottom()));
        if x1 > x0 && y1 > y0 {
            Rect::new(x0, y0, x1 - x0, y1 - y0)
        } else {
            Rect::default()
        }
    }
    pub fn unite(&self, o: Rect) -> Rect {
        if self.empty() {
            return o;
        }
        if o.empty() {
            return *self;
        }
        let (x0, y0) = (self.x.min(o.x), self.y.min(o.y));
        Rect::new(x0, y0, self.right().max(o.right()) - x0, self.bottom().max(o.bottom()) - y0)
    }
    /// `self` grown by `n` on every side.
    pub fn grown(&self, n: i32) -> Rect {
        Rect::new(self.x - n, self.y - n, self.w + 2 * n, self.h + 2 * n)
    }
    /// Turned on its side (x and y change places).
    pub fn transposed(&self) -> Rect {
        Rect::new(self.y, self.x, self.h, self.w)
    }
}

/// Pixel `i` of a row.
#[inline(always)]
pub fn pixel(row: &[u8], i: usize) -> [u8; 4] {
    let p = &row[i * 4..i * 4 + 4];
    [p[0], p[1], p[2], p[3]]
}

/// Whether two pixels are alike within `tol` per channel (alpha ignored).
#[inline(always)]
pub fn alike(a: [u8; 4], b: [u8; 4], tol: u8) -> bool {
    a[0].abs_diff(b[0]) <= tol && a[1].abs_diff(b[1]) <= tol && a[2].abs_diff(b[2]) <= tol
}

/// The three channels' differences, summed.
#[inline(always)]
pub fn difference(a: [u8; 4], b: [u8; 4]) -> i32 {
    a[0].abs_diff(b[0]) as i32 + a[1].abs_diff(b[1]) as i32 + a[2].abs_diff(b[2]) as i32
}

/// Borrowed pixels.
#[derive(Clone, Copy)]
pub struct View<'a> {
    px: &'a [u8],
    pub w: i32,
    pub h: i32,
    stride: usize,
}

impl<'a> View<'a> {
    pub fn rect(&self) -> Rect {
        Rect::new(0, 0, self.w, self.h)
    }
    #[inline]
    pub fn row(&self, y: i32) -> &'a [u8] {
        let at = y as usize * self.stride;
        &self.px[at..at + self.w as usize * 4]
    }
    /// Pixels x0..x1 of row y.
    #[inline]
    pub fn span(&self, y: i32, x0: i32, x1: i32) -> &'a [u8] {
        &self.row(y)[x0 as usize * 4..x1 as usize * 4]
    }
    #[inline]
    pub fn at(&self, x: i32, y: i32) -> [u8; 4] {
        pixel(self.row(y), x as usize)
    }
}

/// Owned pixels (stride w*4).
#[derive(Clone, Default)]
pub struct Image {
    pub w: i32,
    pub h: i32,
    pub px: Vec<u8>,
}

impl Image {
    pub fn new(w: i32, h: i32) -> Image {
        Image { w, h, px: vec![0; w as usize * h as usize * 4] }
    }
    pub fn view(&self) -> View<'_> {
        View { px: &self.px, w: self.w, h: self.h, stride: self.w as usize * 4 }
    }
    pub fn row_mut(&mut self, y: i32) -> &mut [u8] {
        let n = self.w as usize * 4;
        &mut self.px[y as usize * n..][..n]
    }
    /// `v` copied, into the memory already held where it fits.
    pub fn copy_from(&mut self, v: View) {
        self.w = v.w;
        self.h = v.h;
        self.px.clear();
        for y in 0..v.h {
            self.px.extend_from_slice(v.row(y));
        }
    }
}

/// `r` of `v` turned on its side: the result's pixel (x, y) is v's (r.x + y, r.y + x).
pub fn transposed(v: View, r: Rect) -> Image {
    let r = r.intersect(v.rect());
    let mut out = Image::new(r.h, r.w);
    let stride = r.h as usize * 4;
    for y in 0..r.h {
        let at = y as usize * 4;
        for (x, p) in v.span(r.y + y, r.x, r.right()).chunks_exact(4).enumerate() {
            out.px[x * stride + at..][..4].copy_from_slice(p);
        }
    }
    out
}
