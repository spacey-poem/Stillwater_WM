//! One loaded plugin part: its store, its instance, the objects it made (popouts, cards, bars,
//! pages), and the guarded call every export goes through.

use std::ffi::c_void;
use std::path::PathBuf;
use std::time::Instant;

use wasmtime::component::{Linker, ResourceAny};
use wasmtime::Store;

use crate::bindings::corrector::Corrector;
use crate::bindings::files_archive::FilesArchive;
use crate::bindings::files_plugin::FilesPlugin;
use crate::bindings::ime::Ime;
use crate::bindings::settings_ui::SettingsUi;
use crate::bindings::shell::Shell;
use crate::bindings::spatial::Spatial;
use crate::bindings::standalone::Standalone;
use crate::engine;
use crate::ffi;
use crate::state::State;

pub enum Inst {
    Shell(Shell),
    Settings(SettingsUi),
    App(Standalone),
    Ime(Ime),
    Files(FilesPlugin),
    Corrector(Corrector),
    Archive(FilesArchive),
    Spatial(Spatial),
}

/// The worlds (swr_world).
pub const WORLD_SHELL: u32 = 0;
pub const WORLD_SETTINGS_UI: u32 = 1;
pub const WORLD_STANDALONE: u32 = 2;
pub const WORLD_IME: u32 = 3;
pub const WORLD_FILES_PLUGIN: u32 = 4;
// 5 was a lock screen; not to be used again.
pub const WORLD_CORRECTOR: u32 = 6;
pub const WORLD_FILES_ARCHIVE: u32 = 7;
pub const WORLD_SPATIAL: u32 = 8;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Kind {
    Popout,
    Card,
    Bar,
    Page,
    Window,
}

pub struct Plugin {
    pub store: Store<State>,
    pub inst: Inst,
    objs: Vec<Option<(Kind, ResourceAny)>>,
    dead: Option<String>,
    deadline: u64,
    slow_ms: u128,
    /// Compiled by this process on loading: the compile service had nothing for it.
    pub compiled: bool,
}

pub struct Config {
    pub id: String,
    pub world: u32,
    pub wasm_path: PathBuf,
    pub data_dir: PathBuf,
    pub assets_dir: Option<PathBuf>,
    pub perms: u32,
    pub memory_mib: u32,
    pub storage_mib: u32,
    pub deadline_ms: u32,
    pub slow_ms: u32,
    pub downloads_dir: Option<PathBuf>,
}

fn or(v: u32, d: u32) -> u32 {
    if v == 0 {
        d
    } else {
        v
    }
}

impl Plugin {
    pub fn load(cfg: Config, host: ffi::swr_host, ctx: *mut c_void) -> anyhow::Result<Plugin> {
        let engine = engine::engine()?;
        let bytes = std::fs::read(&cfg.wasm_path)
            .map_err(|e| anyhow::anyhow!("{}: {e}", cfg.wasm_path.display()))?;
        let (component, compiled) = engine::load_component(&bytes)?;
        if cfg.world != WORLD_CORRECTOR && cfg.world != WORLD_SPATIAL {
            crate::state::make_private_dir(&cfg.data_dir)?; // those have no storage
        }

        // MiB of linear memory: what the host passes (it applies its own policy: the compositor at
        // most 256 for shell parts, stillwater-app the manifest's for an app in its own process), at
        // most 4096 (wasm32's whole address space); 64 when unset.
        let memory = (or(cfg.memory_mib, 64).min(4096) as usize) << 20;
        let mut state = State::new(
            host,
            ctx,
            cfg.perms,
            cfg.id.clone(),
            cfg.data_dir.clone(),
            cfg.assets_dir.clone(),
            memory,
            (or(cfg.storage_mib, 16) as u64) << 20,
        );
        state.downloads_dir = cfg.downloads_dir.clone();
        let mut store = Store::new(engine, state);
        store.limiter(|s| &mut s.limits);
        let deadline = engine::ticks(or(cfg.deadline_ms, 250));
        store.set_epoch_deadline(deadline);
        store.epoch_deadline_trap();

        let mut linker: Linker<State> = Linker::new(engine);
        engine::enter();
        let inst = match cfg.world {
            0 => {
                Shell::add_to_linker::<State, wasmtime::component::HasSelf<State>>(&mut linker, |s| s)?;
                Shell::instantiate(&mut store, &component, &linker).map(Inst::Shell)
            }
            1 => {
                SettingsUi::add_to_linker::<State, wasmtime::component::HasSelf<State>>(&mut linker, |s| s)?;
                SettingsUi::instantiate(&mut store, &component, &linker).map(Inst::Settings)
            }
            2 => {
                Standalone::add_to_linker::<State, wasmtime::component::HasSelf<State>>(&mut linker, |s| s)?;
                Standalone::instantiate(&mut store, &component, &linker).map(Inst::App)
            }
            3 => {
                Ime::add_to_linker::<State, wasmtime::component::HasSelf<State>>(&mut linker, |s| s)?;
                Ime::instantiate(&mut store, &component, &linker).map(Inst::Ime)
            }
            4 => {
                FilesPlugin::add_to_linker::<State, wasmtime::component::HasSelf<State>>(&mut linker, |s| s)?;
                FilesPlugin::instantiate(&mut store, &component, &linker).map(Inst::Files)
            }
            6 => {
                Corrector::add_to_linker::<State, wasmtime::component::HasSelf<State>>(&mut linker, |s| s)?;
                Corrector::instantiate(&mut store, &component, &linker).map(Inst::Corrector)
            }
            7 => {
                FilesArchive::add_to_linker::<State, wasmtime::component::HasSelf<State>>(&mut linker, |s| s)?;
                FilesArchive::instantiate(&mut store, &component, &linker).map(Inst::Archive)
            }
            8 => {
                Spatial::add_to_linker::<State, wasmtime::component::HasSelf<State>>(&mut linker, |s| s)?;
                Spatial::instantiate(&mut store, &component, &linker).map(Inst::Spatial)
            }
            w => Err(wasmtime::Error::msg(format!("unknown world {w}"))),
        };
        engine::leave();
        Ok(Plugin {
            store,
            inst: inst?,
            objs: Vec::new(),
            dead: None,
            deadline,
            slow_ms: or(cfg.slow_ms, 8) as u128,
            compiled,
        })
    }

