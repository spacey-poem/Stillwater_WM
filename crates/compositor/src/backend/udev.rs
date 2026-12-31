//! The installable session: a TTY, KMS/DRM through libseat, libinput.
//! One GPU (the primary one) renders every output; frames are driven by
//! vblank and only drawn when something changed or moves.
//!
//! The other display cards (a second GPU's connectors, a USB or virtual
//! display adapter) only show: each has its own KMS device here (`Card`), its
//! pictures drawn by the primary GPU into linear buffers both can read
//! (`CardAllocator`). Cards and monitors come and go with udev's events.

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::Instant;

use smithay::backend::allocator::gbm::{GbmAllocator, GbmBuffer, GbmBufferFlags, GbmDevice};
use smithay::backend::allocator::{Allocator, Fourcc, Modifier};
use smithay::backend::drm::compositor::{FrameFlags, PrimaryPlaneElement, RenderFrameResult};
use smithay::backend::drm::exporter::gbm::GbmFramebufferExporter;
use smithay::backend::drm::output::{DrmOutput, DrmOutputManager, DrmOutputRenderElements};
use smithay::backend::drm::{DrmDevice, DrmDeviceFd, DrmDeviceNotifier, DrmEvent, DrmEventMetadata, DrmEventTime, DrmNode, NodeType};
use smithay::backend::egl::{EGLContext, EGLDisplay};
use smithay::backend::input::InputEvent;
use smithay::backend::libinput::{LibinputInputBackend, LibinputSessionInterface};
use smithay::backend::renderer::element::{Element, RenderElementPresentationState as Presented, RenderingReason};
use smithay::backend::renderer::gles::GlesRenderer;
use smithay::backend::renderer::{ImportDma, ImportMemWl, PresentationMode};
use smithay::backend::session::libseat::LibSeatSession;
use smithay::backend::session::{Event as SessionEvent, Session};
use smithay::backend::udev::{primary_gpu, UdevBackend, UdevEvent};
use smithay::desktop::utils::OutputPresentationFeedback;
use smithay::output::{Mode as WlMode, Output, PhysicalProperties, Scale};
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::reexports::calloop::{EventLoop, RegistrationToken};
use smithay::reexports::drm::control::{connector, crtc, property, Device as ControlDevice, Mode as DrmMode, ModeTypeFlags};
use smithay::reexports::input::Libinput;
use smithay::reexports::rustix::fs::OFlags;
use smithay::reexports::wayland_protocols::wp::linux_dmabuf::zv1::server::zwp_linux_dmabuf_feedback_v1::TrancheFlags;
use smithay::reexports::wayland_server::backend::GlobalId;
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::utils::DeviceFd;
use smithay::wayland::dmabuf::{DmabufFeedback, DmabufFeedbackBuilder};
use smithay::input::pointer::CursorImageStatus;
use smithay_drm_extras::drm_scanner::{DrmScanEvent, DrmScanner};

use crate::render::cover::Shown;
use crate::render::{compose, FrameInput, OutputElement, CLEAR_COLOR};
use crate::backend::Dirty;
use crate::state::{Backend, State};

type Manager = DrmOutputManager<
    CardAllocator,
    GbmFramebufferExporter<DrmDeviceFd>,
    (),
    DrmDeviceFd,
>;
type Out = DrmOutput<
    CardAllocator,
    GbmFramebufferExporter<DrmDeviceFd>,
    (),
    DrmDeviceFd,
>;

/// `ramp` (r, g, b of n each) resampled to the CRTC's LUT; None = bypass
/// (GAMMA_LUT cleared, else an identity ramp on a legacy-only driver).
/// False if the CRTC has no LUT.
fn load_gamma(dev: &impl ControlDevice, crtc: crtc::Handle, ramp: Option<&[u16]>) -> std::io::Result<bool> {
    let n = dev.get_crtc(crtc)?.gamma_length() as usize;
    if n < 2 {
        return Ok(false);
    }
    let channels = match ramp {
        Some(ramp) => {
            let m = ramp.len() / 3;
            [0, 1, 2].map(|c| resample(&ramp[c * m..(c + 1) * m], n))
        }
        None => {
            let props = dev.get_properties(crtc)?.as_hashmap(dev)?;
            if let Some(lut) = props.get("GAMMA_LUT") {
                dev.set_property(crtc, lut.handle(), 0)?;
                return Ok(true);
            }
            let identity: Vec<u16> = (0..n).map(|i| (i * 65535 / (n - 1)) as u16).collect();
            [identity.clone(), identity.clone(), identity]
        }
    };
    dev.set_gamma(crtc, &channels[0], &channels[1], &channels[2])?;
    Ok(true)
}

/// `src` (≥ 2 entries, evenly spread over 0..1) at `n` points, linearly.
fn resample(src: &[u16], n: usize) -> Vec<u16> {
    let last = (src.len() - 1) as f64;
    (0..n)
        .map(|i| {
            let x = i as f64 * last / (n - 1) as f64;
            let j = (x.floor() as usize).min(src.len() - 2);
            let f = x - j as f64;
            (src[j] as f64 * (1.0 - f) + src[j + 1] as f64 * f).round() as u16
        })
        .collect()
}

/// `struct drm_color_ctm`: a 3×3 matrix, row-major, each entry S31.32
/// sign-magnitude (bit 63 the sign, the rest the magnitude × 2³²).
#[repr(C)]
struct DrmColorCtm {
    matrix: [u64; 9],
}

fn ctm_entry(v: f64) -> u64 {
    let mag = (v.abs() * 4_294_967_296.0).round() as u64 & !(1u64 << 63);
    if v < 0.0 { mag | (1u64 << 63) } else { mag }
}

/// The CRTC's colour matrix for `saturation_pct` (100 = none: the property
/// cleared, so the hardware bypasses the stage). Returns false when the CRTC
/// has no CTM.
fn load_ctm(dev: &impl ControlDevice, crtc: crtc::Handle, prop: Option<property::Handle>, saturation_pct: i32) -> std::io::Result<bool> {
    let Some(prop) = prop else { return Ok(false) };
    let Some(m) = crate::state::saturation_matrix(saturation_pct) else {
        dev.set_property(crtc, prop, 0)?;
        return Ok(true);
    };
    let blob = DrmColorCtm { matrix: m.map(ctm_entry) };
    let value = dev.create_property_blob(&blob)?;
    let id: u64 = value.into();
    let set = dev.set_property(crtc, prop, id);
    // The CRTC's state holds its own reference to the blob now.
    let _ = dev.destroy_property_blob(id);
    set?;
    Ok(true)
}

const FORMATS: [Fourcc; 2] = [Fourcc::Argb8888, Fourcc::Abgr8888];

/// Where a card's scanout buffers come from. The primary GPU's own: itself.
/// Another card's: linear buffers of the primary GPU, which the card imports;
/// for one that can't (its screens need memory of its own), `own` turns to
/// the card's memory, which the primary GPU then draws into.
#[derive(Clone, Debug)]
struct CardAllocator {
    shared: GbmAllocator<DrmDeviceFd>,
    own: Option<GbmAllocator<DrmDeviceFd>>,
    /// Use `own`; shared by every copy (each output's swapchain has one).
    use_own: Arc<AtomicBool>,
}

impl Allocator for CardAllocator {
    type Buffer = GbmBuffer;
    type Error = std::io::Error;

    fn create_buffer(&mut self, width: u32, height: u32, fourcc: Fourcc, modifiers: &[Modifier]) -> std::io::Result<GbmBuffer> {
        match self.own.as_mut() {
            Some(own) if self.use_own.load(Ordering::Relaxed) => own.create_buffer(width, height, fourcc, modifiers),
            _ => self.shared.create_buffer(width, height, fourcc, modifiers),
        }
    }
}

