//! The runtime test's app (world `standalone`). Each export does something the C harness
//! (../../harness.c) can observe through its callbacks.

use std::cell::RefCell;

wit_bindgen::generate!({
    path: "../../../../sdk/wit",
    world: "standalone",
});

use exports::stillwater::plugin::{app, plugin};
use stillwater::plugin::draw::Canvas;
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Rect, Severity, Value};
use stillwater::plugin::{app_host, controls, files, host, http, media, sockets, storage, web_resolver};

fn log(s: &str) {
    host::log(Severity::Info, s);
}

thread_local! {
    static TEXT: RefCell<String> = RefCell::new(String::new());
    static NEXT_STREAM_URL: RefCell<String> = RefCell::new(String::new());
    static UI_TEST: RefCell<bool> = RefCell::new(false);
}

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        let saved = storage::get("note").map(|b| String::from_utf8_lossy(&b).into_owned()).unwrap_or_default();
        log(&format!("app init note={saved:?}"));
        TEXT.with(|t| *t.borrow_mut() = saved);
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(_id: u32) {}
    fn setting_changed(key: String, v: Value) {
        // A folder granted or taken back (files.request's answer, or Settings): what it can see now.
        if let Some(id) = key.strip_prefix("folder:") {
            let granted = matches!(v, Value::Boolean(true));
            log(&format!("folder {id} granted={granted} name={:?}", files::name(id)));
            if granted {
                files_cmd(&["list".into(), id.into(), "".into()]);
            }
        }
        if let Some(id) = key.strip_prefix("endpoint:") {
            log(&format!("endpoint {id} {v:?} address={:?}", sockets::address(id)));
        }
        if let Some(id) = key.strip_prefix("socket:").and_then(|s| s.parse::<u32>().ok()) {
            let mut got = Vec::new();
            loop {
                let b = sockets::read(id, 65536);
                if b.is_empty() {
                    break;
                }
                got.extend(b);
            }
            let text = String::from_utf8_lossy(&got[..got.len().min(60)]).into_owned();
            log(&format!("socket {id} {v:?} {:?} len={} {text:?}", sockets::status(id), got.len()));
        }
        // A request ended: take its answer (once; a second take finds nothing).
        if let Some(id) = key.strip_prefix("http:").and_then(|s| s.parse::<u32>().ok()) {
            let ok = matches!(v, Value::Boolean(true));
            let line = match http::take(id) {
                Some(Ok(r)) => {
                    let ctype = r.headers.iter().find(|(n, _)| n == "content-type").map(|(_, v)| v.clone()).unwrap_or_default();
                    let text = String::from_utf8_lossy(&r.body[..r.body.len().min(60)]).into_owned();
                    format!("status={} url={} type={ctype:?} len={} body={text:?}", r.status, r.url, r.body.len())
                }
                Some(Err(e)) => format!("failed: {e}"),
                None => "nothing to take".into(),
            };
            log(&format!("http {id} ok={ok} {line} again={}", http::take(id).is_some()));
        }
        if key == "media:need-url" {
            if let Value::Integer(idx) = v {
                let next_url = NEXT_STREAM_URL.with(|u| u.borrow().clone());
                let res = media::update_stream(idx as u32, &next_url, &[], None);
                log(&format!("media need-url idx={idx} updated={:?}", res));
            }
        }
        if key == "media:status" {
            let st = media::status();
            log(&format!("media status state={:?} cur={:?} err={:?}", st.state, st.current, st.error));
        }
        if let Some(id) = key.strip_prefix("extract:").and_then(|s| s.parse::<u32>().ok()) {
            let ok = matches!(v, Value::Boolean(true));
            let info = match web_resolver::take_media(id) {
                Some(Ok(m)) => format!("url={} codec={} dur={}", m.url, m.codec, m.duration_seconds),
                Some(Err(e)) => format!("failed: {e}"),
                None => "none".into(),
            };
            log(&format!("extract {id} ok={ok} {info}"));
        }
    }
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        match id.as_str() {
            "quit" => {
                app_host::quit();
                Ok("bye".into())
            }
            _ => Err(format!("no command {id}")),
        }
    }
}

