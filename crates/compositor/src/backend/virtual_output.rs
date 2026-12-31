//! Virtual outputs: monitors with no screen, made over the IPC
//! (`create_virtual_output` / `remove_virtual_output`; `msg output create`)
//! on any backend, next to real monitors. Each is drawn offscreen by the
//! same renderer at its own refresh; clients, the plugin and the Settings see
//! an ordinary output, and screencopy / a screen share reads it back. For
//! testing several monitors with one, and for streaming a display elsewhere.
//!
//! One comes by itself: the stand-in (`STAND_IN`), while the session would
//! have no output at all (no monitor at start, or the last one unplugged), so
//! the desktop has somewhere to be and can be streamed. It takes the size and
//! scale of the main monitor that went, so nothing on it moves, and goes
//! when a real one comes.
//! Who may capture one is decided as for any output (users::capture_mode).

use std::time::{Duration, Instant};

use smithay::backend::allocator::Fourcc;
use smithay::backend::renderer::damage::OutputDamageTracker;
use smithay::backend::renderer::gles::{GlesRenderer, GlesTexture};
use smithay::backend::renderer::{Bind, Offscreen};
use smithay::input::pointer::CursorImageStatus;
use smithay::output::{Mode, Output, PhysicalProperties, Scale, Subpixel};
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::reexports::wayland_server::backend::GlobalId;
use smithay::utils::{Size, Transform};

use crate::backend::Dirty;
use crate::render::{compose, FrameInput, CLEAR_COLOR};
use crate::state::{Backend, State};

/// The most there can be at once, and the longest side of one.
const MAX_OUTPUTS: usize = 8;
const MAX_SIDE: i32 = 8192;
const MAX_REFRESH_MHZ: i32 = 240_000;
const MAX_NAME: usize = 32;
/// The stand-in's name.
const STAND_IN: &str = "stand-in";

pub struct VirtualOutput {
    pub output: Output,
    pub target: GlesTexture,
    damage_tracker: OutputDamageTracker,
    global: Option<GlobalId>,
    /// What changed since its last frame.
    pub dirty: Dirty,
    /// Its refresh grid: when its last frame was due.
    pub last: Option<Instant>,
    /// A timer is set for its next frame (one at a time).
    timer: bool,
    stand_in: bool,
}

/// How the main monitor was set up last (the stand-in copies it).
#[derive(Clone, Copy)]
pub struct Setup {
    mode: Mode,
    scale: f64,
    transform: Transform,
}

/// The asked mode, checked; `refresh_mhz` <= 0: 60 Hz.
fn checked_mode(width: i32, height: i32, refresh_mhz: i32) -> Result<Mode, String> {
    if !(16..=MAX_SIDE).contains(&width) || !(16..=MAX_SIDE).contains(&height) {
        return Err(format!("invalid size {width}x{height}: each side 16 to {MAX_SIDE}"));
    }
    let refresh = if refresh_mhz <= 0 { 60_000 } else { refresh_mhz };
    if !(1_000..=MAX_REFRESH_MHZ).contains(&refresh) {
        return Err(format!("invalid refresh rate {refresh} mHz: 1000 to {MAX_REFRESH_MHZ}"));
    }
    Ok(Mode { size: (width, height).into(), refresh })
}

/// The new output's name: the asked one if it's fit and free, else (empty)
/// the first free "virtual-N". Case is ignored: the kernel's own virtual
/// connectors (vkms, virtual machines) are called "Virtual-N".
fn pick_name(asked: &str, taken: &[String]) -> Result<String, String> {
    let free = |n: &str| !taken.iter().any(|t| t.eq_ignore_ascii_case(n));
    if asked.is_empty() {
        return Ok((1..).map(|i| format!("virtual-{i}")).find(|n| free(n)).expect("unbounded"));
    }
    // The socket's line protocols split on spaces.
    if asked.len() > MAX_NAME || !asked.chars().all(|c| c.is_ascii_alphanumeric() || "-_.".contains(c)) {
        return Err(format!("invalid name {asked:?}: letters, digits, '-', '_', '.', at most {MAX_NAME}"));
    }
    if !free(asked) {
        return Err(format!("there is already a monitor called {asked}"));
    }
    Ok(asked.to_string())
}

