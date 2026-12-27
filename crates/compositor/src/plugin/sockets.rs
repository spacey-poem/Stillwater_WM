//! Unix sockets a plugin listens on (the shell's myshell-wm.sock): the
//! compositor owns the listener and every connection, so they outlive
//! plugin reloads, and hands the plugin one line at a time.

use std::collections::HashMap;
use std::io::{ErrorKind, Read};
use std::os::fd::AsRawFd;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::PathBuf;

use smithay::reexports::calloop::generic::Generic;
use smithay::reexports::calloop::{Interest, Mode, PostAction, RegistrationToken};

use super::abi::*;
use crate::state::State;

/// A line that never ends is a wedged peer: drop it.
const MAX_LINE: usize = 4 * 1024 * 1024;

pub struct Listener {
    pub path: PathBuf,
    _token: Option<RegistrationToken>,
}

pub struct Conn {
    pub listener: Handle,
    stream: UnixStream,
    inbuf: Vec<u8>,
    pub tag: Vec<u8>,
    pub pid: u32,
    _token: Option<RegistrationToken>,
}

#[derive(Default)]
pub struct Sockets {
    pub listeners: HashMap<Handle, Listener>,
    pub conns: HashMap<Handle, Conn>,
}

impl Drop for Sockets {
    fn drop(&mut self) {
        for l in self.listeners.values().filter(|l| !l.path.as_os_str().is_empty()) {
            let _ = std::fs::remove_file(&l.path);
        }
    }
}

fn resolve(path: &str) -> PathBuf {
    let p = PathBuf::from(path);
    if p.is_absolute() {
        return p;
    }
    std::env::var_os("XDG_RUNTIME_DIR").map(PathBuf::from).unwrap_or_else(std::env::temp_dir).join(p)
}

fn peer_pid(stream: &UnixStream) -> u32 {
    let mut cred = libc::ucred { pid: 0, uid: 0, gid: 0 };
    let mut len = std::mem::size_of::<libc::ucred>() as libc::socklen_t;
    // Safety: a valid socket fd and a ucred-sized buffer.
    let rc = unsafe {
        libc::getsockopt(
            stream.as_raw_fd(),
            libc::SOL_SOCKET,
            libc::SO_PEERCRED,
            &mut cred as *mut libc::ucred as *mut libc::c_void,
            &mut len,
        )
    };
    if rc == 0 {
        cred.pid as u32
    } else {
        0
    }
}

impl State {
    pub fn plugin_socket_listen(&mut self, path: &str) -> Handle {
        let path = resolve(path);
        if let Some((h, _)) = self.plugin.sockets.listeners.iter().find(|(_, l)| l.path == path) {
            return *h;
        }
        let _ = std::fs::remove_file(&path);
        let listener = match UnixListener::bind(&path) {
            Ok(l) => l,
            Err(e) => {
                tracing::warn!(target: "plugin", "socket_listen {}: {e}", path.display());
                return 0;
            }
        };
        tracing::info!("plugin socket at {}", path.display());
        self.plugin_socket_add(listener, path)
    }

    /// A listening socket made elsewhere (another account's myshell-wm.sock,
    /// from the helper): taken over, kept across reloads like the others,
    /// its path left alone.
    pub fn plugin_socket_listen_fd(&mut self, fd: i32) -> Handle {
        use std::os::fd::{FromRawFd, OwnedFd};
        if fd < 0 {
            return 0;
        }
        // Safety: the caller hands the fd over.
        let listener = UnixListener::from(unsafe { OwnedFd::from_raw_fd(fd) });
        self.plugin_socket_add(listener, PathBuf::new())
    }

    fn plugin_socket_add(&mut self, listener: UnixListener, path: PathBuf) -> Handle {
        listener.set_nonblocking(true).ok();
        let h = self.plugin.handles.fresh();
        let uid = self.desk_uid();
        let token = self
            .loop_handle
            .insert_source(Generic::new(listener, Interest::READ, Mode::Level), move |_, l, state: &mut State| {
                loop {
                    match l.accept() {
                        Ok((stream, _)) => {
                            if state.on_desk(uid, |s| s.plugin_socket_accept(h, stream)).is_none() {
                                return Ok(PostAction::Remove);
                            }
                        }
                        Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                        Err(e) => {
                            tracing::warn!("plugin socket accept: {e}");
                            break;
                        }
                    }
                }
                Ok(PostAction::Continue)
            })
            .ok();
        self.plugin.sockets.listeners.insert(h, Listener { path, _token: token });
        h
    }

