//! Secure input: while a card of the critical overlay has the keyboard (a
//! password prompt) or holds the whole screen (a modal card), input goes to
//! the interface layer and nowhere else. The plugin says when
//! (ms_host.secure_input, a mask); then
//!   - keys: every press is the plugin's, before shortcut inhibition, game
//!     mode and the core's bindings (VT switching stays), and never a
//!     client's (input.rs, key_deliver);
//!   - pointer: no client is under it, on any monitor: no motion, click or
//!     scroll reaches one (State::surface_under, on_pointer_button);
//!   - the keyboards and pointers are grabbed (EVIOCGRAB): another program
//!     that can open /dev/input/event* reads nothing meanwhile;
//!   - input made up through /dev/uinput is refused, so no program answers a
//!     card by itself. A key remapper (keyd, kanata) types through uinput
//!     too: root allows it with the file ALLOW_VIRTUAL.
//!
//! What isn't covered: root, and /dev/uhid (Bluetooth keyboards and mice are
//! uhid devices, a made-up one can't be told from them: who may open it is
//! udev's to say).

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::io;
use std::os::fd::{AsRawFd, OwnedFd, RawFd};
use std::path::Path;
use std::rc::Rc;

use smithay::backend::input::{ButtonState, Device, Event, InputBackend, InputEvent, KeyState, KeyboardKeyEvent, PointerButtonEvent, ProximityState,
    TabletToolButtonEvent, TabletToolProximityEvent, TabletToolTipEvent, TabletToolTipState,
};
use smithay::reexports::input::LibinputInterface;

use crate::state::State;

/// ms_secure_input (plugin.h).
pub const KEYS: u32 = 1;
pub const POINTER: u32 = 2;

/// Root's word that made-up input is this machine's own (a key remapper).
const ALLOW_VIRTUAL: &str = "/etc/stillwater/allow-virtual-input";

#[derive(Default)]
pub struct SecureInput {
    mask: u32,
    allow_virtual: bool,
    /// Buttons pressed on a card: their releases are kept from clients too.
    pub buttons: Vec<u32>,
    /// Presses refused (device, code): their releases are dropped as well.
    refused: Vec<(String, u32)>,
}

/// What an event would do, for refuses().
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum What {
    Press(u32),
    Release(u32),
    /// Motion, scroll, gestures.
    Other,
    /// The end of a gesture: harmless, and one begun before may need it.
    End,
}

impl SecureInput {
    pub fn keys(&self) -> bool {
        self.mask & KEYS != 0
    }
    pub fn pointer(&self) -> bool {
        self.mask & POINTER != 0
    }

    /// Whether to drop an event of the uinput device `dev`.
    pub fn refuses(&mut self, dev: &str, what: What) -> bool {
        if let What::Release(code) = what {
            // Of a press from before the card: it goes, or the key would stick.
            let at = self.refused.iter().position(|(d, c)| d == dev && *c == code);
            return at.map(|i| self.refused.swap_remove(i)).is_some();
        }
        if self.mask == 0 || self.allow_virtual {
            return false;
        }
        match what {
            What::Press(code) => {
                self.refused.push((dev.to_string(), code));
                true
            }
            What::Other => true,
            _ => false,
        }
    }

    fn idle(&self) -> bool {
        self.mask == 0 && self.refused.is_empty()
    }
}

/// A device made through /dev/uinput, by where it is in sysfs. (uhid's are
/// under devices/virtual/misc/uhid.)
pub fn is_uinput(syspath: &Path) -> bool {
    syspath.starts_with("/sys/devices/virtual/input")
}

fn root_allows(path: &str) -> bool {
    use std::os::unix::fs::MetadataExt;
    std::fs::symlink_metadata(path).is_ok_and(|m| m.is_file() && m.uid() == 0)
}

fn event_device<B: InputBackend>(event: &InputEvent<B>) -> Option<(B::Device, What)> {
    use InputEvent::*;
    Some(match event {
        Keyboard { event } => {
            let code = event.key_code().raw();
            (event.device(), if event.state() == KeyState::Pressed { What::Press(code) } else { What::Release(code) })
        }
        PointerButton { event } => {
            let code = event.button_code();
            (event.device(), if event.state() == ButtonState::Pressed { What::Press(code) } else { What::Release(code) })
        }
        PointerMotion { event } => (event.device(), What::Other),
        PointerMotionAbsolute { event } => (event.device(), What::Other),
        PointerAxis { event } => (event.device(), What::Other),
        GestureSwipeBegin { event } => (event.device(), What::Other),
        GestureSwipeUpdate { event } => (event.device(), What::Other),
        GestureSwipeEnd { event } => (event.device(), What::End),
        GesturePinchBegin { event } => (event.device(), What::Other),
        GesturePinchUpdate { event } => (event.device(), What::Other),
        GesturePinchEnd { event } => (event.device(), What::End),
        GestureHoldBegin { event } => (event.device(), What::Other),
        GestureHoldEnd { event } => (event.device(), What::End),
        TouchDown { event } => (event.device(), What::Other),
        TouchMotion { event } => (event.device(), What::Other),
        TouchUp { event } => (event.device(), What::End),
        TouchCancel { event } => (event.device(), What::End),
        TabletToolProximity { event } => (event.device(), if event.state() == ProximityState::Out { What::End } else { What::Other }),
        TabletToolAxis { event } => (event.device(), What::Other),
        TabletToolTip { event } => (event.device(), if event.tip_state() == TabletToolTipState::Up { What::End } else { What::Other }),
        TabletToolButton { event } => (event.device(), if event.button_state() == ButtonState::Released { What::End } else { What::Other }),
        _ => return None,
    })
}