/// A card's device number (udev's), and one of its CRTCs: two cards may
/// have CRTCs of the same number.
type CardId = libc::dev_t;
type SurfaceId = (CardId, crtc::Handle);

/// A display card: the primary GPU or any other with connectors.
struct Card {
    path: PathBuf,
    fd: DrmDeviceFd,
    manager: Manager,
    scanner: DrmScanner,
    use_own: Arc<AtomicBool>,
    /// Its vblanks' event source.
    token: RegistrationToken,
}

struct Surface {
    output: Output,
    drm_output: Out,
    connector: connector::Handle,
    modes: Vec<DrmMode>,
    gamma_supported: bool,
    gamma: Option<Vec<u16>>,
    /// The CRTC's CTM property (None: no colour matrix, so no saturation).
    ctm: Option<property::Handle>,
    /// Saturation through the CTM, percent (100: none).
    saturation_pct: i32,
    global: Option<GlobalId>,
    /// A frame is queued and its vblank hasn't come yet.
    pending: bool,
    /// What changed since its last frame was drawn.
    dirty: Dirty,
    /// Who wants to know when the queued frame is seen: told at its vblank.
    feedback: Option<OutputPresentationFeedback>,
    /// An idle-frame timer is set (one at a time).
    idle_timer: bool,
    /// The full-screen window that was told what this monitor can read (udev_tell_formats).
    told: Option<u64>,
}

pub struct UdevData {
    pub session: LibSeatSession,
    pub renderer: Option<GlesRenderer>,
    /// The primary GPU, its render node and memory.
    primary: CardId,
    render_node: DrmNode,
    gbm: Option<GbmDevice<DrmDeviceFd>>,
    cards: HashMap<CardId, Card>,
    surfaces: HashMap<SurfaceId, Surface>,
    libinput: Libinput,
    /// The keyboards and pointers it has open, for secure input.
    pub grabs: std::rc::Rc<std::cell::RefCell<crate::secure_input::Grabs>>,
    /// The input devices there are (input_config applies to them all).
    devices: Vec<smithay::reexports::input::Device>,
    /// The plugin's colour ramp (r, g, b of n each; None = LUT bypass),
    /// loaded into every CRTC's gamma LUT (`State::set_output_gamma`).
    gamma: Option<Vec<u16>>,
    /// A motion's next step is waiting on a timer at the next vblank's
    /// time (no frame was queued whose vblank would bring it).
    anim_timer: bool,
    /// A card or monitor came while another session had the screen (nothing
    /// can be opened or lit then): looked for on the way back.
    missed_hotplug: bool,
}

impl UdevData {
    /// The session has the screen.
    pub fn active(&self) -> bool {
        self.session.is_active()
    }

    /// Variable refresh on or off, with the output's next frame.
    pub fn use_vrr(&mut self, output: &Output, on: bool) -> Result<(), String> {
        let s = self.surfaces.values_mut().find(|s| &s.output == output).ok_or("no such monitor")?;
        s.dirty = Dirty::Full;
        s.drm_output.with_compositor(|c| c.use_vrr(on)).map_err(|e| e.to_string())
    }

    fn load_gamma_all(&self) -> usize {
        self.surfaces.keys().filter(|c| self.load_gamma(**c)).count()
    }

    /// The ramp into one CRTC's LUT, and its saturation into the CTM (each a
    /// blocking commit of its own: the kernel waits for a queued flip,
    /// DrmCompositor's commits leave both be). True if the LUT took it.
    fn load_gamma(&self, id: SurfaceId) -> bool {
        let (card, crtc) = id;
        let Some(manager) = self.cards.get(&card).map(|c| &c.manager) else { return false };
        if !self.session.is_active() {
            return false;
        }
        let ramp = self
            .surfaces
            .get(&id)
            .and_then(|s| s.gamma.as_deref())
            .or(self.gamma.as_deref());
        if let Some(s) = self.surfaces.get(&id) {
            if let Err(err) = load_ctm(manager.device(), crtc, s.ctm, s.saturation_pct) {
                tracing::warn!("colour matrix on {crtc:?}: {err}");
            }
        }
        match load_gamma(manager.device(), crtc, ramp) {
            Ok(took) => took,
            Err(err) => {
                tracing::warn!("gamma LUT on {crtc:?}: {err}");
                false
            }
        }
    }

    pub fn change_vt(&mut self, vt: i32) {
        if let Err(err) = self.session.change_vt(vt) {
            tracing::warn!("VT switch failed: {err}");
        }
    }

    /// Light the lock keys' LEDs (Caps, Num, Scroll) on every keyboard.
    pub fn set_leds(&mut self, leds: smithay::input::keyboard::LedState) {
        let leds: smithay::reexports::input::Led = leds.into();
        for d in &mut self.devices {
            if d.has_capability(smithay::reexports::input::DeviceCapability::Keyboard) {
                d.led_update(leds);
            }
        }
    }
}

pub fn init(event_loop: &mut EventLoop<'static, State>, state: &mut State) -> anyhow::Result<()> {
    let (session, notifier) = LibSeatSession::new().map_err(|e| anyhow::anyhow!("libseat session: {e}"))?;
    let seat_name = session.seat();

    let path = primary_gpu(&seat_name)
        .ok()
        .flatten()
        .or_else(|| smithay::backend::udev::all_gpus(&seat_name).ok()?.into_iter().next())
        .ok_or_else(|| anyhow::anyhow!("no GPU found"))?;
    let node = DrmNode::from_path(&path).map_err(|e| anyhow::anyhow!("drm node: {e}"))?;
    tracing::info!("GPU: {}", path.display());

    // Its devices are ours to grab while a card has the keyboard (secure_input.rs).
    let grabs = std::rc::Rc::new(std::cell::RefCell::new(crate::secure_input::Grabs::default()));
    let interface: LibinputSessionInterface<LibSeatSession> = session.clone().into();
    let mut libinput = Libinput::new_with_udev(crate::secure_input::GrabbingInterface { inner: interface, grabs: grabs.clone() });
    libinput.udev_assign_seat(&seat_name).map_err(|_| anyhow::anyhow!("libinput seat"))?;

    state.backend = Backend::Udev(UdevData {
        session,
        renderer: None,
        primary: node.dev_id(),
        render_node: node.node_with_type(NodeType::Render).and_then(|n| n.ok()).unwrap_or(node),
        gbm: None,
        cards: HashMap::new(),
        surfaces: HashMap::new(),
        libinput: libinput.clone(),
        grabs,
        devices: Vec::new(),
        gamma: None,
        anim_timer: false,
        missed_hotplug: false,
    });

    // Input.
    event_loop
        .handle()
        .insert_source(LibinputInputBackend::new(libinput), |mut event, _, state: &mut State| {
            match &mut event {
                InputEvent::DeviceAdded { device } => {
                    crate::input::configure_device(device, &state.input_cfg);
                    if smithay::backend::input::Device::has_capability(device, smithay::backend::input::DeviceCapability::Touch) {
                        let output = device.output_name().map(str::to_owned);
                        state.touch_added(smithay::backend::input::Device::id(device), output);
                    }
                    // (libinput says next if it is folded; not if it isn't.)
                    if device.switch_has_switch(smithay::reexports::input::event::switch::Switch::TabletMode) == Ok(true) {
                        state.folds.insert(smithay::backend::input::Device::id(device), false);
                    }
                    if smithay::backend::input::Device::has_capability(device, smithay::backend::input::DeviceCapability::TabletTool) {
                        // One that is the screen itself can be calibrated, one beside it can't.
                        let (output, direct) = (device.output_name().map(str::to_owned), device.config_calibration_has_matrix());
                        state.pen_added(smithay::backend::input::Device::id(device), output, direct, &(&*device).into());
                    }
                    if let Backend::Udev(u) = &mut state.backend {
                        u.devices.push(device.clone());
                        // A keyboard plugged in later shows the locks already on.
                        if let Some(kb) = state.seat.get_keyboard() {
                            u.set_leds(kb.led_state());
                        }
                    }
                }
                InputEvent::DeviceRemoved { device } => {
                    if let Backend::Udev(u) = &mut state.backend {
                        u.devices.retain(|d| d != device);
                    }
                    state.folds.remove(&smithay::backend::input::Device::id(device));
                    if smithay::backend::input::Device::has_capability(device, smithay::backend::input::DeviceCapability::Touch) {
                        state.touch_cancel();
                    }
                    if smithay::backend::input::Device::has_capability(device, smithay::backend::input::DeviceCapability::TabletTool) {
                        state.pen_gone();
                        smithay::wayland::tablet_manager::TabletSeatTrait::tablet_seat(&state.seat).remove_tablet(&(&*device).into());
                    }
                }
                _ => {}
            }
            state.process_input_event(event);
        })
        .map_err(|e| anyhow::anyhow!("libinput source: {e}"))?;

    // VT switches.
    event_loop
        .handle()
        .insert_source(notifier, |event, _, state: &mut State| {
            let Backend::Udev(u) = &mut state.backend else { return };
            match event {
                SessionEvent::PauseSession => {
                    tracing::info!("session paused");
                    u.libinput.suspend();
                    for c in u.cards.values_mut() {
                        c.manager.pause();
                    }
                }
                SessionEvent::ActivateSession => {
                    tracing::info!("session resumed");
                    let _ = u.libinput.resume();
                    for c in u.cards.values_mut() {
                        if let Err(err) = c.manager.activate(false) {
                            tracing::warn!("{}: drm activate: {err}", c.path.display());
                        }
                    }
                    for s in u.surfaces.values_mut() {
                        s.pending = false;
                    }
                    // Whoever had the VT may have left their own LUT.
                    u.load_gamma_all();
                    let missed = std::mem::take(&mut u.missed_hotplug);
                    state.needs_redraw = true;
                    state.fx.output_changed();
                    if missed {
                        state.udev_look_again();
                    }
                }
            }
        })
        .map_err(|e| anyhow::anyhow!("session source: {e}"))?;

    // Cards and monitors coming and going. Listening starts before the cards
    // there are now are opened, so none slips in between.
    let udev = UdevBackend::new(&seat_name).map_err(|e| anyhow::anyhow!("udev: {e}"))?;
    let cards: Vec<(CardId, PathBuf)> = udev.device_list().map(|(id, p)| (id, p.to_path_buf())).collect();
    state.udev_add_primary(node.dev_id(), &path)?;
    for (id, path) in cards {
        state.udev_card_found(id, &path);
    }
    event_loop
        .handle()
        .insert_source(udev, |event, _, state: &mut State| match event {
            UdevEvent::Added { device_id, path } => state.udev_card_found(device_id, &path),
            UdevEvent::Changed { device_id } => state.udev_card_changed(device_id),
            UdevEvent::Removed { device_id } => state.udev_card_removed(device_id),
        })
        .map_err(|e| anyhow::anyhow!("udev source: {e}"))?;
    Ok(())
}

