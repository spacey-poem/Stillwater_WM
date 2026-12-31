//! A screenshot's jobs, one packet in and one out (glue/screenshot_glue.cpp). PICTURE is `W H STRIDE CX CY CW CH LX LY LW LH`: the
//! picture's size and bytes a row, the part wanted, and where what was drawn on it lies (LW 0: nothing); both in the picture's px. Its
//! files come first: the picture as the core gave it, then the layer (its rows without gaps).
//!
//! - `save STAMP JSON PICTURE NAME` + picture [+ layer] + folder [+ json]: into the folder's own folder for NAME (an app's id: no more than a
//!   wish; none: the folder itself) as STAMP.png, STAMP-1.png... never over a file that is there. JSON 1: that file beside it as .json.
//!   Answer: `saved PATH` (in the folder)
//! - `copy PICTURE` + picture [+ layer]: `copied` + the PNG
//! - `ocr SCALE PICTURE` + picture: `text` + what tesseract reads in it
//!
//! - `look`, `view`: what a window shows as text, and a small picture of a part of it (look.rs)
//!
//! Or `failed WHY`. A save goes on when the shell is gone by then.

use std::fs::File;
use std::io::{self, Read, Seek, Write};
use std::os::fd::{AsFd, BorrowedFd};
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

use rustix::event::{poll, PollFd, PollFlags, Timespec};
use rustix::fs::{mkdirat, openat, unlinkat, AtFlags, Mode, OFlags};
use rustix::io::Errno;

use crate::image::{Image, Rect};
use crate::pack;
use crate::wire::{Over, Said, Sheet, Wire, SIDE};

/// Tesseract takes seconds for a full screen; this long is a hang.
const READING: Duration = Duration::from_secs(120);

/// A folder's name from what an app calls itself: letters, digits, '.', '-', '_' and spaces stay, a run of
/// anything else is one '_', none of those at the ends; never a path, never hidden, 80 bytes at most.
pub fn folder_name(raw: &str) -> String {
    let mut out = String::new();
    let mut gap = false;
    for c in raw.chars() {
        if c.is_alphanumeric() || matches!(c, '.' | '-' | '_' | ' ') {
            if out.len() + c.len_utf8() > 80 {
                break;
            }
            out.push(c);
            gap = false;
        } else if !gap && !out.is_empty() {
            out.push('_');
            gap = true;
        }
    }
    let ends = |c| matches!(c, '_' | ' ' | '.');
    let name = out.trim_matches(ends);
    if name.is_empty() { "Unknown".into() } else { name.into() }
}

/// A name that is ours to give: a time, a number.
pub fn plain(stamp: &str) -> bool {
    !stamp.is_empty() && stamp.len() <= 64 && stamp.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
}

/// A new file STEM.EXT in `dir`, or STEM-1.EXT and so on: never one that is there. Its name without the end.
pub fn new_file(dir: BorrowedFd, stem: &str, ext: &str) -> io::Result<(File, String)> {
    for i in 0..1000 {
        let name = if i == 0 { stem.to_string() } else { format!("{stem}-{i}") };
        match openat(dir, format!("{name}.{ext}"), OFlags::CREATE | OFlags::EXCL | OFlags::RDWR | OFlags::CLOEXEC, Mode::from_raw_mode(0o666)) {
            Ok(f) => return Ok((f.into(), name)),
            Err(Errno::EXIST) => continue,
            Err(e) => return Err(e.into()),
        }
    }
    Err(io::ErrorKind::AlreadyExists.into())
}

/// STEM.png in `dir`, written whole or not there.
pub fn write_new(dir: BorrowedFd, stem: &str, png: &[u8]) -> io::Result<String> {
    let (mut f, name) = new_file(dir, stem, "png")?;
    if let Err(e) = f.write_all(png) {
        unlinkat(dir, format!("{name}.png"), AtFlags::empty()).ok();
        return Err(e);
    }
    Ok(name)
}

/// The folder NAME in `dir`, made if need be.
pub fn folder_in(dir: BorrowedFd, name: &str) -> io::Result<File> {
    match mkdirat(dir, name, Mode::from_raw_mode(0o777)) {
        Ok(()) | Err(Errno::EXIST) => {}
        Err(e) => return Err(e.into()),
    }
    Ok(openat(dir, name, OFlags::DIRECTORY | OFlags::RDONLY | OFlags::CLOEXEC, Mode::empty())?.into())
}

/// The picture a packet speaks of, from word `at` on: cut, and with what was drawn on it. And how many of the files were its.
pub fn picture(s: &Said, at: usize) -> Result<(Image, usize), Over> {
    let bad = || Over::Gone("a picture that makes no sense".into());
    let mut n = [0i32; 11];
    for (i, n) in n.iter_mut().enumerate() {
        *n = s.word(at + i).ok_or_else(bad)?;
    }
    let [w, h, stride, cx, cy, cw, ch, lx, ly, lw, lh] = n;
    let side = 1..=SIDE;
    let within = |v: i32| (-SIDE..=SIDE).contains(&v);
    if ![w, h].iter().all(|v| side.contains(v)) || stride / 4 < w || ![cx, cy, cw, ch, lx, ly, lw, lh].iter().all(|&v| within(v)) {
        return Err(bad());
    }
    let whole = Rect::new(0, 0, w, h);
    let cut = Some(Rect::new(cx, cy, cw, ch).intersect(whole)).filter(|r| !r.empty()).unwrap_or(whole);
    let mut p = pack::read(s.files.first().ok_or_else(bad)?, stride as u64, cut)?;
    if lw <= 0 || lh <= 0 {
        return Ok((p, 1));
    }
    let layer = pack::read(s.files.get(1).ok_or_else(bad)?, lw as u64 * 4, Rect::new(0, 0, lw, lh))?;
    pack::lay_over(&mut p, &layer, lx - cut.x, ly - cut.y);
    Ok((p, 2))
}

