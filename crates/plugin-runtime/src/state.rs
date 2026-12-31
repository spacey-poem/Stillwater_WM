//! What one plugin instance owns (the wasmtime `Store`'s data), and its WIT imports: each one
//! checks the plugin's permissions, then forwards to the host's C callback (ffi::swr_host).
//! Storage, assets, the clocks and URL checking are done here; everything else is the host's.

use std::ffi::c_void;
use std::path::{Component, Path, PathBuf};

use wasmtime::component::{Resource, ResourceTable};
use wasmtime::{StoreLimits, StoreLimitsBuilder};

use crate::bindings::{
    app_host, bar_layout, bar_settings, bar_widget_host, clipboard, controls, corrector_types, draw, feeds, files, files_host, frame, host, http, ime_assets, input_types,
    launch, lexicon, media, montage, notify, player, settings, sockets, stacks, storage, surface, system, theme, types, video, web_resolver, window_motion, wm,
};
use crate::ffi::{self, borrow, borrow_opt, swr_out};
use types::{Extent, Point, Rect, Severity, Value};

// ---- host-side resources ---------------------------------------------------------------------

/// A surface the host made for one of the plugin's objects; `cookie` is the host's handle.
pub struct SurfaceRep {
    pub cookie: u64,
}
/// The canvas of one paint call (lent to the plugin for that call only).
pub struct CanvasRep {
    pub cookie: u64,
}
/// A path the plugin builds; handed to the host whole when drawn.
#[derive(Default)]
pub struct PathRep {
    pub cmds: Vec<ffi::swr_path_cmd>,
}
/// An offscreen raster (draw.raster); its cookie is also a canvas cookie.
pub struct RasterRep {
    pub cookie: u64,
}
/// A decoded image; the host owns the pixels.
pub struct ImageRep {
    pub cookie: u64,
    pub width: u32,
    pub height: u32,
}

// ---- the state ---------------------------------------------------------------------------------

pub struct State {
    pub table: ResourceTable,
    pub limits: StoreLimits,
    /// Inside a spatial engine's `start`: the only time it may ask for ears.
    pub starting: bool,
    pub host: ffi::swr_host,
    pub ctx: *mut c_void,
    pub perms: u32,
    pub id: String,
    pub data_dir: PathBuf,
    pub assets_dir: Option<PathBuf>,
    /// What the package lists to download and the person fetched (ime-assets' "downloads/...").
    pub downloads_dir: Option<PathBuf>,
    pub storage_quota: u64,
}

// The store lives on the host's thread; the raw ctx pointer is only ever used there.
unsafe impl Send for State {}

impl State {
    pub fn new(
        host: ffi::swr_host,
        ctx: *mut c_void,
        perms: u32,
        id: String,
        data_dir: PathBuf,
        assets_dir: Option<PathBuf>,
        memory_bytes: usize,
        storage_quota: u64,
    ) -> State {
        State {
            table: ResourceTable::new(),
            starting: false,
            limits: StoreLimitsBuilder::new()
                .memory_size(memory_bytes)
                .instances(64)
                .tables(64)
                .memories(8)
                .build(),
            host,
            ctx,
            perms,
            id,
            data_dir,
            assets_dir,
            downloads_dir: None,
            storage_quota,
        }
    }

    fn can(&self, perm: u32) -> bool {
        self.perms & perm != 0
    }

    /// A log line through the host (or stderr without a log callback).
    pub fn host_log(&self, level: u32, msg: &str) {
        match self.host.log {
            Some(f) => unsafe { f(self.ctx, level, borrow(msg)) },
            None => eprintln!("[plugin {}] {}", self.id, msg),
        }
    }

    fn canvas(&self, c: &Resource<CanvasRep>) -> u64 {
        self.table.get(c).map(|c| c.cookie).unwrap_or(0)
    }

    fn surface(&self, s: &Resource<SurfaceRep>) -> u64 {
        self.table.get(s).map(|s| s.cookie).unwrap_or(0)
    }

    /// Runs a callback that writes a string (an error, usually) into an swr_out.
    fn with_str_out(&self, f: impl FnOnce(*mut swr_out) -> i32) -> (i32, Option<String>) {
        let mut out = swr_out::Str(None);
        let rc = f(&mut out);
        match out {
            swr_out::Str(s) => (rc, s),
            _ => (rc, None),
        }
    }
}

/// Calls an optional callback: `cb!(self, name, default, args...)`.
macro_rules! cb {
    ($s:expr, $f:ident, $default:expr $(, $a:expr)* $(,)?) => {
        match $s.host.$f {
            Some(f) => unsafe { f($s.ctx $(, $a)*) },
            None => $default,
        }
    };
}

// ---- conversions -------------------------------------------------------------------------------

pub fn rect(r: Rect) -> ffi::swr_rect {
    ffi::swr_rect { x: r.x, y: r.y, w: r.w, h: r.h }
}
pub fn from_rect(r: ffi::swr_rect) -> Rect {
    Rect { x: r.x, y: r.y, w: r.w, h: r.h }
}
fn point(p: Point) -> ffi::swr_point {
    ffi::swr_point { x: p.x, y: p.y }
}
fn extent(e: ffi::swr_extent) -> Extent {
    Extent { w: e.w, h: e.h }
}
fn radii(r: draw::Radii) -> ffi::swr_radii {
    ffi::swr_radii { tl: r.tl, tr: r.tr, br: r.br, bl: r.bl }
}
fn paint(p: draw::Paint) -> ffi::swr_paint {
    ffi::swr_paint { color: p.color, stroke_width: p.stroke_width }
}
fn text_style(s: &draw::TextStyle) -> ffi::swr_text_style {
    ffi::swr_text_style {
        size: s.size,
        weight: match s.weight {
            draw::Weight::Regular => 0,
            draw::Weight::Medium => 1,
            draw::Weight::Bold => 2,
        },
        color: s.color,
        align: match s.align {
            draw::Align::Start => 0,
            draw::Align::Center => 1,
            draw::Align::End => 2,
        },
        has_max_width: s.max_width.is_some() as i32,
        max_width: s.max_width.unwrap_or(0.0),
        max_lines: s.max_lines,
    }
}

/// A value for C; `_keep` holds the text the swr_value borrows.
pub fn value(v: &Value) -> ffi::swr_value {
    let mut out = ffi::swr_value {
        kind: 0,
        boolean: 0,
        integer: 0,
        number: 0.0,
        text: borrow_opt(None),
    };
    match v {
        Value::Boolean(b) => {
            out.kind = 0;
            out.boolean = *b as i32;
        }
        Value::Integer(i) => {
            out.kind = 1;
            out.integer = *i;
        }
        Value::Number(n) => {
            out.kind = 2;
            out.number = *n;
        }
        Value::Text(t) => {
            out.kind = 3;
            out.text = borrow(t);
        }
        Value::Choice(t) => {
            out.kind = 4;
            out.text = borrow(t);
        }
    }
    out
}

pub unsafe fn from_value(v: &ffi::swr_value) -> Option<Value> {
    Some(match v.kind {
        0 => Value::Boolean(v.boolean != 0),
        1 => Value::Integer(v.integer),
        2 => Value::Number(v.number),
        3 => Value::Text(ffi::string(v.text)),
        4 => Value::Choice(ffi::string(v.text)),
        _ => return None,
    })
}

pub unsafe fn from_window(w: &ffi::swr_window) -> wm::Window {
    let s = w.state;
    let mut state = wm::WindowState::empty();
    if s & 1 != 0 {
        state |= wm::WindowState::FOCUSED;
    }
    if s & 2 != 0 {
        state |= wm::WindowState::MINIMIZED;
    }
    if s & 4 != 0 {
        state |= wm::WindowState::MAXIMIZED;
    }
    if s & 8 != 0 {
        state |= wm::WindowState::FULLSCREEN;
    }
    if s & 16 != 0 {
        state |= wm::WindowState::FLOATING;
    }
    if s & 32 != 0 {
        state |= wm::WindowState::URGENT;
    }
    wm::Window {
        id: w.id,
        app_id: ffi::string(w.app_id),
        title: ffi::string(w.title),
        workspace: w.workspace,
        output: w.output,
        state,
        geometry: from_rect(w.geometry),
    }
}

fn wm_result(rc: u32) -> Result<(), wm::ActionError> {
    match rc {
        0 => Ok(()),
        1 => Err(wm::ActionError::NoSuchWindow),
        2 => Err(wm::ActionError::NoSuchWorkspace),
        3 => Err(wm::ActionError::NotAllowed),
        _ => Err(wm::ActionError::Unsupported),
    }
}

// ---- types-only interfaces ---------------------------------------------------------------------

impl types::Host for State {}
impl input_types::Host for State {}
impl crate::bindings::bar_model::Host for State {}

// ---- host ----------------------------------------------------------------------------------------

impl host::Host for State {
    fn log(&mut self, level: Severity, message: String) {
        let l = match level {
            Severity::Debug => 0,
            Severity::Info => 1,
            Severity::Warn => 2,
            Severity::Error => 3,
        };
        self.host_log(l, &message);
    }

    fn now_ms(&mut self) -> u64 {
        crate::engine::now_ms()
    }

    fn wall_clock(&mut self) -> (i64, i32) {
        unsafe {
            let t = libc::time(std::ptr::null_mut());
            let mut tm: libc::tm = std::mem::zeroed();
            libc::localtime_r(&t, &mut tm);
            (t as i64, tm.tm_gmtoff as i32)
        }
    }

    fn random_bytes(&mut self, len: u32) -> Vec<u8> {
        let mut out = vec![0u8; len.min(1024) as usize];
        let mut at = 0;
        while at < out.len() {
            // SAFETY: the rest of `out`, its length beside it.
            let n = unsafe { libc::getrandom(out[at..].as_mut_ptr().cast(), out.len() - at, 0) };
            if n > 0 {
                at += n as usize;
            } else if std::io::Error::last_os_error().kind() != std::io::ErrorKind::Interrupted {
                // Never weak bytes: the plugin gets none and its sign-in fails.
                return Vec::new();
            }
        }
        out
    }

    fn timer_start(&mut self, ms: u32, repeat: bool) -> u32 {
        cb!(self, timer_start, 0, ms, repeat as i32)
    }

    fn timer_cancel(&mut self, id: u32) {
        cb!(self, timer_cancel, (), id)
    }

    fn open_url(&mut self, url: String) -> Result<(), String> {
        if !url_allowed(&url) {
            return Err("only http and https URLs can be opened".into());
        }
        let Some(f) = self.host.open_url else {
            return Err("not supported here".into());
        };
        let ctx = self.ctx;
        let (rc, err) = self.with_str_out(|out| unsafe { f(ctx, borrow(&url), out) });
        if rc == 0 {
            Ok(())
        } else {
            Err(err.unwrap_or_else(|| "failed".into()))
        }
    }

    fn locale(&mut self) -> String {
        let Some(f) = self.host.locale else {
            return "default".into();
        };
        let mut out = swr_out::Str(None);
        unsafe { f(self.ctx, &mut out) };
        match out {
            swr_out::Str(Some(s)) if !s.is_empty() => s,
            _ => "default".into(),
        }
    }

    fn is_rtl(&mut self) -> bool {
        cb!(self, is_rtl, 0) != 0
    }
}

pub fn url_allowed(url: &str) -> bool {
    let lower = url.to_ascii_lowercase();
    (lower.starts_with("https://") || lower.starts_with("http://"))
        && url.len() <= 8192
        && !url.chars().any(|c| c.is_control() || c == ' ')
}

// ---- storage -------------------------------------------------------------------------------------

const MAX_KEY: usize = 256;

fn write_private_file(path: &Path, data: &[u8]) -> std::io::Result<()> {
    use std::io::Write;
    use std::os::unix::fs::{OpenOptionsExt, PermissionsExt};
    let tmp = path.with_extension("tmp");
    let res = (|| -> std::io::Result<()> {
        let mut f = std::fs::OpenOptions::new()
            .write(true)
            .create(true)
            .truncate(true)
            .mode(0o600)
            .open(&tmp)?;
        // Enforce 0600 regardless of the process umask.
        f.set_permissions(std::fs::Permissions::from_mode(0o600))?;
        f.write_all(data)?;
        f.sync_all()?;
        drop(f);
        std::fs::rename(&tmp, path)
    })();
    if res.is_err() {
        let _ = std::fs::remove_file(&tmp);
    }
    res
}

impl State {
    fn storage_dir(&self) -> PathBuf {
        self.data_dir.join("storage")
    }

    /// Keys are hex-encoded into file names: no key can name a path outside the folder.
    fn key_path(&self, key: &str) -> Option<PathBuf> {
        if key.is_empty() || key.len() > MAX_KEY {
            return None;
        }
        let name: String = key.bytes().map(|b| format!("{b:02x}")).collect();
        Some(self.storage_dir().join(name))
    }

    fn kv_key(&self) -> Option<crate::kv_crypto::ZeroizingKey> {
        let f = self.host.storage_key?;
        let mut key = crate::kv_crypto::ZeroizingKey([0u8; crate::kv_crypto::KEY_LEN]);
        let ok = unsafe { f(self.ctx, key.0.as_mut_ptr()) };
        if ok == 1 {
            Some(key)
        } else {
            None
        }
    }

    fn storage_used(&self, except: Option<&Path>) -> u64 {
        let Ok(rd) = std::fs::read_dir(self.storage_dir()) else { return 0 };
        rd.flatten()
            .filter(|e| {
                let p = e.path();
                Some(p.as_path()) != except && p.extension().is_none()
            })
            .filter_map(|e| {
                let len = e.metadata().ok()?.len();
                let mut hdr = [0u8; 6];
                let is_enc = std::fs::File::open(e.path())
                    .and_then(|mut f| std::io::Read::read_exact(&mut f, &mut hdr))
                    .map(|_| &hdr == crate::kv_crypto::MAGIC)
                    .unwrap_or(false);
                Some(if is_enc {
                    len.saturating_sub(crate::kv_crypto::OVERHEAD as u64)
                } else {
                    len
                })
            })
            .sum()
    }
}

fn unhex(name: &str) -> Option<String> {
    if name.len() % 2 != 0 {
        return None;
    }
    let bytes: Option<Vec<u8>> =
        (0..name.len()).step_by(2).map(|i| u8::from_str_radix(&name[i..i + 2], 16).ok()).collect();
    String::from_utf8(bytes?).ok()
}

pub fn make_private_dir(dir: &Path) -> std::io::Result<()> {
    use std::os::unix::fs::{DirBuilderExt, PermissionsExt};
    std::fs::DirBuilder::new().recursive(true).mode(0o700).create(dir)?;
    std::fs::set_permissions(dir, std::fs::Permissions::from_mode(0o700))
}

impl storage::Host for State {
    fn get(&mut self, key: String) -> Option<Vec<u8>> {
        let k = self.kv_key()?;
        let path = self.key_path(&key)?;
        let raw = std::fs::read(&path).ok()?;
        let aad = crate::kv_crypto::entry_aad(&self.id, &key);
        if crate::kv_crypto::is_encrypted(&raw) {
            match crate::kv_crypto::open(&k.0, &aad, &raw) {
                Ok(plain) => Some(plain),
                Err(e) => {
                    self.host_log(2, &format!("storage.get failed for key ({e})"));
                    None
                }
            }
        } else {
            // Migrate legacy plaintext entries in place once storage is unlocked.
            if let Ok(sealed) = crate::kv_crypto::seal(&k.0, &aad, &raw) {
                if let Err(e) = write_private_file(&path, &sealed) {
                    self.host_log(2, &format!("storage migration write failed: {e}"));
                }
            }
            Some(raw)
        }
    }

    fn set(&mut self, key: String, data: Vec<u8>) -> Result<(), String> {
        let k = self.kv_key().ok_or("storage locked: sign in with your password, or unlock")?;
        let path = self.key_path(&key).ok_or("keys are 1 to 256 bytes")?;
        if self.storage_used(Some(&path)) + data.len() as u64 > self.storage_quota {
            return Err(format!("over the storage quota ({} bytes)", self.storage_quota));
        }
        make_private_dir(&self.storage_dir()).map_err(|e| e.to_string())?;
        let aad = crate::kv_crypto::entry_aad(&self.id, &key);
        let sealed = crate::kv_crypto::seal(&k.0, &aad, &data)?;
        // Atomic write (0600) then rename: a crash never leaves half a value.
        write_private_file(&path, &sealed).map_err(|e| e.to_string())
    }

    fn remove(&mut self, key: String) {
        if self.kv_key().is_none() {
            return;
        }
        if let Some(p) = self.key_path(&key) {
            let _ = std::fs::remove_file(p);
        }
    }

    fn keys(&mut self) -> Vec<String> {
        if self.kv_key().is_none() {
            return Vec::new();
        }
        let Ok(rd) = std::fs::read_dir(self.storage_dir()) else { return Vec::new() };
        let mut keys: Vec<String> =
            rd.flatten().filter_map(|e| unhex(e.file_name().to_str()?)).collect();
        keys.sort();
        keys
    }
}

#[cfg(test)]
mod kv_storage_tests {
    use super::*;
    use std::os::unix::fs::PermissionsExt;

    struct TestCtx {
        unlocked: std::cell::Cell<bool>,
        key: std::cell::Cell<[u8; crate::kv_crypto::KEY_LEN]>,
    }

    unsafe extern "C" fn test_storage_key(ctx: *mut c_void, out: *mut u8) -> i32 {
        let tc = &*(ctx as *const TestCtx);
        if !tc.unlocked.get() {
            return 0;
        }
        let k = tc.key.get();
        std::ptr::copy_nonoverlapping(k.as_ptr(), out, crate::kv_crypto::KEY_LEN);
        1
    }

    fn make_state(dir: &Path, id: &str, ctx: &TestCtx, quota: u64) -> State {
        let mut host: ffi::swr_host = unsafe { std::mem::zeroed() };
        host.struct_size = std::mem::size_of::<ffi::swr_host>();
        host.storage_key = Some(test_storage_key);
        State::new(
            host,
            ctx as *const TestCtx as *mut c_void,
            0,
            id.to_string(),
            dir.to_path_buf(),
            None,
            64 << 20,
            quota,
        )
    }

    fn temp_dir(name: &str) -> PathBuf {
        let p = std::env::temp_dir().join(format!("sw_kv_test_{}_{}", std::process::id(), name));
        let _ = std::fs::remove_dir_all(&p);
        std::fs::create_dir_all(&p).unwrap();
        p
    }

    #[test]
    fn kv_encrypts_enforces_mode_0600_and_fails_closed() {
        let dir = temp_dir("enc");
        let ctx = TestCtx {
            unlocked: std::cell::Cell::new(true),
            key: std::cell::Cell::new([0x5au8; 32]),
        };
        let mut s = make_state(&dir, "dev.test.kv", &ctx, 1024);

        // Set writes ciphertext with mode 0600 and never stores plaintext on disk.
        let secret = b"my-oauth-refresh-token";
        storage::Host::set(&mut s, "token".into(), secret.to_vec()).expect("set");
        let path = s.key_path("token").unwrap();
        let raw = std::fs::read(&path).unwrap();
        assert!(crate::kv_crypto::is_encrypted(&raw));
        assert!(!raw.windows(secret.len()).any(|w| w == secret));
        let mode = std::fs::metadata(&path).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o600);
        assert_eq!(storage::Host::get(&mut s, "token".into()), Some(secret.to_vec()));
        assert_eq!(storage::Host::keys(&mut s), vec!["token".to_string()]);

        // Quota counts plaintext size, not ciphertext overhead.
        storage::Host::set(&mut s, "big".into(), vec![0u8; 1024 - secret.len()]).expect("exact quota");
        assert!(storage::Host::set(&mut s, "over".into(), vec![1u8]).is_err());

        // Wrong key cannot read existing entry.
        ctx.key.set([0x99u8; 32]);
        assert_eq!(storage::Host::get(&mut s, "token".into()), None);
        ctx.key.set([0x5au8; 32]);

        // Cross-key file rename must fail AAD check.
        let other_path = s.key_path("other").unwrap();
        std::fs::copy(&path, &other_path).unwrap();
        assert_eq!(storage::Host::get(&mut s, "other".into()), None);

        // Tampered ciphertext must fail authentication.
        let mut bad = raw.clone();
        *bad.last_mut().unwrap() ^= 1;
        std::fs::write(&path, &bad).unwrap();
        assert_eq!(storage::Host::get(&mut s, "token".into()), None);

        // Legacy plaintext entry auto-migrates on read.
        let legacy = b"legacy-plain-note";
        std::fs::write(&path, legacy).unwrap();
        assert_eq!(storage::Host::get(&mut s, "token".into()), Some(legacy.to_vec()));
        let migrated = std::fs::read(&path).unwrap();
        assert!(crate::kv_crypto::is_encrypted(&migrated));
        assert!(!migrated.windows(legacy.len()).any(|w| w == legacy));
        assert_eq!(std::fs::metadata(&path).unwrap().permissions().mode() & 0o777, 0o600);

        // Locked state fails closed on get, set, remove, and keys.
        ctx.unlocked.set(false);
        assert_eq!(storage::Host::get(&mut s, "token".into()), None);
        assert!(storage::Host::set(&mut s, "new".into(), b"x".to_vec()).is_err());
        assert!(storage::Host::keys(&mut s).is_empty());
        storage::Host::remove(&mut s, "token".into());
        assert!(path.exists());

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn kv_without_host_callback_fails_closed() {
        let dir = temp_dir("nokey");
        let host: ffi::swr_host = unsafe { std::mem::zeroed() };
        let mut s = State::new(host, std::ptr::null_mut(), 0, "dev.test.nokey".into(), dir.clone(), None, 64 << 20, 1024);
        assert!(storage::Host::set(&mut s, "k".into(), b"v".to_vec()).is_err());
        assert_eq!(storage::Host::get(&mut s, "k".into()), None);
        assert!(storage::Host::keys(&mut s).is_empty());
        let _ = std::fs::remove_dir_all(&dir);
    }
}

// ---- bar-settings (settings-ui) --------------------------------------------------------------------

impl State {
    fn bar_settings_call(&self, op: u32, value: u32) -> Result<String, String> {
        let Some(f) = self.host.bar_settings else {
            return Err("not supported here".into());
        };
        let mut out = swr_out::Str(None);
        let rc = unsafe { f(self.ctx, op, value, &mut out) };
        let text = match out {
            swr_out::Str(Some(s)) => s,
            _ => String::new(),
        };
        if rc < 0 {
            return Err(if text.is_empty() { "failed".into() } else { text });
        }
        Ok(text)
    }
}

impl bar_settings::Host for State {
    fn current(&mut self) -> Option<bar_settings::BarNow> {
        let text = self.bar_settings_call(ffi::BAR_SETTINGS_GET, 0).ok()?;
        let mut words = text.split(' ');
        let style = words.next()?.to_string();
        let n: Vec<u32> = words.map(|w| w.parse().unwrap_or(0)).collect();
        if style.is_empty() || n.len() < 7 {
            return None;
        }
        Some(bar_settings::BarNow {
            style,
            thickness: n[0],
            min_thickness: n[1],
            max_thickness: n[2],
            can_float: n[3] != 0,
            floats: n[4] != 0,
            can_shrink: n[5] != 0,
            shrinks: n[6] != 0,
        })
    }
    fn set_thickness(&mut self, px: u32) -> Result<(), String> {
        self.bar_settings_call(ffi::BAR_SETTINGS_THICKNESS, px).map(|_| ())
    }
    fn set_floats(&mut self, on: bool) -> Result<(), String> {
        self.bar_settings_call(ffi::BAR_SETTINGS_FLOATS, on as u32).map(|_| ())
    }
    fn set_shrinks(&mut self, on: bool) -> Result<(), String> {
        self.bar_settings_call(ffi::BAR_SETTINGS_SHRINKS, on as u32).map(|_| ())
    }
}

