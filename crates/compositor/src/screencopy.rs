//! wlr-screencopy-unstable-v1 (v3): what grim, xdg-desktop-portal-wlr
//! (screenshots, screen sharing) and OBS's wlrobs ask a compositor for.
//! smithay 0.7 has no implementation, so this is one.
//!
//! A client asks for an output (or a region of it), gets told the buffer
//! it should bring (shm, and dmabuf for whole outputs), and copies. The
//! copy is served right after the output's next frame: the frame's own
//! elements are drawn again into the client's buffer (a dmabuf directly,
//! shm through an offscreen texture and a readback), with or without the
//! cursor as asked. `copy_with_damage` waits for a frame that changed
//! something; a plain `copy` asks for a frame.

use smithay::backend::allocator::Fourcc;
use smithay::backend::renderer::damage::OutputDamageTracker;
use smithay::backend::renderer::element::{Element, Kind};
use smithay::backend::renderer::gles::{GlesRenderer, GlesTexture};
use smithay::backend::renderer::{Bind, ExportMem, Offscreen};
use smithay::output::Output;
use smithay::reexports::wayland_protocols_wlr::screencopy::v1::server::{
    zwlr_screencopy_frame_v1::{self, ZwlrScreencopyFrameV1},
    zwlr_screencopy_manager_v1::{self, ZwlrScreencopyManagerV1},
};
use smithay::reexports::wayland_server::protocol::{wl_buffer::WlBuffer, wl_shm};
use smithay::reexports::wayland_server::{
    Client, DataInit, Dispatch, DisplayHandle, GlobalDispatch, New, Resource,
};
use smithay::utils::{Buffer, Physical, Rectangle, Scale, Size, Transform};

use crate::render::{OutputElement, CLEAR_COLOR};
use crate::state::State;

const VERSION: u32 = 3;

/// What a frame object is for, from its capture request.
#[derive(Debug, Clone)]
pub struct FrameInfo {
    pub output: Output,
    /// The region of the frame as the panel has it: a turned output's lies on its side, the client puts it upright (the protocol's way).
    pub region: Rectangle<i32, Physical>,
    pub cursor: bool,
    /// The whole output (dmabuf is offered only then).
    pub whole: bool,
}

/// A copy waiting for the next frame of its output.
pub struct Pending {
    pub frame: ZwlrScreencopyFrameV1,
    pub buffer: WlBuffer,
    pub info: FrameInfo,
    pub with_damage: bool,
    /// The capturing client's process (blanking is by process).
    pub pid: u32,
    /// Its account isn't on screen (users.rs): it gets gray.
    pub off_screen: bool,
    /// Its client is grant-only (the portal): gray unless the output was granted.
    pub grant_only: bool,
}

/// A source the person picked for a process (capture_grant).
#[derive(Debug, Clone, PartialEq, Eq, Hash)]
pub enum Grant {
    /// An output, by connector name.
    Output(String),
    /// A window, by id.
    Window(u64),
}

/// The plugin's output_capture(): served after its output's next frame.
pub struct PluginCopy {
    pub handle: crate::plugin::abi::Handle,
    pub output: Output,
    /// Output-local physical px.
    pub region: Rectangle<i32, Physical>,
    pub cursor: bool,
}

#[derive(Default)]
pub struct Screencopy {
    pub pending: Vec<Pending>,
    /// Processes whose captures get solid gray (the plugin's capture_blank).
    pub blank: std::collections::HashSet<u32>,
    /// The plugin's captures waiting for a frame, and the ones served (the
    /// picture, or None if it failed), for its output_captured().
    pub plugin_pending: Vec<PluginCopy>,
    pub plugin_done: Vec<(crate::plugin::abi::Handle, Option<crate::plugin::abi::MsCapture>)>,
    /// The plugin's recordings (record.rs): a frame after each output frame
    /// that changed something, at their rate.
    pub recordings: Vec<crate::record::Recording>,
    /// What each grant-only process may capture (capture_grant).
    pub grants: std::collections::HashMap<u32, std::collections::HashSet<Grant>>,
    /// Windows hidden from captures (Wm::capture_hidden, kept in step): a
    /// window source of one is gray. In an output they are redacted before
    /// serve() sees the frame (render::compose_redacted).
    pub hidden: std::collections::HashSet<u64>,
    /// Outputs whose captures take the next frame even if the screen didn't
    /// change: what is hidden did.
    force: std::collections::HashSet<String>,
    /// ext-image-copy-capture (image_capture.rs).
    pub ext: crate::image_capture::ImageCapture,
    /// The account on screen (wm.owner, kept in step by State): others get gray.
    pub owner: u32,
    /// The scale windows are captured at (the primary output's).
    pub window_scale: f64,
    /// The primary output's name: window captures are served after its frames.
    pub primary_name: Option<String>,
}