impl State {
    /// ms_host.secure_input.
    pub fn set_secure_input(&mut self, mask: u32) {
        let mask = mask & (KEYS | POINTER);
        let was = std::mem::replace(&mut self.secure.mask, mask);
        if was == mask {
            return;
        }
        if was == 0 {
            self.secure.allow_virtual = root_allows(ALLOW_VIRTUAL);
        }
        if let crate::state::Backend::Udev(u) = &self.backend {
            u.grabs.borrow_mut().set(mask != 0, &mut evdev_grab);
        }
        tracing::debug!("secure input: {}{}", if mask & KEYS != 0 { "keys " } else { "" }, if mask & POINTER != 0 { "pointer" } else { "" });
        // Asked from inside the plugin's hooks, where the pointer may be locked.
        if (was ^ mask) & POINTER != 0 {
            self.loop_handle.insert_idle(|state| {
                if !state.wm.locked {
                    state.refresh_pointer_focus(false);
                    state.needs_redraw = true;
                }
            });
        }
    }

    /// Made-up input the overlay must not get (process_input_event).
    pub fn secure_refuses<B: InputBackend>(&mut self, event: &InputEvent<B>) -> bool {
        if self.secure.idle() || self.wm.locked {
            return false;
        }
        let Some((device, what)) = event_device(event) else { return false };
        if !device.syspath().is_some_and(|p| is_uinput(&p)) {
            return false;
        }
        self.secure.refuses(&device.id(), what)
    }
}

// ── Grabbing the devices ─────────────────────────────────────────────────

/// The devices libinput has open that are worth reading: keyboards, mice,
/// touchpads. Not the lid switch or the power button: logind reads those.
#[derive(Default)]
pub struct Grabs {
    on: bool,
    /// Descriptor -> its path, and whether it is grabbed.
    fds: BTreeMap<RawFd, (String, bool)>,
}

type GrabFn<'a> = &'a mut dyn FnMut(RawFd, bool) -> io::Result<()>;

impl Grabs {
    pub fn set(&mut self, on: bool, grab: GrabFn) {
        self.on = on;
        for (fd, (path, held)) in &mut self.fds {
            if *held != on {
                *held = grab_one(*fd, path, on, grab);
            }
        }
    }

    fn opened(&mut self, fd: RawFd, path: String, grab: GrabFn) {
        let held = self.on && grab_one(fd, &path, true, grab);
        self.fds.insert(fd, (path, held));
    }

    fn closing(&mut self, fd: RawFd) {
        self.fds.remove(&fd); // the kernel lets go of a closed one
    }
}

/// Whether it is grabbed now.
fn grab_one(fd: RawFd, path: &str, on: bool, grab: GrabFn) -> bool {
    match grab(fd, on) {
        Ok(()) => on,
        Err(e) if on => {
            // EBUSY: another program holds it, and we get nothing from it either.
            tracing::warn!("secure input: {path} not grabbed: {e}");
            false
        }
        Err(_) => false, // revoked (a VT switch) or gone
    }
}

/// _IOW('E', 0x90, int)
const EVIOCGRAB: u32 = 0x4004_4590;

pub fn evdev_grab(fd: RawFd, on: bool) -> io::Result<()> {
    // Safety: an ioctl with an int argument on a descriptor libinput keeps open.
    match unsafe { libc::ioctl(fd, EVIOCGRAB as _, on as libc::c_int) } {
        r if r < 0 => Err(io::Error::last_os_error()),
        _ => Ok(()),
    }
}

/// A device's EV_KEY bits (KEY_MAX 0x2ff).
type KeyBits = [u8; 96];

