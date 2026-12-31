//! For the lock: its messages in, pictures out (tools/lock/view.md).

use std::collections::HashMap;
use std::fs::File;
use std::io;
use std::mem::MaybeUninit;
use std::os::fd::{AsFd, OwnedFd};
use std::os::unix::fs::FileExt;
use std::rc::Rc;

use rustix::event::{poll, PollFd, PollFlags, Timespec};
use rustix::fs::{fcntl_add_seals, ftruncate, memfd_create, MemfdFlags, SealFlags};
use rustix::io::{Errno, IoSlice, IoSliceMut};
use rustix::net::{recvmsg, sendmsg, RecvAncillaryBuffer, RecvAncillaryMessage, RecvFlags, SendAncillaryBuffer, SendAncillaryMessage, SendFlags};
use rustix::process::{setrlimit, Resource, Rlimit};
use rustix::time::{clock_gettime, ClockId};
use serde::Deserialize;
use zeroize::{Zeroize, Zeroizing};

use crate::look::{default_colors, hex, Look, Person};
use crate::paint::{rect, Canvas, Image};
use crate::screen::{self, Act, Item, Kept, Page, State, Ui};
use crate::text::{FontUse, Text};

pub const HORIZON: &str = include_str!("../themes/horizon.json");
const PACKET: usize = 512 * 1024;
const BUFFERS: usize = 3;
/// All it may have of memory: a few 8K monitors' pictures.
const ROOM: u64 = 4 << 30;
/// Between the people page and somebody's login screen, and from one look to another.
const PAGE: f64 = 0.36;
const WEAR: f64 = 0.45;

