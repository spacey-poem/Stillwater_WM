//! Several people signed in at once, when the core is the display manager (docs/split-plan.md, section 16).
//!
//! Each has a desk: their windows and workspaces, what their interface made of them, their lock, and that
//! interface itself (a PluginHost: a relay, plugin/split/relay.cpp, with their own process behind it). The
//! core's account has one too, for the login screen. One desk is on screen (`wm.owner`); the others wait in
//! `State::desks` and `wm.parked`.
//!
//! In C terms: State has one struct of each kind (`plugin`, `key_rules`, `wm.nodes`...) that all the code
//! works on, and a desk is the same structs in a table. Going on screen swaps them. A desk that is away is
//! not asleep: its windows commit, its interface has timers and things to say. That runs with its structs
//! swapped in for the moment (`on_desk`), so what it does lands in its own desk and nothing on screen moves.
//! `desk_away` says that this is going on: what isn't a desk's but the screen's (the keyboard's focus,
//! frames) leaves it alone.
//!
//! Without a display manager there are no desks: `on_desk` just calls, and users.rs swaps the windows only.

use std::time::Instant;

use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::reexports::wayland_server::Resource;
use smithay::wayland::compositor::{is_sync_subsurface, with_states};

use crate::plugin::abi::MsStr;
use crate::plugin::PluginHost;
use crate::protocols::{LockHeld, LOCK_LEAVE_LIMIT};
use crate::state::State;
use crate::users;
use crate::wm::{DeskScene, Parked};

pub struct Desk {
    plugin: PluginHost,
    key_rules: crate::key_rules::KeyRules,
    asks: crate::asks::Asks,
    lock: LockHeld,
    look: crate::render::Look,
    /// It was called since its interface was last told what is new.
    touched: bool,
    /// Something of it looks different since its picture was drawn (desk_pictures.rs).
    pub changed: bool,
}

/// How often a desk that nothing happened to is looked after.
const LOOK_AFTER: std::time::Duration = std::time::Duration::from_millis(100);

impl State {
    /// The desk swapped in: whose interface `plugin` is.
    pub fn desk_uid(&self) -> u32 {
        self.plugin.uid
    }

    fn desk_swap(&mut self, d: &mut Desk, p: &mut Parked) {
        use std::mem::swap;
        swap(&mut self.plugin, &mut d.plugin);
        swap(&mut self.key_rules, &mut d.key_rules);
        swap(&mut self.asks, &mut d.asks);
        swap(&mut self.protocols.held, &mut d.lock);
        self.fx.swap_look(&mut d.look);
        self.wm.swap_look(&mut d.look);
        self.wm.swap_user(p);
    }

    /// Runs `f` with `uid`'s desk in place. None: they have none (they signed out).
    pub fn on_desk<R>(&mut self, uid: u32, f: impl FnOnce(&mut State) -> R) -> Option<R> {
        if !users::display() || uid == self.plugin.uid {
            return Some(f(self));
        }
        let here = self.plugin.uid;
        let mut d = self.desks.remove(&uid)?;
        let Some(mut p) = self.wm.parked.remove(&uid) else {
            self.desks.insert(uid, d);
            return None;
        };
        self.desk_swap(&mut d, &mut p);
        self.desks.insert(here, d);
        self.wm.parked.insert(here, p);
        let was = (self.desk_away, self.needs_redraw, self.wm.free_scroll, self.wm.ipc_dirty);
        self.desk_away = uid != self.wm.owner;
        self.needs_redraw &= !self.desk_away;
        let r = f(self);
        // One that isn't on screen changes nothing there. (The one that is, called from another's: it may.)
        let changed = self.desk_away && self.needs_redraw;
        if self.desk_away {
            (self.needs_redraw, self.wm.free_scroll, self.wm.ipc_dirty) = (was.1, was.2, was.3);
        }
        self.desk_away = was.0;
        // Both are where they were put: desks come and go only between the loop's turns.
        let (mut d, mut p) = (self.desks.remove(&here).expect("a desk"), self.wm.parked.remove(&here).expect("its windows"));
        self.desk_swap(&mut d, &mut p);
        d.touched = true;
        d.changed |= changed;
        self.desks.insert(uid, d);
        self.wm.parked.insert(uid, p);
        Some(r)
    }

    /// Whose desk a surface belongs on.
    pub fn surface_uid(&self, surface: &WlSurface) -> u32 {
        surface.client().map_or(self.wm.owner, |c| users::client_uid(&c))
    }

    /// Whose desk to go to for this surface, if it isn't the one in place.
    pub fn other_desk(&self, surface: &WlSurface) -> Option<u32> {
        let uid = self.surface_uid(surface);
        (users::display() && uid != self.plugin.uid && self.desks.contains_key(&uid)).then_some(uid)
    }