/// The next point of the grid `last` is on: one interval later, or `now`
/// when that's long past (the output was idle).
fn step_grid(last: Option<Instant>, interval: Duration, now: Instant) -> Instant {
    match last.map(|l| l + interval) {
        Some(due) if now.saturating_duration_since(due) < interval => due,
        _ => now,
    }
}

fn make_target(renderer: &mut GlesRenderer, mode: Mode) -> Result<GlesTexture, String> {
    renderer
        .create_buffer(Fourcc::Abgr8888, Size::from((mode.size.w, mode.size.h)))
        .map_err(|e| format!("offscreen target {}x{}: {e:?}", mode.size.w, mode.size.h))
}

impl State {
    pub fn is_virtual_output(&self, output: &Output) -> bool {
        self.virtual_outputs.iter().any(|v| &v.output == output)
    }

    /// A new virtual output, in the layout at once; its name. `scale` unset:
    /// the one saved for that name, else the session's.
    pub fn create_virtual_output(&mut self, name: &str, width: i32, height: i32, refresh_mhz: i32, scale: Option<f64>) -> Result<String, String> {
        if self.virtual_outputs.len() >= MAX_OUTPUTS {
            return Err(format!("there are already {MAX_OUTPUTS} virtual outputs"));
        }
        let mode = checked_mode(width, height, refresh_mhz)?;
        let taken: Vec<String> = self.outputs.iter().map(|o| o.name()).collect();
        let name = pick_name(name, &taken)?;
        let persisted = crate::config::load_persisted_monitors();
        let saved = persisted.get(&name);
        let scale = scale
            .filter(|s| s.is_finite())
            .or_else(|| saved.and_then(|s| s.scale))
            .unwrap_or_else(|| self.config_scale())
            .clamp(0.5, 4.0);
        let transform = saved.and_then(|s| s.transform.as_deref()).and_then(crate::state::parse_transform).unwrap_or(Transform::Normal);
        self.add_virtual_output(&name, Setup { mode, scale, transform }, false)?;
        self.outputs_changed();
        Ok(name)
    }

    /// The stand-in comes when there's no output left, and goes when there's
    /// a real one. Called first thing by outputs_changed(): clients and the
    /// plugin see one output replaced by the other, never none.
    pub fn sync_stand_in(&mut self) {
        if self.outputs.is_empty() {
            let Setup { mode, scale, transform } = self.last_main.unwrap_or_else(|| Setup {
                mode: Mode { size: (1920, 1080).into(), refresh: 60_000 },
                scale: self.config_scale(),
                transform: Transform::Normal,
            });
            // Nobody sits at it: 60 Hz is plenty.
            let mode = Mode { refresh: mode.refresh.min(60_000), ..mode };
            tracing::info!("no monitor: a virtual output stands in");
            if let Err(err) = self.add_virtual_output(STAND_IN, Setup { mode, scale, transform }, true) {
                tracing::warn!("no output at all: {err}");
            }
        } else if self.outputs.iter().any(|o| !self.is_virtual_output(o)) {
            if let Some(i) = self.virtual_outputs.iter().position(|v| v.stand_in) {
                let v = self.virtual_outputs.remove(i);
                tracing::info!("a monitor is back: the stand-in goes");
                self.output_gone(&v.output, v.global);
            }
        }
    }

    /// Remembers the main monitor's setup, if it's a real one.
    pub fn remember_main(&mut self) {
        let Some(o) = self.primary_output().filter(|o| !self.is_virtual_output(o)) else { return };
        let Some(mode) = o.current_mode() else { return };
        self.last_main = Some(Setup { mode, scale: o.current_scale().fractional_scale(), transform: o.current_transform() });
    }

    /// The output itself; the caller calls outputs_changed().
    fn add_virtual_output(&mut self, name: &str, Setup { mode, scale, transform }: Setup, stand_in: bool) -> Result<(), String> {
        let renderer = self.backend.renderer().ok_or("no renderer yet")?;
        let target = make_target(renderer, mode)?;
        let output = Output::new(
            name.to_string(),
            PhysicalProperties { size: (0, 0).into(), subpixel: Subpixel::Unknown, make: "Stillwater".into(), model: "Virtual".into() },
        );
        output.change_current_state(Some(mode), Some(transform), Some(Scale::Fractional(scale)), Some((0, 0).into()));
        output.set_preferred(mode);
        let global = output.create_global::<State>(&self.display_handle);
        tracing::info!("virtual output {name}: {}x{}@{} scale {scale}", mode.size.w, mode.size.h, mode.refresh);
        self.virtual_outputs.push(VirtualOutput {
            damage_tracker: OutputDamageTracker::from_output(&output),
            output: output.clone(),
            target,
            global: Some(global),
            dirty: Dirty::Full,
            last: None,
            timer: false,
            stand_in,
        });
        self.outputs.push(output);
        Ok(())
    }

