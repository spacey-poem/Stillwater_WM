//! ext-image-copy-capture-v1 with its two sources, outputs
//! (ext-output-image-capture-source) and windows
//! (ext-foreign-toplevel-image-capture-source): what xdg-desktop-portal-wlr
//! uses for screen sharing, and the only way it can share one window.
//! smithay 0.7 has neither, so this is one, beside screencopy.rs.
//!
//! Who sees these globals is users::capture_allowed (the capture list); a
//! grant-only client (the portal) gets pictures only of the sources the
//! person picked for it (Screencopy::grants), gray otherwise.
//!
//! A session announces its buffer constraints (shm only: ABGR/XBGR8888, the
//! source's physical size); each frame is served after an output frame:
//! - an output source after that output's next frame that changed
//!   something (the first one at once);
//! - a window source after any frame once the window's surface tree has
//!   committed since the last one (the first at once). The window is drawn
//!   alone (render::snapshot), so it is captured on a hidden workspace too,
//!   and it keeps getting frame callbacks while captured.
//! A source that changes size re-sends the constraints and fails the frame
//! (buffer_constraints), as the protocol says.

use std::sync::Mutex;

use smithay::backend::allocator::Fourcc;
use smithay::backend::renderer::element::{Element, Kind};
use smithay::backend::renderer::gles::GlesRenderer;
use smithay::backend::renderer::utils::{CommitCounter, RendererSurfaceStateUserData};
use smithay::backend::renderer::{Bind, ExportMem, Texture};
use smithay::desktop::Window;
use smithay::output::Output;
use smithay::reexports::wayland_protocols::ext::foreign_toplevel_list::v1::server::ext_foreign_toplevel_handle_v1::ExtForeignToplevelHandleV1;
use smithay::reexports::wayland_protocols::ext::image_capture_source::v1::server::{
    ext_foreign_toplevel_image_capture_source_manager_v1::{self, ExtForeignToplevelImageCaptureSourceManagerV1},
    ext_image_capture_source_v1::{self, ExtImageCaptureSourceV1},
    ext_output_image_capture_source_manager_v1::{self, ExtOutputImageCaptureSourceManagerV1},
};
use smithay::reexports::wayland_protocols::ext::image_copy_capture::v1::server::{
    ext_image_copy_capture_cursor_session_v1::{self, ExtImageCopyCaptureCursorSessionV1},
    ext_image_copy_capture_frame_v1::{self, ExtImageCopyCaptureFrameV1},
    ext_image_copy_capture_manager_v1::{self, ExtImageCopyCaptureManagerV1},
    ext_image_copy_capture_session_v1::{self, ExtImageCopyCaptureSessionV1},
};
use smithay::reexports::wayland_server::backend::ClientId;
use smithay::reexports::wayland_server::protocol::{wl_buffer::WlBuffer, wl_output, wl_shm};
use smithay::reexports::wayland_server::{Client, DataInit, Dispatch, DisplayHandle, GlobalDispatch, New, Resource};
use smithay::utils::{Physical, Rectangle, Size};
use smithay::wayland::compositor::{with_surface_tree_downward, TraversalAction};

use crate::render::{OutputElement, CLEAR_COLOR};
use crate::screencopy::{Grant, Screencopy};
use crate::state::{ClientState, State};

/// What a capture source object stands for.
#[derive(Clone)]
pub enum Source {
    Output(Output),
    /// A window: its id, the window (for its geometry and surface).
    Window(u64, Window),
    /// Gone or never valid: every session of it stops at once.
    Invalid,
}

impl Source {
    fn grant(&self) -> Option<Grant> {
        match self {
            Source::Output(o) => Some(Grant::Output(o.name())),
            Source::Window(id, _) => Some(Grant::Window(*id)),
            Source::Invalid => None,
        }
    }
}

/// A session's state (its user data).
pub struct SessionData {
    pub source: Source,
    pub cursor: bool,
    pub pid: u32,
    /// Its client is grant-only (the portal).
    pub grant_only: bool,
    /// Its client's account isn't on screen (users.rs): gray.
    pub uid: u32,
    inner: Mutex<SessionInner>,
}

