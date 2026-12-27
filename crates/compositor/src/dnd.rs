//! Drag and drop for the plugin's UI (canvases drawn by the plugin: no client
//! surface of their own).
//!
//! - **Drop targets.** A node the plugin marks (`node_drop`) takes drags: a
//!   client's (Nautilus, Firefox, a terminal) or the plugin's own. While one
//!   is over no client surface, the patched smithay grabs ask
//!   `dnd_foreign_motion` (vendor/smithay/MYSHELL-PATCHES.md); the topmost
//!   drop-target node under the pointer is asked in turn (the module's
//!   `dnd_over`: which type it wants, by which action). On the drop the data
//!   is read here (a client's: its source is sent `send` to a pipe read
//!   without blocking, then `dnd_finished`) and handed over whole
//!   (`dnd_drop`).
//! - **The plugin's drags** (`dnd_start`): a compositor-owned source with the
//!   plugin's types and bytes, started from the button held now (smithay's
//!   server-side grab). A client target reads them through `send` (written
//!   from a thread, so a slow reader never blocks the compositor); a plugin
//!   target gets them directly. How it ended comes back as `dnd_end`
//!   (dropped or not, and the action: a move deletes the original).
//!
//! The drag's icon is the plugin's to draw: it hears the pointer throughout
//! (`pointer()`), and moves a node of its own.

use std::io::Read;
use std::os::fd::{AsFd, FromRawFd, OwnedFd};

use smithay::reexports::calloop::generic::Generic;
use smithay::reexports::calloop::{Interest, Mode, PostAction};
use smithay::reexports::wayland_server::protocol::wl_data_device_manager::DndAction;
use smithay::reexports::wayland_server::protocol::wl_data_source::{self, WlDataSource};
use smithay::reexports::wayland_server::Resource;
use smithay::utils::{Logical, Point, SERIAL_COUNTER};
use smithay::wayland::selection::data_device::{start_dnd, SourceMetadata};

use crate::plugin::abi::{Handle, MsStr};
use crate::state::State;

/// The plugin's own drag in flight.
pub struct PluginDrag {
    pub items: Vec<(String, Vec<u8>)>,
    pub actions: DndAction,
    pub action: DndAction,
    pub dropped: bool,
    /// Which drag this is (a late timer of an earlier one leaves it alone).
    pub serial: u64,
}

/// A drop-target node under a drag, and the point in its own px.
#[derive(Clone, Copy)]
pub struct DropOver {
    pub node: Handle,
    pub x: f64,
    pub y: f64,
}

/// What a drop delivers: up to this much is read; past it, the drop is refused.
const MAX_DROP: usize = 64 << 20;

impl State {
    /// The topmost drop-target node under `pos` (global logical) with no client surface or
    /// pointer-catching node over it; the point in the node's own px.
    pub fn drop_node_under(&self, pos: Point<f64, Logical>) -> Option<DropOver> {
        if self.wm.locked || self.surface_under(pos).is_some() {
            return None;
        }
        let out = self.primary_output()?;
        let og = self.output_geometry(&out);
        let local = pos - og.loc.to_f64();
        let scene = crate::scene::build(&self.wm, &self.fx.shadow_cfg, &out, true);
        for e in scene.iter().rev() {
            if e.passthrough {
                continue;
            }
            let crate::scene::What::Node(id) = &e.what else { continue };
            let Some(n) = self.wm.nodes.get(id) else { continue };
            if !n.drop_target && !n.catch_pointer {
                continue;
            }
            let r = e.rect;
            let inside = local.x >= r[0] as f64 && local.y >= r[1] as f64 && local.x < (r[0] + r[2]) as f64 && local.y < (r[1] + r[3]) as f64;
            let shown = e.content_clip.is_none_or(|(c, _)| {
                let b = e.outline.map_or(c, |o| o.bounds(c));
                local.x >= b[0] as f64 && local.y >= b[1] as f64 && local.x < (b[0] + b[2]) as f64 && local.y < (b[1] + b[3]) as f64
            });
            if !(inside && shown) {
                continue;
            }
            if n.drop_target {
                return Some(DropOver { node: *id, x: local.x - r[0] as f64, y: local.y - r[1] as f64 });
            }
            // A catching node of the plugin's that takes no drops: nothing under it gets one.
            return None;
        }
        None
    }

    /// A drag began or was let go (ms_module.dnd_changed): said once the pointer's grab is done with.
    pub fn dnd_set(&mut self, on: bool) {
        if self.dnd_on == on {
            return;
        }
        self.dnd_on = on;
        self.loop_handle.insert_idle(move |state| {
            state.plugin_call(|m| {
                if let Some(f) = m.dnd_changed {
                    unsafe { f(m.this, on as u32) }
                }
            });
        });
    }

