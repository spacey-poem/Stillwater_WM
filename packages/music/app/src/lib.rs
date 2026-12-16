//! Music (dev.stillwater.music): a music library and player. The person picks their music folder
//! once (the host's picker); the host scans it on a worker (media.scan), reads tags and pictures,
//! plays the queue with libmpv and shows it as the system's media player (MPRIS: media keys, the
//! bar's media card and its "Up next"). This part keeps the library, the playlists and what was
//! played, and draws the window: pages in the frame's left pane, the page in the content, what plays
//! in the right pane, the transport on the bottom bar (ui.rs).
//!
//! Storage (16 MiB): "library" (library.rs's text), "playlists", "stats", "state" (volume, shuffle,
//! repeat, the queue and where it was).
//!
//! Log lines the headless probe reads (scripts/probe/plugin_music.sh): "library N tracks M albums",
//! "scan done ...", "playing <path>", "queue N", "page <id>".

use std::cell::RefCell;
use std::collections::{HashMap, VecDeque};
use std::rc::Rc;

wit_bindgen::generate!({
    path: "../../../sdk/wit",
    world: "standalone",
});

mod library;
mod ui;

use exports::stillwater::plugin::{app, plugin};
use library::{Library, Playlist, Stats, Track};
use stillwater::plugin::draw::{Canvas, Image};
use stillwater::plugin::input_types::{ControlValue, KeyEvent, MouseButton, PointerEvent};
use stillwater::plugin::media::{self, Item, PlayState, RepeatMode, Source};
use stillwater::plugin::surface::Surface;
use stillwater::plugin::types::{Point, Rect, Severity, Value};
use stillwater::plugin::{app_host, controls, files, frame, host, storage};

pub const FOLDER: &str = "music";

pub fn log(s: &str) {
    host::log(Severity::Info, s);
}

pub fn now_s() -> i64 {
    host::wall_clock().0
}

#[derive(Clone, PartialEq, Debug)]
pub enum View {
    Welcome,
    Albums,
    Artists,
    Songs,
    Genres,
    Years,
    Queue,
    Recent,
    Search,
    Album(String),
    Artist(String),
    Genre(String),
    Year(String),
    Playlist(usize),
}

impl View {
    pub fn key(&self) -> String {
        format!("{self:?}")
    }
    /// The frame page that shows it (the left pane's selection).
    pub fn page(&self) -> &'static str {
        match self {
            View::Albums | View::Album(_) => "albums",
            View::Artists | View::Artist(_) => "artists",
            View::Songs | View::Welcome => "songs",
            // Not one of the frame's pages: none of them shows selected.
            View::Search | View::Playlist(_) => "",
            View::Genres | View::Genre(_) => "genres",
            View::Years | View::Year(_) => "years",
            View::Queue => "queue",
            View::Recent => "recent",
        }
    }
    pub fn from_page(id: &str) -> View {
        match id {
            "albums" => View::Albums,
            "artists" => View::Artists,
            "genres" => View::Genres,
            "years" => View::Years,
            "queue" => View::Queue,
            "recent" => View::Recent,
            _ => View::Songs,
        }
    }
}

#[derive(Clone, Copy, PartialEq)]
pub enum SongSort {
    Default,
    Title,
    Artist,
    Album,
    Year,
    Time,
}

/// What a click on a drawn region does.
#[derive(Clone, PartialEq)]
pub enum Hit {
    Go(View),
    /// Plays the list shown (App::shown) from this index.
    Play(usize),
    QueueJump(usize),
    Sort(SongSort),
    Back,
    NewPlaylist,
    Choose,
    /// A button that does something to a whole list: (what, the tracks).
    PlayAll(Vec<usize>, bool),
    Enqueue(Vec<usize>),
    MenuFor(Vec<usize>),
    PlaylistMenu(usize),
    Block,
}

#[derive(Clone)]
pub enum MenuAct {
    PlayNext(Vec<usize>),
    AddQueue(Vec<usize>),
    AddTo(usize, Vec<usize>),
    NewWith(Vec<usize>),
    GoAlbum(String),
    GoArtist(String),
    RemoveFrom(usize, usize),
    MoveIn(usize, usize, bool),
    QueueRemove(usize),
    QueueMove(usize, bool),
    QueueNext(usize),
    Rename(usize),
    Delete(usize),
    PlayPlaylist(usize, bool),
}

pub struct Menu {
    pub at: Point,
    pub items: Vec<(String, Option<MenuAct>)>,
}

pub enum DialogKind {
    New(Vec<usize>),
    Rename(usize),
    Delete(usize),
}

