//! Tearing (docs/frames-plan.md, stage 4): a game's picture goes to the monitor at once, in the middle of the one being shown,
//! for the lowest delay. Chosen for each monitor (monitors.json `tearing`; Settings > Display): never, if the game asks
//! (as shipped; wp_tearing_control_v1), always in games.
//!
//! In C terms: one question before every frame (`State::tears`), a flag on the page flip (smithay's PresentationMode::Async),
//! and a brake: the kernel is done with such a flip at once, so a program that draws whenever it is told to would never
//! stop. It is told at the monitor's rate as ever (`tear_tells`); one that doesn't wait to be told runs as fast as it can.
//!
//! Only a window that covers its monitor with nothing over it: the desktop never tears. The driver may refuse a picture (its
//! layout, a pointer that moved with it): that one goes as an ordinary flip.
//! Test runs: MYSHELL_CORE_HEADLESS_TEAR=1: the headless monitor can.

use std::collections::HashMap;
use std::time::Instant;

use smithay::output::Output;
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::reexports::wayland_protocols::wp::tearing_control::v1::server::wp_tearing_control_v1::PresentationHint;
use smithay::wayland::compositor::{with_surface_tree_downward, TraversalAction};
use smithay::wayland::tearing_control::TearingControlSurfaceCachedState;

use crate::render::Fx;
use crate::state::State;
use crate::wm::Wm;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Choice {
    Never,
    #[default]
    Asked,
    Games,
}

impl Choice {
    pub fn parse(s: &str) -> Option<Choice> {
        Some(match s {
            "never" => Choice::Never,
            "asked" => Choice::Asked,
            "games" => Choice::Games,
            _ => return None,
        })
    }

    pub fn name(self) -> &'static str {
        match self {
            Choice::Never => "never",
            Choice::Asked => "asked",
            Choice::Games => "games",
        }
    }

    fn lets(self, asks: bool, game: bool) -> bool {
        match self {
            Choice::Never => false,
            Choice::Asked => asks,
            Choice::Games => asks || game,
        }
    }
}

#[derive(Debug, Default)]
pub struct Tear {
    pub choice: Choice,
    /// The driver has such flips.
    pub can: bool,
    /// The last picture came so.
    pub on: bool,
    /// When programs were last told to draw on, and whether a timer will next.
    told: Option<Instant>,
    timer: bool,
}

/// Whether the window that covers the output asks for it, or is a game and that is enough.
pub fn wants(fx: &Fx, wm: &Wm, tear: Option<&Tear>, output: &Output) -> bool {
    let Some(tear) = tear.filter(|t| t.can && t.choice != Choice::Never) else { return false };
    let Some(w) = fx.cover(output).filter(|c| c.over == 0).and_then(|c| wm.get(c.window)) else { return false };
    let mut asks = false;
    // (Its own surface, or a part that holds the picture, as Wine's do.)
    with_surface_tree_downward(
        w.toplevel().wl_surface(),
        (),
        |_, _, _| TraversalAction::DoChildren(()),
        |_, states, _| asks |= *states.cached_state.get::<TearingControlSurfaceCachedState>().current().presentation_hint() == PresentationHint::Async,
        |_, _, _| true,
    );
    tear.choice.lets(asks, w.game)
}

/// State::tears, for who has the state in parts.
pub fn may(fx: &Fx, wm: &Wm, tear: &HashMap<String, Tear>, vrr: &HashMap<String, crate::vrr::Vrr>, output: &Output) -> bool {
    let name = output.name();
    wants(fx, wm, tear.get(&name), output) && !(vrr.get(&name).is_some_and(|v| v.on) && crate::clock::soonest(output).is_none_or(|t| t <= Instant::now()))
}

impl State {
    pub fn tear_found(&mut self, output: &Output, can: bool) {
        let choice = crate::config::load_persisted_monitors().get(&output.name()).and_then(|m| m.tearing.as_deref().and_then(Choice::parse));
        self.tear.insert(output.name(), Tear { choice: choice.unwrap_or_default(), can, ..Default::default() });
    }

    pub fn set_monitor_tearing(&mut self, name: &str, choice: &str) -> Result<(), String> {
        let Some(choice) = Choice::parse(choice) else { return Err(format!("invalid tearing choice: {choice}")) };
        if !self.outputs.iter().any(|o| o.name() == name) {
            return Err(format!("unknown monitor: {name}"));
        }
        self.tear.entry(name.to_string()).or_default().choice = choice;
        self.needs_redraw = true;
        let mut persisted = crate::config::load_persisted_monitors();
        persisted.entry(name.to_string()).or_default().tearing = (choice != Choice::default()).then(|| choice.name().to_string());
        crate::config::save_persisted_monitors(&persisted);
        Ok(())
    }

    /// Whether the output's next picture may tear. With variable refresh on only one that is sooner than the monitor can
    /// wait for: any other is shown at once anyway, and whole.
    pub fn tears(&self, output: &Output) -> bool {
        may(&self.fx, &self.wm, &self.tear, &self.vrr, output)
    }

    /// Whether a window that may tear covers the output: its own frames set the pace there.
    pub fn tear_paced(&self, output: &Output) -> bool {
        wants(&self.fx, &self.wm, self.tear.get(&output.name()), output)
    }

    /// A picture was shown, so or whole.
    pub fn tear_shown(&mut self, output: &Output, torn: bool) {
        if let Some(t) = self.tear.get_mut(&output.name()) {
            t.on = torn;
        }
        if torn {
            self.stats.record_torn();
        }
    }

    /// Whether programs are told to draw on with this frame. No: too soon after the last time, a timer does.
    pub fn tear_tells(&mut self, output: &Output) -> bool {
        let paced = self.tear_paced(output);
        let now = Instant::now();
        let Some(t) = self.tear.get_mut(&output.name()) else { return true };
        let due = t.told.map(|told| told + crate::clock::shortest(output)).filter(|due| paced && *due > now);
        let Some(due) = due else {
            t.told = Some(now);
            return true;
        };
        if !t.timer {
            t.timer = true;
            let output = output.clone();
            let _ = self.loop_handle.insert_source(Timer::from_deadline(due), move |_, _, state: &mut State| {
                if let Some(t) = state.tear.get_mut(&output.name()) {
                    (t.timer, t.told) = (false, Some(Instant::now()));
                }
                if state.outputs.contains(&output) {
                    state.tell_frames(&output);
                }
                TimeoutAction::Drop
            });
        }
        false
    }
}

pub fn fake_can() -> bool {
    stillwater_common::ipc::env_var("HEADLESS_TEAR").is_some()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn who_may() {
        // (asks, game)
        let all = |c: Choice| [(false, false), (true, false), (false, true), (true, true)].map(|(a, g)| c.lets(a, g));
        assert_eq!(all(Choice::Never), [false; 4]);
        assert_eq!(all(Choice::Asked), [false, true, false, true]);
        assert_eq!(all(Choice::Games), [false, true, true, true]);
        assert_eq!(Choice::default(), Choice::Asked);
        for c in [Choice::Never, Choice::Asked, Choice::Games] {
            assert_eq!(Choice::parse(c.name()), Some(c));
        }
    }
}
