//! Render elements for the effects. Each keeps a stable `Id` and only bumps
//! its commit when what it draws changes, so the damage tracker redraws
//! nothing that stood still (the original's "a frame whose inputs match the
//! last one's does nothing at all"). What a change damages is kept per
//! commit: never the hole (clear before and after), and only round the
//! boxes that moved when nothing else did (a neighbour's box in a shadow's
//! cut), not the whole element.

use smithay::backend::renderer::element::surface::{WaylandSurfaceRenderElement, WaylandSurfaceTexture};
use smithay::backend::renderer::element::utils::RescaleRenderElement;
use smithay::backend::renderer::element::{Element, Id, Kind, RenderElement, UnderlyingStorage};
use smithay::backend::renderer::gles::{
    GlesError, GlesFrame, GlesPixelProgram, GlesRenderer, GlesTexProgram, GlesTexture, Uniform, UniformValue,
};
use smithay::backend::renderer::utils::{CommitCounter, DamageBag, DamageSet, DamageSnapshot, OpaqueRegions};
use smithay::utils::{Buffer, Logical, Physical, Point, Rectangle, Scale, Size, Transform};

/// A client surface (rescaled for an animation) clipped to its window's
/// rounded rectangle. Surfaces that don't reach a corner draw with the plain
/// texture shader.
pub struct ClippedSurface {
    inner: RescaleRenderElement<WaylandSurfaceRenderElement<GlesRenderer>>,
    program: Option<(GlesTexProgram, Vec<Uniform<'static>>)>,
    /// A single-pixel buffer's colour, drawn rounded by its own shader.
    solid: Option<(GlesPixelProgram, Vec<Uniform<'static>>)>,
    /// Its clip differs from the last frame's: what that damaged
    /// (element-local), on top of the client's (which knows nothing of a
    /// clip moving over it).
    clip_damage: Option<Vec<Rectangle<i32, Physical>>>,
    /// The part of the clip it shows whole (output px, clear of every
    /// corner and fillet): its own opaque region stays opaque in there.
    clip_whole: Option<Rectangle<i32, Physical>>,
    /// Drawn between pixels (a motion): see `Exact`.
    exact: Option<Exact>,
}

/// A surface placed at a fractional rect (output px) while it moves, not
/// rounded to whole pixels each frame (which stepped it unevenly, and
/// against its glass, rim and shadow, drawn exactly). smithay draws an
/// element into whole pixels, so it is drawn into the whole pixels round
/// that rect with its source widened to match, and the clip shader's
/// `own` cover cuts it back to the rect, edges antialiased.
#[derive(Clone, Copy)]
struct Exact {
    /// Where it is (output px).
    rect: Rectangle<f64, Physical>,
    /// The whole pixels round it: its geometry.
    bounds: Rectangle<i32, Physical>,
    /// Its buffer source, widened as `bounds` is.
    src: Rectangle<f64, Buffer>,
}

impl Exact {
    /// `rect`: where the element whose source is `src` goes. None when
    /// it's empty.
    fn new(rect: Rectangle<f64, Physical>, src: Rectangle<f64, Buffer>) -> Option<Exact> {
        if rect.size.w <= 0.0 || rect.size.h <= 0.0 || src.size.w <= 0.0 || src.size.h <= 0.0 {
            return None;
        }
        let (x0, y0) = (rect.loc.x.floor(), rect.loc.y.floor());
        let (x1, y1) = ((rect.loc.x + rect.size.w).ceil(), (rect.loc.y + rect.size.h).ceil());
        let (kx, ky) = (src.size.w / rect.size.w, src.size.h / rect.size.h);
        let src = Rectangle::new(
            (src.loc.x - (rect.loc.x - x0) * kx, src.loc.y - (rect.loc.y - y0) * ky).into(),
            ((x1 - x0) * kx, (y1 - y0) * ky).into(),
        );
        let bounds = Rectangle::new((x0 as i32, y0 as i32).into(), ((x1 - x0) as i32, (y1 - y0) as i32).into());
        Some(Exact { rect, bounds, src })
    }
}

/// The `taps` uniform (shaders.rs, MINIFY) for a picture of `tex_px` px
/// drawn at `f` texels per output px, `rest` of them where its motion ends
/// (there it is drawn as the client made it: one tap). The taps widen the
/// filter to the output pixel's width: a box `f` texels wide has the
/// variance f^2/12, what rest already has taken off, and two taps at +-d
/// add d^2. Past a texel apart, four taps an axis (+-d/2, +-3d/2: 1.25 d^2).
pub fn minify_taps(f: [f64; 2], rest: [f64; 2], tex_px: [f64; 2]) -> [f32; 3] {
    if !fx_minify() {
        return [0.0; 3];
    }
    let d = |k: usize| {
        let r = rest[k].max(1.0);
        ((f[k] * f[k] - r * r) / 12.0).max(0.0).sqrt()
    };
    let (dx, dy) = (d(0), d(1));
    // Under a hundredth of a texel: nothing to see, one tap.
    if !(dx.max(dy) > 0.01) {
        return [0.0; 3];
    }
    let wide = dx.max(dy) > 1.0;
    let k = if wide { 1.0 / 1.25f64.sqrt() } else { 1.0 };
    [(dx * k / tex_px[0].max(1.0)) as f32, (dy * k / tex_px[1].max(1.0)) as f32, if wide { 1.0 } else { 0.0 }]
}

/// Shrunken pictures filtered over the whole output pixel (`FX_MINIFY=0`:
/// one linear tap, as before, to compare).
fn fx_minify() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| stillwater_common::ipc::env_var("FX_MINIFY").is_none_or(|v| v != "0"))
}

/// `own` for an element drawn whole: covers everything.
const OWN_ALL: [f32; 4] = [-1.0e6, -1.0e6, 1.0e6, 1.0e6];