    fn plugin_socket_accept(&mut self, listener: Handle, stream: UnixStream) {
        stream.set_nonblocking(true).ok();
        let Ok(read_half) = stream.try_clone() else { return };
        let pid = peer_pid(&stream);
        let h = self.plugin.handles.fresh();
        let uid = self.desk_uid();
        let token = self
            .loop_handle
            .insert_source(Generic::new(read_half, Interest::READ, Mode::Level), move |_, s, state: &mut State| {
                // Safety: we only read from the stream.
                let stream = unsafe { s.get_mut() };
                let mut buf = [0u8; 8192];
                let mut got = Vec::new();
                let mut closed = false;
                loop {
                    match stream.read(&mut buf) {
                        Ok(0) => {
                            closed = true;
                            break;
                        }
                        Ok(n) => got.extend_from_slice(&buf[..n]),
                        Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                        Err(e) if e.kind() == ErrorKind::Interrupted => {}
                        Err(_) => {
                            closed = true;
                            break;
                        }
                    }
                }
                let goes_on = state.on_desk(uid, |state| {
                    let Some(c) = state.plugin.sockets.conns.get_mut(&h) else { return false };
                    c.inbuf.extend_from_slice(&got);
                    state.plugin_socket_lines(h);
                    if closed {
                        state.plugin_socket_gone(h);
                    }
                    state.plugin.sockets.conns.contains_key(&h)
                });
                Ok(if goes_on == Some(true) { PostAction::Continue } else { PostAction::Remove })
            })
            .ok();
        self.plugin.sockets.conns.insert(h, Conn { listener, stream, inbuf: Vec::new(), tag: Vec::new(), pid, _token: token });
        self.plugin_call(|m| {
            if let Some(f) = m.socket_open {
                unsafe { f(m.this, listener, h, pid, MsStr::EMPTY) }
            }
        });
    }

    /// Hands the plugin every complete line the connection has sent.
    fn plugin_socket_lines(&mut self, h: Handle) {
        let lines: Vec<Vec<u8>> = {
            let Some(c) = self.plugin.sockets.conns.get_mut(&h) else { return };
            let mut lines = Vec::new();
            while let Some(pos) = c.inbuf.iter().position(|b| *b == b'\n') {
                let mut line: Vec<u8> = c.inbuf.drain(..=pos).collect();
                line.pop();
                if line.last() == Some(&b'\r') {
                    line.pop();
                }
                lines.push(line);
            }
            if c.inbuf.len() > MAX_LINE {
                c.inbuf.clear();
                tracing::warn!("plugin socket: a line over {MAX_LINE} bytes; dropped");
            }
            lines
        };
        for line in lines {
            if !self.plugin.sockets.conns.contains_key(&h) {
                break;
            }
            self.plugin_call(|m| {
                if let Some(f) = m.socket_data {
                    unsafe { f(m.this, h, line.as_ptr() as *const std::ffi::c_char, line.len()) }
                }
            });
        }
    }

    /// The peer hung up.
    fn plugin_socket_gone(&mut self, h: Handle) {
        if self.plugin.sockets.conns.remove(&h).is_some() {
            self.plugin_call(|m| {
                if let Some(f) = m.socket_closed {
                    unsafe { f(m.this, h) }
                }
            });
        }
    }

    pub fn plugin_socket_send(&mut self, h: Handle, bytes: &[u8]) -> bool {
        let ok = match self.plugin.sockets.conns.get_mut(&h) {
            Some(c) => crate::ipc::write_all_nonblocking(&mut c.stream, bytes).is_ok(),
            None => return false,
        };
        if !ok {
            self.plugin_socket_close(h);
        }
        ok
    }

    /// A line with a file descriptor alongside (SCM_RIGHTS): the receiver
    /// gets its own copy; the caller keeps `fd`.
    pub fn plugin_socket_send_fd(&mut self, h: Handle, bytes: &[u8], fd: i32) -> bool {
        let Some(c) = self.plugin.sockets.conns.get_mut(&h) else { return false };
        let sock = c.stream.as_raw_fd();
        let mut iov = libc::iovec { iov_base: bytes.as_ptr() as *mut libc::c_void, iov_len: bytes.len() };
        // Safety: a control buffer sized by CMSG_SPACE for one int, filled
        // through the CMSG_* accessors; sendmsg on our own socket.
        let sent = unsafe {
            let space = libc::CMSG_SPACE(std::mem::size_of::<i32>() as u32) as usize;
            let mut control = vec![0u8; space];
            let mut msg: libc::msghdr = std::mem::zeroed();
            msg.msg_iov = &mut iov;
            msg.msg_iovlen = 1;
            msg.msg_control = control.as_mut_ptr() as *mut libc::c_void;
            msg.msg_controllen = space as _;
            let cmsg = libc::CMSG_FIRSTHDR(&msg);
            (*cmsg).cmsg_level = libc::SOL_SOCKET;
            (*cmsg).cmsg_type = libc::SCM_RIGHTS;
            (*cmsg).cmsg_len = libc::CMSG_LEN(std::mem::size_of::<i32>() as u32) as _;
            std::ptr::write_unaligned(libc::CMSG_DATA(cmsg) as *mut i32, fd);
            libc::sendmsg(sock, &msg, libc::MSG_NOSIGNAL)
        };
        if sent < 0 {
            self.plugin_socket_close(h);
            return false;
        }
        // The fd went with the first byte; the rest of a long line as usual.
        let sent = sent as usize;
        sent >= bytes.len() || self.plugin_socket_send(h, &bytes[sent..])
    }

    /// Its read source isn't removed here (this may run inside it): the
    /// shutdown wakes it, it finds the connection gone and removes itself.
    /// (A listener too: nobody connects any more.)
    pub fn plugin_socket_close(&mut self, h: Handle) {
        if let Some(l) = self.plugin.sockets.listeners.remove(&h) {
            if let Some(t) = l._token {
                self.loop_handle.remove(t);
            }
            return;
        }
        if let Some(c) = self.plugin.sockets.conns.remove(&h) {
            let _ = c.stream.shutdown(std::net::Shutdown::Both);
        }
    }
}
