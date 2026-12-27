//! Spell check and autocorrect for a language pack: what a `corrector.wasm` answers with (`sdk/wit/corrector.wit`).
//!
//! It takes the files a pack for the system's own engine has (word counts, known fixes, keyboard, rules) and hunspell
//! dictionaries, and gives the answers that engine gives (tools/autocorrect/corrector.c, which it is a port of; the
//! `dump` example is compared with it). A pack adds what its language needs around `check`.
//!
//! Every word within a couple of letters of the typed one is scored as its log probability less what it takes to mistype
//! it so: a neighbouring key, a doubled letter, two letters swapped or a vowel mixed up are cheap, anything else is not.
//! Two words run together compete too. How far the best is ahead of the second is its confidence.
//!
//! No I/O, no WIT: it builds for the host as well, to be tested there.

mod letters;
mod lexicon;
mod rules;

pub use letters::{lower_first, upper_first};
use letters::{is_letter, is_upper};
use lexicon::Lexicon;
use rules::{Keyboard, Rules};
use std::collections::HashMap;

const MAX_WORD: usize = 24; // longer ones are a paste or an address, not a typo
const MAX_RUN_ON: usize = 40; // but two words run together may be longer; bytes
const MAX_TEXT: usize = 63;
const MAX_LEN_DIFF: usize = 3;
pub const MAX_SUGGESTIONS: usize = 4;

// Tuned with tools/autocorrect/eval.
const CHANNEL_WEIGHT: f32 = 7.25; // nats per unit of cost
const FIRST_LETTER: f32 = 0.6;
const FIRST_LETTER_SLIP: f32 = 0.05;
const MIN_LETTER_EDIT: f32 = 0.5;
const ACCENT: f32 = 0.3;
const TRANSPOSE: f32 = 0.6;
const MISSED_SPACE: f32 = 0.6;
const SPACE_SLIP: f32 = 0.8;
const SPLIT_MIN_LOG_PROB: f32 = -16.0;
const MIN_LENGTH: usize = 3;
// Not in the system's engine: see rules.rs.
const DIGRAPH: f32 = 0.05;
const MISSED_APOSTROPHE: f32 = 0.3;
const ELISION: f32 = -2.0; // nats: an elided word against the word alone
const UNLISTED: f32 = -17.0; // the log probability of a word only the dictionary has
/// How likely a Capitalized word is a name nobody listed (the rules' "names"); a nat less for each letter past six.
const NAME: f32 = -23.0;
const CASE: f32 = 0.3; // a noun in lowercase, where they are written with a capital
const LOST_ELISION: f32 = 4.0; // nats: an apostrophe is rarely typed where there is none

/// A pack's files, as text; "" for one it hasn't got.
#[derive(Default)]
pub struct Files<'a> {
    pub freq: &'a str,
    pub fixes: &'a str,
    pub keyboard: &'a str,
    pub rules: &'a str,
    /// hunspell's .aff and .dic. A word any of them has is right.
    pub dictionaries: &'a [(&'a str, &'a str)],
}

#[derive(Clone, Debug, PartialEq)]
pub struct Suggestion {
    pub text: String,
    pub confidence: f64,
}

#[derive(Clone, Debug, PartialEq)]
pub enum Verdict {
    /// A word, or nothing to be said about it.
    Correct,
    Unknown(Vec<Suggestion>),
}

pub struct Near {
    pub word: String,
    pub log_prob: f32,
    pub cost: f32,
}

/// Words that aren't the pack's: the person's own and the word lists they installed, which the system keeps
/// (`lexicon` in corrector.wit).
pub trait Others {
    fn contains(&self, word: &str) -> bool;
    fn log_probability(&self, word: &str) -> Option<f32>;
    fn nearest(&self, word: &str, max: u32) -> Vec<Near>;
}
pub struct NoOthers;
impl Others for NoOthers {
    fn contains(&self, _: &str) -> bool { false }
    fn log_probability(&self, _: &str) -> Option<f32> { None }
    fn nearest(&self, _: &str, _: u32) -> Vec<Near> { Vec::new() }
}

struct Candidate {
    text: String,
    score: f32,
}

pub struct Engine {
    lexicon: Lexicon,
    fixes: HashMap<String, String>,
    keyboard: Keyboard,
    rules: Rules,
    dictionaries: Vec<spellbook::Dictionary>,
}