/// A card's connectors as sysfs knows them: (there are some, one may have a
/// monitor). Asked before opening a card: that can wake a sleeping GPU and
/// keep it awake, for nothing if it has no screens.
fn card_connectors(sysfs: &Path, card: &str) -> (bool, bool) {
    let prefix = format!("{card}-");
    let mut found = (false, false);
    for e in std::fs::read_dir(sysfs).into_iter().flatten().flatten() {
        if !e.file_name().to_string_lossy().starts_with(&prefix) {
            continue;
        }
        let Ok(status) = std::fs::read_to_string(e.path().join("status")) else { continue };
        found.0 = true;
        // "unknown" may be one.
        found.1 |= status.trim() != "disconnected";
    }
    found
}

fn sysfs_connectors(path: &Path) -> (bool, bool) {
    let card = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    card_connectors(Path::new("/sys/class/drm"), &card)
}

impl State {
    /// The primary GPU: what renders everything, and its own monitors.
    fn udev_add_primary(&mut self, id: CardId, path: &Path) -> anyhow::Result<()> {
        let (fd, drm, notifier) = self.udev_open(path)?;
        let gbm = GbmDevice::new(fd.clone()).map_err(|e| anyhow::anyhow!("gbm: {e}"))?;
        let display = unsafe { EGLDisplay::new(gbm.clone()) }.map_err(|e| anyhow::anyhow!("egl display: {e}"))?;
        let context = EGLContext::new(&display).map_err(|e| anyhow::anyhow!("egl context: {e}"))?;
        let mut renderer = unsafe { GlesRenderer::new(context) }.map_err(|e| anyhow::anyhow!("gles: {e}"))?;

        let Backend::Udev(u) = &mut self.backend else { unreachable!() };
        let render_node = u.render_node;
        let use_own = Arc::new(AtomicBool::new(false));
        let allocator = CardAllocator {
            shared: GbmAllocator::new(gbm.clone(), GbmBufferFlags::RENDERING | GbmBufferFlags::SCANOUT),
            own: None,
            use_own: use_own.clone(),
        };
        let exporter = GbmFramebufferExporter::new(gbm.clone(), Some(render_node));
        let render_formats = renderer.egl_context().dmabuf_render_formats().clone();
        let manager = DrmOutputManager::new(drm, allocator, exporter, Some(gbm.clone()), FORMATS, render_formats);

        let formats = renderer.dmabuf_formats();
        let global = match DmabufFeedbackBuilder::new(render_node.dev_id(), formats.clone()).build() {
            Ok(feedback) => self.dmabuf_state.create_global_with_default_feedback::<State>(&self.display_handle, &feedback),
            Err(_) => self.dmabuf_state.create_global::<State>(&self.display_handle, formats),
        };
        self.dmabuf_global = Some(global);
        // Explicit sync (linux-drm-syncobj-v1) on the first device that can wait on syncobjs.
        if self.syncobj_state.is_none() && smithay::wayland::drm_syncobj::supports_syncobj_eventfd(&fd) {
            self.syncobj_state = Some(smithay::wayland::drm_syncobj::DrmSyncobjState::new::<State>(&self.display_handle, fd.clone()));
            tracing::info!("explicit sync: linux-drm-syncobj-v1 on");
        }
        self.shm_state.update_formats(renderer.shm_formats());
        self.fx.init(&mut renderer);

        u.renderer = Some(renderer);
        u.gbm = Some(gbm);
        self.udev_start_card(id, path, fd, manager, use_own, notifier)
    }

    /// Any other card: its monitors, drawn by the primary GPU.
    fn udev_add_secondary(&mut self, id: CardId, path: &Path) -> anyhow::Result<()> {
        let (fd, drm, notifier) = self.udev_open(path)?;
        let gbm = GbmDevice::new(fd.clone()).map_err(|e| anyhow::anyhow!("gbm: {e}"))?;
        let Backend::Udev(u) = &mut self.backend else { unreachable!() };
        let (Some(renderer), Some(primary_gbm)) = (u.renderer.as_ref(), u.gbm.as_ref()) else { anyhow::bail!("no primary GPU") };
        let flags = GbmBufferFlags::RENDERING | GbmBufferFlags::SCANOUT | GbmBufferFlags::LINEAR;
        let use_own = Arc::new(AtomicBool::new(false));
        let allocator = CardAllocator {
            shared: GbmAllocator::new(primary_gbm.clone(), flags),
            own: Some(GbmAllocator::new(gbm.clone(), flags)),
            use_own: use_own.clone(),
        };
        // Linear only: the one layout two GPUs surely agree on.
        let formats: Vec<_> = renderer.egl_context().dmabuf_render_formats().iter().copied().filter(|f| f.modifier == Modifier::Linear).collect();
        if formats.is_empty() {
            anyhow::bail!("the primary GPU can't draw into linear buffers");
        }
        // No client buffers straight to its planes (they're the primary GPU's,
        // tiled), and no cursor plane: both are drawn into the picture.
        let exporter = GbmFramebufferExporter::new(gbm, None);
        let manager = DrmOutputManager::new(drm, allocator, exporter, None, FORMATS, formats);
        self.udev_start_card(id, path, fd, manager, use_own, notifier)
    }

