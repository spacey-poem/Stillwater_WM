//! Nested: a window on the running desktop (Wayland or X11).

use std::time::Instant;

use smithay::backend::egl::EGLDevice;
use smithay::backend::renderer::damage::OutputDamageTracker;
use smithay::backend::renderer::gles::GlesRenderer;
use smithay::backend::renderer::{ImportDma, ImportMemWl};
use smithay::backend::winit::{self, WinitEvent, WinitGraphicsBackend};
use smithay::output::{Mode, Output, PhysicalProperties, Scale, Subpixel};
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::reexports::calloop::EventLoop;
use smithay::utils::Transform;
use smithay::wayland::dmabuf::DmabufFeedbackBuilder;
use smithay::input::pointer::CursorImageStatus;

use crate::render::{compose, FrameInput, CLEAR_COLOR};
use crate::backend::Dirty;
use crate::state::{Backend, State};

pub struct WinitData {
    pub backend: WinitGraphicsBackend<GlesRenderer>,
    pub output: Output,
    damage_tracker: OutputDamageTracker,
    full_redraw: u8,
}

pub fn init(event_loop: &mut EventLoop<'static, State>, state: &mut State) -> anyhow::Result<()> {
    let (mut backend, winit) = winit::init::<GlesRenderer>().map_err(|e| anyhow::anyhow!("winit init: {e}"))?;
    backend.window().set_title("MyShell (smithay core)");
    backend.window().set_cursor_visible(false);
    let size = backend.window_size();
    let mode = Mode { size, refresh: 60_000 };
    let output = Output::new(
        "winit".to_string(),
        PhysicalProperties { size: (0, 0).into(), subpixel: Subpixel::Unknown, make: "MyShell".into(), model: "Preview".into() },
    );
    let _global = output.create_global::<State>(&state.display_handle);
    let scale = state.config_scale();
    output.change_current_state(Some(mode), Some(Transform::Flipped180), Some(Scale::Fractional(scale)), Some((0, 0).into()));
    output.set_preferred(mode);

    // dmabuf, with feedback when the render node is known.
    let renderer = backend.renderer();
    let formats = renderer.dmabuf_formats();
    let node = EGLDevice::device_for_display(renderer.egl_context().display())
        .ok()
        .and_then(|d| d.try_get_render_node().ok().flatten());
    let global = match node.and_then(|n| DmabufFeedbackBuilder::new(n.dev_id(), formats.clone()).build().ok()) {
        Some(feedback) => state.dmabuf_state.create_global_with_default_feedback::<State>(&state.display_handle, &feedback),
        None => state.dmabuf_state.create_global::<State>(&state.display_handle, formats),
    };
    state.dmabuf_global = Some(global);
    state.shm_state.update_formats(renderer.shm_formats());
    state.fx.init(renderer);

    state.outputs.push(output.clone());
    let damage_tracker = OutputDamageTracker::from_output(&output);
    state.backend = Backend::Winit(WinitData { backend, output, damage_tracker, full_redraw: 2 });
    state.outputs_changed();

    event_loop
        .handle()
        .insert_source(winit, |event, _, state: &mut State| match event {
            WinitEvent::Resized { size, .. } => {
                if let Backend::Winit(w) = &mut state.backend {
                    let mode = Mode { size, refresh: 60_000 };
                    w.output.change_current_state(Some(mode), None, None, None);
                    w.output.set_preferred(mode);
                    w.full_redraw = 2;
                }
                state.outputs_changed();
            }
            WinitEvent::Input(event) => state.process_input_event(event),
            WinitEvent::Redraw => state.needs_redraw = true,
            WinitEvent::CloseRequested => state.loop_signal.stop(),
            WinitEvent::Focus(_) => {}
        })
        .map_err(|e| anyhow::anyhow!("winit source: {e}"))?;

    // Frame pacing: a frame clock at the output's refresh; frames are only
    // drawn when something changed or moves.
    let mut deadline = Instant::now() + state.frame_interval();
    event_loop
        .handle()
        .insert_source(Timer::from_deadline(deadline), move |_, _, state: &mut State| {
            state.winit_render();
            // A fixed cadence: a slow frame doesn't push every later one back.
            deadline += state.frame_interval();
            let now = Instant::now();
            if deadline < now {
                deadline = now;
            }
            TimeoutAction::ToInstant(deadline)
        })
        .map_err(|e| anyhow::anyhow!("timer: {e}"))?;
    Ok(())
}

