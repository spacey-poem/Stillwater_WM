//! The words a language's text is made of, with how common each is: "word count" lines.
use crate::letters::{base, is_letter, is_upper, lower};

pub const MAX_LETTERS: usize = 32;
const MAX_BYTES: usize = 63;

struct Word {
    text: (u32, u8), // where it is in `text`, its bytes
    key: u32,        // where in `keys`: a byte a letter, as many as its length group says
    log_prob: f32,
    hist: [u8; 26],
}

pub struct Lexicon {
    text: String,
    keys: Vec<u8>,
    words: Vec<Word>, // by length, then key
    start: [usize; MAX_LETTERS + 2],
    letters: Vec<char>, // what each byte from 0x80 on stands for
    ascii: bool,
}

impl Lexicon {
    pub fn parse(list: &str, ascii: bool) -> Lexicon {
        let mut l = Lexicon { text: String::with_capacity(list.len()), keys: Vec::with_capacity(list.len()), words: Vec::new(), start: [0; MAX_LETTERS + 2], letters: Vec::new(), ascii };
        let mut found: Vec<(Vec<u8>, f64, (u32, u8))> = Vec::new();
        for line in list.lines().filter(|l| !l.starts_with('#')) {
            let Some((word, count)) = line.split_once(' ') else { continue };
            let count: f64 = count.trim().parse().unwrap_or(0.0);
            if count <= 0.0 || !l.holds(word) {
                continue;
            }
            let Some(key) = l.encode(word) else { continue };
            found.push((key, count, (l.text.len() as u32, word.len() as u8)));
            l.text.push_str(word);
        }
        found.sort_unstable_by(|a, b| (a.0.len(), &a.0).cmp(&(b.0.len(), &b.0)).then(b.1.total_cmp(&a.1)));
        found.dedup_by(|b, a| a.0 == b.0); // the more frequent stays
        let total: f64 = found.iter().map(|f| f.1).sum();
        for (key, count, text) in found {
            let hist = l.histogram(&key);
            l.words.push(Word { text, key: l.keys.len() as u32, log_prob: (count / total).ln() as f32, hist });
            l.keys.extend_from_slice(&key);
            l.start[key.len() + 1] = l.words.len();
        }
        for n in 1..l.start.len() {
            l.start[n] = l.start[n].max(l.start[n - 1]);
        }
        l
    }

    /// Letters and apostrophes; a capital only in front.
    fn holds(&self, w: &str) -> bool {
        let n = w.chars().count();
        (1..=MAX_LETTERS).contains(&n) && w.len() <= MAX_BYTES
            && w.char_indices().all(|(i, c)| c == '\'' || (is_letter(c) && (c.is_ascii() || !self.ascii) && (i == 0 || !is_upper(c))))
    }

    /// A byte a letter, lowercase. None for what no word here has.
    pub fn encode(&mut self, w: &str) -> Option<Vec<u8>> {
        let mut key = Vec::with_capacity(w.len());
        for c in w.chars().map(lower) {
            if c.is_ascii() {
                key.push(c as u8);
                continue;
            }
            if self.ascii || !is_letter(c) {
                return None;
            }
            let at = self.letters.iter().position(|&l| l == c).unwrap_or_else(|| {
                self.letters.push(c);
                self.letters.len() - 1
            });
            if at >= 128 {
                self.letters.truncate(128);
                return None;
            }
            key.push(0x80 + at as u8);
        }
        (!key.is_empty() && key.len() <= MAX_LETTERS).then_some(key)
    }

    pub fn decode(&self, key: &[u8]) -> String { key.iter().map(|&b| if b < 0x80 { b as char } else { self.letters[b as usize - 0x80] }).collect() }

    /// The plain letter under a key's byte, where it has one.
    pub fn base(&self, b: u8) -> u8 {
        if b < 0x80 { b } else { self.letters.get(b as usize - 0x80).and_then(|&c| base(c)).unwrap_or(b) }
    }

    pub fn histogram(&self, key: &[u8]) -> [u8; 26] {
        let mut h = [0u8; 26];
        for b in key.iter().map(|&b| self.base(b)) {
            match b {
                b'\'' => {}
                b'a'..=b'z' => h[(b - b'a') as usize] += 1,
                _ => h[b as usize % 26] += 1,
            }
        }
        h
    }

    pub fn len(&self) -> usize { self.words.len() }
    pub fn is_empty(&self) -> bool { self.words.is_empty() }
    pub fn of_length(&self, n: usize) -> std::ops::Range<usize> { if (1..=MAX_LETTERS).contains(&n) { self.start[n]..self.start[n + 1] } else { 0..0 } }
    pub fn word(&self, i: usize) -> &str { let (at, n) = self.words[i].text; &self.text[at as usize..at as usize + n as usize] }
    pub fn key(&self, i: usize, len: usize) -> &[u8] { let at = self.words[i].key as usize; &self.keys[at..at + len] }
    pub fn log_prob(&self, i: usize) -> f32 { self.words[i].log_prob }
    pub fn hist(&self, i: usize) -> &[u8; 26] { &self.words[i].hist }

    pub fn find(&mut self, w: &str) -> Option<usize> {
        let key = self.encode(w)?;
        self.find_key(&key)
    }

    /// Every letter its words have, as keys' bytes.
    pub fn alphabet(&self) -> Vec<u8> { (b'a'..=b'z').chain((0..self.letters.len().min(128)).map(|i| 0x80 + i as u8)).collect() }

    pub fn find_key(&self, key: &[u8]) -> Option<usize> {
        let r = self.of_length(key.len());
        let (from, mut lo, mut hi) = (r.start, 0, r.len());
        while lo < hi {
            let mid = (lo + hi) / 2;
            match self.key(from + mid, key.len()).cmp(key) {
                std::cmp::Ordering::Less => lo = mid + 1,
                std::cmp::Ordering::Greater => hi = mid,
                std::cmp::Ordering::Equal => return Some(from + mid),
            }
        }
        None
    }
}
