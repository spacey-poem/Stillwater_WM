//! Where things are drawn, told frame by frame to another program (ms_host.place_share): today the one that has a window's sound
//! come from its place (tools/spatial).
//!
//! In C terms: a page of memory (memfd) this side writes and the other only reads, an array of ms_place, each a seqlock: `seq` is
//! odd while it is written. No message, no wake-up: whoever reads takes what is there when it needs it. The plugin only says what
//! goes in which slot.

use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::sync::atomic::{fence, AtomicI64, AtomicU32, Ordering};
use std::time::Instant;

use super::abi::Handle;
use crate::scene::Space;
use crate::state::State;

pub const SLOTS: usize = 16;
const PAGE: usize = 4096;
/// Faster than this (px a second) isn't a motion but a jump: another place, from where it is at rest.
const JUMP: f32 = 12_000.0;

/// ms_place.
#[repr(C)]
struct Slot {
    seq: AtomicU32,
    on: AtomicU32,
    at_ns: AtomicI64,
    rect: [AtomicU32; 4],
    speed: [AtomicU32; 4],
}

/// What a slot shows, and what was last written there.
#[derive(Clone, Copy, Default)]
struct Shown {
    item: Handle,
    part: Option<[f32; 4]>,
    last: Option<([f32; 4], i64)>,
    speed: [f32; 4],
}

pub struct Places {
    conn: Handle,
    page: *mut Slot,
    shown: [Shown; SLOTS],
}

impl Places {
    /// The page, and its descriptor for the other side (which can't write to it, nor cut it short under us).
    fn new(conn: Handle) -> Option<(Places, OwnedFd)> {
        // Safety: a fresh descriptor, checked, then a mapping of all of it, checked; both are given back (Drop).
        unsafe {
            let fd = libc::memfd_create(c"stillwater-places".as_ptr(), libc::MFD_CLOEXEC | libc::MFD_ALLOW_SEALING);
            if fd < 0 {
                return None;
            }
            let fd = OwnedFd::from_raw_fd(fd);
            if libc::ftruncate(fd.as_raw_fd(), PAGE as libc::off_t) != 0 {
                return None;
            }
            let page = libc::mmap(std::ptr::null_mut(), PAGE, libc::PROT_READ | libc::PROT_WRITE, libc::MAP_SHARED, fd.as_raw_fd(), 0);
            if page == libc::MAP_FAILED {
                return None;
            }
            let places = Places { conn, page: page as *mut Slot, shown: Default::default() };
            let seals = libc::F_SEAL_FUTURE_WRITE | libc::F_SEAL_GROW | libc::F_SEAL_SHRINK | libc::F_SEAL_SEAL;
            (libc::fcntl(fd.as_raw_fd(), libc::F_ADD_SEALS, seals) == 0).then_some((places, fd))
        }
    }

    fn write(&self, i: usize, on: bool, at: i64, rect: [f32; 4], speed: [f32; 4]) {
        // Safety: i < SLOTS, which fit the page; atomics only, as another process reads them.
        let s = unsafe { &*self.page.add(i) };
        let seq = s.seq.load(Ordering::Relaxed);
        s.seq.store(seq.wrapping_add(1), Ordering::Relaxed);
        fence(Ordering::Release);
        s.on.store(on as u32, Ordering::Relaxed);
        s.at_ns.store(at, Ordering::Relaxed);
        for k in 0..4 {
            s.rect[k].store(rect[k].to_bits(), Ordering::Relaxed);
            s.speed[k].store(speed[k].to_bits(), Ordering::Relaxed);
        }
        s.seq.store(seq.wrapping_add(2), Ordering::Release);
    }