#[derive(Default)]
struct SessionInner {
    /// The buffer size last announced (physical px).
    size: Size<i32, Physical>,
    /// A window source's tree commit signature at the last frame served.
    last_commit: Option<usize>,
    /// Nothing served yet: the first frame goes out without waiting.
    served: bool,
    stopped: bool,
}

/// A frame's state (its user data): the session that made it.
pub struct FrameData {
    session: ExtImageCopyCaptureSessionV1,
    inner: Mutex<FrameInner>,
}

#[derive(Default)]
struct FrameInner {
    buffer: Option<WlBuffer>,
    captured: bool,
}

/// A frame waiting to be served.
pub struct Pending {
    pub frame: ExtImageCopyCaptureFrameV1,
    pub session: ExtImageCopyCaptureSessionV1,
    pub buffer: WlBuffer,
    /// When it was asked for: past KEEPALIVE it's served even unchanged, so a
    /// still source keeps a steady trickle of frames (the capture monitor
    /// counts a session as stopped after 2 s without any).
    pub since: std::time::Instant,
}

const KEEPALIVE: std::time::Duration = std::time::Duration::from_millis(1000);

#[derive(Default)]
pub struct ImageCapture {
    pub pending: Vec<Pending>,
    /// Every live session (to stop them when a source goes or a grant ends).
    pub sessions: Vec<ExtImageCopyCaptureSessionV1>,
}

const SHM_FORMATS: [wl_shm::Format; 4] = [
    wl_shm::Format::Argb8888,
    wl_shm::Format::Xrgb8888,
    wl_shm::Format::Abgr8888,
    wl_shm::Format::Xbgr8888,
];
const BLANK_GRAY: [f32; 4] = [0.5, 0.5, 0.5, 1.0];

pub fn create_globals(dh: &DisplayHandle) {
    dh.create_global::<State, ExtOutputImageCaptureSourceManagerV1, _>(1, ());
    dh.create_global::<State, ExtForeignToplevelImageCaptureSourceManagerV1, _>(1, ());
    dh.create_global::<State, ExtImageCopyCaptureManagerV1, _>(1, ());
}

fn session_data(s: &ExtImageCopyCaptureSessionV1) -> Option<&SessionData> {
    s.data::<SessionData>()
}

/// A window's surface tree commit signature: changes whenever any of its
/// surfaces commits.
fn tree_commit(w: &Window) -> usize {
    let Some(t) = w.toplevel() else { return 0 };
    let mut sum = 0usize;
    let zero = Some(CommitCounter::default());
    with_surface_tree_downward(
        t.wl_surface(),
        (),
        |_, _, _| TraversalAction::DoChildren(()),
        // The tree walk holds each surface's states: read them through `states`
        // (with_renderer_surface_state would lock them again: a deadlock).
        |_, states, _| {
            let c = states
                .data_map
                .get::<RendererSurfaceStateUserData>()
                .and_then(|d| d.lock().unwrap().current_commit().distance(zero))
                .unwrap_or(0);
            sum = sum.wrapping_mul(31).wrapping_add(c);
        },
        |_, _, _| true,
    );
    sum
}

/// The source's size in physical px (a window at `window_scale`).
fn source_size(source: &Source, window_scale: f64) -> Size<i32, Physical> {
    match source {
        Source::Output(o) => o.current_mode().map(|m| o.current_transform().transform_size(m.size)).unwrap_or_default(),
        Source::Window(_, w) => w.geometry().size.to_f64().to_physical(window_scale).to_i32_round(),
        Source::Invalid => Size::default(),
    }
}

fn send_constraints(session: &ExtImageCopyCaptureSessionV1, size: Size<i32, Physical>) {
    session.buffer_size(size.w.max(1) as u32, size.h.max(1) as u32);
    for f in SHM_FORMATS {
        session.shm_format(f);
    }
    session.done();
}

impl ImageCapture {
    /// Whether some live session captures window `id` (it keeps getting
    /// frame callbacks and its commits redraw).
    pub fn captures_window(&self, id: u64) -> bool {
        self.sessions.iter().any(|s| matches!(session_data(s), Some(d) if matches!(d.source, Source::Window(w, _) if w == id) && !d.inner.lock().unwrap().stopped))
    }

