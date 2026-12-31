//! The blurs glass reads, all through one gaussian (`blur`):
//!
//! - `DesktopPicture`: the wallpaper or the desktop at half and quarter size,
//!   remade when an element of it changed.
//! - `LiveBlur`: what is under one glass below the chrome height, redone when
//!   damage reaches its region (`damaged_within`).
//! - `WindowPicture`: the slidebox. The windows layer in camera space; the
//!   windows tracker's damage is captured again and the picture blurred
//!   whole, once. A slide moves only where glass crops it.

use smithay::backend::allocator::Fourcc;
use smithay::backend::renderer::element::{Element, Id, RenderElement};
use smithay::backend::renderer::gles::{ffi, GlesRenderer, GlesTexProgram, GlesTexture, Uniform};
use smithay::backend::renderer::utils::CommitCounter;
use smithay::backend::renderer::{Bind, Color32F, Frame, Offscreen, Renderer, Texture};
use smithay::utils::{Buffer, Physical, Point, Rectangle, Scale, Size, Transform};

use super::blur_trace;
use super::shaders::Shaders;
use super::windows_damage::WindowsDamage;
use super::OutputElement;

type Rect = Rectangle<i32, Physical>;

/// A live blur captures at this fraction of the output's resolution.
const CAPTURE_FACTOR: f64 = 0.4;
/// The slidebox's: the near desktop picture's.
pub const WINDOW_FACTOR: f64 = 0.5;
/// Largest sigma (texels) blurred at one level; above it the source is
/// halved first (each halving halves the sigma).
const GAUSS_MAX_SIGMA: f32 = 8.0;

// ---- textures ----

pub fn set_clamp(renderer: &mut GlesRenderer, tex: &GlesTexture) {
    let id = tex.tex_id();
    let _ = renderer.with_context(|gl| unsafe {
        gl.BindTexture(ffi::TEXTURE_2D, id);
        gl.TexParameteri(ffi::TEXTURE_2D, ffi::TEXTURE_WRAP_S, ffi::CLAMP_TO_EDGE as i32);
        gl.TexParameteri(ffi::TEXTURE_2D, ffi::TEXTURE_WRAP_T, ffi::CLAMP_TO_EDGE as i32);
        gl.TexParameteri(ffi::TEXTURE_2D, ffi::TEXTURE_MIN_FILTER, ffi::LINEAR as i32);
        gl.TexParameteri(ffi::TEXTURE_2D, ffi::TEXTURE_MAG_FILTER, ffi::LINEAR as i32);
        gl.BindTexture(ffi::TEXTURE_2D, 0);
    });
}

// The sizes of shadows, blurs and snapshots come from the interface layer, and graphics memory
// counts against no process: a rect gone wild must not take the machine's. Without its texture
// an effect is drawn live or left out.
/// Texels of one texture at most (an 8K output and some).
const MOST_TEXELS: i64 = 40 << 20;
/// Texels in all our textures at most (2 GiB).
const MOST_TEXELS_ALIVE: i64 = 512 << 20;
/// Texels the pool keeps unused at most (256 MiB).
const MOST_TEXELS_KEPT: i64 = 64 << 20;

/// Texels of effects' textures drawn from one frame to the next at most (60 screens of 1080p).
const MOST_TEXELS_A_FRAME: i64 = 128 << 20;
thread_local!(static DRAWN: std::cell::Cell<i64> = const { std::cell::Cell::new(0) });

/// Whether an effect's texture of this size may still be drawn in this frame: hundreds of
/// screen-sized shadows made anew would hold it up for seconds.
pub fn time_for(size: Size<i32, Buffer>) -> bool {
    let n = DRAWN.get() + size.w.max(0) as i64 * size.h.max(0) as i64;
    DRAWN.set(n);
    n <= MOST_TEXELS_A_FRAME
}
/// Another frame begins.
pub fn time_again() { DRAWN.set(0) }

/// Whether a texture of this size may be made now.
pub fn room_for(w: i32, h: i32) -> bool {
    let n = w.max(0) as i64 * h.max(0) as i64;
    let alive = smithay::backend::renderer::gles::live_texels();
    let ok = n <= MOST_TEXELS && alive + n <= MOST_TEXELS_ALIVE;
    if !ok {
        static SAID: std::sync::Mutex<Option<std::time::Instant>> = std::sync::Mutex::new(None);
        let mut said = SAID.lock().unwrap();
        if said.is_none_or(|t| t.elapsed().as_secs() >= 5) {
            *said = Some(std::time::Instant::now());
            tracing::warn!("no texture of {w}x{h} for an effect: {} MB are in use", alive >> 18);
        }
    }
    ok
}

pub fn new_texture(renderer: &mut GlesRenderer, size: Size<i32, Buffer>) -> Option<GlesTexture> {
    if !room_for(size.w, size.h) {
        return None;
    }
    let tex: GlesTexture = renderer.create_buffer(Fourcc::Abgr8888, size).ok()?;
    set_clamp(renderer, &tex);
    Some(tex)
}

