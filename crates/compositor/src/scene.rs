//! The scene: every thing the core draws is an item in one list, sorted by
//! height. The core has no roles; how an item looks and stacks comes from
//! its properties alone:
//!  - z (height above the desktop) orders the list and makes the shadows:
//!    each item casts onto the lower items it overlaps, with a penumbra
//!    from the height difference (shadow::cast);
//!  - radius, material (what shows behind it), rim, opacity, shadow.
//!
//! A plugin sets any property per surface (ms_item, `ItemProps`); whatever
//! it leaves alone the fallback policy decides (`fallback`), which is the
//! old fixed behaviour: dwindle tiles at window height, floating a little
//! higher, the shell's chrome above, fullscreen over the chrome, overlays
//! (popouts) on top.

use stillwater_common::ipc::LayerStyle;
use stillwater_common::motion::{Curve, RectSpring, Spring};
use smithay::desktop::{layer_map_for_output, LayerSurface};
use smithay::output::Output;
use smithay::reexports::wayland_server::Resource;
use smithay::utils::{Logical, Rectangle};
use smithay::wayland::shell::wlr_layer::Layer;

use crate::config::ShadowConfig;
use crate::layout::WinId;
use crate::shadow::{self, level};
use crate::wm::{land_weight, lerp_rect, rect_f, smoothstep, Land, Wm, HERO_DEFAULT_SCALE};

/// What shows behind an item (ms_material).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Material {
    None,
    /// A crop of the cached blurred desktop picture.
    Desktop,
    /// What is really underneath, blurred this frame.
    Live,
    /// The desktop and the windows below it, each kept blurred (render/stack.rs).
    Stack,
}

impl Material {
    pub fn from_abi(v: u32) -> Material {
        match v {
            1 => Material::Desktop,
            2 => Material::Live,
            3 => Material::Stack,
            _ => Material::None,
        }
    }
}

/// Where an item lives (ms_item.space).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Space {
    Workspace(usize),
    /// Fixed to the screen, unmoved by the camera.
    Screen,
    /// Zoomed with the camera about its pivot, never moved along the strip.
    Camera,
    /// On an extra output (OutputMeta::id), in its local px (MS_SPACE_OUTPUT).
    Output(u32),
}

impl Space {
    /// ms_item.space / ms_node.space.
    pub fn from_abi(v: u32) -> Space {
        use crate::plugin::abi::{SPACE_CAMERA, SPACE_OUTPUT_BASE, SPACE_SCREEN};
        match v {
            SPACE_SCREEN => Space::Screen,
            SPACE_CAMERA => Space::Camera,
            SPACE_OUTPUT_BASE => Space::Screen,
            n if n > SPACE_OUTPUT_BASE => Space::Output(n - SPACE_OUTPUT_BASE),
            n => Space::Workspace(n as usize),
        }
    }
}

/// node_edge_outline: a declared outline (ms_outline_piece), its pieces
/// [ax, ay, bx, by, cx, cy, r, side]: the exact distance to it is the node's
/// glass edge (and, `cover`, its shape less `cut`).
#[derive(Debug, Clone, PartialEq)]
pub struct EdgeOutline {
    pub pieces: Vec<[f32; 8]>,
    /// A rounded box (rect, radius) cut out of the cover: the neighbour.
    pub cut: Option<([f32; 4], f32)>,
    /// What differs from the neighbour's own shape (damage).
    pub bound: [f32; 4],
    /// The content's gap from the edge, px.
    pub gap: f32,
    pub cover: bool,
    /// MS_EDGE_RECT_PX: it and the item's reveal are in its rect's px, not
    /// its surface's (a window mid-resize); the item isn't snapped, nor
    /// dragged along by a reveal box past its surface.
    pub rect_px: bool,
}

impl EdgeOutline {
    /// Whether body `b` (screen) is the one it outlines: the outline starts
    /// on its edge (where it leaves the bar), within a pixel. An item with
    /// several bodies (the islands) gives it to that one only.
    pub fn holds(&self, b: [f32; 4]) -> bool {
        let Some(q) = self.pieces.first() else { return false };
        q[0] >= b[0] - 1.0 && q[0] <= b[0] + b[2] + 1.0 && q[1] >= b[1] - 1.0 && q[1] <= b[1] + b[3] + 1.0
    }

    /// Mapped by p -> o + p * k (k the same both ways for radii and gaps:
    /// the smaller of the two).
    pub fn mapped(&self, o: (f32, f32), kx: f32, ky: f32) -> EdgeOutline {
        let k = kx.min(ky);
        let r = |b: [f32; 4]| [o.0 + b[0] * kx, o.1 + b[1] * ky, b[2] * kx, b[3] * ky];
        EdgeOutline {
            pieces: self
                .pieces
                .iter()
                .map(|q| [o.0 + q[0] * kx, o.1 + q[1] * ky, o.0 + q[2] * kx, o.1 + q[3] * ky, o.0 + q[4] * kx, o.1 + q[5] * ky, q[6] * k, q[7]])
                .collect(),
            cut: self.cut.map(|(b, rad)| (r(b), rad * k)),
            bound: r(self.bound),
            gap: self.gap * k,
            cover: self.cover,
            rect_px: self.rect_px,
        }
    }
}

/// item_reveal (ms_reveal): the item drawn as a box changing shape, its
/// content uncovered in place by its own edge; both in item-local px.
#[derive(Clone, PartialEq)]
pub struct Reveal {
    pub rect: RectSpring,
    pub radius: Spring,
    pub content: RectSpring,
    pub content_radius: Spring,
    pub fill: [f32; 4],
    pub curve: Curve,
    /// The content has its own box (MS_REVEAL_CONTENT); else it's cut to
    /// the box's outline.
    pub content_own: bool,
    /// item_reveal_outline: the box's outline beyond one radius.
    pub outline: Option<OutlineSprings>,
    /// When its box and content edge are steered onto the pixel grid.
    pub land: Land,
}

impl Reveal {
    pub fn animating(&self) -> bool {
        self.land.pending()
            || !self.rect.is_settled()
            || !self.radius.is_settled(0.05)
            || !self.content.is_settled()
            || !self.content_radius.is_settled(0.05)
            || self.outline.as_ref().is_some_and(|o| o.animating())
    }
}

/// The most glass boxes an item has (item_glass_boxes).
pub const MAX_GLASS_BOXES: usize = 4;

/// An outline beyond one radius (ms_outline): a radius per corner (top-left,
/// top-right, bottom-right, bottom-left), and a second box the box flows
/// into through a round fillet; `cut`: that box itself isn't part of the
/// shape, it only lends the fillets (a sheet hanging from a bar).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Outline {
    pub corners: [f32; 4],
    pub join: Option<[f32; 4]>,
    pub fillet: f32,
    pub cut: bool,
}

impl Outline {
    /// What it covers with `body` its box: the box and the join together.
    pub fn bounds(&self, body: [f32; 4]) -> [f32; 4] {
        let Some(j) = self.join else { return body };
        let x0 = body[0].min(j[0]);
        let y0 = body[1].min(j[1]);
        let x1 = (body[0] + body[2]).max(j[0] + j[2]);
        let y1 = (body[1] + body[3]).max(j[1] + j[3]);
        [x0, y0, x1 - x0, y1 - y0]
    }

    /// The largest corner (where one radius has to stand for all four).
    pub fn max_corner(&self) -> f32 {
        self.corners.iter().cloned().fold(0.0, f32::max)
    }

    /// The SHAPED programs' `sh_*` values for `body`, in an element whose
    /// origin is `origin` (same space), at `k` px per unit.
    pub fn uniforms(&self, body: [f32; 4], origin: (f32, f32), k: f32) -> [(&'static str, [f32; 4]); 4] {
        let at = |r: [f32; 4]| [(r[0] - origin.0) * k, (r[1] - origin.1) * k, r[2] * k, r[3] * k];
        [
            ("sh_body", at(body)),
            ("sh_corners", self.corners.map(|c| c * k)),
            ("sh_join", self.join.map(at).unwrap_or([0.0; 4])),
            ("sh_fillet", [self.fillet * k, if self.cut { 1.0 } else { 0.0 }, 0.0, 0.0]),
        ]
    }
}

/// An outline's springs (item-local px), on the reveal's curve.
#[derive(Clone, PartialEq)]
pub struct OutlineSprings {
    pub corners: [Spring; 4],
    pub join: RectSpring,
    pub has_join: bool,
    pub fillet: Spring,
    pub cut: bool,
}

impl OutlineSprings {
    pub fn new(o: &Outline) -> Self {
        OutlineSprings {
            corners: o.corners.map(Spring::new),
            join: RectSpring::new(o.join.unwrap_or([0.0; 4])),
            has_join: o.join.is_some(),
            fillet: Spring::new(o.fillet),
            cut: o.cut,
        }
    }

    pub fn set_target(&mut self, o: &Outline) {
        for (s, c) in self.corners.iter_mut().zip(o.corners) {
            s.target = c;
        }
        match o.join {
            // A join that wasn't there starts where it's going.
            Some(j) if !self.has_join => self.join = RectSpring::new(j),
            Some(j) => self.join.set_target(j),
            None => {}
        }
        self.has_join = o.join.is_some();
        self.fillet.target = o.fillet;
        self.cut = o.cut;
    }

    pub fn animating(&self) -> bool {
        self.corners.iter().any(|c| !c.is_settled(0.05)) || (self.has_join && !self.join.is_settled()) || !self.fillet.is_settled(0.05)
    }

    pub fn update(&mut self, dt: f32, spec: stillwater_common::motion::Spec) {
        for c in &mut self.corners {
            c.update(dt, spec, 0.05);
        }
        self.join.update(dt, spec);
        self.fillet.update(dt, spec, 0.05);
    }