fn key_bits(fd: RawFd) -> Option<KeyBits> {
    let mut bits: KeyBits = [0; 96];
    // EVIOCGBIT(EV_KEY, 96): _IOC(_IOC_READ, 'E', 0x20 + 1, 96)
    let req: u32 = (2 << 30) | (96 << 16) | (0x45 << 8) | 0x21;
    // Safety: the kernel writes at most the 96 bytes the request names.
    let r = unsafe { libc::ioctl(fd, req as _, bits.as_mut_ptr()) };
    (r >= 0).then_some(bits)
}

/// It types (letters, or a number pad) or it points.
fn worth_grabbing(bits: &KeyBits) -> bool {
    const KEY_1: usize = 2;
    const KEY_A: usize = 30;
    const KEY_KP1: usize = 79;
    const BTN_LEFT: usize = 0x110;
    const BTN_TOUCH: usize = 0x14a;
    [KEY_1, KEY_A, KEY_KP1, BTN_LEFT, BTN_TOUCH].iter().any(|k| bits[k / 8] & (1 << (k % 8)) != 0)
}

/// libinput's way to open devices (the session's), noting the ones to grab.
pub struct GrabbingInterface<I> {
    pub inner: I,
    pub grabs: Rc<RefCell<Grabs>>,
}

impl<I: LibinputInterface> LibinputInterface for GrabbingInterface<I> {
    fn open_restricted(&mut self, path: &Path, flags: i32) -> Result<OwnedFd, i32> {
        let fd = self.inner.open_restricted(path, flags)?;
        let raw = fd.as_raw_fd();
        if key_bits(raw).is_some_and(|b| worth_grabbing(&b)) {
            self.grabs.borrow_mut().opened(raw, path.display().to_string(), &mut evdev_grab);
        }
        Ok(fd)
    }

    fn close_restricted(&mut self, fd: OwnedFd) {
        self.grabs.borrow_mut().closing(fd.as_raw_fd());
        self.inner.close_restricted(fd);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn uinput_devices_by_sysfs() {
        assert!(is_uinput(Path::new("/sys/devices/virtual/input/input23/event16")));
        // Bluetooth's (uhid), USB's, the laptop's own.
        assert!(!is_uinput(Path::new("/sys/devices/virtual/misc/uhid/0005:413C:250C.0006/input/input21/event15")));
        assert!(!is_uinput(Path::new("/sys/devices/platform/i8042/serio0/input/input2/event2")));
    }

    #[test]
    fn made_up_input_is_refused_only_while_secure() {
        let mut s = SecureInput::default();
        assert!(!s.refuses("v", What::Press(30)));
        s.mask = KEYS;
        // Pressed before the card: its release goes through.
        assert!(!s.refuses("v", What::Release(30)));
        assert!(s.refuses("v", What::Press(31)));
        assert!(s.refuses("v", What::Other));
        assert!(!s.refuses("v", What::End));
        // Refused, then the card goes: the release of it is still dropped, once.
        s.mask = 0;
        assert!(!s.idle());
        assert!(!s.refuses("other", What::Release(31)));
        assert!(s.refuses("v", What::Release(31)));
        assert!(!s.refuses("v", What::Release(31)));
        assert!(s.idle());
        // Root allows a remapper.
        s.mask = KEYS;
        s.allow_virtual = true;
        assert!(!s.refuses("v", What::Press(31)));
    }

    #[test]
    fn grabs_follow_the_mask_and_the_devices() {
        let mut g = Grabs::default();
        let mut log = Vec::new();
        g.opened(5, "a".into(), &mut |f, on| Ok(log.push((f, on))));
        assert!(log.is_empty());
        g.set(true, &mut |f, on| Ok(log.push((f, on))));
        // Plugged in while a card is up.
        g.opened(6, "b".into(), &mut |f, on| Ok(log.push((f, on))));
        g.set(true, &mut |f, on| Ok(log.push((f, on))));
        assert_eq!(log, [(5, true), (6, true)]);
        // Unplugged: nothing to let go of; a held one is.
        g.closing(5);
        g.set(false, &mut |f, on| Ok(log.push((f, on))));
        assert_eq!(log, [(5, true), (6, true), (6, false)]);
        // Someone else's grab: not ours to release, tried again next time.
        g.set(true, &mut |_, _| Err(io::Error::from_raw_os_error(libc::EBUSY)));
        g.set(false, &mut |f, on| Ok(log.push((f, on))));
        assert_eq!(log.len(), 3);
    }

    #[test]
    fn only_keyboards_and_pointers_are_grabbed() {
        let with = |keys: &[usize]| {
            let mut b: KeyBits = [0; 96];
            keys.iter().for_each(|k| b[k / 8] |= 1 << (k % 8));
            worth_grabbing(&b)
        };
        assert!(with(&[30, 28]));
        assert!(with(&[0x110]));
        assert!(!with(&[116])); // the power button
        assert!(!with(&[])); // the lid
        assert!(!with(&[113, 114, 115])); // a headset's volume keys
    }
}