pub struct Dialog {
    pub kind: DialogKind,
    pub text: String,
}

/// The player as last read (media.status), with when.
#[derive(Clone)]
pub struct Status {
    pub state: PlayState,
    pub current: Option<u32>,
    pub pos: u64,
    pub dur: u64,
    pub volume: f32,
    pub muted: bool,
    pub shuffle: bool,
    pub repeat: RepeatMode,
    pub serial: u32,
    pub error: String,
    pub at: u64,
}

impl Default for Status {
    fn default() -> Self {
        Status {
            state: PlayState::Stopped,
            current: None,
            pos: 0,
            dur: 0,
            volume: 1.0,
            muted: false,
            shuffle: false,
            repeat: RepeatMode::Off,
            serial: 0,
            error: String::new(),
            at: 0,
        }
    }
}

impl Status {
    /// The position now, carried forward while it plays.
    pub fn position(&self) -> u64 {
        let p = if self.state == PlayState::Playing { self.pos + host::now_ms().saturating_sub(self.at) } else { self.pos };
        if self.dur > 0 { p.min(self.dur) } else { p }
    }
}

pub enum Cover {
    Asked,
    Ready(Image),
    Missing,
}

/// Pictures by (track path, size): asked of the host on its worker, a few at a time, the oldest
/// dropped past a limit.
#[derive(Default)]
pub struct Covers {
    pub map: HashMap<(String, u32), Cover>,
    pub pending: HashMap<u32, (String, u32)>,
    pub order: VecDeque<(String, u32)>,
}

impl Covers {
    pub fn get(&mut self, path: &str, size: u32) -> Option<&Image> {
        let key = (path.to_string(), size);
        if !self.map.contains_key(&key) {
            if self.pending.len() >= 8 {
                return None;
            }
            match media::cover(&Source { folder: FOLDER.into(), path: path.into() }, size) {
                Ok(id) => {
                    self.pending.insert(id, key.clone());
                    self.map.insert(key.clone(), Cover::Asked);
                }
                Err(_) => {
                    self.map.insert(key.clone(), Cover::Missing);
                }
            }
            return None;
        }
        match self.map.get(&key) {
            Some(Cover::Ready(img)) => Some(img),
            _ => None,
        }
    }
    pub fn take(&mut self, id: u32) {
        let Some(key) = self.pending.remove(&id) else { return };
        let got = match media::cover_take(id) {
            Some(Ok(bytes)) => Image::decode(&bytes).ok(),
            _ => None,
        };
        match got {
            Some(img) => {
                self.map.insert(key.clone(), Cover::Ready(img));
                self.order.push_back(key);
                while self.order.len() > 240 {
                    if let Some(old) = self.order.pop_front() {
                        self.map.remove(&old);
                    }
                }
            }
            None => {
                self.map.insert(key, Cover::Missing);
            }
        }
    }
}

pub struct App {
    pub lib: Library,
    pub playlists: Vec<Playlist>,
    pub stats: Stats,
    pub status: Status,
    pub queue: Vec<Item>,
    pub upcoming: Vec<u32>,
    pub views: Vec<View>,
    pub scroll: HashMap<String, f32>,
    pub max_scroll: f32,
    pub left_scroll: f32,
    pub left_max: f32,
    /// The right pane's queue: its scroll, how far it goes, and when the person last scrolled it
    /// (it follows the current song otherwise).
    pub right: Rect,
    pub right_scroll: f32,
    pub right_max: f32,
    pub right_touched: u64,
    pub right_follow: Option<u32>,
    /// Shuffle's play order so far (queue indexes before the current one), for the right pane's
    /// past songs; cleared when the queue changes.
    pub history: Vec<u32>,
    pub query: String,
    pub hits: Vec<(Rect, Hit)>,
    pub content: Rect,
    pub left: Rect,
    pub hover: Option<Point>,
    pub hovered: Option<usize>,
    pub press: Option<(Point, Option<usize>)>,
    pub shown: Vec<usize>,
    pub menu: Option<Menu>,
    pub menu_rects: Vec<Rect>,
    pub dialog: Option<Dialog>,
    pub covers: Covers,
    pub scan: Option<u32>,
    pub scan_seen: u32,
    pub scan_new: usize,
    pub granted: bool,
    pub folder_name: String,
    pub tick: Option<u32>,
    pub last_path: Option<String>,
    pub sort: (SongSort, bool),
    pub sorted_songs: Vec<usize>,
    pub toast: Option<(String, u64)>,
    pub surface: Option<Rc<Surface>>,
    pub rebuild_due: bool,
    pub save_state_due: bool,
    pub save_timer: Option<u32>,
    pub title_shown: String,
    pub restored: bool,
    pub header_tracks: Vec<usize>,
    pub header_pl: Option<usize>,
}

