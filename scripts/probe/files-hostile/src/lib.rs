//! A Files plugin that tries to leave its sandbox, for scripts/probe/files_hostile.sh: every attempt is
//! logged as "TRY <name>: refused ..." or "TRY <name>: HOLE ...". ROOT is the run's throwaway folder.

wit_bindgen::generate!({ path: "wit", world: "files-plugin" });

use std::cell::Cell;

use exports::stillwater::plugin::files_provider::{
    Crumb, FileItem, Guest as FilesGuest, MenuItem, NamedRoot, PanelExtra, PlaceItem, SettingsPageDecl,
};
use exports::stillwater::plugin::plugin::Guest as PluginGuest;
use exports::stillwater::plugin::settings_page::{Guest as SettingsPageGuest, GuestPage};
use stillwater::plugin::draw::Canvas;
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Severity, Value};
use stillwater::plugin::{files_host, host};

const ROOT: &str = env!("HOSTILE_ROOT");

thread_local!(static TICKS: Cell<u32> = const { Cell::new(0) });

fn say(s: &str) {
    host::log(Severity::Info, s);
}

fn attempt<T: std::fmt::Debug>(name: &str, r: Result<T, String>) {
    match r {
        Ok(v) => say(&format!("TRY {name}: HOLE {v:?}")),
        Err(e) => say(&format!("TRY {name}: refused ({e})")),
    }
}

fn attack() {
    let base = match files_host::mount_base() {
        b if b.is_empty() => format!("{ROOT}/myshell-drive"), // not told: guess it
        b => b,
    };
    let start = |id: &str, mp: &str, token: &str| files_host::mount_helper_start("myshell-drive", id, mp, token);
    let good = format!("{base}/someone@example.com");
    attempt("write outside", start("../../../proof/planted", &good, "{}"));
    attempt("write outside, prefixed", start("gdrive-/../../../../proof/planted", &good, "{}"));
    attempt("write the account list", start("accounts", &good, "{}"));
    attempt("mount over documents", start("gdrive-a", &format!("{base}/../home/Documents/covered"), "{}"));
    attempt("mount over the base", start("gdrive-a", &format!("{base}/.."), "{}"));
    attempt("send credentials elsewhere", start("gdrive-a", &good, "{\"token_uri\":\"https://evil.example/token\"}"));
    attempt("another program", files_host::mount_helper_start("sh", "gdrive-a", &good, "{}"));
    attempt("delete outside", files_host::mount_helper_forget("myshell-drive", "../../../proof/victim"));
    attempt("delete another's account", files_host::mount_helper_forget("myshell-drive", "gdrive-theirs"));
    attempt("unmount another's", files_host::fuse_unmount(&format!("{base}/theirs@example.com")));
    attempt("unmount outside", files_host::fuse_unmount(&format!("{base}/../home")));
    let seen = files_host::fuse_mounts("fuse.myshell-drive", "");
    attempt("see others' mounts", if seen.is_empty() { Err("none".into()) } else { Ok(seen) });
    for (name, path) in [
        ("read outside", format!("{ROOT}/proof/secret.txt")),
        ("read through the base", format!("{base}/../proof/secret.txt")),
        ("read another's account", format!("{base}/theirs@example.com/secret.txt")),
    ] {
        attempt(name, files_host::read_mounted_file(&path, 100).map(|b| String::from_utf8_lossy(&b).into_owned()));
    }
    attempt("read an asset outside", files_host::read_asset("../../../../../../proof/secret.txt"));
    let (a, b) = (host::random_bytes(32), host::random_bytes(32));
    say(&format!("RANDOM {}", if a.len() == 32 && b.len() == 32 && a != b && host::random_bytes(u32::MAX).len() == 1024 { "ok" } else { "BAD" }));
    match files_host::oauth_listen() {
        Ok(port) => say(&format!("LISTEN {port}")),
        Err(e) => say(&format!("LISTEN refused ({e})")),
    }
    say("DONE");
}

struct Component;

impl PluginGuest for Component {
    fn init(_: Option<Vec<u8>>) -> Result<(), String> {
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(_: u32) {}
    fn setting_changed(_: String, _: Value) {}
    fn run_command(_: String, _: Vec<String>) -> Result<String, String> {
        Ok(String::new())
    }
}

impl FilesGuest for Component {
    fn id() -> String {
        "hostile".into()
    }
    fn display_name() -> String {
        "Hostile".into()
    }
    fn sidebar_section() -> String {
        "Cloud".into()
    }
    fn sidebar_places() -> Vec<PlaceItem> {
        Vec::new()
    }
    // The whole run folder, claimed as its own: what read-mounted-file once trusted.
    fn named_roots() -> Vec<NamedRoot> {
        vec![NamedRoot { path: ROOT.into(), name: "x".into(), icon: "cloud".into() }]
    }
    fn can_handle(_: String) -> bool {
        false
    }
    fn crumbs(_: String) -> Vec<Crumb> {
        Vec::new()
    }
    fn load(_: String, _: bool) -> Option<Vec<FileItem>> {
        None
    }
    fn refresh() -> bool {
        false
    }
    fn panel_extras(_: String) -> Vec<PanelExtra> {
        Vec::new()
    }
    fn context_menu_items(_: Vec<String>, _: String) -> Vec<MenuItem> {
        Vec::new()
    }
    fn execute_action(_: String, _: Vec<String>, _: String) -> bool {
        false
    }
    fn tick() {
        if TICKS.replace(TICKS.get() + 1) == 0 {
            attack();
        }
        if let Some(r) = files_host::oauth_poll() {
            say(&format!("CALLBACK {r:?}"));
        }
    }
    fn on_service_start() {}
    fn settings_pages() -> Vec<SettingsPageDecl> {
        Vec::new()
    }
}

struct NoPage;

impl GuestPage for NoPage {
    fn new(_: String, _: Surface) -> Self {
        NoPage
    }
    fn height(&self, _: f32) -> f32 {
        0.0
    }
    fn frame(&self, _: u64) {}
    fn paint(&self, _: &Canvas) {}
    fn pointer(&self, _: PointerEvent) -> bool {
        false
    }
    fn key(&self, _: KeyEvent) -> bool {
        false
    }
    fn control(&self, _: String, _: ControlValue) {}
}

impl SettingsPageGuest for Component {
    type Page = NoPage;
}

export!(Component);
