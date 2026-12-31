//! One connection of the program and its counterpart to the core.
//!
//! What the program says goes on to the core as it is, with other object numbers, and is noted on the way: for each object how it was
//! made and what was last set on it, for each surface what it last committed. When the core goes, the program's connection stays: its
//! requests are only noted then. The next core is told everything from those notes (again.rs) and the program carries on.
//!
//! An object is a `Key` here; its number with the program (`prog`) and with the core (`core`) are its own, 0 where it has none.
//! `inert`: it can't be said again (a menu that was open, a paste's offer): the program was told it's over, and what it still asks of it
//! is swallowed.

use crate::fences::Fences;
use crate::tables::{self, number};
use crate::wire::{In, Out, Wire, MOST};
use std::collections::{HashMap, HashSet, VecDeque};
use std::os::fd::OwnedFd;
use std::rc::Rc;
use std::time::Instant;
use wayland_backend::protocol::{ArgumentType as Is, Interface, MessageDesc};

pub type Key = u64;
/// From here on object numbers are the server's to give.
const SERVERS: u32 = 0xff00_0000;

#[derive(Clone)]
pub enum Arg {
    Word(u32),
    Block(Option<Rc<[u8]>>),
    Obj(Key),
    New(Key),
    Fd(Rc<OwnedFd>),
    /// A region or a positioner as it was when it was used; the program may have changed or destroyed it since.
    Value(Rc<Value>),
}
pub struct Value {
    pub made: Msg,
    pub log: Vec<Msg>,
}
#[derive(Clone)]
pub struct Msg {
    pub by: Key,
    pub op: u16,
    pub args: Vec<Arg>,
}

#[derive(Default, Clone)]
pub struct Look {
    pub buffer: Option<Key>, // Some(0): none, on purpose
    pub scale: Option<u32>,
    pub transform: Option<u32>,
    pub opaque: Option<Arg>,
    pub input: Option<Arg>,
    pub acquire: Option<(Key, u64)>,
    pub release: Option<(Key, u64)>,
}
#[derive(Default)]
pub struct Surface {
    pub pend: Look,
    pub now: Look,
    pub committed: bool,
    pub xdg: Key,
    pub sub: Key,
    pub sync: Key,
    pub stack: Vec<Key>, // the subsurfaces' surfaces and, among them, itself
    pub outputs: HashSet<Key>,
    pub owed: VecDeque<(Rc<OwnedFd>, u64)>, // the release points the core is to reach
}

/// What only some kinds of objects have.
pub enum Of {
    Nothing,
    Global(u32),
    Surface(Box<Surface>),
    Sub { surface: Key, parent: Key },
    Xdg { surface: Key, role: Key, serials: VecDeque<u32>, inited: bool, acked: bool },
    Top { xdg: Key, max: bool, full: bool },
    Popup { xdg: Key, parent: Key, grab: bool },
    Buffer { busy: bool, quiet: bool },
    Sync { surface: Key },
    Focus { on: Key, down: Vec<u32> },
    Text { on: Key, total: u32, base: u32 },
    Lock { once: bool, active: bool },
}

pub struct Obj {
    pub iface: &'static Interface,
    pub version: u32,
    pub prog: u32,
    pub core: u32,
    pub dead: bool,
    pub inert: bool,
    pub made: Option<Msg>,
    pub log: Vec<Msg>,
    pub of: Of,
}

#[derive(Clone, Copy, PartialEq)]
pub enum Own {
    No,
    Registry,
    Greeting(u8),
    Output(u32),
    Temp,
}
/// An object as the core knows it; it outlives ours until the core has let go of the number.
#[derive(Clone, Copy)]
pub struct Ent {
    pub key: Key,
    pub iface: &'static Interface,
    pub prog: u32,
    pub own: Own,
}

pub struct Global {
    pub name: u32, // with the program; stays over a new core
    pub core: u32,
    pub iface: &'static Interface,
    pub version: u32,
    pub output: Option<Rc<[u8]>>,
}

#[derive(PartialEq, Clone, Copy)]
pub enum Link {
    /// No core; since when.
    Away(Instant),
    /// Connected; what it has isn't known yet.
    Greeting,
    /// Being told about the windows.
    Again,
    Live,
}

pub struct Conn {
    pub prog: Wire,
    pub core: Option<Wire>,
    pub link: Link,
    pub first: bool,
    pub objs: HashMap<Key, Obj>,
    pub last_key: Key,
    pub pids: HashMap<u32, Key>,
    pub free_prog: Vec<u32>,
    pub next_prog: u32,
    pub ents: HashMap<u32, Ent>,
    pub free_core: Vec<u32>,
    pub next_core: u32,
    pub registry: u32,
    pub globals: Vec<Global>,
    pub last_name: u32,
    pub fresh: Vec<Global>,
    pub syncs: Vec<Key>,
    pub waiting: HashSet<Key>,
    pub done: HashSet<Key>,
    pub sweep: bool,
    pub serial: u32,
    pub fences: Rc<Fences>,
    pub peer: u32,
    pub returns: VecDeque<Instant>,
    /// A tool run in a terminal, or an app's wl-copy: it is offered all of tables::brief().
    pub tool: bool,
    /// It took one of those: it goes with this core.
    pub brief: bool,
}

