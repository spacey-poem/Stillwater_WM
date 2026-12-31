//! Variable refresh (docs/frames-plan.md, stage 3): a monitor that waits for the picture instead of showing one at a fixed
//! rate. Chosen for each monitor (monitors.json `vrr`; Settings > Display): off, in games, always.
//!
//! In C terms: a small struct per monitor (what was chosen, what it can, whether it is on) and two questions asked before
//! every frame: is it to be on now (`wanted`), and does this frame wait for the game's next one (`Vrr::holds`)?
//!
//! In games: while a game's window covers the monitor (render/cover.rs; which windows are games the interface says,
//! ms_host.window_game), and a moment longer, as over HDMI a switch can turn the picture dark. There the game's frames set
//! the pace: what is drawn over it, the pointer too, goes along with its next one, or comes by itself after HOLD.
//!
//! A monitor that refuses stays at its fixed rate until something is chosen again or it is plugged in anew.
//! Test runs: MYSHELL_CORE_HEADLESS_VRR=yes|switch|refuse: the headless monitor can (without or with a mode change), or says
//! it can and then refuses.

use std::time::{Duration, Instant};

use smithay::output::Output;

use crate::state::{Backend, State};

/// The longest anything waits for the game's next frame.
const HOLD: Duration = Duration::from_millis(50);
/// It stays on this long once the game is no longer all there is (a card over it, another workspace for a look).
const LINGER: Duration = Duration::from_secs(2);
/// So many frames in a row not taken right after it was turned on: the monitor can't after all.
const FAILS: u32 = 3;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Choice {
    #[default]
    Off,
    Games,
    Always,
}

impl Choice {
    pub fn parse(s: &str) -> Option<Choice> {
        Some(match s {
            "off" => Choice::Off,
            "games" => Choice::Games,
            "always" => Choice::Always,
            _ => return None,
        })
    }

    pub fn name(self) -> &'static str {
        match self {
            Choice::Off => "off",
            Choice::Games => "games",
            Choice::Always => "always",
        }
    }
}

/// What a monitor and its driver say.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Can {
    #[default]
    No,
    /// Only with a full mode change: the picture may go dark for a moment (HDMI).
    Switch,
    Yes,
}

impl Can {
    pub fn name(self) -> &'static str {
        match self {
            Can::No => "no",
            Can::Switch => "switch",
            Can::Yes => "yes",
        }
    }
}

#[derive(Debug, Default)]
pub struct Vrr {
    pub choice: Choice,
    pub can: Can,
    pub on: bool,
    /// It said no when asked, or took no frame after it.
    pub refused: bool,
    /// Turned on, and no picture seen since: frames not taken.
    trial: Option<u32>,
    /// A game covered it last.
    game: Option<Instant>,
    /// The game drew something no frame shows yet, and when it last did.
    fed: bool,
    fed_at: Option<Instant>,
    /// Asking failed: not again before then.
    again: Option<Instant>,
}

impl Vrr {
    /// Whether it is to be on; `game`: one covers the monitor now.
    fn wanted(&mut self, game: bool, now: Instant) -> bool {
        if game {
            self.game = Some(now);
        }
        if self.can == Can::No || self.refused {
            return false;
        }
        match self.choice {
            Choice::Off => false,
            Choice::Always => true,
            // (Only what is on lingers: a game that was here before it was chosen turns nothing on.)
            Choice::Games => game || (self.on && self.game.is_some_and(|t| now.saturating_duration_since(t) < LINGER)),
        }
    }

    /// The frame owed waits until then for the game's next one; None: draw it. `paced`: a game sets the pace (it covers the
    /// monitor, and that waits for it or lets it tear).
    fn holds(&self, paced: bool, now: Instant) -> Option<Instant> {
        if !paced || self.fed {
            return None;
        }
        // A game that draws only now and then holds nobody up.
        self.fed_at.map(|t| t + HOLD).filter(|until| *until > now)
    }

    /// The game drew.
    fn feed(&mut self, now: Instant) {
        (self.fed, self.fed_at) = (true, Some(now));
    }