impl ClippedSurface {
    /// `clip` and `radius` are physical px; `scale` the output scale.
    /// `shape`: an outline's `sh_*` uniforms (clip box px) for the SHAPED
    /// programs passed in: always cut, `clip` being the outline's bounds.
    /// `exact`: where `origin` really is (output px, fractional) while the
    /// window moves: drawn there, between pixels (`Exact`); None: whole
    /// pixels as smithay rounds them.
    #[allow(clippy::too_many_arguments)]
    pub fn new(
        surface: WaylandSurfaceRenderElement<GlesRenderer>,
        origin: Point<i32, Physical>,
        rescale: Scale<f64>,
        output_scale: Scale<f64>,
        clip: Option<(Rectangle<f64, Physical>, f32)>,
        program: &GlesTexProgram,
        solid_program: Option<&GlesPixelProgram>,
        shape: Option<Vec<Uniform<'static>>>,
        exact: Option<Point<f64, Physical>>,
    ) -> ClippedSurface {
        let buf_size = surface.buffer_size();
        let view = surface.view();
        let transform = surface.transform();
        let tex_src = surface.src().size;
        let solid_color = match surface.texture() {
            WaylandSurfaceTexture::SolidColor(c) => Some(c.components()),
            _ => None,
        };
        // Its exact rect: its own place (whole px, from `origin`) scaled
        // about `origin` as the rescale does, from the exact origin.
        // Only upright buffers (a turned one's source runs another way).
        let exact = exact.filter(|_| transform == Transform::Normal && clip.is_some()).and_then(|o| {
            let g = surface.geometry(output_scale).to_f64();
            let rect = Rectangle::<f64, Physical>::new(
                (o.x + (g.loc.x - origin.x as f64) * rescale.x, o.y + (g.loc.y - origin.y as f64) * rescale.y).into(),
                (g.size.w * rescale.x, g.size.h * rescale.y).into(),
            );
            Exact::new(rect, surface.src())
        });
        let inner = RescaleRenderElement::from_element(surface, origin, rescale);
        // Its clip-box-local own box for the shaders' `own` cover.
        let own = |clip: Rectangle<f64, Physical>| match exact {
            Some(x) => [
                (x.rect.loc.x - clip.loc.x) as f32,
                (x.rect.loc.y - clip.loc.y) as f32,
                (x.rect.loc.x + x.rect.size.w - clip.loc.x) as f32,
                (x.rect.loc.y + x.rect.size.h - clip.loc.y) as f32,
            ],
            None => OWN_ALL,
        };
        // A solid fill (mpv's black behind its video): no texture to override,
        // so its own shader, cut by the same box. Not clipped at all if it
        // doesn't reach a corner (the same test as below).
        let solid = solid_color.zip(solid_program).zip(clip).and_then(|((color, p), (clip, radius))| {
            // Its v_coords run over what it's drawn into: the whole
            // pixels round an exact rect.
            let geo = exact.map_or_else(|| inner.geometry(output_scale), |x| x.bounds).to_f64();
            if geo.size.w <= 0.0 || geo.size.h <= 0.0 || clip.size.w <= 0.0 || clip.size.h <= 0.0 {
                return None;
            }
            let r = (radius as f64).min(clip.size.w / 2.0).min(clip.size.h / 2.0).max(0.0);
            let inside = geo.loc.x >= clip.loc.x
                && geo.loc.y >= clip.loc.y
                && geo.loc.x + geo.size.w <= clip.loc.x + clip.size.w
                && geo.loc.y + geo.size.h <= clip.loc.y + clip.size.h;
            let clear_of_corners = (geo.loc.x >= clip.loc.x + r && geo.loc.x + geo.size.w <= clip.loc.x + clip.size.w - r)
                || (geo.loc.y >= clip.loc.y + r && geo.loc.y + geo.size.h <= clip.loc.y + clip.size.h - r);
            if exact.is_none() && shape.is_none() && inside && (radius <= 0.0 || clear_of_corners) {
                return None;
            }
            let xform = [
                (geo.size.w / clip.size.w) as f32,
                (geo.size.h / clip.size.h) as f32,
                ((geo.loc.x - clip.loc.x) / clip.size.w) as f32,
                ((geo.loc.y - clip.loc.y) / clip.size.h) as f32,
            ];
            let mut uniforms = vec![
                Uniform::new("color", color),
                Uniform::new("geo_size", [clip.size.w as f32, clip.size.h as f32]),
                Uniform::new("radius", radius),
                Uniform::new("xform", xform),
                Uniform::new("own", own(clip)),
            ];
            uniforms.extend(shape.clone().unwrap_or_default());
            Some((p.clone(), uniforms))
        });
        if solid.is_some() {
            return ClippedSurface { inner, program: None, solid, clip_damage: None, clip_whole: None, exact };
        }
        let program = clip.and_then(|(clip, radius)| {
            // The texture's uv maps onto its exact rect, whatever it's
            // drawn into.
            let geo = exact.map_or_else(|| inner.geometry(output_scale).to_f64(), |x| x.rect);
            if geo.size.w <= 0.0 || geo.size.h <= 0.0 || clip.size.w <= 0.0 || clip.size.h <= 0.0 {
                return None;
            }
            // Wholly inside the clip, clear of the corners: nothing to cut.
            let r = (radius as f64).min(clip.size.w / 2.0).min(clip.size.h / 2.0).max(0.0);
            let (ix0, iy0) = (clip.loc.x + r, clip.loc.y + r);
            let (ix1, iy1) = (clip.loc.x + clip.size.w - r, clip.loc.y + clip.size.h - r);
            let in_x = geo.loc.x >= clip.loc.x && geo.loc.x + geo.size.w <= clip.loc.x + clip.size.w;
            let in_y = geo.loc.y >= clip.loc.y && geo.loc.y + geo.size.h <= clip.loc.y + clip.size.h;
            let clear_of_corners = (geo.loc.x >= ix0 && geo.loc.x + geo.size.w <= ix1)
                || (geo.loc.y >= iy0 && geo.loc.y + geo.size.h <= iy1);
            if exact.is_none() && shape.is_none() && in_x && in_y && (radius <= 0.0 || clear_of_corners) {
                return None;
            }
            if transform != Transform::Normal || buf_size.w <= 0 || buf_size.h <= 0 {
                return None;
            }
            let (bw, bh) = (buf_size.w as f64, buf_size.h as f64);
            let (sx, sy, sw, sh) = (view.src.loc.x, view.src.loc.y, view.src.size.w, view.src.size.h);
            if sw <= 0.0 || sh <= 0.0 {
                return None;
            }
            // texture uv -> 0..1 over the drawn rect -> 0..1 over the clip box
            let ax = (bw / sw) * (geo.size.w / clip.size.w);
            let ay = (bh / sh) * (geo.size.h / clip.size.h);
            let bx = (-sx / sw) * (geo.size.w / clip.size.w) + (geo.loc.x - clip.loc.x) / clip.size.w;
            let by = (-sy / sh) * (geo.size.h / clip.size.h) + (geo.loc.y - clip.loc.y) / clip.size.h;
            // Texels per output px now and unscaled, and the whole buffer's.
            let f = [tex_src.w / geo.size.w, tex_src.h / geo.size.h];
            let taps = minify_taps(f, [f[0] * rescale.x, f[1] * rescale.y], [tex_src.w * bw / sw, tex_src.h * bh / sh]);
            let mut uniforms = vec![
                Uniform::new("geo_size", [clip.size.w as f32, clip.size.h as f32]),
                Uniform::new("radius", radius),
                Uniform::new("xform", [ax as f32, ay as f32, bx as f32, by as f32]),
                Uniform::new("own", own(clip)),
                Uniform::new("taps", taps),
            ];
            uniforms.extend(shape.clone().unwrap_or_default());
            Some((program.clone(), uniforms))
        });
        // Exact only with the shader that cuts it back to its rect.
        let exact = exact.filter(|_| program.is_some());
        ClippedSurface { inner, program, solid: None, clip_damage: None, clip_whole: None, exact }
    }

    /// What its clip is this frame, to compare with the last frame's.
    pub fn clip_key(&self) -> Vec<f32> {
        let uniforms = match (&self.program, &self.solid) {
            (Some((_, u)), _) => u,
            (_, Some((_, u))) => u,
            _ => return Vec::new(),
        };
        let mut key = vec![if self.solid.is_some() { 2.0 } else { 1.0 }];
        for u in uniforms {
            match &u.value {
                &UniformValue::_1f(a) => key.push(a),
                &UniformValue::_2f(a, b) => key.extend([a, b]),
                &UniformValue::_3f(a, b, c) => key.extend([a, b, c]),
                &UniformValue::_4f(a, b, c, d) => key.extend([a, b, c, d]),
                // An outline's pieces (a NaN is never the same: redrawn every frame).
                UniformValue::Matrix4x4 { matrices, .. } => key.extend(matrices.iter().flatten()),
                _ => key.push(f32::NAN),
            }
        }
        key
    }

    /// The inside its clip shows whole (output px; see `clip_whole`).
    pub fn set_clip_whole(&mut self, whole: Option<Rectangle<i32, Physical>>) {
        self.clip_whole = whole;
    }

    /// What its clip changing since the last frame damaged (output px).
    pub fn set_clip_damage(&mut self, damage: Option<Vec<Rectangle<i32, Physical>>>) {
        self.clip_damage = damage;
    }
}