/// How a request is noted: not at all, the last of its kind, or every one.
enum Keep {
    No,
    Last,
    All,
}
fn keep(iface: &str, name: &str) -> Keep {
    match (iface, name) {
        ("wl_region", "add" | "subtract") | ("zwp_linux_buffer_params_v1", "add" | "create") => Keep::All,
        ("xdg_positioner", n) if n.starts_with("set_") => Keep::All,
        ("xdg_toplevel_icon_v1", "set_name" | "add_buffer") => Keep::All,
        ("wl_subsurface", "set_position" | "set_sync" | "set_desync")
        | ("xdg_surface", "set_window_geometry")
        | ("xdg_toplevel", "set_parent" | "set_title" | "set_app_id" | "set_max_size" | "set_min_size")
        | ("xdg_toplevel_icon_manager_v1", "set_icon")
        | ("zwp_locked_pointer_v1" | "zwp_confined_pointer_v1", "set_region") => Keep::Last,
        (
            "wp_viewport"
            | "zxdg_toplevel_decoration_v1"
            | "ext_background_effect_surface_v1"
            | "org_kde_kwin_appmenu"
            | "stillwater_touch_surface_v1"
            | "wp_content_type_v1"
            | "wp_tearing_control_v1"
            | "wp_alpha_modifier_surface_v1",
            n,
        ) if n.starts_with("set_") || n.starts_with("unset_") => Keep::Last,
        _ => Keep::No,
    }
}
/// Requests that undo one another are one kind.
fn kind(name: &str) -> &str {
    match name {
        "unset_mode" => "set_mode",
        "set_desync" => "set_sync",
        n => n,
    }
}

fn of(iface: &str) -> Of {
    match iface {
        "wl_surface" => Of::Surface(Box::default()),
        "wl_buffer" => Of::Buffer { busy: false, quiet: false },
        "wl_pointer" | "wl_keyboard" | "wl_touch" | "wl_data_device" | "zwp_pointer_gesture_swipe_v1" | "zwp_pointer_gesture_pinch_v1" | "zwp_pointer_gesture_hold_v1" | "zwp_tablet_tool_v2" => {
            Of::Focus { on: 0, down: Vec::new() }
        }
        "zwp_text_input_v3" => Of::Text { on: 0, total: 0, base: 0 },
        _ => Of::Nothing,
    }
}

/// Who is at the other end.
fn peer(w: &Wire) -> u32 {
    let mut c: libc::ucred = unsafe { std::mem::zeroed() };
    let mut n = std::mem::size_of::<libc::ucred>() as libc::socklen_t;
    let ok = unsafe { libc::getsockopt(std::os::fd::AsRawFd::as_raw_fd(&w.sock), libc::SOL_SOCKET, libc::SO_PEERCRED, (&mut c as *mut libc::ucred).cast(), &mut n) } == 0;
    if ok { c.pid as u32 } else { 0 }
}

/// Whether it has a controlling terminal: somebody typed it there. What the launcher starts has none. Nothing sandboxed: that has
/// files of its own.
fn in_terminal(pid: u32) -> bool {
    let files = |who: &str| std::fs::read_link(format!("/proc/{who}/ns/mnt")).ok();
    if files("self").is_none() || files("self") != files(&pid.to_string()) {
        return false;
    }
    let stat = std::fs::read_to_string(format!("/proc/{pid}/stat")).unwrap_or_default();
    // (its name may hold anything) state, parent, group, session, terminal
    stat.rsplit_once(')').and_then(|(_, s)| s.split_whitespace().nth(4)).is_some_and(|t| t != "0")
}

/// wl-copy or wl-paste, which an app runs to copy or paste (Files, Settings, editors). Without the clipboard's own protocol they open
/// a window to get the keyboard, which stays there, empty, and nothing is copied.
fn clipboard_tool(pid: u32) -> bool {
    let exe = std::fs::read_link(format!("/proc/{pid}/exe")).unwrap_or_default();
    exe.file_name().is_some_and(|n| n == "wl-copy" || n == "wl-paste")
}

pub fn word(a: &Arg) -> u32 {
    if let Arg::Word(w) = a {
        *w
    } else {
        0
    }
}
pub fn obj(a: &Arg) -> Key {
    match a {
        Arg::Obj(k) | Arg::New(k) => *k,
        _ => 0,
    }
}

struct Parsed {
    args: Vec<Arg>,
    new: Option<u32>,
    lost: bool, // it names something that is no more
}

impl Conn {
    pub fn new(prog: Wire, fences: Rc<Fences>, program: u32) -> Self {
        let peer = peer(&prog);
        let tool = peer != program && (in_terminal(peer) || clipboard_tool(peer));
        let mut c = Self {
            prog,
            core: None,
            link: Link::Away(Instant::now()),
            first: true,
            objs: HashMap::new(),
            last_key: 1,
            pids: HashMap::new(),
            free_prog: Vec::new(),
            next_prog: SERVERS,
            ents: HashMap::new(),
            free_core: Vec::new(),
            next_core: 2,
            registry: 0,
            globals: Vec::new(),
            last_name: 0,
            fresh: Vec::new(),
            syncs: Vec::new(),
            waiting: HashSet::new(),
            done: HashSet::new(),
            sweep: false,
            serial: 0,
            fences,
            peer,
            returns: VecDeque::new(),
            tool,
            brief: false,
        };
        c.objs.insert(1, Obj { iface: &tables::DISPLAY, version: 1, prog: 1, core: 1, dead: false, inert: false, made: None, log: vec![], of: Of::Nothing });
        c.pids.insert(1, 1);
        c
    }

