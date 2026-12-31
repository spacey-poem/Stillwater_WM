//! Building each frame: the wallpaper, the shell's layers, the windows on
//! the camera strip (with their shadows, glass, rounded content, rims and
//! blooms), the overview, the closing snapshots and the cursor — then the
//! live blurs, which need everything under them drawn first.

pub mod blur;
pub mod cover;
mod turn;
pub mod drawstats;
pub mod elements;
pub mod gputime;
pub mod icons;
pub mod shaders;
pub mod wallpaper;
pub mod windows_damage;
pub mod blur_trace;
mod compose;
mod shadow_cache;
mod stack;

use std::collections::{HashMap, HashSet};
use std::time::{Duration, Instant};

use stillwater_common::ipc::LayerStyle;
use smithay::backend::allocator::Fourcc;
use smithay::backend::renderer::element::memory::MemoryRenderBufferRenderElement;
use smithay::backend::renderer::element::surface::{render_elements_from_surface_tree, WaylandSurfaceRenderElement};
use smithay::backend::renderer::element::utils::RescaleRenderElement;
use smithay::backend::renderer::element::{Element, Kind, RenderElement};
use smithay::backend::renderer::gles::{GlesRenderer, GlesTexProgram, GlesTexture, Uniform, UniformValue};
use smithay::backend::renderer::{Bind, Color32F, Frame, Offscreen, Renderer, Texture};
use smithay::desktop::{layer_map_for_output, LayerSurface, PopupManager};
use smithay::input::pointer::CursorImageStatus;
use smithay::output::Output;
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::reexports::wayland_server::Resource;
use smithay::utils::{Buffer, Logical, Physical, Point, Rectangle, Scale, Size, Transform};
use smithay::wayland::compositor::with_states;

use crate::config::{BlurConfig, Config, LensConfig, RimConfig, ShadowConfig};
use crate::shadow::{self, level};
use crate::state::{DndIcon, State};
use crate::scene::{self, Entry, Material, Outline, Under, What};
use crate::wm::{smoothstep, Wm};
use elements::{crop_xform, minify_taps, ClippedSurface, DamageHints, FxPixel, FxTexture, Gained};
use shaders::Shaders;

smithay::backend::renderer::element::render_elements! {
    pub OutputElement<=GlesRenderer>;
    Surface = WaylandSurfaceRenderElement<GlesRenderer>,
    Rescaled = RescaleRenderElement<WaylandSurfaceRenderElement<GlesRenderer>>,
    Clipped = ClippedSurface,
    Pixel = FxPixel,
    Texture = FxTexture,
    Memory = MemoryRenderBufferRenderElement<GlesRenderer>,
    Gained = Gained,
}

impl OutputElement {
    /// Itself without adaptive brightness's gain.
    pub fn ungained(&self) -> &OutputElement {
        match self {
            OutputElement::Gained(g) => g.inner(),
            e => e,
        }
    }

    /// Commit counter for `DesktopPicture` (uses `hard_gen` on desktop canvases).
    pub fn desktop_commit(&self) -> smithay::backend::renderer::utils::CommitCounter {
        match self.ungained() {
            OutputElement::Texture(t) => t.desktop_commit(),
            e => e.current_commit(),
        }
    }
}

/// Desktop background behind everything (Theme.background).
pub const CLEAR_COLOR: [f32; 4] = [0.11, 0.106, 0.122, 1.0];

/// Per-thing effect state, kept across frames so unchanged effects keep
/// their identity (and cost nothing in the damage tracker).
struct Slot {
    shadow: FxPixel,
    rim: FxTexture,
    backdrop: FxTexture,
    picture: FxTexture,
    tint: FxPixel,
    /// The live glass's own element, so a crossfade can draw it over the
    /// cached picture's `backdrop` (both are on screen for a moment).
    backdrop_live: FxTexture,
    /// The far picture's crop (`Glass::Far`): its own element, so a
    /// crossfade between the depths has both on screen.
    backdrop_far: FxTexture,
    /// Over a slidebox crop: the screen-fixed part of the windows layer
    /// (a dock layer), blurred in screen space (`Fx::fixed`).
    backdrop_fixed: FxTexture,
    /// Over both: what is in flight above the bars (`Fx::motion`).
    backdrop_motion: FxTexture,
    /// Zoomed out: the blur of the room round the shrunken desktop, under
    /// the cached glass (`glass_room`), and its capture.
    backdrop_room: FxTexture,
    room: Option<blur::LiveBlur>,
    /// One of a stack of windows: what is below it, blurred, and its shadow (stack.rs).
    stack: Option<stack::StackPicture>,
    /// Set when this slot crops the workspace's shared top-of-stack picture (`Fx::top_stacks`).
    stack_ws: Option<usize>,
    patch: FxTexture,
    /// Which blurs the glass shows, and how far it is on its way to others.
    glass_mix: Option<GlassMix>,
    live: Option<blur::LiveBlur>,
    /// Cached reflection-only bloom (`!transmits`) baked into an offscreen
    /// texture, reused across translations and alpha fades.
    baked_bloom: Option<BakedBloom>,
    /// A compose canvas's backdrop capture and what was drawn of it.
    compose: Option<compose::ComposeLayer>,
}

struct BakedBloom {
    tex: GlesTexture,
    serial: u64,
    size: Size<i32, Physical>,
    shaped: bool,
    uniforms: Vec<Uniform<'static>>,
}

impl Default for Slot {
    fn default() -> Self {
        use gputime::Bucket as B;
        Slot {
            shadow: FxPixel::default().in_bucket(B::Shadow),
            rim: FxTexture::default().in_bucket(B::Rim),
            backdrop: FxTexture::default().in_bucket(B::Glass),
            picture: FxTexture::default().in_bucket(B::Picture),
            tint: FxPixel::default().in_bucket(B::Tint),
            backdrop_live: FxTexture::default().in_bucket(B::Glass),
            backdrop_far: FxTexture::default().in_bucket(B::Glass),
            backdrop_fixed: FxTexture::default().in_bucket(B::Glass),
            backdrop_motion: FxTexture::default().in_bucket(B::Glass),
            backdrop_room: FxTexture::default().in_bucket(B::Glass),
            room: None,
            stack: None,
            stack_ws: None,
            patch: FxTexture::default().in_bucket(B::Shadow),
            glass_mix: None,
            live: None,
            baked_bloom: None,
            compose: None,
        }
    }
}

/// A share on its way between 0 and 1. Turned round midway it goes back
/// from where it is: `x` runs evenly in time, what is shown is eased.
#[derive(Clone, Copy)]
struct Share {
    x0: f32,
    to: f32,
    since: Instant,
}

impl Share {
    fn at(to: f32) -> Self {
        Share { x0: to, to, since: Instant::now() }
    }
    fn x(&self) -> f32 {
        let gone = self.since.elapsed().as_secs_f32() / GLASS_FADE.as_secs_f32();
        if self.to >= self.x0 { (self.x0 + gone).min(self.to) } else { (self.x0 - gone).max(self.to) }
    }
    fn aim(&mut self, to: f32, animate: bool) {
        if !animate {
            *self = Share::at(to);
        } else if to != self.to {
            *self = Share { x0: self.x(), to, since: Instant::now() };
        }
    }
    fn moving(&self) -> bool {
        self.x() != self.to
    }
    fn shown(&self) -> f32 {
        let x = self.x();
        x * x * (3.0 - 2.0 * x)
    }
}

/// What a glass is made of: the desktop picture, near or `far` (the popouts'
/// blur), and over it how much of what else is under it (`live`).
#[derive(Clone, Copy)]
struct GlassMix {
    far: Share,
    live: Share,
}

/// Where the thing's glass comes from.
#[derive(Clone, Copy, PartialEq, Default)]
enum Glass {
    #[default]
    None,
    /// A crop of the desktop picture (the original's cached desktop glass).
    Cached,
    /// A crop of the far desktop picture (quarter resolution, twice the
    /// blur): a Cached glass high enough above the windows (`GlassLook::far`).
    Far,
    /// What's really underneath, blurred this frame.
    Live,
    /// A window of a stack: the desktop and the windows below it (stack.rs).
    Stack,
}

enum Item {
    El(OutputElement),
    /// `shape`: an outline's `sh_*` uniforms (rect's physical px), drawn
    /// with the SHAPED glass. `edge`: its lens, ring and casters.
    Live {
        key: u64,
        rect: Rectangle<i32, Physical>,
        radius: f32,
        alpha: f32,
        shape: Option<Vec<Uniform<'static>>>,
        extent: Option<Rectangle<i32, Physical>>,
        edge: Vec<Uniform<'static>>,
        /// High above the windows: reads the window picture (the slidebox).
        far: bool,
        /// Its tone, and how much of the session's blur (under 1: its own of all that is under it, the desktop too).
        tone: [f32; 4],
        blur: f32,
    },
    /// Edge bloom for a `Glass::Live` item, resolved after `LiveBlur::update`
    /// so transmission samples what is actually behind the glass.
    LiveBloom {
        key: u64,
        desktop: bool,
        far: bool,
        area: Rectangle<i32, Physical>,
        alpha: f32,
        program: GlesTexProgram,
        uniforms: Vec<Uniform<'static>>,
        hole: Option<Rectangle<i32, Physical>>,
        cast_reach: f32,
    },
}

pub struct Fx {
    pub shaders: Option<Shaders>,
    wallpaper_path: String,
    /// The wallpaper made for each output size there is (None: it failed
    /// to load), so outputs of different sizes don't remake it in turn
    /// every frame.
    wallpapers: HashMap<(i32, i32), Option<wallpaper::Wallpaper>>,
    /// Each output's size, by name (which wallpapers to keep).
    wall_sizes: HashMap<String, (i32, i32)>,
    /// Tier 1: The wallpaper blurred for desktop items (shelf card, icon hovers).
    pub wallpaper_picture: blur::DesktopPicture,
    /// Tier 2: The desktop (wallpaper + desktop canvas) blurred for windows, dock, overview.
    pub desktop: blur::DesktopPicture,
    /// Each extra output's own Tier 1 and 2 pictures (its wallpaper blurred
    /// for its windows' glass), swapped in for its frame (compose).
    extra_pictures: HashMap<String, (blur::DesktopPicture, blur::DesktopPicture)>,
    /// Tier 3: the windows layer blurred for the glass above it (the
    /// slidebox: high live glass crops it over the far desktop picture).
    pub windows: blur::WindowPicture,
    /// The windows layer's one damage tracker (camera space, the whole
    /// layer with partly visible windows): the window picture reads it.
    pub windows_damage: windows_damage::WindowsDamage,
    /// The windows layer's screen-fixed part (a dock or sidebar layer below
    /// the chrome height), blurred in screen space for the same glass: in
    /// the camera's picture, a slide would move it and redo the blur under
    /// every glass it meets each frame. Its own tracker, screen space.
    pub fixed: blur::WindowPicture,
    pub fixed_damage: windows_damage::WindowsDamage,
    /// The stand-ins of what is in flight (glass_view, MS_GLASS_ONLY: a
    /// window's picture on its way into or out of the bar, blurred once by
    /// the plugin and moved with it), laid together and never blurred here.
    /// The bars' glass has them on top of the other two; the glass of what is
    /// in flight over the bars doesn't: it would show the flight itself.
    /// Screen space, its own tracker.
    pub motion: blur::WindowPicture,
    pub motion_damage: windows_damage::WindowsDamage,
    /// Draws that tracker's activity, and the blur boxes, over the screen
    /// (Settings > Experiments, `msg damage-overlay`, `msg blur-boxes`).
    pub damage_overlay: windows_damage::DamageOverlay,
    /// What the blurs cached this primary frame (only while the blur
    /// boxes overlay is on).
    pub blur_boxes: windows_damage::BlurBoxes,
    /// Element IDs of desktop canvas textures this frame.
    pub desktop_elements: HashSet<smithay::backend::renderer::element::Id>,
    pub blur_cfg: BlurConfig,
    pub shadow_cfg: ShadowConfig,
    pub rim_cfg: RimConfig,
    pub lens_cfg: LensConfig,
    /// Paper grain on windows: (strength 0..1 of full opacity, speck px, texture 0..1). Strength 0: off.
    pub grain: [f32; 3],
    /// Remade this frame (its cost goes into the frame's effect time).
    desktop_remade: bool,
    /// A glass source switch (desktop picture <-> live blur) is still
    /// fading: the backends ask for the next frame while it is.
    pub fading: bool,
    slots: HashMap<u64, Slot>,
    used: HashSet<u64>,
    serial: u64,
    /// Time spent on blur passes this frame.
    pub effects_time: Duration,
    /// Time spent re-capturing what's under rims this frame (not in
    /// `effects_time`).
    pub rim_time: Duration,
    /// The wallpaper's element per output (one shared would move to each
    /// output's size in turn: redrawn whole every frame on both).
    wall_elements: HashMap<String, FxTexture>,
    desktop_element: FxTexture,
    /// The output being composed (`begin_frame`).
    cur_output: String,
    /// Which output last used each slot: a compose drops only its own
    /// output's unused slots, never another output's.
    slot_owner: HashMap<u64, u32>,
    output_ids: HashMap<String, u32>,
    /// App icons for the tile drag's card.
    pub icons: icons::IconCache,
    /// Each clipped surface element's clip in the last frame, per output.
    clips: HashMap<String, HashMap<smithay::backend::renderer::element::Id, ClipState>>,
    /// Each gained element's gain in the last frame and its serial (moved
    /// with each change), per output.
    gains: HashMap<String, HashMap<smithay::backend::renderer::element::Id, (f32, usize)>>,
    /// Shared pool of `bucket`-sized GL textures.
    tex_pool: blur::TexturePool,
    /// 1x1 dummy texture bound when baking reflection-only bloom.
    dummy_tex: Option<GlesTexture>,
    /// The shadows of windows lying over one another (stack.rs).
    patches: stack::Patches,
    /// Shared pre-blurred picture of all resting windows per floating workspace,
    /// cropped by elements animating or floating above the stack (stack.rs).
    top_stacks: HashMap<usize, stack::StackPicture>,
    top_stacks_used: HashSet<usize>,
    /// Reusable uniform buffer across frames to avoid per-element Vec allocations.
    uniform_scratch: Vec<Uniform<'static>>,
    /// Per-(output, primary) cached scene and precomputed GlassLooks, so
    /// client-only frame changes skip all scene spatial queries.
    scene_cache: HashMap<(String, bool), CachedScene>,
    /// Each output's last drawn frame (front first), handed back by the
    /// backend once drawn (`keep_frame`), and how many elements at its
    /// front are the cursor's: a frame where only the pointer moved swaps
    /// those and reuses the rest (`FrameInput::cursor_only`).
    last_frame: HashMap<String, (Vec<OutputElement>, usize)>,
    /// A finger held long enough (touch.rs): the ring round it, global logical.
    pub touch_ring: Option<Point<f64, Logical>>,
    /// A monitor that is being turned (turn.rs).
    turn: Option<turn::Turn>,
    /// Shared half-res composite of DesktopPicture + WindowPicture (+ fixed,
    /// + motion) for `slidebox && far` live blooms, by (desktop, in flight):
    /// (tex, combo_serial, out_size, drawn_rects).
    far_bloom_shared: HashMap<(bool, bool), (GlesTexture, u64, Size<i32, Physical>, Vec<Rectangle<i32, Physical>>)>,
    /// The full-screen window that covers each output, as last composed (cover.rs).
    covers: HashMap<String, cover::Cover>,
    /// Why one didn't, and in how many frames (Fx::note_miss).
    misses: Vec<(String, u32)>,
    /// Something covered is seen again (State::plugin_iteration asks for the frame that shows it anew).
    pub uncovered: bool,
    /// This composes frames for captures: hidden windows (Wm::capture_hidden)
    /// are a plain fill, so nothing blurred over them shows them either.
    redact: bool,
    /// The effect state of those frames (compose_redacted), made with the
    /// first one: its blurs must never be mixed with the screen's.
    redacted: Option<Box<Fx>>,
}

/// How a desk looks: the interface's settings for the drawing, traded with it (desks.rs). The wallpaper as made
/// already, so that it is there at once.
pub struct Look {
    pub gaps: i32,
    pub radius: f32,
    pub style: stillwater_common::motion::Style,
    pub effects: stillwater_common::ipc::Effects,
    pub tuning: stillwater_common::ipc::Tuning,
    blur: BlurConfig,
    shadow: ShadowConfig,
    rim: RimConfig,
    lens: LensConfig,
    grain: [f32; 3],
    wallpaper_path: String,
    wallpapers: HashMap<(i32, i32), Option<wallpaper::Wallpaper>>,
}

impl Look {
    pub fn new(cfg: &Config) -> Look {
        Look {
            gaps: cfg.gaps,
            radius: cfg.corner_radius as f32,
            style: cfg.motion_style,
            effects: cfg.effects,
            tuning: cfg.tuning(),
            blur: cfg.blur.clone(),
            shadow: cfg.shadow.clone(),
            rim: cfg.rim.clone(),
            lens: LensConfig::default(),
            grain: NO_GRAIN,
            wallpaper_path: cfg.wallpaper.clone(),
            wallpapers: HashMap::new(),
        }
    }
}

const NO_GRAIN: [f32; 3] = [0.0, 1.0, 0.4];

struct CachedScene {
    scene: Vec<Entry>,
    shadow_cfg: ShadowConfig,
    bloom_px: f32,
    out_size: (i32, i32),
    scale: f64,
    looks: Vec<Vec<GlassLook>>,
}

impl Fx {
    pub fn new(cfg: &Config) -> Fx {
        Fx {
            shaders: None,
            wallpaper_path: cfg.wallpaper.clone(),
            wallpapers: HashMap::new(),
            wall_sizes: HashMap::new(),
            wallpaper_picture: blur::DesktopPicture::default(),
            extra_pictures: HashMap::new(),
            desktop: blur::DesktopPicture::default(),
            windows: blur::WindowPicture::default(),
            windows_damage: windows_damage::WindowsDamage::default(),
            fixed: blur::WindowPicture::default(),
            fixed_damage: windows_damage::WindowsDamage::default(),
            motion: blur::WindowPicture::plain(),
            motion_damage: windows_damage::WindowsDamage::stand_ins(),
            damage_overlay: windows_damage::DamageOverlay::default(),
            blur_boxes: windows_damage::BlurBoxes::default(),
            desktop_elements: HashSet::new(),
            blur_cfg: cfg.blur.clone(),
            shadow_cfg: cfg.shadow.clone(),
            rim_cfg: cfg.rim.clone(),
            lens_cfg: LensConfig::default(),
            grain: NO_GRAIN,
            desktop_remade: false,
            fading: false,
            slots: HashMap::new(),
            used: HashSet::new(),
            serial: 1,
            effects_time: Duration::ZERO,
            rim_time: Duration::ZERO,
            wall_elements: HashMap::new(),
            desktop_element: FxTexture::default().in_bucket(gputime::Bucket::Desktop),
            cur_output: String::new(),
            slot_owner: HashMap::new(),
            output_ids: HashMap::new(),
            icons: icons::IconCache::default(),
            clips: HashMap::new(),
            gains: HashMap::new(),
            tex_pool: blur::TexturePool::default(),
            dummy_tex: None,
            patches: stack::Patches::default(),
            top_stacks: HashMap::new(),
            top_stacks_used: HashSet::new(),
            uniform_scratch: Vec::with_capacity(48),
            scene_cache: HashMap::new(),
            last_frame: HashMap::new(),
            touch_ring: None,
            turn: None,
            far_bloom_shared: HashMap::new(),
            covers: HashMap::new(),
            misses: Vec::new(),
            uncovered: false,
            redact: false,
            redacted: None,
        }
    }

    pub fn init(&mut self, renderer: &mut GlesRenderer) {
        match Shaders::compile(renderer) {
            Ok(s) => self.shaders = Some(s),
            Err(err) => tracing::error!("effect shaders failed to compile ({err:?}); drawing without effects"),
        }
    }

    pub fn output_changed(&mut self) {
        // The desktop picture notices on its own (its elements move).
    }

    pub fn effects_changed(&mut self) {
        // Live captures are re-done on demand; nothing cached depends on toggles.
    }

    fn slot(&mut self, key: u64) -> &mut Slot {
        self.used.insert(key);
        self.slots.entry(key).or_default()
    }

    /// The glass of `key` is to be this far and this live: what it shows of
    /// each this frame. A glass that wasn't there is at once what it is to be
    /// (or goes on from another's: `glass_from`), as is any with animations off.
    fn glass_mix(&mut self, key: u64, far: bool, live: bool, animate: bool) -> (f32, f32) {
        // A capture is one frame: nothing has faded in for it.
        let animate = animate && !self.redact;
        let (far, live) = (far as u8 as f32, live as u8 as f32);
        let slot = self.slot(key);
        let mix = slot.glass_mix.get_or_insert_with(|| GlassMix { far: Share::at(far), live: Share::at(live) });
        mix.far.aim(far, animate);
        mix.live.aim(live, animate);
        let mix = *mix;
        self.fading |= mix.far.moving() || mix.live.moving();
        (mix.far.shown(), mix.live.shown())
    }

    /// `to`'s glass goes on from what `from`'s shows now (glass_from in
    /// plugin.h: one thing drawn in another's place).
    pub fn glass_from(&mut self, to: u64, from: u64) {
        let Some(mix) = self.slots.get(&from).and_then(|s| s.glass_mix) else { return };
        self.slots.entry(to).or_default().glass_mix = Some(mix);
        // (Kept until the output that shows it has drawn it.)
        match self.slot_owner.get(&from).copied() {
            Some(o) => self.slot_owner.insert(to, o),
            None => self.slot_owner.remove(&to),
        };
    }

    /// The blur map a cached glass reads: the wallpaper picture for the
    /// desktop plane, else the desktop picture, at its far depth if `far`
    /// (each falling back on the other); its serial and whether it's opaque.
    fn picture(&self, desktop: bool, far: bool) -> Option<(GlesTexture, u64, bool)> {
        let (first, other) = if desktop { (&self.wallpaper_picture, &self.desktop) } else { (&self.desktop, &self.wallpaper_picture) };
        let level = |p: &blur::DesktopPicture| if far { p.far.clone().or_else(|| p.glass.clone()) } else { p.glass.clone() };
        // The serial names what the texture holds: far or near of the same
        // remake differ, so a switch damages the element.
        let tag = if far { 1 << 62 } else { 0 };
        level(first)
            .map(|t| (t, first.serial | tag, first.opaque))
            .or_else(|| level(other).map(|t| (t, other.serial | tag, other.opaque)))
    }

    /// From this height up (the top bar's level: the bar, dock, popouts,
    /// notices), a cached glass reads the far picture.
    fn far_z(&self) -> f32 {
        scene::z_of(&self.shadow_cfg, level::CHROME) - 1e-3
    }

    /// The bars' and popouts' height: what is lower is what their live glass
    /// is over, a window carried or on its way into a bar too (they fly
    /// above CHROME, and under the bar).
    fn ui_z(&self) -> f32 {
        scene::z_of(&self.shadow_cfg, level::POPOUT) - 2e-2
    }

    /// A new wallpaper path (the plugin's wallpaper_set): every size is made again. True if it changed.
    pub fn swap_look(&mut self, l: &mut Look) {
        use std::mem::swap;
        swap(&mut self.blur_cfg, &mut l.blur);
        swap(&mut self.shadow_cfg, &mut l.shadow);
        swap(&mut self.rim_cfg, &mut l.rim);
        swap(&mut self.lens_cfg, &mut l.lens);
        swap(&mut self.grain, &mut l.grain);
        swap(&mut self.wallpaper_path, &mut l.wallpaper_path);
        swap(&mut self.wallpapers, &mut l.wallpapers);
    }

    pub fn set_wallpaper(&mut self, path: &str) -> bool {
        if self.wallpaper_path == path {
            return false;
        }
        self.wallpaper_path = path.to_string();
        self.wallpapers.clear();
        true
    }

    /// The wallpaper, made for this output's size (once per size).
    fn ensure_wallpaper(&mut self, renderer: &mut GlesRenderer, size: Size<i32, Physical>) {
        let key = (size.w, size.h);
        if self.wall_sizes.get(&self.cur_output) != Some(&key) {
            self.wall_sizes.insert(self.cur_output.clone(), key);
            let sizes: HashSet<(i32, i32)> = self.wall_sizes.values().copied().collect();
            self.wallpapers.retain(|k, _| sizes.contains(k));
        }
        if !self.wallpapers.contains_key(&key) {
            let wall = wallpaper::Wallpaper::load(renderer, &self.wallpaper_path, size);
            self.wallpapers.insert(key, wall);
        }
    }

    fn wallpaper_for(&self, size: Size<i32, Physical>) -> Option<&wallpaper::Wallpaper> {
        self.wallpapers.get(&(size.w, size.h)).and_then(Option::as_ref)
    }

    fn tone_uniforms(&self) -> [f32; 4] {
        [self.blur_cfg.brightness, self.blur_cfg.contrast, self.blur_cfg.saturation, 1.0]
    }

    fn begin_frame(&mut self, output: &str) {
        if self.cur_output != output {
            self.cur_output = output.to_string();
        }
        self.used.clear();
        self.desktop_elements.clear();
        self.effects_time = Duration::ZERO;
        self.rim_time = Duration::ZERO;
        self.desktop_remade = false;
        self.fading = false;
    }

    fn end_frame(&mut self) {
        let next = self.output_ids.len() as u32;
        let me = *self.output_ids.entry(self.cur_output.clone()).or_insert(next);
        let used = std::mem::take(&mut self.used);
        for k in &used {
            self.slot_owner.insert(*k, me);
        }
        let owner = &self.slot_owner;
        let tex_pool = &mut self.tex_pool;
        self.slots.retain(|k, slot| {
            let keep = used.contains(k) || owner.get(k).is_some_and(|o| *o != me);
            if !keep {
                slot.shadow.recycle(tex_pool);
                if let Some(l) = &mut slot.live {
                    l.recycle(tex_pool);
                }
                if let Some(r) = &mut slot.room {
                    r.recycle(tex_pool);
                }
                if let Some(s) = &mut slot.stack {
                    s.recycle(tex_pool);
                }
                if let Some(c) = &mut slot.compose {
                    c.recycle(tex_pool);
                }
                if let Some(b) = slot.baked_bloom.take() {
                    tex_pool.release(b.tex);
                }
            }
            keep
        });
        let slots = &self.slots;
        self.slot_owner.retain(|k, _| slots.contains_key(k));
        self.used = used;
        let top_used = std::mem::take(&mut self.top_stacks_used);
        self.top_stacks.retain(|ws, s| {
            let keep = top_used.contains(ws);
            if !keep {
                s.recycle(tex_pool);
            }
            keep
        });
    }
}

/// What one output's frame is built from.
#[derive(Clone, Copy)]
pub struct FrameInput<'a> {
    pub output: &'a Output,
    pub output_geo: Rectangle<i32, Logical>,
    pub primary: bool,
    pub pointer: Point<f64, Logical>,
    pub cursor: &'a CursorImageStatus,
    pub dnd: Option<&'a DndIcon>,
    pub compose_fn: Option<(crate::plugin::ComposeFn, *mut std::ffi::c_void)>,
    /// Only the pointer (its spot or image) asked for this frame: if the
    /// scene is the last frame's, compose swaps the cursor and keeps the rest.
    pub cursor_only: bool,
}

/// A compose canvas met while the frame's items were gathered: drawn by
/// its plugin once everything below it is known (resolve_compose).
struct Compose {
    id: smithay::backend::renderer::element::Id,
    key: u64,
    gain: f32,
    req: compose::ComposeReq,
}

fn phys_rect(r: [f32; 4], scale: f64) -> Rectangle<i32, Physical> {
    let x0 = (r[0] as f64 * scale).round() as i32;
    let y0 = (r[1] as f64 * scale).round() as i32;
    let x1 = ((r[0] + r[2]) as f64 * scale).round() as i32;
    let y1 = ((r[1] + r[3]) as f64 * scale).round() as i32;
    Rectangle::new((x0, y0).into(), ((x1 - x0).max(1), (y1 - y0).max(1)).into())
}

/// Where a texture stretched over `rect` (logical) is drawn cut to `dest`
/// (inside it): the whole physical pixels `dest` touches (within the ones
/// `rect` rounds to), and the part of the texture on them (`ts` its size).
/// The texture keeps one scale and place on screen while `dest`'s edges move
/// between pixels, the program's shape cutting them (antialiased), instead
/// of its crop being squeezed into the pixels `dest` rounds to: that moved
/// the edge a whole pixel at a time and resampled the content at a new
/// scale every frame (a popout's sheet growing jittered at scale 1). Only
/// for programs that cut to an exact shape, or none. `inside`: `dest` is
/// within `rect` and the crop is kept inside the texture; else (a sheet's
/// join past its canvas, which its program fills) neither is.
fn texture_cover(rect: [f32; 4], dest: [f32; 4], ts: Size<i32, Buffer>, scale: f64, inside: bool) -> (Rectangle<i32, Physical>, Rectangle<f64, Buffer>) {
    let px = |v: f32| v as f64 * scale;
    let e = 1e-3;
    let (rx0, ry0, rx1, ry1) = (px(rect[0]), px(rect[1]), px(rect[0] + rect[2]), px(rect[1] + rect[3]));
    let (mut x0, mut y0) = ((px(dest[0]) + e).floor(), (px(dest[1]) + e).floor());
    let (mut x1, mut y1) = ((px(dest[0] + dest[2]) - e).ceil(), (px(dest[1] + dest[3]) - e).ceil());
    if inside {
        (x0, y0, x1, y1) = (x0.max(rx0.round()), y0.max(ry0.round()), x1.min(rx1.round()), y1.min(ry1.round()));
    }
    let (x1, y1) = (x1.max(x0 + 1.0), y1.max(y0 + 1.0));
    // Texture px per physical px; inside, the crop kept in the texture (a
    // rect itself between pixels is a hair stretched at its own edge, as before).
    let kx = ts.w as f64 / (rx1 - rx0).max(1.0);
    let ky = ts.h as f64 / (ry1 - ry0).max(1.0);
    let (mut sx0, mut sy0, mut sx1, mut sy1) = ((x0 - rx0) * kx, (y0 - ry0) * ky, (x1 - rx0) * kx, (y1 - ry0) * ky);
    if inside {
        sx0 = sx0.clamp(0.0, ts.w as f64);
        sy0 = sy0.clamp(0.0, ts.h as f64);
        sx1 = sx1.clamp(sx0, ts.w as f64);
        sy1 = sy1.clamp(sy0, ts.h as f64);
    }
    (
        Rectangle::new((x0 as i32, y0 as i32).into(), ((x1 - x0) as i32, (y1 - y0) as i32).into()),
        Rectangle::new((sx0, sy0).into(), (sx1 - sx0, sy1 - sy0).into()),
    )
}

