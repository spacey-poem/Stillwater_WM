//! Headless: no window, no screen. The frame is drawn offscreen on the GPU's
//! render node, at the output's refresh, exactly as it would be on a screen;
//! clients see an ordinary output and screencopy (grim) reads it back. For
//! running the shell and the plugin under test without touching the
//! desktop (`--headless`; size MYSHELL_CORE_HEADLESS=WxH, default 1280x800).
//! MYSHELL_CORE_HEADLESS_EXTRA=WxH[@scale][,WxH[@scale]...] adds extra
//! (virtual) outputs ("headless-2"...), for multi-monitor tests. With
//! MYSHELL_CORE_HEADLESS_SHOTS=DIR, creating DIR/shot saves every output's
//! last frame as DIR/<output>.png (and removes DIR/shot).
//! With MYSHELL_CORE_HEADLESS_UNPLUG=FILE, the main output is unplugged for
//! as long as FILE exists.
//! MYSHELL_CORE_HEADLESS_VRR: the main output can vary its refresh (vrr.rs):
//! a frame then comes as soon as there is something to show. _TEAR: it can
//! tear (tear.rs).

use std::time::{Duration, Instant};

use smithay::backend::allocator::gbm::GbmDevice;
use smithay::backend::allocator::Fourcc;
use smithay::backend::drm::{DrmDeviceFd, DrmNode};
use smithay::backend::egl::{EGLContext, EGLDisplay};
use smithay::backend::renderer::damage::OutputDamageTracker;
use smithay::backend::renderer::gles::{GlesRenderer, GlesTexture};
use smithay::backend::renderer::element::RenderElement;
use smithay::backend::renderer::{Bind, ExportMem, ImportDma, ImportMemWl, Offscreen};
use smithay::input::pointer::CursorImageStatus;
use smithay::output::{Mode, Output, PhysicalProperties, Scale, Subpixel};
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::reexports::calloop::EventLoop;
use smithay::reexports::rustix::fs::OFlags;
use smithay::reexports::wayland_server::backend::GlobalId;
use smithay::utils::{Buffer, DeviceFd, Rectangle, Size, Transform};
use smithay::wayland::dmabuf::DmabufFeedbackBuilder;

use crate::render::{compose, FrameInput, OutputElement, CLEAR_COLOR};
use crate::backend::Dirty;
use crate::state::{Backend, State};

pub struct HeadlessData {
    pub renderer: GlesRenderer,
    pub output: Output,
    pub target: GlesTexture,
    damage_tracker: OutputDamageTracker,
    global: Option<GlobalId>,
}

/// MYSHELL_CORE_HEADLESS_EXTRA: "WxH[@scale]" items, comma separated.
fn headless_extra() -> Vec<(i32, i32, Option<f64>)> {
    let Some(s) = stillwater_common::ipc::env_var("HEADLESS_EXTRA") else { return Vec::new() };
    s.split(',')
        .filter_map(|item| {
            let (size, scale) = match item.split_once('@') {
                Some((a, b)) => (a, b.trim().parse::<f64>().ok()),
                None => (item, None),
            };
            let (w, h) = size.split_once('x')?;
            let (w, h): (i32, i32) = (w.trim().parse().ok()?, h.trim().parse().ok()?);
            (w > 0 && h > 0).then_some((w, h, scale))
        })
        .collect()
}

fn headless_size() -> (i32, i32) {
    stillwater_common::ipc::env_var("HEADLESS")
        .and_then(|s| {
            let (w, h) = s.split_once('x')?;
            Some((w.trim().parse().ok()?, h.trim().parse().ok()?))
        })
        .filter(|(w, h): &(i32, i32)| *w > 0 && *h > 0)
        .unwrap_or((1280, 800))
}

