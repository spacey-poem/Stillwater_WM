//! DRM timelines (explicit sync): a dead core can't say any more that it's done with a picture; we say it for it.

use std::fs::File;
use std::os::fd::{AsRawFd, OwnedFd};

pub struct Fences {
    card: Option<File>,
}

#[repr(C)]
struct Handle {
    handle: u32,
    flags: u32,
    fd: i32,
    pad: u32,
}
#[repr(C)]
struct Points {
    handles: u64,
    points: u64,
    count: u32,
    flags: u32,
}

fn call<T>(card: &File, nr: u64, arg: &mut T) -> bool {
    let what = (3u64 << 30) | ((std::mem::size_of::<T>() as u64) << 16) | ((b'd' as u64) << 8) | nr;
    unsafe { libc::ioctl(card.as_raw_fd(), what as _, arg as *mut T) == 0 }
}

impl Fences {
    /// Any card that knows timelines will do: they are the kernel's, no card's.
    pub fn new() -> Self {
        let card = (128..144).find_map(|n| {
            let card = File::options().read(true).write(true).open(format!("/dev/dri/renderD{n}")).ok()?;
            let mut cap = [0x14u64, 0]; // DRM_CAP_SYNCOBJ_TIMELINE
            (call(&card, 0x0c, &mut cap) && cap[1] != 0).then_some(card)
        });
        Self { card }
    }

    /// The point is reached, if it wasn't yet.
    pub fn reach(&self, timeline: &OwnedFd, point: u64) -> bool {
        let Some(card) = &self.card else { return false };
        let mut h = Handle { handle: 0, flags: 0, fd: timeline.as_raw_fd(), pad: 0 };
        if !call(card, 0xc2, &mut h) {
            return false;
        }
        let (handle, mut now) = (h.handle, 0u64);
        let mut q = Points { handles: &handle as *const u32 as u64, points: &mut now as *mut u64 as u64, count: 1, flags: 0 };
        let known = call(card, 0xcb, &mut q);
        let now = unsafe { std::ptr::read_volatile(&now) };
        let ok = known && now >= point || {
            let mut s = Points { handles: &handle as *const u32 as u64, points: &point as *const u64 as u64, count: 1, flags: 0 };
            call(card, 0xcd, &mut s)
        };
        call(card, 0xc0, &mut [handle, 0u32]);
        ok
    }
}
