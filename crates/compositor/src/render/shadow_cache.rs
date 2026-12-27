//! The shadow cache: a shadow element's analytic shader rendered once into
//! a texture, then drawn as that texture.
//!
//! A shadow depends only on its caster's box, radius and height and on its
//! receivers and peers, all in element-local coordinates (see
//! `Ctx::shadow`). Moving the whole thing (a workspace slide, a window
//! dragged over the bare desktop) or fading it changes none of that, so
//! the baked texture is translated and drawn with the new alpha: one
//! texture fetch a pixel in place of the shader's gaussian sums. The
//! peers (things at its height or above, cut out of it) are left out of
//! the bake and cut when drawing (`Shaders::shadow_cut`): in a slide the
//! bar's islands move against a window's shadow, and that costs a rounded-
//! box test, not a bake. Any other uniform change (a receiver moved under
//! it) or a new size bakes it again whole. Baking only the rects the damage hints name came out wrong
//! (stale bands beside the casters after a slide) and saved little, so it
//! is not done.
//!
//! The texture is half the element's physical size: a shadow is soft and
//! bilinear upsampling hides it. Where a receiver's edge is baked in (the
//! bar's shadow stepping onto a window under it) the step softens by a
//! texel: measured headless, at most 15 of 255 over ~600 px at scale 1.5,
//! 28 at scale 1 (a 0.75 texel per logical px texture did no better).
//! `MYSHELL_CORE_SHADOW_CACHE`: `0` draws the shader live as before, `1`
//! bakes at full size (exact; the bar's rebakes then cost more GPU).
//!
//! In C terms: each shadow owns a small offscreen bitmap and a "stale"
//! flag; the scene build calls `bake` after updating the shadow's
//! parameters, and the frame draws the bitmap.

use smithay::backend::renderer::gles::{GlesPixelProgram, GlesRenderer, GlesTexture, Uniform};
use smithay::backend::renderer::{Bind, Color32F, Frame, Renderer, Texture};
use smithay::utils::{Buffer, Logical, Physical, Rectangle, Size, Transform};

use super::blur::{bucket, TexturePool};

/// A shadow's baked texture: the element's whole area in its top-left
/// `used` texels (the texture is pooled to 32 px steps).
#[derive(Debug, Clone)]
pub struct Baked {
    pub tex: GlesTexture,
    pub used: Size<i32, Buffer>,
    /// The element's logical size and the scale it was baked for.
    pub size: Size<i32, Logical>,
    scale: f64,
}

/// The texture's fraction of the element's physical size; None: off.
pub fn factor() -> Option<f64> {
    static F: std::sync::OnceLock<Option<f64>> = std::sync::OnceLock::new();
    *F.get_or_init(|| match stillwater_common::ipc::env_var("SHADOW_CACHE").as_deref() {
        Some("0") => None,
        Some("1") => Some(1.0),
        _ => Some(0.5),
    })
}

/// Bakes the shader (`program` with `uniforms` over a `size` logical
/// element) into `baked` when `stale` or when the size or scale changed.
/// `hole` (element-local logical) is left out: nothing is ever drawn there.
/// Returns the texels baked (0: it was current), None on a GL failure
/// (the caller draws the shader live).
#[allow(clippy::too_many_arguments)]
pub fn bake(
    renderer: &mut GlesRenderer,
    baked: &mut Option<Baked>,
    stale: &mut bool,
    program: &GlesPixelProgram,
    uniforms: &[Uniform<'static>],
    size: Size<i32, Logical>,
    hole: Option<Rectangle<i32, Logical>>,
    scale: f64,
    factor: f64,
    pool: &mut TexturePool,
) -> Option<i64> {
    let fresh = baked.as_ref().is_some_and(|b| b.size == size && b.scale == scale);
    if fresh && !*stale {
        return Some(0);
    }
    *stale = false;
    let k = scale * factor;
    let used = Size::<i32, Buffer>::from((((size.w as f64) * k).ceil().max(1.0) as i32, ((size.h as f64) * k).ceil().max(1.0) as i32));
    let pooled = bucket(used);
    if !super::blur::time_for(pooled) {
        *stale = true;
        return None;
    }
    let mut tex = match baked.take() {
        Some(b) if b.tex.size() == pooled => b.tex,
        Some(b) => {
            pool.release(b.tex);
            pool.acquire(renderer, pooled)?
        }
        None => pool.acquire(renderer, pooled)?,
    };
    // The hole, shrunk to texels wholly inside it.
    let hole = hole.and_then(|h| {
        let x0 = ((h.loc.x as f64) * k).ceil() as i32 + 1;
        let y0 = ((h.loc.y as f64) * k).ceil() as i32 + 1;
        let x1 = (((h.loc.x + h.size.w) as f64) * k).floor() as i32 - 1;
        let y1 = (((h.loc.y + h.size.h) as f64) * k).floor() as i32 - 1;
        (x1 > x0 && y1 > y0).then(|| Rectangle::<i32, Physical>::new((x0, y0).into(), (x1 - x0, y1 - y0).into()))
    });
    let dst = Rectangle::<i32, Physical>::from_size((used.w, used.h).into());
    let draw: Vec<Rectangle<i32, Physical>> = match hole {
        Some(h) => dst.subtract_rect(h),
        None => vec![dst],
    };
    let tsize = Size::<i32, Physical>::from((pooled.w, pooled.h));
    let ok = (|| -> Option<()> {
        let mut fb = renderer.bind(&mut tex).ok()?;
        let mut frame = renderer.render(&mut fb, tsize, Transform::Normal).ok()?;
        // The pool's slack too, so the filter never reads stale texels.
        frame.clear(Color32F::TRANSPARENT, &[Rectangle::from_size(tsize)]).ok()?;
        if !draw.is_empty() {
            let src = Rectangle::<f64, Buffer>::from_size((size.w as f64, size.h as f64).into());
            frame.render_pixel_shader_to(program, src, dst, size.to_buffer(1, Transform::Normal), Some(&draw), 1.0, uniforms).ok()?;
        }
        let _ = frame.finish().ok()?;
        Some(())
    })()
    .is_some();
    if !ok {
        return None;
    }
    *baked = Some(Baked { tex, used, size, scale });
    Some(used.w as i64 * used.h as i64)
}