    pub fn reset(&mut self) {
        for c in &mut self.corners {
            c.reset(c.target);
        }
        self.join.reset(self.join.target());
        self.fillet.reset(self.fillet.target);
    }

    pub fn value(&self) -> Outline {
        Outline {
            corners: [self.corners[0].value, self.corners[1].value, self.corners[2].value, self.corners[3].value].map(|c| c.max(0.0)),
            join: self.has_join.then(|| self.join.value()),
            fillet: self.fillet.value.max(0.0),
            cut: self.cut,
        }
    }
}

/// What item_reveal asks for (ms_reveal, read).
pub struct RevealSpec {
    pub rect: [f32; 4],
    pub radius: f32,
    pub content: [f32; 4],
    pub content_radius: f32,
    pub fill: [f32; 4],
    pub curve: Option<Curve>,
    pub instant: bool,
    /// Given with fractions (item_reveal_f): placed outright, it is drawn
    /// exactly there (Land).
    pub exact: bool,
    pub content_own: bool,
    pub outline: Option<Outline>,
}

/// node_picture: a SNAPSHOT node's picture held still at `picture` (the
/// node's space) and shown only inside `clip`, which springs.
pub struct NodePicture {
    pub picture: [f32; 4],
    pub clip: RectSpring,
    pub clip_radius: Spring,
    pub curve: Curve,
}

impl NodePicture {
    pub fn animating(&self) -> bool {
        !self.clip.is_settled() || !self.clip_radius.is_settled(0.05)
    }
}

/// How the bars' and popouts' glass sees a window or a node (host glass_view).
#[derive(Default, Clone, Copy, PartialEq, Debug)]
pub enum GlassView {
    #[default]
    Seen,
    /// Not at all: a stand-in is there for it.
    Unseen,
    /// A stand-in: in that glass, and nowhere else.
    Only,
}

/// The properties a plugin took over for one surface; `None` = the
/// fallback policy decides.
#[derive(Default, Clone, PartialEq)]
pub struct ItemProps {
    /// The rect it asked for (its space's coordinates).
    pub rect: Option<[f32; 4]>,
    /// `rect` came with fractions (item_rect_f): a window springs to it as
    /// given, and placed there outright it is drawn exactly there (Land).
    pub rect_exact: bool,
    /// Where a layer surface is drawn, springing toward `rect` (windows
    /// have their own spring).
    pub layer_rect: Option<RectSpring>,
    pub curve: Option<Curve>,
    pub firm: bool,
    pub instant: bool,
    pub z: Option<Spring>,
    pub order: Option<f32>,
    pub radius: Option<f32>,
    pub material: Option<Material>,
    pub rim: Option<bool>,
    pub rim_ring: Option<bool>,
    pub opacity: Option<Spring>,
    pub content_opacity: Option<f32>,
    pub space: Option<Space>,
    pub passthrough: Option<bool>,
    /// MS_INPUT_KEYLESS (Wm::keyless).
    pub keyless: bool,
    pub configure: Option<(i32, i32)>,
    pub shadow: Option<bool>,
    /// The rounded rect (item-local) its shadow, material and rim are
    /// drawn in, and the radius; None: the whole item.
    pub shape: Option<([f32; 4], f32)>,
    /// item_glass_boxes: where its glass is (item-local rects); None: all
    /// of it.
    pub glass_boxes: Option<Vec<[f32; 4]>>,
    /// item_frame: the plugin's titlebar, this many logical px over the window (0: none).
    pub frame_top: f32,
    /// item_frame: a radius per corner (logical px), for its content and glass.
    pub corners: Option<[f32; 4]>,
    /// Scales its shadow (layer-shadow's alpha).
    pub shadow_strength: Option<f32>,
    pub reveal: Option<Reveal>,
    /// Its glass and rim only (item_fx_opacity), and the curve it springs on.
    pub fx_opacity: Option<Spring>,
    pub fx_curve: Option<Curve>,
    /// Adaptive brightness: how much of the shroud it is under (0..1).
    pub cover: Option<f32>,
    /// item_edge_outline: its declared outline, item px (its reveal's).
    pub edge: Option<EdgeOutline>,
    pub glass_view: GlassView,
    /// node_follow on a window: where the pointer was for its next rect; and, while it goes with the
    /// pointer, the rect as given and that place.
    pub follow_from: Option<(f64, f64)>,
    pub follow: Option<([f32; 4], (f64, f64))>,
}

impl ItemProps {
    pub fn is_empty(&self) -> bool {
        self.rect.is_none()
            && self.z.is_none()
            && self.order.is_none()
            && self.radius.is_none()
            && self.material.is_none()
            && self.rim.is_none()
            && self.opacity.is_none()
            && self.content_opacity.is_none()
            && self.space.is_none()
            && self.passthrough.is_none()
            && !self.keyless
            && self.configure.is_none()
            && self.shadow.is_none()
            && self.shape.is_none()
            && self.glass_boxes.is_none()
            && self.corners.is_none()
            && self.frame_top == 0.0
            && self.shadow_strength.is_none()
            && self.reveal.is_none()
            && self.fx_opacity.is_none()
            && self.cover.is_none()
            && self.edge.is_none()
            && self.glass_view == GlassView::Seen
    }

    pub fn animating(&self) -> bool {
        self.z.as_ref().is_some_and(|s| !s.is_settled(0.0005))
            || self.opacity.as_ref().is_some_and(|s| !s.is_settled(0.002))
            || self.layer_rect.as_ref().is_some_and(|r| !r.is_settled())
            || self.reveal.as_ref().is_some_and(|r| r.animating())
            || self.fx_opacity.as_ref().is_some_and(|s| !s.is_settled(0.002))
    }
}

/// A node's own glass (node_glass) in place of the session's.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct NodeGlass {
    /// band, bend (logical px), curve, colour split (0..1); None: the session's.
    pub lens: Option<[f32; 4]>,
    /// These times the session's.
    pub light: f32,
    pub blur: f32,
    pub brightness: f32,
    pub saturation: f32,
}

/// A node's own edge bloom (node_bloom): strength (0-3) and reach (px), springing.
pub struct NodeBloom {
    pub strength: Spring,
    pub reach: Spring,
    pub curve: Curve,
}

impl NodeBloom {
    pub fn animating(&self) -> bool {
        !self.strength.is_settled(0.005) || !self.reach.is_settled(0.05)
    }
}

/// Most bodies one node can have (ms_node.shapes).
pub const MAX_SHAPES: usize = 8;

/// A node a plugin draws (ms_node): no client behind it.
pub struct Node {
    pub kind: u32,
    /// Its rect has been set (until then it isn't drawn).
    pub placed: bool,
    pub rect: RectSpring,
    /// When its rect is steered onto the pixel grid.
    pub land: Land,
    pub z: Spring,
    pub opacity: Spring,
    pub curve: Curve,
    pub firm: bool,
    pub radius: f32,
    /// RGBA, not premultiplied.
    pub color: [f32; 4],
    pub color2: [f32; 4],
    pub space: Space,
    pub material: Material,
    pub desktop: bool,
    /// Captures get a plain box in its place (MS_NODE_SET_PRIVATE).
    pub private: bool,
    pub rim: bool,
    pub shadow: bool,
    pub ring_px: f32,
    /// DIM: holes in its space's coordinates.
    pub holes: Vec<[f32; 4]>,
    pub hole_radius: f32,
    /// ICON: the app id.
    pub icon: String,
    /// The pointer over it reaches no client (a plugin-drawn bar).
    pub catch_pointer: bool,
    /// Gets the fingers put on it as they are (ms_host.node_fingers).
    pub fingers: bool,
    /// Where it catches it, in its own px (None: all of it).
    pub catch_rects: Option<Vec<[f32; 4]>>,
    /// It takes drags (node_drop; dnd.rs).
    pub drop_target: bool,
    /// SNAPSHOT: the picture (node_snapshot) and its serial.
    pub picture: Option<(smithay::backend::renderer::gles::GlesTexture, u64)>,
    /// SNAPSHOT: the window the picture is of (capture_hidden), if one.
    pub picture_win: Option<u64>,
    /// SNAPSHOT: whose desk it shows (node_desk): the login screen's only, and drawn over its lock.
    pub desk: Option<u32>,
    /// SNAPSHOT: held still and clipped (node_picture), else stretched.
    pub placement: Option<NodePicture>,
    /// SNAPSHOT: the part of the texture that is the picture (uv).
    pub picture_uv: [f32; 4],
    /// node_attach: drawn in this item's own px (as its reveal box), its z
    /// an offset from the item's; its space unused.
    pub attach: Option<smithay::reexports::wayland_server::backend::ObjectId>,
    /// Its glass and rim only (item_fx_opacity), and the curve it springs on.
    pub fx_opacity: Option<Spring>,
    pub fx_curve: Option<Curve>,
    /// Adaptive brightness: how much of the shroud it is under (0..1).
    pub cover: Option<f32>,
    /// A screen node also drawn on the extra outputs its rect reaches (node_span).
    pub span: bool,
    /// CANVAS: the texture the plugin paints.
    pub canvas: Option<Canvas>,
    /// VIEW: the canvas node it shows part of, and the crop (that canvas's texture px).
    pub view: Option<(u64, [f32; 4])>,
    /// node_bloom: its own bloom, instead of the global look.
    pub bloom: Option<NodeBloom>,
    /// node_glass: its own glass, instead of the session's.
    pub glass: Option<NodeGlass>,
    /// node_fused_edges: stretches of its edge another surface or the
    /// screen carries on from: [side, from, to, fillet], node px.
    pub fused: Vec<[f32; 4]>,
    /// node_edge_outline: its declared outline, node px (a revealed canvas: the reveal's px).
    pub edge: Option<EdgeOutline>,
    /// ms_node.order: where it is drawn and hit, if not at its z.
    pub order: Option<f32>,
    /// ms_node.shapes: its bodies (rect in its own px, radius) where its
    /// shadow, material and rim go; None: the whole rect.
    pub shapes: Option<Vec<([f32; 4], f32)>>,
    /// item_reveal on a node (a canvas): drawn as a box changing shape in
    /// the node's own px, its texture uncovered in place by the box's edge.
    pub reveal: Option<Reveal>,
    /// node_reveal_size: the size (logical px) its reveal's coordinates are in, when not its
    /// rect's: a canvas zoomed (its rect springing smaller than the texture) keeps its box in the
    /// texture's own px, box and texture scaling together.
    pub reveal_size: Option<(f32, f32)>,
    /// glass_view; a stand-in's (Only) node it is placed by (0: itself) and
    /// how far it reaches past that one's rect (logical px).
    pub glass_view: GlassView,
    pub stands_for: (u64, f32),
    /// node_follow: where the pointer was for its next rect, and whether it goes with the pointer now.
    pub follow_from: Option<(f64, f64)>,
    pub follows: bool,
}