/// Where a texture's part `part` (texels) stretched over `rect` (logical)
/// is drawn, cut to `dest` (inside it): see `place_texture`.
struct Placed {
    dst: Rectangle<i32, Physical>,
    src: Rectangle<f64, Buffer>,
    /// `dest` in `dst`'s px: what the backdrop program cuts it to.
    bx: [f32; 4],
    taps: [f32; 3],
    /// On whole pixels at one scale: the plain program draws it the same.
    plain: bool,
}

/// A texture drawn at its exact place, between pixels (for the backdrop
/// program, which cuts it to `bx`, antialiased), filtered over the output
/// pixel when it is shrunk (`rest`: texels per px it shows at rest).
/// Within a pixel of its own size it isn't rescaled, and with its corner on
/// the pixel grid too (a motion landed) it is drawn 1:1 on whole pixels.
fn place_texture(rect: [f32; 4], dest: [f32; 4], part: Rectangle<f64, Buffer>, ts: Size<i32, Buffer>, scale: f64, rest: [f64; 2]) -> Placed {
    let px = |r: [f32; 4]| r.map(|v| v as f64 * scale);
    let (r, d) = (px(rect), px(dest));
    let near = |a: f64, b: f64| (a - b).abs() < 1.0;
    let whole = near(r[2], part.size.w) && near(r[3], part.size.h);
    let on = |v: f64| (v - v.round()).abs() < 0.01;
    let grid = on(r[0]) && on(r[1]) && on(d[0]) && on(d[1]);
    let landed = grid && whole;
    // The size it is stretched to (output px).
    let (w, h) = if whole { (part.size.w, part.size.h) } else { (r[2].max(1e-3), r[3].max(1e-3)) };
    let (kx, ky) = (part.size.w / w, part.size.h / h);
    let dst = if landed || !fx_subpixel() { phys_rect(dest, scale) } else { cover_rect(dest, scale) };
    let (x0, y0) = if landed { (r[0].round(), r[1].round()) } else { (r[0], r[1]) };
    let src = Rectangle::<f64, Buffer>::new(
        (part.loc.x + (dst.loc.x as f64 - x0) * kx, part.loc.y + (dst.loc.y as f64 - y0) * ky).into(),
        (dst.size.w as f64 * kx, dst.size.h as f64 * ky).into(),
    );
    let full = [0.0, 0.0, dst.size.w as f32, dst.size.h as f32];
    let bx = if landed || !fx_subpixel() { full } else { [(d[0] - dst.loc.x as f64) as f32, (d[1] - dst.loc.y as f64) as f32, d[2] as f32, d[3] as f32] };
    let taps = minify_taps([kx, ky], rest, [ts.w as f64, ts.h as f64]);
    let plain = taps == [0.0; 3] && (landed || !fx_subpixel() || (grid && on(d[0] + d[2]) && on(d[1] + d[3])));
    Placed { dst, src, bx, taps, plain }
}

/// The backdrop program's uniforms for a picture drawn as it is (no tone,
/// no edge band).
fn picture_uniforms(p: &Placed, ts: Size<i32, Buffer>, radius: f32) -> Vec<Uniform<'static>> {
    vec![
        Uniform::new("geo_size", [p.dst.size.w as f32, p.dst.size.h as f32]),
        Uniform::new("radius", radius),
        Uniform::new("xform", crop_xform(p.src, ts)),
        Uniform::new("tone", [1.0f32, 1.0, 1.0, 0.0]),
        Uniform::new("noise", 0.0f32),
        Uniform::new("edge", [0.0f32, 0.0]),
        Uniform::new("bx", p.bx),
        Uniform::new("taps", p.taps),
    ]
}

/// The `taps` of `src` (texels) drawn into `dst`, unshrunk at rest.
fn taps_for(src: Rectangle<f64, Buffer>, dst: Rectangle<i32, Physical>, ts: Size<i32, Buffer>) -> [f32; 3] {
    let f = [src.size.w / dst.size.w.max(1) as f64, src.size.h / dst.size.h.max(1) as f64];
    minify_taps(f, [1.0; 2], [ts.w as f64, ts.h as f64])
}

/// The exact box `r` (screen logical) inside the pixel-shader element that
/// draws it: `bx` in the element's own px, and `px`, physical px per one.
/// Through the physical pixels the element lands on, which at a fractional
/// scale aren't exactly its logical ones.
fn box_uniforms(r: [f32; 4], area: Rectangle<i32, Logical>, scale: f64) -> [Uniform<'static>; 2] {
    let g: Rectangle<i32, Physical> = area.to_physical_precise_round(scale);
    let (kx, ky) = (area.size.w as f64 / g.size.w.max(1) as f64, area.size.h as f64 / g.size.h.max(1) as f64);
    let bx = [
        ((r[0] as f64 * scale - g.loc.x as f64) * kx) as f32,
        ((r[1] as f64 * scale - g.loc.y as f64) * ky) as f32,
        (r[2] as f64 * scale * kx) as f32,
        (r[3] as f64 * scale * ky) as f32,
    ];
    [Uniform::new("bx", bx), Uniform::new("px", scale as f32)]
}

/// The rounded_rect program's uniforms for the box `r` in `area`.
fn rect_uniforms(color: [f32; 4], radius: f32, r: [f32; 4], area: Rectangle<i32, Logical>, scale: f64) -> [Uniform<'static>; 4] {
    let [bx, px] = box_uniforms(r, area, scale);
    [Uniform::new("color", color), Uniform::new("radius", radius), bx, px]
}

/// The whole physical pixels a rect (logical) touches.
fn cover_rect(r: [f32; 4], scale: f64) -> Rectangle<i32, Physical> {
    let e = 1e-3;
    let x0 = (r[0] as f64 * scale + e).floor() as i32;
    let y0 = (r[1] as f64 * scale + e).floor() as i32;
    let x1 = (((r[0] + r[2]) as f64 * scale) - e).ceil() as i32;
    let y1 = (((r[1] + r[3]) as f64 * scale) - e).ceil() as i32;
    Rectangle::new((x0, y0).into(), ((x1 - x0).max(1), (y1 - y0).max(1)).into())
}

/// A rect (element-local logical) `d` in from each side, in whole px.
fn inset_logical(r: [f32; 4], d: f32) -> Option<Rectangle<i32, Logical>> {
    let (x0, y0) = ((r[0] + d).ceil() as i32, (r[1] + d).ceil() as i32);
    let (x1, y1) = ((r[0] + r[2] - d).floor() as i32, (r[1] + r[3] - d).floor() as i32);
    (x1 > x0 && y1 > y0).then(|| Rectangle::new((x0, y0).into(), (x1 - x0, y1 - y0).into()))
}

/// The box round two rects (x, y, w, h).
/// `b` grown to a covering declared outline's bound: its fillets flare
/// along the bar past the box and its join (a window's drop fusing with
/// the bar), and an element drawn only over those would clip them (the
/// shaders cut to the exact shape, less the bar).
fn edge_reach(b: [f32; 4], edge: Option<&scene::EdgeOutline>) -> [f32; 4] {
    match edge {
        Some(e) if e.cover && !e.pieces.is_empty() && e.bound[2] > 0.0 && e.bound[3] > 0.0 => union(b, e.bound),
        _ => b,
    }
}

fn union(a: [f32; 4], b: [f32; 4]) -> [f32; 4] {
    let x0 = a[0].min(b[0]);
    let y0 = a[1].min(b[1]);
    let x1 = (a[0] + a[2]).max(b[0] + b[2]);
    let y1 = (a[1] + a[3]).max(b[1] + b[3]);
    [x0, y0, x1 - x0, y1 - y0]
}

/// The overlap of two rects (x, y, w, h); empty: zero size.
fn intersect(a: [f32; 4], b: [f32; 4]) -> [f32; 4] {
    let x0 = a[0].max(b[0]);
    let y0 = a[1].max(b[1]);
    let x1 = (a[0] + a[2]).min(b[0] + b[2]);
    let y1 = (a[1] + a[3]).min(b[1] + b[3]);
    [x0, y0, (x1 - x0).max(0.0), (y1 - y0).max(0.0)]
}

fn logical_area(r: [f32; 4], margin: f32) -> Rectangle<i32, Logical> {
    let x0 = (r[0] - margin).floor() as i32;
    let y0 = (r[1] - margin).floor() as i32;
    let w = (r[2] + 2.0 * margin).ceil() as i32 + 1;
    let h = (r[3] + 2.0 * margin).ceil() as i32 + 1;
    Rectangle::new((x0, y0).into(), (w.max(1), h.max(1)).into())
}

/// The look of one glass thing this frame.
#[derive(Clone)]
struct GlassLook {
    key: u64,
    rect: [f32; 4],
    radius: f32,
    alpha: f32,
    /// Height above the desktop, for its shadow (0: it casts none).
    z: f32,
    /// Its height, shadow or not.
    at: f32,
    zoom: f32,
    glass: Glass,
    /// What its shadow falls on besides the desktop, highest first.
    receivers: Vec<Under>,
    /// What its shadow never darkens: things at its height or higher.
    peers: Vec<Under>,
    /// The items above whose shadows fall on its rim (they shade its
    /// reflection, never its transmitted light).
    casters: Vec<Under>,
    /// Scales its shadow.
    shadow_alpha: f32,
    /// Scales its glass and rim (not its shadow).
    fx_alpha: f32,
    rim: bool,
    opaque: bool,
    /// The glass ring's width: the glass's own outermost pixel (0: none,
    /// an opaque item or one that draws its own edge).
    ring_px: f32,
    /// Where its glass is, if not all of `rect` (screen): an app's blur
    /// region. Each box is drawn as a glass thing of its own (`box_looks`).
    boxes: Vec<[f32; 4]>,
    /// Its outline beyond `radius` (screen), if it has one: `rect` is its
    /// box, the outline may reach past it (a join's fillets).
    outline: Option<Outline>,
    /// Where sheets hang from its edge (screen) and how present each is:
    /// no rim there, so the two read as one surface.
    /// Sheets hanging from it: body (logical), fillet, alpha.
    cuts: Vec<([f32; 4], f32, f32)>,
    /// Where a changing box (a reveal) stays, mostly: its shadow's area
    /// covers this too, so the element keeps its place while the box
    /// springs (only what the box's edges pass is damaged).
    extent: Option<[f32; 4]>,
    /// The node's own bloom (strength, reach px) over the global look.
    bloom: Option<(f32, f32)>,
    /// The node's own glass over the session's.
    own: Option<scene::NodeGlass>,
    /// On the desktop plane (samples wallpaper blur rather than the full desktop blur).
    desktop: bool,
    /// At the bars' height (`Fx::ui_z`): its live glass crops the window picture.
    ui: bool,
    /// High above the windows (`Fx::far_z`): its cached glass and bloom
    /// read the far desktop picture.
    far: bool,
    /// Its fused edges (node_fused_edges, its own and the reverse of a
    /// neighbour's facing it): [side, from, to, fillet], screen logical.
    /// The glass's edge is its box joined with what carries on past each.
    spans: Vec<[f32; 4]>,
    /// Its declared outline (node_edge_outline), screen logical: the
    /// exact edge its glass, bloom and shadow take.
    edge: Option<std::sync::Arc<scene::EdgeOutline>>,
}

impl GlassLook {
    fn new(key: u64, rect: [f32; 4], radius: f32, alpha: f32, z: f32, zoom: f32, glass: Glass) -> Self {
        GlassLook {
            key,
            rect,
            radius,
            alpha,
            z,
            at: z,
            zoom,
            glass,
            receivers: Vec::new(),
            peers: Vec::new(),
            casters: Vec::new(),
            shadow_alpha: 1.0,
            fx_alpha: 1.0,
            rim: true,
            opaque: false,
            ring_px: GLASS_RING_PX,
            boxes: Vec::new(),
            outline: None,
            cuts: Vec::new(),
            extent: None,
            bloom: None,
            own: None,
            desktop: false,
            far: false,
            ui: false,
            spans: Vec::new(),
            edge: None,
        }
    }
}

impl GlassLook {
    /// What its glass and bloom are drawn for: itself, or one look per
    /// glass box (cut to its rect; a box corner on the rect's own corner
    /// takes its radius, the others are square).
    fn box_looks(&self) -> std::borrow::Cow<'_, [GlassLook]> {
        if self.boxes.is_empty() {
            return std::borrow::Cow::Borrowed(std::slice::from_ref(self));
        }
        let r = self.rect;
        let near = |a: f32, b: f32| (a - b).abs() < 0.75;
        let mut looks: Vec<GlassLook> = self
            .boxes
            .iter()
            .enumerate()
            .filter_map(|(k, b)| {
                let (x0, y0) = (b[0].max(r[0]), b[1].max(r[1]));
                let (x1, y1) = ((b[0] + b[2]).min(r[0] + r[2]), (b[1] + b[3]).min(r[1] + r[3]));
                if x1 - x0 < 1.0 || y1 - y0 < 1.0 {
                    return None;
                }
                let (l, t, rt, bt) = (near(x0, r[0]), near(y0, r[1]), near(x1, r[0] + r[2]), near(y1, r[1] + r[3]));
                let at = |on: bool| if on { self.radius } else { 0.0 };
                let mut g = self.clone();
                g.edge = None;
                g.key = self.key ^ ((0x10 + k as u64) << 40);
                g.rect = [x0, y0, x1 - x0, y1 - y0];
                g.outline = Some(Outline { corners: [at(l && t), at(rt && t), at(rt && bt), at(l && bt)], join: None, fillet: 0.0, cut: false });
                g.extent = None;
                g.boxes = Vec::new();
                Some(g)
            })
            .collect();
        // Suppress bloom/rim on edges shared between sibling boxes of the same node.
        let rects: Vec<[f32; 4]> = looks.iter().map(|l| l.rect).collect();
        for (i, g) in looks.iter_mut().enumerate() {
            for (j, &other) in rects.iter().enumerate() {
                if i == j {
                    continue;
                }
                let side = side_against(g.rect, other);
                if side > 0.0 {
                    let (a0, a1) = if side == 2.0 || side == 4.0 { (other[0], other[0] + other[2]) } else { (other[1], other[1] + other[3]) };
                    g.spans.push([side, a0, a1, 0.0]);
                }
            }
        }
        std::borrow::Cow::Owned(looks)
    }
}

/// Window::kOwnEdgePx and kOpaqueEdgePx / kOpaqueUnderPx.
/// Single-pass spatial query over `scene` for body `brect` of `scene[i]`:
/// gathers `receivers`, `peers`, `casters`, `cuts`, and `spans` in one scan.
#[allow(clippy::too_many_arguments)]
fn gather_relations(
    scene: &[Entry],
    i: usize,
    brect: [f32; 4],
    cfg: &ShadowConfig,
    bloom_px: f32,
    screen_w: f32,
    screen_h: f32,
    wm_screen: [f32; 4],
    want_shadow: bool,
    want_rim: bool,
    want_fused: bool,
    stacks: &stack::Stacks,
    g: &mut GlassLook,
) {
    let e = &scene[i];
    let stack = stacks.at(e.rect);
    let shadow_m = if want_shadow { shadow_margin(cfg, e.z, e.zoom) } else { 0.0 };
    let shadow_area = [brect[0] - shadow_m, brect[1] - shadow_m, brect[2] + 2.0 * shadow_m, brect[3] + 2.0 * shadow_m];
    let vis = if want_shadow { scene::intersect(shadow_area, wm_screen) } else { None };
    let reach = e.bloom.map_or(bloom_px, |b| b.1) * e.zoom.max(0.3) + 2.0;
    let caster_area = [brect[0] - reach, brect[1] - reach, brect[2] + 2.0 * reach, brect[3] + 2.0 * reach];

    let mut recv_found: Vec<(f32, Under)> = Vec::new();
    let on = |a: [f32; 4]| a[0] < brect[0] + brect[2] + 1.0 && a[0] + a[2] > brect[0] - 1.0 && a[1] < brect[1] + brect[3] + 1.0 && a[1] + a[3] > brect[1] - 1.0;

    let mut visit = |s: &Entry, below: bool| {
        if below {
            if let Some(vis) = vis {
                if s.receives() && s.z < e.z {
                    let (ring_in, ring_out) = s.ring();
                    for (r, radius) in s.bodies() {
                        if let Some(o) = scene::intersect(r, vis) {
                            recv_found.push((o[2] * o[3], Under { rect: r, radius, z: s.z, ring_in, ring_out }));
                        }
                    }
                }
            }
        } else if want_rim && g.casters.len() < MAX_RECEIVERS && s.shadow && s.z > e.z && s.alpha > 0.01 && !s.desktop {
            let drop = shadow::cast(cfg, s.z, e.z, 1.0, s.zoom);
            let ao = shadow::occlude(cfg, s.z, e.z, 1.0, s.zoom);
            let m = drop.blur_px.max(ao.blur_px) * 1.6 + drop.offset_y.abs();
            for (r, radius) in s.bodies() {
                if g.casters.len() >= MAX_RECEIVERS {
                    break;
                }
                if overlaps([r[0] - m, r[1] - m, r[2] + 2.0 * m, r[3] + 2.0 * m], caster_area) {
                    g.casters.push(Under { rect: r, radius, z: s.z, ring_in: 0.0, ring_out: 0.0 });
                }
            }
        }

        if want_shadow
            && g.peers.len() < MAX_PEERS
            && !s.desktop
            && s.alpha > 0.5
            && s.z >= e.z - scene::PEER_Z_EPS
            // (Over a window of the same stack its glass shows the shadow, blurred: stack.rs.)
            && !(stack.holds(e.z) && stack.holds(s.z))
            && (below || !(s.alpha >= 0.999 && s.fill.is_some_and(|f| f[3] >= 0.999)))
        {
            let body = match s.what {
                What::Window(_) | What::Closing(_) => true,
                What::Layer { .. } | What::ClosingLayer(_) | What::Node(_) => {
                    s.shape.is_some() || s.shadow || s.rim || s.material != Material::None
                }
                _ => false,
            };
            if body {
                for (r, radius) in s.bodies() {
                    if g.peers.len() < MAX_PEERS && overlaps(r, shadow_area) {
                        g.peers.push(Under { rect: r, radius, z: s.z, ring_in: 0.0, ring_out: 0.0 });
                    }
                }
            }
        }

        // Another window of a stack lies over or under it: nothing is joined to it, though edges
        // happen to be in line.
        let other = (s.z - e.z).abs() >= stack::SAME && stack.holds(e.z) && stack.holds(s.z);
        if want_rim && !other && s.alpha > 0.004 {
            if let Some(o) = s.outline.filter(|o| o.cut) {
                if let Some(join) = o.join {
                    let b = s.box_rect();
                    if on(join) && on(b) {
                        g.cuts.push((b, o.fillet.max(0.0), s.alpha.clamp(0.0, 1.0)));
                    }
                }
            }
        }

        if want_fused && !other && s.alpha >= 0.5 {
            let b = s.box_rect();
            let side = side_against(brect, b);
            if side != 0.0 {
                let facing = match side as i32 { 1 => 3.0, 2 => 4.0, 3 => 1.0, _ => 2.0 };
                let fillet = match s.fused.iter().find(|f| f[0] == facing) {
                    Some(f) => Some(f[3]),
                    None => s.outline.filter(|o| o.cut && o.join.is_some_and(|jb| overlaps(brect, jb))).map(|o| o.fillet),
                };
                if let Some(fillet) = fillet {
                    let (a0, a1) = if side == 2.0 || side == 4.0 { (b[0], b[0] + b[2]) } else { (b[1], b[1] + b[3]) };
                    g.spans.push([side, a0, a1, fillet.max(0.0)]);
                }
            }
        }
    };

    for j in (0..i).rev() {
        visit(&scene[j], true);
    }
    for j in (i + 1)..scene.len() {
        visit(&scene[j], false);
    }

    // A plain box over a stack tells more of them apart (stack_shadow).
    let most = if stack.on() && e.outline.is_none() && e.edge.is_none() && e.content_clip.is_none() { stack::MAX_STACK_RECEIVERS } else { MAX_RECEIVERS };
    if stack.on() {
        recv_found = stack::merge_parts(recv_found);
    }
    if recv_found.len() > most {
        let mut idx: Vec<usize> = (0..recv_found.len()).collect();
        idx.sort_by(|&a, &b| recv_found[b].0.total_cmp(&recv_found[a].0));
        idx.truncate(most);
        idx.sort_unstable();
        g.receivers = idx.into_iter().map(|k| recv_found[k].1).collect();
    } else {
        g.receivers = recv_found.into_iter().map(|(_, u)| u).collect();
    }

    if want_rim && g.cuts.len() > 1 {
        g.cuts.sort_by(|a, b| b.2.total_cmp(&a.2));
        g.cuts.truncate(2);
    }

    if want_fused {
        const BIG: f32 = 1.0e5;
        if !e.fused.is_empty() {
            g.spans.extend(e.fused.iter().cloned());
        } else {
            let flush = |d: f32| d.abs() < 0.5;
            for (side, on_edge) in [
                (1.0, flush(brect[0])),
                (2.0, flush(brect[1])),
                (3.0, flush(brect[0] + brect[2] - screen_w)),
                (4.0, flush(brect[1] + brect[3] - screen_h)),
            ] {
                if on_edge {
                    g.spans.push([side, -BIG, BIG, 0.0]);
                }
            }
            if let Some(o) = e.outline.filter(|o| o.cut) {
                if let Some(j) = o.join {
                    let b = e.box_rect();
                    let side = if j[1] + j[3] <= b[1] + 0.5 { 2.0 } else if j[1] >= b[1] + b[3] - 0.5 { 4.0 } else if j[0] + j[2] <= b[0] + 0.5 { 1.0 } else { 3.0 };
                    g.spans.push([side, -BIG, BIG, o.fillet.max(0.0)]);
                }
            }
        }
    }
}

/// Which side of `rect` box `b` lies against (within 2 px, overlapping
/// along it): 1 left, 2 top, 3 right, 4 bottom; 0 none. The side codes of
/// the glass programs' `cut_side`.
fn side_against(rect: [f32; 4], b: [f32; 4]) -> f32 {
    let (x0, y0, x1, y1) = (rect[0], rect[1], rect[0] + rect[2], rect[1] + rect[3]);
    let (bx0, by0, bx1, by1) = (b[0], b[1], b[0] + b[2], b[1] + b[3]);
    let along_x = bx0 < x1 && bx1 > x0;
    let along_y = by0 < y1 && by1 > y0;
    let sides = [(1.0, (bx1 - x0).abs(), along_y), (2.0, (by1 - y0).abs(), along_x), (3.0, (bx0 - x1).abs(), along_y), (4.0, (by0 - y1).abs(), along_x)];
    sides
        .iter()
        .filter(|s| s.2 && s.1 <= 2.0)
        .min_by(|a, b| a.1.total_cmp(&b.1))
        .map_or(0.0, |s| s.0)
}

fn overlaps(a: [f32; 4], b: [f32; 4]) -> bool {
    a[0] < b[0] + b[2] && b[0] < a[0] + a[2] && a[1] < b[1] + b[3] && b[1] < a[1] + a[3]
}

/// An outline's `sh_*` uniforms for the SHAPED programs (see
/// Outline::uniforms).
/// `lip`: a cut outline reaches a pixel into its join (the fill, which
/// covers the bar's edge band; see SHAPE_FNS).
/// `edge`: the item's declared outline (`ep_*`, always sent: a program
/// keeps the last item's values otherwise; none is `ep_info` 0).
fn outline_uniforms(o: &Outline, body: [f32; 4], origin: (f32, f32), k: f32, lip: bool, edge: Option<&scene::EdgeOutline>) -> Vec<Uniform<'static>> {
    let mut u: Vec<Uniform<'static>> = o
        .uniforms(body, origin, k)
        .into_iter()
        .map(|(name, v)| {
            if name == "sh_fillet" {
                Uniform::new(name, [v[0], if lip && v[1] > 0.5 { 2.0 } else { v[1] }])
            } else {
                Uniform::new(name, v)
            }
        })
        .collect();
    u.extend(edge_uniforms(edge, origin, k));
    u
}

/// A declared outline's `ep_*` uniforms in an element whose origin is
/// `origin` (screen logical), at `k` px per unit: the pieces two to a
/// matrix (a column-major mat4 is two pieces' eight floats each).
fn edge_uniforms(edge: Option<&scene::EdgeOutline>, origin: (f32, f32), k: f32) -> [Uniform<'static>; 4] {
    let x = |v: f32| (v - origin.0) * k;
    let y = |v: f32| (v - origin.1) * k;
    let at = |b: [f32; 4]| [x(b[0]), y(b[1]), b[2] * k, b[3] * k];
    let mut m = vec![[0.0f32; 16]; crate::plugin::abi::MS_OUTLINE_PIECES_MAX / 2];
    let (info, cut, bound) = match edge {
        Some(e) if !e.pieces.is_empty() => {
            for (i, q) in e.pieces.iter().take(crate::plugin::abi::MS_OUTLINE_PIECES_MAX).enumerate() {
                let o = (i % 2) * 8;
                m[i / 2][o..o + 8].copy_from_slice(&[x(q[0]), y(q[1]), x(q[2]), y(q[3]), x(q[4]), y(q[5]), q[6] * k, q[7]]);
            }
            let (cb, cr) = e.cut.map_or(([0.0; 4], 0.0), |(b, r)| (at(b), r * k));
            let n = e.pieces.len().min(crate::plugin::abi::MS_OUTLINE_PIECES_MAX) as f32;
            ([n, if e.cover { 1.0 } else { 0.0 }, e.gap * k, cr], cb, at(e.bound))
        }
        _ => ([0.0; 4], [0.0; 4], [0.0; 4]),
    };
    [
        Uniform { name: "ep".into(), value: UniformValue::Matrix4x4 { matrices: m, transpose: false } },
        Uniform::new("ep_info", info),
        Uniform::new("ep_cut", cut),
        Uniform::new("ep_bound", bound),
    ]
}

const GLASS_RING_PX: f32 = 1.0;

/// The transmitted bloom's luminance knee (`lum`: threshold, knee, slope,
/// on). `MYSHELL_CORE_BLOOM_LUM`: `0` off (every edge glows by its colour
/// alone), else `threshold,knee,slope`.
fn bloom_knee() -> [f32; 4] {
    static K: std::sync::OnceLock<[f32; 4]> = std::sync::OnceLock::new();
    *K.get_or_init(|| {
        let def = [0.4, 0.3, 0.4, 1.0];
        match stillwater_common::ipc::env_var("BLOOM_LUM").as_deref() {
            Some("0") => [0.0; 4],
            Some(v) => {
                let n: Vec<f32> = v.split(',').filter_map(|x| x.trim().parse().ok()).collect();
                if n.len() == 3 { [n[0].clamp(0.0, 1.0), n[1].clamp(0.0, 1.0), n[2].clamp(0.0, 0.95), 1.0] } else { def }
            }
            None => def,
        }
    })
}

/// The damage hints of an element with the `cast*` uniforms: a caster
/// moving damages only within `reach` px of its box.
macro_rules! cast_hints {
    ($reach:expr) => {
        DamageHints {
            boxes: &[("cast0", $reach), ("cast1", $reach), ("cast2", $reach), ("cast3", $reach)],
            radii: &[("cast_radius", ["cast0", "cast1", "cast2", "cast3"])],
            shape: None,
        }
    };
}

/// How long the glass takes from one blur to another, all the way (GlassMix).
const GLASS_FADE: Duration = Duration::from_millis(360);

struct Ctx<'a> {
    renderer: &'a mut GlesRenderer,
    fx: &'a mut Fx,
    wm: &'a Wm,
    /// An extra output's frame: no strip, no overview, its own pictures.
    extra: bool,
    scale: f64,
    out_size: Size<i32, Physical>,
    items: Vec<Item>,
    /// This frame's clips (see Fx::clips), and the last frame's.
    clips: HashMap<smithay::backend::renderer::element::Id, ClipState>,
    last_clips: HashMap<smithay::backend::renderer::element::Id, ClipState>,
    /// The gain of the entry being drawn (adaptive brightness), and this
    /// frame's and the last frame's per element (see Fx::gains).
    gain: f32,
    gains: HashMap<smithay::backend::renderer::element::Id, (f32, usize)>,
    last_gains: HashMap<smithay::backend::renderer::element::Id, (f32, usize)>,
    compose_fn: Option<(crate::plugin::ComposeFn, *mut std::ffi::c_void)>,
    composes: Vec<Compose>,
    /// Where the windows layer starts and ends in `items` (after the
    /// desktop picture's elements; before the first entry at the bars' height):
    /// what the window picture holds. Set on the primary output only.
    desktop_end: Option<usize>,
    ui_start: Option<usize>,
    /// The windows layer's items that are fixed to the screen (unmoved by
    /// a slide): kept out of the camera's picture, in `Fx::fixed`.
    fixed: HashSet<usize>,
    /// The windows' heights, and where in `items` the one being drawn starts (stack.rs).
    stacks: stack::Stacks,
    window_z: f32,
    stack_from: usize,
    stack_top_from: usize,
    /// The items in flight over the bars (after `ui_start`, at a height below theirs).
    motion: HashSet<usize>,
    /// The windows layer's items the bars' glass is not to see (they have a
    /// stand-in), and the stand-ins, which are drawn nowhere else.
    unseen: HashSet<usize>,
    stand_ins: Vec<OutputElement>,
    /// Whom each effect slot key is for (an app id, a layer's namespace),
    /// filled only while a blur trace records.
    names: HashMap<u64, String>,
    /// Whether this frame fills `fx.blur_boxes` (primary, overlay on).
    boxes: bool,
    u_buf: Vec<Uniform<'static>>,
    /// The declared outline of the entry being drawn (`entry`), for its
    /// content's programs.
    edge_now: Option<std::sync::Arc<scene::EdgeOutline>>,
    /// The entry being drawn is the full-screen window that covers the output.
    still: bool,
    cached_looks: Option<Vec<Vec<GlassLook>>>,
    new_looks: Vec<Vec<GlassLook>>,
}