impl Element for ClippedSurface {
    fn id(&self) -> &Id {
        self.inner.id()
    }
    fn current_commit(&self) -> CommitCounter {
        self.inner.current_commit()
    }
    fn geometry(&self, scale: Scale<f64>) -> Rectangle<i32, Physical> {
        match &self.exact {
            Some(x) => x.bounds,
            None => self.inner.geometry(scale),
        }
    }
    fn src(&self) -> Rectangle<f64, Buffer> {
        match &self.exact {
            Some(x) => x.src,
            None => self.inner.src(),
        }
    }
    fn transform(&self) -> Transform {
        self.inner.transform()
    }
    fn damage_since(&self, scale: Scale<f64>, commit: Option<CommitCounter>) -> DamageSet<i32, Physical> {
        if let Some(x) = &self.exact {
            // The client's damage is in its whole-pixel place, a fraction
            // off this one: anything new redraws it whole (it is moving).
            let own = self.inner.damage_since(scale, commit);
            if own.is_empty() && self.clip_damage.is_none() {
                return own;
            }
            return DamageSet::from_slice(&[Rectangle::from_size(x.bounds.size)]);
        }
        let Some(extra) = &self.clip_damage else { return self.inner.damage_since(scale, commit) };
        let g = self.geometry(scale);
        let mut d: Vec<Rectangle<i32, Physical>> = self.inner.damage_since(scale, commit).to_vec();
        d.extend(extra.iter().filter_map(|r| r.intersection(g)).map(|r| Rectangle::new(r.loc - g.loc, r.size)));
        DamageSet::from_slice(&d)
    }
    fn opaque_regions(&self, scale: Scale<f64>) -> OpaqueRegions<i32, Physical> {
        // Between pixels its edges are part covered: nothing is opaque.
        if self.exact.is_some() {
            return OpaqueRegions::default();
        }
        if self.program.is_none() && self.solid.is_none() {
            return self.inner.opaque_regions(scale);
        }
        // Rounded corners show what's behind: the client's opaque region
        // only inside the part of the clip shown whole, a pixel in (the
        // rescale rounds its edges either way).
        let Some(whole) = self.clip_whole else { return OpaqueRegions::default() };
        let g = self.geometry(scale);
        let Some(whole) = whole.intersection(g) else { return OpaqueRegions::default() };
        let whole = Rectangle::new(whole.loc - g.loc, whole.size);
        self.inner
            .opaque_regions(scale)
            .into_iter()
            .filter_map(|r| {
                let r = Rectangle::<i32, Physical>::new((r.loc.x + 1, r.loc.y + 1).into(), (r.size.w - 2, r.size.h - 2).into());
                (r.size.w > 0 && r.size.h > 0).then_some(r)?.intersection(whole)
            })
            .collect()
    }
    fn alpha(&self) -> f32 {
        self.inner.alpha()
    }
    fn kind(&self) -> Kind {
        self.inner.kind()
    }
}

impl RenderElement<GlesRenderer> for ClippedSurface {
    fn draw(
        &self,
        frame: &mut GlesFrame<'_, '_>,
        src: Rectangle<f64, Buffer>,
        dst: Rectangle<i32, Physical>,
        damage: &[Rectangle<i32, Physical>],
        opaque_regions: &[Rectangle<i32, Physical>],
    ) -> Result<(), GlesError> {
        crate::render::gputime::span(crate::render::gputime::Bucket::Window, || self.draw_clipped(frame, src, dst, damage, opaque_regions))
    }

    fn underlying_storage(&self, renderer: &mut GlesRenderer) -> Option<UnderlyingStorage<'_>> {
        if self.program.is_some() || self.solid.is_some() {
            None
        } else {
            self.inner.underlying_storage(renderer)
        }
    }
}

impl ClippedSurface {
    fn draw_clipped(
        &self,
        frame: &mut GlesFrame<'_, '_>,
        src: Rectangle<f64, Buffer>,
        dst: Rectangle<i32, Physical>,
        damage: &[Rectangle<i32, Physical>],
        opaque_regions: &[Rectangle<i32, Physical>],
    ) -> Result<(), GlesError> {
        if let Some((program, uniforms)) = &self.solid {
            return frame.render_pixel_shader_to(
                program,
                Rectangle::from_size((1.0, 1.0).into()),
                dst,
                Size::from((1, 1)),
                Some(damage),
                self.inner.alpha(),
                uniforms,
            );
        }
        if let Some((program, uniforms)) = &self.program {
            frame.override_default_tex_program(program.clone(), uniforms.clone());
            let res = self.inner.draw(frame, src, dst, damage, opaque_regions);
            frame.clear_tex_program_override();
            res
        } else {
            self.inner.draw(frame, src, dst, damage, opaque_regions)
        }
    }
}

pub fn uniforms_eq(a: &[Uniform<'_>], b: &[Uniform<'_>]) -> bool {
    a.len() == b.len()
        && a.iter().zip(b).all(|(x, y)| {
            x.name == y.name
                && match (&x.value, &y.value) {
                    (UniformValue::_1f(p), UniformValue::_1f(q)) => p == q,
                    (UniformValue::_2f(p0, p1), UniformValue::_2f(q0, q1)) => p0 == q0 && p1 == q1,
                    (UniformValue::_3f(p0, p1, p2), UniformValue::_3f(q0, q1, q2)) => p0 == q0 && p1 == q1 && p2 == q2,
                    (UniformValue::_4f(p0, p1, p2, p3), UniformValue::_4f(q0, q1, q2, q3)) => {
                        p0 == q0 && p1 == q1 && p2 == q2 && p3 == q3
                    }
                    (UniformValue::Matrix4x4 { matrices: p, transpose: pt }, UniformValue::Matrix4x4 { matrices: q, transpose: qt }) => {
                        pt == qt && p == q
                    }
                    _ => false,
                }
        })
}

/// Commits of damage an effect element remembers (buffer ages past this
/// redraw it whole).
const DAMAGE_HISTORY: usize = 8;

/// How a change to some uniforms damages less than the whole element.
#[derive(Default, Clone, Copy)]
pub struct DamageHints<'a> {
    /// Uniforms naming an element-local box (x, y, w, h) whose effect
    /// stays within `reach` px of it (a peer's cut, a receiver's
    /// penumbra, a caster's shadow on a rim): a change damages round its
    /// old and new places.
    pub boxes: &'a [(&'static str, f32)],
    /// A vec4 of radii, one per box slot (`boxes` names): a component's
    /// change damages round that slot's box.
    pub radii: &'a [(&'static str, [&'static str; 4])],
    /// The outline (`sh_*`) is drawn as a filled shape, its effect within
    /// this many px of its edge: a change damages round the edges, not the
    /// inside the old and new shapes share.
    pub shape: Option<f32>,
}