impl Node {
    /// Placed by itself in a workspace: goes with that, not with a window.
    pub fn in_workspace(&self) -> bool {
        self.placed && self.attach.is_none() && matches!(self.space, Space::Workspace(_))
    }

    /// All of it, by so much: where it is and where it is going.
    pub fn shift(&mut self, dx: f32, dy: f32) {
        let by = |r: &mut RectSpring| {
            r.x.value += dx;
            r.x.target += dx;
            r.y.value += dy;
            r.y.target += dy;
        };
        by(&mut self.rect);
        if let Some(p) = &mut self.placement {
            p.picture[0] += dx;
            p.picture[1] += dy;
            by(&mut p.clip);
        }
    }
}

/// How many paints back an output's canvas element can catch up from
/// rect by rect (older: the whole canvas).
pub const CANVAS_HISTORY: usize = 8;

/// A CANVAS node's texture (canvas_size), painted by the plugin on the
/// core's GL context (canvas_paint) before the frame that shows it.
#[derive(Default)]
pub struct Canvas {
    /// Texture px; (0, 0) until canvas_size().
    pub size: (i32, i32),
    /// The plugin covers every pixel at alpha 1.
    pub opaque: bool,
    /// Made at the paint pass, with its fbo.
    pub texture: Option<smithay::backend::renderer::gles::GlesTexture>,
    pub fbo: u32,
    /// Names the texture: a new one damages the whole node.
    pub serial: u64,
    /// Painted at least once (never shown before: its contents are undefined).
    pub painted: bool,
    /// To paint at the next pass (texture px), or all of it.
    pub dirty: Vec<[i32; 4]>,
    pub whole: bool,
    /// Bumped by every paint; `history` holds what each recent paint
    /// changed (texture px), for each output's element to catch up from
    /// where it last was.
    pub generation: u64,
    pub history: std::collections::VecDeque<(u64, Vec<[i32; 4]>)>,
    pub hard_damage: bool,
    pub hard_generation: u64,
    /// A compose canvas (canvas_backdrop): the plugin draws it whole while
    /// the frame is built (canvas_compose), from what is under `extent`
    /// (texture px) and `margin` px round it.
    pub compose: Option<([i32; 4], i32)>,
    /// Async (canvas_async): painted by a thread of the plugin's into one of
    /// `ring` while `texture` (the front, one of them) is shown; ready with
    /// canvas_ready(). docs/canvas.md, "Async canvases".
    pub async_on: bool,
    pub ring: Vec<RingBuf>,
    /// The paint that is out: its buffer (index in `ring`), the rects asked
    /// for, whether whole, and the GLsync handed with it (deleted at ready).
    pub in_flight: Option<InFlight>,
    /// Painted by another process (canvas_buffer, canvas_show).
    pub outer: Outer,
}

/// A canvas's buffers of another process: what `texture` is one of.
#[derive(Default)]
pub struct Outer {
    pub buffers: Vec<(u32, smithay::backend::renderer::gles::GlesTexture)>,
    /// The one shown.
    pub front: u32,
    /// (shown, freed) to be told of before the next frame.
    pub told: Vec<(u32, u32)>,
}

/// One texture of an async canvas's ring.
pub struct RingBuf {
    pub tex: smithay::backend::renderer::gles::GlesTexture,
    /// The canvas generation its contents match (0: undefined, paint whole).
    pub age: u64,
}

pub struct InFlight {
    pub buf: usize,
    pub rects: Vec<[i32; 4]>,
    pub whole: bool,
    pub wait_sync: u64,
}

impl Canvas {
    pub fn pending(&self) -> bool {
        self.size.0 > 0 && self.in_flight.is_none() && (self.whole || !self.dirty.is_empty() || self.texture.is_none())
    }

    /// Something of it waits to be shown or painted.
    pub fn held(&self) -> bool {
        self.pending() || !self.outer.told.is_empty()
    }

    /// Async and not composing (a compose canvas is always painted in place).
    pub fn is_async(&self) -> bool {
        self.async_on && self.compose.is_none()
    }
}

impl Node {
    pub fn new(kind: u32) -> Node {
        Node {
            kind,
            placed: false,
            rect: RectSpring::default(),
            land: Land::default(),
            z: Spring::new(0.0),
            opacity: Spring::new(1.0),
            curve: Curve::WindowResize,
            firm: false,
            radius: 0.0,
            color: [0.0, 0.0, 0.0, 1.0],
            color2: [0.0, 0.0, 0.0, 0.55],
            space: Space::Screen,
            material: Material::None,
            desktop: false,
            private: false,
            rim: false,
            shadow: false,
            ring_px: 2.0,
            holes: Vec::new(),
            hole_radius: 0.0,
            icon: String::new(),
            picture: None,
            picture_win: None,
            placement: None,
            picture_uv: [0.0, 0.0, 1.0, 1.0],
            desk: None,
            catch_pointer: false,
            fingers: false,
            catch_rects: None,
            drop_target: false,
            attach: None,
            fx_opacity: None,
            span: false,
            fx_curve: None,
            cover: None,
            canvas: None,
            shapes: None,
            order: None,
            view: None,
            bloom: None,
            glass: None,
            fused: Vec::new(),
            edge: None,
            reveal: None,
            reveal_size: None,
            glass_view: GlassView::Seen,
            stands_for: (0, 0.0),
            follow_from: None,
            follows: false,
        }
    }

    pub fn animating(&self) -> bool {
        self.land.pending()
            || !self.rect.is_settled()
            || !self.z.is_settled(0.0005)
            || !self.opacity.is_settled(0.002)
            || self.reveal.as_ref().is_some_and(|r| r.animating())
            || self.bloom.as_ref().is_some_and(|b| b.animating())
            || self.placement.as_ref().is_some_and(|p| p.animating())
            || self.fx_opacity.as_ref().is_some_and(|s| !s.is_settled(0.002))
    }
}

/// What an entry draws.
#[derive(Clone, PartialEq)]
pub enum What {
    Window(WinId),
    Layer { surface: LayerSurface, geo: Rectangle<i32, Logical> },
    /// A closed window's snapshot (index into wm.closing).
    Closing(usize),
    /// A closed layer surface's snapshot (index into wm.closing_layers).
    ClosingLayer(usize),
    /// The tile drag's outlines.
    Phantoms,
    /// The tile drag's card.
    DragCard,
    /// A session lock surface (the only thing shown while locked).
    Lock(smithay::reexports::wayland_server::protocol::wl_surface::WlSurface),
    /// An input method popup, under the text cursor of its parent.
    ImPopup(smithay::reexports::wayland_server::protocol::wl_surface::WlSurface),
    /// A plugin's node (key into wm.nodes).
    Node(u64),
}

/// One item as it is drawn this frame: its properties resolved (the
/// plugin's where it set them, the fallback's elsewhere).
#[derive(Clone, PartialEq)]
pub struct Entry {
    pub what: What,
    /// Part of the desktop picture (background and bottom layer surfaces):
    /// drawn first, whatever its height.
    pub desktop: bool,
    pub z: f32,
    /// Tie-break for equal heights: the old fixed stacking order.
    pub band: u8,
    /// Where it is drawn in the stack, if not at its height (ms_item
    /// order: a bar under window flights that still shadows as a popout).
    pub order: Option<f32>,
    /// Screen rect (output-relative, logical), after camera and zoom.
    pub rect: [f32; 4],
    pub radius: f32,
    /// The whole item.
    pub alpha: f32,
    /// The client's pixels only.
    pub content_alpha: f32,
    pub material: Material,
    pub rim: bool,
    pub shadow: bool,
    pub passthrough: bool,
    /// The overview's zoom (or 1).
    pub zoom: f32,
    /// Its rounded clip (off for fullscreen and plain layers).
    pub clip: bool,
    /// Holds the keyboard focus (the rim no longer shows it).
    #[allow(dead_code)]
    pub focused: bool,
    /// The glass ring's look: true for glass, false for an opaque item.
    pub glass_ring: bool,
    /// The rim's ring drawn (false: the edge bloom only, the client draws
    /// its own edge, MS_RIM_BLOOM).
    pub rim_ring: bool,
    /// Where its shadow, material and rim go (screen), if not its rect.
    pub shape: Option<[f32; 4]>,
    /// Scales its shadow.
    pub shadow_alpha: f32,
    /// Its glass and rim only (item_fx_opacity), on top of `alpha`.
    pub fx_alpha: f32,
    /// Its own px to the screen (origin x, y, scale x, y), before a
    /// reveal's follow shift: where nodes attached to it are drawn.
    pub local: Option<[f32; 4]>,
    /// A reveal: the content is cut to this box (screen) and radius.
    pub content_clip: Option<([f32; 4], f32)>,
    /// The box's outline beyond `radius` (screen), if it has one.
    pub outline: Option<Outline>,
    /// The content is cut to the box's outline, not content_clip's radius.
    pub content_outline: bool,
    /// A reveal's fill (RGBA, straight) under the content, in the box.
    pub fill: Option<[f32; 4]>,
    /// Where the fill isn't drawn (screen rect, radius): a content-own
    /// reveal's content, so a translucent window never shows it at full size.
    pub fill_hole: Option<([f32; 4], f32)>,
    /// Adaptive brightness: every colour it draws multiplied by this.
    pub gain: f32,
    /// A node's bodies (screen rect, radius): its shadow, glass and rim go
    /// round each of these, not its rect. Empty: the box.
    pub shapes: Vec<([f32; 4], f32)>,
    /// Where its glass is (screen rects inside its box, at most
    /// MAX_GLASS_BOXES): an app's blur region. Empty: the whole box.
    pub glass_boxes: Vec<[f32; 4]>,
    /// A node's own bloom (strength, reach px), instead of the global look.
    pub bloom: Option<(f32, f32)>,
    /// A node's own glass.
    pub glass: Option<NodeGlass>,
    /// node_fused_edges, on the screen: [side (1 left, 2 top, 3 right,
    /// 4 bottom), from, to (screen x along top/bottom, y along left/right),
    /// fillet], logical px. Empty: the core's own guesses.
    pub fused: Vec<[f32; 4]>,
    /// node_edge_outline, on the screen (logical px).
    pub edge: Option<std::sync::Arc<EdgeOutline>>,
}

