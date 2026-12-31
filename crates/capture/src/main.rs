//! stillwater-capture: what is done with the pictures of windows and the screen, once the core has taken them. The shell
//! starts one for each thing to do, and it ends with it:
//!
//! - by itself, a socket as its standard input (wire.rs), the first packet says what:
//!   - `start`: a scroll capture. It measures how far things moved in the pictures it is handed, says where to scroll next and
//!     puts the long picture together (capture.rs has the steps)
//!   - `save`, `copy`, `ocr`: a screenshot cut, blended with what was drawn on it, encoded, and saved, handed back or read (still.rs)
//!   - `look`, `view`: what a window shows as lines of text, what changed in it, a small picture of a part (look.rs)
//! - `encoders`, `record ...`: a recording (record.rs)
//!
//! It is a process, and Rust with no `unsafe` in it, because it reads what any window chooses to show: whatever
//! is in the pictures can end this program, not the shell. Nobody can talk to it but who started it, and it reaches no
//! file it wasn't handed (a screenshot's folder comes as a descriptor), but for a recording's.
#![forbid(unsafe_code)]

mod capture;
mod container;
mod frame;
mod image;
mod look;
mod mosaic;
mod pack;
mod record;
mod scan;
mod segment;
mod shift;
mod still;
mod stitch;
#[cfg(test)]
mod tests;
mod wire;

use std::fs::File;
use std::os::fd::AsFd;
use std::process::ExitCode;
use std::time::{Duration, Instant};

use capture::{Capture, Next, Phase, Start};
use image::{Image, Rect};
use shift::register_vertical;
use wire::{Over, Said, Sheet, Wire};

const TICK: Duration = Duration::from_millis(40);
/// After the lift: looked at from here on; two pictures compared from here on; taken as it is from here on.
const QUIET_FROM: Duration = Duration::from_millis(160);
const COMPARE_FROM: Duration = Duration::from_millis(600);
const GIVE_UP: Duration = Duration::from_millis(2500);
/// A step's picture: nothing drawn for this long (what comes into view loads).
const LOAD: Duration = Duration::from_millis(240);
const LOAD_LAZY: Duration = Duration::from_millis(480);
/// A scroll refused (a button held over the editor): tried again this long.
const RETRY: Duration = Duration::from_secs(5);

/// The capture and the talk with the shell about it.
struct Session {
    wire: Wire,
    c: Capture,
    size: (i32, i32),
    /// what is stitched, for the shell to show; `told`: it has this file
    sheet: Option<Sheet>,
    told: bool,
    /// the tall picture's rows are in the sheet up to here; the 2D one's pictures
    drawn: i32,
    /// every picture measured goes into this folder as pic-NNN.png (0: the one it began with)
    dump: Option<File>,
    dumped: u32,
}

