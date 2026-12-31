//! What the interface layer's scroll capture needs from the core (ABI
//! `window_damage`, `window_read`, `window_scroll`):
//!
//! - damage: for each watched window, the rectangles its clients said they
//!   redrew since the plugin last asked (window-local logical px). A hint
//!   only: the plugin measures what moved from the pixels;
//! - read: the window's pixels now, offscreen or not;
//! - scroll: a touchpad-style scroll sent to the surface under a point of
//!   the window, without moving the pointer.

use std::collections::HashMap;

use smithay::backend::renderer::utils::{CommitCounter, RendererSurfaceStateUserData};
use smithay::desktop::WindowSurfaceType;
use smithay::input::pointer::{AxisFrame, MotionEvent};
use smithay::backend::input::{Axis, AxisSource};
use smithay::reexports::wayland_server::backend::ObjectId;
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::reexports::wayland_server::Resource;
use smithay::desktop::{find_popup_root_surface, get_popup_toplevel_coords};
use smithay::utils::{Logical, Point, Rectangle, Size};
use smithay::wayland::compositor::{with_states, SubsurfaceCachedState};

use crate::state::{root_surface, State};

/// More than this many rectangles since the last read: one bounding box.
const MAX_RECTS: usize = 32;

#[derive(Default)]
pub struct WindowProbe {
    /// Watched windows → their damage since the last read.
    damage: HashMap<u64, Vec<Rectangle<i32, Logical>>>,
    /// Each seen surface's commit at its last damage read.
    last: HashMap<ObjectId, CommitCounter>,
}

impl WindowProbe {
    pub fn watches(&self, id: u64) -> bool {
        self.damage.contains_key(&id)
    }
}

fn add_rect(list: &mut Vec<Rectangle<i32, Logical>>, r: Rectangle<i32, Logical>) {
    if r.size.w <= 0 || r.size.h <= 0 {
        return;
    }
    list.push(r);
    if list.len() > MAX_RECTS {
        let all = list.iter().skip(1).fold(list[0], |a, b| a.merge(*b));
        list.clear();
        list.push(all);
    }
}

/// Where `surface` is in its root surface (the sum of subsurface positions).
fn offset_in_root(surface: &WlSurface) -> Point<i32, Logical> {
    let mut off = Point::default();
    let mut s = surface.clone();
    while let Some(parent) = smithay::wayland::compositor::get_parent(&s) {
        off += with_states(&s, |st| st.cached_state.get::<SubsurfaceCachedState>().current().location);
        s = parent;
    }
    off
}

impl State {
    /// After a commit's buffer was taken in (on_commit_buffer_handler): its
    /// damage, if its window is watched.
    pub(crate) fn probe_commit(&mut self, surface: &WlSurface) {
        if self.probe.damage.is_empty() {
            return;
        }
        let root = root_surface(surface);
        // A pop-up's drawing is its window's too: a menu that opens, lights up, unfolds.
        let popup = self.popups.find_popup(&root);
        let window = popup.as_ref().and_then(|p| find_popup_root_surface(p).ok()).unwrap_or(root);
        let Some(id) = self.wm.find_toplevel(&window) else { return };
        if !self.probe.watches(id) {
            return;
        }
        let Some(geo) = self.wm.get(id).map(|w| w.window.geometry()) else { return };
        let prev = self.probe.last.get(&surface.id()).copied();
        let got = with_states(surface, |st| {
            let data = st.data_map.get::<RendererSurfaceStateUserData>()?;
            let d = data.lock().unwrap();
            let now = d.current_commit();
            let (logical, surf) = (d.buffer_size()?, d.surface_size()?);
            let scale = d.buffer_scale().max(1);
            // Buffer px → surface px (a viewport may stretch it).
            let (bw, bh) = ((logical.w * scale).max(1) as f64, (logical.h * scale).max(1) as f64);
            let (sx, sy) = (surf.w as f64 / bw, surf.h as f64 / bh);
            // First sight: no older commit to compare with, so no damage.
            let rects: Vec<Rectangle<i32, Logical>> = match prev {
                None if popup.is_some() => vec![Rectangle::from_size(surf)],
                None => Vec::new(),
                Some(p) => d
                    .damage_since(Some(p))
                    .iter()
                    .map(|r| {
                        let x0 = (r.loc.x as f64 * sx).floor() as i32;
                        let y0 = (r.loc.y as f64 * sy).floor() as i32;
                        let x1 = ((r.loc.x + r.size.w) as f64 * sx).ceil() as i32;
                        let y1 = ((r.loc.y + r.size.h) as f64 * sy).ceil() as i32;
                        Rectangle::new((x0, y0).into(), Size::from((x1 - x0, y1 - y0)))
                    })
                    .collect(),
            };
            Some((now, rects))
        });
        let Some((now, rects)) = got else { return };
        self.probe.last.insert(surface.id(), now);
        let root_at = popup.as_ref().map_or(Point::default() - geo.loc, |p| get_popup_toplevel_coords(p) - p.geometry().loc);
        let off = offset_in_root(surface) + root_at;
        let list = self.probe.damage.get_mut(&id).unwrap();
        for mut r in rects {
            r.loc += off;
            add_rect(list, r);
        }
    }

