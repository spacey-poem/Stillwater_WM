//! A language pack's corrector.wasm, whichever the language: the engine of stillwater-corrector over what the pack has in
//! assets/: words.freq, words.aff and words.dic, fixes.txt, keyboard.json, rules.json. The person's words, and the lists they
//! installed (a medical vocabulary), are asked of the host.
//!
//! A pack that can't ship its dictionary lists it in its manifest as the download `dictionary`, of words.aff and words.dic,
//! as their author publishes them; the person fetches it in Settings. Until then it goes by words.freq.
wit_bindgen::generate!({ path: "wit", world: "corrector" });

use exports::stillwater::plugin::{corrector_engine, plugin};
use std::cell::RefCell;
use stillwater::plugin::{corrector_types as wit, host, ime_assets, lexicon, types::{Severity, Value}};
use stillwater_corrector::{Engine, Files, Near, Others, Verdict};

thread_local!(static ENGINE: RefCell<Option<Engine>> = const { RefCell::new(None) });

struct Host;
impl Others for Host {
    fn contains(&self, word: &str) -> bool { lexicon::contains(word) }
    fn log_probability(&self, word: &str) -> Option<f32> { lexicon::log_probability(word) }
    fn nearest(&self, word: &str, max: u32) -> Vec<Near> {
        lexicon::nearest(word, max).into_iter().map(|n| Near { word: n.word, log_prob: n.log_probability, cost: n.cost }).collect()
    }
}

struct Guest;

impl corrector_engine::Guest for Guest {
    fn check(r: wit::Request) -> wit::Verdict {
        match ENGINE.with_borrow_mut(|e| e.as_mut().expect("init came first").check(&r.word, r.sentence_start, &Host)) {
            Verdict::Correct => wit::Verdict::Correct,
            Verdict::Unknown(s) => {
                wit::Verdict::Unknown(s.into_iter().map(|s| wit::Suggestion { text: s.text, confidence: s.confidence as f32 }).collect())
            }
        }
    }
}

fn read(path: &str) -> Result<Vec<u8>, String> {
    let size = ime_assets::size(path)?;
    let mut out = Vec::with_capacity(size as usize);
    while (out.len() as u64) < size {
        let part = ime_assets::read(path, out.len() as u64, 4 << 20)?; // (the most it gives at once)
        if part.is_empty() {
            return Err("cut short".into());
        }
        out.extend(part);
    }
    Ok(out)
}

/// words.aff and words.dic as text, whichever of the two encodings the .aff says they are in. None: there are none.
fn dictionary(folder: &str) -> Result<Option<(String, String)>, String> {
    let Ok(aff) = read(&format!("{folder}/words.aff")) else { return Ok(None) };
    let dic = read(&format!("{folder}/words.dic")).map_err(|e| format!("words.dic: {e}"))?;
    let set = aff.split(|&b| b == b'\n').find_map(|l| l.strip_prefix(b"SET ")).map(|s| String::from_utf8_lossy(s).trim().to_ascii_uppercase());
    let decode = |bytes: Vec<u8>| match set.as_deref() {
        Some("ISO8859-1" | "ISO-8859-1") => Ok(bytes.into_iter().map(char::from).collect()),
        None | Some("UTF-8") => String::from_utf8(bytes).map_err(|_| "the dictionary isn't UTF-8".to_string()),
        Some(other) => Err(format!("the dictionary is in {other}, which isn't read here")),
    };
    Ok(Some((decode(aff)?, decode(dic)?)))
}

fn engine() -> Result<Engine, String> {
    let text = |name: &str| {
        read(&format!("assets/{name}")).and_then(|b| String::from_utf8(b).map_err(|_| "not UTF-8".into())).map_err(|e| format!("{name}: {e}"))
    };
    let (freq, fixes, keyboard, rules) = (text("words.freq")?, text("fixes.txt")?, text("keyboard.json")?, text("rules.json")?);
    let make = |d: Option<(String, String)>| {
        let pair = d.as_ref().map(|(aff, dic)| (aff.as_str(), dic.as_str()));
        Engine::new(&Files { freq: &freq, fixes: &fixes, keyboard: &keyboard, rules: &rules, dictionaries: pair.as_slice() })
    };
    if let Some(d) = dictionary("assets")? {
        return make(Some(d));
    }
    // A download that can't be used is no reason to correct nothing.
    match dictionary("downloads/dictionary").and_then(|d| make(d)) {
        Ok(e) => Ok(e),
        Err(why) => {
            host::log(Severity::Warn, &why);
            make(None)
        }
    }
}

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        ENGINE.set(Some(engine()?));
        Ok(())
    }
    fn stash() -> Vec<u8> { Vec::new() }
    fn timer(_id: u32) {}
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(_id: String, _args: Vec<String>) -> Result<String, String> { Err("no commands".into()) }
}

export!(Guest);