impl Entry {
    /// The outline its content is cut to, if any: the box's, with a cut
    /// join kept (the item's own pixels over its neighbour stay: a top-bar
    /// segment's row on the strip it hangs its panel from).
    pub fn content_cut(&self) -> Option<Outline> {
        if !self.content_outline {
            return None;
        }
        self.outline.map(|o| Outline { cut: false, ..o })
    }

    /// Its place in the drawing order: `order` if set, else its height.
    pub fn stack(&self) -> f32 {
        self.order.unwrap_or(self.z)
    }

    /// The box its shadow, glass and rim are drawn around.
    pub fn box_rect(&self) -> [f32; 4] {
        self.shape.unwrap_or(self.rect)
    }

    /// Each body its shadow, glass and rim go round (rect, radius): a
    /// node's shapes, else the one box.
    pub fn bodies(&self) -> Vec<([f32; 4], f32)> {
        if self.shapes.is_empty() {
            vec![(self.box_rect(), self.radius)]
        } else {
            self.shapes.clone()
        }
    }

    /// Receives shadows from items above it.
    pub fn receives(&self) -> bool {
        !self.desktop
            && self.alpha > 0.5
            && matches!(self.what, What::Window(_) | What::Layer { .. } | What::Closing(_) | What::ClosingLayer(_) | What::Node(_))
    }
}

pub fn z_of(cfg: &ShadowConfig, lv: f32) -> f32 {
    shadow::z_for_level(cfg, lv)
}

fn hero_default_origin(r: [f32; 4]) -> [f32; 4] {
    let s = HERO_DEFAULT_SCALE;
    let (cx, cy) = (r[0] + r[2] / 2.0, r[1] + r[3] / 2.0);
    [cx - r[2] * s / 2.0, cy - r[3] * s / 2.0, r[2] * s, r[3] * s]
}

const BAND_DESKTOP: u8 = 0;
const BAND_WINDOW: u8 = 1;
const BAND_FLOATING: u8 = 2;
const BAND_CLOSING: u8 = 3;
const BAND_PHANTOMS: u8 = 4;
const BAND_TOP: u8 = 5;
const BAND_CARRIED: u8 = 6;
const BAND_CARD: u8 = 7;
/// A window at rest in full screen (render::cover).
pub const BAND_FULLSCREEN: u8 = 8;
const BAND_OVERLAY: u8 = 9;
const BAND_INPUT: u8 = 10;

/// A plain item drawing a bare surface tree (no shadow, glass or rim).
fn bare(what: What, z: f32, band: u8, rect: [f32; 4]) -> Entry {
    Entry {
        what,
        desktop: false,
        z,
        band,
        order: None,
        rect,
        radius: 0.0,
        alpha: 1.0,
        content_alpha: 1.0,
        material: Material::None,
        rim: false,
        shadow: false,
        passthrough: false,
        zoom: 1.0,
        clip: false,
        focused: false,
        glass_ring: false,
        rim_ring: true,
        shape: None,
        outline: None,
        content_outline: false,
        content_clip: None,
        fill: None,
        fill_hole: None,
        shadow_alpha: 1.0,
        fx_alpha: 1.0,
        gain: 1.0,
        local: None,
        shapes: Vec::new(),
        glass_boxes: Vec::new(),
        bloom: None,
        glass: None,
        fused: Vec::new(),
        edge: None,
    }
}

fn tree_size(surface: &smithay::reexports::wayland_server::protocol::wl_surface::WlSurface) -> (f32, f32) {
    let b = smithay::desktop::utils::bbox_from_surface_tree(surface, (0, 0));
    (b.size.w.max(1) as f32, b.size.h.max(1) as f32)
}

