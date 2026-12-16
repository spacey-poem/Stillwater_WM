wit_bindgen::generate!({ path: "wit", world: "ime" });

use std::cell::RefCell;

use exports::stillwater::plugin::ime_engine::{self, Candidate, Outcome, Preedit};
use exports::stillwater::plugin::plugin::{self};
use stillwater::plugin::{host, ime_assets, input_types::Modifiers, types::{Severity, Value}};

struct Entry {
    romaji: String,
    cands: Vec<String>,
}

#[derive(Default)]
struct State {
    table: Vec<Entry>,
    buf: String,
    cands: Vec<String>,
}

thread_local! {
    static STATE: RefCell<State> = RefCell::new(State::default());
}

fn empty_outcome(handled: bool) -> Outcome {
    Outcome {
        handled,
        commit: None,
        delete_before: 0,
        delete_after: 0,
        preedit: None,
        candidates: Vec::new(),
        selected: 0,
    }
}

fn compose_outcome(st: &mut State, handled: bool) -> Outcome {
    if st.buf.is_empty() {
        st.cands.clear();
        return empty_outcome(handled);
    }
    st.cands.clear();
    let mut pre = st.buf.clone();
    for e in &st.table {
        if e.romaji == st.buf {
            st.cands = e.cands.clone();
            if let Some(first) = st.cands.first() {
                pre = first.clone();
            }
            break;
        }
    }
    let len = pre.len() as u32;
    let cands = st
        .cands
        .iter()
        .map(|c| Candidate { text: c.clone(), annotation: None })
        .collect();
    Outcome {
        handled,
        commit: None,
        delete_before: 0,
        delete_after: 0,
        preedit: Some(Preedit { text: pre, cursor_begin: len, cursor_end: len }),
        candidates: cands,
        selected: 0,
    }
}

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        let bytes = ime_assets::read("assets/syllables.tsv", 0, 65536)?;
        let text = String::from_utf8(bytes).map_err(|_| "bad utf8 in syllables.tsv".to_string())?;
        STATE.with(|s| {
            let mut st = s.borrow_mut();
            st.table.clear();
            for line in text.lines() {
                let cols: Vec<&str> = line.split('\t').filter(|c| !c.is_empty()).collect();
                if cols.len() >= 2 {
                    st.table.push(Entry {
                        romaji: cols[0].to_string(),
                        cands: cols[1..].iter().map(|c| (*c).to_string()).collect(),
                    });
                }
            }
            host::log(Severity::Info, &format!("ime-starter loaded {} entries", st.table.len()));
        });
        Ok(())
    }

    fn stash() -> Vec<u8> { Vec::new() }
    fn timer(_id: u32) {}
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(_id: String, _args: Vec<String>) -> Result<String, String> {
        Err("no commands".into())
    }
}

impl ime_engine::Guest for Guest {
    fn focus(active: bool, _hint: u32, _purpose: u32) {
        if !active {
            STATE.with(|s| {
                let mut st = s.borrow_mut();
                st.buf.clear();
                st.cands.clear();
            });
        }
    }

    fn reset() {
        STATE.with(|s| {
            let mut st = s.borrow_mut();
            st.buf.clear();
            st.cands.clear();
        });
    }

    fn key(e: ime_engine::KeyEvent) -> Outcome {
        if !e.pressed {
            return empty_outcome(false);
        }
        if e.mods.intersects(Modifiers::CTRL | Modifiers::ALT | Modifiers::SUPER) {
            return empty_outcome(false);
        }
        STATE.with(|s| {
            let mut st = s.borrow_mut();
            // Backspace (0xff08)
            if e.sym == 0xff08 {
                if st.buf.is_empty() {
                    return empty_outcome(false);
                }
                st.buf.pop();
                return compose_outcome(&mut st, true);
            }
            // Return (0xff0d) or Space (0x20) commits current preedit/first candidate.
            if (e.sym == 0xff0d || e.sym == 0x20) && !st.buf.is_empty() {
                let committed = st.cands.first().cloned().unwrap_or_else(|| st.buf.clone());
                st.buf.clear();
                st.cands.clear();
                let mut o = empty_outcome(true);
                o.commit = Some(committed);
                return o;
            }
            if let Some(t) = e.text {
                if t.len() == 1 && t.bytes().all(|b| b.is_ascii_lowercase()) {
                    st.buf.push_str(&t);
                    return compose_outcome(&mut st, true);
                }
            }
            empty_outcome(false)
        })
    }

    fn surrounding(_text: String, _cursor: u32) -> Option<Outcome> {
        None
    }

    fn pick_candidate(index: u32) -> Outcome {
        STATE.with(|s| {
            let mut st = s.borrow_mut();
            if let Some(chosen) = st.cands.get(index as usize).cloned() {
                st.buf.clear();
                st.cands.clear();
                let mut o = empty_outcome(true);
                o.commit = Some(chosen);
                o
            } else {
                empty_outcome(false)
            }
        })
    }
}

export!(Guest);
