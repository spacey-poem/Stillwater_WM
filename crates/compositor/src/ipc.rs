//! The IPC socket: newline-delimited JSON (stillwater_common::ipc), the
//! preview's stand-in for the original's ipc_server and settings protocols.

use std::collections::HashMap;
use std::io::{ErrorKind, Read, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};

use stillwater_common::ipc::{encode, Event, Request};
use smithay::backend::input::AxisSource;
use smithay::reexports::calloop::generic::Generic;
use smithay::reexports::calloop::{Interest, LoopHandle, Mode, PostAction, RegistrationToken};

use crate::asks::AxisIn;
use crate::state::State;
use crate::wm::Wm;

/// A client that has said this much without ending the line is dropped.
const MAX_LINE: usize = 4 << 20;
const MAX_CLIENTS: usize = 128;

struct Client {
    /// Whose program it is.
    uid: u32,
    stream: UnixStream,
    subscribed: bool,
    inbuf: Vec<u8>,
    token: Option<RegistrationToken>,
}

pub struct IpcServer {
    path: PathBuf,
    clients: HashMap<u64, Client>,
    next_id: u64,
    /// The client whose request is being answered, and those that wait for the plugin's word
    /// (plugin_command_ask), by the question's serial.
    asking: Option<u64>,
    waiting: HashMap<u64, u64>,
    serial: u64,
}

impl IpcServer {
    pub fn new(wayland_display: &str, handle: &LoopHandle<'static, State>) -> IpcServer {
        let path = stillwater_common::ipc::socket_path_for(wayland_display);
        let _ = std::fs::remove_file(&path);
        match UnixListener::bind(&path) {
            Ok(listener) => {
                listener.set_nonblocking(true).ok();
                let res = handle.insert_source(Generic::new(listener, Interest::READ, Mode::Level), |_, listener, state: &mut State| {
                    loop {
                        match listener.accept() {
                            Ok((stream, _)) => state.ipc_accept(stream),
                            Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                            Err(e) => {
                                tracing::warn!("ipc accept: {e}");
                                break;
                            }
                        }
                    }
                    Ok(PostAction::Continue)
                });
                if let Err(e) = res {
                    tracing::warn!("ipc source: {e}");
                }
                tracing::info!("IPC socket at {}", path.display());
            }
            Err(e) => tracing::warn!("IPC socket {} failed: {e}", path.display()),
        }
        IpcServer { path, clients: HashMap::new(), next_id: 1, asking: None, waiting: HashMap::new(), serial: 0 }
    }

    pub fn path(&self) -> &Path {
        &self.path
    }

    pub fn has_subscribers(&self) -> bool {
        self.clients.values().any(|c| c.subscribed)
    }

    fn send_to(&mut self, id: u64, ev: &Event) {
        let line = encode(ev);
        let dead = match self.clients.get_mut(&id) {
            Some(c) => write_all_nonblocking(&mut c.stream, line.as_bytes()).is_err(),
            None => false,
        };
        if dead {
            self.clients.remove(&id);
        }
    }

    pub fn broadcast(&mut self, ev: &Event) {
        let line = encode(ev);
        self.clients
            .retain(|_, c| !c.subscribed || write_all_nonblocking(&mut c.stream, line.as_bytes()).is_ok());
    }

    pub fn broadcast_config(&mut self, wm: &Wm) {
        self.broadcast(&Event::Config { style: wm.style, effects: wm.effects, tuning: wm.tuning });
    }

    pub fn output_event(wm: &Wm) -> Event {
        Event::Output { width: wm.output.size.w, height: wm.output.size.h }
    }

    pub fn broadcast_state(&mut self, wm: &Wm) {
        self.broadcast(&Event::Windows { windows: wm.window_infos() });
        self.broadcast(&Event::Workspaces {
            active: wm.active_ws,
            count: wm.workspace_count(),
            occupied: wm.occupied(),
        });
    }

    pub fn cleanup(&self) {
        let _ = std::fs::remove_file(&self.path);
    }
}