pub fn init(event_loop: &mut EventLoop<'static, State>, state: &mut State) -> anyhow::Result<()> {
    let path = std::fs::read_dir("/dev/dri")?
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.file_name().is_some_and(|n| n.to_string_lossy().starts_with("renderD")))
        .min()
        .ok_or_else(|| anyhow::anyhow!("no render node in /dev/dri"))?;
    let fd = smithay::reexports::rustix::fs::open(&path, OFlags::RDWR | OFlags::CLOEXEC, smithay::reexports::rustix::fs::Mode::empty())
        .map_err(|e| anyhow::anyhow!("open {}: {e}", path.display()))?;
    let fd = DrmDeviceFd::new(DeviceFd::from(fd));
    let node = DrmNode::from_file(&fd).ok();
    let sync_fd = fd.clone();
    let gbm = GbmDevice::new(fd).map_err(|e| anyhow::anyhow!("gbm: {e}"))?;
    let display = unsafe { EGLDisplay::new(gbm) }.map_err(|e| anyhow::anyhow!("egl display: {e}"))?;
    let context = EGLContext::new(&display).map_err(|e| anyhow::anyhow!("egl context: {e}"))?;
    let mut renderer = unsafe { GlesRenderer::new(context) }.map_err(|e| anyhow::anyhow!("gles: {e}"))?;
    tracing::info!("headless on {}", path.display());

    let (w, h) = headless_size();
    let mode = Mode { size: (w, h).into(), refresh: 60_000 };
    let output = Output::new(
        "headless".to_string(),
        PhysicalProperties { size: (0, 0).into(), subpixel: Subpixel::Unknown, make: "MyShell".into(), model: "Headless".into() },
    );
    let output_global = output.create_global::<State>(&state.display_handle);
    let scale = state.config_scale();
    output.change_current_state(Some(mode), Some(Transform::Normal), Some(Scale::Fractional(scale)), Some((0, 0).into()));
    output.set_preferred(mode);

    let formats = renderer.dmabuf_formats();
    let global = match node.and_then(|n| DmabufFeedbackBuilder::new(n.dev_id(), formats.clone()).build().ok()) {
        Some(feedback) => state.dmabuf_state.create_global_with_default_feedback::<State>(&state.display_handle, &feedback),
        None => state.dmabuf_state.create_global::<State>(&state.display_handle, formats),
    };
    state.dmabuf_global = Some(global);
    // Explicit sync (linux-drm-syncobj-v1) on the first device that can wait on syncobjs.
    if state.syncobj_state.is_none() && smithay::wayland::drm_syncobj::supports_syncobj_eventfd(&sync_fd) {
        state.syncobj_state = Some(smithay::wayland::drm_syncobj::DrmSyncobjState::new::<State>(&state.display_handle, sync_fd));
        tracing::info!("explicit sync: linux-drm-syncobj-v1 on");
    }
    state.shm_state.update_formats(renderer.shm_formats());
    state.fx.init(&mut renderer);

    let target: GlesTexture = renderer
        .create_buffer(Fourcc::Abgr8888, Size::from((w, h)))
        .map_err(|e| anyhow::anyhow!("offscreen target: {e:?}"))?;
    state.vrr_found(&output, crate::vrr::fake_can(), true);
    state.tear_found(&output, crate::tear::fake_can());
    state.outputs.push(output.clone());
    let damage_tracker = OutputDamageTracker::from_output(&output);
    state.backend = Backend::Headless(HeadlessData { renderer, output, target, damage_tracker, global: Some(output_global) });
    state.outputs_changed();
    for (i, (w, h, extra_scale)) in headless_extra().into_iter().enumerate() {
        let name = format!("headless-{}", i + 2);
        let saved = crate::config::load_persisted_monitors().get(&name).and_then(|m| m.scale);
        state.create_virtual_output(&name, w, h, 0, saved.or(extra_scale)).map_err(|e| anyhow::anyhow!("{name}: {e}"))?;
    }

    let mut deadline = Instant::now() + state.frame_interval();
    event_loop
        .handle()
        .insert_source(Timer::from_deadline(deadline), move |_, _, state: &mut State| {
            state.headless_render();
            // (Variable refresh: looked at each ms, like a page flip that waits for its picture.)
            deadline += if state.headless_at_once() { Duration::from_millis(1) } else { state.frame_interval() };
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
    /// Whether the made-up monitor shows a picture when it comes, not at a fixed rate.
    fn headless_at_once(&self) -> bool {
        let Backend::Headless(hd) = &self.backend else { return false };
        self.vrr.get(&hd.output.name()).is_some_and(|v| v.on) || self.tear_paced(&hd.output)
    }

    fn headless_render(&mut self) {
        let _at = crate::crash::drawing();
        self.tick_animations();
        self.headless_shots();
        if !self.headless_plugged() {
            if self.needs_redraw || self.cursor_moved {
                self.virtual_mark(if self.needs_redraw { Dirty::Full } else { Dirty::Cursor });
                self.cursor_moved = false;
                self.needs_redraw = self.fx.fading || self.wm.is_moving();
            }
            self.virtual_render();
            return;
        }
        if !self.needs_redraw && !self.cursor_moved {
            self.virtual_render();
            return;
        }
        self.vrr_sync();
        if let Backend::Headless(hd) = &self.backend {
            let output = hd.output.clone();
            let torn = self.tears(&output);
            let early = !torn && self.vrr.get(&output.name()).is_some_and(|v| v.on) && crate::clock::soonest(&output).is_some_and(|t| t > Instant::now());
            if early || self.vrr_hold(&output).is_some() {
                self.virtual_render();
                return;
            }
        }
        self.cursor_only_frame = !self.needs_redraw;
        self.virtual_mark(if self.cursor_only_frame { Dirty::Cursor } else { Dirty::Full });
        self.cursor_moved = false;
        // A glass source switch still fading wants the next frame too.
        self.needs_redraw = self.fx.fading;
        self.plugin_paint_canvases();
        let t0 = Instant::now();
        let Backend::Headless(hd) = &self.backend else { return };
        let output = hd.output.clone();
        let output_geo = self.output_geometry(&output);
        let primary = self.primary_output() == Some(&output);
        let pointer = self.pointer.current_location();
        let now: std::time::Duration = self.clock.now().into();
        let hidden = CursorImageStatus::Hidden;
        let cursor_only = self.cursor_only_frame;
        let torn = self.tears(&output);
        let State { backend, fx, wm, cursors, cursor_status, cursor_hidden, cursor_named, dnd_icon, pointer_lock, screencopy, luminance, plugin, .. } = self;
        let cursor_status = if pointer_lock.is_some() || *cursor_hidden { &hidden } else { cursor_named.as_ref().unwrap_or(&*cursor_status) };
        let Backend::Headless(hd) = backend else { return };
        let compose_fn = plugin.compose_fn();
        let input = FrameInput { output: &output, output_geo, primary, pointer, cursor: cursor_status, dnd: dnd_icon.as_ref(), compose_fn, cursor_only };
        let _ = hd.renderer.with_context(|_| crate::render::gputime::frame_begin());
        let elements = compose(&mut hd.renderer, fx, wm, cursors, input);
        let _ = hd.renderer.with_context(|_| crate::render::gputime::stage(crate::render::gputime::Bucket::Effects));
        let t_compose = t0.elapsed();
        let target_size = smithay::backend::renderer::Texture::size(&hd.target);
        let damaged = match hd.renderer.bind(&mut hd.target) {
            Ok(mut fb) if crate::render::drawstats::on() => {
                let counted: Vec<_> = elements.iter().map(crate::render::drawstats::Counted::new).collect();
                match hd.damage_tracker.render_output(&mut hd.renderer, &mut fb, 1, &counted, CLEAR_COLOR) {
                    Ok(res) => {
                        crate::render::drawstats::report(&counted, target_size.w as u64 * target_size.h as u64);
                        res.damage.is_some_and(|d| !d.is_empty())
                    }
                    Err(err) => {
                        tracing::warn!("headless render: {err:?}");
                        false
                    }
                }
            }
            Ok(mut fb) => match hd.damage_tracker.render_output(&mut hd.renderer, &mut fb, 1, &elements, CLEAR_COLOR) {
                Ok(res) => res.damage.is_some_and(|d| !d.is_empty()),
                Err(err) => {
                    tracing::warn!("headless render: {err:?}");
                    false
                }
            },
            Err(err) => {
                tracing::warn!("headless bind: {err:?}");
                false
            }
        };
        let _ = hd.renderer.with_context(|_| crate::render::gputime::stage(crate::render::gputime::Bucket::Render));
        let t_submit = t0.elapsed();
        if damaged && damage_check_on() {
            damage_check(&mut hd.renderer, &mut hd.target, &output, &elements);
        }
        let t_check = t0.elapsed() - t_submit;
        trace_frame(wm);
        if damaged {
            record_frame(&mut hd.renderer, &mut hd.target);
        }
        let redacted = crate::render::compose_redacted(&mut hd.renderer, fx, wm, cursors, input, screencopy.wants(&output, damaged, now));
        screencopy.serve(&mut hd.renderer, &output, redacted.as_ref().unwrap_or(&elements), damaged, now);
        if primary {
            luminance.sample(&mut hd.renderer, &output, &elements, wm.is_moving());
        }
        fx.keep_frame(&output, elements);
        let _ = hd.renderer.with_context(|_| {
            crate::render::gputime::stage(crate::render::gputime::Bucket::After);
            crate::render::gputime::frame_end(damaged);
        });
        self.stats.record_gpu(crate::render::gputime::take());
        if damaged {
            self.count_covered(&output, None);
            self.vrr_frame(&output, true);
            self.tear_shown(&output, torn);
            let gap = if torn { crate::clock::torn(&output, t0) } else { crate::clock::shown(&output, t0) };
            if let Some(gap) = gap.filter(|_| self.fx.cover(&output).is_some()) {
                self.stats.record_gap(gap);
            }
        }
        let cpu = t0.elapsed();
        if damaged {
            // The damage check's renders aren't the frame's.
            let after = cpu - t_submit - t_check;
            self.stats.record_stages(t_compose, t_submit - t_compose, after, self.fx.rim_time);
        } else {
            self.stats.record_idle_compose();
        }
        self.post_frame(&output, cpu);
        self.virtual_render();
        if self.wm.is_moving() {
            self.needs_redraw = true;
        }
    }

    /// MYSHELL_CORE_HEADLESS_UNPLUG: unplugs or plugs in the main output as
    /// its file comes and goes; whether it's there.
    fn headless_plugged(&mut self) -> bool {
        crate::watchdog::test_stuck();
        let Some(file) = stillwater_common::ipc::env_var("HEADLESS_UNPLUG") else { return true };
        let want = !std::path::Path::new(&file).exists();
        let Backend::Headless(hd) = &mut self.backend else { return true };
        let output = hd.output.clone();
        if want == hd.global.is_some() {
            return want;
        }
        if want {
            hd.global = Some(output.create_global::<State>(&self.display_handle));
            hd.damage_tracker = OutputDamageTracker::from_output(&output);
            self.vrr_found(&output, crate::vrr::fake_can(), true);
            self.tear_found(&output, crate::tear::fake_can());
            self.outputs.push(output);
        } else {
            let global = hd.global.take();
            self.output_gone(&output, global);
        }
        self.outputs_changed();
        want
    }

    /// MYSHELL_CORE_HEADLESS_SHOTS=DIR and DIR/shot there: every output's
    /// last frame to DIR/<output>.png.
    fn headless_shots(&mut self) {
        let Some(dir) = stillwater_common::ipc::env_var("HEADLESS_SHOTS") else { return };
        let dir = std::path::PathBuf::from(dir);
        let trigger = dir.join("shot");
        if !trigger.exists() {
            return;
        }
        let _ = std::fs::remove_file(&trigger);
        let Backend::Headless(hd) = &mut self.backend else { return };
        let mut targets: Vec<(String, &mut GlesTexture)> = vec![(hd.output.name(), &mut hd.target)];
        for v in self.virtual_outputs.iter_mut() {
            targets.push((v.output.name(), &mut v.target));
        }
        for (name, t) in targets {
            let size = smithay::backend::renderer::Texture::size(&*t);
            let Ok(fb) = hd.renderer.bind(t) else { continue };
            let Ok(m) = hd.renderer.copy_framebuffer(&fb, Rectangle::from_size((size.w, size.h).into()), Fourcc::Abgr8888) else { continue };
            drop(fb);
            let Ok(px) = hd.renderer.map_texture(&m) else { continue };
            let path = dir.join(format!("{name}.png"));
            match image::RgbaImage::from_raw(size.w as u32, size.h as u32, px.to_vec()) {
                Some(img) => {
                    if let Err(err) = img.save(&path) {
                        tracing::warn!("headless shot {}: {err}", path.display());
                    }
                }
                None => tracing::warn!("headless shot {name}: bad size"),
            }
        }
    }
}

/// MYSHELL_CORE_HEADLESS_RECORD=DIR: while DIR/on exists every frame that
/// changed something goes to DIR/<ms>.rgb, every second pixel of every second
/// row (RGB bytes; DIR/size says "W H"): what a motion shows frame by frame,
/// which a screenshot tool is too slow to see (scripts/probe/drag_glass.sh).
fn record_frame(renderer: &mut GlesRenderer, target: &mut GlesTexture) {
    static DIR: std::sync::OnceLock<Option<std::path::PathBuf>> = std::sync::OnceLock::new();
    static START: std::sync::OnceLock<Instant> = std::sync::OnceLock::new();
    let Some(dir) = DIR.get_or_init(|| stillwater_common::ipc::env_var("HEADLESS_RECORD").map(Into::into)) else { return };
    let t = START.get_or_init(Instant::now).elapsed();
    if !dir.join("on").exists() {
        return;
    }
    let size = smithay::backend::renderer::Texture::size(&*target);
    let Ok(fb) = renderer.bind(target) else { return };
    let Ok(m) = renderer.copy_framebuffer(&fb, Rectangle::from_size((size.w, size.h).into()), Fourcc::Abgr8888) else { return };
    drop(fb);
    let Ok(px) = renderer.map_texture(&m) else { return };
    let row = size.w as usize * 4;
    let out: Vec<u8> = px.chunks_exact(row).step_by(2).flat_map(|r| r.chunks_exact(4).step_by(2).flat_map(|p| [p[0], p[1], p[2]])).collect();
    let _ = std::fs::write(dir.join("size"), format!("{} {}\n", (size.w + 1) / 2, (size.h + 1) / 2));
    if let Err(err) = std::fs::write(dir.join(format!("{:07}.rgb", t.as_millis())), out) {
        tracing::warn!("headless record: {err}");
    }
}

/// MYSHELL_CORE_HEADLESS_TRACE=FILE: a line of JSON for every frame drawn, with where each window of the
/// strip is on the screen in it, in px, whatever it is placed by (the camera, the screen, a spring half-way),
/// and the interface's nodes that are as wide as a window can be: what a flight does, without looking at
/// pixels (scripts/probe/window_flights.sh).
fn trace_frame(wm: &crate::wm::Wm) {
    use std::io::Write;
    static FILE: std::sync::OnceLock<Option<std::sync::Mutex<std::fs::File>>> = std::sync::OnceLock::new();
    static START: std::sync::OnceLock<Instant> = std::sync::OnceLock::new();
    let file = FILE.get_or_init(|| {
        let path = stillwater_common::ipc::env_var("HEADLESS_TRACE")?;
        std::fs::File::create(path).inspect_err(|e| tracing::warn!("headless trace: {e}")).ok().map(Into::into)
    });
    let Some(mut file) = file.as_ref().and_then(|f| f.lock().ok()) else { return };
    let seen = wm.visible_workspaces();
    let px = |r: [f32; 4]| r.map(|v| (v * 10.0).round() / 10.0);
    let windows: Vec<_> = wm
        .wins
        .iter()
        .filter(|w| w.visible() && w.output == 0)
        .filter_map(|w| {
            let (rect, alpha) = wm.window_screen_rect(w)?;
            let opacity = wm.items.get(&w.surface_id()).and_then(|p| p.opacity.as_ref()).map_or(1.0, |o| o.value);
            Some(serde_json::json!({
                "id": w.id, "app": w.app_id, "ws": w.ws, "fixed": w.screen_fixed, "rect": px(rect), "alpha": alpha * opacity,
                "drawn": wm.in_view(w, &seen), "full": w.fullscreen || w.maximized, "floating": w.floating,
                "minimized": w.minimized, "moving": w.animating(),
            }))
        })
        .collect();
    let nodes: Vec<_> = wm
        .nodes
        .iter()
        .filter(|(_, n)| n.placed && n.opacity.value > 0.02 && n.attach.is_none() && n.rect.value()[2] >= 200.0)
        .map(|(h, n)| serde_json::json!({ "node": h, "kind": n.kind, "rect": px(wm.map_space(n.space, n.rect.value())) }))
        .collect();
    let line = serde_json::json!({
        "ms": START.get_or_init(Instant::now).elapsed().as_millis() as u64, "camera": wm.camera.value, "to": wm.camera.target,
        "active": wm.active_ws, "count": wm.workspace_count(), "zoom": wm.zoom(), "down": wm.vertical, "windows": windows, "nodes": nodes,
    });
    let _ = writeln!(file, "{line}");
}

/// MYSHELL_DAMAGE_CHECK=1: every damaged frame is compared with a fresh
/// full render of the same elements, a warning naming the stale pixels'
/// box if they differ (an effect whose damage misses what it changed), and
/// that with one drawing everything (no opaque region hides anything: an
/// element claiming more than it covers). Costs two full renders and three
/// readbacks per frame: tests only.
fn damage_check_on() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("MYSHELL_DAMAGE_CHECK").is_some_and(|v| v != "0"))
}