impl Default for App {
    fn default() -> Self {
        App {
            lib: Library::default(),
            playlists: Vec::new(),
            stats: Stats::default(),
            status: Status::default(),
            queue: Vec::new(),
            upcoming: Vec::new(),
            views: vec![View::Albums],
            scroll: HashMap::new(),
            max_scroll: 0.0,
            left_scroll: 0.0,
            left_max: 0.0,
            right: Rect { x: 0.0, y: 0.0, w: 0.0, h: 0.0 },
            right_scroll: 0.0,
            right_max: 0.0,
            right_touched: 0,
            right_follow: None,
            history: Vec::new(),
            query: String::new(),
            hits: Vec::new(),
            content: Rect { x: 0.0, y: 0.0, w: 0.0, h: 0.0 },
            left: Rect { x: 0.0, y: 0.0, w: 0.0, h: 0.0 },
            hover: None,
            hovered: None,
            press: None,
            shown: Vec::new(),
            menu: None,
            menu_rects: Vec::new(),
            dialog: None,
            covers: Covers::default(),
            scan: None,
            scan_seen: 0,
            scan_new: 0,
            granted: false,
            folder_name: String::new(),
            tick: None,
            last_path: None,
            sort: (SongSort::Default, true),
            sorted_songs: Vec::new(),
            toast: None,
            surface: None,
            rebuild_due: false,
            save_state_due: false,
            save_timer: None,
            title_shown: String::new(),
            restored: false,
            header_tracks: Vec::new(),
            header_pl: None,
        }
    }
}

thread_local! {
    pub static APP: RefCell<App> = RefCell::new(App::default());
}

pub fn invalidate(a: &App) {
    if let Some(s) = &a.surface {
        s.invalidate();
    }
}

impl App {
    pub fn view(&self) -> &View {
        self.views.last().unwrap_or(&View::Albums)
    }
    pub fn go(&mut self, v: View) {
        if self.view() != &v {
            self.views.push(v);
            if self.views.len() > 32 {
                self.views.remove(0);
            }
        }
        self.menu = None;
    }
    pub fn back(&mut self) {
        if self.views.len() > 1 {
            self.views.pop();
        }
        if self.view() == &View::Search && self.query.is_empty() && self.views.len() > 1 {
            self.views.pop();
        }
    }
    pub fn scroll_of(&self, v: &View) -> f32 {
        self.scroll.get(&v.key()).copied().unwrap_or(0.0)
    }

    pub fn toast(&mut self, s: &str) {
        self.toast = Some((s.to_string(), host::now_ms() + 3000));
        host::timer_start(3100, false);
    }

    pub fn item(&self, ti: usize) -> Item {
        let t = &self.lib.tracks[ti];
        Item {
            source: Source { folder: FOLDER.into(), path: t.path.clone() },
            title: t.name(),
            artist: t.artist_name().to_string(),
            album: t.album.clone(),
            duration_ms: t.dur,
        }
    }

    pub fn queue_track(&self, qi: usize) -> Option<usize> {
        self.queue.get(qi).and_then(|it| self.lib.by_path.get(&it.source.path).copied())
    }
    pub fn current_track(&self) -> Option<usize> {
        self.status.current.and_then(|c| self.queue_track(c as usize))
    }

    // ---- playing ----
    pub fn play_list(&mut self, tracks: &[usize], start: usize, shuffle: bool) {
        if tracks.is_empty() {
            return;
        }
        let items: Vec<Item> = tracks.iter().map(|&t| self.item(t)).collect();
        if shuffle != self.status.shuffle {
            media::set_shuffle(shuffle);
        }
        let start = if shuffle { (host::now_ms() as usize) % items.len() } else { start.min(items.len() - 1) };
        if let Err(e) = media::set_queue(&items, start as u32, true) {
            self.toast(&format!("Can't play: {e}"));
        }
        self.refresh_queue();
        self.refresh_status();
    }
    pub fn enqueue(&mut self, tracks: &[usize], next: bool) {
        if tracks.is_empty() {
            return;
        }
        let items: Vec<Item> = tracks.iter().map(|&t| self.item(t)).collect();
        let at = if next { self.status.current.map(|c| c + 1).unwrap_or(0) } else { self.queue.len() as u32 };
        let was_empty = self.queue.is_empty();
        match media::insert(at, &items) {
            Ok(()) => {
                let what = if tracks.len() == 1 { format!("“{}”", self.lib.tracks[tracks[0]].name()) } else { library::plural(tracks.len(), "song", "songs") };
                self.toast(&if next { format!("{what} plays next") } else { format!("{what} added to the queue") });
            }
            Err(e) => self.toast(&format!("Can't add: {e}")),
        }
        self.refresh_queue();
        if was_empty {
            media::jump(0);
        }
        self.refresh_status();
    }