// ---- settings ------------------------------------------------------------------------------------

impl settings::Host for State {
    fn get(&mut self, key: String) -> Option<Value> {
        let f = self.host.settings_get?;
        let mut out = swr_out::Value(None);
        let found = unsafe { f(self.ctx, borrow(&key), &mut out) };
        match out {
            swr_out::Value(v) if found != 0 => v,
            _ => None,
        }
    }

    fn set(&mut self, key: String, v: Value) -> Result<(), String> {
        let Some(f) = self.host.settings_set else {
            return Err("not supported here".into());
        };
        let cv = value(&v);
        let ctx = self.ctx;
        let (rc, err) = self.with_str_out(|out| unsafe { f(ctx, borrow(&key), &cv, out) });
        if rc == 0 {
            Ok(())
        } else {
            Err(err.unwrap_or_else(|| "refused".into()))
        }
    }
}

// ---- wm ----------------------------------------------------------------------------------------

impl State {
    fn list(&self, f: Option<unsafe extern "C" fn(*mut c_void, *mut swr_out)>, empty: swr_out) -> swr_out {
        let mut out = empty;
        if let Some(f) = f {
            if self.can(ffi::PERM_WM_READ) {
                unsafe { f(self.ctx, &mut out) };
            }
        }
        out
    }

    fn action(&self, action: u32, window: u64, arg: u64) -> Result<(), wm::ActionError> {
        if !self.can(ffi::PERM_WM_MANAGE) {
            return Err(wm::ActionError::NotAllowed);
        }
        wm_result(cb!(self, wm_action, 4, action, window, arg))
    }
}

impl wm::Host for State {
    fn windows(&mut self) -> Vec<wm::Window> {
        match self.list(self.host.wm_windows, swr_out::Windows(Vec::new())) {
            swr_out::Windows(v) => v,
            _ => Vec::new(),
        }
    }

    fn get_window(&mut self, id: wm::WindowId) -> Option<wm::Window> {
        self.windows().into_iter().find(|w| w.id == id)
    }

    fn focused(&mut self) -> Option<wm::WindowId> {
        if !self.can(ffi::PERM_WM_READ) {
            return None;
        }
        let mut id = 0u64;
        (cb!(self, wm_focused, 0, &mut id) != 0).then_some(id)
    }

    fn workspaces(&mut self) -> Vec<wm::Workspace> {
        match self.list(self.host.wm_workspaces, swr_out::Workspaces(Vec::new())) {
            swr_out::Workspaces(v) => v,
            _ => Vec::new(),
        }
    }

    fn outputs(&mut self) -> Vec<wm::Output> {
        match self.list(self.host.wm_outputs, swr_out::Outputs(Vec::new())) {
            swr_out::Outputs(v) => v,
            _ => Vec::new(),
        }
    }

    fn activate(&mut self, id: wm::WindowId) -> Result<(), wm::ActionError> {
        self.action(0, id, 0)
    }
    fn close(&mut self, id: wm::WindowId) -> Result<(), wm::ActionError> {
        self.action(1, id, 0)
    }
    fn set_minimized(&mut self, id: wm::WindowId, on: bool) -> Result<(), wm::ActionError> {
        self.action(2, id, on as u64)
    }
    fn set_maximized(&mut self, id: wm::WindowId, on: bool) -> Result<(), wm::ActionError> {
        self.action(3, id, on as u64)
    }
    fn set_fullscreen(&mut self, id: wm::WindowId, on: bool) -> Result<(), wm::ActionError> {
        self.action(4, id, on as u64)
    }
    fn set_floating(&mut self, id: wm::WindowId, on: bool) -> Result<(), wm::ActionError> {
        self.action(5, id, on as u64)
    }
    fn move_to_workspace(&mut self, id: wm::WindowId, ws: wm::WorkspaceId) -> Result<(), wm::ActionError> {
        self.action(6, id, ws)
    }

    fn set_geometry(&mut self, id: wm::WindowId, r: Rect) -> Result<(), wm::ActionError> {
        if !self.can(ffi::PERM_WM_MANAGE) {
            return Err(wm::ActionError::NotAllowed);
        }
        wm_result(cb!(self, wm_set_geometry, 4, id, rect(r)))
    }

    fn activate_workspace(&mut self, ws: wm::WorkspaceId) -> Result<(), wm::ActionError> {
        if !self.can(ffi::PERM_WM_MANAGE) {
            return Err(wm::ActionError::NotAllowed);
        }
        wm_result(cb!(self, wm_activate_workspace, 4, ws))
    }

    fn set_overview(&mut self, on: bool) -> Result<(), wm::ActionError> {
        if !self.can(ffi::PERM_WM_MANAGE) {
            return Err(wm::ActionError::NotAllowed);
        }
        wm_result(cb!(self, wm_set_overview, 4, on as i32))
    }

    fn add_rule(&mut self, m: wm::RuleMatch, e: wm::RuleEffect) -> Result<u32, wm::ActionError> {
        if !self.can(ffi::PERM_WM_RULES) {
            return Err(wm::ActionError::NotAllowed);
        }
        let cm = ffi::swr_rule_match {
            app_id: borrow_opt(m.app_id.as_deref()),
            title: borrow_opt(m.title.as_deref()),
        };
        let mut has = 0;
        if e.workspace_index.is_some() {
            has |= 1;
        }
        if e.output_name.is_some() {
            has |= 2;
        }
        if e.floating.is_some() {
            has |= 4;
        }
        if e.size.is_some() {
            has |= 8;
        }
        if e.maximized.is_some() {
            has |= 16;
        }
        let size = e.size.unwrap_or(Extent { w: 0.0, h: 0.0 });
        let ce = ffi::swr_rule_effect {
            has,
            workspace_index: e.workspace_index.unwrap_or(0),
            output_name: borrow_opt(e.output_name.as_deref()),
            floating: e.floating.unwrap_or(false) as i32,
            size: ffi::swr_extent { w: size.w, h: size.h },
            maximized: e.maximized.unwrap_or(false) as i32,
        };
        let mut id = 0u32;
        wm_result(cb!(self, wm_add_rule, 4, &cm, &ce, &mut id)).map(|_| id)
    }

    fn remove_rule(&mut self, id: u32) {
        if self.can(ffi::PERM_WM_RULES) {
            cb!(self, wm_remove_rule, (), id)
        }
    }
}

// ---- notify, launch -------------------------------------------------------------------------------

impl notify::Host for State {
    fn send(&mut self, title: String, body: String, icon: Option<String>) -> u32 {
        if !self.can(ffi::PERM_NOTIFY) {
            return 0;
        }
        cb!(self, notify_send, 0, borrow(&title), borrow(&body), borrow_opt(icon.as_deref()))
    }

    fn withdraw(&mut self, id: u32) {
        if self.can(ffi::PERM_NOTIFY) {
            cb!(self, notify_withdraw, (), id)
        }
    }

    fn osd(&mut self, icon: String, text: String, level: Option<f32>) {
        if self.can(ffi::PERM_NOTIFY) {
            cb!(self, notify_osd, (), borrow(&icon), borrow(&text), level.is_some() as i32, level.unwrap_or(0.0))
        }
    }
}

impl launch::Host for State {
    fn app(&mut self, desktop_id: String) -> Result<(), String> {
        if !self.can(ffi::PERM_LAUNCH) {
            return Err("not allowed (the manifest lacks the launch permission)".into());
        }
        // A desktop id is a file name: letters, digits, '.', '-', '_'.
        if desktop_id.is_empty()
            || desktop_id.len() > 255
            || !desktop_id.chars().all(|c| c.is_ascii_alphanumeric() || ".-_".contains(c))
        {
            return Err("not a desktop id".into());
        }
        let Some(f) = self.host.launch_app else {
            return Err("not supported here".into());
        };
        let ctx = self.ctx;
        let (rc, err) = self.with_str_out(|out| unsafe { f(ctx, borrow(&desktop_id), out) });
        if rc == 0 {
            Ok(())
        } else {
            Err(err.unwrap_or_else(|| "failed".into()))
        }
    }
}

// ---- frame (sdk/wit/frame.wit) -------------------------------------------------------------------
// The host draws the frame and knows its areas; this only marshals.

impl State {
    fn frame_call(&self, op: u32, s: &Resource<SurfaceRep>, text: &str, area: *mut ffi::swr_rect, out: &mut swr_out) -> i32 {
        let Some(f) = self.host.frame else { return -1 };
        if text.len() > 256 {
            return -1;
        }
        let call = ffi::swr_frame_call { op, surface: self.surface(s), text: borrow(text), area };
        unsafe { f(self.ctx, &call, out) }
    }
}

impl frame::Host for State {
    fn area(&mut self, window: Resource<SurfaceRep>, name: String) -> Option<Rect> {
        let mut r = ffi::swr_rect { x: 0.0, y: 0.0, w: 0.0, h: 0.0 };
        let mut out = swr_out::Str(None);
        (self.frame_call(ffi::FRAME_AREA, &window, &name, &mut r, &mut out) == 1).then(|| from_rect(r))
    }
    fn page(&mut self, window: Resource<SurfaceRep>) -> String {
        let mut out = swr_out::Str(None);
        self.frame_call(ffi::FRAME_PAGE, &window, "", std::ptr::null_mut(), &mut out);
        match out {
            swr_out::Str(Some(s)) => s,
            _ => String::new(),
        }
    }
    fn set_page(&mut self, window: Resource<SurfaceRep>, id: String) {
        let mut out = swr_out::Str(None);
        self.frame_call(ffi::FRAME_SET_PAGE, &window, &id, std::ptr::null_mut(), &mut out);
    }
    fn set_title(&mut self, window: Resource<SurfaceRep>, title: String) {
        let mut out = swr_out::Str(None);
        self.frame_call(ffi::FRAME_SET_TITLE, &window, &title, std::ptr::null_mut(), &mut out);
    }
    fn set_cursor(&mut self, window: Resource<SurfaceRep>, shape: frame::Cursor) {
        use frame::Cursor as C;
        // The CSS names, as cursor-shape-v1 has them (the host maps them to the protocol's shapes).
        let name = match shape {
            C::Default => "default",
            C::Pointer => "pointer",
            C::Text => "text",
            C::Crosshair => "crosshair",
            C::Move => "move",
            C::Grab => "grab",
            C::Grabbing => "grabbing",
            C::NotAllowed => "not-allowed",
            C::ZoomIn => "zoom-in",
            C::ZoomOut => "zoom-out",
            C::Cell => "cell",
            C::Copy => "copy",
            C::Alias => "alias",
            C::Help => "help",
            C::Wait => "wait",
            C::Progress => "progress",
            C::ContextMenu => "context-menu",
            C::AllScroll => "all-scroll",
            C::EwResize => "ew-resize",
            C::NsResize => "ns-resize",
            C::NeswResize => "nesw-resize",
            C::NwseResize => "nwse-resize",
            C::ColResize => "col-resize",
            C::RowResize => "row-resize",
        };
        let mut out = swr_out::Str(None);
        self.frame_call(ffi::FRAME_SET_CURSOR, &window, name, std::ptr::null_mut(), &mut out);
    }
}

// ---- http (docs/plugins.md "Access") ------------------------------------------------------------
// The permission and the sizes are checked here; the host list, the redirects, the addresses and the
// transfer itself are the host's (a worker thread in stillwater-app).

const HTTP_MAX_BODY: usize = 4 << 20;
const HTTP_MAX_HEADERS: usize = 64;

impl State {
    fn http_call(&self, call: &ffi::swr_http_call, out: &mut swr_out) -> Result<i32, String> {
        if !self.can(ffi::PERM_NET) {
            return Err("not allowed (the manifest lacks the net permission)".into());
        }
        let Some(f) = self.host.http else {
            return Err("not supported here".into());
        };
        let mut err = swr_out::Str(None);
        let rc = unsafe { f(self.ctx, call, out, &mut err) };
        if rc < 0 {
            return Err(match err {
                swr_out::Str(Some(s)) => s,
                _ => "failed".into(),
            });
        }
        Ok(rc)
    }
    fn http_simple(&self, op: u32, id: u32, url: &str) -> Result<i32, String> {
        let call = ffi::swr_http_call {
            op,
            id,
            method: borrow(""),
            url: borrow(url),
            headers: std::ptr::null(),
            n_headers: 0,
            body: ffi::swr_bytes { ptr: std::ptr::null(), len: 0 },
            timeout_ms: 0,
            cache_ttl_s: 0,
        };
        let mut out = swr_out::Str(None);
        self.http_call(&call, &mut out)
    }
    fn http_send_impl(&self, req: http::HttpRequest, cache_ttl_s: u32) -> Result<u32, String> {
        if req.url.len() > 8192 || req.method.len() > 16 {
            return Err("bad argument".into());
        }
        if req.body.len() > HTTP_MAX_BODY {
            return Err("a request body over 4 MiB".into());
        }
        if req.headers.len() > HTTP_MAX_HEADERS || req.headers.iter().any(|(n, v)| n.len() > 256 || v.len() > 8192) {
            return Err("too many or too long headers".into());
        }
        let strs: Vec<ffi::swr_str> = req.headers.iter().flat_map(|(n, v)| [borrow(n), borrow(v)]).collect();
        let call = ffi::swr_http_call {
            op: ffi::HTTP_SEND,
            id: 0,
            method: borrow(&req.method),
            url: borrow(&req.url),
            headers: strs.as_ptr(),
            n_headers: req.headers.len(),
            body: ffi::swr_bytes { ptr: req.body.as_ptr(), len: req.body.len() },
            timeout_ms: req.timeout_ms,
            cache_ttl_s,
        };
        let mut out = swr_out::Str(None);
        match self.http_call(&call, &mut out)? {
            id if id > 0 => Ok(id as u32),
            _ => Err("failed".into()),
        }
    }
}

impl http::Host for State {
    fn allowed(&mut self, url: String) -> bool {
        url.len() <= 8192 && matches!(self.http_simple(ffi::HTTP_ALLOWED, 0, &url), Ok(1))
    }
    fn send(&mut self, req: http::HttpRequest) -> Result<u32, String> {
        self.http_send_impl(req, 0)
    }
    fn send_cached(&mut self, req: http::HttpRequest, ttl_seconds: u32) -> Result<u32, String> {
        self.http_send_impl(req, ttl_seconds)
    }
    fn cache_bytes(&mut self) -> u64 {
        let call = ffi::swr_http_call {
            op: ffi::HTTP_CACHE_BYTES,
            id: 0,
            method: borrow(""),
            url: borrow(""),
            headers: std::ptr::null(),
            n_headers: 0,
            body: ffi::swr_bytes { ptr: std::ptr::null(), len: 0 },
            timeout_ms: 0,
            cache_ttl_s: 0,
        };
        let mut out = swr_out::Bytes(None);
        if self.http_call(&call, &mut out).is_ok() {
            if let swr_out::Bytes(Some(b)) = out {
                if b.len() == 8 {
                    return u64::from_ne_bytes([b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]]);
                }
            }
        }
        0
    }
    fn clear_cache(&mut self) {
        let _ = self.http_simple(ffi::HTTP_CLEAR_CACHE, 0, "");
    }
    fn take(&mut self, id: u32) -> Option<Result<http::HttpResponse, String>> {
        let call = ffi::swr_http_call {
            op: ffi::HTTP_TAKE,
            id,
            method: borrow(""),
            url: borrow(""),
            headers: std::ptr::null(),
            n_headers: 0,
            body: ffi::swr_bytes { ptr: std::ptr::null(), len: 0 },
            timeout_ms: 0,
            cache_ttl_s: 0,
        };
        let mut out = swr_out::Response(None);
        match self.http_call(&call, &mut out) {
            Ok(1) => match out {
                swr_out::Response(Some(r)) => Some(Ok(r)),
                _ => Some(Err("no answer".into())),
            },
            Ok(_) => None,
            Err(why) => Some(Err(why)),
        }
    }
    fn cancel(&mut self, id: u32) {
        let _ = self.http_simple(ffi::HTTP_CANCEL, id, "");
    }
}

// ---- media (docs/plugins.md "Access", sdk/wit/media.wit) ------------------------------------------
// The permission and the sizes are checked here; the folders, the files, the decoding, the queue and
// MPRIS are the host's (stillwater-app). In C terms: each WIT function fills one swr_media_call
// (an op and its arguments) and calls swr_host.media; results come back through the swr_out_* sinks.

const MEDIA_MAX_QUEUE: usize = 20_000;
const MEDIA_MAX_KNOWN: usize = 200_000;
const MEDIA_MAX_TEXT: usize = 4096;

impl State {
    fn media_call(&self, call: &ffi::swr_media_call, out: &mut swr_out) -> Result<i32, String> {
        if !self.can(ffi::PERM_MEDIA) {
            return Err("not allowed (the manifest lacks the media permission)".into());
        }
        let Some(f) = self.host.media else {
            return Err("not supported here".into());
        };
        let mut err = swr_out::Str(None);
        let rc = unsafe { f(self.ctx, call, out, &mut err) };
        if rc < 0 {
            return Err(match err {
                swr_out::Str(Some(s)) => s,
                _ => "failed".into(),
            });
        }
        Ok(rc)
    }
    /// An op with only numbers (and maybe a source).
    fn media_op(&self, op: u32, id: u32, index: u32, count: u32, flag: bool, real: f64, number: u64, src: Option<&media::Source>,
                out: &mut swr_out) -> Result<i32, String> {
        let (folder, path) = src.map(|s| (s.folder.as_str(), s.path.as_str())).unwrap_or(("", ""));
        if folder.len() > 64 || path.len() > MEDIA_MAX_TEXT {
            return Err("bad argument".into());
        }
        let call = ffi::swr_media_call {
            op,
            id,
            index,
            count,
            flag: flag as i32,
            real,
            number,
            folder: borrow(folder),
            path: borrow(path),
            items: std::ptr::null(),
            n_items: 0,
            known_paths: std::ptr::null(),
            known_mtimes: std::ptr::null(),
            n_known: 0,
            stream_items: std::ptr::null(),
            n_stream_items: 0,
        };
        self.media_call(&call, out)
    }
    fn media_simple(&self, op: u32, index: u32, count: u32, flag: bool, real: f64, number: u64) {
        let mut out = swr_out::Str(None);
        let _ = self.media_op(op, 0, index, count, flag, real, number, None, &mut out);
    }
    fn media_items(&self, op: u32, index: u32, flag: bool, items: &[media::Item]) -> Result<(), String> {
        if items.len() > MEDIA_MAX_QUEUE {
            return Err("more than 20000 items".into());
        }
        let too_long = |i: &media::Item| {
            i.source.folder.len() > 64
                || [&i.source.path, &i.title, &i.artist, &i.album].iter().any(|s| s.len() > MEDIA_MAX_TEXT)
        };
        if items.iter().any(too_long) {
            return Err("bad argument".into());
        }
        let c: Vec<ffi::swr_media_item> = items
            .iter()
            .map(|i| ffi::swr_media_item {
                folder: borrow(&i.source.folder),
                path: borrow(&i.source.path),
                title: borrow(&i.title),
                artist: borrow(&i.artist),
                album: borrow(&i.album),
                duration_ms: i.duration_ms,
            })
            .collect();
        let call = ffi::swr_media_call {
            op,
            id: 0,
            index,
            count: 0,
            flag: flag as i32,
            real: 0.0,
            number: 0,
            folder: borrow(""),
            path: borrow(""),
            items: c.as_ptr(),
            n_items: c.len(),
            known_paths: std::ptr::null(),
            known_mtimes: std::ptr::null(),
            n_known: 0,
            stream_items: std::ptr::null(),
            n_stream_items: 0,
        };
        let mut out = swr_out::Str(None);
        self.media_call(&call, &mut out).map(|_| ())
    }
    fn media_streams(&self, op: u32, index: u32, flag: bool, items: &[media::StreamItem]) -> Result<(), String> {
        if !self.can(ffi::PERM_NET) {
            return Err("not allowed (the manifest lacks the net permission)".into());
        }
        if items.len() > MEDIA_MAX_QUEUE {
            return Err("more than 20000 items".into());
        }
        for i in items {
            if i.url.len() > 8192
                || i.cookies.as_deref().is_some_and(|s| s.len() > 65536)
                || i.art_url.as_deref().is_some_and(|s| s.len() > 8192)
                || [&i.title, &i.artist, &i.album].iter().any(|s| s.len() > MEDIA_MAX_TEXT)
                || i.headers.len() > HTTP_MAX_HEADERS
                || i.headers.iter().any(|(k, v)| k.len() > 256 || v.len() > 8192)
            {
                return Err("bad argument".into());
            }
        }
        let hdr_vecs: Vec<Vec<ffi::swr_media_kv>> = items
            .iter()
            .map(|i| i.headers.iter().map(|(k, v)| ffi::swr_media_kv { key: borrow(k), value: borrow(v) }).collect())
            .collect();
        let c: Vec<ffi::swr_media_stream_item> = items
            .iter()
            .zip(hdr_vecs.iter())
            .map(|(i, hv)| ffi::swr_media_stream_item {
                url: borrow(&i.url),
                cookies: borrow_opt(i.cookies.as_deref()),
                art_url: borrow_opt(i.art_url.as_deref()),
                title: borrow(&i.title),
                artist: borrow(&i.artist),
                album: borrow(&i.album),
                headers: if hv.is_empty() { std::ptr::null() } else { hv.as_ptr() },
                n_headers: hv.len(),
                duration_ms: i.duration_ms,
            })
            .collect();
        let call = ffi::swr_media_call {
            op,
            id: 0,
            index,
            count: 0,
            flag: flag as i32,
            real: 0.0,
            number: 0,
            folder: borrow(""),
            path: borrow(""),
            items: std::ptr::null(),
            n_items: 0,
            known_paths: std::ptr::null(),
            known_mtimes: std::ptr::null(),
            n_known: 0,
            stream_items: c.as_ptr(),
            n_stream_items: c.len(),
        };
        let mut out = swr_out::Str(None);
        self.media_call(&call, &mut out).map(|_| ())
    }
}