/// What a blanked capture gets instead of the screen.
const BLANK_GRAY: [f32; 4] = [0.5, 0.5, 0.5, 1.0];

impl Screencopy {
    pub fn new(dh: &DisplayHandle) -> Screencopy {
        dh.create_global::<State, ZwlrScreencopyManagerV1, _>(VERSION, ());
        crate::image_capture::create_globals(dh);
        Screencopy { owner: crate::users::primary_uid(), window_scale: 1.0, ..Default::default() }
    }

    pub fn granted(&self, pid: u32, g: &Grant) -> bool {
        self.grants.get(&pid).is_some_and(|s| s.contains(g))
    }

    /// Grants or takes back a source; taking back stops that process's
    /// ext sessions of it.
    pub fn set_grant(&mut self, pid: u32, g: Grant, on: bool) {
        if on {
            self.grants.entry(pid).or_default().insert(g);
            return;
        }
        if let Some(s) = self.grants.get_mut(&pid) {
            s.remove(&g);
            if s.is_empty() {
                self.grants.remove(&pid);
            }
        }
        self.ext.stop_where(|d| {
            d.pid == pid
                && match (&d.source, &g) {
                    (crate::image_capture::Source::Output(o), Grant::Output(n)) => &o.name() == n,
                    (crate::image_capture::Source::Window(id, _), Grant::Window(w)) => id == w,
                    _ => false,
                }
        });
    }

    /// The hidden windows changed: every capture gets a new picture.
    pub fn set_hidden<'a>(&mut self, hidden: &std::collections::HashSet<u64>, outputs: impl Iterator<Item = &'a Output>) {
        self.hidden.clone_from(hidden);
        self.force.extend(outputs.map(|o| o.name()));
    }

    /// Whether serve() would read `output`'s frame back now.
    pub fn wants(&self, output: &Output, damaged: bool, now: std::time::Duration) -> bool {
        let damaged = damaged || self.force.contains(&output.name());
        self.pending.iter().any(|p| &p.info.output == output && (damaged || !p.with_damage))
            || self.plugin_pending.iter().any(|p| &p.output == output)
            || self.recordings.iter().any(|r| &r.output == output && !r.ended() && (damaged || r.owed || r.first_pending()) && r.due(now))
            || self.ext.waits_on(output)
    }

    /// An output went away: the copies waiting on its next frame fail.
    pub fn output_gone(&mut self, output: &Output) {
        self.ext.output_gone(output);
        self.force.remove(&output.name());
        self.pending.retain(|p| {
            let gone = &p.info.output == output;
            if gone && p.frame.is_alive() {
                p.frame.failed();
            }
            !gone
        });
        let done = &mut self.plugin_done;
        self.plugin_pending.retain(|p| {
            let gone = &p.output == output;
            if gone {
                done.push((p.handle, None));
            }
            !gone
        });
    }

    /// After `output`'s frame (drawn from `elements`, `damaged` if it
    /// changed anything): serves the copies waiting on it. `now` is the
    /// frame's time (the ready event's timestamp).
    pub fn serve(&mut self, renderer: &mut GlesRenderer, output: &Output, elements: &[OutputElement], damaged: bool, now: std::time::Duration) {
        let damaged = self.force.remove(&output.name()) || damaged;
        self.serve_plugin(renderer, output, elements, damaged, now);
        self.serve_ext(renderer, output, elements, damaged, now);
        if self.pending.is_empty() {
            return;
        }
        let (ready, rest): (Vec<Pending>, Vec<Pending>) = std::mem::take(&mut self.pending)
            .into_iter()
            .partition(|p| &p.info.output == output && (damaged || !p.with_damage));
        self.pending = rest;
        for p in ready {
            if !p.frame.is_alive() {
                continue;
            }
            let blank = p.off_screen || self.blank.contains(&p.pid) || (p.grant_only && !self.granted(p.pid, &Grant::Output(output.name())));
            let els: Vec<&OutputElement> = if blank {
                Vec::new()
            } else {
                elements.iter().filter(|e| p.info.cursor || e.kind() != Kind::Cursor).collect()
            };
            match copy_into(renderer, output, &els, &p, if blank { BLANK_GRAY } else { CLEAR_COLOR }) {
                Ok(()) => {
                    p.frame.flags(zwlr_screencopy_frame_v1::Flags::empty());
                    if p.with_damage {
                        let r = p.info.region;
                        p.frame.damage(0, 0, r.size.w as u32, r.size.h as u32);
                    }
                    let secs = now.as_secs();
                    p.frame.ready((secs >> 32) as u32, secs as u32, now.subsec_nanos());
                }
                Err(err) => {
                    tracing::warn!("screencopy failed: {err}");
                    p.frame.failed();
                }
            }
        }
    }
}