/// A clipped surface element's clip as drawn (output physical px): its
/// uniforms (ClippedSurface::clip_key), the box everything it shows lies
/// in, and the inside it shows whole.
#[derive(Clone)]
struct ClipState {
    key: Vec<f32>,
    bounds: Rectangle<i32, Physical>,
    whole: Option<Rectangle<i32, Physical>>,
}

impl ClipState {
    /// What drawing `self` instead of `last` changes: both boxes less the
    /// inside both show whole; None: nothing.
    fn damage_from(&self, last: Option<&ClipState>) -> Option<Vec<Rectangle<i32, Physical>>> {
        let Some(last) = last else { return Some(vec![self.bounds]) };
        if last.key == self.key {
            return None;
        }
        let both = last.whole.zip(self.whole).and_then(|(a, b)| a.intersection(b));
        let mut out = vec![last.bounds, self.bounds];
        if let Some(w) = both {
            out = out.into_iter().flat_map(|r| r.subtract_rect(w)).collect();
        }
        Some(out)
    }
}

impl Ctx<'_> {
    fn push(&mut self, e: impl Into<OutputElement>) {
        let e = self.gained(e.into());
        self.items.push(Item::El(e));
    }

    /// `e` under the current entry's gain (none at 1: unwrapped, its
    /// commit drops back and that redraws it whole).
    fn gained(&mut self, e: OutputElement) -> OutputElement {
        if self.gain >= 0.9995 {
            return e;
        }
        let id = e.id().clone();
        let serial = match self.last_gains.get(&id) {
            Some(&(g, s)) if (g - self.gain).abs() < 1e-4 => s,
            Some(&(_, s)) => s.wrapping_add(1),
            None => 0,
        };
        self.gains.insert(id, (self.gain, serial));
        OutputElement::Gained(Gained::new(e, self.gain, serial))
    }

    fn shadow(&mut self, g: &GlassLook) {
        if !self.wm.effects.shadows || g.alpha <= 0.01 {
            return;
        }
        if self.stack_shadow(g) {
            return;
        }
        let Some(program) = self.fx.shaders.as_ref().map(|s| if g.outline.is_some() { s.shaped.shadow.clone() } else { s.shadow.clone() }) else { return };
        let cfg = &self.fx.shadow_cfg;
        let drop = shadow::cast(cfg, g.z, 0.0, 1.0, g.zoom);
        let ao = shadow::occlude(cfg, g.z, 0.0, 1.0, g.zoom);
        if !drop.visible() && !ao.visible() {
            return;
        }
        let margin = shadow_margin(cfg, g.z, g.zoom);
        let cast = edge_reach(g.outline.map_or(g.rect, |o| o.bounds(g.rect)), g.edge.as_deref());
        let area = logical_area(g.extent.map_or(cast, |x| union(cast, x)), margin);
        let (ax, ay) = (area.loc.x as f32, area.loc.y as f32);
        let caster = [g.rect[0] - ax, g.rect[1] - ay, g.rect[2], g.rect[3]];
        let rounding = self.wm.effects.rounding;
        let radius = if rounding { g.radius } else { 0.0 };
        // Each receiver: its box, radius, and the shadow at its height
        // difference (a tighter, lighter penumbra the closer it is).
        let mut boxes = [[0.0f32; 4]; MAX_RECEIVERS];
        let mut looks = [[0.0f32; 4]; MAX_RECEIVERS];
        let mut radii = [0.0f32; 4];
        let mut ao_alpha = [0.0f32; 4];
        let mut ring_in = [0.0f32; 4];
        let mut ring_out = [0.0f32; 4];
        let n = g.receivers.len().min(MAX_RECEIVERS);
        for (k, u) in g.receivers.iter().take(n).enumerate() {
            let d = shadow::cast(cfg, g.z, u.z, 1.0, g.zoom);
            let a = shadow::occlude(cfg, g.z, u.z, 1.0, g.zoom);
            let r = u.rect;
            boxes[k] = [r[0] - ax, r[1] - ay, r[2], r[3]];
            looks[k] = [d.blur_px / 2.0, d.offset_y, d.alpha, a.blur_px / 2.0];
            radii[k] = if rounding { u.radius } else { 0.0 };
            ao_alpha[k] = a.alpha;
            ring_in[k] = u.ring_in;
            ring_out[k] = u.ring_out;
        }
        // The peers: the shadow is cut out inside each.
        let mut cuts = [[0.0f32; 4]; MAX_PEERS];
        let mut cut_radii = [[0.0f32; 4]; MAX_PEERS / 4];
        let np = g.peers.len().min(MAX_PEERS);
        for (k, u) in g.peers.iter().take(np).enumerate() {
            let r = u.rect;
            cuts[k] = [r[0] - ax, r[1] - ay, r[2], r[3]];
            cut_radii[k / 4][k % 4] = if rounding { u.radius } else { 0.0 };
        }
        let to_light = cfg.to_light;
        self.u_buf.clear();
        self.u_buf.extend([
            Uniform::new("caster", caster),
            Uniform::new("radius", radius),
            Uniform::new("drop", [drop.blur_px / 2.0, drop.offset_y, drop.alpha]),
            Uniform::new("ao", [ao.blur_px / 2.0, 0.0, ao.alpha]),
            Uniform::new("nrecv", n as f32),
            Uniform::new("recv0", boxes[0]),
            Uniform::new("recv1", boxes[1]),
            Uniform::new("recv2", boxes[2]),
            Uniform::new("recv3", boxes[3]),
            Uniform::new("recv_look0", looks[0]),
            Uniform::new("recv_look1", looks[1]),
            Uniform::new("recv_look2", looks[2]),
            Uniform::new("recv_look3", looks[3]),
            Uniform::new("recv_radius", radii),
            Uniform::new("recv_ao", ao_alpha),
            Uniform::new("recv_ring_in", ring_in),
            Uniform::new("recv_ring_out", ring_out),
            Uniform::new("to_light", to_light),
            Uniform::new("npeer", np as f32),
            Uniform::new("peer_radius0", cut_radii[0]),
            Uniform::new("peer_radius1", cut_radii[1]),
        ]);
        for (k, c) in cuts.iter().enumerate() {
            self.u_buf.push(Uniform::new(PEER_NAMES[k], *c));
        }
        if let Some(o) = &g.outline {
            // Cut out under the join as well, across the whole shadow: a
            // sheet hanging from a bar is the bar continued, it never shades
            // the bar (and a join box ending in it would leave a step). The
            // join reaches far past the area: the shader takes the bar's own
            // shadow (the join's) away from the outline's, and that must not
            // fade at the area's ends.
            // Along the bar: across for a join above or below the box (the
            // top and bottom bars), up and down for one beside it (the
            // sidebar's bar). Stretched the wrong way, a side join covers
            // the whole sheet and takes its shadow away with the bar's.
            let r = g.rect;
            let join = o.join.map(|j| {
                if j[1] + j[3] <= r[1] + 0.5 || j[1] >= r[1] + r[3] - 0.5 {
                    [ax - 4096.0, j[1], area.size.w as f32 + 8192.0, j[3]]
                } else {
                    [j[0], ay - 4096.0, j[2], area.size.h as f32 + 8192.0]
                }
            });
            let o = if rounding { Outline { cut: false, join, ..*o } } else { Outline { corners: [0.0; 4], fillet: 0.0, cut: false, join, ..*o } };
            self.u_buf.extend(outline_uniforms(&o, g.rect, (ax, ay), 1.0, false, g.edge.as_deref()));
        }
        // Nothing is drawn under the caster (the shader cuts it out): skip
        // the inside of its rounded box, 0.3 r in from the corners' arcs.
        let k = (0.3 * radius).ceil() as i32 + 1;
        let hole = Rectangle::<i32, Logical>::new(
            (caster[0].ceil() as i32 + k, caster[1].ceil() as i32 + k).into(),
            ((caster[2].floor() as i32 - 2 * k).max(0), (caster[3].floor() as i32 - 2 * k).max(0)).into(),
        );
        // A receiver or peer box moving (a neighbour, the sheet beside a
        // bar) changes the shadow only inside it, a receiver's rim band
        // past it.
        let recv_reach = ring_out.iter().cloned().fold(0.0, f32::max) + 1.0;
        let boxes = [
            ("recv0", recv_reach),
            ("recv1", recv_reach),
            ("recv2", recv_reach),
            ("recv3", recv_reach),
            (PEER_NAMES[0], 1.0),
            (PEER_NAMES[1], 1.0),
            (PEER_NAMES[2], 1.0),
            (PEER_NAMES[3], 1.0),
            (PEER_NAMES[4], 1.0),
            (PEER_NAMES[5], 1.0),
            (PEER_NAMES[6], 1.0),
            (PEER_NAMES[7], 1.0),
        ];
        let radii = [
            ("recv_radius", ["recv0", "recv1", "recv2", "recv3"]),
            ("peer_radius0", [PEER_NAMES[0], PEER_NAMES[1], PEER_NAMES[2], PEER_NAMES[3]]),
            ("peer_radius1", [PEER_NAMES[4], PEER_NAMES[5], PEER_NAMES[6], PEER_NAMES[7]]),
        ];
        let mut trace = blur_trace::scope("shadow", || self.key_name(g.key));
        let cut = self.fx.shaders.as_ref().map(|s| s.shadow_cut.clone());
        let win_z = scene::z_of(cfg, level::WINDOW);
        let two_level = (g.z > win_z + 0.01 && g.receivers.iter().take(n).all(|u| (u.z - win_z).abs() < 0.01)).then(|| {
            let d = shadow::cast(cfg, g.z, win_z, 1.0, g.zoom);
            let a = shadow::occlude(cfg, g.z, win_z, 1.0, g.zoom);
            ([d.blur_px / 2.0, d.offset_y, d.alpha, a.blur_px / 2.0], a.alpha)
        });
        let fx = &mut *self.fx;
        fx.used.insert(g.key);
        let slot = fx.slots.entry(g.key).or_default();
        let before = (slot.shadow.area(), slot.shadow.current_commit());
        slot.shadow.set_hole(fx_holes().then_some(hole));
        slot.shadow.set_two_level(two_level);
        slot.shadow.update_hinted(&program, area, g.alpha * g.shadow_alpha, &self.u_buf, DamageHints { boxes: &boxes, radii: &radii, shape: None });
        {
            // baked: drawn again into its texture (work: texels); held: the
            // texture was current (moved or faded only); live: no cache.
            let mut bake = blur_trace::scope("shadow bake", String::new);
            match slot.shadow.bake(self.renderer, self.scale, shadow_cache::factor(), cut.as_ref(), &mut fx.tex_pool) {
                Some(0) => {
                    bake.outcome("held");
                    blur_trace::cache_hit("shadow_bake");
                }
                Some(n) => {
                    bake.outcome("baked");
                    bake.work(n);
                    blur_trace::cache_miss("shadow_bake");
                }
                None => bake.outcome("live"),
            }
        }
        let after = (slot.shadow.area(), slot.shadow.current_commit());
        // held: nothing to draw again; moved: its place changed (whole, old
        // and new); changed: same place, a part of it redrawn.
        trace.outcome(if after.1 == before.1 { "held" } else if after.0 != before.0 { "moved" } else { "changed" });
        trace.rect(phys_rect([ax, ay, area.size.w as f32, area.size.h as f32], self.scale));
        trace.work((slot.shadow.last_damage() as f64 * self.scale * self.scale) as i64);
        let e = slot.shadow.clone();
        self.push(e);
    }

    fn glass(&mut self, g: &GlassLook) {
        let alpha = g.alpha * g.fx_alpha;
        if g.glass == Glass::None {
            if let Some(s) = self.fx.slots.get_mut(&g.key) {
                s.glass_mix = None;
            }
        }
        if !self.wm.effects.blur || g.glass == Glass::None || g.opaque || alpha <= 0.01 {
            return;
        }
        if self.own_blur(g) < 1.0 {
            // One picture with the desktop in it, blurred its own way.
            self.fx.glass_mix(g.key, g.far, g.glass == Glass::Live, false);
            return self.glass_from(g, Glass::Live, alpha);
        }
        self.glass_room(g, alpha);
        if g.glass == Glass::Stack && self.stack_update(g) {
            // One picture with the desktop in it.
            self.fx.glass_mix(g.key, false, false, self.wm.effects.animations);
            return self.glass_from(g, Glass::Stack, alpha);
        }
        // The desktop picture at its depth, near for windows, far above them,
        // is always there; what else is under a live glass goes over it (the
        // slidebox). As the item changes height or material each fades.
        let (far, live) = self.fx.glass_mix(g.key, g.far, g.glass == Glass::Live, self.wm.effects.animations);
        // Two layers that together cover exactly `alpha`, the far one's share
        // of it `far`: drawn at `alpha` both, translucent glass got denser
        // halfway through a fade.
        if far < 1.0 {
            self.glass_from(g, Glass::Cached, alpha * (1.0 - far) / (1.0 - alpha * far).max(1e-3));
        }
        if far > 0.0 {
            self.glass_from(g, Glass::Far, alpha * far);
        }
        if live > 0.0 {
            self.glass_from(g, Glass::Live, alpha * live);
        }
    }

    /// How much of the session's blur `g` has: all of it (1) but for a node that asked for less (node_glass), isn't
    /// large, and isn't zoomed out with the desktop.
    fn own_blur(&self, g: &GlassLook) -> f32 {
        let Some(b) = g.own.map(|o| o.blur).filter(|b| *b < 0.99) else { return 1.0 };
        let (out, r) = (self.out_size, phys_rect(g.extent.unwrap_or(g.rect), self.scale).size);
        if self.desktop_zoomed() || r.w as i64 * r.h as i64 * 2 > out.w as i64 * out.h as i64 { 1.0 } else { b }
    }

    /// `g`'s lens: band and bend (logical px), curve, colour split.
    fn lens_of(&self, g: &GlassLook) -> [f32; 4] {
        let lc = &self.fx.lens_cfg;
        g.own.and_then(|o| o.lens).unwrap_or([lc.band, lc.bend, lc.curve, if lc.rgb_split { 1.0 } else { 0.0 }])
    }

    /// `g`'s `tone`.
    fn tone_of(&self, g: &GlassLook) -> [f32; 4] {
        let t = self.fx.tone_uniforms();
        g.own.map_or(t, |o| [t[0] * o.brightness, t[1], t[2] * o.saturation, t[3]])
    }

    /// Zoomed out under the plugin's overview: the blur of the room the
    /// shrunken desktop sits in (the plugin's backdrop nodes, the desktop
    /// range less the wallpaper and the desktop itself), under `g`'s cached
    /// glass. The cached picture is zoomed with the desktop and fades out
    /// past its edge (desktop_crop); this is what shows there, as on screen.
    /// The backdrop holds still, so its blur is taken once and held.
    fn glass_room(&mut self, g: &GlassLook, alpha: f32) {
        let Some(desk_end) = self.desktop_end.filter(|_| self.desktop_zoomed() && !g.desktop) else {
            // At rest: let the capture go (taken afresh next time).
            let fx = &mut *self.fx;
            if let Some(mut r) = fx.slots.get_mut(&g.key).and_then(|s| s.room.take()) {
                r.recycle(&mut fx.tex_pool);
            }
            return;
        };
        let (rect, _, shape) = self.glass_geometry(g);
        if !rect.overlaps(Rectangle::from_size(self.out_size)) {
            return;
        }
        let Some(shaders) = self.fx.shaders.clone() else { return };
        let radius = if self.wm.effects.rounding { (g.radius as f64 * self.scale) as f32 } else { 0.0 };
        let wall_id = self.fx.wall_elements.get(&self.fx.cur_output).map(|e| e.id().clone());
        let glass_ids = backdrop_ids(&self.fx.slots);
        let desktop_els = &self.fx.desktop_elements;
        let below: Vec<&OutputElement> = self.items[..desk_end.min(self.items.len())]
            .iter()
            .filter_map(|it| match it {
                Item::El(e) if Some(e.id()) != wall_id.as_ref() && !desktop_els.contains(e.id()) && !glass_ids.contains(e.id()) => Some(e),
                _ => None,
            })
            .collect();
        let serial = self.fx.serial + 1;
        let (passes, radius_px) = (self.fx.blur_cfg.passes, self.fx.blur_cfg.radius);
        let tone = self.tone_of(g);
        let noise = self.fx.blur_cfg.noise;
        let extent = g.extent.map(|e| phys_rect(e, self.scale));
        let trace = blur_trace::scope("glass room", || self.key_name(g.key));
        let fx = &mut *self.fx;
        let slot = fx.slots.entry(g.key).or_default();
        let room = slot.room.get_or_insert_with(blur::LiveBlur::default);
        let result = room.update(self.renderer, &shaders, rect, self.out_size, &below, self.scale, passes, radius_px, serial, extent, &mut fx.tex_pool);
        drop(trace);
        if result == Some(true) {
            fx.serial = serial;
        }
        if result.is_none() {
            return;
        }
        let Some((tex, tex_serial, src)) = slot.room.as_ref().and_then(|r| r.crop_for(rect)) else { return };
        let ts = tex.size();
        let program = if shape.is_some() { shaders.shaped.glass.clone() } else { shaders.glass.clone() };
        let (edge_u, _) = self.edge_uniforms(g, (rect.loc.x as f32, rect.loc.y as f32));
        let mut uniforms = vec![
            Uniform::new("geo_size", [rect.size.w as f32, rect.size.h as f32]),
            Uniform::new("radius", radius),
            Uniform::new("xform", crop_xform(src, ts)),
            Uniform::new("tone", tone),
            Uniform::new("noise", noise),
            Uniform::new("edge", [0.0f32, 0.0]),
        ];
        uniforms.extend(shape.unwrap_or_default());
        uniforms.extend(edge_u);
        self.fx.used.insert(g.key);
        let slot = self.fx.slot(g.key);
        slot.backdrop_room.update(&tex, tex_serial, src, rect, alpha, Some(&program), &uniforms, false);
        let e = slot.backdrop_room.clone();
        self.push(e);
    }

    /// Where `g`'s glass element is drawn (physical px), the outline its
    /// shape is cut to, and that outline's SHAPED uniforms. On the pixel grid
    /// as before: its rect rounded, the plain program's box its own size.
    /// Between pixels (moving with a card, a sheet, a window): the whole
    /// pixels round it, its box (a plain rounded one as an outline) cut
    /// exactly there by the SHAPED program, so the glass's edge, the lens
    /// bending along it and the ring move with the item instead of a whole
    /// pixel at a time.
    fn glass_geometry(&self, g: &GlassLook) -> (Rectangle<i32, Physical>, Option<Outline>, Option<Vec<Uniform<'static>>>) {
        let bounds = edge_reach(g.outline.map_or(g.rect, |o| o.bounds(g.rect)), g.edge.as_deref());
        let s = self.scale as f32;
        let on = |v: f32| ((v * s) - (v * s).round()).abs() < 0.01;
        let between = fx_subpixel() && !(on(bounds[0]) && on(bounds[1]) && on(bounds[0] + bounds[2]) && on(bounds[1] + bounds[3]));
        let rect = if between { cover_rect(bounds, self.scale) } else { phys_rect(bounds, self.scale) };
        let outline = g.outline.or_else(|| between.then_some(Outline { corners: [g.radius; 4], join: None, fillet: 0.0, cut: false }));
        let shape = outline.map(|o| {
            let o = if self.wm.effects.rounding { o } else { Outline { corners: [0.0; 4], fillet: 0.0, ..o } };
            outline_uniforms(&o, g.rect, (rect.loc.x as f32 / s, rect.loc.y as f32 / s), s, false, g.edge.as_deref())
        });
        (rect, outline, shape)
    }

    /// One source's glass for `g` at `alpha`.
    fn glass_from(&mut self, g: &GlassLook, source: Glass, alpha: f32) {
        let (rect, outline, shape) = self.glass_geometry(g);
        let extent = g.extent.map(|e| phys_rect(e, self.scale));
        let radius = if self.wm.effects.rounding { (g.radius as f64 * self.scale) as f32 } else { 0.0 };
        match source {
            Glass::Live => {
                // Off the screen (a card parked below the edge): nothing to blur.
                if !rect.overlaps(Rectangle::from_size(self.out_size)) {
                    return;
                }
                let (edge, _) = self.edge_uniforms(g, (rect.loc.x as f32, rect.loc.y as f32));
                let blur = self.own_blur(g);
                self.items.push(Item::Live { key: g.key, rect, radius, alpha, shape, extent, edge, far: g.ui && blur >= 1.0, tone: self.tone_of(g), blur });
            }
            Glass::Cached | Glass::Far | Glass::Stack => {
                let tone = self.tone_of(g);
                let noise = self.fx.blur_cfg.noise;
                let far = source == Glass::Far;
                let below = if source == Glass::Stack { self.stack_crop(g.key, rect, false) } else { None };
                let Some((tex, serial, pic_opaque)) = below.as_ref().map(|b| (b.tex.clone(), b.serial, b.opaque)).or_else(|| self.fx.picture(g.desktop, far)) else { return };
                let Some(program) = self.fx.shaders.as_ref().map(|s| if shape.is_some() { s.shaped.glass.clone() } else { s.glass.clone() }) else { return };
                let ts = tex.size();
                let fx_ = ts.w as f64 / self.out_size.w.max(1) as f64;
                let fy_ = ts.h as f64 / self.out_size.h.max(1) as f64;
                // Zoomed out under the plugin's overview the picture (made at
                // rest) is where the shrunken desktop is: the crop is read
                // back through the camera, and fades at the picture's edge.
                let (src, edge) = match &below {
                    Some(b) => (b.src, [0.0, 0.0]),
                    None => {
                        let (pic, edge) = self.desktop_crop(rect);
                        (Rectangle::<f64, Buffer>::new((pic[0] * fx_, pic[1] * fy_).into(), (pic[2] * fx_, pic[3] * fy_).into()), edge)
                    }
                };
                let lens = self.lens_of(g);
                let lens = (lens[0].max(lens[1]) * self.scale as f32).ceil() as i32 + 2;
                let (edge_u, cast_reach) = self.edge_uniforms(g, (rect.loc.x as f32, rect.loc.y as f32));
                self.u_buf.clear();
                self.u_buf.extend([
                    Uniform::new("geo_size", [rect.size.w as f32, rect.size.h as f32]),
                    Uniform::new("radius", radius),
                    Uniform::new("xform", crop_xform(src, ts)),
                    Uniform::new("tone", tone),
                    Uniform::new("noise", noise),
                    Uniform::new("edge", edge),
                ]);
                self.u_buf.extend(shape.unwrap_or_default());
                self.u_buf.extend(edge_u);
                // It shows the picture, never what's really under it: inside
                // its rounded body (whole pixels, a pixel in) it hides that,
                // and the damage tracker culls it. Only with an opaque
                // picture read inside its bounds (not zoomed out, where it
                // fades at the picture's edge), at full alpha.
                let opaque_part = if pic_opaque && edge[0] == 0.0 && alpha >= 1.0 && fx_occlusion() {
                    match outline {
                        None => rounded_inner(rect.size, radius),
                        // Shaped: its body less its largest corner (the
                        // join and its fillets are left out); a cut body
                        // isn't part of the shape.
                        Some(o) if !o.cut => {
                            let body = phys_rect(g.rect, self.scale);
                            let r = if self.wm.effects.rounding { (o.max_corner() as f64 * self.scale) as f32 } else { 0.0 };
                            let off = body.loc - rect.loc;
                            rounded_inner(body.size, r).into_iter().map(|b| Rectangle::new(b.loc + off, b.size)).collect()
                        }
                        Some(_) => Vec::new(),
                    }
                } else {
                    Vec::new()
                };
                let slot = self.fx.slot(g.key);
                let el = if far { &mut slot.backdrop_far } else { &mut slot.backdrop };
                el.set_opaque_part(opaque_part);
                // Something below moved on: only what its blur reaches is drawn again.
                let changed = below.as_ref().and_then(|b| b.changed);
                if !changed.is_some_and(|c| el.patch_contents(&tex, serial, src, rect, alpha, &program, &self.u_buf, c, lens)) {
                    el.update_hinted(&tex, serial, src, rect, alpha, Some(&program), &self.u_buf, false, cast_hints!(cast_reach));
                }
                let e = el.clone();
                self.push(e);
            }
            Glass::None => {}
        }
    }

    /// The casters above `g` as the `cast*` uniforms of an element at
    /// `origin` (physical px), with the light they block, and how far from
    /// a caster's box its shadow reaches (the damage hint).
    fn caster_uniforms(&self, g: &GlassLook, origin: (f32, f32)) -> (Vec<Uniform<'static>>, f32) {
        let s = self.scale as f32;
        let cfg = &self.fx.shadow_cfg;
        let mut cboxes = [[0.0f32; 4]; MAX_RECEIVERS];
        let mut clooks = [[0.0f32; 4]; MAX_RECEIVERS];
        let mut cradii = [0.0f32; 4];
        let mut cao = [0.0f32; 4];
        let nc = g.casters.len().min(MAX_RECEIVERS);
        for (k, c) in g.casters.iter().take(nc).enumerate() {
            let d = shadow::cast(cfg, c.z, g.z, 1.0, g.zoom);
            let a = shadow::occlude(cfg, c.z, g.z, 1.0, g.zoom);
            let r = c.rect;
            cboxes[k] = [r[0] * s - origin.0, r[1] * s - origin.1, r[2] * s, r[3] * s];
            clooks[k] = [d.blur_px / 2.0 * s, d.offset_y * s, d.alpha, a.blur_px / 2.0 * s];
            cradii[k] = if self.wm.effects.rounding { c.radius * s } else { 0.0 };
            cao[k] = a.alpha;
        }
        let nc = if self.wm.effects.shadows { nc } else { 0 };
        // A caster above moving shades the edge only within its shadow's
        // reach of its box.
        let reach = clooks.iter().map(|l| (3.0 * l[0] + l[1].abs()).max(3.0 * l[3])).fold(0.0, f32::max) + 2.0;
        // Its fused edges: a span along the whole side (within a pixel) is
        // a wide neighbour (fwide: that side's fillet), else a stretch.
        let mut fwide = [-1.0f32; 4];
        let mut fspan = [[0.0f32; 4]; 2];
        let mut nfspan = 0usize;
        let b = g.rect;
        for f in g.spans.iter() {
            let side = f[0] as usize;
            let along_x = side == 2 || side == 4;
            let (lo, hi) = if along_x { (b[0], b[0] + b[2]) } else { (b[1], b[1] + b[3]) };
            if f[1] <= lo + 1.0 && f[2] >= hi - 1.0 {
                fwide[side - 1] = fwide[side - 1].max(f[3] * s);
            } else if nfspan < 2 {
                let o = if along_x { origin.0 } else { origin.1 };
                fspan[nfspan] = [f[0], f[1] * s - o, f[2] * s - o, f[3] * s];
                nfspan += 1;
            }
        }
        let uniforms = vec![
            Uniform::new("fwide", fwide),
            Uniform::new("nfspan", nfspan as f32),
            Uniform::new("fspan0", fspan[0]),
            Uniform::new("fspan1", fspan[1]),
            Uniform::new("to_light", cfg.to_light),
            Uniform::new("ncast", nc as f32),
            Uniform::new("cast0", cboxes[0]),
            Uniform::new("cast1", cboxes[1]),
            Uniform::new("cast2", cboxes[2]),
            Uniform::new("cast3", cboxes[3]),
            Uniform::new("cast_look0", clooks[0]),
            Uniform::new("cast_look1", clooks[1]),
            Uniform::new("cast_look2", clooks[2]),
            Uniform::new("cast_look3", clooks[3]),
            Uniform::new("cast_radius", cradii),
            Uniform::new("cast_ao", cao),
        ];
        (uniforms, reach)
    }

    /// The rim's light and tint (`light`, `rim_tint`).
    fn rim_light_uniforms(&self, g: &GlassLook) -> [Uniform<'static>; 2] {
        // One rim for every glass, focused or not (a window's ring in the
        // accent read as a solid border the popouts and bar don't have).
        let rc = &self.fx.rim_cfg;
        let tint = [1.0, 1.0, 1.0, rc.lift];
        [Uniform::new("light", [(rc.specular * g.own.map_or(1.0, |o| o.light)).min(1.0), rc.shininess, rc.back_light, 0.0]), Uniform::new("rim_tint", tint)]
    }

    /// The glass's edge for the glass program of an element at `origin`
    /// (physical px): the lens and the ring (none for a glass that draws
    /// its own edge), the light and the casters; and the casters' reach.
    fn edge_uniforms(&self, g: &GlassLook, origin: (f32, f32)) -> (Vec<Uniform<'static>>, f32) {
        let k = g.zoom.max(0.3) * self.scale as f32;
        let [band, bend, curve, split] = self.lens_of(g);
        let on = g.rim && g.ring_px > 0.0;
        let lens = if on { [band * k, bend * k, curve, g.ring_px * k] } else { [0.0; 4] };
        let (mut uniforms, reach) = self.caster_uniforms(g, origin);
        uniforms.push(Uniform::new("lens", lens));
        uniforms.push(Uniform::new("lens_split", if on { split } else { 0.0f32 }));
        uniforms.extend(self.rim_light_uniforms(g));
        (uniforms, reach)
    }

