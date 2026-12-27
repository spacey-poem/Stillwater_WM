//! Canvases painted by another process (ms_host.canvas_buffer, canvas_show;
//! plugin/split/canvas.cpp): it makes the buffers on our GPU and hands them
//! over as dmabufs. They become the canvas's texture, like one the plugin
//! painted here.

use std::os::fd::{AsRawFd, IntoRawFd, OwnedFd};

use smithay::backend::allocator::dmabuf::{Dmabuf, DmabufFlags};
use smithay::backend::allocator::{Buffer, Fourcc, Modifier};
use smithay::backend::egl::{fence::EGLFence, ffi::egl, EGLDevice};
use smithay::backend::renderer::{gles::GlesRenderer, ImportDma, Texture};

use super::abi::{Handle, MsRect, MsSharedTexture};
use crate::state::State;

/// Of one canvas. (It needs three: shown, waiting for its frame, painted.)
const MOST: usize = 4;

/// A sync_file for all that was drawn until now (None: it is done).
fn fence_now(r: &mut GlesRenderer) -> Option<OwnedFd> {
    let display = r.egl_context().display().clone();
    r.with_context(|gl| {
        let f = EGLFence::create(&display).ok();
        unsafe { gl.Flush() };
        let fd = f.and_then(|f| f.export().ok());
        if fd.is_none() {
            unsafe { gl.Finish() };
        }
        fd
    })
    .ok()
    .flatten()
}

impl State {
    /// A SNAPSHOT node's picture (node_texture) as memory another process
    /// can draw from. Not a window's that is hidden from captures.
    pub fn plugin_node_share(&mut self, h: Handle) -> Option<MsSharedTexture> {
        let n = self.wm.nodes.get(&h)?;
        if n.picture_win.is_some_and(|w| self.wm.capture_hidden.contains(&w)) {
            return None;
        }
        let (tex, _) = n.picture.clone()?;
        let renderer = self.backend.renderer()?;
        let (display, context) = (renderer.egl_context().display().clone(), renderer.egl_context().get_context_handle());
        let handle = display.get_display_handle();
        let dmabuf = renderer
            .with_context(|_| unsafe {
                let name = tex.tex_id() as usize as egl::types::EGLClientBuffer;
                let image = egl::CreateImageKHR(**handle, context, 0x30B1 /* EGL_GL_TEXTURE_2D_KHR */, name, [egl::NONE as i32].as_ptr());
                if image == egl::NO_IMAGE_KHR {
                    return None;
                }
                let d = display.create_dmabuf_from_image(image, tex.size(), false).ok();
                egl::DestroyImageKHR(**handle, image);
                d
            })
            .ok()??;
        let fence = fence_now(renderer);
        let mut out = MsSharedTexture {
            fourcc: dmabuf.format().code as u32,
            planes: dmabuf.num_planes().min(4) as u32,
            width: tex.width() as i32,
            height: tex.height() as i32,
            modifier: dmabuf.format().modifier.into(),
            fd: [-1; 4],
            stride: [0; 4],
            offset: [0; 4],
            fence: fence.map_or(-1, |f| f.into_raw_fd()),
            reserved: 0,
        };
        for (i, ((fd, stride), offset)) in dmabuf.handles().zip(dmabuf.strides()).zip(dmabuf.offsets()).take(4).enumerate() {
            out.fd[i] = fd.try_clone_to_owned().map_or(-1, |f| f.into_raw_fd());
            out.stride[i] = stride;
            out.offset[i] = offset;
        }
        Some(out)
    }

    /// The render node we draw on and the layouts we can draw from.
    pub fn plugin_canvas_device(&mut self) -> Option<(String, Vec<u64>)> {
        let egl = self.backend.renderer()?.egl_context();
        let node = EGLDevice::device_for_display(egl.display()).ok()?.render_device_path().ok()?;
        // (Those one can draw into are plain 2D textures; the others only "external" ones.)
        let mods: Vec<u64> =
            egl.dmabuf_render_formats().iter().filter(|f| f.code == Fourcc::Abgr8888).map(|f| f.modifier.into()).collect();
        Some((node.to_str()?.to_owned(), mods))
    }