    fn tell(&mut self, i: usize, rect: Option<[f32; 4]>, at: i64) {
        let s = &mut self.shown[i];
        let Some(r) = rect else {
            if s.last.take().is_some() {
                s.speed = [0.0; 4];
                self.write(i, false, at, [0.0; 4], [0.0; 4]);
            }
            return;
        };
        match s.last {
            // Another monitor's frame of the same moment.
            Some((was, then)) if at <= then => {
                if was == r {
                    return;
                }
            }
            Some((was, _)) if was == r && s.speed == [0.0; 4] => return,
            Some((was, then)) => s.speed = speed(was, r, at - then, s.speed),
            None => s.speed = [0.0; 4],
        }
        s.last = Some((r, at));
        let v = s.speed;
        self.write(i, true, at, r, v);
    }
}

impl Drop for Places {
    fn drop(&mut self) {
        // Safety: ours, and nothing else points into it.
        unsafe { libc::munmap(self.page as *mut libc::c_void, PAGE) };
    }
}

/// px a second from one frame to the next, evened out over two: a hand's steps aren't even.
fn speed(was: [f32; 4], now: [f32; 4], ns: i64, before: [f32; 4]) -> [f32; 4] {
    let dt = ns as f32 / 1e9;
    if dt > 0.1 {
        return [0.0; 4]; // it rested, and this is its first step
    }
    let v: [f32; 4] = std::array::from_fn(|k| (now[k] - was[k]) / dt);
    if v.iter().any(|v| v.abs() > JUMP) {
        return [0.0; 4];
    }
    std::array::from_fn(|k| if v[k] == 0.0 { 0.0 } else if before[k] == 0.0 { v[k] } else { (v[k] + before[k]) / 2.0 })
}

/// CLOCK_MONOTONIC, ns, at `at`.
fn monotonic(at: Instant) -> i64 {
    let mut ts = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    // Safety: a valid timespec out pointer.
    unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut ts) };
    let now = Instant::now();
    let ns = ts.tv_sec * 1_000_000_000 + ts.tv_nsec;
    ns + at.saturating_duration_since(now).as_nanos() as i64 - now.saturating_duration_since(at).as_nanos() as i64
}

impl State {
    /// place_share: `item` in slot `slot` of the page of `conn`, made and sent there the first time.
    pub fn plugin_place_share(&mut self, conn: Handle, slot: u32, item: Handle, part: Option<[f32; 4]>) {
        let i = slot as usize;
        if i >= SLOTS || !self.plugin.sockets.conns.contains_key(&conn) {
            return;
        }
        if self.plugin.places.as_ref().is_none_or(|p| p.conn != conn) {
            if item == 0 {
                return;
            }
            let Some((places, fd)) = Places::new(conn) else {
                tracing::warn!("plugin: no memory to share places in");
                return;
            };
            if !self.plugin_socket_send_fd(conn, b"EVENT:PLACES\n", fd.as_raw_fd()) {
                return;
            }
            self.plugin.places = Some(places);
        }
        let at = monotonic(self.seen_next());
        let rect = self.place_of(item, part);
        let Some(p) = &mut self.plugin.places else { return };
        let s = &mut p.shown[i];
        if s.item != item {
            // Something else: from rest.
            (s.item, s.last, s.speed) = (item, s.last.map(|(r, _)| (r, i64::MIN / 2)), [0.0; 4]);
        }
        s.part = part;
        p.tell(i, rect, at);
    }

    /// Before each frame, with every motion stepped to when it will be seen.
    pub fn plugin_places_tell(&mut self) {
        let Some(mut p) = self.plugin.places.take() else { return };
        if !self.plugin.sockets.conns.contains_key(&p.conn) {
            return; // the page goes with it
        }
        let at = monotonic(self.seen_next());
        for i in 0..SLOTS {
            let s = p.shown[i];
            if s.item != 0 {
                p.tell(i, self.place_of(s.item, s.part), at);
            }
        }
        self.plugin.places = Some(p);
    }

    /// Another plugin: it says anew what goes where.
    pub fn plugin_places_forget(&mut self) {
        if let Some(p) = &mut self.plugin.places {
            for i in 0..SLOTS {
                p.tell(i, None, 0);
                p.shown[i] = Shown::default();
            }
        }
    }

    /// When the frame being made is seen: what motions were stepped to.
    fn seen_next(&self) -> Instant {
        self.last_tick.max(Instant::now())
    }

