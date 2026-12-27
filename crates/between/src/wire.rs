//! One end of a Wayland connection: bytes and descriptors in and out of a socket, never waiting. A message is a header (object, size
//! and number) and its arguments, each padded to 4 bytes; descriptors go beside the bytes, in order.

use std::collections::VecDeque;
use std::io;
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd};
use std::os::unix::net::UnixStream;
use std::rc::Rc;

/// What is held for an end that doesn't read; past this it's given up (and past a quarter nothing more is read for it).
pub const MOST: usize = 16 << 20;
/// libwayland takes this many descriptors a message.
const FDS: usize = 28;

pub struct Wire {
    pub sock: UnixStream,
    got: Vec<u8>,
    at: usize,
    pub fds: VecDeque<OwnedFd>,
    out: Vec<u8>,
    gone: usize,
    // A descriptor and where in `out` its message starts.
    out_fds: VecDeque<(usize, Rc<OwnedFd>)>,
}

impl Wire {
    pub fn new(sock: UnixStream) -> io::Result<Self> {
        sock.set_nonblocking(true)?;
        Ok(Self { sock, got: Vec::new(), at: 0, fds: VecDeque::new(), out: Vec::new(), gone: 0, out_fds: VecDeque::new() })
    }

    /// Takes what has arrived. False: the other end is gone.
    pub fn read(&mut self) -> bool {
        self.got.drain(..self.at);
        self.at = 0;
        // A few rounds at most: the others want their turn.
        for _ in 0..4 {
            let was = self.got.len();
            self.got.resize(was + 65536, 0);
            let mut space = [0u64; 160]; // (253 descriptors, the kernel's most, and the header)
            let mut iov = libc::iovec { iov_base: self.got[was..].as_mut_ptr().cast(), iov_len: 65536 };
            let mut m: libc::msghdr = unsafe { std::mem::zeroed() };
            m.msg_iov = &mut iov;
            m.msg_iovlen = 1;
            m.msg_control = space.as_mut_ptr().cast();
            m.msg_controllen = std::mem::size_of_val(&space) as _;
            let n = unsafe { libc::recvmsg(self.sock.as_raw_fd(), &mut m, libc::MSG_DONTWAIT | libc::MSG_CMSG_CLOEXEC) };
            self.got.truncate(was + n.max(0) as usize);
            if n < 0 {
                let e = io::Error::last_os_error();
                return matches!(e.kind(), io::ErrorKind::WouldBlock | io::ErrorKind::Interrupted);
            }
            unsafe {
                let mut c = libc::CMSG_FIRSTHDR(&m);
                while !c.is_null() {
                    if (*c).cmsg_level == libc::SOL_SOCKET && (*c).cmsg_type == libc::SCM_RIGHTS {
                        let many = ((*c).cmsg_len as usize - libc::CMSG_LEN(0) as usize) / 4;
                        let data = libc::CMSG_DATA(c).cast::<RawFd>();
                        for i in 0..many {
                            self.fds.push_back(OwnedFd::from_raw_fd(data.add(i).read_unaligned()));
                        }
                    }
                    c = libc::CMSG_NXTHDR(&m, c);
                }
            }
            if n == 0 {
                return false;
            }
            if n < 65536 {
                break;
            }
        }
        true
    }

    /// The next whole message: object, number, arguments' bytes. Err: not Wayland.
    pub fn next(&mut self) -> Result<Option<(u32, u16, Vec<u8>)>, ()> {
        let b = &self.got[self.at..];
        if b.len() < 8 {
            return Ok(None);
        }
        let word = |i: usize| u32::from_ne_bytes(b[i..i + 4].try_into().unwrap());
        let (id, w) = (word(0), word(4));
        let size = (w >> 16) as usize;
        if size < 8 || size % 4 != 0 {
            return Err(());
        }
        if b.len() < size {
            return Ok(None);
        }
        let body = b[8..size].to_vec();
        self.at += size;
        Ok(Some((id, w as u16, body)))
    }

    pub fn send(&mut self, m: Out) {
        let start = self.out.len();
        let size = m.bytes.len() + 8;
        debug_assert!(size < 65536);
        self.out.extend_from_slice(&m.id.to_ne_bytes());
        self.out.extend_from_slice(&(((size as u32) << 16) | m.op as u32).to_ne_bytes());
        self.out.extend_from_slice(&m.bytes);
        self.out_fds.extend(m.fds.into_iter().map(|f| (start, f)));
    }

    pub fn held(&self) -> usize {
        self.out.len() - self.gone
    }

