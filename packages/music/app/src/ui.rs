//! The window: the page in the content (scrolled on whole device pixels, only what shows drawn),
//! the search field and a back button in the header, the playlists in the left pane below its
//! pages, what plays in the right pane, the transport on the bottom bar; menus and dialogs over it.
//! Regions that take clicks are recorded as they are drawn (App::hits) and looked up on release.

use crate::library::{self, duration, long_duration, plural, Library};
use crate::stillwater::plugin::controls::{Emphasis, GroupKind, RegionKind, RegionSpec};
use crate::stillwater::plugin::draw::{Align, Canvas, Paint, Radii, TextStyle, Weight};
use crate::stillwater::plugin::theme::{self, Palette};
use crate::*;

const PAD: f32 = 24.0;
const ROW: f32 = 40.0;
const LIST_ROW: f32 = 56.0;
const HEADER_COVER: f32 = 196.0;
const GRID_COVER: u32 = 384;
const SMALL_COVER: u32 = 160;

const ESCAPE: u32 = 0xff1b;
const SPACE: u32 = 0x20;
const LEFT: u32 = 0xff51;
const RIGHT: u32 = 0xff53;
const KEY_F: u32 = 0x66;
const AUDIO_PLAY: u32 = 0x1008ff14;
const AUDIO_PREV: u32 = 0x1008ff16;
const AUDIO_NEXT: u32 = 0x1008ff17;

fn rect(x: f32, y: f32, w: f32, h: f32) -> Rect {
    Rect { x, y, w, h }
}
fn radii(v: f32) -> Radii {
    Radii { tl: v, tr: v, br: v, bl: v }
}
fn fill(color: u32) -> Paint {
    Paint { color, stroke_width: 0.0 }
}
fn alpha(c: u32, a: u8) -> u32 {
    (c & 0x00ff_ffff) | (u32::from(a) << 24)
}
fn style(size: f32, weight: Weight, color: u32, max_w: f32) -> TextStyle {
    TextStyle { size, weight, color, align: Align::Start, max_width: Some(max_w.max(1.0)), max_lines: 1 }
}
fn contains(r: &Rect, p: &Point) -> bool {
    p.x >= r.x && p.y >= r.y && p.x < r.x + r.w && p.y < r.y + r.h
}
fn intersect(a: &Rect, b: &Rect) -> Option<Rect> {
    let x = a.x.max(b.x);
    let y = a.y.max(b.y);
    let r = (a.x + a.w).min(b.x + b.w);
    let bt = (a.y + a.h).min(b.y + b.h);
    (r > x && bt > y).then(|| rect(x, y, r - x, bt - y))
}
fn snap(v: f32, scale: f32) -> f32 {
    let s = if scale > 0.0 { scale } else { 1.0 };
    (v * s).round() / s
}
/// Text with its first baseline at `y`, and `x` its start, centre or end by `st.align`. The canvas
/// takes the top-left of the text's box instead (centre and end within max-width), so: the box moves
/// up by the font's ascent (about 0.95 em for the UI fonts; whole pixels) and left by the width.
fn text(c: &Canvas, s: &str, x: f32, y: f32, st: TextStyle) {
    let x = match (st.align, st.max_width) {
        (Align::Center, Some(w)) => x - w / 2.0,
        (Align::End, Some(w)) => x - w,
        _ => x,
    };
    c.text(s, Point { x: x.round(), y: (y - st.size * 0.95).round() }, st);
}
/// What is drawn at `r` by us and found by our own hit test, for Tab and for a screen reader.
fn tell(c: &Canvas, id: &str, r: Rect, kind: RegionKind, name: &str, description: &str, selected: bool, has_menu: bool) {
    let spec = RegionSpec { kind, name: name.into(), description: description.into(), selected, enabled: true, opens_menu: false, has_menu };
    controls::region(c, id, r, &spec);
}

fn ago(t: i64) -> String {
    let d = (now_s() - t).max(0);
    match d {
        0..=59 => "just now".into(),
        60..=3599 => format!("{} min ago", d / 60),
        3600..=86399 => format!("{} h ago", d / 3600),
        _ => plural((d / 86400) as usize, "day ago", "days ago"),
    }
}

/// The content's vertical layout: a cursor in content coordinates and the scroll.
struct Flow {
    area: Rect,
    top: f32,
    y: f32,
}

impl Flow {
    fn at(&self, y: f32) -> f32 {
        self.area.y + y - self.top
    }
    fn visible(&self, y: f32, h: f32) -> bool {
        y + h > self.top && y < self.top + self.area.h
    }
}

impl App {
    fn hit(&mut self, r: Rect, h: Hit, clip: Option<Rect>) {
        let r = match clip {
            Some(c) => match intersect(&r, &c) {
                Some(r) => r,
                None => return,
            },
            None => r,
        };
        self.hits.push((r, h));
    }
    fn hovering(&self, r: &Rect) -> bool {
        self.hover.map_or(false, |p| contains(r, &p)) && self.menu.is_none() && self.dialog.is_none()
    }
    fn hit_at(&self, p: &Point) -> Option<usize> {
        self.hits.iter().rposition(|(r, _)| contains(r, p))
    }
}

pub fn view_title(a: &App) -> String {
    match a.view() {
        View::Welcome => "Music".into(),
        View::Albums => "Albums".into(),
        View::Artists => "Artists".into(),
        View::Songs => "Songs".into(),
        View::Genres => "Genres".into(),
        View::Years => "Years".into(),
        View::Queue => "Queue".into(),
        View::Recent => "Recently played".into(),
        View::Search => "Search".into(),
        View::Album(k) => a.lib.album(k).map(|x| x.title.clone()).unwrap_or_else(|| "Album".into()),
        View::Artist(n) | View::Genre(n) => n.clone(),
        View::Year(y) => y.clone(),
        View::Playlist(i) => a.playlists.get(*i).map(|p| p.name.clone()).unwrap_or_else(|| "Playlist".into()),
    }
}

// ---- paint ----

pub fn paint(a: &mut App, s: &Surface, c: &Canvas) {
    let p = theme::current_palette();
    let scale = theme::current_metrics().scale;
    a.hits.clear();
    a.menu_rects.clear();
    let title = view_title(a);
    if title != a.title_shown {
        frame::set_title(s, &title);
        a.title_shown = title;
    }
    let page = a.view().page();
    if frame::page(s) != page {
        frame::set_page(s, page);
    }
    if let Some(r) = frame::area(s, "content") {
        a.content = r;
        content(a, c, &p, scale, r);
    }
    if let Some(r) = frame::area(s, "header") {
        header(a, c, &p, r);
    }
    if let Some(r) = frame::area(s, "left") {
        a.left = r;
        left(a, c, &p, scale, r);
    }
    if let Some(r) = frame::area(s, "right") {
        right(a, c, &p, scale, r);
    }
    if let Some(r) = frame::area(s, "bottom") {
        bottom(a, c, &p, r);
    }
    let e = s.extent();
    let win = rect(0.0, 0.0, e.w, e.h);
    toast(a, c, &p, win);
    menu(a, c, &p, win);
    dialog(a, c, &p, win);
}

fn header(a: &mut App, c: &Canvas, p: &Palette, h: Rect) {
    let mut x = h.x + 4.0;
    if a.views.len() > 1 && h.w > 80.0 {
        controls::icon_button(c, "back", rect(x, h.y + (h.h - 36.0) / 2.0, 36.0, 36.0), "arrow_back");
        x += 44.0;
    }
    if h.w - (x - h.x) > 140.0 {
        let w = (h.w - (x - h.x) - 8.0).min(320.0);
        controls::text_field(c, "search", rect(h.x + h.w - w - 4.0, h.y + 8.0, w, h.h - 16.0), &a.query, "Search your music");
    }
    let _ = p;
}