/// How sure `score` is against `other`, in nats: near 1 far ahead of it, 1/2 level with it.
fn over(score: f32, other: f32) -> f64 { 1.0 / (1.0 + f64::from(other - score).exp()) }

fn is_vowel(b: u8) -> bool { matches!(b, b'a' | b'e' | b'i' | b'o' | b'u') }

fn add(list: &mut Vec<Candidate>, max: usize, text: String, score: f32) {
    if let Some(same) = list.iter().position(|c| c.text == text) {
        if list[same].score >= score {
            return;
        }
        list.remove(same);
    }
    let at = list.iter().position(|c| c.score < score).unwrap_or(list.len());
    list.insert(at, Candidate { text, score });
    list.truncate(max);
}

impl Engine {
    pub fn new(f: &Files) -> Result<Engine, String> {
        let rules = Rules::parse(f.rules)?;
        let lexicon = Lexicon::parse(f.freq, rules.ascii);
        let mut fixes = HashMap::new();
        for line in f.fixes.lines().filter(|l| !l.starts_with('#')) {
            if let Some((typo, right)) = line.split_once(' ').filter(|(t, r)| !t.is_empty() && !r.is_empty()) {
                fixes.insert(typo.to_owned(), right.to_owned());
            }
        }
        let mut dictionaries = Vec::new();
        for (aff, dic) in f.dictionaries {
            dictionaries.push(spellbook::Dictionary::new(aff, dic).map_err(|e| format!("dictionary: {e}"))?);
        }
        if lexicon.is_empty() && dictionaries.is_empty() {
            return Err("no words".into());
        }
        Ok(Engine { lexicon, fixes, keyboard: Keyboard::parse(f.keyboard)?, rules, dictionaries })
    }

    pub fn words(&self) -> usize { self.lexicon.len() }

    /// Whether the pack has it as a word, as it is written.
    pub fn is_word(&mut self, w: &str) -> bool {
        if self.dictionaries.iter().any(|d| d.check(w)) {
            return true;
        }
        if w.len() > MAX_TEXT {
            return false;
        }
        // The word list has some hunspell lacks ("lol"): as written, or lowercase at the start of a sentence; not a
        // name typed in lowercase.
        if let Some(i) = self.lexicon.find(w) {
            let have = self.lexicon.word(i);
            return have == w || have == lower_first(w);
        }
        if w.rsplit_once('\'').is_some_and(|(head, end)| self.rules.enclitics.iter().any(|e| e == end) && self.is_word(head)) {
            return true;
        }
        if self.listed_compound(w) {
            return true;
        }
        // Where words elide ("l'homme") the list holds the parts.
        self.rules.elisions && self.dictionaries.is_empty()
            && w.rsplit_once('\'').is_some_and(|(head, tail)| !head.is_empty() && !tail.is_empty() && self.is_word(tail))
    }

    // ── what it takes to mistype it ──

    fn substitute(&self, want: u8, got: u8) -> f32 {
        if want == got {
            return 0.0;
        }
        let (want, got) = (self.lexicon.base(want), self.lexicon.base(got));
        if want == got {
            ACCENT
        } else if self.keyboard.neighbours(want, got) {
            0.6
        } else if is_vowel(want) && is_vowel(got) {
            0.7
        } else if self.keyboard.sound_alike(want, got) {
            0.8
        } else {
            1.0
        }
    }

    /// typed[k] isn't in the word meant.
    fn insertion(&self, typed: &[u8], k: usize) -> f32 {
        let c = typed[k];
        let beside = [k.checked_sub(1).map(|p| typed[p]), typed.get(k + 1).copied()];
        if c == b'\'' || beside.contains(&Some(c)) {
            0.5 // "untill"
        } else if beside.iter().flatten().any(|&b| self.keyboard.neighbours(b, c)) {
            0.7 // brushed the next key: "thje"
        } else {
            1.0
        }
    }

    /// want[k] was left out.
    fn deletion(&self, want: &[u8], k: usize) -> f32 {
        let c = want[k];
        if c == b'\'' {
            0.3
        } else if (k > 0 && want[k - 1] == c) || want.get(k + 1) == Some(&c) {
            0.5
        } else if is_vowel(self.lexicon.base(c)) {
            0.8
        } else {
            1.0
        }
    }