    pub fn refresh_status(&mut self) {
        let s = media::status();
        let before_current = self.current_track();
        // Shuffle's past: the one that was current, once another takes its place.
        if let (Some(was), Some(now)) = (self.status.current, s.current) {
            if was != now && s.queue_serial == self.status.serial {
                self.history.retain(|&q| q != was && q != now);
                self.history.push(was);
                if self.history.len() > 20000 {
                    self.history.remove(0);
                }
            }
        }
        self.status = Status {
            state: s.state,
            current: s.current,
            pos: s.position_ms,
            dur: s.duration_ms,
            volume: s.volume,
            muted: s.muted,
            shuffle: s.shuffle,
            repeat: s.repeat,
            serial: s.queue_serial,
            error: s.error,
            at: host::now_ms(),
        };
        // The right pane shows the whole queue in the order it plays.
        self.upcoming = media::upcoming(500);
        // A new current track while playing: one more play of it.
        let path = self.status.current.and_then(|c| self.queue.get(c as usize)).map(|it| it.source.path.clone());
        if path != self.last_path {
            if let (Some(p), PlayState::Playing) = (&path, self.status.state) {
                log(&format!("playing {p}"));
                self.stats.played(p, now_s());
                let _ = storage::set("stats", &self.stats.save());
                self.last_path = path.clone();
            } else if path.is_none() {
                self.last_path = None;
            }
        }
        let _ = before_current;
        // The position ticks only while it plays.
        match (self.status.state == PlayState::Playing, self.tick) {
            (true, None) => self.tick = Some(host::timer_start(500, true)),
            (false, Some(t)) => {
                host::timer_cancel(t);
                self.tick = None;
            }
            _ => {}
        }
        self.state_changed();
    }
    pub fn refresh_queue(&mut self) {
        let q = media::queue();
        let same = q.len() == self.queue.len() && q.iter().zip(&self.queue).all(|(a, b)| a.source.path == b.source.path);
        if !same {
            self.history.clear();
        }
        self.queue = q;
        log(&format!("queue {}", self.queue.len()));
        self.state_changed();
    }
    fn state_changed(&mut self) {
        self.save_state_due = true;
        if self.save_timer.is_none() {
            self.save_timer = Some(host::timer_start(2000, false));
        }
    }
    pub fn save_state(&mut self) {
        self.save_state_due = false;
        let mut s = String::from("swstate 1\n");
        s.push_str(&format!("volume\t{}\n", self.status.volume));
        s.push_str(&format!("shuffle\t{}\n", self.status.shuffle as u8));
        s.push_str(&format!("repeat\t{}\n", match self.status.repeat { RepeatMode::Off => 0, RepeatMode::All => 1, RepeatMode::One => 2 }));
        s.push_str(&format!("current\t{}\n", self.status.current.map(|c| c as i64).unwrap_or(-1)));
        for it in &self.queue {
            s.push_str(&format!("q\t{}\n", library::esc(&it.source.path)));
        }
        let _ = storage::set("state", s.as_bytes());
    }
    /// The last session's volume, shuffle, repeat and queue, once, when the player is new (a
    /// process already playing keeps its own).
    pub fn restore(&mut self) {
        if self.restored {
            return;
        }
        self.restored = true;
        if !media::queue().is_empty() {
            return;
        }
        let Some(bytes) = storage::get("state") else { return };
        let text = String::from_utf8_lossy(&bytes).to_string();
        let mut paths = Vec::new();
        let mut current = -1i64;
        for line in text.lines().skip(1) {
            let Some((k, v)) = line.split_once('\t') else { continue };
            match k {
                "volume" => media::set_volume(v.parse().unwrap_or(1.0)),
                "shuffle" => media::set_shuffle(v == "1"),
                "repeat" => media::set_repeat(match v { "1" => RepeatMode::All, "2" => RepeatMode::One, _ => RepeatMode::Off }),
                "current" => current = v.parse().unwrap_or(-1),
                "q" => paths.push(library::unesc(v)),
                _ => {}
            }
        }
        let tracks: Vec<usize> = paths.iter().filter_map(|p| self.lib.by_path.get(p).copied()).collect();
        if !tracks.is_empty() {
            let items: Vec<Item> = tracks.iter().map(|&t| self.item(t)).collect();
            let _ = media::set_queue(&items, current.max(0) as u32, false);
        }
    }

