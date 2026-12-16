//! The scratchpad's shell part (shell.wasm, world `shell`): only its group in the command palette
//! (sdk/wit/palette.wit). It reads the pages the app keeps (../common/pages.rs); every pick
//! starts the app (or hands the args to the running one).
//!
//!   Continue page N   the page last shown          -> the app
//!   New page          a blank page                 -> the app, `new`
//!   Search scratchpad typed after "scpd": the text -> the app, `find <text>`
//!   Pages             one row per page under it    -> the app, `page <id>`
//!
//! The palette asks once per opening, after its first answer, under a ceiling of a few ms:
//! reading the pages is all this does.

wit_bindgen::generate!({
    path: "../../../sdk/wit",
    world: "shell",
});

#[path = "../../common/pages.rs"]
mod pages;

use exports::stillwater::plugin::{bar_style, bar_widget, desktop_widget, palette, plugin, wm_events};
use stillwater::plugin::bar_model::BarState;
use stillwater::plugin::draw::Canvas;
use stillwater::plugin::input_types::{ControlValue, KeyEvent, PointerEvent};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::Value;
use stillwater::plugin::wm::{Window, WorkspaceId};

const APP: &str = "scratchpad";

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(_id: u32) {}
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(id: String, _args: Vec<String>) -> Result<String, String> {
        Err(format!("no command {id}"))
    }
}

fn row(id: &str, title: String, detail: String, icon: &str, parent: &str, query: bool) -> palette::Entry {
    palette::Entry { id: id.into(), title, detail, icon: icon.into(), parent: parent.into(), query }
}

impl palette::Guest for Guest {
    fn entries() -> Vec<palette::Entry> {
        let ix = pages::load_index();
        let texts: Vec<(String, String)> = ix.ids.iter().map(|id| (id.clone(), pages::read(id))).collect();
        let cur = texts.iter().position(|(id, _)| *id == ix.current).unwrap_or(0);
        let current = texts.get(cur).map(|(_, t)| pages::summary(t, 80)).unwrap_or_default();
        let total = texts.len().max(1);
        let mut out = vec![
            row("continue", format!("Continue page {}", cur + 1), if current.is_empty() { "Empty page".into() } else { current }, "edit_note", "", false),
            row("new", "New page".into(), "Start a blank page".into(), "note_add", "", false),
            row("search", "Search scratchpad".into(), "Find text on every page".into(), "search", "", true),
            row("pages", "Pages".into(), if total == 1 { "1 page".into() } else { format!("{total} pages") }, "description", "", false),
        ];
        for (i, (id, text)) in texts.iter().enumerate() {
            let t = pages::title(text, 60);
            let mut detail = pages::summary(text, 140);
            if i == cur {
                detail = if detail.is_empty() { "Current".into() } else { format!("Current · {detail}") };
            }
            let title = if t.is_empty() { format!("Page {}", i + 1) } else { format!("Page {} · {t}", i + 1) };
            out.push(row(&format!("page:{id}"), title, detail, "description", "pages", false));
        }
        out
    }

    fn activate(id: String, query: String) -> palette::Outcome {
        let args: Vec<String> = match id.as_str() {
            "continue" => vec![],
            "new" => vec!["new".into()],
            "search" => vec!["find".into(), query],
            "pages" => return palette::Outcome::None, // a branch: Enter descends
            _ => match id.strip_prefix("page:") {
                Some(pid) if pages::valid_id(pid) => vec!["page".into(), pid.into()],
                _ => return palette::Outcome::None,
            },
        };
        palette::Outcome::OpenApp((APP.into(), args))
    }
}

// The shell world's other contributions: the scratchpad has none (its manifest declares none, so
// the host never calls these).
impl wm_events::Guest for Guest {
    fn window_opened(_w: Window) {}
    fn window_closed(_id: u64) {}
    fn window_changed(_w: Window) {}
    fn focus_changed(_id: Option<u64>) {}
    fn workspace_changed(_active: WorkspaceId) {}
}

impl bar_widget::Guest for Guest {
    type Popout = Nothing;
    fn get_face(_widget_id: String) -> bar_widget::Face {
        bar_widget::Face { icon: "edit_note".into(), label: None, badge: None }
    }
}

impl desktop_widget::Guest for Guest {
    type Card = Nothing;
}

impl bar_style::Guest for Guest {
    type Bar = Nothing;
}

/// Never made (no widget, card or bar is declared).
struct Nothing;

impl bar_widget::GuestPopout for Nothing {
    fn new(_widget_id: String, _host: Surface) -> Self {
        Nothing
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, _c: &Canvas) {}
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn control(&self, _id: String, _v: ControlValue) {}
}

impl desktop_widget::GuestCard for Nothing {
    fn new(_widget_id: String, _instance: u32, _host: Surface) -> Self {
        Nothing
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, _c: &Canvas) {}
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn control(&self, _id: String, _v: ControlValue) {}
}

impl bar_style::GuestBar for Nothing {
    fn new(_style_id: String, _host: Surface, _stash: Option<Vec<u8>>) -> Self {
        Nothing
    }
    fn update(&self, _state: BarState) {}
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, _c: &Canvas) {}
    fn pointer(&self, _e: PointerEvent) -> bool {
        false
    }
    fn key(&self, _e: KeyEvent) -> bool {
        false
    }
    fn hovered(&self) -> Option<String> {
        None
    }
    fn target_rect(&self, _target: String) -> Option<stillwater::plugin::types::Rect> {
        None
    }
    fn stash(&self) -> Vec<u8> {
        Vec::new()
    }
}

export!(Guest);