impl Session {
    /// The way of a capture: why it ended, and whether what it has is wanted.
    fn run(&mut self) -> Result<(bool, String), Over> {
        let mut next = self.c.probe();
        loop {
            for l in std::mem::take(&mut self.c.log) {
                self.wire.say(&format!("log {l}"), &[])?;
            }
            self.wire.say(&format!("status {}", self.c.status()), &[])?;
            self.show()?;
            let (dx, dy) = match next {
                Next::End(why) => return Ok((true, why)),
                Next::Scroll(dx, dy) => (dx, dy),
            };
            let Some(lifted) = self.scroll(dx, dy)? else {
                return Ok((true, "the scroll was refused (locked, or a button held)".into()));
            };
            let Some(picture) = self.settle(lifted)? else {
                return Ok((true, "the window changed size".into()));
            };
            self.dump(&picture)?;
            next = self.c.feed(picture);
        }
    }
    /// Asks for a scroll at the capture's point; when it was over. None: it stayed refused.
    fn scroll(&mut self, dx: f64, dy: f64) -> Result<Option<Instant>, Over> {
        let since = Instant::now();
        loop {
            self.wire.say(&format!("scroll {} {} {dx} {dy}", self.c.x, self.c.y), &[])?;
            match self.wire.wait()?.what() {
                "lifted" => return Ok(Some(Instant::now())),
                "refused" if since.elapsed() >= RETRY => return Ok(None),
                "refused" => self.wire.rest(TICK)?,
                other => return Err(Over::Gone(format!("the shell said {other:?} to a scroll"))),
            }
        }
    }
    /// The window's picture once it has settled: no damage in the area (the whole window while none is known),
    /// or two pictures alike (a caret or a video keeps damaging), or after a while as it is. Damage only says
    /// when to look: the pixels say what moved. None: the window changed size.
    fn settle(&mut self, lifted: Instant) -> Result<Option<Image>, Over> {
        let whole = self.c.whole();
        let look = if whole.empty() { Rect::new(0, 0, self.size.0, self.size.1) } else { whole };
        let scale = self.c.start.scale;
        let mut drawn = lifted;
        let mut last: Option<Image> = None;
        self.wire.rest(QUIET_FROM)?;
        loop {
            let since = lifted.elapsed();
            let damage = self.wire.damage()?;
            let quiet = !damage.iter().any(|d| {
                let (low, high) = (|v: i32| (v as f64 * scale).floor() as i32, |v: i32| (v as f64 * scale).ceil() as i32);
                !Rect::new(low(d.x), low(d.y), high(d.w), high(d.h)).intersect(look).empty()
            });
            if !quiet {
                drawn = Instant::now();
            }
            // While stepping, what comes into view may still load.
            let wait = if self.c.lazy { LOAD_LAZY } else { LOAD };
            let loading = quiet && self.c.phase == Phase::Capture && !self.c.taking_back() && drawn.elapsed() < wait;
            let mut settled = since >= GIVE_UP || (quiet && !loading);
            if !settled && !quiet && since >= COMPARE_FROM {
                let Some(now) = self.picture()? else { return Ok(None) };
                settled = last.as_ref().is_some_and(|was| register_vertical(now.view(), was.view(), look, 0, 0, &self.c.live_down()).same);
                last = Some(now);
            }
            if settled {
                return self.picture();
            }
            self.wire.rest(TICK)?;
        }
    }
    fn dump(&mut self, p: &Image) -> Result<(), Over> {
        if let Some(dir) = &self.dump {
            still::write_new(dir.as_fd(), &format!("pic-{:03}", self.dumped), &pack::png(p, png::Compression::Fast)?)?;
            self.dumped += 1;
        }
        Ok(())
    }
    fn picture(&self) -> Result<Option<Image>, Over> {
        Ok(self.wire.picture()?.filter(|p| (p.w, p.h) == self.size))
    }

    /// The 2D picture is put in its sheet with room for its widest: the bytes from one row to the next. (The
    /// file has holes where nothing is: they cost nothing.)
    fn tile_stride(&self) -> u64 {
        self.c.start.cap as u64 * 4
    }
    /// What is stitched so far, for the editor: only what is new goes into the sheet.
    fn show(&mut self) -> Result<(), Over> {
        if !self.c.has_picture() {
            return Ok(());
        }
        let tiles = self.c.phase == Phase::Tiles;
        let stride = if tiles { self.tile_stride() } else { self.c.stitch.width() as u64 * 4 };
        let mut sheet = match self.sheet.take() {
            Some(s) => s,
            None => Sheet::new()?,
        };
        let (w, h);
        if tiles {
            let scan = &self.c.scan;
            let m = &scan.mosaic;
            (w, h) = (m.width(), m.height());
            sheet.reach(h as u64 * stride)?;
            if self.drawn != scan.pictures {
                // The part the newest picture shows (what it mended is in it too).
                let body = m.body_rect();
                for y in scan.y..h.min(scan.y + body.h) {
                    let (x0, x1) = (scan.x.min(w), w.min(scan.x + body.w));
                    sheet.put(m.span(y, x0, x1), y as u64 * stride + x0 as u64 * 4)?;
                }
                self.drawn = scan.pictures;
            }
        } else {
            let from = self.c.stitch.changed();
            (w, h) = (self.c.stitch.width(), self.c.stitch.height());
            sheet.reach(h as u64 * stride)?;
            sheet.put(self.c.stitch.rows_from(from), from as u64 * stride)?;
        }
        let line = format!("view {} {w} {h} {stride}", tiles as i32);
        let file = [&sheet.file];
        self.wire.say(&line, if self.told { &[] } else { &file })?;
        self.told = true;
        self.sheet = Some(sheet);
        Ok(())
    }