fn content(a: &mut App, c: &Canvas, p: &Palette, scale: f32, area: Rect) {
    c.save();
    c.clip(area, radii(0.0));
    let v = a.view().clone();
    let top = snap(a.scroll_of(&v).min(a.max_scroll.max(0.0)), scale);
    let mut f = Flow { area, top, y: PAD };
    a.shown.clear();
    match &v {
        View::Welcome => welcome(a, c, p, &mut f),
        View::Albums => {
            title_block(c, p, &mut f, "Albums", &plural(a.lib.albums.len(), "album", "albums"));
            let all: Vec<usize> = (0..a.lib.albums.len()).collect();
            album_grid(a, c, p, &mut f, &all);
            if a.lib.albums.is_empty() {
                empty_note(a, c, p, &mut f);
            }
        }
        View::Artists => {
            title_block(c, p, &mut f, "Artists", &plural(a.lib.artists.len(), "artist", "artists"));
            let rows: Vec<(String, String, View)> = a
                .lib
                .artists
                .iter()
                .map(|g| (g.name.clone(), format!("{} · {}", plural(g.albums.len(), "album", "albums"), plural(g.tracks.len(), "song", "songs")), View::Artist(g.name.clone())))
                .collect();
            name_rows(a, c, p, &mut f, &rows, true);
        }
        View::Genres => {
            title_block(c, p, &mut f, "Genres", &plural(a.lib.genres.len(), "genre", "genres"));
            let rows: Vec<(String, String, View)> = a
                .lib
                .genres
                .iter()
                .map(|g| (g.name.clone(), format!("{} · {}", plural(g.albums.len(), "album", "albums"), plural(g.tracks.len(), "song", "songs")), View::Genre(g.name.clone())))
                .collect();
            name_rows(a, c, p, &mut f, &rows, false);
        }
        View::Years => {
            title_block(c, p, &mut f, "Years", &plural(a.lib.years.len(), "year", "years"));
            let rows: Vec<(String, String, View)> = a
                .lib
                .years
                .iter()
                .map(|g| (g.name.clone(), format!("{} · {}", plural(g.albums.len(), "album", "albums"), plural(g.tracks.len(), "song", "songs")), View::Year(g.name.clone())))
                .collect();
            name_rows(a, c, p, &mut f, &rows, false);
        }
        View::Songs => {
            let dur: u64 = a.lib.tracks.iter().map(|t| u64::from(t.dur)).sum();
            title_block(c, p, &mut f, "Songs", &format!("{} · {}", plural(a.lib.tracks.len(), "song", "songs"), long_duration(dur)));
            let list = a.sorted_songs.clone();
            list_buttons(a, c, &mut f, &list);
            song_table(a, c, p, &mut f, &list, true, true);
            if a.lib.tracks.is_empty() {
                empty_note(a, c, p, &mut f);
            }
        }
        View::Album(k) => album_page(a, c, p, &mut f, k),
        View::Artist(n) => {
            let Some(g) = a.lib.artist(n).cloned() else { return finish(a, c, f, &v) };
            title_block(c, p, &mut f, &g.name, &format!("{} · {}", plural(g.albums.len(), "album", "albums"), plural(g.tracks.len(), "song", "songs")));
            list_buttons(a, c, &mut f, &g.tracks);
            section(c, p, &mut f, "Albums");
            album_grid(a, c, p, &mut f, &g.albums);
            section(c, p, &mut f, "Songs");
            song_table(a, c, p, &mut f, &g.tracks, false, false);
        }
        View::Genre(n) | View::Year(n) => {
            let groups = if matches!(v, View::Genre(_)) { &a.lib.genres } else { &a.lib.years };
            let Some(g) = groups.iter().find(|g| &g.name == n).cloned() else { return finish(a, c, f, &v) };
            let dur: u64 = g.tracks.iter().map(|&t| u64::from(a.lib.tracks[t].dur)).sum();
            title_block(c, p, &mut f, &g.name, &format!("{} · {} · {}", plural(g.albums.len(), "album", "albums"), plural(g.tracks.len(), "song", "songs"), long_duration(dur)));
            list_buttons(a, c, &mut f, &g.tracks);
            section(c, p, &mut f, "Albums");
            album_grid(a, c, p, &mut f, &g.albums);
            section(c, p, &mut f, "Songs");
            song_table(a, c, p, &mut f, &g.tracks, true, false);
        }
        View::Playlist(pl) => {
            let pl = *pl;
            let Some(name) = a.playlists.get(pl).map(|x| x.name.clone()) else { return finish(a, c, f, &v) };
            let tracks = a.playlist_tracks(pl);
            let dur: u64 = tracks.iter().map(|&t| u64::from(a.lib.tracks[t].dur)).sum();
            title_block(c, p, &mut f, &name, &format!("Playlist · {} · {}", plural(tracks.len(), "song", "songs"), long_duration(dur)));
            a.header_pl = Some(pl);
            list_buttons(a, c, &mut f, &tracks);
            song_table(a, c, p, &mut f, &tracks, true, true);
            if tracks.is_empty() {
                note(c, p, &mut f, "Nothing here yet. Right-click songs, albums or artists to add them.");
            }
        }
        View::Queue => queue_page(a, c, p, &mut f),
        View::Recent => recent_page(a, c, p, &mut f),
        View::Search => search_page(a, c, p, &mut f),
    }
    finish(a, c, f, &v);
}

fn finish(a: &mut App, c: &Canvas, f: Flow, v: &View) {
    let total = f.y + PAD;
    a.max_scroll = (total - f.area.h).max(0.0);
    if a.scroll_of(v) > a.max_scroll {
        a.scroll.insert(v.key(), a.max_scroll);
    }
    c.restore();
}

fn title_block(c: &Canvas, p: &Palette, f: &mut Flow, title: &str, sub: &str) {
    let w = f.area.w - 2.0 * PAD;
    if f.visible(f.y, 64.0) {
        text(c, title, f.area.x + PAD, f.at(f.y + 28.0), style(26.0, Weight::Bold, p.on_surface, w));
        text(c, sub, f.area.x + PAD, f.at(f.y + 52.0), style(13.0, Weight::Regular, p.on_surface_variant, w));
    }
    f.y += 72.0;
}

fn section(c: &Canvas, p: &Palette, f: &mut Flow, title: &str) {
    f.y += 8.0;
    if f.visible(f.y, 36.0) {
        text(c, title, f.area.x + PAD, f.at(f.y + 22.0), style(17.0, Weight::Medium, p.on_surface, f.area.w - 2.0 * PAD));
    }
    f.y += 36.0;
}

fn note(c: &Canvas, p: &Palette, f: &mut Flow, s: &str) {
    let mut st = style(14.0, Weight::Regular, p.on_surface_variant, f.area.w - 2.0 * PAD);
    st.max_lines = 3;
    text(c, s, f.area.x + PAD, f.at(f.y + 24.0), st);
    f.y += 60.0;
}

fn empty_note(a: &App, c: &Canvas, p: &Palette, f: &mut Flow) {
    let s = if a.scan.is_some() { "Reading your music…".to_string() } else { format!("No music found in {}.", if a.folder_name.is_empty() { "your folder" } else { &a.folder_name }) };
    note(c, p, f, &s);
}

/// Play, Shuffle and Add to the queue, for the tracks the page shows.
fn list_buttons(a: &mut App, c: &Canvas, f: &mut Flow, tracks: &[usize]) {
    a.header_tracks = tracks.to_vec();
    let y = f.at(f.y);
    if !tracks.is_empty() && y >= f.area.y && y + 40.0 <= f.area.y + f.area.h {
        let x = f.area.x + PAD;
        controls::button(c, "hdr.play", rect(x, y, 104.0, 40.0), "Play", Some("play_arrow"), Emphasis::Filled);
        controls::button(c, "hdr.shuffle", rect(x + 114.0, y, 116.0, 40.0), "Shuffle", Some("shuffle"), Emphasis::Tonal);
        controls::icon_button(c, "hdr.more", rect(x + 240.0, y, 40.0, 40.0), "more_horiz");
        controls::name_control(c, "hdr.more", "More", "for all of these songs");
        if let View::Playlist(_) = a.view() {
            controls::button(c, "hdr.rename", rect(x + 290.0, y, 100.0, 40.0), "Rename", None, Emphasis::Text);
            controls::button(c, "hdr.delete", rect(x + 394.0, y, 96.0, 40.0), "Delete", None, Emphasis::Text);
        }
    }
    f.y += 56.0;
}

fn welcome(a: &mut App, c: &Canvas, p: &Palette, f: &mut Flow) {
    let area = f.area;
    let cx = area.x + area.w / 2.0;
    let top = area.y + (area.h / 2.0 - 140.0).max(24.0);
    c.icon("library_music", rect(cx - 36.0, top, 72.0, 72.0), Some(p.primary));
    let w = (area.w - 48.0).min(440.0);
    let mut st = style(22.0, Weight::Bold, p.on_surface, w);
    st.align = Align::Center;
    text(c, "Your music, here", cx, top + 112.0, st);
    let mut st2 = style(14.0, Weight::Regular, p.on_surface_variant, w);
    st2.align = Align::Center;
    st2.max_lines = 3;
    text(c, "Choose the folder that holds your music. Music only reads it: nothing is changed or uploaded.", cx, top + 142.0, st2);
    controls::button(c, "hdr.choose", rect(cx - 90.0, top + 196.0, 180.0, 44.0), "Choose a folder", Some("folder_open"), Emphasis::Filled);
    f.y = area.h;
    let _ = a;
}

fn cover_box(a: &mut App, c: &Canvas, p: &Palette, track: Option<usize>, r: Rect, size: u32, round: f32) {
    if let Some(t) = track {
        if a.lib.tracks[t].cover {
            let path = a.lib.tracks[t].path.clone();
            if let Some(img) = a.covers.get(&path, size) {
                c.image(img, r, radii(round));
                return;
            }
        }
    }
    c.rect(r, radii(round), fill(p.surface_variant));
    let s = (r.w * 0.38).min(64.0);
    c.icon("album", rect(r.x + (r.w - s) / 2.0, r.y + (r.h - s) / 2.0, s, s), Some(alpha(p.on_surface_variant, 0x99)));
}

