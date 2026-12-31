//! libstillwater_wasm: the third-party plugin runtime behind the C API in
//! include/stillwater/swr.h (read that first; docs/plugins.md has the design).
//!
//! Files: ffi.rs (the header's types), bindings.rs (generated from sdk/wit), state.rs (the
//! plugin's imports -> the host's callbacks), engine.rs (engine, deadlines, cache), plugin.rs
//! (one instance and its objects), this file (the exported C functions).
//!
//! Every exported function catches panics: nothing unwinds into C.

#![allow(clippy::missing_safety_doc)]

pub mod bindings;
pub mod engine;
pub mod ffi;
pub mod kv_crypto;
pub mod plugin;
pub mod state;

use std::ffi::c_void;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::PathBuf;

use ffi::*;
use plugin::{Inst, Kind, Plugin};
use wasmtime::component::Resource;

use bindings::{bar_model, input_types, types, wm};

fn guard<R>(fallback: R, f: impl FnOnce() -> R) -> R {
    catch_unwind(AssertUnwindSafe(f)).unwrap_or(fallback)
}

#[allow(non_camel_case_types)]
pub struct swr_plugin(Plugin);

unsafe fn plugin<'a>(p: *mut swr_plugin) -> Option<&'a mut Plugin> {
    p.as_mut().map(|p| &mut p.0)
}

/// SWR_OK / SWR_ERR from a plugin's own result, writing the error (or nothing) to `err`.
unsafe fn status_of(r: Result<Result<(), String>, u32>, err: *mut swr_buf) -> u32 {
    match r {
        Ok(Ok(())) => SWR_OK,
        Ok(Err(e)) => {
            put_buf(err, e.as_bytes());
            SWR_ERR
        }
        Err(s) => s,
    }
}

fn unit(r: Result<(), u32>) -> u32 {
    r.err().unwrap_or(SWR_OK)
}

/// Every world exports `plugin`; their generated types differ, the calls don't.
macro_rules! with_plugin_iface {
    ($inst:expr, |$g:ident| $body:expr) => {
        match $inst {
            Inst::Shell(s) => {
                let $g = s.stillwater_plugin_plugin();
                $body
            }
            Inst::Settings(s) => {
                let $g = s.stillwater_plugin_plugin();
                $body
            }
            Inst::App(s) => {
                let $g = s.stillwater_plugin_plugin();
                $body
            }
            Inst::Ime(s) => {
                let $g = s.stillwater_plugin_plugin();
                $body
            }
            Inst::Files(s) => {
                let $g = s.stillwater_plugin_plugin();
                $body
            }
            Inst::Corrector(s) => {
                let $g = s.stillwater_plugin_plugin();
                $body
            }
            Inst::Archive(s) => {
                let $g = s.stillwater_plugin_plugin();
                $body
            }
            Inst::Spatial(s) => {
                let $g = s.stillwater_plugin_plugin();
                $body
            }
        }
    };
}

macro_rules! with_settings_page {
    ($inst:expr, |$g:ident| $body:expr) => {
        match $inst {
            Inst::Settings(s) => {
                let $g = s.stillwater_plugin_settings_page();
                $body
            }
            Inst::Files(s) => {
                let $g = s.stillwater_plugin_settings_page();
                $body
            }
            _ => Err(wasmtime::Error::msg("not a settings-page plugin")),
        }
    };
}

fn shell(inst: &Inst) -> wasmtime::Result<&bindings::shell::Shell> {
    match inst {
        Inst::Shell(s) => Ok(s),
        _ => Err(wasmtime::Error::msg("not a shell plugin")),
    }
}

fn app(inst: &Inst) -> wasmtime::Result<&bindings::standalone::Standalone> {
    match inst {
        Inst::App(s) => Ok(s),
        _ => Err(wasmtime::Error::msg("not an app")),
    }
}

fn settings(inst: &Inst) -> wasmtime::Result<&bindings::settings_ui::SettingsUi> {
    match inst {
        Inst::Settings(s) => Ok(s),
        _ => Err(wasmtime::Error::msg("not a settings plugin")),
    }
}

fn ime_inst(inst: &Inst) -> wasmtime::Result<&bindings::ime::Ime> {
    match inst {
        Inst::Ime(s) => Ok(s),
        _ => Err(wasmtime::Error::msg("not an ime plugin")),
    }
}

fn files_inst(inst: &Inst) -> wasmtime::Result<&bindings::files_plugin::FilesPlugin> {
    match inst {
        Inst::Files(s) => Ok(s),
        _ => Err(wasmtime::Error::msg("not a files plugin")),
    }
}

fn archive_inst(inst: &Inst) -> wasmtime::Result<&bindings::files_archive::FilesArchive> {
    match inst {
        Inst::Archive(s) => Ok(s),
        _ => Err(wasmtime::Error::msg("not an archive plugin")),
    }
}