    /// The last packet: the picture, what is known about it, the way back.
    fn done(&mut self, keep: bool, why: &str) -> Result<(), Over> {
        let (back_x, back_y) = self.c.way_back();
        let tiles = self.c.phase == Phase::Tiles;
        let tail = format!("{back_x} {back_y} {} {} {why}", self.c.x, self.c.y);
        if !keep || !self.c.has_picture() {
            return self.wire.say(&format!("done 0 {} 0 0 0 {tail}", tiles as i32), &[]);
        }
        self.c.finish();
        for l in std::mem::take(&mut self.c.log) {
            self.wire.say(&format!("log {l}"), &[])?;
        }
        let (sheet, w, h);
        if tiles {
            let whole = self.c.scan.mosaic.whole();
            (w, h) = (whole.w, whole.h);
            sheet = Sheet::with(&whole.px)?;
        } else {
            (w, h) = (self.c.stitch.width(), self.c.stitch.height());
            let (from, stride) = (self.c.stitch.changed(), w as u64 * 4);
            let mut s = match self.sheet.take() {
                Some(s) => s,
                None => Sheet::new()?,
            };
            s.reach(h as u64 * stride)?;
            s.put(self.c.stitch.rows_from(from), from as u64 * stride)?;
            sheet = s;
        }
        let json = Sheet::with(self.c.json(w, h, why).as_bytes())?;
        self.wire.say(&format!("done 1 {} {w} {h} {} {tail}", tiles as i32, w as u64 * 4), &[&sheet.file, &json.file])
    }
}

/// The capture the shell asks for first.
fn begin(wire: Wire, mut s: Said) -> Result<Session, Over> {
    let bad = || Over::Gone("the shell began with something else than a capture".into());
    let n: Vec<f64> = s.numbers()?;
    let &[_, x, y, scale, cap, here, debug, w, h] = &n[..] else { return Err(bad()) };
    if s.what() != "start" || ![x, y, scale].iter().all(|v| v.is_finite()) || !(0.1..=16.0).contains(&scale) || !(1.0..=1e6).contains(&cap) {
        return Err(bad());
    }
    let win = s.word(1).ok_or_else(bad)?; // whole: an f64 may not hold it
    let size = (w as i32, h as i32);
    let first = s.picture(size.0, size.1)?;
    let dump = if debug != 0.0 { s.files.drain(..).nth(1) } else { None };
    let start = Start { win, x, y, scale, cap: cap as i32, here: here != 0.0, debug: debug != 0.0 };
    let mut s = Session { wire, c: Capture::new(start, first.clone()), size, sheet: None, told: false, drawn: 0, dump, dumped: 0 };
    s.dump(&first)?;
    Ok(s)
}

fn session(wire: Wire) -> Result<(), Over> {
    let first = wire.wait()?;
    if first.what() != "start" {
        return still::job(&wire, &first);
    }
    let mut s = begin(wire, first)?;
    let (keep, why) = match s.run() {
        Err(Over::Stop { keep, why }) => (keep, why),
        r => r?,
    };
    s.done(keep, &why)
}

fn main() -> ExitCode {
    // Windows' pixels are in this memory: closed to the account's other programs, and in no core dump.
    let shut = rustix::process::set_dumpable_behavior(rustix::process::DumpableBehavior::NotDumpable);
    let shut = shut.and(rustix::thread::set_no_new_privs(true));
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    if let (Ok(()), Some(job)) = (&shut, args.first()) {
        return record::main(job, &args[1..]);
    }
    let stdin = std::io::stdin();
    let socket = rustix::net::sockopt::socket_type(stdin.as_fd()) == Ok(rustix::net::SocketType::SEQPACKET);
    let fd = stdin.as_fd().try_clone_to_owned();
    let (true, Ok(()), Ok(fd)) = (socket, shut, fd) else {
        eprintln!("stillwater-capture: the screenshot tool's process; the shell starts it (there is nothing to run by hand)");
        return ExitCode::from(2);
    };
    match session(Wire::new(fd)) {
        Ok(()) => ExitCode::SUCCESS,
        Err(Over::Gone(why)) => {
            eprintln!("stillwater-capture: {why}");
            ExitCode::FAILURE
        }
        Err(Over::Stop { .. }) => ExitCode::SUCCESS,
    }
}