    fn udev_open(&mut self, path: &Path) -> anyhow::Result<(DrmDeviceFd, DrmDevice, DrmDeviceNotifier)> {
        let Backend::Udev(u) = &mut self.backend else { unreachable!() };
        let fd = u
            .session
            .open(path, OFlags::RDWR | OFlags::CLOEXEC | OFlags::NOCTTY | OFlags::NONBLOCK)
            .map_err(|e| anyhow::anyhow!("open {}: {e}", path.display()))?;
        let fd = DrmDeviceFd::new(DeviceFd::from(fd));
        let (drm, notifier) = DrmDevice::new(fd.clone(), true).map_err(|e| anyhow::anyhow!("drm device: {e}"))?;
        Ok((fd, drm, notifier))
    }

    fn udev_start_card(&mut self, id: CardId, path: &Path, fd: DrmDeviceFd, manager: Manager, use_own: Arc<AtomicBool>, notifier: DrmDeviceNotifier) -> anyhow::Result<()> {
        let token = self
            .loop_handle
            .insert_source(notifier, move |event, meta, state: &mut State| match event {
                DrmEvent::VBlank(crtc) => state.udev_vblank((id, crtc), meta.take()),
                DrmEvent::Error(err) => tracing::warn!("drm: {err}"),
            })
            .map_err(|e| anyhow::anyhow!("drm source: {e}"))?;
        let Backend::Udev(u) = &mut self.backend else { unreachable!() };
        u.cards.insert(id, Card { path: path.to_path_buf(), fd, manager, scanner: DrmScanner::new(), use_own, token });
        self.udev_scan_connectors(id);
        Ok(())
    }

    fn udev_card_open(&self, id: CardId) -> bool {
        matches!(&self.backend, Backend::Udev(u) if u.cards.contains_key(&id))
    }

    /// The session is on screen; if not, udev_look_again() comes later.
    fn udev_can_hotplug(&mut self) -> bool {
        let Backend::Udev(u) = &mut self.backend else { return false };
        let active = u.session.is_active();
        u.missed_hotplug |= !active;
        active
    }

    /// Every card and its monitors, as at start: after events were missed.
    fn udev_look_again(&mut self) {
        let Backend::Udev(u) = &self.backend else { return };
        for id in u.cards.keys().copied().collect::<Vec<_>>() {
            self.udev_scan_connectors(id);
        }
        let Backend::Udev(u) = &self.backend else { return };
        for path in smithay::backend::udev::all_gpus(u.session.seat()).unwrap_or_default() {
            if let Ok(node) = DrmNode::from_path(&path) {
                self.udev_card_found(node.dev_id(), &path);
            }
        }
    }

    /// A card is there (at start, or plugged in): opened if it has a monitor;
    /// else left asleep until udev says something changed on it.
    fn udev_card_found(&mut self, id: CardId, path: &Path) {
        if self.udev_card_open(id) || !self.udev_can_hotplug() {
            return;
        }
        match sysfs_connectors(path) {
            (_, true) => self.udev_open_secondary(id, path),
            (true, false) => tracing::info!("display card {}: no monitor on it yet", path.display()),
            (false, _) => tracing::info!("display card {}: no connectors, left alone", path.display()),
        }
    }

    /// Something changed on a card: usually a monitor plugged in or out.
    fn udev_card_changed(&mut self, id: CardId) {
        if !self.udev_can_hotplug() {
            return;
        }
        if self.udev_card_open(id) {
            self.udev_scan_connectors(id);
            return;
        }
        // Not only when sysfs shows a monitor: some drivers update that only
        // when the card is asked.
        let Some(path) = DrmNode::from_dev_id(id).ok().and_then(|n| n.dev_path()) else { return };
        if sysfs_connectors(&path).0 {
            self.udev_open_secondary(id, &path);
        }
    }

    fn udev_open_secondary(&mut self, id: CardId, path: &Path) {
        tracing::info!("display card {}: opening", path.display());
        // Never fatal: the session goes on without it.
        if let Err(err) = self.udev_add_secondary(id, path) {
            tracing::warn!("display card {}: not usable: {err}", path.display());
        }
    }

    /// A card was unplugged: its monitors go with it.
    fn udev_card_removed(&mut self, id: CardId) {
        let Backend::Udev(u) = &mut self.backend else { return };
        let Some(card) = u.cards.remove(&id) else { return };
        let gone: Vec<SurfaceId> = u.surfaces.keys().filter(|s| s.0 == id).copied().collect();
        tracing::info!("display card {}: removed, with {} monitor(s)", card.path.display(), gone.len());
        if id == u.primary {
            tracing::error!("that was the GPU that draws everything: the session can't go on drawing");
        }
        for s in gone {
            self.udev_disconnect(s);
        }
        self.loop_handle.remove(card.token);
        let Card { fd, manager, .. } = card;
        drop(manager);
        // Given back to the seat once nothing else holds it.
        let device = fd.device_fd();
        drop(fd);
        let closed: Result<std::os::fd::OwnedFd, _> = device.try_into();
        match (closed, &mut self.backend) {
            (Ok(fd), Backend::Udev(u)) => {
                if let Err(err) = u.session.close(fd) {
                    tracing::debug!("closing the card: {err}");
                }
            }
            _ => tracing::debug!("the card's descriptor is still in use; it closes with its last user"),
        }
        self.outputs_changed();
    }

    fn udev_scan_connectors(&mut self, id: CardId) {
        let Backend::Udev(u) = &mut self.backend else { return };
        let Some(card) = u.cards.get_mut(&id) else { return };
        let events = match card.scanner.scan_connectors(card.manager.device()) {
            Ok(r) => r.into_iter().collect::<Vec<_>>(),
            Err(err) => {
                tracing::warn!("{}: connector scan: {err}", card.path.display());
                return;
            }
        };
        for ev in events {
            match ev {
                DrmScanEvent::Connected { connector, crtc: Some(crtc) } => self.udev_connect(id, connector, crtc),
                DrmScanEvent::Disconnected { crtc: Some(crtc), .. } => self.udev_disconnect((id, crtc)),
                _ => {}
            }
        }
        // A monitor's own menu can turn it on or off: the kernel tells of that as of a plug.
        let here: Vec<(SurfaceId, Output)> = match &self.backend {
            Backend::Udev(u) => u.surfaces.iter().filter(|(s, _)| s.0 == id).map(|(s, v)| (*s, v.output.clone())).collect(),
            _ => Vec::new(),
        };
        for (sid, output) in here {
            let can = self.udev_vrr_can(sid);
            self.vrr_found(&output, can, false);
        }
        self.outputs_changed();
    }