fn album_grid(a: &mut App, c: &Canvas, p: &Palette, f: &mut Flow, albums: &[usize]) {
    let gap = 20.0;
    let w = f.area.w - 2.0 * PAD;
    let cols = (((w + gap) / (160.0 + gap)).floor() as usize).max(1);
    let tw = ((w - gap * (cols as f32 - 1.0)) / cols as f32).floor();
    let th = tw + 52.0;
    let rows = albums.len().div_ceil(cols);
    let clip = Some(f.area);
    controls::begin_group(c, "albums", GroupKind::List, "Albums");
    for row in 0..rows {
        let y = f.y + row as f32 * (th + gap);
        if !f.visible(y, th) {
            continue;
        }
        for col in 0..cols {
            let Some(&ai) = albums.get(row * cols + col) else { break };
            let x = f.area.x + PAD + col as f32 * (tw + gap);
            let sy = f.at(y);
            let (key, title, artist, year, cover, tracks) = {
                let al = &a.lib.albums[ai];
                (al.key.clone(), al.title.clone(), al.artist.clone(), al.year, al.cover, al.tracks.clone())
            };
            let cr = rect(x, sy, tw, tw);
            cover_box(a, c, p, cover, cr, GRID_COVER, 10.0);
            let whole = rect(x, sy, tw, th);
            let hot = a.hovering(&whole);
            text(c, &title, x, sy + tw + 22.0, style(14.0, Weight::Medium, p.on_surface, tw));
            let sub = if year > 0 { format!("{artist} · {year}") } else { artist };
            text(c, &sub, x, sy + tw + 40.0, style(12.0, Weight::Regular, p.on_surface_variant, tw));
            tell(c, &format!("album/{}", row * cols + col), whole, RegionKind::Row, &title, &sub, false, true);
            a.hit(whole, Hit::Go(View::Album(key)), clip);
            if hot {
                c.rect(cr, radii(10.0), fill(alpha(0xff000000, 0x22)));
                let b = rect(x + tw - 52.0, sy + tw - 52.0, 44.0, 44.0);
                c.oval(b, fill(p.primary));
                c.icon("play_arrow", rect(b.x + 10.0, b.y + 10.0, 24.0, 24.0), Some(p.on_primary));
                a.hit(b, Hit::PlayAll(tracks, false), clip);
            }
        }
    }
    controls::end_group(c);
    f.y += rows as f32 * (th + gap);
}

fn name_rows(a: &mut App, c: &Canvas, p: &Palette, f: &mut Flow, rows: &[(String, String, View)], avatar: bool) {
    let clip = Some(f.area);
    let w = f.area.w - 2.0 * PAD;
    let first = ((f.top - f.y) / LIST_ROW).floor().max(0.0) as usize;
    controls::begin_group(c, "names", GroupKind::List, "");
    for (i, (name, sub, view)) in rows.iter().enumerate().skip(first) {
        let y = f.y + i as f32 * LIST_ROW;
        if y > f.top + f.area.h {
            break;
        }
        let r = rect(f.area.x + PAD - 8.0, f.at(y), w + 16.0, LIST_ROW);
        if a.hovering(&r) {
            c.rect(r, radii(8.0), fill(alpha(p.on_surface, 0x12)));
        }
        let lead = rect(r.x + 8.0, r.y + 8.0, 40.0, 40.0);
        c.oval(lead, fill(if avatar { alpha(p.primary, 0x33) } else { p.surface_variant }));
        if avatar {
            let initial: String = name.chars().next().map(|c| c.to_uppercase().collect()).unwrap_or_default();
            let mut st = style(17.0, Weight::Medium, p.primary, 40.0);
            st.align = Align::Center;
            text(c, &initial, lead.x + 20.0, lead.y + 26.0, st);
        } else {
            c.icon(if matches!(view, View::Year(_)) { "calendar_month" } else { "category" }, rect(lead.x + 10.0, lead.y + 10.0, 20.0, 20.0), Some(p.on_surface_variant));
        }
        text(c, name, r.x + 60.0, r.y + 24.0, style(15.0, Weight::Medium, p.on_surface, w - 60.0));
        text(c, sub, r.x + 60.0, r.y + 43.0, style(12.0, Weight::Regular, p.on_surface_variant, w - 60.0));
        tell(c, &format!("name/{i}"), r, RegionKind::Row, name, sub, false, true);
        a.hit(r, Hit::Go(view.clone()), clip);
    }
    controls::end_group(c);
    f.y += rows.len() as f32 * LIST_ROW;
}

/// Song rows. `columns`: artist and album columns (where there is room); `header`: sortable column
/// titles (the Songs page). Plays the list from the row clicked; the list becomes App::shown.
fn song_table(a: &mut App, c: &Canvas, p: &Palette, f: &mut Flow, tracks: &[usize], columns: bool, header: bool) {
    let clip = Some(f.area);
    let x0 = f.area.x + PAD - 8.0;
    let w = f.area.w - 2.0 * PAD + 16.0;
    let wide = columns && w > 560.0;
    let time_w = 64.0;
    let year_w = if wide && w > 720.0 { 56.0 } else { 0.0 };
    let flex = w - 44.0 - time_w - year_w;
    let (title_w, artist_w, album_w) = if wide { (flex * 0.42, flex * 0.29, flex * 0.29) } else { (flex, 0.0, 0.0) };
    let cur = a.current_track();
    let base = a.shown.len();
    a.shown.extend_from_slice(tracks);
    if header {
        let y = f.at(f.y);
        if f.visible(f.y, 32.0) {
            let cols = [
                ("#", 44.0, SongSort::Default),
                ("Title", title_w, SongSort::Title),
                ("Artist", artist_w, SongSort::Artist),
                ("Album", album_w, SongSort::Album),
                ("Year", year_w, SongSort::Year),
                ("Time", time_w, SongSort::Time),
            ];
            let mut x = x0;
            controls::begin_group(c, "sort", GroupKind::Toolbar, "Sort by");
            for (label, cw, key) in cols {
                if cw <= 0.0 {
                    continue;
                }
                let on = a.sort.0 == key && key != SongSort::Default;
                let l = if on { format!("{label} {}", if a.sort.1 { "↑" } else { "↓" }) } else { label.to_string() };
                text(c, &l, x + 8.0, y + 20.0, style(12.0, Weight::Medium, if on { p.primary } else { p.on_surface_variant }, cw - 12.0));
                let name = if key == SongSort::Default { "As in the library" } else { label };
                let way = if !on { "" } else if a.sort.1 { "ascending" } else { "descending" };
                tell(c, &format!("sort/{label}"), rect(x, y, cw, 30.0), RegionKind::Button, name, way, on, false);
                a.hit(rect(x, y, cw, 30.0), Hit::Sort(key), clip);
                x += cw;
            }
            controls::end_group(c);
            c.rect(rect(x0, y + 31.0, w, 1.0), radii(0.0), fill(alpha(p.outline, 0x55)));
        }
        f.y += 34.0;
    }
    let first = ((f.top - f.y) / ROW).floor().max(0.0) as usize;
    controls::begin_group(c, &format!("songs{base}"), GroupKind::List, "Songs");
    for (i, &ti) in tracks.iter().enumerate().skip(first) {
        let y = f.y + i as f32 * ROW;
        if y > f.top + f.area.h {
            break;
        }
        let r = rect(x0, f.at(y), w, ROW);
        let playing = Some(ti) == cur;
        if a.hovering(&r) {
            c.rect(r, radii(8.0), fill(alpha(p.on_surface, 0x12)));
        } else if playing {
            c.rect(r, radii(8.0), fill(alpha(p.primary, 0x1c)));
        }
        let t = &a.lib.tracks[ti];
        let fg = if playing { p.primary } else { p.on_surface };
        let base_y = r.y + 25.0;
        if playing {
            let icon = if a.status.state == PlayState::Playing { "graphic_eq" } else { "pause" };
            c.icon(icon, rect(r.x + 12.0, r.y + 10.0, 20.0, 20.0), Some(p.primary));
        } else {
            let n = if header || !columns { if t.track > 0 && !header { t.track.to_string() } else { (i + 1).to_string() } } else { (i + 1).to_string() };
            let mut st = style(13.0, Weight::Regular, p.on_surface_variant, 32.0);
            st.align = Align::End;
            text(c, &n, r.x + 34.0, base_y, st);
        }
        let mut x = r.x + 44.0;
        text(c, &t.name(), x + 8.0, base_y, style(14.0, Weight::Medium, fg, title_w - 16.0));
        x += title_w;
        if artist_w > 0.0 {
            text(c, t.artist_name(), x + 8.0, base_y, style(13.0, Weight::Regular, p.on_surface_variant, artist_w - 16.0));
            x += artist_w;
            let album = &a.lib.albums[a.lib.album_of[ti]].title;
            text(c, album, x + 8.0, base_y, style(13.0, Weight::Regular, p.on_surface_variant, album_w - 16.0));
            x += album_w;
        }
        if year_w > 0.0 {
            if t.year > 0 {
                text(c, &t.year.to_string(), x + 8.0, base_y, style(13.0, Weight::Regular, p.on_surface_variant, year_w - 12.0));
            }
            x += year_w;
        }
        let mut st = style(13.0, Weight::Regular, p.on_surface_variant, time_w - 16.0);
        st.align = Align::End;
        text(c, &duration(u64::from(t.dur)), x + time_w - 12.0, base_y, st);
        let more = format!("{}, {}, {}", t.artist_name(), a.lib.albums[a.lib.album_of[ti]].title, duration(u64::from(t.dur)));
        tell(c, &format!("song/{}", base + i), r, RegionKind::Row, &t.name(), &more, playing, true);
        a.hit(r, Hit::Play(base + i), clip);
    }
    controls::end_group(c);
    f.y += tracks.len() as f32 * ROW;
}