impl Screencopy {
    /// The plugin's captures of `output`: any frame serves them (no damage
    /// wait, never blanked: the compositor's own capture; hidden windows are
    /// redacted in it like in any other).
    fn serve_plugin(&mut self, renderer: &mut GlesRenderer, output: &Output, elements: &[OutputElement], damaged: bool, now: std::time::Duration) {
        for r in self.recordings.iter_mut().filter(|r| &r.output == output && !r.ended()) {
            // Nothing changed: the writer repeats the last frame. Too soon: owed, read back
            // once the rate allows (State::record_wake schedules the redraw).
            if !(damaged || r.owed || r.first_pending()) {
                continue;
            }
            if !r.due(now) {
                r.owed = true;
                continue;
            }
            let els: Vec<&OutputElement> = elements.iter().filter(|e| r.cursor || e.kind() != Kind::Cursor).collect();
            match render_readback(renderer, output, &els, r.region, CLEAR_COLOR) {
                Ok(px) => r.push(px, now),
                Err(err) => tracing::warn!("recording: frame failed: {err}"),
            }
        }
        if self.plugin_pending.is_empty() {
            return;
        }
        let (ready, rest): (Vec<PluginCopy>, Vec<PluginCopy>) =
            std::mem::take(&mut self.plugin_pending).into_iter().partition(|p| &p.output == output);
        self.plugin_pending = rest;
        let scale = output.current_scale().fractional_scale();
        for p in ready {
            let els: Vec<&OutputElement> = elements.iter().filter(|e| p.cursor || e.kind() != Kind::Cursor).collect();
            let cap = match render_readback(renderer, output, &els, p.region, CLEAR_COLOR) {
                Ok(px) => crate::plugin::capture_memfd(&px, p.region.size.w as usize, p.region.size.h as usize, scale),
                Err(err) => {
                    tracing::warn!("output_capture failed: {err}");
                    None
                }
            };
            self.plugin_done.push((p.handle, cap));
        }
    }

    /// The interface that asked leaves the screen: what isn't served by now failed.
    pub fn plugin_leave(&mut self) {
        self.plugin_done.extend(self.plugin_pending.drain(..).map(|p| (p.handle, None)));
    }

    /// The plugin unloaded: its requests go with it (served ones' fds closed).
    pub fn plugin_drop(&mut self) {
        self.plugin_pending.clear();
        for (_, cap) in self.plugin_done.drain(..) {
            if let Some(c) = cap {
                // Safety: our own memfd, never handed out.
                unsafe { libc::close(c.fd) };
            }
        }
    }
}

/// The output's size in physical px (as the frame is composed).
fn output_size(output: &Output) -> Size<i32, Physical> {
    output.current_mode().map(|m| output.current_transform().transform_size(m.size)).unwrap_or_default()
}

impl GlobalDispatch<ZwlrScreencopyManagerV1, ()> for State {
    fn bind(
        _state: &mut State,
        _dh: &DisplayHandle,
        _client: &Client,
        resource: New<ZwlrScreencopyManagerV1>,
        _data: &(),
        init: &mut DataInit<'_, State>,
    ) {
        init.init(resource, ());
    }

    /// Only the capture list's clients, never a sandboxed one (its portal
    /// captures, outside): users::capture_allowed.
    fn can_view(client: Client, _: &()) -> bool {
        crate::users::capture_allowed(&client)
    }
}