fn bloom_subpixel_shift(baked: &[Uniform<'_>], now: &[Uniform<'_>], max_shift: f32) -> Option<(f32, f32)> {
    if baked.len() != now.len() {
        return None;
    }
    let mut shift: Option<(f32, f32)> = None;
    for (x, y) in baked.iter().zip(now) {
        if x.name != y.name {
            return None;
        }
        if elements::uniforms_eq(std::slice::from_ref(x), std::slice::from_ref(y)) {
            continue;
        }
        if x.name != "bx" {
            return None;
        }
        let (UniformValue::_4f(ax, ay, aw, ah), UniformValue::_4f(bx, by, bw, bh)) = (&x.value, &y.value) else {
            return None;
        };
        let (dx, dy) = (bx - ax, by - ay);
        if dx.abs() > max_shift || dy.abs() > max_shift || (aw - bw).abs() >= 1e-3 || (ah - bh).abs() >= 1e-3 {
            return None;
        }
        // Only whole pixels: the bloom's line is a pixel wide, and the bake
        // read a fraction off smeared it over two at half strength, then
        // sharp again at the next whole pixel (a shimmer along a moving
        // edge). Between pixels it is baked again where it is.
        let whole = |d: f32| (d - d.round()).abs() < 1e-3;
        if !whole(dx) || !whole(dy) {
            return None;
        }
        shift = Some((dx, dy));
    }
    Some(shift.unwrap_or((0.0, 0.0)))
}

    /// The edge bloom, over the item's content: the reflection of the
    /// light off its edge and the blur map's colour along it.
    fn bloom(&mut self, g: &GlassLook) {
        let mut trace = blur_trace::scope("bloom", || self.key_name(g.key));
        let alpha = g.alpha * g.fx_alpha;
        if !g.rim {
            return trace.outcome("no rim");
        }
        if alpha <= 0.01 {
            return trace.outcome("faded");
        }
        let t = self.wm.tuning;
        let (bloom_strength, bloom_px) = g.bloom.unwrap_or((t.bloom_strength, t.bloom_px));
        if !self.wm.effects.bloom || bloom_strength <= 0.0 {
            return trace.outcome("off");
        }
        let Some(program) = self.fx.shaders.as_ref().map(|s| if g.outline.is_some() { s.shaped.bloom.clone() } else { s.bloom.clone() }) else { return };
        // What the edge transmits: the live blur map under a live glass (resolved
        // after LiveBlur::update in `resolve_live`), else the desktop picture.
        // Opaque, or with the blur off: the reflection alone.
        let transmits = self.wm.effects.blur && g.glass != Glass::None && !g.opaque;
        let use_live = transmits && g.glass == Glass::Live;
        // (Its picture is up to date: the glass was drawn before.)
        let below = if transmits && g.glass == Glass::Stack && self.fx.slots.get(&g.key).is_some_and(|s| s.stack.is_some() || s.stack_ws.is_some()) {
            let area = logical_area(edge_reach(g.outline.map_or(g.rect, |o| o.bounds(g.rect)), g.edge.as_deref()), bloom_px * g.zoom.max(0.3) + 1.0)
                .to_physical_precise_round(self.scale);
            self.stack_crop(g.key, area, true)
        } else {
            None
        };
        let pic_info = if !transmits || use_live || below.is_some() {
            None
        } else {
            let Some((tex, serial, _)) = self.fx.picture(g.desktop, g.far) else { return trace.outcome("no picture") };
            Some((tex, serial))
        };
        let zoom = g.zoom.max(0.3);
        let reach = bloom_px * zoom;
        let area_l = logical_area(edge_reach(g.outline.map_or(g.rect, |o| o.bounds(g.rect)), g.edge.as_deref()), reach + 1.0);
        let area = area_l.to_physical_precise_round(self.scale);
        let s = self.scale as f32;
        let bx = [g.rect[0] * s - area.loc.x as f32, g.rect[1] * s - area.loc.y as f32, g.rect[2] * s, g.rect[3] * s];
        let radius = if self.wm.effects.rounding { g.radius * s } else { 0.0 };
        let (pic_tex, pic_serial, src, xform) = if let Some((tex, serial)) = pic_info {
            let ts = tex.size();
            let (fx_, fy_) = (ts.w as f64 / self.out_size.w.max(1) as f64, ts.h as f64 / self.out_size.h.max(1) as f64);
            let (pic, _) = self.desktop_crop(area);
            let src = Rectangle::<f64, Buffer>::new((pic[0] * fx_, pic[1] * fy_).into(), (pic[2] * fx_, pic[3] * fy_).into());
            let xf = crop_xform(src, ts);
            (Some(tex), serial, src, xf)
        } else if let Some(b) = below {
            let xf = crop_xform(b.src, b.tex.size());
            (Some(b.tex), b.serial, b.src, xf)
        } else {
            (None, 0, Rectangle::default(), [1.0, 1.0, 0.0, 0.0])
        };
        // edge_bloom.cpp / the patch: lambda from the tail, the floor that
        // brings the fall to exactly nothing at the reach.
        let reach_px = (reach * s).max(1.0);
        let lambda = reach_px * (0.12 + 0.5 * t.bloom_tail.clamp(0.0, 1.0));
        let floor = (-reach_px / lambda).exp();
        let (casters, cast_reach) = self.caster_uniforms(g, (area.loc.x as f32, area.loc.y as f32));
        let mut uniforms = vec![
            Uniform::new("xform", xform),
            Uniform::new("area", [area.size.w as f32, area.size.h as f32]),
            Uniform::new("bx", bx),
            Uniform::new("radius", radius),
            Uniform::new("bloom", [bloom_strength, reach_px, lambda, floor]),
            Uniform::new("glow", [t.bloom_back, if transmits { 1.0 } else { 0.0 }, t.bloom_reflect, if t.bloom_all_sides { 1.0 } else { 0.0 }]),
            // The ring it spreads: the glass's tone and lens (edge_uniforms).
            Uniform::new("tone", self.tone_of(g)),
            Uniform::new("lens", {
                let ([band, bend, curve, _], k) = (self.lens_of(g), zoom * s);
                if g.ring_px > 0.0 { [band * k, bend * k, curve, g.ring_px * k] } else { [0.0; 4] }
            }),
            Uniform::new("lum", bloom_knee()),
        ];
        uniforms.extend(casters);
        uniforms.extend(self.rim_light_uniforms(g));
        if let Some(o) = &g.outline {
            let o = if self.wm.effects.rounding { *o } else { Outline { corners: [0.0; 4], fillet: 0.0, ..*o } };
            uniforms.extend(outline_uniforms(&o, g.rect, (area.loc.x as f32 / s, area.loc.y as f32 / s), s, false, g.edge.as_deref()));
        }
        // The glow ends `reach` px inside the edge; past that (and 0.3 r
        // clear of the corners' arcs) nothing is drawn.
        let k = 0.3 * radius + reach_px + 2.0;
        let (x0, y0) = ((bx[0] + k).ceil() as i32, (bx[1] + k).ceil() as i32);
        let (x1, y1) = ((bx[0] + bx[2] - k).floor() as i32, (bx[1] + bx[3] - k).floor() as i32);
        let hole = (x1 > x0 && y1 > y0).then(|| Rectangle::<i32, Physical>::new((x0, y0).into(), (x1 - x0, y1 - y0).into())).filter(|_| fx_holes());
        if use_live {
            trace.outcome("live");
            trace.rect(area);
            self.items.push(Item::LiveBloom {
                key: g.key,
                desktop: g.desktop,
                far: g.ui && self.own_blur(g) >= 1.0,
                area,
                alpha,
                program,
                uniforms,
                hole,
                cast_reach,
            });
            return;
        }
        if !transmits {
            let has_casters = self.wm.effects.shadows && !g.casters.is_empty();
            let shaped = g.outline.is_some();
            let max_shift = self.scale as f32 + 0.5;
            let fx = &mut *self.fx;
            fx.used.insert(g.key);
            if fx.dummy_tex.is_none() {
                fx.dummy_tex = self.renderer.create_buffer(Fourcc::Abgr8888, Size::from((1, 1))).ok();
            }
            let slot = fx.slots.entry(g.key).or_default();
            if has_casters {
                if let Some(b) = slot.baked_bloom.take() {
                    fx.tex_pool.release(b.tex);
                }
                if let Some(dummy) = fx.dummy_tex.as_ref() {
                    let before = slot.rim.current_commit();
                    let src_area = Rectangle::<f64, Buffer>::from_size((1.0, 1.0).into());
                    slot.rim.set_hole(hole);
                    slot.rim.update_hinted(dummy, 1, src_area, area, alpha, Some(&program), &uniforms, false, cast_hints!(cast_reach));
                    trace.outcome(if slot.rim.current_commit() == before { "held" } else { "drawn" });
                    trace.rect(area);
                    let e = slot.rim.clone();
                    self.push(e);
                    return;
                }
                return trace.outcome("no texture");
            }
            let shift = slot.baked_bloom.as_ref().and_then(|b| {
                if b.size != area.size || b.shaped != shaped {
                    return None;
                }
                Self::bloom_subpixel_shift(&b.uniforms, &uniforms, max_shift)
            });
            let baked_result = if let (Some(b), Some(d)) = (slot.baked_bloom.as_ref(), shift) {
                trace.outcome("held");
                blur_trace::cache_hit("bloom_bake");
                Some((b.tex.clone(), b.serial, d))
            } else {
                if let Some(dummy) = fx.dummy_tex.as_ref() {
                    let need = Size::<i32, Buffer>::from((area.size.w.max(1), area.size.h.max(1)));
                    let pooled = blur::bucket(need);
                    let tex_opt = match slot.baked_bloom.take() {
                        _ if !blur::time_for(pooled) => None,
                        Some(b) if b.tex.size() == pooled => Some(b.tex),
                        Some(b) => {
                            fx.tex_pool.release(b.tex);
                            fx.tex_pool.acquire(self.renderer, pooled)
                        }
                        None => fx.tex_pool.acquire(self.renderer, pooled),
                    };
                    if let Some(mut tex) = tex_opt {
                        let tsize = Size::<i32, Physical>::from((pooled.w, pooled.h));
                        let dst = Rectangle::<i32, Physical>::from_size(area.size);
                        let src_area = Rectangle::<f64, Buffer>::from_size((area.size.w as f64, area.size.h as f64).into());
                        let draw: Vec<Rectangle<i32, Physical>> = match hole {
                            Some(h) => dst.subtract_rect(h),
                            None => vec![dst],
                        };
                        let mut bake_u = uniforms.clone();
                        bake_u[0] = Uniform::new("xform", crop_xform(src_area, tex.size()));
                        let ok = (|| -> Option<()> {
                            let mut fb = self.renderer.bind(&mut tex).ok()?;
                            let mut frame = self.renderer.render(&mut fb, tsize, Transform::Normal).ok()?;
                            frame.clear(Color32F::TRANSPARENT, &[Rectangle::from_size(tsize)]).ok()?;
                            if !draw.is_empty() {
                                frame
                                    .render_texture_from_to(dummy, Rectangle::from_size((1.0, 1.0).into()), dst, &draw, &[], Transform::Normal, 1.0, Some(&program), &bake_u)
                                    .ok()?;
                            }
                            let _ = frame.finish().ok()?;
                            Some(())
                        })()
                        .is_some();
                        if ok {
                            fx.serial += 1;
                            let serial = fx.serial;
                            slot.baked_bloom = Some(BakedBloom {
                                tex: tex.clone(),
                                serial,
                                size: area.size,
                                shaped,
                                uniforms,
                            });
                            trace.outcome("baked");
                            blur_trace::cache_miss("bloom_bake");
                            Some((tex, serial, (0.0, 0.0)))
                        } else {
                            fx.tex_pool.release(tex);
                            None
                        }
                    } else {
                        None
                    }
                } else {
                    None
                }
            };
            if let Some((tex, serial, shift)) = baked_result {
                let src_area = Rectangle::<f64, Buffer>::new(
                    (-(shift.0 as f64), -(shift.1 as f64)).into(),
                    (area.size.w as f64, area.size.h as f64).into(),
                );
                slot.rim.set_hole(hole);
                slot.rim.update(&tex, serial, src_area, area, alpha, None, &[], false);
                trace.rect(area);
                let e = slot.rim.clone();
                self.push(e);
                return;
            }
            return trace.outcome("no texture");
        }
        let tex = pic_tex.unwrap();
        let slot = self.fx.slot(g.key);
        let before = slot.rim.current_commit();
        slot.rim.set_hole(hole);
        slot.rim.update_hinted(&tex, pic_serial, src, area, alpha, Some(&program), &uniforms, false, cast_hints!(cast_reach));
        trace.outcome(if slot.rim.current_commit() == before { "held" } else { "drawn" });
        trace.rect(area);
        let e = slot.rim.clone();
        self.push(e);
    }

    /// A surface tree drawn into `rect` (screen, logical), its geometry
    /// `geo` stretched over it, clipped to the rounded rect: its elements and
    /// its popups' (which go over the glass's rim), each front first.
    fn surface_tree(
        &mut self,
        surface: &WlSurface,
        geo: Rectangle<i32, Logical>,
        rect: [f32; 4],
        radius: f32,
        alpha: f32,
        clip: bool,
    ) -> (Vec<OutputElement>, Vec<OutputElement>) {
        self.surface_tree_in(surface, geo, rect, rect, radius, alpha, clip, None)
    }

    /// The same, clipped to `clip_box` rather than its own rect (a box
    /// revealing the window through it).
    #[allow(clippy::too_many_arguments)]
    fn surface_tree_in(
        &mut self,
        surface: &WlSurface,
        geo: Rectangle<i32, Logical>,
        rect: [f32; 4],
        clip_box: [f32; 4],
        radius: f32,
        alpha: f32,
        clip: bool,
        outline: Option<Outline>,
    ) -> (Vec<OutputElement>, Vec<OutputElement>) {
        if self.fx.redact {
            if let Some(id) = self.wm.find_toplevel(surface).filter(|id| self.wm.capture_hidden.contains(id)) {
                // Its pop-ups (menus, completions) are left out altogether.
                let (r, rr) = if clip { (intersect(rect, clip_box), radius) } else { (rect, 0.0) };
                return (self.redacted_box(id, r, rr, alpha), Vec::new());
            }
        }
        let scale = self.scale;
        // Cut to an outline: its bounds are the clip box, `clip_box` its box.
        let body = clip_box;
        let clip_box = outline.map_or(clip_box, |o| o.bounds(body));
        let sx = if geo.size.w > 0 { rect[2] as f64 / geo.size.w as f64 } else { 1.0 };
        let sy = if geo.size.h > 0 { rect[3] as f64 / geo.size.h as f64 } else { 1.0 };
        // Within a physical pixel of its own size (a motion's tail, a
        // spring settling): drawn 1:1, not resampled a hair off (its text
        // and edges filtered, then snapping sharp when the motion lands).
        let near = |r: f32, g: i32| ((r as f64 - g as f64) * scale).abs() < 1.0;
        let whole = near(rect[2], geo.size.w) && near(rect[3], geo.size.h);
        // Its corner where the motion has it (output px). Off the pixel
        // grid, or stretched more than a pixel, it's moving (or zoomed):
        // drawn exactly there and at that size (ClippedSurface's `Exact`),
        // not rounded to whole pixels each frame, which stepped unevenly
        // and against its glass and rim. The motion lands on whole pixels
        // at its own size (Wm::land), where it is drawn 1:1 as before.
        let corner = Point::<f64, Physical>::from((rect[0] as f64 * scale, rect[1] as f64 * scale));
        let on_grid = (corner.x - corner.x.round()).abs() < 0.01 && (corner.y - corner.y.round()).abs() < 0.01;
        // (At rest over the whole screen, a smaller picture is only scaled up: the monitor may do that.)
        let exact = (fx_subpixel() && !(on_grid && (whole || self.still))).then_some(corner);
        let (sx, sy) = if whole && exact.is_none() { (1.0, 1.0) } else { (sx, sy) };
        let origin = Point::<i32, Physical>::from((corner.x.round() as i32, corner.y.round() as i32));
        // Surface origin before the rescale: the geometry corner on `origin`.
        let loc = origin - geo.loc.to_physical_precise_round(scale);
        let mut out = Vec::new();
        let elems: Vec<WaylandSurfaceRenderElement<GlesRenderer>> =
            render_elements_from_surface_tree(self.renderer, surface, loc, scale, alpha, Kind::Unspecified);
        let mut clip_rect = Rectangle::<f64, Physical>::new(
            (clip_box[0] as f64 * scale, clip_box[1] as f64 * scale).into(),
            (clip_box[2] as f64 * scale, clip_box[3] as f64 * scale).into(),
        );
        // Drawn 1:1, its clip's edges on the pixel grid too: a clip a
        // fraction off (a spring within its settling distance) leaves the
        // edge column half blended until the motion lands.
        if whole && exact.is_none() && outline.is_none() {
            let (x0, y0) = (clip_rect.loc.x.round(), clip_rect.loc.y.round());
            let (x1, y1) = ((clip_rect.loc.x + clip_rect.size.w).round(), (clip_rect.loc.y + clip_rect.size.h).round());
            clip_rect = Rectangle::new((x0, y0).into(), ((x1 - x0).max(0.0), (y1 - y0).max(0.0)).into());
        }
        let r = if self.wm.effects.rounding { (radius as f64 * scale) as f32 } else { 0.0 };
        // The clip's box, and the inside it shows whole (clear of every
        // corner and fillet), output px: a clip change damages between.
        let clip_bounds = Rectangle::<i32, Physical>::new(
            (clip_rect.loc.x.floor() as i32 - 1, clip_rect.loc.y.floor() as i32 - 1).into(),
            ((clip_rect.size.w + 2.0).ceil() as i32 + 2, (clip_rect.size.h + 2.0).ceil() as i32 + 2).into(),
        );
        let clip_whole = {
            let round = outline.map_or(radius, |o| o.max_corner().max(o.fillet)) + 2.0;
            let b = body;
            let (x0, y0) = (((b[0] + round) as f64 * scale).ceil() as i32, ((b[1] + round) as f64 * scale).ceil() as i32);
            let (x1, y1) = (((b[0] + b[2] - round) as f64 * scale).floor() as i32, ((b[1] + b[3] - round) as f64 * scale).floor() as i32);
            (x1 > x0 && y1 > y0).then(|| Rectangle::new((x0, y0).into(), (x1 - x0, y1 - y0).into()))
        };
        let program = self.fx.shaders.as_ref().map(|s| match outline {
            Some(_) => (s.shaped.clipped.clone(), s.shaped.clipped_solid.clone()),
            None => (s.clipped.clone(), s.clipped_solid.clone()),
        });
        let shape = outline.map(|o| {
            let o = if self.wm.effects.rounding { o } else { Outline { corners: [0.0; 4], fillet: 0.0, ..o } };
            outline_uniforms(&o, body, (clip_box[0], clip_box[1]), scale as f32, false, self.edge_now.as_deref())
        });
        // Unclipped (fullscreen) but drawn exactly: cut to nothing past
        // its own rect, through a clip that reaches well beyond it.
        let open_clip = {
            let o = Rectangle::<f64, Physical>::from_size(self.out_size.to_f64());
            Rectangle::<f64, Physical>::new((o.loc.x - o.size.w, o.loc.y - o.size.h).into(), (o.size.w * 3.0, o.size.h * 3.0).into())
        };
        for e in elems {
            match (&program, clip || exact.is_some()) {
                (Some((p, solid)), true) => {
                    let (c_rect, c_r, c_shape) = if clip { (clip_rect, r, shape.clone()) } else { (open_clip, 0.0, None) };
                    let (p, solid) = if clip || outline.is_none() {
                        (p, solid)
                    } else {
                        // An outline's SHAPED programs want its uniforms.
                        let s = self.fx.shaders.as_ref().expect("program implies shaders");
                        (&s.clipped, &s.clipped_solid)
                    };
                    let mut c = ClippedSurface::new(e, origin, Scale { x: sx, y: sy }, Scale::from(scale), Some((c_rect, c_r)), p, Some(solid), c_shape, exact);
                    let state = ClipState { key: c.clip_key(), bounds: clip_bounds, whole: clip_whole };
                    let id = c.id().clone();
                    c.set_clip_damage(state.damage_from(self.last_clips.get(&id)));
                    c.set_clip_whole(clip_whole);
                    self.clips.insert(id, state);
                    out.push(OutputElement::Clipped(c));
                }
                _ => {
                    if (sx - 1.0).abs() < 1e-6 && (sy - 1.0).abs() < 1e-6 {
                        out.push(OutputElement::Surface(e));
                    } else {
                        out.push(OutputElement::Rescaled(RescaleRenderElement::from_element(e, origin, Scale { x: sx, y: sy })));
                    }
                }
            }
        }
        let mut popups = Vec::new();
        for (popup, offset) in PopupManager::popups_for_surface(surface) {
            let popup_geo = popup.geometry();
            let off = (geo.loc + offset - popup_geo.loc).to_physical_precise_round(scale);
            let pe: Vec<WaylandSurfaceRenderElement<GlesRenderer>> =
                render_elements_from_surface_tree(self.renderer, popup.wl_surface(), loc + off, scale, alpha, Kind::Unspecified);
            // Later popups (submenus) are above earlier ones: in front.
            let mut front: Vec<OutputElement> = pe
                .into_iter()
                .map(|e| OutputElement::Rescaled(RescaleRenderElement::from_element(e, origin, Scale { x: sx, y: sy })))
                .collect();
            front.append(&mut popups);
            popups = front;
        }
        (out, popups)
    }

    /// What a capture shows of a window hidden from it: a plain dark box.
    fn redacted_box(&mut self, key: u64, r: [f32; 4], radius: f32, alpha: f32) -> Vec<OutputElement> {
        let Some(program) = self.fx.shaders.as_ref().map(|s| s.rounded_rect.clone()) else { return Vec::new() };
        if r[2] < 0.5 || r[3] < 0.5 {
            return Vec::new();
        }
        let radius = if self.wm.effects.rounding { radius } else { 0.0 };
        let area = logical_area(r, 0.0);
        let slot = self.fx.slot(key + (6 << 40));
        slot.tint.set_opaque(None);
        slot.tint.update(&program, area, alpha, &rect_uniforms([0.08, 0.08, 0.09, 1.0], radius, r, area, self.scale));
        vec![OutputElement::Pixel(slot.tint.clone())]
    }

    /// Black over the whole output, under a full-screen window.
    fn black(&mut self, cover: Option<&mut cover::Cover>) {
        let (Some(program), Some(cover)) = (self.fx.shaders.as_ref().map(|s| s.rounded_rect.clone()), cover) else { return };
        let r = [0.0, 0.0, self.out_size.w as f32 / self.scale as f32, self.out_size.h as f32 / self.scale as f32];
        let area = logical_area(r, 0.0);
        let slot = self.fx.slot(cover.window + (7 << 40));
        slot.tint.set_opaque(Some(area));
        slot.tint.update(&program, area, 1.0, &rect_uniforms([0.0, 0.0, 0.0, 1.0], 0.0, r, area, self.scale));
        let e = OutputElement::Pixel(slot.tint.clone());
        self.push(e);
        cover.backed = true;
    }

    /// Whether this frame must not show window `id`.
    fn redacts(&self, id: u64) -> bool {
        self.fx.redact && self.wm.capture_hidden.contains(&id)
    }

    /// Pushes front-first elements bottom first.
    fn push_all(&mut self, elements: Vec<OutputElement>) {
        for e in elements.into_iter().rev() {
            self.push(e);
        }
    }

    /// Pushes a whole glass thing: shadow, glass (with its rim), content, bloom, popups.
    fn glass_things(&mut self, gs: Vec<GlassLook>, content: Vec<OutputElement>, popups: Vec<OutputElement>) {
        // Every body's shadow and glass under what the entry paints, every bloom over it.
        for g in gs.iter() {
            self.shadow(g);
            for b in g.box_looks().iter() {
                self.glass(b);
            }
        }
        self.push_all(content);
        for g in &gs {
            for b in g.box_looks().iter() {
                self.bloom(b);
            }
        }
        self.push_all(popups);
    }

    /// Draws scene entry `i`: a client surface (window or layer) or a
    /// snapshot, with whatever its properties ask for; or the tile drag's
    /// outlines and card.
    fn entry(&mut self, scene: &[Entry], i: usize) {
        self.gain = scene[i].gain;
        self.edge_now = scene[i].edge.clone();
        self.entry_drawn(scene, i);
        self.edge_now = None;
        self.gain = 1.0;
    }

    fn entry_drawn(&mut self, scene: &[Entry], i: usize) {
        let e = &scene[i];
        match &e.what {
            What::Phantoms => return self.drag_phantoms(),
            What::DragCard => {
                let receivers = self.receivers_for(scene, i);
                return self.drag_card(receivers);
            }
            _ => {}
        }
        let key = entry_key(self.wm, e);
        let (content, popups) = match &e.what {
            What::Window(id) => {
                let Some(w) = self.wm.get(*id) else { return };
                let surface = w.toplevel().wl_surface().clone();
                let geo = w.window.geometry();
                let cut = e.content_cut();
                match e.content_clip {
                    Some((c, cr)) => self.surface_tree_in(&surface, geo, e.rect, c, cr, e.alpha * e.content_alpha, true, cut),
                    // (Covering its output, cut to its own edges: only if it draws past them. Uncut, it can go to the monitor.)
                    None => {
                        let clip = e.clip && !(self.still && geo.contains_rect(w.window.bbox()));
                        let cut = cut.filter(|_| clip);
                        self.surface_tree_in(&surface, geo, e.rect, e.rect, e.radius, e.alpha * e.content_alpha, clip, cut)
                    }
                }
            }
            What::Layer { surface, geo, .. } => {
                let s = surface.wl_surface().clone();
                let g = Rectangle::from_size(geo.size);
                let cut = e.content_cut();
                match e.content_clip {
                    Some((c, cr)) => self.surface_tree_in(&s, g, e.rect, c, cr, e.alpha * e.content_alpha, true, cut),
                    None => self.surface_tree(&s, g, e.rect, e.radius, e.alpha * e.content_alpha, e.clip),
                }
            }
            What::Closing(c) => {
                let Some(c) = self.wm.closing.get(*c) else { return };
                if self.redacts(c.win) {
                    (self.redacted_box(c.fx_key, e.rect, e.radius, e.alpha * e.content_alpha), Vec::new())
                } else {
                    (vec![self.snapshot_element(c.fx_key, &c.texture, c.serial, e.rect, e.radius, e.alpha * e.content_alpha)], Vec::new())
                }
            }
            What::ClosingLayer(c) => {
                let Some(c) = self.wm.closing_layers.get(*c) else { return };
                (vec![self.snapshot_element(c.fx_key, &c.texture, c.serial, e.rect, e.radius, e.alpha * e.content_alpha)], Vec::new())
            }
            What::Node(id) => (self.node_content(*id, e), Vec::new()),
            // The input method's candidates are what is being typed there.
            What::ImPopup(_) if self.wm.focus.is_some_and(|f| self.redacts(f)) => return,
            What::Lock(s) | What::ImPopup(s) => {
                let geo = Rectangle::from_size((e.rect[2].round() as i32, e.rect[3].round() as i32).into());
                let s = s.clone();
                self.surface_tree(&s, geo, e.rect, 0.0, e.alpha, false)
            }
            What::Phantoms | What::DragCard => unreachable!(),
        };
        // A reveal's fill: in the box, under the content (content is front first).
        let mut content = content;
        if let (Some(c), Some((hole, hole_radius))) = (e.fill, e.fill_hole) {
            // Only round the content: the DIM program with it as the hole.
            if let Some(program) = self.fx.shaders.as_ref().map(|s| s.dim.clone()) {
                let rounding = self.wm.effects.rounding;
                let a = c[3];
                let area = logical_area(e.box_rect(), 0.0);
                let (ax, ay) = (area.loc.x as f32, area.loc.y as f32);
                let [bx, px] = box_uniforms(e.box_rect(), area, self.scale);
                let slot = self.fx.slot(key + (3 << 40));
                slot.tint.set_opaque(None);
                slot.tint.update(
                    &program,
                    area,
                    e.alpha,
                    &[
                        Uniform::new("color", [c[0] * a, c[1] * a, c[2] * a, a]),
                        Uniform::new("radius", if rounding { e.radius } else { 0.0 }),
                        Uniform::new("nholes", 1.0f32),
                        Uniform::new("hole0", [hole[0] - ax, hole[1] - ay, hole[2], hole[3]]),
                        Uniform::new("hole1", [0.0f32; 4]),
                        Uniform::new("hole2", [0.0f32; 4]),
                        Uniform::new("hole3", [0.0f32; 4]),
                        Uniform::new("hole_radius", if rounding { hole_radius } else { 0.0 }),
                        bx,
                        px,
                    ],
                );
                content.push(OutputElement::Pixel(slot.tint.clone()));
            }
        } else if let Some(c) = e.fill {
            let mut fused = false;
            if e.outline.is_some() && e.content_clip.is_some() && matches!(e.what, What::Node(_)) {
                if let Some(pos) = content.iter().rposition(|el| matches!(el, OutputElement::Texture(_))) {
                    if let OutputElement::Texture(fx_tex) = &content[pos] {
                        if let Some(tex) = fx_tex.texture() {
                            let fill_rgba = [c[0] * c[3], c[1] * c[3], c[2] * c[3], c[3]];
                            let outline = e.outline.unwrap();
                            let clip = e.content_clip.unwrap().0;
                            let radius = if self.wm.effects.rounding { e.radius } else { 0.0 };
                            let (serial, generation, history) = match &e.what {
                                What::Node(id) => self
                                    .wm
                                    .nodes
                                    .get(id)
                                    .and_then(|n| n.canvas.as_ref())
                                    .map(|c| (c.serial, c.generation, c.history.clone()))
                                    .unwrap_or_default(),
                                _ => Default::default(),
                            };
                            if let Some(sheet_el) = self.sheet_element(
                                key + (1 << 40),
                                tex,
                                serial,
                                e.rect,
                                clip,
                                radius,
                                outline,
                                fill_rgba,
                                e.alpha,
                                generation,
                                &history,
                            ) {
                                content[pos] = sheet_el;
                                fused = true;
                            }
                        }
                    }
                }
            }
            if !fused {
                self.add_normal_fill(key, c, e, &mut content);
            }
        }
        // Paper grain: on windows only, not fullscreen or screen-fixed (PiP), over the content.
        let mut content = content;
        if let What::Window(id) = &e.what {
            let g = self.fx.grain;
            if g[0] > 0.0 && e.alpha > 0.004 {
                if let (Some(w), Some(program)) = (self.wm.get(*id), self.fx.shaders.as_ref().map(|s| s.grain.clone())) {
                    if !w.fullscreen && !w.screen_fixed {
                        let area = logical_area(e.rect, 0.0);
                        let radius = if self.wm.effects.rounding && e.clip { e.radius } else { 0.0 };
                        let [bx, px] = box_uniforms(e.rect, area, self.scale);
                        let slot = self.fx.slot(key + (5 << 40));
                        slot.tint.set_opaque(None);
                        slot.tint.update(&program, area, e.alpha * e.content_alpha, &[Uniform::new("radius", radius), Uniform::new("grain", [g[0], g[1], g[2]]), bx, px]);
                        content.insert(0, OutputElement::Pixel(slot.tint.clone()));
                    }
                }
            }
        }
        let plain = !e.shadow && !e.rim && e.material == Material::None;
        if plain || e.alpha <= 0.004 {
            self.push_all(content);
            self.push_all(popups);
            return;
        }
        let glass = match e.material {
            Material::None => Glass::None,
            Material::Desktop => Glass::Cached,
            Material::Live => Glass::Live,
            Material::Stack => Glass::Stack,
        };
        let looks = if let Some(cached) = self.cached_looks.as_ref().and_then(|v| v.get(i)).filter(|l| !l.is_empty()) {
            cached.clone()
        } else {
            let multi = !e.shapes.is_empty();
            let bodies = e.bodies();
            let mut looks = Vec::with_capacity(bodies.len());
            let sc = self.scale as f32;
            let (sw, sh) = (self.out_size.w as f32 / sc, self.out_size.h as f32 / sc);
            let wm_screen = [0.0, 0.0, sw, sh];
            for (k, &(brect, bradius)) in bodies.iter().enumerate() {
                let bkey = if k == 0 { key } else { key ^ ((k as u64) << 48) };
                let mut g = GlassLook::new(bkey, brect, bradius, e.alpha, e.z, e.zoom, glass);
                g.desktop = e.desktop;
                g.far = !e.desktop && e.z >= self.fx.far_z();
                g.ui = !e.desktop && e.z.max(e.stack()) >= self.fx.ui_z();
                g.outline = e.outline;
                // A declared outline: the body it outlines (one of several,
                // the islands), drawn through the shaped programs.
                g.edge = e.edge.clone().filter(|eo| !multi || eo.holds(brect));
                if g.edge.is_some() && g.outline.is_none() {
                    g.outline = Some(Outline { corners: [bradius; 4], join: None, fillet: 0.0, cut: false });
                }
                g.extent = e.content_clip.map(|_| e.rect);
                g.shadow_alpha = e.shadow_alpha;
                g.fx_alpha = e.fx_alpha;
                g.rim = e.rim;
                g.bloom = e.bloom;
                g.own = e.glass;
                if !multi && g.outline.is_none() {
                    g.boxes = e.glass_boxes.clone();
                }
                if !e.shadow {
                    g.z = 0.0;
                }
                if !e.glass_ring {
                    // Nothing to transmit: no rim.
                    g.opaque = true;
                    g.ring_px = 0.0;
                }
                if !e.rim_ring {
                    // The client draws its own edge: its bloom only.
                    g.ring_px = 0.0;
                }
                gather_relations(
                    scene,
                    i,
                    brect,
                    &self.fx.shadow_cfg,
                    self.wm.tuning.bloom_px,
                    sw,
                    sh,
                    wm_screen,
                    e.shadow,
                    e.rim,
                    e.zoom >= 0.999,
                    &self.stacks,
                    &mut g,
                );
                if e.shadow && multi {
                    // The node's other bodies are at its height: its shadow never darkens them.
                    for (j, &(r2, rad2)) in bodies.iter().enumerate() {
                        if j != k && g.peers.len() < MAX_PEERS {
                            g.peers.push(Under { rect: r2, radius: rad2, z: e.z, ring_in: 0.0, ring_out: 0.0 });
                        }
                    }
                }
                looks.push(g);
            }
            if let Some(slot) = self.new_looks.get_mut(i) {
                *slot = looks.clone();
            }
            looks
        };
        self.glass_things(looks, content, popups);
    }

    fn receivers_for(&self, scene: &[Entry], i: usize) -> Vec<Under> {
        let e = &scene[i];
        let rect = if matches!(e.what, What::DragCard) {
            self.wm.drag.as_ref().map(|d| d.box_rect(self.wm).0).unwrap_or(e.rect)
        } else {
            e.box_rect()
        };
        self.receivers_in(scene, i, rect)
    }

    fn receivers_in(&self, scene: &[Entry], i: usize, rect: [f32; 4]) -> Vec<Under> {
        let e = &scene[i];
        let m = shadow_margin(&self.fx.shadow_cfg, e.z, e.zoom);
        let area = [rect[0] - m, rect[1] - m, rect[2] + 2.0 * m, rect[3] + 2.0 * m];
        let sc = self.scale as f32;
        let screen = [0.0, 0.0, self.out_size.w as f32 / sc, self.out_size.h as f32 / sc];
        scene::receivers(scene, i, area, screen, MAX_RECEIVERS)
    }

    /// What a plugin's node draws inside its box (its glass, shadow and rim
    /// come from the entry like any item's).
    fn node_content(&mut self, id: u64, e: &Entry) -> Vec<OutputElement> {
        use crate::plugin::abi::{NODE_CANVAS, NODE_DIM, NODE_ICON, NODE_OUTLINE, NODE_RECT, NODE_SNAPSHOT, NODE_VIEW};
        let Some(n) = self.wm.nodes.get(&id) else { return Vec::new() };
        let key = (1u64 << 55) + id;
        let premul = |c: [f32; 4]| [c[0] * c[3], c[1] * c[3], c[2] * c[3], c[3]];
        let r = e.rect;
        let radius = if self.wm.effects.rounding { e.radius } else { 0.0 };
        let mut out = Vec::new();
        let hidden = n.private || n.view.is_some_and(|(src, _)| self.wm.nodes.get(&src).is_some_and(|s| s.private));
        if self.fx.redact && hidden {
            // An overlay card in a capture: its body (a shrunk one's is smaller than its rect).
            let (b, br) = e.shapes.first().copied().unwrap_or((r, radius));
            return self.redacted_box(key, intersect(b, r), br, e.alpha);
        }
        match n.kind {
            // (A clear one, a catcher of presses or only a shadow's box, shades nothing.)
            NODE_RECT if n.color[3] <= 0.0 => {}
            NODE_RECT => {
                let Some(program) = self.fx.shaders.as_ref().map(|s| s.rounded_rect.clone()) else { return out };
                let area = logical_area(r, 0.0);
                let opaque = (n.color[3] >= 0.999).then(|| inset_logical([r[0] - area.loc.x as f32, r[1] - area.loc.y as f32, r[2], r[3]], radius + 1.0)).flatten();
                let slot = self.fx.slot(key + (1 << 40));
                slot.tint.set_opaque(opaque);
                slot.tint.update(&program, area, e.alpha, &rect_uniforms(premul(n.color), radius, r, area, self.scale));
                out.push(OutputElement::Pixel(slot.tint.clone()));
            }
            NODE_OUTLINE => {
                let Some(program) = self.fx.shaders.as_ref().map(|s| s.outline.clone()) else { return out };
                let halo = 1.0;
                let c = n.color;
                let fill = [c[0] * 0.10, c[1] * 0.10, c[2] * 0.10, 0.10];
                let area = logical_area(r, halo);
                let [bx, px] = box_uniforms(r, area, self.scale);
                let slot = self.fx.slot(key + (1 << 40));
                slot.tint.update(
                    &program,
                    area,
                    e.alpha,
                    &[
                        Uniform::new("ring_c", [c[0], c[1], c[2], c[3]]),
                        Uniform::new("halo_c", n.color2),
                        Uniform::new("fill_c", fill),
                        Uniform::new("geom", [radius, n.ring_px * e.zoom, halo]),
                        bx,
                        px,
                    ],
                );
                out.push(OutputElement::Pixel(slot.tint.clone()));
            }
            NODE_DIM => {
                let Some(program) = self.fx.shaders.as_ref().map(|s| s.dim.clone()) else { return out };
                let area = logical_area(r, 0.0);
                let (ax, ay) = (area.loc.x as f32, area.loc.y as f32);
                let mut holes = [[0.0f32; 4]; 4];
                for (k, h) in n.holes.iter().take(4).enumerate() {
                    let s = self.wm.map_space(n.space, *h);
                    holes[k] = [s[0] - ax, s[1] - ay, s[2], s[3]];
                }
                let [bx, px] = box_uniforms(r, area, self.scale);
                let slot = self.fx.slot(key + (1 << 40));
                slot.tint.update(
                    &program,
                    area,
                    e.alpha,
                    &[
                        bx,
                        px,
                        Uniform::new("color", premul(n.color)),
                        Uniform::new("radius", radius),
                        Uniform::new("nholes", n.holes.len().min(4) as f32),
                        Uniform::new("hole0", holes[0]),
                        Uniform::new("hole1", holes[1]),
                        Uniform::new("hole2", holes[2]),
                        Uniform::new("hole3", holes[3]),
                        Uniform::new("hole_radius", n.hole_radius * e.zoom),
                    ],
                );
                out.push(OutputElement::Pixel(slot.tint.clone()));
            }
            NODE_SNAPSHOT => {
                let picture = n.picture.clone();
                let fill = n.color;
                let uv = n.picture_uv;
                let placed = n.placement.as_ref().map(|p| {
                    let map = |q: [f32; 4]| self.wm.map_space(n.space, q);
                    (map(p.picture), map(p.clip.value()), p.clip_radius.value * e.zoom)
                });
                if n.picture_win.is_some_and(|w| self.redacts(w)) {
                    let (b, br) = match (e.content_clip, placed) {
                        (Some((clip, clip_r)), _) => (intersect(clip, r), clip_r),
                        (None, Some((pic, clip, clip_r))) => (intersect(intersect(clip, r), pic), clip_r),
                        (None, None) => (r, radius),
                    };
                    out.extend(self.redacted_box(key, b, br, e.alpha));
                } else if let Some((tex, serial)) = picture {
                    match placed {
                        // A reveal (a closing window's picture drawn back into the bar): stretched
                        // over the box as below, shown only inside the reveal's box (its outline).
                        _ if e.content_clip.is_some() => {
                            let (clip, clip_r) = e.content_clip.unwrap();
                            let cr = if self.wm.effects.rounding { clip_r } else { 0.0 };
                            let cut = e.content_cut();
                            out.extend(self.canvas_part(key + (1 << 40), &tex, serial, r, Some(uv), clip, cr, cut, e.alpha, 0, &Default::default()));
                        }
                        // Held still where it is, shown inside the clip and the box.
                        Some((pic, clip, clip_r)) => {
                            let dest = intersect(intersect(clip, r), pic);
                            if dest[2] >= 0.5 && dest[3] >= 0.5 {
                                // Rounded by whichever edge cuts it: the clip's, else the box's.
                                let rr = if !self.wm.effects.rounding { 0.0 } else if dest == clip { clip_r } else { radius };
                                out.push(self.snapshot_part(key + (1 << 40), &tex, serial, pic, dest, rr, e.alpha, uv));
                            }
                        }
                        // Stretched to the rect, rounded like the node.
                        None => out.push(self.snapshot_element_uv(key + (1 << 40), &tex, serial, r, radius, e.alpha, uv)),
                    }
                }
                // Its colour, when not clear, fills the box under the picture.
                if fill[3] > 0.001 {
                    if let Some(program) = self.fx.shaders.as_ref().map(|s| s.rounded_rect.clone()) {
                        let slot = self.fx.slot(key + (2 << 40));
                        let area = logical_area(r, 0.0);
                        slot.tint.update(&program, area, e.alpha, &rect_uniforms(premul(fill), radius, r, area, self.scale));
                        out.push(OutputElement::Pixel(slot.tint.clone()));
                    }
                }
            }
            NODE_CANVAS => {
                // Only once painted: a new texture's contents are undefined.
                let Some(c) = n.canvas.as_ref().filter(|c| c.painted) else { return out };
                let Some(tex) = c.texture.clone() else { return out };
                let (serial, generation, history, hard_gen) = (c.serial, c.generation, c.history.clone(), c.hard_generation);
                let opaque = c.opaque && radius <= 0.0 && e.alpha >= 1.0;
                let (compose, fbo, size) = (c.compose, c.fbo, c.size);
                match e.content_clip {
                    // A reveal: the texture stays put, shown only inside the
                    // box (its outline, with the fillets, when it has one).
                    Some((clip, clip_r)) => {
                        let cr = if self.wm.effects.rounding { clip_r } else { 0.0 };
                        let cut = e.content_cut();
                        out.extend(self.canvas_part(key + (1 << 40), &tex, serial, r, None, clip, cr, cut, e.alpha, generation, &history));
                    }
                    // A compose canvas: its plugin draws it once what is
                    // below is known; the element's damage is the layer's.
                    None if compose.is_some() && fbo != 0 && self.compose_fn.is_some() => {
                        let ekey = key + (1 << 40);
                        let (extent, margin) = compose.unwrap();
                        let (lg, lh) = self.fx.slot(ekey).compose.as_ref().map(|l| (l.generation, l.history.clone())).unwrap_or_default();
                        let el = self.canvas_element(ekey, &tex, serial, r, radius, e.alpha, opaque, lg, &lh, hard_gen, e.desktop, true);
                        let req = compose::ComposeReq { node: id, fbo, tex: tex.clone(), serial, size, rect: phys_rect(r, self.scale), generation, history, extent, margin };
                        self.composes.push(Compose { id: el.id().clone(), key: ekey, gain: self.gain, req });
                        out.push(el);
                    }
                    None => out.push(self.canvas_element(key + (1 << 40), &tex, serial, r, radius, e.alpha, opaque, generation, &history, hard_gen, e.desktop, false)),
                }
            }
            NODE_VIEW => {
                // Part of another canvas's texture, live (once that has been painted).
                let Some((src, crop)) = n.view else { return out };
                let Some(c) = self.wm.nodes.get(&src).and_then(|s| s.canvas.as_ref()).filter(|c| c.painted) else { return out };
                let Some(tex) = c.texture.clone() else { return out };
                let (tw, th) = (c.size.0.max(1) as f32, c.size.1.max(1) as f32);
                let uv = [crop[0] / tw, crop[1] / th, crop[2] / tw, crop[3] / th];
                // Each paint of the source changes it: its generation names the contents.
                out.push(self.snapshot_element_uv(key + (1 << 40), &tex, c.generation + (c.serial << 20), r, radius, e.alpha, uv));
            }
            NODE_ICON => {
                let s = r[2].min(r[3]);
                let ir = [r[0] + (r[2] - s) / 2.0, r[1] + (r[3] - s) / 2.0, s, s];
                let app = n.icon.clone();
                match self.fx.icons.get(self.renderer, &app) {
                    Some(tex) => {
                        let ts = tex.size();
                        let src = Rectangle::<f64, Buffer>::from_size((ts.w as f64, ts.h as f64).into());
                        let p = place_texture(ir, ir, src, ts, self.scale, [1.0; 2]);
                        let program = self.fx.shaders.as_ref().map(|s| s.backdrop.clone());
                        let slot = self.fx.slot(key + (1 << 40));
                        slot.picture.update(&tex, 1, p.src, p.dst, e.alpha, program.as_ref(), &picture_uniforms(&p, ts, 0.0), false);
                        out.push(OutputElement::Texture(slot.picture.clone()));
                    }
                    None => {
                        // No icon: a tile in a colour of the app's own.
                        let Some(program) = self.fx.shaders.as_ref().map(|s| s.rounded_rect.clone()) else { return out };
                        let h = app.bytes().fold(7u32, |a, b| a.wrapping_mul(31).wrapping_add(b as u32));
                        let c = hsv((h % 360) as f32 / 360.0, 0.45, 0.85);
                        let slot = self.fx.slot(key + (1 << 40));
                        let area = logical_area(ir, 0.0);
                        slot.tint.update(&program, area, e.alpha, &rect_uniforms([c[0], c[1], c[2], 1.0], s * 0.28, ir, area, self.scale));
                        out.push(OutputElement::Pixel(slot.tint.clone()));
                    }
                }
            }
            _ => {} // CASTER: only its shadow
        }
        out
    }

    /// A snapshot (a closed surface's last picture) drawn into `rect`.
    fn snapshot_element(&mut self, key: u64, tex: &GlesTexture, serial: u64, rect: [f32; 4], radius: f32, alpha: f32) -> OutputElement {
        self.snapshot_element_uv(key, tex, serial, rect, radius, alpha, [0.0, 0.0, 1.0, 1.0])
    }

    /// The same, from the part `uv` of the texture.
    #[allow(clippy::too_many_arguments)]
    fn snapshot_element_uv(&mut self, key: u64, tex: &GlesTexture, serial: u64, rect: [f32; 4], radius: f32, alpha: f32, uv: [f32; 4]) -> OutputElement {
        let program = self.fx.shaders.as_ref().map(|s| s.backdrop.clone());
        let ts = tex.size();
        let (tw, th) = (ts.w as f64, ts.h as f64);
        let part = Rectangle::<f64, Buffer>::new(
            (uv[0] as f64 * tw, uv[1] as f64 * th).into(),
            (uv[2] as f64 * tw, uv[3] as f64 * th).into(),
        );
        let rr = if self.wm.effects.rounding { (radius as f64 * self.scale) as f32 } else { 0.0 };
        let p = place_texture(rect, rect, part, ts, self.scale, [1.0; 2]);
        let uniforms = picture_uniforms(&p, ts, rr);
        let slot = self.fx.slot(key);
        slot.picture.update(tex, serial, p.src, p.dst, alpha, program.as_ref(), &uniforms, false);
        OutputElement::Texture(slot.picture.clone())
    }

    /// Adds a normal fill (rounded_rect or shaped.rounded_rect) for an entry.
    fn add_normal_fill(
        &mut self,
        key: u64,
        c: [f32; 4],
        e: &Entry,
        content: &mut Vec<OutputElement>,
    ) {
        if let Some(program) = self.fx.shaders.as_ref().map(|s| if e.outline.is_some() { s.shaped.rounded_rect.clone() } else { s.rounded_rect.clone() }) {
            let radius = if self.wm.effects.rounding { e.radius } else { 0.0 };
            let a = c[3];
            let body = e.box_rect();
            let area = match e.outline {
                Some(o) => logical_area(edge_reach(union(o.bounds(body), e.rect), e.edge.as_deref()), 0.0),
                None => logical_area(body, 0.0),
            };
            self.u_buf.clear();
            self.u_buf.extend(rect_uniforms([c[0] * a, c[1] * a, c[2] * a, a], radius, body, area, self.scale));
            if let Some(o) = &e.outline {
                let o = if self.wm.effects.rounding { *o } else { Outline { corners: [0.0; 4], fillet: 0.0, ..*o } };
                let lip = a >= 0.999;
                self.u_buf.extend(outline_uniforms(&o, body, (area.loc.x as f32, area.loc.y as f32), 1.0, lip, e.edge.as_deref()));
            }
            let round = e.outline.map_or(radius, |o| o.max_corner().max(o.fillet)) + 2.0;
            let opaque = (a >= 0.999).then(|| inset_logical([body[0] - area.loc.x as f32, body[1] - area.loc.y as f32, body[2], body[3]], round)).flatten();
            let slot = self.fx.slot(key + (3 << 40));
            slot.tint.set_opaque(opaque);
            slot.tint.update_hinted(&program, area, e.alpha, &self.u_buf, DamageHints { shape: Some(1.0), ..Default::default() });
            content.push(OutputElement::Pixel(slot.tint.clone()));
        }
    }

    /// A canvas (the plugin's painted texture) stretched to `rect`: rounded
    /// through the backdrop program, plain when square; damaged only where
    /// its paints since this element last looked changed it.
    #[allow(clippy::too_many_arguments)]
    fn canvas_element(
        &mut self,
        key: u64,
        tex: &GlesTexture,
        serial: u64,
        rect: [f32; 4],
        radius: f32,
        alpha: f32,
        opaque: bool,
        generation: u64,
        history: &std::collections::VecDeque<(u64, Vec<[i32; 4]>)>,
        hard_generation: u64,
        is_desktop: bool,
        compose: bool,
    ) -> OutputElement {
        let ts = tex.size();
        let rr = (radius as f64 * self.scale) as f32;
        // Where it lies, between pixels; landed (or a compose canvas, whose
        // plugin paints it for whole pixels) and square, the plain program.
        let part = Rectangle::<f64, Buffer>::from_size((ts.w as f64, ts.h as f64).into());
        let mut p = place_texture(rect, rect, part, ts, self.scale, [1.0; 2]);
        if compose {
            p.dst = phys_rect(rect, self.scale);
            p.src = part;
            p.bx = [0.0, 0.0, p.dst.size.w as f32, p.dst.size.h as f32];
            p.taps = [0.0; 3];
            p.plain = true;
        }
        let (program, uniforms) =
            if rr > 0.0 || !p.plain { (self.fx.shaders.as_ref().map(|s| s.backdrop.clone()), picture_uniforms(&p, ts, rr)) } else { (None, Vec::new()) };
        // Between pixels its edges are part covered: opaque a pixel in.
        let inner = if opaque && !p.plain { rounded_inner(p.dst.size, 0.0) } else { Vec::new() };
        let opaque = opaque && p.plain;
        let slot = self.fx.slot(key);
        let pic_id = slot.picture.id().clone();
        slot.picture.hard_gen = if is_desktop { hard_generation.max(1) } else { 0 };
        slot.picture.set_opaque_part(inner);
        slot.picture.update(tex, serial, p.src, p.dst, alpha, program.as_ref(), &uniforms, opaque);
        slot.picture.content(generation, history);
        let elem = OutputElement::Texture(slot.picture.clone());
        if is_desktop {
            self.fx.desktop_elements.insert(pic_id);
        }
        elem
    }

    /// A canvas shown through a box (a reveal): the part of its texture
    /// inside `clip`, or inside the outline round it (fillets, join),
    /// rounded by `radius` otherwise. The texture is never stretched.
    #[allow(clippy::too_many_arguments)]
    fn canvas_part(
        &mut self,
        key: u64,
        tex: &GlesTexture,
        serial: u64,
        rect: [f32; 4],
        uv: Option<[f32; 4]>,
        clip: [f32; 4],
        radius: f32,
        outline: Option<Outline>,
        alpha: f32,
        generation: u64,
        history: &std::collections::VecDeque<(u64, Vec<[i32; 4]>)>,
    ) -> Option<OutputElement> {
        // (A covering declared outline reaches past the box, as a sheet's does.)
        let bounds = outline.map_or(clip, |o| edge_reach(o.bounds(clip), self.edge_now.as_deref()));
        let dest = intersect(rect, bounds);
        if dest[2] < 0.5 || dest[3] < 0.5 {
            return None;
        }
        // The part `uv` of the texture over `rect` (a snapshot's picture): the whole texture lies
        // over a rect that much larger (only `rect`'s part is ever drawn: dest is within it).
        let rect = match uv {
            Some(u) if u[2] > 1e-6 && u[3] > 1e-6 && u != [0.0, 0.0, 1.0, 1.0] => {
                let (w, h) = (rect[2] / u[2], rect[3] / u[3]);
                [rect[0] - u[0] * w, rect[1] - u[1] * h, w, h]
            }
            _ => rect,
        };
        let ts = tex.size();
        let rr = (radius as f64 * self.scale) as f32;
        // Cut by its outline's exact shape: drawn between pixels
        // (texture_cover). Else cut to its box, between pixels as well.
        let part = Rectangle::<f64, Buffer>::from_size((ts.w as f64, ts.h as f64).into());
        let mut p = place_texture(rect, dest, part, ts, self.scale, [1.0; 2]);
        if outline.is_some() {
            (p.dst, p.src) = texture_cover(rect, dest, ts, self.scale, true);
            p.taps = taps_for(p.src, p.dst, ts);
        }
        let (prect, src) = (p.dst, p.src);
        let s = self.scale as f32;
        let (program, uniforms) = match outline {
            Some(o) => {
                let o = if self.wm.effects.rounding { o } else { Outline { corners: [0.0; 4], fillet: 0.0, ..o } };
                let mut u = picture_uniforms(&p, ts, rr);
                u.extend(outline_uniforms(&o, clip, (prect.loc.x as f32 / s, prect.loc.y as f32 / s), s, false, self.edge_now.as_deref()));
                (self.fx.shaders.as_ref().map(|sh| sh.shaped.backdrop.clone()), u)
            }
            None if rr > 0.0 || !p.plain => (self.fx.shaders.as_ref().map(|sh| sh.backdrop.clone()), picture_uniforms(&p, ts, rr)),
            None => (None, Vec::new()),
        };
        let slot = self.fx.slot(key);
        slot.picture.update(tex, serial, src, prect, alpha, program.as_ref(), &uniforms, false);
        slot.picture.content(generation, history);
        Some(OutputElement::Texture(slot.picture.clone()))
    }

    /// A fused reveal sheet: the fill (with join lip) under the canvas content,
    /// both clipped to the SHAPED outline. Used for drop popouts (hero sheets).
    /// `fill` is premultiplied rgba.
    #[allow(clippy::too_many_arguments)]
    fn sheet_element(
        &mut self,
        key: u64,
        tex: &GlesTexture,
        serial: u64,
        rect: [f32; 4],
        clip: [f32; 4],
        radius: f32,
        outline: Outline,
        fill: [f32; 4],
        alpha: f32,
        generation: u64,
        history: &std::collections::VecDeque<(u64, Vec<[i32; 4]>)>,
    ) -> Option<OutputElement> {
        // (A covering declared outline's fillets past the box and its join: the fill reaches them.)
        let bounds = edge_reach(outline.bounds(clip), self.edge_now.as_deref());
        let dest = bounds;
        if dest[2] < 0.5 || dest[3] < 0.5 {
            return None;
        }
        // Cut by the outline's exact shape: drawn between pixels (texture_cover).
        let (prect, src) = texture_cover(rect, dest, tex.size(), self.scale, false);
        let ts = tex.size();
        let rr = (radius as f64 * self.scale) as f32;
        let s = self.scale as f32;
        let o = if self.wm.effects.rounding { outline } else { Outline { corners: [0.0; 4], fillet: 0.0, ..outline } };
        let mut u = vec![
            Uniform::new("geo_size", [prect.size.w as f32, prect.size.h as f32]),
            Uniform::new("radius", rr),
            Uniform::new("xform", crop_xform(src, ts)),
            Uniform::new("tone", [1.0f32, 1.0, 1.0, 0.0]),
            Uniform::new("noise", 0.0f32),
            Uniform::new("edge", [0.0f32, 0.0]),
            Uniform::new("fill", fill),
            Uniform::new("taps", taps_for(src, prect, ts)),
        ];
        let lip = fill[3] >= 0.999;
        u.extend(outline_uniforms(&o, clip, (prect.loc.x as f32 / s, prect.loc.y as f32 / s), s, lip, self.edge_now.as_deref()));
        let program = self.fx.shaders.as_ref().map(|sh| sh.shaped.sheet.clone());
        let slot = self.fx.slot(key);
        slot.picture.update(tex, serial, src, prect, alpha, program.as_ref(), &u, false);
        slot.picture.content(generation, history);
        Some(OutputElement::Texture(slot.picture.clone()))
    }

    /// The part `dest` (screen) of a picture lying at `pic` (the uv part of
    /// the texture), rounded.
    #[allow(clippy::too_many_arguments)]
    fn snapshot_part(&mut self, key: u64, tex: &GlesTexture, serial: u64, pic: [f32; 4], dest: [f32; 4], radius: f32, alpha: f32, uv: [f32; 4]) -> OutputElement {
        let program = self.fx.shaders.as_ref().map(|s| s.backdrop.clone());
        let ts = tex.size();
        let (tw, th) = (ts.w as f64, ts.h as f64);
        let part = Rectangle::<f64, Buffer>::new((uv[0] as f64 * tw, uv[1] as f64 * th).into(), (uv[2] as f64 * tw, uv[3] as f64 * th).into());
        let p = place_texture(pic, dest, part, ts, self.scale, [1.0; 2]);
        let rr = (radius as f64 * self.scale) as f32;
        let uniforms = picture_uniforms(&p, ts, rr);
        let slot = self.fx.slot(key);
        slot.picture.update(tex, serial, p.src, p.dst, alpha, program.as_ref(), &uniforms, false);
        OutputElement::Texture(slot.picture.clone())
    }

    /// The wallpaper, sharp.
    fn wallpaper(&mut self) {
        let Some(wall) = self.fx.wallpaper_for(self.out_size) else { return };
        // A plugin's overview: part of the desktop, zoomed with the camera
        // (behind the workspace on screen), as the desktop's layers are.
        let src = wall.cover_src(self.out_size);
        let out = Rectangle::from_size(self.out_size);
        let ts = wall.texture.size();
        let placed = self.desktop_zoomed().then(|| {
            let ((ox, oy), sc) = (self.wm.origin(), self.scale as f32);
            let r = self.wm.to_camera([-ox, -oy, self.out_size.w as f32 / sc, self.out_size.h as f32 / sc]);
            let rest = [src.size.w / self.out_size.w.max(1) as f64, src.size.h / self.out_size.h.max(1) as f64];
            place_texture(r, r, src, ts, self.scale, rest)
        });
        let program = self.fx.shaders.as_ref().map(|s| s.backdrop.clone());
        let tex = wall.texture.clone();
        let serial = wall.serial;
        let el = self.fx.wall_elements.entry(self.fx.cur_output.clone()).or_insert_with(|| FxTexture::default().in_bucket(gputime::Bucket::Desktop));
        match placed {
            Some(p) if !p.plain && program.is_some() => {
                el.set_opaque_part(rounded_inner(p.dst.size, 0.0));
                el.update(&tex, serial, p.src, p.dst, 1.0, program.as_ref(), &picture_uniforms(&p, ts, 0.0), false);
            }
            Some(p) => el.update(&tex, serial, p.src, p.dst, 1.0, None, &[], true),
            None => el.update(&tex, serial, src, out, 1.0, None, &[], true),
        }
        let e = el.clone();
        // Part of the desktop: under its shroud (the default cover).
        self.gain = self.wm.shroud.gain(None);
        self.push(e);
        self.gain = 1.0;
    }

    /// The plugin's overview is zoomed out: the desktop picture stays as it
    /// was made at rest and is placed where the shrunken desktop is.
    fn desktop_zoomed(&self) -> bool {
        if self.extra {
            return false;
        }
        self.wm.takeover & crate::plugin::abi::TAKE_OVERVIEW != 0 && self.wm.overview_progress() > 0.0
    }

    /// Where a screen area (physical px) reads the desktop picture (physical
    /// px of the picture at rest), and the picture's edge band for the
    /// backdrop shader (texture uv per side; 0 = no edge). Zoomed out
    /// (desktop_zoomed) through the camera; the band is the blur's reach,
    /// as the shell's soft-edged picture spreads past the tile.
    fn desktop_crop(&self, area: Rectangle<i32, Physical>) -> ([f64; 4], [f32; 2]) {
        let plain = [area.loc.x as f64, area.loc.y as f64, area.size.w as f64, area.size.h as f64];
        if !self.desktop_zoomed() {
            return (plain, [0.0, 0.0]);
        }
        let s = self.scale as f32;
        let r = [area.loc.x as f32 / s, area.loc.y as f32 / s, area.size.w as f32 / s, area.size.h as f32 / s];
        let p = self.wm.from_camera(r);
        let p = [p[0] + self.wm.origin().0, p[1] + self.wm.origin().1, p[2], p[3]];
        let reach = self.fx.blur_cfg.radius * (1u32 << self.fx.blur_cfg.passes.min(6)) as f32;
        let (w, h) = ((self.out_size.w as f32 / s).max(1.0), (self.out_size.h as f32 / s).max(1.0));
        // The reach on screen, as a blur of the shrunken desktop's edge would
        // spread: in the picture (1 / zoom bigger) it's wider.
        let k = if r[2] > 0.0 { (p[2] / r[2]).max(1.0) } else { 1.0 };
        ([(p[0] * s) as f64, (p[1] * s) as f64, (p[2] * s) as f64, (p[3] * s) as f64], [(reach * k / w).max(1e-4), (reach * k / h).max(1e-4)])
    }

    /// Brings the wallpaper picture up to date with the wallpaper drawn so far (Tier 1 blur).
    fn update_wallpaper(&mut self) {
        if self.desktop_zoomed() {
            return;
        }
        let Some(shaders) = self.fx.shaders.clone() else { return };
        let wall_id = self.fx.wall_elements.get(&self.fx.cur_output).map(|e| e.id().clone());
        let wall: Vec<&OutputElement> = self
            .items
            .iter()
            .filter_map(|i| match i {
                Item::El(e) => Some(e.ungained()),
                _ => None,
            })
            .filter(|e| match e {
                OutputElement::Texture(_) => Some(e.id()) == wall_id.as_ref(),
                _ => false,
            })
            .collect();
        let serial = self.fx.wallpaper_picture.serial + 1;
        let passes = self.fx.blur_cfg.passes;
        let radius = self.fx.blur_cfg.radius;
        let _trace = blur_trace::scope("update_wallpaper", || "wallpaper picture".into());
        let fx = &mut *self.fx;
        if fx.wallpaper_picture.update(self.renderer, &shaders, &wall, self.out_size, self.scale, passes, radius, serial, &mut fx.tex_pool) {
            fx.wallpaper_picture.serial = serial;
            if fx.desktop.copy_borders_from(self.renderer, &fx.wallpaper_picture) {
                fx.serial += 1;
                fx.desktop.serial = fx.serial;
            }
        }
    }

    /// Brings the desktop picture up to date with the desktop drawn so far
    /// (the wallpaper, desktop canvas, and the desktop's layer surfaces, not the effects).
    fn update_desktop(&mut self) {
        // Zoomed out it's kept from rest (no blur while the desktop moves).
        if self.desktop_zoomed() {
            return;
        }
        let Some(shaders) = self.fx.shaders.clone() else { return };
        let wall_id = self.fx.wall_elements.get(&self.fx.cur_output).map(|e| e.id().clone());
        let serial = self.fx.serial + 1;
        let passes = self.fx.blur_cfg.passes;
        let radius = self.fx.blur_cfg.radius;
        let t0 = Instant::now();
        let _trace = blur_trace::scope("update_desktop", || "desktop picture".into());
        let fx = &mut *self.fx;
        let remade = {
            let desktop_els = &fx.desktop_elements;
            let desktop: Vec<&OutputElement> = self
                .items
                .iter()
                // Ungained: the picture is the desktop's own light; glass
                // reading it is under its own item's gain.
                .filter_map(|i| match i {
                    Item::El(e) => Some(e.ungained()),
                    _ => None,
                })
                .filter(|e| match e {
                    OutputElement::Surface(_) | OutputElement::Rescaled(_) | OutputElement::Clipped(_) => true,
                    OutputElement::Texture(_) => Some(e.id()) == wall_id.as_ref() || desktop_els.contains(e.id()),
                    _ => false,
                })
                .collect();
            fx.desktop.update(self.renderer, &shaders, &desktop, self.out_size, self.scale, passes, radius, serial, &mut fx.tex_pool)
        };
        if remade {
            fx.serial = serial;
            fx.desktop_remade = true;
            fx.effects_time += t0.elapsed();
            fx.desktop.copy_borders_from(self.renderer, &fx.wallpaper_picture);
        }
    }

    /// In the overview the desktop behind the strip is the blurred one, dimmed.
    fn overview_backdrop(&mut self) {
        let p = self.wm.overview_progress().min(1.0);
        if p <= 0.0 {
            return;
        }
        let full = Rectangle::from_size(self.out_size);
        if self.wm.effects.blur {
            if let Some(tex) = self.fx.desktop.glass.clone() {
                let ts = tex.size();
                let src = Rectangle::<f64, Buffer>::from_size((ts.w as f64, ts.h as f64).into());
                let a = smoothstep(0.0, 0.6, p);
                self.fx.desktop_element.update(&tex, self.fx.desktop.serial, src, full, a, None, &[], true);
                let e = self.fx.desktop_element.clone();
                self.push(e);
            }
        }
        if let Some(program) = self.fx.shaders.as_ref().map(|s| s.rounded_rect.clone()) {
            let area = Rectangle::from_size(self.out_size.to_f64().to_logical(self.scale).to_i32_round());
            let slot = self.fx.slot(1 << 52);
            slot.tint.update(&program, area, p * 0.35, &rect_uniforms([0.0, 0.0, 0.0, 1.0], 0.0, [0.0, 0.0, area.size.w as f32, area.size.h as f32], area, self.scale));
            let e = slot.tint.clone();
            self.push(e);
        }
    }

    /// The overview's workspace frames: a glass card per workspace.
    fn overview_cards(&mut self) {
        let p = self.wm.overview_progress().min(1.2);
        if p <= 0.001 {
            return;
        }
        let (w, h) = (self.wm.output.size.w as f32, self.wm.output.size.h as f32);
        let zoom = self.wm.zoom();
        for ws in 0..self.wm.workspace_count() {
            let r = self.wm.to_screen(ws, [0.0, 0.0, w, h]);
            if r[0] > w || r[0] + r[2] < 0.0 || r[1] > h || r[1] + r[3] < 0.0 {
                continue;
            }
            let active = ws == self.wm.active_ws;
            let z = scene::z_of(&self.fx.shadow_cfg, level::WINDOW);
            let g = GlassLook::new((1 << 50) + ws as u64, r, 18.0 * p.min(1.0), p.min(1.0), z, zoom, Glass::Cached);
            self.shadow(&g);
            self.glass(&g);
            // The card's tint.
            if let Some(program) = self.fx.shaders.as_ref().map(|s| s.rounded_rect.clone()) {
                let area = logical_area(r, 0.0);
                let tint = if active { [0.30, 0.26, 0.40, 0.55] } else { [0.16, 0.15, 0.20, 0.55] };
                let premul = [tint[0] * tint[3], tint[1] * tint[3], tint[2] * tint[3], tint[3]];
                let slot = self.fx.slot((1 << 51) + ws as u64);
                slot.tint.update(&program, area, p.min(1.0), &rect_uniforms(premul, 18.0, r, area, self.scale));
                let e = slot.tint.clone();
                self.push(e);
            }
            self.bloom(&g);
        }
    }

    /// The ring round a held finger, wide enough to be seen beside it.
    fn touch_ring(&mut self, geo: Rectangle<i32, Logical>) {
        let Some(at) = self.fx.touch_ring.filter(|p| geo.to_f64().contains(*p)) else { return };
        let Some(program) = self.fx.shaders.as_ref().map(|s| s.outline.clone()) else { return };
        const R: f32 = 38.0;
        let (x, y) = ((at.x - geo.loc.x as f64) as f32, (at.y - geo.loc.y as f64) as f32);
        let r = [x - R, y - R, 2.0 * R, 2.0 * R];
        let area = logical_area(r, 2.0);
        let [bx, px] = box_uniforms(r, area, self.scale);
        let slot = self.fx.slot(1 << 49);
        slot.tint.update(
            &program,
            area,
            1.0,
            &[
                Uniform::new("ring_c", [1.0, 1.0, 1.0, 1.0]),
                Uniform::new("halo_c", [0.0, 0.0, 0.0, 0.45]),
                Uniform::new("fill_c", [0.16, 0.16, 0.16, 0.16]),
                Uniform::new("geom", [R, 3.0, 1.5]),
                bx,
                px,
            ],
        );
        let e = slot.tint.clone();
        self.push(e);
    }

    /// A tile drag's outlines: what a drop would do.
    fn drag_phantoms(&mut self) {
        let Some(d) = self.wm.drag.as_ref() else { return };
        let Some(program) = self.fx.shaders.as_ref().map(|s| s.outline.clone()) else { return };
        let zoom = self.wm.zoom();
        let accent = self.fx.rim_cfg.focus_color;
        for (i, p) in d.phantoms.iter().enumerate() {
            let a = p.alpha.value.clamp(0.0, 1.0);
            if a <= 0.004 {
                continue;
            }
            let r = self.wm.to_screen(p.ws, p.rect.value());
            let halo = 1.0;
            let area = logical_area(r, halo);
            // The carried window's in the mono tone (white on the dark
            // theme), every other in the accent; the halo the other tone.
            let tone = if p.held { [1.0, 1.0, 1.0] } else { accent };
            let ring_c = [tone[0], tone[1], tone[2], 1.0];
            let halo_c = [0.0, 0.0, 0.0, 0.55];
            let fill_c = [tone[0] * 0.10, tone[1] * 0.10, tone[2] * 0.10, 0.10];
            let radius = self.wm.radius * zoom;
            let [bx, px] = box_uniforms(r, area, self.scale);
            let slot = self.fx.slot((1 << 53) + i as u64);
            slot.tint.update(
                &program,
                area,
                a,
                &[
                    Uniform::new("ring_c", ring_c),
                    Uniform::new("halo_c", halo_c),
                    Uniform::new("fill_c", fill_c),
                    Uniform::new("geom", [radius, 2.0, halo]),
                    bx,
                    px,
                ],
            );
            let e = slot.tint.clone();
            self.push(e);
        }
    }

    /// The carried window's card: the box closing in around its picture to
    /// the card (its icon on glass), and on landing growing back into it.
    fn drag_card(&mut self, receivers: Vec<Under>) {
        use crate::tile_drag::{Phase, CARD_ICON_PX, CARD_RADIUS};
        let Some(d) = self.wm.drag.as_ref() else { return };
        if d.phase == Phase::Armed {
            return;
        }
        let (bx, m) = d.box_rect(self.wm);
        let radius = d.radius + (CARD_RADIUS - d.radius) * m;
        let key = 1u64 << 54;
        let mut content: Vec<OutputElement> = Vec::new();
        // The icon, fading in as the box closes on the card.
        let icon_a = smoothstep(0.45, 1.0, m);
        if icon_a > 0.004 {
            let s = CARD_ICON_PX * (bx[2].min(bx[3]) / crate::tile_drag::CARD_PX).clamp(0.5, 1.0);
            let ir = [bx[0] + (bx[2] - s) / 2.0, bx[1] + (bx[3] - s) / 2.0, s, s];
            let app = d.app_id.clone();
            match self.fx.icons.get(self.renderer, &app) {
                Some(tex) => {
                    let ts = tex.size();
                    let src = Rectangle::<f64, Buffer>::from_size((ts.w as f64, ts.h as f64).into());
                    let slot = self.fx.slot(key + 1);
                    slot.picture.update(&tex, 1, src, phys_rect(ir, self.scale), icon_a, None, &[], false);
                    content.push(OutputElement::Texture(slot.picture.clone()));
                }
                None => {
                    // No icon: a tile in a colour of the app's own.
                    if let Some(program) = self.fx.shaders.as_ref().map(|s| s.rounded_rect.clone()) {
                        let h = app.bytes().fold(7u32, |a, b| a.wrapping_mul(31).wrapping_add(b as u32));
                        let hue = (h % 360) as f32 / 360.0;
                        let c = hsv(hue, 0.45, 0.85);
                        let slot = self.fx.slot(key + 2);
                        slot.tint.update(
                            &program,
                            logical_area(ir, 0.0),
                            icon_a,
                            &rect_uniforms([c[0], c[1], c[2], 1.0], s * 0.28, ir, logical_area(ir, 0.0), self.scale),
                        );
                        content.push(OutputElement::Pixel(slot.tint.clone()));
                    }
                }
            }
        }
        // The window: its picture while picked up, itself while landing,
        // shown through the box and fading as the card takes over.
        let win_a = 1.0 - smoothstep(0.35, 0.85, m);
        if win_a > 0.004 {
            if d.phase == Phase::Landing && d.expanding {
                if let Some(w) = self.wm.get(d.win) {
                    let land = d.landing_rect(self.wm);
                    let surface = w.toplevel().wl_surface().clone();
                    let geo = w.window.geometry();
                    let opacity = if self.wm.tuning.glass_windows { self.wm.tuning.window_opacity } else { 1.0 };
                    let (c, _) = self.surface_tree_in(&surface, geo, land, bx, radius, win_a * opacity, true, None);
                    content.extend(c);
                }
            } else if self.redacts(d.win) {
                content.extend(self.redacted_box(key, bx, radius, win_a));
            } else if let (Some((tex, serial)), Some(program)) = (d.picture.clone(), self.fx.shaders.as_ref().map(|s| s.backdrop.clone())) {
                let (pw, ph) = d.picture_size;
                let (cw, ch) = (bx[2].min(pw), bx[3].min(ph));
                let ts = tex.size();
                let (kx, ky) = (ts.w as f64 / pw as f64, ts.h as f64 / ph as f64);
                let src = Rectangle::<f64, Buffer>::new(
                    (((pw - cw) / 2.0) as f64 * kx, ((ph - ch) / 2.0) as f64 * ky).into(),
                    (cw as f64 * kx, ch as f64 * ky).into(),
                );
                let dst = [bx[0] + (bx[2] - cw) / 2.0, bx[1] + (bx[3] - ch) / 2.0, cw, ch];
                let prect = phys_rect(dst, self.scale);
                let rr = if self.wm.effects.rounding { (radius as f64 * self.scale) as f32 } else { 0.0 };
                let uniforms = [
                    Uniform::new("geo_size", [prect.size.w as f32, prect.size.h as f32]),
                    Uniform::new("radius", rr),
                    Uniform::new("xform", crop_xform(src, ts)),
                    Uniform::new("tone", [1.0f32, 1.0, 1.0, 0.0]),
                    Uniform::new("noise", 0.0f32),
                    Uniform::new("edge", [0.0f32, 0.0]),
                    Uniform::new("bx", [0.0, 0.0, prect.size.w as f32, prect.size.h as f32]),
                    Uniform::new("taps", taps_for(src, prect, ts)),
                ];
                let slot = self.fx.slot(key + 3);
                slot.picture.update(&tex, serial, src, prect, win_a, Some(&program), &uniforms, false);
                content.push(OutputElement::Texture(slot.picture.clone()));
            }
        }
        // The card's glass tint.
        if let Some(program) = self.fx.shaders.as_ref().map(|s| s.rounded_rect.clone()) {
            let c = [0.13f32, 0.12, 0.15];
            let a = 0.42 * m;
            let slot = self.fx.slot(key + 4);
            slot.tint.update(
                &program,
                logical_area(bx, 0.0),
                1.0,
                &rect_uniforms([c[0] * a, c[1] * a, c[2] * a, a], radius, bx, logical_area(bx, 0.0), self.scale),
            );
            content.push(OutputElement::Pixel(slot.tint.clone()));
        }
        let z = scene::z_of(&self.fx.shadow_cfg, level::CARRIED);
        let mut g = GlassLook::new(key, bx, radius, 1.0, z, 1.0, Glass::Live);
        g.receivers = receivers;
        self.glass_things(vec![g], content, Vec::new());
    }

    /// Item `i`, if it is a compose canvas: its plugin draws it now, from
    /// what the items below it show (canvas_compose). Drawn anew, the
    /// element takes the damage; not drawable, it is left out.
    fn resolve_compose(&mut self, i: usize) {
        if self.composes.is_empty() {
            return;
        }
        let Item::El(el) = &self.items[i] else { return };
        let Some(pos) = self.composes.iter().position(|c| &c.id == el.id()) else { return };
        let c = self.composes.swap_remove(pos);
        let Some(f) = self.compose_fn else { return };
        let below: Vec<&OutputElement> = self.items[..i]
            .iter()
            .filter_map(|it| match it {
                Item::El(e) => Some(e),
                Item::Live { .. } | Item::LiveBloom { .. } => None,
            })
            .collect();
        let t0 = Instant::now();
        let mut trace = blur_trace::scope("canvas", || self.key_name(c.key));
        let fx = &mut *self.fx;
        let slot = fx.slots.entry(c.key).or_default();
        let layer = slot.compose.get_or_insert_with(compose::ComposeLayer::default);
        let done = layer.update(self.renderer, &c.req, self.out_size, &below, self.scale, f, &mut fx.tex_pool);
        trace.outcome(match done {
            Some(true) if layer.backdrop_redone => "backdrop",
            Some(true) => "redrawn",
            Some(false) => "held",
            None => "hidden",
        });
        if let Some(r) = layer.backdrop_region() {
            trace.rect(r);
            if self.boxes {
                fx.blur_boxes.canvases.push(r);
                if done == Some(true) && layer.backdrop_redone {
                    fx.blur_boxes.redone.push(r);
                }
            }
        }
        drop(trace);
        let slot = self.fx.slots.entry(c.key).or_default();
        let layer = slot.compose.get_or_insert_with(compose::ComposeLayer::default);
        let replaced = match done {
            Some(true) => {
                slot.picture.content(layer.generation, &layer.history);
                Some(OutputElement::Texture(slot.picture.clone()))
            }
            Some(false) => None,
            None => Some(OutputElement::Pixel(FxPixel::default())),
        };
        self.fx.effects_time += t0.elapsed();
        if let Some(e) = replaced {
            self.gain = c.gain;
            let e = self.gained(e);
            self.gain = 1.0;
            self.items[i] = Item::El(e);
        }
    }

    /// Replaces each live-glass placeholder with its blur of what's below.
    /// Touching / adjacent live-glass elements are grouped into a unified blur region
    /// so the blur texture is continuous across boundaries with zero visible seam.
    fn resolve_live(&mut self) {
        let shaders = match self.fx.shaders.clone() {
            Some(s) => s,
            None => return,
        };
        let _trace = blur_trace::scope("resolve_live", String::new);

        #[derive(Clone)]
        struct LiveItem {
            idx: usize,
            key: u64,
            rect: Rectangle<i32, Physical>,
            radius: f32,
            alpha: f32,
            shape: Option<Vec<Uniform<'static>>>,
            extent: Option<Rectangle<i32, Physical>>,
            edge: Vec<Uniform<'static>>,
            far: bool,
            tone: [f32; 4],
            blur: f32,
        }

        let live_items: Vec<LiveItem> = self
            .items
            .iter()
            .enumerate()
            .filter_map(|(idx, it)| match it {
                Item::Live { key, rect, radius, alpha, shape, extent, edge, far, tone, blur } => Some(LiveItem {
                    idx,
                    key: *key,
                    rect: *rect,
                    radius: *radius,
                    alpha: *alpha,
                    shape: shape.clone(),
                    extent: *extent,
                    edge: edge.clone(),
                    far: *far,
                    tone: *tone,
                    blur: *blur,
                }),
                _ => None,
            })
            .collect();
        // High glass crops the window picture (resolved after the rest, so
        // the picture holds their live glass already); the rest capture
        // what's under them each.
        let slidebox = self.slidebox_on();
        let (far_items, live_items): (Vec<LiveItem>, Vec<LiveItem>) = live_items.into_iter().partition(|it| slidebox && it.far);
        if !slidebox && self.desktop_end.is_some() {
            // Through the overview: captured afresh after.
            self.fx.windows.invalidate();
            self.fx.fixed.invalidate();
            self.fx.motion.invalidate();
        }

        if !live_items.is_empty() {
            let n = live_items.len();
            let mut parent: Vec<usize> = (0..n).collect();
            fn find(p: &mut [usize], i: usize) -> usize {
                if p[i] != i {
                    p[i] = find(p, p[i]);
                }
                p[i]
            }

            for i in 0..n {
                for j in (i + 1)..n {
                    let pad = 2;
                    let a = live_items[i].rect;
                    let b = live_items[j].rect;
                    let touches = a.loc.x - pad <= b.loc.x + b.size.w
                        && b.loc.x <= a.loc.x + a.size.w + pad
                        && a.loc.y - pad <= b.loc.y + b.size.h
                        && b.loc.y <= a.loc.y + a.size.h + pad;
                    // (One with a blur of its own shares it with nobody.)
                    if touches && live_items[i].blur >= 1.0 && live_items[j].blur >= 1.0 {
                        let pi = find(&mut parent, i);
                        let pj = find(&mut parent, j);
                        if pi != pj {
                            parent[pi] = pj;
                        }
                    }
                }
            }

            let mut groups: HashMap<usize, Vec<usize>> = HashMap::new();
            for i in 0..n {
                let root = find(&mut parent, i);
                groups.entry(root).or_default().push(i);
            }

            for members in groups.values() {
                let t0 = Instant::now();
                let min_idx = members.iter().map(|&m| live_items[m].idx).min().unwrap();
                let fading_backdrop_ids: HashSet<_> = members
                    .iter()
                    .filter_map(|&m| self.fx.slots.get(&live_items[m].key))
                    // Its own shadow too: it falls round the glass, and
                    // captured, its every animated frame (a reveal, a z or
                    // alpha change) redid the blur of the glass casting it.
                    // Its room too (glass_room, zoomed out): drawn under it,
                    // captured it would come back over its own picture.
                    .flat_map(|s| [s.backdrop.id().clone(), s.backdrop_far.id().clone(), s.backdrop_room.id().clone(), s.shadow.id().clone()])
                    .collect();
                let wall_id = self.fx.wall_elements.get(&self.fx.cur_output).map(|e| e.id().clone());
                let desktop_els = &self.fx.desktop_elements;
                // Its own blur is of the desktop too: nothing else is drawn under it.
                let own = live_items[members[0]].blur;
                // Zoomed out, the live part is what's above the desktop: the
                // desktop range (the plugin's backdrop nodes, under the
                // wallpaper, too) is drawn under the glass already, by its
                // room and the zoomed picture (glass_room).
                let desk_cut = if self.desktop_zoomed() { self.desktop_end.unwrap_or(0).min(min_idx) } else { 0 };
                let below: Vec<&OutputElement> = self.items[desk_cut..min_idx]
                    .iter()
                    .filter_map(|it| match it {
                        Item::El(e) if !fading_backdrop_ids.contains(e.id())
                            && (own < 1.0 || (Some(e.id()) != wall_id.as_ref() && !desktop_els.contains(e.id()))) => Some(e),
                        _ => None,
                    })
                    .collect();

                let serial = self.fx.serial + 1;
                let passes = self.fx.blur_cfg.passes;
                let radius_px = self.fx.blur_cfg.radius * own;
                let noise = self.fx.blur_cfg.noise;
                let scale = self.scale;
                let out_size = self.out_size;

                let (group_key, union_rect, group_extent) = if members.len() == 1 {
                    let it = &live_items[members[0]];
                    (it.key, it.rect, it.extent)
                } else {
                    let mut u_rect = live_items[members[0]].rect;
                    let mut has_extent = false;
                    let mut u_extent = u_rect;
                    let mut min_key = live_items[members[0]].key;
                    for &m in members {
                        let it = &live_items[m];
                        u_rect = u_rect.merge(it.rect);
                        min_key = min_key.min(it.key);
                        if let Some(ext) = it.extent {
                            if !has_extent {
                                u_extent = ext;
                                has_extent = true;
                            } else {
                                u_extent = u_extent.merge(ext);
                            }
                        }
                    }
                    let g_ext = if has_extent { Some(u_extent) } else { None };
                    let g_key = min_key ^ 0x6772_6f75_705f_6c69; // "group_li"
                    (g_key, u_rect, g_ext)
                };

                self.fx.used.insert(group_key);
                let trace = blur_trace::scope("live glass", || members.iter().map(|&m| self.key_name(live_items[m].key)).collect::<Vec<_>>().join(", "));
                let fx = &mut *self.fx;
                let slot = fx.slots.entry(group_key).or_default();
                let live = slot.live.get_or_insert_with(blur::LiveBlur::default);
                let result = live.update(
                    self.renderer,
                    &shaders,
                    union_rect,
                    out_size,
                    &below,
                    scale,
                    passes,
                    radius_px,
                    serial,
                    group_extent,
                    &mut fx.tex_pool,
                );
                if result.is_some_and(|fresh| fresh) {
                    fx.serial = serial;
                }
                drop(trace);
                if self.boxes {
                    if let Some((_, _, region)) = live.region() {
                        fx.blur_boxes.live.push(region);
                        if result == Some(true) {
                            fx.blur_boxes.redone.push(region);
                        }
                    }
                }

                let live_ref = live.view();
                self.fx.effects_time += t0.elapsed();

                for &m in members {
                    let it = &live_items[m];
                    self.fx.used.insert(it.key);
                    let element = result.and_then(|_| {
                        let (tex, tex_serial, src) = live_ref.crop_for(it.rect)?;
                        let ts = tex.size();
                        let program = if it.shape.is_some() { &shaders.shaped.glass } else { &shaders.glass };
                        let mut uniforms = vec![
                            Uniform::new("geo_size", [it.rect.size.w as f32, it.rect.size.h as f32]),
                            Uniform::new("radius", it.radius),
                            Uniform::new("xform", crop_xform(src, ts)),
                            Uniform::new("tone", it.tone),
                            Uniform::new("noise", noise),
                            Uniform::new("edge", [0.0f32, 0.0]),
                        ];
                        uniforms.extend(it.shape.clone().unwrap_or_default());
                        uniforms.extend(it.edge.clone());
                        let item_slot = self.fx.slots.entry(it.key).or_default();
                        if members.len() > 1 {
                            item_slot.live = Some(live_ref.view());
                        }
                        item_slot.backdrop_live.update(&tex, tex_serial, src, it.rect, it.alpha, Some(program), &uniforms, false);
                        Some(OutputElement::Texture(item_slot.backdrop_live.clone()))
                    });

                    self.items[it.idx] = match element {
                        Some(e) => Item::El(e),
                        None => Item::El(OutputElement::Pixel(FxPixel::default())),
                    };
                }
            }
        }

        let mut far_windows_ok = false;
        let mut far_fixed_ok = false;
        let mut far_motion_ok = false;
        let mut motion_bounds: Vec<Rectangle<i32, Physical>> = Vec::new();
        // The glass of what is in flight itself (by key: the items move below).
        let in_flight: HashSet<u64> = self
            .motion
            .iter()
            .filter_map(|&i| match self.items.get(i) {
                Some(Item::Live { key, .. } | Item::LiveBloom { key, .. }) => Some(*key),
                _ => None,
            })
            .collect();
        let mut win_bounds: Vec<Rectangle<i32, Physical>> = Vec::new();
        let mut fix_bounds: Vec<Rectangle<i32, Physical>> = Vec::new();
        let blur_pad = {
            let sigma = (self.fx.blur_cfg.radius * (1u32 << self.fx.blur_cfg.passes.clamp(1, 6)) as f32 * 0.25).max(0.1);
            (sigma * 6.0).ceil() as i32 + 4
        };
        if !far_items.is_empty() {
            let t0 = Instant::now();
            let trace = blur_trace::scope("slidebox", || far_items.iter().map(|it| self.key_name(it.key)).collect::<Vec<_>>().join(", "));
            let backdrops = backdrop_ids(&self.fx.slots);
            let elements = windows_layer(&self.items, &backdrops, self.desktop_end, self.ui_start, &self.fixed, &self.unseen, false);
            let fixed_els = windows_layer(&self.items, &backdrops, self.desktop_end, self.ui_start, &self.fixed, &self.unseen, true);
            let sc = Scale::from(self.scale);
            win_bounds = elements.iter().map(|e| e.geometry(sc)).collect();
            fix_bounds = fixed_els.iter().map(|e| e.geometry(sc)).collect();
            let motion_els: Vec<&OutputElement> = self.stand_ins.iter().collect();
            motion_bounds = motion_els.iter().map(|e| e.geometry(sc)).collect();
            let origin = self.camera_origin();
            let coverage = self.slidebox_coverage();
            // Only what the picture can hold: a glass reaching past the
            // coverage (a rim a pixel off the screen's edge, a card parked
            // below it) would otherwise never be "inside", and every frame
            // would redo the whole picture without ever satisfying it.
            let needed: Vec<Rectangle<i32, Physical>> = far_items.iter().filter_map(|it| it.extent.unwrap_or(it.rect).intersection(coverage)).collect();
            let serial = self.fx.serial + 1;
            let (passes, radius) = (self.fx.blur_cfg.passes, self.fx.blur_cfg.radius);
            let fx = &mut *self.fx;
            let result = fx.windows.update(
                self.renderer,
                &shaders,
                &elements,
                &fx.windows_damage,
                origin,
                coverage,
                self.scale,
                passes,
                radius,
                serial,
                &needed,
                &mut fx.tex_pool,
            );
            if result == Some(true) {
                self.fx.serial = serial;
                tracing::debug!(target: "liveblur", "window picture for {:?}", far_items.iter().map(|it| (it.key, it.rect, it.extent)).collect::<Vec<_>>());
            }
            far_windows_ok = result.is_some();
            // The screen-fixed part (a dock layer), in screen space: the
            // same blur, redone only where it commits under a glass, never
            // for a slide. Laid over the camera picture's crop (the blur of
            // a stack taken as the stack of the blurs: exact wherever either
            // is solid or clear over the blur's reach).
            let screen = Rectangle::<i32, Physical>::from_size(self.out_size);
            let zero = Point::<f64, Physical>::from((0.0, 0.0));
            let fixed_result = if fixed_els.is_empty() {
                None
            } else {
                let _t = blur_trace::scope("fixed layers", String::new);
                let serial = self.fx.serial + 1;
                let fx = &mut *self.fx;
                let r = fx.fixed.update(
                    self.renderer,
                    &shaders,
                    &fixed_els,
                    &fx.fixed_damage,
                    zero,
                    screen,
                    self.scale,
                    passes,
                    radius,
                    serial,
                    &needed,
                    &mut fx.tex_pool,
                );
                if r == Some(true) {
                    self.fx.serial = serial;
                }
                r
            };
            far_fixed_ok = fixed_result.is_some();
            // The stand-ins of what is in flight on top: laid together, blurred already.
            let motion_result = if motion_els.is_empty() {
                None
            } else {
                let _t = blur_trace::scope("in flight", String::new);
                let serial = self.fx.serial + 1;
                let fx = &mut *self.fx;
                let r = fx.motion.update(
                    self.renderer,
                    &shaders,
                    &motion_els,
                    &fx.motion_damage,
                    zero,
                    screen,
                    self.scale,
                    passes,
                    radius,
                    serial,
                    &needed,
                    &mut fx.tex_pool,
                );
                if r == Some(true) {
                    self.fx.serial = serial;
                }
                r
            };
            far_motion_ok = motion_result.is_some();
            drop(trace);
            if self.boxes {
                let b = &mut self.fx.blur_boxes;
                b.coverage = Some(coverage);
                b.needed.extend(needed.iter().copied());
                // A redo blurs the whole picture: all of it on screen flashes.
                if result == Some(true) {
                    b.redone.extend(coverage.intersection(screen));
                }
                if fixed_result == Some(true) || motion_result == Some(true) {
                    b.redone.push(screen);
                }
            }
            self.fx.effects_time += t0.elapsed();
            let noise = self.fx.blur_cfg.noise;
            // Each glass's fixed layer and what flies over it, put in right
            // above its crop once every glass is placed (inserting moves the items after it).
            let mut over: Vec<(usize, OutputElement)> = Vec::new();
            for it in &far_items {
                self.fx.used.insert(it.key);
                // How far a change under it shows: its lens's.
                let reach = it.edge.iter().find_map(|u| match (&*u.name, &u.value) {
                    ("lens", UniformValue::_4f(band, bend, ..)) => Some(band.max(*bend)),
                    _ => None,
                });
                let reach = reach.unwrap_or(0.0).ceil() as i32 + 2;
                let element = result.and_then(|_| {
                    let (tex, tex_serial, src) = self.fx.windows.crop(it.rect, origin)?;
                    let ts = tex.size();
                    let program = if it.shape.is_some() { &shaders.shaped.glass } else { &shaders.glass };
                    let mut uniforms = vec![
                        Uniform::new("geo_size", [it.rect.size.w as f32, it.rect.size.h as f32]),
                        Uniform::new("radius", it.radius),
                        Uniform::new("xform", crop_xform(src, ts)),
                        Uniform::new("tone", it.tone),
                        Uniform::new("noise", noise),
                        Uniform::new("edge", [0.0f32, 0.0]),
                    ];
                    uniforms.extend(it.shape.clone().unwrap_or_default());
                    uniforms.extend(it.edge.clone());
                    let slot = self.fx.slots.entry(it.key).or_default();
                    slot.live = None;
                    slot.backdrop_live.update_patched(&tex, tex_serial, src, it.rect, it.alpha, Some(program), &uniforms, None, reach);
                    let layers = [
                        (fixed_result.is_some(), &self.fx.fixed, &mut slot.backdrop_fixed),
                        (motion_result.is_some() && !in_flight.contains(&it.key), &self.fx.motion, &mut slot.backdrop_motion),
                    ];
                    for (on, picture, backdrop) in layers {
                        let Some((tex, serial, src)) = picture.crop(it.rect, zero).filter(|_| on) else { continue };
                        let mut u = uniforms.clone();
                        if let Some(x) = u.iter_mut().find(|u| u.name == "xform") {
                            *x = Uniform::new("xform", crop_xform(src, tex.size()));
                        }
                        backdrop.update_patched(&tex, serial, src, it.rect, it.alpha, Some(program), &u, None, reach);
                        over.push((it.idx, OutputElement::Texture(backdrop.clone())));
                    }
                    Some(OutputElement::Texture(slot.backdrop_live.clone()))
                });
                // Nothing in the windows layer: the far desktop alone shows.
                self.items[it.idx] = Item::El(element.unwrap_or_else(|| OutputElement::Pixel(FxPixel::default())));
            }
            // Last first: of one glass's two, the later pushed ends up on top.
            over.reverse();
            over.sort_by_key(|(i, _)| std::cmp::Reverse(*i));
            for (i, e) in over {
                self.items.insert(i + 1, Item::El(e));
            }
        }

        let slidebox = self.slidebox_on();
        let origin = self.camera_origin();
        let zero = Point::<f64, Physical>::from((0.0, 0.0));
        // Batch all `slidebox && far` LiveBlooms that overlap windows/fixed into
        // one shared half-res FBO pass per `(desktop, in flight)` key instead of one
        // bind+render+finish per glass node.
        let mut batched_far_bloom: HashMap<(bool, bool), (GlesTexture, u64)> = HashMap::new();
        if slidebox {
            let mut groups: HashMap<(bool, bool), (bool, bool, bool, Vec<Rectangle<i32, Physical>>, Vec<String>)> = HashMap::new();
            let half_w = (self.out_size.w / 2).max(1);
            let half_h = (self.out_size.h / 2).max(1);
            for it in &self.items {
                let Item::LiveBloom { key, desktop, far, area, .. } = it else { continue };
                if !*far {
                    continue;
                }
                let padded_area = Rectangle::new(
                    (area.loc.x - blur_pad, area.loc.y - blur_pad).into(),
                    (area.size.w + 2 * blur_pad, area.size.h + 2 * blur_pad).into(),
                );
                let has_win = far_windows_ok && win_bounds.iter().any(|r| r.intersection(padded_area).is_some());
                let has_fix = far_fixed_ok && fix_bounds.iter().any(|r| r.intersection(padded_area).is_some());
                let flying = in_flight.contains(key);
                let has_motion = far_motion_ok && !flying && motion_bounds.iter().any(|r| r.intersection(padded_area).is_some());
                if !has_win && !has_fix && !has_motion {
                    continue;
                }
                let x0 = (area.loc.x / 2).max(0);
                let y0 = (area.loc.y / 2).max(0);
                let x1 = ((area.loc.x + area.size.w + 1) / 2).min(half_w);
                let y1 = ((area.loc.y + area.size.h + 1) / 2).min(half_h);
                let dst = Rectangle::<i32, Physical>::new((x0, y0).into(), ((x1 - x0).max(1), (y1 - y0).max(1)).into());
                let g = groups.entry((*desktop, flying)).or_insert_with(|| (false, false, false, Vec::new(), Vec::new()));
                g.0 |= has_win;
                g.1 |= has_fix;
                g.2 |= has_motion;
                g.3.push(dst);
                g.4.push(self.key_name(*key));
            }
            if !groups.is_empty() {
                let old: Vec<_> = self.fx.far_bloom_shared.keys().filter(|k| !groups.contains_key(k)).copied().collect();
                for k in old {
                    if let Some((t, ..)) = self.fx.far_bloom_shared.remove(&k) {
                        self.fx.tex_pool.release(t);
                    }
                }
            }
            let screen = Rectangle::<i32, Physical>::from_size(self.out_size);
            let need = Size::<i32, Buffer>::from((half_w, half_h));
            let screen_dst = Rectangle::<i32, Physical>::from_size((half_w, half_h).into());
            for ((desktop, flying), (any_win, any_fix, any_motion, dsts, names)) in groups {
                let pic_opt = self.fx.picture(desktop, true).map(|(tex, serial, _)| {
                    let ts = tex.size();
                    let (fx_, fy_) = (ts.w as f64 / self.out_size.w.max(1) as f64, ts.h as f64 / self.out_size.h.max(1) as f64);
                    let (p, _) = self.desktop_crop(screen);
                    let src = Rectangle::<f64, Buffer>::new((p[0] * fx_, p[1] * fy_).into(), (p[2] * fx_, p[3] * fy_).into());
                    (tex, serial, src)
                });
                let win_opt = if any_win { self.fx.windows.crop(screen, origin) } else { None };
                let fix_opt = if any_fix { self.fx.fixed.crop(screen, zero) } else { None };
                let motion_opt = if any_motion { self.fx.motion.crop(screen, zero) } else { None };
                let pser = pic_opt.as_ref().map_or(0, |x| x.1);
                let wser = win_opt.as_ref().map_or(0, |x| x.1);
                let fser = fix_opt.as_ref().map_or(0, |x| x.1);
                let mser = motion_opt.as_ref().map_or(0, |x| x.1);
                let cam = if win_opt.is_some() {
                    (origin.x.round() as i64 as u64).rotate_left(7) ^ (origin.y.round() as i64 as u64).rotate_left(23)
                } else {
                    0
                };
                let combo_serial = pser ^ wser.rotate_left(17) ^ fser.rotate_left(33) ^ mser.rotate_left(49) ^ cam;
                let mut fb_trace = blur_trace::scope("far_bloom", || names.join(", "));
                fb_trace.rect(screen);
                let hit = self.fx.far_bloom_shared.get(&(desktop, flying)).and_then(|(t, ser, sz, drawn)| {
                    if *ser == combo_serial
                        && *sz == self.out_size
                        && dsts.iter().all(|d| drawn.iter().any(|r| r.contains_rect(*d)))
                    {
                        Some(t.clone())
                    } else {
                        None
                    }
                });
                if let Some(t) = hit {
                    fb_trace.outcome("hit");
                    blur_trace::cache_hit("far_bloom");
                    batched_far_bloom.insert((desktop, flying), (t, combo_serial));
                } else {
                    blur_trace::cache_miss("far_bloom");
                    let bucket_need = blur::bucket(need);
                    let existing = self.fx.far_bloom_shared.remove(&(desktop, flying)).and_then(|(t, _, _, _)| {
                        let ts = t.size();
                        if ts.w >= need.w && ts.h >= need.h && ts == bucket_need {
                            Some(t)
                        } else {
                            self.fx.tex_pool.release(t);
                            None
                        }
                    });
                    let tex_opt = existing.or_else(|| self.fx.tex_pool.acquire(self.renderer, bucket_need));
                    if let Some(mut target) = tex_opt {
                        let target_size = Size::<i32, Physical>::from((target.size().w, target.size().h));
                        let drawn = (|| -> Option<()> {
                            let mut fb = self.renderer.bind(&mut target).ok()?;
                            let mut frame = self.renderer.render(&mut fb, target_size, Transform::Normal).ok()?;
                            frame.clear(Color32F::TRANSPARENT, &dsts).ok()?;
                            if let Some((ptex, _, psrc)) = &pic_opt {
                                frame.render_texture_from_to(ptex, *psrc, screen_dst, &dsts, &[], Transform::Normal, 1.0, None, &[]).ok()?;
                            }
                            if let Some((wtex, _, wsrc)) = &win_opt {
                                frame.render_texture_from_to(wtex, *wsrc, screen_dst, &dsts, &[], Transform::Normal, 1.0, None, &[]).ok()?;
                            }
                            if let Some((ftex, _, fsrc)) = &fix_opt {
                                frame.render_texture_from_to(ftex, *fsrc, screen_dst, &dsts, &[], Transform::Normal, 1.0, None, &[]).ok()?;
                            }
                            if let Some((mtex, _, msrc)) = &motion_opt {
                                frame.render_texture_from_to(mtex, *msrc, screen_dst, &dsts, &[], Transform::Normal, 1.0, None, &[]).ok()?;
                            }
                            let _ = frame.finish().ok()?;
                            Some(())
                        })();
                        if drawn.is_some() {
                            fb_trace.outcome("baked");
                            self.fx.far_bloom_shared.insert((desktop, flying), (target.clone(), combo_serial, self.out_size, dsts));
                            batched_far_bloom.insert((desktop, flying), (target, combo_serial));
                        } else {
                            fb_trace.outcome("failed");
                            self.fx.tex_pool.release(target);
                        }
                    } else {
                        fb_trace.outcome("failed");
                    }
                }
            }
        }
        for idx in 0..self.items.len() {
            if !matches!(self.items[idx], Item::LiveBloom { .. }) {
                continue;
            }
            let Item::LiveBloom { key, desktop, far, area, alpha, program, mut uniforms, hole, cast_reach } =
                std::mem::replace(&mut self.items[idx], Item::El(OutputElement::Pixel(FxPixel::default())))
            else {
                continue;
            };
            let resolved = if slidebox && far {
                if let Some((tex, combo_serial)) = batched_far_bloom.get(&(desktop, in_flight.contains(&key))) {
                    let src = Rectangle::<f64, Buffer>::new(
                        (area.loc.x as f64 * 0.5, area.loc.y as f64 * 0.5).into(),
                        (area.size.w as f64 * 0.5, area.size.h as f64 * 0.5).into(),
                    );
                    Some((tex.clone(), *combo_serial, src))
                } else {
                    self.fx.picture(desktop, far).map(|(tex, serial, _)| {
                        let ts = tex.size();
                        let (fx_, fy_) = (ts.w as f64 / self.out_size.w.max(1) as f64, ts.h as f64 / self.out_size.h.max(1) as f64);
                        let (p, _) = self.desktop_crop(area);
                        let src = Rectangle::<f64, Buffer>::new((p[0] * fx_, p[1] * fy_).into(), (p[2] * fx_, p[3] * fy_).into());
                        (tex, serial, src)
                    })
                }
            } else {
                let live_crop = self.fx.slots.get(&key).and_then(|s| s.live.as_ref()).and_then(|l| l.crop_for(area));
                if let Some((tex, serial, src)) = live_crop {
                    Some((tex, serial, src))
                } else {
                    self.fx.picture(desktop, far).map(|(tex, serial, _)| {
                        let ts = tex.size();
                        let (fx_, fy_) = (ts.w as f64 / self.out_size.w.max(1) as f64, ts.h as f64 / self.out_size.h.max(1) as f64);
                        let (pic, _) = self.desktop_crop(area);
                        let src = Rectangle::<f64, Buffer>::new((pic[0] * fx_, pic[1] * fy_).into(), (pic[2] * fx_, pic[3] * fy_).into());
                        (tex, serial, src)
                    })
                }
            };
            if let Some((tex, serial, src)) = resolved {
                let xf = crop_xform(src, tex.size());
                if let Some(u) = uniforms.iter_mut().find(|u| u.name == "xform") {
                    *u = Uniform::new("xform", xf);
                }
                let slot = self.fx.slot(key);
                slot.rim.set_hole(hole);
                slot.rim.update_hinted(&tex, serial, src, area, alpha, Some(&program), &uniforms, false, cast_hints!(cast_reach));
                self.items[idx] = Item::El(OutputElement::Texture(slot.rim.clone()));
            }
        }

        for i in 0..self.items.len() {
            match &self.items[i] {
                Item::El(_) => self.resolve_compose(i),
                Item::Live { .. } | Item::LiveBloom { .. } => {}
            }
        }
    }

    /// The windows layer's damage this frame, once on the primary output
    /// (before the live blurs: the window picture reads it).
    fn track_windows(&mut self) {
        let mut trace = blur_trace::scope("track_windows", String::new);
        let needed = self.fx.damage_overlay.on()
            || (self.wm.effects.blur
                && self.slidebox_on()
                && self.items.iter().any(|it| matches!(it, Item::Live { far: true, .. })));
        if self.desktop_end.is_none() || !needed {
            trace.outcome("skipped");
            blur_trace::cache_hit("track_windows");
            self.fx.windows_damage.lost();
            self.fx.fixed_damage.lost();
            self.fx.motion_damage.lost();
            return;
        }
        trace.outcome("tracked");
        blur_trace::cache_miss("track_windows");
        let origin = self.camera_origin();
        let backdrops = backdrop_ids(&self.fx.slots);
        let elements = windows_layer(&self.items, &backdrops, self.desktop_end, self.ui_start, &self.fixed, &self.unseen, false);
        self.fx.windows_damage.track(&elements, origin, self.scale);
        // The fixed part in screen space: a slide moves none of it.
        let fixed = windows_layer(&self.items, &backdrops, self.desktop_end, self.ui_start, &self.fixed, &self.unseen, true);
        self.fx.fixed_damage.track(&fixed, Point::from((0.0, 0.0)), self.scale);
        let motion: Vec<&OutputElement> = self.stand_ins.iter().collect();
        self.fx.motion_damage.track(&motion, Point::from((0.0, 0.0)), self.scale);
    }

    /// The tracker's overlay (Settings > Experiments), above everything
    /// but the cursor.
    fn damage_overlay(&mut self) {
        if !self.fx.damage_overlay.on() {
            return;
        }
        let Some(shaders) = self.fx.shaders.clone() else { return };
        let origin = self.camera_origin();
        let screen = Rectangle::<i32, Physical>::from_size(self.out_size);
        let fx = &mut *self.fx;
        let (els, fading) = fx.damage_overlay.elements(&shaders, &fx.windows_damage, &fx.blur_boxes, origin, self.scale, screen);
        if fading {
            self.fx.fading = true;
        }
        self.items.extend(els.into_iter().map(Item::El));
    }

    /// Whom a slot key is for, in a blur trace (group keys and keys not
    /// in this frame's scene by number).
    fn key_name(&self, key: u64) -> String {
        if let Some(n) = self.names.get(&key) {
            return n.clone();
        }
        // A glass box's look (GlassLook::box_looks): its item's name.
        let b = (key >> 40) & 0xff;
        if (0x10..0x20).contains(&b) {
            if let Some(n) = self.names.get(&(key ^ (b << 40))) {
                return format!("{n} box {}", b - 0x10);
            }
        }
        format!("key {key:#x}")
    }

    /// High live glass reads the window picture: on the primary output
    /// (where the desktop picture is made), at zoom 1, the desktop at rest.
    fn slidebox_on(&self) -> bool {
        self.desktop_end.is_some() && !self.desktop_zoomed() && self.wm.zoom() >= 0.999 && fx_slidebox()
    }

    /// The camera's origin on screen (physical): workspace 0's corner. A
    /// workspace switch moves it and every window with it.
    fn camera_origin(&self) -> Point<f64, Physical> {
        let r = self.wm.to_screen(0, [0.0, 0.0, 0.0, 0.0]);
        Point::from((r[0] as f64 * self.scale, r[1] as f64 * self.scale))
    }

    /// What the window picture covers (screen, physical): the screen and
    /// every workspace on it (both, through a switch), within a screen of
    /// the screen each way.
    fn slidebox_coverage(&self) -> Rectangle<i32, Physical> {
        let (w, h) = (self.wm.output.size.w as f32, self.wm.output.size.h as f32);
        let screen = Rectangle::<i32, Physical>::from_size(self.out_size);
        // Each workspace rounded where it sits relative to workspace 0's
        // corner (fixed while the camera only moves), placed at the same
        // rounded origin the picture counts from: rounded from its screen
        // place instead, at a fractional scale a workspace came out a
        // pixel taller or shifted as the camera moved, the coverage no
        // longer held, and the whole picture was redone mid-slide. A
        // workspace showing less than a pixel (a spring's overshoot) isn't
        // taken in either.
        let o0 = self.wm.to_screen(0, [0.0, 0.0, 0.0, 0.0]);
        let origin = self.camera_origin();
        let o = Point::<i32, Physical>::from((origin.x.round() as i32, origin.y.round() as i32));
        let mut cov: Option<Rectangle<i32, Physical>> = None;
        for ws in self.wm.visible_workspaces() {
            let r = self.wm.to_screen(ws, [0.0, 0.0, w, h]);
            // Snapped first: a workspace a half pixel off (1003 logical px
            // at 1.5) would round either way with the float noise.
            let snap = |v: f32| (v * 1000.0).round() / 1000.0;
            let rel = phys_rect([snap(r[0] - o0[0]), snap(r[1] - o0[1]), snap(r[2]), snap(r[3])], self.scale);
            let r = Rectangle::new(rel.loc + o, rel.size);
            if r.intersection(screen).is_some_and(|v| v.size.w > 0 && v.size.h > 0) {
                cov = Some(cov.map_or(r, |c| c.merge(r)));
            }
        }
        cov.unwrap_or(screen)
    }
}

