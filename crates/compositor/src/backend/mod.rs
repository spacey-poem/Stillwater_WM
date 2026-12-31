pub mod headless;
pub mod udev;
pub mod virtual_output;
pub mod winit;

use std::time::Duration;

use smithay::desktop::layer_map_for_output;
use smithay::desktop::utils::send_frames_surface_tree;
use smithay::input::pointer::CursorImageStatus;
use smithay::output::Output;
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::reexports::wayland_protocols::wp::presentation_time::server::wp_presentation_feedback;
use smithay::reexports::wayland_server::backend::GlobalId;
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::desktop::utils::OutputPresentationFeedback;

use crate::state::State;

/// What an output still has to draw. Kept per output: one with a frame in
/// flight when something changes draws it after its vblank.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Dirty {
    No,
    /// Only the pointer moved.
    Cursor,
    Full,
}

impl State {
    /// An output is gone (unplugged, or a virtual one removed): its layers
    /// close, its captures stop, its wl_output goes. The caller has taken it
    /// out of the backend and calls outputs_changed() after.
    pub fn output_gone(&mut self, output: &Output, global: Option<GlobalId>) {
        self.outputs.retain(|o| o != output);
        for l in layer_map_for_output(output).layers() {
            l.layer_surface().send_close();
        }
        // Its lock surface too: the next one (on the output that comes
        // instead) gets the keyboard, as the first one did.
        let had = self.wm.lock_surfaces.len();
        self.wm.lock_surfaces.retain(|(_, o)| o != output);
        self.wm.lock_leaving.retain(|(_, o)| o != output);
        if self.wm.lock_surfaces.len() != had {
            self.focus_changed_by_wm();
        }
        self.screencopy.output_gone(output);
        self.vrr.remove(&output.name());
        self.tear.remove(&output.name());
        self.fx.output_gone(&output.name());
        if let Some(global) = global {
            // Withdrawn now, destroyed later: a client that hadn't heard yet
            // may still bind it, and that must not be a protocol error.
            self.display_handle.disable_global::<State>(global.clone());
            let _ = self.loop_handle.insert_source(Timer::from_duration(Duration::from_secs(5)), move |_, _, state: &mut State| {
                state.display_handle.remove_global::<State>(global.clone());
                TimeoutAction::Drop
            });
        }
    }

    /// Takes the frame waiters `output` answers: those shown on it, and those
    /// on no output in particular (a popup, the pointer's picture).
    fn take_waiters(&mut self, output: &Output) -> Vec<WlSurface> {
        if self.outputs.len() <= 1 {
            return std::mem::take(&mut self.frame_waiters);
        }
        let all = std::mem::take(&mut self.frame_waiters);
        let (ours, rest) = all.into_iter().partition(|s| {
            let window = self.wm.find_toplevel(s).and_then(|id| self.wm.get(id)).and_then(|w| self.win_screen_output(w));
            let shown_on = window.or_else(|| {
                self.outputs.iter().find(|o| layer_map_for_output(o).layers().any(|l| l.wl_surface() == s)).cloned()
            });
            shown_on.is_none_or(|o| &o == output)
        });
        self.frame_waiters = rest;
        ours
    }

    /// After a frame went out: frame callbacks to everything on screen (and
    /// nothing hidden, so apps on other workspaces or tucked into the dock
    /// stop drawing), presentation feedback, and the stats.
    pub fn post_frame(&mut self, output: &Output, cpu: Duration) {
        self.lock_frame_done();
        let tells = self.tear_tells(output);
        let feedback = self.send_frames(output, None, tells);
        // A monitor's frame is seen at its vblank, which tells the programs; any other's now.
        if let Some(feedback) = self.udev_feedback_later(output, feedback) {
            self.presented_now(output, feedback);
        }
        self.take_waiters(output);

        self.stats.windows = self.wm.wins.iter().filter(|w| w.mapped).count() as u32;
        self.stats.animating = self.wm.animating_count();
        if !cpu.is_zero() {
            self.stats.record(cpu, self.fx.effects_time);
        }
        self.popups.cleanup();
    }

    /// What on the output is to draw on, some time after its last picture (tear.rs).
    pub fn tell_frames(&mut self, output: &Output) {
        let feedback = self.send_frames(output, None, true);
        self.presented_now(output, feedback);
    }

    /// A frame that drew nothing, answered at the next vblank's time (udev's
    /// idle timer): callbacks only to the surfaces whose own commit asked
    /// for it (frame_waiters) and are still on screen, so a client
    /// committing without damage doesn't stall, and everything else keeps
    /// the pace of real frames. Nothing if a real frame went out meanwhile.
    pub fn post_frame_waiters(&mut self, output: &Output) {
        self.lock_frame_done();
        let waiters = self.take_waiters(output);
        if waiters.is_empty() {
            return;
        }
        let feedback = self.send_frames(output, Some(&waiters), true);
        self.presented_now(output, feedback);
        self.popups.cleanup();
    }

    /// A frame of `output` drawn: if a full-screen window covers it, how it was shown (None: drawn).
    pub fn count_covered(&mut self, output: &Output, how: Option<crate::render::cover::Shown>) {
        use crate::render::cover::Shown;
        let Some(over) = self.fx.cover(output).map(|c| c.over) else { return };
        self.stats.record_shown(how.unwrap_or(if over > 0 { Shown::Over } else { Shown::Other }));
    }