fn vec4(u: &[Uniform<'_>], name: &str) -> Option<[f32; 4]> {
    match u.iter().find(|x| x.name == name)?.value {
        UniformValue::_4f(a, b, c, d) => Some([a, b, c, d]),
        UniformValue::_2f(a, b) => Some([a, b, 0.0, 0.0]),
        UniformValue::_1f(a) => Some([a, 0.0, 0.0, 0.0]),
        _ => None,
    }
}

fn grow(r: [f32; 4], d: f32) -> [f32; 4] {
    [r[0] - d, r[1] - d, r[2] + 2.0 * d, r[3] + 2.0 * d]
}

/// The outline's uniforms (and the single radius, unused beside them).
const SHAPE_UNIFORMS: [&str; 5] = ["sh_body", "sh_corners", "sh_join", "sh_fillet", "radius"];

/// A declared outline's uniforms: a change stays within `ep_bound` (what
/// differs from the neighbour's own shape), old and new.
const EDGE_UNIFORMS: [&str; 4] = ["ep", "ep_info", "ep_cut", "ep_bound"];

/// What changed between two uniform sets, if `hints` cover every change:
/// the element-local areas, and an area inside them that stayed the same
/// (the inside of a shape both sets fill). None: the whole element.
fn hinted_damage(old: &[Uniform<'_>], new: &[Uniform<'_>], hints: DamageHints<'_>) -> Option<(Vec<[f32; 4]>, Option<[f32; 4]>)> {
    if old.len() != new.len() {
        return None;
    }
    let reach_of = |name: &str| hints.boxes.iter().find(|(n, _)| *n == name).map(|b| b.1);
    // An empty box (an unused slot) affects nothing.
    let mut out = Vec::new();
    let push_box = |out: &mut Vec<[f32; 4]>, r: [f32; 4], reach: f32| {
        if r[2] > 0.0 && r[3] > 0.0 {
            out.push(grow(r, reach));
        }
    };
    let mut shape_changed = false;
    let mut edge_changed = false;
    for (x, y) in old.iter().zip(new) {
        if x.name != y.name {
            return None;
        }
        if uniforms_eq(std::slice::from_ref(x), std::slice::from_ref(y)) {
            continue;
        }
        if hints.shape.is_some() && EDGE_UNIFORMS.contains(&&*x.name) {
            edge_changed = true;
            continue;
        }
        if hints.shape.is_some() && SHAPE_UNIFORMS.contains(&&*x.name) {
            shape_changed = true;
            continue;
        }
        if let Some(reach) = reach_of(&x.name) {
            push_box(&mut out, vec4(old, &x.name)?, reach);
            push_box(&mut out, vec4(new, &x.name)?, reach);
            continue;
        }
        let (_, slots) = hints.radii.iter().find(|(n, _)| *n == x.name)?;
        let (a, b) = (vec4(old, &x.name)?, vec4(new, &x.name)?);
        for k in 0..4 {
            if a[k] != b[k] {
                let reach = reach_of(slots[k])?;
                push_box(&mut out, vec4(old, slots[k])?, reach);
                push_box(&mut out, vec4(new, slots[k])?, reach);
            }
        }
    }
    if edge_changed {
        let reach = hints.shape.unwrap_or(1.0) + 1.0;
        push_box(&mut out, vec4(old, "ep_bound")?, reach);
        push_box(&mut out, vec4(new, "ep_bound")?, reach);
    }
    if !shape_changed {
        return Some((out, None));
    }
    // The outline's body moved or reshaped: its edges (corners, fillets and
    // the lip within `fillet` of them), a join that moved, not the inside
    // both bodies cover whole.
    let reach = hints.shape.unwrap_or(1.0) + 1.0;
    let (bo, bn) = (vec4(old, "sh_body")?, vec4(new, "sh_body")?);
    let (co, cn) = (vec4(old, "sh_corners")?, vec4(new, "sh_corners")?);
    let (jo, jn) = (vec4(old, "sh_join")?, vec4(new, "sh_join")?);
    let fillet = vec4(old, "sh_fillet")?[0].max(vec4(new, "sh_fillet")?[0]);
    let round = co.iter().chain(cn.iter()).cloned().fold(fillet, f32::max);
    push_box(&mut out, bo, fillet + reach);
    push_box(&mut out, bn, fillet + reach);
    if jo != jn {
        push_box(&mut out, jo, fillet + reach);
        push_box(&mut out, jn, fillet + reach);
    }
    let inner = |b: [f32; 4]| grow(b, -(round + reach));
    let (io, inn) = (inner(bo), inner(bn));
    let x0 = io[0].max(inn[0]);
    let y0 = io[1].max(inn[1]);
    let x1 = (io[0] + io[2]).min(inn[0] + inn[2]);
    let y1 = (io[1] + io[3]).min(inn[1] + inn[3]);
    let same = (x1 > x0 && y1 > y0 && !edge_changed).then_some([x0, y0, x1 - x0, y1 - y0]);
    Some((out, same))
}

/// `areas` (element-local, any unit) as whole rects clamped to `size`,
/// at `k` per unit, rounded outward; less `clear` (already in the
/// output's units and known unchanged).
fn damage_rects<K>(areas: &[[f32; 4]], k: f64, size: Size<i32, K>, clear: &[Rectangle<i32, K>]) -> Vec<Rectangle<i32, K>> {
    let bounds = Rectangle::<i32, K>::from_size(size);
    let mut out = Vec::new();
    for a in areas {
        let x0 = (a[0] as f64 * k).floor() as i32 - 1;
        let y0 = (a[1] as f64 * k).floor() as i32 - 1;
        let x1 = ((a[0] + a[2]) as f64 * k).ceil() as i32 + 1;
        let y1 = ((a[1] + a[3]) as f64 * k).ceil() as i32 + 1;
        let Some(r) = Rectangle::<i32, K>::new((x0, y0).into(), (x1 - x0, y1 - y0).into()).intersection(bounds) else { continue };
        out.push(r);
    }
    for c in clear.iter().filter(|c| !c.is_empty()) {
        out = out.into_iter().flat_map(|r| r.subtract_rect(*c)).collect();
    }
    out
}

/// A float rect (element-local, any unit) at `k` per unit, rounded inward.
fn inner_rect<K>(r: [f32; 4], k: f64) -> Option<Rectangle<i32, K>> {
    let x0 = (r[0] as f64 * k).ceil() as i32;
    let y0 = (r[1] as f64 * k).ceil() as i32;
    let x1 = ((r[0] + r[2]) as f64 * k).floor() as i32;
    let y1 = ((r[1] + r[3]) as f64 * k).floor() as i32;
    (x1 > x0 && y1 > y0).then(|| Rectangle::new((x0, y0).into(), (x1 - x0, y1 - y0).into()))
}

/// The damage of a change from `old` to `new` uniforms with nothing else
/// changed: hinted where the hints cover it, else all of `size`; never
/// `clear` (a hole clear before and after).
fn change_damage<K>(old: &[Uniform<'_>], new: &[Uniform<'_>], hints: DamageHints<'_>, size: Size<i32, K>, clear: Option<Rectangle<i32, K>>) -> Vec<Rectangle<i32, K>> {
    let whole = [0.0, 0.0, size.w as f32, size.h as f32];
    let (areas, same) = hinted_damage(old, new, hints).unwrap_or((vec![whole], None));
    let mut clears: Vec<Rectangle<i32, K>> = clear.into_iter().collect();
    clears.extend(same.and_then(|s| inner_rect(s, 1.0)));
    damage_rects(&areas, 1.0, size, &clears)
}

/// An effect element's damage per commit. The owner's copy (kept in its
/// slot) records; the clones handed to the frame read a snapshot.
struct DamageHistory<K> {
    bag: Option<DamageBag<i32, K>>,
    snap: DamageSnapshot<i32, K>,
}

impl<K> Default for DamageHistory<K> {
    fn default() -> Self {
        let bag = DamageBag::new(DAMAGE_HISTORY);
        let snap = bag.snapshot();
        DamageHistory { bag: Some(bag), snap }
    }
}

impl<K> Clone for DamageHistory<K> {
    fn clone(&self) -> Self {
        DamageHistory { bag: None, snap: self.snap.clone() }
    }
}

impl<K> std::fmt::Debug for DamageHistory<K> {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("DamageHistory")
    }
}

impl<K> DamageHistory<K> {
    /// A commit damaging `rects` (none: no commit, nothing to redraw).
    fn add(&mut self, rects: Vec<Rectangle<i32, K>>) {
        if let Some(bag) = &mut self.bag {
            bag.add(rects);
            self.snap = bag.snapshot();
        }
    }

    fn commit(&self) -> CommitCounter {
        self.snap.current_commit()
    }

    /// Element-local damage since `commit`; too old: all of `size`.
    fn since(&self, commit: Option<CommitCounter>, size: Size<i32, K>) -> Vec<Rectangle<i32, K>> {
        match self.snap.damage_since(commit) {
            Some(d) => d.to_vec(),
            None => vec![Rectangle::from_size(size)],
        }
    }
}

/// The part of two holes both leave clear.
fn both_clear<K>(a: Option<Rectangle<i32, K>>, b: Option<Rectangle<i32, K>>) -> Option<Rectangle<i32, K>> {
    a?.intersection(b?)
}

/// A pixel-shader element whose identity outlives a frame: the owner keeps
/// one per effect and `update()`s it; its commit only moves on change.
#[derive(Debug, Clone)]
pub struct FxPixel {
    id: Id,
    damage: DamageHistory<Logical>,
    program: Option<GlesPixelProgram>,
    area: Rectangle<i32, Logical>,
    alpha: f32,
    uniforms: Vec<Uniform<'static>>,
    /// Element-local (logical) box the shader is known to leave clear
    /// (a shadow under its caster): never drawn, so a moving window doesn't
    /// pay a full-window pass for nothing.
    hole: Option<Rectangle<i32, Logical>>,
    /// The hole as of the last commit.
    drawn_hole: Option<Rectangle<i32, Logical>>,
    /// Element-local (logical) box it covers with an opaque colour (a
    /// reveal's fill, a solid RECT node): what's under it isn't drawn.
    opaque: Option<Rectangle<i32, Logical>>,
    /// Where its GPU time counts (render::gputime).
    bucket: crate::render::gputime::Bucket,
    /// Logical px its last update damaged (0: held).
    last_damage: i64,
    /// Its shader baked into a texture, drawn in its place (shadows only:
    /// see shadow_cache): the uniforms it was baked with (peers left out),
    /// and the program drawing it with the peers cut out.
    baked: Option<super::shadow_cache::Baked>,
    baked_uniforms: Vec<Uniform<'static>>,
    cut: Option<GlesTexProgram>,
    /// How far (element-local logical px, under one) the shadow sits from
    /// where it was baked: drawn shifted by that much.
    shift: (f32, f32),
    /// Two-level bake (`(recv_look, recv_ao)` for a single receiver height,
    /// e.g. bar over windows): bakes desktop + window shadow into `.rg` once
    /// and composites `recv0..3` at draw time in `shadow_cut`.
    two_level: Option<([f32; 4], f32)>,
    /// Previous frame's area size: skip baking while size is actively changing.
    last_bake_size: Option<Size<i32, Logical>>,
}

