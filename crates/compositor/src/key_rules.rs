//! Whose key is it, decided without waiting for the interface layer.
//!
//! The interface says ahead which keys it may want (ms_host.key_rules): its
//! bindings, and every key while something of its own has the keyboard. In
//! C terms:
//!   - a key no rule names goes to the core's bindings and the client at
//!     once; the interface only hears of it (`key`, pressed 3);
//!   - one that a rule names is sent to the interface (`key_ask`, returns
//!     nothing) and its answer is another call (ms_host.key_answer). Until
//!     then every later key and release waits in a queue behind it: so what
//!     is typed right after a shortcut goes where that shortcut led.
//! An interface in this process answers inside key_ask, and nothing ever
//! queues. One that never answers: the key is dropped after a second (it may
//! have been meant for a password card, so never a client's).
//!
//! Test runs only (State::test_input_allowed):
//!   STILLWATER_KEY_CHECK=1   every key is asked about; one taken that no rule names is logged
//!   STILLWATER_KEY_LATE=MS   asked that much later, as a slow interface would answer

use std::collections::VecDeque;
use std::time::Duration;

use smithay::backend::input::KeyState;
use smithay::input::keyboard::{Keycode, Keysym, ModifiersState};
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::utils::SERIAL_COUNTER;

use crate::plugin::abi::MsKeyRule;
use crate::state::State;

const NO_ANSWER: Duration = Duration::from_secs(1);
/// `key`'s `pressed` for a press that went past the interface.
const PASSED: u32 = 3;

#[derive(Default)]
pub struct KeyRules {
    /// None: the loaded interface gives no rules, and is asked by `key` as ever.
    rules: Option<Vec<MsKeyRule>>,
    serial: u64,
    asked: Option<Asked>,
    /// Inside key_ask: an answer is kept for whoever called.
    asking: bool,
    answer: Option<bool>,
    queue: VecDeque<Queued>,
    draining: bool,
}

struct Asked {
    serial: u64,
    key: Queued,
    sym: Keysym,
    mods: ModifiersState,
    typed: u32,
    /// Not taken: the core's bindings next (else straight to the client).
    bind: bool,
    locked: bool,
    named: bool,
}

#[derive(Clone, Copy)]
struct Queued {
    code: Keycode,
    state: KeyState,
    time: u32,
    /// From a remote control session (State::remote.now), wherever it is handled.
    remote: bool,
}

pub enum KeyVerdict {
    Passed,
    Taken,
    Hold,
    Later,
}

fn names(rules: &[MsKeyRule], sym: u32, mods: u32) -> bool {
    let sym = if (0x41..=0x5a).contains(&sym) { sym + 0x20 } else { sym };
    rules.iter().any(|r| (r.sym == 0 || r.sym == sym) && mods & r.mask == r.mods)
}

pub fn test_env(name: &str) -> Option<u64> {
    std::env::var(name).ok()?.parse().ok().filter(|n| *n > 0)
}

impl State {
    /// ms_host.key_rules: all of them, each time.
    pub fn key_rules_set(&mut self, rules: Vec<MsKeyRule>) {
        self.key_rules.rules = Some(rules);
    }

    /// The interface is going (a reload): the next one says its own. A key it was asked about stays asked.
    pub fn key_rules_clear(&mut self) {
        self.key_rules.rules = None;
    }

    /// What the key being handled types, for the interface (ms_now.key_char).
    pub fn key_typed(&self) -> u32 {
        if self.in_key_hook || self.key_rules.asking { self.hook_char } else { 0 }
    }

    /// True: the key waits behind one the interface hasn't answered for yet.
    pub fn key_waits(&mut self, code: Keycode, state: KeyState, time: u32) -> bool {
        let k = &mut self.key_rules;
        if k.asked.is_none() && (k.queue.is_empty() || k.draining) {
            return false;
        }
        k.queue.push_back(Queued { code, state, time, remote: self.remote.now });
        true
    }

    /// A press, from the key filter: whose is it? `bind`: passed, the core's bindings have it next.
    pub fn key_verdict(&mut self, code: Keycode, time: u32, sym: Keysym, mods: &ModifiersState, bind: bool) -> KeyVerdict {
        let Some(rules) = self.key_rules.rules.as_ref() else {
            let taken = self.plugin_key(sym.raw(), mods);
            return self.key_said(taken);
        };
        let bits = self.mod_bits(mods);
        let named = names(rules, sym.raw(), bits);
        let test = self.test_input_allowed();
        let uid = self.desk_uid();
        if !named && !(test && test_env("STILLWATER_KEY_CHECK").is_some()) {
            self.plugin_key_event(sym.raw(), mods, PASSED);
            return KeyVerdict::Passed;
        }
        self.key_rules.serial += 1;
        let serial = self.key_rules.serial;
        let key = Queued { code, state: KeyState::Pressed, time, remote: self.remote.now };
        let asked = Asked { serial, key, sym, mods: *mods, typed: self.hook_char, bind, locked: self.wm.locked, named };
        self.key_rules.asked = Some(asked);
        if let Some(ms) = test_env("STILLWATER_KEY_LATE").filter(|_| test) {
            let _ = self.loop_handle.insert_source(Timer::from_duration(Duration::from_millis(ms)), move |_, _, state: &mut State| {
                state.on_desk(uid, |state| {
                    if let Some(taken) = state.key_ask() {
                        state.key_settle(taken);
                    }
                });
                TimeoutAction::Drop
            });
            return KeyVerdict::Later;
        }
        if let Some(taken) = self.key_ask() {
            self.key_rules.asked = None;
            return self.key_said(taken);
        }
        let _ = self.loop_handle.insert_source(Timer::from_duration(NO_ANSWER), move |_, _, state: &mut State| {
            state.on_desk(uid, |state| {
                if state.key_rules.asked.as_ref().is_some_and(|a| a.serial == serial) {
                    tracing::warn!("key rules: no answer about a key: dropped");
                    state.key_settle(true);
                }
            });
            TimeoutAction::Drop
        });
        KeyVerdict::Later
    }