    fn udev_connect(&mut self, card_id: CardId, connector: connector::Info, crtc: crtc::Handle) {
        let scale = self.config_scale();
        let dh = self.display_handle.clone();
        let Backend::Udev(u) = &mut self.backend else { return };
        let (Some(card), Some(renderer)) = (u.cards.get_mut(&card_id), u.renderer.as_mut()) else { return };
        let manager = &mut card.manager;
        // The kernel numbers connectors across the cards, so names don't
        // repeat; should a driver not, the later one gets its card's name.
        let mut name = format!("{}-{}", connector.interface().as_str(), connector.interface_id());
        if self.outputs.iter().any(|o| o.name() == name) {
            name = format!("{name}-{}", card.path.file_name().unwrap_or_default().to_string_lossy());
        }
        let modes = connector.modes().to_vec();
        let Some(preferred_mode) = modes
            .iter()
            .find(|m| m.mode_type().contains(ModeTypeFlags::PREFERRED))
            .or_else(|| modes.first())
            .copied()
        else {
            return;
        };
        let persisted = crate::config::load_persisted_monitors();
        let saved = persisted.get(&name);
        let mode = saved
            .and_then(|s| match (s.width, s.height) {
                (Some(w), Some(h)) => pick_drm_mode(&modes, w, h, s.refresh_mhz.unwrap_or(0)),
                _ => None,
            })
            .unwrap_or(preferred_mode);
        let transform = saved
            .and_then(|s| s.transform.as_deref())
            .and_then(crate::state::parse_transform)
            .unwrap_or(smithay::utils::Transform::Normal);
        let scale = saved
            .and_then(|s| s.scale)
            .unwrap_or(scale)
            .clamp(0.5, 4.0);
        let gamma_supported = manager
            .device()
            .get_crtc(crtc)
            .map(|c| c.gamma_length() >= 2)
            .unwrap_or(false);
        let ctm = manager
            .device()
            .get_properties(crtc)
            .ok()
            .and_then(|props| props.as_hashmap(manager.device()).ok())
            .and_then(|props| props.get("CTM").map(|p| p.handle()));
        tracing::info!("output {name}: gamma LUT {gamma_supported}, colour matrix {}", ctm.is_some());
        let saturation_pct = if ctm.is_some() {
            saved.and_then(|s| s.saturation_pct).unwrap_or(100).clamp(0, 200)
        } else {
            100
        };
        let mon_gamma = saved.and_then(|s| {
            let tk = s.color_temperature_k.unwrap_or(6500);
            let ct = s.contrast_pct.unwrap_or(100);
            let gm = s.gamma_pct.unwrap_or(100);
            let inv = s.invert_colors.unwrap_or(false);
            crate::state::color_adjustment_ramp(tk, ct, gm, inv, 1024)
        });
        let preferred_wl = WlMode::from(preferred_mode);
        let wl_mode = WlMode::from(mode);
        let (pw, ph) = connector.size().unwrap_or((0, 0));
        let output = Output::new(
            name.clone(),
            PhysicalProperties {
                size: (pw as i32, ph as i32).into(),
                subpixel: connector.subpixel().into(),
                make: "Unknown".into(),
                model: name.clone(),
            },
        );
        for m in &modes {
            output.add_mode(WlMode::from(*m));
        }
        output.set_preferred(preferred_wl);
        output.change_current_state(Some(wl_mode), Some(transform), Some(Scale::Fractional(scale)), Some((0, 0).into()));
        let mut init = || {
            manager.initialize_output::<_, OutputElement>(crtc, mode, &[connector.handle()], &output, None, renderer, &DrmOutputRenderElements::default())
        };
        let mut drm_output = init();
        if let (Err(err), true) = (&drm_output, card_id != u.primary && !card.use_own.load(Ordering::Relaxed)) {
            tracing::info!("output {name}: can't show the primary GPU's buffers ({err}); trying the card's own");
            card.use_own.store(true, Ordering::Relaxed);
            drm_output = init();
            if drm_output.is_err() {
                // The card's other outputs may be fine with the shared ones.
                card.use_own.store(false, Ordering::Relaxed);
            }
        }
        let drm_output = match drm_output {
            Ok(o) => o,
            Err(err) => {
                tracing::warn!("output {name}: {err}");
                return;
            }
        };
        let global = output.create_global::<State>(&dh);
        tracing::info!("output {name}: {}x{}@{}", wl_mode.size.w, wl_mode.size.h, wl_mode.refresh);
        let has_gamma = mon_gamma.is_some() || u.gamma.is_some() || saturation_pct != 100;
        u.surfaces.insert((card_id, crtc), Surface { output: output.clone(), drm_output, connector: connector.handle(), modes, gamma_supported, gamma: mon_gamma, ctm, saturation_pct, global: Some(global), pending: false, dirty: Dirty::Full, feedback: None, idle_timer: false, told: None });
        if has_gamma {
            u.load_gamma((card_id, crtc));
        }
        let can = self.udev_vrr_can((card_id, crtc));
        self.vrr_found(&output, can, true);
        let tears = self.udev_tear_can((card_id, crtc));
        self.tear_found(&output, tears);
        self.outputs.push(output);
        self.needs_redraw = true;
    }

    /// Whether the driver has flips that don't wait.
    fn udev_tear_can(&self, id: SurfaceId) -> bool {
        use smithay::reexports::drm::{Device as _, DriverCapability as Cap};
        let Backend::Udev(u) = &self.backend else { return false };
        u.surfaces.get(&id).is_some_and(|s| s.drm_output.with_compositor(|c| c.surface().get_driver_capability(Cap::AtomicASyncPageFlip)).is_ok_and(|v| v == 1))
    }

    /// What the monitor and its driver say about variable refresh.
    fn udev_vrr_can(&self, id: SurfaceId) -> crate::vrr::Can {
        use smithay::backend::drm::VrrSupport;
        let Backend::Udev(u) = &self.backend else { return Default::default() };
        let Some(s) = u.surfaces.get(&id) else { return Default::default() };
        match s.drm_output.with_compositor(|c| c.vrr_supported(s.connector)) {
            Ok(VrrSupport::Supported) => crate::vrr::Can::Yes,
            Ok(VrrSupport::RequiresModeset) => crate::vrr::Can::Switch,
            Ok(VrrSupport::NotSupported) => crate::vrr::Can::No,
            Err(err) => {
                tracing::debug!("output {}: variable refresh: {err}", s.output.name());
                crate::vrr::Can::No
            }
        }
    }

    fn udev_disconnect(&mut self, id: SurfaceId) {
        let Backend::Udev(u) = &mut self.backend else { return };
        if let Some(mut s) = u.surfaces.remove(&id) {
            tracing::info!("output {}: gone", s.output.name());
            self.output_gone(&s.output, s.global.take());
        }
    }

    /// A queued frame is on the monitor. `meta`: when, as the kernel says.
    fn udev_vblank(&mut self, id: SurfaceId, meta: Option<DrmEventMetadata>) {
        let clock_now = self.clock.now();
        let now = Instant::now();
        let Backend::Udev(u) = &mut self.backend else { return };
        let Some(s) = u.surfaces.get_mut(&id) else { return };
        let torn = s.drm_output.with_compositor(|c| c.pending_frame().is_some_and(|f| f.presentation_mode == PresentationMode::Async));
        if let Err(err) = s.drm_output.frame_submitted() {
            tracing::debug!("frame_submitted: {err:?}");
        }
        let kernel = match &meta {
            Some(DrmEventMetadata { time: DrmEventTime::Monotonic(t), .. }) => *t,
            _ => std::time::Duration::ZERO,
        };
        // (One that tore is seen from now on; the kernel gives the last vblank's time.)
        let at = if torn { now } else { crate::clock::from_kernel(kernel, clock_now.into(), now) };
        let gap = if torn { crate::clock::torn(&s.output, at) } else { crate::clock::shown(&s.output, at) };
        if let Some(gap) = gap.filter(|_| self.fx.cover(&s.output).is_some()) {
            self.stats.record_gap(gap);
        }
        if let Some(mut fb) = s.feedback.take() {
            use smithay::reexports::wayland_protocols::wp::presentation_time::server::wp_presentation_feedback::Kind;
            // The same moment on the clock programs are told of. (A driver without times: now.)
            let clock_at = std::time::Duration::from(clock_now) + at.saturating_duration_since(now) - now.saturating_duration_since(at);
            let known = if torn { Kind::empty() } else if at == now { Kind::Vsync } else { Kind::Vsync | Kind::HwClock | Kind::HwCompletion };
            fb.presented::<_, smithay::utils::Monotonic>(clock_at, crate::clock::refresh(&s.output), meta.map_or(0, |m| m.sequence as u64), known);
        }
        s.pending = false;
        let output = s.output.clone();
        self.vrr_frame(&output, true);
        self.tear_shown(&output, torn);
        self.udev_render_if_needed();
    }

