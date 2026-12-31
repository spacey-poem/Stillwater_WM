//! A core that went, and the next one: what the program is told of the first, and the second of the program.

use crate::conn::*;
use crate::tables::{self, number};
use crate::wire::{Wire, MOST};
use std::os::unix::net::UnixStream;
use std::time::{Duration, Instant};

/// Without a core for this long (none that even listens) the program is let go, as the session itself ends then.
const PATIENCE: Duration = Duration::from_secs(40);

impl Conn {
    fn log(&self, what: &str) {
        eprintln!("stillwater-between: {what}");
    }

    /// Everything that hung on the core that is gone.
    fn lost(&mut self) {
        self.core = None;
        self.link = Link::Away(Instant::now());
        self.waiting.clear();
        self.done.clear();
        self.fresh.clear();
        self.free_core.clear();
        self.next_core = 2;
        self.registry = 0;
        // Numbers it was still to give back.
        for (_, e) in std::mem::take(&mut self.ents) {
            if e.key == 0 && e.own == Own::No {
                self.free(e.prog);
            }
        }
        let mut keys: Vec<Key> = self.objs.keys().copied().collect();
        keys.sort_unstable_by(|a, b| b.cmp(a)); // the newest first: of menus the innermost
        let had: Vec<Key> = keys.into_iter().filter(|k| *k != 1 && std::mem::take(&mut self.objs.get_mut(k).unwrap().core) != 0).collect();
        let shown: std::collections::HashSet<Key> = self.objs.values().filter_map(|o| if let Of::Surface(s) = &o.of { s.now.buffer } else { None }).collect();
        for k in had {
            self.lost_one(k, &shown);
        }
    }

    fn lost_one(&mut self, k: Key, shown: &std::collections::HashSet<Key>) {
        let Some(o) = self.objs.get_mut(&k) else { return };
        let (name, version, serial) = (o.iface.name, o.version, self.serial);
        let s = Arg::Word(serial);
        match &mut o.of {
            Of::Focus { on, down } => {
                let (on, down) = (std::mem::take(on), std::mem::take(down));
                let now = Arg::Word(self.now());
                match name {
                    "wl_pointer" if on != 0 => {
                        for b in down {
                            self.tell_named(k, "button", &[s.clone(), now.clone(), Arg::Word(b), Arg::Word(0)]);
                        }
                        self.tell_named(k, "leave", &[s, Arg::Obj(on)]);
                        if version >= 5 {
                            self.tell_named(k, "frame", &[]);
                        }
                    }
                    "wl_keyboard" if on != 0 => {
                        self.tell_named(k, "leave", &[s, Arg::Obj(on)]);
                    }
                    "wl_touch" if !down.is_empty() => {
                        self.tell_named(k, "cancel", &[]);
                    }
                    "wl_data_device" if on != 0 => {
                        self.tell_named(k, "leave", &[]);
                    }
                    // The next core makes the pens it has anew.
                    "zwp_tablet_tool_v2" => {
                        if on != 0 {
                            self.tell_named(k, "proximity_out", &[]);
                            self.tell_named(k, "frame", &[now]);
                        }
                        self.over(k);
                    }
                    _ if on != 0 && name.starts_with("zwp_pointer_gesture_") => {
                        self.tell_named(k, "end", &[s, now, Arg::Word(1)]);
                    }
                    _ => {}
                }
            }
            Of::Text { on, .. } => {
                let on = std::mem::take(on);
                if on != 0 {
                    self.tell_named(k, "leave", &[Arg::Obj(on)]);
                }
            }
            Of::Lock { once, active } => {
                let (once, active) = (*once, std::mem::take(active));
                o.inert = once && active;
                if active {
                    self.tell_named(k, if name == "zwp_locked_pointer_v1" { "unlocked" } else { "unconfined" }, &[]);
                }
            }
            Of::Buffer { .. } => {
                if !shown.contains(&k) {
                    self.let_go(k);
                }
            }
            Of::Surface(s) => {
                for out in std::mem::take(&mut s.outputs) {
                    self.tell_named(k, "leave", &[Arg::Obj(out)]);
                }
                self.reach(k, 1);
            }
            Of::Xdg { serials, .. } => serials.clear(),
            Of::Popup { xdg, grab: true, .. } => {
                // A menu goes with the click that opened it.
                let xdg = *xdg;
                self.over(k);
                self.over(xdg);
            }
            Of::Nothing => match name {
                "wp_presentation_feedback" => self.over(k),
                "wl_data_source" | "zwp_primary_selection_source_v1" | "zxdg_imported_v2" | "xdg_activation_token_v1" => self.over(k),
                "zwp_tablet_v2" | "zwp_tablet_pad_v2" => self.over(k),
                "wl_data_offer" | "zwp_primary_selection_offer_v1" | "zxdg_exported_v2" => o.inert = true,
                _ => {}
            },
            _ => {}
        }
    }