    /// Takes a virtual output away, as unplugging a monitor does.
    pub fn remove_virtual_output(&mut self, name: &str) -> Result<(), String> {
        let Some(i) = self.virtual_outputs.iter().position(|v| v.output.name().eq_ignore_ascii_case(name)) else {
            return Err(if self.outputs.iter().any(|o| o.name().eq_ignore_ascii_case(name)) {
                format!("{name} is a real monitor")
            } else {
                format!("unknown monitor: {name}")
            });
        };
        let v = self.virtual_outputs.remove(i);
        let removed_name = v.output.name();
        tracing::info!("virtual output {removed_name}: removed");
        // Don't leave a removed virtual output marked primary so recreating it
        // later won't steal primary back from a real monitor.
        let mut persisted = crate::config::load_persisted_monitors();
        if let Some(entry) = persisted.get_mut(&removed_name) {
            if entry.primary.take().is_some() {
                crate::config::save_persisted_monitors(&persisted);
            }
        }
        self.output_gone(&v.output, v.global);
        self.outputs_changed();
        Ok(())
    }

    /// Any size goes; None: `name` isn't a virtual output.
    pub fn virtual_set_mode(&mut self, name: &str, width: i32, height: i32, refresh_mhz: i32) -> Option<Result<Mode, String>> {
        let State { virtual_outputs, backend, .. } = self;
        let v = virtual_outputs.iter_mut().find(|v| v.output.name() == name)?;
        let current = v.output.current_mode();
        let refresh = if refresh_mhz > 0 { refresh_mhz } else { current.map_or(0, |m| m.refresh) };
        Some(checked_mode(width, height, refresh).and_then(|mode| {
            if current.map(|m| m.size) != Some(mode.size) {
                v.target = make_target(backend.renderer().ok_or("no renderer yet")?, mode)?;
                v.damage_tracker = OutputDamageTracker::from_output(&v.output);
            }
            v.output.change_current_state(Some(mode), None, None, None);
            v.output.set_preferred(mode);
            v.dirty = Dirty::Full;
            Ok(mode)
        }))
    }

    /// Something changed on screen: every virtual output owes a frame.
    pub fn virtual_mark(&mut self, what: Dirty) {
        for v in &mut self.virtual_outputs {
            v.dirty = v.dirty.max(what);
        }
    }

    /// Draws the virtual outputs that owe a frame and whose time has come;
    /// a timer wakes the loop for those whose time hasn't.
    pub fn virtual_render(&mut self) {
        let now = Instant::now();
        for i in 0..self.virtual_outputs.len() {
            let v = &mut self.virtual_outputs[i];
            // Switched off (output power): its frame is owed until it's back on.
            if v.dirty == Dirty::No || self.output_power.is_off(&v.output) {
                continue;
            }
            let interval = crate::clock::shortest(&v.output);
            if let Some(due) = v.last.map(|l| l + interval).filter(|due| *due > now) {
                if !v.timer {
                    v.timer = true;
                    self.arm_virtual_timer(self.virtual_outputs[i].output.clone(), due);
                }
                continue;
            }
            let due = step_grid(v.last, interval, now);
            v.last = Some(due);
            crate::clock::shown(&v.output, due);
            let what = std::mem::replace(&mut v.dirty, Dirty::No);
            self.virtual_render_one(i, what == Dirty::Cursor);
        }
    }

    fn arm_virtual_timer(&mut self, output: Output, due: Instant) {
        let _ = self.loop_handle.insert_source(Timer::from_deadline(due), move |_, _, state: &mut State| {
            if let Some(v) = state.virtual_outputs.iter_mut().find(|v| v.output == output) {
                v.timer = false;
            }
            if let Backend::Udev(_) = state.backend {
                // Steps the motions too: with no real monitor nothing else does.
                state.udev_render_if_needed();
            } else {
                state.virtual_render();
            }
            TimeoutAction::Drop
        });
    }

