//! The library: every track the host's scan found, grouped into albums, artists, genres and years;
//! playlists; what was played. Kept in the app's storage as plain text (one track a line, fields
//! split by tabs), so a library of 50000 tracks stays within the 16 MiB quota.

use std::collections::HashMap;

#[derive(Clone, Default, Debug)]
pub struct Track {
    pub path: String,
    pub title: String,
    pub artist: String,
    pub album: String,
    pub album_artist: String,
    pub genre: String,
    pub composer: String,
    pub year: u32,
    pub track: u32,
    pub disc: u32,
    pub dur: u32,
    pub codec: String,
    pub bitrate: u32,
    pub rate: u32,
    pub size: u64,
    pub modified: i64,
    pub cover: bool,
}

impl Track {
    /// The title, else the file name without its extension.
    pub fn name(&self) -> String {
        if !self.title.is_empty() {
            return self.title.clone();
        }
        let file = self.path.rsplit('/').next().unwrap_or(&self.path);
        file.rsplit_once('.').map(|(s, _)| s).unwrap_or(file).to_string()
    }
    pub fn artist_name(&self) -> &str {
        if !self.artist.is_empty() {
            &self.artist
        } else if !self.album_artist.is_empty() {
            &self.album_artist
        } else {
            "Unknown artist"
        }
    }
    pub fn dir(&self) -> &str {
        self.path.rsplit_once('/').map(|(d, _)| d).unwrap_or("")
    }
    /// The album's folder: dir(), or its parent when dir() is one disc of it ("Album/CD2").
    pub fn album_dir(&self) -> &str {
        let d = self.dir();
        match d.rsplit_once('/') {
            Some((up, last)) if is_disc_folder(last) => up,
            None if is_disc_folder(d) => "",
            _ => d,
        }
    }
}

/// "CD1", "Disc 2", "disk_3", "cd 01": a folder holding one disc of an album.
pub fn is_disc_folder(name: &str) -> bool {
    let l = name.to_ascii_lowercase();
    let Some(rest) = ["disc", "disk", "cd"].iter().find_map(|p| l.strip_prefix(p)) else { return false };
    let rest = rest.trim_start_matches([' ', '_', '-', '.']);
    !rest.is_empty() && rest.bytes().all(|b| b.is_ascii_digit())
}

#[derive(Clone, Default)]
pub struct Album {
    pub key: String,
    pub title: String,
    pub artist: String,
    pub year: u32,
    pub genre: String,
    pub tracks: Vec<usize>,
    /// A track with a picture (its own or its folder's).
    pub cover: Option<usize>,
    pub dur: u64,
}

#[derive(Clone, Default)]
pub struct Group {
    pub name: String,
    pub tracks: Vec<usize>,
    pub albums: Vec<usize>,
}

#[derive(Default)]
pub struct Library {
    pub tracks: Vec<Track>,
    pub by_path: HashMap<String, usize>,
    pub albums: Vec<Album>,
    pub album_by_key: HashMap<String, usize>,
    pub album_of: Vec<usize>,
    pub artists: Vec<Group>,
    pub genres: Vec<Group>,
    pub years: Vec<Group>,
    /// Every track, by artist, album, disc and number: the Songs page's default order.
    pub songs: Vec<usize>,
}

pub fn fold(s: &str) -> String {
    s.to_lowercase()
}

/// For sorting names: case folded, a leading "the " ignored.
pub fn sort_key(s: &str) -> String {
    let l = s.trim().to_lowercase();
    l.strip_prefix("the ").map(|r| r.to_string()).unwrap_or(l)
}

impl Library {
    pub fn upsert(&mut self, t: Track) {
        if let Some(&i) = self.by_path.get(&t.path) {
            self.tracks[i] = t;
        } else {
            self.by_path.insert(t.path.clone(), self.tracks.len());
            self.tracks.push(t);
        }
    }

    pub fn remove_paths(&mut self, paths: &[String]) {
        if paths.is_empty() {
            return;
        }
        let gone: std::collections::HashSet<&str> = paths.iter().map(|s| s.as_str()).collect();
        self.tracks.retain(|t| !gone.contains(t.path.as_str()));
        self.by_path = self.tracks.iter().enumerate().map(|(i, t)| (t.path.clone(), i)).collect();
    }