    // ---- the library ----
    pub fn start_scan(&mut self) {
        if self.scan.is_some() {
            return;
        }
        let known: Vec<(String, i64)> = self.lib.tracks.iter().map(|t| (t.path.clone(), t.modified)).collect();
        match media::scan(FOLDER, &known) {
            Ok(id) => {
                self.scan = Some(id);
                self.scan_seen = 0;
                self.scan_new = 0;
                log(&format!("scan started ({} known)", known.len()));
            }
            Err(e) => self.toast(&format!("Can't read your music: {e}")),
        }
    }
    pub fn scan_results(&mut self, id: u32) {
        if self.scan != Some(id) {
            return;
        }
        let Some(b) = media::scan_take(id) else { return };
        self.scan_seen = b.seen;
        self.scan_new += b.found.len();
        for t in b.found {
            self.lib.upsert(Track {
                path: t.path,
                title: t.title,
                artist: t.artist,
                album: t.album,
                album_artist: t.album_artist,
                genre: t.genre,
                composer: t.composer,
                year: t.year,
                track: t.track,
                disc: t.disc,
                dur: t.duration_ms,
                codec: t.codec,
                bitrate: t.bitrate,
                rate: t.sample_rate,
                size: t.size,
                modified: t.modified,
                cover: t.has_cover,
            });
        }
        self.lib.remove_paths(&b.removed);
        if b.done {
            self.scan = None;
            self.lib.rebuild();
            self.resort();
            let _ = storage::set("library", &self.lib.save());
            log(&format!("scan done: {} seen, {} new or changed, {} removed", b.seen, self.scan_new, b.removed.len()));
            log(&format!("library {} tracks {} albums {} artists", self.lib.tracks.len(), self.lib.albums.len(), self.lib.artists.len()));
            if self.view() == &View::Welcome {
                self.views = vec![View::Albums];
            }
        } else if !self.rebuild_due {
            self.rebuild_due = true;
            host::timer_start(700, false);  // grouped again soon, not for every batch
        }
    }
    pub fn resort(&mut self) {
        let lib = &self.lib;
        let mut v = lib.songs.clone();
        let (key, asc) = self.sort;
        let name = |i: usize| library::sort_key(&lib.tracks[i].name());
        match key {
            SongSort::Default => {}
            SongSort::Title => v.sort_by_cached_key(|&i| name(i)),
            SongSort::Artist => v.sort_by_cached_key(|&i| (library::sort_key(lib.tracks[i].artist_name()), lib.album_of[i])),
            SongSort::Album => v.sort_by_key(|&i| lib.album_of[i]),
            SongSort::Year => v.sort_by_key(|&i| (lib.tracks[i].year, lib.album_of[i])),
            SongSort::Time => v.sort_by_key(|&i| lib.tracks[i].dur),
        }
        if !asc {
            v.reverse();
        }
        self.sorted_songs = v;
    }

    pub fn save_playlists(&mut self) {
        let _ = storage::set("playlists", &library::save_playlists(&self.playlists));
    }
    pub fn add_to_playlist(&mut self, pl: usize, tracks: &[usize]) {
        let Some(p) = self.playlists.get_mut(pl) else { return };
        for &t in tracks {
            p.paths.push(self.lib.tracks[t].path.clone());
        }
        let msg = format!("Added {} to “{}”", library::plural(tracks.len(), "song", "songs"), p.name);
        self.save_playlists();
        self.toast(&msg);
    }
    pub fn playlist_tracks(&self, pl: usize) -> Vec<usize> {
        self.playlists.get(pl).map(|p| p.paths.iter().filter_map(|x| self.lib.by_path.get(x).copied()).collect()).unwrap_or_default()
    }