/// `files <op> <folder> [path] [more]`: the folder calls, each result logged as "files <op>: ...".
fn files_cmd(a: &[String]) {
    let arg = |i: usize| a.get(i).cloned().unwrap_or_default();
    let (op, id, path) = (arg(0), arg(1), arg(2));
    let out = match op.as_str() {
        "status" => format!("granted={:?} name={:?}", files::granted(&id), files::name(&id)),
        "request" => format!("{:?}", files::request(&id)),
        "list" => match files::list(&id, &path) {
            Ok(mut v) => {
                v.sort_by(|x, y| x.name.cmp(&y.name));
                v.iter().map(|e| if e.is_dir { format!("{}/", e.name) } else { format!("{}({})", e.name, e.size) }).collect::<Vec<_>>().join(" ")
            }
            Err(e) => format!("error: {e}"),
        },
        "stat" => match files::stat(&id, &path) {
            Ok(e) => format!("{} dir={} size={}", e.name, e.is_dir, e.size),
            Err(e) => format!("error: {e}"),
        },
        "read" => match files::read(&id, &path, 0, 4096) {
            Ok(b) => format!("{:?}", String::from_utf8_lossy(&b)),
            Err(e) => format!("error: {e}"),
        },
        "write" => format!("{:?}", files::write(&id, &path, 0, arg(3).as_bytes(), true)),
        "mkdir" => format!("{:?}", files::make_dir(&id, &path)),
        "rename" => format!("{:?}", files::rename(&id, &path, &arg(3))),
        "remove" => format!("{:?}", files::remove(&id, &path)),
        _ => "unknown".into(),
    };
    log(&format!("files {op} {id} {path:?}: {out}"));
}

/// `http allowed <url>` | `http cancel <id>` | `http <METHOD> <url> [body] [Name:value]...`: logged as
/// "http <op> ...: ..."; a sent request's answer comes to setting_changed("http:<id>").
// "sock OP ENDPOINT|ID [TEXT|COUNT]" (scripts/probe/plugin_sockets.sh).
fn sock_cmd(a: &[String]) {
    let arg = |i: usize| a.get(i).cloned().unwrap_or_default();
    let id = arg(1).parse::<u32>().unwrap_or(0);
    let out = match arg(0).as_str() {
        "address" => format!("{:?}", sockets::address(&arg(1))),
        "ask" => format!("{:?}", sockets::ask(&arg(1))),
        "connect" => match sockets::connect(&arg(1)) {
            Ok(id) => format!("id={id} wrote={:?}", if arg(2).is_empty() { Ok(0) } else { sockets::write(id, arg(2).as_bytes()) }),
            Err(e) => format!("error: {e}"),
        },
        "write" => format!("{:?}", sockets::write(id, arg(2).as_bytes())),
        "fill" => format!("{:?}", sockets::write(id, &vec![b'x'; arg(2).parse().unwrap_or(0)])),
        "status" => format!("{:?}", sockets::status(id)),
        "close" => format!("{:?}", sockets::close(id)),
        _ => "?".into(),
    };
    log(&format!("sock {} {}: {out}", arg(0), arg(1)));
}

fn http_cmd(a: &[String]) {
    let arg = |i: usize| a.get(i).cloned().unwrap_or_default();
    let (op, url) = (arg(0), arg(1));
    let out = match op.as_str() {
        "allowed" => format!("{}", http::allowed(&url)),
        "cancel" => {
            http::cancel(url.parse().unwrap_or(0));
            "cancelled".into()
        }
        method => {
            let headers = a.iter().skip(3).filter_map(|h| h.split_once(':').map(|(n, v)| (n.to_string(), v.to_string()))).collect();
            let req = http::HttpRequest { method: method.into(), url: url.clone(), headers, body: arg(2).into_bytes(), timeout_ms: 0 };
            match http::send(&req) {
                Ok(id) => format!("sent id={id}"),
                Err(e) => format!("error: {e}"),
            }
        }
    };
    log(&format!("http {op} {url}: {out}"));
}

