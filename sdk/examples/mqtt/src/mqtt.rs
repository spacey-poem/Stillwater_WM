//! A small MQTT 3.1.1 client over any non-blocking stream: connect, subscribe, publish, receive. It knows nothing of Stillwater;
//! `pump` is called whenever the stream has something to say, and never waits.

use std::io::{ErrorKind, Read, Write};

#[derive(Debug, PartialEq)]
pub enum Event {
    Connected,
    /// The broker took a subscription, or (false) didn't.
    Subscribed(bool),
    Message { topic: String, payload: Vec<u8> },
}

const MAX_PACKET: usize = 1 << 20;

pub struct Client<S> {
    io: S,
    input: Vec<u8>,
    output: Vec<u8>,
    next_id: u16,
}

// A length, then the bytes: how MQTT writes text.
fn text(out: &mut Vec<u8>, s: &[u8]) {
    let s = &s[..s.len().min(65535)];
    out.extend((s.len() as u16).to_be_bytes());
    out.extend(s);
}

// The kind and its flags, the rest's length seven bits at a time, the rest.
fn packet(kind: u8, body: &[u8]) -> Vec<u8> {
    let mut out = vec![kind];
    let mut n = body.len();
    loop {
        let b = (n & 0x7f) as u8;
        n >>= 7;
        out.push(if n > 0 { b | 0x80 } else { b });
        if n == 0 {
            break;
        }
    }
    out.extend(body);
    out
}

// The first whole packet of `b`: its kind, where its body is, and where it ends.
fn first(b: &[u8]) -> Result<Option<(u8, usize, usize)>, String> {
    let mut n = 0usize;
    for i in 0..4 {
        let Some(&c) = b.get(1 + i) else { return Ok(None) };
        n |= ((c & 0x7f) as usize) << (7 * i);
        if c & 0x80 == 0 {
            if n > MAX_PACKET {
                return Err("a message over 1 MiB".into());
            }
            let body = 2 + i;
            return Ok((b.len() >= body + n).then_some((b[0], body, body + n)));
        }
    }
    Err("not an MQTT broker".into())
}

impl<S: Read + Write> Client<S> {
    /// Says hello (it goes out as soon as the stream is open). `keep_alive_s`: `ping` at least that often.
    pub fn new(io: S, client_id: &str, user: &str, password: &str, keep_alive_s: u16) -> Self {
        let mut body = Vec::new();
        text(&mut body, b"MQTT");
        body.push(4); // 3.1.1
        let flags = 0x02 | if user.is_empty() { 0 } else { 0x80 } | if user.is_empty() || password.is_empty() { 0 } else { 0x40 };
        body.push(flags);
        body.extend(keep_alive_s.to_be_bytes());
        text(&mut body, client_id.as_bytes());
        if flags & 0x80 != 0 {
            text(&mut body, user.as_bytes());
        }
        if flags & 0x40 != 0 {
            text(&mut body, password.as_bytes());
        }
        Client { io, input: Vec::new(), output: packet(0x10, &body), next_id: 1 }
    }
    pub fn stream(&self) -> &S {
        &self.io
    }
    pub fn subscribe(&mut self, filter: &str) {
        let mut body = self.next_id.to_be_bytes().to_vec();
        self.next_id = self.next_id.checked_add(1).unwrap_or(1);
        text(&mut body, filter.as_bytes());
        body.push(1); // each message at least once
        self.output.extend(packet(0x82, &body));
    }
    pub fn unsubscribe(&mut self, filter: &str) {
        let mut body = self.next_id.to_be_bytes().to_vec();
        self.next_id = self.next_id.checked_add(1).unwrap_or(1);
        text(&mut body, filter.as_bytes());
        self.output.extend(packet(0xa2, &body));
    }
    pub fn publish(&mut self, topic: &str, payload: &[u8]) {
        let mut body = Vec::new();
        text(&mut body, topic.as_bytes());
        body.extend(payload);
        self.output.extend(packet(0x30, &body));
    }
    pub fn ping(&mut self) {
        self.output.extend(packet(0xc0, &[]));
    }
    pub fn disconnect(&mut self) {
        self.output.extend(packet(0xe0, &[]));
        let _ = self.send();
    }

    fn send(&mut self) -> Result<(), String> {
        while !self.output.is_empty() {
            match self.io.write(&self.output) {
                Ok(n) => drop(self.output.drain(..n)),
                Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                Err(e) => return Err(e.to_string()),
            }
        }
        Ok(())
    }

