//! MYSHELL_DRAW_STATS=1 (headless, diagnostic): counts the pixels each
//! element actually shades per frame (after the damage tracker's culling and
//! the effects' own hole skipping) and logs a breakdown of one damaged frame
//! in every 60. GPU busy time swings with the GPU clock and whatever else
//! shares it; shaded pixels per element don't.

use std::cell::Cell;
use std::sync::OnceLock;

use smithay::backend::renderer::element::{Element, Id, Kind, RenderElement, UnderlyingStorage};
use smithay::backend::renderer::gles::{GlesError, GlesFrame, GlesRenderer};
use smithay::backend::renderer::utils::{CommitCounter, DamageSet, OpaqueRegions};
use smithay::utils::{Buffer, Physical, Rectangle, Scale, Transform};

use super::OutputElement;

thread_local! {
    static SHADED: Cell<u64> = const { Cell::new(0) };
    static FX_COUNTED: Cell<bool> = const { Cell::new(false) };
}

pub fn on() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("MYSHELL_DRAW_STATS").is_some_and(|v| v != "0"))
}

fn area(rects: &[Rectangle<i32, Physical>]) -> u64 {
    rects.iter().map(|r| r.size.w.max(0) as u64 * r.size.h.max(0) as u64).sum()
}

/// Called by the effect elements with what they really draw (holes taken out).
pub fn add(rects: &[Rectangle<i32, Physical>]) {
    if !on() {
        return;
    }
    SHADED.with(|c| c.set(c.get() + area(rects)));
    FX_COUNTED.with(|c| c.set(true));
}

pub struct Counted<'a> {
    pub inner: &'a OutputElement,
    pub px: Cell<u64>,
}

impl<'a> Counted<'a> {
    pub fn new(inner: &'a OutputElement) -> Self {
        Counted { inner, px: Cell::new(0) }
    }

    pub fn label(&self) -> String {
        fn name(e: &OutputElement) -> String {
            match e {
                OutputElement::Surface(_) => "surface".into(),
                OutputElement::Rescaled(_) => "rescaled-surface".into(),
                OutputElement::Clipped(_) => "clipped-surface".into(),
                OutputElement::Pixel(_) => "fx-pixel".into(),
                OutputElement::Texture(_) => "fx-texture".into(),
                OutputElement::Memory(_) => "memory".into(),
                OutputElement::Gained(g) => format!("gained({})", name(g.inner())),
                _ => "other".into(),
            }
        }
        let g = self.inner.geometry(Scale::from(1.0));
        let opaque: u64 = self.inner.opaque_regions(Scale::from(1.0)).iter().map(|r| r.size.w.max(0) as u64 * r.size.h.max(0) as u64).sum();
        format!(
            "{:<26} {:>5},{:<5} {:>5}x{:<5} alpha {:.2} opaque {:>6.3} Mpx",
            name(self.inner), g.loc.x, g.loc.y, g.size.w, g.size.h, self.inner.alpha(), opaque as f64 / 1e6
        )
    }
}

impl Element for Counted<'_> {
    fn id(&self) -> &Id {
        self.inner.id()
    }
    fn current_commit(&self) -> CommitCounter {
        self.inner.current_commit()
    }
    fn src(&self) -> Rectangle<f64, Buffer> {
        self.inner.src()
    }
    fn transform(&self) -> Transform {
        self.inner.transform()
    }
    fn geometry(&self, scale: Scale<f64>) -> Rectangle<i32, Physical> {
        self.inner.geometry(scale)
    }
    fn damage_since(&self, scale: Scale<f64>, commit: Option<CommitCounter>) -> DamageSet<i32, Physical> {
        self.inner.damage_since(scale, commit)
    }
    fn opaque_regions(&self, scale: Scale<f64>) -> OpaqueRegions<i32, Physical> {
        self.inner.opaque_regions(scale)
    }
    fn alpha(&self) -> f32 {
        self.inner.alpha()
    }
    fn kind(&self) -> Kind {
        self.inner.kind()
    }
}

impl RenderElement<GlesRenderer> for Counted<'_> {
    fn draw(
        &self,
        frame: &mut GlesFrame<'_, '_>,
        src: Rectangle<f64, Buffer>,
        dst: Rectangle<i32, Physical>,
        damage: &[Rectangle<i32, Physical>],
        opaque_regions: &[Rectangle<i32, Physical>],
    ) -> Result<(), GlesError> {
        let before = SHADED.with(Cell::get);
        FX_COUNTED.with(|c| c.set(false));
        let res = RenderElement::<GlesRenderer>::draw(self.inner, frame, src, dst, damage, opaque_regions);
        let px = if FX_COUNTED.with(Cell::get) { SHADED.with(Cell::get) - before } else { area(damage) };
        self.px.set(self.px.get() + px);
        res
    }
    fn underlying_storage(&self, _renderer: &mut GlesRenderer) -> Option<UnderlyingStorage<'_>> {
        None
    }
}

/// Logs one frame's breakdown in every 60 damaged ones.
pub fn report(counted: &[Counted<'_>], output_px: u64) {
    static FRAME: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let total: u64 = counted.iter().map(|c| c.px.get()).sum();
    if total == 0 {
        return;
    }
    let n = FRAME.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    // MYSHELL_DRAW_STATS=2: every frame's breakdown.
    static EVERY: OnceLock<bool> = OnceLock::new();
    let every = *EVERY.get_or_init(|| std::env::var("MYSHELL_DRAW_STATS").is_ok_and(|v| v == "2"));
    if !every && n % 60 != 0 {
        tracing::info!("draw total: frame {n}: {:.2} Mpx", total as f64 / 1e6);
        return;
    }
    let mut lines = format!(
        "draw stats: frame {n}: {:.2} Mpx shaded = {:.2}x the output, {} elements\n",
        total as f64 / 1e6,
        total as f64 / output_px.max(1) as f64,
        counted.len()
    );
    // Top of the scene first (the list is drawn bottom-up from the end).
    for (i, c) in counted.iter().enumerate() {
        let px = c.px.get();
        if px > 0 {
            lines += &format!("  #{i:<3} {}  {:>8.3} Mpx\n", c.label(), px as f64 / 1e6);
        }
    }
    tracing::info!("{lines}");
}

/// This thread's CPU time, ns.
pub fn thread_cpu() -> u64 {
    let mut ts = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    unsafe { libc::clock_gettime(libc::CLOCK_THREAD_CPUTIME_ID, &mut ts) };
    ts.tv_sec as u64 * 1_000_000_000 + ts.tv_nsec as u64
}

/// The plugin's canvas_paint and the GL reset after it (thread CPU ns):
/// averages logged every 120 paints.
pub fn canvas_paint_time(paint: u64, reset: u64) {
    if !on() {
        return;
    }
    if std::env::var("MYSHELL_DRAW_STATS").is_ok_and(|v| v == "2") {
        tracing::info!("canvas painted: {:.3} ms plugin", paint as f64 / 1e6);
    }
    thread_local! { static ACC: Cell<(u64, u64, u64)> = const { Cell::new((0, 0, 0)) }; }
    ACC.with(|a| {
        let (n, p, r) = a.get();
        let (n, p, r) = (n + 1, p + paint, r + reset);
        if n == 120 {
            tracing::info!("canvas paint: {:.3} ms plugin, {:.3} ms gl reset (thread CPU, mean of 120)", p as f64 / 120e6, r as f64 / 120e6);
            a.set((0, 0, 0));
        } else {
            a.set((n, p, r));
        }
    });
}