fn album_page(a: &mut App, c: &Canvas, p: &Palette, f: &mut Flow, key: &str) {
    let Some(al) = a.lib.album(key).cloned() else {
        note(c, p, f, "This album isn't in your library any more.");
        return;
    };
    let clip = Some(f.area);
    let x = f.area.x + PAD;
    let cs = HEADER_COVER.min(f.area.w * 0.34).floor();
    if f.visible(f.y, cs) {
        let y = f.at(f.y);
        cover_box(a, c, p, al.cover, rect(x, y, cs, cs), GRID_COVER, 12.0);
        let tx = x + cs + 24.0;
        let tw = f.area.x + f.area.w - PAD - tx;
        text(c, "ALBUM", tx, y + 22.0, style(11.0, Weight::Medium, p.on_surface_variant, tw));
        let mut st = style(26.0, Weight::Bold, p.on_surface, tw);
        st.max_lines = 2;
        text(c, &al.title, tx, y + 54.0, st);
        let aw = tw.min(c_measure(&al.artist, 15.0) + 4.0);
        text(c, &al.artist, tx, y + 108.0, style(15.0, Weight::Medium, p.primary, tw));
        if library::fold(&al.artist) != "various artists" {
            tell(c, "artist", rect(tx, y + 90.0, aw, 26.0), RegionKind::Link, &al.artist, "The artist", false, true);
            a.hit(rect(tx, y + 90.0, aw, 26.0), Hit::Go(View::Artist(al.artist.clone())), clip);
        }
        let mut meta = Vec::new();
        if al.year > 0 {
            meta.push(al.year.to_string());
        }
        if !al.genre.is_empty() {
            meta.push(al.genre.clone());
        }
        meta.push(plural(al.tracks.len(), "song", "songs"));
        meta.push(long_duration(al.dur));
        text(c, &meta.join(" · "), tx, y + 132.0, style(13.0, Weight::Regular, p.on_surface_variant, tw));
    }
    f.y += cs + 20.0;
    list_buttons(a, c, f, &al.tracks);
    // The tracks, by disc when there is more than one.
    let discs: Vec<u32> = {
        let mut d: Vec<u32> = al.tracks.iter().map(|&t| a.lib.tracks[t].disc).collect();
        d.dedup();
        d
    };
    if discs.len() > 1 {
        for d in discs {
            let part: Vec<usize> = al.tracks.iter().copied().filter(|&t| a.lib.tracks[t].disc == d).collect();
            section(c, p, f, &format!("Disc {d}"));
            song_table(a, c, p, f, &part, false, false);
        }
    } else {
        song_table(a, c, p, f, &al.tracks, false, false);
    }
}

fn c_measure(s: &str, size: f32) -> f32 {
    crate::stillwater::plugin::draw::measure_text(s, TextStyle { size, weight: Weight::Medium, color: 0, align: Align::Start, max_width: None, max_lines: 1 }).w
}

fn queue_page(a: &mut App, c: &Canvas, p: &Palette, f: &mut Flow) {
    let dur: u64 = a.queue.iter().map(|i| u64::from(i.duration_ms)).sum();
    title_block(c, p, f, "Queue", &format!("{} · {}", plural(a.queue.len(), "song", "songs"), long_duration(dur)));
    let y = f.at(f.y);
    if !a.queue.is_empty() && y >= f.area.y {
        let x = f.area.x + PAD;
        controls::button(c, "hdr.saveq", rect(x, y, 170.0, 40.0), "Save as playlist", Some("playlist_add"), Emphasis::Tonal);
        controls::button(c, "hdr.clear", rect(x + 180.0, y, 96.0, 40.0), "Clear", Some("clear_all"), Emphasis::Text);
    }
    f.y += 56.0;
    if a.queue.is_empty() {
        note(c, p, f, "Nothing queued. Play an album, or right-click songs to add them.");
        return;
    }
    let clip = Some(f.area);
    let x0 = f.area.x + PAD - 8.0;
    let w = f.area.w - 2.0 * PAD + 16.0;
    let cur = a.status.current.map(|c| c as usize);
    let first = ((f.top - f.y) / LIST_ROW).floor().max(0.0) as usize;
    let n = a.queue.len();
    controls::begin_group(c, "queue", GroupKind::List, "Queue");
    for i in first..n {
        let y = f.y + i as f32 * LIST_ROW;
        if y > f.top + f.area.h {
            break;
        }
        let r = rect(x0, f.at(y), w, LIST_ROW);
        let on = Some(i) == cur;
        if a.hovering(&r) {
            c.rect(r, radii(8.0), fill(alpha(p.on_surface, 0x12)));
        } else if on {
            c.rect(r, radii(8.0), fill(alpha(p.primary, 0x1c)));
        }
        let track = a.queue_track(i);
        cover_box(a, c, p, track, rect(r.x + 44.0, r.y + 8.0, 40.0, 40.0), SMALL_COVER, 6.0);
        let it = &a.queue[i];
        if on {
            c.icon(if a.status.state == PlayState::Playing { "graphic_eq" } else { "pause" }, rect(r.x + 12.0, r.y + 18.0, 20.0, 20.0), Some(p.primary));
        } else {
            let mut st = style(13.0, Weight::Regular, p.on_surface_variant, 30.0);
            st.align = Align::End;
            text(c, &(i + 1).to_string(), r.x + 34.0, r.y + 33.0, st);
        }
        let tw = w - 100.0 - 72.0;
        text(c, &it.title, r.x + 96.0, r.y + 24.0, style(14.0, Weight::Medium, if on { p.primary } else { p.on_surface }, tw));
        let sub = if it.album.is_empty() { it.artist.clone() } else { format!("{} · {}", it.artist, it.album) };
        text(c, &sub, r.x + 96.0, r.y + 43.0, style(12.0, Weight::Regular, p.on_surface_variant, tw));
        let mut st = style(13.0, Weight::Regular, p.on_surface_variant, 60.0);
        st.align = Align::End;
        text(c, &duration(u64::from(it.duration_ms)), r.x + w - 12.0, r.y + 33.0, st);
        let more = format!("{}, {}, {} of {n}", it.artist, duration(u64::from(it.duration_ms)), i + 1);
        tell(c, &format!("queue/{i}"), r, RegionKind::Row, &it.title, &more, on, true);
        a.hit(r, Hit::QueueJump(i), clip);
    }
    controls::end_group(c);
    f.y += n as f32 * LIST_ROW;
}

fn recent_page(a: &mut App, c: &Canvas, p: &Palette, f: &mut Flow) {
    title_block(c, p, f, "Recently played", &plural(a.stats.recent.len().min(100), "song", "songs"));
    let recent: Vec<(usize, i64)> = a.stats.recent.iter().filter_map(|(path, t)| a.lib.by_path.get(path).map(|&i| (i, *t))).take(100).collect();
    if recent.is_empty() {
        note(c, p, f, "Songs you play show here.");
        return;
    }
    let tracks: Vec<usize> = recent.iter().map(|(i, _)| *i).collect();
    rows_with_note(a, c, p, f, &tracks, &recent.iter().map(|(_, t)| ago(*t)).collect::<Vec<_>>());
    let mut most: Vec<(usize, u32)> = a.stats.plays.iter().filter_map(|(path, (n, _))| a.lib.by_path.get(path).map(|&i| (i, *n))).collect();
    most.sort_by(|x, y| y.1.cmp(&x.1).then(x.0.cmp(&y.0)));
    most.truncate(50);
    if !most.is_empty() {
        section(c, p, f, "Most played");
        let tracks: Vec<usize> = most.iter().map(|(i, _)| *i).collect();
        rows_with_note(a, c, p, f, &tracks, &most.iter().map(|(_, n)| plural(*n as usize, "play", "plays")).collect::<Vec<_>>());
    }
}