    // ---- menus ----
    pub fn track_menu(&mut self, at: Point, tracks: Vec<usize>, in_playlist: Option<(usize, usize)>) {
        if tracks.is_empty() {
            return;
        }
        let mut items: Vec<(String, Option<MenuAct>)> = vec![
            ("Play next".into(), Some(MenuAct::PlayNext(tracks.clone()))),
            ("Add to the queue".into(), Some(MenuAct::AddQueue(tracks.clone()))),
        ];
        for (i, p) in self.playlists.iter().enumerate() {
            items.push((format!("Add to “{}”", p.name), Some(MenuAct::AddTo(i, tracks.clone()))));
        }
        items.push(("New playlist with these…".into(), Some(MenuAct::NewWith(tracks.clone()))));
        if tracks.len() == 1 {
            let t = &self.lib.tracks[tracks[0]];
            let album = self.lib.albums[self.lib.album_of[tracks[0]]].key.clone();
            items.push((format!("Go to the album"), Some(MenuAct::GoAlbum(album))));
            items.push((format!("Go to {}", t.artist_name()), Some(MenuAct::GoArtist(t.artist_name().to_string()))));
        }
        if let Some((pl, idx)) = in_playlist {
            items.push(("Move up".into(), Some(MenuAct::MoveIn(pl, idx, true))));
            items.push(("Move down".into(), Some(MenuAct::MoveIn(pl, idx, false))));
            items.push(("Remove from this playlist".into(), Some(MenuAct::RemoveFrom(pl, idx))));
        }
        self.menu = Some(Menu { at, items });
    }
    pub fn queue_menu(&mut self, at: Point, qi: usize) {
        let mut items: Vec<(String, Option<MenuAct>)> = vec![
            ("Play next".into(), Some(MenuAct::QueueNext(qi))),
            ("Move up".into(), Some(MenuAct::QueueMove(qi, true))),
            ("Move down".into(), Some(MenuAct::QueueMove(qi, false))),
            ("Remove from the queue".into(), Some(MenuAct::QueueRemove(qi))),
        ];
        if let Some(t) = self.queue_track(qi) {
            let album = self.lib.albums[self.lib.album_of[t]].key.clone();
            items.push(("Go to the album".into(), Some(MenuAct::GoAlbum(album))));
            for (i, p) in self.playlists.iter().enumerate() {
                items.push((format!("Add to “{}”", p.name), Some(MenuAct::AddTo(i, vec![t]))));
            }
        }
        self.menu = Some(Menu { at, items });
    }
    pub fn act(&mut self, a: MenuAct) {
        self.menu = None;
        match a {
            MenuAct::PlayNext(t) => self.enqueue(&t, true),
            MenuAct::AddQueue(t) => self.enqueue(&t, false),
            MenuAct::AddTo(pl, t) => self.add_to_playlist(pl, &t),
            MenuAct::NewWith(t) => self.dialog = Some(Dialog { kind: DialogKind::New(t), text: String::new() }),
            MenuAct::GoAlbum(k) => self.go(View::Album(k)),
            MenuAct::GoArtist(n) => self.go(View::Artist(n)),
            MenuAct::RemoveFrom(pl, idx) => {
                if let Some(p) = self.playlists.get_mut(pl) {
                    if idx < p.paths.len() {
                        p.paths.remove(idx);
                    }
                }
                self.save_playlists();
            }
            MenuAct::MoveIn(pl, idx, up) => {
                if let Some(p) = self.playlists.get_mut(pl) {
                    let to = if up { idx.checked_sub(1) } else { (idx + 1 < p.paths.len()).then_some(idx + 1) };
                    if let Some(to) = to {
                        p.paths.swap(idx, to);
                    }
                }
                self.save_playlists();
            }
            MenuAct::QueueRemove(qi) => {
                media::remove(qi as u32, 1);
                self.refresh_queue();
                self.refresh_status();
            }
            MenuAct::QueueMove(qi, up) => {
                let to = if up { qi.checked_sub(1) } else { (qi + 1 < self.queue.len()).then_some(qi + 1) };
                if let Some(to) = to {
                    media::move_item(qi as u32, to as u32);
                    self.refresh_queue();
                    self.refresh_status();
                }
            }
            MenuAct::QueueNext(qi) => {
                if let Some(c) = self.status.current {
                    let c = c as usize;
                    let to = if qi < c { c } else { c + 1 };
                    if qi != c {
                        media::move_item(qi as u32, to as u32);
                    }
                }
                self.refresh_queue();
                self.refresh_status();
            }
            MenuAct::Rename(pl) => {
                let name = self.playlists.get(pl).map(|p| p.name.clone()).unwrap_or_default();
                self.dialog = Some(Dialog { kind: DialogKind::Rename(pl), text: name });
            }
            MenuAct::Delete(pl) => self.dialog = Some(Dialog { kind: DialogKind::Delete(pl), text: String::new() }),
            MenuAct::PlayPlaylist(pl, shuffle) => {
                let t = self.playlist_tracks(pl);
                self.play_list(&t, 0, shuffle);
            }
        }
    }
    pub fn dialog_ok(&mut self) {
        let Some(d) = self.dialog.take() else { return };
        let name = d.text.trim().to_string();
        match d.kind {
            DialogKind::New(tracks) => {
                if name.is_empty() {
                    self.dialog = Some(Dialog { kind: DialogKind::New(tracks), text: d.text });
                    return;
                }
                let paths = tracks.iter().map(|&t| self.lib.tracks[t].path.clone()).collect();
                self.playlists.push(Playlist { name, paths });
                self.save_playlists();
                self.go(View::Playlist(self.playlists.len() - 1));
            }
            DialogKind::Rename(pl) => {
                if let (Some(p), false) = (self.playlists.get_mut(pl), name.is_empty()) {
                    p.name = name;
                }
                self.save_playlists();
            }
            DialogKind::Delete(pl) => {
                if pl < self.playlists.len() {
                    self.playlists.remove(pl);
                    self.save_playlists();
                    self.views.retain(|v| !matches!(v, View::Playlist(_)));
                    if self.views.is_empty() {
                        self.views.push(View::Albums);
                    }
                }
            }
        }
    }
}