    /// Groups again after the tracks changed.
    pub fn rebuild(&mut self) {
        self.by_path = self.tracks.iter().enumerate().map(|(i, t)| (t.path.clone(), i)).collect();
        // Albums: by title and album artist; without an album artist, by title and folder (so a
        // compilation's tracks stay together, and two "Greatest Hits" don't merge).
        let mut albums: Vec<Album> = Vec::new();
        let mut by_key: HashMap<String, usize> = HashMap::new();
        let mut album_of = vec![0usize; self.tracks.len()];
        for (i, t) in self.tracks.iter().enumerate() {
            let who = if !t.album_artist.is_empty() { fold(&t.album_artist) } else { format!("dir:{}", fold(t.album_dir())) };
            let key = format!("{}\u{1}{}", fold(&t.album), who);
            let a = *by_key.entry(key.clone()).or_insert_with(|| {
                albums.push(Album { key, ..Default::default() });
                albums.len() - 1
            });
            albums[a].tracks.push(i);
            album_of[i] = a;
        }
        for a in albums.iter_mut() {
            let ts = &self.tracks;
            a.tracks.sort_by(|&x, &y| {
                let (p, q) = (&ts[x], &ts[y]);
                (p.disc, p.track, sort_key(&p.name())).cmp(&(q.disc, q.track, sort_key(&q.name())))
            });
            let first = &ts[a.tracks[0]];
            a.title = if !first.album.is_empty() {
                first.album.clone()
            } else {
                let d = first.album_dir();
                let n = d.rsplit('/').next().unwrap_or(d);
                if n.is_empty() { "Unknown album".into() } else { n.to_string() }
            };
            a.artist = if !first.album_artist.is_empty() {
                first.album_artist.clone()
            } else {
                let artist = first.artist_name().to_string();
                if a.tracks.iter().all(|&i| ts[i].artist_name() == artist) { artist } else { "Various artists".into() }
            };
            a.year = a.tracks.iter().map(|&i| ts[i].year).filter(|&y| y > 0).min().unwrap_or(0);
            a.genre = a.tracks.iter().map(|&i| ts[i].genre.clone()).find(|g| !g.is_empty()).unwrap_or_default();
            a.cover = a.tracks.iter().copied().find(|&i| ts[i].cover);
            a.dur = a.tracks.iter().map(|&i| u64::from(ts[i].dur)).sum();
        }
        // Albums by artist, then year, then title.
        let mut order: Vec<usize> = (0..albums.len()).collect();
        order.sort_by(|&x, &y| {
            let (p, q) = (&albums[x], &albums[y]);
            (sort_key(&p.artist), p.year, sort_key(&p.title)).cmp(&(sort_key(&q.artist), q.year, sort_key(&q.title)))
        });
        let mut remap = vec![0usize; albums.len()];
        for (new, &old) in order.iter().enumerate() {
            remap[old] = new;
        }
        let mut sorted: Vec<Album> = order.iter().map(|&i| std::mem::take(&mut albums[i])).collect();
        for a in album_of.iter_mut() {
            *a = remap[*a];
        }
        self.album_by_key = sorted.iter().enumerate().map(|(i, a)| (a.key.clone(), i)).collect();

        // Artists: each track's artist, and each album's artist (so an album artist with only
        // guest appearances on their tracks still has a page).
        let mut artists: HashMap<String, Group> = HashMap::new();
        for (i, t) in self.tracks.iter().enumerate() {
            let g = artists.entry(fold(t.artist_name())).or_insert_with(|| Group { name: t.artist_name().to_string(), ..Default::default() });
            g.tracks.push(i);
        }
        for (ai, a) in sorted.iter().enumerate() {
            if fold(&a.artist) != "various artists" {
                artists.entry(fold(&a.artist)).or_insert_with(|| Group { name: a.artist.clone(), ..Default::default() }).albums.push(ai);
            }
            for &ti in &a.tracks {
                if let Some(g) = artists.get_mut(&fold(self.tracks[ti].artist_name())) {
                    if g.albums.last() != Some(&ai) && !g.albums.contains(&ai) {
                        g.albums.push(ai);
                    }
                }
            }
        }
        let mut artists: Vec<Group> = artists.into_values().collect();
        artists.sort_by_key(|g| sort_key(&g.name));

        // Genres and years.
        let mut genres: HashMap<String, Group> = HashMap::new();
        let mut years: HashMap<u32, Group> = HashMap::new();
        for (i, t) in self.tracks.iter().enumerate() {
            if !t.genre.is_empty() {
                genres.entry(fold(&t.genre)).or_insert_with(|| Group { name: t.genre.clone(), ..Default::default() }).tracks.push(i);
            }
            if t.year > 0 {
                years.entry(t.year).or_insert_with(|| Group { name: t.year.to_string(), ..Default::default() }).tracks.push(i);
            }
        }
        let mut genres: Vec<Group> = genres.into_values().collect();
        let mut years: Vec<Group> = years.into_values().collect();
        for g in genres.iter_mut().chain(years.iter_mut()) {
            let mut seen = Vec::new();
            for &ti in &g.tracks {
                let a = album_of[ti];
                if !seen.contains(&a) {
                    seen.push(a);
                }
            }
            seen.sort();
            g.albums = seen;
        }
        genres.sort_by_key(|g| sort_key(&g.name));
        years.sort_by(|a, b| b.name.cmp(&a.name));
        for g in artists.iter_mut().chain(genres.iter_mut()).chain(years.iter_mut()) {
            g.albums.sort();
            g.tracks.sort_by_key(|&ti| (album_of[ti], sorted[album_of[ti]].tracks.iter().position(|&x| x == ti).unwrap_or(0)));
        }

        let mut songs = Vec::with_capacity(self.tracks.len());
        for a in &sorted {
            songs.extend_from_slice(&a.tracks);
        }
        std::mem::swap(&mut self.albums, &mut sorted);
        self.album_of = album_of;
        self.artists = artists;
        self.genres = genres;
        self.years = years;
        self.songs = songs;
    }