fn save(s: &Said) -> Result<String, Over> {
    let bad = || Over::Gone("a save that makes no sense".into());
    let stamp: String = s.word(1).filter(|w: &String| plain(w)).ok_or_else(bad)?;
    let json = s.word(2) == Some(1);
    let (p, used) = picture(s, 3)?;
    let top = s.files.get(used).ok_or_else(bad)?;
    let png = pack::png(&p, png::Compression::Balanced)?;
    let name = s.rest(14);
    let (dir, folder) = if name.is_empty() {
        (top.try_clone()?, String::new())
    } else {
        let folder = folder_name(name);
        (folder_in(top.as_fd(), &folder)?, folder + "/")
    };
    let stem = write_new(dir.as_fd(), &stamp, &png)?;
    if json {
        let mut text = Vec::new();
        let mut from = s.files.get(used + 1).ok_or_else(bad)?;
        from.rewind()?;
        from.take(4 << 20).read_to_end(&mut text)?;
        new_file(dir.as_fd(), &stem, "json")?.0.write_all(&text)?;
    }
    Ok(format!("saved {folder}{stem}.png"))
}

/// The last line of what a program complained, which says why.
pub fn last_line(said: &[u8]) -> String {
    let said = String::from_utf8_lossy(said);
    said.trim_end().rsplit('\n').next().unwrap_or("").trim().chars().filter(|c| !c.is_control()).take(300).collect()
}

/// What came of a reading.
pub enum Outcome<T> {
    Got(T),
    Failed(String),
    /// the shell went away meanwhile
    Gone,
}

/// What a file of text has, `most` bytes of it at most.
pub fn text_of(file: &File, most: u64) -> io::Result<String> {
    let mut from = file.try_clone()?;
    from.rewind()?;
    let mut text = Vec::new();
    from.take(most).read_to_end(&mut text)?;
    Ok(String::from_utf8_lossy(&text).into_owned())
}

/// What `command` (tesseract) says to the picture.
pub fn tesseract(wire: &Wire, mut command: Command, gray: &pack::Gray) -> Result<Outcome<Sheet>, Over> {
    let mut input = Sheet::with(&gray.png()?)?.file;
    input.rewind()?;
    let (out, err) = (Sheet::new()?, Sheet::new()?.file);
    let started = command.stdin(input).stdout(out.file.try_clone()?).stderr(Stdio::from(err.try_clone()?)).spawn();
    let mut child = match started {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(Outcome::Failed("Tesseract is not installed (tesseract, tesseract-langpack-eng).".into())),
        r => r?,
    };
    let until = Instant::now() + READING;
    let status = loop {
        if let Some(status) = child.try_wait()? {
            break status;
        }
        let mut fds = [PollFd::from_borrowed_fd(wire.as_fd(), PollFlags::empty())];
        let gone = poll(&mut fds, Some(&Timespec { tv_sec: 0, tv_nsec: 20_000_000 }))? > 0;
        if gone || Instant::now() > until {
            child.kill()?;
            child.wait()?;
            return Ok(if gone { Outcome::Gone } else { Outcome::Failed("Text recognition took too long.".into()) });
        }
    };
    if status.success() {
        return Ok(Outcome::Got(out));
    }
    let why = last_line(text_of(&err, 64 << 10)?.as_bytes());
    Ok(Outcome::Failed(if why.is_empty() { "Text recognition failed.".into() } else { why }))
}

/// What tesseract reads in the picture.
fn read(wire: &Wire, s: &Said) -> Result<Outcome<Sheet>, Over> {
    let scale = s.word(1).filter(|v: &f64| v.is_finite()).ok_or_else(|| Over::Gone("a scale that is none".into()))?;
    let (gray, line) = pack::for_reading(&picture(s, 2)?.0, scale);
    let mut command = Command::new("tesseract");
    command.args(["stdin", "stdout", "--psm", if line { "7" } else { "3" }]);
    tesseract(wire, command, &gray)
}

/// The one thing asked.
pub fn job(wire: &Wire, s: &Said) -> Result<(), Over> {
    let failed = |why: String| wire.say(&format!("failed {why}"), &[]);
    let why = |o: Over| match o {
        Over::Gone(why) => why,
        Over::Stop { why, .. } => why,
    };
    match s.what() {
        "save" => match save(s) {
            Ok(said) => wire.say(&said, &[]),
            Err(o) => failed(why(o)),
        },
        "copy" => match picture(s, 1).and_then(|(p, _)| Sheet::with(&pack::png(&p, png::Compression::Balanced)?)) {
            Ok(sheet) => wire.say("copied", &[&sheet.file]),
            Err(o) => failed(why(o)),
        },
        "ocr" => match read(wire, s) {
            Ok(Outcome::Gone) => Ok(()),
            Ok(Outcome::Got(text)) => wire.say("text", &[&text.file]),
            Ok(Outcome::Failed(said)) => failed(said),
            Err(o) => failed(why(o)),
        },
        "look" | "view" => crate::look::job(wire, s),
        other => Err(Over::Gone(format!("the shell began with {other:?}"))),
    }
}