    // ---- the next core ----

    fn greet(&mut self, sock: UnixStream) -> std::io::Result<()> {
        self.core = Some(Wire::new(sock)?);
        self.link = Link::Greeting;
        self.ents.insert(1, Ent { key: 1, iface: &tables::DISPLAY, prog: 0, own: Own::No });
        self.registry = self.core_id(Ent { key: 0, iface: &tables::REGISTRY, prog: 0, own: Own::Registry });
        self.say(1, 1, &[Arg::Word(self.registry)]);
        self.ask(1);
        Ok(())
    }
    /// Once it answers, all before it has.
    fn ask(&mut self, n: u8) {
        let id = self.core_id(Ent { key: 0, iface: &tables::CALLBACK, prog: 0, own: Own::Greeting(n) });
        self.say(1, 0, &[Arg::Word(id)]);
    }
    pub fn greeted(&mut self, n: u8) -> Result<(), String> {
        if n == 1 {
            let fresh = std::mem::take(&mut self.fresh);
            for g in &fresh {
                self.name_output(g);
            }
            self.fresh = fresh;
            self.ask(2);
        } else if self.first {
            self.first = false;
            for g in std::mem::take(&mut self.fresh) {
                self.new_global(g);
            }
            self.link = Link::Live;
        } else {
            self.tell_all()?;
        }
        Ok(())
    }

    /// The new core's globals under the names the program knows. Monitors go by their own names.
    fn match_globals(&mut self) {
        let mut fresh = std::mem::take(&mut self.fresh);
        let mut gone = Vec::new();
        for g in &mut self.globals {
            let at = fresh.iter().position(|f| f.iface.name == g.iface.name && f.output == g.output);
            g.core = 0;
            match at.map(|at| fresh.remove(at)) {
                Some(f) => {
                    g.core = f.core;
                    g.version = g.version.min(f.version);
                }
                None => gone.push(g.name),
            }
        }
        for f in fresh {
            self.new_global(f);
        }
        for name in gone {
            self.gone_global(name);
        }
        self.globals.retain(|g| g.core != 0);
    }

    fn tell_all(&mut self) -> Result<(), String> {
        self.link = Link::Again;
        self.match_globals();
        let mut keys: Vec<Key> = self.objs.iter().filter(|(k, o)| **k != 1 && !o.dead && !o.inert).map(|(k, _)| *k).collect();
        keys.sort_unstable();
        // One it was made with may be older than what the new core has to give.
        for k in &keys {
            if let Of::Global(name) = self.objs[k].of {
                if self.globals.iter().any(|g| g.name == name && g.version < self.objs[k].version) {
                    return Err(format!("the new core's {} is older", self.objs[k].iface.name));
                }
            }
        }
        for k in &keys {
            if !matches!(self.objs.get(k).map(|o| o.iface.name), None | Some("wl_callback" | "wl_registry")) {
                self.ensure(*k);
            }
        }
        for k in &keys {
            self.tell_set(*k);
        }
        // Subsurfaces before what they are on: they show with its commit.
        let mut bare: Vec<(usize, Key)> = Vec::new();
        let mut windows = Vec::new();
        for k in &keys {
            let Some(Obj { of: Of::Surface(s), core, .. }) = self.objs.get(k) else { continue };
            if *core == 0 {
                continue;
            }
            if s.xdg != 0 {
                windows.push(s.xdg);
            } else {
                bare.push((self.depth(*k), *k));
            }
        }
        bare.sort_unstable_by(|a, b| b.cmp(a));
        for (_, k) in bare {
            self.show(k);
        }
        for x in windows {
            let Some(Obj { of: Of::Xdg { role, .. }, .. }) = self.objs.get(&x) else { continue };
            if matches!(self.objs.get(role), Some(Obj { of: Of::Top { .. }, .. })) {
                self.begin_window(x);
            }
        }
        self.go_on();
        Ok(())
    }