    /// Sends what waits, reads what came. Err: it is over, and why.
    pub fn pump(&mut self) -> Result<Vec<Event>, String> {
        let sent = self.send();
        let mut buf = [0u8; 16384];
        let mut over = None;
        loop {
            match self.io.read(&mut buf) {
                Ok(0) => over = Some("the broker ended the connection".to_string()),
                Ok(n) => {
                    self.input.extend(&buf[..n]);
                    continue;
                }
                Err(e) if e.kind() == ErrorKind::WouldBlock => {}
                Err(e) => over = Some(e.to_string()),
            }
            break;
        }
        let mut events = Vec::new();
        let mut at = 0;
        while let Some((kind, body, end)) = first(&self.input[at..])? {
            let b = &self.input[at + body..at + end];
            match kind >> 4 {
                2 => match b.get(1) {
                    Some(0) => events.push(Event::Connected),
                    Some(4 | 5) => return Err("the broker doesn't take this user and password".into()),
                    code => return Err(format!("the broker said no ({})", code.unwrap_or(&255))),
                },
                3 => {
                    let short = || "a broken message".to_string();
                    let n = u16::from_be_bytes([*b.first().ok_or_else(short)?, *b.get(1).ok_or_else(short)?]) as usize;
                    let topic = String::from_utf8_lossy(b.get(2..2 + n).ok_or_else(short)?).into_owned();
                    let mut rest = 2 + n;
                    if kind & 0x06 != 0 {
                        self.output.extend(packet(0x40, b.get(rest..rest + 2).ok_or_else(short)?)); // got it
                        rest += 2;
                    }
                    events.push(Event::Message { topic, payload: b[rest..].to_vec() });
                }
                9 => events.push(Event::Subscribed(b.get(2).is_some_and(|c| *c < 0x80))),
                _ => {} // a ping's answer, a publish's
            }
            at += end;
        }
        self.input.drain(..at);
        match over {
            Some(why) if events.is_empty() => Err(why),
            _ => {
                if over.is_none() {
                    sent?;
                    self.send()?;
                }
                Ok(events)
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    // A stream whose other end is the test: what comes, a few bytes at a time, and what was sent.
    #[derive(Default)]
    struct Fake {
        incoming: Vec<u8>,
        sent: Vec<u8>,
        ended: bool,
    }
    impl Read for Fake {
        fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
            if self.incoming.is_empty() {
                return if self.ended { Ok(0) } else { Err(ErrorKind::WouldBlock.into()) };
            }
            let n = self.incoming.len().min(buf.len()).min(3);
            buf[..n].copy_from_slice(&self.incoming[..n]);
            self.incoming.drain(..n);
            Ok(n)
        }
    }
    impl Write for Fake {
        fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
            self.sent.extend(buf);
            Ok(buf.len())
        }
        fn flush(&mut self) -> std::io::Result<()> {
            Ok(())
        }
    }

    #[test]
    fn talks() {
        let mut c = Client::new(Fake::default(), "me", "u", "p", 60);
        assert!(c.pump().unwrap().is_empty());
        assert_eq!(c.io.sent, b"\x10\x14\0\x04MQTT\x04\xc2\0\x3c\0\x02me\0\x01u\0\x01p");
        c.io.sent.clear();
        c.subscribe("a/#");
        c.publish("a/b", b"hi");
        c.io.incoming = b"\x20\x02\0\0\x90\x03\0\x01\x01\x32\x09\0\x03a/b\0\x07ok\x30\x05".to_vec(); // the last one is cut
        let hello = Event::Message { topic: "a/b".into(), payload: b"ok".to_vec() };
        assert_eq!(c.pump().unwrap(), [Event::Connected, Event::Subscribed(true), hello]);
        assert_eq!(c.io.sent, b"\x82\x08\0\x01\0\x03a/#\x01\x30\x07\0\x03a/bhi\x40\x02\0\x07");
        c.io.incoming = b"\0\x01xyz".to_vec();
        c.io.ended = true;
        assert_eq!(c.pump().unwrap(), [Event::Message { topic: "x".into(), payload: b"yz".to_vec() }]);
        assert!(c.pump().is_err());
    }

    #[test]
    fn doubts() {
        for bad in [&b"\x20\x02\0\x05"[..], b"HTTP/1.1 400 Bad", b"\x30\x01\0", b"\x30\xff\xff\xff\xff\x01", b"\x32\x05\0\x03a/b"] {
            let mut c = Client::new(Fake { incoming: bad.to_vec(), ended: true, ..Fake::default() }, "", "", "", 60);
            assert!(c.pump().is_err(), "{bad:?}");
        }
        let long = packet(0x30, &vec![0; 20000]);
        assert_eq!(first(&long), Ok(Some((0x30, 4, 20004))));
    }
}