/// The windows layer alone (`items[desktop_end..ui_start]`), bottom first,
/// alpha-blended: no window's glass backdrop (a crop of the desktop
/// picture, or of a live blur over it). Baked in, that desktop would ride
/// the window through a slide (the window picture is kept in camera space)
/// and jump back into line only when something else redid the picture.
/// Left out, the far desktop under the picture shows through the window's
/// translucent parts and stays put. Live entries not resolved yet are left
/// out (in the layer they are windows' glass backdrops too).
fn backdrop_ids(slots: &HashMap<u64, Slot>) -> HashSet<smithay::backend::renderer::element::Id> {
    slots
        .values()
        .flat_map(|s| [s.backdrop.id().clone(), s.backdrop_far.id().clone(), s.backdrop_live.id().clone(), s.backdrop_fixed.id().clone(), s.backdrop_motion.id().clone(), s.backdrop_room.id().clone()])
        .collect()
}

fn windows_layer<'a>(
    items: &'a [Item],
    backdrops: &HashSet<smithay::backend::renderer::element::Id>,
    desktop_end: Option<usize>,
    ui_start: Option<usize>,
    fixed: &HashSet<usize>,
    unseen: &HashSet<usize>,
    want_fixed: bool,
) -> Vec<&'a OutputElement> {
    let Some(lo) = desktop_end else { return Vec::new() };
    let hi = ui_start.unwrap_or(items.len()).min(items.len());
    let lo = lo.min(hi);
    items[lo..hi]
        .iter()
        .enumerate()
        .filter_map(|(k, it)| match it {
            Item::El(e) if fixed.contains(&(lo + k)) == want_fixed && !unseen.contains(&(lo + k)) && !backdrops.contains(e.id()) => Some(e),
            _ => None,
        })
        .collect()
}