/// Shared pool of `bucket`-sized GL textures to avoid reallocation churn
/// when live blurs, compose layers, or baked shadows resize or close.
#[derive(Default)]
pub struct TexturePool {
    free: std::collections::HashMap<(i32, i32), Vec<GlesTexture>>,
    count: usize,
    texels: i64,
}

impl TexturePool {
    const MAX_PER_SIZE: usize = 8;
    const MAX_TOTAL: usize = 64;

    pub fn acquire(&mut self, renderer: &mut GlesRenderer, size: Size<i32, Buffer>) -> Option<GlesTexture> {
        let key = (size.w, size.h);
        if let Some(list) = self.free.get_mut(&key) {
            if let Some(tex) = list.pop() {
                self.count -= 1;
                self.texels -= size.w as i64 * size.h as i64;
                blur_trace::pool_event(true);
                return Some(tex);
            }
        }
        blur_trace::pool_event(false);
        new_texture(renderer, size)
    }

    pub fn release(&mut self, tex: GlesTexture) {
        let s = tex.size();
        let texels = s.w as i64 * s.h as i64;
        if self.count >= Self::MAX_TOTAL || self.texels + texels > MOST_TEXELS_KEPT {
            blur_trace::pool_release(false, self.count);
            return;
        }
        let list = self.free.entry((s.w, s.h)).or_default();
        if list.iter().any(|t| t.tex_id() == tex.tex_id()) {
            tracing::error!("a texture given back twice ({}x{})", s.w, s.h);
            return;
        }
        if list.len() < Self::MAX_PER_SIZE {
            list.push(tex);
            self.count += 1;
            self.texels += texels;
            blur_trace::pool_release(true, self.count);
        } else {
            blur_trace::pool_release(false, self.count);
        }
    }
}

/// A pooled texture's size for `need`: rounded up to 32 px.
pub fn bucket(need: Size<i32, Buffer>) -> Size<i32, Buffer> {
    let up = |n: i32| (n.max(1) + 31) / 32 * 32;
    Size::from((up(need.w), up(need.h)))
}

fn phys(s: Size<i32, Buffer>) -> Size<i32, Physical> { Size::from((s.w, s.h)) }

fn halvings(s: Size<i32, Buffer>, n: usize) -> Vec<Size<i32, Buffer>> {
    (1..=n as u32).map(|k| Size::from(((s.w >> k).max(1), (s.h >> k).max(1)))).collect()
}

// ---- capture ----

/// Draws `elements` (bottom first) as they fall in `region` (screen px) into
/// `target`, scaled by `factor`: all of it, or only `rects` (texture px),
/// the rest of the texture kept.
pub fn capture(renderer: &mut GlesRenderer, target: &mut GlesTexture, region: Rect, factor: f64, elements: &[&OutputElement], scale: f64,
               rects: Option<&[Rect]>) -> Option<()> {
    let mut t = blur_trace::scope("capture", String::new);
    t.rect(region);
    t.outcome(if rects.is_some() { "parts" } else { "whole" });
    let sc = Scale::from(scale);
    let size = phys(target.size());
    let all = [Rect::from_size(size)];
    let rects = rects.unwrap_or(&all[..]);
    if rects.is_empty() {
        return Some(());
    }
    let mut fb = renderer.bind(target).ok()?;
    let mut frame = renderer.render(&mut fb, size, Transform::Normal).ok()?;
    frame.clear(Color32F::TRANSPARENT, rects).ok()?;
    let at = |v: i32, o: i32| ((v - o) as f64 * factor).round() as i32;
    for e in elements {
        let g = e.geometry(sc);
        if !g.overlaps(region) {
            continue;
        }
        let (x0, y0) = (at(g.loc.x, region.loc.x), at(g.loc.y, region.loc.y));
        let (x1, y1) = (at(g.loc.x + g.size.w, region.loc.x), at(g.loc.y + g.size.h, region.loc.y));
        let dst = Rect::new((x0, y0).into(), ((x1 - x0).max(1), (y1 - y0).max(1)).into());
        let damage: Vec<Rect> = rects.iter().filter_map(|r| r.intersection(dst)).map(|d| Rect::new(d.loc - dst.loc, d.size)).collect();
        if !damage.is_empty() {
            let _ = e.draw(&mut frame, e.src(), dst, &damage, &[]);
        }
    }
    let _ = frame.finish().ok()?;
    Some(())
}

// ---- the blur ----

