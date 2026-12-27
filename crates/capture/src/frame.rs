//! What is read from a picture: row hashes, to match rows between two pictures.

use crate::image::{Rect, View};

/// One hash per row of `band` (its columns only), the pixels inside `mask` (live regions) left out.
/// Rows with the same pixels hash the same; the low bit of each channel is ignored (dithering).
pub fn row_hashes(img: View, band: Rect, mask: &[Rect]) -> Vec<u64> {
    const PRIME: u64 = 1099511628211; // FNV-1a
    let band = band.intersect(img.rect());
    let mut skip: Vec<(i32, i32)> = Vec::new();
    (band.y..band.bottom())
        .map(|y| {
            // Columns of this row inside the mask.
            skip.clear();
            skip.extend(mask.iter().filter(|m| y >= m.y && y < m.bottom()).map(|m| (m.x - band.x, m.right() - band.x)));
            let mut h: u64 = 1469598103934665603;
            for (x, p) in img.span(y, band.x, band.right()).chunks_exact(4).enumerate() {
                let x = x as i32;
                if skip.iter().any(|&(a, b)| x >= a && x < b) {
                    continue;
                }
                let v = (p[0] as u64 >> 1) << 16 | (p[1] as u64 >> 1) << 8 | p[2] as u64 >> 1;
                h = (h ^ v).wrapping_mul(PRIME);
            }
            h
        })
        .collect()
}