    /// Weighted optimal string alignment of `want` to `typed`; more than `cap` once every way is.
    fn cost(&self, typed: &[u8], insertions: &[f32], want: &[u8], cap: f32) -> f32 {
        const W: usize = MAX_WORD + MAX_LEN_DIFF + 1;
        let (n, m) = (typed.len(), want.len());
        let mut deletions = [0.0f32; W];
        for j in 1..=m {
            deletions[j] = self.deletion(want, j - 1) + if j == 1 { FIRST_LETTER } else { 0.0 };
        }
        let (mut before, mut last, mut row) = ([0.0f32; W], [0.0f32; W], [0.0f32; W]);
        for j in 1..=m {
            last[j] = last[j - 1] + deletions[j];
        }
        for i in 1..=n {
            let first = if i == 1 { FIRST_LETTER } else { 0.0 };
            row[0] = last[0] + insertions[i - 1] + first;
            let mut least = row[0];
            for j in 1..=m {
                let sub = self.substitute(want[j - 1], typed[i - 1]);
                let edge = if sub == 0.0 || sub == ACCENT {
                    0.0
                } else if i == 1 && j == 1 && self.keyboard.neighbours(want[0], typed[0]) {
                    FIRST_LETTER_SLIP // a slip, not a wrong first letter
                } else if i == 1 || j == 1 {
                    FIRST_LETTER
                } else {
                    0.0
                };
                let mut best = (last[j - 1] + sub + edge).min(last[j] + insertions[i - 1] + first).min(row[j - 1] + deletions[j]);
                if i > 1 && j > 1 && typed[i - 1] == want[j - 2] && typed[i - 2] == want[j - 1] && typed[i - 1] != typed[i - 2] {
                    best = best.min(before[j - 2] + TRANSPOSE + if i == 2 { FIRST_LETTER } else { 0.0 });
                }
                row[j] = best;
                least = least.min(best);
            }
            if least > cap {
                return cap + 1.0;
            }
            (before, last, row) = (last, row, before);
        }
        last[m]
    }

    // ── the words it may have been ──

    fn rank(&mut self, typed: &str, others: &dyn Others, max: usize) -> Vec<Candidate> {
        let mut out = Vec::new();
        let Some(word) = self.lexicon.encode(typed).filter(|k| (MIN_LENGTH..=MAX_WORD).contains(&k.len())) else { return out };
        let n = word.len();
        if !word.iter().all(|&b| b >= 0x80 || b == b'\'' || b.is_ascii_lowercase()) {
            return out;
        }
        let hist = self.lexicon.histogram(&word);
        let insertions: Vec<f32> = (0..n).map(|k| self.insertion(&word, k)).collect();
        let cap = match n {
            0..=3 => self.rules.reach[0],
            4..=5 => self.rules.reach[1],
            _ => self.rules.reach[2],
        };
        let mut best: Vec<(f32, usize)> = Vec::with_capacity(max + 1);
        for len in n.saturating_sub(MAX_LEN_DIFF).max(1)..=n + MAX_LEN_DIFF {
            if len.abs_diff(n) as f32 * MIN_LETTER_EDIT > cap {
                continue;
            }
            for i in self.lexicon.of_length(len) {
                // Letters only one of them has each take an edit.
                let (mut extra, mut missing) = (0i32, 0i32);
                for (a, b) in hist.iter().zip(self.lexicon.hist(i)) {
                    let d = i32::from(*a) - i32::from(*b);
                    extra += d.max(0);
                    missing += (-d).max(0);
                }
                if extra.max(missing) as f32 * MIN_LETTER_EDIT > cap {
                    continue;
                }
                let cost = self.cost(&word, &insertions, self.lexicon.key(i, len), cap);
                let score = self.lexicon.log_prob(i) - CHANNEL_WEIGHT * cost;
                if cost > cap || (best.len() == max && score <= best[max - 1].0) {
                    continue;
                }
                let at = best.iter().position(|b| b.0 < score).unwrap_or(best.len());
                best.insert(at, (score, i));
                best.truncate(max);
            }
        }
        for (score, i) in best {
            out.push(Candidate { text: self.lexicon.word(i).to_owned(), score });
        }
        for n in others.nearest(typed, max as u32) {
            add(&mut out, max, n.word, n.log_prob - CHANNEL_WEIGHT * n.cost);
        }
        out
    }