    /// A frame wasn't taken. True: it is to be turned off for good.
    fn failed(&mut self) -> bool {
        let Some(n) = &mut self.trial else { return false };
        *n += 1;
        *n >= FAILS
    }
}

impl State {
    fn vrr_of(&mut self, output: &Output) -> &mut Vrr {
        self.vrr.entry(output.name()).or_default()
    }

    /// Whether a game's window is all there is on the monitor.
    fn vrr_game(&self, output: &Output) -> bool {
        self.fx.cover(output).and_then(|c| self.wm.get(c.window)).is_some_and(|w| w.game)
    }

    /// A monitor came, or may have changed its mind (`can`: what it says now).
    pub fn vrr_found(&mut self, output: &Output, can: Can, fresh: bool) {
        let choice = crate::config::load_persisted_monitors().get(&output.name()).and_then(|m| m.vrr.as_deref().and_then(Choice::parse));
        let v = self.vrr_of(output);
        if fresh {
            *v = Vrr { choice: choice.unwrap_or_default(), ..Default::default() };
            crate::clock::set_waits(output, false);
        }
        if v.can != can {
            tracing::info!("output {}: variable refresh: {}", output.name(), can.name());
            (v.can, v.refused) = (can, false);
        }
    }

    pub fn set_monitor_vrr(&mut self, name: &str, choice: &str) -> Result<(), String> {
        let Some(choice) = Choice::parse(choice) else { return Err(format!("invalid variable refresh choice: {choice}")) };
        let Some(o) = self.outputs.iter().find(|o| o.name() == name).cloned() else {
            return Err(format!("unknown monitor: {name}"));
        };
        let v = self.vrr_of(&o);
        if v.can == Can::No && choice != Choice::Off {
            return Err(format!("{name} doesn't say that it can vary its refresh rate"));
        }
        (v.choice, v.refused, v.again) = (choice, false, None);
        self.vrr_sync();
        self.needs_redraw = true;
        let mut persisted = crate::config::load_persisted_monitors();
        persisted.entry(name.to_string()).or_default().vrr = (choice != Choice::Off).then(|| choice.name().to_string());
        crate::config::save_persisted_monitors(&persisted);
        Ok(())
    }

    /// Before the frames: turns it on or off where that changed.
    pub fn vrr_sync(&mut self) {
        // (Another session has the screen: asked on the way back.)
        if matches!(&self.backend, Backend::Udev(u) if !u.active()) {
            return;
        }
        let now = Instant::now();
        for o in self.outputs.clone() {
            let game = self.vrr_game(&o);
            let Some(v) = self.vrr.get_mut(&o.name()) else { continue };
            let want = v.wanted(game, now);
            if want != v.on && v.again.is_none_or(|t| now >= t) {
                self.vrr_turn(&o, want);
            }
        }
    }

    fn vrr_turn(&mut self, output: &Output, on: bool) {
        let took = match &mut self.backend {
            Backend::Udev(u) => u.use_vrr(output, on),
            Backend::Headless(_) if fake() == Some("refuse") && on => Err("refused (a test)".into()),
            _ => Ok(()),
        };
        let v = self.vrr_of(output);
        match took {
            Ok(()) => {
                (v.on, v.trial) = (on, on.then_some(0));
                crate::clock::set_waits(output, on);
                tracing::info!("output {}: variable refresh {}", output.name(), if on { "on" } else { "off" });
            }
            // (Not off: it stays as it is and is asked again.)
            Err(err) => {
                tracing::warn!("output {}: variable refresh {}: {err}", output.name(), if on { "on" } else { "off" });
                v.refused = v.refused || on;
                v.again = Some(Instant::now() + LINGER);
            }
        }
    }

    /// A window drew (its own surface, or one of its parts).
    pub fn vrr_feed(&mut self, window: u64) {
        let Some(name) = self.outputs.iter().find(|o| self.fx.cover(o).is_some_and(|c| c.window == window)).map(|o| o.name()) else { return };
        if let Some(v) = self.vrr.get_mut(&name) {
            v.feed(Instant::now());
        }
    }