/// Writes the whole line, waiting briefly if the peer's buffer is full;
/// a peer that stays full is dropped.
pub(crate) fn write_all_nonblocking(stream: &mut UnixStream, mut buf: &[u8]) -> std::io::Result<()> {
    let mut spins = 0;
    while !buf.is_empty() {
        match stream.write(buf) {
            Ok(0) => return Err(ErrorKind::WriteZero.into()),
            Ok(n) => buf = &buf[n..],
            Err(e) if e.kind() == ErrorKind::WouldBlock => {
                spins += 1;
                if spins > 200 {
                    return Err(e);
                }
                std::thread::sleep(std::time::Duration::from_micros(250));
            }
            Err(e) if e.kind() == ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
    }
    Ok(())
}

impl State {
    pub fn ipc_accept(&mut self, stream: UnixStream) {
        if self.ipc.clients.len() >= MAX_CLIENTS {
            return;
        }
        stream.set_nonblocking(true).ok();
        let id = self.ipc.next_id;
        self.ipc.next_id += 1;
        let Ok(read_half) = stream.try_clone() else { return };
        let (pid, uid) = crate::state::peer_cred(&stream);
        let uid = crate::users::uid_of(pid, uid);
        let token = self
            .loop_handle
            .insert_source(Generic::new(read_half, Interest::READ, Mode::Level), move |_, s, state: &mut State| {
                let mut buf = [0u8; 4096];
                // Safety: we only read from the stream.
                let stream = unsafe { s.get_mut() };
                loop {
                    match stream.read(&mut buf) {
                        Ok(0) => {
                            state.ipc.clients.remove(&id);
                            return Ok(PostAction::Remove);
                        }
                        Ok(n) => {
                            let Some(c) = state.ipc.clients.get_mut(&id) else { return Ok(PostAction::Remove) };
                            c.inbuf.extend_from_slice(&buf[..n]);
                            if c.inbuf.len() > MAX_LINE {
                                // Whole lines first: a fast writer isn't an endless one.
                                state.ipc_process(id);
                                if state.ipc.clients.get(&id).is_some_and(|c| c.inbuf.len() > MAX_LINE) {
                                    tracing::warn!("ipc: a client's line passed {MAX_LINE} bytes: dropped");
                                    state.ipc.clients.remove(&id);
                                }
                            }
                        }
                        Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                        Err(e) if e.kind() == ErrorKind::Interrupted => {}
                        Err(_) => {
                            state.ipc.clients.remove(&id);
                            return Ok(PostAction::Remove);
                        }
                    }
                }
                state.ipc_process(id);
                if state.ipc.clients.contains_key(&id) {
                    Ok(PostAction::Continue)
                } else {
                    Ok(PostAction::Remove)
                }
            })
            .ok();
        self.ipc.clients.insert(id, Client { uid, stream, subscribed: false, inbuf: Vec::new(), token });
    }

    /// Whose request it is: with a display manager it is about their own desk, and one who isn't on screen
    /// changes nothing there (its monitors, the drawing) and presses no keys.
    fn request_from(&mut self, uid: u32, req: Request) -> Vec<Event> {
        if !crate::users::display() || matches!(req, Request::TestPointer { .. } | Request::TestTouch { .. } | Request::TestPen { .. } | Request::TestFold { .. } | Request::TestKey { .. } | Request::RealKey { .. } | Request::Swipe { .. }) && uid == crate::users::primary_uid() {
            return self.handle_request(req);
        }
        let theirs = matches!(
            req,
            Request::Plugin { .. } | Request::Subscribe | Request::Close { .. } | Request::ToggleMinimize { .. } | Request::ToggleMaximize { .. } | Request::ToggleFloating { .. } | Request::MoveToWorkspace { .. }
        );
        let last = matches!(req, Request::Backlight { .. }) && crate::users::just_left(uid);
        if uid != self.wm.owner && uid != crate::users::primary_uid() && !theirs && !last {
            return vec![Event::Error { message: "not on screen".into() }];
        }
        self.on_desk(uid, |s| s.handle_request(req)).unwrap_or_else(|| vec![Event::Error { message: "not signed in".into() }])
    }

    fn ipc_process(&mut self, id: u64) {
        let mut uid;
        loop {
            let line = {
                let Some(c) = self.ipc.clients.get_mut(&id) else { return };
                uid = c.uid;
                let Some(pos) = c.inbuf.iter().position(|b| *b == b'\n') else { return };
                let line: Vec<u8> = c.inbuf.drain(..=pos).collect();
                line
            };
            let text = String::from_utf8_lossy(&line);
            let text = text.trim();
            if text.is_empty() {
                continue;
            }
            match serde_json::from_str::<Request>(text) {
                Ok(req) => {
                    if matches!(req, Request::Subscribe) {
                        if let Some(c) = self.ipc.clients.get_mut(&id) {
                            c.subscribed = true;
                        }
                    }
                    let outer = self.ipc.asking.replace(id);
                    let events = self.request_from(uid, req);
                    self.ipc.asking = outer;
                    for ev in events {
                        self.ipc.send_to(id, &ev);
                    }
                }
                Err(e) => self.ipc.send_to(id, &Event::Error { message: format!("bad request: {e}") }),
            }
        }
    }

    /// ms_host.command_answer.
    pub fn ipc_command_answer(&mut self, serial: u64, text: String) {
        if let Some(client) = self.ipc.waiting.remove(&serial) {
            self.ipc.send_to(client, &Event::Text { text });
        }
    }

    /// One request (from an IPC client, or the plugin's request_json); the
    /// replies. Subscribe answers with a snapshot (the caller subscribes).
    pub fn handle_request(&mut self, req: Request) -> Vec<Event> {
        tracing::debug!("ipc request: {req:?}");
        // Made-up input reaches what only a person may answer (the share
        // picker, the overlay's buttons): test rigs only, never on hardware.
        if matches!(req, Request::TestPointer { .. } | Request::TestTouch { .. } | Request::TestPen { .. } | Request::TestFold { .. } | Request::TestKey { .. } | Request::RealKey { .. } | Request::PluginKey { .. } | Request::PluginAxis { .. } | Request::Swipe { .. })
            && !self.test_input_allowed()
        {
            return vec![Event::Error { message: "test input is off on this session (MYSHELL_CORE_TEST_INPUT=1)".into() }];
        }
        match req {
            Request::Subscribe => {
                return vec![
                    IpcServer::output_event(&self.wm),
                    Event::Config { style: self.wm.style, effects: self.wm.effects, tuning: self.wm.tuning },
                    Event::Windows { windows: self.wm.window_infos() },
                    Event::Workspaces {
                        active: self.wm.active_ws,
                        count: self.wm.workspace_count(),
                        occupied: self.wm.occupied(),
                    },
                ];
            }
            Request::Spawn { command } => {
                self.spawn(&command);
            }
            Request::Activate { id } => {
                if self.wm.get(id).is_some_and(|w| w.minimized) {
                    self.wm.set_minimized(id, false);
                }
                self.wm.focus_window(Some(id));
                if self.wm.overview_on {
                    self.wm.set_overview(false);
                }
                self.focus_changed_by_wm();
            }
            Request::Close { id } => {
                if let Some(w) = self.wm.get(id) {
                    w.toplevel().send_close();
                }
            }
            Request::ToggleMinimize { id } => {
                let Some(w) = self.wm.get(id) else { return vec![Event::Error { message: format!("no window {id}") }] };
                if w.minimized {
                    self.wm.set_minimized(id, false);
                } else if self.wm.focus == Some(id) && w.ws == self.wm.active_ws {
                    self.wm.set_minimized(id, true);
                } else {
                    self.wm.focus_window(Some(id));
                }
                self.focus_changed_by_wm();
            }
            Request::ToggleMaximize { id } => self.wm.toggle_maximize(id),
            Request::ToggleFloating { id } => self.wm.toggle_floating(id),
            Request::SetWorkspace { index } => {
                self.wm.set_workspace(index);
                self.wm.refocus_active_workspace();
                self.focus_changed_by_wm();
            }
            Request::MoveToWorkspace { id, index } => self.wm.move_to_workspace(id, index),
            Request::ToggleOverview => self.do_action(crate::input::Action::Overview),
            Request::SetMotionStyle { style } => {
                self.wm.style = style;
                self.ipc.broadcast_config(&self.wm);
            }
            Request::SetEffects { effects } => self.set_effects(effects),
            Request::SetTuning { tuning } => self.set_tuning(tuning),
            Request::AppIcons { icons } => self.set_app_icons(icons),
            Request::Swipe { fingers, dx, dy, steps } => self.play_swipe(fingers, dx, dy, steps),
            Request::TestPen { what, x, y, pressure, eraser, code } => self.test_pen(&what, (x, y).into(), pressure, eraser, code),
            Request::TestFold { what } => {
                self.folds.remove("");
                if what != "gone" {
                    self.folds.insert(String::new(), what == "on");
                }
            }
            Request::TestTouch { what, id, x, y } => {
                use crate::touch::Finger;
                self.touch_added(String::new(), None);
                if what == "down" {
                    self.touch_wakes();
                }
                self.input_activity();
                let og = self.primary_output().map(|o| self.output_geometry(o)).unwrap_or_default();
                let at = (og.loc.x as f64 + x, og.loc.y as f64 + y).into();
                match what.as_str() {
                    "down" => self.touch_finger(id, Finger::Down(at)),
                    "move" => self.touch_finger(id, Finger::Moved(at)),
                    "up" => self.touch_finger(id, Finger::Up),
                    _ => self.touch_cancel(),
                }
                self.touch_frame();
                return vec![Event::Ok];
            }
            Request::TestPointer { x, y, button, right } => {
                // As real motion: a move alone redraws only the cursor.
                self.test_pointer(x, y, button, right);
                return vec![Event::Ok];
            }
            Request::TestKey { code, pressed } => self.test_key(code, pressed),
            Request::Activity => {
                self.input_activity();
                return vec![Event::Ok];
            }
            Request::Backlight { subsystem, name, value } => {
                if !crate::users::display() {
                    return vec![Event::Error { message: "only with a core that is the display manager".into() }];
                }
                let plain = !name.is_empty() && name.len() < 128 && !name.starts_with('.') && name.bytes().all(|b| b.is_ascii_alphanumeric() || b":_.-".contains(&b));
                if !plain || !matches!(subsystem.as_str(), "backlight" | "leds") {
                    return vec![Event::Error { message: "no such light".into() }];
                }
                self.spawn(&format!(
                    "exec busctl call --quiet org.freedesktop.login1 /org/freedesktop/login1/session/auto org.freedesktop.login1.Session SetBrightness ssu {subsystem} '{name}' {value}"
                ));
                return vec![Event::Ok];
            }
            Request::RealKey { code, pressed, made_up } => {
                self.field_key();
                use crate::secure_input::What;
                let what = if pressed { What::Press(code + 8) } else { What::Release(code + 8) };
                if made_up && !self.wm.locked && self.secure.refuses("test", what) {
                    return vec![Event::Ok];
                }
                self.input_activity();
                let time = self.time_ms();
                self.key_input((code + 8).into(), if pressed { smithay::backend::input::KeyState::Pressed } else { smithay::backend::input::KeyState::Released }, time);
                self.needs_redraw = true;
            }
            Request::PluginKey { keysym, mods, pressed } => {
                self.plugin_key_raw(keysym, mods, pressed as u32);
            }
            Request::PluginAxis { dy, v120, source } => {
                // Asked as a real scroll is (with nothing in it for a client, should the answer be no).
                let from = if source == 1 { AxisSource::Finger } else { AxisSource::Wheel };
                let none = AxisIn { source: from, time: 0, h: 0.0, v: 0.0, v120_h: None, v120_v: None, stop_h: false, stop_v: false };
                self.ask_axis(none, 0.0, dy, 0, v120, source);
            }
            Request::HeroOrigin { namespace, rect } => {
                self.wm.hero_origins.insert(namespace, [rect.x as f32, rect.y as f32, rect.w as f32, rect.h as f32]);
            }
            Request::DockIcons { icons } => {
                self.wm.dock_icons = icons.into_iter().collect();
            }
            Request::LayerStyle { namespace, style } => {
                self.wm.layer_styles.insert(namespace, style);
            }
            Request::Stats { reset } => {
                let stats = self.stats.phase(reset);
                return vec![Event::Stats { stats }];
            }
            Request::Commits { reset } => {
                let secs = self.commits_since.elapsed().as_secs_f32().max(1e-3);
                let mut rows: Vec<_> = self.commit_counts.iter().collect();
                rows.sort_by(|a, b| b.1 .0.cmp(&a.1 .0));
                let mut text = format!("over {secs:.1} s\ncommits/s  redraws/s  committer\n");
                for (who, (n, r)) in rows {
                    text += &format!("{:9.1}  {:9.1}  {who}\n", *n as f32 / secs, *r as f32 / secs);
                }
                if reset {
                    self.commit_counts.clear();
                    self.commits_since = std::time::Instant::now();
                }
                return vec![Event::Text { text }];
            }
            Request::DebugOverlay { windows_damage, blur_boxes } => {
                if let Some(on) = windows_damage {
                    if self.fx.damage_overlay.set_damage(on) {
                        tracing::info!("windows damage overlay {}", if on { "on" } else { "off" });
                    }
                }
                if let Some(on) = blur_boxes {
                    if self.fx.damage_overlay.set_boxes(on) {
                        tracing::info!("blur boxes overlay {}", if on { "on" } else { "off" });
                    }
                }
            }
            Request::BlurTrace { secs } => {
                crate::render::blur_trace::start(secs);
                tracing::info!("blur trace: recording {secs} s");
                // Records the frames that come: asks for none itself.
                return vec![Event::Ok];
            }
            Request::BlurTraceResult => {
                return vec![Event::Text { text: crate::render::blur_trace::result_json() }];
            }
            Request::Plugin { command } => {
                let Some(client) = self.ipc.asking else {
                    return vec![Event::Text { text: self.plugin_command(&command) }]; // (the plugin itself)
                };
                self.ipc.serial += 1;
                let serial = self.ipc.serial;
                self.ipc.waiting.insert(serial, client);
                let Some(text) = self.plugin_command_ask(serial, &command) else { return Vec::new() };
                self.ipc.waiting.remove(&serial);
                return vec![Event::Text { text }];
            }
            Request::GetMonitors => {
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            Request::CreateVirtualOutput { name, width, height, refresh_mhz, scale } => {
                if let Err(message) = self.create_virtual_output(&name, width, height, refresh_mhz, scale) {
                    return vec![Event::Error { message }];
                }
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            Request::RemoveVirtualOutput { name } => {
                if let Err(message) = self.remove_virtual_output(&name) {
                    return vec![Event::Error { message }];
                }
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            Request::SetMonitorMode { name, width, height, refresh_mhz } => {
                if let Err(message) = self.set_monitor_mode(&name, width, height, refresh_mhz) {
                    return vec![Event::Error { message }];
                }
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            Request::SetMonitorTransform { name, transform, passing } => {
                if let Err(message) = self.set_monitor_transform(&name, &transform, passing) {
                    return vec![Event::Error { message }];
                }
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            Request::SetMonitorScale { name, scale } => {
                if let Err(message) = self.set_monitor_scale(&name, scale) {
                    return vec![Event::Error { message }];
                }
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            Request::SetMonitorPosition { name, x, y } => {
                if let Err(message) = self.set_monitor_position(&name, x, y) {
                    return vec![Event::Error { message }];
                }
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            Request::SetMonitorPrimary { name } => {
                if let Err(message) = self.set_monitor_primary(&name) {
                    return vec![Event::Error { message }];
                }
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            Request::SetMonitorMaxWindows { name, max_windows } => {
                if let Err(message) = self.set_monitor_max_windows(&name, max_windows) {
                    return vec![Event::Error { message }];
                }
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            Request::SetMonitorVrr { name, mode } => {
                if let Err(message) = self.set_monitor_vrr(&name, &mode) {
                    return vec![Event::Error { message }];
                }
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            Request::SetMonitorTearing { name, mode } => {
                if let Err(message) = self.set_monitor_tearing(&name, &mode) {
                    return vec![Event::Error { message }];
                }
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            Request::SetMonitorColor { name, temperature_k, contrast_pct, gamma_pct, invert, saturation_pct } => {
                if let Err(message) = self.set_monitor_color(&name, temperature_k, contrast_pct, gamma_pct, invert, saturation_pct) {
                    return vec![Event::Error { message }];
                }
                return vec![Event::Monitors { monitors: self.list_monitors() }];
            }
            // The display manager's: a person signs out (the relay), systemd stops the core.
            Request::Quit if crate::users::display() => tracing::warn!("quit: not from here, this is the login screen's core"),
            Request::Quit => self.loop_signal.stop(),
        }
        self.needs_redraw = true;
        vec![Event::Ok]
    }

    /// Sends what changed this loop iteration to the subscribers.
    pub fn flush_ipc(&mut self) {
        if self.wm.ipc_dirty {
            self.wm.ipc_dirty = false;
            self.ipc.broadcast_state(&self.wm);
        }
    }
}

impl Drop for IpcServer {
    fn drop(&mut self) {
        for c in self.clients.values_mut() {
            let _ = c.token.take();
        }
        self.cleanup();
    }
}

impl State {
    /// Synthetic input over IPC: headless and nested runs, or
    /// MYSHELL_CORE_TEST_INPUT=1 set when the session started (0: off even headless,
    /// to test what a live session refuses).
    pub fn test_input_allowed(&self) -> bool {
        match stillwater_common::ipc::env_var("TEST_INPUT").as_deref() {
            Some("1") => true,
            Some("0") => false,
            _ => !matches!(self.backend, crate::state::Backend::Udev(_)),
        }
    }
}
