//! App icons for the tile drag's card and the plugin's ICON nodes (a
//! minimize's icon): the shell sends each app's icon path (as it resolved
//! it for the dock). Each is decoded — PNG through `image`, SVG through
//! `resvg` — at the card's icon size on a worker thread as soon as its path
//! arrives, so the first minimize of an app doesn't rasterize it inside a
//! frame; only the upload (128² px) happens when it's first drawn.

use std::collections::{HashMap, HashSet};
use std::sync::mpsc::{channel, Receiver, Sender};

use smithay::backend::allocator::Fourcc;
use smithay::backend::renderer::gles::{GlesRenderer, GlesTexture};
use smithay::backend::renderer::ImportMem;

/// Rasterized at this many px (the card's icon at up to 2x).
const ICON_PX: u32 = 128;

type Pixels = Option<(Vec<u8>, u32, u32)>;

/// The decoding thread: paths in (or what a handed over file holds), (app, path, pixels) out.
struct Worker {
    jobs: Sender<(String, String, Option<Vec<u8>>)>,
    done: Receiver<(String, String, Pixels)>,
}

impl Worker {
    fn start() -> Option<Worker> {
        let (jobs, rx) = channel::<(String, String, Option<Vec<u8>>)>();
        let (tx, done) = channel();
        std::thread::Builder::new()
            .name("icon-decode".into())
            .spawn(move || {
                for (app, path, data) in rx {
                    let px = match data {
                        Some(d) => decode(&d, false, ICON_PX),
                        None => rasterize(&path),
                    };
                    if tx.send((app, path, px)).is_err() {
                        break;
                    }
                }
            })
            .ok()?;
        Some(Worker { jobs, done })
    }
}

#[derive(Default)]
pub struct IconCache {
    paths: HashMap<String, String>,
    textures: HashMap<String, Option<GlesTexture>>,
    /// Decoded, waiting for their upload.
    decoded: HashMap<String, Pixels>,
    /// Sent to the worker, not back yet.
    in_flight: HashSet<String>,
    worker: Option<Worker>,
}

impl IconCache {
    /// A file handed over open (/proc/self/fd/N, from an interface in a process of its own) is the caller's to close, and its
    /// number soon another file's: read here, and known by what it holds.
    pub fn set_path(&mut self, app_id: &str, path: &str) {
        let data = path.starts_with("/proc/self/fd/").then(|| std::fs::read(path).unwrap_or_default());
        let named = data.as_ref().map(|d| {
            use std::hash::{Hash, Hasher};
            let mut h = std::collections::hash_map::DefaultHasher::new();
            d.hash(&mut h);
            format!("handed over: {:016x}", h.finish())
        });
        let path = named.as_deref().unwrap_or(path);
        if self.paths.get(app_id).map(String::as_str) == Some(path) {
            return;
        }
        self.paths.insert(app_id.to_string(), path.to_string());
        self.textures.remove(app_id);
        self.decoded.remove(app_id);
        if self.worker.is_none() {
            self.worker = Worker::start();
        }
        if let Some(w) = &self.worker {
            if w.jobs.send((app_id.to_string(), path.to_string(), data)).is_ok() {
                self.in_flight.insert(app_id.to_string());
            }
        }
    }

    /// Takes what the worker finished (dropping any whose path has changed).
    fn collect(&mut self) {
        let Some(w) = &self.worker else { return };
        while let Ok((app, path, px)) = w.done.try_recv() {
            if self.paths.get(&app) == Some(&path) {
                self.in_flight.remove(&app);
                self.decoded.insert(app, px);
            }
        }
    }

    pub fn get(&mut self, renderer: &mut GlesRenderer, app_id: &str) -> Option<GlesTexture> {
        if let Some(t) = self.textures.get(app_id) {
            return t.clone();
        }
        self.collect();
        let px = match self.decoded.remove(app_id) {
            Some(px) => px,
            // Still decoding: nothing this frame rather than a stall (it
            // arrives within a few frames).
            None if self.in_flight.contains(app_id) => return None,
            None => self.paths.get(app_id).and_then(|p| rasterize(p)),
        };
        let tex = px.and_then(|(px, w, h)| renderer.import_memory(&px, Fourcc::Abgr8888, (w as i32, h as i32).into(), false).ok());
        self.textures.insert(app_id.to_string(), tex.clone());
        tex
    }
}

