//! A corrector: what the host's own engine can't know about a language. It is asked about each finished
//! word (`check`) and says what it may have been; the host decides, changes the text and handles undo.
//! Here German's compounds ("Haustür" is right when Haus and Tür are, "Haustur" is one with a slip in
//! it) and a pair told apart by the sentence ("Ich glaube, das" -> "dass").
wit_bindgen::generate!({ path: "wit", world: "corrector" });

use exports::stillwater::plugin::corrector_engine::{self, Request, Verdict};
use exports::stillwater::plugin::plugin;
use stillwater::plugin::{corrector_types::Suggestion, lexicon, types::Value};

fn capitalized(w: &str) -> String {
    let mut c = w.chars();
    c.next().map(|f| f.to_uppercase().chain(c).collect()).unwrap_or_default()
}

fn is_word(w: &str) -> bool {
    lexicon::contains(w) || lexicon::contains(&capitalized(w))
}

/// A compound's first part, with the letters that join it to the next: Arbeit-s-platz.
fn is_head(w: &str) -> bool {
    is_word(w) || ["s", "es", "n", "en"].iter().any(|j| w.strip_suffix(j).is_some_and(|h| h.chars().count() >= 3 && is_word(h)))
}

/// Where a lowercase word may be cut in two, three letters or more each.
fn cuts(w: &str) -> impl Iterator<Item = (&str, &str)> {
    let at: Vec<usize> = w.char_indices().map(|(i, _)| i).collect();
    let n = at.len();
    (3..n.saturating_sub(2)).map(move |k| w.split_at(at[k]))
}

fn is_compound(w: &str) -> bool {
    cuts(w).any(|(a, b)| is_head(a) && (is_word(b) || is_compound(b)))
}

/// Compounds one part of which has a slip in it. Asks the lexicon only where the other part is right:
/// `nearest` is the costliest call there is.
fn repaired(w: &str) -> Vec<Suggestion> {
    let mut out: Vec<Suggestion> = Vec::new();
    for (a, b) in cuts(w) {
        let mut add = |text: String, confidence: f32| {
            if !out.iter().any(|s| s.text == text) {
                out.push(Suggestion { text, confidence });
            }
        };
        if is_head(a) {
            for n in lexicon::nearest(b, 2) {
                add(a.to_string() + &n.word.to_lowercase(), n.confidence);
            }
        }
        if is_word(b) {
            for n in lexicon::nearest(a, 2) {
                add(n.word.to_lowercase() + b, n.confidence);
            }
        }
    }
    out
}

/// "Ich glaube, das" at the end of the sentence so far: what follows is a clause, so "dass".
fn wants_dass(before: &str) -> bool {
    let Some(clause) = before.trim_end().strip_suffix(',') else { return false };
    let last = clause.rsplit(' ').next().unwrap_or("").to_lowercase();
    ["glaube", "denke", "weiß", "hoffe", "sage"].contains(&last.as_str())
}

struct Guest;

impl corrector_engine::Guest for Guest {
    fn check(r: Request) -> Verdict {
        #[cfg(feature = "faults")]
        if let Some(v) = faults(&r) {
            return v;
        }
        if r.word == "das" && wants_dass(&r.before) {
            return Verdict::Unknown(vec![Suggestion { text: "dass".into(), confidence: 0.96 }]);
        }
        let Verdict::Unknown(mut all) = lexicon::standard(&r) else { return Verdict::Correct };
        let lower = r.word.to_lowercase();
        if is_compound(&lower) {
            return Verdict::Correct;
        }
        let noun = lower != r.word;
        for s in repaired(&lower) {
            let text = if noun { capitalized(&s.text) } else { s.text };
            if !all.iter().any(|o| o.text == text) {
                all.push(Suggestion { text, confidence: s.confidence });
            }
        }
        all.sort_by(|a, b| b.confidence.total_cmp(&a.confidence));
        // Two it is as sure of: neither is sure.
        if all.len() > 1 && all[0].confidence - all[1].confidence < 0.4 {
            all[0].confidence = all[0].confidence.min(0.9);
        }
        Verdict::Unknown(all)
    }
}

#[cfg(feature = "faults")]
fn faults(r: &Request) -> Option<Verdict> {
    let s = |text: &str, confidence| Suggestion { text: text.into(), confidence };
    match r.word.as_str() {
        "hangs" => loop {
            std::hint::black_box(());
        },
        "traps" => panic!("on purpose"),
        "junks" => Some(Verdict::Unknown(vec![
            s("a\nb", 1.0), s("\u{202e}abc", 1.0), s(&"x".repeat(64), 1.0), s("", 1.0), s("junks", 1.0), s("rest", f32::NAN), s("rest", 1.0),
        ])),
        "tells" => Some(Verdict::Unknown(vec![s(&format!("{}|{}|{}", r.before, r.after, r.sentence_start), 0.5)])),
        _ => None,
    }
}

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> { Ok(()) }
    fn stash() -> Vec<u8> { Vec::new() }
    fn timer(_id: u32) {}
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(_id: String, _args: Vec<String>) -> Result<String, String> { Err("no commands".into()) }
}

export!(Guest);
