//! What is particular to a language (rules.json) and its keyboard (keyboard.json): the files a pack for the system's own
//! engine has, as tools/autocorrect/rules.h and corrector.h describe them. Some keys are this library's alone:
//!
//!   "elided": ["l", "qu"]       what is written onto the next word with an apostrophe: "l'homem" is "l'homme" with a slip
//!                               in it, "lhomme" lacks its apostrophe
//!   "names": true               a Capitalized word may be a name nobody listed: what it is corrected to has to be likelier
//!   "enclitics": ["s"]          what a word may end in after an apostrophe: "geht's" is right when "geht" is
//!   "digraphs": {"ae": "ä"}     what is typed for a letter a keyboard hasn't got, or was before a spelling reform
//!   "reach": [1.0, 1.3, 2.0]    how far a word of up to 3, up to 5 and more letters may be off, in what corrector.h calls
//!                               cost. Default 0.7, 1.3, 2.0
//!   "compounds": true           words are written together freely: a slip is looked for in their parts. Needs a
//!                               dictionary, which says what is a compound
use serde_json::Value;
use std::collections::HashSet;

#[derive(Default)]
pub struct Split {
    pub short: HashSet<String>,
    pub prefixes: HashSet<String>,
    pub suffixes: HashSet<String>,
    pub heads: HashSet<String>,
    pub function: HashSet<String>,
}

pub struct Rules {
    pub ascii: bool,
    pub elisions: bool,
    pub capitalized_any: bool,
    pub split: Option<Split>,
    pub names: bool,
    pub elided: Vec<String>,
    pub enclitics: Vec<String>,
    pub reach: [f32; 3],
    pub digraphs: Vec<(String, String)>,
    pub compounds: bool,
}

fn list(v: &Value, key: &str) -> Vec<String> { v[key].as_array().into_iter().flatten().filter_map(|s| s.as_str()).map(str::to_owned).collect() }
fn words(v: &Value, key: &str) -> HashSet<String> { list(v, key).into_iter().collect() }

impl Rules {
    pub fn parse(json: &str) -> Result<Rules, String> {
        let v: Value = if json.is_empty() { Value::Null } else { serde_json::from_str(json).map_err(|e| format!("rules: {e}"))? };
        let ascii = v["letters"] == "ascii";
        Ok(Rules {
            ascii,
            elisions: v["elisions"].as_bool().unwrap_or(!ascii),
            names: v["names"].as_bool().unwrap_or(false),
            elided: list(&v, "elided"),
            enclitics: list(&v, "enclitics"),
            reach: {
                let mut r = [0.7, 1.3, 2.0];
                r.iter_mut().zip(v["reach"].as_array().into_iter().flatten()).for_each(|(r, n)| *r = n.as_f64().map_or(*r, |n| n.clamp(0.0, 3.0) as f32));
                r
            },
            digraphs: v["digraphs"].as_object().into_iter().flatten().filter_map(|(k, l)| Some((k.clone(), l.as_str()?.to_owned()))).collect(),
            compounds: v["compounds"].as_bool().unwrap_or(false),
            capitalized_any: v["capitalized"] == "any",
            split: v["split"].is_object().then(|| {
                let s = &v["split"];
                Split { short: words(s, "short"), prefixes: words(s, "prefixes"), suffixes: words(s, "suffixes"), heads: words(s, "heads"), function: words(s, "function") }
            }),
        })
    }
}

pub struct Keyboard {
    near: [[bool; 26]; 26],
    sound_alike: Vec<[u8; 2]>,
    pub above_space: Vec<u8>,
}

impl Keyboard {
    pub fn parse(json: &str) -> Result<Keyboard, String> {
        let v: Value = if json.is_empty() { Value::Null } else { serde_json::from_str(json).map_err(|e| format!("keyboard: {e}"))? };
        let list = |key: &str| -> Option<Vec<String>> { v[key].as_array().map(|a| a.iter().filter_map(|s| s.as_str()).map(str::to_owned).collect()) };
        let rows = list("rows").filter(|r| !r.is_empty()).unwrap_or_else(|| ["qwertyuiop", "asdfghjkl", "zxcvbnm"].map(String::from).to_vec());
        let mut offsets = [0.0f32, 0.25, 0.75, 0.0];
        for (o, n) in offsets.iter_mut().zip(v["offsets"].as_array().into_iter().flatten()) {
            *o = n.as_f64().unwrap_or(0.0) as f32;
        }
        // Key centres, row-staggered; neighbours are within 1.3 key widths (W over A is 1.25 away).
        let mut at = [None; 26];
        for (y, row) in rows.iter().take(4).enumerate() {
            for (x, c) in row.chars().enumerate() {
                if c.is_ascii_lowercase() {
                    at[(c as u8 - b'a') as usize] = Some((offsets[y] + x as f32, y as f32));
                }
            }
        }
        let mut near = [[false; 26]; 26];
        for a in 0..26 {
            for b in 0..26 {
                if let (Some((ax, ay)), Some((bx, by)), true) = (at[a], at[b], a != b) {
                    let (dx, dy): (f32, f32) = (ax - bx, ay - by);
                    near[a][b] = dx * dx + dy * dy < 1.3 * 1.3;
                }
            }
        }
        let pairs = list("soundAlike").unwrap_or_else(|| ["ck", "cs", "sz", "iy", "fv", "gj"].map(String::from).to_vec());
        Ok(Keyboard {
            near,
            sound_alike: pairs.iter().filter_map(|p| p.as_bytes().try_into().ok()).collect(),
            above_space: v["aboveSpace"].as_str().unwrap_or("xcvbnm").bytes().collect(),
        })
    }

    pub fn neighbours(&self, a: u8, b: u8) -> bool {
        a.is_ascii_lowercase() && b.is_ascii_lowercase() && self.near[(a - b'a') as usize][(b - b'a') as usize]
    }
    pub fn sound_alike(&self, a: u8, b: u8) -> bool { self.sound_alike.iter().any(|&p| p == [a, b] || p == [b, a]) }
}
