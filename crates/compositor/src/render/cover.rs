//! A window at rest in full screen covers its monitor: what lies under it isn't drawn at all (wallpaper, bars,
//! other windows, their shadows and blurs), only the window on black, what lies over it and the pointer. In C
//! terms: the scene is an array sorted by height; the walk starts at the covering entry instead of at 0.
//!
//! Every frame does this, a capture's too, so a card coming up over a game doesn't bring the desktop back. Alone,
//! the window's own buffer can go to the monitor (udev.rs). Who is under it is told: their canvases aren't painted
//! (State::plugin_canvas_told keeps the answer the interface waits for), their windows get no frame callbacks.
//!
//! Test runs: STILLWATER_NO_COVER=1 draws everything as if nothing were covered.

use std::collections::HashSet;

use smithay::output::Output;

use super::Fx;
use crate::plugin::abi::Handle;
use crate::scene::{Entry, GlassView, Material, What, BAND_FULLSCREEN};
use crate::wm::Wm;

pub struct Cover {
    pub window: u64,
    /// Elements on the screen over it, the pointer aside. 0: it is alone.
    pub over: usize,
    /// The frame's last element is the black under it.
    pub backed: bool,
    nodes: HashSet<Handle>,
    windows: HashSet<u64>,
}

/// How a frame of a covered monitor got there (`msg stats`).
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Shown {
    /// The window's own buffer, on the monitor as it is.
    Direct,
    /// Drawn: something lay over it.
    Over,
    /// Drawn: the pointer isn't on a plane of its own.
    Pointer,
    /// Drawn: a pixel format or layout the monitor can't read.
    Format,
    /// Drawn: the monitor wouldn't take it.
    Refused,
    /// Drawn: a buffer in ordinary memory, several surfaces, a dimmed picture, or no monitor (headless).
    Other,
}

fn off() -> bool {
    static OFF: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *OFF.get_or_init(|| crate::key_rules::test_env("STILLWATER_NO_COVER").is_some())
}

/// The entry that covers the output (`size`, logical). None: nothing in full screen there. Err: a window is,
/// but doesn't cover it, and why (`msg plugin status` tells: Fx::note_miss).
pub fn find(wm: &Wm, scene: &[Entry], size: (f32, f32)) -> Option<Result<usize, String>> {
    if off() || wm.lock_hides_desktop() {
        return None;
    }
    let mut why = None;
    let i = scene.iter().rposition(|e| {
        let What::Window(id) = &e.what else { return false };
        let Some(w) = wm.get(*id).filter(|w| w.fullscreen) else { return false };
        let no = not_whole(wm, w, e, size);
        if let Some(no) = &no {
            why.get_or_insert_with(|| format!("{}: {no}", super::entry_name(wm, e)));
        }
        no.is_none()
    });
    let Some(i) = i else { return why.map(Err) };
    // Glass made of the desktop's picture needs the desktop: if any of it is on the screen (a popout kept ready past
    // its edge doesn't).
    match scene[i + 1..].iter().find(|e| e.material == Material::Desktop && glass_seen(wm, e, size)) {
        Some(e) => Some(Err(format!("glass over it: {} at {:.0?}, height {:.2}, alpha {:.3}", super::entry_name(wm, e), e.box_rect(), e.stack(), e.alpha * e.fx_alpha))),
        None => Some(Ok(i)),
    }
}

/// What keeps a full-screen window from being all there is to see where it lies.
fn not_whole(wm: &Wm, w: &crate::wm::Win, e: &Entry, size: (f32, f32)) -> Option<String> {
    let t = wm.full_screen_rect(w, [0.0, 0.0, size.0, size.1]);
    if e.band != BAND_FULLSCREEN {
        Some("on its way, or not on the workspace shown".into())
    } else if e.alpha <= 0.999 || e.content_alpha <= 0.999 {
        Some(format!("see-through, {:.3} x {:.3}", e.alpha, e.content_alpha))
    } else if e.radius != 0.0 {
        Some(format!("round corners, {:.1}", e.radius))
    } else if e.material != Material::None {
        Some(format!("glass behind it, {:?}", e.material))
    } else if e.content_clip.is_some() || e.outline.is_some() {
        Some("cut to a shape".into())
    } else if e.rect.iter().zip(t).any(|(a, b)| (a - b).abs() >= 0.6) {
        Some(format!("at {:.1?}, not {t:.1?}", e.rect))
    } else {
        None
    }
}

/// Whether any of the entry's glass can be seen on the output.
fn glass_seen(wm: &Wm, e: &Entry, size: (f32, f32)) -> bool {
    // (A stand-in is never on the screen itself: it is laid into a bar's glass.)
    if e.alpha * e.fx_alpha < 0.5 / 255.0 || super::glass_view(wm, e) == GlassView::Only {
        return false;
    }
    let on = |r: [f32; 4]| r[0] < size.0 && r[1] < size.1 && r[0] + r[2] > 0.0 && r[1] + r[3] > 0.0;
    let whole = e.box_rect();
    on(e.outline.as_ref().map_or(whole, |o| o.bounds(whole))) || e.bodies().iter().any(|b| on(b.0))
}

impl Cover {
    pub fn new(scene: &[Entry], i: usize) -> Cover {
        let mut c = Cover { window: 0, over: 0, backed: false, nodes: HashSet::new(), windows: HashSet::new() };
        if let What::Window(id) = scene[i].what {
            c.window = id;
        }
        for e in &scene[..i] {
            match e.what {
                What::Node(h) => drop(c.nodes.insert(h)),
                What::Window(id) => drop(c.windows.insert(id)),
                _ => {}
            }
        }
        c
    }
}

impl Fx {
    /// What covers this output, as last composed.
    pub fn cover(&self, output: &Output) -> Option<&Cover> {
        self.covers.get(&output.name())
    }

    /// The node isn't seen: it lies under a full-screen window.
    pub fn node_covered(&self, h: Handle) -> bool {
        self.covers.values().any(|c| c.nodes.contains(&h))
    }

    /// How many elements at the front of the output's last frame are the pointer's.
    pub fn pointer_elements(&self, output: &Output) -> usize {
        self.last_frame.get(&output.name()).map_or(0, |f| f.1)
    }

    pub fn window_covered(&self, id: u64) -> bool {
        self.covers.values().any(|c| c.windows.contains(&id))
    }

    /// A frame with a window in full screen that covers nothing, by its reason: the last eight kinds are kept.
    pub(super) fn note_miss(&mut self, why: String) {
        if let Some(m) = self.misses.iter_mut().find(|m| m.0 == why) {
            m.1 += 1;
            return;
        }
        if self.misses.len() == 8 {
            let least = (0..8).min_by_key(|&i| self.misses[i].1).unwrap_or(0);
            self.misses.remove(least);
        }
        self.misses.push((why, 1));
    }

    /// For `msg plugin status`: why a full-screen window didn't cover its monitor, in how many frames.
    pub fn misses(&self) -> &[(String, u32)] {
        &self.misses
    }

    pub(super) fn set_cover(&mut self, output: &str, now: Option<Cover>) {
        let before = match now {
            Some(c) => self.covers.insert(output.to_owned(), c),
            None => self.covers.remove(output),
        };
        // Seen again: what they were kept from comes with the next frame.
        if before.is_some_and(|b| b.nodes.iter().any(|h| !self.node_covered(*h)) || b.windows.iter().any(|w| !self.window_covered(*w))) {
            self.uncovered = true;
        }
    }
}