    /// Stops the sessions matching `pred` (their pending frames fail).
    pub fn stop_where(&mut self, pred: impl Fn(&SessionData) -> bool) {
        let mut stopped = Vec::new();
        for s in &self.sessions {
            let Some(d) = session_data(s) else { continue };
            let mut inner = d.inner.lock().unwrap();
            if !inner.stopped && pred(d) {
                inner.stopped = true;
                s.stopped();
                stopped.push(s.clone());
            }
        }
        self.pending.retain(|p| {
            if stopped.contains(&p.session) {
                p.frame.failed(ext_image_copy_capture_frame_v1::FailureReason::Stopped);
                false
            } else {
                true
            }
        });
    }

    /// A window went away: its sessions stop.
    pub fn window_gone(&mut self, id: u64) {
        self.stop_where(|d| matches!(d.source, Source::Window(w, _) if w == id));
    }

    /// A frame of `output` itself is waited for.
    pub fn waits_on(&self, output: &Output) -> bool {
        self.pending.iter().any(|p| session_data(&p.session).is_some_and(|d| matches!(&d.source, Source::Output(o) if o == output)))
    }

    /// An output went away.
    pub fn output_gone(&mut self, output: &Output) {
        self.stop_where(|d| matches!(&d.source, Source::Output(o) if o == output));
    }
}

impl Screencopy {
    /// After `output`'s frame: serves the ext frames whose source is ready.
    pub(crate) fn serve_ext(&mut self, renderer: &mut GlesRenderer, output: &Output, elements: &[OutputElement], damaged: bool, now: std::time::Duration) {
        if self.ext.pending.is_empty() {
            return;
        }
        let owner = self.owner;
        let window_scale = self.window_scale;
        let pending = std::mem::take(&mut self.ext.pending);
        let mut rest = Vec::new();
        for p in pending {
            if !p.frame.is_alive() || !p.session.is_alive() {
                continue;
            }
            let Some(d) = session_data(&p.session) else { continue };
            let ready = {
                let inner = d.inner.lock().unwrap();
                let stale = p.since.elapsed() >= KEEPALIVE;
                match &d.source {
                    Source::Output(o) => o == output && (damaged || !inner.served || stale),
                    Source::Window(..) if self.primary_name.as_deref().is_some_and(|n| n != output.name()) => false,
                    Source::Window(_, w) => !inner.served || stale || inner.last_commit != Some(tree_commit(w)),
                    Source::Invalid => true,
                }
            };
            if !ready {
                rest.push(p);
                continue;
            }
            // Size changed since the constraints went out: tell, and fail this frame.
            let size = source_size(&d.source, window_scale);
            {
                let mut inner = d.inner.lock().unwrap();
                if size != inner.size {
                    inner.size = size;
                    drop(inner);
                    send_constraints(&p.session, size);
                    p.frame.failed(ext_image_copy_capture_frame_v1::FailureReason::BufferConstraints);
                    continue;
                }
            }
            if size.w <= 0 || size.h <= 0 || matches!(d.source, Source::Invalid) {
                p.frame.failed(ext_image_copy_capture_frame_v1::FailureReason::Stopped);
                continue;
            }
            let granted = d.source.grant().is_some_and(|g| self.granted(d.pid, &g));
            let blank = d.uid != owner || self.blank.contains(&d.pid) || (d.grant_only && !granted) || matches!(&d.source, Source::Window(id, _) if self.hidden.contains(id));
            let result = match &d.source {
                Source::Output(o) => {
                    let els: Vec<&OutputElement> = if blank {
                        Vec::new()
                    } else {
                        elements.iter().filter(|e| d.cursor || e.kind() != Kind::Cursor).collect()
                    };
                    let full = Rectangle::from_size(size);
                    crate::screencopy::render_readback(renderer, o, &els, full, if blank { BLANK_GRAY } else { CLEAR_COLOR })
                }
                Source::Window(_, w) => {
                    if blank {
                        Ok(gray(size))
                    } else {
                        window_pixels(renderer, w, window_scale, size)
                    }
                }
                Source::Invalid => Err("invalid source".into()),
            };
            match result.and_then(|px| write_shm(&p.buffer, &px, size)) {
                Ok(()) => {
                    {
                        let mut inner = d.inner.lock().unwrap();
                        inner.served = true;
                        if let Source::Window(_, w) = &d.source {
                            inner.last_commit = Some(tree_commit(w));
                        }
                    }
                    p.frame.transform(wl_output::Transform::Normal);
                    p.frame.damage(0, 0, size.w, size.h);
                    let secs = now.as_secs();
                    p.frame.presentation_time((secs >> 32) as u32, secs as u32, now.subsec_nanos());
                    p.frame.ready();
                }
                Err(err) => {
                    tracing::warn!("image copy capture failed: {err}");
                    p.frame.failed(ext_image_copy_capture_frame_v1::FailureReason::Unknown);
                }
            }
        }
        // Frames that came in while serving stay in order behind these.
        rest.append(&mut self.ext.pending);
        self.ext.pending = rest;
    }
}