// ---- swr_out ---------------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn swr_out_str(out: *mut swr_out, s: swr_str) {
    guard((), || {
        if let Some(swr_out::Str(slot)) = out.as_mut() {
            *slot = Some(string(s));
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_value(out: *mut swr_out, v: *const swr_value) {
    guard((), || {
        if let (Some(swr_out::Value(slot)), Some(v)) = (out.as_mut(), v.as_ref()) {
            *slot = state::from_value(v);
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_window(out: *mut swr_out, w: *const swr_window) {
    guard((), || {
        if let (Some(swr_out::Windows(list)), Some(w)) = (out.as_mut(), w.as_ref()) {
            list.push(state::from_window(w));
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_bytes(out: *mut swr_out, b: swr_bytes) {
    guard((), || {
        if let Some(swr_out::Bytes(v)) = out.as_mut() {
            *v = Some(if b.ptr.is_null() { Vec::new() } else { std::slice::from_raw_parts(b.ptr, b.len).to_vec() });
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_entry(out: *mut swr_out, e: *const ffi::swr_file_entry) {
    guard((), || {
        if let (Some(swr_out::Entries(list)), Some(e)) = (out.as_mut(), e.as_ref()) {
            list.push(bindings::files::Entry {
                name: ffi::string(e.name),
                is_dir: e.is_dir != 0,
                size: e.size,
                modified: e.modified,
            });
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_response(out: *mut swr_out, r: *const ffi::swr_http_response) {
    guard((), || {
        if let (Some(swr_out::Response(slot)), Some(r)) = (out.as_mut(), r.as_ref()) {
            let pairs = slice(r.headers, r.n_headers.saturating_mul(2));
            *slot = Some(bindings::http::HttpResponse {
                status: r.status.min(u16::MAX as u32) as u16,
                url: ffi::string(r.url),
                headers: pairs.chunks_exact(2).map(|p| (ffi::string(p[0]), ffi::string(p[1]))).collect(),
                body: if r.body.ptr.is_null() { Vec::new() } else { std::slice::from_raw_parts(r.body.ptr, r.body.len).to_vec() },
            });
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_resolve(out: *mut swr_out, r: *const ffi::swr_resolve_result) {
    guard((), || {
        if let (Some(swr_out::Resolve(slot)), Some(r)) = (out.as_mut(), r.as_ref()) {
            let pairs = slice(r.headers, r.n_headers.saturating_mul(2));
            let cookies = if r.cookies.ptr.is_null() || r.cookies.len == 0 { None } else { Some(ffi::string(r.cookies)) };
            let thumbnails = if r.thumbnails.ptr.is_null() || r.thumbnails.len == 0 {
                None
            } else {
                Some(ffi::string(r.thumbnails))
            };
            *slot = Some(bindings::web_resolver::ResolvedStream {
                url: ffi::string(r.url),
                headers: pairs.chunks_exact(2).map(|p| (ffi::string(p[0]), ffi::string(p[1]))).collect(),
                cookies,
                thumbnails,
            });
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_resolve_auth(out: *mut swr_out, r: *const ffi::swr_resolve_auth) {
    guard((), || {
        if let (Some(swr_out::ResolveAuth(slot)), Some(r)) = (out.as_mut(), r.as_ref()) {
            let pairs = slice(r.headers, r.n_headers.saturating_mul(2));
            *slot = Some(bindings::web_resolver::AuthResult {
                cookies: ffi::string(r.cookies),
                cookie_header: ffi::string(r.cookie_header),
                headers: pairs.chunks_exact(2).map(|p| (ffi::string(p[0]), ffi::string(p[1]))).collect(),
                url: ffi::string(r.url),
            });
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_resolve_media(out: *mut swr_out, r: *const ffi::swr_resolve_media) {
    guard((), || {
        if let (Some(swr_out::ResolveMedia(slot)), Some(r)) = (out.as_mut(), r.as_ref()) {
            let pairs = slice(r.headers, r.n_headers.saturating_mul(2));
            let audio_url = if r.audio_url.ptr.is_null() || r.audio_url.len == 0 {
                None
            } else {
                Some(ffi::string(r.audio_url))
            };
            let subtitles = slice(r.subtitles, r.n_subtitles)
                .iter()
                .map(|s| bindings::web_resolver::SubtitleTrack {
                    lang: ffi::string(s.lang),
                    name: ffi::string(s.name),
                    url: ffi::string(s.url),
                    auto: s.is_auto != 0,
                })
                .collect();
            let storyboards = slice(r.storyboards, r.n_storyboards)
                .iter()
                .map(|s| bindings::web_resolver::StoryboardSpec {
                    url: ffi::string(s.url),
                    width: s.width,
                    height: s.height,
                    cols: s.cols,
                    rows: s.rows,
                    frames: s.frames,
                    interval_seconds: s.interval_seconds,
                })
                .collect();
            *slot = Some(bindings::web_resolver::ExtractedMedia {
                url: ffi::string(r.url),
                audio_url,
                headers: pairs.chunks_exact(2).map(|p| (ffi::string(p[0]), ffi::string(p[1]))).collect(),
                expires_at: r.expires_at,
                duration_seconds: r.duration_seconds,
                codec: ffi::string(r.codec),
                bitrate_kbps: r.bitrate_kbps,
                subtitles,
                storyboards,
            });
        }
    })
}

// media (sdk/wit/media.wit): what the host's media callback writes.
unsafe fn media_tags(t: &ffi::swr_media_tags) -> bindings::media::Tags {
    bindings::media::Tags {
        path: string(t.path),
        title: string(t.title),
        artist: string(t.artist),
        album: string(t.album),
        album_artist: string(t.album_artist),
        genre: string(t.genre),
        composer: string(t.composer),
        year: t.year,
        track: t.track,
        disc: t.disc,
        duration_ms: t.duration_ms,
        codec: string(t.codec),
        bitrate: t.bitrate,
        sample_rate: t.sample_rate,
        size: t.size,
        modified: t.modified,
        has_cover: t.has_cover != 0,
    }
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_tags(out: *mut swr_out, t: *const ffi::swr_media_tags) {
    guard((), || match (out.as_mut(), t.as_ref()) {
        (Some(swr_out::Tags(list)), Some(t)) | (Some(swr_out::Scan(list, _)), Some(t)) => list.push(media_tags(t)),
        _ => {}
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_scan(out: *mut swr_out, s: *const ffi::swr_media_scan) {
    guard((), || {
        if let (Some(swr_out::Scan(_, slot)), Some(s)) = (out.as_mut(), s.as_ref()) {
            *slot = Some(bindings::media::ScanBatch {
                found: Vec::new(),
                removed: slice(s.removed, s.n_removed).iter().map(|p| string(*p)).collect(),
                seen: s.seen,
                done: s.done != 0,
            });
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_media_item(out: *mut swr_out, it: *const ffi::swr_media_item) {
    guard((), || {
        if let (Some(swr_out::Items(list)), Some(it)) = (out.as_mut(), it.as_ref()) {
            list.push(bindings::media::Item {
                source: bindings::media::Source { folder: string(it.folder), path: string(it.path) },
                title: string(it.title),
                artist: string(it.artist),
                album: string(it.album),
                duration_ms: it.duration_ms,
            });
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_media_status(out: *mut swr_out, st: *const ffi::swr_media_status) {
    use bindings::media::{PlayState, RepeatMode};
    guard((), || {
        if let (Some(swr_out::Status(slot)), Some(st)) = (out.as_mut(), st.as_ref()) {
            *slot = Some(bindings::media::PlayerStatus {
                state: match st.state {
                    1 => PlayState::Playing,
                    2 => PlayState::Paused,
                    _ => PlayState::Stopped,
                },
                current: (st.current >= 0).then_some(st.current as u32),
                position_ms: st.position_ms,
                duration_ms: st.duration_ms,
                volume: if st.volume.is_finite() { st.volume.clamp(0.0, 1.0) } else { 1.0 },
                muted: st.muted != 0,
                shuffle: st.shuffle != 0,
                repeat: match st.repeat {
                    1 => RepeatMode::All,
                    2 => RepeatMode::One,
                    _ => RepeatMode::Off,
                },
                queue_serial: st.queue_serial,
                error: string(st.error),
            });
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_workspace(out: *mut swr_out, ws: *const swr_workspace) {
    guard((), || {
        if let (Some(swr_out::Workspaces(list)), Some(ws)) = (out.as_mut(), ws.as_ref()) {
            list.push(wm::Workspace {
                id: ws.id,
                index: ws.index,
                output: ws.output,
                active: ws.active != 0,
                windows: slice(ws.windows, ws.n_windows).to_vec(),
            });
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_out_output(out: *mut swr_out, o: *const swr_output) {
    guard((), || {
        if let (Some(swr_out::Outputs(list)), Some(o)) = (out.as_mut(), o.as_ref()) {
            list.push(wm::Output {
                id: o.id,
                name: string(o.name),
                primary: o.primary != 0,
                geometry: state::from_rect(o.geometry),
                scale: o.scale,
            });
        }
    })
}

// ---- loading ---------------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn swr_set_compiled_dir(dir: swr_str) {
    guard((), || {
        let d = string(dir);
        if d.starts_with('/') {
            engine::set_compiled_dir(PathBuf::from(d));
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_has_compiled(wasm_path: swr_str) -> i32 {
    guard(0, || std::fs::read(string(wasm_path)).is_ok_and(|b| engine::has_compiled_file(&b)) as i32)
}

#[no_mangle]
pub unsafe extern "C" fn swr_precompile(wasm_path: swr_str) -> i32 {
    guard(1, || std::fs::read(string(wasm_path)).map_or(true, engine::precompile) as i32)
}

#[no_mangle]
pub unsafe extern "C" fn swr_compile_name(wasm: swr_bytes, out: *mut swr_buf) -> u32 {
    guard(SWR_ERR, || match engine::key(byte_slice(&wasm)) {
        Ok(k) => {
            put_buf(out, engine::key_name(&k).as_bytes());
            SWR_OK
        }
        Err(e) => {
            put_buf(out, format!("{e:#}").as_bytes());
            SWR_ERR
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_compile(wasm: swr_bytes, out: *mut swr_buf) -> u32 {
    guard(SWR_ERR, || match engine::compile(byte_slice(&wasm)) {
        Ok(v) => {
            put_buf(out, &v);
            SWR_OK
        }
        Err(e) => {
            put_buf(out, format!("{e:#}").as_bytes());
            SWR_ERR
        }
    })
}

unsafe fn byte_slice<'a>(b: &swr_bytes) -> &'a [u8] {
    if b.ptr.is_null() {
        &[]
    } else {
        std::slice::from_raw_parts(b.ptr, b.len)
    }
}

#[no_mangle]
pub unsafe extern "C" fn swr_plugin_compiled(p: *const swr_plugin) -> i32 {
    guard(0, || p.as_ref().map_or(0, |p| p.0.compiled as i32))
}

#[no_mangle]
pub unsafe extern "C" fn swr_plugin_load(
    cfg: *const swr_plugin_config,
    host: *const swr_host,
    ctx: *mut c_void,
    err: *mut swr_buf,
) -> *mut swr_plugin {
    let r = catch_unwind(AssertUnwindSafe(|| -> anyhow::Result<*mut swr_plugin> {
        if cfg.is_null() {
            anyhow::bail!("no config");
        }
        let size = std::ptr::addr_of!((*cfg).struct_size).read();
        if size < std::mem::offset_of!(swr_plugin_config, downloads_dir) {
            anyhow::bail!("swr_plugin_config too old (struct_size {size})");
        }
        // (A host from before the last fields has a shorter one: never read past it.)
        let mut whole = std::mem::MaybeUninit::<swr_plugin_config>::zeroed();
        std::ptr::copy_nonoverlapping(cfg.cast::<u8>(), whole.as_mut_ptr().cast::<u8>(), size.min(std::mem::size_of::<swr_plugin_config>()));
        let cfg = whole.assume_init();
        let data_dir = string(cfg.data_dir);
        if data_dir.is_empty() {
            anyhow::bail!("no data_dir");
        }
        let c = plugin::Config {
            id: string(cfg.id),
            world: cfg.world,
            wasm_path: PathBuf::from(string(cfg.wasm_path)),
            data_dir: PathBuf::from(data_dir),
            assets_dir: opt_string(cfg.assets_dir).filter(|s| !s.is_empty()).map(PathBuf::from),
            perms: cfg.permissions,
            memory_mib: cfg.memory_mib,
            storage_mib: cfg.storage_mib,
            deadline_ms: cfg.deadline_ms,
            slow_ms: cfg.slow_ms,
            downloads_dir: opt_string(cfg.downloads_dir).filter(|s| !s.is_empty()).map(PathBuf::from),
        };
        let p = Plugin::load(c, swr_host::copy_from(host), ctx)?;
        Ok(Box::into_raw(Box::new(swr_plugin(p))))
    }));
    match r {
        Ok(Ok(p)) => p,
        Ok(Err(e)) => {
            put_buf(err, format!("{e:#}").as_bytes());
            std::ptr::null_mut()
        }
        Err(_) => {
            put_buf(err, b"internal error (panic) while loading");
            std::ptr::null_mut()
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn swr_plugin_free(p: *mut swr_plugin) {
    guard((), || {
        if !p.is_null() {
            let mut b = Box::from_raw(p);
            b.0.drop_all();
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_plugin_alive(p: *const swr_plugin) -> i32 {
    guard(0, || p.as_ref().map_or(0, |p| p.0.alive() as i32))
}

#[no_mangle]
pub unsafe extern "C" fn swr_plugin_last_error(p: *const swr_plugin, out: *mut swr_buf) {
    guard((), || {
        if let Some(p) = p.as_ref() {
            put_buf(out, p.0.last_error().as_bytes());
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_buf_free(b: *mut swr_buf) {
    guard((), || {
        if let Some(b) = b.as_mut() {
            free_buf(b);
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_face_free(f: *mut swr_face) {
    guard((), || {
        if let Some(f) = f.as_mut() {
            free_buf(&mut f.icon);
            free_buf(&mut f.label);
            free_buf(&mut f.badge);
        }
    })
}

// ---- plugin ----------------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn swr_plugin_init(p: *mut swr_plugin, stash: *const swr_bytes, err: *mut swr_buf) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let stash = stash.as_ref().map(|b| bytes(*b));
        let r = p.call("init", |store, inst| {
            with_plugin_iface!(inst, |g| g.call_init(store, stash.as_deref()))
        });
        status_of(r, err)
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_plugin_stash(p: *mut swr_plugin, out: *mut swr_buf) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        match p.call("stash", |store, inst| with_plugin_iface!(inst, |g| g.call_stash(store))) {
            Ok(v) => {
                put_buf(out, &v);
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_plugin_timer(p: *mut swr_plugin, id: u32) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        unit(p.call("timer", |store, inst| with_plugin_iface!(inst, |g| g.call_timer(store, id))))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_plugin_setting_changed(p: *mut swr_plugin, key: swr_str, v: *const swr_value) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some(v) = v.as_ref().and_then(|v| state::from_value(v)) else { return SWR_BAD_ARG };
        let key = string(key);
        unit(p.call("setting-changed", |store, inst| {
            with_plugin_iface!(inst, |g| g.call_setting_changed(store, &key, &v))
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_plugin_run_command(
    p: *mut swr_plugin,
    id: swr_str,
    args: *const swr_str,
    n_args: usize,
    out: *mut swr_buf,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let id = string(id);
        let args: Vec<String> = slice(args, n_args).iter().map(|a| string(*a)).collect();
        match p.call("run-command", |store, inst| {
            with_plugin_iface!(inst, |g| g.call_run_command(store, &id, &args))
        }) {
            Ok(Ok(s)) => {
                put_buf(out, s.as_bytes());
                SWR_OK
            }
            Ok(Err(e)) => {
                put_buf(out, e.as_bytes());
                SWR_ERR
            }
            Err(s) => s,
        }
    })
}

// ---- wm-events -------------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn swr_wm_window_opened(p: *mut swr_plugin, w: *const swr_window) -> u32 {
    guard(SWR_BAD_ARG, || {
        let (Some(p), Some(w)) = (plugin(p), w.as_ref()) else { return SWR_BAD_ARG };
        if !p.is_shell() {
            return SWR_BAD_ARG;
        }
        let w = state::from_window(w);
        unit(p.call("window-opened", |store, inst| {
            shell(inst)?.stillwater_plugin_wm_events().call_window_opened(store, &w)
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_wm_window_closed(p: *mut swr_plugin, id: u64) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if !p.is_shell() {
            return SWR_BAD_ARG;
        }
        unit(p.call("window-closed", |store, inst| {
            shell(inst)?.stillwater_plugin_wm_events().call_window_closed(store, id)
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_wm_window_changed(p: *mut swr_plugin, w: *const swr_window) -> u32 {
    guard(SWR_BAD_ARG, || {
        let (Some(p), Some(w)) = (plugin(p), w.as_ref()) else { return SWR_BAD_ARG };
        if !p.is_shell() {
            return SWR_BAD_ARG;
        }
        let w = state::from_window(w);
        unit(p.call("window-changed", |store, inst| {
            shell(inst)?.stillwater_plugin_wm_events().call_window_changed(store, &w)
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_wm_focus_changed(p: *mut swr_plugin, has_window: i32, id: u64) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if !p.is_shell() {
            return SWR_BAD_ARG;
        }
        let id = (has_window != 0).then_some(id);
        unit(p.call("focus-changed", |store, inst| {
            shell(inst)?.stillwater_plugin_wm_events().call_focus_changed(store, id)
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_wm_workspace_changed(p: *mut swr_plugin, active: u64) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if !p.is_shell() {
            return SWR_BAD_ARG;
        }
        unit(p.call("workspace-changed", |store, inst| {
            shell(inst)?.stillwater_plugin_wm_events().call_workspace_changed(store, active)
        }))
    })
}

// ---- bar-widget ------------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn swr_bar_widget_face(p: *mut swr_plugin, widget_id: swr_str, out: *mut swr_face) -> u32 {
    guard(SWR_BAD_ARG, || {
        let (Some(p), Some(out)) = (plugin(p), out.as_mut()) else { return SWR_BAD_ARG };
        if !p.is_shell() {
            return SWR_BAD_ARG;
        }
        let id = string(widget_id);
        match p.call("get-face", |store, inst| shell(inst)?.stillwater_plugin_bar_widget().call_get_face(store, &id)) {
            Ok(f) => {
                out.icon = buf(f.icon.as_bytes());
                out.label = f.label.map_or_else(no_buf, |s| buf(s.as_bytes()));
                out.badge = f.badge.map_or_else(no_buf, |s| buf(s.as_bytes()));
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

// ---- palette (shell) -----------------------------------------------------------------------------

use bindings::shell::exports::stillwater::plugin::palette as pal;

/// The plugin's palette rows, each handed to `each(ud, entry)` (strings borrowed for that call).
/// `deadline_ms`: this call's hard stop (0: the plugin's own deadline).
#[no_mangle]
pub unsafe extern "C" fn swr_palette_entries(
    p: *mut swr_plugin,
    deadline_ms: u32,
    each: Option<unsafe extern "C" fn(*mut c_void, *const swr_palette_entry)>,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let (Some(p), Some(each)) = (plugin(p), each) else { return SWR_BAD_ARG };
        if !p.is_shell() {
            return SWR_BAD_ARG;
        }
        match p.call_within("palette-entries", deadline_ms, |store, inst| {
            shell(inst)?.stillwater_plugin_palette().call_entries(store)
        }) {
            Ok(rows) => {
                for e in &rows {
                    let c = swr_palette_entry {
                        id: borrow(&e.id),
                        title: borrow(&e.title),
                        detail: borrow(&e.detail),
                        icon: borrow(&e.icon),
                        parent: borrow(&e.parent),
                        query: e.query as i32,
                    };
                    each(ud, &c);
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

/// A palette row was chosen. On SWR_OK, *open is 1 when the plugin asks for one of its apps:
/// `app_id` gets its id and `args` the args, each followed by a NUL. Free both buffers.
#[no_mangle]
pub unsafe extern "C" fn swr_palette_activate(
    p: *mut swr_plugin,
    deadline_ms: u32,
    id: swr_str,
    query: swr_str,
    open: *mut i32,
    app_id: *mut swr_buf,
    args: *mut swr_buf,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if !p.is_shell() {
            return SWR_BAD_ARG;
        }
        let (id, query) = (string(id), string(query));
        match p.call_within("palette-activate", deadline_ms, |store, inst| {
            shell(inst)?.stillwater_plugin_palette().call_activate(store, &id, &query)
        }) {
            Ok(o) => {
                let asked = match o {
                    pal::Outcome::None => false,
                    pal::Outcome::OpenApp((app, list)) => {
                        put_buf(app_id, app.as_bytes());
                        let mut joined = Vec::new();
                        for a in list {
                            joined.extend_from_slice(a.as_bytes());
                            joined.push(0);
                        }
                        put_buf(args, &joined);
                        true
                    }
                };
                if !open.is_null() {
                    *open = asked as i32;
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

// ---- making objects --------------------------------------------------------------------------

fn surface(p: &mut Plugin, cookie: u64) -> wasmtime::Result<Resource<state::SurfaceRep>> {
    Ok(p.store.data_mut().table.push(state::SurfaceRep { cookie })?)
}

unsafe fn made(p: &mut Plugin, kind: Kind, r: Result<wasmtime::component::ResourceAny, u32>, out: *mut swr_obj) -> u32 {
    match r {
        Ok(res) => {
            let o = p.add_obj(kind, res);
            if !out.is_null() {
                *out = o;
            }
            SWR_OK
        }
        Err(s) => s,
    }
}

#[no_mangle]
pub unsafe extern "C" fn swr_popout_new(p: *mut swr_plugin, widget_id: swr_str, surf: swr_cookie, out: *mut swr_obj) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if !p.is_shell() {
            return SWR_BAD_ARG;
        }
        let id = string(widget_id);
        let Ok(s) = surface(p, surf) else { return SWR_BAD_ARG };
        let r = p.call("popout", |store, inst| {
            shell(inst)?.stillwater_plugin_bar_widget().popout().call_constructor(store, &id, s)
        });
        made(p, Kind::Popout, r, out)
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_card_new(
    p: *mut swr_plugin,
    widget_id: swr_str,
    instance: u32,
    surf: swr_cookie,
    out: *mut swr_obj,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if !p.is_shell() {
            return SWR_BAD_ARG;
        }
        let id = string(widget_id);
        let Ok(s) = surface(p, surf) else { return SWR_BAD_ARG };
        let r = p.call("card", |store, inst| {
            shell(inst)?.stillwater_plugin_desktop_widget().card().call_constructor(store, &id, instance, s)
        });
        made(p, Kind::Card, r, out)
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_bar_new(
    p: *mut swr_plugin,
    style_id: swr_str,
    surf: swr_cookie,
    stash: *const swr_bytes,
    out: *mut swr_obj,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if !p.is_shell() {
            return SWR_BAD_ARG;
        }
        let id = string(style_id);
        let stash = stash.as_ref().map(|b| bytes(*b));
        let Ok(s) = surface(p, surf) else { return SWR_BAD_ARG };
        let r = p.call("bar", |store, inst| {
            shell(inst)?.stillwater_plugin_bar_style().bar().call_constructor(store, &id, s, stash.as_deref())
        });
        made(p, Kind::Bar, r, out)
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_page_new(p: *mut swr_plugin, page_id: swr_str, surf: swr_cookie, out: *mut swr_obj) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_SETTINGS_UI && p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        let id = string(page_id);
        let Ok(s) = surface(p, surf) else { return SWR_BAD_ARG };
        let r = p.call("page", |store, inst| {
            with_settings_page!(inst, |sp| sp.page().call_constructor(store, &id, s))
        });
        made(p, Kind::Page, r, out)
    })
}

// ---- apps (standalone) -----------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn swr_app_activate(p: *mut swr_plugin, app_id: swr_str, args: *const swr_str, n_args: usize) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_STANDALONE {
            return SWR_BAD_ARG;
        }
        let id = string(app_id);
        let args: Vec<String> = slice(args, n_args).iter().map(|a| string(*a)).collect();
        unit(p.call("activate", |store, inst| app(inst)?.stillwater_plugin_app().call_activate(store, &id, &args)))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_window_new(p: *mut swr_plugin, window_id: swr_str, surf: swr_cookie, out: *mut swr_obj) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_STANDALONE {
            return SWR_BAD_ARG;
        }
        let id = string(window_id);
        let Ok(s) = surface(p, surf) else { return SWR_BAD_ARG };
        let r = p.call("window", |store, inst| app(inst)?.stillwater_plugin_app().window().call_constructor(store, &id, s));
        made(p, Kind::Window, r, out)
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_window_close_requested(p: *mut swr_plugin, w: swr_obj, close: *mut i32) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some((Kind::Window, r)) = p.obj(w) else { return SWR_BAD_ARG };
        match p.call("close-requested", |store, inst| {
            app(inst)?.stillwater_plugin_app().window().call_close_requested(store, r)
        }) {
            Ok(c) => {
                if !close.is_null() {
                    *close = c as i32;
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

// ---- any object ------------------------------------------------------------------------------

fn pointer_event(e: &swr_pointer_event) -> Option<input_types::PointerEvent> {
    use input_types::{MouseButton, PointerEvent as P};
    let pos = types::Point { x: e.pos.x, y: e.pos.y };
    let button = match e.button {
        1 => MouseButton::Right,
        2 => MouseButton::Middle,
        _ => MouseButton::Left,
    };
    Some(match e.kind {
        0 => P::Enter(pos),
        1 => P::Motion(pos),
        2 => P::Leave,
        3 => P::Press((pos, button)),
        4 => P::Release((pos, button)),
        5 => P::Scroll((pos, e.dx, e.dy)),
        _ => return None,
    })
}

unsafe fn key_event(e: &swr_key_event) -> input_types::KeyEvent {
    use input_types::Modifiers as M;
    let mut mods = M::empty();
    if e.mods & 1 != 0 {
        mods |= M::SHIFT;
    }
    if e.mods & 2 != 0 {
        mods |= M::CTRL;
    }
    if e.mods & 4 != 0 {
        mods |= M::ALT;
    }
    if e.mods & 8 != 0 {
        mods |= M::SUPER;
    }
    input_types::KeyEvent { sym: e.sym, mods, pressed: e.pressed != 0, text: opt_string(e.text) }
}

unsafe fn control_value(v: &swr_control_value) -> Option<input_types::ControlValue> {
    use input_types::ControlValue as C;
    Some(match v.kind {
        0 => C::Clicked,
        1 => C::Toggled(v.toggled != 0),
        2 => C::Changed(v.changed),
        3 => C::Edited(string(v.text)),
        4 => C::Submitted(string(v.text)),
        _ => return None,
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_obj_frame(p: *mut swr_plugin, o: swr_obj, now_ms: u64) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some((kind, r)) = p.obj(o) else { return SWR_BAD_ARG };
        unit(p.call("frame", |store, inst| match kind {
            Kind::Popout => shell(inst)?.stillwater_plugin_bar_widget().popout().call_frame(store, r, now_ms),
            Kind::Card => shell(inst)?.stillwater_plugin_desktop_widget().card().call_frame(store, r, now_ms),
            Kind::Bar => shell(inst)?.stillwater_plugin_bar_style().bar().call_frame(store, r, now_ms),
            Kind::Page => with_settings_page!(inst, |sp| sp.page().call_frame(store, r, now_ms)),
            Kind::Window => app(inst)?.stillwater_plugin_app().window().call_frame(store, r, now_ms),
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_obj_paint(p: *mut swr_plugin, o: swr_obj, canvas: swr_cookie) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some((kind, r)) = p.obj(o) else { return SWR_BAD_ARG };
        let Ok(c) = p.store.data_mut().table.push(state::CanvasRep { cookie: canvas }) else {
            return SWR_BAD_ARG;
        };
        let rep = c.rep();
        let res = p.call("paint", |store, inst| {
            let c2 = Resource::<state::CanvasRep>::new_borrow(rep);
            match kind {
                Kind::Popout => shell(inst)?.stillwater_plugin_bar_widget().popout().call_paint(store, r, c2),
                Kind::Card => shell(inst)?.stillwater_plugin_desktop_widget().card().call_paint(store, r, c2),
                Kind::Bar => shell(inst)?.stillwater_plugin_bar_style().bar().call_paint(store, r, c2),
                Kind::Page => with_settings_page!(inst, |sp| sp.page().call_paint(store, r, c2)),
                Kind::Window => app(inst)?.stillwater_plugin_app().window().call_paint(store, r, c2),
            }
        });
        // The canvas was lent for this call only.
        let _ = p.store.data_mut().table.delete(c);
        unit(res)
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_obj_pointer(
    p: *mut swr_plugin,
    o: swr_obj,
    e: *const swr_pointer_event,
    handled: *mut i32,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some((kind, r)) = p.obj(o) else { return SWR_BAD_ARG };
        let Some(ev) = e.as_ref().and_then(pointer_event) else { return SWR_BAD_ARG };
        let res = p.call("pointer", |store, inst| match kind {
            Kind::Popout => shell(inst)?.stillwater_plugin_bar_widget().popout().call_pointer(store, r, ev),
            Kind::Card => shell(inst)?.stillwater_plugin_desktop_widget().card().call_pointer(store, r, ev),
            Kind::Bar => shell(inst)?.stillwater_plugin_bar_style().bar().call_pointer(store, r, ev),
            Kind::Page => with_settings_page!(inst, |sp| sp.page().call_pointer(store, r, ev)),
            Kind::Window => app(inst)?.stillwater_plugin_app().window().call_pointer(store, r, ev),
        });
        match res {
            Ok(h) => {
                if !handled.is_null() {
                    *handled = h as i32;
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_obj_key(p: *mut swr_plugin, o: swr_obj, e: *const swr_key_event, handled: *mut i32) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some((kind, r)) = p.obj(o) else { return SWR_BAD_ARG };
        let Some(e) = e.as_ref() else { return SWR_BAD_ARG };
        let ev = key_event(e);
        let res = p.call("key", |store, inst| match kind {
            Kind::Popout => shell(inst)?.stillwater_plugin_bar_widget().popout().call_key(store, r, &ev),
            Kind::Card => Ok(false),
            Kind::Bar => shell(inst)?.stillwater_plugin_bar_style().bar().call_key(store, r, &ev),
            Kind::Page => with_settings_page!(inst, |sp| sp.page().call_key(store, r, &ev)),
            Kind::Window => app(inst)?.stillwater_plugin_app().window().call_key(store, r, &ev),
        });
        match res {
            Ok(h) => {
                if !handled.is_null() {
                    *handled = h as i32;
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_obj_control(p: *mut swr_plugin, o: swr_obj, id: swr_str, v: *const swr_control_value) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some((kind, r)) = p.obj(o) else { return SWR_BAD_ARG };
        let Some(v) = v.as_ref().and_then(|v| control_value(v)) else { return SWR_BAD_ARG };
        let id = string(id);
        unit(p.call("control", |store, inst| match kind {
            Kind::Popout => shell(inst)?.stillwater_plugin_bar_widget().popout().call_control(store, r, &id, &v),
            Kind::Card => shell(inst)?.stillwater_plugin_desktop_widget().card().call_control(store, r, &id, &v),
            Kind::Bar => Ok(()),
            Kind::Page => with_settings_page!(inst, |sp| sp.page().call_control(store, r, &id, &v)),
            Kind::Window => app(inst)?.stillwater_plugin_app().window().call_control(store, r, &id, &v),
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_obj_drop(p: *mut swr_plugin, o: swr_obj) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some((_, r)) = p.take_obj(o) else { return SWR_BAD_ARG };
        unit(p.call("drop", |store, _| r.resource_drop(store)))
    })
}

// ---- bar ---------------------------------------------------------------------------------------

unsafe fn bar_cell(c: &swr_bar_cell) -> bar_model::Cell {
    bar_model::Cell { window: c.window, app_id: string(c.app_id), title: string(c.title), focused: c.focused != 0 }
}

unsafe fn bar_state(s: &swr_bar_state) -> bar_model::BarState {
    use bar_model::Edge;
    bar_model::BarState {
        width: s.width,
        height: s.height,
        scale: s.scale,
        edge: match s.edge {
            1 => Edge::Bottom,
            2 => Edge::Left,
            3 => Edge::Right,
            _ => Edge::Top,
        },
        groups: slice(s.groups, s.n_groups)
            .iter()
            .map(|g| bar_model::Group {
                workspace: g.workspace,
                active: g.active != 0,
                cells: slice(g.cells, g.n_cells).iter().map(|c| bar_cell(c)).collect(),
            })
            .collect(),
        minimized: slice(s.minimized, s.n_minimized).iter().map(|c| bar_cell(c)).collect(),
        pins: slice(s.pins, s.n_pins).iter().map(|p| string(*p)).collect(),
        status: slice(s.status, s.n_status)
            .iter()
            .map(|i| bar_model::StatusItem {
                key: string(i.key),
                icon: string(i.icon),
                label: opt_string(i.label),
                active: i.active != 0,
            })
            .collect(),
        media: s.media.as_ref().map(|m| bar_model::Media {
            playing: m.playing != 0,
            title: string(m.title),
            artist: string(m.artist),
        }),
        clock: string(s.clock),
        overview: s.overview != 0,
        fullscreen: s.fullscreen != 0,
        open_popout: opt_string(s.open_popout),
    }
}

fn bar_obj(p: &Plugin, o: swr_obj) -> Option<wasmtime::component::ResourceAny> {
    match p.obj(o)? {
        (Kind::Bar, r) => Some(r),
        _ => None,
    }
}

#[no_mangle]
pub unsafe extern "C" fn swr_bar_update(p: *mut swr_plugin, bar: swr_obj, s: *const swr_bar_state) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let (Some(r), Some(s)) = (bar_obj(p, bar), s.as_ref()) else { return SWR_BAD_ARG };
        let st = bar_state(s);
        unit(p.call("update", |store, inst| shell(inst)?.stillwater_plugin_bar_style().bar().call_update(store, r, &st)))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_bar_hovered(p: *mut swr_plugin, bar: swr_obj, out: *mut swr_buf) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some(r) = bar_obj(p, bar) else { return SWR_BAD_ARG };
        match p.call("hovered", |store, inst| shell(inst)?.stillwater_plugin_bar_style().bar().call_hovered(store, r)) {
            Ok(h) => {
                if !out.is_null() {
                    *out = h.map_or_else(no_buf, |s| buf(s.as_bytes()));
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_bar_target_rect(
    p: *mut swr_plugin,
    bar: swr_obj,
    target: swr_str,
    out: *mut swr_rect,
    found: *mut i32,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some(r) = bar_obj(p, bar) else { return SWR_BAD_ARG };
        let t = string(target);
        match p.call("target-rect", |store, inst| {
            shell(inst)?.stillwater_plugin_bar_style().bar().call_target_rect(store, r, &t)
        }) {
            Ok(rect) => {
                if !found.is_null() {
                    *found = rect.is_some() as i32;
                }
                if let (Some(rc), false) = (rect, out.is_null()) {
                    *out = state::rect(rc);
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_bar_stash(p: *mut swr_plugin, bar: swr_obj, out: *mut swr_buf) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some(r) = bar_obj(p, bar) else { return SWR_BAD_ARG };
        match p.call("bar-stash", |store, inst| shell(inst)?.stillwater_plugin_bar_style().bar().call_stash(store, r)) {
            Ok(v) => {
                put_buf(out, &v);
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

// ---- page ----------------------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn swr_page_height(p: *mut swr_plugin, page: swr_obj, width: f32, out: *mut f32) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        let Some((Kind::Page, r)) = p.obj(page) else { return SWR_BAD_ARG };
        match p.call("height", |store, inst| {
            with_settings_page!(inst, |sp| sp.page().call_height(store, r, width))
        }) {
            Ok(h) => {
                if !out.is_null() {
                    *out = h;
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

// ---- ime ----------------------------------------------------------------------------------------

unsafe fn emit_ime_outcome(o: &bindings::ime_engine::Outcome, cb: swr_ime_outcome_fn, ud: *mut c_void) {
    let Some(cb) = cb else { return };
    let cands: Vec<swr_ime_candidate> = o
        .candidates
        .iter()
        .map(|c| swr_ime_candidate {
            text: borrow(&c.text),
            annotation: borrow_opt(c.annotation.as_deref()),
        })
        .collect();
    let (pre_has, pre_text, pre_b, pre_e) = match &o.preedit {
        Some(p) => (1, borrow(&p.text), p.cursor_begin, p.cursor_end),
        None => (0, swr_str { ptr: std::ptr::null(), len: 0 }, 0, 0),
    };
    let out = swr_ime_outcome {
        handled: o.handled as i32,
        has_commit: o.commit.is_some() as i32,
        commit: borrow_opt(o.commit.as_deref()),
        delete_before: o.delete_before,
        delete_after: o.delete_after,
        has_preedit: pre_has,
        preedit_text: pre_text,
        preedit_cursor_begin: pre_b,
        preedit_cursor_end: pre_e,
        selected: o.selected,
        candidates: if cands.is_empty() { std::ptr::null() } else { cands.as_ptr() },
        n_candidates: cands.len(),
    };
    cb(ud, &out);
}

#[no_mangle]
pub unsafe extern "C" fn swr_ime_focus(p: *mut swr_plugin, active: i32, hint: u32, purpose: u32) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_IME {
            return SWR_BAD_ARG;
        }
        unit(p.call("ime-focus", |store, inst| {
            ime_inst(inst)?.stillwater_plugin_ime_engine().call_focus(store, active != 0, hint, purpose)
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_ime_reset(p: *mut swr_plugin) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_IME {
            return SWR_BAD_ARG;
        }
        unit(p.call("ime-reset", |store, inst| {
            ime_inst(inst)?.stillwater_plugin_ime_engine().call_reset(store)
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_ime_key(
    p: *mut swr_plugin,
    e: *const swr_key_event,
    cb: swr_ime_outcome_fn,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let (Some(p), Some(e)) = (plugin(p), e.as_ref()) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_IME {
            return SWR_BAD_ARG;
        }
        let ev = key_event(e);
        match p.call("ime-key", |store, inst| {
            ime_inst(inst)?.stillwater_plugin_ime_engine().call_key(store, &ev)
        }) {
            Ok(o) => {
                emit_ime_outcome(&o, cb, ud);
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_ime_surrounding(
    p: *mut swr_plugin,
    text: swr_str,
    cursor: u32,
    has_outcome: *mut i32,
    cb: swr_ime_outcome_fn,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_IME {
            return SWR_BAD_ARG;
        }
        let s = string(text);
        match p.call("ime-surrounding", |store, inst| {
            ime_inst(inst)?.stillwater_plugin_ime_engine().call_surrounding(store, &s, cursor)
        }) {
            Ok(Some(o)) => {
                if !has_outcome.is_null() {
                    *has_outcome = 1;
                }
                emit_ime_outcome(&o, cb, ud);
                SWR_OK
            }
            Ok(None) => {
                if !has_outcome.is_null() {
                    *has_outcome = 0;
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_ime_pick(
    p: *mut swr_plugin,
    index: u32,
    cb: swr_ime_outcome_fn,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_IME {
            return SWR_BAD_ARG;
        }
        match p.call("ime-pick", |store, inst| {
            ime_inst(inst)?.stillwater_plugin_ime_engine().call_pick_candidate(store, index)
        }) {
            Ok(o) => {
                emit_ime_outcome(&o, cb, ud);
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

// ---- corrector ----------------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn swr_corrector_check(
    p: *mut swr_plugin,
    r: *const swr_check_request,
    deadline_ms: u32,
    cb: swr_check_fn,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let (Some(p), Some(r), Some(cb)) = (plugin(p), r.as_ref(), cb) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_CORRECTOR {
            return SWR_BAD_ARG;
        }
        let req = bindings::corrector_types::Request {
            before: string(r.before),
            word: string(r.word),
            after: string(r.after),
            sentence_start: r.sentence_start != 0,
        };
        match p.call_within("check", deadline_ms, |store, inst| match inst {
            Inst::Corrector(c) => c.stillwater_plugin_corrector_engine().call_check(store, &req),
            _ => Err(wasmtime::Error::msg("not a corrector")),
        }) {
            Ok(bindings::corrector_types::Verdict::Correct) => {
                cb(ud, 1, std::ptr::null(), 0);
                SWR_OK
            }
            Ok(bindings::corrector_types::Verdict::Unknown(l)) => {
                let all: Vec<swr_check_suggestion> =
                    l.iter().take(16).map(|s| swr_check_suggestion { text: borrow(&s.text), confidence: s.confidence }).collect();
                cb(ud, 0, all.as_ptr(), all.len());
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

// ---- spatial engine (spatial.wasm, world spatial) -----------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn swr_spatial_start(
    p: *mut swr_plugin,
    rate: u32,
    output: u32,
    most: u32,
    deadline_ms: u32,
    latency: *mut u32,
    err: *mut swr_buf,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let (Some(p), Some(latency)) = (plugin(p), latency.as_mut()) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_SPATIAL {
            return SWR_BAD_ARG;
        }
        let output = if output == 0 { bindings::spatial_types::Output::Speakers } else { bindings::spatial_types::Output::Headphones };
        let setup = bindings::spatial_types::Setup { rate, output, most };
        p.store.data_mut().starting = true;
        let r = p.call_for("start", engine::ticks(deadline_ms.max(1)), |store, inst| match inst {
            Inst::Spatial(s) => s.stillwater_plugin_spatial_engine().call_start(store, setup),
            _ => Err(wasmtime::Error::msg("not a spatial engine")),
        });
        p.store.data_mut().starting = false;
        match r {
            Ok(Ok(late)) => {
                *latency = late;
                SWR_OK
            }
            Ok(Err(why)) => {
                put_buf(err, why.as_bytes());
                SWR_ERR
            }
            Err(s) => {
                put_buf(err, p.last_error().as_bytes());
                s
            }
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_spatial_process(
    p: *mut swr_plugin,
    at: *const swr_spatial_place,
    left: *const f32,
    right: *const f32,
    out_left: *mut f32,
    out_right: *mut f32,
    n: u32,
    deadline_ms: u32,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let (Some(p), Some(at)) = (plugin(p), at.as_ref()) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_SPATIAL || left.is_null() || right.is_null() || out_left.is_null() || out_right.is_null() {
            return SWR_BAD_ARG;
        }
        let n = n as usize;
        let place = bindings::spatial_types::Place {
            left: at.left,
            right: at.right,
            top: at.top,
            bottom: at.bottom,
            away: at.away,
            aspect: at.aspect,
            minimized: at.minimized != 0,
        };
        let (l, r) = (std::slice::from_raw_parts(left, n), std::slice::from_raw_parts(right, n));
        match p.call_within("process", deadline_ms, |store, inst| match inst {
            Inst::Spatial(s) => s.stillwater_plugin_spatial_engine().call_process(store, place, l, r),
            _ => Err(wasmtime::Error::msg("not a spatial engine")),
        }) {
            Ok((l, r)) if l.len() == n && r.len() == n => {
                std::ptr::copy_nonoverlapping(l.as_ptr(), out_left, n);
                std::ptr::copy_nonoverlapping(r.as_ptr(), out_right, n);
                SWR_OK
            }
            Ok(_) => SWR_ERR,
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_spatial_reset(p: *mut swr_plugin) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_SPATIAL {
            return SWR_BAD_ARG;
        }
        unit(p.call("reset", |store, inst| match inst {
            Inst::Spatial(s) => s.stillwater_plugin_spatial_engine().call_reset(store),
            _ => Err(wasmtime::Error::msg("not a spatial engine")),
        }))
    })
}

// ---- files-plugin (files.wasm, world files-plugin) ----------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn swr_files_id(p: *mut swr_plugin, out: *mut swr_buf) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        match p.call("files-id", |store, inst| {
            files_inst(inst)?.stillwater_plugin_files_provider().call_id(store)
        }) {
            Ok(s) => {
                put_buf(out, s.as_bytes());
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_display_name(p: *mut swr_plugin, out: *mut swr_buf) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        match p.call("files-display-name", |store, inst| {
            files_inst(inst)?.stillwater_plugin_files_provider().call_display_name(store)
        }) {
            Ok(s) => {
                put_buf(out, s.as_bytes());
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_sidebar_section(p: *mut swr_plugin, out: *mut swr_buf) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        match p.call("files-sidebar-section", |store, inst| {
            files_inst(inst)?.stillwater_plugin_files_provider().call_sidebar_section(store)
        }) {
            Ok(s) => {
                put_buf(out, s.as_bytes());
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_sidebar_places(
    p: *mut swr_plugin,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_files_place, usize)>,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        match p.call("files-sidebar-places", |store, inst| {
            files_inst(inst)?.stillwater_plugin_files_provider().call_sidebar_places(store)
        }) {
            Ok(list) => {
                if let Some(cb) = cb {
                    let items: Vec<swr_files_place> = list
                        .iter()
                        .map(|x| swr_files_place {
                            id: borrow(&x.id),
                            section: borrow(&x.section),
                            name: borrow(&x.name),
                            icon: borrow(&x.icon),
                            path: borrow(&x.path),
                            subtitle: borrow(&x.subtitle),
                            ejectable: x.ejectable as i32,
                            removable: x.removable as i32,
                            busy: x.busy as i32,
                        })
                        .collect();
                    cb(ud, items.as_ptr(), items.len());
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_named_roots(
    p: *mut swr_plugin,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_files_named_root, usize)>,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        match p.call("files-named-roots", |store, inst| {
            files_inst(inst)?.stillwater_plugin_files_provider().call_named_roots(store)
        }) {
            Ok(list) => {
                if let Some(cb) = cb {
                    let items: Vec<swr_files_named_root> = list
                        .iter()
                        .map(|x| swr_files_named_root {
                            path: borrow(&x.path),
                            name: borrow(&x.name),
                            icon: borrow(&x.icon),
                        })
                        .collect();
                    cb(ud, items.as_ptr(), items.len());
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_can_handle(p: *mut swr_plugin, path: swr_str, out: *mut i32) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        let path_s = string(path);
        match p.call("files-can-handle", |store, inst| {
            files_inst(inst)?.stillwater_plugin_files_provider().call_can_handle(store, &path_s)
        }) {
            Ok(v) => {
                if !out.is_null() {
                    *out = v as i32;
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_crumbs(
    p: *mut swr_plugin,
    path: swr_str,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_files_crumb, usize)>,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        let path_s = string(path);
        match p.call("files-crumbs", |store, inst| {
            files_inst(inst)?.stillwater_plugin_files_provider().call_crumbs(store, &path_s)
        }) {
            Ok(list) => {
                if let Some(cb) = cb {
                    let items: Vec<swr_files_crumb> = list
                        .iter()
                        .map(|x| swr_files_crumb {
                            name: borrow(&x.name),
                            path: borrow(&x.path),
                        })
                        .collect();
                    cb(ud, items.as_ptr(), items.len());
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_load(
    p: *mut swr_plugin,
    path: swr_str,
    show_hidden: i32,
    handled: *mut i32,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_files_item, usize)>,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        let path_s = string(path);
        match p.call("files-load", |store, inst| {
            files_inst(inst)?
                .stillwater_plugin_files_provider()
                .call_load(store, &path_s, show_hidden != 0)
        }) {
            Ok(Some(list)) => {
                if !handled.is_null() {
                    *handled = 1;
                }
                if let Some(cb) = cb {
                    let items: Vec<swr_files_item> = list
                        .iter()
                        .map(|x| swr_files_item {
                            name: borrow(&x.name),
                            display_name: borrow(&x.display_name),
                            path: borrow(&x.path),
                            icon: borrow(&x.icon),
                            is_dir: x.is_dir as i32,
                            is_link: x.is_link as i32,
                            is_hidden: x.is_hidden as i32,
                            kind: borrow(&x.kind),
                            mime: borrow(&x.mime),
                            size: borrow(&x.size),
                            size_bytes: x.size_bytes,
                            modified: borrow(&x.modified),
                            mtime_sec: x.mtime_sec,
                            permissions: borrow(&x.permissions),
                            source: borrow(&x.source),
                            source_icon: borrow(&x.source_icon),
                        })
                        .collect();
                    cb(ud, items.as_ptr(), items.len());
                }
                SWR_OK
            }
            Ok(None) => {
                if !handled.is_null() {
                    *handled = 0;
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_refresh(p: *mut swr_plugin, out: *mut i32) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        match p.call("files-refresh", |store, inst| {
            files_inst(inst)?.stillwater_plugin_files_provider().call_refresh(store)
        }) {
            Ok(v) => {
                if !out.is_null() {
                    *out = v as i32;
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_panel_extras(
    p: *mut swr_plugin,
    path: swr_str,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_files_panel_extra, usize)>,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        let path_s = string(path);
        match p.call("files-panel-extras", |store, inst| {
            files_inst(inst)?.stillwater_plugin_files_provider().call_panel_extras(store, &path_s)
        }) {
            Ok(list) => {
                if let Some(cb) = cb {
                    let items: Vec<swr_files_panel_extra> = list
                        .iter()
                        .map(|x| swr_files_panel_extra {
                            section: borrow(&x.section),
                            action_id: borrow(&x.action_id),
                            label: borrow(&x.label),
                            icon: borrow(&x.icon),
                        })
                        .collect();
                    cb(ud, items.as_ptr(), items.len());
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_context_menu_items(
    p: *mut swr_plugin,
    paths: *const swr_str,
    n_paths: usize,
    current_dir: swr_str,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_files_menu_item, usize)>,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        let path_vec: Vec<String> = slice(paths, n_paths).iter().map(|s| string(*s)).collect();
        let dir_s = string(current_dir);
        match p.call("files-context-menu", |store, inst| {
            files_inst(inst)?
                .stillwater_plugin_files_provider()
                .call_context_menu_items(store, &path_vec, &dir_s)
        }) {
            Ok(list) => {
                if let Some(cb) = cb {
                    let items: Vec<swr_files_menu_item> = list
                        .iter()
                        .map(|x| swr_files_menu_item {
                            id: borrow(&x.id),
                            label: borrow(&x.label),
                            icon: borrow(&x.icon),
                            shortcut: borrow(&x.shortcut),
                            destructive: x.destructive as i32,
                            separator: x.separator as i32,
                            checked: x.checked as i32,
                        })
                        .collect();
                    cb(ud, items.as_ptr(), items.len());
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_execute_action(
    p: *mut swr_plugin,
    action_id: swr_str,
    paths: *const swr_str,
    n_paths: usize,
    current_dir: swr_str,
    handled: *mut i32,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        let act_s = string(action_id);
        let path_vec: Vec<String> = slice(paths, n_paths).iter().map(|s| string(*s)).collect();
        let dir_s = string(current_dir);
        match p.call("files-execute-action", |store, inst| {
            files_inst(inst)?
                .stillwater_plugin_files_provider()
                .call_execute_action(store, &act_s, &path_vec, &dir_s)
        }) {
            Ok(v) => {
                if !handled.is_null() {
                    *handled = v as i32;
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_tick(p: *mut swr_plugin) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        unit(p.call("files-tick", |store, inst| {
            files_inst(inst)?.stillwater_plugin_files_provider().call_tick(store)
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_on_service_start(p: *mut swr_plugin) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        unit(p.call("files-on-service-start", |store, inst| {
            files_inst(inst)?
                .stillwater_plugin_files_provider()
                .call_on_service_start(store)
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_files_settings_pages(
    p: *mut swr_plugin,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_files_settings_page, usize)>,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_PLUGIN {
            return SWR_BAD_ARG;
        }
        match p.call("files-settings-pages", |store, inst| {
            files_inst(inst)?.stillwater_plugin_files_provider().call_settings_pages(store)
        }) {
            Ok(list) => {
                if let Some(cb) = cb {
                    let items: Vec<swr_files_settings_page> = list
                        .iter()
                        .map(|x| swr_files_settings_page {
                            id: borrow(&x.id),
                            title: borrow(&x.title),
                            icon: borrow(&x.icon),
                        })
                        .collect();
                    cb(ud, items.as_ptr(), items.len());
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

// ---- files-archive (archive.wasm, world files-archive) -----------------------------------------

#[no_mangle]
pub unsafe extern "C" fn swr_archive_extensions(
    p: *mut swr_plugin,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_str, usize)>,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_ARCHIVE {
            return SWR_BAD_ARG;
        }
        match p.call("archive-extensions", |store, inst| {
            archive_inst(inst)?.stillwater_plugin_archive_provider().call_extensions(store)
        }) {
            Ok(list) => {
                if let Some(cb) = cb {
                    let exts: Vec<swr_str> = list.iter().map(|s| borrow(s)).collect();
                    cb(ud, exts.as_ptr(), exts.len());
                }
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_archive_open(
    p: *mut swr_plugin,
    handle: u32,
    archive_name: swr_str,
    password: swr_str,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_archive_meta)>,
    ud: *mut c_void,
    err: *mut swr_buf,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_ARCHIVE {
            return SWR_BAD_ARG;
        }
        let name = string(archive_name);
        let pw = opt_string(password);
        match p.call("archive-open", |store, inst| {
            archive_inst(inst)?
                .stillwater_plugin_archive_provider()
                .call_open_archive(store, handle, &name, pw.as_deref())
        }) {
            Ok(Ok(m)) => {
                if let Some(cb) = cb {
                    let meta = swr_archive_meta {
                        format: borrow(&m.format),
                        method: borrow(&m.method),
                        one_folder: borrow(&m.one_folder),
                        file_count: m.file_count,
                        folder_count: m.folder_count,
                        unpacked_bytes: m.unpacked_bytes,
                        encrypted: m.encrypted as i32,
                        has_unsafe_paths: m.has_unsafe_paths as i32,
                    };
                    cb(ud, &meta);
                }
                SWR_OK
            }
            Ok(Err(e)) => {
                put_buf(err, e.as_bytes());
                SWR_ERR
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_archive_close(p: *mut swr_plugin, handle: u32) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_ARCHIVE {
            return SWR_BAD_ARG;
        }
        unit(p.call("archive-close", |store, inst| {
            archive_inst(inst)?.stillwater_plugin_archive_provider().call_close_archive(store, handle)
        }))
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_archive_list_dir(
    p: *mut swr_plugin,
    handle: u32,
    inner_path: swr_str,
    show_hidden: i32,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_archive_entry, usize)>,
    ud: *mut c_void,
    err: *mut swr_buf,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_ARCHIVE {
            return SWR_BAD_ARG;
        }
        let inner = string(inner_path);
        match p.call("archive-list-dir", |store, inst| {
            archive_inst(inst)?
                .stillwater_plugin_archive_provider()
                .call_list_dir(store, handle, &inner, show_hidden != 0)
        }) {
            Ok(Ok(list)) => {
                if let Some(cb) = cb {
                    let items: Vec<swr_archive_entry> = list
                        .iter()
                        .map(|x| swr_archive_entry {
                            name: borrow(&x.name),
                            path: borrow(&x.path),
                            is_dir: x.is_dir as i32,
                            is_hidden: x.is_hidden as i32,
                            encrypted: x.encrypted as i32,
                            size_bytes: x.size_bytes,
                            packed_bytes: x.packed_bytes,
                            mtime_sec: x.mtime_sec,
                        })
                        .collect();
                    cb(ud, items.as_ptr(), items.len());
                }
                SWR_OK
            }
            Ok(Err(e)) => {
                put_buf(err, e.as_bytes());
                SWR_ERR
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_archive_peek_entry(
    p: *mut swr_plugin,
    handle: u32,
    inner_path: swr_str,
    max_bytes: u32,
    out: *mut swr_buf,
    err: *mut swr_buf,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_ARCHIVE {
            return SWR_BAD_ARG;
        }
        let inner = string(inner_path);
        match p.call("archive-peek-entry", |store, inst| {
            archive_inst(inst)?
                .stillwater_plugin_archive_provider()
                .call_peek_entry(store, handle, &inner, max_bytes)
        }) {
            Ok(Ok(bytes)) => {
                put_buf(out, &bytes);
                SWR_OK
            }
            Ok(Err(e)) => {
                put_buf(err, e.as_bytes());
                SWR_ERR
            }
            Err(s) => s,
        }
    })
}

fn deliver_archive_job(
    res: bindings::files_archive_exp::JobResult,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_archive_job_result)>,
    ud: *mut c_void,
) {
    if let Some(cb) = cb {
        let created: Vec<swr_str> = res.created.iter().map(|s| borrow(s)).collect();
        let skipped: Vec<swr_str> = res.skipped.iter().map(|s| borrow(s)).collect();
        let out = swr_archive_job_result {
            ok: res.ok as i32,
            created: created.as_ptr(),
            n_created: created.len(),
            skipped: skipped.as_ptr(),
            n_skipped: skipped.len(),
            message: borrow(&res.message),
        };
        unsafe { cb(ud, &out) };
    }
}

#[no_mangle]
pub unsafe extern "C" fn swr_archive_extract(
    p: *mut swr_plugin,
    handle: u32,
    inner_path: swr_str,
    job: u32,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_archive_job_result)>,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_ARCHIVE {
            return SWR_BAD_ARG;
        }
        let inner = string(inner_path);
        match p.call("archive-extract", |store, inst| {
            archive_inst(inst)?
                .stillwater_plugin_archive_provider()
                .call_extract(store, handle, &inner, job)
        }) {
            Ok(res) => {
                deliver_archive_job(res, cb, ud);
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_archive_verify(
    p: *mut swr_plugin,
    handle: u32,
    job: u32,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_archive_job_result)>,
    ud: *mut c_void,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_ARCHIVE {
            return SWR_BAD_ARG;
        }
        match p.call("archive-verify", |store, inst| {
            archive_inst(inst)?
                .stillwater_plugin_archive_provider()
                .call_verify(store, handle, job)
        }) {
            Ok(res) => {
                deliver_archive_job(res, cb, ud);
                SWR_OK
            }
            Err(s) => s,
        }
    })
}

#[no_mangle]
pub unsafe extern "C" fn swr_archive_inspect(
    p: *mut swr_plugin,
    handle: u32,
    cb: Option<unsafe extern "C" fn(*mut c_void, *const swr_inspector_doc)>,
    ud: *mut c_void,
    err: *mut swr_buf,
) -> u32 {
    guard(SWR_BAD_ARG, || {
        let Some(p) = plugin(p) else { return SWR_BAD_ARG };
        if p.world() != plugin::WORLD_FILES_ARCHIVE {
            return SWR_BAD_ARG;
        }
        match p.call("archive-inspect", |store, inst| {
            archive_inst(inst)?
                .stillwater_plugin_archive_provider()
                .call_inspect(store, handle)
        }) {
            Ok(Ok(doc)) => {
                if let Some(cb) = cb {
                    let stats: Vec<swr_inspector_stat> = doc
                        .stats
                        .iter()
                        .map(|s| swr_inspector_stat { label: borrow(&s.label), value: borrow(&s.value) })
                        .collect();
                    let actions: Vec<swr_inspector_action> = doc
                        .actions
                        .iter()
                        .map(|a| swr_inspector_action {
                            id: borrow(&a.id),
                            label: borrow(&a.label),
                            icon: borrow(&a.icon),
                            primary: a.primary as i32,
                        })
                        .collect();
                    let card_rows: Vec<Vec<swr_inspector_row>> = doc
                        .cards
                        .iter()
                        .map(|c| {
                            c.rows
                                .iter()
                                .map(|r| swr_inspector_row {
                                    label: borrow(&r.label),
                                    value: borrow(&r.value),
                                    tone: borrow(&r.tone),
                                })
                                .collect()
                        })
                        .collect();
                    let card_actions: Vec<Vec<swr_inspector_action>> = doc
                        .cards
                        .iter()
                        .map(|c| {
                            c.actions
                                .iter()
                                .map(|a| swr_inspector_action {
                                    id: borrow(&a.id),
                                    label: borrow(&a.label),
                                    icon: borrow(&a.icon),
                                    primary: a.primary as i32,
                                })
                                .collect()
                        })
                        .collect();
                    let cards: Vec<swr_inspector_card> = doc
                        .cards
                        .iter()
                        .enumerate()
                        .map(|(i, c)| swr_inspector_card {
                            title: borrow(&c.title),
                            icon: borrow(&c.icon),
                            tone: borrow(&c.tone),
                            body: borrow(&c.body),
                            rows: card_rows[i].as_ptr(),
                            n_rows: card_rows[i].len(),
                            actions: card_actions[i].as_ptr(),
                            n_actions: card_actions[i].len(),
                        })
                        .collect();
                    let out = swr_inspector_doc {
                        format: borrow(&doc.format),
                        subtitle: borrow(&doc.subtitle),
                        stats: stats.as_ptr(),
                        n_stats: stats.len(),
                        cards: cards.as_ptr(),
                        n_cards: cards.len(),
                        actions: actions.as_ptr(),
                        n_actions: actions.len(),
                    };
                    cb(ud, &out);
                }
                SWR_OK
            }
            Ok(Err(e)) => {
                put_buf(err, e.as_bytes());
                SWR_ERR
            }
            Err(s) => s,
        }
    })
}