/// How the bars' glass sees an entry (host glass_view).
fn glass_view(wm: &Wm, e: &Entry) -> scene::GlassView {
    match &e.what {
        What::Node(id) => wm.nodes.get(id).map_or(scene::GlassView::Seen, |n| n.glass_view),
        What::Window(id) => {
            let sid = wm.get(*id).map(|w| w.toplevel().wl_surface().id());
            sid.and_then(|s| wm.items.get(&s)).map_or(scene::GlassView::Seen, |p| p.glass_view)
        }
        _ => scene::GlassView::Seen,
    }
}

/// Whether an entry stays put on screen through a slide (a layer, a
/// screen- or camera-space node, a screen-fixed window) rather than riding
/// the workspace strip.
fn screen_fixed(wm: &Wm, e: &Entry) -> bool {
    let surface_fixed = |sid: &smithay::reexports::wayland_server::backend::ObjectId| {
        if let Some(w) = wm.wins.iter().find(|w| &w.toplevel().wl_surface().id() == sid) {
            return w.screen_fixed;
        }
        !matches!(wm.items.get(sid).and_then(|p| p.space), Some(scene::Space::Workspace(_)))
    };
    match &e.what {
        What::Window(id) => wm.get(*id).is_some_and(|w| w.screen_fixed),
        What::Layer { surface, .. } => surface_fixed(&surface.wl_surface().id()),
        What::ClosingLayer(_) | What::DragCard => true,
        What::Node(id) => match wm.nodes.get(id) {
            Some(n) => match &n.attach {
                Some(sid) => surface_fixed(sid),
                None => !matches!(n.space, scene::Space::Workspace(_)),
            },
            None => false,
        },
        What::Closing(_) | What::Phantoms | What::Lock(_) | What::ImPopup(_) => false,
    }
}

