//! A pack's files out of what others have collected:
//!   make_data words COUNTS AFF DIC EXTRA MIN_COUNT >words.freq
//! a corpus' "word count" lines, those the language's dictionary accepts, written as it writes them (a corpus in lowercase
//! has "haus", the list "Haus"). EXTRA: lines that count whatever the dictionary says. The commonest left out: stderr.
//!   make_data fixes PAIRS AFF DIC EXTRA >fixes.txt
//! "typo right" lines, EXTRA's over PAIRS', but for typos the dictionary accepts (a fix is made unasked) and for what isn't
//! made of words it accepts. EXTRA's left out: stderr.
use std::collections::HashMap;
use stillwater_corrector::{lower_first, upper_first};

fn main() {
    let mut a: Vec<String> = std::env::args().skip(1).collect();
    let what = a.remove(0);
    let read = |p: &str| std::fs::read_to_string(p).unwrap_or_else(|e| panic!("{p}: {e}"));
    let dict = spellbook::Dictionary::new(&read(&a[1]), &read(&a[2])).unwrap();
    if what == "fixes" {
        let mut fixes = std::collections::BTreeMap::new();
        for (file, extra) in [(&a[0], false), (&a[3], true)] {
            for (typo, right) in read(file).lines().filter(|l| !l.starts_with('#')).filter_map(|l| l.split_once(' ')) {
                let typo = lower_first(typo);
                // (What starts a sentence is a lowercase word's with a capital.)
                let right = if right.split(' ').all(|w| dict.check(&lower_first(w))) { lower_first(right) } else { right.to_owned() };
                if !dict.check(&typo) && (extra || !dict.check(&upper_first(&typo))) && right.split(' ').all(|w| dict.check(w)) && typo != right {
                    fixes.insert(typo, right);
                } else if extra {
                    eprintln!("left out: {typo} {right}");
                }
            }
        }
        println!("# Made by packages/lang-data.sh: not to be edited by hand (see fixes-extra.txt).");
        return fixes.iter().for_each(|(t, r)| println!("{t} {r}"));
    }
    let min: u64 = a[4].parse().unwrap();
    let pairs = |text: String| -> Vec<(String, u64)> {
        text.lines().filter(|l| !l.starts_with('#')).filter_map(|l| l.split_once(' ')).filter_map(|(w, n)| Some((w.to_owned(), n.trim().parse().ok()?))).collect()
    };
    let (mut kept, mut left) = (HashMap::<String, u64>::new(), Vec::new());
    for (w, n) in pairs(read(&a[0])).into_iter().filter(|p| p.1 >= min) {
        if w.chars().any(|c| !(c.is_alphabetic() || c == '\'')) || !w.starts_with(char::is_alphabetic) || w.ends_with('\'') || w.chars().count() > 24 {
            continue;
        }
        match [w.clone(), upper_first(&w)].into_iter().find(|w| dict.check(w)) {
            Some(w) => *kept.entry(w).or_default() += n,
            None => left.push((w, n)),
        }
    }
    for (w, n) in pairs(read(&a[3])) {
        kept.insert(w, n);
    }
    left.sort_by(|a, b| b.1.cmp(&a.1));
    eprintln!("{} words; left out: {}", kept.len(), left.iter().take(250).map(|(w, _)| w.as_str()).collect::<Vec<_>>().join(" "));
    let mut kept: Vec<_> = kept.into_iter().collect();
    kept.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
    println!("# Made by packages/lang-data.sh: not to be edited by hand.");
    kept.iter().for_each(|(w, n)| println!("{w} {n}"));
}