/// The top-left `src_used` of `texture` drawn over the top-left `used` of
/// `target` (cleared first), through `program` if given, else plain
/// (linear filtered: a halving averages 2x2).
/// `within`: only that part of `target`, the rest of it kept.
fn draw_part(renderer: &mut GlesRenderer, target: &mut GlesTexture, used: Size<i32, Buffer>, texture: &GlesTexture, src_used: Size<i32, Buffer>,
             program: Option<&GlesTexProgram>, uniforms: &[Uniform<'_>], within: Option<Rect>) -> bool {
    let src = Rectangle::<f64, Buffer>::from_size((src_used.w as f64, src_used.h as f64).into());
    let target_size = phys(target.size());
    let Ok(mut fb) = renderer.bind(target) else { return false };
    let Ok(mut frame) = renderer.render(&mut fb, target_size, Transform::Normal) else { return false };
    let dst = Rect::from_size(phys(used));
    let part = within.map_or(Some(dst), |w| w.intersection(dst));
    let Some(part) = part else { return frame.finish().is_ok() };
    let ok = frame.clear(Color32F::TRANSPARENT, &[part]).is_ok()
        && frame.render_texture_from_to(texture, src, dst, &[part], &[], Transform::Normal, 1.0, program, uniforms).is_ok();
    frame.finish().is_ok() && ok
}

/// All of `from` over all of `to`, half its size.
pub fn halve(renderer: &mut GlesRenderer, from: &GlesTexture, to: &mut GlesTexture) -> bool {
    let size = to.size();
    draw_part(renderer, to, size, from, from.size(), None, &[], None)
}

/// One gaussian pass along `dir` (1, 0 or 0, 1) over the used part.
fn gauss_pass(renderer: &mut GlesRenderer, shaders: &Shaders, target: &mut GlesTexture, texture: &GlesTexture, used: Size<i32, Buffer>, dir: (f32, f32), sigma: f32, within: Option<Rect>) -> bool {
    let ts = texture.size();
    let (tw, th) = (ts.w.max(1) as f32, ts.h.max(1) as f32);
    let uniforms = [
        Uniform::new("dir", [dir.0 / tw, dir.1 / th]),
        Uniform::new("sigma", sigma),
        Uniform::new("uv_max", [(used.w as f32 - 0.5) / tw, (used.h as f32 - 0.5) / th]),
    ];
    draw_part(renderer, target, used, texture, used, Some(&shaders.gauss), &uniforms, within)
}

/// Blurs the top-left `used` of `src` into the same part of `out` with the
/// glass's blur: a gaussian, halved first while its sigma is above
/// GAUSS_MAX_SIGMA, a pass across and one down, then scaled back up.
/// `chain` keeps the halvings and the two pass textures, sized from `src`'s
/// whole texture (kept while `used` changes inside it).
#[allow(clippy::too_many_arguments)]
fn blur(renderer: &mut GlesRenderer, shaders: &Shaders, src: &GlesTexture, used: Size<i32, Buffer>, chain: &mut Vec<GlesTexture>, out: &mut GlesTexture, passes: u32, radius: f32, pool: &mut TexturePool) -> bool {
    blur_within(renderer, shaders, src, used, chain, out, passes, radius, pool, None)
}

/// How often a blur of `sigma` texels halves its source first.
fn halvings_for(sigma: f32) -> usize {
    let (mut s, mut n) = (sigma, 0);
    while s > GAUSS_MAX_SIGMA && n < 6 {
        s *= 0.5;
        n += 1;
    }
    n
}

/// What a change inside `part` (texels) alters of each picture on the way: the halvings, the pass
/// across, the pass down, and the blur itself. The rest of each still holds from the last time.
#[derive(Debug, PartialEq)]
struct Reach {
    halved: Vec<Rect>,
    across: Rect,
    down: Rect,
    out: Rect,
}

fn reach_of(part: Rect, levels: usize, sigma: f32) -> Reach {
    let grow = |r: Rect, x: i32, y: i32| Rect::new((r.loc.x - x, r.loc.y - y).into(), (r.size.w + 2 * x, r.size.h + 2 * y).into());
    // One halving further down, a texel out for the filter.
    let halve = |r: Rect| {
        let (x0, y0) = (r.loc.x.div_euclid(2) - 1, r.loc.y.div_euclid(2) - 1);
        let (x1, y1) = ((r.loc.x + r.size.w + 1).div_euclid(2) + 1, (r.loc.y + r.size.h + 1).div_euclid(2) + 1);
        Rect::new((x0, y0).into(), (x1 - x0, y1 - y0).into())
    };
    let mut halved: Vec<Rect> = Vec::new();
    let mut r = part;
    for _ in 0..levels {
        r = halve(r);
        halved.push(r);
    }
    let k = (3.0 * sigma).ceil() as i32 + 2; // the kernel's (gauss_src)
    let across = grow(r, k, 0);
    let down = grow(across, 0, k);
    let f = 1i32 << levels;
    let up = Rect::new((down.loc.x * f, down.loc.y * f).into(), (down.size.w * f, down.size.h * f).into());
    let out = if levels == 0 { down } else { grow(up, f, f) };
    Reach { halved, across, down, out }
}

/// `blur`, of what a change inside `part` (texels) of `src` alters only; None: all of it.
#[allow(clippy::too_many_arguments)]
fn blur_within(renderer: &mut GlesRenderer, shaders: &Shaders, src: &GlesTexture, used: Size<i32, Buffer>, chain: &mut Vec<GlesTexture>, out: &mut GlesTexture, passes: u32, radius: f32, pool: &mut TexturePool, part: Option<Rect>) -> bool {
    let mut t = blur_trace::scope("blur", String::new);
    let mut part = part;
    let whole_sigma = (radius * (1u32 << passes.clamp(1, 6)) as f32 * 0.25).max(0.1);
    let levels = halvings_for(whole_sigma);
    let s = whole_sigma / (1u32 << levels) as f32;
    let mut tex_sizes = halvings(src.size(), levels);
    let work_tex = tex_sizes.last().copied().unwrap_or(src.size());
    tex_sizes.extend([work_tex, work_tex]);
    if chain.len() != tex_sizes.len() || chain.iter().zip(&tex_sizes).any(|(t, s)| t.size() != *s) {
        for old in chain.drain(..) {
            pool.release(old);
        }
        for sz in &tex_sizes {
            let Some(t) = pool.acquire(renderer, *sz) else { return false };
            chain.push(t);
        }
        part = None; // (nothing in them yet)
    }
    let reach = part.map(|p| reach_of(p, levels, s));
    let whole = Rect::from_size((used.w, used.h).into());
    t.rect(reach.as_ref().and_then(|r| r.out.intersection(whole)).unwrap_or(whole));
    let sizes = halvings(used, levels);
    let work = sizes.last().copied().unwrap_or(used);
    let ok = (|| {
        for i in 0..levels {
            let (lo, hi) = chain.split_at_mut(i);
            let (from, from_used) = if i == 0 { (src, used) } else { (&lo[i - 1], sizes[i - 1]) };
            if !draw_part(renderer, &mut hi[0], sizes[i], from, from_used, None, &[], reach.as_ref().map(|r| r.halved[i])) {
                return false;
            }
        }
        let (lo, hi) = chain.split_at_mut(levels);
        let (h_tex, v_tex) = hi.split_at_mut(1);
        let input: &GlesTexture = if levels == 0 { src } else { &lo[levels - 1] };
        if !gauss_pass(renderer, shaders, &mut h_tex[0], input, work, (1.0, 0.0), s, reach.as_ref().map(|r| r.across)) {
            return false;
        }
        if levels == 0 {
            return gauss_pass(renderer, shaders, out, &h_tex[0], work, (0.0, 1.0), s, reach.as_ref().map(|r| r.down));
        }
        gauss_pass(renderer, shaders, &mut v_tex[0], &h_tex[0], work, (0.0, 1.0), s, reach.as_ref().map(|r| r.down))
            && draw_part(renderer, out, used, &v_tex[0], work, None, &[], reach.as_ref().map(|r| r.out))
    })();
    t.outcome(if ok { "done" } else { "failed" });
    ok
}

/// `src` whole drawn over `dst` whole (at 2:1 each pixel averages 2x2).
fn downsample(renderer: &mut GlesRenderer, src: &GlesTexture, dst: &mut GlesTexture) -> bool {
    let (ss, ds) = (src.size(), dst.size());
    draw_part(renderer, dst, ds, src, ss, None, &[], None)
}

/// Copies the one-pixel border of `src` into `dst` (same size): the desktop
/// picture's edge kept clean wallpaper blur for overview scrolling.
fn copy_borders(renderer: &mut GlesRenderer, src: &GlesTexture, dst: &GlesTexture, border_fbo: &mut u32) -> bool {
    let (s, d) = (src.size(), dst.size());
    if s != d || s.w <= 1 || s.h <= 1 {
        return false;
    }
    let (src_id, dst_id, w, h) = (src.tex_id(), dst.tex_id(), s.w, s.h);
    let mut fbo = *border_fbo;
    let mut copied = false;
    let _ = renderer.with_context(|gl| unsafe {
        if fbo == 0 {
            gl.GenFramebuffers(1, &mut fbo);
        }
        gl.BindFramebuffer(ffi::FRAMEBUFFER, fbo);
        gl.FramebufferTexture2D(ffi::FRAMEBUFFER, ffi::COLOR_ATTACHMENT0, ffi::TEXTURE_2D, src_id, 0);
        if gl.CheckFramebufferStatus(ffi::FRAMEBUFFER) == ffi::FRAMEBUFFER_COMPLETE {
            gl.BindTexture(ffi::TEXTURE_2D, dst_id);
            for (x, y, cw, ch) in [(0, 0, w, 1), (0, h - 1, w, 1), (0, 0, 1, h), (w - 1, 0, 1, h)] {
                gl.CopyTexSubImage2D(ffi::TEXTURE_2D, 0, x, y, x, y, cw, ch);
            }
            gl.BindTexture(ffi::TEXTURE_2D, 0);
            copied = true;
        }
        gl.BindFramebuffer(ffi::FRAMEBUFFER, 0);
    });
    *border_fbo = fbo;
    copied
}

// ---- what is under a region ----

/// The elements under a region as last captured: id, commit, place.
pub type Signature = Vec<(Id, CommitCounter, Rect)>;

/// Whether what is under `regions` changed since `last`: an element came,
/// went, moved or restacked, or one that committed reports damage
/// (`damage_since`) reaching a region. Damage elsewhere doesn't count.
pub fn damaged_within(last: &Signature, now: &[(&OutputElement, Rect)], sc: Scale<f64>, regions: &[Rect]) -> bool {
    if last.len() != now.len() {
        return true;
    }
    last.iter().zip(now).any(|((id, commit, geo), (e, g))| {
        if id != e.id() || geo != g {
            return true;
        }
        *commit != e.current_commit()
            && e.damage_since(sc, Some(*commit)).iter().any(|d| {
                let d = Rect::new(d.loc + g.loc, d.size);
                regions.iter().any(|r| d.overlaps(*r))
            })
    })
}

fn outcome(done: Option<bool>, redone: &'static str) -> &'static str {
    match done { Some(true) => redone, Some(false) => "held", None => "empty" }
}

// ---- the desktop picture ----

/// The desktop as glass sees it: its elements at half size, blurred
/// (`glass`, what windows see through), and that halved again and blurred
/// the same (`far`, twice the spread on screen: what the UI above the
/// windows sees through). Remade only when an element of it changed.
#[derive(Default)]
pub struct DesktopPicture {
    capture: Option<GlesTexture>,
    chain: Vec<GlesTexture>,
    pub glass: Option<GlesTexture>,
    far_capture: Option<GlesTexture>,
    far_chain: Vec<GlesTexture>,
    /// The quarter-size picture (None: not made, read `glass`).
    pub far: Option<GlesTexture>,
    /// An opaque element covered the whole output when it was made.
    pub opaque: bool,
    pub serial: u64,
    signature: Signature,
    size: Size<i32, Physical>,
    params: (u32, u32),
    border_fbo: u32,
}

impl DesktopPicture {
    /// Brings it up to date with `desktop` (bottom first). True when remade.
    #[allow(clippy::too_many_arguments)]
    pub fn update(&mut self, renderer: &mut GlesRenderer, shaders: &Shaders, desktop: &[&OutputElement], out_size: Size<i32, Physical>, scale: f64, passes: u32, radius: f32, serial: u64, pool: &mut TexturePool) -> bool {
        let mut t = blur_trace::scope("DesktopPicture::update", String::new);
        t.rect(Rect::from_size(out_size));
        let done = (|| -> Option<bool> {
            let sc = Scale::from(scale);
            let signature: Signature = desktop.iter().map(|e| (e.id().clone(), e.desktop_commit(), e.geometry(sc))).collect();
            let params = (passes, radius.to_bits());
            if self.glass.is_some() && self.size == out_size && self.params == params && signature == self.signature {
                return Some(false);
            }
            let half = Size::<i32, Buffer>::from((((out_size.w + 1) / 2).max(1), ((out_size.h + 1) / 2).max(1)));
            let quarter = Size::<i32, Buffer>::from((((half.w + 1) / 2).max(1), ((half.h + 1) / 2).max(1)));
            if self.capture.as_ref().map(|t| t.size()) != Some(half) {
                self.capture = new_texture(renderer, half);
                self.glass = new_texture(renderer, half);
                self.far_capture = new_texture(renderer, quarter);
                self.far = new_texture(renderer, quarter);
            }
            let (cap, glass) = (self.capture.as_mut()?, self.glass.as_mut()?);
            capture(renderer, cap, Rect::from_size(out_size), 0.5, desktop, scale, None)?;
            if !blur(renderer, shaders, cap, half, &mut self.chain, glass, passes, radius, pool) {
                return None;
            }
            let far_ok = match (self.far_capture.as_mut(), self.far.as_mut()) {
                (Some(fc), Some(far)) => downsample(renderer, cap, fc) && blur(renderer, shaders, fc, quarter, &mut self.far_chain, far, passes, radius, pool),
                _ => false,
            };
            if !far_ok {
                (self.far, self.far_capture) = (None, None);
            }
            let full = Rect::from_size(out_size);
            self.opaque = desktop.iter().any(|e| e.geometry(sc).contains_rect(full) && e.alpha() >= 1.0 && e.opaque_regions(sc).iter().any(|r| r.size == full.size));
            (self.signature, self.size, self.params, self.serial) = (signature, out_size, params, serial);
            Some(true)
        })();
        t.outcome(outcome(done, "remade"));
        done == Some(true)
    }

    /// Copies the one-pixel borders of `src`'s pictures into this one's.
    pub fn copy_borders_from(&mut self, renderer: &mut GlesRenderer, src: &DesktopPicture) -> bool {
        let mut copied = false;
        for (s, d) in [(&src.glass, &self.glass), (&src.far, &self.far)] {
            if let (Some(s), Some(d)) = (s, d) {
                copied |= copy_borders(renderer, s, d, &mut self.border_fbo);
            }
        }
        copied
    }
}

// ---- live blur ----

/// What is under one glass (and a margin round it, the blur's reach),
/// captured at CAPTURE_FACTOR and blurred; redone only when damage reaches
/// the region. Textures are pooled (`bucket`), so a glass changing size
/// doesn't allocate every frame.
#[derive(Default)]
pub struct LiveBlur {
    capture: Option<GlesTexture>,
    chain: Vec<GlesTexture>,
    out: Option<GlesTexture>,
    serial: u64,
    region: Rect,
    signature: Signature,
    params: (u32, u32),
}

impl LiveBlur {
    /// Brings the blur of what is under `rect` (or `extent`, the box a reveal
    /// grows in, so the spring doesn't recapture) up to date. Some(true)
    /// redone, Some(false) held, None nothing under it.
    #[allow(clippy::too_many_arguments)]
    pub fn update(&mut self, renderer: &mut GlesRenderer, shaders: &Shaders, rect: Rect, out_size: Size<i32, Physical>, below: &[&OutputElement],
                  scale: f64, passes: u32, radius: f32, serial: u64, extent: Option<Rect>, pool: &mut TexturePool) -> Option<bool> {
        let mut t = blur_trace::scope("LiveBlur::update", String::new);
        let done = (|| -> Option<bool> {
            let margin = (radius as f64 * (1u32 << passes.min(6)) as f64 * 1.5).ceil() as i32;
            let r = extent.unwrap_or(rect);
            // Snapped out to an output-anchored grid (a texel times the blur's
            // halvings): the same screen lattice whatever the glass's
            // rounding, and a sub-pixel move stays in the same region.
            let align = ((1i32 << passes.clamp(1, 6)) as f64 / CAPTURE_FACTOR).round() as i32;
            let lo = |v: i32| (v - margin).div_euclid(align) * align;
            let hi = |v: i32| (v + margin + align - 1).div_euclid(align) * align;
            let (x0, y0, x1, y1) = (lo(r.loc.x), lo(r.loc.y), hi(r.loc.x + r.size.w), hi(r.loc.y + r.size.h));
            let region = Rect::new((x0, y0).into(), (x1 - x0, y1 - y0).into()).intersection(Rect::from_size(out_size))?;
            let sc = Scale::from(scale);
            let reaching: Vec<(&OutputElement, Rect)> = below.iter().map(|e| (*e, e.geometry(sc))).filter(|(_, g)| g.overlaps(region)).collect();
            if reaching.is_empty() {
                (self.out, self.signature) = (None, Vec::new());
                return None;
            }
            let params = (passes, radius.to_bits());
            let signature: Signature = reaching.iter().map(|(e, g)| (e.id().clone(), e.current_commit(), *g)).collect();
            if self.out.is_some() && self.params == params && region == self.region && !damaged_within(&self.signature, &reaching, sc, &[region]) {
                // Damage only elsewhere: count from these commits from now on.
                self.signature = signature;
                return Some(false);
            }
            let f = |v: i32| ((v as f64 * CAPTURE_FACTOR).ceil() as i32).max(1);
            let size = Size::<i32, Buffer>::from((f(region.size.w), f(region.size.h)));
            // A new pair when this no longer fits, or fills under half of it.
            let b = bucket(size);
            let fits = self.capture.as_ref().map(|t| t.size()).is_some_and(|ts| ts.w >= size.w && ts.h >= size.h && (ts.w as i64 * ts.h as i64) <= 2 * (b.w as i64 * b.h as i64));
            if !fits || self.out.is_none() {
                if let Some(old) = self.capture.take() {
                    pool.release(old);
                }
                (self.capture, self.out) = (pool.acquire(renderer, b), pool.acquire(renderer, b));
            }
            let (cap, out) = (self.capture.as_mut()?, self.out.as_mut()?);
            if capture(renderer, cap, region, CAPTURE_FACTOR, below, scale, None).is_none() {
                self.out = None;
                return None;
            }
            if !blur(renderer, shaders, cap, size, &mut self.chain, out, passes.max(1), radius, pool) {
                self.out = None;
                return None;
            }
            (self.region, self.signature, self.params, self.serial) = (region, signature, params, serial);
            Some(true)
        })();
        t.rect(self.region);
        t.outcome(outcome(done, "redone"));
        done
    }

    /// For the others of a group that share this blur: its picture only. The working textures stay this one's: had
    /// each of them too, each would give them back to the pool, which then hands one out twice, and a pass that
    /// reads the texture it draws into waits for itself for ever.
    pub fn view(&self) -> LiveBlur {
        LiveBlur {
            capture: None,
            chain: Vec::new(),
            out: self.out.clone(),
            serial: self.serial,
            region: self.region,
            signature: self.signature.clone(),
            params: self.params,
        }
    }

    pub fn recycle(&mut self, pool: &mut TexturePool) {
        if let Some(c) = self.capture.take() {
            pool.release(c);
        }
        for t in self.chain.drain(..) {
            pool.release(t);
        }
    }

    /// The blurred texture, its serial and the screen region it covers.
    pub fn region(&self) -> Option<(GlesTexture, u64, Rect)> {
        Some((self.out.clone()?, self.serial, self.region))
    }

    /// The blurred texture, its serial and the part of it under `sub_rect`.
    pub fn crop_for(&self, sub_rect: Rect) -> Option<(GlesTexture, u64, Rectangle<f64, Buffer>)> {
        let f = CAPTURE_FACTOR;
        let off = sub_rect.loc - self.region.loc;
        let src = Rectangle::<f64, Buffer>::new((off.x as f64 * f, off.y as f64 * f).into(), (sub_rect.size.w as f64 * f, sub_rect.size.h as f64 * f).into());
        Some((self.out.clone()?, self.serial, src))
    }
}

// ---- the slidebox ----

/// What the slidebox's blur is on the screen: its sigma, physical px (see `blur`).
pub fn window_sigma(passes: u32, radius: f32) -> f32 {
    (radius * (1u32 << passes.clamp(1, 6)) as f32 * 0.25).max(0.1) / WINDOW_FACTOR as f32
}

/// The windows layer (or its screen-fixed part, at origin 0) as the glass
/// above it sees it: drawn at WINDOW_FACTOR into a transparent texture kept
/// in camera space, and blurred. A glass crops it at the camera's offset, so
/// a slide changes nothing in it. Only the windows tracker's damage does:
/// those rects are captured again and the picture is blurred whole, once.
/// A new coverage (the next workspace showing) captures it all, keeping the
/// old coverage too up to half again (a scrub reads one picture).
#[derive(Default)]
pub struct WindowPicture {
    capture: Option<GlesTexture>,
    chain: Vec<GlesTexture>,
    out: Option<GlesTexture>,
    /// Camera space (physical px): what the texture holds.
    coverage: Rect,
    /// The camera's origin (screen) at the full capture: rounded, exact.
    origin: Point<i32, Physical>,
    origin_f: Point<f64, Physical>,
    /// The tracker's serial taken in last.
    tracked: u64,
    params: (u32, u32),
    valid: bool,
    /// Camera-space damage outside `needed`, deferred until a `needed` glass overlaps it.
    pending_damage: Vec<Rect>,
    pub serial: u64,
    /// Its elements come blurred: laid together, no blur pass.
    plain: bool,
    /// A change is blurred where it reaches, not the whole picture.
    parts: bool,
    /// What the last redo changed of it (texels); None: all of it.
    changed: Option<Rect>,
}

impl WindowPicture {
    pub fn plain() -> Self {
        WindowPicture { plain: true, ..Default::default() }
    }

    /// One of a stack of windows (stack.rs): often redone a little at a time.
    pub fn in_parts() -> Self {
        WindowPicture { parts: true, ..Default::default() }
    }

    /// The picture, and the camera-space rect it covers.
    pub fn whole(&self) -> Option<(&GlesTexture, Rect)> {
        self.out.as_ref().filter(|_| self.valid).map(|t| (t, self.coverage))
    }

    /// See `changed`.
    pub fn changed(&self) -> Option<Rect> {
        self.changed
    }

    /// Gives its textures back.
    pub fn recycle(&mut self, pool: &mut TexturePool) {
        for t in self.capture.take().into_iter().chain(self.out.take()).chain(self.chain.drain(..)) {
            pool.release(t);
        }
        self.invalidate();
    }

    /// Brings it up to date: `elements` its layer (bottom first), `damage`
    /// that layer's tracker (run this frame), `origin` the camera's origin on
    /// screen, `coverage` (screen) what glass may read. Some(true) redone,
    /// Some(false) held, None it could not be made.
    #[allow(clippy::too_many_arguments)]
    pub fn update(&mut self, renderer: &mut GlesRenderer, shaders: &Shaders, elements: &[&OutputElement], damage: &WindowsDamage,
                  origin: Point<f64, Physical>, coverage: Rect, scale: f64, passes: u32, radius: f32, serial: u64, needed: &[Rect], pool: &mut TexturePool) -> Option<bool> {
        let mut t = blur_trace::scope("WindowPicture::update", String::new);
        t.rect(coverage);
        let mut whole = false;
        let done = (|| -> Option<bool> {
            let o = Point::<i32, Physical>::from((origin.x.round() as i32, origin.y.round() as i32));
            let want = Rect::new(coverage.loc - o, coverage.size);
            let params = (passes, radius.to_bits());
            let since = if self.valid && self.params == params && self.coverage.contains_rect(want) {
                damage.since(self.tracked)
            } else {
                None
            };
            self.tracked = damage.serial();
            // What changed inside the picture; unknown, or a new coverage: all.
            let mut rects: Option<Vec<Rect>> = match since {
                Some(r) => {
                    for d in r {
                        if let Some(clipped) = d.intersection(self.coverage) {
                            self.pending_damage.push(clipped);
                        }
                    }
                    if self.pending_damage.len() > 64 {
                        if let Some((first, rest)) = self.pending_damage.split_first() {
                            let merged = rest.iter().fold(*first, |a, b| a.merge(*b));
                            self.pending_damage = vec![merged];
                        }
                    }
                    if self.pending_damage.is_empty() {
                        return self.out.as_ref().map(|_| false);
                    }
                    let margin = (radius as f64 * (1u32 << passes.min(6)) as f64 * 1.5).ceil() as i32;
                    let hits_needed = self.pending_damage.iter().any(|d| {
                        needed.iter().any(|n| {
                            let nr = Rect::new(
                                (n.loc.x - o.x - margin, n.loc.y - o.y - margin).into(),
                                (n.size.w + 2 * margin, n.size.h + 2 * margin).into(),
                            );
                            d.overlaps(nr)
                        })
                    });
                    if !hits_needed && self.out.is_some() {
                        return Some(false);
                    }
                    Some(std::mem::take(&mut self.pending_damage))
                }
                None => {
                    self.pending_damage.clear();
                    None
                }
            };
            if rects.is_none() {
                let grown = self.coverage.merge(want);
                let area = |r: Rect| r.size.w as i64 * r.size.h as i64;
                self.coverage = if self.valid && area(grown) * 2 <= area(want) * 3 { grown } else { want };
                (self.origin, self.origin_f) = (o, origin);
            }
            let c = self.coverage;
            let f = |v: i32| ((v as f64 * WINDOW_FACTOR).ceil() as i32).max(1);
            let size = Size::<i32, Buffer>::from((f(c.size.w), f(c.size.h)));
            if self.capture.as_ref().map(|t| t.size()) != Some(size) || self.out.is_none() {
                self.capture = new_texture(renderer, size);
                self.out = if self.plain { self.capture.clone() } else { new_texture(renderer, size) };
                rects = None;
            }
            // Camera rects to texels, out a texel for the rounding.
            let full = Rect::from_size((size.w, size.h).into());
            let to_tex = |s: &Rect| {
                let lo = |v: i32, o: i32| ((v - o) as f64 * WINDOW_FACTOR).floor() as i32 - 1;
                let hi = |v: i32, o: i32| ((v - o) as f64 * WINDOW_FACTOR).ceil() as i32 + 1;
                let (x0, y0) = (lo(s.loc.x, c.loc.x), lo(s.loc.y, c.loc.y));
                let (x1, y1) = (hi(s.loc.x + s.size.w, c.loc.x), hi(s.loc.y + s.size.h, c.loc.y));
                Rect::new((x0, y0).into(), (x1 - x0, y1 - y0).into()).intersection(full)
            };
            let parts: Option<Vec<Rect>> = rects.map(|r| r.iter().filter_map(to_tex).collect());
            let (cap, out) = (self.capture.as_mut()?, self.out.as_mut()?);
            capture(renderer, cap, Rect::new(c.loc + o, c.size), WINDOW_FACTOR, elements, scale, parts.as_deref())?;
            let part = parts.as_deref().filter(|_| self.parts).and_then(|p| {
                let (first, rest) = p.split_first()?;
                Some(rest.iter().fold(*first, |a, b| a.merge(*b)))
            });
            // (Damage that falls on no texel of it: nothing to blur.)
            if self.parts && parts.as_ref().is_some_and(|p| p.is_empty()) {
                return Some(false);
            }
            self.changed = part.map(|p| {
                let s = (radius * (1u32 << passes.clamp(1, 6)) as f32 * 0.25).max(0.1);
                let levels = halvings_for(s);
                reach_of(p, levels, s / (1u32 << levels) as f32).out
            });
            if !self.plain && !blur_within(renderer, shaders, cap, size, &mut self.chain, out, passes.max(1), radius, pool, part) {
                self.valid = false;
                return None;
            }
            whole = parts.is_none();
            (self.params, self.valid, self.serial) = (params, true, serial);
            Some(true)
        })();
        t.outcome(outcome(done, if whole { "redone" } else { "damaged" }));
        done
    }

    /// The part of the picture under `rect` (screen), the camera's origin at
    /// `origin` now: its texture, serial and source rect.
    pub fn crop(&self, rect: Rect, origin: Point<f64, Physical>) -> Option<(GlesTexture, u64, Rectangle<f64, Buffer>)> {
        let (dx, dy) = (origin.x - self.origin_f.x, origin.y - self.origin_f.y);
        let x = (rect.loc.x as f64 - dx - (self.origin.x + self.coverage.loc.x) as f64) * WINDOW_FACTOR;
        let y = (rect.loc.y as f64 - dy - (self.origin.y + self.coverage.loc.y) as f64) * WINDOW_FACTOR;
        let src = Rectangle::<f64, Buffer>::new((x, y).into(), (rect.size.w as f64 * WINDOW_FACTOR, rect.size.h as f64 * WINDOW_FACTOR).into());
        Some((self.out.clone()?, self.serial, src))
    }

    /// Forget it: the next update captures everything.
    pub fn invalidate(&mut self) {
        self.valid = false;
        self.pending_damage.clear();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rect(x: i32, y: i32, w: i32, h: i32) -> Rect {
        Rect::new((x, y).into(), (w, h).into())
    }

    #[test]
    fn a_change_reaches_as_far_as_the_blur() {
        // No halving: the kernel across, then down too.
        let r = reach_of(rect(100, 50, 10, 10), 0, 4.0);
        assert_eq!((r.across, r.down), (rect(86, 50, 38, 10), rect(86, 36, 38, 38)));
        assert_eq!(r.out, r.down);
        // Halved once: worked out in half texels, back up a texel wider.
        let r = reach_of(rect(100, 50, 10, 10), 1, 4.0);
        assert_eq!(r.halved, vec![rect(49, 24, 7, 7)]);
        assert_eq!(r.down, rect(35, 10, 35, 35));
        assert_eq!(r.out, rect(68, 18, 74, 74));
        // What it is worked out from is always in what was altered.
        for levels in 0..4 {
            let r = reach_of(rect(-3, 7, 1, 1), levels, 8.0);
            assert!(r.out.contains_rect(rect(-3, 7, 1, 1)), "{r:?}");
        }
    }

    #[test]
    fn a_wide_blur_is_halved_first() {
        assert_eq!(halvings_for(8.0), 0);
        assert_eq!(halvings_for(8.1), 1);
        assert_eq!(halvings_for(40.0), 3);
    }
}