fn damage_check(renderer: &mut GlesRenderer, target: &mut GlesTexture, output: &Output, elements: &[OutputElement]) {
    let Some(full) = output.current_mode().map(|m| m.size) else { return };
    let scale = smithay::utils::Scale::from(output.current_scale().fractional_scale());
    let read = |r: &mut GlesRenderer, t: &mut GlesTexture| -> Option<Vec<u8>> {
        let fb = r.bind(t).ok()?;
        let m = r.copy_framebuffer(&fb, Rectangle::from_size((full.w, full.h).into()), Fourcc::Abgr8888).ok()?;
        drop(fb);
        r.map_texture(&m).ok().map(|p| p.to_vec())
    };
    let Some(tracked) = read(renderer, target) else { return };
    fn render<E: RenderElement<GlesRenderer>>(r: &mut GlesRenderer, full: Size<i32, smithay::utils::Physical>, scale: smithay::utils::Scale<f64>, els: &[E]) -> Option<GlesTexture> {
        let mut t: GlesTexture = r.create_buffer(Fourcc::Abgr8888, Size::<i32, Buffer>::from((full.w, full.h))).ok()?;
        {
            let mut fb = r.bind(&mut t).ok()?;
            let mut dt = OutputDamageTracker::new(full, scale, Transform::Normal);
            dt.render_output(r, &mut fb, 0, els, CLEAR_COLOR).ok()?;
        }
        Some(t)
    }
    let opaque: Vec<(&'static str, i64)> = elements
        .iter()
        .map(|e| {
            let kind = match e {
                OutputElement::Clipped(_) => "clipped",
                OutputElement::Pixel(_) => "pixel",
                OutputElement::Surface(_) | OutputElement::Rescaled(_) => "surface",
                _ => "other",
            };
            (kind, smithay::backend::renderer::element::Element::opaque_regions(e, scale).iter().map(|r| r.size.w as i64 * r.size.h as i64).sum())
        })
        .filter(|(_, a)| *a > 0)
        .collect();
    tracing::debug!("damage check: opaque px {opaque:?}");
    let culled: Vec<Culled> = elements.iter().map(Culled).collect();
    let all: Vec<Unculled> = elements.iter().map(Unculled).collect();
    let Some(mut t) = render(renderer, full, scale, &culled) else { return };
    let Some(fresh) = read(renderer, &mut t) else { return };
    let Some(mut t) = render(renderer, full, scale, &all) else { return };
    let Some(whole) = read(renderer, &mut t) else { return };
    let diff = |a: &[u8], b: &[u8]| {
        let (mut n, mut x0, mut y0, mut x1, mut y1) = (0usize, i32::MAX, i32::MAX, 0, 0);
        for (i, (p, q)) in a.chunks_exact(4).zip(b.chunks_exact(4)).enumerate() {
            if p.iter().zip(q).any(|(u, v)| u.abs_diff(*v) > 2) {
                let (x, y) = (i as i32 % full.w, i as i32 / full.w);
                n += 1;
                (x0, y0, x1, y1) = (x0.min(x), y0.min(y), x1.max(x), y1.max(y));
            }
        }
        (n > 0).then(|| format!("{n} px in ({x0},{y0})-({x1},{y1})"))
    };
    if let Some(d) = diff(&tracked, &fresh) {
        tracing::warn!("damage check: stale {d}");
    }
    if let Some(d) = diff(&fresh, &whole) {
        tracing::warn!("damage check: opaque region hides what shows, {d}");
    }
}

/// The check's two views of an element: as it is, and with no opaque
/// region (everything under it drawn too).
struct Culled<'a>(&'a OutputElement);
struct Unculled<'a>(&'a OutputElement);