// ---- the plugin ----

struct Guest;

impl plugin::Guest for Guest {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        APP.with(|a| {
            let mut a = a.borrow_mut();
            if let Some(b) = storage::get("library") {
                a.lib = Library::load(&b);
            }
            if let Some(b) = storage::get("playlists") {
                a.playlists = library::load_playlists(&b);
            }
            if let Some(b) = storage::get("stats") {
                a.stats = Stats::load(&b);
            }
            a.resort();
            a.granted = files::granted(FOLDER).is_some();
            a.folder_name = files::name(FOLDER).unwrap_or_default();
            log(&format!("library {} tracks {} albums {} artists", a.lib.tracks.len(), a.lib.albums.len(), a.lib.artists.len()));
            a.restore();
            a.refresh_queue();
            a.refresh_status();
            if a.granted {
                a.start_scan();  // what changed since last time
            } else {
                a.views = vec![View::Welcome];
            }
        });
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(id: u32) {
        APP.with(|a| {
            let mut a = a.borrow_mut();
            if Some(id) == a.tick {
                // Carried forward between reads; read again now and then.
                if host::now_ms().saturating_sub(a.status.at) > 4000 {
                    a.refresh_status();
                }
            } else if Some(id) == a.save_timer {
                a.save_timer = None;
                if a.save_state_due {
                    a.save_state();
                }
            } else if a.rebuild_due {
                a.rebuild_due = false;
                a.lib.rebuild();
                a.resort();
            }
            if let Some((_, until)) = &a.toast {
                if host::now_ms() >= *until {
                    a.toast = None;
                }
            }
            invalidate(&a);
        });
    }
    fn setting_changed(key: String, v: Value) {
        APP.with(|a| {
            let mut a = a.borrow_mut();
            match (key.as_str(), v) {
                ("folder:music", Value::Boolean(granted)) => {
                    a.granted = granted;
                    a.folder_name = files::name(FOLDER).unwrap_or_default();
                    if granted {
                        log("folder granted");
                        a.start_scan();
                    }
                }
                ("media:scan", Value::Integer(id)) => a.scan_results(id as u32),
                ("media:cover", Value::Integer(id)) => a.covers.take(id as u32),
                ("media:status", _) => a.refresh_status(),
                ("media:queue", _) => {
                    a.refresh_queue();
                    a.refresh_status();
                }
                _ => {}
            }
            invalidate(&a);
        });
    }
    fn run_command(id: String, args: Vec<String>) -> Result<String, String> {
        APP.with(|a| command(&mut a.borrow_mut(), &id, &args))
    }
}