impl media::Host for State {
    fn scan(&mut self, folder: String, known: Vec<(String, i64)>) -> Result<u32, String> {
        if folder.is_empty() || folder.len() > 64 || known.len() > MEDIA_MAX_KNOWN || known.iter().any(|(p, _)| p.len() > MEDIA_MAX_TEXT) {
            return Err("bad argument".into());
        }
        let paths: Vec<ffi::swr_str> = known.iter().map(|(p, _)| borrow(p)).collect();
        let mtimes: Vec<i64> = known.iter().map(|(_, m)| *m).collect();
        let call = ffi::swr_media_call {
            op: ffi::MEDIA_SCAN,
            id: 0,
            index: 0,
            count: 0,
            flag: 0,
            real: 0.0,
            number: 0,
            folder: borrow(&folder),
            path: borrow(""),
            items: std::ptr::null(),
            n_items: 0,
            known_paths: paths.as_ptr(),
            known_mtimes: mtimes.as_ptr(),
            n_known: known.len(),
            stream_items: std::ptr::null(),
            n_stream_items: 0,
        };
        let mut out = swr_out::Str(None);
        match self.media_call(&call, &mut out)? {
            id if id > 0 => Ok(id as u32),
            _ => Err("failed".into()),
        }
    }
    fn scan_take(&mut self, id: u32) -> Option<media::ScanBatch> {
        let mut out = swr_out::Scan(Vec::new(), None);
        match self.media_op(ffi::MEDIA_SCAN_TAKE, id, 0, 0, false, 0.0, 0, None, &mut out) {
            Ok(1) => match out {
                swr_out::Scan(found, Some(mut b)) => {
                    b.found = found;
                    Some(b)
                }
                _ => None,
            },
            _ => None,
        }
    }
    fn scan_cancel(&mut self, id: u32) {
        let mut out = swr_out::Str(None);
        let _ = self.media_op(ffi::MEDIA_SCAN_CANCEL, id, 0, 0, false, 0.0, 0, None, &mut out);
    }
    fn probe(&mut self, src: media::Source) -> Result<media::Tags, String> {
        let mut out = swr_out::Tags(Vec::new());
        self.media_op(ffi::MEDIA_PROBE, 0, 0, 0, false, 0.0, 0, Some(&src), &mut out)?;
        match out {
            swr_out::Tags(mut v) if !v.is_empty() => Ok(v.swap_remove(0)),
            _ => Err("no tags".into()),
        }
    }
    fn cover(&mut self, src: media::Source, size: u32) -> Result<u32, String> {
        let mut out = swr_out::Str(None);
        match self.media_op(ffi::MEDIA_COVER, 0, size.min(4096), 0, false, 0.0, 0, Some(&src), &mut out)? {
            id if id > 0 => Ok(id as u32),
            _ => Err("failed".into()),
        }
    }
    fn cover_take(&mut self, id: u32) -> Option<Result<Vec<u8>, String>> {
        let mut out = swr_out::Bytes(None);
        match self.media_op(ffi::MEDIA_COVER_TAKE, id, 0, 0, false, 0.0, 0, None, &mut out) {
            Ok(1) => match out {
                swr_out::Bytes(Some(b)) => Some(Ok(b)),
                _ => Some(Err("no picture".into())),
            },
            Ok(_) => None,
            Err(why) => Some(Err(why)),
        }
    }
    fn set_queue(&mut self, items: Vec<media::Item>, start: u32, play: bool) -> Result<(), String> {
        self.media_items(ffi::MEDIA_SET_QUEUE, start, play, &items)
    }
    fn insert(&mut self, at: u32, items: Vec<media::Item>) -> Result<(), String> {
        self.media_items(ffi::MEDIA_INSERT, at, false, &items)
    }
    fn set_stream_queue(&mut self, items: Vec<media::StreamItem>, start: u32, play: bool) -> Result<(), String> {
        self.media_streams(ffi::MEDIA_SET_STREAM_QUEUE, start, play, &items)
    }
    fn insert_stream(&mut self, at: u32, items: Vec<media::StreamItem>) -> Result<(), String> {
        self.media_streams(ffi::MEDIA_INSERT_STREAM, at, false, &items)
    }
    fn update_stream(
        &mut self,
        index: u32,
        url: String,
        headers: Vec<(String, String)>,
        cookies: Option<String>,
    ) -> Result<(), String> {
        if url.is_empty() {
            return Err("stream url must not be empty".into());
        }
        let item = media::StreamItem {
            url,
            headers,
            cookies,
            art_url: None,
            title: String::new(),
            artist: String::new(),
            album: String::new(),
            duration_ms: 0,
        };
        self.media_streams(ffi::MEDIA_UPDATE_STREAM, index, false, &[item])
    }
    fn remove(&mut self, at: u32, count: u32) {
        self.media_simple(ffi::MEDIA_REMOVE, at, count, false, 0.0, 0);
    }
    fn move_item(&mut self, from: u32, to: u32) {
        self.media_simple(ffi::MEDIA_MOVE, from, to, false, 0.0, 0);
    }
    fn queue(&mut self) -> Vec<media::Item> {
        let mut out = swr_out::Items(Vec::new());
        let _ = self.media_op(ffi::MEDIA_QUEUE, 0, 0, 0, false, 0.0, 0, None, &mut out);
        match out {
            swr_out::Items(v) => v,
            _ => Vec::new(),
        }
    }
    fn upcoming(&mut self, count: u32) -> Vec<u32> {
        // The indexes come back as bytes (u32s in the host's order): no sink of their own needed.
        let mut out = swr_out::Bytes(None);
        let _ = self.media_op(ffi::MEDIA_UPCOMING, 0, count.min(500), 0, false, 0.0, 0, None, &mut out);
        match out {
            swr_out::Bytes(Some(b)) => b.chunks_exact(4).take(500).map(|c| u32::from_ne_bytes([c[0], c[1], c[2], c[3]])).collect(),
            _ => Vec::new(),
        }
    }
    fn play(&mut self) {
        self.media_simple(ffi::MEDIA_PLAY, 0, 0, false, 0.0, 0);
    }
    fn pause(&mut self) {
        self.media_simple(ffi::MEDIA_PAUSE, 0, 0, false, 0.0, 0);
    }
    fn toggle(&mut self) {
        self.media_simple(ffi::MEDIA_TOGGLE, 0, 0, false, 0.0, 0);
    }
    fn stop(&mut self) {
        self.media_simple(ffi::MEDIA_STOP, 0, 0, false, 0.0, 0);
    }
    fn next(&mut self) {
        self.media_simple(ffi::MEDIA_NEXT, 0, 0, false, 0.0, 0);
    }
    fn previous(&mut self) {
        self.media_simple(ffi::MEDIA_PREVIOUS, 0, 0, false, 0.0, 0);
    }
    fn jump(&mut self, index: u32) {
        self.media_simple(ffi::MEDIA_JUMP, index, 0, false, 0.0, 0);
    }
    fn seek(&mut self, position_ms: u64) {
        self.media_simple(ffi::MEDIA_SEEK, 0, 0, false, 0.0, position_ms);
    }
    fn set_volume(&mut self, volume: f32) {
        let v = if volume.is_finite() { volume.clamp(0.0, 1.0) } else { 1.0 };
        self.media_simple(ffi::MEDIA_VOLUME, 0, 0, false, f64::from(v), 0);
    }
    fn set_muted(&mut self, muted: bool) {
        self.media_simple(ffi::MEDIA_MUTE, 0, 0, muted, 0.0, 0);
    }
    fn set_shuffle(&mut self, on: bool) {
        self.media_simple(ffi::MEDIA_SHUFFLE, 0, 0, on, 0.0, 0);
    }
    fn set_repeat(&mut self, mode: media::RepeatMode) {
        let m = match mode {
            media::RepeatMode::Off => 0,
            media::RepeatMode::All => 1,
            media::RepeatMode::One => 2,
        };
        self.media_simple(ffi::MEDIA_REPEAT, m, 0, false, 0.0, 0);
    }
    fn status(&mut self) -> media::PlayerStatus {
        let mut out = swr_out::Status(None);
        let _ = self.media_op(ffi::MEDIA_STATUS, 0, 0, 0, false, 0.0, 0, None, &mut out);
        match out {
            swr_out::Status(Some(s)) => s,
            _ => media::PlayerStatus {
                state: media::PlayState::Stopped,
                current: None,
                position_ms: 0,
                duration_ms: 0,
                volume: 1.0,
                muted: false,
                shuffle: false,
                repeat: media::RepeatMode::Off,
                queue_serial: 0,
                error: String::new(),
            },
        }
    }
}

// ---- files (docs/plugins.md "Access") --------------------------------------------------------------
// The permission and the sizes are checked here; the grant, the path and the file itself are the
// host's (it opens beneath the granted folder only).

const FILES_MAX_IO: usize = 4 << 20;

impl State {
    /// One files call: (rc, the error text). `out` receives the results.
    fn files_call(&self, op: u32, id: &str, path: &str, path2: &str, offset: u64, len: u32, truncate: bool, data: &[u8],
                  out: &mut swr_out) -> Result<i32, String> {
        // "app": the app's own storage (docs/storage.md), the host's to give without the permission.
        // "opened:<n>": a file the person chose to open with the app (files.wit), its own grant.
        if id != "app" && !id.starts_with("opened:") && !self.can(ffi::PERM_FILES) {
            return Err("not allowed (the manifest lacks the files permission)".into());
        }
        if id.is_empty() || id.len() > 64 || path.len() > 4096 || path2.len() > 4096 {
            return Err("bad argument".into());
        }
        let Some(f) = self.host.files else {
            return Err("not supported here".into());
        };
        let call = ffi::swr_files_call {
            op,
            id: borrow(id),
            path: borrow(path),
            path2: borrow(path2),
            offset,
            len,
            truncate: truncate as i32,
            data: ffi::swr_bytes { ptr: data.as_ptr(), len: data.len() },
        };
        let mut err = swr_out::Str(None);
        let rc = unsafe { f(self.ctx, &call, out, &mut err) };
        if rc < 0 {
            let why = match err {
                swr_out::Str(Some(s)) => s,
                _ => "failed".into(),
            };
            return Err(why);
        }
        Ok(rc)
    }
    fn files_simple(&self, op: u32, id: &str, path: &str, path2: &str) -> Result<(), String> {
        let mut out = swr_out::Str(None);
        self.files_call(op, id, path, path2, 0, 0, false, &[], &mut out).map(|_| ())
    }
}

impl State {
    // A files call whose answer is a text.
    fn files_text(&mut self, op: u32, id: &str, path: &str) -> Result<String, String> {
        let mut out = swr_out::Str(None);
        self.files_call(op, id, path, "", 0, 0, false, &[], &mut out)?;
        match out {
            swr_out::Str(Some(s)) => Ok(s),
            _ => Ok(String::new()),
        }
    }
}

impl files::Host for State {
    fn pick(&mut self, title: String, types: Vec<String>, multiple: bool) -> Result<(), String> {
        let Some(f) = self.host.files else {
            return Err("not supported here".into());
        };
        if title.len() > 256 || types.len() > 64 || types.iter().any(|t| t.len() > 128 || t.contains('\n')) {
            return Err("bad argument".into());
        }
        let joined = types.join("\n");
        let call = ffi::swr_files_call {
            op: ffi::FILES_PICK,
            id: borrow(""),
            path: borrow(&title),
            path2: borrow(&joined),
            offset: 0,
            len: 0,
            truncate: multiple as i32,
            data: ffi::swr_bytes { ptr: std::ptr::null(), len: 0 },
        };
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        if unsafe { f(self.ctx, &call, &mut out, &mut err) } < 0 {
            return Err(match err {
                swr_out::Str(Some(s)) => s,
                _ => "failed".into(),
            });
        }
        Ok(())
    }
    fn granted(&mut self, id: String) -> Option<bool> {
        let mut out = swr_out::Str(None);
        match self.files_call(ffi::FILES_GRANTED, &id, "", "", 0, 0, false, &[], &mut out) {
            Ok(1) => Some(false),
            Ok(2) => Some(true),
            _ => None,
        }
    }
    fn name(&mut self, id: String) -> Option<String> {
        let mut out = swr_out::Str(None);
        match self.files_call(ffi::FILES_NAME, &id, "", "", 0, 0, false, &[], &mut out) {
            Ok(_) => match out {
                swr_out::Str(s) => s,
                _ => None,
            },
            Err(_) => None,
        }
    }
    fn request(&mut self, id: String) -> Result<(), String> {
        self.files_simple(ffi::FILES_REQUEST, &id, "", "")
    }
    fn list(&mut self, id: String, path: String) -> Result<Vec<files::Entry>, String> {
        let mut out = swr_out::Entries(Vec::new());
        self.files_call(ffi::FILES_LIST, &id, &path, "", 0, 0, false, &[], &mut out)?;
        match out {
            swr_out::Entries(mut v) => {
                v.truncate(10_000);
                Ok(v)
            }
            _ => Ok(Vec::new()),
        }
    }
    fn stat(&mut self, id: String, path: String) -> Result<files::Entry, String> {
        let mut out = swr_out::Entries(Vec::new());
        self.files_call(ffi::FILES_STAT, &id, &path, "", 0, 0, false, &[], &mut out)?;
        match out {
            swr_out::Entries(mut v) if !v.is_empty() => Ok(v.swap_remove(0)),
            _ => Err("no answer".into()),
        }
    }
    fn read(&mut self, id: String, path: String, offset: u64, len: u32) -> Result<Vec<u8>, String> {
        let len = (len as usize).min(FILES_MAX_IO) as u32;
        let mut out = swr_out::Bytes(None);
        self.files_call(ffi::FILES_READ, &id, &path, "", offset, len, false, &[], &mut out)?;
        match out {
            swr_out::Bytes(Some(mut b)) => {
                b.truncate(len as usize);
                Ok(b)
            }
            _ => Ok(Vec::new()),
        }
    }
    fn write(&mut self, id: String, path: String, offset: u64, data: Vec<u8>, truncate: bool) -> Result<(), String> {
        if data.len() > FILES_MAX_IO {
            return Err("more than 4 MiB in one write".into());
        }
        let mut out = swr_out::Str(None);
        self.files_call(ffi::FILES_WRITE, &id, &path, "", offset, 0, truncate, &data, &mut out).map(|_| ())
    }
    fn remove(&mut self, id: String, path: String) -> Result<(), String> {
        self.files_simple(ffi::FILES_REMOVE, &id, &path, "")
    }
    fn make_dir(&mut self, id: String, path: String) -> Result<(), String> {
        self.files_simple(ffi::FILES_MKDIR, &id, &path, "")
    }
    fn rename(&mut self, id: String, from: String, to: String) -> Result<(), String> {
        self.files_simple(ffi::FILES_RENAME, &id, &from, &to)
    }
    fn keep(&mut self, id: String) -> Result<String, String> {
        self.files_text(ffi::FILES_KEEP, &id, "")
    }
    fn recall(&mut self, name: String) -> Result<String, String> {
        self.files_text(ffi::FILES_RECALL, "opened:", &name)
    }
    fn forget(&mut self, name: String) {
        let _ = self.files_text(ffi::FILES_FORGET, "opened:", &name);
    }
}

// ---- theme ---------------------------------------------------------------------------------------

impl theme::Host for State {
    fn current_palette(&mut self) -> theme::Palette {
        let mut p = ffi::swr_palette {
            background: 0xff1c1b1f,
            surface: 0xff2b2930,
            surface_variant: 0xff49454f,
            on_surface: 0xffe6e1e5,
            on_surface_variant: 0xffcac4d0,
            primary: 0xffd0bcff,
            on_primary: 0xff381e72,
            accent: 0xffccc2dc,
            outline: 0xff938f99,
            error: 0xfff2b8b5,
        };
        cb!(self, theme_palette, (), &mut p);
        theme::Palette {
            background: p.background,
            surface: p.surface,
            surface_variant: p.surface_variant,
            on_surface: p.on_surface,
            on_surface_variant: p.on_surface_variant,
            primary: p.primary,
            on_primary: p.on_primary,
            accent: p.accent,
            outline: p.outline,
            error: p.error,
        }
    }

    fn current_metrics(&mut self) -> theme::Metrics {
        let mut m = ffi::swr_metrics { radius: 12.0, window_radius: 18.0, font_size: 14.0, scale: 1.0 };
        cb!(self, theme_metrics, (), &mut m);
        theme::Metrics { radius: m.radius, window_radius: m.window_radius, font_size: m.font_size, scale: m.scale }
    }

    fn is_dark(&mut self) -> bool {
        cb!(self, theme_dark, 1) != 0
    }
}

// ---- surface -------------------------------------------------------------------------------------

impl surface::Host for State {}

impl surface::HostSurface for State {
    fn extent(&mut self, s: Resource<SurfaceRep>) -> Extent {
        let c = self.surface(&s);
        extent(cb!(self, surface_extent, ffi::swr_extent::default(), c))
    }
    fn invalidate(&mut self, s: Resource<SurfaceRep>) {
        let c = self.surface(&s);
        cb!(self, surface_invalidate, (), c)
    }
    fn request_frame(&mut self, s: Resource<SurfaceRep>) {
        let c = self.surface(&s);
        cb!(self, surface_request_frame, (), c)
    }
    fn close(&mut self, s: Resource<SurfaceRep>) {
        let c = self.surface(&s);
        cb!(self, surface_close, (), c)
    }
    fn begin_move(&mut self, s: Resource<SurfaceRep>) {
        let c = self.surface(&s);
        cb!(self, surface_begin_move, (), c)
    }
    fn drop(&mut self, s: Resource<SurfaceRep>) -> wasmtime::Result<()> {
        self.table.delete(s)?;
        Ok(())
    }
}

// ---- draw ----------------------------------------------------------------------------------------

const MAX_ASSET: u64 = 16 << 20;

impl draw::Host for State {
    fn metrics_of(&mut self, f: draw::Font) -> draw::FontMetrics {
        let mut k = draw_call(ffi::DRAW_FONT_METRICS);
        let font = font_of(&f);
        k.font = &font;
        let mut m = [0f32; 3];
        k.metrics_out = m.as_mut_ptr();
        let mut out = swr_out::Str(None);
        if self.draw_ex(&k, &mut out).is_err() {
            let size = f.size.max(1.0);
            return draw::FontMetrics { ascent: size * 0.9, descent: size * 0.25, line_height: size * 1.2 };
        }
        draw::FontMetrics { ascent: m[0], descent: m[1], line_height: m[2] }
    }
    fn measure_run(&mut self, s: String, f: draw::Font) -> Vec<f32> {
        if s.len() > MAX_RUN {
            return Vec::new();
        }
        let mut k = draw_call(ffi::DRAW_MEASURE_RUN);
        k.text = borrow(&s);
        let font = font_of(&f);
        k.font = &font;
        let mut out = swr_out::Bytes(None);
        match self.draw_ex(&k, &mut out) {
            Ok(_) => match out {
                swr_out::Bytes(Some(b)) => b.chunks_exact(4).map(|c| f32::from_ne_bytes([c[0], c[1], c[2], c[3]])).collect(),
                _ => Vec::new(),
            },
            Err(_) => Vec::new(),
        }
    }
    fn has_font(&mut self, family: String) -> bool {
        let mut k = draw_call(ffi::DRAW_HAS_FONT);
        k.text = borrow(&family);
        let mut out = swr_out::Str(None);
        matches!(self.draw_ex(&k, &mut out), Ok(1))
    }
    fn measure_text(&mut self, s: String, style: draw::TextStyle) -> Extent {
        let st = text_style(&style);
        extent(cb!(self, measure_text, ffi::swr_extent::default(), borrow(&s), &st))
    }

    fn asset(&mut self, name: String) -> Option<Vec<u8>> {
        let path = self.confined_asset(&name, MAX_ASSET)?;
        std::fs::read(path).ok()
    }
}

impl State {
    fn confined_asset(&self, name: &str, max_bytes: u64) -> Option<PathBuf> {
        confined(self.assets_dir.as_ref()?, name, max_bytes)
    }

    fn ime_asset(&self, name: &str) -> Result<PathBuf, String> {
        const MAX: u64 = 128 * 1024 * 1024;
        match name.strip_prefix("downloads/") {
            Some(rest) => self.downloads_dir.as_ref().and_then(|d| confined(d, rest, MAX)).ok_or_else(|| "not downloaded".to_string()),
            None => self.confined_asset(name, MAX).ok_or_else(|| "asset not found".to_string()),
        }
    }
}

/// `name` beneath `dir`: a plain file, by no way out of it.
fn confined(dir: &Path, name: &str, max_bytes: u64) -> Option<PathBuf> {
    let rel = Path::new(name);
    if name.is_empty() || !rel.components().all(|c| matches!(c, Component::Normal(_))) {
        return None;
    }
    let base = dir.canonicalize().ok()?;
    let path = base.join(rel).canonicalize().ok()?;
    let meta = std::fs::metadata(&path).ok()?;
    (path.starts_with(&base) && meta.is_file() && meta.len() <= max_bytes).then_some(path)
}

impl ime_assets::Host for State {
    fn read(&mut self, path: String, offset: u64, len: u32) -> Result<Vec<u8>, String> {
        use std::io::{Read, Seek, SeekFrom};
        let p = self.ime_asset(&path)?;
        let mut f = std::fs::File::open(p).map_err(|e| e.to_string())?;
        f.seek(SeekFrom::Start(offset)).map_err(|e| e.to_string())?;
        let want = (len as usize).min(4 * 1024 * 1024);
        let mut buf = vec![0u8; want];
        let n = f.read(&mut buf).map_err(|e| e.to_string())?;
        buf.truncate(n);
        Ok(buf)
    }

    fn size(&mut self, path: String) -> Result<u64, String> {
        let p = self.ime_asset(&path)?;
        let meta = std::fs::metadata(p).map_err(|e| e.to_string())?;
        Ok(meta.len())
    }
}

// ---- ears (spatial engine) ----------------------------------------------------------------------------

impl crate::bindings::spatial_types::Host for State {}

impl crate::bindings::ears::Host for State {
    fn at(&mut self, azimuth: f32, elevation: f32) -> Option<crate::bindings::ears::Response> {
        let f = self.host.ears.filter(|_| self.starting && azimuth.is_finite() && elevation.is_finite())?;
        let mut out = swr_out::Bytes(None);
        if unsafe { f(self.ctx, azimuth, elevation, &mut out) } != 1 {
            return None;
        }
        let swr_out::Bytes(Some(b)) = out else { return None };
        let v: Vec<f32> = b.chunks_exact(4).map(|c| f32::from_ne_bytes(c.try_into().unwrap())).collect();
        let (left, right) = v.split_at(v.len() / 2);
        Some(crate::bindings::ears::Response { left: left.to_vec(), right: right.to_vec() })
    }
}

// ---- lexicon (corrector) -----------------------------------------------------------------------------

/// A word longer than this is none (the host's buffers).
const MAX_CHECK_WORD: usize = 63;

impl State {
    fn lexicon_call(&self, op: u32, input: &[u8]) -> (i32, Vec<u8>) {
        let Some(f) = self.host.lexicon else { return (-1, Vec::new()) };
        let mut out = swr_out::Bytes(None);
        let r = unsafe { f(self.ctx, op, ffi::swr_bytes { ptr: input.as_ptr(), len: input.len() }, &mut out) };
        match out {
            swr_out::Bytes(Some(b)) => (r, b),
            _ => (r, Vec::new()),
        }
    }
}

fn f32_at(b: &[u8], at: &mut usize) -> f32 {
    let v = b.get(*at..*at + 4).map_or(0.0, |s| f32::from_ne_bytes(s.try_into().unwrap()));
    *at += 4;
    v
}

impl corrector_types::Host for State {}

impl lexicon::Host for State {
    fn contains(&mut self, word: String) -> bool {
        if word.is_empty() || word.len() > MAX_CHECK_WORD {
            return false;
        }
        let mut b = Vec::new();
        pack_text(&mut b, &word);
        self.lexicon_call(ffi::LEXICON_CONTAINS, &b).0 == 1
    }

    fn log_probability(&mut self, word: String) -> Option<f32> {
        if word.is_empty() || word.len() > MAX_CHECK_WORD {
            return None;
        }
        let mut b = Vec::new();
        pack_text(&mut b, &word);
        let (r, out) = self.lexicon_call(ffi::LEXICON_PROBABILITY, &b);
        (r == 1 && out.len() == 4).then(|| f32_at(&out, &mut 0))
    }