impl app::Guest for Guest {
    type Window = Window;
    fn activate(app_id: String, args: Vec<String>) {
        log(&format!("activate {app_id} {args:?}"));
        if args.first().map(String::as_str) == Some("http") {
            http_cmd(&args[1..]);
            if app_host::open_window("main").is_err() {}
            return;
        }
        if args.first().map(String::as_str) == Some("sock") {
            sock_cmd(&args[1..]);
            if app_host::open_window("main").is_err() {}
            return;
        }
        if args.first().map(String::as_str) == Some("http-cached") {
            let arg = |i: usize| args.get(i).cloned().unwrap_or_default();
            match arg(1).as_str() {
                "size" => log(&format!("cache bytes={}", http::cache_bytes())),
                "clear" => {
                    http::clear_cache();
                    log(&format!("cache cleared bytes={}", http::cache_bytes()));
                }
                url => {
                    let ttl = arg(2).parse::<u32>().unwrap_or(60);
                    let req = http::HttpRequest {
                        method: "GET".into(),
                        url: url.to_string(),
                        headers: Vec::new(),
                        body: Vec::new(),
                        timeout_ms: 0,
                    };
                    log(&format!("http cached send={:?}", http::send_cached(&req, ttl)));
                }
            }
            if app_host::open_window("main").is_err() {}
            return;
        }
        if args.first().map(String::as_str) == Some("stream") {
            let u1 = args.get(1).cloned().unwrap_or_default();
            let u2 = args.get(2).cloned().unwrap_or_default();
            let art = args.get(3).cloned();
            NEXT_STREAM_URL.with(|u| *u.borrow_mut() = u2);
            let items = vec![
                media::StreamItem {
                    url: u1,
                    headers: vec![("X-Stream-Test".into(), "1".into())],
                    cookies: None,
                    art_url: art.clone(),
                    title: "Stream Track 1".into(),
                    artist: "Test Artist".into(),
                    album: "Test Album".into(),
                    duration_ms: 4000,
                },
                media::StreamItem {
                    url: String::new(),
                    headers: Vec::new(),
                    cookies: None,
                    art_url: art,
                    title: "Stream Track 2".into(),
                    artist: "Test Artist".into(),
                    album: "Test Album".into(),
                    duration_ms: 4000,
                },
            ];
            log(&format!("stream set_stream_queue={:?}", media::set_stream_queue(&items, 0, true)));
            if app_host::open_window("main").is_err() {}
            return;
        }
        if args.first().map(String::as_str) == Some("extract") {
            let url = args.get(1).cloned().unwrap_or_default();
            let opts = web_resolver::MediaExtractOptions { cookies: None, want_video: false, max_height: 0 };
            log(&format!("extract start={:?}", web_resolver::extract_media(&url, &opts, 15000)));
            if app_host::open_window("main").is_err() {}
            return;
        }
        if args.first().map(String::as_str) == Some("ui-test") {
            UI_TEST.with(|f| *f.borrow_mut() = true);
            if app_host::open_window("main").is_err() {}
            return;
        }
        if args.first().map(String::as_str) == Some("files") {
            files_cmd(&args[1..]);
            if app_host::open_window("main").is_err() {}
            return;
        }
        if let Err(e) = app_host::open_window("main") {
            log(&format!("open main: {e}"));
        }
        if let Err(e) = app_host::open_window("nope") {
            log(&format!("open nope: {e}"));
        }
    }
}

struct Window {
    id: String,
    surface: Surface,
}

impl app::GuestWindow for Window {
    fn new(window_id: String, host: Surface) -> Self {
        log(&format!("window {window_id}"));
        Window { id: window_id, surface: host }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        let e = c.extent();
        if UI_TEST.with(|f| *f.borrow()) {
            let spec = controls::TileSpec {
                title: "Selectable Tile".into(),
                subtitle: "Artist".into(),
                placeholder: "music_note".into(),
                aspect: 1.0,
                round: false,
                badges: Vec::new(),
                progress: None,
                menu: true,
                loading: false,
                enabled: true,
            };
            controls::media_tile_selectable(c, "tile1", Rect { x: 24.0, y: 24.0, w: 160.0, h: 220.0 }, None, &spec, true);
            controls::seek_slider(c, "seek1", Rect { x: 24.0, y: 270.0, w: e.w - 48.0, h: 20.0 }, 42.0, 180.0);
            controls::toast(c, Rect { x: 0.0, y: 0.0, w: e.w, h: e.h }, "Stream cached", Some("check".into()), controls::ToastKind::Info);
            return;
        }
        let text = TEXT.with(|t| t.borrow().clone());
        controls::text_area(c, "note", Rect { x: 0.0, y: 24.0, w: e.w, h: e.h - 24.0 }, &text, "Write here");
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        match e {
            // The header (the top 24 px) moves the window.
            PointerEvent::Press((p, _)) if p.y < 24.0 => {
                self.surface.begin_move();
                true
            }
            _ => false,
        }
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn control(&self, id: String, v: ControlValue) {
        if let ControlValue::Edited(t) = v {
            log(&format!("{} edited {id} {t}", self.id));
            let _ = storage::set("note", t.as_bytes());
            TEXT.with(|x| *x.borrow_mut() = t);
            self.surface.invalidate();
        }
    }
    fn close_requested(&self) -> bool {
        let keep = TEXT.with(|t| t.borrow().as_str() == "keep");
        log(&format!("close-requested keep={keep}"));
        !keep
    }
}

impl Drop for Window {
    fn drop(&mut self) {
        log(&format!("window {} dropped", self.id));
    }
}

export!(Guest);