    /// Keeps `feedback` until the frame just queued for `output` is seen; back if none is on its way
    /// (a virtual output, a frame that couldn't be queued, another backend).
    pub fn udev_feedback_later(&mut self, output: &Output, feedback: OutputPresentationFeedback) -> Option<OutputPresentationFeedback> {
        if let Backend::Udev(u) = &mut self.backend {
            if let Some(s) = u.surfaces.values_mut().find(|s| s.pending && &s.output == output) {
                s.feedback = Some(feedback);
                return None;
            }
        }
        Some(feedback)
    }

    pub fn udev_render_if_needed(&mut self) {
        let ready = match &self.backend {
            Backend::Udev(u) if u.session.is_active() => u.surfaces.values().any(|s| !s.pending),
            _ => return,
        };
        if !ready && self.virtual_outputs.is_empty() {
            return;
        }
        self.vrr_sync();
        // Motions are stepped to when this frame will be on screen (the
        // next vblank), not to whenever the loop woke: every displayed frame
        // moves by exactly one refresh, and a wake-up between vblanks steps
        // nothing (so it can't redraw for a motion that didn't move).
        let present = self.udev_present_time();
        self.tick_animations_at(present);
        if self.needs_redraw || self.cursor_moved {
            // Every output owes a frame; one whose last is still in flight
            // draws it after its vblank.
            let what = if self.needs_redraw { Dirty::Full } else { Dirty::Cursor };
            self.cursor_moved = false;
            // A glass source switch still fading wants the next frame too.
            self.needs_redraw = self.fx.fading;
            if let Backend::Udev(u) = &mut self.backend {
                for s in u.surfaces.values_mut() {
                    s.dirty = s.dirty.max(what);
                }
            }
            self.virtual_mark(what);
        }
        let owing: Vec<(SurfaceId, Output)> = match &self.backend {
            Backend::Udev(u) => u.surfaces.iter().filter(|(_, s)| !s.pending && s.dirty != Dirty::No).map(|(id, s)| (*id, s.output.clone())).collect(),
            _ => return,
        };
        // A game sets its monitor's pace: what isn't its own waits for its next frame (vrr.rs).
        let mut held: Option<Instant> = None;
        for (id, output) in owing {
            if let Some(until) = self.vrr_hold(&output) {
                held = Some(held.map_or(until, |h| h.min(until)));
                continue;
            }
            let Backend::Udev(u) = &mut self.backend else { return };
            let Some(s) = u.surfaces.get_mut(&id) else { continue };
            let what = std::mem::replace(&mut s.dirty, Dirty::No);
            self.cursor_only_frame = what == Dirty::Cursor;
            self.udev_render(id);
        }
        self.virtual_render();
        // Still moving: the next step comes with the next vblank. A queued
        // frame's vblank brings it; with none queued (the frame drew
        // nothing: a motion off screen, or one that didn't change a pixel)
        // a timer at that vblank's time does, instead of every loop wake-up
        // composing again unpaced.
        // Likewise what was asked for while that frame was made (a canvas
        // damaged by its own paint, a glass switch still fading): if the
        // frame drew nothing there is no vblank to bring it, and it would
        // stand until some input woke the loop. Not while every output is off.
        let lit = match &self.backend {
            Backend::Udev(u) => u.surfaces.values().any(|s| !self.output_power.is_off(&s.output)),
            _ => false,
        };
        if self.wm.is_moving() || (self.needs_redraw && lit) {
            self.arm_anim_timer(present);
        }
        if let Some(until) = held {
            self.arm_anim_timer(until);
        }
        // A frame that failed is still owed (udev_render marked it).
        if lit && self.udev_frame_owed() {
            self.arm_anim_timer(Instant::now() + std::time::Duration::from_millis(50));
        }
    }

    /// An output that could draw now and wasn't given what it owes.
    fn udev_frame_owed(&self) -> bool {
        let Backend::Udev(u) = &self.backend else { return false };
        u.surfaces.values().any(|s| !s.pending && s.dirty != Dirty::No && !self.output_power.is_off(&s.output))
    }

    /// When a frame queued now is seen on the main monitor.
    fn udev_present_time(&self) -> Instant {
        let now = Instant::now();
        self.primary_output().map_or_else(|| now + self.frame_interval(), |o| crate::clock::next(o, now))
    }

    /// Wakes the loop at `at` for a motion's next step, unless a queued
    /// frame's vblank will (one timer at a time).
    fn arm_anim_timer(&mut self, at: Instant) {
        let Backend::Udev(u) = &mut self.backend else { return };
        if u.anim_timer || u.surfaces.values().any(|s| s.pending) {
            return;
        }
        u.anim_timer = true;
        let _ = self.loop_handle.insert_source(Timer::from_deadline(at), |_, _, state: &mut State| {
            if let Backend::Udev(u) = &mut state.backend {
                u.anim_timer = false;
            }
            state.udev_render_if_needed();
            TimeoutAction::Drop
        });
    }