    pub fn album(&self, key: &str) -> Option<&Album> {
        self.album_by_key.get(key).map(|&i| &self.albums[i])
    }
    pub fn artist(&self, name: &str) -> Option<&Group> {
        let f = fold(name);
        self.artists.iter().find(|g| fold(&g.name) == f)
    }

    // ---- storage ----
    pub fn save(&self) -> Vec<u8> {
        let mut out = String::with_capacity(self.tracks.len() * 160);
        out.push_str("swmusic 1\n");
        for t in &self.tracks {
            let f = [
                esc(&t.path), esc(&t.title), esc(&t.artist), esc(&t.album), esc(&t.album_artist), esc(&t.genre), esc(&t.composer),
                t.year.to_string(), t.track.to_string(), t.disc.to_string(), t.dur.to_string(), esc(&t.codec), t.bitrate.to_string(),
                t.rate.to_string(), t.size.to_string(), t.modified.to_string(), (t.cover as u8).to_string(),
            ];
            out.push_str(&f.join("\t"));
            out.push('\n');
        }
        out.into_bytes()
    }
    pub fn load(bytes: &[u8]) -> Library {
        let mut lib = Library::default();
        let text = String::from_utf8_lossy(bytes);
        let mut lines = text.lines();
        if lines.next() != Some("swmusic 1") {
            return lib;
        }
        for line in lines {
            let f: Vec<&str> = line.split('\t').collect();
            if f.len() < 17 {
                continue;
            }
            let n = |s: &str| s.parse::<u64>().unwrap_or(0);
            lib.tracks.push(Track {
                path: unesc(f[0]),
                title: unesc(f[1]),
                artist: unesc(f[2]),
                album: unesc(f[3]),
                album_artist: unesc(f[4]),
                genre: unesc(f[5]),
                composer: unesc(f[6]),
                year: n(f[7]) as u32,
                track: n(f[8]) as u32,
                disc: n(f[9]) as u32,
                dur: n(f[10]) as u32,
                codec: unesc(f[11]),
                bitrate: n(f[12]) as u32,
                rate: n(f[13]) as u32,
                size: n(f[14]),
                modified: f[15].parse().unwrap_or(0),
                cover: f[16] == "1",
            });
        }
        lib.rebuild();
        lib
    }
}

pub fn esc(s: &str) -> String {
    let mut o = String::with_capacity(s.len());
    for c in s.chars() {
        match c {
            '\\' => o.push_str("\\\\"),
            '\t' => o.push_str("\\t"),
            '\n' => o.push_str("\\n"),
            '\r' => o.push_str("\\r"),
            c => o.push(c),
        }
    }
    o
}

pub fn unesc(s: &str) -> String {
    let mut o = String::with_capacity(s.len());
    let mut it = s.chars();
    while let Some(c) = it.next() {
        if c != '\\' {
            o.push(c);
            continue;
        }
        match it.next() {
            Some('t') => o.push('\t'),
            Some('n') => o.push('\n'),
            Some('r') => o.push('\r'),
            Some(x) => o.push(x),
            None => {}
        }
    }
    o
}

// ---- playlists ----

#[derive(Clone, Default)]
pub struct Playlist {
    pub name: String,
    pub paths: Vec<String>,
}