    fn nearest(&mut self, word: String, max: u32) -> Vec<lexicon::Near> {
        if word.is_empty() || word.len() > MAX_CHECK_WORD {
            return Vec::new();
        }
        let mut b = max.to_ne_bytes().to_vec();
        pack_text(&mut b, &word);
        let (r, out) = self.lexicon_call(ffi::LEXICON_NEAREST, &b);
        let (mut at, mut all) = (0, Vec::new());
        while r >= 0 && at < out.len() {
            let word = text_at(&out, &mut at);
            let (log_probability, cost, confidence) = (f32_at(&out, &mut at), f32_at(&out, &mut at), f32_at(&out, &mut at));
            all.push(lexicon::Near { word, log_probability, cost, confidence });
        }
        all
    }

    fn standard(&mut self, r: corrector_types::Request) -> corrector_types::Verdict {
        if r.word.is_empty() || r.word.len() > MAX_CHECK_WORD {
            return corrector_types::Verdict::Correct;
        }
        let mut b = (r.sentence_start as u32).to_ne_bytes().to_vec();
        pack_text(&mut b, &r.word);
        let (r, out) = self.lexicon_call(ffi::LEXICON_STANDARD, &b);
        if r != 0 {
            return corrector_types::Verdict::Correct; // 1: a word; < 0: no engine here
        }
        let (mut at, mut all) = (0, Vec::new());
        while at < out.len() {
            let text = text_at(&out, &mut at);
            all.push(corrector_types::Suggestion { text, confidence: f32_at(&out, &mut at) });
        }
        corrector_types::Verdict::Unknown(all)
    }
}

impl State {
    fn fh_call(
        &self,
        op: u32,
        args: &[&str],
        limit: u32,
        out: &mut swr_out,
        err: &mut swr_out,
    ) -> i32 {
        let Some(f) = self.host.files_host else {
            return -1;
        };
        let sargs: Vec<ffi::swr_str> = args.iter().map(|s| borrow(s)).collect();
        unsafe { f(self.ctx, op, sargs.as_ptr(), sargs.len(), limit, out as *mut _, err as *mut _) }
    }
}

impl files_host::Host for State {
    fn wake(&mut self) {
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        self.fh_call(ffi::FH_WAKE, &[], 0, &mut out, &mut err);
    }

    fn navigate(&mut self, path: String) {
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        self.fh_call(ffi::FH_NAVIGATE, &[&path], 0, &mut out, &mut err);
    }

    fn read_asset(&mut self, path: String) -> Result<Vec<u8>, String> {
        let p = self
            .confined_asset(&path, 16 * 1024 * 1024)
            .ok_or_else(|| "asset not found".to_string())?;
        std::fs::read(p).map_err(|e| e.to_string())
    }

    fn oauth_listen(&mut self) -> Result<u16, String> {
        if !self.can(ffi::PERM_MOUNTS) {
            return Err("not allowed (the manifest lacks the mounts permission)".into());
        }
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        let r = self.fh_call(ffi::FH_OAUTH_LISTEN, &[], 0, &mut out, &mut err);
        if r > 0 && r <= 65535 {
            Ok(r as u16)
        } else {
            let msg = match err {
                swr_out::Str(Some(s)) if !s.is_empty() => s,
                _ => "oauth-listen failed".to_string(),
            };
            Err(msg)
        }
    }

    fn oauth_poll(&mut self) -> Option<Result<String, String>> {
        if !self.can(ffi::PERM_MOUNTS) {
            return None;
        }
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        let r = self.fh_call(ffi::FH_OAUTH_POLL, &[], 0, &mut out, &mut err);
        match r {
            1 => Some(Ok(match out {
                swr_out::Str(Some(s)) => s,
                _ => String::new(),
            })),
            2 => Some(Err(match err {
                swr_out::Str(Some(s)) if !s.is_empty() => s,
                _ => "oauth failed".to_string(),
            })),
            _ => None,
        }
    }

    fn oauth_cancel(&mut self) {
        if !self.can(ffi::PERM_MOUNTS) {
            return;
        }
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        self.fh_call(ffi::FH_OAUTH_CANCEL, &[], 0, &mut out, &mut err);
    }

    fn mount_base(&mut self) -> String {
        if !self.can(ffi::PERM_MOUNTS) {
            return String::new();
        }
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        self.fh_call(ffi::FH_MOUNT_BASE, &[], 0, &mut out, &mut err);
        match out {
            swr_out::Str(Some(s)) => s,
            _ => String::new(),
        }
    }

    fn fuse_mounts(&mut self, fstype: String, mount_prefix: String) -> Vec<String> {
        if !self.can(ffi::PERM_MOUNTS) {
            return Vec::new();
        }
        let mut out = swr_out::Bytes(None);
        let mut err = swr_out::Str(None);
        self.fh_call(ffi::FH_FUSE_MOUNTS, &[&fstype, &mount_prefix], 0, &mut out, &mut err);
        match out {
            swr_out::Bytes(Some(b)) => b
                .split(|&c| c == 0)
                .filter(|s| !s.is_empty())
                .filter_map(|s| std::str::from_utf8(s).ok().map(str::to_string))
                .collect(),
            _ => Vec::new(),
        }
    }

    fn fuse_unmount(&mut self, mountpoint: String) -> Result<(), String> {
        if !self.can(ffi::PERM_MOUNTS) {
            return Err("not allowed (the manifest lacks the mounts permission)".into());
        }
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        if self.fh_call(ffi::FH_FUSE_UNMOUNT, &[&mountpoint], 0, &mut out, &mut err) >= 0 {
            Ok(())
        } else {
            Err(match err {
                swr_out::Str(Some(s)) if !s.is_empty() => s,
                _ => "unmount failed".to_string(),
            })
        }
    }

    fn mount_helper_start(
        &mut self,
        helper: String,
        account_id: String,
        mountpoint: String,
        token_json: String,
    ) -> Result<(), String> {
        if !self.can(ffi::PERM_MOUNTS) {
            return Err("not allowed (the manifest lacks the mounts permission)".into());
        }
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        let r = self.fh_call(
            ffi::FH_MOUNT_HELPER_START,
            &[&helper, &account_id, &mountpoint, &token_json],
            0,
            &mut out,
            &mut err,
        );
        if r >= 0 {
            Ok(())
        } else {
            Err(match err {
                swr_out::Str(Some(s)) if !s.is_empty() => s,
                _ => "mount helper failed".to_string(),
            })
        }
    }

    fn mount_helper_forget(&mut self, helper: String, account_id: String) -> Result<(), String> {
        if !self.can(ffi::PERM_MOUNTS) {
            return Err("not allowed (the manifest lacks the mounts permission)".into());
        }
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        let r = self.fh_call(
            ffi::FH_MOUNT_HELPER_FORGET,
            &[&helper, &account_id],
            0,
            &mut out,
            &mut err,
        );
        if r >= 0 {
            Ok(())
        } else {
            Err(match err {
                swr_out::Str(Some(s)) if !s.is_empty() => s,
                _ => "mount helper forget failed".to_string(),
            })
        }
    }

    fn mount_helper_status(&mut self, account_id: String) -> (bool, String) {
        if !self.can(ffi::PERM_MOUNTS) {
            return (false, String::new());
        }
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        let r = self.fh_call(ffi::FH_MOUNT_HELPER_STATUS, &[&account_id], 0, &mut out, &mut err);
        let msg = match out {
            swr_out::Str(Some(s)) => s,
            _ => String::new(),
        };
        (r > 0, msg)
    }

    fn read_mounted_file(&mut self, path: String, max_bytes: u32) -> Result<Vec<u8>, String> {
        if !self.can(ffi::PERM_MOUNTS) {
            return Err("not allowed (the manifest lacks the mounts permission)".into());
        }
        let mut out = swr_out::Bytes(None);
        let mut err = swr_out::Str(None);
        let limit = max_bytes.min(4 * 1024 * 1024);
        let r = self.fh_call(ffi::FH_READ_MOUNTED_FILE, &[&path], limit, &mut out, &mut err);
        if r >= 0 {
            Ok(match out {
                swr_out::Bytes(Some(b)) => b,
                _ => Vec::new(),
            })
        } else {
            Err(match err {
                swr_out::Str(Some(s)) if !s.is_empty() => s,
                _ => "read failed".to_string(),
            })
        }
    }
}

impl draw::HostPath for State {
    fn new(&mut self) -> Resource<PathRep> {
        self.table.push(PathRep::default()).expect("resource table full")
    }
    fn move_to(&mut self, s: Resource<PathRep>, p: Point) {
        self.path_cmd(&s, 0, [point(p), Default::default(), Default::default()]);
    }
    fn line_to(&mut self, s: Resource<PathRep>, p: Point) {
        self.path_cmd(&s, 1, [point(p), Default::default(), Default::default()]);
    }
    fn quad_to(&mut self, s: Resource<PathRep>, c: Point, p: Point) {
        self.path_cmd(&s, 2, [point(c), point(p), Default::default()]);
    }
    fn cubic_to(&mut self, s: Resource<PathRep>, c1: Point, c2: Point, p: Point) {
        self.path_cmd(&s, 3, [point(c1), point(c2), point(p)]);
    }
    fn close(&mut self, s: Resource<PathRep>) {
        self.path_cmd(&s, 4, Default::default());
    }
    fn drop(&mut self, s: Resource<PathRep>) -> wasmtime::Result<()> {
        self.table.delete(s)?;
        Ok(())
    }
}

const MAX_PATH_CMDS: usize = 1 << 16;

impl State {
    fn path_cmd(&mut self, s: &Resource<PathRep>, verb: u32, p: [ffi::swr_point; 3]) {
        if let Ok(path) = self.table.get_mut(s) {
            if path.cmds.len() < MAX_PATH_CMDS {
                path.cmds.push(ffi::swr_path_cmd { verb, p });
            }
        }
    }
}

impl draw::HostImage for State {
    fn from_rgba(&mut self, width: u32, height: u32, pixels: Vec<u8>) -> Result<Resource<ImageRep>, String> {
        if width == 0 || height == 0 || pixels.len() as u64 != width as u64 * height as u64 * 4 {
            return Err("pixels must be width * height * 4 bytes".into());
        }
        let Some(f) = self.host.image_from_rgba else {
            return Err("not supported here".into());
        };
        let ctx = self.ctx;
        let px = ffi::swr_bytes { ptr: pixels.as_ptr(), len: pixels.len() };
        let mut cookie = 0u64;
        let (_, err) = self.with_str_out(|out| {
            cookie = unsafe { f(ctx, width, height, px, out) };
            0
        });
        if cookie == 0 {
            return Err(err.unwrap_or_else(|| "failed".into()));
        }
        self.table.push(ImageRep { cookie, width, height }).map_err(|e| e.to_string())
    }

    fn decode(&mut self, data: Vec<u8>) -> Result<Resource<ImageRep>, String> {
        let Some(f) = self.host.image_decode else {
            return Err("not supported here".into());
        };
        let ctx = self.ctx;
        let b = ffi::swr_bytes { ptr: data.as_ptr(), len: data.len() };
        let (mut w, mut h, mut cookie) = (0u32, 0u32, 0u64);
        let (_, err) = self.with_str_out(|out| {
            cookie = unsafe { f(ctx, b, &mut w, &mut h, out) };
            0
        });
        if cookie == 0 {
            return Err(err.unwrap_or_else(|| "could not decode".into()));
        }
        self.table.push(ImageRep { cookie, width: w, height: h }).map_err(|e| e.to_string())
    }

    fn extent(&mut self, s: Resource<ImageRep>) -> Extent {
        self.table
            .get(&s)
            .map(|i| Extent { w: i.width as f32, h: i.height as f32 })
            .unwrap_or(Extent { w: 0.0, h: 0.0 })
    }

    fn pixels(&mut self, s: Resource<ImageRep>) -> Result<Vec<u8>, String> {
        let cookie = self.table.get(&s).map(|i| i.cookie).map_err(|e| e.to_string())?;
        let mut c = draw_call(ffi::DRAW_IMAGE_PIXELS);
        c.image = cookie;
        let mut out = swr_out::Bytes(None);
        self.draw_ex(&c, &mut out)?;
        match out {
            swr_out::Bytes(Some(b)) => Ok(b),
            _ => Err("failed".into()),
        }
    }

    fn decode_later(&mut self, data: Vec<u8>, max_side: u32) -> Result<u32, String> {
        let mut c = draw_call(ffi::DRAW_IMAGE_DECODE_LATER);
        c.data = ffi::swr_bytes { ptr: data.as_ptr(), len: data.len() };
        c.w = max_side;
        let mut ticket = 0u64;
        c.cookie_out = &mut ticket;
        let mut out = swr_out::Str(None);
        self.draw_ex(&c, &mut out)?;
        u32::try_from(ticket).map_err(|_| "failed".to_string())
    }

    fn take_decoded(&mut self, ticket: u32) -> Result<Resource<ImageRep>, String> {
        let mut c = draw_call(ffi::DRAW_IMAGE_TAKE);
        c.image = u64::from(ticket);
        let (mut cookie, mut w, mut h) = (0u64, 0u32, 0u32);
        c.cookie_out = &mut cookie;
        c.w_out = &mut w;
        c.h_out = &mut h;
        let mut out = swr_out::Str(None);
        self.draw_ex(&c, &mut out)?;
        if cookie == 0 {
            return Err("failed".into());
        }
        self.table.push(ImageRep { cookie, width: w, height: h }).map_err(|e| e.to_string())
    }

    fn encode(&mut self, s: Resource<ImageRep>, format: draw::ImageFormat, quality: u8) -> Result<Vec<u8>, String> {
        let cookie = self.table.get(&s).map(|i| i.cookie).map_err(|e| e.to_string())?;
        let mut c = draw_call(ffi::DRAW_IMAGE_ENCODE);
        c.image = cookie;
        c.mode = match format {
            draw::ImageFormat::Png => 0,
            draw::ImageFormat::Jpeg => 1,
            draw::ImageFormat::Webp => 2,
        };
        c.w = quality.clamp(1, 100) as u32;
        let mut out = swr_out::Bytes(None);
        self.draw_ex(&c, &mut out)?;
        match out {
            swr_out::Bytes(Some(b)) => Ok(b),
            _ => Err("failed".into()),
        }
    }

    fn drop(&mut self, s: Resource<ImageRep>) -> wasmtime::Result<()> {
        let img = self.table.delete(s)?;
        cb!(self, image_drop, (), img.cookie);
        Ok(())
    }
}

impl draw::HostCanvas for State {
    fn extent(&mut self, c: Resource<CanvasRep>) -> Extent {
        let k = self.canvas(&c);
        extent(cb!(self, canvas_extent, ffi::swr_extent::default(), k))
    }
    fn save(&mut self, c: Resource<CanvasRep>) {
        let k = self.canvas(&c);
        cb!(self, canvas_save, (), k)
    }
    fn restore(&mut self, c: Resource<CanvasRep>) {
        let k = self.canvas(&c);
        cb!(self, canvas_restore, (), k)
    }
    fn translate(&mut self, c: Resource<CanvasRep>, dx: f32, dy: f32) {
        let k = self.canvas(&c);
        cb!(self, canvas_translate, (), k, dx, dy)
    }
    fn scale(&mut self, c: Resource<CanvasRep>, sx: f32, sy: f32) {
        let k = self.canvas(&c);
        cb!(self, canvas_scale, (), k, sx, sy)
    }
    fn clip(&mut self, c: Resource<CanvasRep>, r: Rect, corners: draw::Radii) {
        let k = self.canvas(&c);
        cb!(self, canvas_clip, (), k, rect(r), radii(corners))
    }
    fn opacity(&mut self, c: Resource<CanvasRep>, alpha: f32) {
        let k = self.canvas(&c);
        cb!(self, canvas_opacity, (), k, alpha)
    }
    fn clear(&mut self, c: Resource<CanvasRep>, color: types::Color) {
        let k = self.canvas(&c);
        cb!(self, canvas_clear, (), k, color)
    }
    fn rect(&mut self, c: Resource<CanvasRep>, r: Rect, corners: draw::Radii, p: draw::Paint) {
        let k = self.canvas(&c);
        cb!(self, canvas_rect, (), k, rect(r), radii(corners), paint(p))
    }
    fn oval(&mut self, c: Resource<CanvasRep>, r: Rect, p: draw::Paint) {
        let k = self.canvas(&c);
        cb!(self, canvas_oval, (), k, rect(r), paint(p))
    }
    fn line(&mut self, c: Resource<CanvasRep>, a: Point, b: Point, p: draw::Paint) {
        let k = self.canvas(&c);
        cb!(self, canvas_line, (), k, point(a), point(b), paint(p))
    }
    fn path(&mut self, c: Resource<CanvasRep>, shape: Resource<PathRep>, p: draw::Paint) {
        let k = self.canvas(&c);
        let Some(f) = self.host.canvas_path else { return };
        if let Ok(path) = self.table.get(&shape) {
            unsafe { f(self.ctx, k, path.cmds.as_ptr(), path.cmds.len(), paint(p)) };
        }
    }
    fn text(&mut self, c: Resource<CanvasRep>, s: String, at: Point, style: draw::TextStyle) {
        let k = self.canvas(&c);
        let st = text_style(&style);
        cb!(self, canvas_text, (), k, borrow(&s), point(at), &st)
    }
    fn icon(&mut self, c: Resource<CanvasRep>, name: String, r: Rect, tint: Option<types::Color>) {
        let k = self.canvas(&c);
        cb!(self, canvas_icon, (), k, borrow(&name), rect(r), tint.is_some() as i32, tint.unwrap_or(0))
    }
    fn image(&mut self, c: Resource<CanvasRep>, img: Resource<ImageRep>, r: Rect, corners: draw::Radii) {
        let k = self.canvas(&c);
        let Ok(cookie) = self.table.get(&img).map(|i| i.cookie) else { return };
        cb!(self, canvas_image, (), k, cookie, rect(r), radii(corners))
    }
    fn shadow(&mut self, c: Resource<CanvasRep>, r: Rect, corners: draw::Radii, elevation: f32) {
        let k = self.canvas(&c);
        cb!(self, canvas_shadow, (), k, rect(r), radii(corners), elevation)
    }
    fn glass(&mut self, c: Resource<CanvasRep>, r: Rect, corners: draw::Radii) {
        let k = self.canvas(&c);
        cb!(self, canvas_glass, (), k, rect(r), radii(corners))
    }
    fn rotate(&mut self, c: Resource<CanvasRep>, degrees: f32) {
        let mut k = draw_call(ffi::DRAW_ROTATE);
        k.canvas = self.canvas(&c);
        k.a = degrees;
        self.draw_ex_quiet(&k);
    }
    fn clip_path(&mut self, c: Resource<CanvasRep>, shape: Resource<PathRep>) {
        let mut k = draw_call(ffi::DRAW_CLIP_PATH);
        k.canvas = self.canvas(&c);
        let Ok(path) = self.table.get(&shape) else { return };
        k.cmds = path.cmds.as_ptr();
        k.n_cmds = path.cmds.len();
        self.draw_ex_quiet(&k);
    }
    fn layer(&mut self, c: Resource<CanvasRep>, bounds: Option<Rect>, alpha: f32, mode: draw::Blend, effects: Vec<draw::Effect>) {
        let mut k = draw_call(ffi::DRAW_LAYER);
        k.canvas = self.canvas(&c);
        if let Some(b) = bounds {
            k.has_r1 = 1;
            k.r1 = rect(b);
        }
        k.a = alpha;
        k.mode = blend_code(mode);
        let mut matrices: Vec<[f32; 20]> = Vec::new();
        let mut fx: Vec<ffi::swr_effect> = Vec::new();
        for e in effects.iter().take(MAX_EFFECTS) {
            let mut x = ffi::swr_effect { kind: 0, a: 0.0, b: 0.0, c: 0.0, color: 0, matrix: std::ptr::null() };
            match e {
                draw::Effect::Blur((sx, sy)) => {
                    x.a = *sx;
                    x.b = *sy;
                }
                draw::Effect::Shadow(d) => {
                    x.kind = 1;
                    x.a = d.dx;
                    x.b = d.dy;
                    x.c = d.blur;
                    x.color = d.color;
                }
                draw::Effect::ColorMatrix(m) => {
                    if m.len() != 20 {
                        continue;
                    }
                    let mut a = [0f32; 20];
                    a.copy_from_slice(m);
                    matrices.push(a);
                    x.kind = 2;
                }
                draw::Effect::Posterize(l) => {
                    x.kind = 3;
                    x.a = *l;
                }
                draw::Effect::Sharpen(v) => {
                    x.kind = 4;
                    x.a = *v;
                }
                draw::Effect::Pixelate(v) => {
                    x.kind = 5;
                    x.a = *v;
                }
            }
            fx.push(x);
        }
        // The matrices' addresses are fixed now (no more pushes).
        let mut mi = 0;
        for x in fx.iter_mut() {
            if x.kind == 2 {
                x.matrix = matrices[mi].as_ptr();
                mi += 1;
            }
        }
        k.effects = fx.as_ptr();
        k.n_effects = fx.len();
        self.draw_ex_quiet(&k);
    }
    fn draw_path(&mut self, c: Resource<CanvasRep>, shape: Resource<PathRep>, p: draw::Pen) {
        let mut k = draw_call(ffi::DRAW_PATH);
        k.canvas = self.canvas(&c);
        let Ok(path) = self.table.get(&shape) else { return };
        k.cmds = path.cmds.as_ptr();
        k.n_cmds = path.cmds.len();
        let mut parts = PenParts { stops: Vec::new(), dash: Vec::new() };
        let pen = pen_of(&p, &mut parts);
        k.pen = &pen;
        self.draw_ex_quiet(&k);
    }
    fn draw_image(&mut self, c: Resource<CanvasRep>, img: Resource<ImageRep>, src: Rect, dst: Rect, alpha: f32, sampling: draw::Sampling) {
        let mut k = draw_call(ffi::DRAW_IMAGE);
        k.canvas = self.canvas(&c);
        let Ok(cookie) = self.table.get(&img).map(|i| i.cookie) else { return };
        k.image = cookie;
        k.r1 = rect(src);
        k.r2 = rect(dst);
        k.a = alpha;
        k.mode = sampling_code(sampling);
        self.draw_ex_quiet(&k);
    }
    fn draw_mesh(
        &mut self,
        c: Resource<CanvasRep>,
        img: Option<Resource<ImageRep>>,
        vertices: Vec<draw::Vertex>,
        indices: Vec<u16>,
        alpha: f32,
        mode: draw::Blend,
        sampling: draw::Sampling,
    ) {
        if vertices.is_empty() || vertices.len() > MAX_VERTICES || indices.len() > MAX_INDICES || indices.len() % 3 != 0 {
            return;
        }
        let mut k = draw_call(ffi::DRAW_MESH);
        k.canvas = self.canvas(&c);
        if let Some(img) = &img {
            let Ok(cookie) = self.table.get(img).map(|i| i.cookie) else { return };
            k.image = cookie;
        }
        let vs: Vec<ffi::swr_vertex> =
            vertices.iter().map(|v| ffi::swr_vertex { x: v.x, y: v.y, u: v.u, v: v.v, color: v.color }).collect();
        k.vertices = vs.as_ptr();
        k.n_vertices = vs.len();
        k.indices = indices.as_ptr();
        k.n_indices = indices.len();
        k.a = alpha;
        k.mode = blend_code(mode);
        k.w = sampling_code(sampling);
        self.draw_ex_quiet(&k);
    }
    fn draw_run(&mut self, c: Resource<CanvasRep>, s: String, at: Point, f: draw::Font, p: draw::Pen) {
        if s.len() > MAX_RUN {
            return;
        }
        let mut k = draw_call(ffi::DRAW_RUN);
        k.canvas = self.canvas(&c);
        k.text = borrow(&s);
        k.r1 = ffi::swr_rect { x: at.x, y: at.y, w: 0.0, h: 0.0 };
        let font = font_of(&f);
        k.font = &font;
        let mut parts = PenParts { stops: Vec::new(), dash: Vec::new() };
        let pen = pen_of(&p, &mut parts);
        k.pen = &pen;
        self.draw_ex_quiet(&k);
    }
    fn begin_scroll_box(
        &mut self,
        c: Resource<CanvasRep>,
        id: String,
        viewport: Rect,
        content_height: f32,
        scroll_y: f32,
        content_hash: u64,
    ) -> bool {
        let mut k = draw_call(ffi::DRAW_SCROLL_BOX_BEGIN);
        k.canvas = self.canvas(&c);
        k.text = borrow(&id);
        k.r1 = rect(viewport);
        k.r2 = ffi::swr_rect { x: 0.0, y: 0.0, w: 0.0, h: content_height };
        k.a = scroll_y;
        k.image = content_hash;
        let mut out = swr_out::Str(None);
        matches!(self.draw_ex(&k, &mut out), Ok(1))
    }
    fn end_scroll_box(&mut self, c: Resource<CanvasRep>) {
        let mut k = draw_call(ffi::DRAW_SCROLL_BOX_END);
        k.canvas = self.canvas(&c);
        self.draw_ex_quiet(&k);
    }
    fn drop(&mut self, c: Resource<CanvasRep>) -> wasmtime::Result<()> {
        // Canvases are lent for one paint call and removed by the runtime after it.
        let _ = self.table.delete(c);
        Ok(())
    }
}