impl State {
    pub fn config_scale(&self) -> f64 {
        stillwater_common::ipc::env_var("SCALE")
            .and_then(|s| s.parse::<f64>().ok())
            .or_else(crate::config::load_persisted_scale)
            .unwrap_or(self.config.scale)
            .clamp(0.5, 4.0)
    }

    fn winit_render(&mut self) {
        let _at = crate::crash::drawing();
        self.tick_animations();
        if !self.needs_redraw && !self.cursor_moved {
            self.virtual_render();
            return;
        }
        self.cursor_only_frame = !self.needs_redraw;
        self.virtual_mark(if self.cursor_only_frame { Dirty::Cursor } else { Dirty::Full });
        self.cursor_moved = false;
        // A glass source switch still fading wants the next frame too.
        self.needs_redraw = self.fx.fading;
        self.plugin_paint_canvases();
        let t0 = Instant::now();
        let output_geo;
        let output;
        {
            let Backend::Winit(w) = &self.backend else { return };
            output = w.output.clone();
            output_geo = self.output_geometry(&output);
        }
        let primary = self.primary_output() == Some(&output);
        let pointer = self.pointer.current_location();
        // A locked pointer is not drawn (no ghost cursor over a game).
        let hidden = CursorImageStatus::Hidden;
        let cursor_only = self.cursor_only_frame;
        let State { backend, fx, wm, cursors, cursor_status, cursor_hidden, cursor_named, dnd_icon, pointer_lock, plugin, .. } = self;
        let cursor_status = if pointer_lock.is_some() || *cursor_hidden { &hidden } else { cursor_named.as_ref().unwrap_or(&*cursor_status) };
        let Backend::Winit(data) = backend else { return };
        let age = if data.full_redraw > 0 {
            data.full_redraw -= 1;
            0
        } else {
            data.backend.buffer_age().unwrap_or(0)
        };
        let compose_fn = plugin.compose_fn();
        let input = FrameInput { output: &output, output_geo, primary, pointer, cursor: cursor_status, dnd: dnd_icon.as_ref(), compose_fn, cursor_only };
        let mut elements = Vec::new();
        let damage = match data.backend.bind() {
            Ok((renderer, mut fb)) => {
                elements = compose(renderer, fx, wm, cursors, input);
                match data.damage_tracker.render_output(renderer, &mut fb, age, &elements, CLEAR_COLOR) {
                    Ok(res) => res.damage.cloned(),
                    Err(err) => {
                        tracing::warn!("render failed: {err:?}");
                        None
                    }
                }
            }
            Err(err) => {
                tracing::warn!("bind failed: {err}");
                None
            }
        };
        let damaged = damage.as_ref().is_some_and(|d| !d.is_empty());
        if let Some(damage) = damage {
            if let Err(err) = data.backend.submit(Some(&damage)) {
                tracing::warn!("submit failed: {err}");
            }
        }
        // Screencopy after the frame went out (it binds other targets).
        let now: std::time::Duration = self.clock.now().into();
        let State { backend, fx, wm, cursors, cursor_status, cursor_hidden, cursor_named, pointer_lock, plugin, screencopy, .. } = self;
        let cursor_status = if pointer_lock.is_some() || *cursor_hidden { &hidden } else { cursor_named.as_ref().unwrap_or(&*cursor_status) };
        let input = FrameInput { output: &output, output_geo, primary, pointer, cursor: cursor_status, dnd: None, compose_fn: plugin.compose_fn(), cursor_only: false };
        if let Backend::Winit(data) = backend {
            let renderer = data.backend.renderer();
            let redacted = crate::render::compose_redacted(renderer, fx, wm, cursors, input, screencopy.wants(&output, damaged, now));
            screencopy.serve(renderer, &output, redacted.as_ref().unwrap_or(&elements), damaged, now);
        }
        self.fx.keep_frame(&output, elements);
        let cpu = t0.elapsed();
        self.post_frame(&output, cpu);
        self.virtual_render();
        // Keep drawing while something moves.
        if self.wm.animating_count() > 0 || self.wm.overview.value != self.wm.overview.target || self.wm.camera.value != self.wm.camera.target {
            self.needs_redraw = true;
        }
    }
}