/// The scene of one output, bottom first.
pub fn build(wm: &Wm, cfg: &ShadowConfig, output: &Output, primary: bool) -> Vec<Entry> {
    let grid = output.current_scale().fractional_scale() as f32;
    let mut out: Vec<Entry> = Vec::with_capacity(32);
    // A locked session shows its lock surface and nothing else, once it
    // covers the screen (before, and while an unlock's surfaces leave, the
    // lock is drawn over the desktop: see the end).
    if wm.lock_hides_desktop() {
        if let Some((l, _)) = wm.lock_surfaces.iter().find(|(_, o)| o == output) {
            let s = l.wl_surface().clone();
            let (w, h) = tree_size(&s);
            let mut e = bare(What::Lock(s), 0.0, BAND_INPUT, [0.0, 0.0, w, h]);
            // UI: under the UI's shroud (the default cover).
            e.gain = wm.shroud.gain(None);
            out.push(e);
        }
        // The people page's pictures (desk_pictures.rs), on the login screen.
        for (id, n) in wm.nodes.iter().filter(|(_, n)| primary && n.placed && n.desk.is_some()) {
            let r = landed(&n.rect, &n.land, (0.0, 0.0), 1.0, grid);
            let mut e = bare(What::Node(*id), n.z.value.max(0.1), BAND_INPUT, r);
            (e.radius, e.alpha) = (n.radius, n.opacity.value.clamp(0.0, 1.0));
            if e.alpha > 0.002 {
                out.push(e);
            }
        }
        out.sort_by(|a, b| a.z.total_cmp(&b.z));
        return out;
    }
    let glass_rule = wm.tuning.glass_windows;
    let opacity_rule = wm.tuning.window_opacity;
    // An extra output (not the main one): its own windows, in its local px,
    // no strip, no overview. 0 on the main output.
    let extra = wm.outputs.iter().find(|m| m.name == output.name() && !m.primary);
    let extra_id = extra.map_or(0, |m| m.id);
    let extra_loc = extra.map_or((0.0, 0.0), |m| (m.rect.loc.x as f32, m.rect.loc.y as f32));
    let extra_size = extra.map_or((0.0, 0.0), |m| (m.rect.size.w as f32, m.rect.size.h as f32));

    // Layer surfaces (all outputs).
    {
        let map = layer_map_for_output(output);
        for kind in [Layer::Background, Layer::Bottom, Layer::Top, Layer::Overlay] {
            for l in map.layers_on(kind) {
                let Some(lg) = map.layer_geometry(l) else { continue };
                out.push(layer_entry(wm, cfg, l.clone(), kind, lg, grid));
            }
        }
    }

    if primary || extra_id != 0 {
        let visible = wm.visible_workspaces();
        let zoom = wm.zoom();
        let in_overview = extra_id == 0 && wm.overview_progress() > 0.01;
        for w in &wm.wins {
            // Each output its own windows (the main one: the strip's).
            if wm.win_output(w) != extra_id {
                continue;
            }
            let props = wm.items.get(&w.surface_id());
            let screen_fixed = w.screen_fixed;
            if !wm.in_view(w, &visible) {
                continue;
            }
            if !w.visible() || wm.drag_hides(w.id) {
                continue;
            }
            if w.minimized && !w.keep_drawn && w.mini.value <= 0.001 {
                continue;
            }
            let Some((rect, alpha)) = wm.window_screen_rect(w) else { continue };
            let carried = w.mini.value > 0.001;
            let resting_fullscreen = w.fullscreen && (extra_id != 0 || w.ws == wm.active_ws) && !in_overview && w.rect.is_settled();
            let plain = w.fullscreen;
            let (lv, band) = if resting_fullscreen {
                (1.9, BAND_FULLSCREEN)
            } else if carried {
                (level::CARRIED, BAND_CARRIED)
            } else if w.floating || screen_fixed {
                (level::WINDOW + 0.1, BAND_FLOATING)
            } else {
                (level::WINDOW, BAND_WINDOW)
            };
            let item_zoom = if resting_fullscreen || carried || screen_fixed { 1.0 } else { zoom };
            let rule_glass = glass_rule && !plain;
            let material = if !rule_glass {
                Material::None
            } else if w.floating && !in_overview && !carried {
                Material::Live
            } else {
                Material::Desktop
            };
            let mut e = Entry {
                what: What::Window(w.id),
                desktop: false,
                z: z_of(cfg, lv),
                band,
                order: None,
                rect,
                radius: if plain { 0.0 } else { wm.radius * item_zoom },
                alpha,
                content_alpha: if rule_glass { opacity_rule } else { 1.0 },
                material,
                rim: !plain,
                shadow: !plain,
                passthrough: false,
                zoom: item_zoom,
                clip: !plain,
                focused: wm.focus == Some(w.id),
                glass_ring: rule_glass,
                rim_ring: true,
                shape: None,
                outline: None,
                content_outline: false,
                content_clip: None,
                fill: None,
                fill_hole: None,
                shadow_alpha: 1.0,
                fx_alpha: 1.0,
                gain: 1.0,
                local: None,
                shapes: Vec::new(),
                glass_boxes: Vec::new(),
                bloom: None,
                glass: None,
                fused: Vec::new(),
                edge: None,
            };
            if let Some(p) = props {
                let g = w.geo_size();
                apply(&mut e, p, (g.w as f32, g.h as f32), grid);
                // (A declared outline in its rect's px is exact, beside the bar's: not snapped.)
                if !p.edge.as_ref().is_some_and(|eo| eo.rect_px) {
                    snap_whole(&mut e, (g.w as f32, g.h as f32), grid);
                }
            }
            out.push(e);
        }

        for (i, c) in wm.closing.iter().enumerate() {
            let on = if c.output != 0 && wm.extra_output(c.output).is_some() { c.output } else { 0 };
            if on != extra_id {
                continue;
            }
            let r = if on != 0 { c.rect } else { wm.to_screen(c.ws, c.rect) };
            let s = c.scale.value;
            let (cx, cy) = (r[0] + r[2] / 2.0, r[1] + r[3] / 2.0);
            let zoom = if on != 0 { 1.0 } else { wm.zoom() };
            out.push(Entry {
                what: What::Closing(i),
                desktop: false,
                z: z_of(cfg, c.level),
                band: BAND_CLOSING,
                order: None,
                rect: [cx - r[2] * s / 2.0, cy - r[3] * s / 2.0, r[2] * s, r[3] * s],
                radius: c.radius * zoom,
                alpha: c.alpha.value.clamp(0.0, 1.0),
                content_alpha: 1.0,
                material: if c.blur { Material::Desktop } else { Material::None },
                rim: true,
                shadow: true,
                passthrough: true,
                zoom,
                clip: true,
                focused: false,
                glass_ring: c.blur,
                rim_ring: true,
                shape: None,
                outline: None,
                content_outline: false,
                content_clip: None,
                fill: None,
                fill_hole: None,
                shadow_alpha: 1.0,
                fx_alpha: 1.0,
                gain: 1.0,
                local: None,
                shapes: Vec::new(),
                glass_boxes: Vec::new(),
                bloom: None,
                glass: None,
                fused: Vec::new(),
                edge: None,
            });
        }
        for (i, c) in wm.closing_layers.iter().enumerate().filter(|_| primary) {
            let p = c.progress.value.clamp(0.0, 1.0);
            let origin = c.origin.unwrap_or_else(|| hero_default_origin(c.rect));
            out.push(Entry {
                what: What::ClosingLayer(i),
                desktop: false,
                z: z_of(cfg, c.style.level.max(level::CHROME)),
                band: BAND_OVERLAY,
                order: None,
                rect: lerp_rect(origin, c.rect, p),
                radius: c.style.radius,
                alpha: smoothstep(0.0, 0.25, p),
                content_alpha: smoothstep(0.0, 0.55, p) / smoothstep(0.0, 0.25, p).max(1e-3),
                material: if c.style.blur { Material::Live } else { Material::None },
                rim: c.style.rim,
                shadow: true,
                passthrough: true,
                zoom: 1.0,
                clip: true,
                focused: false,
                glass_ring: true,
                rim_ring: true,
                shape: None,
                outline: None,
                content_outline: false,
                content_clip: None,
                fill: None,
                fill_hole: None,
                shadow_alpha: 1.0,
                fx_alpha: 1.0,
                gain: 1.0,
                local: None,
                shapes: Vec::new(),
                glass_boxes: Vec::new(),
                bloom: None,
                glass: None,
                fused: Vec::new(),
                edge: None,
            });
        }
        if primary && wm.drag.is_some() {
            out.push(Entry {
                what: What::Phantoms,
                desktop: false,
                z: z_of(cfg, level::WINDOW),
                band: BAND_PHANTOMS,
                order: None,
                rect: [0.0; 4],
                radius: 0.0,
                alpha: 1.0,
                content_alpha: 1.0,
                material: Material::None,
                rim: false,
                shadow: false,
                passthrough: true,
                zoom: 1.0,
                clip: false,
                focused: false,
                glass_ring: false,
                rim_ring: true,
                shape: None,
                outline: None,
                content_outline: false,
                content_clip: None,
                fill: None,
                fill_hole: None,
                shadow_alpha: 1.0,
                fx_alpha: 1.0,
                gain: 1.0,
                local: None,
                shapes: Vec::new(),
                glass_boxes: Vec::new(),
                bloom: None,
                glass: None,
                fused: Vec::new(),
                edge: None,
            });
            out.push(Entry {
                what: What::DragCard,
                desktop: false,
                z: z_of(cfg, level::CARRIED),
                band: BAND_CARD,
                order: None,
                rect: [0.0; 4],
                radius: 0.0,
                alpha: 1.0,
                content_alpha: 1.0,
                material: Material::Live,
                rim: true,
                shadow: true,
                passthrough: true,
                zoom: 1.0,
                clip: true,
                focused: false,
                glass_ring: true,
                rim_ring: true,
                shape: None,
                outline: None,
                content_outline: false,
                content_clip: None,
                fill: None,
                fill_hole: None,
                shadow_alpha: 1.0,
                fx_alpha: 1.0,
                gain: 1.0,
                local: None,
                shapes: Vec::new(),
                glass_boxes: Vec::new(),
                bloom: None,
                glass: None,
                fused: Vec::new(),
                edge: None,
            });
        }
    }

    // The plugin's nodes. On an extra output: those attached to its
    // windows, those in its space, and spanning screen nodes reaching it.
    if primary || extra_id != 0 {
        let items = out.len();
        for (id, n) in &wm.nodes {
            if !n.placed {
                continue;
            }
            // A stand-in goes where the node it is there for goes, on the main output only.
            let mut by = n;
            if n.glass_view == GlassView::Only {
                if !primary {
                    continue;
                }
                if n.stands_for.0 != 0 {
                    let Some(o) = wm.nodes.get(&n.stands_for.0).filter(|o| o.placed) else { continue };
                    by = o;
                }
            }
            let mut alpha = n.opacity.value.clamp(0.0, 1.0);
            if !std::ptr::eq(by, n) {
                alpha *= by.opacity.value.clamp(0.0, 1.0);
            }
            if alpha <= 0.002 {
                continue;
            }
            // Attached: in its item's own px, at its height plus the node's.
            // `nr`: its own rect now (its px, landed), which its shapes and reveal are relative to.
            let (mut rect, zoom, radius_k, z, order, nr) = match &by.attach {
                Some(sid) => {
                    let Some(it) = out[..items].iter().find(|e| entry_surface(wm, e).as_ref() == Some(sid)) else { continue };
                    let [ox, oy, kx, ky] = it.local.unwrap_or([it.rect[0], it.rect[1], 1.0, 1.0]);
                    let zoom = if (kx - 1.0).abs() < 1e-3 && (ky - 1.0).abs() < 1e-3 { 1.0 } else { kx };
                    let r = landed(&by.rect, &by.land, (ox, oy), zoom, grid);
                    ([ox + r[0] * kx, oy + r[1] * ky, r[2] * kx, r[3] * ky], it.zoom, kx.min(ky), it.z + by.z.value, it.order.map(|o| o + by.z.value), r)
                }
                None => match by.space {
                    Space::Output(o) if wm.extra_output(o).is_some() => {
                        if o != extra_id {
                            continue;
                        }
                        let r = landed(&by.rect, &by.land, (0.0, 0.0), 1.0, grid);
                        (r, 1.0, 1.0, by.z.value, by.order, r)
                    }
                    _ if extra_id != 0 => {
                        if !(by.span && by.space == Space::Screen) {
                            continue;
                        }
                        let own = landed(&by.rect, &by.land, (0.0, 0.0), 1.0, grid);
                        let (ox, oy) = wm.origin();
                        let r = [own[0] + ox - extra_loc.0, own[1] + oy - extra_loc.1, own[2], own[3]];
                        if r[0] >= extra_size.0 || r[1] >= extra_size.1 || r[0] + r[2] <= 0.0 || r[1] + r[3] <= 0.0 {
                            continue;
                        }
                        (r, 1.0, 1.0, by.z.value, by.order, own)
                    }
                    _ => {
                        let zoom = wm.space_zoom(by.space);
                        let own = landed(&by.rect, &by.land, (0.0, 0.0), zoom, grid);
                        (wm.map_space(by.space, own), zoom, zoom, by.z.value, by.order, own)
                    }
                },
            };
            if !std::ptr::eq(by, n) {
                let p = n.stands_for.1;
                let (kx, ky) = (rect[2] / nr[2].max(1.0) * p, rect[3] / nr[3].max(1.0) * p);
                rect = [rect[0] - kx, rect[1] - ky, rect[2] + 2.0 * kx, rect[3] + 2.0 * ky];
            }
            let mut entry = Entry {
                what: What::Node(*id),
                // Below z 0: part of the desktop, under its layers; or tagged desktop.
                desktop: n.desktop || z < 0.0,
                z,
                band: if n.desktop { BAND_DESKTOP } else { BAND_FLOATING },
                order,
                rect,
                radius: n.radius * radius_k,
                alpha,
                content_alpha: 1.0,
                material: n.material,
                rim: n.rim,
                shadow: n.shadow,
                // The pointer passes through, unless it catches it
                // (MS_NODE_SET_CATCH: surface_under stops there, no client gets it).
                passthrough: !n.catch_pointer,
                zoom,
                clip: true,
                focused: false,
                glass_ring: n.material != Material::None,
                rim_ring: true,
                shape: None,
                outline: None,
                content_outline: false,
                content_clip: None,
                fill: None,
                fill_hole: None,
                shadow_alpha: 1.0,
                fx_alpha: n.fx_opacity.as_ref().map_or(1.0, |f| f.value.clamp(0.0, 1.0)),
                gain: 1.0,
                local: None,
                shapes: Vec::new(),
                glass_boxes: Vec::new(),
                bloom: None,
                glass: None,
                fused: Vec::new(),
                edge: None,
            };
            // Its fused edges, node px to the screen (the reveal's own px for a revealed canvas).
            if !n.fused.is_empty() {
                let (sw, sh) = if n.reveal.is_some() { n.reveal_size.unwrap_or((nr[2], nr[3])) } else { (nr[2], nr[3]) };
                let kx = if sw > 0.0 { entry.rect[2] / sw } else { 1.0 };
                let ky = if sh > 0.0 { entry.rect[3] / sh } else { 1.0 };
                let r = entry.rect;
                entry.fused = n
                    .fused
                    .iter()
                    .map(|f| {
                        let along_x = f[0] == 2.0 || f[0] == 4.0;
                        let (o, k) = if along_x { (r[0], kx) } else { (r[1], ky) };
                        [f[0], o + f[1] * k, o + f[2] * k, f[3] * kx.min(ky)]
                    })
                    .collect();
            }
            // Its declared outline, the same way.
            if let Some(eo) = &n.edge {
                let (sw, sh) = if n.reveal.is_some() { n.reveal_size.unwrap_or((nr[2], nr[3])) } else { (nr[2], nr[3]) };
                let kx = if sw > 0.0 { entry.rect[2] / sw } else { 1.0 };
                let ky = if sh > 0.0 { entry.rect[3] / sh } else { 1.0 };
                entry.edge = Some(std::sync::Arc::new(eo.mapped((entry.rect[0], entry.rect[1]), kx, ky)));
            }
            match (&n.reveal, &n.shapes) {
                (Some(rv), _) => apply_reveal(&mut entry, rv, n.reveal_size.unwrap_or((nr[2], nr[3])), 0.0, false, grid),
                // Its bodies, in the node's own px to the screen.
                (None, Some(ss)) => {
                    let kx = if nr[2] > 0.0 { entry.rect[2] / nr[2] } else { 1.0 };
                    let ky = if nr[3] > 0.0 { entry.rect[3] / nr[3] } else { 1.0 };
                    entry.shapes = ss
                        .iter()
                        .map(|(q, rad)| ([entry.rect[0] + q[0] * kx, entry.rect[1] + q[1] * ky, q[2] * kx, q[3] * ky], rad * kx.min(ky)))
                        .collect();
                }
                (None, None) => {}
            }
            entry.glass = n.glass;
            entry.bloom = n.bloom.as_ref().map(|b| (b.strength.value, b.reach.value));
            out.push(entry);
        }
    }

    // Input method popups, under the text cursor of the surface they serve.
    for p in &wm.im_popups {
        if !p.alive() {
            continue;
        }
        let Some(parent) = p.get_parent() else { continue };
        let origin = out.iter().find_map(|e| match &e.what {
            What::Window(id) => wm.get(*id).filter(|w| w.toplevel().wl_surface() == &parent.surface).map(|w| {
                let g = w.window.geometry();
                [e.rect[0] - g.loc.x as f32, e.rect[1] - g.loc.y as f32]
            }),
            What::Layer { surface, .. } if surface.wl_surface() == &parent.surface => Some([e.rect[0], e.rect[1]]),
            _ => None,
        });
        let Some(o) = origin else { continue };
        // Pinned (the plugin's input_popup_pin): where the text cursor was.
        let t = wm.im_pin.unwrap_or_else(|| p.text_input_rectangle());
        let s = p.wl_surface().clone();
        let (w, h) = tree_size(&s);
        // Below the caret line; above it if that would run off the bottom
        // of the output, and kept within the output horizontally.
        let (ow, oh) = output
            .current_mode()
            .map(|m| {
                let s = output.current_transform().transform_size(m.size).to_f64().to_logical(output.current_scale().fractional_scale());
                (s.w as f32, s.h as f32)
            })
            .unwrap_or((f32::MAX, f32::MAX));
        let mut y = o[1] + (t.loc.y + t.size.h) as f32;
        if y + h > oh {
            y = (o[1] + t.loc.y as f32 - h).max(0.0);
        }
        let x = (o[0] + t.loc.x as f32).min(ow - w).max(0.0);
        let rect = [x, y, w, h];
        out.push(bare(What::ImPopup(s), z_of(cfg, level::NOTICE + 1.0), BAND_INPUT, rect));
    }

    // The lock client's reveal: its surface over everything, the desktop
    // showing through the hole it draws (opening a lock, after an unlock).
    let lock_list = if wm.locked { &wm.lock_surfaces } else { &wm.lock_leaving };
    if let Some((l, _)) = lock_list.iter().find(|(_, o)| o == output) {
        let s = l.wl_surface().clone();
        let (w, h) = tree_size(&s);
        out.push(bare(What::Lock(s), z_of(cfg, level::NOTICE + 2.0), BAND_INPUT, [0.0, 0.0, w, h]));
    }

    // Adaptive brightness: each item under as much of the shroud as the
    // plugin put it (its own cover, else the default).
    if wm.shroud.transmission < 0.9999 {
        for e in &mut out {
            let cover = match &e.what {
                What::Window(id) => wm.get(*id).and_then(|w| wm.items.get(&w.surface_id())).and_then(|p| p.cover),
                What::Layer { surface, .. } => wm.items.get(&surface.wl_surface().id()).and_then(|p| p.cover),
                What::Node(id) => wm.nodes.get(id).and_then(|n| n.cover),
                _ => None,
            };
            e.gain = wm.shroud.gain(cover);
        }
    }

    // A join stands for another surface's edge (a bar a sheet hangs from),
    // and surfaces land on whole physical pixels: snap the join's edges so
    // the fillets meet the edge as drawn (34 px at 1.25 is 42.5, drawn 43).
    let px = output.current_scale().fractional_scale() as f32;
    for e in &mut out {
        if let Some(o) = &mut e.outline {
            o.join = o.join.map(|j| {
                let snap = |v: f32| (v * px).round() / px;
                let (x0, y0) = (snap(j[0]), snap(j[1]));
                [x0, y0, snap(j[0] + j[2]) - x0, snap(j[1] + j[3]) - y0]
            });
        }
    }

    // Desktop items first, then by height; equal heights keep the old order.
    out.sort_by(|a, b| {
        b.desktop
            .cmp(&a.desktop)
            .then(a.stack().partial_cmp(&b.stack()).unwrap_or(std::cmp::Ordering::Equal))
            .then(a.band.cmp(&b.band))
    });
    out
}

