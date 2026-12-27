//! Every answer for a list of words, to compare with the system's own engine (tools/autocorrect/eval/engine-dump.c):
//!   dump DIR AFF DIC WORDS     DIR: words.freq, fixes.txt, keyboard.json, rules.json
use stillwater_corrector::{upper_first, Engine, Files, NoOthers, Verdict};

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let read = |p: &str| std::fs::read_to_string(p).unwrap_or_else(|e| panic!("{p}: {e}"));
    let file = |n: &str| read(&format!("{}/{n}", a[0]));
    let (freq, fixes, keyboard, rules) = (file("words.freq"), file("fixes.txt"), file("keyboard.json"), file("rules.json"));
    let own = if a[1].is_empty() { vec![] } else { vec![(read(&a[1]), read(&a[2]))] };
    let dictionaries: Vec<(&str, &str)> = own.iter().map(|(x, y)| (x.as_str(), y.as_str())).collect();
    let t = std::time::Instant::now();
    let mut e = Engine::new(&Files { freq: &freq, fixes: &fixes, keyboard: &keyboard, rules: &rules, dictionaries: &dictionaries }).unwrap();
    eprintln!("{} words, loaded in {:?}", e.words(), t.elapsed());
    let t = std::time::Instant::now();
    for w in read(&a[3]).lines().filter(|w| !w.is_empty()) {
        for (word, start) in [(w.to_owned(), false), (upper_first(w), false), (upper_first(w), true)] {
            let v = e.check(&word, start, &NoOthers);
            print!("{word} {}", start as i32);
            match v {
                Verdict::Correct => print!(" ok"),
                Verdict::Unknown(s) => s.iter().for_each(|s| print!(" |{} {:.3}", s.text, s.confidence)),
            }
            println!();
        }
    }
    eprintln!("checked in {:?}", t.elapsed());
}