    pub fn plugin_canvas_buffer(&mut self, h: Handle, buffer: u32, fd: OwnedFd, stride: u32, offset: u32, modifier: u64) -> bool {
        let Some(renderer) = self.backend.renderer() else { return false };
        let Some(c) = self.wm.nodes.get_mut(&h).and_then(|n| n.canvas.as_mut()) else { return false };
        let (w, ht) = c.size;
        if w <= 0 || (stride as i64) < w as i64 * 4 || c.outer.buffers.len() >= MOST || c.outer.buffers.iter().any(|b| b.0 == buffer) {
            return false;
        }
        let mut b = Dmabuf::builder((w, ht), Fourcc::Abgr8888, Modifier::from(modifier), DmabufFlags::empty());
        b.add_plane(fd, 0, offset, stride);
        let Some(dmabuf) = b.build() else { return false };
        match renderer.import_dmabuf(&dmabuf, None) {
            Ok(tex) => {
                crate::render::blur::set_clamp(renderer, &tex);
                c.outer.buffers.push((buffer, tex));
                true
            }
            Err(e) => {
                tracing::warn!("canvas {h}: a buffer of {w}x{ht} (layout {modifier:#x}) can't be used: {e:?}");
                false
            }
        }
    }

    pub fn plugin_canvas_show(&mut self, h: Handle, buffer: u32, changed: &[MsRect]) -> bool {
        let serial = self.wm.next_snapshot_serial();
        let Some(c) = self.wm.nodes.get_mut(&h).and_then(|n| n.canvas.as_mut()) else { return false };
        let Some(tex) = c.outer.buffers.iter().find(|b| b.0 == buffer).map(|b| b.1.clone()) else { return false };
        let (w, ht) = c.size;
        let hard = changed.iter().any(|r| r.w < 0 || r.h < 0);
        let first = c.texture.is_none();
        if first {
            c.serial = serial;
        }
        let rects: Vec<[i32; 4]> = if first || hard || changed.is_empty() {
            c.history.clear();
            vec![[0, 0, w, ht]]
        } else {
            changed
                .iter()
                .map(|r| {
                    let (x, y) = (r.x.clamp(0, w), r.y.clamp(0, ht));
                    [x, y, r.x.saturating_add(r.w).clamp(x, w) - x, r.y.saturating_add(r.h).clamp(y, ht) - y]
                })
                .collect()
        };
        c.texture = Some(tex);
        c.generation += 1;
        c.history.push_back((c.generation, rects));
        while c.history.len() > crate::scene::CANVAS_HISTORY {
            c.history.pop_front();
        }
        if hard || !c.painted {
            c.hard_generation = c.hard_generation.wrapping_add(1);
        }
        c.painted = true;
        let old = std::mem::replace(&mut c.outer.front, buffer);
        // (Many at once only while it is held under a full-screen window and changes its size: the first
        // ones' buffers are gone. The last must get through, or it is never painted again.)
        if c.outer.told.len() >= MOST {
            c.outer.told.remove(0);
        }
        c.outer.told.push((buffer, if old == buffer { 0 } else { old }));
        self.needs_redraw = true;
        true
    }

    /// Before a frame: what it shows for the first time is said, and what no
    /// frame reads any more, behind one fence (all we drew until now). Not of a canvas under a
    /// full-screen window: the interface paints it no further until it is seen again (render::cover).
    pub fn plugin_canvas_told(&mut self) {
        let mut told = Vec::new();
        for (h, n) in self.wm.nodes.iter_mut().filter(|(h, _)| !self.fx.node_covered(**h)) {
            if let Some(c) = n.canvas.as_mut().filter(|c| !c.outer.told.is_empty()) {
                told.extend(c.outer.told.drain(..).map(|(shown, freed)| (*h, shown, freed)));
            }
        }
        if told.is_empty() {
            return;
        }
        let fence = self.backend.renderer().and_then(fence_now);
        let fd = fence.as_ref().map_or(-1, |f| f.as_raw_fd());
        for (h, shown, freed) in told {
            self.plugin_call(|m| {
                if let Some(f) = m.canvas_shown {
                    unsafe { f(m.this, h, shown, freed, fd) }
                }
            });
        }
    }
}