    /// Something of a desk's changed from outside its interface: it is told soon.
    pub fn desk_touch(&mut self, uid: u32) {
        if let Some(d) = self.desks.get_mut(&uid) {
            d.touched = true;
        }
    }

    /// ms_host.desk_add: `uid` is signed in; an interface of their own is started with `stash`.
    pub fn desk_add(&mut self, uid: u32, stash: &[u8]) -> bool {
        if !users::display() || uid == self.plugin.uid || uid == users::primary_uid() || self.desks.contains_key(&uid) {
            return false;
        }
        let mut plugin = PluginHost::new(self.plugin.path.clone());
        plugin.uid = uid;
        plugin.stash = stash.to_vec();
        let mut p = Parked::new(self.wm.initial_workspaces);
        let mut scene = DeskScene::new();
        scene.usable = smithay::utils::Rectangle::from_size(self.wm.output.size);
        p.scene = Some(Box::new(scene));
        self.wm.parked.insert(uid, p);
        let desk = Desk {
            plugin,
            key_rules: Default::default(),
            asks: Default::default(),
            lock: LockHeld::default(),
            look: crate::render::Look::new(&self.config),
            touched: true,
            changed: true,
        };
        self.desks.insert(uid, desk);
        users::person_in(uid, true);
        let up = self.on_desk(uid, |s| {
            s.plugin_reload_now();
            s.plugin.is_loaded()
        });
        if up != Some(true) {
            tracing::error!("uid {uid}: their side of the interface doesn't load");
            self.desk_drop(uid);
            return false;
        }
        tracing::info!("a desk for uid {uid}");
        true
    }

    /// ms_host.desk_remove: signed out. Not the one on screen.
    pub fn desk_remove(&mut self, uid: u32) -> bool {
        if uid == self.wm.owner || uid == users::primary_uid() {
            return false;
        }
        // (not at once: it may be one of its own calls that asks)
        let plugin = if uid == self.plugin.uid { Some(&mut self.plugin) } else { self.desks.get_mut(&uid).map(|d| &mut d.plugin) };
        plugin.map(|p| p.going = true).is_some()
    }

    fn desk_drop(&mut self, uid: u32) {
        users::person_in(uid, false);
        self.on_desk(uid, |s| {
            s.plugin_shutdown();
            s.plugin_drop_globals();
            // Their canvases' framebuffers go with the GL context current, at the next paint.
            let mut fbos = std::mem::take(&mut s.plugin.dead_fbos);
            let mut syncs = std::mem::take(&mut s.plugin.dead_syncs);
            for (_, n) in std::mem::take(&mut s.wm.nodes) {
                if let Some(mut c) = n.canvas {
                    fbos.extend((c.fbo != 0).then_some(c.fbo));
                    syncs.extend(crate::plugin::canvas_syncs(&mut c));
                }
            }
            s.gl_leftovers.0.extend(fbos);
            s.gl_leftovers.1.extend(syncs);
        });
        self.desks.remove(&uid);
        self.wm.parked.remove(&uid);
        self.protocols.input_methods_away.remove(&uid);
        let (fbos, syncs) = std::mem::take(&mut self.gl_leftovers);
        self.plugin.dead_fbos.extend(fbos);
        self.plugin.dead_syncs.extend(syncs);
        tracing::info!("the desk of uid {uid} is gone");
    }

    /// Whether `uid`'s desk can go on screen now. Asked for inside a call of an interface's: it does right after.
    pub fn desk_may_show(&mut self, uid: u32) -> bool {
        if uid != self.plugin.uid && !self.desks.contains_key(&uid) {
            tracing::warn!("uid {uid} isn't signed in: not shown");
            return false;
        }
        if self.plugin.busy() || self.desk_away {
            self.loop_handle.insert_idle(move |state| state.set_owner(uid));
            return false;
        }
        true
    }

    /// `uid`'s desk on screen, `leaving`'s off it (set_owner() has ended grabs and pop-ups).
    pub fn desk_show(&mut self, leaving: u32, uid: u32) {
        // What was being taken of the screen was for the one leaving it.
        let recordings: Vec<_> = self.screencopy.recordings.iter().map(|r| r.handle).collect();
        for h in recordings {
            self.plugin_record_stop(h);
        }
        self.screencopy.plugin_leave();
        self.plugin_captured();
        self.wm.free_scroll = false;
        // An unlocked login screen opens over the desktop as a lock does over the one it was on.
        // (Unless their picture has grown over it: that is what comes, desk_pictures.rs.)
        let grown = self.wm.nodes.values().any(|n| n.desk == Some(uid));
        let over = if self.wm.locked && self.wm.lock_covered && !grown { self.wm.lock_surfaces.clone() } else { Vec::new() };
        let layers = self.layers_park();
        self.input_methods_trade(leaving, uid);
        let (Some(mut d), Some(mut p)) = (self.desks.remove(&uid), self.wm.parked.remove(&uid)) else { return };
        let arriving = std::mem::replace(&mut p.layers, layers);
        self.desk_swap(&mut d, &mut p);
        d.touched = true;
        self.desks.insert(leaving, d);
        self.wm.parked.insert(leaving, p);
        self.wm.owner = uid;
        users::now_on_screen(uid);
        self.screen_as_new();
        if !self.wm.locked && !over.is_empty() {
            self.wm.lock_leaving = over;
            self.protocols.held.leaving_until = Some(Instant::now() + LOCK_LEAVE_LIMIT);
        }
        self.layers_unpark(arriving);
        self.owner_arrived();
        self.update_idle_inhibit();
        self.on_desk(leaving, |s| s.plugin_desk_shown(false));
        self.plugin_desk_shown(true);
    }