/// Commands, from `plugin.run-command` or a start with arguments (`stillwater-app dev.stillwater.music
/// music <command> [args]`, handed to the running app): scan, play-all, shuffle-all, status,
/// playlist <name> (the queue as a new playlist), page <id>, app-storage (a round trip through its own storage).
fn command(a: &mut App, id: &str, args: &[String]) -> Result<String, String> {
    let r = match id {
        "scan" => {
            a.start_scan();
            Ok("scanning".into())
        }
        "play-all" | "shuffle-all" => {
            let t = a.lib.songs.clone();
            a.play_list(&t, 0, id == "shuffle-all");
            Ok(format!("{} songs", t.len()))
        }
        "status" => Ok(format!(
            "{} tracks, {} albums, {} artists, {} genres, {} years, {} playlists, queue {}",
            a.lib.tracks.len(),
            a.lib.albums.len(),
            a.lib.artists.len(),
            a.lib.genres.len(),
            a.lib.years.len(),
            a.playlists.len(),
            a.queue.len()
        )),
        // The app's own encrypted storage (folder "app", docs/storage.md): granted without asking,
        // no other app reads it. A round trip through it, for the probe and as an example.
        "app-storage" => {
            let Some(rw) = files::granted("app") else {
                return Err("app storage isn't open (locked, or not set up)".into());
            };
            let stamp = format!("music {}", host::now_ms());
            files::write("app", "probe.txt", 0, stamp.as_bytes(), true)?;
            let back = files::read("app", "probe.txt", 0, 4096)?;
            let names: Vec<String> = files::list("app", "")?.into_iter().map(|e| e.name).collect();
            if back != stamp.as_bytes() {
                return Err("read back something else".into());
            }
            Ok(format!("{} ({}), {}: {}", files::name("app").unwrap_or_default(), if rw { "read-write" } else { "read-only" },
                       library::plural(names.len(), "entry", "entries"), names.join(" ")))
        }
        "playlist" => {
            let name = args.join(" ");
            if name.trim().is_empty() {
                return Err("a name".into());
            }
            let paths: Vec<String> = a.queue.iter().map(|i| i.source.path.clone()).collect();
            let n = paths.len();
            a.playlists.push(Playlist { name: name.trim().to_string(), paths });
            a.save_playlists();
            Ok(format!("playlist “{}” with {n} songs", name.trim()))
        }
        "page" => {
            let v = match args.first().map(|s| s.as_str()) {
                Some("playlist") => View::Playlist(args.get(1).and_then(|s| s.parse().ok()).unwrap_or(0)),
                Some("album") => match args.get(1).and_then(|s| s.parse::<usize>().ok()).and_then(|i| a.lib.albums.get(i)) {
                    Some(al) => View::Album(al.key.clone()),
                    None => return Err("no such album".into()),
                },
                Some("search") => {
                    a.query = args[1..].join(" ");
                    View::Search
                }
                Some(p) => View::from_page(p),
                None => return Err("which page".into()),
            };
            a.views = vec![v];
            Ok(format!("page {:?}", a.view()))
        }
        _ => Err(format!("no command {id}")),
    };
    log(&format!("command {id}: {}", match &r {
        Ok(s) => s.clone(),
        Err(e) => format!("error: {e}"),
    }));
    invalidate(a);
    r
}

impl app::Guest for Guest {
    type Window = Window;
    fn activate(_app_id: String, args: Vec<String>) {
        if let Some((id, rest)) = args.split_first() {
            let _ = APP.with(|a| command(&mut a.borrow_mut(), id, rest));
            return;  // a command: no window of its own (a playing app stays without one)
        }
        if let Err(e) = app_host::open_window("main") {
            log(&format!("open main: {e}"));
        }
    }
}

pub struct Window {
    surface: Rc<Surface>,
}

impl Drop for Window {
    fn drop(&mut self) {
        APP.with(|a| {
            if let Ok(mut a) = a.try_borrow_mut() {
                a.surface = None;
                a.covers = Covers::default();  // the pictures go with the window; the music plays on
            }
        });
    }
}

impl app::GuestWindow for Window {
    fn new(_window_id: String, host: Surface) -> Self {
        let surface = Rc::new(host);
        APP.with(|a| {
            let mut a = a.borrow_mut();
            a.surface = Some(surface.clone());
            let page = a.view().page();
            frame::set_page(&surface, page);
        });
        Window { surface }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        APP.with(|a| ui::paint(&mut a.borrow_mut(), &self.surface, c));
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        APP.with(|a| {
            let mut a = a.borrow_mut();
            let taken = ui::pointer(&mut a, &e);
            if taken {
                invalidate(&a);
            }
            taken
        })
    }
    fn key(&self, e: KeyEvent) -> bool {
        APP.with(|a| {
            let mut a = a.borrow_mut();
            let taken = ui::key(&mut a, &e);
            if taken {
                invalidate(&a);
            }
            taken
        })
    }
    fn control(&self, id: String, v: ControlValue) {
        APP.with(|a| {
            let mut a = a.borrow_mut();
            ui::control(&mut a, &self.surface, &id, v);
            invalidate(&a);
        });
    }
    fn close_requested(&self) -> bool {
        APP.with(|a| {
            let mut a = a.borrow_mut();
            if a.save_state_due {
                a.save_state();
            }
        });
        true
    }
}

export!(Guest);