    /// Sends what goes. False: the other end is gone.
    pub fn flush(&mut self) -> bool {
        while self.gone < self.out.len() {
            // A message never goes before its descriptors: those that don't fit this time hold theirs back.
            let many = self.out_fds.len().min(FDS);
            let end = match self.out_fds.get(FDS) {
                Some((at, _)) if *at > self.gone => *at,
                _ => self.out.len(),
            };
            let mut space = [0u64; 32];
            let mut iov = libc::iovec { iov_base: self.out[self.gone..end].as_ptr() as *mut _, iov_len: end - self.gone };
            let mut m: libc::msghdr = unsafe { std::mem::zeroed() };
            m.msg_iov = &mut iov;
            m.msg_iovlen = 1;
            if many > 0 {
                unsafe {
                    m.msg_control = space.as_mut_ptr().cast();
                    m.msg_controllen = libc::CMSG_SPACE((many * 4) as u32) as _;
                    let c = libc::CMSG_FIRSTHDR(&m);
                    (*c).cmsg_level = libc::SOL_SOCKET;
                    (*c).cmsg_type = libc::SCM_RIGHTS;
                    (*c).cmsg_len = libc::CMSG_LEN((many * 4) as u32) as _;
                    let data = libc::CMSG_DATA(c).cast::<RawFd>();
                    for (i, (_, f)) in self.out_fds.iter().take(many).enumerate() {
                        data.add(i).write_unaligned(f.as_raw_fd());
                    }
                }
            }
            let n = unsafe { libc::sendmsg(self.sock.as_raw_fd(), &m, libc::MSG_DONTWAIT | libc::MSG_NOSIGNAL) };
            if n < 0 {
                let e = io::Error::last_os_error();
                match e.kind() {
                    io::ErrorKind::Interrupted => continue,
                    io::ErrorKind::WouldBlock => break,
                    // (too many descriptors on their way in this account: later)
                    _ if e.raw_os_error() == Some(libc::ETOOMANYREFS) => break,
                    _ => return false,
                }
            }
            self.gone += n as usize;
            self.out_fds.drain(..many);
        }
        if self.gone == self.out.len() {
            self.out.clear();
            self.gone = 0;
        } else if self.gone > 1 << 20 {
            self.out.drain(..self.gone);
            for f in &mut self.out_fds {
                f.0 = f.0.saturating_sub(self.gone);
            }
            self.gone = 0;
        }
        true
    }
}

/// A message being written.
pub struct Out {
    pub id: u32,
    pub op: u16,
    pub bytes: Vec<u8>,
    pub fds: Vec<Rc<OwnedFd>>,
}

impl Out {
    pub fn new(id: u32, op: u16) -> Self {
        Self { id, op, bytes: Vec::with_capacity(32), fds: Vec::new() }
    }
    pub fn word(&mut self, w: u32) {
        self.bytes.extend_from_slice(&w.to_ne_bytes());
    }
    /// An array, or a string with its closing zero.
    pub fn block(&mut self, b: &[u8]) {
        self.word(b.len() as u32);
        self.bytes.extend_from_slice(b);
        self.bytes.resize(self.bytes.len().next_multiple_of(4), 0);
    }
}

/// A message being read.
pub struct In<'a> {
    pub bytes: &'a [u8],
}

impl In<'_> {
    pub fn word(&mut self) -> Option<u32> {
        let (a, b) = self.bytes.split_first_chunk::<4>()?;
        self.bytes = b;
        Some(u32::from_ne_bytes(*a))
    }
    /// An array or a string (with its zero); None in it: a null string.
    pub fn block(&mut self) -> Option<Option<Rc<[u8]>>> {
        let n = self.word()? as usize;
        let whole = n.checked_next_multiple_of(4)?;
        if whole > self.bytes.len() {
            return None;
        }
        let b = &self.bytes[..n];
        self.bytes = &self.bytes[whole..];
        Some((n > 0).then(|| Rc::from(b)))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn descriptors_stay_with_their_messages() {
        let (a, b) = UnixStream::pair().unwrap();
        let (mut a, mut b) = (Wire::new(a).unwrap(), Wire::new(b).unwrap());
        let null: Rc<OwnedFd> = Rc::new(std::fs::File::open("/dev/null").unwrap().into());
        for i in 0..100u32 {
            let mut m = Out::new(i + 1, 3);
            m.block(b"name\0");
            m.fds = vec![null.clone(); (i % 3) as usize];
            a.send(m);
        }
        let mut seen = 0;
        while seen < 100 {
            assert!(a.flush() && b.read());
            while let Some((id, op, body)) = b.next().unwrap() {
                assert_eq!((id, op), (seen + 1, 3));
                assert_eq!(In { bytes: &body }.block().unwrap().unwrap().as_ref(), b"name\0");
                for _ in 0..seen % 3 {
                    b.fds.pop_front().expect("its descriptor came with it or before");
                }
                seen += 1;
            }
        }
        assert!(b.fds.is_empty());
    }

    #[test]
    fn nonsense_is_refused() {
        let (a, b) = UnixStream::pair().unwrap();
        let mut b = Wire::new(b).unwrap();
        std::io::Write::write_all(&mut &a, &[1, 0, 0, 0, 0, 0, 5, 0]).unwrap();
        assert!(b.read());
        assert!(b.next().is_err());
        assert!(In { bytes: &[255, 255, 255, 255, 0, 0, 0, 0] }.block().is_none());
    }
}