impl Default for FxPixel {
    fn default() -> Self {
        FxPixel {
            id: Id::new(),
            damage: DamageHistory::default(),
            program: None,
            area: Rectangle::default(),
            alpha: 1.0,
            uniforms: Vec::new(),
            hole: None,
            drawn_hole: None,
            opaque: None,
            bucket: crate::render::gputime::Bucket::OtherFx,
            last_damage: 0,
            baked: None,
            baked_uniforms: Vec::new(),
            cut: None,
            shift: (0.0, 0.0),
            two_level: None,
            last_bake_size: None,
        }
    }
}

impl FxPixel {
    /// Where its GPU time counts (render::gputime).
    pub fn in_bucket(mut self, b: crate::render::gputime::Bucket) -> Self {
        self.bucket = b;
        self
    }

    pub fn update(
        &mut self,
        program: &GlesPixelProgram,
        area: Rectangle<i32, Logical>,
        alpha: f32,
        uniforms: &[Uniform<'static>],
    ) {
        self.update_hinted(program, area, alpha, uniforms, DamageHints::default());
    }

    /// The same, `hints` saying what changes damage less than the whole
    /// (see `DamageHints`). Set the hole first.
    pub fn update_hinted(
        &mut self,
        program: &GlesPixelProgram,
        area: Rectangle<i32, Logical>,
        alpha: f32,
        uniforms: &[Uniform<'static>],
        hints: DamageHints<'_>,
    ) {
        let moved = self.program.is_none() || self.area != area || self.alpha != alpha;
        if !moved && uniforms_eq(&self.uniforms, uniforms) {
            self.last_damage = 0;
            return;
        }
        // Moved or faded, the tracker damages it whole (old and new place).
        let rects = if moved {
            vec![Rectangle::from_size(area.size)]
        } else {
            change_damage(&self.uniforms, uniforms, hints, area.size, both_clear(inset(self.drawn_hole), inset(self.hole)))
        };

        // Moved: drawn at the old place and the new.
        let px: i64 = rects.iter().map(|r| r.size.w as i64 * r.size.h as i64).sum();
        self.last_damage = if moved && self.program.is_some() { 2 * px } else { px };
        self.damage.add(rects);
        self.program = Some(program.clone());
        self.area = area;
        self.alpha = alpha;
        self.uniforms = uniforms.to_vec();
        self.drawn_hole = self.hole;
    }

    /// Its place (logical).
    pub fn area(&self) -> Rectangle<i32, Logical> {
        self.area
    }

    /// Bakes its shader into its texture, drawn in its place from then on;
    /// `factor` None drops the texture and draws the shader live. With
    /// `cut`, the peers (`npeer`, `peer*`) are left out of the bake and cut
    /// out when drawing through `cut`. A move or fade keeps the texture (it
    /// is element-local, the alpha applied when drawn); any other uniform
    /// change or a new size bakes it again. Call after `update`. Returns
    /// the texels baked (0: the texture was current), None: drawn live.
    pub fn set_two_level(&mut self, look: Option<([f32; 4], f32)>) {
        self.two_level = look;
    }

    pub fn bake(&mut self, renderer: &mut GlesRenderer, scale: f64, factor: Option<f64>, cut: Option<&GlesTexProgram>, pool: &mut super::blur::TexturePool) -> Option<i64> {
        let (Some(program), Some(f)) = (self.program.clone(), factor) else {
            if let Some(b) = self.baked.take() {
                pool.release(b.tex);
            }
            return None;
        };
        let size_stable = self.last_bake_size == Some(self.area.size);
        self.last_bake_size = Some(self.area.size);
        let already_sized = self.baked.as_ref().is_some_and(|b| b.size == self.area.size);
        if !already_sized && !size_stable {
            if let Some(b) = self.baked.take() {
                pool.release(b.tex);
            }
            self.baked_uniforms.clear();
            return None;
        }
        let is_peer = |n: &str| n == "npeer" || n.starts_with("peer");
        let is_recv = |n: &str| n == "nrecv" || n.starts_with("recv");
        let two_level = self.two_level.filter(|_| cut.is_some());
        let wanted: Vec<Uniform<'static>> = match cut {
            Some(_) => self
                .uniforms
                .iter()
                .map(|u| {
                    if is_peer(&u.name) {
                        match &u.value {
                            UniformValue::_1f(_) => Uniform::new(u.name.clone(), 0.0f32),
                            UniformValue::_4f(..) => Uniform::new(u.name.clone(), [0.0f32; 4]),
                            _ => u.clone(),
                        }
                    } else if let Some((rlook, rao)) = two_level.filter(|_| is_recv(&u.name)) {
                        match &*u.name {
                            "nrecv" => Uniform::new(u.name.clone(), -1.0f32),
                            "recv_look0" => Uniform::new(u.name.clone(), rlook),
                            "recv_ao" => Uniform::new(u.name.clone(), [rao, 0.0, 0.0, 0.0]),
                            _ => match &u.value {
                                UniformValue::_1f(_) => Uniform::new(u.name.clone(), 0.0f32),
                                UniformValue::_4f(..) => Uniform::new(u.name.clone(), [0.0f32; 4]),
                                _ => u.clone(),
                            },
                        }
                    } else {
                        u.clone()
                    }
                })
                .collect(),
            None => self.uniforms.clone(),
        };
        // The same shadow moved under a pixel inside its area (its area is
        // whole logical px, the caster lands on physical px: a third of one
        // apart at 1.5): drawn shifted, not baked again.
        let shift = sub_pixel_shift(&self.baked_uniforms, &wanted);
        let mut stale = shift.is_none();
        let done = super::shadow_cache::bake(renderer, &mut self.baked, &mut stale, &program, &wanted, self.area.size, self.hole, scale, f, pool);
        match done {
            Some(n) => {
                if n > 0 {
                    self.baked_uniforms = wanted;
                    self.shift = (0.0, 0.0);
                } else {
                    self.shift = shift.unwrap_or((0.0, 0.0));
                }
                self.cut = cut.cloned();
            }
            None => {
                self.baked = None;
                self.baked_uniforms.clear();
            }
        }
        done
    }

    /// Logical px the last update damaged (0: held). Rects may overlap,
    /// so it can overstate a little.
    pub fn last_damage(&self) -> i64 {
        self.last_damage
    }

    /// Where it draws an opaque colour (element-local logical, the shape's
    /// inside clear of its corners): only counted at alpha 1.
    pub fn set_opaque(&mut self, opaque: Option<Rectangle<i32, Logical>>) {
        self.opaque = opaque;
    }

    /// What it draws there is nothing: never drawn, never damaged. Set
    /// before `update`.
    pub fn set_hole(&mut self, hole: Option<Rectangle<i32, Logical>>) {
        self.hole = hole;
    }

    pub fn recycle(&mut self, pool: &mut super::blur::TexturePool) {
        if let Some(b) = self.baked.take() {
            pool.release(b.tex);
        }
    }
}

/// The box uniforms that move with the shadow's caster.
const SHIFTED: [&str; 5] = ["caster", "recv0", "recv1", "recv2", "recv3"];

/// How far `now` is from `baked` if it is the same shadow moved by under a
/// logical px (every box in SHIFTED moved by it, nothing else changed):
/// Some((0, 0)) when the same, None when it must be baked again.
fn sub_pixel_shift(baked: &[Uniform<'_>], now: &[Uniform<'_>]) -> Option<(f32, f32)> {
    if baked.len() != now.len() || baked.is_empty() {
        return None;
    }
    let caster = |u: &[Uniform<'_>]| vec4(u, "caster");
    let (b, n) = (caster(baked)?, caster(now)?);
    let d = (n[0] - b[0], n[1] - b[1]);
    if d.0.abs() >= 1.0 || d.1.abs() >= 1.0 {
        return None;
    }
    for (x, y) in baked.iter().zip(now) {
        if x.name != y.name {
            return None;
        }
        if uniforms_eq(std::slice::from_ref(x), std::slice::from_ref(y)) {
            continue;
        }
        if !SHIFTED.contains(&&*x.name) {
            return None;
        }
        let (p, q) = (vec4(baked, &x.name)?, vec4(now, &x.name)?);
        let near = |a: f32, b: f32| (a - b).abs() < 1e-3;
        if !(near(q[0] - p[0], d.0) && near(q[1] - p[1], d.1) && near(q[2], p[2]) && near(q[3], p[3])) {
            return None;
        }
    }
    Some(d)
}

/// A hole a pixel in from each side (its edge may be antialiased).
fn inset<K>(h: Option<Rectangle<i32, K>>) -> Option<Rectangle<i32, K>> {
    let h = h?;
    (h.size.w > 2 && h.size.h > 2).then(|| Rectangle::new((h.loc.x + 1, h.loc.y + 1).into(), (h.size.w - 2, h.size.h - 2).into()))
}

impl Element for FxPixel {
    fn id(&self) -> &Id {
        &self.id
    }
    fn current_commit(&self) -> CommitCounter {
        self.damage.commit()
    }
    fn src(&self) -> Rectangle<f64, Buffer> {
        Rectangle::from_size(self.area.size.to_f64().to_buffer(1.0, Transform::Normal))
    }
    fn geometry(&self, scale: Scale<f64>) -> Rectangle<i32, Physical> {
        self.area.to_physical_precise_round(scale)
    }
    fn opaque_regions(&self, scale: Scale<f64>) -> OpaqueRegions<i32, Physical> {
        let Some(o) = self.opaque.filter(|_| self.alpha >= 1.0 && self.program.is_some()) else { return OpaqueRegions::default() };
        let g = self.geometry(scale);
        let sx = g.size.w as f64 / self.area.size.w.max(1) as f64;
        let sy = g.size.h as f64 / self.area.size.h.max(1) as f64;
        // Whole pixels it covers, one in from the edge.
        shrink_to_physical(o, sx, sy).into_iter().collect()
    }
    fn damage_since(&self, scale: Scale<f64>, commit: Option<CommitCounter>) -> DamageSet<i32, Physical> {
        let geo = self.geometry(scale);
        let sx = geo.size.w as f64 / self.area.size.w.max(1) as f64;
        let sy = geo.size.h as f64 / self.area.size.h.max(1) as f64;
        let bounds = Rectangle::<i32, Physical>::from_size(geo.size);
        let rects: Vec<Rectangle<i32, Physical>> = self
            .damage
            .since(commit, self.area.size)
            .into_iter()
            .filter_map(|r| {
                let x0 = (r.loc.x as f64 * sx).floor() as i32;
                let y0 = (r.loc.y as f64 * sy).floor() as i32;
                let x1 = ((r.loc.x + r.size.w) as f64 * sx).ceil() as i32;
                let y1 = ((r.loc.y + r.size.h) as f64 * sy).ceil() as i32;
                Rectangle::new((x0, y0).into(), (x1 - x0, y1 - y0).into()).intersection(bounds)
            })
            .collect();
        DamageSet::from_slice(&rects)
    }
    fn alpha(&self) -> f32 {
        self.alpha
    }
}

impl RenderElement<GlesRenderer> for FxPixel {
    fn draw(
        &self,
        frame: &mut GlesFrame<'_, '_>,
        src: Rectangle<f64, Buffer>,
        dst: Rectangle<i32, Physical>,
        damage: &[Rectangle<i32, Physical>],
        _opaque_regions: &[Rectangle<i32, Physical>],
    ) -> Result<(), GlesError> {
        let Some(program) = &self.program else { return Ok(()) };
        let sx = dst.size.w as f64 / self.area.size.w.max(1) as f64;
        let sy = dst.size.h as f64 / self.area.size.h.max(1) as f64;
        let hole = self.hole.and_then(|h| shrink_to_physical(h, sx, sy));
        let damage = without_hole(damage, hole);
        crate::render::drawstats::add(&damage);
        if damage.is_empty() {
            return Ok(());
        }
        if let Some(b) = &self.baked {
            // Shifted by `shift` (logical px) in texels: the texture's
            // content lands that much further along.
            let kx = b.used.w as f64 / self.area.size.w.max(1) as f64;
            let ky = b.used.h as f64 / self.area.size.h.max(1) as f64;
            let src = Rectangle::<f64, Buffer>::new(
                (-(self.shift.0 as f64) * kx, -(self.shift.1 as f64) * ky).into(),
                (b.used.w as f64, b.used.h as f64).into(),
            );
            // The peers, cut out here (left out of the bake); v_coords run
            // over the used part of the pooled texture.
            let mut uniforms: Vec<Uniform<'_>> = Vec::new();
            if self.cut.is_some() {
                let t = smithay::backend::renderer::Texture::size(&b.tex);
                let px = [
                    t.w as f32 / b.used.w.max(1) as f32 * self.area.size.w as f32,
                    t.h as f32 / b.used.h.max(1) as f32 * self.area.size.h as f32,
                ];
                uniforms.push(Uniform::new("px", px));
                uniforms.push(Uniform::new("two_level", if self.two_level.is_some() { 1.0f32 } else { 0.0f32 }));
                uniforms.extend(self.uniforms.iter().filter(|u| {
                    u.name == "npeer"
                        || u.name.starts_with("peer")
                        || u.name == "nrecv"
                        || u.name == "recv0"
                        || u.name == "recv1"
                        || u.name == "recv2"
                        || u.name == "recv3"
                        || u.name == "recv_radius"
                        || u.name == "recv_ring_in"
                        || u.name == "recv_ring_out"
                }).cloned());
            }
            return crate::render::gputime::span(self.bucket, || {
                frame.render_texture_from_to(&b.tex, src, dst, &damage, &[], Transform::Normal, self.alpha, self.cut.as_ref(), &uniforms)
            });
        }
        crate::render::gputime::span(self.bucket, || {
            frame.render_pixel_shader_to(
                program,
                src,
                dst,
                self.area.size.to_buffer(1, Transform::Normal),
                Some(&damage),
                self.alpha,
                &self.uniforms,
            )
        })
    }

    fn underlying_storage(&self, _renderer: &mut GlesRenderer) -> Option<UnderlyingStorage<'_>> {
        None
    }
}

/// A texture (a blurred backdrop, a snapshot, the wallpaper) drawn through
/// one of the effect texture programs, at a physical destination.
#[derive(Debug, Clone)]
pub struct FxTexture {
    id: Id,
    damage: DamageHistory<Physical>,
    texture: Option<GlesTexture>,
    tex_serial: u64,
    src: Rectangle<f64, Buffer>,
    dst: Rectangle<i32, Physical>,
    alpha: f32,
    program: Option<GlesTexProgram>,
    uniforms: Vec<Uniform<'static>>,
    opaque: bool,
    /// Element-local (physical) rects it covers opaquely when not `opaque`
    /// whole (a cached glass's rounded box less its corners): what's
    /// under them is culled by the damage tracker. Set before `update`.
    opaque_part: Vec<Rectangle<i32, Physical>>,
    /// Element-local (physical) box the program leaves clear (the inside
    /// of a rim): never drawn.
    hole: Option<Rectangle<i32, Physical>>,
    /// The hole as of the last commit.
    drawn_hole: Option<Rectangle<i32, Physical>>,
    /// A canvas's content generation this element has caught up to.
    content_gen: u64,
    /// The canvas's hard damage generation (for desktop blur capture).
    pub hard_gen: u64,
    bucket: crate::render::gputime::Bucket,
}

impl Default for FxTexture {
    fn default() -> Self {
        FxTexture {
            id: Id::new(),
            damage: DamageHistory::default(),
            texture: None,
            tex_serial: 0,
            src: Rectangle::default(),
            dst: Rectangle::default(),
            alpha: 1.0,
            program: None,
            uniforms: Vec::new(),
            opaque: false,
            opaque_part: Vec::new(),
            hole: None,
            drawn_hole: None,
            content_gen: 0,
            hard_gen: 0,
            bucket: crate::render::gputime::Bucket::OtherFx,
        }
    }
}

impl FxTexture {
    /// Where its GPU time counts (render::gputime).
    pub fn in_bucket(mut self, b: crate::render::gputime::Bucket) -> Self {
        self.bucket = b;
        self
    }