struct Out {
    w: f32,
    h: f32,
    scale: f32,
    main: bool,
    pw: usize,
    ph: usize,
    files: [Option<File>; BUFFERS],
    busy: [bool; BUFFERS],
    may: bool, // the lock can show another
    due: Option<f64>,
    look: Option<Look>,
    page_look: Option<Look>,
    canvas: Canvas,
    other: Option<Canvas>, // the page, while both are seen
    before: Option<(Canvas, f64)>, // the look before this one, and since when it goes
    ui: Ui,
    page_ui: Ui,
    menu_said: bool,
    row_said: (&'static str, usize),
    kept: Kept,
    page_kept: Kept,
}

pub fn now() -> f64 {
    let t = clock_gettime(ClockId::Monotonic);
    t.tv_sec as f64 + t.tv_nsec as f64 / 1e9
}

fn say(sock: &OwnedFd, line: &str, file: Option<&File>) -> io::Result<()> {
    let mut space = [MaybeUninit::uninit(); rustix::cmsg_space!(ScmRights(1))];
    let mut control = SendAncillaryBuffer::new(&mut space);
    let fds: Vec<_> = file.iter().map(|f| f.as_fd()).collect();
    if !fds.is_empty() {
        control.push(SendAncillaryMessage::ScmRights(&fds));
    }
    loop {
        match sendmsg(sock, &[IoSlice::new(line.as_bytes())], &mut control, SendFlags::NOSIGNAL) {
            Err(Errno::INTR) => continue,
            r => return r.map(|_| ()).map_err(Into::into),
        }
    }
}

#[derive(Deserialize)]
struct LookIn {
    dark: bool,
    #[serde(default)]
    radius: f32,
    #[serde(default)]
    colors: HashMap<String, String>,
    #[serde(default)]
    theme: String,
}
#[derive(Deserialize)]
struct ItemIn {
    id: String,
    f: Vec<(String, String)>,
}
#[derive(Deserialize)]
struct PartIn {
    part: String,
    #[serde(rename = "stampMs", default)]
    stamp_ms: u64,
    items: Vec<ItemIn>,
}

pub fn person(json: &str) -> Result<Person, serde_json::Error> {
    let l: LookIn = serde_json::from_str(json)?;
    let mut colors = default_colors(l.dark);
    colors.extend(l.colors.into_iter().filter_map(|(k, v)| hex(&v).map(|c| (k, c))));
    Ok(Person { dark: l.dark, colors, radius: l.radius, theme: if l.theme.is_empty() { HORIZON.into() } else { l.theme } })
}
/// Their look; the horizon where theirs isn't a theme (why goes to stderr, once a look).
fn wear(p: &Person, w: f32, h: f32) -> Look {
    Look::new(p, w, h).unwrap_or_else(|e| {
        eprintln!("stillwater-lock-view: not a theme: {e}");
        horizon(p, w, h)
    })
}
fn horizon(p: &Person, w: f32, h: f32) -> Look {
    Look::new(&Person { theme: HORIZON.into(), ..p.clone() }, w, h).expect("our own theme")
}

pub fn part(s: &mut State, json: &str) {
    let Ok(p) = serde_json::from_str::<PartIn>(json) else { return };
    let mut items: Vec<Item> = Vec::new();
    if p.part == "lock" {
        s.text = Default::default(); // said again while it is to be seen
    }
    for i in p.items {
        let mut f = HashMap::new();
        for (k, v) in i.f {
            if p.part == "lock" && k == "text" {
                s.text = Zeroizing::new(v);
            } else {
                f.insert(k, v);
            }
        }
        items.push(Item { id: i.id, f });
    }
    match p.part.as_str() {
        "lock" => {
            s.lock = items.pop().unwrap_or_default();
        }
        "accounts" => s.accounts = items,
        "players" => (s.players, s.players_ms) = (items, p.stamp_ms),
        "up-next" => s.next = items,
        "battery" => s.battery = items.pop().unwrap_or_default(),
        "open-apps" => s.apps = items,
        _ => {}
    }
}

/// A cover or an app's icon: a PNG, a JPEG, an SVG. No larger than it is ever seen.
fn picture(f: &File) -> Option<Image> {
    let len = f.metadata().ok()?.len();
    if len == 0 || len > 16 << 20 {
        return None;
    }
    let mut data = vec![0; len as usize];
    f.read_exact_at(&mut data, 0).ok()?;
    let start = data.iter().find(|b| !b.is_ascii_whitespace());
    if start == Some(&b'<') {
        let tree = resvg::usvg::Tree::from_data(&data, &Default::default()).ok()?;
        let z = 96.0 / tree.size().width().max(tree.size().height());
        let mut map = resvg::tiny_skia::Pixmap::new(96, 96)?;
        resvg::render(&tree, resvg::tiny_skia::Transform::from_scale(z, z), &mut map.as_mut());
        return Some(Image { w: 96, h: 96, px: map.take() });
    }
    let mut r = image::ImageReader::new(io::Cursor::new(data)).with_guessed_format().ok()?;
    let mut limits = image::Limits::default();
    (limits.max_image_width, limits.max_image_height, limits.max_alloc) = (Some(8192), Some(8192), Some(300 << 20));
    r.limits(limits);
    let i = r.decode().ok()?;
    let mut i = if i.width().max(i.height()) > 320 { i.thumbnail(320, 320) } else { i }.into_rgba8();
    for p in i.chunks_exact_mut(4) {
        for c in 0..3 {
            p[c] = ((p[c] as u32 * p[3] as u32 + 127) / 255) as u8;
        }
    }
    Some(Image { w: i.width() as usize, h: i.height() as usize, px: i.into_raw() })
}

#[derive(Default)]
struct View {
    text: Text,
    state: State,
    outs: HashMap<u32, Out>,
    worn: Option<Person>, // whose screen it is
    page: Page,
    page_since: f64, // it came, or went, then
    people: HashMap<u32, Person>,
    small: HashMap<u32, (String, Rc<Canvas>)>,
}

/// Slow at both ends.
fn ease(t: f32) -> f32 {
    let t = t.clamp(0.0, 1.0);
    if t < 0.5 { 4.0 * t * t * t } else { 1.0 - (2.0 - 2.0 * t).powi(3) / 2.0 }
}

impl View {
    /// Everything is drawn again.
    fn all_due(&mut self) {
        self.outs.values_mut().for_each(|o| o.due = Some(0.0));
    }
    fn new_look(&mut self) {
        for o in self.outs.values_mut() {
            (o.look, o.page_look) = (None, None);
            (o.kept, o.page_kept) = Default::default();
        }
        self.all_due();
    }