    /// Where a window or node is drawn now (main output px): as scene::build has it, a window's box where a reveal has it.
    fn place_of(&self, item: Handle, part: Option<[f32; 4]>) -> Option<[f32; 4]> {
        let on = |id: u32| self.wm.extra_output(id).map_or((0.0, 0.0), |o| (o.rect.loc.x as f32, o.rect.loc.y as f32));
        if let Some(n) = self.wm.nodes.get(&item) {
            if !n.placed || n.attach.is_some() {
                return None;
            }
            let r = self.wm.map_space(n.space, n.rect.value());
            let (ox, oy) = if let Space::Output(o) = n.space { on(o) } else { (0.0, 0.0) };
            let k = self.wm.space_zoom(n.space);
            let r = part.map_or(r, |p| [r[0] + p[0] * k, r[1] + p[1] * k, p[2] * k, p[3] * k]);
            return Some([r[0] + ox, r[1] + oy, r[2], r[3]]);
        }
        let id = self.plugin.handles.object_id(item)?;
        let w = self.wm.wins.iter().find(|w| w.surface_id() == id)?;
        let (mut r, _) = self.wm.window_screen_rect(w)?;
        if let Some(rv) = self.wm.items.get(&id).and_then(|p| p.reveal.as_ref()) {
            let g = w.geo_size();
            if g.w > 0 && g.h > 0 {
                let (kx, ky, b) = (r[2] / g.w as f32, r[3] / g.h as f32, rv.rect.value());
                r = [r[0] + b[0] * kx, r[1] + b[1] * ky, b[2].max(0.0) * kx, b[3].max(0.0) * ky];
            }
        }
        let (ox, oy) = on(self.wm.win_output(w));
        Some([r[0] + ox, r[1] + oy, r[2], r[3]])
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const MS: i64 = 1_000_000;

    fn read(p: &Places, i: usize) -> (u32, u32, f32, f32) {
        let s = unsafe { &*p.page.add(i) };
        let f = |a: &AtomicU32| f32::from_bits(a.load(Ordering::Relaxed));
        (s.seq.load(Ordering::Relaxed), s.on.load(Ordering::Relaxed), f(&s.rect[0]), f(&s.speed[0]))
    }

    #[test]
    fn as_plugin_h_has_it() {
        assert_eq!(std::mem::size_of::<Slot>(), 48);
        assert_eq!(std::mem::offset_of!(Slot, at_ns), 8);
        assert_eq!(std::mem::offset_of!(Slot, rect), 16);
        assert_eq!(std::mem::offset_of!(Slot, speed), 32);
        assert!(std::mem::size_of::<Slot>() * SLOTS <= PAGE);
    }

    #[test]
    fn a_motion_has_a_speed_and_a_rest_has_none() {
        let (mut p, fd) = Places::new(1).unwrap();
        let at = |x: f32| Some([x, 0.0, 100.0, 100.0]);
        p.tell(3, at(0.0), 100 * MS);
        assert_eq!(read(&p, 3), (2, 1, 0.0, 0.0));
        p.tell(3, at(10.0), 110 * MS);
        assert_eq!(read(&p, 3), (4, 1, 10.0, 1000.0));
        p.tell(3, at(10.0), 120 * MS); // stopped: said once
        p.tell(3, at(10.0), 130 * MS);
        assert_eq!(read(&p, 3), (6, 1, 10.0, 0.0));
        p.tell(3, at(900.0), 140 * MS); // a jump
        assert_eq!(read(&p, 3), (8, 1, 900.0, 0.0));
        p.tell(3, None, 150 * MS);
        p.tell(3, None, 160 * MS);
        assert_eq!(read(&p, 3), (10, 0, 0.0, 0.0));
        // The other side can't write to it.
        let there = unsafe { libc::mmap(std::ptr::null_mut(), PAGE, libc::PROT_READ | libc::PROT_WRITE, libc::MAP_SHARED, fd.as_raw_fd(), 0) };
        assert_eq!(there, libc::MAP_FAILED);
    }
}