    /// The devices as at the start: whoever arrives has their own to say (the relay says it again).
    fn screen_as_new(&mut self) {
        self.set_secure_input(0);
        self.input_cfg = Default::default();
        self.apply_input_config();
        self.set_keymap("", "", "", "");
        self.set_output_gamma(None);
        self.set_key_modes(Default::default(), crate::plugin::abi::MS_CAPS_LOCK, 0);
        self.game_keys = false;
        self.hands_off();
        self.cursor_hide(false);
        self.cursor_named = None;
        self.luminance.interval_ms = 0;
        users::set_capture_clients("");
    }

    fn plugin_desk_shown(&mut self, on: bool) {
        self.plugin_call(|m| {
            if let Some(f) = m.desk_shown {
                unsafe { f(m.this, on as u32) }
            }
        });
    }

    /// ms_host.desk_say: a word from this desk's relay to `to`'s, which hears it once this call is over
    /// (neither is ever called from inside the other).
    pub fn desk_say(&mut self, to: u32, text: Vec<u8>) -> bool {
        let from = self.plugin.uid;
        if to == from || !self.desks.contains_key(&to) {
            return false;
        }
        self.loop_handle.insert_idle(move |state| {
            state.on_desk(to, |s| {
                s.plugin_call(|m| {
                    if let Some(f) = m.desk_said {
                        unsafe { f(m.this, from, MsStr::from_bytes(&text)) }
                    }
                })
            });
        });
        true
    }

    /// Once per loop iteration, after the one on screen: the others' interfaces are told what is new.
    pub fn desks_iteration(&mut self) {
        if self.desks.is_empty() {
            return;
        }
        let due = self.desks_looked.elapsed() >= LOOK_AFTER;
        if due {
            self.desks_looked = Instant::now();
        }
        let uids: Vec<u32> = self.desks.keys().copied().collect();
        for uid in uids {
            let Some(d) = self.desks.get_mut(&uid) else { continue };
            if d.plugin.going && !d.plugin.busy() {
                self.desk_drop(uid);
            } else if due || std::mem::take(&mut d.touched) {
                self.on_desk(uid, |s| s.plugin_iteration_away());
                if let Some(d) = self.desks.get_mut(&uid) {
                    d.touched = false;
                }
            }
        }
        self.desk_pictures_wake();
    }

    /// Every desk's, one after the other (a new build of the plugin, the end).
    pub fn every_desk(&mut self, f: impl Fn(&mut State)) {
        f(self);
        let uids: Vec<u32> = self.desks.keys().copied().collect();
        for uid in uids {
            self.on_desk(uid, &f);
        }
    }

    /// A surface of somebody's who is away committed, their desk in place: what commit() (handlers.rs) does
    /// for a window, but for what is only the screen's.
    pub fn commit_away(&mut self, surface: &WlSurface, root: &WlSurface) {
        self.needs_redraw = true; // (of its picture: on_desk)
        self.plugin_surface_commit(surface);
        if root == surface {
            self.toplevel_icon_commit(surface);
        }
        if is_sync_subsurface(surface) {
            return;
        }
        let Some(id) = self.wm.find_toplevel(root) else { return };
        let Some(w) = self.wm.get(id) else { return };
        w.window.on_commit();
        let (tl, mapped) = (w.toplevel().clone(), w.mapped);
        if root != surface {
            return self.plugin_window_content(id);
        }
        if !tl.is_initial_configure_sent() {
            self.wm.float_if_fixed(id);
            self.plugin_sync();
            if !self.window_hold(id) {
                self.wm.relayout();
                tl.send_configure();
            }
            return;
        }
        let has_buffer = with_states(surface, |s| {
            s.data_map
                .get::<smithay::backend::renderer::utils::RendererSurfaceStateUserData>()
                .is_some_and(|d| d.lock().unwrap().buffer().is_some())
        });
        if has_buffer && !mapped {
            self.introduce_surface(surface);
            self.wm.map_window(id, false);
        } else if !has_buffer && mapped {
            if let Some(w) = self.wm.get_mut(id) {
                w.mapped = false;
            }
        }
    }
}