    /// One half of two words run together: how common it is and how it is written; none if it can't stand by itself.
    fn half(&mut self, half: &str, first: bool, name: bool, others: &dyn Others) -> Option<(f32, String)> {
        if half.is_empty() || half.starts_with('\'') || half.ends_with('\'') {
            return None;
        }
        let letters = half.chars().count();
        let split = self.rules.split.as_ref()?;
        // A word list has many short "words" ("re", "ll": "you're" cut up), and a rare short half is a bad sign anyway;
        // a word nobody knows with a prefix or a suffix is likelier a compound ("intranodal").
        if (letters <= 2 && !split.short.contains(half)) || if first { split.prefixes.contains(half) } else { split.suffixes.contains(half) } {
            return None;
        }
        let (log_prob, written) = match self.lexicon.find(half) {
            Some(i) => (self.lexicon.log_prob(i), self.lexicon.word(i).to_owned()),
            None => (others.log_probability(half).filter(|_| others.contains(half))?, half.to_owned()),
        };
        if letters > 2 && log_prob < SPLIT_MIN_LOG_PROB {
            return None;
        }
        if letters == 1 {
            if let Some(fix) = self.fixes.get(half) {
                return Some((log_prob, fix.clone())); // "i"
            }
        }
        // A name in lowercase inside a run-on is likelier part of a compound ("downstaging" is not "Dow staging").
        (name || written == half).then_some((log_prob, written))
    }

    /// Every reading of `w` as two words: cut between two letters, or with a key over the space bar hit instead of it.
    fn splits(&mut self, w: &str, capital: bool, others: &dyn Others, list: &mut Vec<Candidate>) {
        if self.rules.split.is_none() || !w.chars().all(|c| c == '\'' || (is_letter(c) && (c.is_ascii() || !self.rules.ascii))) {
            return;
        }
        let letters = w.chars().count();
        for (before, (k, c)) in w.char_indices().enumerate().skip(1) {
            let (head, tail) = w.split_at(k);
            let Some((lp_a, a)) = self.half(head, true, capital, others) else { continue };
            for slip in [false, true] {
                let rest = if slip { &tail[c.len_utf8()..] } else { tail };
                if slip {
                    // Two letters or more on each side, and the slipped one mustn't finish a prefix ("nonradiation").
                    if before < 2 || before + 3 > letters || !c.is_ascii() || !self.keyboard.above_space.contains(&(c as u8)) {
                        continue;
                    }
                    if self.rules.split.as_ref().is_some_and(|s| s.prefixes.contains(&w[..k + 1])) {
                        continue;
                    }
                }
                let Some((lp_b, b)) = self.half(rest, false, false, others) else { continue };
                // Words that also make closed compounds ("overfitting"): only before a function word ("overthe").
                if self.rules.split.as_ref().is_some_and(|s| s.heads.contains(head) && !s.function.contains(rest)) {
                    continue;
                }
                let both = format!("{a} {b}");
                if both.len() <= MAX_TEXT {
                    add(list, MAX_SUGGESTIONS, both, lp_a + lp_b - CHANNEL_WEIGHT * if slip { SPACE_SLIP } else { MISSED_SPACE });
                }
            }
        }
    }

    // ── what some languages have ──

    /// Slips after an elided word, and one written on without its apostrophe.
    fn elisions(&mut self, w: &str, others: &dyn Others, list: &mut Vec<Candidate>) {
        for i in 0..self.rules.elided.len() {
            let head = self.rules.elided[i].clone();
            let Some(rest) = w.strip_prefix(&head) else { continue };
            let (tail, lost) = match rest.strip_prefix('\'') {
                Some(tail) => (tail, 0.0),
                None => (rest, MISSED_APOSTROPHE),
            };
            if lost == 0.0 {
                for c in std::mem::take(list) {
                    let whole = c.text.contains('\'');
                    add(list, MAX_SUGGESTIONS, c.text, c.score - if whole { 0.0 } else { LOST_ELISION });
                }
            }
            let mut tails = self.rank(tail, others, MAX_SUGGESTIONS);
            if lost > 0.0 {
                if let Some(k) = self.lexicon.find(tail) {
                    add(&mut tails, MAX_SUGGESTIONS, self.lexicon.word(k).to_owned(), self.lexicon.log_prob(k));
                }
            }
            for t in tails {
                let whole = format!("{head}'{}", t.text);
                // (The dictionary knows what elides: not "l'haricot".)
                if self.is_word(&whole) {
                    add(list, MAX_SUGGESTIONS, whole, t.score + ELISION - CHANNEL_WEIGHT * lost);
                }
            }
        }
    }