// ---- the extended draw API (swr_draw_call) -------------------------------------------------------

const MAX_STOPS: usize = 64;
const MAX_DASH: usize = 16;
const MAX_EFFECTS: usize = 16;
const MAX_RUN: usize = 16384;
const MAX_VERTICES: usize = 65535;
const MAX_INDICES: usize = 393210;

fn sampling_code(s: draw::Sampling) -> u32 {
    match s {
        draw::Sampling::Nearest => 0,
        draw::Sampling::Linear => 1,
        draw::Sampling::Smooth => 2,
    }
}

fn blend_code(b: draw::Blend) -> u32 {
    use draw::Blend::*;
    match b {
        Normal => 0,
        Multiply => 1,
        Screen => 2,
        Overlay => 3,
        Darken => 4,
        Lighten => 5,
        Plus => 6,
        Source => 7,
        Clear => 8,
        DestIn => 9,
        DestOut => 10,
        SourceIn => 11,
        SourceAtop => 12,
    }
}

/// A pen as the host takes it; the stops and dashes it points at live in `keep`.
struct PenParts {
    stops: Vec<ffi::swr_stop>,
    dash: Vec<f32>,
}
fn pen_of(p: &draw::Pen, keep: &mut PenParts) -> ffi::swr_pen {
    let (kind, color, a, b, radius) = match &p.fill {
        draw::Fill::Solid(c) => (0, *c, Point { x: 0.0, y: 0.0 }, Point { x: 0.0, y: 0.0 }, 0.0),
        draw::Fill::Linear((a, b, stops)) => {
            keep.stops = stops.iter().take(MAX_STOPS).map(|s| ffi::swr_stop { offset: s.offset, color: s.color }).collect();
            (1, 0, *a, *b, 0.0)
        }
        draw::Fill::Radial((c, r, stops)) => {
            keep.stops = stops.iter().take(MAX_STOPS).map(|s| ffi::swr_stop { offset: s.offset, color: s.color }).collect();
            (2, 0, *c, Point { x: 0.0, y: 0.0 }, *r)
        }
    };
    keep.dash = p.dash.iter().take(MAX_DASH).copied().collect();
    ffi::swr_pen {
        kind,
        color,
        a: point(a),
        b: point(b),
        radius,
        stops: keep.stops.as_ptr(),
        n_stops: keep.stops.len(),
        stroke_width: p.stroke_width,
        cap: match p.cap {
            draw::Cap::Butt => 0,
            draw::Cap::Round => 1,
            draw::Cap::Square => 2,
        },
        join: match p.join {
            draw::Join::Miter => 0,
            draw::Join::Round => 1,
            draw::Join::Bevel => 2,
        },
        dash: keep.dash.as_ptr(),
        n_dash: keep.dash.len(),
        dash_offset: p.dash_offset,
        blend: blend_code(p.blend),
        antialias: p.antialias as i32,
    }
}

fn font_of(f: &draw::Font) -> ffi::swr_font {
    ffi::swr_font {
        family: borrow(&f.family),
        size: f.size,
        weight: f.weight as u32,
        width: f.width as u32,
        italic: f.italic as i32,
    }
}

fn draw_call(op: u32) -> ffi::swr_draw_call {
    ffi::swr_draw_call {
        op,
        canvas: 0,
        image: 0,
        cmds: std::ptr::null(),
        n_cmds: 0,
        r1: ffi::swr_rect { x: 0.0, y: 0.0, w: 0.0, h: 0.0 },
        r2: ffi::swr_rect { x: 0.0, y: 0.0, w: 0.0, h: 0.0 },
        has_r1: 0,
        a: 0.0,
        mode: 0,
        w: 0,
        h: 0,
        pen: std::ptr::null(),
        effects: std::ptr::null(),
        n_effects: 0,
        font: std::ptr::null(),
        text: borrow(""),
        cookie_out: std::ptr::null_mut(),
        w_out: std::ptr::null_mut(),
        h_out: std::ptr::null_mut(),
        metrics_out: std::ptr::null_mut(),
        data: ffi::swr_bytes { ptr: std::ptr::null(), len: 0 },
        vertices: std::ptr::null(),
        n_vertices: 0,
        indices: std::ptr::null(),
        n_indices: 0,
    }
}

impl State {
    /// One extended draw call; Err with the host's reason.
    fn draw_ex(&self, call: &ffi::swr_draw_call, out: &mut swr_out) -> Result<i32, String> {
        let Some(f) = self.host.draw_ex else {
            return Err("not supported here".into());
        };
        let mut err = swr_out::Str(None);
        let rc = unsafe { f(self.ctx, call, out, &mut err) };
        if rc < 0 {
            return Err(match err {
                swr_out::Str(Some(s)) => s,
                _ => "failed".into(),
            });
        }
        Ok(rc)
    }
    fn draw_ex_quiet(&self, call: &ffi::swr_draw_call) {
        let mut out = swr_out::Str(None);
        let _ = self.draw_ex(call, &mut out);
    }
}

impl draw::HostRaster for State {
    fn new(&mut self, width: u32, height: u32) -> Resource<RasterRep> {
        let mut c = draw_call(ffi::DRAW_RASTER_NEW);
        c.w = width;
        c.h = height;
        let mut cookie = 0u64;
        c.cookie_out = &mut cookie;
        let mut out = swr_out::Str(None);
        if let Err(why) = self.draw_ex(&c, &mut out) {
            self.host_log(2, &format!("raster {width}x{height}: {why}"));
            cookie = 0;
        }
        self.table.push(RasterRep { cookie }).expect("resource table full")
    }
    fn canvas(&mut self, r: Resource<RasterRep>) -> Resource<CanvasRep> {
        let cookie = self.table.get(&r).map(|r| r.cookie).unwrap_or(0);
        self.table.push(CanvasRep { cookie }).expect("resource table full")
    }
    fn snapshot(&mut self, r: Resource<RasterRep>) -> Result<Resource<ImageRep>, String> {
        let cookie = self.table.get(&r).map(|r| r.cookie).unwrap_or(0);
        if cookie == 0 {
            return Err("no raster (too large, or none could be made)".into());
        }
        let mut c = draw_call(ffi::DRAW_RASTER_SNAPSHOT);
        c.canvas = cookie;
        let (mut img, mut w, mut h) = (0u64, 0u32, 0u32);
        c.cookie_out = &mut img;
        c.w_out = &mut w;
        c.h_out = &mut h;
        let mut out = swr_out::Str(None);
        self.draw_ex(&c, &mut out)?;
        if img == 0 {
            return Err("failed".into());
        }
        self.table.push(ImageRep { cookie: img, width: w, height: h }).map_err(|e| e.to_string())
    }
    fn drop(&mut self, r: Resource<RasterRep>) -> wasmtime::Result<()> {
        let rep = self.table.delete(r)?;
        if rep.cookie != 0 {
            let mut c = draw_call(ffi::DRAW_RASTER_DROP);
            c.canvas = rep.cookie;
            self.draw_ex_quiet(&c);
        }
        Ok(())
    }
}

// ---- controls ------------------------------------------------------------------------------------

// ---- content controls (one control_ex call each; swr.h swr_control_op) --------------------------

/// What a content control passes besides its op: the strings it borrows for the call.
#[derive(Default)]
struct Ctl<'a> {
    op: u32,
    canvas: u64,
    image: u64,
    id: &'a str,
    r: Option<Rect>,
    title: &'a str,
    subtitle: &'a str,
    body: &'a str,
    extra: Option<&'a str>,
    icon: &'a str,
    a: f32,
    b: f32,
    c: f32,
    flags: u32,
    items: Vec<ffi::swr_control_item>,
}

fn item(value: &str, label: Option<&str>, icon: Option<&str>, flag: bool) -> ffi::swr_control_item {
    ffi::swr_control_item { value: borrow(value), label: borrow_opt(label), icon: borrow_opt(icon), flag: i32::from(flag) }
}

impl State {
    fn image_cookie(&self, img: &Option<Resource<ImageRep>>) -> u64 {
        img.as_ref().and_then(|i| self.table.get(i).ok().map(|i| i.cookie)).unwrap_or(0)
    }

    /// Runs one control_ex call; the value it wrote (heights, ease), else `dflt`.
    fn ctl(&mut self, k: Ctl<'_>, dflt: f32) -> f32 {
        let Some(f) = self.host.control_ex else { return dflt };
        let mut out = dflt;
        let call = ffi::swr_control_call {
            op: k.op,
            canvas: k.canvas,
            image: k.image,
            id: borrow(k.id),
            r: rect(k.r.unwrap_or(Rect { x: 0.0, y: 0.0, w: 0.0, h: 0.0 })),
            title: borrow(k.title),
            subtitle: borrow(k.subtitle),
            body: borrow(k.body),
            extra: borrow_opt(k.extra),
            icon: borrow(k.icon),
            a: k.a,
            b: k.b,
            c: k.c,
            flags: k.flags,
            items: k.items.as_ptr(),
            n_items: k.items.len(),
            value_out: &mut out,
        };
        let rc = unsafe { f(self.ctx, &call) };
        if rc < 0 { dflt } else { out }
    }

    fn row_ctl<'a>(&self, op: u32, c: u64, id: &'a str, r: Rect, image: u64, spec: &'a controls::RowSpec) -> Ctl<'a> {
        Ctl {
            op,
            canvas: c,
            image,
            id,
            r: Some(r),
            title: &spec.title,
            subtitle: &spec.meta,
            body: &spec.body,
            icon: &spec.placeholder,
            a: spec.art_width,
            b: spec.art_height,
            c: spec.body_lines.min(20) as f32,
            flags: u32::from(spec.dimmed) | (u32::from(spec.selected) << 1),
            items: spec.actions.iter().map(|a| item(&a.value, a.tip.as_deref(), Some(&a.icon), a.filled)).collect(),
            ..Default::default()
        }
    }
}