    /// Which world it was loaded as: a call for the other world is the host's mistake
    /// (SWR_BAD_ARG), not the plugin's, so it must not reach `call` and count as a trap.
    pub fn is_shell(&self) -> bool {
        matches!(self.inst, Inst::Shell(_))
    }
    pub fn world(&self) -> u32 {
        match self.inst {
            Inst::Shell(_) => WORLD_SHELL,
            Inst::Settings(_) => WORLD_SETTINGS_UI,
            Inst::App(_) => WORLD_STANDALONE,
            Inst::Ime(_) => WORLD_IME,
            Inst::Files(_) => WORLD_FILES_PLUGIN,
            Inst::Corrector(_) => WORLD_CORRECTOR,
            Inst::Archive(_) => WORLD_FILES_ARCHIVE,
            Inst::Spatial(_) => WORLD_SPATIAL,
        }
    }

    pub fn alive(&self) -> bool {
        self.dead.is_none()
    }

    pub fn last_error(&self) -> &str {
        self.dead.as_deref().unwrap_or("")
    }

    /// Every call into the plugin: deadline set, clock running, time measured; a trap kills it.
    pub fn call<R>(
        &mut self,
        what: &str,
        f: impl FnOnce(&mut Store<State>, &Inst) -> wasmtime::Result<R>,
    ) -> Result<R, u32> {
        self.call_within(what, 0, f)
    }

    /// `call` with a tighter deadline for this one call (`ms` 0: the plugin's own). The palette's
    /// calls use it: the deadline is a hard stop, the caller times the call for its own ceiling.
    pub fn call_within<R>(
        &mut self,
        what: &str,
        ms: u32,
        f: impl FnOnce(&mut Store<State>, &Inst) -> wasmtime::Result<R>,
    ) -> Result<R, u32> {
        self.call_for(what, if ms > 0 { engine::ticks(ms).min(self.deadline) } else { self.deadline }, f)
    }

    /// `call` with a deadline of its own, in ticks, also a longer one: what a host does off its main thread, once.
    pub fn call_for<R>(
        &mut self,
        what: &str,
        deadline: u64,
        f: impl FnOnce(&mut Store<State>, &Inst) -> wasmtime::Result<R>,
    ) -> Result<R, u32> {
        if self.dead.is_some() {
            return Err(ffi::SWR_DEAD);
        }
        self.store.set_epoch_deadline(deadline);
        let t = Instant::now();
        engine::enter();
        let r = f(&mut self.store, &self.inst);
        engine::leave();
        let ms = t.elapsed().as_millis();
        match r {
            Ok(v) => {
                if ms > self.slow_ms {
                    self.store.data().host_log(2, &format!("{what} took {ms} ms"));
                }
                Ok(v)
            }
            Err(e) => {
                let msg = format!("{what}: {e:?}");
                self.store.data().host_log(3, &format!("trapped, now disabled: {msg}"));
                self.dead = Some(msg);
                Err(ffi::SWR_TRAP)
            }
        }
    }

    pub fn add_obj(&mut self, kind: Kind, r: ResourceAny) -> u32 {
        if let Some(i) = self.objs.iter().position(|o| o.is_none()) {
            self.objs[i] = Some((kind, r));
            return i as u32 + 1;
        }
        self.objs.push(Some((kind, r)));
        self.objs.len() as u32
    }

    pub fn obj(&self, o: u32) -> Option<(Kind, ResourceAny)> {
        self.objs.get((o as usize).checked_sub(1)?).copied().flatten()
    }

    pub fn take_obj(&mut self, o: u32) -> Option<(Kind, ResourceAny)> {
        self.objs.get_mut((o as usize).checked_sub(1)?)?.take()
    }

    /// Drops every object still alive (before the plugin is freed).
    pub fn drop_all(&mut self) {
        let objs: Vec<_> = self.objs.drain(..).flatten().collect();
        for (_, r) in objs {
            if self.dead.is_some() {
                break;
            }
            let _ = self.call("drop", |store, _| r.resource_drop(store));
        }
    }
}