    fn depth(&self, mut k: Key) -> usize {
        for n in 0..64 {
            let Some(Obj { of: Of::Surface(s), .. }) = self.objs.get(&k) else { return n };
            let Some(Obj { of: Of::Sub { parent, .. }, .. }) = self.objs.get(&s.sub) else { return n };
            k = *parent;
        }
        64
    }

    /// The core has this object now, made as it was once; false: it can't be.
    fn ensure(&mut self, k: Key) -> bool {
        let Some(o) = self.objs.get(&k) else { return false };
        if o.core != 0 {
            return true;
        }
        let name = o.iface.name;
        // Destroyed ones only where something is still made of them.
        let material = matches!(o.of, Of::Global(_))
            || matches!(name, "wl_buffer" | "wl_shm_pool" | "zwp_linux_buffer_params_v1" | "wp_linux_drm_syncobj_timeline_v1" | "xdg_toplevel_icon_v1");
        let made = if o.inert || (o.dead && !material) { None } else { o.made.clone() };
        let ok = match (&o.of, made) {
            (Of::Global(_), Some(_)) => self.bind_core(k),
            (_, Some(made)) => self.ensure(made.by) && made.args.iter().all(|a| if let Arg::Obj(a) = a { *a == 0 || self.ensure(*a) } else { true }) && self.say_new(&made, k),
            _ => false,
        };
        if !ok {
            let o = self.objs.get_mut(&k).unwrap();
            if !o.dead && !o.inert {
                self.over(k);
            }
            return false;
        }
        // What is made of parts is whole at once.
        if matches!(name, "zwp_linux_buffer_params_v1" | "xdg_toplevel_icon_v1") {
            let create = number(self.objs[&k].iface.requests, "create");
            for m in self.objs[&k].log.clone() {
                if name == "xdg_toplevel_icon_v1" || Some(m.op) != create || !self.objs[&k].dead {
                    self.say_noted(&m);
                }
            }
        }
        true
    }

    fn say_noted(&mut self, m: &Msg) -> bool {
        self.say_new(m, 0)
    }
    /// ... which makes `new`: numbered last, as the core takes new numbers only in order.
    fn say_new(&mut self, m: &Msg, new: Key) -> bool {
        let mut after = Vec::new();
        let mut args = m.args.clone();
        for a in &mut args {
            match a {
                Arg::Obj(k) if *k != 0 && !self.ensure(*k) => {
                    // (a dialog whose parent is gone has none)
                    if self.objs.get(k).is_some_and(|o| o.iface.name != "xdg_toplevel") {
                        return false;
                    }
                    *a = Arg::Obj(0);
                }
                Arg::Value(v) => {
                    let v = v.clone();
                    if !self.ensure(v.made.by) {
                        return false;
                    }
                    let maker = &self.objs[&v.made.by];
                    let (by, iface) = (maker.core, maker.iface.requests[v.made.op as usize].child_interface.unwrap());
                    let id = self.core_id(Ent { key: 0, iface, prog: 0, own: Own::Temp });
                    self.say(by, v.made.op, &[Arg::Word(id)]);
                    for l in &v.log {
                        self.say(id, l.op, &l.args);
                    }
                    after.push(id);
                    *a = Arg::Word(id);
                }
                _ => {}
            }
        }
        let by = self.objs.get(&m.by).map_or(0, |o| o.core);
        self.number(new);
        let ok = by != 0 && self.say(by, m.op, &args);
        for id in after {
            self.say(id, 0, &[]); // (destroy, of both a region and a positioner)
        }
        ok
    }