impl Dispatch<ZwlrScreencopyManagerV1, ()> for State {
    fn request(
        _state: &mut State,
        _client: &Client,
        _manager: &ZwlrScreencopyManagerV1,
        request: zwlr_screencopy_manager_v1::Request,
        _data: &(),
        _dh: &DisplayHandle,
        init: &mut DataInit<'_, State>,
    ) {
        use zwlr_screencopy_manager_v1::Request;
        let (frame, cursor, wl_output, logical) = match request {
            Request::CaptureOutput { frame, overlay_cursor, output } => (frame, overlay_cursor != 0, output, None),
            Request::CaptureOutputRegion { frame, overlay_cursor, output, x, y, width, height } => {
                (frame, overlay_cursor != 0, output, Some((x, y, width, height)))
            }
            Request::Destroy => return,
            _ => return,
        };
        let Some(output) = Output::from_resource(&wl_output) else {
            let f = init.init(frame, None);
            f.failed();
            return;
        };
        let full = output_size(&output);
        let scale = output.current_scale().fractional_scale();
        let region = match logical {
            None => Rectangle::from_size(full),
            Some((x, y, w, h)) => {
                let r = Rectangle::<f64, smithay::utils::Logical>::new((x as f64, y as f64).into(), (w as f64, h as f64).into())
                    .to_physical(scale)
                    .to_i32_round();
                r.intersection(Rectangle::from_size(full)).unwrap_or_default()
            }
        };
        let whole = region == Rectangle::from_size(full);
        let region = output.current_transform().transform_rect_in(region, &full);
        let info = FrameInfo { output, region, cursor, whole };
        let f = init.init(frame, Some(info.clone()));
        if region.size.w <= 0 || region.size.h <= 0 {
            f.failed();
            return;
        }
        let (w, h) = (region.size.w as u32, region.size.h as u32);
        f.buffer(wl_shm::Format::Abgr8888, w, h, w * 4);
        if f.version() >= 3 {
            if whole {
                f.linux_dmabuf(Fourcc::Abgr8888 as u32, w, h);
            }
            f.buffer_done();
        }
    }
}

impl Dispatch<ZwlrScreencopyFrameV1, Option<FrameInfo>> for State {
    fn request(
        state: &mut State,
        client: &Client,
        frame: &ZwlrScreencopyFrameV1,
        request: zwlr_screencopy_frame_v1::Request,
        data: &Option<FrameInfo>,
        _dh: &DisplayHandle,
        _init: &mut DataInit<'_, State>,
    ) {
        use zwlr_screencopy_frame_v1::Request;
        let (buffer, with_damage) = match request {
            Request::Copy { buffer } => (buffer, false),
            Request::CopyWithDamage { buffer } => (buffer, true),
            Request::Destroy => {
                state.screencopy.pending.retain(|p| &p.frame != frame);
                return;
            }
            _ => return,
        };
        let Some(info) = data.clone() else {
            frame.failed();
            return;
        };
        // Its output went meanwhile: no frame of it will come.
        if !state.outputs.contains(&info.output) {
            frame.failed();
            return;
        }
        // Taken off the capture list since it bound the global: no more frames.
        if !crate::users::capture_allowed(client) {
            frame.failed();
            return;
        }
        if state.screencopy.pending.iter().any(|p| &p.frame == frame) {
            frame.post_error(zwlr_screencopy_frame_v1::Error::AlreadyUsed, "frame already copied");
            return;
        }
        if !buffer_fits(&buffer, &info) {
            frame.post_error(zwlr_screencopy_frame_v1::Error::InvalidBuffer, "buffer doesn't match the frame");
            return;
        }
        let pid = client.get_data::<crate::state::ClientState>().map(|c| c.pid).unwrap_or(0);
        state.plugin_capture_frame(client, pid, &info.output, info.cursor);
        let off_screen = crate::users::client_uid(client) != state.wm.owner;
        let grant_only = crate::users::capture_mode(client) == Some(crate::users::CaptureMode::Granted);
        state.screencopy.pending.push(Pending { frame: frame.clone(), buffer, info, with_damage, pid, off_screen, grant_only });
        if !with_damage {
            state.needs_redraw = true;
        }
    }

    fn destroyed(state: &mut State, _client: smithay::reexports::wayland_server::backend::ClientId, frame: &ZwlrScreencopyFrameV1, _data: &Option<FrameInfo>) {
        state.screencopy.pending.retain(|p| &p.frame != frame);
    }
}