    fn virtual_render_one(&mut self, i: usize, cursor_only: bool) {
        let _at = crate::crash::drawing();
        self.plugin_paint_canvases();
        let t0 = Instant::now();
        let output = self.virtual_outputs[i].output.clone();
        let output_geo = self.output_geometry(&output);
        let primary = self.primary_output() == Some(&output);
        let pointer = self.pointer.current_location();
        let now: Duration = self.clock.now().into();
        let hidden = CursorImageStatus::Hidden;
        let State { backend, virtual_outputs, fx, wm, cursors, cursor_status, cursor_hidden, cursor_named, dnd_icon, pointer_lock, screencopy, luminance, plugin, .. } = self;
        let cursor_status = if pointer_lock.is_some() || *cursor_hidden { &hidden } else { cursor_named.as_ref().unwrap_or(&*cursor_status) };
        let Some(renderer) = backend.renderer() else { return };
        let v = &mut virtual_outputs[i];
        let compose_fn = plugin.compose_fn();
        let input = FrameInput { output: &output, output_geo, primary, pointer, cursor: cursor_status, dnd: dnd_icon.as_ref(), compose_fn, cursor_only };
        let elements = compose(renderer, fx, wm, cursors, input);
        let damaged = match renderer.bind(&mut v.target) {
            Ok(mut fb) => match v.damage_tracker.render_output(renderer, &mut fb, 1, &elements, CLEAR_COLOR) {
                Ok(res) => res.damage.is_some_and(|d| !d.is_empty()),
                Err(err) => {
                    tracing::warn!("virtual output {}: {err:?}", output.name());
                    false
                }
            },
            Err(err) => {
                tracing::warn!("virtual output {}: bind: {err:?}", output.name());
                false
            }
        };
        let redacted = crate::render::compose_redacted(renderer, fx, wm, cursors, input, screencopy.wants(&output, damaged, now));
        screencopy.serve(renderer, &output, redacted.as_ref().unwrap_or(&elements), damaged, now);
        if primary {
            luminance.sample(renderer, &output, &elements, wm.is_moving());
        }
        fx.keep_frame(&output, elements);
        if damaged {
            self.count_covered(&output, None);
            // The frame statistics are the main output's.
            self.post_frame(&output, if primary { t0.elapsed() } else { Duration::ZERO });
        } else {
            // At most once per refresh of ours: a client committing without
            // damage can't spin us.
            self.post_frame_waiters(&output);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn modes_are_checked() {
        assert_eq!(checked_mode(1920, 1080, 0).unwrap().refresh, 60_000);
        assert_eq!(checked_mode(1920, 1080, 120_000).unwrap().refresh, 120_000);
        for (w, h, r) in [(0, 1080, 0), (-1, 1080, 0), (1920, MAX_SIDE + 1, 0), (1920, 1080, 10), (1920, 1080, 1_000_000)] {
            assert!(checked_mode(w, h, r).is_err(), "{w}x{h}@{r}");
        }
    }

    #[test]
    fn names_are_free_and_fit() {
        let taken = ["eDP-1".to_string(), "Virtual-1".into(), "tablet".into()];
        assert_eq!(pick_name("", &taken).unwrap(), "virtual-2");
        assert_eq!(pick_name("tv", &taken).unwrap(), "tv");
        assert!(pick_name("Tablet", &taken).is_err());
        assert!(pick_name("a b", &taken).is_err());
        assert!(pick_name("../x", &taken).is_err());
        assert!(pick_name(&"x".repeat(MAX_NAME + 1), &taken).is_err());
    }

    #[test]
    fn frames_keep_the_grid() {
        let iv = Duration::from_millis(10);
        let t0 = Instant::now();
        assert_eq!(step_grid(None, iv, t0), t0);
        // A little late: still on the grid.
        assert_eq!(step_grid(Some(t0), iv, t0 + Duration::from_millis(13)), t0 + iv);
        // Idle for long: a new grid from now.
        let late = t0 + Duration::from_secs(1);
        assert_eq!(step_grid(Some(t0), iv, late), late);
    }
}