impl controls::Host for State {
    fn button(
        &mut self,
        c: Resource<CanvasRep>,
        id: String,
        r: Rect,
        label: String,
        icon: Option<String>,
        kind: controls::Emphasis,
    ) {
        let k = self.canvas(&c);
        let e = match kind {
            controls::Emphasis::Filled => 0,
            controls::Emphasis::Tonal => 1,
            controls::Emphasis::Outlined => 2,
            controls::Emphasis::Text => 3,
        };
        cb!(self, control_button, (), k, borrow(&id), rect(r), borrow(&label), borrow_opt(icon.as_deref()), e)
    }
    fn icon_button(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, icon: String) {
        let k = self.canvas(&c);
        cb!(self, control_icon_button, (), k, borrow(&id), rect(r), borrow(&icon))
    }
    fn toggle(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, on: bool) {
        let k = self.canvas(&c);
        cb!(self, control_toggle, (), k, borrow(&id), rect(r), on as i32)
    }
    fn slider(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, v: f32, min: f32, max: f32) {
        let k = self.canvas(&c);
        cb!(self, control_slider, (), k, borrow(&id), rect(r), v, min, max)
    }
    fn text_field(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, text: String, placeholder: String) {
        let k = self.canvas(&c);
        cb!(self, control_text_field, (), k, borrow(&id), rect(r), borrow(&text), borrow(&placeholder))
    }
    fn text_area(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, text: String, placeholder: String) {
        let k = self.canvas(&c);
        cb!(self, control_text_area, (), k, borrow(&id), rect(r), borrow(&text), borrow(&placeholder))
    }
    fn focus(&mut self, id: String) {
        cb!(self, control_focus, (), borrow(&id), 0, 0, 0)
    }
    fn tip(&mut self, c: Resource<CanvasRep>, id: String, text: String, side: controls::TipSide) {
        if id.len() > 256 || text.len() > 1024 || id.contains('\u{1f}') {
            return;
        }
        let packed = format!("{id}\u{1f}{text}");
        let mut k = draw_call(ffi::DRAW_TIP);
        k.canvas = self.canvas(&c);
        k.text = borrow(&packed);
        k.mode = match side {
            controls::TipSide::Above => 0,
            controls::TipSide::Below => 1,
            controls::TipSide::Right => 2,
            controls::TipSide::Left => 3,
        };
        self.draw_ex_quiet(&k);
    }
    fn select(&mut self, id: String, start: u32, end: u32) {
        cb!(self, control_focus, (), borrow(&id), 1, start, end)
    }
    fn list_row(
        &mut self,
        c: Resource<CanvasRep>,
        id: String,
        r: Rect,
        title: String,
        subtitle: Option<String>,
        icon: Option<String>,
    ) {
        let k = self.canvas(&c);
        cb!(
            self,
            control_list_row,
            (),
            k,
            borrow(&id),
            rect(r),
            borrow(&title),
            borrow_opt(subtitle.as_deref()),
            borrow_opt(icon.as_deref())
        )
    }
    fn nav_row(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, title: String, icon: Option<String>, selected: bool) {
        let k = self.canvas(&c);
        cb!(self, control_nav_row, (), k, borrow(&id), rect(r), borrow(&title), borrow_opt(icon.as_deref()), i32::from(selected))
    }
    fn chip(
        &mut self,
        c: Resource<CanvasRep>,
        id: String,
        r: Rect,
        label: String,
        icon: Option<String>,
        selected: bool,
    ) {
        let k = self.canvas(&c);
        cb!(
            self,
            control_chip,
            (),
            k,
            borrow(&id),
            rect(r),
            borrow(&label),
            borrow_opt(icon.as_deref()),
            i32::from(selected)
        )
    }
    fn segmented(
        &mut self,
        c: Resource<CanvasRep>,
        id: String,
        r: Rect,
        options: Vec<controls::Segment>,
        value: String,
    ) {
        let k = self.canvas(&c);
        let segs: Vec<ffi::swr_segment> = options
            .iter()
            .map(|o| ffi::swr_segment {
                value: borrow(&o.value),
                label: borrow(&o.label),
                icon: borrow_opt(o.icon.as_deref()),
            })
            .collect();
        cb!(self, control_segmented, (), k, borrow(&id), rect(r), segs.as_ptr(), segs.len(), borrow(&value))
    }
    fn search_field(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, text: String, placeholder: String) {
        let k = self.canvas(&c);
        cb!(self, control_search_field, (), k, borrow(&id), rect(r), borrow(&text), borrow(&placeholder))
    }
    fn play_button(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, playing: bool, loading: bool) {
        let k = self.canvas(&c);
        cb!(self, control_play_button, (), k, borrow(&id), rect(r), i32::from(playing), i32::from(loading))
    }
    fn scroll_bar(
        &mut self,
        c: Resource<CanvasRep>,
        id: String,
        r: Rect,
        offset: f32,
        content: f32,
        viewport: f32,
        horizontal: bool,
    ) {
        let k = self.canvas(&c);
        cb!(
            self,
            control_scroll_bar,
            (),
            k,
            borrow(&id),
            rect(r),
            offset,
            content,
            viewport,
            i32::from(horizontal)
        )
    }
    fn menu_card(&mut self, c: Resource<CanvasRep>, id: String, r: Rect) {
        let k = self.canvas(&c);
        cb!(self, control_menu_card, (), k, borrow(&id), rect(r))
    }
    fn menu_row(
        &mut self,
        c: Resource<CanvasRep>,
        id: String,
        r: Rect,
        label: String,
        icon: Option<String>,
        shortcut: Option<String>,
        checked: bool,
        destructive: bool,
    ) {
        let k = self.canvas(&c);
        cb!(
            self,
            control_menu_row,
            (),
            k,
            borrow(&id),
            rect(r),
            borrow(&label),
            borrow_opt(icon.as_deref()),
            borrow_opt(shortcut.as_deref()),
            i32::from(checked),
            i32::from(destructive)
        )
    }
    fn media_tile(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, art: Option<Resource<ImageRep>>, spec: controls::TileSpec) {
        self.media_tile_selectable(c, id, r, art, spec, false);
    }
    fn media_tile_selectable(
        &mut self,
        c: Resource<CanvasRep>,
        id: String,
        r: Rect,
        art: Option<Resource<ImageRep>>,
        spec: controls::TileSpec,
        selected: bool,
    ) {
        let k = Ctl {
            op: ffi::CONTROL_MEDIA_TILE,
            canvas: self.canvas(&c),
            image: self.image_cookie(&art),
            id: &id,
            r: Some(r),
            title: &spec.title,
            subtitle: &spec.subtitle,
            icon: &spec.placeholder,
            a: spec.aspect,
            b: spec.progress.unwrap_or(-1.0),
            flags: u32::from(spec.round)
                | (u32::from(spec.menu) << 1)
                | (u32::from(spec.loading) << 2)
                | (u32::from(!spec.enabled) << 3)
                | (u32::from(selected) << 4),
            items: spec.badges.iter().map(|b| item("", None, Some(&b.icon), b.accent)).collect(),
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn seek_slider(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, position_s: f32, duration_s: f32) {
        let k = Ctl {
            op: ffi::CONTROL_SEEK_SLIDER,
            canvas: self.canvas(&c),
            id: &id,
            r: Some(r),
            a: position_s,
            b: duration_s,
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn toast(&mut self, c: Resource<CanvasRep>, r: Rect, message: String, icon: Option<String>, kind: controls::ToastKind) {
        let k = Ctl {
            op: ffi::CONTROL_TOAST,
            canvas: self.canvas(&c),
            r: Some(r),
            title: &message,
            icon: icon.as_deref().unwrap_or(""),
            flags: match kind {
                controls::ToastKind::Info => 0,
                controls::ToastKind::Warning => 1,
                controls::ToastKind::Error => 2,
            },
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn drag_text(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, text: String) {
        let k = Ctl { op: ffi::CONTROL_DRAG_TEXT, canvas: self.canvas(&c), id: &id, r: Some(r), body: &text, ..Default::default() };
        self.ctl(k, 0.0);
    }
    fn drop_text(&mut self, c: Resource<CanvasRep>, id: String, r: Rect) -> bool {
        let k = Ctl { op: ffi::CONTROL_DROP_TEXT, canvas: self.canvas(&c), id: &id, r: Some(r), ..Default::default() };
        self.ctl(k, 0.0) > 0.0
    }
    fn region(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, spec: controls::RegionSpec) {
        let k = Ctl {
            op: ffi::CONTROL_REGION,
            canvas: self.canvas(&c),
            id: &id,
            r: Some(r),
            title: &spec.name,
            subtitle: &spec.description,
            flags: spec.kind as u32
                | (u32::from(spec.selected) << 8)
                | (u32::from(!spec.enabled) << 9)
                | (u32::from(spec.opens_menu) << 10)
                | (u32::from(spec.has_menu) << 11),
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn begin_group(&mut self, c: Resource<CanvasRep>, id: String, kind: controls::GroupKind, name: String) {
        let k = Ctl { op: ffi::CONTROL_GROUP, canvas: self.canvas(&c), id: &id, title: &name, flags: kind as u32, ..Default::default() };
        self.ctl(k, 0.0);
    }
    fn end_group(&mut self, c: Resource<CanvasRep>) {
        let k = Ctl { op: ffi::CONTROL_GROUP_END, canvas: self.canvas(&c), ..Default::default() };
        self.ctl(k, 0.0);
    }
    fn name_control(&mut self, c: Resource<CanvasRep>, id: String, name: String, says: String) {
        let k = Ctl { op: ffi::CONTROL_NAME, canvas: self.canvas(&c), id: &id, title: &name, subtitle: &says, ..Default::default() };
        self.ctl(k, 0.0);
    }
    fn text_input(&mut self, c: Resource<CanvasRep>, r: Rect, secret: bool) {
        let k = Ctl { op: ffi::CONTROL_TEXT_INPUT, canvas: self.canvas(&c), r: Some(r), flags: u32::from(secret), ..Default::default() };
        self.ctl(k, 0.0);
    }
    fn media_tile_height(&mut self, c: Resource<CanvasRep>, width: f32, aspect: f32) -> f32 {
        let k = Ctl {
            op: ffi::CONTROL_TILE_HEIGHT,
            canvas: self.canvas(&c),
            r: Some(Rect { x: 0.0, y: 0.0, w: width, h: 0.0 }),
            a: aspect,
            ..Default::default()
        };
        self.ctl(k, width * aspect + 80.0)
    }
    fn art(&mut self, c: Resource<CanvasRep>, r: Rect, img: Option<Resource<ImageRep>>, placeholder: String, radius: f32, round: bool) {
        let k = Ctl {
            op: ffi::CONTROL_ART,
            canvas: self.canvas(&c),
            image: self.image_cookie(&img),
            r: Some(r),
            icon: &placeholder,
            a: radius,
            flags: u32::from(round),
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn shelf_header(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, spec: controls::ShelfSpec) {
        let k = Ctl {
            op: ffi::CONTROL_SHELF_HEADER,
            canvas: self.canvas(&c),
            id: &id,
            r: Some(r),
            title: &spec.title,
            subtitle: spec.subtitle.as_deref().unwrap_or(""),
            extra: spec.action.as_deref(),
            flags: u32::from(spec.paging) | (u32::from(spec.can_back) << 1) | (u32::from(spec.can_forward) << 2),
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn hero_banner(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, art: Option<Resource<ImageRep>>, spec: controls::HeroSpec) {
        let k = Ctl {
            op: ffi::CONTROL_HERO,
            canvas: self.canvas(&c),
            image: self.image_cookie(&art),
            id: &id,
            r: Some(r),
            title: &spec.title,
            subtitle: &spec.meta,
            body: &spec.body,
            extra: Some(&spec.eyebrow),
            items: spec.actions.iter().map(|a| item(&a.value, Some(&a.label), a.icon.as_deref(), false)).collect(),
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn backdrop(&mut self, c: Resource<CanvasRep>, r: Rect, art: Option<Resource<ImageRep>>, opacity: f32) {
        let k = Ctl {
            op: ffi::CONTROL_BACKDROP,
            canvas: self.canvas(&c),
            image: self.image_cookie(&art),
            r: Some(r),
            a: opacity,
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn rating(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, value: f32, editable: bool) {
        let k = Ctl {
            op: ffi::CONTROL_RATING,
            canvas: self.canvas(&c),
            id: &id,
            r: Some(r),
            a: value,
            flags: u32::from(editable),
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn progress_bar(&mut self, c: Resource<CanvasRep>, r: Rect, value: f32) {
        let k = Ctl { op: ffi::CONTROL_PROGRESS, canvas: self.canvas(&c), r: Some(r), a: value, ..Default::default() };
        self.ctl(k, 0.0);
    }
    fn media_row(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, art: Option<Resource<ImageRep>>, spec: controls::RowSpec) {
        let (cv, img) = (self.canvas(&c), self.image_cookie(&art));
        let k = self.row_ctl(ffi::CONTROL_MEDIA_ROW, cv, &id, r, img, &spec);
        self.ctl(k, 0.0);
    }
    fn media_row_height(&mut self, c: Resource<CanvasRep>, width: f32, spec: controls::RowSpec) -> f32 {
        let cv = self.canvas(&c);
        let k = self.row_ctl(ffi::CONTROL_ROW_HEIGHT, cv, "", Rect { x: 0.0, y: 0.0, w: width, h: 0.0 }, 0, &spec);
        self.ctl(k, spec.art_height.max(56.0) + 20.0)
    }
    fn disclosure(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, spec: controls::DisclosureSpec) {
        let k = Ctl {
            op: ffi::CONTROL_DISCLOSURE,
            canvas: self.canvas(&c),
            id: &id,
            r: Some(r),
            title: &spec.title,
            subtitle: &spec.subtitle,
            a: spec.progress.unwrap_or(-1.0),
            flags: u32::from(spec.expanded),
            items: spec.actions.iter().map(|a| item(&a.value, a.tip.as_deref(), Some(&a.icon), a.filled)).collect(),
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn page_state(&mut self, c: Resource<CanvasRep>, id: String, r: Rect, spec: controls::PageStateSpec) {
        let k = Ctl {
            op: ffi::CONTROL_PAGE_STATE,
            canvas: self.canvas(&c),
            id: &id,
            r: Some(r),
            icon: &spec.icon,
            title: &spec.title,
            subtitle: &spec.message,
            extra: spec.action.as_deref(),
            flags: u32::from(spec.loading),
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn skeleton(&mut self, c: Resource<CanvasRep>, r: Rect, radius: f32) {
        let k = Ctl { op: ffi::CONTROL_SKELETON, canvas: self.canvas(&c), r: Some(r), a: radius, ..Default::default() };
        self.ctl(k, 0.0);
    }
    fn card(&mut self, c: Resource<CanvasRep>, r: Rect) {
        let k = Ctl { op: ffi::CONTROL_CARD, canvas: self.canvas(&c), r: Some(r), ..Default::default() };
        self.ctl(k, 0.0);
    }
    fn styled_icon_button(
        &mut self,
        c: Resource<CanvasRep>,
        id: String,
        r: Rect,
        icon: String,
        kind: controls::Emphasis,
        selected: bool,
        tip: Option<String>,
    ) {
        let look = match kind {
            controls::Emphasis::Filled => 0,
            controls::Emphasis::Tonal => 1,
            controls::Emphasis::Outlined => 2,
            controls::Emphasis::Text => 3,
        };
        let k = Ctl {
            op: ffi::CONTROL_ICON_BUTTON,
            canvas: self.canvas(&c),
            id: &id,
            r: Some(r),
            icon: &icon,
            title: tip.as_deref().unwrap_or(""),
            flags: look | (u32::from(selected) << 4),
            ..Default::default()
        };
        self.ctl(k, 0.0);
    }
    fn chip_width(&mut self, c: Resource<CanvasRep>, label: String, icon: Option<String>, selected: bool) -> f32 {
        let k = Ctl {
            op: ffi::CONTROL_CHIP_WIDTH,
            canvas: self.canvas(&c),
            title: &label,
            icon: icon.as_deref().unwrap_or(""),
            flags: u32::from(selected),
            ..Default::default()
        };
        self.ctl(k, 32.0 + label.len() as f32 * 7.5)
    }
    fn segmented_width(&mut self, c: Resource<CanvasRep>, options: Vec<controls::Segment>) -> f32 {
        let k = Ctl {
            op: ffi::CONTROL_SEGMENTED_WIDTH,
            canvas: self.canvas(&c),
            items: options.iter().map(|o| item(&o.value, Some(&o.label), o.icon.as_deref(), false)).collect(),
            ..Default::default()
        };
        let guess = options.iter().map(|o| 32.0 + o.label.len() as f32 * 7.5).sum();
        self.ctl(k, guess)
    }
    fn ease(&mut self, c: Resource<CanvasRep>, key: String, target: f32, how: controls::Curve) -> f32 {
        if key.len() > 128 || !target.is_finite() {
            return target;
        }
        let k = Ctl {
            op: ffi::CONTROL_EASE,
            canvas: self.canvas(&c),
            id: &key,
            a: target,
            flags: match how {
                controls::Curve::Standard => 0,
                controls::Curve::Quick => 1,
                controls::Curve::Emphasized => 2,
                controls::Curve::Fade => 3,
                controls::Curve::Snap => 4,
            },
            ..Default::default()
        };
        self.ctl(k, target)
    }
}

// ---- bar-widget-host -----------------------------------------------------------------------------

impl bar_widget_host::Host for State {
    fn refresh_face(&mut self, widget_id: String) {
        cb!(self, refresh_face, (), borrow(&widget_id))
    }
    fn publish(&mut self, widget_id: String, data: Vec<(String, String)>) {
        let Some(f) = self.host.bar_widget_publish else { return };
        let mut b = Vec::new();
        pack_pairs(&mut b, &data);
        unsafe { f(self.ctx, borrow(&widget_id), ffi::swr_bytes { ptr: b.as_ptr(), len: b.len() }) }
    }
}

/// A snapshot's pairs as the C side reads them, capped here (32 pairs, keys 1-32 bytes, values 256):
/// the host checks the rest.
fn pack_pairs(b: &mut Vec<u8>, data: &[(String, String)]) {
    let kept: Vec<_> = data.iter().filter(|(k, v)| !k.is_empty() && k.len() <= 32 && v.len() <= 256).take(32).collect();
    b.extend_from_slice(&(kept.len() as u32).to_ne_bytes());
    for (k, v) in kept {
        pack_text(b, k);
        pack_text(b, v);
    }
}

fn pack_text(b: &mut Vec<u8>, s: &str) {
    b.extend_from_slice(&(s.len() as u32).to_ne_bytes());
    b.extend_from_slice(s.as_bytes());
}

fn pairs_at(b: &[u8], at: &mut usize) -> Vec<(String, String)> {
    let n = u32_at(b, *at).unwrap_or(0).min(32) as usize;
    *at += 4;
    let mut data = Vec::with_capacity(n);
    for _ in 0..n {
        let k = text_at(b, at);
        let v = text_at(b, at);
        data.push((k, v));
    }
    data
}

// ---- feeds (shell) -----------------------------------------------------------------------------

impl feeds::Host for State {
    fn publish(&mut self, kind: String, data: Vec<(String, String)>) {
        let Some(f) = self.host.feeds else { return };
        if kind.is_empty() || kind.len() > 32 {
            return;
        }
        let mut b = Vec::new();
        pack_text(&mut b, &kind);
        pack_pairs(&mut b, &data);
        let mut out = swr_out::Bytes(None);
        unsafe { f(self.ctx, ffi::FEEDS_PUBLISH, ffi::swr_bytes { ptr: b.as_ptr(), len: b.len() }, &mut out) };
    }
    fn read(&mut self) -> Vec<feeds::Feed> {
        if !self.can(ffi::PERM_FEEDS_READ) {
            return Vec::new();
        }
        let Some(f) = self.host.feeds else { return Vec::new() };
        let mut out = swr_out::Bytes(None);
        let none = ffi::swr_bytes { ptr: std::ptr::null(), len: 0 };
        if unsafe { f(self.ctx, ffi::FEEDS_READ, none, &mut out) } < 0 {
            return Vec::new();
        }
        let swr_out::Bytes(Some(b)) = out else { return Vec::new() };
        let mut all = Vec::new();
        let mut at = 0;
        while at < b.len() {
            let source = text_at(&b, &mut at);
            let name = text_at(&b, &mut at);
            let kind = text_at(&b, &mut at);
            let Some(t) = b.get(at..at + 8) else { break };
            let published = i64::from_ne_bytes(t.try_into().unwrap());
            at += 8;
            let data = pairs_at(&b, &mut at);
            all.push(feeds::Feed { source, name, kind, published, data });
        }
        all
    }
}

// ---- system (shell) ----------------------------------------------------------------------------

impl State {
    /// One system op: what the host returned and the bytes it wrote; None when it isn't there or refused.
    fn system_op(&self, op: u32, input: &[u8]) -> Option<(i32, Vec<u8>)> {
        let f = self.host.system?;
        let mut out = swr_out::Bytes(None);
        let rc = unsafe { f(self.ctx, op, ffi::swr_bytes { ptr: input.as_ptr(), len: input.len() }, &mut out) };
        if rc < 0 {
            return None;
        }
        match out {
            swr_out::Bytes(b) => Some((rc, b.unwrap_or_default())),
            _ => Some((rc, Vec::new())),
        }
    }
}

impl system::Host for State {
    fn read(&mut self, part: String) -> Vec<system::Item> {
        // Which of them this part needs is the host's to say.
        let any = [ffi::PERM_SYSTEM_READ, ffi::PERM_MEDIA_READ, ffi::PERM_CALENDAR_READ, ffi::PERM_APPS_READ, ffi::PERM_APPS_CONTROL, ffi::PERM_NOTES_READ];
        if !any.iter().any(|p| self.can(*p)) || part.len() > 32 {
            return Vec::new();
        }
        let Some((_, b)) = self.system_op(ffi::SYSTEM_READ, part.as_bytes()) else { return Vec::new() };
        let mut all = Vec::new();
        let mut at = 0;
        while at < b.len() {
            let id = text_at(&b, &mut at);
            all.push(system::Item { id, fields: pairs_at(&b, &mut at) });
        }
        all
    }
    fn cover(&mut self, player: String) -> Option<Resource<ImageRep>> {
        if !(self.can(ffi::PERM_MEDIA_READ) || self.can(ffi::PERM_NOTES_READ)) || player.len() > 64 {
            return None;
        }
        let (_, b) = self.system_op(ffi::SYSTEM_COVER, player.as_bytes())?;
        let cookie = u64::from_ne_bytes(b.get(0..8)?.try_into().ok()?);
        let (width, height) = (u32_at(&b, 8)?, u32_at(&b, 12)?);
        self.table.push(ImageRep { cookie, width, height }).ok()
    }
    fn act(&mut self, action: String, target: String, value: f64) -> bool {
        if !(self.can(ffi::PERM_SYSTEM_CONTROL) || self.can(ffi::PERM_APPS_CONTROL)) || action.len() > 32 || target.len() > 64 || !value.is_finite() {
            return false;
        }
        let mut b = value.to_ne_bytes().to_vec();
        pack_text(&mut b, &action);
        pack_text(&mut b, &target);
        self.system_op(ffi::SYSTEM_ACT, &b).is_some_and(|(rc, _)| rc > 0)
    }
}

// ---- bar-layout (shell) ------------------------------------------------------------------------

impl State {
    /// One bar-layout op: the bytes the host wrote (SLOTS, SCROLL), None when it refused.
    fn bar_layout_op(&self, s: &Resource<SurfaceRep>, op: u32, input: &[u8]) -> Option<Vec<u8>> {
        let f = self.host.bar_layout?;
        let c = self.surface(s);
        let mut out = swr_out::Bytes(None);
        let rc = unsafe { f(self.ctx, c, op, ffi::swr_bytes { ptr: input.as_ptr(), len: input.len() }, &mut out) };
        if rc < 0 {
            return None;
        }
        match out {
            swr_out::Bytes(b) => Some(b.unwrap_or_default()),
            _ => Some(Vec::new()),
        }
    }
}

/// A u32-length-prefixed string at `at`, moving past it ("" when short).
fn text_at(b: &[u8], at: &mut usize) -> String {
    let n = u32_at(b, *at).unwrap_or(0) as usize;
    *at += 4;
    let v = b.get(*at..*at + n).map(|v| String::from_utf8_lossy(v).into_owned()).unwrap_or_default();
    *at += n;
    v
}

fn u32_at(b: &[u8], at: usize) -> Option<u32> {
    b.get(at..at + 4).map(|v| u32::from_ne_bytes(v.try_into().unwrap()))
}

impl bar_layout::Host for State {
    fn slots(&mut self, bar: Resource<SurfaceRep>) -> Vec<bar_layout::Slot> {
        let Some(b) = self.bar_layout_op(&bar, ffi::BAR_LAYOUT_SLOTS, &[]) else {
            return Vec::new();
        };
        let mut out = Vec::new();
        let mut at = 0;
        while at + 16 <= b.len() {
            let handle = u32_at(&b, at).unwrap_or(0);
            let kind = match b[at + 4] {
                0 => bar_layout::SlotKind::Start,
                1 => bar_layout::SlotKind::App,
                2 => bar_layout::SlotKind::Status,
                3 => bar_layout::SlotKind::Shortcut,
                4 => bar_layout::SlotKind::Clock,
                _ => bar_layout::SlotKind::Notifications,
            };
            let flags = b[at + 5];
            let group = u32_at(&b, at + 8).unwrap_or(0);
            let n = u32_at(&b, at + 12).unwrap_or(0) as usize;
            at += 16;
            let status = b.get(at..at + n).map(|v| String::from_utf8_lossy(v).into_owned()).unwrap_or_default();
            at += n;
            // Then two more length-prefixed strings: the app id and title (a bar's with desktop.read only).
            // Then the app id, title, widget and its data (a confined bar's only; else empty).
            let app_id = text_at(&b, &mut at);
            let title = text_at(&b, &mut at);
            let widget = text_at(&b, &mut at);
            let data = pairs_at(&b, &mut at);
            out.push(bar_layout::Slot {
                handle,
                kind,
                group,
                pinned: flags & 1 != 0,
                running: flags & 2 != 0,
                focused: flags & 4 != 0,
                minimized: flags & 8 != 0,
                status,
                app_id,
                title,
                widget,
                data,
            });
        }
        out
    }
    fn place(&mut self, bar: Resource<SurfaceRep>, flow: bar_layout::Flow, placements: Vec<bar_layout::Placement>) {
        let mut b = Vec::with_capacity(24 + placements.len() * 32);
        b.push(match flow.axis {
            bar_layout::Axis::Horizontal => 0,
            bar_layout::Axis::Vertical => 1,
        });
        b.push(flow.scroll as u8);
        b.extend_from_slice(&[0, 0]);
        for v in [flow.scroll_area.x, flow.scroll_area.y, flow.scroll_area.w, flow.scroll_area.h] {
            b.extend_from_slice(&v.to_ne_bytes());
        }
        let n = placements.len().min(4096);
        b.extend_from_slice(&(n as u32).to_ne_bytes());
        for p in placements.iter().take(n) {
            b.extend_from_slice(&p.handle.to_ne_bytes());
            for v in [p.rect.x, p.rect.y, p.rect.w, p.rect.h, p.icon_size, p.opacity] {
                b.extend_from_slice(&v.to_ne_bytes());
            }
            b.extend_from_slice(&(p.scrolls as u32).to_ne_bytes());
        }
        self.bar_layout_op(&bar, ffi::BAR_LAYOUT_PLACE, &b);
    }
    fn painting(&mut self, bar: Resource<SurfaceRep>) -> bar_layout::FrameKind {
        match self.bar_layout_op(&bar, ffi::BAR_LAYOUT_PAINTING, &[]).and_then(|b| u32_at(&b, 0)) {
            Some(1) => bar_layout::FrameKind::Launcher,
            Some(2) => bar_layout::FrameKind::Popout,
            Some(3) => bar_layout::FrameKind::Card,
            _ => bar_layout::FrameKind::Bar,
        }
    }
    fn draws_content(&mut self, bar: Resource<SurfaceRep>) -> bool {
        self.bar_layout_op(&bar, ffi::BAR_LAYOUT_DRAWS, &[]).and_then(|b| u32_at(&b, 0)) == Some(1)
    }
    fn looks(&mut self, bar: Resource<SurfaceRep>) -> Vec<bar_layout::Look> {
        let b = self.bar_layout_op(&bar, ffi::BAR_LAYOUT_LOOKS, &[]).unwrap_or_default();
        let mut out = Vec::new();
        let mut at = 0;
        while at + 20 <= b.len() {
            let handle = u32_at(&b, at).unwrap_or(0);
            let flags = u32_at(&b, at + 4).unwrap_or(0);
            let color = u32_at(&b, at + 8).unwrap_or(0);
            at += 12;
            let icon = text_at(&b, &mut at);
            let label = text_at(&b, &mut at);
            out.push(bar_layout::Look {
                handle,
                icon,
                label,
                color: (flags & 16 != 0).then_some(color),
                hovered: flags & 1 != 0,
                pressed: flags & 2 != 0,
                open: flags & 4 != 0,
                active: flags & 8 != 0,
            });
        }
        out
    }
    fn draw_slot(&mut self, bar: Resource<SurfaceRep>, c: Resource<CanvasRep>, handle: u32, r: Rect, tint: Option<u32>) {
        let mut b = Vec::with_capacity(36);
        b.extend_from_slice(&self.canvas(&c).to_ne_bytes());
        b.extend_from_slice(&handle.to_ne_bytes());
        for v in [r.x, r.y, r.w, r.h] {
            b.extend_from_slice(&v.to_ne_bytes());
        }
        b.extend_from_slice(&(tint.is_some() as u32).to_ne_bytes());
        b.extend_from_slice(&tint.unwrap_or(0).to_ne_bytes());
        self.bar_layout_op(&bar, ffi::BAR_LAYOUT_DRAW, &b);
    }
    fn workspaces(&mut self, bar: Resource<SurfaceRep>) -> Vec<bar_layout::Workspace> {
        let b = self.bar_layout_op(&bar, ffi::BAR_LAYOUT_WORKSPACES, &[]).unwrap_or_default();
        b.chunks_exact(12)
            .map(|w| {
                let v = |i: usize| u32_at(w, i * 4).unwrap_or(0);
                bar_layout::Workspace { group: v(0), number: v(1), active: v(2) != 0 }
            })
            .collect()
    }
    fn tray_icons(&mut self, bar: Resource<SurfaceRep>) -> Vec<bar_layout::TrayIcon> {
        let b = self.bar_layout_op(&bar, ffi::BAR_LAYOUT_TRAY, &[]).unwrap_or_default();
        b.chunks_exact(8)
            .map(|t| bar_layout::TrayIcon { handle: u32_at(t, 0).unwrap_or(0), attention: u32_at(t, 4).unwrap_or(0) & 1 != 0 })
            .collect()
    }
    fn menus(&mut self, bar: Resource<SurfaceRep>) -> Vec<bar_layout::MenuTitle> {
        let b = self.bar_layout_op(&bar, ffi::BAR_LAYOUT_MENUS, &[]).unwrap_or_default();
        let mut out = Vec::new();
        let mut at = 0;
        while let (Some(handle), Some(kind), Some(flags), Some(n)) = (u32_at(&b, at), u32_at(&b, at + 4), u32_at(&b, at + 8), u32_at(&b, at + 12)) {
            let Some(label) = b.get(at + 16..at + 16 + n as usize) else { break };
            at += 16 + n as usize;
            out.push(bar_layout::MenuTitle {
                handle,
                kind: match kind {
                    0 => bar_layout::MenuKind::App,
                    1 => bar_layout::MenuKind::Menu,
                    _ => bar_layout::MenuKind::More,
                },
                label: String::from_utf8_lossy(label).into_owned(),
                hovered: flags & 1 != 0,
                pressed: flags & 2 != 0,
                open: flags & 4 != 0,
            });
        }
        out
    }
    fn fit_popout(&mut self, popout: Resource<SurfaceRep>, width: f32, height: f32) -> bool {
        let size = [width.to_ne_bytes(), height.to_ne_bytes()].concat();
        width.is_finite() && height.is_finite() && self.bar_layout_op(&popout, ffi::BAR_LAYOUT_FIT, &size).is_some()
    }
    fn scroll_offset(&mut self, bar: Resource<SurfaceRep>) -> f32 {
        self.bar_layout_op(&bar, ffi::BAR_LAYOUT_SCROLL, &[])
            .and_then(|b| b.get(0..4).map(|v| f32::from_ne_bytes(v.try_into().unwrap())))
            .unwrap_or(0.0)
    }
}

// ---- window-motion (shell): bar-layout's ops -----------------------------------------------------

fn look_bytes(which: u32, look: Option<window_motion::GlassLook>, tint: f32) -> Vec<u8> {
    let mut b = Vec::with_capacity(44);
    b.extend_from_slice(&which.to_ne_bytes());
    b.extend_from_slice(&u32::from(look.is_some()).to_ne_bytes());
    let v = look.map_or([0.0; 8], |l| [l.band, l.bend, l.curve, l.split, l.light, l.blur, l.brightness, l.saturation]);
    for f in v.into_iter().chain([tint]) {
        b.extend_from_slice(&f.to_ne_bytes());
    }
    b
}

impl window_motion::Host for State {
    fn flying(&mut self, bar: Resource<SurfaceRep>) -> Option<window_motion::Flight> {
        let b = self.bar_layout_op(&bar, ffi::BAR_LAYOUT_FLIGHT, &[])?;
        let window = u64::from_ne_bytes(b.get(0..8)?.try_into().unwrap());
        let flags = u32_at(&b, 8)?;
        let f = |i: usize| u32_at(&b, 12 + i * 4).map(f32::from_bits);
        let rect = |i: usize| Some(Rect { x: f(i)?, y: f(i + 1)?, w: f(i + 2)?, h: f(i + 3)? });
        let mut at = 64;
        Some(window_motion::Flight {
            window,
            minimizing: flags & 1 != 0,
            translucent: flags & 2 != 0,
            progress: f(0)?,
            window_rect: rect(1)?,
            window_radius: f(5)?,
            tile: rect(6)?,
            tile_radius: f(10)?,
            icon_size: f(11)?,
            body: u32_at(&b, 60)?,
            app_id: text_at(&b, &mut at),
        })
    }
    fn draw_window(&mut self, bar: Resource<SurfaceRep>, c: Resource<CanvasRep>, vertices: Vec<draw::Vertex>, indices: Vec<u16>, alpha: f32) {
        if vertices.is_empty() || vertices.len() > MAX_VERTICES || indices.len() > MAX_INDICES || indices.len() % 3 != 0 {
            return;
        }
        let mut b = Vec::with_capacity(20 + vertices.len() * 20 + indices.len() * 2);
        b.extend_from_slice(&self.canvas(&c).to_ne_bytes());
        b.extend_from_slice(&alpha.to_ne_bytes());
        b.extend_from_slice(&(vertices.len() as u32).to_ne_bytes());
        b.extend_from_slice(&(indices.len() as u32).to_ne_bytes());
        for v in &vertices {
            for f in [v.x, v.y, v.u, v.v] {
                b.extend_from_slice(&f.to_ne_bytes());
            }
            b.extend_from_slice(&v.color.to_ne_bytes());
        }
        for i in &indices {
            b.extend_from_slice(&i.to_ne_bytes());
        }
        self.bar_layout_op(&bar, ffi::BAR_LAYOUT_FLIGHT_WINDOW, &b);
    }
    fn draw_glass(&mut self, bar: Resource<SurfaceRep>, c: Resource<CanvasRep>, outline: Vec<Point>, alpha: f32) {
        if outline.len() < 3 || outline.len() > 512 {
            return;
        }
        let mut b = Vec::with_capacity(16 + outline.len() * 8);
        b.extend_from_slice(&self.canvas(&c).to_ne_bytes());
        b.extend_from_slice(&alpha.to_ne_bytes());
        b.extend_from_slice(&(outline.len() as u32).to_ne_bytes());
        for p in &outline {
            b.extend_from_slice(&p.x.to_ne_bytes());
            b.extend_from_slice(&p.y.to_ne_bytes());
        }
        self.bar_layout_op(&bar, ffi::BAR_LAYOUT_FLIGHT_GLASS, &b);
    }
    fn popout_look(&mut self, bar: Resource<SurfaceRep>, look: Option<window_motion::GlassLook>, tint: f32) {
        self.bar_layout_op(&bar, ffi::BAR_LAYOUT_LOOK, &look_bytes(0, look, tint));
    }
    fn flight_look(&mut self, bar: Resource<SurfaceRep>, look: window_motion::GlassLook) {
        self.bar_layout_op(&bar, ffi::BAR_LAYOUT_LOOK, &look_bytes(1, Some(look), 1.0));
    }
    fn draw_icon(&mut self, bar: Resource<SurfaceRep>, c: Resource<CanvasRep>, r: Rect, alpha: f32) {
        let mut b = Vec::with_capacity(28);
        b.extend_from_slice(&self.canvas(&c).to_ne_bytes());
        for v in [r.x, r.y, r.w, r.h, alpha] {
            b.extend_from_slice(&v.to_ne_bytes());
        }
        self.bar_layout_op(&bar, ffi::BAR_LAYOUT_FLIGHT_ICON, &b);
    }
}

// ---- app-host (standalone) ---------------------------------------------------------------------

impl app_host::Host for State {
    fn open_window(&mut self, window_id: String) -> Result<(), String> {
        let Some(f) = self.host.app_open_window else {
            return Err("not supported here".into());
        };
        let ctx = self.ctx;
        let (rc, err) = self.with_str_out(|out| unsafe { f(ctx, borrow(&window_id), out) });
        if rc == 0 {
            Ok(())
        } else {
            Err(err.unwrap_or_else(|| "failed".into()))
        }
    }
    fn quit(&mut self) {
        cb!(self, app_quit, ())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn urls() {
        assert!(url_allowed("https://example.com/a?b=c"));
        assert!(url_allowed("HTTP://example.com"));
        assert!(!url_allowed("file:///etc/passwd"));
        assert!(!url_allowed("javascript:alert(1)"));
        assert!(!url_allowed("https://a b"));
        assert!(!url_allowed("https://a\nb"));
    }

    #[test]
    fn hex_keys_round_trip() {
        let name: String = "a/../b".bytes().map(|b| format!("{b:02x}")).collect();
        assert!(!name.contains('/'));
        assert_eq!(unhex(&name).as_deref(), Some("a/../b"));
        assert_eq!(unhex("zz"), None);
    }
}

// ---- sockets (standalone; docs/plugins.md "Sockets") ---------------------------------------------
// The permission and the sizes are checked here; where an endpoint is, the connection and its TLS are the host's.

const SOCKET_MAX_READ: u32 = 1 << 20;

impl State {
    // What the host answers, and what it put into `out`; Err: its reason.
    fn socket_call(&self, op: u32, id: u32, n: u32, data: &[u8], mut out: swr_out) -> Result<(i64, swr_out), String> {
        if !self.can(ffi::PERM_SOCKETS) {
            return Err("not allowed (the manifest lacks the sockets permission)".into());
        }
        let Some(f) = self.host.sockets else {
            return Err("not supported here".into());
        };
        let rc = unsafe { f(self.ctx, op, id, n, ffi::swr_bytes { ptr: data.as_ptr(), len: data.len() }, &mut out) };
        if rc < 0 {
            return Err(match out {
                swr_out::Str(Some(s)) => s,
                _ => "failed".into(),
            });
        }
        Ok((rc, out))
    }
    // An endpoint's id, as the manifest may have it.
    fn endpoint_call(&self, op: u32, endpoint: &str) -> Result<(i64, swr_out), String> {
        if endpoint.is_empty() || endpoint.len() > 64 {
            return Err("no such endpoint".into());
        }
        self.socket_call(op, 0, 0, endpoint.as_bytes(), swr_out::Str(None))
    }
}

impl sockets::Host for State {
    fn address(&mut self, endpoint: String) -> Option<String> {
        match self.endpoint_call(ffi::SOCKET_ADDRESS, &endpoint) {
            Ok((1, swr_out::Str(s))) => s,
            _ => None,
        }
    }
    fn ask(&mut self, endpoint: String) -> Result<(), String> {
        self.endpoint_call(ffi::SOCKET_ASK, &endpoint).map(|_| ())
    }
    fn connect(&mut self, endpoint: String) -> Result<u32, String> {
        self.endpoint_call(ffi::SOCKET_CONNECT, &endpoint).map(|(id, _)| id as u32)
    }
    fn status(&mut self, socket: u32) -> sockets::State {
        match self.socket_call(ffi::SOCKET_STATUS, socket, 0, &[], swr_out::Str(None)) {
            Ok((0, _)) => sockets::State::Connecting,
            Ok((1, _)) => sockets::State::Open,
            Ok((_, swr_out::Str(why))) => sockets::State::Closed(why.unwrap_or_default()),
            Ok(_) => sockets::State::Closed(String::new()),
            Err(why) => sockets::State::Closed(why),
        }
    }
    fn read(&mut self, socket: u32, max: u32) -> Vec<u8> {
        match self.socket_call(ffi::SOCKET_READ, socket, max.min(SOCKET_MAX_READ), &[], swr_out::Bytes(None)) {
            Ok((_, swr_out::Bytes(b))) => b.unwrap_or_default(),
            _ => Vec::new(),
        }
    }
    fn write(&mut self, socket: u32, data: Vec<u8>) -> Result<u32, String> {
        self.socket_call(ffi::SOCKET_WRITE, socket, 0, &data, swr_out::Str(None)).map(|(n, _)| n as u32)
    }
    fn close(&mut self, socket: u32) {
        let _ = self.socket_call(ffi::SOCKET_CLOSE, socket, 0, &[], swr_out::Str(None));
    }
}

// ---- player (standalone; the system's own video player: the host refuses everyone else) -------------

impl State {
    // What the host answers, and what it put into `out`; None: refused.
    fn player_call(&self, op: u32, a: f64, text: &str, mut out: swr_out) -> Option<(i64, swr_out)> {
        let f = self.host.player?;
        let rc = unsafe { f(self.ctx, op, a, ffi::swr_str { ptr: text.as_ptr(), len: text.len() }, &mut out) };
        (rc >= 0).then_some((rc, out))
    }
    fn player_image(&mut self, op: u32, a: f64) -> Option<Resource<ImageRep>> {
        let (cookie, out) = self.player_call(op, a, "", swr_out::Str(None))?;
        let swr_out::Str(Some(size)) = out else { return None };
        if cookie == 0 {
            return None;
        }
        let mut n = size.split(' ').map(|v| v.parse::<u32>().unwrap_or(0));
        let (width, height) = (n.next().unwrap_or(0), n.next().unwrap_or(0));
        self.table.push(ImageRep { cookie: cookie as u64, width, height }).ok()
    }
}

impl player::Host for State {
    fn status(&mut self) -> Option<player::PlayStatus> {
        let (1, swr_out::Str(Some(s))) = self.player_call(ffi::PLAYER_STATUS, 0.0, "", swr_out::Str(None))? else { return None };
        let mut n = s.split(' ').map(|v| v.parse::<f64>().unwrap_or(0.0));
        let mut next = || n.next().unwrap_or(0.0);
        let (position, duration, volume, speed, flags) = (next(), next(), next() as f32, next() as f32, next() as u32);
        let on = |bit| flags & bit != 0;
        Some(player::PlayStatus { position, duration, volume, speed, paused: on(1), loading: on(2), has_video: on(4), fullscreen: on(8), fill: on(16) })
    }
    fn film(&mut self) -> Option<player::FilmInfo> {
        let (1, swr_out::Bytes(Some(b))) = self.player_call(ffi::PLAYER_STREAM, 0.0, "", swr_out::Bytes(None))? else { return None };
        let at = &mut 0;
        fn number(b: &[u8], at: &mut usize) -> u32 {
            *at += 4;
            u32_at(b, *at - 4).unwrap_or(0)
        }
        fn eight(b: &[u8], at: &mut usize) -> [u8; 8] {
            *at += 8;
            b.get(*at - 8..*at).map(|v| v.try_into().unwrap()).unwrap_or_default()
        }
        // (A count is no promise: what isn't there isn't made.)
        let left = |b: &[u8], at: usize, n: u32| (n as usize).min(b.len().saturating_sub(at) / 4);
        let serial = number(&b, at);
        let (title, subtitle) = (text_at(&b, at), text_at(&b, at));
        let has = number(&b, at);
        let mut track = |bit| {
            let t = player::Track { title: text_at(&b, at), subtitle: text_at(&b, at) };
            (has & bit != 0).then_some(t)
        };
        let (previous, next) = (track(1), track(2));
        let details = player::Details {
            description: text_at(&b, at),
            channel: text_at(&b, at),
            published: text_at(&b, at),
            views: u64::from_ne_bytes(eight(&b, at)),
        };
        let subtitle_shown = text_at(&b, at);
        let n = number(&b, at);
        let actions = (0..left(&b, *at, n))
            .map(|_| player::Action { id: text_at(&b, at), icon: text_at(&b, at), label: text_at(&b, at), checked: number(&b, at) != 0 })
            .collect();
        let n = number(&b, at);
        let subtitles = (0..left(&b, *at, n)).map(|_| player::Subtitle { id: text_at(&b, at), name: text_at(&b, at) }).collect();
        let n = number(&b, at);
        let chapters = (0..left(&b, *at, n)).map(|_| player::Chapter { start: f64::from_ne_bytes(eight(&b, at)), title: text_at(&b, at) }).collect();
        Some(player::FilmInfo { serial, title, subtitle, previous, next, actions, subtitles, subtitle_shown, chapters, details: (has & 4 != 0).then_some(details) })
    }
    fn frame(&mut self) -> Option<Resource<ImageRep>> {
        self.player_image(ffi::PLAYER_FRAME, 0.0)
    }
    fn art(&mut self, which: player::Cover) -> Option<Resource<ImageRep>> {
        self.player_image(ffi::PLAYER_ART, f64::from(which as u32))
    }
    fn preview(&mut self, seconds: f64) -> Option<Resource<ImageRep>> {
        self.player_image(ffi::PLAYER_PREVIEW, seconds)
    }
    fn send(&mut self, what: player::Command) {
        use player::Command as C;
        let yes = |b: bool| if b { 1.0 } else { 0.0 };
        let (op, a, text) = match &what {
            C::Paused(b) => (ffi::PLAYER_PAUSED, yes(*b), ""),
            C::Seek(s) => (ffi::PLAYER_SEEK, *s, ""),
            C::Step(s) => (ffi::PLAYER_STEP, *s, ""),
            C::Volume(v) => (ffi::PLAYER_VOLUME, f64::from(*v), ""),
            C::Speed(v) => (ffi::PLAYER_SPEED, f64::from(*v), ""),
            C::Fullscreen(b) => (ffi::PLAYER_FULLSCREEN, yes(*b), ""),
            C::Fill(b) => (ffi::PLAYER_FILL, yes(*b), ""),
            C::Previous => (ffi::PLAYER_PREVIOUS, 0.0, ""),
            C::Next => (ffi::PLAYER_NEXT, 0.0, ""),
            C::Act(id) => (ffi::PLAYER_ACTION, 0.0, id.as_str()),
            C::Subtitle(id) => (ffi::PLAYER_SUBTITLE, 0.0, id.as_str()),
            C::Close => (ffi::PLAYER_CLOSE, 0.0, ""),
        };
        let _ = self.player_call(op, a, text, swr_out::Str(None));
    }
    fn show_pointer(&mut self, yes: bool) {
        let _ = self.player_call(ffi::PLAYER_POINTER, if yes { 1.0 } else { 0.0 }, "", swr_out::Str(None));
    }
}

// ---- montage (standalone; docs/plugins.md "Montage") ----------------------------------------------
// The permission is checked here; the timeline goes to the host as JSON, which checks what is in it.

fn json_text(s: &str, out: &mut String) {
    out.push('"');
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            c if (c as u32) < 0x20 => out.push_str(&format!("\\u{:04x}", c as u32)),
            c => out.push(c),
        }
    }
    out.push('"');
}

/// JSON has no infinity: the host refuses what it can't read as a number.
fn json_num(v: f64) -> String {
    if v.is_finite() { v.to_string() } else { "null".into() }
}

fn json_effect(e: &montage::Effect) -> String {
    let kind = ["none", "blur", "shrink", "slide"][e.kind as usize];
    let side = ["left", "right", "up", "down"][e.side as usize];
    format!("{{\"kind\":\"{kind}\",\"seconds\":{},\"side\":\"{side}\"}}", json_num(e.seconds))
}

fn json_timeline(t: &montage::Timeline) -> Result<String, String> {
    const BLENDS: [&str; 17] = [
        "cut", "fade", "dissolve", "fade-black", "fade-white", "wipe-left", "wipe-right", "slide-left", "slide-right",
        "smooth-left", "circle-open", "circle-close", "radial", "pixelize", "zoom-in", "blur", "squeeze",
    ];
    if t.sections.len() > 500 || t.sounds.len() + t.sections.iter().map(|s| s.clips.len()).sum::<usize>() > 500 {
        return Err("at most 500 clips and sounds".into());
    }
    let sections: Vec<String> = t
        .sections
        .iter()
        .map(|s| {
            let clips: Vec<String> = s
                .clips
                .iter()
                .map(|c| {
                    let crop = c.crop.map(|a| format!(",\"crop\":[{},{},{},{}]", a.x, a.y, a.w, a.h)).unwrap_or_default();
                    format!(
                        "{{\"source\":{},\"from\":{},\"to\":{},\"at\":{},\"entrance\":{},\"exit\":{},\"over\":{}{crop}}}",
                        c.source, json_num(c.from), json_num(c.to), json_num(c.at), json_effect(&c.entrance), json_effect(&c.exit), c.over_previous
                    )
                })
                .collect();
            format!(
                "{{\"background\":{},\"muted\":{},\"join\":\"{}\",\"joinSeconds\":{},\"clips\":[{}]}}",
                s.background, s.muted, BLENDS[s.join as usize], json_num(s.join_seconds), clips.join(",")
            )
        })
        .collect();
    let sounds: Vec<String> = t
        .sounds
        .iter()
        .map(|s| {
            format!(
                "{{\"source\":{},\"from\":{},\"to\":{},\"at\":{},\"volume\":{},\"fadeIn\":{},\"fadeOut\":{}}}",
                s.source, json_num(s.from), json_num(s.to), json_num(s.at), json_num(s.volume), json_num(s.fade_in), json_num(s.fade_out)
            )
        })
        .collect();
    Ok(format!(
        "{{\"width\":{},\"height\":{},\"fps\":{},\"wave\":{},\"sections\":[{}],\"sounds\":[{}]}}",
        t.width, t.height, json_num(t.fps), t.wave_color, sections.join(","), sounds.join(",")
    ))
}

impl State {
    // What the host answers, and what it put into `out`; Err: its reason.
    fn montage_call(&self, op: u32, id: u32, a: f64, b: f64, data: &str, mut out: swr_out) -> Result<(i64, swr_out), String> {
        if !self.can(ffi::PERM_MEDIA) {
            return Err("not allowed (the manifest lacks the media permission)".into());
        }
        let Some(f) = self.host.montage else {
            return Err("not supported here".into());
        };
        let rc = unsafe { f(self.ctx, op, id, a, b, ffi::swr_bytes { ptr: data.as_ptr(), len: data.len() }, &mut out) };
        if rc < 0 {
            return Err(match out {
                swr_out::Str(Some(s)) => s,
                _ => "failed".into(),
            });
        }
        Ok((rc, out))
    }
    fn montage_text(&self, op: u32, id: u32, a: f64, b: f64, data: &str) -> Result<(i64, String), String> {
        self.montage_call(op, id, a, b, data, swr_out::Str(None)).map(|(rc, out)| match out {
            swr_out::Str(Some(s)) => (rc, s),
            _ => (rc, String::new()),
        })
    }
    fn montage_image(&mut self, op: u32, id: u32) -> Result<Option<Resource<ImageRep>>, String> {
        let (cookie, size) = self.montage_text(op, id, 0.0, 0.0, "")?;
        if cookie == 0 {
            return Ok(None);
        }
        let mut n = size.split(' ').map(|v| v.parse::<u32>().unwrap_or(0));
        let (width, height) = (n.next().unwrap_or(0), n.next().unwrap_or(0));
        self.table.push(ImageRep { cookie: cookie as u64, width, height }).map(Some).map_err(|e| e.to_string())
    }
}

impl montage::Host for State {
    fn open(&mut self, f: montage::File) -> Result<u32, String> {
        if f.id.contains('\n') {
            return Err("no such folder".into());
        }
        self.montage_text(ffi::MONTAGE_OPEN, 0, 0.0, 0.0, &format!("{}\n{}", f.id, f.path)).map(|(n, _)| n as u32)
    }
    fn about(&mut self, source: u32) -> Option<Result<montage::Info, String>> {
        match self.montage_text(ffi::MONTAGE_ABOUT, source, 0.0, 0.0, "") {
            Ok((0, _)) => None,
            Ok((1, s)) => {
                let v: Vec<f64> = s.split(' ').map(|v| v.parse().unwrap_or(0.0)).collect();
                let at = |i: usize| v.get(i).copied().unwrap_or(0.0);
                Some(Ok(montage::Info {
                    duration: at(0),
                    width: at(1) as u32,
                    height: at(2) as u32,
                    fps: at(3),
                    has_video: at(4) != 0.0,
                    has_audio: at(5) != 0.0,
                    still: at(6) != 0.0,
                }))
            }
            Ok((_, why)) => Some(Err(why)),
            Err(why) => Some(Err(why)),
        }
    }
    fn close(&mut self, source: u32) {
        let _ = self.montage_text(ffi::MONTAGE_CLOSE, source, 0.0, 0.0, "");
    }
    fn still(&mut self, source: u32, seconds: f64, height: u32) -> Result<u32, String> {
        self.montage_text(ffi::MONTAGE_STILL, source, seconds, f64::from(height), "").map(|(n, _)| n as u32)
    }
    fn take_still(&mut self, ticket: u32) -> Result<Resource<ImageRep>, String> {
        self.montage_image(ffi::MONTAGE_TAKE_STILL, ticket)?.ok_or_else(|| "not ready".into())
    }
    fn peaks(&mut self, source: u32, per_second: u32) -> Result<u32, String> {
        self.montage_text(ffi::MONTAGE_PEAKS, source, f64::from(per_second), 0.0, "").map(|(n, _)| n as u32)
    }
    fn take_peaks(&mut self, ticket: u32) -> Result<Vec<u8>, String> {
        match self.montage_call(ffi::MONTAGE_TAKE_PEAKS, ticket, 0.0, 0.0, "", swr_out::Bytes(None))? {
            (_, swr_out::Bytes(b)) => Ok(b.unwrap_or_default()),
            _ => Err("failed".into()),
        }
    }
    fn forget(&mut self, ticket: u32) {
        let _ = self.montage_text(ffi::MONTAGE_FORGET, ticket, 0.0, 0.0, "");
    }
    fn show(&mut self, t: montage::Timeline, at: f64, playing: bool) -> Result<(), String> {
        let call = format!("{{\"at\":{},\"playing\":{playing},\"timeline\":{}}}", json_num(at), json_timeline(&t)?);
        self.montage_text(ffi::MONTAGE_SHOW, 0, 0.0, 0.0, &call).map(|_| ())
    }
    fn show_source(&mut self, source: u32, from: f64, to: f64, at: f64, playing: bool) -> Result<(), String> {
        let call = format!("{{\"from\":{},\"to\":{},\"at\":{},\"playing\":{playing}}}", json_num(from), json_num(to), json_num(at));
        self.montage_text(ffi::MONTAGE_SHOW_SOURCE, source, 0.0, 0.0, &call).map(|_| ())
    }
    fn set_range(&mut self, from: f64, to: f64) {
        let _ = self.montage_text(ffi::MONTAGE_RANGE, 0, from, to, "");
    }
    fn hide(&mut self) {
        let _ = self.montage_text(ffi::MONTAGE_HIDE, 0, 0.0, 0.0, "");
    }
    fn play(&mut self) {
        let _ = self.montage_text(ffi::MONTAGE_PLAY, 1, 0.0, 0.0, "");
    }
    fn pause(&mut self) {
        let _ = self.montage_text(ffi::MONTAGE_PLAY, 0, 0.0, 0.0, "");
    }
    fn seek(&mut self, seconds: f64) {
        let _ = self.montage_text(ffi::MONTAGE_SEEK, 0, seconds, 0.0, "");
    }
    fn set_muted(&mut self, muted: bool) {
        let _ = self.montage_text(ffi::MONTAGE_MUTE, muted as u32, 0.0, 0.0, "");
    }
    fn status(&mut self) -> montage::ShowStatus {
        let s = self.montage_text(ffi::MONTAGE_STATUS, 0, 0.0, 0.0, "").map(|(_, s)| s).unwrap_or_else(|e| format!("0 0 0 0 {e}"));
        let mut v = s.splitn(5, ' ');
        let mut num = || v.next().and_then(|n| n.parse::<f64>().ok()).unwrap_or(0.0);
        let (position, duration, playing, loading) = (num(), num(), num() != 0.0, num() != 0.0);
        montage::ShowStatus { position, duration, playing, loading, error: v.next().unwrap_or("").to_string() }
    }
    fn frame(&mut self) -> Option<Resource<ImageRep>> {
        self.montage_image(ffi::MONTAGE_FRAME, 0).ok().flatten()
    }
    fn listen(&mut self, source: u32) -> Result<(), String> {
        self.montage_text(ffi::MONTAGE_LISTEN, source, 0.0, 0.0, "").map(|_| ())
    }
    fn stop_listening(&mut self) {
        let _ = self.montage_text(ffi::MONTAGE_UNLISTEN, 0, 0.0, 0.0, "");
    }
    fn save(&mut self, t: montage::Timeline, to: montage::File, kind: montage::Container) -> Result<(), String> {
        let mut call = String::from("{\"folder\":");
        json_text(&to.id, &mut call);
        call.push_str(",\"path\":");
        json_text(&to.path, &mut call);
        call.push_str(&format!(",\"timeline\":{}}}", json_timeline(&t)?));
        self.montage_text(ffi::MONTAGE_SAVE, kind as u32, 0.0, 0.0, &call).map(|_| ())
    }
    fn saving(&mut self) -> montage::SaveStatus {
        let s = self.montage_text(ffi::MONTAGE_SAVING, 0, 0.0, 0.0, "").map(|(_, s)| s).unwrap_or_else(|e| format!("0 0 {e}"));
        let mut v = s.splitn(3, ' ');
        let mut num = || v.next().and_then(|n| n.parse::<f64>().ok()).unwrap_or(0.0);
        let (running, done) = (num() != 0.0, num());
        montage::SaveStatus { running, done, error: v.next().unwrap_or("").to_string() }
    }
    fn cancel_save(&mut self) {
        let _ = self.montage_text(ffi::MONTAGE_CANCEL_SAVE, 0, 0.0, 0.0, "");
    }
}

// ---- stacks (standalone) --------------------------------------------------------------------------

const MAX_STACKS_TEXT: usize = 1 << 20;

/// A stack's id: 1-40 of [a-z0-9-].
fn valid_stack_id(id: &str) -> bool {
    !id.is_empty() && id.len() <= 40 && id.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-')
}

/// One line of the C call's text: no tab, newline or other control character.
fn plain_field(s: &str, max: usize) -> bool {
    s.len() <= max && !s.chars().any(|c| c.is_control())
}

impl State {
    fn stack_call(&self, op: u32, data: &[u8]) -> Result<(), String> {
        let Some(f) = self.host.stacks else {
            return Err("not supported here".into());
        };
        let mut err = swr_out::Str(None);
        let rc = unsafe { f(self.ctx, op, ffi::swr_bytes { ptr: data.as_ptr(), len: data.len() }, &mut err) };
        if rc < 0 {
            return Err(match err {
                swr_out::Str(Some(s)) => s,
                _ => "failed".into(),
            });
        }
        Ok(())
    }
}

/// The first three lines of a publish: id, title, accepts.
fn stack_head(id: &str, title: &str, accepts: &[String], items: usize) -> Result<String, String> {
    if !valid_stack_id(id) {
        return Err("a stack's id is 1-40 of [a-z0-9-]".into());
    }
    if title.trim().is_empty() || !plain_field(title, 200) {
        return Err("a stack needs a title of one line, at most 200 bytes".into());
    }
    if items > 1000 {
        return Err("at most 1000 items in a stack".into());
    }
    if let Some(a) = accepts.iter().find(|a| a.is_empty() || a.len() > 100 || !a.bytes().all(|b| b.is_ascii_graphic())) {
        return Err(format!("not a MIME type or pattern: {a:?}"));
    }
    Ok(format!("{id}\n{title}\n{}\n", accepts.join(" ")))
}

impl stacks::Host for State {
    fn publish(&mut self, s: stacks::Stack) -> Result<(), String> {
        let mut text = stack_head(&s.id, &s.title, &s.accepts, s.items.len())?;
        for it in &s.items {
            if it.path.is_empty() || !plain_field(&it.path, 4096) || !plain_field(&it.name, 255) {
                return Err(format!("not an item's path or name: {:?}", it.path));
            }
            text.push_str(&format!("{}\t{}\n", it.path, it.name));
            if text.len() > MAX_STACKS_TEXT {
                return Err("the stack is too long".into());
            }
        }
        self.stack_call(ffi::STACK_PUBLISH, text.as_bytes())
    }
    fn publish_library(&mut self, s: stacks::Library) -> Result<(), String> {
        let mut text = stack_head(&s.id, &s.title, &s.accepts, s.items.len())?;
        let mut keys = std::collections::HashSet::new();
        for it in &s.items {
            if it.key.is_empty() || !plain_field(&it.key, 200) || !keys.insert(it.key.as_str()) {
                return Err(format!("an item's key is one line, at most 200 bytes, once in a stack: {:?}", it.key));
            }
            if !plain_field(&it.folder, 40) || !plain_field(&it.path, 4096) || !plain_field(&it.name, 255) {
                return Err(format!("not an item's folder, path or name: {:?}", it.path));
            }
            text.push_str(&format!("{}\t{}\t{}\t{}\t{}\n", it.key, it.folder, it.path, u8::from(it.editable), it.name));
            if text.len() > MAX_STACKS_TEXT {
                return Err("the stack is too long".into());
            }
        }
        self.stack_call(ffi::STACK_PUBLISH_LIBRARY, text.as_bytes())
    }
    fn withdraw(&mut self, id: String) {
        if valid_stack_id(&id) {
            let _ = self.stack_call(ffi::STACK_WITHDRAW, id.as_bytes());
        }
    }
    fn answer(&mut self, file: String, accepted: bool, reason: String) {
        if !plain_field(&file, 100) {
            return;
        }
        let mut reason: String = reason.chars().map(|c| if c.is_control() { ' ' } else { c }).collect();
        if reason.len() > 300 {
            let mut cut = 300;
            while !reason.is_char_boundary(cut) {
                cut -= 1;
            }
            reason.truncate(cut);
        }
        let text = format!("{file}\n{}\n{reason}", if accepted { 1 } else { 0 });
        let _ = self.stack_call(ffi::STACK_ANSWER, text.as_bytes());
    }
}

// ---- clipboard (standalone) -----------------------------------------------------------------------

const MAX_CLIP: usize = 64 << 20;

impl State {
    fn clip(&self, op: u32, data: &[u8], out: &mut swr_out) -> Result<i32, String> {
        let Some(f) = self.host.clipboard else {
            return Err("not supported here".into());
        };
        let mut err = swr_out::Str(None);
        let rc = unsafe { f(self.ctx, op, ffi::swr_bytes { ptr: data.as_ptr(), len: data.len() }, out, &mut err) };
        if rc < 0 {
            return Err(match err {
                swr_out::Str(Some(s)) => s,
                _ => "failed".into(),
            });
        }
        Ok(rc)
    }
}

impl clipboard::Host for State {
    fn read(&mut self) -> clipboard::Content {
        // Text and files come as a string, an image as bytes: ask with a sink that takes both.
        let mut out = swr_out::Bytes(None);
        let rc = match self.clip(ffi::CLIP_READ, &[], &mut out) {
            Ok(rc) => rc,
            Err(_) => return clipboard::Content::None,
        };
        let bytes = match out {
            swr_out::Bytes(Some(b)) => b,
            _ => Vec::new(),
        };
        match rc {
            1 => clipboard::Content::Text(String::from_utf8_lossy(&bytes).into_owned()),
            2 if !bytes.is_empty() && bytes.len() <= MAX_CLIP => clipboard::Content::Image(bytes),
            3 => clipboard::Content::Files(
                String::from_utf8_lossy(&bytes).split('\n').filter(|s| !s.is_empty()).map(str::to_string).collect(),
            ),
            _ => clipboard::Content::None,
        }
    }
    fn write_text(&mut self, s: String) {
        if s.len() <= MAX_CLIP {
            let mut out = swr_out::Str(None);
            let _ = self.clip(ffi::CLIP_WRITE_TEXT, s.as_bytes(), &mut out);
        }
    }
    fn write_image(&mut self, png: Vec<u8>) -> Result<(), String> {
        if png.len() > MAX_CLIP || !png.starts_with(b"\x89PNG") {
            return Err("PNG bytes, at most 64 MiB".into());
        }
        let mut out = swr_out::Str(None);
        self.clip(ffi::CLIP_WRITE_IMAGE, &png, &mut out).map(|_| ())
    }
}

impl State {
    fn video_call(&mut self, call: &ffi::swr_video_call) -> Result<(), String> {
        if !self.can(ffi::PERM_MEDIA) {
            return Err("media permission required".into());
        }
        let Some(f) = self.host.video else {
            return Err("not supported here".into());
        };
        let ctx = self.ctx;
        let (rc, err) = self.with_str_out(|err| unsafe { f(ctx, call, err) });
        if rc == 0 {
            Ok(())
        } else {
            Err(err.unwrap_or_else(|| "failed".into()))
        }
    }
}

fn empty_video_call(op: u32) -> ffi::swr_video_call {
    let empty = borrow_opt(None);
    ffi::swr_video_call {
        op,
        max_bitrate: 0,
        url: empty,
        audio_url: empty,
        title: empty,
        subtitle: empty,
        art_url: empty,
        user_agent: empty,
        cookies: empty,
        storyboard_url: empty,
        start_seconds: 0.0,
        seek_seconds: 0.0,
        volume: 0.0,
        flag: 0,
        headers: std::ptr::null(),
        n_headers: 0,
        actions: std::ptr::null(),
        n_actions: 0,
        subtitles: std::ptr::null(),
        n_subtitles: 0,
        status_out: std::ptr::null_mut(),
    }
}

impl video::Host for State {
    fn play(&mut self, stream: video::StreamSpec) -> Result<(), String> {
        let hdrs: Vec<ffi::swr_video_kv> = stream
            .headers
            .iter()
            .map(|(k, v)| ffi::swr_video_kv { key: borrow(k), value: borrow(v) })
            .collect();
        let mut call = empty_video_call(ffi::VIDEO_PLAY);
        call.url = borrow(&stream.url);
        call.audio_url = borrow_opt(stream.audio_url.as_deref());
        call.title = borrow(&stream.title);
        call.subtitle = borrow(&stream.subtitle);
        call.art_url = borrow_opt(stream.art_url.as_deref());
        call.user_agent = borrow_opt(stream.user_agent.as_deref());
        call.cookies = borrow_opt(stream.cookies.as_deref());
        call.start_seconds = stream.start_seconds;
        call.volume = stream.volume;
        call.flag = (if stream.paused { 1 } else { 0 }) | (if stream.fullscreen { 2 } else { 0 });
        call.max_bitrate = stream.max_bitrate;
        call.headers = hdrs.as_ptr();
        call.n_headers = hdrs.len();
        self.video_call(&call)
    }
    fn set_info(&mut self, info: video::PlayerInfo) -> Result<(), String> {
        let hdrs: Vec<ffi::swr_video_kv> = info
            .storyboard_headers
            .iter()
            .map(|(k, v)| ffi::swr_video_kv { key: borrow(k), value: borrow(v) })
            .collect();
        let acts: Vec<ffi::swr_video_action> = info
            .actions
            .iter()
            .map(|a| ffi::swr_video_action {
                id: borrow(&a.id),
                icon: borrow(&a.icon),
                label: borrow(&a.label),
                checked: i32::from(a.checked),
            })
            .collect();
        let subs: Vec<ffi::swr_video_subtitle> = info
            .subtitles
            .iter()
            .map(|s| ffi::swr_video_subtitle {
                url: borrow(&s.url),
                name: borrow(&s.name),
                lang: borrow(&s.lang),
                data: ffi::swr_bytes { ptr: s.data.as_ptr(), len: s.data.len() },
            })
            .collect();
        let mut call = empty_video_call(ffi::VIDEO_SET_INFO);
        call.title = borrow(&info.heading);
        call.subtitle = borrow(&info.subtitle);
        call.art_url = borrow_opt(info.art_url.as_deref());
        call.storyboard_url = borrow_opt(info.storyboard_url.as_deref());
        call.headers = hdrs.as_ptr();
        call.n_headers = hdrs.len();
        call.actions = acts.as_ptr();
        call.n_actions = acts.len();
        call.subtitles = subs.as_ptr();
        call.n_subtitles = subs.len();
        self.video_call(&call)
    }
    fn set_paused(&mut self, paused: bool) {
        let mut call = empty_video_call(ffi::VIDEO_SET_PAUSED);
        call.flag = i32::from(paused);
        let _ = self.video_call(&call);
    }
    fn seek(&mut self, seconds: f64) {
        let mut call = empty_video_call(ffi::VIDEO_SEEK);
        call.seek_seconds = seconds;
        let _ = self.video_call(&call);
    }
    fn set_volume(&mut self, volume: f32) {
        let mut call = empty_video_call(ffi::VIDEO_SET_VOLUME);
        call.volume = volume;
        let _ = self.video_call(&call);
    }
    fn set_fullscreen(&mut self, fullscreen: bool) {
        let mut call = empty_video_call(ffi::VIDEO_SET_FULLSCREEN);
        call.flag = i32::from(fullscreen);
        let _ = self.video_call(&call);
    }
    fn close(&mut self) {
        let call = empty_video_call(ffi::VIDEO_CLOSE);
        let _ = self.video_call(&call);
    }
    fn status(&mut self) -> video::VideoStatus {
        let mut st = ffi::swr_video_status::default();
        let mut call = empty_video_call(ffi::VIDEO_STATUS);
        call.status_out = &mut st;
        let _ = self.video_call(&call);
        video::VideoStatus {
            open: st.open != 0,
            paused: st.paused != 0,
            fullscreen: st.fullscreen != 0,
            position_seconds: st.position_seconds,
            duration_seconds: st.duration_seconds,
            volume: st.volume,
        }
    }
}

impl State {
    fn resolve_op(
        &mut self,
        op: u32,
        id: u32,
        timeout_ms: u32,
        url: Option<&str>,
        extra: Option<&str>,
        flags: u32,
        max_height: u32,
        out: &mut swr_out,
    ) -> Result<i32, String> {
        if !self.can(ffi::PERM_NET) {
            return Err("net permission required".into());
        }
        let Some(f) = self.host.web_resolver else {
            return Err("not supported here".into());
        };
        let call = ffi::swr_resolve_call {
            op,
            id,
            timeout_ms,
            url: borrow_opt(url),
            extra: borrow_opt(extra),
            flags,
            max_height,
        };
        let ctx = self.ctx;
        let (rc, err) = self.with_str_out(|err| unsafe { f(ctx, &call, out, err) });
        if rc < 0 {
            Err(err.unwrap_or_else(|| "failed".into()))
        } else {
            Ok(rc)
        }
    }
}

impl web_resolver::Host for State {
    fn resolve(&mut self, url: String, timeout_ms: u32) -> Result<u32, String> {
        if !url.starts_with("https://") {
            return Err("https:// url required".into());
        }
        let mut out = swr_out::Str(None);
        self.resolve_op(ffi::RESOLVE_START, 0, timeout_ms, Some(&url), None, 0, 0, &mut out)
            .map(|id| id as u32)
    }
    fn take(&mut self, id: u32) -> Option<Result<web_resolver::ResolvedStream, String>> {
        let mut out = swr_out::Resolve(None);
        match self.resolve_op(ffi::RESOLVE_TAKE, id, 0, None, None, 0, 0, &mut out) {
            Ok(1) => match out {
                swr_out::Resolve(Some(r)) => Some(Ok(r)),
                _ => Some(Err("empty result".into())),
            },
            Ok(_) => None,
            Err(why) => Some(Err(why)),
        }
    }
    fn sign_in(&mut self, url: String, done_url_prefix: String, timeout_ms: u32) -> Result<u32, String> {
        if !url.starts_with("https://") {
            return Err("https:// url required".into());
        }
        if !done_url_prefix.is_empty() && !done_url_prefix.starts_with("https://") {
            return Err("done-url-prefix must be empty or https://".into());
        }
        let mut out = swr_out::Str(None);
        self.resolve_op(
            ffi::RESOLVE_SIGN_IN,
            0,
            timeout_ms,
            Some(&url),
            Some(&done_url_prefix),
            0,
            0,
            &mut out,
        )
        .map(|id| id as u32)
    }
    fn take_auth(&mut self, id: u32) -> Option<Result<web_resolver::AuthResult, String>> {
        let mut out = swr_out::ResolveAuth(None);
        match self.resolve_op(ffi::RESOLVE_TAKE_AUTH, id, 0, None, None, 0, 0, &mut out) {
            Ok(1) => match out {
                swr_out::ResolveAuth(Some(r)) => Some(Ok(r)),
                _ => Some(Err("empty result".into())),
            },
            Ok(_) => None,
            Err(why) => Some(Err(why)),
        }
    }
    fn extract_media(&mut self, url: String, opts: web_resolver::MediaExtractOptions, timeout_ms: u32) -> Result<u32, String> {
        if !url.starts_with("https://") {
            return Err("https:// url required".into());
        }
        if opts.cookies.as_deref().is_some_and(|c| c.len() > 65536) {
            return Err("cookies too large".into());
        }
        let mut out = swr_out::Str(None);
        self.resolve_op(
            ffi::RESOLVE_EXTRACT_MEDIA,
            0,
            timeout_ms,
            Some(&url),
            opts.cookies.as_deref(),
            u32::from(opts.want_video),
            opts.max_height,
            &mut out,
        )
        .map(|id| id as u32)
    }
    fn take_media(&mut self, id: u32) -> Option<Result<web_resolver::ExtractedMedia, String>> {
        let mut out = swr_out::ResolveMedia(None);
        match self.resolve_op(ffi::RESOLVE_TAKE_MEDIA, id, 0, None, None, 0, 0, &mut out) {
            Ok(1) => match out {
                swr_out::ResolveMedia(Some(r)) => Some(Ok(r)),
                _ => Some(Err("empty result".into())),
            },
            Ok(_) => None,
            Err(why) => Some(Err(why)),
        }
    }
    fn cancel(&mut self, id: u32) {
        let mut out = swr_out::Str(None);
        let _ = self.resolve_op(ffi::RESOLVE_CANCEL, id, 0, None, None, 0, 0, &mut out);
    }
}

// ---- files-archive-host (world files-archive) --------------------------------------------------

impl State {
    fn ah_call(
        &self,
        op: u32,
        id: u32,
        offset: u64,
        len: u32,
        flag: i32,
        path: &str,
        data: &[u8],
        out: &mut swr_out,
        err: &mut swr_out,
    ) -> i32 {
        let Some(f) = self.host.archive_host else {
            return -1;
        };
        let b = ffi::swr_bytes { ptr: data.as_ptr(), len: data.len() };
        unsafe { f(self.ctx, op, id, offset, len, flag, borrow(path), b, out as *mut _, err as *mut _) }
    }
}

fn ah_err(err: swr_out, fallback: &str) -> String {
    match err {
        swr_out::Str(Some(s)) if !s.is_empty() => s,
        _ => fallback.to_string(),
    }
}

impl crate::bindings::files_archive_host::Host for State {
    fn handle_stat(&mut self, h: u32) -> Result<crate::bindings::files_archive_host::FileStat, String> {
        let mut out = swr_out::Bytes(None);
        let mut err = swr_out::Str(None);
        if self.ah_call(ffi::AH_HANDLE_STAT, h, 0, 0, 0, "", &[], &mut out, &mut err) < 0 {
            return Err(ah_err(err, "handle-stat failed"));
        }
        match out {
            swr_out::Bytes(Some(b)) if b.len() >= 16 => {
                let size = u64::from_le_bytes(b[0..8].try_into().unwrap());
                let mtime_sec = i64::from_le_bytes(b[8..16].try_into().unwrap());
                let name = String::from_utf8_lossy(&b[16..]).into_owned();
                Ok(crate::bindings::files_archive_host::FileStat { size, mtime_sec, name })
            }
            _ => Err("bad handle-stat response".into()),
        }
    }

    fn handle_read(&mut self, h: u32, offset: u64, len: u32) -> Result<Vec<u8>, String> {
        const MAX_CHUNK: u32 = 4 * 1024 * 1024;
        if len > MAX_CHUNK {
            return Err("read exceeds 4 MiB limit".into());
        }
        let mut out = swr_out::Bytes(None);
        let mut err = swr_out::Str(None);
        if self.ah_call(ffi::AH_HANDLE_READ, h, offset, len, 0, "", &[], &mut out, &mut err) < 0 {
            return Err(ah_err(err, "handle-read failed"));
        }
        Ok(match out {
            swr_out::Bytes(Some(b)) => b,
            _ => Vec::new(),
        })
    }

    fn extract_mkdir(&mut self, job: u32, rel_path: String) -> Result<(), String> {
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        if self.ah_call(ffi::AH_EXTRACT_MKDIR, job, 0, 0, 0, &rel_path, &[], &mut out, &mut err) < 0 {
            return Err(ah_err(err, "extract-mkdir failed"));
        }
        Ok(())
    }

    fn extract_write(
        &mut self,
        job: u32,
        rel_path: String,
        offset: u64,
        data: Vec<u8>,
        truncate: bool,
    ) -> Result<(), String> {
        const MAX_CHUNK: usize = 4 * 1024 * 1024;
        if data.len() > MAX_CHUNK {
            return Err("write exceeds 4 MiB limit".into());
        }
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        if self.ah_call(
            ffi::AH_EXTRACT_WRITE,
            job,
            offset,
            0,
            truncate as i32,
            &rel_path,
            &data,
            &mut out,
            &mut err,
        ) < 0
        {
            return Err(ah_err(err, "extract-write failed"));
        }
        Ok(())
    }

    fn extract_progress(&mut self, job: u32, done_bytes: u64, total_bytes: u64, current: String) {
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        let total = total_bytes.to_le_bytes();
        self.ah_call(ffi::AH_EXTRACT_PROGRESS, job, done_bytes, 0, 0, &current, &total, &mut out, &mut err);
    }

    fn toast(&mut self, level: Severity, message: String) {
        let sev = match level {
            Severity::Debug => 0,
            Severity::Info => 1,
            Severity::Warn => 2,
            Severity::Error => 3,
        };
        let mut out = swr_out::Str(None);
        let mut err = swr_out::Str(None);
        self.ah_call(ffi::AH_TOAST, sev, 0, 0, 0, &message, &[], &mut out, &mut err);
    }

    fn dir_list(
        &mut self,
        h: u32,
        rel_path: String,
    ) -> Result<Vec<crate::bindings::files_archive_host::DirEntry>, String> {
        let mut out = swr_out::Bytes(None);
        let mut err = swr_out::Str(None);
        if self.ah_call(ffi::AH_DIR_LIST, h, 0, 0, 0, &rel_path, &[], &mut out, &mut err) < 0 {
            return Err(ah_err(err, "dir-list failed"));
        }
        let mut entries = Vec::new();
        if let swr_out::Bytes(Some(b)) = out {
            let mut pos = 0usize;
            while pos + 13 <= b.len() {
                let nlen = u32::from_le_bytes(b[pos..pos + 4].try_into().unwrap()) as usize;
                let is_dir = b[pos + 4] != 0;
                let size = u64::from_le_bytes(b[pos + 5..pos + 13].try_into().unwrap());
                pos += 13;
                if pos + nlen > b.len() {
                    break;
                }
                let name = String::from_utf8_lossy(&b[pos..pos + nlen]).into_owned();
                pos += nlen;
                entries.push(crate::bindings::files_archive_host::DirEntry { name, is_dir, size });
            }
        }
        Ok(entries)
    }

    fn dir_read(&mut self, h: u32, rel_path: String, offset: u64, len: u32) -> Result<Vec<u8>, String> {
        const MAX_CHUNK: u32 = 4 * 1024 * 1024;
        if len > MAX_CHUNK {
            return Err("read exceeds 4 MiB limit".into());
        }
        let mut out = swr_out::Bytes(None);
        let mut err = swr_out::Str(None);
        if self.ah_call(ffi::AH_DIR_READ, h, offset, len, 0, &rel_path, &[], &mut out, &mut err) < 0 {
            return Err(ah_err(err, "dir-read failed"));
        }
        Ok(match out {
            swr_out::Bytes(Some(b)) => b,
            _ => Vec::new(),
        })
    }
}
