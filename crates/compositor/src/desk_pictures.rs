//! The people page's pictures (docs/split-plan.md, section 16): what is on the screen of somebody who is signed in and away,
//! drawn small on the login screen.
//!
//! In C terms: a node of the login screen's desk has a field `desk`, a uid (ms_host.node_desk). While one is there, that
//! person's desk is composed into a texture of its own as it would be on the screen, and the node draws that. Their desk's
//! structs are put in place for it (`on_desk`), with effects state of its own (`Fx`), so nothing of the screen's is touched.
//!
//! Who may see one: only the core's own account's desk can have such a node, and the texture never leaves the core. A desk that
//! is locked is its lock surface and nothing else, as on the screen (scene::build).

use std::collections::HashMap;
use std::time::{Duration, Instant};

use smithay::backend::renderer::gles::GlesTexture;
use smithay::backend::renderer::Texture;
use smithay::desktop::{layer_map_for_output, LayerSurface};
use smithay::input::pointer::CursorImageStatus;
use smithay::output::Output;
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};

use crate::plugin::abi::Handle;
use crate::render::{self, FrameInput, Fx};
use crate::state::State;
use crate::users;

/// A desk that changes is drawn again this often.
const EVERY: Duration = Duration::from_millis(250);

struct Picture {
    fx: Box<Fx>,
    /// As large as the screen, then each half the size of the one before: a small one is drawn from the nearest.
    levels: Vec<GlesTexture>,
    serial: u64,
    at: Instant,
}

#[derive(Default)]
pub struct DeskPictures {
    of: HashMap<u32, Picture>,
    /// A timer runs that asks for a frame.
    waking: bool,
}

impl State {
    /// ms_host.node_desk: the SNAPSHOT node shows `uid`'s desk, over the lock (MS_NOBODY: it no longer does).
    pub fn node_desk(&mut self, node: Handle, uid: u32) -> bool {
        if !users::display() || self.plugin.uid != users::primary_uid() || uid == self.plugin.uid {
            return false;
        }
        let Some(n) = self.wm.nodes.get_mut(&node).filter(|n| n.kind == crate::plugin::abi::NODE_SNAPSHOT) else { return false };
        n.desk = (uid != u32::MAX).then_some(uid);
        n.picture = None;
        self.needs_redraw = true;
        true
    }

    fn desks_pictured(&self) -> Vec<(Handle, u32, f32)> {
        if self.wm.owner != users::primary_uid() || self.plugin.uid != self.wm.owner {
            return Vec::new();
        }
        self.wm.nodes.iter().filter(|(_, n)| n.placed).filter_map(|(h, n)| Some((*h, n.desk?, n.rect.value()[2]))).collect()
    }

    /// Before a frame is composed: the pictures it needs, those that are due.
    pub fn desk_pictures_draw(&mut self) {
        if !users::display() || self.desk_away {
            return;
        }
        let nodes = self.desks_pictured();
        self.desk_pics.of.retain(|uid, _| nodes.iter().any(|(_, u, _)| u == uid));
        if nodes.is_empty() {
            return;
        }
        let Some(out) = self.primary_output().cloned() else { return };
        let scale = out.current_scale().fractional_scale() as f32;
        for (h, uid, w) in nodes {
            let due = match (self.desks.get_mut(&uid), self.desk_pics.of.get(&uid)) {
                (None, _) => {
                    self.desk_pics.of.remove(&uid);
                    false
                }
                (Some(_), None) => true,
                (Some(d), Some(p)) => d.changed && p.at.elapsed() >= EVERY,
            };
            if due {
                self.desk_picture_take(uid, &out);
            }
            let of = self.desk_pics.of.get(&uid).and_then(|p| {
                let l = p.levels.iter().rposition(|t| t.size().w as f32 >= w * scale).unwrap_or(0);
                Some((p.levels.get(l)?.clone(), p.serial * 8 + l as u64))
            });
            if let Some(n) = self.wm.nodes.get_mut(&h) {
                n.picture = of;
            }
        }
    }

    fn desk_picture_take(&mut self, uid: u32, out: &Output) {
        let mut pic = self.desk_pics.of.remove(&uid).unwrap_or_else(|| Picture {
            fx: Box::new(Fx::new(&crate::config::Config::default())),
            levels: Vec::new(),
            serial: 0,
            at: Instant::now(),
        });
        // Their layer surfaces in the place of ours (parked, they are on no output).
        let theirs: Vec<LayerSurface> =
            self.wm.parked.get(&uid).map(|p| p.layers.iter().filter(|(o, _)| o == out).map(|(_, l)| l.clone()).collect()).unwrap_or_default();
        let ours: Vec<LayerSurface> = layer_map_for_output(out).layers().cloned().collect();
        let trade = |from: &[LayerSurface], to: &[LayerSurface]| {
            let mut map = layer_map_for_output(out);
            from.iter().for_each(|l| map.unmap_layer(l));
            to.iter().for_each(|l| drop(map.map_layer(l)));
        };
        trade(&ours, &theirs);
        self.on_desk(uid, |s| {
            // What was moving as they left, and since: where it was going.
            for _ in 0..60 {
                if !s.wm.tick(0.05) {
                    break;
                }
            }
            s.lock_tick(Instant::now());
            s.plugin_animation_events();
            s.plugin_paint_canvases();
            s.desk_picture_compose(&mut pic, out);
            // Its programs draw on, at this pace.
            s.send_desk_frames(out);
        });
        trade(&theirs, &ours);
        pic.at = Instant::now();
        pic.serial += 1;
        self.desk_pics.of.insert(uid, pic);
        if let Some(d) = self.desks.get_mut(&uid) {
            d.changed = false;
        }
    }

    /// The desk in place, as large as the screen, and its halves.
    fn desk_picture_compose(&mut self, pic: &mut Picture, out: &Output) {
        let geo = self.output_geometry(out);
        let State { backend, fx, wm, cursors, plugin, .. } = self;
        let Some(renderer) = backend.renderer() else { return };
        let input = FrameInput {
            output: out,
            output_geo: geo,
            primary: true,
            pointer: (0.0, 0.0).into(),
            cursor: &CursorImageStatus::Hidden,
            dnd: None,
            compose_fn: plugin.compose_fn(),
            cursor_only: false,
        };
        let elements = render::compose_apart(renderer, fx, &mut pic.fx, wm, cursors, input);
        render::picture_levels(renderer, out, &elements, &mut pic.levels);
    }

    /// A desk on the page changed: a frame, when its picture is due.
    pub fn desk_pictures_wake(&mut self) {
        if self.desk_pics.waking || self.desk_pics.of.is_empty() {
            return;
        }
        let wait = self.desk_pics.of.iter().filter(|(uid, _)| self.desks.get(uid).is_some_and(|d| d.changed)).map(|(_, p)| EVERY.saturating_sub(p.at.elapsed())).min();
        let Some(wait) = wait else { return };
        self.desk_pics.waking = self
            .loop_handle
            .insert_source(Timer::from_duration(wait), |_, _, s: &mut State| {
                s.desk_pics.waking = false;
                s.needs_redraw = true;
                TimeoutAction::Drop
            })
            .is_ok();
    }
}