fn hsv(h: f32, s: f32, v: f32) -> [f32; 3] {
    let i = (h * 6.0).floor();
    let f = h * 6.0 - i;
    let (p, q, t) = (v * (1.0 - s), v * (1.0 - f * s), v * (1.0 - (1.0 - f) * s));
    match i as i32 % 6 {
        0 => [v, t, p],
        1 => [q, v, p],
        2 => [p, v, t],
        3 => [p, q, v],
        4 => [t, p, v],
        _ => [v, p, q],
    }
}

/// Receivers one shadow can tell apart (the shader's recv0..3).
const MAX_RECEIVERS: usize = 4;
/// Things at a caster's height or above its shadow is cut out of.
const MAX_PEERS: usize = 8;
const PEER_NAMES: [&str; MAX_PEERS] = ["peer0", "peer1", "peer2", "peer3", "peer4", "peer5", "peer6", "peer7"];

/// How far past its caster a shadow at height `z` reaches.
fn shadow_margin(cfg: &ShadowConfig, z: f32, zoom: f32) -> f32 {
    let drop = shadow::cast(cfg, z, 0.0, 1.0, zoom);
    let ao = shadow::occlude(cfg, z, 0.0, 1.0, zoom);
    drop.blur_px.max(ao.blur_px) * 1.6 + drop.offset_y.abs()
}

/// The effect slot key of an entry: the window id, or the surface's.
fn entry_key(wm: &Wm, e: &Entry) -> u64 {
    match &e.what {
        What::Window(id) => *id,
        What::Layer { surface, .. } => layer_key(surface.wl_surface()),
        What::Closing(i) => wm.closing.get(*i).map(|c| c.fx_key).unwrap_or(0),
        What::ClosingLayer(i) => wm.closing_layers.get(*i).map(|c| c.fx_key).unwrap_or(0),
        What::Phantoms => 1 << 53,
        What::DragCard => 1 << 54,
        What::Lock(s) | What::ImPopup(s) => layer_key(s),
        What::Node(id) => (1 << 55) + *id,
    }
}

/// Whom an entry is for, in a blur trace: a window's app id, a layer's
/// namespace, a node's id and kind.
fn entry_name(wm: &Wm, e: &Entry) -> String {
    match &e.what {
        What::Window(id) => match wm.wins.iter().find(|w| w.id == *id) {
            Some(w) if !w.app_id.is_empty() => format!("window {}", w.app_id),
            _ => format!("window {id}"),
        },
        What::Layer { surface, .. } => format!("layer {}", surface.namespace()),
        What::Closing(_) => "closing window".into(),
        What::ClosingLayer(_) => "closing layer".into(),
        What::Phantoms => "drag phantoms".into(),
        What::DragCard => "drag card".into(),
        What::Lock(_) => "lock".into(),
        What::ImPopup(_) => "input popup".into(),
        What::Node(id) => match wm.nodes.get(id) {
            Some(n) => format!("node {id} (kind {})", n.kind),
            None => format!("node {id}"),
        },
    }
}

/// Whether the blur boxes overlay wants this frame's boxes.
fn fx_boxes_on(fx: &Fx) -> bool {
    fx.damage_overlay.boxes
}

pub fn layer_key(surface: &WlSurface) -> u64 {
    (1u64 << 48) + surface.id().protocol_id() as u64
}