    /// What was last set on it.
    fn tell_set(&mut self, k: Key) {
        let Some(o) = self.objs.get_mut(&k).filter(|o| o.core != 0) else { return };
        let (core, reqs, name) = (o.core, o.iface.requests, o.iface.name);
        let mut also: Vec<&str> = Vec::new();
        match &mut o.of {
            Of::Top { max, full, .. } => {
                also.extend(max.then_some("set_maximized"));
                also.extend(full.then_some("set_fullscreen"));
            }
            Of::Text { total, base, .. } => *base = *total,
            _ => {}
        }
        if !matches!(name, "zwp_linux_buffer_params_v1" | "xdg_toplevel_icon_v1" | "wl_region" | "xdg_positioner") {
            for m in o.log.clone() {
                self.say_noted(&m);
            }
        } else if matches!(name, "wl_region" | "xdg_positioner") {
            for m in o.log.clone() {
                self.say(core, m.op, &m.args);
            }
        }
        for what in also {
            let args: &[Arg] = if what == "set_fullscreen" { &[Arg::Obj(0)] } else { &[] };
            self.say(core, number(reqs, what).unwrap(), args);
        }
        // The order of its subsurfaces.
        let stack = self.surface(k).map(|s| s.stack.clone()).unwrap_or_default();
        if let Some(me) = stack.iter().position(|s| *s == k) {
            for i in me + 1..stack.len() {
                self.place(stack[i], "place_above", stack[i - 1]);
            }
            for i in (0..me).rev() {
                self.place(stack[i], "place_below", stack[i + 1]);
            }
        }
    }
    fn place(&mut self, what: Key, how: &str, by: Key) {
        let sub = self.surface(what).map_or(0, |s| s.sub);
        if let Some(o) = self.objs.get(&sub).filter(|o| o.core != 0) {
            let (id, op) = (o.core, number(o.iface.requests, how).unwrap());
            self.say(id, op, &[Arg::Obj(by)]);
        }
    }

    fn surface_say(&mut self, k: Key, name: &str, args: &[Arg]) {
        let o = &self.objs[&k];
        let (id, op) = (o.core, number(o.iface.requests, name).unwrap());
        self.say(id, op, args);
    }

    /// Commits what the surface showed, then sets what the program had set but not committed.
    fn show(&mut self, k: Key) {
        let Some(s) = self.surface(k) else { return };
        let (now, pend, committed) = (s.now.clone(), s.pend.clone(), s.committed);
        if committed {
            self.look(k, &now);
            if let Some(Obj { of: Of::Buffer { busy, quiet }, .. }) = now.buffer.and_then(|b| self.objs.get_mut(&b)) {
                *quiet = !*busy; // the program has it already: it isn't given back twice
            }
            if self.objs[&k].version >= 4 {
                self.surface_say(k, "damage_buffer", &[Arg::Word(0), Arg::Word(0), Arg::Word(i32::MAX as u32), Arg::Word(i32::MAX as u32)]);
            } else {
                self.surface_say(k, "damage", &[Arg::Word(0), Arg::Word(0), Arg::Word(i32::MAX as u32), Arg::Word(i32::MAX as u32)]);
            }
            self.surface_say(k, "commit", &[]);
        }
        self.look(k, &pend);
    }
    fn look(&mut self, k: Key, l: &Look) {
        let o = &self.objs[&k];
        let op = |n: &str| number(o.iface.requests, n).unwrap();
        let (scale, transform, opaque, input, attach) =
            (op("set_buffer_scale"), op("set_buffer_transform"), op("set_opaque_region"), op("set_input_region"), op("attach"));
        let mut say = |op, a: Arg| self.say_noted(&Msg { by: k, op, args: vec![a] });
        l.scale.map(|n| say(scale, Arg::Word(n)));
        l.transform.map(|n| say(transform, Arg::Word(n)));
        l.opaque.clone().map(|r| say(opaque, r));
        l.input.clone().map(|r| say(input, r));
        let Some(b) = l.buffer else { return };
        self.say_noted(&Msg { by: k, op: attach, args: vec![Arg::Obj(b), Arg::Word(0), Arg::Word(0)] });
        // The same points: the picture was finished long ago or is still being drawn, the timeline knows.
        let sync = self.surface(k).map_or(0, |s| s.sync);
        if let Some(reqs) = self.objs.get(&sync).filter(|o| o.core != 0).map(|o| o.iface.requests) {
            for (what, point) in [("set_acquire_point", l.acquire), ("set_release_point", l.release)] {
                if let Some((t, at)) = point {
                    self.say_noted(&Msg { by: sync, op: number(reqs, what).unwrap(), args: vec![Arg::Obj(t), Arg::Word((at >> 32) as u32), Arg::Word(at as u32)] });
                }
            }
        }
    }