/// The client's buffer is one of those the frame offered.
fn buffer_fits(buffer: &WlBuffer, info: &FrameInfo) -> bool {
    let (w, h) = (info.region.size.w, info.region.size.h);
    if let Ok(dmabuf) = smithay::wayland::dmabuf::get_dmabuf(buffer) {
        let s = smithay::backend::allocator::Buffer::size(dmabuf);
        return info.whole && s.w == w && s.h == h;
    }
    smithay::wayland::shm::with_buffer_contents(buffer, |_, _, d| {
        d.width == w && d.height == h && d.stride >= w * 4 && matches!(d.format, wl_shm::Format::Abgr8888 | wl_shm::Format::Xbgr8888)
    })
    .unwrap_or(false)
}

fn copy_into(renderer: &mut GlesRenderer, output: &Output, elements: &[&OutputElement], p: &Pending, clear: [f32; 4]) -> Result<(), String> {
    let scale = Scale::from(output.current_scale().fractional_scale());
    let region = p.info.region;
    let transform = output.current_transform();
    // A dmabuf: draw the frame straight into it.
    if let Ok(dmabuf) = smithay::wayland::dmabuf::get_dmabuf(&p.buffer) {
        let mut dmabuf = dmabuf.clone();
        let mut fb = renderer.bind(&mut dmabuf).map_err(|e| format!("bind dmabuf: {e:?}"))?;
        let mode = output.current_mode().map(|m| m.size).unwrap_or_default();
        let mut dt = OutputDamageTracker::new(mode, scale, transform);
        dt.render_output(renderer, &mut fb, 0, elements, clear).map_err(|e| format!("render: {e:?}"))?;
        return Ok(());
    }
    // shm: draw it offscreen, read the region back, copy row by row.
    let pixels = readback_as(renderer, output, elements, region, clear, transform)?;
    let (w, h) = (region.size.w as usize, region.size.h as usize);
    smithay::wayland::shm::with_buffer_contents_mut(&p.buffer, |ptr, len, d| {
        let stride = d.stride as usize;
        let base = d.offset as usize;
        if base + stride * (h - 1) + w * 4 > len || pixels.len() < w * h * 4 {
            return Err("buffer too small".to_string());
        }
        for row in 0..h {
            // Safety: bounds checked above; the pool is mapped writable.
            unsafe {
                std::ptr::copy_nonoverlapping(pixels[row * w * 4..].as_ptr(), ptr.add(base + row * stride), w * 4);
            }
        }
        Ok(())
    })
    .map_err(|e| format!("shm: {e:?}"))?
}

/// The frame's `elements` drawn offscreen at the output's size, `region`
/// (output-local physical px) read back: rows top first, w*4 bytes each,
/// ABGR8888 premultiplied.
pub(crate) fn render_readback(renderer: &mut GlesRenderer, output: &Output, elements: &[&OutputElement], region: Rectangle<i32, Physical>, clear: [f32; 4]) -> Result<Vec<u8>, String> {
    readback_as(renderer, output, elements, region, clear, Transform::Normal)
}

/// The same with the frame turned by `transform`, `region` in it.
fn readback_as(renderer: &mut GlesRenderer, output: &Output, elements: &[&OutputElement], region: Rectangle<i32, Physical>, clear: [f32; 4], transform: Transform) -> Result<Vec<u8>, String> {
    let full = output_size(output);
    let shown = transform.invert().transform_size(full);
    let scale = Scale::from(output.current_scale().fractional_scale());
    let size: Size<i32, Buffer> = (shown.w, shown.h).into();
    let mut tex: GlesTexture = renderer.create_buffer(Fourcc::Abgr8888, size).map_err(|e| format!("offscreen: {e:?}"))?;
    let mapping = {
        let mut fb = renderer.bind(&mut tex).map_err(|e| format!("bind: {e:?}"))?;
        let mut dt = OutputDamageTracker::new(shown, scale, transform);
        dt.render_output(renderer, &mut fb, 0, elements, clear).map_err(|e| format!("render: {e:?}"))?;
        let r = Rectangle::<i32, Buffer>::new((region.loc.x, region.loc.y).into(), (region.size.w, region.size.h).into());
        renderer.copy_framebuffer(&fb, r, Fourcc::Abgr8888).map_err(|e| format!("readback: {e:?}"))?
    };
    let pixels = renderer.map_texture(&mapping).map_err(|e| format!("map: {e:?}"))?;
    Ok(pixels.to_vec())
}