/// Builds one output's frame, front-most element first.
pub fn compose(renderer: &mut GlesRenderer, fx: &mut Fx, wm: &Wm, cursors: &mut crate::cursor::Cursors, input: FrameInput<'_>) -> Vec<OutputElement> {
    let scale = input.output.current_scale().fractional_scale();
    let out_size = input
        .output
        .current_mode()
        .map(|m| input.output.current_transform().transform_size(m.size))
        .unwrap_or_default();
    if input.cursor_only {
        if let Some(frame) = cursor_frame(renderer, fx, wm, cursors, &input, scale, out_size) {
            return frame;
        }
    }
    fx.begin_frame(&input.output.name());
    if fx.shaders.is_none() {
        fx.init(renderer);
    }
    fx.ensure_wallpaper(renderer, out_size);

    let boxes = input.primary && fx_boxes_on(fx);
    let last_clips = fx.clips.remove(&input.output.name()).unwrap_or_default();
    let last_gains = fx.gains.remove(&input.output.name()).unwrap_or_default();
    let u_buf = std::mem::take(&mut fx.uniform_scratch);
    let scene = {
        let _t = blur_trace::scope("scene::build", || input.output.name());
        scene::build(wm, &fx.shadow_cfg, input.output, input.primary)
    };
    let cache_key = (input.output.name(), input.primary);
    let mut sc_trace = blur_trace::scope("scene_cache", || input.output.name());
    let cache_hit = fx.scene_cache.get(&cache_key).is_some_and(|c| {
        c.scene == scene
            && c.shadow_cfg == fx.shadow_cfg
            && c.bloom_px == wm.tuning.bloom_px
            && c.out_size == (out_size.w, out_size.h)
            && c.scale == scale
    });
    sc_trace.outcome(if cache_hit { "hit" } else { "miss" });
    if cache_hit {
        blur_trace::cache_hit("scene_cache");
    } else {
        blur_trace::cache_miss("scene_cache");
    }
    drop(sc_trace);
    let cached_looks = if cache_hit {
        fx.scene_cache.remove(&cache_key).map(|c| c.looks)
    } else {
        None
    };
    let new_looks = if cache_hit { Vec::new() } else { vec![Vec::new(); scene.len()] };
    // An extra output: its own wallpaper pictures for its frame.
    let extra = !input.primary;
    if extra {
        let (mut wp, mut dp) = fx.extra_pictures.remove(&input.output.name()).unwrap_or_default();
        std::mem::swap(&mut fx.wallpaper_picture, &mut wp);
        std::mem::swap(&mut fx.desktop, &mut dp);
        fx.extra_pictures.insert(String::new(), (wp, dp));
    }
    let window_z = scene::z_of(&fx.shadow_cfg, level::WINDOW);
    let stacks = stack::Stacks::of(&scene, wm, window_z);
    let mut ctx = Ctx {
        renderer,
        fx,
        wm,
        extra,
        scale,
        out_size,
        items: Vec::with_capacity(64),
        clips: HashMap::with_capacity(last_clips.len()),
        last_clips,
        gain: 1.0,
        gains: HashMap::with_capacity(last_gains.len()),
        last_gains,
        compose_fn: input.compose_fn,
        composes: Vec::new(),
        desktop_end: None,
        ui_start: None,
        fixed: HashSet::new(),
        stacks,
        window_z,
        stack_from: 0,
        stack_top_from: 0,
        motion: HashSet::new(),
        unseen: HashSet::new(),
        stand_ins: Vec::new(),
        names: HashMap::new(),
        boxes,
        u_buf,
        edge_now: None,
        still: false,
        cached_looks,
        new_looks,
    };

    if input.primary {
        blur_trace::frame();
        ctx.fx.blur_boxes.clear();
    }
    let _trace = blur_trace::scope("compose", || input.output.name());
    let covering = cover::find(wm, &scene, (out_size.w as f32 / scale as f32, out_size.h as f32 / scale as f32));
    let covering = match covering {
        Some(Ok(i)) => Some(i),
        Some(Err(why)) => {
            ctx.fx.note_miss(why);
            None
        }
        None => None,
    };
    let mut cover = covering.map(|i| cover::Cover::new(&scene, i));
    if blur_trace::active() {
        ctx.names = scene.iter().map(|e| (entry_key(wm, e), entry_name(wm, e))).collect();
    }
    // Nodes below z 0 are under the whole desktop, the wallpaper too (a
    // backdrop for the desktop zoomed out).
    let backdrop = scene.iter().position(|e| !(e.desktop && e.z < 0.0 && matches!(e.what, What::Node(_)))).unwrap_or(scene.len());
    if covering.is_some() {
        // Nothing of the desktop: the window on black.
        ctx.black(cover.as_mut());
    }
    for i in 0..covering.map_or(backdrop, |_| 0) {
        ctx.entry(&scene, i);
    }
    if !wm.lock_hides_desktop() && covering.is_none() {
        ctx.wallpaper();
        // Every output's own (an extra output's swapped in above).
        ctx.update_wallpaper();
    }
    let first_above = scene.iter().position(|e| !e.desktop).unwrap_or(scene.len());
    for i in backdrop..covering.map_or(first_above, |_| backdrop) {
        ctx.entry(&scene, i);
    }
    if input.primary && !wm.lock_hides_desktop() && covering.is_none() {
        ctx.update_desktop();
        ctx.desktop_end = Some(ctx.items.len());
        ctx.stack_top_from = ctx.items.len();
        // A plugin's overview draws its own chrome (MS_TAKE_OVERVIEW).
        if wm.takeover & crate::plugin::abi::TAKE_OVERVIEW == 0 {
            ctx.overview_backdrop();
            ctx.overview_cards();
        }
    }
    let ui_z = ctx.fx.ui_z();
    let (mut over_from, mut over) = (0, Vec::new());
    let mut stack_at = f32::NEG_INFINITY;
    for i in covering.unwrap_or(first_above)..scene.len() {
        if ctx.ui_start.is_none() && scene[i].z.max(scene[i].stack()) >= ui_z {
            ctx.ui_start = Some(ctx.items.len());
        }
        let first = ctx.items.len();
        // A window's parts (its slab, bar and content) are at one height, one after the other.
        if ctx.stacks.at(scene[i].rect).holds(scene[i].z) && !((scene[i].z - stack_at).abs() < stack::SAME) {
            (stack_at, ctx.stack_from) = (scene[i].z, first);
        }
        ctx.still = covering == Some(i);
        ctx.entry(&scene, i);
        if ctx.ui_start.is_none() && scene[i].z <= ctx.window_z + stack::SAME {
            ctx.stack_top_from = ctx.items.len();
        }
        if std::mem::take(&mut ctx.still) {
            over_from = ctx.items.len();
        } else if covering.is_some() && ctx.items.len() > first {
            over.push(i); // (some of it may be off the screen: a popout kept ready past its edge)
        }
        match glass_view(wm, &scene[i]) {
            scene::GlassView::Seen => {}
            scene::GlassView::Unseen => ctx.unseen.extend(first..ctx.items.len()),
            scene::GlassView::Only => {
                let drawn = ctx.items.split_off(first);
                ctx.stand_ins.extend(drawn.into_iter().filter_map(|it| if let Item::El(e) = it { Some(e) } else { None }));
                continue;
            }
        }
        if ctx.ui_start.is_none() && ctx.desktop_end.is_some() && screen_fixed(wm, &scene[i]) {
            ctx.fixed.extend(first..ctx.items.len());
        }
        if ctx.ui_start.is_some() && ctx.desktop_end.is_some() && scene[i].z < ui_z {
            ctx.motion.extend(first..ctx.items.len());
        }
    }

    if input.primary {
        ctx.track_windows();
    }

    // Live blurs, bottom first (each sees the ones below it).
    if wm.effects.blur {
        ctx.resolve_live();
    } else {
        ctx.items.retain(|i| matches!(i, Item::El(_)));
        for i in 0..ctx.items.len() {
            ctx.resolve_compose(i);
        }
    }

    if input.primary {
        ctx.damage_overlay();
    }

    let screen = Rectangle::<i32, Physical>::from_size(out_size);
    let seen = |i: &Item| matches!(i, Item::El(e) if e.alpha() >= 0.5 / 255.0 && e.geometry(scale.into()).overlaps(screen));
    if let Some(c) = &mut cover {
        c.over = ctx.items[over_from..].iter().filter(|i| seen(i)).count();
    }
    // Said when it changes (RUST_LOG=stillwater_core::render=debug): what keeps a game's frames from going direct.
    if let Some(c) = cover.as_ref().filter(|c| ctx.fx.cover(input.output).map(|b| b.over) != Some(c.over)) {
        let names: Vec<String> = over.iter().map(|i| format!("{} at {:?}, alpha {}", entry_name(wm, &scene[*i]), scene[*i].rect, scene[*i].alpha)).collect();
        tracing::debug!("{}: window {} covers it; over it {} drawn: {}", input.output.name(), c.window, c.over, names.join("; "));
    }
    ctx.fx.set_cover(&input.output.name(), cover);

    ctx.touch_ring(input.output_geo);

    // Cursor and drag icon on top.
    let cursor = cursor_elements(ctx.renderer, cursors, &input, scale);
    let n_cursor = cursor.len();
    ctx.items.extend(cursor.into_iter().rev().map(Item::El));

    let items = std::mem::take(&mut ctx.items);
    let clips = std::mem::take(&mut ctx.clips);
    ctx.fx.clips.insert(input.output.name(), clips);
    let gains = std::mem::take(&mut ctx.gains);
    ctx.fx.gains.insert(input.output.name(), gains);
    ctx.fx.uniform_scratch = std::mem::take(&mut ctx.u_buf);
    ctx.fx.last_frame.insert(input.output.name(), (Vec::new(), n_cursor));
    let looks_to_store = if let Some(l) = ctx.cached_looks.take() {
        l
    } else {
        std::mem::take(&mut ctx.new_looks)
    };
    ctx.fx.scene_cache.insert(
        cache_key,
        CachedScene {
            scene,
            shadow_cfg: ctx.fx.shadow_cfg.clone(),
            bloom_px: wm.tuning.bloom_px,
            out_size: (out_size.w, out_size.h),
            scale,
            looks: looks_to_store,
        },
    );
    ctx.fx.end_frame();
    if extra {
        // The main output's pictures back; this output's kept for its next frame.
        let fx = &mut *ctx.fx;
        if let Some((mut wp, mut dp)) = fx.extra_pictures.remove("") {
            std::mem::swap(&mut fx.wallpaper_picture, &mut wp);
            std::mem::swap(&mut fx.desktop, &mut dp);
            fx.extra_pictures.insert(input.output.name(), (wp, dp));
        }
    }
    // An element under half a step of 8-bit alpha draws nothing a pixel can
    // show (every output shader multiplies by it), but the damage tracker
    // would still shade its whole damaged area: the plugin's hidden desktop
    // backdrops (alpha 0, full-screen) cost three layers of fill under every
    // full-screen frame. Leaving it out damages its area once, as any
    // element going away does.
    let els = items
        .into_iter()
        .rev()
        .filter_map(|i| match i {
            Item::El(e) if e.alpha() >= 0.5 / 255.0 => Some(e),
            Item::El(_) | Item::Live { .. } | Item::LiveBloom { .. } => None,
        })
        .collect();
    fx.turned(renderer, input.output, out_size, els)
}

/// The frame a capture of this output gets while a window hidden from
/// captures (Wm::capture_hidden) may be in it: composed again with those
/// windows as plain boxes, under the glass and in the blurs too. None: there
/// is no such window, the screen's own frame will do. If nothing is captured
/// now (`wanted` false) it is empty, never the screen's frame.
pub fn compose_redacted(renderer: &mut GlesRenderer, fx: &mut Fx, wm: &Wm, cursors: &mut crate::cursor::Cursors, input: FrameInput<'_>, wanted: bool) -> Option<Vec<OutputElement>> {
    if !wm.has_capture_hidden() {
        fx.redacted = None;
        return None;
    }
    if !wanted {
        return Some(Vec::new());
    }
    let mut r = fx.redacted.take().unwrap_or_else(|| Box::new(Fx::new(&Config::default())));
    r.redact = true;
    let frame = compose_apart(renderer, fx, &mut r, wm, cursors, input);
    fx.redacted = Some(r);
    Some(frame)
}

/// A frame of the same scene for something else than the screen, whose own effects state (`r`) and pictures stay as they are.
pub fn compose_apart(renderer: &mut GlesRenderer, fx: &mut Fx, r: &mut Fx, wm: &Wm, cursors: &mut crate::cursor::Cursors, input: FrameInput<'_>) -> Vec<OutputElement> {
    r.blur_cfg = fx.blur_cfg.clone();
    r.shadow_cfg = fx.shadow_cfg.clone();
    r.rim_cfg = fx.rim_cfg.clone();
    r.lens_cfg = fx.lens_cfg.clone();
    r.grain = fx.grain;
    // Lent for the frame: the same programs, wallpapers and icons.
    let lend = |a: &mut Fx, b: &mut Fx| {
        std::mem::swap(&mut a.shaders, &mut b.shaders);
        std::mem::swap(&mut a.wallpaper_path, &mut b.wallpaper_path);
        std::mem::swap(&mut a.wallpapers, &mut b.wallpapers);
        std::mem::swap(&mut a.wall_sizes, &mut b.wall_sizes);
        std::mem::swap(&mut a.icons, &mut b.icons);
    };
    lend(fx, r);
    // A drag's icon may be what was picked up in a hidden window.
    let frame = compose(renderer, r, wm, cursors, FrameInput { cursor_only: false, dnd: None, ..input });
    lend(fx, r);
    // Compose canvases have one texture, drawn from what is under them: each
    // of the two frames draws it whole again, never trusts the other's.
    let mut drawn = false;
    for slot in r.slots.values_mut() {
        if let Some(mut layer) = slot.compose.take() {
            layer.recycle(&mut r.tex_pool);
            drawn = true;
        }
    }
    if drawn {
        for layer in fx.slots.values_mut().filter_map(|s| s.compose.as_mut()) {
            layer.invalidate();
        }
        // Nor does a frame where only the pointer moves reuse them.
        fx.last_frame.remove(&input.output.name());
    }
    frame
}

/// `elements` (front first) drawn into `levels[0]`, as large as the output, and that into the next, half as large, and so on.
pub fn picture_levels(renderer: &mut GlesRenderer, output: &Output, elements: &[OutputElement], levels: &mut Vec<GlesTexture>) {
    let Some(mode) = output.current_mode() else { return };
    let size = output.current_transform().transform_size(mode.size);
    let sizes: Vec<Size<i32, Buffer>> = (0..4).map(|i| Size::from(((size.w >> i).max(1), (size.h >> i).max(1)))).collect();
    if levels.iter().map(|t| t.size()).ne(sizes.iter().copied()) {
        levels.clear();
        for s in &sizes {
            let Some(t) = blur::new_texture(renderer, *s) else { return levels.clear() };
            levels.push(t);
        }
    }
    let back: Vec<&OutputElement> = elements.iter().rev().collect();
    let scale = output.current_scale().fractional_scale();
    if blur::capture(renderer, &mut levels[0], Rectangle::from_size(size), 1.0, &back, scale, None).is_none() {
        return levels.clear();
    }
    for i in 1..levels.len() {
        let (a, b) = levels.split_at_mut(i);
        blur::halve(renderer, &a[i - 1], &mut b[0]);
    }
}

/// The cursor and drag icon, front-most first (none off this output).
fn cursor_elements(renderer: &mut GlesRenderer, cursors: &mut crate::cursor::Cursors, input: &FrameInput<'_>, scale: f64) -> Vec<OutputElement> {
    let mut out: Vec<OutputElement> = Vec::new();
    let pointer_local = input.pointer - input.output_geo.loc.to_f64();
    if !input.output_geo.to_f64().contains(input.pointer) {
        return out;
    }
    let cursor_pos = pointer_local.to_physical(scale);
    match input.cursor {
        CursorImageStatus::Hidden => {}
        CursorImageStatus::Named(icon) => {
            let (buf, hot) = cursors.get(*icon, scale.ceil() as u32);
            let loc = cursor_pos - hot.to_f64().to_physical(scale);
            if let Ok(e) = MemoryRenderBufferRenderElement::from_buffer(renderer, loc, &buf, None, None, None, Kind::Cursor) {
                out.push(e.into());
            }
        }
        CursorImageStatus::Surface(surface) => {
            let hot = with_states(surface, |s| {
                s.data_map
                    .get::<smithay::input::pointer::CursorImageSurfaceData>()
                    .map(|d| d.lock().unwrap().hotspot)
                    .unwrap_or_default()
            });
            let loc = (pointer_local - hot.to_f64()).to_physical(scale).to_i32_round();
            let els: Vec<WaylandSurfaceRenderElement<GlesRenderer>> = render_elements_from_surface_tree(renderer, surface, loc, scale, 1.0, Kind::Cursor);
            out.extend(els.into_iter().map(OutputElement::from));
        }
    }
    // The drag icon under the cursor.
    if let Some(dnd) = input.dnd {
        let loc = (pointer_local + dnd.offset.to_f64()).to_physical(scale).to_i32_round();
        let els: Vec<WaylandSurfaceRenderElement<GlesRenderer>> = render_elements_from_surface_tree(renderer, &dnd.surface, loc, scale, 1.0, Kind::Unspecified);
        out.extend(els.into_iter().map(OutputElement::from));
    }
    out
}

/// A frame where only the pointer moved: the last frame with its cursor
/// swapped, when the scene is still the one it was drawn from. In C++
/// terms: the backend hands the drawn element list back (`Fx::keep_frame`,
/// a move, not a copy), and this takes it out again, so nothing is rebuilt.
/// None: compose it in full (no kept frame, the scene changed, a drag icon
/// or an overlay that draws per frame).
fn cursor_frame(renderer: &mut GlesRenderer, fx: &mut Fx, wm: &Wm, cursors: &mut crate::cursor::Cursors, input: &FrameInput<'_>, scale: f64, out_size: Size<i32, Physical>) -> Option<Vec<OutputElement>> {
    if input.dnd.is_some() || fx.turning() || fx_boxes_on(fx) || fx.fading || fx.damage_overlay.on() {
        return None;
    }
    let name = input.output.name();
    let fresh = fx.scene_cache.get(&(name.clone(), input.primary)).is_some_and(|c| {
        c.out_size == (out_size.w, out_size.h) && c.scale == scale && c.shadow_cfg == fx.shadow_cfg && c.bloom_px == wm.tuning.bloom_px && {
            let _t = blur_trace::scope("scene::build", || name.clone());
            c.scene == scene::build(wm, &fx.shadow_cfg, input.output, input.primary)
        }
    });
    if !fresh {
        return None;
    }
    let (mut frame, n) = fx.last_frame.remove(&name).filter(|(f, n)| f.len() >= *n && !f.is_empty())?;
    let _t = blur_trace::scope("cursor frame", || name.clone());
    let cursor = cursor_elements(renderer, cursors, input, scale);
    let n_new = cursor.len();
    frame.splice(..n, cursor);
    fx.last_frame.insert(name, (Vec::new(), n_new));
    Some(frame)
}

impl Fx {
    /// The frame `compose` returned, back once drawn: kept for a frame
    /// where only the pointer moves.
    pub fn keep_frame(&mut self, output: &Output, frame: Vec<OutputElement>) {
        if let Some(slot) = self.last_frame.get_mut(&output.name()) {
            slot.0 = frame;
        }
    }

    /// An output went away: what was kept for its next frame goes too.
    pub fn output_gone(&mut self, name: &str) {
        if let Some(r) = &mut self.redacted {
            r.output_gone(name);
        }
        self.last_frame.remove(name);
        self.set_cover(name, None);
        self.clips.remove(name);
        self.gains.remove(name);
        self.extra_pictures.remove(name);
        self.scene_cache.retain(|(n, _), _| n != name);
    }
}

impl State {
    /// Keeps a reference to a window's main surface texture as it was
    /// drawn last (its picture if the client is gone before closing can
    /// take one: one that exits as its last window closes).
    pub fn keep_last_picture(&mut self, surface: &WlSurface) {
        let Some(id) = self.wm.find_toplevel(surface) else { return };
        let Some(renderer) = self.backend.renderer() else { return };
        let ctx = renderer.context_id();
        let kept = with_states(surface, |s| {
            let data = s.data_map.get::<smithay::backend::renderer::utils::RendererSurfaceStateUserData>()?;
            let st = data.lock().unwrap();
            let tex = st.texture::<GlesTexture>(ctx).cloned()?;
            let size = st.surface_size()?;
            Some((tex, size))
        });
        let Some((tex, size)) = kept else { return };
        let Some(w) = self.wm.get_mut(id) else { return };
        let g = w.window.geometry();
        let (sw, sh) = (size.w.max(1) as f32, size.h.max(1) as f32);
        let uv = [g.loc.x as f32 / sw, g.loc.y as f32 / sh, g.size.w as f32 / sw, g.size.h as f32 / sh];
        w.last_picture = Some((tex, uv));
    }

    /// The window's last picture, for its close animation.
    pub fn start_close_animation(&mut self, id: u64) {
        if !self.wm.effects.animations {
            return;
        }
        let Some(w) = self.wm.get(id) else { return };
        let on_extra = self.wm.win_output(w) != 0;
        if !w.visible() || w.minimized || (!on_extra && !self.wm.visible_workspaces().contains(&w.ws)) {
            return;
        }
        // The surface, not the toplevel: closing destroys the toplevel first,
        // its surface (and last buffer) may still be there to picture. A
        // client already gone leaves the texture kept at its last commit.
        let alive = w.toplevel().wl_surface().is_alive() && w.window.geometry().size.w > 0;
        if !alive {
            let Some((tex, uv)) = w.last_picture.clone() else {
                tracing::debug!("close anim skipped: client gone, no kept picture");
                return;
            };
            let rect = w.rect.value();
            self.close_with_picture(id, tex, uv, rect);
            return;
        }
        let Some((_, alpha)) = self.wm.window_screen_rect(w) else { return };
        let surface = w.toplevel().wl_surface().clone();
        let geo = w.window.geometry();
        let mut rect = w.rect.value();
        if w.rect.is_settled() {
            rect[2] = geo.size.w as f32;
            rect[3] = geo.size.h as f32;
        }
        let (ws, floating, fullscreen, output) = (w.ws, w.floating, w.fullscreen, self.wm.win_output(w));
        let scale = self.win_screen_output(w).map(|o| o.current_scale().fractional_scale()).unwrap_or(1.0);
        let Some(renderer) = self.backend.renderer() else { return };
        let Some(texture) = snapshot(renderer, &surface, geo, scale) else {
            tracing::debug!("close anim skipped: no snapshot (geo {geo:?})");
            return;
        };
        if self.close_with_picture(id, texture.clone(), [0.0, 0.0, 1.0, 1.0], rect) {
            return;
        }
        let serial = self.wm.next_snapshot_serial();
        let mut s = stillwater_common::motion::Spring::new(1.0);
        s.target = crate::wm::DESPAWN_END_SCALE;
        let mut a = stillwater_common::motion::Spring::new(alpha);
        a.target = 0.0;
        self.wm.closing.push(crate::wm::Closing {
            texture,
            serial,
            ws,
            rect,
            scale: s,
            alpha: a,
            level: if floating { level::WINDOW + 0.25 } else { level::WINDOW },
            radius: if fullscreen { 0.0 } else { self.wm.radius },
            fx_key: serial,
            blur: true,
            output,
            win: id,
        });
        self.needs_redraw = true;
    }

    /// The plugin draws closes itself (MS_TAKE_CLOSE): the picture (`uv`:
    /// the part of the texture that is the window) as its own SNAPSHOT
    /// node, placed where the window was. False: not taken.
    fn close_with_picture(&mut self, id: u64, texture: GlesTexture, uv: [f32; 4], rect: [f32; 4]) -> bool {
        if self.wm.takeover & crate::plugin::abi::TAKE_CLOSE == 0 || !self.plugin.is_loaded() {
            return false;
        }
        let Some(w) = self.wm.get(id) else { return false };
        let (ws, floating, fullscreen, screen_fixed, surface_id, output) = (w.ws, w.floating, w.fullscreen, w.screen_fixed, w.surface_id(), self.wm.win_output(w));
        let z = self
            .wm
            .items
            .get(&surface_id)
            .and_then(|p| p.z.as_ref().map(|z| z.value))
            .unwrap_or_else(|| crate::scene::z_of(&self.fx.shadow_cfg, if floating { level::WINDOW + 0.1 } else { level::WINDOW }));
        let serial = self.wm.next_snapshot_serial();
        let h = self.plugin.handles.fresh();
        let mut n = crate::scene::Node::new(crate::plugin::abi::NODE_SNAPSHOT);
        n.picture = Some((texture, serial));
        n.picture_uv = uv;
        n.picture_win = Some(id);
        n.rect.reset(rect);
        n.placed = true;
        n.z.reset(z);
        n.radius = if fullscreen { 0.0 } else { self.wm.radius };
        n.space = if output != 0 {
            crate::scene::Space::Output(output)
        } else if screen_fixed {
            crate::scene::Space::Screen
        } else {
            crate::scene::Space::Workspace(ws)
        };
        n.color = [0.0; 4];
        self.wm.nodes.insert(h, n);
        let ms = crate::plugin::abi::MsAsk { what: crate::plugin::abi::ASK_CLOSING, window: id, node: h, ..Default::default() };
        if self.ask(&mut Some(crate::asks::Ask::Closing { node: h }), &ms) != Some(false) {
            // Taken once: a toplevel destroyed after an unmap finds nothing more to picture.
            if let Some(w) = self.wm.get_mut(id) {
                w.last_picture = None;
            }
            self.needs_redraw = true;
            return true;
        }
        self.wm.nodes.remove(&h);
        false
    }

    /// A shell popout closing: shrinks back into its origin.
    pub fn start_layer_close(&mut self, layer: &LayerSurface) {
        if !self.wm.effects.animations {
            return;
        }
        let Some(style) = self.wm.layer_styles.get(layer.namespace()).copied().filter(|s| s.hero) else { return };
        let Some(out) = self.outputs.iter().find(|o| layer_map_for_output(o).layers().any(|l| l == layer)).cloned() else {
            return;
        };
        let Some(lg) = layer_map_for_output(&out).layer_geometry(layer) else { return };
        let scale = out.current_scale().fractional_scale();
        let origin = self.wm.hero_origins.get(layer.namespace()).copied();
        let surface = layer.wl_surface().clone();
        let Some(renderer) = self.backend.renderer() else { return };
        let Some(texture) = snapshot(renderer, &surface, Rectangle::from_size(lg.size), scale) else { return };
        let serial = self.wm.next_snapshot_serial();
        let mut p = stillwater_common::motion::Spring::new(1.0);
        p.target = 0.0;
        self.wm.closing_layers.push(crate::wm::ClosingLayer {
            texture,
            serial,
            rect: [lg.loc.x as f32, lg.loc.y as f32, lg.size.w as f32, lg.size.h as f32],
            origin,
            progress: p,
            style: LayerStyle { ..style },
            fx_key: serial,
        });
        self.needs_redraw = true;
    }
}


/// Renders a surface tree's geometry box into a new texture.
pub fn snapshot(renderer: &mut GlesRenderer, surface: &WlSurface, geo: Rectangle<i32, Logical>, scale: f64) -> Option<GlesTexture> {
    snapshot_of(renderer, surface, geo, scale, None)
}

/// The same with its open pop-ups on it, menus and tooltips: `geo` made larger by where they reach out of the window.
pub fn snapshot_open(renderer: &mut GlesRenderer, surface: &WlSurface, geo: Rectangle<i32, Logical>, scale: f64) -> Option<(GlesTexture, Rectangle<i32, Logical>)> {
    let area = PopupManager::popups_for_surface(surface).fold(geo, |a, (p, at)| a.merge(Rectangle::new(geo.loc + at, p.geometry().size)));
    snapshot_of(renderer, surface, area, scale, Some(geo.loc)).map(|t| (t, area))
}

/// `popups`: where the window's geometry begins, which its pop-ups are placed by. None: without them.
fn snapshot_of(renderer: &mut GlesRenderer, surface: &WlSurface, geo: Rectangle<i32, Logical>, scale: f64, popups: Option<Point<i32, Logical>>) -> Option<GlesTexture> {
    if geo.size.w <= 0 || geo.size.h <= 0 {
        return None;
    }
    let size = geo.size.to_f64().to_physical(scale).to_i32_round::<i32>();
    let loc = Point::<i32, Physical>::from((0, 0)) - geo.loc.to_physical_precise_round(scale);
    // Front to back: later pop-ups (submenus) are above earlier ones.
    let mut elems: Vec<WaylandSurfaceRenderElement<GlesRenderer>> = Vec::new();
    for (popup, at) in popups.iter().flat_map(|_| PopupManager::popups_for_surface(surface)).collect::<Vec<_>>().into_iter().rev() {
        let off: Point<i32, Physical> = (popups? + at - popup.geometry().loc).to_physical_precise_round(scale);
        elems.extend(render_elements_from_surface_tree(renderer, popup.wl_surface(), loc + off, scale, 1.0, Kind::Unspecified));
    }
    elems.extend(render_elements_from_surface_tree(renderer, surface, loc, scale, 1.0, Kind::Unspecified));
    if elems.is_empty() || !blur::room_for(size.w, size.h) || !blur::time_for((size.w, size.h).into()) {
        return None;
    }
    let mut tex: GlesTexture = renderer.create_buffer(Fourcc::Abgr8888, Size::from((size.w, size.h))).ok()?;
    {
        let mut fb = renderer.bind(&mut tex).ok()?;
        let mut frame = renderer.render(&mut fb, size, Transform::Normal).ok()?;
        let full = Rectangle::from_size(size);
        frame.clear(Color32F::TRANSPARENT, &[full]).ok()?;
        for e in elems.iter().rev() {
            let dst = e.geometry(Scale::from(scale));
            if let Some(vis) = dst.intersection(full) {
                let damage = Rectangle::new(vis.loc - dst.loc, vis.size);
                let _ = e.draw(&mut frame, e.src(), dst, &[damage], &[]);
            }
        }
        let _ = frame.finish().ok()?;
    }
    blur::set_clamp(renderer, &tex);
    Some(tex)
}

/// Whether the shadow and rim passes skip the window interiors they leave
/// clear (`MYSHELL_CORE_FX_HOLES=0` draws them whole, to measure the
/// difference).
fn fx_holes() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| stillwater_common::ipc::env_var("FX_HOLES").is_none_or(|v| v != "0"))
}

/// High live glass crops the window picture (`FX_SLIDEBOX=0`: each
/// captures what's under it, as before; to compare).
fn fx_slidebox() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| stillwater_common::ipc::env_var("FX_SLIDEBOX").is_none_or(|v| v != "0"))
}

/// Moving windows drawn between pixels (`FX_SUBPIXEL=0`: rounded to whole
/// pixels each frame, as before, to compare).
fn fx_subpixel() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| stillwater_common::ipc::env_var("FX_SUBPIXEL").is_none_or(|v| v != "0"))
}

/// Cached glass culls what's under it (`FX_OCCLUSION=0`: off, to compare).
fn fx_occlusion() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| stillwater_common::ipc::env_var("FX_OCCLUSION").is_none_or(|v| v != "0"))
}

/// The whole pixels a rounded box of `size` with corner `radius` (physical
/// px) covers, a pixel in from its edge: the cross its corners leave
/// (element-local).
fn rounded_inner(size: Size<i32, Physical>, radius: f32) -> Vec<Rectangle<i32, Physical>> {
    let (w, h) = (size.w, size.h);
    let r = radius.max(0.0).ceil() as i32 + 1;
    let mut out = Vec::with_capacity(2);
    let mut add = |x: i32, y: i32, rw: i32, rh: i32| {
        if rw > 0 && rh > 0 {
            out.push(Rectangle::new((x, y).into(), (rw, rh).into()));
        }
    };
    if r <= 1 {
        add(1, 1, w - 2, h - 2);
    } else {
        add(r, 1, w - 2 * r, h - 2);
        add(1, r, w - 2, h - 2 * r);
    }
    out
}