/// Two-line rows (picture, title, artist · album, a note on the right) that play their list.
fn rows_with_note(a: &mut App, c: &Canvas, p: &Palette, f: &mut Flow, tracks: &[usize], notes: &[String]) {
    let clip = Some(f.area);
    let x0 = f.area.x + PAD - 8.0;
    let w = f.area.w - 2.0 * PAD + 16.0;
    let base = a.shown.len();
    a.shown.extend_from_slice(tracks);
    let cur = a.current_track();
    controls::begin_group(c, &format!("songs{base}"), GroupKind::List, "Songs");
    for (i, &ti) in tracks.iter().enumerate() {
        let y = f.y + i as f32 * LIST_ROW;
        if !f.visible(y, LIST_ROW) {
            continue;
        }
        let r = rect(x0, f.at(y), w, LIST_ROW);
        if a.hovering(&r) {
            c.rect(r, radii(8.0), fill(alpha(p.on_surface, 0x12)));
        }
        cover_box(a, c, p, Some(ti), rect(r.x + 8.0, r.y + 8.0, 40.0, 40.0), SMALL_COVER, 6.0);
        let t = &a.lib.tracks[ti];
        let tw = w - 64.0 - 120.0;
        let fg = if Some(ti) == cur { p.primary } else { p.on_surface };
        text(c, &t.name(), r.x + 60.0, r.y + 24.0, style(14.0, Weight::Medium, fg, tw));
        let album = &a.lib.albums[a.lib.album_of[ti]].title;
        text(c, &format!("{} · {}", t.artist_name(), album), r.x + 60.0, r.y + 43.0, style(12.0, Weight::Regular, p.on_surface_variant, tw));
        let mut st = style(12.0, Weight::Regular, p.on_surface_variant, 110.0);
        st.align = Align::End;
        text(c, notes.get(i).map(|s| s.as_str()).unwrap_or(""), r.x + w - 12.0, r.y + 33.0, st);
        let more = format!("{}, {}, {}", t.artist_name(), album, notes.get(i).map(|s| s.as_str()).unwrap_or(""));
        tell(c, &format!("song/{}", base + i), r, RegionKind::Row, &t.name(), &more, Some(ti) == cur, true);
        a.hit(r, Hit::Play(base + i), clip);
    }
    controls::end_group(c);
    f.y += tracks.len() as f32 * LIST_ROW;
}

fn search_page(a: &mut App, c: &Canvas, p: &Palette, f: &mut Flow) {
    let words: Vec<String> = a.query.to_lowercase().split_whitespace().map(|s| s.to_string()).collect();
    if words.is_empty() {
        note(c, p, f, "Type to search titles, artists, albums, genres and years.");
        return;
    }
    let lib: &Library = &a.lib;
    let artists: Vec<(String, String, View)> = lib
        .artists
        .iter()
        .filter(|g| words.iter().all(|w| g.name.to_lowercase().contains(w.as_str())))
        .take(6)
        .map(|g| (g.name.clone(), plural(g.tracks.len(), "song", "songs"), View::Artist(g.name.clone())))
        .collect();
    let albums: Vec<usize> = (0..lib.albums.len())
        .filter(|&i| {
            let al = &lib.albums[i];
            let hay = format!("{} {} {}", al.title, al.artist, al.year).to_lowercase();
            words.iter().all(|w| hay.contains(w.as_str()))
        })
        .take(12)
        .collect();
    let songs: Vec<usize> = lib.songs.iter().copied().filter(|&i| library::matches(&lib.tracks[i], &words)).take(500).collect();
    title_block(c, p, f, &format!("“{}”", a.query.trim()), &format!("{} · {} · {}", plural(artists.len(), "artist", "artists"), plural(albums.len(), "album", "albums"), plural(songs.len(), "song", "songs")));
    if !artists.is_empty() {
        section(c, p, f, "Artists");
        name_rows(a, c, p, f, &artists, true);
    }
    if !albums.is_empty() {
        section(c, p, f, "Albums");
        album_grid(a, c, p, f, &albums);
    }
    if !songs.is_empty() {
        section(c, p, f, "Songs");
        a.header_tracks = songs.clone();
        song_table(a, c, p, f, &songs, true, false);
    }
    if artists.is_empty() && albums.is_empty() && songs.is_empty() {
        note(c, p, f, "Nothing matches.");
    }
}

// ---- the left pane: playlists, the library's state ----

fn left(a: &mut App, c: &Canvas, p: &Palette, scale: f32, r: Rect) {
    if r.w < 120.0 || r.h < 60.0 {
        return;  // folded to a rail
    }
    c.save();
    c.clip(r, radii(0.0));
    let foot = 64.0;
    let list = rect(r.x, r.y, r.w, r.h - foot);
    let top = snap(a.left_scroll.min(a.left_max), scale);
    let mut y = list.y + 12.0 - top;
    text(c, "Playlists", r.x + 20.0, y + 14.0, style(12.0, Weight::Medium, p.on_surface_variant, r.w - 40.0));
    y += 26.0;
    let cur = if let View::Playlist(i) = a.view() { Some(*i) } else { None };
    for i in 0..a.playlists.len() {
        // The host's navigation row: the theme's radius, the selection filling from the click.
        // Left clicks come back as control "plist.<i>"; the hit is for the right click's menu.
        let row = rect(r.x + 12.0, y, r.w - 24.0, 40.0);
        if row.y + row.h > list.y && row.y < list.y + list.h {
            controls::nav_row(c, &format!("plist.{i}"), row, &a.playlists[i].name, Some("queue_music"), Some(i) == cur);
            a.hit(row, Hit::Go(View::Playlist(i)), Some(list));
        }
        y += 44.0;
    }
    let row = rect(r.x + 12.0, y, r.w - 24.0, 40.0);
    if row.y + row.h > list.y && row.y < list.y + list.h {
        controls::nav_row(c, "plist.new", row, "New playlist", Some("add"), false);
    }
    y += 44.0;
    a.left_max = (y + top - list.y - list.h + 12.0).max(0.0);
    c.restore();
    // The library: how much, from where; read it again, or choose another folder.
    let fy = r.y + r.h - foot;
    c.rect(rect(r.x + 16.0, fy, r.w - 32.0, 1.0), radii(0.0), fill(alpha(p.outline, 0x44)));
    let line1 = if a.scan.is_some() {
        format!("Reading… {}", a.scan_seen)
    } else {
        plural(a.lib.tracks.len(), "song", "songs")
    };
    let line2 = if a.granted { a.folder_name.clone() } else { "No folder chosen".into() };
    text(c, &line1, r.x + 20.0, fy + 26.0, style(12.0, Weight::Medium, p.on_surface, r.w - 110.0));
    text(c, &line2, r.x + 20.0, fy + 44.0, style(11.0, Weight::Regular, p.on_surface_variant, r.w - 110.0));
    controls::icon_button(c, "lib.rescan", rect(r.x + r.w - 88.0, fy + 14.0, 36.0, 36.0), "refresh");
    controls::name_control(c, "lib.rescan", "Read the folder again", "");
    controls::icon_button(c, "lib.folder", rect(r.x + r.w - 48.0, fy + 14.0, 36.0, 36.0), "folder_open");
    controls::name_control(c, "lib.folder", "Choose another folder", "");
}

// ---- the right pane: what plays, and what comes next ----

/// The queue's rows in the order they play: what played (shuffle's own order, else the queue's
/// before the current one), the current one, then what comes.
fn play_order(a: &App) -> (Vec<u32>, Option<usize>) {
    let n = a.queue.len() as u32;
    let Some(cur) = a.status.current.filter(|&c| c < n) else {
        return ((0..n).collect(), None);
    };
    if !a.status.shuffle {
        return ((0..n).collect(), Some(cur as usize));
    }
    let mut seen = vec![false; n as usize];
    let mut rows = Vec::with_capacity(n as usize);
    for &q in a.history.iter().filter(|&&q| q < n && q != cur) {
        if !seen[q as usize] {
            seen[q as usize] = true;
            rows.push(q);
        }
    }
    let at = rows.len();
    seen[cur as usize] = true;
    rows.push(cur);
    for &q in a.upcoming.iter().filter(|&&q| q < n) {
        if !seen[q as usize] {
            seen[q as usize] = true;
            rows.push(q);
        }
    }
    // Whatever neither has seen (shuffle's next round): after them, in the queue's order.
    rows.extend((0..n).filter(|&q| !seen[q as usize]));
    (rows, Some(at))
}