pub fn save_playlists(pls: &[Playlist]) -> Vec<u8> {
    let mut out = String::from("swplaylists 1\n");
    for p in pls {
        out.push_str("P\t");
        out.push_str(&esc(&p.name));
        out.push('\n');
        for path in &p.paths {
            out.push_str("T\t");
            out.push_str(&esc(path));
            out.push('\n');
        }
    }
    out.into_bytes()
}

pub fn load_playlists(bytes: &[u8]) -> Vec<Playlist> {
    let text = String::from_utf8_lossy(bytes);
    let mut lines = text.lines();
    let mut out: Vec<Playlist> = Vec::new();
    if lines.next() != Some("swplaylists 1") {
        return out;
    }
    for line in lines {
        if let Some(name) = line.strip_prefix("P\t") {
            out.push(Playlist { name: unesc(name), paths: Vec::new() });
        } else if let (Some(path), Some(p)) = (line.strip_prefix("T\t"), out.last_mut()) {
            p.paths.push(unesc(path));
        }
    }
    out
}

// ---- what was played ----

#[derive(Default)]
pub struct Stats {
    /// path -> (plays, last played: seconds since the epoch)
    pub plays: HashMap<String, (u32, i64)>,
    /// Most recent first.
    pub recent: Vec<(String, i64)>,
}

impl Stats {
    pub fn played(&mut self, path: &str, now: i64) {
        let e = self.plays.entry(path.to_string()).or_insert((0, 0));
        e.0 += 1;
        e.1 = now;
        self.recent.retain(|(p, _)| p != path);
        self.recent.insert(0, (path.to_string(), now));
        self.recent.truncate(300);
    }
    pub fn save(&self) -> Vec<u8> {
        let mut out = String::from("swstats 1\n");
        for (p, (n, t)) in &self.plays {
            out.push_str(&format!("C\t{}\t{}\t{}\n", n, t, esc(p)));
        }
        for (p, t) in &self.recent {
            out.push_str(&format!("R\t{}\t{}\n", t, esc(p)));
        }
        out.into_bytes()
    }
    pub fn load(bytes: &[u8]) -> Stats {
        let mut s = Stats::default();
        let text = String::from_utf8_lossy(bytes);
        let mut lines = text.lines();
        if lines.next() != Some("swstats 1") {
            return s;
        }
        for line in lines {
            let f: Vec<&str> = line.splitn(4, '\t').collect();
            match (f.first().copied(), f.len()) {
                (Some("C"), 4) => {
                    s.plays.insert(unesc(f[3]), (f[1].parse().unwrap_or(0), f[2].parse().unwrap_or(0)));
                }
                (Some("R"), 3) => s.recent.push((unesc(f[2]), f[1].parse().unwrap_or(0))),
                _ => {}
            }
        }
        s
    }
}

// ---- text ----

pub fn duration(ms: u64) -> String {
    let s = ms / 1000;
    if s >= 3600 {
        format!("{}:{:02}:{:02}", s / 3600, (s / 60) % 60, s % 60)
    } else {
        format!("{}:{:02}", s / 60, s % 60)
    }
}

pub fn long_duration(ms: u64) -> String {
    if ms > 0 && ms < 60_000 {
        return format!("{} s", (ms + 500) / 1000);
    }
    let m = (ms + 30_000) / 60_000;
    if m >= 60 {
        format!("{} h {} min", m / 60, m % 60)
    } else {
        format!("{} min", m)
    }
}

pub fn plural(n: usize, one: &str, many: &str) -> String {
    format!("{} {}", n, if n == 1 { one } else { many })
}

/// Every word of the query is in the track's title, artist, album, album artist, genre or year.
pub fn matches(t: &Track, words: &[String]) -> bool {
    let hay = format!("{} {} {} {} {} {} {}", t.name(), t.artist, t.album, t.album_artist, t.genre, t.composer, t.year).to_lowercase();
    words.iter().all(|w| hay.contains(w.as_str()))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn round_trip() {
        let mut lib = Library::default();
        lib.upsert(Track { path: "a/b\tc.mp3".into(), title: "x\\y".into(), year: 1999, cover: true, ..Default::default() });
        let back = Library::load(&lib.save());
        assert_eq!(back.tracks[0].path, "a/b\tc.mp3");
        assert_eq!(back.tracks[0].title, "x\\y");
        assert_eq!(back.tracks[0].year, 1999);
        assert!(back.tracks[0].cover);
    }
}