    /// The word itself, only with a capital it was typed without, isn't quite for nothing: it may be another one's slip.
    fn capitals(&mut self, w: &str, capital: bool, list: &mut Vec<Candidate>) {
        if self.rules.capitalized_any && !capital {
            if let Some(i) = list.iter().position(|c| c.text != w && lower_first(&c.text) == w) {
                let c = list.remove(i);
                add(list, MAX_SUGGESTIONS, c.text, c.score - CHANNEL_WEIGHT * CASE);
            }
        }
    }

    /// `w` as the pack writes it, and how common it is; None if it is no word of it.
    fn written(&mut self, w: &str) -> Option<(String, f32)> {
        if let Some(i) = self.lexicon.find(w) {
            return Some((self.lexicon.word(i).to_owned(), self.lexicon.log_prob(i)));
        }
        [w.to_owned(), upper_first(w)].into_iter().find(|w| self.dictionaries.iter().any(|d| d.check(w))).map(|w| (w, UNLISTED))
    }

    /// "strasse", "fuer": each place where letters may stand for another one, taken so or not.
    fn digraphs(&mut self, w: &str, list: &mut Vec<Candidate>) {
        let places: Vec<(usize, usize, &str)> = (0..w.len())
            .filter(|&at| w.is_char_boundary(at))
            .filter_map(|at| self.rules.digraphs.iter().find(|(two, _)| w[at..].starts_with(two.as_str())).map(|(two, one)| (at, two.len(), one.as_str())))
            .take(4)
            .collect();
        let mut ways = Vec::new();
        for way in 1u32..1 << places.len() {
            let (mut out, mut from) = (String::new(), 0);
            for (_, &(at, len, one)) in places.iter().enumerate().filter(|(i, p)| way >> i & 1 == 1 && p.1 > 0) {
                if at < from {
                    continue; // over the one before
                }
                out += &w[from..at];
                out += one;
                from = at + len;
            }
            ways.push((out + &w[from..], way.count_ones() as f32));
        }
        for (way, letters) in ways {
            if let Some((text, log_prob)) = self.written(&way) {
                add(list, MAX_SUGGESTIONS, text, log_prob - CHANNEL_WEIGHT * DIGRAPH * letters);
            }
        }
    }

    /// How common a compound's part is, with or without the letters that join it to the next ("Arbeit-s-platz").
    fn part(&self, key: &[u8], first: bool) -> Option<f32> {
        let known = |k: &[u8]| (k.len() >= 3).then(|| self.lexicon.find_key(k)).flatten().map(|i| self.lexicon.log_prob(i)).filter(|&p| p >= SPLIT_MIN_LOG_PROB);
        known(key).or_else(|| ["s", "n", "es", "en"].iter().filter(|_| first).find_map(|j| known(key.strip_suffix(j.as_bytes())?)))
    }

    /// Without a dictionary to judge them: a compound of up to four listed parts, the last of which says how the whole is
    /// written ("Gartenzaun" as "Zaun"). Parts of four letters or more, and none that stands alone anywhere: "derHund" is
    /// two words run together.
    fn listed_compound(&mut self, w: &str) -> bool {
        if !self.rules.compounds || !self.dictionaries.is_empty() || w.contains('\'') {
            return false;
        }
        let Some(key) = self.lexicon.encode(w) else { return false };
        let capital = w.starts_with(is_upper);
        self.listed_parts(&key, capital, 3)
    }

    fn listed_parts(&self, key: &[u8], capital: bool, more: usize) -> bool {
        const PART: usize = 4;
        (PART..=key.len().saturating_sub(PART)).any(|cut| {
            let (head, tail) = key.split_at(cut);
            if self.part(head, true).is_none() || self.rules.split.as_ref().is_some_and(|s| s.function.contains(&self.lexicon.decode(head))) {
                return false;
            }
            let last = self.lexicon.find_key(tail).filter(|&i| self.lexicon.log_prob(i) >= SPLIT_MIN_LOG_PROB);
            last.is_some_and(|i| self.lexicon.word(i).starts_with(is_upper) == capital) || (more > 1 && self.listed_parts(tail, capital, more - 1))
        })
    }