fn layer_entry(wm: &Wm, cfg: &ShadowConfig, l: LayerSurface, kind: Layer, lg: Rectangle<i32, Logical>, grid: f32) -> Entry {
    let style: Option<LayerStyle> = wm.layer_styles.get(l.namespace()).copied();
    let id = l.wl_surface().id();
    let props = wm.items.get(&id);
    let anim = wm.layer_anims.get(&id);
    let p = anim.map(|a| a.progress.value).unwrap_or(1.0).clamp(0.0, 1.2);
    let real = rect_f(lg);
    let origin = anim.and_then(|a| a.origin).unwrap_or_else(|| hero_default_origin(real));
    let mut rect = if p < 1.0 { lerp_rect(origin, real, p) } else { real };
    if let Some(r) = props.and_then(|p| p.layer_rect.as_ref()) {
        rect = r.value();
    }
    // In a workspace or the camera's space (the desktop zoomed out).
    let space = props.and_then(|p| p.space).unwrap_or(Space::Screen);
    let zoom = wm.space_zoom(space);
    rect = wm.map_space(space, rect);
    let content_alpha = if p < 1.0 { smoothstep(0.0, 0.55, p) } else { 1.0 };
    let alpha = if p < 1.0 { smoothstep(0.0, 0.25, p) } else { 1.0 };
    let desktop = matches!(kind, Layer::Background | Layer::Bottom);
    let (band, floor) = match kind {
        Layer::Background | Layer::Bottom => (BAND_DESKTOP, 0.0),
        Layer::Top => (BAND_TOP, level::CHROME),
        Layer::Overlay => (BAND_OVERLAY, level::POPOUT),
    };
    let mut e = match style {
        Some(st) => Entry {
            what: What::Layer { surface: l, geo: lg },
            desktop,
            z: z_of(cfg, if desktop { st.level } else { st.level.max(floor) }),
            band,
            order: None,
            rect,
            radius: st.radius * zoom,
            alpha,
            content_alpha: content_alpha / alpha.max(1e-3),
            material: if !st.blur {
                Material::None
            } else if kind == Layer::Overlay {
                Material::Live
            } else {
                Material::Desktop
            },
            rim: st.rim,
            shadow: true,
            passthrough: false,
            zoom,
            clip: true,
            focused: false,
            glass_ring: true,
            rim_ring: true,
            shape: None,
            outline: None,
            content_outline: false,
            content_clip: None,
            fill: None,
            fill_hole: None,
            shadow_alpha: 1.0,
            fx_alpha: 1.0,
            gain: 1.0,
            local: None,
            shapes: Vec::new(),
        glass_boxes: Vec::new(),
            bloom: None,
            glass: None,
            fused: Vec::new(),
            edge: None,
        },
        None => Entry {
            what: What::Layer { surface: l, geo: lg },
            desktop,
            z: z_of(cfg, floor),
            band,
            order: None,
            rect,
            radius: 0.0,
            alpha: content_alpha,
            content_alpha: 1.0,
            material: Material::None,
            rim: false,
            shadow: false,
            passthrough: false,
            zoom,
            clip: false,
            focused: false,
            glass_ring: false,
            rim_ring: true,
            shape: None,
            outline: None,
            content_outline: false,
            content_clip: None,
            fill: None,
            fill_hole: None,
            shadow_alpha: 1.0,
            fx_alpha: 1.0,
            gain: 1.0,
            local: None,
            shapes: Vec::new(),
        glass_boxes: Vec::new(),
            bloom: None,
            glass: None,
            fused: Vec::new(),
            edge: None,
        },
    };
    if let Some(p) = props {
        apply(&mut e, p, (lg.size.w as f32, lg.size.h as f32), grid);
    }
    e
}