fn right(a: &mut App, c: &Canvas, p: &Palette, scale: f32, r: Rect) {
    a.right = r;
    if r.w < 120.0 {
        return;
    }
    let pad = 16.0;
    let w = r.w - 2.0 * pad;
    if a.queue.is_empty() {
        let cx = r.x + r.w / 2.0;
        c.icon("queue_music", rect(cx - 24.0, r.y + 60.0, 48.0, 48.0), Some(alpha(p.on_surface_variant, 0x99)));
        let mut st = style(14.0, Weight::Medium, p.on_surface_variant, w);
        st.align = Align::Center;
        text(c, "Nothing queued", cx, r.y + 136.0, st);
        return;
    }
    // The heading: how much is queued, and how far along.
    let (rows, cur_row) = play_order(a);
    let dur: u64 = a.queue.iter().map(|i| u64::from(i.duration_ms)).sum();
    text(c, "Playing queue", r.x + pad, r.y + 28.0, style(15.0, Weight::Bold, p.on_surface, w));
    let sub = match cur_row {
        Some(i) => format!("{} of {} · {}", i + 1, rows.len(), long_duration(dur)),
        None => format!("{} · {}", plural(rows.len(), "song", "songs"), long_duration(dur)),
    };
    text(c, &sub, r.x + pad, r.y + 48.0, style(12.0, Weight::Regular, p.on_surface_variant, w));
    if !a.status.error.is_empty() {
        text(c, &a.status.error, r.x + pad, r.y + 66.0, style(11.0, Weight::Regular, p.error, w));
    }
    let list = rect(r.x, r.y + 76.0, r.w, (r.h - 76.0).max(0.0));
    if list.h < 40.0 {
        return;
    }
    const QROW: f32 = 52.0;
    a.right_max = (rows.len() as f32 * QROW + 12.0 - list.h).max(0.0);
    // Follow the current song (a third of the way down) unless the person scrolled lately.
    let cur_q = cur_row.map(|i| rows[i]);
    if cur_q != a.right_follow && host::now_ms().saturating_sub(a.right_touched) > 4000 {
        if let Some(i) = cur_row {
            a.right_scroll = (i as f32 * QROW - list.h / 3.0).clamp(0.0, a.right_max);
        }
        a.right_follow = cur_q;
    }
    a.right_scroll = snap(a.right_scroll.clamp(0.0, a.right_max), scale);
    c.save();
    c.clip(list, radii(0.0));
    let radius = theme::current_metrics().window_radius.min(QROW / 3.0);
    let first = (a.right_scroll / QROW).floor().max(0.0) as usize;
    let mut y = list.y + first as f32 * QROW - a.right_scroll;
    controls::begin_group(c, "next", GroupKind::List, "Playing queue");
    for (k, &qi) in rows.iter().enumerate().skip(first) {
        if y > list.y + list.h {
            break;
        }
        let qi = qi as usize;
        let row = rect(r.x + 8.0, y + 2.0, r.w - 16.0, QROW - 4.0);
        let past = cur_row.is_some_and(|c| k < c);
        let current = cur_row == Some(k);
        if current {
            c.rect(row, radii(radius), fill(alpha(p.primary, 0x2a)));
        } else if a.hovering(&row) {
            c.rect(row, radii(radius), fill(alpha(p.on_surface, 0x12)));
        }
        let fade = |col: u32| if past { alpha(col, 0x8c) } else { col };
        let track = a.queue_track(qi);
        let art = rect(row.x + 6.0, row.y + 6.0, 36.0, 36.0);
        cover_box(a, c, p, track, art, SMALL_COVER, 6.0);
        if past {
            c.rect(art, radii(6.0), fill(alpha(p.surface, 0x66)));
        }
        if let Some(it) = a.queue.get(qi) {
            let (tc, ac) = if current {
                (p.on_surface, p.primary)
            } else {
                (fade(p.on_surface), fade(p.on_surface_variant))
            };
            let tw = row.w - 60.0 - if current { 26.0 } else { 0.0 };
            text(c, &it.title, row.x + 52.0, row.y + 21.0, style(13.0, if current { Weight::Bold } else { Weight::Medium }, tc, tw));
            text(c, &it.artist, row.x + 52.0, row.y + 38.0, style(11.0, Weight::Regular, ac, tw));
            if current {
                let icon = if a.status.state == PlayState::Playing { "graphic_eq" } else { "pause" };
                c.icon(icon, rect(row.x + row.w - 28.0, row.y + 14.0, 20.0, 20.0), Some(p.primary));
            }
        }
        if let Some(it) = a.queue.get(qi) {
            tell(c, &format!("next/{k}"), row, RegionKind::Row, &it.title, &format!("{}, {} of {}", it.artist, k + 1, rows.len()), current, true);
        }
        a.hit(row, Hit::QueueJump(qi), Some(list));
        y += QROW;
    }
    controls::end_group(c);
    c.restore();
}

// ---- the bottom bar: the transport ----

fn bottom(a: &mut App, c: &Canvas, p: &Palette, b: Rect) {
    let st = a.status.clone();
    let cur = a.current_track();
    let cx = b.x + b.w / 2.0;
    // The track, on the left.
    // Now playing: a larger cover, the title, the artist and the album.
    let cs = (b.h - 12.0).clamp(40.0, 80.0);
    let art = rect(b.x + 12.0, b.y + (b.h - cs) / 2.0, cs, cs);
    let left_w = ((b.w - 440.0) / 2.0 - cs - 30.0).max(0.0);
    let round = theme::current_metrics().window_radius.min(cs / 4.0);
    if let Some(ti) = cur {
        cover_box(a, c, p, Some(ti), art, GRID_COVER / 2, round);
        if left_w > 40.0 {
            let t = &a.lib.tracks[ti];
            let al = &a.lib.albums[a.lib.album_of[ti]];
            let tx = art.x + cs + 14.0;
            let my = art.y + cs / 2.0;
            text(c, &t.name(), tx, my - 8.0, style(15.0, Weight::Bold, p.on_surface, left_w));
            text(c, t.artist_name(), tx, my + 12.0, style(13.0, Weight::Medium, p.primary, left_w));
            let sub = if t.year > 0 { format!("{} · {}", al.title, t.year) } else { al.title.clone() };
            text(c, &sub, tx, my + 30.0, style(11.0, Weight::Regular, p.on_surface_variant, left_w));
            tell(c, "now", rect(art.x, art.y, cs + 14.0 + left_w, cs), RegionKind::Link, &format!("Now playing: {}", t.name()), &format!("{}, {sub}", t.artist_name()), false, true);
            let akey = al.key.clone();
            a.hit(rect(art.x, art.y, cs + 14.0 + left_w, cs), Hit::Go(View::Album(akey)), None);
        }
    } else {
        c.rect(art, radii(round), fill(p.surface_variant));
        c.icon("music_note", rect(art.x + cs / 2.0 - 14.0, art.y + cs / 2.0 - 14.0, 28.0, 28.0), Some(p.on_surface_variant));
    }
    // The buttons and the position, in the middle.
    let top = b.y + 6.0;
    let toggle_bg = |on: bool, r: Rect| {
        if on {
            c.oval(r, fill(alpha(p.primary, 0x30)));
        }
    };
    controls::begin_group(c, "transport", GroupKind::Toolbar, "Playback");
    let sh = rect(cx - 124.0, top + 4.0, 36.0, 36.0);
    toggle_bg(st.shuffle, sh);
    controls::icon_button(c, "pl.shuffle", sh, "shuffle");
    controls::icon_button(c, "pl.prev", rect(cx - 78.0, top + 2.0, 40.0, 40.0), "skip_previous");
    let playing = st.state == PlayState::Playing;
    let pb = rect(cx - 24.0, top, 48.0, 44.0);
    controls::icon_button(c, "pl.play", pb, if playing { "pause" } else { "play_arrow" });
    controls::icon_button(c, "pl.next", rect(cx + 38.0, top + 2.0, 40.0, 40.0), "skip_next");
    let rp = rect(cx + 88.0, top + 4.0, 36.0, 36.0);
    toggle_bg(st.repeat != RepeatMode::Off, rp);
    controls::icon_button(c, "pl.repeat", rp, if st.repeat == RepeatMode::One { "repeat_one" } else { "repeat" });
    controls::name_control(c, "pl.shuffle", "Shuffle", if st.shuffle { "on" } else { "off" });
    controls::name_control(c, "pl.prev", "Previous", "");
    controls::name_control(c, "pl.play", if playing { "Pause" } else { "Play" }, "");
    controls::name_control(c, "pl.next", "Next", "");
    controls::name_control(c, "pl.repeat", "Repeat", match st.repeat {
        RepeatMode::Off => "off",
        RepeatMode::All => "all",
        RepeatMode::One => "this song",
    });
    controls::end_group(c);
    let sw = (b.w - 2.0 * (left_w + 120.0) - 120.0).clamp(160.0, 560.0);
    let sy = b.y + b.h - 32.0;
    let pos = st.position();
    let dur = st.dur.max(1);
    controls::slider(c, "pl.seek", rect(cx - sw / 2.0, sy, sw, 24.0), pos as f32, 0.0, dur as f32);
    controls::name_control(c, "pl.seek", "Position", &format!("{} of {}", duration(pos), duration(st.dur)));
    let mut tl = style(11.0, Weight::Regular, p.on_surface_variant, 50.0);
    tl.align = Align::End;
    text(c, &duration(pos), cx - sw / 2.0 - 8.0, sy + 16.0, tl);
    text(c, &duration(st.dur), cx + sw / 2.0 + 8.0, sy + 16.0, style(11.0, Weight::Regular, p.on_surface_variant, 50.0));
    // The volume, on the right.
    if b.w > 700.0 {
        let vw = 110.0;
        let vx = b.x + b.w - vw - 24.0;
        let icon = if st.muted || st.volume <= 0.001 { "volume_off" } else if st.volume < 0.5 { "volume_down" } else { "volume_up" };
        controls::icon_button(c, "pl.mute", rect(vx - 44.0, b.y + (b.h - 36.0) / 2.0, 36.0, 36.0), icon);
        controls::slider(c, "pl.vol", rect(vx, b.y + (b.h - 24.0) / 2.0, vw, 24.0), st.volume, 0.0, 1.0);
        controls::name_control(c, "pl.mute", if st.muted { "Sound on" } else { "Mute" }, "");
        controls::name_control(c, "pl.vol", "Volume", &format!("{} %", (st.volume * 100.0).round()));
    }
}