    /// Frame callbacks to every on-screen surface, or (`only`) to those whose root is listed; returned:
    /// who wants to know when this frame is seen. Not `tells`: only that.
    fn send_frames(&mut self, output: &Output, only: Option<&[WlSurface]>, tells: bool) -> OutputPresentationFeedback {
        let wanted = |s: &WlSurface| only.is_none_or(|o| o.contains(s));
        let time = self.clock.now();
        let throttle = Some(Duration::from_secs(1));
        let visible = self.wm.visible_workspaces();
        let mut feedback = OutputPresentationFeedback::new(output);
        for w in &self.wm.wins {
            // Paced by the output it is shown on (an extra output's own, else the main one).
            let here = self.outputs.len() <= 1 || self.win_screen_output(w).as_ref() == Some(output);
            // Captured (image_capture.rs) off screen: paced by the main output.
            let seen = self.wm.on_screen(w, &visible) && !self.fx.window_covered(w.id);
            let captured = !seen && self.primary_output() == Some(output) && (self.screencopy.ext.captures_window(w.id) || self.probe.watches(w.id));
            if ((here && seen) || captured) && wanted(w.toplevel().wl_surface()) {
                if tells {
                    w.window.send_frame(output, time, throttle, |_, _| Some(output.clone()));
                }
                w.window.take_presentation_feedback(&mut feedback, |_, _| Some(output.clone()), |_, _| {
                    wp_presentation_feedback::Kind::Vsync
                });
            }
        }
        let map = layer_map_for_output(output);
        for l in map.layers().filter(|l| wanted(l.wl_surface())) {
            l.send_frame(output, time, throttle, |_, _| Some(output.clone()));
            l.take_presentation_feedback(&mut feedback, |_, _| Some(output.clone()), |_, _| wp_presentation_feedback::Kind::Vsync);
        }
        drop(map);
        let tree = |s: &WlSurface| {
            if wanted(s) {
                send_frames_surface_tree(s, output, time, throttle, |_, _| Some(output.clone()));
            }
        };
        for (l, o) in self.wm.lock_surfaces.iter().chain(&self.wm.lock_leaving) {
            if o == output {
                tree(l.wl_surface());
            }
        }
        for p in &self.wm.im_popups {
            tree(p.wl_surface());
        }
        if let CursorImageStatus::Surface(s) = &self.cursor_status {
            tree(s);
        }
        if let Some(icon) = &self.dnd_icon {
            tree(&icon.surface);
        }
        feedback
    }

    fn presented_now(&self, output: &Output, mut feedback: OutputPresentationFeedback) {
        feedback.presented(self.clock.now(), crate::clock::refresh(output), 0, wp_presentation_feedback::Kind::Vsync);
    }

    /// The desk in place is away and was drawn small (desk_pictures.rs): callbacks for what is on it.
    pub fn send_desk_frames(&mut self, output: &Output) {
        let feedback = self.send_frames(output, None, true);
        self.presented_now(output, feedback);
    }

    /// Once per event-loop iteration.
    pub fn on_loop_iteration(&mut self) {
        self.pointer_held = self.pointer.is_grabbed();
        log_resume();
        self.plugin_iteration();
        self.desks_iteration();
        self.plugin_luminance();
        self.sync_foreign_toplevels();
        self.screencopy.owner = self.wm.owner;
        self.screencopy.window_scale = self.primary_output().map(|o| o.current_scale().fractional_scale()).unwrap_or(1.0);
        self.screencopy.primary_name = self.primary_output().map(|o| o.name());
        self.check_pointer_lock();
        if !self.wm.locked {
            self.refresh_pointer_focus(false);
        }
        self.flush_ipc();
        if let Some(stats) = self.stats.poll() {
            self.ipc.broadcast(&stillwater_common::ipc::Event::Stats { stats });
        }
        // Before any frame below: one drawn now starts nothing twice.
        self.plugin_start_async_paints();
        if let crate::state::Backend::Udev(_) = self.backend {
            self.udev_render_if_needed();
        }
        let _ = self.display_handle.flush_clients();
    }
}

/// Logs a resume from system suspend: CLOCK_MONOTONIC stops while the
/// system sleeps and CLOCK_BOOTTIME doesn't, so their gap grows by the time
/// slept. (So a session log shows whether the core ran after a resume.)
fn log_resume() {
    use std::sync::atomic::{AtomicI64, Ordering};
    static SLEPT_MS: AtomicI64 = AtomicI64::new(-1);
    let ms = |clock| {
        let mut t = libc::timespec { tv_sec: 0, tv_nsec: 0 };
        unsafe { libc::clock_gettime(clock, &mut t) };
        t.tv_sec as i64 * 1000 + t.tv_nsec as i64 / 1_000_000
    };
    let slept = ms(libc::CLOCK_BOOTTIME) - ms(libc::CLOCK_MONOTONIC);
    let before = SLEPT_MS.swap(slept, Ordering::Relaxed);
    if before >= 0 && slept - before > 1000 {
        tracing::info!("resumed from system suspend (slept {:.1} s)", (slept - before) as f64 / 1000.0);
    }
}