    fn udev_render(&mut self, id: SurfaceId) {
        let _at = crate::crash::drawing();
        // Canvases damaged since the last frame, painted first (once: the
        // next output's call finds nothing pending).
        self.plugin_paint_canvases();
        let t0 = Instant::now();
        let output = match &self.backend {
            Backend::Udev(u) => match u.surfaces.get(&id) {
                Some(s) => s.output.clone(),
                None => return,
            },
            _ => return,
        };
        // Switched off (output power): nothing drawn until it's back on.
        if self.output_power.is_off(&output) {
            return;
        }
        let output_geo = self.output_geometry(&output);
        let primary = self.primary_output() == Some(&output);
        let pointer = self.pointer.current_location();
        // A locked pointer is not drawn (no ghost cursor over a game).
        let hidden = CursorImageStatus::Hidden;
        let now: std::time::Duration = self.clock.now().into();
        let cursor_only = self.cursor_only_frame;
        let State { backend, fx, wm, cursors, cursor_status, cursor_hidden, cursor_named, dnd_icon, pointer_lock, screencopy, luminance, plugin, tear, vrr, .. } = self;
        let cursor_status = if pointer_lock.is_some() || *cursor_hidden { &hidden } else { cursor_named.as_ref().unwrap_or(&*cursor_status) };
        let Backend::Udev(u) = backend else { return };
        let (Some(renderer), Some(s)) = (u.renderer.as_mut(), u.surfaces.get_mut(&id)) else { return };
        let compose_fn = plugin.compose_fn();
        let input = FrameInput { output: &output, output_geo, primary, pointer, cursor: cursor_status, dnd: dnd_icon.as_ref(), compose_fn, cursor_only };
        let _ = renderer.with_context(|_| crate::render::gputime::frame_begin());
        let elements = compose(renderer, fx, wm, cursors, input);
        let _ = renderer.with_context(|_| crate::render::gputime::stage(crate::render::gputime::Bucket::Effects));
        let t_compose = t0.elapsed();
        // Under a full-screen window only its black: the monitor shows black by itself where there is
        // nothing, so the window is all there is. Alone, its buffer may have any format the monitor
        // reads (over it we'd have to draw in our own, a frame's switch each time).
        let (cover, any) = match fx.cover(&output) {
            Some(c) => (Some((c.backed, c.over)), if c.over == 0 { FrameFlags::ALLOW_PRIMARY_PLANE_SCANOUT_ANY } else { FrameFlags::empty() }),
            None => (None, FrameFlags::empty()),
        };
        let (shown, clear) = match cover {
            Some((true, _)) => (&elements[..elements.len() - 1], [0.0, 0.0, 0.0, 1.0]),
            _ => (&elements[..], CLEAR_COLOR),
        };
        let mut how = None;
        let mode = if crate::tear::may(fx, wm, tear, vrr, &output) { PresentationMode::Async } else { PresentationMode::VSync };
        let rendered = match s.drm_output.render_frame(renderer, shown, clear, FrameFlags::DEFAULT | any, mode) {
            Ok(res) => {
                how = cover.map(|(_, over)| shown_how(&res, &shown[..fx.pointer_elements(&output).min(shown.len())], over));
                !res.is_empty
            }
            Err(err) => {
                tracing::warn!("render_frame: {err:?}");
                s.dirty = Dirty::Full;
                false
            }
        };
        let mut not_taken = false;
        if rendered {
            match s.drm_output.queue_frame(()) {
                Ok(()) => s.pending = true,
                Err(err) => {
                    tracing::warn!("queue_frame: {err:?}");
                    s.dirty = Dirty::Full;
                    not_taken = true;
                }
            }
        }
        let _ = renderer.with_context(|_| crate::render::gputime::stage(crate::render::gputime::Bucket::Render));
        let t_submit = t0.elapsed();
        let redacted = crate::render::compose_redacted(renderer, fx, wm, cursors, input, screencopy.wants(&output, rendered, now));
        screencopy.serve(renderer, &output, redacted.as_ref().unwrap_or(&elements), rendered, now);
        if primary {
            luminance.sample(renderer, &output, &elements, wm.is_moving());
        }
        fx.keep_frame(&output, elements);
        let _ = renderer.with_context(|_| {
            crate::render::gputime::stage(crate::render::gputime::Bucket::After);
            crate::render::gputime::frame_end(rendered);
        });
        self.stats.record_gpu(crate::render::gputime::take());
        self.udev_tell_formats(id);
        if not_taken {
            self.vrr_frame(&output, false);
        }
        let cpu = t0.elapsed();
        if rendered {
            let rim = self.fx.rim_time;
            self.stats.record_stages(t_compose, t_submit - t_compose, cpu - t_submit, rim);
            self.count_covered(&output, how);
            self.post_frame(&output, cpu);
            return;
        }
        self.stats.record_idle_compose();
        if !self.frame_waiters.is_empty() {
            // Nothing changed on screen, but a client on screen committed
            // and waits for its callback (a commit without damage): answer
            // it, and only it, at the next vblank's time, so it can't spin
            // us and the apps drawing real frames keep the hardware's pace.
            // One timer per output; a real frame meanwhile answers instead.
            let Backend::Udev(u) = &mut self.backend else { return };
            let Some(s) = u.surfaces.get_mut(&id) else { return };
            if s.idle_timer {
                return;
            }
            s.idle_timer = true;
            let delay = crate::clock::idle(&output, Instant::now());
            let _ = self.loop_handle.insert_source(Timer::from_duration(delay), move |_, _, state: &mut State| {
                if let Backend::Udev(u) = &mut state.backend {
                    if let Some(s) = u.surfaces.get_mut(&id) {
                        s.idle_timer = false;
                    }
                }
                state.post_frame_waiters(&output);
                TimeoutAction::Drop
            });
        }
    }
}

/// How a covered monitor's frame got there; `pointer`: the pointer's elements in it.
fn shown_how<B: smithay::backend::allocator::Buffer, F: smithay::backend::drm::Framebuffer>(res: &RenderFrameResult<'_, B, F, OutputElement>, pointer: &[OutputElement], over: usize) -> Shown {
    if matches!(res.primary_element, PrimaryPlaneElement::Element(_)) {
        return Shown::Direct;
    }
    if over > 0 {
        return Shown::Over;
    }
    let drawn = |e: &OutputElement| matches!(res.states.element_render_state(e.id().clone()).map(|s| s.presentation_state), Some(Presented::Rendering { .. }));
    if pointer.iter().any(drawn) {
        return Shown::Pointer;
    }
    let why = |r: RenderingReason| res.states.states.values().any(|s| matches!(s.presentation_state, Presented::Rendering { reason: Some(x) } if x == r));
    if why(RenderingReason::FormatUnsupported) {
        Shown::Format
    } else if why(RenderingReason::ScanoutFailed) {
        Shown::Refused
    } else {
        Shown::Other
    }
}

impl State {
    /// The window that covers a monitor is told which formats and layouts that monitor can read by
    /// itself (linux-dmabuf feedback: a first choice, the usual ones stay allowed), so that its next
    /// buffers can be shown as they are; the one before it, that this is over.
    fn udev_tell_formats(&mut self, id: SurfaceId) {
        let Backend::Udev(u) = &self.backend else { return };
        let Some(s) = u.surfaces.get(&id) else { return };
        let now = self.fx.cover(&s.output).map(|c| c.window);
        if now == s.told {
            return;
        }
        let output = s.output.clone();
        let usual = DmabufFeedbackBuilder::new(u.render_node.dev_id(), u.renderer.as_ref().map(|r| r.dmabuf_formats()).unwrap_or_default()).build().ok();
        let direct = self.udev_formats(id);
        for (w, feedback) in [(s.told, usual), (now, direct)] {
            if let (Some(w), Some(f)) = (w.and_then(|w| self.wm.get(w)), &feedback) {
                w.window.send_dmabuf_feedback(&output, |_, _| Some(output.clone()), |_, _| f);
            }
        }
        if let Backend::Udev(u) = &mut self.backend {
            if let Some(s) = u.surfaces.get_mut(&id) {
                s.told = now;
            }
        }
    }

    /// Every format we can draw from, those this monitor reads itself first. None: a monitor on
    /// another card than the one that draws (it can't read these buffers).
    fn udev_formats(&self, id: SurfaceId) -> Option<DmabufFeedback> {
        let Backend::Udev(u) = &self.backend else { return None };
        let (s, r) = (u.surfaces.get(&id).filter(|_| id.0 == u.primary)?, u.renderer.as_ref()?);
        let ours = r.dmabuf_formats();
        let (card, reads) = s.drm_output.with_compositor(|c| (c.surface().device_fd().dev_id().ok(), c.surface().plane_info().formats.clone()));
        let both: Vec<_> = reads.iter().copied().filter(|f| ours.contains(f)).collect();
        if both.is_empty() {
            return None;
        }
        DmabufFeedbackBuilder::new(u.render_node.dev_id(), ours).add_preference_tranche(card?, Some(TrancheFlags::Scanout), both).build().ok()
    }

    /// The same for a surface that asks for it only now (DmabufHandler::new_surface_feedback). smithay calls this
    /// with that surface locked (a plain mutex): asking it anything about the surface here (get_parent, with_states)
    /// waits for ourselves for ever. So only the window's own surface is known; for any other the whole window is
    /// told again with its next frame. (The lookup comes before the backend, so that headless tests run it.)
    pub fn surface_formats(&mut self, surface: &WlSurface) -> Option<DmabufFeedback> {
        let covers = |o: &Output| self.fx.cover(o).and_then(|c| self.wm.get(c.window)).is_some_and(|w| w.toplevel().wl_surface() == surface);
        let output = self.outputs.iter().find(|o| covers(o)).cloned();
        let Backend::Udev(u) = &mut self.backend else { return None };
        let Some(output) = output else {
            u.surfaces.values_mut().for_each(|s| s.told = None);
            return None;
        };
        let id = *u.surfaces.iter().find(|(_, s)| s.output == output)?.0;
        self.udev_formats(id)
    }

    /// The plugin's colour ramp into every output's hardware gamma LUT (the
    /// original's set_color_adjustment); kept for outputs connected later
    /// and VT returns. No render fallback: a full-screen colour pass every
    /// frame is the cost this exists to avoid. Returns the outputs that
    /// took it.
    pub fn set_output_gamma(&mut self, ramp: Option<Vec<u16>>) -> usize {
        let Backend::Udev(u) = &mut self.backend else {
            static WARNED: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
            if !WARNED.swap(true, std::sync::atomic::Ordering::Relaxed) {
                tracing::info!("output gamma: no hardware LUT on this backend; colour adjustment ignored");
            }
            return 0;
        };
        u.gamma = ramp;
        u.load_gamma_all()
    }