/// RGBA8 (premultiplied) pixels of the icon at ICON_PX.
fn rasterize(path: &str) -> Option<(Vec<u8>, u32, u32)> {
    rasterize_at(path, ICON_PX)
}

/// RGBA8 (premultiplied) pixels of the icon fitted in a `px` square, centred
/// (what the plugin's own drawing asks for: the launcher's grid).
pub fn rasterize_at(path: &str, px_size: u32) -> Option<(Vec<u8>, u32, u32)> {
    // By what it holds: a file handed over open has no name (/proc/self/fd/N).
    let data = std::fs::read(path).ok()?;
    decode(&data, path.ends_with(".svg") || path.ends_with(".svgz"), px_size)
}

fn decode(data: &[u8], svg: bool, px_size: u32) -> Option<(Vec<u8>, u32, u32)> {
    let picture = if svg { None } else { image::load_from_memory(data).ok() };
    let Some(picture) = picture else {
        let tree = resvg::usvg::Tree::from_data(data, &resvg::usvg::Options::default()).ok()?;
        let size = tree.size();
        let s = px_size as f32 / size.width().max(size.height()).max(1.0);
        let mut pixmap = resvg::tiny_skia::Pixmap::new(px_size, px_size)?;
        let dx = (px_size as f32 - size.width() * s) / 2.0;
        let dy = (px_size as f32 - size.height() * s) / 2.0;
        resvg::render(&tree, resvg::tiny_skia::Transform::from_row(s, 0.0, 0.0, s, dx, dy), &mut pixmap.as_mut());
        return Some((pixmap.take(), px_size, px_size));
    };
    {
        let img = picture.resize(px_size, px_size, image::imageops::FilterType::Triangle).to_rgba8();
        let (w, h) = img.dimensions();
        let mut px = img.into_raw();
        // Premultiply, as everything the renderer blends is.
        for p in px.chunks_exact_mut(4) {
            let a = p[3] as u32;
            for c in &mut p[..3] {
                *c = ((*c as u32 * a + 127) / 255) as u8;
            }
        }
        if w == px_size && h == px_size {
            return Some((px, w, h));
        }
        // Not square: centred in one.
        let mut sq = vec![0u8; (px_size * px_size * 4) as usize];
        let (ox, oy) = ((px_size - w) / 2, (px_size - h) / 2);
        for y in 0..h {
            let src = (y * w * 4) as usize;
            let dst = (((y + oy) * px_size + ox) * 4) as usize;
            sq[dst..dst + (w * 4) as usize].copy_from_slice(&px[src..src + (w * 4) as usize]);
        }
        Some((sq, px_size, px_size))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::fd::AsRawFd;

    fn wait(c: &mut IconCache, app: &str) -> Pixels {
        for _ in 0..500 {
            c.collect();
            if let Some(p) = c.decoded.get(app) {
                return p.clone();
            }
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        panic!("not decoded");
    }

    /// A handed over file is closed, and its number used again, before the worker comes to it.
    #[test]
    fn handed_over() {
        let mut c = IconCache::default();
        let file = std::env::temp_dir().join(format!("stillwater-icon-{}.png", std::process::id()));
        for color in [[255u8, 0, 0, 255], [0, 0, 255, 255]] {
            image::RgbaImage::from_pixel(16, 16, image::Rgba(color)).save(&file).unwrap();
            let f = std::fs::File::open(&file).unwrap();
            c.set_path("app", &format!("/proc/self/fd/{}", f.as_raw_fd()));
            drop(f);
            let (px, w, h) = wait(&mut c, "app").expect("a picture");
            assert_eq!((w, h, &px[..4]), (ICON_PX, ICON_PX, &color[..]));
        }
        std::fs::remove_file(&file).unwrap();
    }
}