    fn key_said(&mut self, taken: bool) -> KeyVerdict {
        let hold = std::mem::take(&mut self.hold_requested);
        match (taken, hold) {
            (true, true) => KeyVerdict::Hold,
            (true, false) => KeyVerdict::Taken,
            _ => KeyVerdict::Passed,
        }
    }

    /// Tells the interface of the key asked about; its answer, if it came at once.
    fn key_ask(&mut self) -> Option<bool> {
        let a = self.key_rules.asked.as_ref()?;
        let (serial, sym, bits, typed, remote, named) = (a.serial, a.sym.raw(), self.mod_bits(&a.mods), a.typed, a.key.remote, a.named);
        let was = std::mem::replace(&mut self.remote.now, remote);
        self.hook_char = typed;
        self.key_rules.asking = true;
        self.key_rules.answer = None;
        let heard = self.plugin_key_ask(serial, sym, bits);
        self.key_rules.asking = false;
        self.remote.now = was;
        let answer = if heard { self.key_rules.answer.take() } else { Some(false) };
        if answer == Some(true) && !named {
            tracing::error!("key rules: taken, and no rule names it: {sym:#x} mods {bits:#x}");
        }
        answer
    }

    /// ms_host.key_answer.
    pub fn key_answer(&mut self, serial: u64, taken: bool) {
        if self.key_rules.asked.as_ref().is_none_or(|a| a.serial != serial) {
            return; // too late: dropped already
        }
        if self.key_rules.asking {
            self.key_rules.answer = Some(taken);
        } else {
            self.key_settle(taken);
        }
    }

    /// The answer to a key that was left waiting; then the ones behind it, in order.
    fn key_settle(&mut self, taken: bool) {
        let Some(a) = self.key_rules.asked.take() else { return };
        let code = a.key.code;
        // Locked since, or a card has the keyboard by now: no client gets what was typed before.
        let taken = taken || self.wm.locked != a.locked || self.secure.keys() || self.desk_away;
        match self.key_said(taken) {
            KeyVerdict::Hold => self.key_held(code, a.key.time),
            KeyVerdict::Taken => self.key_swallowed(code),
            _ => match self.binding(&a.mods, a.sym).filter(|_| a.bind) {
                Some(action) => {
                    self.key_swallowed(code);
                    self.do_action(action);
                }
                None => {
                    if let Some(kb) = self.seat.get_keyboard() {
                        kb.input_forward(self, code, KeyState::Pressed, SERIAL_COUNTER.next_serial(), a.key.time, true);
                        self.key_went(code, KeyState::Pressed, a.sym.raw(), &a.mods);
                    }
                }
            },
        }
        self.needs_redraw = true;
        if self.desk_away {
            self.key_rules.queue.clear(); // typed for a desk that left the screen since: nobody's
        }
        if self.key_rules.draining {
            return;
        }
        self.key_rules.draining = true;
        while self.key_rules.asked.is_none() {
            let Some(k) = self.key_rules.queue.pop_front() else { break };
            let was = std::mem::replace(&mut self.remote.now, k.remote);
            self.key_deliver(k.code, k.state, k.time);
            self.remote.now = was;
        }
        self.key_rules.draining = false;
    }

    /// `msg plugin key` (tests): no real key, so the answer is only checked against the rules.
    pub fn key_rules_miss(&self, sym: u32, bits: u32) -> bool {
        self.key_rules.rules.as_ref().is_some_and(|r| !names(r, sym, bits))
    }
}

#[cfg(test)]
mod tests {
    use super::names;
    use crate::plugin::abi::{MsKeyRule, MOD_ALT, MOD_LOGO, MOD_SHIFT};

    #[test]
    fn rules() {
        let r = |sym, mods, mask| MsKeyRule { sym, mods, mask, reserved: 0 };
        let l = [r(0x6c, MOD_LOGO, MOD_LOGO | MOD_SHIFT)];
        assert!(names(&l, 0x6c, MOD_LOGO) && names(&l, 0x4c, MOD_LOGO)); // l, L
        assert!(names(&l, 0x6c, MOD_LOGO | MOD_ALT)); // Alt isn't in the mask
        assert!(!names(&l, 0x6c, 0) && !names(&l, 0x6c, MOD_LOGO | MOD_SHIFT) && !names(&l, 0x6b, MOD_LOGO));
        assert!(names(&[r(0, 0, 0)], 0xff1b, MOD_SHIFT)); // every key
        assert!(!names(&[], 0xff1b, 0));
    }
}