fn gray(size: Size<i32, Physical>) -> Vec<u8> {
    let n = (size.w * size.h) as usize;
    let mut v = Vec::with_capacity(n * 4);
    for _ in 0..n {
        v.extend_from_slice(&[0x80, 0x80, 0x80, 0xff]);
    }
    v
}

/// A window drawn alone at `scale`, read back (ABGR8888, rows top first).
fn window_pixels(renderer: &mut GlesRenderer, w: &Window, scale: f64, size: Size<i32, Physical>) -> Result<Vec<u8>, String> {
    let surface = w.toplevel().ok_or("not a toplevel")?.wl_surface().clone();
    let mut tex = crate::render::snapshot(renderer, &surface, w.geometry(), scale).ok_or("nothing to draw")?;
    let ts = tex.size();
    let mapping = {
        let fb = renderer.bind(&mut tex).map_err(|e| format!("bind: {e:?}"))?;
        renderer.copy_framebuffer(&fb, Rectangle::from_size(ts), Fourcc::Abgr8888).map_err(|e| format!("readback: {e:?}"))?
    };
    let px = renderer.map_texture(&mapping).map_err(|e| format!("map: {e:?}"))?;
    if ts.w == size.w && ts.h == size.h {
        return Ok(px.to_vec());
    }
    // Rounding put it a pixel off: copy what overlaps.
    let mut out = vec![0u8; (size.w * size.h * 4) as usize];
    let (cw, ch) = (ts.w.min(size.w) as usize, ts.h.min(size.h) as usize);
    for row in 0..ch {
        let src = row * ts.w as usize * 4;
        let dst = row * size.w as usize * 4;
        out[dst..dst + cw * 4].copy_from_slice(&px[src..src + cw * 4]);
    }
    Ok(out)
}

fn write_shm(buffer: &WlBuffer, px: &[u8], size: Size<i32, Physical>) -> Result<(), String> {
    let (w, h) = (size.w as usize, size.h as usize);
    smithay::wayland::shm::with_buffer_contents_mut(buffer, |ptr, len, d| {
        if d.width != size.w || d.height != size.h {
            return Err("buffer size doesn't match".to_string());
        }
        let stride = d.stride as usize;
        let base = d.offset as usize;
        if stride < w * 4 || base + stride * (h - 1) + w * 4 > len || px.len() < w * h * 4 {
            return Err("buffer too small".to_string());
        }
        let swap_rb = matches!(d.format, wl_shm::Format::Argb8888 | wl_shm::Format::Xrgb8888);
        for row in 0..h {
            let src = &px[row * w * 4..(row + 1) * w * 4];
            // Safety: bounds checked above; the pool is mapped writable.
            let dst = unsafe { std::slice::from_raw_parts_mut(ptr.add(base + row * stride), w * 4) };
            if swap_rb {
                for (s, o) in src.chunks_exact(4).zip(dst.chunks_exact_mut(4)) {
                    o[0] = s[2];
                    o[1] = s[1];
                    o[2] = s[0];
                    o[3] = s[3];
                }
            } else {
                dst.copy_from_slice(src);
            }
        }
        Ok(())
    })
    .map_err(|e| format!("shm: {e:?}"))?
}