/// How far a surface spanning `at..at+len` (one axis) moves so a box at
/// `box_at..box_at+box_len` stays on it: by the box's edge past it, the
/// farther one if both are (a box bigger than the surface); else 0.
fn follow_edge(at: f32, len: f32, box_at: f32, box_len: f32) -> f32 {
    let past_lo = at - box_at;
    let past_hi = (box_at + box_len) - (at + len);
    if past_lo <= 0.0 && past_hi <= 0.0 {
        0.0
    } else if past_hi >= past_lo {
        past_hi
    } else {
        -past_lo
    }
}

/// A window within a physical pixel of its own size is drawn 1:1 (render's
/// surface_tree_in): its rect goes on the pixel grid at that size, and its
/// reveal's box, content cut and the nodes riding it move with it, so its
/// glass and frame meet the drawn surface on the same pixels.
fn snap_whole(e: &mut Entry, size: (f32, f32), grid: f32) {
    let near = |a: f32, b: f32| (a - b).abs() * grid < 1.0;
    if !near(e.rect[2], size.0) || !near(e.rect[3], size.1) {
        return;
    }
    let (ow, oh) = (e.rect[2], e.rect[3]);
    let x = (e.rect[0] * grid).round() / grid;
    let y = (e.rect[1] * grid).round() / grid;
    let (dx, dy) = (x - e.rect[0], y - e.rect[1]);
    e.rect = [x, y, size.0, size.1];
    let shift = |r: [f32; 4]| [r[0] + dx, r[1] + dy, r[2], r[3]];
    if let Some(l) = e.local.as_mut() {
        *l = [l[0] + dx, l[1] + dy, l[2] * size.0 / ow.max(1.0), l[3] * size.1 / oh.max(1.0)];
    }
    if let Some(o) = e.outline.as_mut() {
        o.join = o.join.map(shift);
    }
    e.shape = e.shape.map(shift);
    for b in e.glass_boxes.iter_mut() {
        *b = shift(*b);
    }
    for f in e.fused.iter_mut() {
        let d = if f[0] == 2.0 || f[0] == 4.0 { dx } else { dy };
        f[1] += d;
        f[2] += d;
    }
    if let Some(eo) = e.edge.as_mut() {
        *eo = std::sync::Arc::new(eo.mapped((dx, dy), 1.0, 1.0));
    }
    e.content_clip = e.content_clip.map(|(c, r)| (shift(c), r));
    e.fill_hole = e.fill_hole.map(|(h, r)| (shift(h), r));
}

/// The wl_surface an entry draws, if it's a window or a layer surface.
fn entry_surface(wm: &Wm, e: &Entry) -> Option<smithay::reexports::wayland_server::backend::ObjectId> {
    match &e.what {
        What::Window(id) => wm.get(*id).map(|w| w.toplevel().wl_surface().id()),
        What::Layer { surface, .. } => Some(surface.wl_surface().id()),
        _ => None,
    }
}

/// A spring rect now (logical px), its rest steered onto the pixel grid as
/// it lands (Land): each edge of the rest onto the whole physical pixel it
/// falls on with `origin` (where its coordinates start) on its own pixel,
/// so it stays rigid with whatever it rides, moving or not. `grid`:
/// physical px per logical px. Zoomed (`zoom` not 1: resampled anyway) it
/// isn't steered.
pub fn landed(r: &RectSpring, land: &Land, origin: (f32, f32), zoom: f32, grid: f32) -> [f32; 4] {
    let (v, t) = (r.value(), r.target());
    if grid <= 0.0 || (zoom - 1.0).abs() > 1e-3 {
        return v;
    }
    let d = (0..4).map(|i| (v[i] - t[i]).abs()).fold(0.0f32, f32::max) * grid;
    let k = land.weight() * land_weight(d);
    if k <= 0.0 {
        return v;
    }
    let snap = |o: f32, x: f32| {
        let o = (o * grid).round() / grid;
        ((o + x) * grid).round() / grid - o
    };
    let (x0, y0) = (snap(origin.0, t[0]), snap(origin.1, t[1]));
    let (x1, y1) = (snap(origin.0, t[0] + t[2]), snap(origin.1, t[1] + t[3]));
    [v[0] + (x0 - t[0]) * k, v[1] + (y0 - t[1]) * k, v[2] + (x1 - x0 - t[2]) * k, v[3] + (y1 - y0 - t[3]) * k]
}

/// A reveal's box, content cut, outline and fill on an entry. `size`: the
/// px the reveal's coordinates are relative to (a surface's, a node's own).
/// `top`: px of them over it that are its too (its titlebar, the plugin's).
fn apply_reveal(e: &mut Entry, rv: &Reveal, size: (f32, f32), top: f32, follow: bool, grid: f32) {
    let kx = if size.0 > 0.0 { e.rect[2] / size.0 } else { 1.0 };
    let ky = if size.1 > 0.0 { e.rect[3] / size.1 } else { 1.0 };
    let map = |s: [f32; 4]| [e.rect[0] + s[0] * kx, e.rect[1] + s[1] * ky, s[2].max(0.0) * kx, s[3].max(0.0) * ky];
    // The box and the content edge land on the pixel grid with the item
    // (at its own size; stretched, it's resampled anyway).
    let zoom = if (kx - 1.0).abs() < 1e-3 && (ky - 1.0).abs() < 1e-3 { 1.0 } else { kx };
    let origin = (e.rect[0], e.rect[1]);
    let b = map(landed(&rv.rect, &rv.land, origin, zoom, grid));
    e.shape = Some(b);
    e.content_clip = Some((map(landed(&rv.content, &rv.land, origin, zoom, grid)), rv.content_radius.value.max(0.0) * kx.min(ky)));
    e.radius = rv.radius.value.max(0.0) * kx.min(ky);
    if let Some(o) = &rv.outline {
        let o = o.value();
        let k = kx.min(ky);
        let o = Outline { corners: o.corners.map(|c| c * k), join: o.join.map(map), fillet: o.fillet * k, cut: o.cut };
        // One radius where only one fits (receivers, peers).
        e.radius = o.max_corner();
        e.outline = Some(o);
        e.content_outline = !rv.content_own;
    }
    e.fill = (rv.fill[3] > 0.001).then_some(rv.fill);
    e.clip = false;
    if rv.content_own && rv.outline.is_none() {
        e.fill_hole = e.content_clip;
    }
    // A box gone past the surface (flying off it to a tray tile, a
    // spring's overshoot, a popout's button outside it) drags the
    // surface along by its farthest edge: never an empty box. The box,
    // its outline and the content's cut stay where they are. (A canvas
    // doesn't follow: its texture is the content, and stays in place under
    // a box that starts beside it, a popout's button outside it.)
    if follow {
        e.rect[0] += follow_edge(e.rect[0], e.rect[2], b[0], b[2]);
        let top = top * ky;
        e.rect[1] += follow_edge(e.rect[1] - top, e.rect[3] + top, b[1], b[3]);
    }
}