    /// The patched smithay grab: a drag over no client surface.
    pub fn dnd_motion_foreign(&mut self, location: Point<f64, Logical>, metadata: &SourceMetadata, own: bool) -> Option<(Option<String>, DndAction)> {
        let Some(over) = self.drop_node_under(location) else {
            self.dnd_leave_foreign();
            return None;
        };
        if let Some(old) = self.drop_over.filter(|o| o.node != over.node) {
            self.plugin_dnd_leave(old.node);
        }
        if self.drop_over.is_none_or(|o| o.node != over.node) {
            self.drop_answer = None;
        }
        self.drop_over = Some(over);
        let mimes: Vec<MsStr> = metadata.mime_types.iter().map(|m| MsStr::new(m)).collect();
        let mut chosen = u32::MAX;
        let actions = metadata.dnd_action.bits();
        // It is told where the drag is and says what it makes of it with dnd_accept; until then what
        // it last said of this node holds.
        let told = self
            .plugin_call(|m| m.dnd_at.map(|f| unsafe { f(m.this, over.node, over.x, over.y, mimes.as_ptr(), mimes.len() as u32, actions, own as u32) }))
            .flatten()
            .is_some();
        let taken = if told {
            let (_, mime, action) = self.drop_answer.filter(|a| a.0 == over.node).unwrap_or((0, u32::MAX, 0));
            chosen = mime;
            action
        } else {
            self
            .plugin_call(|m| {
                m.dnd_over.map(|f| unsafe { f(m.this, over.node, over.x, over.y, mimes.as_ptr(), mimes.len() as u32, actions, own as u32, &mut chosen) })
            })
            .flatten()
            .unwrap_or(0)
        };
        let action = DndAction::from_bits_truncate(taken) & metadata.dnd_action;
        let mime = metadata.mime_types.get(chosen as usize).cloned();
        Some((mime.filter(|_| !action.is_empty()), action))
    }

    /// ms_host.dnd_accept. The drag is looked at again when that changed: said after the motion
    /// it is about, the source hasn't heard yet.
    pub fn dnd_accept(&mut self, node: Handle, mime: u32, action: u32) {
        let now = Some((node, mime, action));
        if self.drop_over.is_none_or(|o| o.node != node) || self.drop_answer == now {
            return;
        }
        self.drop_answer = now;
        self.loop_handle.insert_idle(move |state| {
            if state.drop_over.is_none() || state.drop_answer != now {
                return;
            }
            let pointer = state.pointer.clone();
            let location = pointer.current_location();
            let under = state.surface_under(location);
            let time = state.time_ms();
            pointer.motion(state, under, &smithay::input::pointer::MotionEvent { location, serial: SERIAL_COUNTER.next_serial(), time });
            pointer.frame(state);
        });
    }

    pub fn dnd_leave_foreign(&mut self) {
        self.drop_answer = None;
        if let Some(old) = self.drop_over.take() {
            self.plugin_dnd_leave(old.node);
        }
    }

    /// Dropped on a plugin target: a client's data read first, the plugin's own handed over.
    pub fn dnd_drop_foreign(&mut self, mime: String, action: DndAction, source: Option<WlDataSource>) {
        let Some(over) = self.drop_over.take() else { return };
        let Some(source) = source else {
            let data = self.plugin_drag.as_ref().and_then(|d| d.items.iter().find(|(m, _)| *m == mime)).map(|(_, b)| b.clone()).unwrap_or_default();
            if let Some(d) = self.plugin_drag.as_mut() {
                d.action = action;
            }
            self.plugin_dnd_drop(over, &mime, &data, action, true);
            return;
        };
        let mut fds = [0; 2];
        // Safety: a plain pipe2 into a local array.
        if unsafe { libc::pipe2(fds.as_mut_ptr(), libc::O_CLOEXEC) } != 0 {
            return;
        }
        // Safety: both fds were just made and are owned here.
        let (read, write) = unsafe { (OwnedFd::from_raw_fd(fds[0]), OwnedFd::from_raw_fd(fds[1])) };
        // Safety: setting O_NONBLOCK on our own read end.
        unsafe { libc::fcntl(fds[0], libc::F_SETFL, libc::fcntl(fds[0], libc::F_GETFL) | libc::O_NONBLOCK) };
        source.send(mime.clone(), write.as_fd());
        drop(write);
        let file = std::fs::File::from(read);
        let mut buf = Vec::new();
        let res = self.loop_handle.insert_source(Generic::new(file, Interest::READ, Mode::Level), move |_, f, state: &mut State| {
            let mut chunk = [0u8; 65536];
            loop {
                // Safety: reading our own pipe through its File; the source keeps it alive.
                match unsafe { f.get_mut() }.read(&mut chunk) {
                    Ok(0) => break,
                    Ok(n) => {
                        buf.extend_from_slice(&chunk[..n]);
                        if buf.len() > MAX_DROP {
                            tracing::warn!("dnd: a drop over {MAX_DROP} bytes; refused");
                            if source.is_alive() {
                                source.cancelled();
                            }
                            return Ok(PostAction::Remove);
                        }
                    }
                    Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => return Ok(PostAction::Continue),
                    Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                    Err(_) => break,
                }
            }
            if source.is_alive() && source.version() >= wl_data_source::EVT_DND_FINISHED_SINCE {
                source.dnd_finished();
            }
            let data = std::mem::take(&mut buf);
            state.plugin_dnd_drop(over, &mime, &data, action, false);
            Ok(PostAction::Remove)
        });
        if res.is_err() {
            tracing::warn!("dnd: can't read the drop");
        }
    }

