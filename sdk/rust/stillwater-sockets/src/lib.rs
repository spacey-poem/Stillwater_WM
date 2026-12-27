//! A socket of the `sockets` interface as an ordinary non-blocking stream (`std::io::Read` and `Write`), so that a protocol
//! crate which takes any stream works over it: one's own code, tungstenite, rustls over a plain endpoint.
//!
//! The types wit-bindgen makes belong to the app's own crate, so the stream is made there, by a macro:
//!
//! ```ignore
//! wit_bindgen::generate!({ path: "wit", world: "standalone" });
//! stillwater_sockets::stream!(crate::stillwater::plugin);   // makes `Stream`
//!
//! let s = Stream::connect("broker")?;       // an endpoint of the manifest
//! // plugin.setting-changed("socket:<id>", _) with s.id(): read until WouldBlock, write what waits
//! ```
//!
//! `read`: `WouldBlock` when nothing has come yet, `Ok(0)` when the server ended it, an error when it broke.
//! `write`: `WouldBlock` when there is no room now. Dropping it closes it, after what was written has gone out.

#[macro_export]
macro_rules! stream {
    ($plugin:path) => {
        pub struct Stream(u32);

        impl Stream {
            pub fn connect(endpoint: &str) -> Result<Self, String> {
                use $plugin as p;
                p::sockets::connect(endpoint).map(Stream)
            }
            /// The number in `setting-changed("socket:<id>")`.
            pub fn id(&self) -> u32 {
                self.0
            }
            pub fn is_open(&self) -> bool {
                use $plugin as p;
                matches!(p::sockets::status(self.0), p::sockets::State::Open)
            }
        }

        impl ::std::io::Read for Stream {
            fn read(&mut self, buf: &mut [u8]) -> ::std::io::Result<usize> {
                use ::std::io::{Error, ErrorKind};
                use $plugin as p;
                if buf.is_empty() {
                    return Ok(0);
                }
                // The state first: what came before the end is in the buffer by then.
                let state = p::sockets::status(self.0);
                let got = p::sockets::read(self.0, buf.len().min(1 << 20) as u32);
                if !got.is_empty() {
                    buf[..got.len()].copy_from_slice(&got);
                    return Ok(got.len());
                }
                match state {
                    p::sockets::State::Closed(why) if why.is_empty() => Ok(0),
                    p::sockets::State::Closed(why) => Err(Error::new(ErrorKind::ConnectionAborted, why)),
                    _ => Err(ErrorKind::WouldBlock.into()),
                }
            }
        }

        impl ::std::io::Write for Stream {
            fn write(&mut self, buf: &[u8]) -> ::std::io::Result<usize> {
                use ::std::io::{Error, ErrorKind};
                use $plugin as p;
                match p::sockets::write(self.0, buf) {
                    Ok(0) if !buf.is_empty() => Err(ErrorKind::WouldBlock.into()),
                    Ok(n) => Ok(n as usize),
                    Err(why) => Err(Error::new(ErrorKind::ConnectionAborted, why)),
                }
            }
            fn flush(&mut self) -> ::std::io::Result<()> {
                Ok(())
            }
        }

        impl Drop for Stream {
            fn drop(&mut self) {
                use $plugin as p;
                p::sockets::close(self.0);
            }
        }
    };
}
