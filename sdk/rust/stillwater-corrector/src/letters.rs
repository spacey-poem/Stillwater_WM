//! Letters and their cases, as tools/autocorrect/utf8.h has them.

/// Whether `c` belongs in a word: letters of any script with their marks and joiners. Apostrophes are the caller's.
pub fn is_letter(c: char) -> bool {
    match c as u32 {
        0..=0x7f => c.is_ascii_alphabetic(),
        0x80..=0xbf => matches!(c, 'ª' | 'µ' | 'º'),
        0xd7 | 0xf7 | 0x37e | 0x387 | 0x589 | 0x58a | 0x5be | 0x5c0 | 0x5c3 | 0x60c | 0x61b | 0x61f | 0x660..=0x66d | 0x6d4 | 0x964 | 0x965 => false,
        0x200c | 0x200d | 0x3005..=0x3007 | 0xff21..=0xff3a | 0xff41..=0xff5a => true,
        0x2000..=0x2bff | 0x3000..=0x303f | 0xe000..=0xf8ff | 0xfe00..=0xfe6f | 0xff00..=0xff65 | 0xfff0..=0xffff | 0x1f000..=0x1ffff => false,
        _ => true,
    }
}

fn single(c: char, mut to: impl Iterator<Item = char>) -> char {
    match (to.next(), to.next()) {
        (Some(one), None) => one,
        _ => c,
    }
}
pub fn lower(c: char) -> char { if c == 'İ' { 'i' } else { single(c, c.to_lowercase()) } }
pub fn upper(c: char) -> char { single(c, c.to_uppercase()) }
pub fn is_upper(c: char) -> bool { lower(c) != c }

/// `w` with its first letter in the other case.
pub fn lower_first(w: &str) -> String { first(w, lower) }
pub fn upper_first(w: &str) -> String { first(w, upper) }
fn first(w: &str, f: fn(char) -> char) -> String {
    let mut c = w.chars();
    c.next().map(|h| std::iter::once(f(h)).chain(c).collect()).unwrap_or_default()
}

/// The plain letter under a Latin one with a mark (é: e, ł: l).
pub fn base(c: char) -> Option<u8> {
    const LATIN1: &[u8; 64] = b"aaaaaaaceeeeiiiidnooooo\0ouuuuytsaaaaaaaceeeeiiiidnooooo\0ouuuuyty";
    const EXT_A: &[u8; 128] = b"aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkklllllll\
                                lllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    let b = match c as u32 {
        u @ 0xc0..=0xff => LATIN1[u as usize - 0xc0],
        u @ 0x100..=0x17f => EXT_A[u as usize - 0x100],
        0x218 | 0x219 => b's',
        0x21a | 0x21b => b't',
        _ => 0,
    };
    (b != 0).then_some(b)
}