    /// The output's CRTC off (DPMS off, planes cleared); the next queued
    /// frame turns it back on.
    pub fn backend_output_off(&mut self, output: &Output) {
        let Backend::Udev(u) = &mut self.backend else { return };
        for s in u.surfaces.values_mut() {
            if &s.output == output {
                if let Err(err) = s.drm_output.with_compositor(|c| c.clear()) {
                    tracing::warn!("output power off: {err:?}");
                }
                s.pending = false;
            }
        }
    }

    pub fn udev_set_monitor_mode(&mut self, name: &str, width: i32, height: i32, refresh_mhz: i32) -> Result<WlMode, String> {
        let Backend::Udev(u) = &mut self.backend else {
            return Err("not running on udev".into());
        };
        let Some((&id, surface)) = u.surfaces.iter().find(|(_, s)| s.output.name() == name) else {
            return Err(format!("unknown monitor: {name}"));
        };
        let Some(drm_mode) = pick_drm_mode(&surface.modes, width, height, refresh_mhz) else {
            return Err(format!("unsupported mode {width}x{height}@{refresh_mhz} on {name}"));
        };
        let (Some(manager), Some(renderer)) = (u.cards.get_mut(&id.0).map(|c| &mut c.manager), u.renderer.as_mut()) else {
            return Err("drm backend not initialized".into());
        };
        manager
            .use_mode::<_, OutputElement>(&id.1, drm_mode, renderer, &DrmOutputRenderElements::default())
            .map_err(|e| format!("use_mode failed on {name}: {e:?}"))?;
        let wl_mode = WlMode::from(drm_mode);
        if let Some(s) = u.surfaces.get(&id) {
            s.output.change_current_state(Some(wl_mode), None, None, None);
        }
        Ok(wl_mode)
    }

    pub fn udev_is_color_supported(&self, name: &str) -> bool {
        let Backend::Udev(u) = &self.backend else { return false };
        u.surfaces
            .values()
            .find(|s| s.output.name() == name)
            .is_some_and(|s| s.gamma_supported)
    }

    /// The monitor's CRTC has a colour matrix (CTM): saturation works there.
    pub fn udev_is_saturation_supported(&self, name: &str) -> bool {
        let Backend::Udev(u) = &self.backend else { return false };
        u.surfaces.values().find(|s| s.output.name() == name).is_some_and(|s| s.ctm.is_some())
    }

    /// Sets the monitor's ramp and saturation; returns the saturation it
    /// took (100 where the CRTC has no CTM).
    pub fn udev_set_monitor_color(&mut self, name: &str, ramp: Option<Vec<u16>>, saturation_pct: i32) -> Result<i32, String> {
        let Backend::Udev(u) = &mut self.backend else {
            return Err("color adjustment is not supported on this backend".into());
        };
        let Some((&id, surface)) = u.surfaces.iter_mut().find(|(_, s)| s.output.name() == name) else {
            return Err(format!("unknown monitor: {name}"));
        };
        if !surface.gamma_supported {
            return Err(format!("color adjustment is not supported on {name}"));
        }
        surface.gamma = ramp;
        surface.saturation_pct = if surface.ctm.is_some() { saturation_pct.clamp(0, 200) } else { 100 };
        let took = surface.saturation_pct;
        u.load_gamma(id);
        Ok(took)
    }
}

fn pick_drm_mode(modes: &[DrmMode], width: i32, height: i32, refresh_mhz: i32) -> Option<DrmMode> {
    let mut matching: Vec<DrmMode> = modes
        .iter()
        .copied()
        .filter(|m| {
            let wm = WlMode::from(*m);
            wm.size.w == width && wm.size.h == height
        })
        .collect();
    if matching.is_empty() {
        return None;
    }
    if refresh_mhz > 0 {
        matching.sort_by_key(|m| (WlMode::from(*m).refresh - refresh_mhz).abs());
    } else {
        matching.sort_by(|a, b| {
            let ap = a.mode_type().contains(ModeTypeFlags::PREFERRED);
            let bp = b.mode_type().contains(ModeTypeFlags::PREFERRED);
            bp.cmp(&ap).then_with(|| WlMode::from(*b).refresh.cmp(&WlMode::from(*a).refresh))
        });
    }
    matching.into_iter().next()
}

impl State {
    /// input_config onto every device there is now.
    pub fn apply_input_config(&mut self) {
        let cfg = self.input_cfg;
        if let Backend::Udev(u) = &mut self.backend {
            for d in &mut u.devices {
                crate::input::configure_device(d, &cfg);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::{card_connectors, ctm_entry, resample};
    use crate::state::saturation_matrix;

    #[test]
    fn ctm_entries_are_s31_32_sign_magnitude() {
        assert_eq!(ctm_entry(1.0), 1u64 << 32);
        assert_eq!(ctm_entry(0.5), 1u64 << 31);
        assert_eq!(ctm_entry(0.0), 0);
        assert_eq!(ctm_entry(-0.25), (1u64 << 63) | (1u64 << 30));
    }

    #[test]
    fn saturation_matrix_keeps_greys() {
        assert!(saturation_matrix(100).is_none());
        for pct in [0, 40, 150, 200] {
            let m = saturation_matrix(pct).unwrap();
            for row in 0..3 {
                let sum: f64 = m[row * 3..row * 3 + 3].iter().sum();
                assert!((sum - 1.0).abs() < 1e-12, "row {row} at {pct}% sums to {sum}");
            }
        }
        // 0: every channel is the pixel's luma.
        let grey = saturation_matrix(0).unwrap();
        assert!((grey[0] - 0.2126).abs() < 1e-12 && (grey[4] - 0.7152).abs() < 1e-12 && (grey[8] - 0.0722).abs() < 1e-12);
        assert!((grey[3] - 0.2126).abs() < 1e-12);
        // 200: pure red gets more red and loses some green/blue (clipped by the hardware).
        let vivid = saturation_matrix(200).unwrap();
        assert!(vivid[0] > 1.0 && vivid[3] < 0.0 && vivid[6] < 0.0);
    }

    /// card1 and card10 aren't mixed up; a card with no connectors, one with
    /// nothing plugged in, and one with a monitor are told apart.
    #[test]
    fn cards_are_opened_for_their_monitors_only() {
        let dir = std::env::temp_dir().join(format!("stillwater-cards-{}", std::process::id()));
        let put = |name: &str, status: &str| {
            std::fs::create_dir_all(dir.join(name)).unwrap();
            std::fs::write(dir.join(name).join("status"), format!("{status}\n")).unwrap();
        };
        std::fs::create_dir_all(dir.join("card1")).unwrap();
        put("card2-DP-1", "disconnected");
        put("card10-HDMI-A-1", "connected");
        put("card3-DP-2", "disconnected");
        put("card3-Virtual-1", "unknown");
        let got = [1, 2, 3, 10].map(|n| card_connectors(&dir, &format!("card{n}")));
        std::fs::remove_dir_all(&dir).unwrap();
        assert_eq!(got, [(false, false), (true, false), (true, true), (true, true)]);
    }

    #[test]
    fn resample_keeps_ends_and_line() {
        let src: Vec<u16> = (0..1024).map(|i| (i * 65535 / 1023) as u16).collect();
        let out = resample(&src, 256);
        assert_eq!(out.len(), 256);
        assert_eq!(out[0], 0);
        assert_eq!(out[255], 65535);
        assert!((out[128] as i32 - 128 * 65535 / 255).abs() <= 1);
        assert_eq!(resample(&[100, 200], 3), vec![100, 150, 200]);
        assert_eq!(resample(&src, 1024), src);
    }
}
