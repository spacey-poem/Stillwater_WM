//! How good a pack is: what it does to clean sentences, to the same with a slip of the finger in one word, and to pairs of
//! a known misspelling and what it should be ("typo right" lines), decided as the system decides (corrector.c).
//!   eval DIR SENTENCES PAIRS [SHOW]     DIR: a pack's assets; SENTENCES: one a line; PAIRS: may be /dev/null
//! Without words.dic in DIR: as a pack is before its dictionary was downloaded. With NO_FIXES=1 without the pack's fixes, for PAIRS they were made of.
use std::collections::HashMap;
use stillwater_corrector::{Engine, Files, NoOthers, Verdict};

struct Rand(u64);
impl Rand {
    fn below(&mut self, n: usize) -> usize {
        self.0 = self.0.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        ((self.0 >> 33) as usize) % n
    }
}

fn decided(e: &mut Engine, w: &str, start: bool) -> Option<String> {
    let capital = w.starts_with(char::is_uppercase);
    match e.check(w, start, &NoOthers) {
        Verdict::Unknown(s) if !s.is_empty() && s[0].confidence >= if capital { 0.99752 } else { 0.95257 } => Some(s[0].text.clone()),
        _ => None,
    }
}

/// A slip of the finger: a letter lost, doubled, swapped with the next, hit beside, or its accent left out.
fn slip(w: &str, rows: &[Vec<char>], r: &mut Rand) -> String {
    let mut c: Vec<char> = w.chars().collect();
    let i = 1 + r.below(c.len() - 1);
    match r.below(4) {
        0 => drop(c.remove(i)),
        1 => c.insert(i, c[i]),
        2 if i + 1 < c.len() => c.swap(i, i + 1),
        _ => {
            if let Some((row, x)) = rows.iter().find_map(|row| Some((row, row.iter().position(|&k| k == c[i])?))) {
                c[i] = row[if x == 0 || (x + 1 < row.len() && r.below(2) == 0) { x + 1 } else { x - 1 }];
            }
        }
    }
    c.into_iter().collect()
}

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let read = |p: &str| std::fs::read_to_string(p).unwrap_or_default();
    let file = |n: &str| read(&format!("{}/{n}", a[0]));
    let show: usize = a.get(3).and_then(|n| n.parse().ok()).unwrap_or(0);
    let (freq, keyboard, rules, aff, dic) = (file("words.freq"), file("keyboard.json"), file("rules.json"), file("words.aff"), file("words.dic"));
    let fixes = if std::env::var_os("NO_FIXES").is_some() { String::new() } else { file("fixes.txt") };
    let pair = [(aff.as_str(), dic.as_str())];
    let mut e = Engine::new(&Files { freq: &freq, fixes: &fixes, keyboard: &keyboard, rules: &rules, dictionaries: if dic.is_empty() { &[] } else { &pair } }).unwrap();
    let rows: Vec<Vec<char>> = serde_json::from_str::<serde_json::Value>(&keyboard).unwrap()["rows"].as_array().unwrap().iter().map(|r| r.as_str().unwrap().chars().collect()).collect();

    let (mut words, mut changed) = (0, HashMap::<(String, String), usize>::new());
    let (mut slips, mut fixed, mut wrong, mut valid) = (0, 0, HashMap::<(String, String, String), usize>::new(), 0);
    let (mut worst, mut all, mut asked) = (0.0f64, 0.0, 0);
    let mut r = Rand(7);
    for line in read(&a[1]).lines() {
        let mut start = true;
        let known: Vec<(String, bool)> = line
            .split_whitespace()
            .filter_map(|t| {
                let was = std::mem::replace(&mut start, t.ends_with(['.', '!', '?', ':']));
                let w = t.trim_matches(|c: char| !c.is_alphabetic()).replace('’', "'");
                (w.len() > 1 && w.chars().all(|c| c.is_alphabetic() || c == '\'') && !w.chars().skip(1).any(char::is_uppercase)).then_some((w, was))
            })
            .collect();
        for (w, start) in &known {
            words += 1;
            if let Some(to) = decided(&mut e, w, *start) {
                *changed.entry((w.clone(), to)).or_default() += 1;
            }
        }
        let long: Vec<_> = known.iter().filter(|(w, _)| w.chars().count() >= 4 && e.check(w, true, &NoOthers) == Verdict::Correct).cloned().collect();
        if long.is_empty() {
            continue;
        }
        let (w, start) = &long[r.below(long.len())];
        let typo = slip(w, &rows, &mut r);
        slips += 1;
        let t = std::time::Instant::now();
        let got = decided(&mut e, &typo, *start);
        let ms = t.elapsed().as_secs_f64() * 1e3;
        (worst, all, asked) = (worst.max(ms), all + ms, asked + 1);
        match got {
            Some(to) if to == *w => fixed += 1,
            Some(to) => *wrong.entry((typo, to, w.clone())).or_default() += 1,
            None if e.check(&typo, *start, &NoOthers) == Verdict::Correct => valid += 1,
            None => {}
        }
    }
    let sum = |m: &HashMap<(String, String), usize>| m.values().sum::<usize>();
    let bad: usize = wrong.values().sum();
    println!("clean: {} of {words} words changed, {:.1} in 10,000", sum(&changed), sum(&changed) as f64 * 1e4 / words as f64);
    let pc = |n: usize| n as f64 * 100.0 / slips.max(1) as f64;
    println!("slips: {slips}: {:.1}% put right, {:.1}% made wrong, {:.1}% are other words, the rest left", pc(fixed), pc(bad), pc(valid));
    println!("time: {:.2} ms each, {worst:.1} at most", all / asked.max(1) as f64);
    let mut top: Vec<_> = changed.into_iter().collect();
    top.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
    top.iter().take(show).for_each(|((w, to), n)| print!("{w}>{to}*{n}  "));
    println!("\n");
    let mut top: Vec<_> = wrong.into_iter().collect();
    top.sort();
    top.iter().step_by((top.len() / show.max(1)).max(1)).take(show).for_each(|((t, to, w), _)| print!("{t}>{to} ({w})  "));
    println!("\n");
    let (mut n, mut good, mut bad, mut left) = (0, 0, Vec::new(), Vec::new());
    for (typo, right) in read(&a[2]).lines().filter_map(|l| l.split_once(' ')) {
        n += 1;
        match decided(&mut e, typo, true) {
            Some(to) if to == right => good += 1,
            Some(to) => bad.push(format!("{typo}>{to} ({right})")),
            None => left.push(format!("{typo} ({right})")),
        }
    }
    if n > 0 {
        println!("pairs: {n}: {:.1}% put right, {:.1}% made wrong", good as f64 * 100.0 / n as f64, bad.len() as f64 * 100.0 / n as f64);
        bad.iter().take(show).for_each(|b| print!("{b}  "));
        print!("\nleft: ");
        left.iter().step_by((left.len() / show.max(1)).max(1)).take(show).for_each(|b| print!("{b}  "));
        println!();
    }
}