    /// host.dnd_start(): a drag of the plugin's data from the button held now (started once the
    /// plugin's callback has returned: the pointer may be mid-dispatch).
    pub fn plugin_dnd_start(&mut self, items: Vec<(String, Vec<u8>)>, actions: DndAction) -> bool {
        if self.wm.locked || items.is_empty() || self.pointer.grab_start_data().is_none() {
            return false;
        }
        self.plugin_drag_serial += 1;
        self.plugin_drag = Some(PluginDrag { items, actions, action: DndAction::empty(), dropped: false, serial: self.plugin_drag_serial });
        self.loop_handle.insert_idle(|state| {
            let Some(drag) = state.plugin_drag.as_ref() else { return };
            let Some(start) = state.pointer.grab_start_data() else {
                state.plugin_drag_end(false);
                return;
            };
            let metadata = SourceMetadata { mime_types: drag.items.iter().map(|(m, _)| m.clone()).collect(), dnd_action: drag.actions };
            let (dh, seat) = (state.display_handle.clone(), state.seat.clone());
            let start = smithay::input::pointer::GrabStartData { focus: None, button: start.button, location: start.location };
            start_dnd(&dh, &seat, state, SERIAL_COUNTER.next_serial(), Some(start), None, metadata);
            state.dnd_set(true);
        });
        true
    }

    /// A client asks for the plugin's drag in `mime`: written from a thread (it may read slowly).
    pub fn plugin_drag_send(&mut self, mime: &str, fd: OwnedFd) {
        let Some(data) = self.plugin_drag.as_ref().and_then(|d| d.items.iter().find(|(m, _)| m == mime)).map(|(_, b)| b.clone()) else { return };
        std::thread::spawn(move || {
            use std::io::Write;
            let mut f = std::fs::File::from(fd);
            let _ = f.write_all(&data);
        });
    }

    /// Dropped on a client: it ends with the client's `finished`, or after a while without one
    /// (a target that died, or never says): the drop happened either way.
    pub fn plugin_drag_dropped(&mut self) {
        let Some(d) = self.plugin_drag.as_mut() else { return };
        d.dropped = true;
        let serial = d.serial;
        let timer = smithay::reexports::calloop::timer::Timer::from_duration(std::time::Duration::from_secs(3));
        let _ = self.loop_handle.insert_source(timer, move |_, _, state: &mut State| {
            if state.plugin_drag.as_ref().is_some_and(|d| d.serial == serial) {
                state.plugin_drag_end(true);
            }
            smithay::reexports::calloop::timer::TimeoutAction::Drop
        });
    }

    /// The plugin's drag is over: told once, then forgotten.
    pub fn plugin_drag_end(&mut self, dropped: bool) {
        let Some(d) = self.plugin_drag.take() else { return };
        let action = if dropped { d.action.bits() } else { 0 };
        self.plugin_call(|m| {
            if let Some(f) = m.dnd_end {
                unsafe { f(m.this, dropped as u32, action) }
            }
        });
        self.needs_redraw = true;
    }

    fn plugin_dnd_leave(&mut self, node: Handle) {
        self.plugin_call(|m| {
            if let Some(f) = m.dnd_leave {
                unsafe { f(m.this, node) }
            }
        });
    }

    fn plugin_dnd_drop(&mut self, over: DropOver, mime: &str, data: &[u8], action: DndAction, own: bool) {
        let mime = MsStr::new(mime);
        self.plugin_call(|m| {
            if let Some(f) = m.dnd_drop {
                unsafe { f(m.this, over.node, over.x, over.y, mime, data.as_ptr() as *const _, data.len(), action.bits(), own as u32) }
            }
        });
        self.needs_redraw = true;
    }
}