    fn hear(&mut self, sock: &OwnedFd, m: &str, file: Option<File>) -> io::Result<()> {
        let (what, rest) = m.split_once(' ').unwrap_or((m, ""));
        let mut n = rest.split(' ');
        let mut num = || n.next().and_then(|v| v.parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(0.0);
        match what {
            "PING" => say(sock, &format!("PONG {rest}"), None)?,
            "PART" => {
                part(&mut self.state, rest);
                self.all_due();
            }
            "PAGE" => {
                let Ok(p) = serde_json::from_str::<Page>(rest) else { return Ok(()) };
                if p.on != self.page.on {
                    // (The first thing said isn't a change.)
                    self.page_since = if self.page == Page::default() && self.outs.values().all(|o| o.look.is_none()) { 0.0 } else { now() };
                    for o in self.outs.values_mut() {
                        o.before = None;
                        o.ui.back();
                        o.page_ui.back();
                    }
                }
                self.page = Page { cards: if p.on || !p.cards.is_empty() { p.cards } else { std::mem::take(&mut self.page.cards) }, ..p };
                self.all_due();
            }
            "LOOK" => {
                let (who, json) = rest.split_once(' ').unwrap_or((rest, ""));
                let Ok(p) = person(json) else { return Ok(()) };
                let who: u32 = who.parse().unwrap_or(0);
                if who != 0 {
                    if self.people.len() < 64 {
                        self.people.insert(who, p);
                        self.small.remove(&who);
                    }
                    self.all_due();
                } else if self.worn.as_ref() != Some(&p) {
                    let t = now();
                    if self.worn.is_some() && !self.page.on && t - self.page_since > PAGE {
                        for o in self.outs.values_mut().filter(|o| o.look.is_some()) {
                            o.before = Some((std::mem::replace(&mut o.canvas, Canvas::new(o.pw, o.ph, o.scale)), t));
                        }
                    }
                    self.worn = Some(p);
                    self.new_look();
                }
            }
            "FONT" => {
                if let (Some(f), Ok(id)) = (file, rest.parse()) {
                    self.text.file(id, f);
                }
            }
            "FONTS" => {
                if let Ok(f) = serde_json::from_str::<Vec<FontUse>>(rest) {
                    self.text.set(f);
                    self.small.clear();
                    self.new_look();
                }
            }
            "ART" if rest.is_empty() => self.state.art.clear(), // the lock counts them
            "ART" => {
                if self.state.art.len() > 200 {
                    return Ok(());
                }
                if let Some(i) = file.as_ref().and_then(picture) {
                    self.state.art.insert(rest.into(), Rc::new(i));
                    self.all_due();
                }
            }
            "OUT" => {
                let (id, w, h, scale, main) = (num() as u32, num().clamp(1.0, 32768.0), num().clamp(1.0, 32768.0), num().clamp(0.25, 8.0), num() != 0.0);
                let (pw, ph) = (((w * scale - 0.001).ceil() as usize).max(1), ((h * scale - 0.001).ceil() as usize).max(1));
                if self.outs.len() >= 16 || pw * ph > 64 << 20 {
                    return Ok(());
                }
                if let Some(o) = self.outs.get_mut(&id).filter(|o| (o.pw, o.ph, o.w, o.h) == (pw, ph, w, h)) {
                    (o.main, o.due) = (main, Some(0.0));
                    return Ok(());
                }
                self.outs.insert(
                    id,
                    Out {
                        w,
                        h,
                        scale,
                        main,
                        pw,
                        ph,
                        files: Default::default(),
                        busy: [false; BUFFERS],
                        may: true,
                        due: Some(0.0),
                        look: None,
                        page_look: None,
                        canvas: Canvas::new(pw, ph, scale),
                        other: None,
                        before: None,
                        ui: Ui::default(),
                        page_ui: Ui::default(),
                        menu_said: false,
                        row_said: ("", 0),
                        kept: Kept::default(),
                        page_kept: Kept::default(),
                    },
                );
            }
            "GONE" => {
                self.outs.remove(&(num() as u32));
            }
            "FRAME" => {
                if let Some(o) = self.outs.get_mut(&(num() as u32)) {
                    o.may = true;
                }
            }
            "CLOSE" => {
                for o in self.outs.values_mut() {
                    o.ui.close();
                    o.page_ui.close();
                }
                self.all_due();
            }
            "FREE" => {
                if let (Some(o), n) = (self.outs.get_mut(&(num() as u32)), num() as usize) {
                    if n < BUFFERS {
                        o.busy[n] = false;
                    }
                }
            }
            "KEY" => {
                if let (Some(o), sym) = (self.outs.get_mut(&(num() as u32)), num() as u32) {
                    o.due = Some(0.0);
                    let ui = if self.page.on { &mut o.page_ui } else { &mut o.ui };
                    tell(sock, ui.key(sym, &self.state))?;
                }
            }
            "PTR" => return self.pointer(sock, rest),
            _ => {}
        }
        Ok(())
    }

    fn pointer(&mut self, sock: &OwnedFd, m: &str) -> io::Result<()> {
        let f: Vec<&str> = m.split(' ').collect();
        let &[id, kind, x, y, button, dy, _] = &f[..] else { return Ok(()) };
        let n = |s: &str| s.parse::<f32>().ok().filter(|v| v.is_finite()).unwrap_or(0.0);
        let Some(o) = id.parse().ok().and_then(|id: u32| self.outs.get_mut(&id)) else { return Ok(()) };
        let page = self.page.on;
        let ui = if page { &mut o.page_ui } else { &mut o.ui };
        let to = if kind == "l" { None } else { Some((n(x), n(y))) };
        let mut change = ui.moved(to);
        if change && page {
            if let Some(uid) = ui.hovered_card() {
                tell(sock, vec![("page-hover".into(), uid, 1.0)])?;
            }
        }
        let left = button == "272";
        if kind == "p" && left {
            tell(sock, ui.press(&self.state))?;
            change = true;
        } else if kind == "r" && left {
            tell(sock, ui.release())?;
            change = true;
        } else if kind == "s" {
            change |= ui.wheel(n(dy));
        }
        if change {
            o.due = Some(0.0);
        }
        Ok(())
    }

    /// Each one's lock screen for their card, made once and again when it would differ.
    fn cards(&mut self, o: (f32, f32, f32)) {
        for c in &self.page.cards {
            let (w, h) = (((c.w * o.2).round() as usize).clamp(1, 4096), ((c.h * o.2).round() as usize).clamp(1, 4096));
            let l = &self.state.lock;
            let of = format!("{w} {h} {} {} {} {}", l.get("clock"), l.get("half"), l.get("date"), c.name);
            if self.small.get(&c.uid).is_some_and(|(k, _)| *k == of) {
                continue;
            }
            let none = Person { dark: true, colors: default_colors(true), theme: HORIZON.into(), ..Default::default() };
            let who = self.people.get(&c.uid).or(self.worn.as_ref()).unwrap_or(&none);
            let look = wear(who, o.0, o.1);
            self.small.insert(c.uid, (of, Rc::new(screen::small(&self.text, &look, l, &c.name, w, h))));
        }
        let cards = &self.page.cards;
        self.small.retain(|uid, _| cards.iter().any(|c| c.uid == *uid));
    }

    /// A frame of one monitor, into its canvas. Answered: when the next is due.
    fn draw(&mut self, id: u32, t: f64) -> Option<f64> {
        let gone = ((t - self.page_since) / PAGE).clamp(0.0, 1.0) as f32;
        let turning = gone < 1.0;
        let (page, login) = (self.page.on || turning, !self.page.on || turning);
        if page {
            let o = self.outs.get(&id)?;
            let of = (o.w, o.h, o.scale);
            if o.main {
                self.cards(of);
            }
        }
        let person = self.worn.as_ref()?;
        let o = self.outs.get_mut(&id)?;
        let mut next: Option<f64> = None;
        let mut soon = |at: Option<f64>| next = [next, at].into_iter().flatten().reduce(f64::min);
        (o.ui.main, o.page_ui.main) = (o.main, o.main);
        if login {
            let look = o.look.get_or_insert_with(|| wear(person, o.w, o.h));
            soon(o.ui.step(&self.state, look, t));
            screen::draw(&mut o.canvas, &self.text, look, &self.state, &mut o.ui, &mut o.kept, (t * 1000.0) as u64, false);
        }
        if page {
            let look = o.page_look.get_or_insert_with(|| horizon(person, o.w, o.h));
            soon(o.page_ui.step(&self.state, look, t));
            let mut c = o.other.take().filter(|c| c.w == o.pw).unwrap_or_else(|| Canvas::new(o.pw, o.ph, o.scale));
            let small: HashMap<u32, Rc<Canvas>> = self.small.iter().map(|(k, v)| (*k, v.1.clone())).collect();
            screen::draw_page(&mut c, &self.text, look, &self.state, &self.page, &small, &mut o.page_ui, &mut o.page_kept, o.main);
            if login {
                // Whoever was picked: their card grows into the screen, and goes back into its place.
                let k = ease(if self.page.on { 1.0 - gone } else { gone });
                match self.page.cards.iter().find(|c| o.main && c.uid == self.page.at) {
                    Some(card) => {
                        let (r, b) = (card.rect(), rect(0.0, 0.0, o.w, o.h));
                        let at = |a: f32, b: f32| a + (b - a) * k;
                        c.picture(&o.canvas, rect(at(r.x, b.x), at(r.y, b.y), at(r.w, b.w), at(r.h, b.h)), self.page.radius * (1.0 - k), (k * 8.0).min(1.0));
                    }
                    None => c.picture(&o.canvas, rect(0.0, 0.0, o.w, o.h), 0.0, k),
                }
                soon(Some(0.0));
            }
            o.other = Some(c);
        } else {
            o.other = None;
        }
        if let Some((c, since)) = &o.before {
            let k = ((t - since) / WEAR) as f32;
            if k < 1.0 && c.w == o.pw && !page {
                o.canvas.picture(c, rect(0.0, 0.0, o.w, o.h), 0.0, 1.0 - ease(k));
                soon(Some(0.0));
            } else {
                o.before = None;
            }
        }
        next.map(|n| t + n)
    }

    fn show(&mut self, sock: &OwnedFd, id: u32, t: f64) -> io::Result<()> {
        let next = self.draw(id, t);
        self.text.aged();
        let Some(o) = self.outs.get_mut(&id) else { return Ok(()) };
        let Some(n) = o.busy.iter().position(|b| !b) else { return Ok(()) };
        o.due = next;
        let size = (o.pw * o.ph * 4) as u64;
        if o.files[n].is_none() {
            // It can't be made smaller under the lock's or the compositor's reads.
            let f = File::from(memfd_create("stillwater-lock-view", MemfdFlags::CLOEXEC | MemfdFlags::ALLOW_SEALING)?);
            ftruncate(&f, size)?;
            fcntl_add_seals(&f, SealFlags::SHRINK | SealFlags::GROW | SealFlags::SEAL)?;
            say(sock, &format!("BUF {id} {n} {} {}", o.pw, o.ph), Some(&f))?;
            o.files[n] = Some(f);
        }
        let from = o.other.as_ref().unwrap_or(&o.canvas);
        if let Some(f) = &o.files[n] {
            f.write_all_at(&from.px, 0)?;
        }
        (o.busy[n], o.may) = (true, false);
        say(sock, &format!("SHOW {id} {n} {}", self.state.lock.get("minute").parse::<i64>().unwrap_or(0)), None)
    }
}

/// The lock's keys go to an open menu first, so it hears of one.
fn menus(sock: &OwnedFd, v: &mut View) -> io::Result<()> {
    for (id, o) in &mut v.outs {
        let open = if v.page.on { o.page_ui.menu_open() } else { o.ui.menu_open() };
        let row = if v.page.on { o.page_ui.menu_row() } else { o.ui.menu_row() };
        if row != o.row_said {
            o.row_said = row;
            tell(sock, vec![("menu-row".into(), row.0.into(), row.1 as f32)])?;
        }
        if open != o.menu_said {
            o.menu_said = open;
            tell(sock, vec![("menu".into(), id.to_string(), f32::from(u8::from(open)))])?;
        }
    }
    Ok(())
}
fn tell(sock: &OwnedFd, acts: Vec<Act>) -> io::Result<()> {
    for (a, to, v) in acts {
        say(sock, &format!("ACT {a}\t{to}\t{v}"), None)?;
    }
    Ok(())
}

pub fn run() -> Result<(), String> {
    let sock = io::stdin().as_fd().try_clone_to_owned().map_err(|e| e.to_string())?;
    for (what, most) in [(Resource::As, ROOM), (Resource::Core, 0)] {
        setrlimit(what, Rlimit { current: Some(most), maximum: Some(most) }).map_err(|e| e.to_string())?;
    }
    crate::confine::confine()?;
    serve(&sock).map_err(|e| e.to_string())
}

fn serve(sock: &OwnedFd) -> io::Result<()> {
    let mut v = View::default();
    let mut buf = Zeroizing::new(vec![0u8; PACKET]);
    say(sock, "READY", None)?;
    loop {
        // All that was said, then one frame of each monitor that wants one and may.
        loop {
            let mut space = [MaybeUninit::uninit(); rustix::cmsg_space!(ScmRights(1))];
            let mut control = RecvAncillaryBuffer::new(&mut space);
            let got = match recvmsg(sock, &mut [IoSliceMut::new(&mut buf)], &mut control, RecvFlags::CMSG_CLOEXEC | RecvFlags::DONTWAIT) {
                Err(Errno::INTR) => continue,
                Err(Errno::AGAIN) => break,
                r => r?.bytes,
            };
            let file = control.drain().find_map(|m| if let RecvAncillaryMessage::ScmRights(f) = m { f.map(File::from).last() } else { None });
            if got == 0 {
                return Ok(()); // the lock is gone
            }
            if let Ok(m) = std::str::from_utf8(&buf[..got]) {
                v.hear(sock, m, file)?;
            }
            buf[..got].zeroize(); // the typed text may have been in it
        }
        menus(sock, &mut v)?;
        let t = now();
        let ready: Vec<u32> = v.outs.iter().filter(|(_, o)| o.may && o.due.is_some_and(|d| d <= t) && o.busy.contains(&false)).map(|(id, _)| *id).collect();
        for id in &ready {
            v.show(sock, *id, t)?;
        }
        if !ready.is_empty() {
            continue;
        }
        let next = v.outs.values().filter(|o| o.may && o.busy.contains(&false)).filter_map(|o| o.due).reduce(f64::min);
        let wait = next.map(|n| {
            let s = (n - now()).clamp(0.0, 60.0);
            Timespec { tv_sec: s as i64, tv_nsec: ((s.fract()) * 1e9) as i64 }
        });
        match poll(&mut [PollFd::new(sock, PollFlags::IN)], wait.as_ref()) {
            Ok(_) | Err(Errno::INTR) => {}
            Err(e) => return Err(e.into()),
        }
    }
}