// ---- over everything ----

fn toast(a: &mut App, c: &Canvas, p: &Palette, win: Rect) {
    let Some((msg, until)) = &a.toast else { return };
    if host::now_ms() >= *until {
        return;
    }
    let w = (c_measure(msg, 13.0) + 40.0).min(win.w - 40.0);
    let r = rect(win.x + (win.w - w) / 2.0, win.y + win.h - 140.0, w, 40.0);
    c.shadow(r, radii(20.0), 6.0);
    c.rect(r, radii(20.0), fill(p.on_surface));
    let mut st = style(13.0, Weight::Medium, p.surface, w - 32.0);
    st.align = Align::Center;
    text(c, msg, r.x + w / 2.0, r.y + 25.0, st);
}

fn menu(a: &mut App, c: &Canvas, p: &Palette, win: Rect) {
    let Some(m) = &a.menu else { return };
    let w = 260.0;
    let ih = 36.0;
    let h = m.items.len() as f32 * ih + 12.0;
    let x = m.at.x.min(win.x + win.w - w - 8.0).max(8.0);
    let y = if m.at.y + h > win.y + win.h - 8.0 { (m.at.y - h).max(8.0) } else { m.at.y };
    let r = rect(x, y, w, h);
    c.shadow(r, radii(12.0), 8.0);
    c.rect(r, radii(12.0), fill(p.surface));
    let mut rects = Vec::new();
    controls::begin_group(c, "menu", GroupKind::Menu, "");
    for (i, (label, act)) in m.items.iter().enumerate() {
        let ir = rect(x + 6.0, y + 6.0 + i as f32 * ih, w - 12.0, ih);
        let hot = a.hover.map_or(false, |pt| contains(&ir, &pt));
        if hot && act.is_some() {
            c.rect(ir, radii(8.0), fill(alpha(p.on_surface, 0x14)));
        }
        let color = if act.is_some() { p.on_surface } else { p.on_surface_variant };
        text(c, label, ir.x + 12.0, ir.y + 23.0, style(13.0, Weight::Regular, color, ir.w - 24.0));
        let spec = RegionSpec { kind: RegionKind::MenuItem, name: label.clone(), description: String::new(), selected: false, enabled: act.is_some(), opens_menu: false, has_menu: false };
        controls::region(c, &format!("menu/{i}"), ir, &spec);
        rects.push(ir);
    }
    controls::end_group(c);
    a.menu_rects = rects;
}

fn dialog(a: &mut App, c: &Canvas, p: &Palette, win: Rect) {
    let Some(d) = &a.dialog else { return };
    c.rect(win, radii(0.0), fill(alpha(0xff000000, 0x55)));
    let w = 380.0f32.min(win.w - 32.0);
    let h = 196.0;
    let r = rect(win.x + (win.w - w) / 2.0, win.y + (win.h - h) / 2.0, w, h);
    c.shadow(r, radii(16.0), 12.0);
    c.rect(r, radii(16.0), fill(p.surface));
    let (title, body, ok, field) = match &d.kind {
        DialogKind::New(t) => ("New playlist", if t.is_empty() { String::new() } else { format!("With {}", plural(t.len(), "song", "songs")) }, "Create", true),
        DialogKind::Rename(_) => ("Rename the playlist", String::new(), "Rename", true),
        DialogKind::Delete(i) => (
            "Delete the playlist?",
            format!("“{}” goes. Its songs stay in your library.", a.playlists.get(*i).map(|x| x.name.as_str()).unwrap_or("")),
            "Delete",
            false,
        ),
    };
    controls::begin_group(c, "dialog", GroupKind::Dialog, title);
    text(c, title, r.x + 24.0, r.y + 40.0, style(19.0, Weight::Bold, p.on_surface, w - 48.0));
    if field {
        controls::text_field(c, "dlg.name", rect(r.x + 24.0, r.y + 64.0, w - 48.0, 44.0), &d.text, "Name");
        if !body.is_empty() {
            text(c, &body, r.x + 24.0, r.y + 128.0, style(12.0, Weight::Regular, p.on_surface_variant, w - 48.0));
        }
    } else {
        let mut st = style(14.0, Weight::Regular, p.on_surface_variant, w - 48.0);
        st.max_lines = 3;
        text(c, &body, r.x + 24.0, r.y + 76.0, st);
    }
    controls::button(c, "dlg.cancel", rect(r.x + w - 220.0, r.y + h - 60.0, 96.0, 40.0), "Cancel", None, Emphasis::Text);
    controls::button(c, "dlg.ok", rect(r.x + w - 116.0, r.y + h - 60.0, 96.0, 40.0), ok, None, Emphasis::Filled);
    controls::end_group(c);
    a.hits.push((win, Hit::Block));
}

// ---- input ----

pub fn pointer(a: &mut App, e: &PointerEvent) -> bool {
    match e {
        PointerEvent::Enter(pt) | PointerEvent::Motion(pt) => {
            a.hover = Some(*pt);
            let h = a.hit_at(pt);
            let in_menu = a.menu_rects.iter().position(|r| contains(r, pt));
            let changed = h != a.hovered || a.menu.is_some();
            a.hovered = h;
            let _ = in_menu;
            changed
        }
        PointerEvent::Leave => {
            a.hover = None;
            a.hovered = None;
            true
        }
        PointerEvent::Press((pt, MouseButton::Left)) => {
            if a.menu.is_some() {
                if let Some(i) = a.menu_rects.iter().position(|r| contains(r, pt)) {
                    let act = a.menu.as_ref().and_then(|m| m.items.get(i)).and_then(|(_, act)| act.clone());
                    if let Some(act) = act {
                        a.act(act);
                    }
                }
                a.menu = None;
                return true;
            }
            if a.dialog.is_some() {
                return false;
            }
            let h = a.hit_at(pt);
            a.press = Some((*pt, h));
            h.is_some()
        }
        PointerEvent::Release((pt, MouseButton::Left)) => {
            let Some((p0, h)) = a.press.take() else { return false };
            let Some(i) = h else { return false };
            if a.hit_at(pt) != Some(i) || (pt.x - p0.x).abs() > 8.0 || (pt.y - p0.y).abs() > 8.0 {
                return true;
            }
            let hit = a.hits[i].1.clone();
            click(a, hit, *pt);
            true
        }
        PointerEvent::Press((pt, MouseButton::Right)) => {
            a.menu = None;
            if a.dialog.is_some() {
                return true;
            }
            if let Some(i) = a.hit_at(pt) {
                let hit = a.hits[i].1.clone();
                context(a, hit, *pt);
            }
            true
        }
        PointerEvent::Scroll((pt, _dx, dy)) => {
            if a.menu.is_some() || a.dialog.is_some() {
                return true;
            }
            let scale = theme::current_metrics().scale;
            if contains(&a.content, pt) {
                let key = a.view().key();
                let v = (a.scroll.get(&key).copied().unwrap_or(0.0) + dy).clamp(0.0, a.max_scroll);
                a.scroll.insert(key, snap(v, scale));
                true
            } else if contains(&a.left, pt) {
                a.left_scroll = snap((a.left_scroll + dy).clamp(0.0, a.left_max), scale);
                true
            } else if contains(&a.right, pt) {
                a.right_scroll = snap((a.right_scroll + dy).clamp(0.0, a.right_max), scale);
                a.right_touched = host::now_ms();
                true
            } else {
                false
            }
        }
        _ => false,
    }
}