    /// The frame this monitor owes waits until then. None: it is drawn now, and what the game drew is in it.
    pub fn vrr_hold(&mut self, output: &Output) -> Option<Instant> {
        let (game, tears) = (self.vrr_game(output), self.tear_paced(output));
        let v = self.vrr.get_mut(&output.name())?;
        let until = v.holds((v.on && game) || tears, Instant::now());
        if until.is_none() {
            v.fed = false;
        }
        until
    }

    /// A frame is on the monitor, or wasn't taken.
    pub fn vrr_frame(&mut self, output: &Output, shown: bool) {
        let Some(v) = self.vrr.get_mut(&output.name()) else { return };
        if shown {
            v.trial = None;
        } else if v.failed() {
            tracing::warn!("output {}: no frame taken with variable refresh on", output.name());
            v.refused = true;
            self.vrr_turn(output, false);
        }
    }
}

/// What the headless monitor says it can, in test runs.
pub fn fake() -> Option<&'static str> {
    static FAKE: std::sync::OnceLock<Option<String>> = std::sync::OnceLock::new();
    FAKE.get_or_init(|| stillwater_common::ipc::env_var("HEADLESS_VRR")).as_deref()
}

pub fn fake_can() -> Can {
    match fake() {
        Some("yes" | "refuse") => Can::Yes,
        Some("switch") => Can::Switch,
        _ => Can::No,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const MS: Duration = Duration::from_millis(1);

    fn at(choice: Choice, can: Can) -> Vrr {
        Vrr { choice, can, ..Default::default() }
    }

    #[test]
    fn when_it_is_on() {
        let t = Instant::now();
        for can in [Can::Yes, Can::Switch] {
            assert!(!at(Choice::Off, can).wanted(true, t));
            assert!(at(Choice::Always, can).wanted(false, t));
            assert!(at(Choice::Games, can).wanted(true, t));
            assert!(!at(Choice::Games, can).wanted(false, t));
        }
        for choice in [Choice::Off, Choice::Games, Choice::Always] {
            assert!(!at(choice, Can::No).wanted(true, t));
            assert!(!Vrr { refused: true, ..at(choice, Can::Yes) }.wanted(true, t));
        }
    }

    #[test]
    fn a_look_elsewhere_switches_nothing() {
        let t = Instant::now();
        let mut v = at(Choice::Games, Can::Switch);
        v.on = v.wanted(true, t);
        assert!(v.wanted(false, t + 500 * MS));
        assert!(v.wanted(true, t + 1500 * MS));
        assert!(v.wanted(false, t + 3000 * MS));
        assert!(!v.wanted(false, t + 3600 * MS));
        // Off, a game seen a moment ago turns nothing on.
        v.on = false;
        assert!(!v.wanted(false, t + 1600 * MS));
        // Chosen off: at once.
        v.on = true;
        v.choice = Choice::Off;
        assert!(!v.wanted(true, t + 1600 * MS));
    }

    #[test]
    fn the_game_sets_the_pace() {
        let t = Instant::now();
        let mut v = Vrr { on: true, ..at(Choice::Games, Can::Yes) };
        // It never drew: nothing to wait for.
        assert_eq!(v.holds(true, t), None);
        v.feed(t);
        assert_eq!(v.holds(true, t), None, "its own frame");
        v.fed = false;
        assert_eq!(v.holds(true, t + 10 * MS), Some(t + HOLD), "the pointer waits");
        assert_eq!(v.holds(true, t + 50 * MS), None, "not for ever");
        assert_eq!(v.holds(false, t + 10 * MS), None, "no game there, or a fixed rate");
    }

    #[test]
    fn frames_not_taken() {
        let mut v = Vrr { on: true, trial: Some(0), ..at(Choice::Always, Can::Yes) };
        assert!(!v.failed() && !v.failed() && v.failed());
        // One was seen since it is on: a later failure is about something else.
        v.trial = None;
        assert!((0..9).all(|_| !v.failed()));
    }
}