/// The plugin's properties over the fallback's. `size`: the surface's own
/// size (logical), which item-local values (the shape) are relative to.
fn apply(e: &mut Entry, p: &ItemProps, size: (f32, f32), grid: f32) {
    // MS_EDGE_RECT_PX: its outline and reveal in its rect's px (a window
    // whose surface lags its rect: stretched, the arcs would break apart).
    let rect_px = p.edge.as_ref().is_some_and(|eo| eo.rect_px);
    let size = if rect_px { (e.rect[2], e.rect[3]) } else { size };
    let kx = if size.0 > 0.0 { e.rect[2] / size.0 } else { 1.0 };
    let ky = if size.1 > 0.0 { e.rect[3] / size.1 } else { 1.0 };
    e.local = Some([e.rect[0], e.rect[1], kx, ky]);
    if let Some((s, radius)) = p.shape {
        let kx = if size.0 > 0.0 { e.rect[2] / size.0 } else { 1.0 };
        let ky = if size.1 > 0.0 { e.rect[3] / size.1 } else { 1.0 };
        e.shape = Some([e.rect[0] + s[0] * kx, e.rect[1] + s[1] * ky, s[2] * kx, s[3] * ky]);
        e.radius = radius * kx.min(ky);
        // The client draws its own box inside the buffer: no clip.
        e.clip = false;
    }
    if let Some(boxes) = &p.glass_boxes {
        e.glass_boxes = boxes.iter().map(|b| [e.rect[0] + b[0] * kx, e.rect[1] + b[1] * ky, b[2] * kx, b[3] * ky]).collect();
    }
    // Its declared outline, item px to the screen (before a reveal's follow
    // shift moves the rect: the outline, like the box, stays where it is).
    if let Some(eo) = &p.edge {
        e.edge = Some(std::sync::Arc::new(eo.mapped((e.rect[0], e.rect[1]), kx, ky)));
    }
    if let Some(rv) = &p.reveal {
        // (In its rect's px the box is where the plugin wants it: a surface lagging its rect isn't
        // dragged along by it, then snapped back when the reveal ends.)
        apply_reveal(e, rv, size, p.frame_top, !rect_px, grid);
    }
    // Its corners one by one (a reveal has a shape of its own).
    if let Some(c) = p.corners.filter(|_| p.reveal.is_none()) {
        e.outline = Some(Outline { corners: c.map(|c| c * e.zoom), join: None, fillet: 0.0, cut: false });
        e.content_outline = true;
    }
    if let Some(a) = p.shadow_strength {
        e.shadow_alpha = a;
    }
    if let Some(z) = &p.z {
        e.z = z.value;
    }
    if let Some(o) = p.order {
        e.order = Some(o);
    }
    if let Some(r) = p.radius {
        e.radius = r * e.zoom;
        e.clip = true;
    }
    if let Some(m) = p.material {
        e.material = m;
        e.glass_ring = m != Material::None;
    }
    if let Some(r) = p.rim {
        e.rim = r;
    }
    if let Some(r) = p.rim_ring {
        e.rim_ring = r;
    }
    if let Some(o) = &p.opacity {
        e.alpha *= o.value.clamp(0.0, 1.0);
    }
    if let Some(c) = p.content_opacity {
        e.content_alpha = c;
    }
    if let Some(f) = &p.fx_opacity {
        e.fx_alpha = f.value.clamp(0.0, 1.0);
    }
    if let Some(s) = p.shadow {
        e.shadow = s;
    }
    if let Some(t) = p.passthrough {
        e.passthrough = t;
    }
}

/// Something a shadow falls on, or that casts one onto a rim.
#[derive(Clone, Copy, PartialEq)]
pub struct Under {
    pub rect: [f32; 4],
    pub radius: f32,
    pub z: f32,
    /// Its rim band (px inside its edge, px outside): a shadow leaves it
    /// alone, the rim shades its own reflection.
    pub ring_in: f32,
    pub ring_out: f32,
}

impl Entry {
    /// The rim's band: 1 px just inside glass. None without a rim: an
    /// opaque item, one that draws its own edge, or one whose glass is in
    /// boxes (their rims aren't its outline's).
    pub fn ring(&self) -> (f32, f32) {
        if !self.rim || !self.rim_ring || !self.glass_ring || self.material == Material::None || !self.glass_boxes.is_empty() {
            (0.0, 0.0)
        } else {
            (1.0 * self.zoom.max(0.3), 0.0)
        }
    }
}

/// Heights this close count as the same level.
pub const PEER_Z_EPS: f32 = 0.01;

/// The receivers under entry `i` that its shadow area touches where it
/// shows (`screen`, logical): at most `max`, the highest first. With more
/// than `max` the ones the shadow covers most win: an off-screen body (the
/// display frame's casters) or a thin one (a split handle) must not take
/// a window's place, or the shadow falls on that window at the desktop's
/// depth.
pub fn receivers(scene: &[Entry], i: usize, area: [f32; 4], screen: [f32; 4], max: usize) -> Vec<Under> {
    let me = &scene[i];
    let Some(vis) = intersect(area, screen) else { return Vec::new() };
    let mut found: Vec<(f32, Under)> = Vec::new();
    for e in scene[..i].iter().rev() {
        if !e.receives() || e.z >= me.z {
            continue;
        }
        let (ring_in, ring_out) = e.ring();
        for (r, radius) in e.bodies() {
            if let Some(o) = intersect(r, vis) {
                found.push((o[2] * o[3], Under { rect: r, radius, z: e.z, ring_in, ring_out }));
            }
        }
    }
    if found.len() > max {
        // Keep the largest, in their order (stable: the highest first).
        let mut idx: Vec<usize> = (0..found.len()).collect();
        idx.sort_by(|&a, &b| found[b].0.total_cmp(&found[a].0));
        idx.truncate(max);
        idx.sort_unstable();
        return idx.into_iter().map(|k| found[k].1).collect();
    }
    found.into_iter().map(|(_, u)| u).collect()
}

/// The overlap of two rects (x, y, w, h), if any.
pub fn intersect(a: [f32; 4], b: [f32; 4]) -> Option<[f32; 4]> {
    let (x0, y0) = (a[0].max(b[0]), a[1].max(b[1]));
    let (x1, y1) = ((a[0] + a[2]).min(b[0] + b[2]), (a[1] + a[3]).min(b[1] + b[3]));
    (x1 > x0 && y1 > y0).then(|| [x0, y0, x1 - x0, y1 - y0])
}

#[cfg(test)]
mod tests {
    use super::follow_edge;

    #[test]
    fn a_box_past_the_surface_drags_it() {
        assert_eq!(follow_edge(0.0, 100.0, 10.0, 50.0), 0.0); // inside
        assert_eq!(follow_edge(0.0, 100.0, 80.0, 50.0), 30.0); // past the far edge
        assert_eq!(follow_edge(0.0, 100.0, -20.0, 50.0), -20.0); // past the near edge
        assert_eq!(follow_edge(0.0, 100.0, 500.0, 40.0), 440.0); // flown off it
        assert_eq!(follow_edge(0.0, 100.0, -10.0, 140.0), 30.0); // bigger: the farther edge
        // With a titlebar of 52 px over it: the two whole stay where they are.
        assert_eq!(follow_edge(0.0 - 52.0, 100.0 + 52.0, -52.0, 152.0), 0.0);
    }

    use super::landed;
    use crate::wm::Land;
    use stillwater_common::motion::{self, Curve, RectSpring, Style};

    const DT: f32 = 1.0 / 120.0;

    fn on_pixel(v: f32, grid: f32) -> bool {
        ((v * grid) - (v * grid).round()).abs() < 1e-3
    }

    /// The x of each frame of a spring heading for `t` from 0, drawn landed.
    fn run(t: [f32; 4], grid: f32) -> Vec<[f32; 4]> {
        let spec = motion::spec(Curve::Hero, Style::default());
        let mut r = RectSpring::new([0.0, 0.0, 10.0, 10.0]);
        let mut land = Land::default();
        r.set_target(t);
        land.moved();
        (0..240)
            .map(|_| {
                land.tick(DT);
                r.update(DT, spec);
                landed(&r, &land, (0.0, 0.0), 1.0, grid)
            })
            .collect()
    }

    #[test]
    fn a_spring_rest_lands_on_a_pixel_without_a_hitch() {
        for grid in [1.0, 1.25, 2.0] {
            let xs = run([10.3, 20.6, 100.4, 50.2], grid);
            let last = xs.last().unwrap();
            assert!(on_pixel(last[0], grid) && on_pixel(last[1], grid), "rests at {last:?} at {grid}");
            assert!(on_pixel(last[0] + last[2], grid) && on_pixel(last[1] + last[3], grid), "far edges at {last:?} at {grid}");
            // No frame jumps much farther than its neighbours (a hitch is a spike).
            let d: Vec<f32> = xs.windows(2).map(|p| (p[1][0] - p[0][0]).abs()).collect();
            for i in 1..d.len() - 1 {
                assert!(d[i] <= d[i - 1].max(d[i + 1]) * 1.5 + 0.05, "frame {i} hitches at {grid}: {:?}", &d[i - 1..=i + 1]);
            }
        }
    }

    #[test]
    fn a_fraction_placed_outright_stays_where_it_was_put() {
        let mut r = RectSpring::new([0.0; 4]);
        let mut land = Land::default();
        let t = [10.3, 20.6, 100.4, 50.2];
        r.reset(t);
        land.placed(true);
        assert_eq!(landed(&r, &land, (0.0, 0.0), 1.0, 1.0), t);
        // Whole px placed outright land at once, as they always did.
        land.placed(false);
        let l = landed(&r, &land, (0.0, 0.0), 1.0, 1.0);
        assert!(on_pixel(l[0], 1.0) && on_pixel(l[1], 1.0));
    }

    #[test]
    fn a_target_chased_every_frame_is_not_stepped() {
        // A card on a spring after the pointer: the rest moves every frame,
        // so rounding it would move the card a whole pixel at a time.
        let spec = motion::spec(Curve::Hero, Style::default());
        let mut r = RectSpring::new([0.0, 0.0, 128.0, 128.0]);
        let mut land = Land::default();
        for i in 0..240 {
            r.set_target([i as f32 * 0.37, 0.0, 128.0, 128.0]);
            land.moved();
            land.tick(DT);
            r.update(DT, spec);
            let l = landed(&r, &land, (0.0, 0.0), 1.0, 1.0);
            assert!((l[0] - r.value()[0]).abs() < 0.02, "frame {i}: {} drawn at {}", r.value()[0], l[0]);
        }
    }

    #[test]
    fn rigid_with_what_it_rides() {
        // A box in a moving item's px lands relative to the pixel the item's
        // corner is on: the same box wherever between pixels the item is.
        let mut r = RectSpring::new([0.0; 4]);
        let land = Land::default();
        r.reset([3.4, 5.6, 20.2, 10.0]);
        let a = landed(&r, &land, (100.1, 50.0), 1.0, 1.0);
        let b = landed(&r, &land, (100.4, 50.0), 1.0, 1.0);
        assert_eq!(a, b);
        // Zoomed it isn't steered.
        assert_eq!(landed(&r, &land, (100.1, 50.0), 0.85, 1.0), r.value());
    }
}