    /// A window or a menu asks for its first size, as when it opened.
    fn begin_window(&mut self, x: Key) {
        self.done.insert(x);
        let Some(Obj { of: Of::Xdg { surface, inited, acked, .. }, core, .. }) = self.objs.get(&x) else { return };
        let (surface, inited, acked, core) = (*surface, *inited, *acked, *core);
        let Some(s) = self.surface(surface) else { return };
        let shows = s.now.buffer.unwrap_or(0) != 0;
        if core == 0 || !(shows || inited) {
            return;
        }
        self.surface_say(surface, "commit", &[]);
        if shows || acked {
            self.waiting.insert(x);
        }
    }

    /// The core has said how large it is to be: it's shown as it was; the program draws it anew if it must.
    pub fn configured(&mut self, x: Key) {
        if !self.waiting.remove(&x) {
            return;
        }
        let Some(Obj { of: Of::Xdg { surface, serials, .. }, core, iface, .. }) = self.objs.get_mut(&x) else { return };
        let (surface, core, ack) = (*surface, *core, number(iface.requests, "ack_configure").unwrap());
        if let Some(s) = serials.pop_back() {
            serials.clear();
            self.say(core, ack, &[Arg::Word(s)]);
        }
        self.show(surface);
        self.go_on();
    }

    /// Menus and hints once what they are on is there; then the program carries on.
    pub fn go_on(&mut self) {
        while self.waiting.is_empty() {
            let next: Vec<Key> = self
                .objs
                .values()
                .filter_map(|o| match &o.of {
                    Of::Popup { xdg, parent, .. } if o.core != 0 && !self.done.contains(xdg) && self.done.contains(parent) => Some(*xdg),
                    _ => None,
                })
                .collect();
            if next.is_empty() {
                return self.carry_on();
            }
            for x in next {
                self.begin_window(x);
            }
        }
    }

    fn carry_on(&mut self) {
        // What was only made again for something else's sake goes again.
        let mut spare: Vec<(Key, u32)> = self.objs.iter().filter(|(_, o)| o.dead && o.core != 0).map(|(k, o)| (*k, o.core)).collect();
        spare.sort_unstable_by_key(|(k, _)| (self.objs[k].iface.name != "xdg_toplevel_icon_v1", *k)); // (an icon before its pictures)
        for (k, id) in spare {
            let o = self.objs.get_mut(&k).unwrap();
            let end = o.iface.requests.iter().position(|m| m.is_destructor && m.signature.is_empty());
            if let Some(op) = end.filter(|_| !matches!(o.of, Of::Global(_))) {
                o.core = 0;
                self.ents.get_mut(&id).unwrap().key = 0;
                self.say(id, op as u16, &[]);
            }
        }
        // What isn't shown again (a menu's picture) is the program's.
        let hidden: Vec<Key> = self
            .objs
            .iter()
            .filter(|(_, o)| matches!(&o.of, Of::Surface(s) if s.xdg != 0 && !self.done.contains(&s.xdg)))
            .map(|(k, _)| *k)
            .collect();
        for k in hidden {
            let b = self.surface(k).and_then(|s| s.now.buffer.take()).unwrap_or(0);
            self.let_go(b);
            self.reach(k, 0);
        }
        self.link = Link::Live;
        // Whoever waits to draw may; whoever asked whether all was heard hears it from this core.
        let calls: Vec<Key> = self.objs.iter().filter(|(k, o)| o.iface.name == "wl_callback" && o.core == 0 && !self.syncs.contains(k)).map(|(k, _)| *k).collect();
        for k in calls {
            self.over(k);
        }
        for k in self.syncs.clone() {
            self.number(k);
            self.say(1, 0, &[Arg::New(k)]);
        }
        let shown = self.done.len();
        self.log(&format!("on a new core: {shown} window{}", if shown == 1 { "" } else { "s" }));
        self.done.clear();
    }