    pub fn now(&self) -> u32 {
        let mut t: libc::timespec = unsafe { std::mem::zeroed() };
        unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut t) };
        (t.tv_sec as u64 * 1000 + t.tv_nsec as u64 / 1_000_000) as u32
    }

    // ---- writing ----

    fn write(&self, id: u32, op: u16, args: &[Arg], to_core: bool) -> Option<Out> {
        let mut m = Out::new(id, op);
        for a in args {
            match a {
                Arg::Word(w) => m.word(*w),
                Arg::Block(b) => m.block(b.as_deref().unwrap_or(&[])),
                Arg::Fd(f) => m.fds.push(f.clone()),
                Arg::Obj(0) => m.word(0),
                Arg::Obj(k) | Arg::New(k) => {
                    let o = self.objs.get(k)?;
                    let id = if to_core { o.core } else { o.prog };
                    if id == 0 {
                        return None;
                    }
                    m.word(id);
                }
                Arg::Value(_) => return None,
            }
        }
        Some(m)
    }

    /// To the core, unless it names something the core doesn't have.
    pub fn say(&mut self, id: u32, op: u16, args: &[Arg]) -> bool {
        let Some(m) = self.write(id, op, args, true) else { return false };
        if let Some(c) = &mut self.core {
            c.send(m);
        }
        true
    }

    /// To the program, about an object it has.
    pub fn tell(&mut self, key: Key, op: u16, args: &[Arg]) -> bool {
        let Some(id) = self.objs.get(&key).map(|o| o.prog).filter(|id| *id != 0) else { return false };
        let Some(m) = self.write(id, op, args, false) else { return false };
        self.prog.send(m);
        true
    }
    pub fn tell_named(&mut self, key: Key, name: &str, args: &[Arg]) -> bool {
        let Some(op) = self.objs.get(&key).and_then(|o| number(o.iface.events, name)) else { return false };
        self.tell(key, op, args)
    }
    pub fn free(&mut self, prog: u32) {
        if prog != 0 && prog < SERVERS {
            let mut m = Out::new(1, 1); // wl_display.delete_id
            m.word(prog);
            self.prog.send(m);
        }
    }

    pub fn core_id(&mut self, ent: Ent) -> u32 {
        let id = self.free_core.pop().unwrap_or_else(|| {
            self.next_core += 1;
            self.next_core - 1
        });
        self.ents.insert(id, ent);
        id
    }

    pub fn add(&mut self, iface: &'static Interface, version: u32, prog: u32, made: Option<Msg>) -> Key {
        self.last_key += 1;
        let key = self.last_key;
        self.objs.insert(key, Obj { iface, version, prog, core: 0, dead: false, inert: false, made, log: vec![], of: of(iface.name) });
        if prog != 0 {
            self.pids.insert(prog, key);
        }
        key
    }

    /// The core is told of a new object by the message that is about to go.
    pub fn number(&mut self, key: Key) -> u32 {
        let Some(o) = self.objs.get(&key) else { return 0 };
        let id = self.core_id(Ent { key, iface: o.iface, prog: o.prog, own: Own::No });
        self.objs.get_mut(&key).unwrap().core = id;
        id
    }

    pub fn surface(&mut self, key: Key) -> Option<&mut Surface> {
        match self.objs.get_mut(&key).map(|o| &mut o.of) {
            Some(Of::Surface(s)) => Some(s),
            _ => None,
        }
    }

    // ---- reading ----

    fn parse(&mut self, from_core: bool, m: &MessageDesc, body: &[u8]) -> Result<Parsed, String> {
        let mut b = In { bytes: body };
        let mut p = Parsed { args: Vec::with_capacity(m.signature.len()), new: None, lost: false };
        let short = || format!("{}: too short", m.name);
        for s in m.signature {
            p.args.push(match s {
                Is::Int | Is::Uint | Is::Fixed => Arg::Word(b.word().ok_or_else(short)?),
                Is::Str(_) | Is::Array => Arg::Block(b.block().ok_or_else(short)?),
                Is::NewId => {
                    p.new = Some(b.word().filter(|n| *n != 0).ok_or_else(short)?);
                    Arg::New(0)
                }
                Is::Object(_) => match b.word().ok_or_else(short)? {
                    0 => Arg::Obj(0),
                    id if from_core => {
                        let key = self.ents.get(&id).map_or(0, |e| e.key);
                        p.lost |= key == 0;
                        Arg::Obj(key)
                    }
                    id => Arg::Obj(*self.pids.get(&id).ok_or_else(|| format!("{}: no object {id}", m.name))?),
                },
                Is::Fd => {
                    let from = if from_core { self.core.as_mut().unwrap() } else { &mut self.prog };
                    Arg::Fd(Rc::new(from.fds.pop_front().ok_or_else(|| format!("{}: no descriptor", m.name))?))
                }
            });
        }
        Ok(p)
    }

    /// As it is to be noted: regions and positioners by value.
    fn noted(&self, args: &[Arg]) -> Vec<Arg> {
        args.iter()
            .map(|a| match a {
                Arg::Obj(k) if *k != 0 => match self.objs.get(k) {
                    Some(o) if matches!(o.iface.name, "wl_region" | "xdg_positioner") => match &o.made {
                        Some(made) => Arg::Value(Rc::new(Value { made: made.clone(), log: o.log.clone() })),
                        None => Arg::Obj(0),
                    },
                    _ => a.clone(),
                },
                _ => a.clone(),
            })
            .collect()
    }

    /// A message of the program's.
    pub fn request(&mut self, id: u32, op: u16, body: &[u8]) -> Result<(), String> {
        let key = *self.pids.get(&id).ok_or_else(|| format!("no object {id}"))?;
        let o = &self.objs[&key];
        let (iface, version) = (o.iface, o.version);
        let m = iface.requests.get(op as usize).ok_or_else(|| format!("{} has no request {op}", iface.name))?;
        let mut p = self.parse(false, m, body)?;
        if let Some(new) = p.new {
            if new >= SERVERS || self.pids.contains_key(&new) {
                return Err(format!("{}.{}: number {new} can't be new", iface.name, m.name));
            }
        }
        let live = self.link == Link::Live;

        if iface.name == "wl_registry" {
            return self.bind(key, p);
        }
        let mut child = 0;
        if let Some(new) = p.new {
            let kind = m.child_interface.ok_or_else(|| format!("{}.{}: of what kind?", iface.name, m.name))?;
            let at = p.args.iter().position(|a| matches!(a, Arg::New(_))).unwrap();
            child = self.add(kind, version, new, None);
            p.args[at] = Arg::New(child);
            let made = Msg { by: key, op, args: self.noted(&p.args) };
            self.objs.get_mut(&child).unwrap().made = Some(made);
        }
        if iface.name == "wl_display" && m.name == "get_registry" {
            for i in 0..self.globals.len() {
                self.announce(child, i);
            }
            return Ok(());
        }
        let pass = self.note(key, m, op, &p.args, child);

        let core = self.objs[&key].core;
        let went = live && pass && core != 0 && {
            if child != 0 {
                self.number(child);
            }
            let went = self.say(core, op, &p.args);
            if !went && child != 0 {
                let id = std::mem::take(&mut self.objs.get_mut(&child).unwrap().core);
                self.ents.remove(&id);
                self.free_core.push(id);
            }
            went
        };
        // While there's no core things wait for the next one; with one, what it can't be told of is over at once.
        if child != 0 && !went && (live || self.objs[&key].inert) {
            self.over(child);
        }
        if m.is_destructor {
            self.destroyed(key);
        }
        Ok(())
    }

    pub fn announce(&mut self, registry: Key, i: usize) {
        let g = &self.globals[i];
        let name = [g.iface.name.as_bytes(), b"\0"].concat();
        let args = [Arg::Word(g.name), Arg::Block(Some(name.into())), Arg::Word(g.version)];
        self.tell(registry, 0, &args);
    }
    pub fn registries(&self) -> Vec<Key> {
        self.objs.iter().filter(|(_, o)| o.iface.name == "wl_registry").map(|(k, _)| *k).collect()
    }

    fn offered(&self, what: &str) -> Option<&'static Interface> {
        tables::global(what).or_else(|| tables::brief(what, self.tool))
    }
    fn bind(&mut self, registry: Key, p: Parsed) -> Result<(), String> {
        let (name, version) = (word(&p.args[0]), word(&p.args[2]));
        let Arg::Block(Some(what)) = &p.args[1] else { return Err("bind: of what?".into()) };
        let what = String::from_utf8_lossy(&what[..what.len() - 1]).into_owned();
        let iface = self.offered(&what).ok_or_else(|| format!("bind: no {what} here"))?;
        self.brief |= tables::global(&what).is_none();
        let g = self.globals.iter().find(|g| g.name == name);
        if g.is_some_and(|g| g.iface.name != what || version == 0 || version > g.version) {
            return Err(format!("bind: {what} {version} isn't what {name} is"));
        }
        let there = g.is_some();
        let key = self.add(iface, version, p.new.unwrap(), Some(Msg { by: registry, op: 0, args: vec![] }));
        let o = self.objs.get_mut(&key).unwrap();
        o.of = Of::Global(name);
        o.inert = !there; // (taken away while the program was asking)
        if there && self.link == Link::Live {
            self.bind_core(key);
        }
        Ok(())
    }
    pub fn bind_core(&mut self, key: Key) -> bool {
        let Some(Obj { of: Of::Global(name), version, .. }) = self.objs.get(&key) else { return false };
        let (name, version) = (*name, *version);
        let Some(g) = self.globals.iter().find(|g| g.name == name && g.core != 0) else { return false };
        let (core, what) = (g.core, g.iface.name);
        let id = self.number(key);
        self.bind_raw(core, what, version, id);
        true
    }
    pub fn bind_raw(&mut self, global: u32, what: &str, version: u32, id: u32) {
        let what = [what.as_bytes(), b"\0"].concat();
        self.say(self.registry, 0, &[Arg::Word(global), Arg::Block(Some(what.into())), Arg::Word(version), Arg::Word(id)]);
    }

    // ---- noting ----

    /// Notes a request; false: it isn't for the core.
    fn note(&mut self, key: Key, m: &MessageDesc, op: u16, args: &[Arg], child: Key) -> bool {
        let iface = self.objs[&key].iface;
        match keep(iface.name, m.name) {
            Keep::No => {}
            how => {
                let msg = Msg { by: key, op, args: self.noted(args) };
                // A window's icon is set on the manager; it's the window's all the same.
                let at = if m.name == "set_icon" { obj(&args[0]) } else { key };
                if let Some(o) = self.objs.get_mut(&at) {
                    if matches!(how, Keep::Last) {
                        o.log.retain(|l| l.by != key || kind(iface.requests[l.op as usize].name) != kind(m.name));
                        self.sweep |= at != key;
                    }
                    o.log.push(msg);
                }
            }
        }
        match (iface.name, m.name) {
            ("wl_display", "sync") => self.syncs.push(child),
            ("wl_surface", "commit") => self.commit(key),
            ("wl_surface", name) => {
                let (a, v) = (args.first().map_or(0, word), args.first().map_or(0, obj));
                let region = matches!(name, "set_opaque_region" | "set_input_region").then(|| self.noted(args).remove(0));
                let Some(s) = self.surface(key) else { return true };
                match name {
                    "attach" => s.pend.buffer = Some(v),
                    "set_buffer_scale" => s.pend.scale = Some(a),
                    "set_buffer_transform" => s.pend.transform = Some(a),
                    "set_opaque_region" => s.pend.opaque = region,
                    "set_input_region" => s.pend.input = region,
                    _ => {}
                }
            }
            ("wl_subcompositor", "get_subsurface") => {
                let (surface, parent) = (obj(&args[1]), obj(&args[2]));
                self.objs.get_mut(&child).unwrap().of = Of::Sub { surface, parent };
                if let Some(s) = self.surface(surface) {
                    s.sub = child;
                }
                if let Some(s) = self.surface(parent) {
                    if s.stack.is_empty() {
                        s.stack.push(parent);
                    }
                    s.stack.push(surface);
                }
            }
            ("wl_subsurface", "place_above" | "place_below") => {
                let Of::Sub { surface, parent } = self.objs[&key].of else { return true };
                let by = obj(&args[0]);
                if let Some(s) = self.surface(parent) {
                    s.stack.retain(|k| *k != surface);
                    if let Some(at) = s.stack.iter().position(|k| *k == by) {
                        s.stack.insert(at + (m.name == "place_above") as usize, surface);
                    } else {
                        s.stack.push(surface);
                    }
                }
            }
            ("xdg_wm_base", "get_xdg_surface") => {
                let surface = obj(&args[1]);
                self.objs.get_mut(&child).unwrap().of = Of::Xdg { surface, role: 0, serials: VecDeque::new(), inited: false, acked: false };
                if let Some(s) = self.surface(surface) {
                    s.xdg = child;
                }
            }
            ("xdg_surface", "get_toplevel" | "get_popup") => {
                // To the core a window is ours; whose it really is, our name says (parts/keep_apps.cpp reads it as the window comes).
                let name = std::ffi::CString::new(format!("between-{}", self.peer)).unwrap();
                unsafe { libc::prctl(libc::PR_SET_NAME, name.as_ptr()) };
                if let Of::Xdg { role, inited, acked, .. } = &mut self.objs.get_mut(&key).unwrap().of {
                    (*role, *inited, *acked) = (child, false, false);
                }
                self.objs.get_mut(&child).unwrap().of =
                    if m.name == "get_popup" { Of::Popup { xdg: key, parent: obj(&args[1]), grab: false } } else { Of::Top { xdg: key, max: false, full: false } };
            }
            ("xdg_surface", "ack_configure") => {
                if let Of::Xdg { serials, acked, .. } = &mut self.objs.get_mut(&key).unwrap().of {
                    *acked = true;
                    // One the core before this one sent, or one we answered ourselves: the core knows nothing of it.
                    let Some(at) = serials.iter().position(|s| *s == word(&args[0])) else { return false };
                    serials.drain(..=at);
                }
            }
            ("xdg_toplevel", name) => {
                if let Of::Top { max, full, .. } = &mut self.objs.get_mut(&key).unwrap().of {
                    match name {
                        "set_maximized" => *max = true,
                        "unset_maximized" => *max = false,
                        "set_fullscreen" => *full = true,
                        "unset_fullscreen" => *full = false,
                        _ => {}
                    }
                }
            }
            ("xdg_popup", "grab") => {
                if let Of::Popup { grab, .. } = &mut self.objs.get_mut(&key).unwrap().of {
                    *grab = true;
                }
            }
            ("xdg_popup", "reposition") => {
                let place = self.noted(args).remove(0);
                if let Some(made) = &mut self.objs.get_mut(&key).unwrap().made {
                    made.args[2] = place;
                }
            }
            ("wl_shm_pool", "resize") => {
                if let Some(made) = &mut self.objs.get_mut(&key).unwrap().made {
                    made.args[2] = args[0].clone();
                }
            }
            ("wp_linux_drm_syncobj_manager_v1", "get_surface") => {
                let surface = obj(&args[1]);
                self.objs.get_mut(&child).unwrap().of = Of::Sync { surface };
                if let Some(s) = self.surface(surface) {
                    s.sync = child;
                }
            }
            ("wp_linux_drm_syncobj_surface_v1", "set_acquire_point" | "set_release_point") => {
                let Of::Sync { surface } = self.objs[&key].of else { return true };
                let point = Some((obj(&args[0]), (word(&args[1]) as u64) << 32 | word(&args[2]) as u64));
                if let Some(s) = self.surface(surface) {
                    *(if m.name == "set_acquire_point" { &mut s.pend.acquire } else { &mut s.pend.release }) = point;
                }
            }
            ("zwp_text_input_v3", "commit") => {
                if let Of::Text { total, .. } = &mut self.objs.get_mut(&key).unwrap().of {
                    *total = total.wrapping_add(1);
                }
            }
            ("zwp_pointer_constraints_v1", "lock_pointer" | "confine_pointer") => {
                self.objs.get_mut(&child).unwrap().of = Of::Lock { once: word(&args[4]) == 1, active: false };
            }
            _ => {}
        }
        true
    }

    pub fn timeline(&self, key: Key) -> Option<Rc<OwnedFd>> {
        self.objs.get(&key)?.made.as_ref()?.args.iter().find_map(|a| if let Arg::Fd(f) = a { Some(f.clone()) } else { None })
    }

    fn commit(&mut self, key: Key) {
        let away = self.objs[&key].core == 0;
        let Some(s) = self.surface(key) else { return };
        let p = std::mem::take(&mut s.pend);
        let was = s.now.buffer.unwrap_or(0);
        s.committed = true;
        let xdg = s.xdg;
        let n = &mut s.now;
        for (to, from) in [(&mut n.opaque, p.opaque), (&mut n.input, p.input)] {
            if from.is_some() {
                *to = from;
            }
        }
        n.scale = p.scale.or(n.scale);
        n.transform = p.transform.or(n.transform);
        if let Some(b) = p.buffer {
            (n.buffer, n.acquire, n.release) = (p.buffer, p.acquire, p.release);
            let synced = p.release.is_some();
            if let Some((t, at)) = p.release {
                if let Some(t) = self.timeline(t) {
                    let owed = &mut self.surface(key).unwrap().owed;
                    owed.push_back((t, at));
                    if owed.len() > 32 {
                        owed.pop_front();
                    }
                }
            }
            if let Some(Obj { of: Of::Buffer { busy, quiet }, .. }) = self.objs.get_mut(&b) {
                (*busy, *quiet) = (!synced, false);
            }
            if was != b {
                // Nobody has looked at the one before, and nobody will.
                if away {
                    self.let_go(was);
                    self.reach(key, 1);
                }
                self.sweep |= self.objs.get(&was).is_some_and(|o| o.dead);
            }
        }
        let bare = self.surface(key).unwrap().now.buffer.unwrap_or(0) == 0;
        if let Some(Obj { of: Of::Xdg { inited, acked, role, .. }, .. }) = self.objs.get_mut(&xdg) {
            if p.buffer == Some(0) && was != 0 {
                (*inited, *acked) = (false, false); // unmapped: it begins anew
            } else if bare && *role != 0 {
                *inited = true;
            }
        }
    }

    /// A buffer is the program's again.
    pub fn let_go(&mut self, buffer: Key) {
        if let Some(Obj { of: Of::Buffer { busy, .. }, .. }) = self.objs.get_mut(&buffer) {
            if std::mem::take(busy) {
                self.tell(buffer, 0, &[]);
            }
        }
    }
    /// The release points a surface waits for, but for the newest `but`.
    pub fn reach(&mut self, surface: Key, but: usize) {
        let fences = self.fences.clone();
        if let Some(s) = self.surface(surface) {
            while s.owed.len() > but {
                let (t, at) = s.owed.pop_front().unwrap();
                fences.reach(&t, at);
            }
        }
    }

    // ---- the end of objects ----

    /// The program destroyed it.
    fn destroyed(&mut self, key: Key) {
        let o = self.objs.get_mut(&key).unwrap();
        let (prog, core) = (std::mem::take(&mut o.prog), std::mem::take(&mut o.core));
        o.dead = true;
        self.pids.remove(&prog);
        match self.ents.get_mut(&core) {
            Some(e) => e.key = 0, // (its number is free once the core says so)
            None => self.free(prog),
        }
        if prog >= SERVERS {
            self.free_prog.push(prog);
        }
        match self.objs[&key].of {
            Of::Sub { surface, parent } => {
                if let Some(s) = self.surface(surface) {
                    s.sub = 0;
                }
                if let Some(s) = self.surface(parent) {
                    s.stack.retain(|k| *k != surface);
                }
            }
            Of::Xdg { surface, .. } => {
                if let Some(s) = self.surface(surface) {
                    s.xdg = 0;
                }
            }
            Of::Top { xdg, .. } | Of::Popup { xdg, .. } => {
                if let Some(Obj { of: Of::Xdg { role, .. }, .. }) = self.objs.get_mut(&xdg) {
                    *role = 0;
                }
            }
            Of::Sync { surface } => {
                if let Some(s) = self.surface(surface) {
                    s.sync = 0;
                }
            }
            Of::Surface(_) if core == 0 => self.reach(key, 0),
            _ => {}
        }
        // These are noted by value, nothing else ever needs them.
        if matches!(self.objs[&key].iface.name, "wl_region" | "xdg_positioner" | "wp_presentation_feedback") {
            self.objs.remove(&key);
        } else {
            self.sweep = true;
        }
    }

    /// The server's side destroyed it by an event.
    fn ended(&mut self, key: Key) {
        let Some(o) = self.objs.remove(&key) else { return };
        self.pids.remove(&o.prog);
        self.syncs.retain(|k| *k != key);
        match self.ents.get_mut(&o.core) {
            Some(e) => e.key = 0,
            None => self.free(o.prog),
        }
    }

    /// There will be no more of this object: the program is told, in the protocol's own words.
    pub fn over(&mut self, key: Key) {
        let Some(o) = self.objs.get_mut(&key) else { return };
        o.inert = true;
        let name = o.iface.name;
        match name {
            "wl_callback" => {
                let now = self.now();
                self.tell(key, 0, &[Arg::Word(now)]);
                self.ended(key);
            }
            "wp_presentation_feedback" => {
                self.tell_named(key, "discarded", &[]);
                self.ended(key);
            }
            "xdg_popup" => {
                self.tell_named(key, "popup_done", &[]);
            }
            "wl_data_source" | "zwp_primary_selection_source_v1" => {
                self.tell_named(key, "cancelled", &[]);
            }
            "xdg_activation_token_v1" => {
                self.tell_named(key, "done", &[Arg::Block(Some(Rc::from(&b"\0"[..])))]);
            }
            "zwp_tablet_tool_v2" | "zwp_tablet_v2" | "zwp_tablet_pad_v2" => {
                self.tell_named(key, "removed", &[]);
            }
            "zxdg_imported_v2" => {
                self.tell_named(key, "destroyed", &[]);
            }
            _ => {}
        }
    }

    /// Forgets destroyed objects nothing noted needs any more (and with them their descriptors).
    pub fn swept(&mut self) {
        if !std::mem::take(&mut self.sweep) {
            return;
        }
        fn msg(m: &Msg, to: &mut Vec<Key>) {
            to.push(m.by);
            m.args.iter().for_each(|a| arg(a, to));
        }
        fn arg(a: &Arg, to: &mut Vec<Key>) {
            match a {
                Arg::Obj(k) => to.push(*k),
                Arg::Value(v) => {
                    msg(&v.made, to);
                    v.log.iter().for_each(|m| msg(m, to));
                }
                _ => {}
            }
        }
        let mut todo: Vec<Key> = self.objs.iter().filter(|(_, o)| !o.dead).map(|(k, _)| *k).collect();
        let mut seen = HashSet::new();
        while let Some(k) = todo.pop() {
            let Some(o) = self.objs.get(&k) else { continue };
            if !seen.insert(k) {
                continue;
            }
            if let Some(m) = &o.made {
                // A dialog doesn't keep its destroyed parent's window, nor a menu.
                msg(m, &mut todo);
            }
            o.log.iter().for_each(|m| msg(m, &mut todo));
            if let Of::Surface(s) = &o.of {
                for l in [&s.now, &s.pend] {
                    todo.extend(l.buffer);
                    todo.extend(l.acquire.iter().chain(&l.release).map(|p| p.0));
                    l.opaque.iter().chain(&l.input).for_each(|a| arg(a, &mut todo));
                }
            }
        }
        self.objs.retain(|k, _| seen.contains(k));
    }

    // ---- the core's side ----

    /// A message of the core's.
    pub fn event(&mut self, id: u32, op: u16, body: &[u8]) -> Result<(), String> {
        let Some(e) = self.ents.get(&id).copied() else { return Err(format!("the core speaks of {id}")) };
        let m = e.iface.events.get(op as usize).ok_or_else(|| format!("{} has no event {op}", e.iface.name))?;
        let mut p = self.parse(true, m, body)?;
        match e.own {
            Own::No => {}
            own => return self.own_event(own, m.name, &p.args),
        }
        if id == 1 {
            let n = word(&p.args[0]);
            if m.name == "delete_id" {
                if let Some(e) = self.ents.remove(&n) {
                    self.free_core.push(n);
                    self.free(e.prog);
                }
                return Ok(());
            }
            let Arg::Block(text) = &p.args[2] else { unreachable!() };
            let text = String::from_utf8_lossy(text.as_deref().unwrap_or(b"")).trim_end_matches('\0').to_owned();
            let on = obj(&p.args[0]);
            let what = self.objs.get(&on).map_or("?", |o| o.iface.name);
            if !self.tell(1, 0, &p.args) {
                self.tell(1, 0, &[Arg::Obj(1), p.args[1].clone(), p.args[2].clone()]);
            }
            return Err(format!("the core refused it: {what}: {text} ({})", word(&p.args[1])));
        }

        // Something new of the core's: a paste's offer, a buffer made of planes.
        if let Some(new) = p.new {
            let kind = m.child_interface.ok_or("a new object of no kind")?;
            let there = self.objs.get(&e.key).filter(|o| o.prog != 0).map(|o| o.version);
            let mut key = 0;
            let mut prog = 0;
            if let Some(version) = there {
                prog = self.free_prog.pop().unwrap_or_else(|| {
                    self.next_prog += 1;
                    self.next_prog - 1
                });
                key = self.add(kind, version, prog, None);
                self.objs.get_mut(&key).unwrap().core = new;
            }
            self.ents.insert(new, Ent { key, iface: kind, prog, own: Own::No });
            if let Some(a) = p.args.iter_mut().find(|a| matches!(a, Arg::New(_))) {
                *a = Arg::New(key);
            }
        }
        if e.key == 0 || !self.objs.contains_key(&e.key) {
            return Ok(());
        }
        if self.heard(e.key, m.name, &mut p.args) && !p.lost {
            self.tell(e.key, op, &p.args);
        }
        if m.is_destructor {
            self.ended(e.key);
        }
        if e.iface.name == "xdg_surface" && self.link == Link::Again {
            self.configured(e.key);
        }
        Ok(())
    }

    /// Notes an event; false: it isn't for the program.
    fn heard(&mut self, key: Key, name: &str, args: &mut [Arg]) -> bool {
        let iface = self.objs[&key].iface.name;
        if let ("wl_pointer" | "wl_keyboard" | "wl_touch", "enter" | "button" | "key" | "down") = (iface, name) {
            self.serial = word(&args[0]);
        }
        let mut made = None;
        if let ("zwp_linux_buffer_params_v1", "created" | "failed") = (iface, name) {
            let o = self.objs.get_mut(&key).unwrap();
            let create = number(o.iface.requests, "create").unwrap();
            if let Some(at) = o.log.iter().position(|m| m.op == create) {
                let was = o.log.remove(at);
                // To be made again it's the kind that doesn't wait: create_immed(new, width, height, format, flags).
                let op = number(o.iface.requests, "create_immed").unwrap();
                made = Some(Msg { by: key, op, args: [vec![Arg::New(obj(&args.first().cloned().unwrap_or(Arg::Obj(0))))], was.args].concat() });
            }
        }
        if let (Some(made), "created") = (made, name) {
            if let Some(b) = self.objs.get_mut(&obj(&args[0])) {
                b.made = Some(made);
            }
        }
        let at = |i: usize| args.get(i).map_or(0, obj);
        match &mut self.objs.get_mut(&key).unwrap().of {
            Of::Buffer { busy, quiet } if name == "release" => {
                *busy = false;
                return !std::mem::take(quiet);
            }
            Of::Surface(s) => {
                if name == "enter" && at(0) != 0 {
                    s.outputs.insert(at(0)); // (0: our own look at that monitor)
                } else if name == "leave" {
                    s.outputs.remove(&at(0));
                }
            }
            Of::Xdg { serials, .. } if name == "configure" => {
                serials.push_back(word(&args[0]));
                if serials.len() > 256 {
                    serials.pop_front();
                }
            }
            Of::Top { max, full, .. } if name == "configure" => {
                if let Arg::Block(states) = &args[2] {
                    let has = |n: u32| states.as_deref().unwrap_or(&[]).chunks_exact(4).any(|c| c == n.to_ne_bytes());
                    (*max, *full) = (has(1), has(2));
                }
            }
            Of::Focus { on, down } => match (iface, name) {
                ("wl_pointer" | "wl_keyboard" | "wl_data_device", "enter") => *on = at(1),
                ("wl_pointer" | "wl_keyboard" | "wl_data_device", "leave") => (*on, *down) = (0, vec![]),
                ("wl_pointer", "button") => {
                    down.retain(|b| *b != word(&args[2]));
                    if word(&args[3]) == 1 {
                        down.push(word(&args[2]));
                    }
                }
                ("wl_touch", "down") => down.push(word(&args[3])),
                ("wl_touch", "up") => down.retain(|b| *b != word(&args[2])),
                ("wl_touch", "cancel") => down.clear(),
                ("zwp_tablet_tool_v2", "proximity_in") => *on = at(2),
                ("zwp_tablet_tool_v2", "proximity_out") => *on = 0,
                (_, "begin") => *on = at(2),
                (_, "end") => *on = 0,
                _ => {}
            },
            Of::Text { on, base, .. } => match name {
                "enter" => *on = at(0),
                "leave" => *on = 0,
                // It counts the program's commits; this core hasn't seen those before it.
                "done" => args[0] = Arg::Word(word(&args[0]).wrapping_add(*base)),
                _ => {}
            },
            Of::Lock { active, .. } => *active = matches!(name, "locked" | "confined"),
            _ => {}
        }
        true
    }

    fn own_event(&mut self, own: Own, name: &str, args: &[Arg]) -> Result<(), String> {
        match (own, name) {
            (Own::Registry, "global") => {
                let Arg::Block(Some(what)) = &args[1] else { return Ok(()) };
                let Some(iface) = std::str::from_utf8(&what[..what.len() - 1]).ok().and_then(|w| self.offered(w)) else { return Ok(()) };
                let g = Global { name: 0, core: word(&args[0]), iface, version: word(&args[2]).min(iface.version), output: None };
                if self.link == Link::Greeting {
                    self.fresh.push(g);
                } else {
                    self.name_output(&g);
                    self.new_global(g);
                }
            }
            (Own::Registry, "global_remove") => {
                let n = word(&args[0]);
                self.fresh.retain(|g| g.core != n);
                if let Some(at) = self.globals.iter().position(|g| g.core == n) {
                    let g = self.globals.remove(at);
                    self.gone_global(g.name);
                }
                if let Some(id) = self.ents.iter().find(|(_, e)| e.own == Own::Output(n)).map(|(id, _)| *id) {
                    self.say(id, 0, &[]);
                    self.ents.get_mut(&id).unwrap().own = Own::Temp;
                }
            }
            (Own::Greeting(n), "done") => self.greeted(n)?,
            (Own::Output(n), "name") => {
                if let Some(g) = self.fresh.iter_mut().chain(&mut self.globals).find(|g| g.core == n) {
                    if let Arg::Block(name) = &args[0] {
                        g.output = name.clone();
                    }
                }
            }
            _ => {}
        }
        Ok(())
    }
    pub fn new_global(&mut self, mut g: Global) {
        self.last_name += 1;
        g.name = self.last_name;
        self.globals.push(g);
        for r in self.registries() {
            self.announce(r, self.globals.len() - 1);
        }
    }
    pub fn gone_global(&mut self, name: u32) {
        for r in self.registries() {
            self.tell(r, 1, &[Arg::Word(name)]);
        }
    }
    /// Our own look at a monitor: its name is how it's known again.
    pub fn name_output(&mut self, g: &Global) {
        if g.iface.name == "wl_output" && g.version >= 4 {
            let id = self.core_id(Ent { key: 0, iface: &tables::OUTPUT, prog: 0, own: Own::Output(g.core) });
            self.bind_raw(g.core, "wl_output", 4, id);
        }
    }

    pub fn too_much(&self) -> bool {
        self.prog.held() > MOST
    }
}