    /// Commit counter for `DesktopPicture`: `hard_gen` when set so soft
    /// paints on a desktop canvas do not remake the desktop blur, otherwise
    /// the element's own damage commit.
    pub fn desktop_commit(&self) -> CommitCounter {
        if self.hard_gen > 0 {
            CommitCounter::from(self.hard_gen as usize)
        } else {
            self.damage.commit()
        }
    }
    /// Get the underlying texture, if available.
    pub fn texture(&self) -> Option<&GlesTexture> {
        self.texture.as_ref()
    }

    /// A canvas repainted in place (same texture, same serial): damages
    /// only what its paints since this element last looked changed
    /// (`history`: generation, texture px rects), mapped through src to
    /// dst. Too far behind (or new): the whole element. Call after update.
    pub fn content(&mut self, generation: u64, history: &std::collections::VecDeque<(u64, Vec<[i32; 4]>)>) {
        if generation == self.content_gen {
            return;
        }
        let since = std::mem::replace(&mut self.content_gen, generation);
        let reaches = since > 0 && history.front().is_some_and(|(g, _)| *g <= since + 1);
        if !reaches || self.src.size.w <= 0.0 || self.src.size.h <= 0.0 {
            self.damage.add(vec![Rectangle::from_size(self.dst.size)]);
            return;
        }
        let kx = self.dst.size.w as f64 / self.src.size.w;
        let ky = self.dst.size.h as f64 / self.src.size.h;
        let full = Rectangle::<i32, Physical>::from_size(self.dst.size);
        let mut rects = Vec::new();
        for (_, paint) in history.iter().filter(|(g, _)| *g > since) {
            for r in paint {
                // Out a pixel each way: linear filtering reaches a texel over.
                let x0 = ((r[0] as f64 - self.src.loc.x) * kx).floor() as i32 - 1;
                let y0 = ((r[1] as f64 - self.src.loc.y) * ky).floor() as i32 - 1;
                let x1 = (((r[0] + r[2]) as f64 - self.src.loc.x) * kx).ceil() as i32 + 1;
                let y1 = (((r[1] + r[3]) as f64 - self.src.loc.y) * ky).ceil() as i32 + 1;
                if let Some(d) = Rectangle::<i32, Physical>::new((x0, y0).into(), (x1 - x0, y1 - y0).into()).intersection(full) {
                    rects.push(d);
                }
            }
        }
        if !rects.is_empty() {
            self.damage.add(rects);
        }
    }