macro_rules! delegate_element {
    ($t:ident, $opaque:expr) => {
        impl smithay::backend::renderer::element::Element for $t<'_> {
            fn id(&self) -> &smithay::backend::renderer::element::Id {
                self.0.id()
            }
            fn current_commit(&self) -> smithay::backend::renderer::utils::CommitCounter {
                self.0.current_commit()
            }
            fn src(&self) -> Rectangle<f64, Buffer> {
                self.0.src()
            }
            fn geometry(&self, scale: smithay::utils::Scale<f64>) -> Rectangle<i32, smithay::utils::Physical> {
                self.0.geometry(scale)
            }
            fn transform(&self) -> Transform {
                self.0.transform()
            }
            fn opaque_regions(&self, scale: smithay::utils::Scale<f64>) -> smithay::backend::renderer::utils::OpaqueRegions<i32, smithay::utils::Physical> {
                let f: fn(&OutputElement, smithay::utils::Scale<f64>) -> _ = $opaque;
                f(self.0, scale)
            }
            fn alpha(&self) -> f32 {
                self.0.alpha()
            }
            fn kind(&self) -> smithay::backend::renderer::element::Kind {
                self.0.kind()
            }
        }
        impl smithay::backend::renderer::element::RenderElement<GlesRenderer> for $t<'_> {
            fn draw(
                &self,
                frame: &mut smithay::backend::renderer::gles::GlesFrame<'_, '_>,
                src: Rectangle<f64, Buffer>,
                dst: Rectangle<i32, smithay::utils::Physical>,
                damage: &[Rectangle<i32, smithay::utils::Physical>],
                opaque_regions: &[Rectangle<i32, smithay::utils::Physical>],
            ) -> Result<(), smithay::backend::renderer::gles::GlesError> {
                self.0.draw(frame, src, dst, damage, opaque_regions)
            }
        }
    };
}
delegate_element!(Culled, |e, s| e.opaque_regions(s));
delegate_element!(Unculled, |_, _| Default::default());