/// The buffer is shm in one of the offered formats (dmabuf isn't offered).
fn buffer_ok(buffer: &WlBuffer) -> bool {
    smithay::wayland::shm::with_buffer_contents(buffer, |_, _, d| SHM_FORMATS.contains(&d.format)).unwrap_or(false)
}

// ── Source managers ──────────────────────────────────────────────────────

impl GlobalDispatch<ExtOutputImageCaptureSourceManagerV1, ()> for State {
    fn bind(_: &mut State, _: &DisplayHandle, _: &Client, resource: New<ExtOutputImageCaptureSourceManagerV1>, _: &(), init: &mut DataInit<'_, State>) {
        init.init(resource, ());
    }
    fn can_view(client: Client, _: &()) -> bool {
        crate::users::capture_allowed(&client)
    }
}

impl Dispatch<ExtOutputImageCaptureSourceManagerV1, ()> for State {
    fn request(
        _: &mut State,
        _: &Client,
        _: &ExtOutputImageCaptureSourceManagerV1,
        request: ext_output_image_capture_source_manager_v1::Request,
        _: &(),
        _: &DisplayHandle,
        init: &mut DataInit<'_, State>,
    ) {
        if let ext_output_image_capture_source_manager_v1::Request::CreateSource { source, output } = request {
            let s = Output::from_resource(&output).map(Source::Output).unwrap_or(Source::Invalid);
            init.init(source, s);
        }
    }
}

impl GlobalDispatch<ExtForeignToplevelImageCaptureSourceManagerV1, ()> for State {
    fn bind(_: &mut State, _: &DisplayHandle, _: &Client, resource: New<ExtForeignToplevelImageCaptureSourceManagerV1>, _: &(), init: &mut DataInit<'_, State>) {
        init.init(resource, ());
    }
    fn can_view(client: Client, _: &()) -> bool {
        crate::users::capture_allowed(&client)
    }
}

impl Dispatch<ExtForeignToplevelImageCaptureSourceManagerV1, ()> for State {
    fn request(
        state: &mut State,
        _: &Client,
        _: &ExtForeignToplevelImageCaptureSourceManagerV1,
        request: ext_foreign_toplevel_image_capture_source_manager_v1::Request,
        _: &(),
        _: &DisplayHandle,
        init: &mut DataInit<'_, State>,
    ) {
        if let ext_foreign_toplevel_image_capture_source_manager_v1::Request::CreateSource { source, toplevel_handle } = request {
            let s = state.window_of_toplevel_handle(&toplevel_handle).map(|(id, w)| Source::Window(id, w)).unwrap_or(Source::Invalid);
            init.init(source, s);
        }
    }
}

impl Dispatch<ExtImageCaptureSourceV1, Source> for State {
    fn request(_: &mut State, _: &Client, _: &ExtImageCaptureSourceV1, _: ext_image_capture_source_v1::Request, _: &Source, _: &DisplayHandle, _: &mut DataInit<'_, State>) {}
}

impl State {
    /// The window an ext-foreign-toplevel handle stands for.
    fn window_of_toplevel_handle(&self, handle: &ExtForeignToplevelHandleV1) -> Option<(u64, Window)> {
        let h = smithay::wayland::foreign_toplevel_list::ForeignToplevelHandle::from_resource(handle)?;
        let ident = h.identifier();
        let id = self.protocols.toplevel_handles.iter().find(|(_, t)| t.identifier() == ident).map(|(id, _)| *id)?;
        let w = self.wm.get(id)?;
        Some((id, w.window.clone()))
    }