    /// Compounds one part of which has a slip in it: the parts are listed words, the whole one is the dictionary's to judge.
    fn compounds(&mut self, w: &str, list: &mut Vec<Candidate>) {
        let Some(key) = self.lexicon.encode(w).filter(|k| self.rules.compounds && !self.dictionaries.is_empty() && (7..=lexicon::MAX_LETTERS).contains(&k.len())) else { return };
        let letters = self.lexicon.alphabet();
        let mut found: Vec<(f32, Vec<u8>)> = Vec::new();
        for cut in 3..=key.len() - 3 {
            let (a, b) = key.split_at(cut);
            for first in [false, true] {
                // The slip is in this part, the other is right.
                let (slip, right) = if first { (a, b) } else { (b, a) };
                if slip.len() > MAX_WORD {
                    continue;
                }
                let Some(other) = self.part(right, !first) else { continue };
                let insertions: Vec<f32> = (0..slip.len()).map(|k| self.insertion(slip, k)).collect();
                let mut one = |e: &Engine, want: &[u8]| {
                    let Some(p) = e.part(want, first) else { return };
                    // (An inner part's first letter is no word's.)
                    let cost = e.cost(slip, &insertions, want, 1.3 + FIRST_LETTER);
                    let score = other + p - CHANNEL_WEIGHT * cost;
                    let whole = if first { [want, right].concat() } else { [right, want].concat() };
                    match found.iter_mut().find(|f| f.1 == whole) {
                        Some(f) => f.0 = f.0.max(score),
                        None => found.push((score, whole)),
                    }
                };
                let mut want = slip.to_vec();
                for i in 0..slip.len() {
                    if i + 1 < slip.len() && slip[i] != slip[i + 1] {
                        want.swap(i, i + 1);
                        one(self, &want);
                        want.swap(i, i + 1);
                    }
                    let had = want[i];
                    for &c in letters.iter().filter(|&&c| c != had) {
                        want[i] = c;
                        one(self, &want);
                    }
                    want[i] = had;
                    let cut = want.remove(i);
                    one(self, &want);
                    want.insert(i, cut);
                }
                for i in 0..=slip.len() {
                    want.insert(i, 0);
                    for &c in &letters {
                        want[i] = c;
                        one(self, &want);
                    }
                    want.remove(i);
                }
            }
        }
        found.sort_by(|a, b| b.0.total_cmp(&a.0));
        for (score, whole) in found.into_iter().take(12) {
            let whole = self.lexicon.decode(&whole);
            if let Some(text) = [whole.clone(), upper_first(&whole)].into_iter().find(|w| self.dictionaries.iter().any(|d| d.check(w))) {
                add(list, MAX_SUGGESTIONS, text, score);
            }
        }
    }

    /// `word` as it was typed, with straight apostrophes.
    pub fn check(&mut self, word: &str, sentence_start: bool, others: &dyn Others) -> Verdict {
        let mut chars = word.chars();
        let Some(head) = chars.next() else { return Verdict::Correct };
        let capital = is_upper(head);
        // What nothing is guessed for is only right or not.
        let plain = |e: &mut Engine| if e.is_word(word) || others.contains(word) { Verdict::Correct } else { Verdict::Unknown(Vec::new()) };
        if word.len() > MAX_RUN_ON || chars.clone().any(is_upper) {
            return plain(self);
        }
        let shout = capital && head.is_ascii() && word.len() > 1 && !chars.any(is_letter);
        let cased = |w: &str| if shout { w.to_uppercase() } else if capital { upper_first(w) } else { w.to_owned() };

        // Known fixes first: unambiguous, whatever else it may be ("i" is a word to hunspell).
        let lower = lower_first(word);
        if let Some(fix) = self.fixes.get(&lower) {
            let text = cased(fix);
            return if text == word { plain(self) } else { Verdict::Unknown(vec![Suggestion { text, confidence: 1.0 }]) };
        }
        if word.len() < 2 || (capital && !self.rules.capitalized_any && !sentence_start) || self.is_word(word) || others.contains(word) {
            return plain(self);
        }
        let mut found = self.rank(&lower, others, MAX_SUGGESTIONS);
        self.splits(&lower, capital, others, &mut found);
        self.elisions(&lower, others, &mut found);
        self.capitals(&lower, capital, &mut found);
        self.digraphs(&lower, &mut found);
        self.compounds(&lower, &mut found);
        let name = if capital && self.rules.names { NAME - lower.chars().count().saturating_sub(6) as f32 } else { f32::NEG_INFINITY };
        let score: Vec<f32> = found.iter().map(|c| c.score).collect();
        Verdict::Unknown(
            found.iter().enumerate()
                .map(|(i, c)| Suggestion {
                    text: cased(&c.text),
                    confidence: if i > 0 { over(score[i], score[0]) } else { over(score[0], score.get(1).copied().unwrap_or(f32::NEG_INFINITY).max(name)) },
                })
                .collect(),
        )
    }
}