    // ---- the loop's part ----

    /// Which ends to listen to and whether each has something to send: (program, core).
    pub fn wants(&self) -> (i16, i16) {
        let full = self.core.as_ref().is_some_and(|c| c.held() > MOST / 4);
        let listen = match self.link {
            Link::Live => !full,
            Link::Away(_) | Link::Greeting => !self.first,
            Link::Again => false, // (some milliseconds)
        };
        let write = |w: &Wire| if w.held() > 0 { libc::POLLOUT } else { 0 };
        let prog = if listen { libc::POLLIN } else { 0 } | write(&self.prog);
        (prog, self.core.as_ref().map_or(0, |c| libc::POLLIN | write(c)))
    }
    pub fn away(&self) -> bool {
        matches!(self.link, Link::Away(_))
    }

    /// One turn. False: the connection is over, for a reason worth telling or none.
    pub fn turn(&mut self, prog: i16, core: i16, to: &std::path::Path) -> bool {
        let gone = libc::POLLHUP | libc::POLLERR;
        if let Link::Away(since) = self.link {
            match UnixStream::connect(to) {
                Ok(s) => {
                    if self.greet(s).is_err() {
                        return false;
                    }
                }
                Err(_) if since.elapsed() > PATIENCE => {
                    self.log("no new core: the program is let go");
                    return false;
                }
                Err(_) => {}
            }
        }
        if core & (libc::POLLIN | gone) != 0 && self.core.is_some() {
            let open = self.core.as_mut().unwrap().read();
            loop {
                match self.core.as_mut().unwrap().next() {
                    Ok(Some((id, op, body))) => {
                        if let Err(e) = self.event(id, op, &body) {
                            self.log(&e);
                            self.prog.flush();
                            return false;
                        }
                    }
                    Ok(None) => break,
                    Err(()) => return false,
                }
            }
            if !open && !self.gone_again() {
                return false;
            }
        }
        let open = prog & (libc::POLLIN | gone) == 0 || self.prog.read();
        // (also what was read while the core was being told)
        if !self.first && self.link != Link::Again {
            if let Err(e) = self.requests() {
                self.refuse(&e);
                return false;
            }
        }
        if !open {
            if let Some(c) = &mut self.core {
                c.flush();
            }
            return false;
        }
        self.swept();
        if self.core.as_mut().is_some_and(|c| !c.flush()) && !self.gone_again() {
            return false;
        }
        self.prog.flush() && !self.too_much()
    }

    fn requests(&mut self) -> Result<(), String> {
        while let Some((id, op, body)) = self.prog.next().map_err(|_| "not Wayland".to_owned())? {
            self.request(id, op, &body)?;
        }
        Ok(())
    }

    /// The core closed. A core that does so again and again means this program.
    fn gone_again(&mut self) -> bool {
        if self.first || self.brief {
            return false;
        }
        self.returns.push_back(Instant::now());
        if self.returns.len() > 5 && self.returns.pop_front().unwrap().elapsed() < Duration::from_secs(60) {
            self.log("the core won't have it");
            return false;
        }
        self.log("the core is gone; the program waits for the next");
        self.lost();
        true
    }

    fn refuse(&mut self, why: &str) {
        self.log(why);
        let text = [why.as_bytes(), b"\0"].concat();
        self.tell(1, 0, &[Arg::Obj(1), Arg::Word(1), Arg::Block(Some(text.into()))]);
        self.prog.flush();
    }
}