    /// A window's ext-foreign-toplevel identifier (window_identifier()).
    pub fn window_toplevel_identifier(&self, id: u64) -> Option<String> {
        self.protocols.toplevel_handles.get(&id).map(|h| h.identifier())
    }
}

// ── Capture manager, sessions, frames ────────────────────────────────────

impl GlobalDispatch<ExtImageCopyCaptureManagerV1, ()> for State {
    fn bind(_: &mut State, _: &DisplayHandle, _: &Client, resource: New<ExtImageCopyCaptureManagerV1>, _: &(), init: &mut DataInit<'_, State>) {
        init.init(resource, ());
    }
    fn can_view(client: Client, _: &()) -> bool {
        crate::users::capture_allowed(&client)
    }
}

impl Dispatch<ExtImageCopyCaptureManagerV1, ()> for State {
    fn request(
        state: &mut State,
        client: &Client,
        _: &ExtImageCopyCaptureManagerV1,
        request: ext_image_copy_capture_manager_v1::Request,
        _: &(),
        _: &DisplayHandle,
        init: &mut DataInit<'_, State>,
    ) {
        use ext_image_copy_capture_manager_v1::Request;
        match request {
            Request::CreateSession { session, source, options } => {
                let src = source.data::<Source>().cloned().unwrap_or(Source::Invalid);
                let cursor = options.into_result().is_ok_and(|o| o.contains(ext_image_copy_capture_manager_v1::Options::PaintCursors));
                let cs = client.get_data::<ClientState>();
                let data = SessionData {
                    source: src,
                    cursor,
                    pid: cs.map(|c| c.pid).unwrap_or(0),
                    grant_only: crate::users::capture_mode(client) == Some(crate::users::CaptureMode::Granted),
                    uid: crate::users::client_uid(client),
                    inner: Mutex::new(SessionInner::default()),
                };
                let size = source_size(&data.source, state.screencopy.window_scale);
                let invalid = matches!(data.source, Source::Invalid) || size.w <= 0 || size.h <= 0;
                data.inner.lock().unwrap().size = size;
                let s = init.init(session, data);
                if invalid {
                    s.stopped();
                    if let Some(d) = session_data(&s) {
                        d.inner.lock().unwrap().stopped = true;
                    }
                } else {
                    send_constraints(&s, size);
                }
                state.screencopy.ext.sessions.retain(|s| s.is_alive());
                state.screencopy.ext.sessions.push(s);
            }
            Request::CreatePointerCursorSession { session, .. } => {
                // Cursor sessions aren't offered: their capture session stops at once.
                init.init(session, ());
            }
            Request::Destroy => {}
            _ => {}
        }
    }
}

impl Dispatch<ExtImageCopyCaptureCursorSessionV1, ()> for State {
    fn request(
        _: &mut State,
        _: &Client,
        _: &ExtImageCopyCaptureCursorSessionV1,
        request: ext_image_copy_capture_cursor_session_v1::Request,
        _: &(),
        _: &DisplayHandle,
        init: &mut DataInit<'_, State>,
    ) {
        if let ext_image_copy_capture_cursor_session_v1::Request::GetCaptureSession { session } = request {
            let data = SessionData {
                source: Source::Invalid,
                cursor: false,
                pid: 0,
                grant_only: true,
                uid: u32::MAX,
                inner: Mutex::new(SessionInner { stopped: true, ..Default::default() }),
            };
            let s = init.init(session, data);
            s.stopped();
        }
    }
}

impl Dispatch<ExtImageCopyCaptureSessionV1, SessionData> for State {
    fn request(
        state: &mut State,
        _: &Client,
        session: &ExtImageCopyCaptureSessionV1,
        request: ext_image_copy_capture_session_v1::Request,
        data: &SessionData,
        _: &DisplayHandle,
        init: &mut DataInit<'_, State>,
    ) {
        use ext_image_copy_capture_session_v1::Request;
        match request {
            Request::CreateFrame { frame } => {
                let f = init.init(frame, FrameData { session: session.clone(), inner: Mutex::new(FrameInner::default()) });
                if data.inner.lock().unwrap().stopped {
                    f.failed(ext_image_copy_capture_frame_v1::FailureReason::Stopped);
                }
            }
            Request::Destroy => {
                state.screencopy.ext.pending.retain(|p| &p.session != session);
                state.screencopy.ext.sessions.retain(|s| s != session);
            }
            _ => {}
        }
    }