    /// Takes a watched window's damage into `out` (as many as fit) and
    /// clears it; the first call starts watching (0 rects). `stop`: no
    /// longer watched. -1: no such window.
    pub fn probe_damage(&mut self, id: u64, out: &mut [Rectangle<i32, Logical>], stop: bool) -> i32 {
        if stop {
            self.probe.damage.remove(&id);
            if self.probe.damage.is_empty() {
                self.probe.last.clear();
            }
            return 0;
        }
        if self.wm.get(id).is_none() {
            self.probe.damage.remove(&id);
            return -1;
        }
        let list = self.probe.damage.entry(id).or_default();
        let mut taken = std::mem::take(list);
        if taken.len() > out.len() && !out.is_empty() {
            let all = taken.iter().skip(1).fold(taken[0], |a, b| a.merge(*b));
            taken = vec![all];
        }
        let n = taken.len().min(out.len());
        out[..n].copy_from_slice(&taken[..n]);
        n as i32
    }

    /// A window that went away is no longer watched.
    pub fn probe_forget(&mut self, id: u64) {
        self.probe.damage.remove(&id);
    }

    /// The window's pixels (RGBA, top row first) at `scale` (0: the main
    /// output's), with their size. `open`: with its pop-ups on it; the picture's top left, in the window's px, is the last.
    pub fn probe_read(&mut self, id: u64, scale: f64, open: bool) -> Option<(Vec<u8>, i32, i32, Point<i32, Logical>)> {
        use smithay::backend::allocator::Fourcc;
        use smithay::backend::renderer::{Bind, ExportMem, Texture};
        if self.wm.capture_hidden.contains(&id) {
            return None;
        }
        let w = self.wm.get(id)?;
        let surface = w.toplevel().wl_surface().clone();
        let geo = w.window.geometry();
        let scale = if scale > 0.0 && scale.is_finite() {
            scale.min(4.0)
        } else {
            self.primary_output().map(|o| o.current_scale().fractional_scale()).unwrap_or(1.0)
        };
        let renderer = self.backend.renderer()?;
        let (mut tex, area) = if open {
            crate::render::snapshot_open(renderer, &surface, geo, scale)?
        } else {
            (crate::render::snapshot(renderer, &surface, geo, scale)?, geo)
        };
        let size = tex.size();
        let mapping = {
            let fb = renderer.bind(&mut tex).ok()?;
            renderer.copy_framebuffer(&fb, Rectangle::from_size(size), Fourcc::Abgr8888).ok()?
        };
        let px = renderer.map_texture(&mapping).ok()?;
        Some((px.to_vec(), size.w, size.h, area.loc - geo.loc))
    }

    /// A finger scroll of (dx, dy) px to whatever surface of window `id` is
    /// at (x, y) (window-local logical px); `end`: the fingers lift after it
    /// (axis_stop). The pointer stays where it is: the surface is given
    /// pointer focus as if it were under it, and afterwards whatever is really
    /// under the pointer gets it back (`hold`: not yet, the next scroll of the
    /// stream follows; the one with `end` gives it back). False when the screen is locked, a
    /// button or drag holds the pointer, or nothing of the window is there.
    /// `apart`: without the seat, if the pointer is in another client's window (window_apart.rs).
    #[allow(clippy::too_many_arguments)]
    pub fn probe_scroll(&mut self, id: u64, x: f64, y: f64, dx: f64, dy: f64, end: bool, hold: bool, apart: bool) -> bool {
        if self.wm.locked || !x.is_finite() || !y.is_finite() || !dx.is_finite() || !dy.is_finite() {
            return false;
        }
        let Some(w) = self.wm.get(id) else { return false };
        let at = w.window.geometry().loc.to_f64() + Point::from((x, y));
        let Some((surface, sloc)) = w.window.surface_under(at, WindowSurfaceType::ALL) else { return false };
        if apart && self.apart_scroll(&surface, at - sloc.to_f64(), dx, dy, end) {
            return true;
        }
        if self.pointer.is_grabbed() {
            return false;
        }
        self.apart_meets(Some(&surface));
        let pointer = self.pointer.clone();
        let here = pointer.current_location();
        // The surface's origin placed so that the pointer is at `at` on it.
        let origin = here - (at - sloc.to_f64());
        let time = self.clock.now().as_millis() as u32;
        let serial = smithay::utils::SERIAL_COUNTER.next_serial();
        pointer.motion(self, Some((surface, origin)), &MotionEvent { location: here, serial, time });
        pointer.frame(self);
        let mut frame = AxisFrame::new(time).source(AxisSource::Finger);
        if dx != 0.0 {
            frame = frame.value(Axis::Horizontal, dx);
        }
        if dy != 0.0 {
            frame = frame.value(Axis::Vertical, dy);
        }
        pointer.axis(self, frame);
        pointer.frame(self);
        if end {
            let stop = AxisFrame::new(time).source(AxisSource::Finger).stop(Axis::Horizontal).stop(Axis::Vertical);
            pointer.axis(self, stop);
            pointer.frame(self);
        }
        if hold && !end {
            return true;
        }
        let under = self.surface_under(here);
        let serial = smithay::utils::SERIAL_COUNTER.next_serial();
        pointer.motion(self, under, &MotionEvent { location: here, serial, time });
        pointer.frame(self);
        self.needs_redraw = true;
        true
    }
}