fn click(a: &mut App, hit: Hit, pt: Point) {
    match hit {
        Hit::Go(v) => a.go(v),
        Hit::Play(i) => {
            let list = a.shown.clone();
            let shuffle = a.status.shuffle;
            play_from(a, &list, i, shuffle);
        }
        Hit::QueueJump(i) => {
            media::jump(i as u32);
            a.refresh_status();
        }
        Hit::Sort(k) => {
            if k == SongSort::Default {
                a.sort = (SongSort::Default, true);
            } else if a.sort.0 == k {
                a.sort.1 = !a.sort.1;
            } else {
                a.sort = (k, true);
            }
            a.resort();
        }
        Hit::Back => a.back(),
        Hit::NewPlaylist => a.dialog = Some(Dialog { kind: DialogKind::New(Vec::new()), text: String::new() }),
        Hit::Choose => {
            let _ = files::request(FOLDER);
        }
        Hit::PlayAll(t, shuffle) => a.play_list(&t, 0, shuffle),
        Hit::Enqueue(t) => a.enqueue(&t, false),
        Hit::MenuFor(t) => a.track_menu(pt, t, None),
        Hit::PlaylistMenu(i) => playlist_menu(a, pt, i),
        Hit::Block => {}
    }
}

/// A song clicked in a list: that list becomes the queue, from it; shuffle stays as it is.
fn play_from(a: &mut App, list: &[usize], i: usize, shuffle: bool) {
    let items: Vec<Item> = list.iter().map(|&t| a.item(t)).collect();
    if items.is_empty() {
        return;
    }
    if let Err(e) = media::set_queue(&items, i.min(items.len() - 1) as u32, true) {
        a.toast(&format!("Can't play: {e}"));
    }
    let _ = shuffle;
    a.refresh_queue();
    a.refresh_status();
}

fn playlist_menu(a: &mut App, pt: Point, i: usize) {
    a.menu = Some(Menu {
        at: pt,
        items: vec![
            ("Play".into(), Some(MenuAct::PlayPlaylist(i, false))),
            ("Shuffle".into(), Some(MenuAct::PlayPlaylist(i, true))),
            ("Rename…".into(), Some(MenuAct::Rename(i))),
            ("Delete…".into(), Some(MenuAct::Delete(i))),
        ],
    });
}

fn context(a: &mut App, hit: Hit, pt: Point) {
    match hit {
        Hit::Play(i) => {
            let Some(&t) = a.shown.get(i) else { return };
            let in_pl = if let View::Playlist(pl) = a.view() {
                let pl = *pl;
                // The row's index in the playlist (the list shown is the playlist's, in order).
                Some((pl, i))
            } else {
                None
            };
            a.track_menu(pt, vec![t], in_pl);
        }
        Hit::Go(View::Album(k)) => {
            if let Some(al) = a.lib.album(&k) {
                let t = al.tracks.clone();
                a.track_menu(pt, t, None);
            }
        }
        Hit::Go(View::Artist(n)) => {
            if let Some(g) = a.lib.artist(&n) {
                let t = g.tracks.clone();
                a.track_menu(pt, t, None);
            }
        }
        Hit::Go(View::Genre(n)) => {
            if let Some(g) = a.lib.genres.iter().find(|g| g.name == n) {
                let t = g.tracks.clone();
                a.track_menu(pt, t, None);
            }
        }
        Hit::Go(View::Year(n)) => {
            if let Some(g) = a.lib.years.iter().find(|g| g.name == n) {
                let t = g.tracks.clone();
                a.track_menu(pt, t, None);
            }
        }
        Hit::Go(View::Playlist(i)) | Hit::PlaylistMenu(i) => playlist_menu(a, pt, i),
        Hit::QueueJump(i) => a.queue_menu(pt, i),
        Hit::PlayAll(t, _) => a.track_menu(pt, t, None),
        _ => {}
    }
}

pub fn key(a: &mut App, e: &KeyEvent) -> bool {
    if !e.pressed {
        return false;
    }
    match e.sym {
        ESCAPE => {
            if a.menu.is_some() {
                a.menu = None;
            } else if a.dialog.is_some() {
                a.dialog = None;
            } else if a.views.len() > 1 {
                a.back();
            } else {
                return false;
            }
            true
        }
        _ if a.dialog.is_some() => false,
        SPACE | AUDIO_PLAY => {
            media::toggle();
            a.refresh_status();
            true
        }
        AUDIO_NEXT => {
            media::next();
            a.refresh_status();
            true
        }
        AUDIO_PREV => {
            media::previous();
            a.refresh_status();
            true
        }
        LEFT | RIGHT if a.status.current.is_some() => {
            let pos = a.status.position() as i64 + if e.sym == LEFT { -10_000 } else { 10_000 };
            media::seek(pos.max(0) as u64);
            a.refresh_status();
            true
        }
        KEY_F if e.mods.contains(crate::stillwater::plugin::input_types::Modifiers::CTRL) => {
            controls::focus("search");
            true
        }
        _ => false,
    }
}

pub fn control(a: &mut App, _s: &Surface, id: &str, v: ControlValue) {
    match (id, v) {
        ("frame.page", ControlValue::Edited(page)) => {
            log(&format!("page {page}"));
            a.menu = None;
            a.views = vec![if a.granted || !a.lib.tracks.is_empty() { View::from_page(&page) } else { View::Welcome }];
        }
        ("search", ControlValue::Edited(t)) | ("search", ControlValue::Submitted(t)) => {
            a.query = t;
            if a.query.trim().is_empty() {
                if a.view() == &View::Search {
                    a.back();
                }
            } else if a.view() != &View::Search {
                a.go(View::Search);
            }
            a.scroll.remove(&View::Search.key());
        }
        ("back", _) => a.back(),
        ("plist.new", _) => a.dialog = Some(Dialog { kind: DialogKind::New(Vec::new()), text: String::new() }),
        (pl, _) if pl.strip_prefix("plist.").is_some_and(|n| n.parse::<usize>().is_ok()) => {
            let i: usize = pl["plist.".len()..].parse().unwrap_or(0);
            if i < a.playlists.len() && a.view() != &View::Playlist(i) {
                a.menu = None;
                a.go(View::Playlist(i));
            }
        }
        ("pl.play", _) => {
            if a.status.current.is_none() && a.queue.is_empty() {
                let t = a.sorted_songs.clone();
                a.play_list(&t, 0, a.status.shuffle);
            } else {
                media::toggle();
            }
        }
        ("pl.prev", _) => media::previous(),
        ("pl.next", _) => media::next(),
        ("pl.shuffle", _) => media::set_shuffle(!a.status.shuffle),
        ("pl.repeat", _) => media::set_repeat(match a.status.repeat {
            RepeatMode::Off => RepeatMode::All,
            RepeatMode::All => RepeatMode::One,
            RepeatMode::One => RepeatMode::Off,
        }),
        ("pl.seek", ControlValue::Changed(v)) => media::seek(v.max(0.0) as u64),
        ("pl.vol", ControlValue::Changed(v)) => {
            media::set_volume(v);
            if a.status.muted {
                media::set_muted(false);
            }
        }
        ("pl.mute", _) => media::set_muted(!a.status.muted),
        ("hdr.play", _) => {
            let t = a.header_tracks.clone();
            a.play_list(&t, 0, false);
        }
        ("hdr.shuffle", _) => {
            let t = a.header_tracks.clone();
            a.play_list(&t, 0, true);
        }
        ("hdr.more", _) => {
            let t = a.header_tracks.clone();
            let at = a.hover.unwrap_or(Point { x: a.content.x + 280.0, y: a.content.y + 120.0 });
            a.track_menu(at, t, None);
        }
        ("hdr.rename", _) => {
            if let Some(pl) = a.header_pl {
                a.act(MenuAct::Rename(pl));
            }
        }
        ("hdr.delete", _) => {
            if let Some(pl) = a.header_pl {
                a.act(MenuAct::Delete(pl));
            }
        }
        ("hdr.clear", _) => {
            let _ = media::set_queue(&[], 0, false);
            a.refresh_queue();
        }
        ("hdr.saveq", _) => {
            let tracks: Vec<usize> = (0..a.queue.len()).filter_map(|i| a.queue_track(i)).collect();
            a.dialog = Some(Dialog { kind: DialogKind::New(tracks), text: String::new() });
        }
        ("hdr.choose", _) | ("lib.folder", _) => {
            if let Err(e) = files::request(FOLDER) {
                a.toast(&e);
            }
        }
        ("lib.rescan", _) => {
            if a.granted {
                a.start_scan();
            } else {
                let _ = files::request(FOLDER);
            }
        }
        ("dlg.name", ControlValue::Edited(t)) => {
            if let Some(d) = a.dialog.as_mut() {
                d.text = t;
            }
        }
        ("dlg.name", ControlValue::Submitted(t)) => {
            if let Some(d) = a.dialog.as_mut() {
                d.text = t;
            }
            a.dialog_ok();
        }
        ("dlg.ok", _) => a.dialog_ok(),
        ("dlg.cancel", _) => a.dialog = None,
        _ => return,
    }
    if id.starts_with("pl.") || id.starts_with("hdr.") {
        a.refresh_status();
    }
}