    fn destroyed(state: &mut State, _: ClientId, session: &ExtImageCopyCaptureSessionV1, _: &SessionData) {
        state.screencopy.ext.pending.retain(|p| &p.session != session);
        state.screencopy.ext.sessions.retain(|s| s != session);
    }
}

impl Dispatch<ExtImageCopyCaptureFrameV1, FrameData> for State {
    fn request(
        state: &mut State,
        client: &Client,
        frame: &ExtImageCopyCaptureFrameV1,
        request: ext_image_copy_capture_frame_v1::Request,
        data: &FrameData,
        _: &DisplayHandle,
        _: &mut DataInit<'_, State>,
    ) {
        use ext_image_copy_capture_frame_v1::{Error, Request};
        match request {
            Request::AttachBuffer { buffer } => {
                data.inner.lock().unwrap().buffer = Some(buffer);
            }
            Request::DamageBuffer { x, y, width, height } => {
                if x < 0 || y < 0 || width <= 0 || height <= 0 {
                    frame.post_error(Error::InvalidBufferDamage, "invalid buffer damage");
                }
            }
            Request::Capture => {
                let buffer = {
                    let mut inner = data.inner.lock().unwrap();
                    if inner.captured {
                        frame.post_error(Error::AlreadyCaptured, "capture already sent");
                        return;
                    }
                    let Some(b) = inner.buffer.clone() else {
                        frame.post_error(Error::NoBuffer, "capture without attach_buffer");
                        return;
                    };
                    inner.captured = true;
                    b
                };
                let session = data.session.clone();
                let Some(d) = session_data(&session).filter(|_| session.is_alive()) else {
                    frame.failed(ext_image_copy_capture_frame_v1::FailureReason::Stopped);
                    return;
                };
                if d.inner.lock().unwrap().stopped {
                    frame.failed(ext_image_copy_capture_frame_v1::FailureReason::Stopped);
                    return;
                }
                // Taken off the capture list since it bound the globals: no more frames.
                if !crate::users::capture_allowed(client) {
                    frame.failed(ext_image_copy_capture_frame_v1::FailureReason::Stopped);
                    return;
                }
                if !buffer_ok(&buffer) {
                    frame.failed(ext_image_copy_capture_frame_v1::FailureReason::BufferConstraints);
                    return;
                }
                match &d.source {
                    Source::Output(o) if !state.outputs.contains(o) => {
                        // Gone meanwhile: no frame of it will come.
                        frame.failed(ext_image_copy_capture_frame_v1::FailureReason::Stopped);
                        return;
                    }
                    Source::Output(o) => {
                        let o = o.clone();
                        state.plugin_capture_frame_ext(client, d.pid, crate::plugin::abi::MS_CAPTURE_PROTO_EXT_OUTPUT, Some(&o), 0, d.cursor);
                    }
                    Source::Window(id, _) => {
                        state.plugin_capture_frame_ext(client, d.pid, crate::plugin::abi::MS_CAPTURE_PROTO_EXT_WINDOW, None, *id, false);
                    }
                    Source::Invalid => {}
                }
                state.screencopy.ext.pending.push(Pending { frame: frame.clone(), session, buffer, since: std::time::Instant::now() });
                state.needs_redraw = true;
                // Nothing changes meanwhile: a frame anyway after KEEPALIVE.
                let f = frame.clone();
                let _ = state.loop_handle.insert_source(smithay::reexports::calloop::timer::Timer::from_duration(KEEPALIVE), move |_, _, st: &mut State| {
                    if st.screencopy.ext.pending.iter().any(|p| p.frame == f) {
                        st.needs_redraw = true;
                    }
                    smithay::reexports::calloop::timer::TimeoutAction::Drop
                });
            }
            Request::Destroy => {
                state.screencopy.ext.pending.retain(|p| &p.frame != frame);
            }
            _ => {}
        }
    }

    fn destroyed(state: &mut State, _: ClientId, frame: &ExtImageCopyCaptureFrameV1, _: &FrameData) {
        state.screencopy.ext.pending.retain(|p| &p.frame != frame);
    }
}