    /// `serial` names the texture's contents: a new one (a re-rendered
    /// blur) damages the element even when nothing else moved.
    #[allow(clippy::too_many_arguments)]
    pub fn update(
        &mut self,
        texture: &GlesTexture,
        serial: u64,
        src: Rectangle<f64, Buffer>,
        dst: Rectangle<i32, Physical>,
        alpha: f32,
        program: Option<&GlesTexProgram>,
        uniforms: &[Uniform<'static>],
        opaque: bool,
    ) {
        self.update_hinted(texture, serial, src, dst, alpha, program, uniforms, opaque, DamageHints::default());
    }

    /// The same when only the texture's contents changed, and only inside
    /// `changed` (screen, physical): damages those rects (grown by `reach`,
    /// what the program reads round a texel: the glass's lens) instead of
    /// the whole element. Anything else changing falls back to `update`.
    #[allow(clippy::too_many_arguments)]
    pub fn update_patched(
        &mut self,
        texture: &GlesTexture,
        serial: u64,
        src: Rectangle<f64, Buffer>,
        dst: Rectangle<i32, Physical>,
        alpha: f32,
        program: Option<&GlesTexProgram>,
        uniforms: &[Uniform<'static>],
        changed: Option<&[Rectangle<i32, Physical>]>,
        reach: i32,
    ) {
        let only_contents = self.texture.is_some()
            && self.dst == dst
            && self.src == src
            && self.alpha == alpha
            && !self.opaque
            && self.program.is_some() == program.is_some()
            && self.tex_serial != serial
            && uniforms_eq(&self.uniforms, uniforms);
        let Some(changed) = changed.filter(|_| only_contents) else {
            return self.update(texture, serial, src, dst, alpha, program, uniforms, false);
        };
        let rects: Vec<Rectangle<i32, Physical>> = changed
            .iter()
            .filter_map(|r| {
                let g = Rectangle::new((r.loc.x - reach, r.loc.y - reach).into(), (r.size.w + 2 * reach, r.size.h + 2 * reach).into());
                g.intersection(dst).map(|i| Rectangle::new(i.loc - dst.loc, i.size))
            })
            .collect();
        self.texture = Some(texture.clone());
        self.program = program.cloned();
        self.tex_serial = serial;
        if !rects.is_empty() {
            self.damage.add(rects);
        }
    }

    /// If only the texture's contents changed since the last update, and only inside `changed`
    /// (screen, physical; `reach` px round it are read too): damages that much. False: more did,
    /// or nothing: `update_hinted`.
    #[allow(clippy::too_many_arguments)]
    pub fn patch_contents(
        &mut self,
        texture: &GlesTexture,
        serial: u64,
        src: Rectangle<f64, Buffer>,
        dst: Rectangle<i32, Physical>,
        alpha: f32,
        program: &GlesTexProgram,
        uniforms: &[Uniform<'static>],
        changed: Rectangle<i32, Physical>,
        reach: i32,
    ) -> bool {
        let only = self.texture.is_some() && self.dst == dst && self.src == src && self.alpha == alpha && self.tex_serial != serial && uniforms_eq(&self.uniforms, uniforms);
        if only {
            self.update_patched(texture, serial, src, dst, alpha, Some(program), uniforms, Some(&[changed]), reach);
        }
        only
    }

    /// The same, `hints` saying what changes damage less than the whole
    /// (see `DamageHints`). Set the hole first.
    #[allow(clippy::too_many_arguments)]
    pub fn update_hinted(
        &mut self,
        texture: &GlesTexture,
        serial: u64,
        src: Rectangle<f64, Buffer>,
        dst: Rectangle<i32, Physical>,
        alpha: f32,
        program: Option<&GlesTexProgram>,
        uniforms: &[Uniform<'static>],
        opaque: bool,
        hints: DamageHints<'_>,
    ) {
        let moved = self.texture.is_none() || self.dst != dst;
        let other = self.tex_serial != serial
            || self.src != src
            || self.alpha != alpha
            || self.opaque != opaque
            || self.program.is_some() != program.is_some();
        self.texture = Some(texture.clone());
        self.program = program.cloned();
        if !moved && !other && uniforms_eq(&self.uniforms, uniforms) {
            return;
        }
        let clear = if moved { None } else { both_clear(inset(self.drawn_hole), inset(self.hole)) };
        let rects = if moved {
            vec![Rectangle::from_size(dst.size)]
        } else if other {
            damage_rects(&[[0.0, 0.0, dst.size.w as f32, dst.size.h as f32]], 1.0, dst.size, &clear.into_iter().collect::<Vec<_>>())
        } else {
            change_damage(&self.uniforms, uniforms, hints, dst.size, clear)
        };
        self.damage.add(rects);
        self.tex_serial = serial;
        self.src = src;
        self.dst = dst;
        self.alpha = alpha;
        self.uniforms = uniforms.to_vec();
        self.opaque = opaque;
        self.drawn_hole = self.hole;
    }

    /// Set before `update`.
    pub fn set_hole(&mut self, hole: Option<Rectangle<i32, Physical>>) {
        self.hole = hole;
    }

    /// Where it covers opaquely, if not whole (see `opaque_part`). A
    /// change damages nothing: the tracker redraws what it uncovers.
    pub fn set_opaque_part(&mut self, part: Vec<Rectangle<i32, Physical>>) {
        self.opaque_part = part;
    }
}

impl Element for FxTexture {
    fn id(&self) -> &Id {
        &self.id
    }
    fn current_commit(&self) -> CommitCounter {
        self.damage.commit()
    }
    fn src(&self) -> Rectangle<f64, Buffer> {
        self.src
    }
    fn geometry(&self, _scale: Scale<f64>) -> Rectangle<i32, Physical> {
        self.dst
    }
    fn damage_since(&self, _scale: Scale<f64>, commit: Option<CommitCounter>) -> DamageSet<i32, Physical> {
        DamageSet::from_slice(&self.damage.since(commit, self.dst.size))
    }
    fn opaque_regions(&self, _scale: Scale<f64>) -> OpaqueRegions<i32, Physical> {
        if self.alpha < 1.0 {
            OpaqueRegions::default()
        } else if self.opaque {
            OpaqueRegions::from_slice(&[Rectangle::from_size(self.dst.size)])
        } else {
            OpaqueRegions::from_slice(&self.opaque_part)
        }
    }
    fn alpha(&self) -> f32 {
        self.alpha
    }
}

impl RenderElement<GlesRenderer> for FxTexture {
    fn draw(
        &self,
        frame: &mut GlesFrame<'_, '_>,
        src: Rectangle<f64, Buffer>,
        dst: Rectangle<i32, Physical>,
        damage: &[Rectangle<i32, Physical>],
        opaque_regions: &[Rectangle<i32, Physical>],
    ) -> Result<(), GlesError> {
        let Some(texture) = &self.texture else { return Ok(()) };
        let damage = without_hole(damage, self.hole);
        crate::render::drawstats::add(&damage);
        if damage.is_empty() {
            return Ok(());
        }
        crate::render::gputime::span(self.bucket, || {
            frame.render_texture_from_to(
                texture,
                src,
                dst,
                &damage,
                opaque_regions,
                Transform::Normal,
                self.alpha,
                self.program.as_ref(),
                &self.uniforms,
            )
        })
    }

    fn underlying_storage(&self, _renderer: &mut GlesRenderer) -> Option<UnderlyingStorage<'_>> {
        None
    }
}

/// A logical element-local box at (sx, sy) physical px per logical px,
/// shrunk to whole pixels it covers entirely (and one more, for the
/// antialiased edge).
fn shrink_to_physical(h: Rectangle<i32, Logical>, sx: f64, sy: f64) -> Option<Rectangle<i32, Physical>> {
    let x0 = (h.loc.x as f64 * sx).ceil() as i32 + 1;
    let y0 = (h.loc.y as f64 * sy).ceil() as i32 + 1;
    let x1 = ((h.loc.x + h.size.w) as f64 * sx).floor() as i32 - 1;
    let y1 = ((h.loc.y + h.size.h) as f64 * sy).floor() as i32 - 1;
    (x1 > x0 && y1 > y0).then(|| Rectangle::new((x0, y0).into(), (x1 - x0, y1 - y0).into()))
}

/// The damage (element-local) less the hole.
fn without_hole(
    damage: &[Rectangle<i32, Physical>],
    hole: Option<Rectangle<i32, Physical>>,
) -> Vec<Rectangle<i32, Physical>> {
    match hole {
        Some(h) if !h.is_empty() => damage.iter().flat_map(|d| d.subtract_rect(h)).collect(),
        _ => damage.to_vec(),
    }
}

/// The xform uniform for showing `src` (texture px) of a texture of
/// `tex_size` clipped to the whole destination: uv -> 0..1 over dst.
pub fn crop_xform(src: Rectangle<f64, Buffer>, tex_size: Size<i32, Buffer>) -> [f32; 4] {
    let (tw, th) = (tex_size.w.max(1) as f64, tex_size.h.max(1) as f64);
    let ax = tw / src.size.w.max(1e-6);
    let ay = th / src.size.h.max(1e-6);
    [ax as f32, ay as f32, (-src.loc.x / src.size.w.max(1e-6)) as f32, (-src.loc.y / src.size.h.max(1e-6)) as f32]
}

/// Commits of a `Gained` element: this bit, the inner commit, and the gain's
/// serial (low 16 bits). A raw inner commit never has it.
const GAINED_BIT: usize = 1 << 62;
const GAIN_SERIAL_BITS: u32 = 16;

fn commit_raw(c: CommitCounter) -> usize {
    c.distance(Some(CommitCounter::default())).unwrap_or(0)
}

/// An item's element under adaptive brightness's shroud: every colour it
/// draws multiplied by `gain` (GlesFrame::set_gain, the blend constant), as
/// black at alpha 1 - gain over it alone would. Its commit carries a serial
/// that moves with the gain, so every damage tracker (the output's, the
/// luminance sampler's, screencopy's) redraws it whole when the gain moves;
/// unwrapped again, its commit drops back and that is a full damage too.
pub struct Gained {
    inner: Box<crate::render::OutputElement>,
    gain: f32,
    serial: usize,
}

impl Gained {
    pub fn new(inner: crate::render::OutputElement, gain: f32, serial: usize) -> Gained {
        Gained { inner: Box::new(inner), gain, serial }
    }

    pub fn inner(&self) -> &crate::render::OutputElement {
        &self.inner
    }
}

impl Element for Gained {
    fn id(&self) -> &Id {
        self.inner.id()
    }
    fn current_commit(&self) -> CommitCounter {
        let inner = commit_raw(self.inner.current_commit()) & ((1 << (62 - GAIN_SERIAL_BITS)) - 1);
        CommitCounter::from(GAINED_BIT | (inner << GAIN_SERIAL_BITS) | (self.serial & ((1 << GAIN_SERIAL_BITS) - 1)))
    }
    fn geometry(&self, scale: Scale<f64>) -> Rectangle<i32, Physical> {
        self.inner.geometry(scale)
    }
    fn src(&self) -> Rectangle<f64, Buffer> {
        self.inner.src()
    }
    fn transform(&self) -> Transform {
        self.inner.transform()
    }
    fn damage_since(&self, scale: Scale<f64>, commit: Option<CommitCounter>) -> DamageSet<i32, Physical> {
        let mask = (1 << GAIN_SERIAL_BITS) - 1;
        match commit.map(commit_raw) {
            Some(p) if p & GAINED_BIT != 0 && p & mask == self.serial & mask => {
                self.inner.damage_since(scale, Some(CommitCounter::from((p & !GAINED_BIT) >> GAIN_SERIAL_BITS)))
            }
            _ => DamageSet::from_slice(&[Rectangle::from_size(self.geometry(scale).size)]),
        }
    }
    fn opaque_regions(&self, scale: Scale<f64>) -> OpaqueRegions<i32, Physical> {
        // Still covers what's under it: only its colours are scaled.
        self.inner.opaque_regions(scale)
    }
    fn alpha(&self) -> f32 {
        self.inner.alpha()
    }
    fn kind(&self) -> Kind {
        self.inner.kind()
    }
}

impl RenderElement<GlesRenderer> for Gained {
    fn draw(
        &self,
        frame: &mut GlesFrame<'_, '_>,
        src: Rectangle<f64, Buffer>,
        dst: Rectangle<i32, Physical>,
        damage: &[Rectangle<i32, Physical>],
        opaque_regions: &[Rectangle<i32, Physical>],
    ) -> Result<(), GlesError> {
        frame.set_gain(Some(self.gain));
        let res = RenderElement::<GlesRenderer>::draw(&*self.inner, frame, src, dst, damage, opaque_regions);
        frame.set_gain(None);
        res
    }
    // Never scanned out directly: the plane would show it ungained.
    fn underlying_storage(&self, _renderer: &mut GlesRenderer) -> Option<UnderlyingStorage<'_>> {
        None
    }
}

#[cfg(test)]
mod minify_tests {
    use super::minify_taps;

    /// No filter at rest (whatever scale the client draws at), growing from
    /// nothing as the picture shrinks, and no step where the grid changes.
    #[test]
    fn taps_fade_in_from_rest() {
        let t = |f: f64, rest: f64| minify_taps([f; 2], [rest; 2], [1.0; 2]);
        for rest in [0.5, 1.0, 1.6, 2.0] {
            assert_eq!(t(rest, rest), [0.0; 3]);
            assert_eq!(t(rest * 0.9, rest), [0.0; 3]);
        }
        let spread = |t: [f32; 3]| t[0] as f64 * if t[2] > 0.5 { 1.25f64.sqrt() } else { 1.0 };
        let mut last = 0.0;
        for i in 0..500 {
            let d = spread(t(1.0 + i as f64 * 0.01, 1.0));
            assert!(d >= last && d - last < 0.06, "step {i}: {last} -> {d}");
            last = d;
        }
        // The overview's zoom: four taps, no texel left out between them.
        let o = t(1.0 / 0.42, 1.0);
        assert!(o[2] == 0.0 && o[0] > 0.5 && o[0] < 1.0, "{o:?}");
    }
}
