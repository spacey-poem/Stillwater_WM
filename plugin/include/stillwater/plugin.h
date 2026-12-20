/*
 * myshell/plugin.h - the C ABI between myshell-core (the compositor:
 * Rust, smithay) and its interface layer (a shared library, usually C++,
 * that the compositor loads and hot-reloads).
 *
 * The split:
 *   - The compositor owns everything that must outlive a reload or that is
 *     frame-critical: the Wayland display and every client object, the
 *     sockets and their connections, rendering, effects and animations,
 *     the tiling and the window state.
 *   - The plugin owns policy and the interfaces the shell negotiates: the
 *     shell's socket protocol (myshell-wm.sock), the semantics of custom
 *     Wayland protocols (the compositor parses their XML and forwards every
 *     request), key bindings it wants, window rules.
 *
 * Rebuild the plugin and the compositor swaps it in on the next poll
 * (about 0.3 s), without dropping a client, a connection or a protocol
 * object. A plugin that fails to load leaves the previous one running.
 *
 * Rules (they are what makes a reload safe):
 *   1. Every object the host tells you about is an opaque ms_handle (or a
 *      window id). Never keep a pointer the host gave you past the call it
 *      came with: strings and arrays are borrowed for that call only.
 *   2. Everything is called on the compositor's one thread. Don't call the
 *      host from another thread; stop your threads in unload().
 *   3. Nothing of yours survives unload() unless you stash() it, or tag the
 *      host's objects (socket_set_tag, proto_set_tag): after a reload the
 *      new version gets the stash in its init, and every live connection
 *      and protocol object again, with its tag, and the whole world (every
 *      window, layer surface, the workspaces and the output) as "added".
 *   4. Don't throw across the boundary (the C++ wrapper, plugin.hpp,
 *      catches for you). A crash in the plugin is a crash of the
 *      compositor: there is no process boundary.
 *
 * Versioning: MS_ABI_VERSION changes when anything here changes
 * incompatibly; new host functions and module callbacks are only ever
 * appended, and `size` says how much of a struct the other side knows.
 */
#ifndef MYSHELL_PLUGIN_H
#define MYSHELL_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MS_ABI_VERSION 1u
#define MS_MODULE_INIT_SYMBOL "myshell_module_init"

typedef uint64_t ms_handle; /* 0 is never a valid handle */

/* A borrowed UTF-8 string, not necessarily NUL-terminated. */
typedef struct ms_str {
    const char *ptr;
    size_t len;
} ms_str;

typedef struct ms_rect {
    int32_t x, y, w, h;
} ms_rect;

/* What happened, for window() and layer(). */
enum ms_what { MS_ADDED = 1, MS_CHANGED = 2, MS_REMOVED = 3 };

enum ms_window_flags {
    MS_WIN_FOCUSED = 1u << 0,
    MS_WIN_MINIMIZED = 1u << 1,
    MS_WIN_FLOATING = 1u << 2,
    MS_WIN_MAXIMIZED = 1u << 3,
    MS_WIN_FULLSCREEN = 1u << 4,
    MS_WIN_MAPPED = 1u << 5,
    MS_WIN_SSD = 1u << 6, /* server-side decorations granted (decoration()): the plugin draws them */
    /* It holds a keyboard-shortcuts-inhibit object: while it has the keyboard it gets every key,
     * the bindings' and the plugin's too, and sticky modifiers stand aside (VMs, remote desktops,
     * games). An older core never sets it. */
    MS_WIN_KEYS_INHIBIT = 1u << 7,
    /* Its pointer is locked (pointer-constraints lock, active): a game's mouse look. Not for a
     * confined pointer. An older core never sets it. */
    MS_WIN_POINTER_LOCKED = 1u << 8,
};

/* A toplevel. `rect` is where the tiling puts it (logical px, relative to
 * its workspace), not where an animation happens to draw it. A new window
 * arrives (MS_ADDED) before its first configure, without MS_WIN_MAPPED:
 * an item_set() then decides the size it first draws at. It gets
 * MS_WIN_MAPPED (MS_CHANGED) with its first buffer. */
typedef struct ms_window {
    uint64_t id;
    ms_handle surface; /* its wl_surface: the same handle a protocol argument naming it gets */
    ms_str title;
    ms_str app_id;
    uint32_t workspace; /* 0-based */
    uint32_t flags;     /* ms_window_flags */
    ms_rect rect;
    uint32_t pid; /* the client's, 0 if unknown */
    /* The extra output it is on (ms_output_info.id; item_set() with
     * MS_SPACE_OUTPUT(id)), its rect then in that output's local px and
     * `workspace` meaningless; 0: on the main output's workspaces. Was
     * `reserved` (always 0). */
    uint32_t output;
    /* Appended with idle_inhibited()/session_locked(): a core without those
     * host fields hands a shorter struct, so read it only when they exist
     * (Host::windowParentValid()). */
    uint64_t parent; /* id of the window this one is a child of (xdg_toplevel.set_parent: dialogs), 0 if none or gone */
} ms_window;

enum ms_layer_kind { MS_LAYER_BACKGROUND = 0, MS_LAYER_BOTTOM = 1, MS_LAYER_TOP = 2, MS_LAYER_OVERLAY = 3 };

/* A wlr-layer-shell surface (the shell's bar, dock, popouts...). */
typedef struct ms_layer {
    ms_handle surface;
    ms_str name_space; /* layer-shell namespace */
    uint32_t layer;    /* ms_layer_kind */
    uint32_t pid;
    ms_rect rect; /* output-relative, logical px */
} ms_layer;

typedef struct ms_workspaces {
    uint32_t active;   /* 0-based */
    uint32_t count;
    uint32_t overview; /* the overview is open (or opening) */
    uint32_t reserved;
    uint64_t occupied; /* bit n: workspace n has a window */
} ms_workspaces;

/* One connected output (outputs()). Ids are stable for a connector name
 * for the compositor's life (a monitor unplugged and back gets its id
 * again); never 0. The main output holds the workspace strip, the bars and
 * the overview; the others are extra outputs, each one plain desktop. */
typedef struct ms_output_info {
    uint32_t id;
    uint32_t primary;     /* 1: the main output */
    ms_str name;          /* the connector, e.g. "HDMI-A-1" */
    ms_rect rect;         /* in the layout, logical px; the main output at 0,0 */
    double scale;
    uint32_t refresh_mhz;
    uint32_t max_windows; /* the Settings' tile limit for it, 0: unset */
} ms_output_info;

typedef struct ms_output {
    ms_rect rect;   /* logical px */
    ms_rect usable; /* minus exclusive zones and reserve_area() */
    double scale;
    uint32_t refresh_mhz;
    uint32_t reserved;
} ms_output;

/* How the compositor draws a layer surface's glass (by namespace): the
 * stand-in for the original's layer-shadow / background-effect requests. */
typedef struct ms_layer_style {
    float radius; /* corner radius, logical px */
    float level;  /* shadow height: 1 window/chrome, 2 popout, 3 notice */
    uint32_t blur; /* blur what's behind */
    uint32_t rim;  /* glass rim and edge bloom */
    uint32_t hero; /* grow out of the hero origin on map, back on close */
    uint32_t reserved;
} ms_layer_style;

/* key() modifiers. MS_MOD_MAIN is the compositor's Mod key (Super on a
 * TTY, Alt or Super nested; MYSHELL_PREVIEW_MOD overrides). */
enum ms_mods {
    MS_MOD_SHIFT = 1u << 0,
    MS_MOD_CTRL = 1u << 1,
    MS_MOD_ALT = 1u << 2,
    MS_MOD_LOGO = 1u << 3,
    MS_MOD_MAIN = 1u << 4,
    MS_MOD_ALTGR = 1u << 5, /* key_gesture only: ISO_Level3_Shift */
    MS_MOD_CAPS = 1u << 6,  /* key_gesture only: Caps Lock is on (a double-tapped Shift flipped it) */
};

/* -------- Wayland protocol bridge -------------------------------------
 * proto_global() reads a protocol XML file and advertises one of its
 * interfaces. From then on the compositor creates and destroys the
 * objects (they outlive reloads) and forwards each request to the
 * plugin's proto_request(); the plugin answers with proto_send(). Object
 * arguments that name core objects (a wl_surface, wl_output...) arrive as
 * handles too: surface_info() says what a surface is.
 */
enum ms_arg_type {
    MS_ARG_INT = 1,
    MS_ARG_UINT = 2,
    MS_ARG_FIXED = 3, /* f */
    MS_ARG_STRING = 4,/* data/len; data NULL for a null string */
    MS_ARG_OBJECT = 5,/* object; 0 for null */
    MS_ARG_NEW_ID = 6,/* object: in a request the new object's handle (already announced
                         through proto_object); in an event one from proto_create() */
    MS_ARG_ARRAY = 7, /* data/len */
    MS_ARG_FD = 8,    /* fd: borrowed in a request (dup() it to keep it) */
};

typedef struct ms_arg {
    uint32_t type; /* ms_arg_type */
    int32_t i;     /* INT, and FD */
    uint32_t u;    /* UINT */
    uint32_t reserved;
    double f;      /* FIXED */
    ms_handle object;
    const char *data;
    size_t len;
} ms_arg;

enum ms_surface_kind {
    MS_SURFACE_UNKNOWN = 0,  /* not a surface, or one the compositor gave no role yet */
    MS_SURFACE_TOPLEVEL = 1, /* window_id is set */
    MS_SURFACE_LAYER = 2,    /* name_space and layer are set */
    MS_SURFACE_POPUP = 3,
    MS_SURFACE_OTHER = 4,    /* a surface without a role we track (subsurface, cursor...) */
};

typedef struct ms_surface_info {
    uint32_t kind; /* ms_surface_kind */
    uint32_t layer;
    uint64_t window_id;
    ms_str name_space; /* valid until your callback returns */
    uint32_t pid;
    uint32_t reserved;
} ms_surface_info;

/* -------- Scene items -------------------------------------------------
 * Every surface the core shows (a toplevel, a layer surface) is an item.
 * The core knows no roles: it draws every item by the same rules from its
 * properties. Height (z) decides stacking (unless `order` says otherwise)
 * and shadows: an item casts
 * onto every lower item it overlaps, with a penumbra that grows with the
 * height difference. Tiled, floating, PiP, popout, notification... are
 * just the property values a plugin picks.
 *
 * Until a plugin sets a field, the core's own fallback policy (dwindle
 * tiling, the levels of shadow_model.hpp) decides it. item_set() takes
 * over the fields in `set`; `clear` hands fields back to the fallback.
 */
enum ms_item_field {
    MS_ITEM_RECT = 1u << 0,            /* rect: where it is drawn; the core springs there */
    MS_ITEM_Z = 1u << 1,               /* z: height above the desktop (0) */
    MS_ITEM_RADIUS = 1u << 2,          /* radius: corner radius, logical px */
    MS_ITEM_MATERIAL = 1u << 3,        /* material: what shows behind it */
    MS_ITEM_RIM = 1u << 4,             /* rim: 1 glass ring + edge bloom, MS_RIM_BLOOM the bloom only */
    MS_ITEM_OPACITY = 1u << 5,         /* opacity: the whole item (shadow, glass, content) */
    MS_ITEM_CONTENT_OPACITY = 1u << 6, /* content_opacity: the client's pixels only */
    MS_ITEM_SPACE = 1u << 7,           /* space: a workspace index or MS_SPACE_SCREEN */
    MS_ITEM_INPUT = 1u << 8,           /* input: ms_item_input */
    MS_ITEM_CONFIGURE = 1u << 9,       /* configure_w/h: the size the client is asked to draw at */
    MS_ITEM_SHADOW = 1u << 10,         /* shadow: casts one (0 for fullscreen, desktop items) */
    MS_ITEM_ORDER = 1u << 11,          /* order: its place in the stack (a z), if not z itself */
};

enum ms_material {
    MS_MATERIAL_NONE = 0,    /* nothing: the content as is */
    MS_MATERIAL_DESKTOP = 1, /* the cached blurred desktop picture (cheap) */
    MS_MATERIAL_LIVE = 2,    /* what is really underneath, blurred every frame */
};

enum ms_item_input {
    MS_INPUT_NORMAL = 0,
    MS_INPUT_PASSTHROUGH = 1, /* the pointer goes to whatever is below */
};

/* Not on a workspace: fixed to the screen, unmoved by the camera. */
#define MS_SPACE_SCREEN 0xffffffffu
/* Wherever the camera is: zoomed with it about its pivot, never moved
 * along the strip (at zoom 1 the screen). The desktop behind the workspace
 * on screen, zoomed out. */
#define MS_SPACE_CAMERA 0xfffffffeu
/* On an extra output (ms_output_info.id, 1..0xfffd), in its own local
 * logical px, at zoom 1: a window there is out of the strip's tiling (like
 * MS_SPACE_SCREEN), drawn, hit and scaled (wl_output enter, fractional
 * scale) on that output alone. An id that isn't connected (or the main
 * output's) falls back to MS_SPACE_SCREEN on the main output. */
#define MS_SPACE_OUTPUT(id) (0xffff0000u + (uint32_t)(id))
#define MS_SPACE_IS_OUTPUT(s) (((s) & 0xffff0000u) == 0xffff0000u && (s) < MS_SPACE_CAMERA)
#define MS_SPACE_OUTPUT_ID(s) ((uint32_t)(s) - 0xffff0000u)

/* ms_item.rim = MS_RIM_BLOOM: the edge bloom without the ring (a surface
 * that draws its own edge, e.g. an island's QML glass at rest). */
#define MS_RIM_BLOOM 2u

/* The spring a change rides (motion styles). 0: the core picks. */
enum ms_curve {
    MS_CURVE_DEFAULT = 0,
    MS_CURVE_WINDOW_MORPH = 1,
    MS_CURVE_WINDOW_RESIZE = 2,
    MS_CURVE_WINDOW_OPEN = 3,
    MS_CURVE_MINIMIZE = 4,
    MS_CURVE_WORKSPACE = 5,
    MS_CURVE_OVERVIEW = 6,
    MS_CURVE_HERO = 7,
    MS_CURVE_WINDOW_FADE = 8,
    MS_CURVE_INSTANT = 99, /* jump, no animation */
};

typedef struct ms_item {
    uint32_t set;   /* ms_item_field: these take the values below */
    uint32_t clear; /* ms_item_field: these go back to the core's fallback */
    ms_rect rect;   /* in its space (workspace-relative, or the screen), logical px */
    float z;
    float radius;
    uint32_t material; /* ms_material */
    uint32_t rim;
    float opacity;
    float content_opacity;
    uint32_t space;
    uint32_t input; /* ms_item_input */
    int32_t configure_w, configure_h;
    uint32_t shadow;
    uint32_t curve; /* ms_curve for rect, z and opacity changes in this call */
    uint32_t firm;  /* 1: that curve without overshoot */
    /* MS_ITEM_ORDER: drawn (and hit) where an item at this z would be, its
     * shadow still cast from `z` (a bar under window flights that shadows
     * as the sheets hanging from it). Was `reserved` (0, never set). */
    float order;
} ms_item;

/* The light model (shadow_model.hpp). Per unit of height difference: */
typedef struct ms_shadow_params {
    float blur_per_z;   /* drop shadow blur, px */
    float offset_per_z; /* drop shadow offset down, px */
    float alpha;        /* its darkness */
    float ambient;      /* the ambient occlusion crease's darkness, 0 off */
} ms_shadow_params;

/* The glass rim and its edge bloom (glass_rim.hpp, scenefx-edge-bloom.patch). */
typedef struct ms_rim_params {
    float specular, shininess, back_light;
    float focus_tint, lift; /* focus_tint: unused by the rim (one ring for all glass) */
    float focus_color[3];   /* the accent (tile drag outlines); not the rim's */
    float bloom_strength; /* 0-3 */
    float bloom_px;       /* reach, 1-16 */
    float bloom_tail;     /* 0-1 */
    float bloom_back;     /* the far edge's glow, 0-5 */
    float bloom_reflect;  /* reflected (white) edge bloom multiplier, 0-3 */
    uint32_t bloom_all_sides; /* 1 = transmissive bloom on all sides */
} ms_rim_params;

/* The light: where it is and how hard it is. Shadows fall away from it,
 * the rims' reflection lights the edges facing it. */
typedef struct ms_light_params {
    float to_light_x, to_light_y; /* screen direction toward the light (y down); (0,-1) = above */
    float spread;                 /* penumbra multiplier: < 1 sharp light, > 1 diffuse */
    uint32_t reserved;
} ms_light_params;

/* The camera's strip (camera_params): how far apart the spaces are and
 * where the zoom pivots. Progress 0..1 (ms_workspaces.overview, the
 * spaces' spacing) runs from zoom 1 to `zoom_out`. */
typedef struct ms_camera_params {
    float gap_rest; /* screen px between two spaces at zoom 1 (24) */
    float gap_out;  /* ...added at full progress (56 - 24) */
    float zoom_out; /* the zoom that is full progress (0.42) */
    float pivot_x;  /* where the zoom pivots, output-local px; < 0: the output's centre */
    float pivot_y;
    uint32_t reserved;
} ms_camera_params;

/* Dual-kawase blur and its tone. */
typedef struct ms_blur_params {
    float radius;
    uint32_t passes;
    float noise, brightness, contrast, saturation;
} ms_blur_params;

/* The glass's lens (lens_params): within `band` px of a glass's edge its
 * blur is read bent inward, up to `bend` px at the edge itself, along
 * `curve` (1 linear; higher keeps the bend close to the edge). Logical px.
 * The rim's ring is drawn from that bent read. bend 0: no lens. */
typedef struct ms_lens_params {
    float band;  /* 0-64 (14) */
    float bend;  /* 0-64 (10) */
    float curve; /* 1-8 (2.2) */
    uint32_t rgb_split; /* 1 = chromatic RGB split on lens bend */
} ms_lens_params;

/* The most glass boxes an item takes (item_glass_boxes). */
#define MS_GLASS_BOXES_MAX 4

/* Mouse and touchpad settings (input_config), for every such device now
 * and later. A touchpad is a device that can tap. */
typedef struct ms_input_config {
    float mouse_speed;     /* libinput pointer speed, -1..1 */
    float mouse_scroll;    /* wheel scroll multiplier (1 = as is) */
    float touchpad_speed;  /* -1..1 */
    float touchpad_scroll; /* two-finger scroll multiplier */
    float touchpad_swipe;  /* three-finger swipe distance multiplier */
    uint32_t mouse_accel;  /* 1 adaptive, 0 flat */
    uint32_t mouse_natural;
    uint32_t tap_to_click;
    uint32_t touchpad_natural;
    uint32_t sentence_gestures;
    uint32_t mouse_debounce_ms; /* button press-after-release debounce in ms (0: off) */
    uint32_t wheel_debounce_ms; /* scroll wheel direction-reversal debounce in ms (0: off) */
} ms_input_config;

/* The keyboard's own behaviour (key_modes), kept by the core across
 * reloads.
 *
 * Sticky modifiers: a modifier tapped alone (pressed and let go, nothing
 * else in between, under a second) stays down for the next key: the
 * client and every binding see it held until a key is pressed (the
 * modifier is let go just after that press), a pointer button is clicked,
 * the same modifier is tapped again (that cancels) or sticky_ms pass.
 * Another modifier tapped meanwhile joins the hold and restarts the wait.
 * A modifier held down through another key is an ordinary hold, as ever.
 *
 * A double tap: two lone taps of one modifier within double_ms. Shift's
 * toggles Caps Lock when shift_caps is set; every one, sticky or not, goes
 * to ms_module.key_gesture (MS_KEY_DOUBLE_TAP). */
enum ms_caps_key {
    MS_CAPS_LOCK = 0,      /* Caps Lock, as the keymap has it */
    MS_CAPS_ACTION = 1,    /* the plugin's: each press is key_gesture(MS_KEY_CAPS), no client sees it */
    MS_CAPS_ESCAPE = 2,    /* the key acts as Escape */
    MS_CAPS_BACKSPACE = 3, /* ... as Backspace */
    MS_CAPS_CTRL = 4,      /* ... as the left Ctrl */
    MS_CAPS_SUPER = 5,     /* ... as the left Super */
    MS_CAPS_OFF = 6,       /* nothing at all */
};
typedef struct ms_key_modes {
    uint32_t sticky;     /* nonzero: sticky modifiers */
    uint32_t sticky_ms;  /* how long a held modifier waits for a key (0: 3000; at least 200) */
    uint32_t double_ms;  /* two taps this close are a double tap (0: 400) */
    uint32_t shift_caps; /* nonzero: a double-tapped Shift toggles Caps Lock */
    uint32_t caps_key;   /* an ms_caps_key */
    uint32_t game;       /* nonzero: game mode. A key goes to the plugin's key(), then to the client: no core
                            binding but VT switching, no sentence gestures; a shortcut-inhibiting client too */
    uint32_t debounce_ms; /* per-key debounce window in ms (0: off, up to 200) */
    uint32_t reserved[1];
} ms_key_modes;

/* ms_remote_input's `kind`. */
enum ms_remote_kind {
    MS_REMOTE_RELEASE_ALL = 0, /* let go of every key and button held through remote_input; drops what waits */
    MS_REMOTE_MOTION = 1,      /* x, y: the pointer by this much, logical px */
    MS_REMOTE_MOTION_ABS = 2,  /* x, y: the pointer to here, in the layout (ms_output_info.rect's space) */
    MS_REMOTE_BUTTON = 3,      /* code: a linux button (BTN_LEFT = 0x110); pressed */
    MS_REMOTE_SCROLL = 4,      /* x, y: a smooth scroll, logical px; pressed 0: the scroll ends with this one */
    MS_REMOTE_WHEEL = 5,       /* x, y: wheel notches (right and down positive) */
    MS_REMOTE_KEY = 6,         /* code: an evdev key (KEY_A = 30); pressed */
    MS_REMOTE_KEYSYM = 7,      /* code: an X keysym, typed with the key the current layout has for it; pressed */
};
/* One event of a remote desktop session (ms_host.remote_input). */
typedef struct ms_remote_input {
    uint32_t kind; /* an ms_remote_kind */
    uint32_t code;
    uint32_t pressed;
    uint32_t reserved;
    double x, y;
} ms_remote_input;

/* Runtime XKB layout / keymap switch (ms_host.set_keymap). */
typedef struct ms_keymap {
    ms_str layout;  /* XKB layout (e.g. "us", "fr"); empty = startup default */
    ms_str variant; /* XKB variant (e.g. "oss", "dvorak") */
    ms_str options; /* XKB options (e.g. "ctrl:nocaps") */
    ms_str keymap;  /* optional XKB_KEYMAP_FORMAT_TEXT_V1 text; overrides layout/variant/options */
} ms_keymap;

/* ms_module.key_gesture's `what`. */
enum ms_key_gesture {
    MS_KEY_LATCHED = 1,    /* mods: the ms_mods held for the next key now; 0 when the hold ends */
    MS_KEY_DOUBLE_TAP = 2, /* mods: the one modifier tapped twice; Shift's with shift_caps adds MS_MOD_CAPS when Caps Lock is now on */
    MS_KEY_CAPS = 3,       /* the Caps Lock key pressed (MS_CAPS_ACTION); mods: those down with it */
};

/* A surface's picture read back (surface_capture): `fd` is a memfd the
 * caller owns (close it), `height` rows of `stride` bytes in DRM `format`
 * (ABGR8888, premultiplied), drawn at `scale`. */
typedef struct ms_capture {
    int32_t fd;
    uint32_t width, height, stride, format;
    float scale;
} ms_capture;

/* node_texture(): a SNAPSHOT node's picture as the core's own GL texture
 * (GL_TEXTURE_2D on the core's context; row 0 is the picture's top, as a
 * canvas's: Skia kTopLeft_GrSurfaceOrigin), premultiplied RGBA. Borrowed:
 * sample it, never write, bind as a target or delete it. Valid until the
 * node's next node_snapshot/node_pixels or its destruction. */
typedef struct ms_texture {
    uint32_t texture; /* GL texture name */
    uint32_t format;  /* GL internal format (GL_RGBA8) */
    int32_t width, height; /* texture px */
    uint32_t reserved[2];
} ms_texture;

/* -------- Nodes: things a plugin draws -----------------------------------
 * Scene items without a client: a plugin creates them, sets their
 * properties (any subset, like ms_item) and destroys them. They stack and
 * cast shadows by z like every other item. What they look like is their
 * kind; what they mean (a tile-drag outline, a fullscreen curtain, a
 * card) is the plugin's business. */
enum ms_node_kind {
    MS_NODE_RECT = 1,    /* a rounded rect in `color` */
    MS_NODE_OUTLINE = 2, /* a ring (`ring_px`, `color`) in a hairline halo (`color2`), faint fill */
    MS_NODE_ICON = 3,    /* an app's icon (`icon` = app id) centred in the rect */
    MS_NODE_DIM = 4,     /* `color` over the rect except up to 4 rounded holes */
    MS_NODE_CASTER = 5,  /* draws nothing; casts the shadow of its rect at z */
    MS_NODE_SNAPSHOT = 6, /* a picture of a surface (node_snapshot), stretched to the rect, rounded */
    MS_NODE_CANVAS = 7,   /* the plugin's own drawing on the GPU (canvas_size, canvas_paint), stretched to the rect, rounded */
    MS_NODE_VIEW = 8,     /* part of another canvas's texture (node_view), stretched to the rect, rounded: a shared element in flight */
};

enum ms_node_field {
    MS_NODE_SET_RECT = 1u << 0,
    MS_NODE_SET_Z = 1u << 1,
    MS_NODE_SET_RADIUS = 1u << 2,
    MS_NODE_SET_COLOR = 1u << 3,
    MS_NODE_SET_COLOR2 = 1u << 4,
    MS_NODE_SET_OPACITY = 1u << 5,
    MS_NODE_SET_SPACE = 1u << 6,
    MS_NODE_SET_MATERIAL = 1u << 7,
    MS_NODE_SET_RIM = 1u << 8,
    MS_NODE_SET_SHADOW = 1u << 9,
    MS_NODE_SET_RING = 1u << 10,
    MS_NODE_SET_HOLES = 1u << 11,
    MS_NODE_SET_ICON = 1u << 12,
    MS_NODE_SET_CATCH = 1u << 13, /* the pointer over it reaches no client (a bar the plugin draws) */
    MS_NODE_SET_PASS = 1u << 14,  /* ...and back to letting it through (the default) */
    MS_NODE_SET_CATCH_RECTS = 1u << 15, /* catch only inside catch_rects (it implies CATCH); MS_NODE_SET_CATCH again: the whole rect */
    MS_NODE_SET_SHAPES = 1u << 16, /* shapes: where its shadow, material and rim go (none: the whole rect) */
    MS_NODE_SET_ORDER = 1u << 17,  /* order: where it is drawn and hit, if not at its z (NaN: at z again) */
    MS_NODE_SET_DESKTOP = 1u << 18, /* desktop: part of the desktop plane captured into the desktop blur */
};

/* item_reveal(): a container changing shape. The item is drawn as `box`
 * (surface-local logical px, rounded by `radius`): its shadow, material and
 * rim go round it and `fill` (RGBA, not premultiplied; clear: none) fills
 * it under the content. Its content stays where it is, shown only inside
 * `content` (rounded by content_radius; with MS_REVEAL_CONTENT unset, the
 * box): an edge that uncovers or covers it, never a fade. Both spring on
 * `curve` from where they are (MS_CURVE_INSTANT, or the first call: placed
 * there). settled(surface) when they come to rest.
 * `surface` may also be a CANVAS node: then the coordinates are the node's
 * own px (its top-left is 0,0), the texture stays where it is and is shown
 * only inside the box (cut to its outline with item_reveal_outline), the
 * node's shadow, glass and rim go round the box, and the pointer is caught
 * only inside it. The canvas is painted once at its final size. */
enum ms_reveal_flag { MS_REVEAL_CONTENT = 1u << 0 };
typedef struct ms_reveal {
    ms_rect box;
    float radius;
    ms_rect content;
    float content_radius;
    float fill[4];
    uint32_t curve;
    uint32_t flags;
} ms_reveal;

/* item_reveal_outline(): the reveal box's outline beyond one radius.
 * `corners` stand in for ms_reveal.radius, one per corner: top-left,
 * top-right, bottom-right, bottom-left. MS_OUTLINE_JOIN: the box flows into
 * `join` (the same space, a neighbour such as the bar it hangs from)
 * through a round fillet of `fillet` px wherever the two meet. With
 * MS_OUTLINE_CUT too, the join box itself is not part of the shape, it only
 * lends the fillets (a sheet dropping out of a bar: the bar draws itself,
 * the sheet's rim skips the edge they share). Without MS_REVEAL_CONTENT the
 * content is cut to this outline as well, the join kept (the surface's own
 * pixels over its neighbour stay: a bar segment's row on the strip it hangs
 * its panel from). Corners, join and fillet spring with the box. Shadows
 * are cast from the box alone, and never fall on the join. */
/* node_fused_edges(): a stretch of a node's edge another surface (or the
 * screen) carries on from. */
enum ms_side { MS_SIDE_LEFT = 1, MS_SIDE_TOP = 2, MS_SIDE_RIGHT = 3, MS_SIDE_BOTTOM = 4 };
#define MS_FUSED_MAX 4
typedef struct ms_fused_span {
    uint32_t side;  /* ms_side */
    float from, to; /* along the side, node px (from < to; past the node's ends is fine) */
    float fillet;   /* px */
} ms_fused_span;

enum ms_outline_flag { MS_OUTLINE_JOIN = 1u << 0, MS_OUTLINE_CUT = 1u << 1 };
typedef struct ms_outline {
    float corners[4];
    ms_rect join;
    float fillet;
    uint32_t flags;
} ms_outline;

/* node_edge_outline(): a shape declared piece by piece, for a surface that
 * is one with its neighbour (a sheet coming out of the bar it hangs from).
 * One closed outline running clockwise on screen, each piece running one
 * way in y: a segment a -> b (side 0), or an arc of the circle (c, r) from a
 * to b on its circle's left (side -1) or right (+1) half; side doubled
 * (-2, +2) for a concave arc (the shape outside its circle: a fillet).
 * Each piece starts where the one before it ends. */
typedef struct ms_outline_piece {
    float ax, ay, bx, by;
    float cx, cy, r, side;
} ms_outline_piece;
#define MS_OUTLINE_PIECES_MAX 32
enum ms_edge_flag {
    MS_EDGE_COVER = 1u << 0, /* the node is drawn as the outline (less `cut`), not only edged by it */
    /* item_edge_outline only: the pieces, cut and bound, and the item's reveal, are in the px of the
     * item's rect (item_set's), not of its surface (a window mid-resize: its surface's size lags its
     * rect, and the outline would stretch off the bar's); the item is drawn exactly where its rect
     * is, not snapped onto whole pixels apart from the bar beside it, nor dragged along by a reveal
     * box reaching past its surface. */
    MS_EDGE_RECT_PX = 1u << 1,
};

/* Fractional geometry (the *_f host functions): the same as ms_rect and
 * the structs built on it, in logical px with fractions kept. At scale 1 a
 * logical px is a physical one, and a box moved by whole logical px steps
 * a whole screen pixel at a time: the core draws a fractional box between
 * pixels, antialiased, and only a box that comes to rest on a spring
 * (not one placed with MS_CURVE_INSTANT) is landed on the pixel grid.
 * Each has the layout of its integer twin (floats where it has int32_t). */
typedef struct ms_frect {
    float x, y, w, h;
} ms_frect;

typedef struct ms_fshape {
    ms_frect rect;
    float radius;
    uint32_t reserved;
} ms_fshape;

typedef struct ms_freveal {
    ms_frect box;
    float radius;
    ms_frect content;
    float content_radius;
    float fill[4];
    uint32_t curve;
    uint32_t flags;
} ms_freveal;

typedef struct ms_foutline {
    float corners[4];
    ms_frect join;
    float fillet;
    uint32_t flags;
} ms_foutline;

/* motion_takeover() bits. */
enum ms_takeover {
    MS_TAKE_SPAWN = 1u << 0,    /* no core open animation unless window_open() asks */
    MS_TAKE_MINIMIZE = 1u << 1, /* a minimized window stays drawn until the plugin hides it */
    MS_TAKE_CLOSE = 1u << 2,    /* a closing window's picture goes to closing() */
    /* The overview is the plugin's (camera_set zooms out, nodes are its
     * chrome): the core draws no overview chrome and takes no overview
     * keys, clicks or wheel; its "overview" binding and IPC request become
     * the plugin command "overview toggle"; overview_set() does nothing.
     * Zoomed out, windows and the desktop's layers still get no pointer:
     * presses come to button() alone (pointer_focus() 0), the wheel to
     * axis(). */
    MS_TAKE_OVERVIEW = 1u << 3,
};

/* One of a node's bodies (MS_NODE_SET_SHAPES): a rounded rect in the node's
 * own logical px (its top-left is 0,0). */
typedef struct ms_shape {
    ms_rect rect;
    float radius;
    uint32_t reserved;
} ms_shape;

typedef struct ms_node {
    uint32_t set; /* ms_node_field */
    uint32_t curve; /* ms_curve for rect, z and opacity changes in this call */
    ms_rect rect;   /* in its space (default: the screen), logical px */
    float z;         /* below 0: under the whole desktop, wallpaper and all (a backdrop) */
    float radius;
    float color[4];  /* RGBA, not premultiplied */
    float color2[4];
    float opacity;
    uint32_t space;  /* a workspace, or MS_SPACE_SCREEN (the default) */
    uint32_t material;
    uint32_t rim;
    uint32_t shadow;
    float ring_px;
    uint32_t nholes; /* DIM: holes[0..nholes) */
    float hole_radius;
    ms_rect holes[4]; /* same space as rect */
    ms_str icon;      /* ICON: the app id (borrowed for the call) */
    uint32_t firm;
    uint32_t desktop;
    /* MS_NODE_SET_CATCH_RECTS: where the node takes the pointer, in the node's
     * own logical px (its top-left is 0,0), copied during the call; none (n 0)
     * is nowhere. Elsewhere the pointer goes to whatever is below. */
    const ms_rect *catch_rects;
    uint32_t ncatch;
    uint32_t reserved2;
    /* MS_NODE_SET_SHAPES: up to 8 bodies (one canvas drawing separate
     * islands, a sheet with a card floating on it), copied during the call.
     * The node's shadow, material (glass) and rim are drawn for each shape
     * instead of for the node's rect, and other items' shadows fall on each;
     * what the node paints stays the plugin's. n 0 (or a reveal on the
     * node, whose box wins): the whole rect again. */
    const ms_shape *shapes;
    uint32_t nshapes;
    uint32_t reserved3;
    /* MS_NODE_SET_ORDER: drawn (and hit) where a z of this value would be, its
     * shadow still cast from `z` (as ms_item.order: the compact bar casts at a
     * popout's height, one shadow with the sheets hanging from it, yet stays in
     * the chrome slot under window flights). Not for an attached node. */
    float order;
    uint32_t reserved4;
} ms_node;

/* A touchpad gesture, offered to the plugin before the core's own
 * handling. Taking the begin (returning 1) takes the whole gesture. */
enum ms_gesture_kind { MS_GESTURE_SWIPE = 1, MS_GESTURE_PINCH = 2, MS_GESTURE_HOLD = 3 };
enum ms_gesture_phase { MS_GESTURE_BEGIN = 1, MS_GESTURE_UPDATE = 2, MS_GESTURE_END = 3, MS_GESTURE_CANCEL = 4 };

typedef struct ms_gesture {
    uint32_t kind;
    uint32_t phase;
    uint32_t fingers; /* begin only */
    uint32_t reserved;
    double dx, dy;    /* update: logical px */
    double scale;     /* pinch: since begin */
    double rotation;  /* pinch: degrees, this update */
} ms_gesture;

/* canvas_paint(): where to draw. The core's GL context is current and
 * `fbo` is bound, its viewport the whole texture. Row 0 is the top: draw
 * y down from the top (Skia: kTopLeft_GrSurfaceOrigin; raw GL: a
 * viewport/scissor y counts from the texture's first row, which is shown
 * at the top). Pixels are premultiplied RGBA. Draw at least `damage`
 * (texture px); everything else keeps what was painted before, unless
 * `fresh` (a new texture: its contents are undefined, damage is all of
 * it). Leave GL however you like: the core resets the state it relies on
 * after the call (but don't delete its fbo or texture). */
typedef struct ms_canvas_target {
    uint32_t fbo;        /* GL framebuffer name, bound */
    uint32_t texture;    /* its GL_TEXTURE_2D colour attachment */
    uint32_t format;     /* the texture's GL internal format (GL_RGBA8) */
    uint32_t fresh;      /* 1: a new texture, paint all of it */
    int32_t width, height; /* texture px */
    uint32_t ndamage;
    uint32_t reserved;   /* ms_canvas_target_flags */
    const ms_rect *damage; /* [ndamage], texture px, inside the texture (borrowed) */
    /* MS_CANVAS_ASYNC only: a GLsync (as a number) the painting thread must
     * glWaitSync() on before writing `texture` (the core's last use of it is
     * behind it); 0: none. The core deletes it once canvas_ready() comes. */
    uint64_t wait_sync;
} ms_canvas_target;

enum ms_canvas_target_flags {
    MS_CANVAS_BATCH_MORE = 1u << 0, /* more canvases follow in this frame's batch */
    MS_CANVAS_RECORD = 1u << 1,     /* a compose canvas (canvas_backdrop): run the frame and keep what
                                     * to draw (an SkPicture); don't draw. canvas_compose() draws. */
    MS_CANVAS_ASYNC = 1u << 2,      /* an async canvas (canvas_async): no fbo is bound and nothing may be
                                     * drawn here. Record the frame; a thread of the plugin's, its GL
                                     * context from gl_worker_bind(), draws it into `texture` (its own fbo
                                     * over it), at least `damage`, everything else as it was in this
                                     * texture (a ring of them: damage is what changed since this one was
                                     * shown), then canvas_ready(). */
};

/* canvas_compose(): what is under a compose canvas, for the plugin to draw
 * from (blurred, tinted, however it likes) with no copy: the core's own GL
 * texture, sharp, at the output's resolution, premultiplied, row 0 the top
 * (Skia: kTopLeft_GrSurfaceOrigin). Borrowed for the call: sample it, never
 * write, bind as a target or delete it. Its top-left `used_w` x `used_h` px
 * hold the picture (the texture is pooled, so it can be bigger) and show what
 * lies under `rect` of the canvas (texture px of the canvas; it reaches past
 * the extent by the margin, cut at the screen's edges, so x and y can be
 * negative). texture.texture 0: nothing is under it (off screen). */
typedef struct ms_canvas_backdrop {
    ms_texture texture;
    ms_rect rect;            /* canvas px the used part covers */
    int32_t used_w, used_h;  /* texture px in use */
    uint32_t changed;        /* 1: captured anew for this call */
    uint32_t reserved;
} ms_canvas_backdrop;

typedef void (*ms_reply_fn)(void *user, ms_str text);

/* -------- What the compositor offers (filled in by the host) ---------- */
/* One type of a drag's data. */
typedef struct ms_dnd_item {
    ms_str mime;
    const void *data;
    size_t len;
} ms_dnd_item;

/* ms_dnd_action: the wl_data_device_manager actions. */
enum ms_dnd_action { MS_DND_COPY = 1u << 0, MS_DND_MOVE = 1u << 1, MS_DND_ASK = 1u << 2 };

typedef struct ms_host {
    uint32_t abi_version; /* MS_ABI_VERSION of the compositor */
    uint32_t size;        /* sizeof(ms_host) as the compositor knows it */
    void *ctx;            /* pass as the first argument to every function */

    /* --- general --- */
    void (*log)(void *ctx, int level, ms_str message); /* 0 error, 1 warn, 2 info, 3 debug */
    /* In unload(): bytes for the next version's init (replaces any earlier stash). */
    void (*stash)(void *ctx, const void *data, size_t len);
    uint64_t (*time_ms)(void *ctx); /* monotonic, since the compositor started */
    /* Calls the module's timer() after `ms` (every `ms` if repeat). Timers die with the module. */
    ms_handle (*timer_start)(void *ctx, uint32_t ms, uint32_t repeat);
    void (*timer_cancel)(void *ctx, ms_handle timer);
    /* `sh -c command` in the session's environment (WAYLAND_DISPLAY set). Returns the pid or 0. */
    uint32_t (*spawn)(void *ctx, ms_str command);
    /* Reload the plugin (after the current callback), e.g. from a key binding. */
    void (*request_reload)(void *ctx);

    /* --- window management (ids from window()) --- */
    void (*window_activate)(void *ctx, uint64_t id); /* restores, switches workspace, focuses */
    void (*window_close)(void *ctx, uint64_t id);    /* asks the client to close */
    void (*window_set_minimized)(void *ctx, uint64_t id, uint32_t on);
    void (*window_set_maximized)(void *ctx, uint64_t id, uint32_t on);
    void (*window_set_fullscreen)(void *ctx, uint64_t id, uint32_t on);
    void (*window_set_floating)(void *ctx, uint64_t id, uint32_t on);
    void (*window_move_to_workspace)(void *ctx, uint64_t id, uint32_t workspace);
    void (*workspace_activate)(void *ctx, uint32_t workspace);
    void (*overview_set)(void *ctx, uint32_t on);
    /* Any key-binding action by name (see the README's list): "close", "maximize",
     * "workspace" (a = index), "focus" (a, b = dx, dy), ... Returns 0 if unknown. */
    int (*action)(void *ctx, ms_str name, int32_t a, int32_t b);
    /* Keep tiles out of this much of the output's edges (logical px), on top
     * of the layer surfaces' exclusive zones (the original's dock width). */
    void (*reserve_area)(void *ctx, int32_t top, int32_t right, int32_t bottom, int32_t left);

    /* --- the look --- */
    /* style NULL: back to the default for that namespace. */
    void (*layer_style)(void *ctx, ms_str name_space, const ms_layer_style *style);
    /* Where the next layer surface with this namespace grows from (and shrinks back to). */
    void (*hero_origin)(void *ctx, ms_str name_space, ms_rect rect);
    /* The dock icon a window of this app minimizes into (w = 0 forgets it). */
    void (*dock_icon)(void *ctx, ms_str app_id, ms_rect rect);
    /* The icon (PNG or SVG path) drawn on the app's tile-drag card. */
    void (*app_icon)(void *ctx, ms_str app_id, ms_str path);

    /* --- everything else the compositor's JSON IPC does ---
     * One request of crates/common/src/ipc.rs (e.g. {"type":"set_tuning",...});
     * each reply line goes to reply(). Returns 0 if it didn't parse. */
    int (*request_json)(void *ctx, ms_str json, ms_reply_fn reply, void *user);

    /* --- sockets: the compositor listens and keeps the connections, so
     * they survive reloads. Line-based: socket_data() gets one line at a
     * time, without its newline. --- */
    /* A relative path is under $XDG_RUNTIME_DIR. Listening again on the same path
     * (after a reload) returns the same listener. 0 on failure. */
    ms_handle (*socket_listen)(void *ctx, ms_str path);
    int (*socket_send)(void *ctx, ms_handle conn, const void *data, size_t len); /* 0 if gone */
    void (*socket_close)(void *ctx, ms_handle conn);
    /* Kept with the connection and handed back on the replay after a reload. */
    void (*socket_set_tag)(void *ctx, ms_handle conn, ms_str tag);

    /* --- Wayland protocols (see above) --- */
    /* Advertise `interface_name` from the protocol XML at `xml_path` at `version`.
     * Again after a reload: the same global. 0 on failure (the log says why). */
    ms_handle (*proto_global)(void *ctx, ms_str xml_path, ms_str interface_name, uint32_t version);
    /* An event on a protocol object. Checked against the XML: 0 (and a log line) on a mismatch. */
    int (*proto_send)(void *ctx, ms_handle object, uint32_t opcode, const ms_arg *args, uint32_t nargs);
    /* A server-created object for an event's new_id argument (interface from a registered XML). */
    ms_handle (*proto_create)(void *ctx, ms_handle client, ms_str interface_name, uint32_t version);
    void (*proto_destroy)(void *ctx, ms_handle object);
    void (*proto_error)(void *ctx, ms_handle object, uint32_t code, ms_str message);
    void (*proto_set_tag)(void *ctx, ms_handle object, ms_str tag);

    /* --- surfaces and clients --- */
    int (*surface_info)(void *ctx, ms_handle surface, ms_surface_info *out); /* 0 if unknown */
    uint32_t (*client_pid)(void *ctx, ms_handle client);

    /* --- scene items (see above) --- */
    /* `surface` is ms_window.surface or ms_layer.surface. 0 if it's no item. */
    int (*item_set)(void *ctx, ms_handle surface, const ms_item *item);
    void (*shadow_params)(void *ctx, const ms_shadow_params *params);
    void (*rim_params)(void *ctx, const ms_rim_params *params);
    void (*blur_params)(void *ctx, const ms_blur_params *params);
    void (*light_params)(void *ctx, const ms_light_params *params);

    /* --- child processes the core keeps (they outlive reloads) ---
     * `sh -c command`. The tag comes back with process_open() after a
     * reload; process_exit() tells when it ends. 0 on failure. */
    ms_handle (*process_spawn)(void *ctx, ms_str command, ms_str tag);
    int (*process_signal)(void *ctx, ms_handle process, int signal); /* 0 if gone */

    /* --- the camera over the spaces (workspaces) ---
     * position: which space is centred (fractional between them); zoom: 1
     * at rest, smaller to see several. follow: track a moving target
     * without overshoot (fingers). It rides the motion style's Workspace
     * and Overview curves; `reserved` must be 0. */
    void (*camera_set)(void *ctx, float position, float zoom, uint32_t reserved, uint32_t follow);

    /* --- nodes --- */
    ms_handle (*node_create)(void *ctx, uint32_t kind);
    int (*node_set)(void *ctx, ms_handle node, const ms_node *node_props);
    void (*node_destroy)(void *ctx, ms_handle node);

    /* An item's shape: the rounded rect inside it (item-local logical px)
     * where its shadow, material and rim are drawn, e.g. a popout's box
     * animating inside a buffer kept at full size. shape NULL: the whole
     * item. shadow_strength scales its shadow (1 normal, 0 none). Applied
     * at once (the client animates it). 0 if `surface` is no item. */
    int (*item_shape)(void *ctx, ms_handle surface, const ms_rect *shape, float radius, float shadow_strength);

    /* Ends the pointer grab taken through move_request() (Escape, say):
     * grab_end(cancelled 1) follows, after the current callback. */
    void (*pointer_grab_end)(void *ctx);

    /* A SNAPSHOT node's picture: `surface` (a window's or layer's, with its
     * subsurfaces) as it is now, cut to `crop` (surface-local logical px;
     * NULL: a window's geometry, else the whole surface). Taken once:
     * call again for a newer one. 0 if there's nothing to picture. */
    int (*node_snapshot)(void *ctx, ms_handle node, ms_handle surface, const ms_rect *crop);

    /* Which space (workspace) is under the output-local point (x, y) with
     * the camera where it is right now (zoomed out too), and that point in
     * the space's own coordinates. 0 if it's between spaces or off them. */
    int (*space_at)(void *ctx, double x, double y, uint32_t *space, double *local_x, double *local_y);

    /* A process_spawn() child's pid (the `sh -c`'s, which an `exec` in the
     * command makes the program's own); 0 once it's gone. */
    uint32_t (*process_pid)(void *ctx, ms_handle process);

    /* The spaces (workspaces) as a list the plugin edits: a new empty one at
     * `index` (those from there on, and the camera if it's on them, move one
     * along: nothing on screen jumps), or the empty one at `index` removed
     * (later ones move back). Windows, items and nodes keep their place;
     * their workspace numbers change (MS_CHANGED). 0 if refused (full at
     * 32; not empty; the last one). */
    int (*workspace_insert)(void *ctx, uint32_t index);
    int (*workspace_remove)(void *ctx, uint32_t index);

    void (*input_config)(void *ctx, const ms_input_config *config);

    /* Restricts a proto_global() to some processes: by pid (or its parent:
     * a `sh -c`), or by executable path (/proc/<pid>/exe). Others never see
     * it advertised. Unrestricted until the first call; pid 0 with an empty
     * path lifts it again. For globals that expose other clients (a capture
     * monitor). 0 if `global` is unknown. */
    int (*proto_global_allow)(void *ctx, ms_handle global, uint32_t pid, ms_str executable);
    /* Every screen capture by this process (wlr-screencopy) gets solid gray
     * frames instead of the screen while on (the client isn't told). */
    void (*capture_blank)(void *ctx, uint32_t pid, uint32_t on);

    /* luminance() at most every interval_ms (min 50; 0 stops it): the
     * primary output's picture level, measured on the frame just drawn. */
    void (*luminance_watch)(void *ctx, uint32_t interval_ms);

    /* A window's (or layer surface's) own content as it is now, rendered
     * and read back into a memfd (see ms_capture). 0 if nothing to picture. */
    int (*surface_capture)(void *ctx, ms_handle surface, ms_capture *out);
    /* socket_send() with a file descriptor alongside (SCM_RIGHTS): the
     * receiver gets its own copy, the caller keeps `fd`. 0 if gone. */
    int (*socket_send_fd)(void *ctx, ms_handle conn, const void *data, size_t len, int fd);
    /* 1: input-method popups stay where the text cursor is now (again on
     * each call); 0: they follow it as usual. */
    void (*input_popup_pin)(void *ctx, uint32_t on);
    /* The plugin's pointer grab from now, as after a taken move_request
     * (call it from button() on a press over the plugin's own bar):
     * grab_end() follows when all buttons are up. */
    int (*pointer_grab_begin)(void *ctx);
    /* A reveal (see ms_reveal): the item drawn as a box that changes shape,
     * its content uncovered in place by its own edge. NULL: off. 0 if
     * `surface` is no item. */
    int (*item_reveal)(void *ctx, ms_handle surface, const ms_reveal *reveal);
    /* A SNAPSHOT node's picture held still at `picture` (the node's space)
     * while `clip` (same space, rounded by clip_radius) springs on `curve`:
     * the picture is shown only inside clip and the node's box. Its color,
     * when not clear, fills the box under the picture. picture NULL: off
     * (the picture stretched over the box, as before). */
    int (*node_picture)(void *ctx, ms_handle node, const ms_rect *picture, const ms_rect *clip, float clip_radius,
                        uint32_t curve);
    /* The motions the plugin draws itself (ms_takeover bits): the core's own
     * spawn, minimize and close animations stop for those. */
    void (*motion_takeover)(void *ctx, uint32_t mask);
    /* The workspace strip's direction: 0 a column (the default), 1 a row
     * (the top bar's). The camera, the overview and the swipes follow it. */
    void (*workspace_axis)(void *ctx, uint32_t horizontal);
    /* The overview following the fingers: `progress` 0 (shut) .. 1 (open).
     * `done` 1: the gesture is over: it runs on to open (progress > 0.5) or
     * shut, and the shell is told (as overview_set). */
    void (*overview_scrub)(void *ctx, float progress, uint32_t done);

    /* --- accounts (instant user switching) ---
     * One account at a time is on screen, the owner (the compositor's own
     * uid at start). Everything of the others is parked by the core: their
     * windows (with their workspaces, tiling and focus) and layer surfaces
     * are out of the scene, the input and the world the plugin sees; their
     * clients keep running. owner_set() swaps: the leaving account's
     * windows and layers come as MS_REMOVED, the arriving one's as
     * MS_ADDED, then workspaces(). The clipboard is cleared. The primary
     * account alone gets session-lock, input-method, virtual-keyboard,
     * data-control and output-power; captures by an account that isn't on
     * screen get gray. */
    /* A process's account (MYSHELL_TEST_UID counts in test runs, as for
     * clients); 0xffffffff if unknown. */
    uint32_t (*pid_uid)(void *ctx, uint32_t pid);
    void (*owner_set)(void *ctx, uint32_t uid);
    uint32_t (*owner_get)(void *ctx);
    /* Accept Wayland clients on a listening socket made elsewhere (another
     * account's, from myshell-userswitchd). Takes the fd. 0 on failure. */
    int (*wayland_listen_fd)(void *ctx, int fd);
    /* socket_listen() on a listening socket made elsewhere: takes the fd;
     * the listener outlives reloads (stash its handle), its path is left
     * alone. 0 on failure. */
    ms_handle (*socket_listen_fd)(void *ctx, int fd);

    /* item_reveal() with an outline (see ms_outline); NULL outline: plain
     * item_reveal(); NULL reveal: off. */
    int (*item_reveal_outline)(void *ctx, ms_handle surface, const ms_reveal *reveal, const ms_outline *outline);

    /* Idle inhibited by the plugin (nonzero) on top of the clients'
     * idle-inhibit-v1 objects: ext-idle-notify reports no idle while either
     * holds. Kept by the core across reloads (re-set it from the stash). */
    void (*idle_inhibit)(void *ctx, uint32_t on);

    /* --- held keys ---
     * From key() for a press, then return 1: the press is held back
     * instead of swallowed (the client hasn't seen it, nor the modifiers
     * it changes). key_hold_end() settles it: deliver nonzero = the client
     * gets the press now (before the key being handled, when called from
     * key()), 0 = never (its release is swallowed too). Released while
     * still held: delivered whole, press then release (a tap). One key at
     * a time; holding another delivers the first. */
    void (*key_hold)(void *ctx);
    void (*key_hold_end)(void *ctx, uint32_t deliver);

    /* The core's open motion on a mapped window (it grows from 85 % at its
     * centre while fading in), for a plugin that took MS_TAKE_SPAWN and
     * picks the windows that get it. 0 if no such mapped window or
     * animations are off. */
    int (*window_open)(void *ctx, uint64_t window);

    /* The camera's strip (see ms_camera_params); NULL: the core's. */
    void (*camera_params)(void *ctx, const ms_camera_params *params);
    /* The surface the pointer is on (a window's, a layer surface's, as in
     * ms_window.surface / ms_layer.surface), 0 if none gets it. */
    ms_handle (*pointer_focus)(void *ctx);

    /* A SNAPSHOT node's picture from the plugin's own pixels: w x h, RGBA
     * bytes (R first), premultiplied, rows top first, w*4 bytes each;
     * copied. Drawn stretched to the node's rect, rounded, like a
     * node_snapshot picture (a gradient the plugin renders). 0 if no such
     * node or the size is bad. */
    int (*node_pixels)(void *ctx, ms_handle node, int32_t w, int32_t h, const uint8_t *rgba);
    /* A slot in the camera's strip: room for `open` (0..1) of a whole
     * workspace before workspace `before` (1..count; 0 = none), the
     * workspaces either side parting by half each, so the gap's middle
     * stays put on screen. Springs on `curve` (MS_CURVE_INSTANT jumps).
     * Everything in workspace space moves with it, space_at() included;
     * MS_SPACE_CAMERA rides with the workspace nearest the camera.
     * workspace_insert(before) while it's open lands the new workspace in
     * the slot (the camera moves with it, nothing jumps) and clears it;
     * any other insert or remove clears it at once. */
    void (*strip_slot)(void *ctx, uint32_t before, float open, uint32_t curve);
    /* A window's or layer surface's glass and rim faded to `opacity` (0..1)
     * on `curve` (from 1 the first time; MS_CURVE_INSTANT jumps), its
     * shadow, content and reveal fill left alone (a minimize's box losing
     * its blur and reflection on the way to the tray). opacity < 0: off.
     * 0 if `surface` is no item. */
    int (*item_fx_opacity)(void *ctx, ms_handle surface, float opacity, uint32_t curve);
    /* A node drawn in an item's own px, as that item's reveal box is (so it
     * rides the item's rect and zoom exactly: a frame round a window in
     * flight), its z an offset from the item's; its space is unused while
     * attached. `surface` 0: detached (its rect is then in its space again:
     * set it). 0 if no such node or item. item_fx_opacity() takes a node
     * as well (its glass and rim). */
    int (*node_attach)(void *ctx, ms_handle node, ms_handle surface);
    /* A colour ramp for every output's hardware gamma LUT: `size` entries
     * of red, then `size` of green, then `size` of blue (0..65535, input
     * spread evenly from black to white), copied and resampled to each
     * CRTC's own LUT size. Loaded now, on each output connected later and
     * on each return to the session's VT; kept by the core across reloads.
     * NULL or size < 2: the LUT back in bypass. Nothing is rendered: an
     * output without a hardware LUT (nested, headless) ignores it.
     * Returns how many outputs took it. */
    int (*output_gamma)(void *ctx, const uint16_t *ramp, uint32_t size);
    /* Adaptive brightness's shroud, as a colour transform (no node over
     * anything): an item under cover c (0..1, item_shroud) has every colour
     * it draws (content, popups, fill, glass, rim, attached nodes) scaled as
     * black at alpha 1 - transmission^(c/2.2) over it alone would, its
     * coverage kept (no direct scanout while < 1). `transmission` is the
     * light a full shroud lets through (linear, 0..1; 1 = off, the default);
     * items with no cover of their own (and the core's wallpaper) take
     * `default_cover`. Live glass shows what's under it as drawn (already
     * under its own shroud). Kept across reloads. */
    void (*shroud_set)(void *ctx, float transmission, float default_cover);
    /* A window's, layer surface's or node's cover (0 gets the boost .. 1
     * held at base); < 0: back to the default. 0 if no such item. */
    int (*item_shroud)(void *ctx, ms_handle item, float cover);

    /* Idle is inhibited: a client holds an idle-inhibit-v1 object (a video
     * playing) or the plugin set idle_inhibit(). Nonzero = inhibited. */
    uint32_t (*idle_inhibited)(void *ctx);
    /* An ext-session-lock is active (the screen shows only lock surfaces). */
    uint32_t (*session_locked)(void *ctx);

    /* --- canvases: the plugin's own drawing (Skia, or plain GL) ---
     * A CANVAS node shows a texture the core owns and the plugin paints
     * on the core's own GL context, in canvas_paint(): no copy, no client
     * buffer. Placed, rounded, faded, glassed, shadowed and attached as
     * any node (node_set, node_attach). Only what the plugin damages is
     * repainted, and only that part of the screen is redrawn. The texture
     * and its fbo live in the core: they survive a reload (stash the node
     * handles, as for any node), and the new version is asked to paint
     * every canvas whole (its GPU state, a Skia context, is new). */
    /* The texture's size in px (usually the node's rect times the output
     * scale): a new texture, painted whole (fresh) before the next frame.
     * The same size again does nothing. 0 if no such canvas or the size is
     * bad (1..8192). Opaque (flags & 1): the plugin covers every pixel at
     * alpha 1, so what's under it isn't drawn (a desktop); honoured while
     * the node has no radius and full opacity. */
    int (*canvas_size)(void *ctx, ms_handle node, int32_t w, int32_t h, uint32_t flags);
    /* Part of a canvas to repaint (texture px; NULL: all of it):
     * canvas_paint() comes before the next frame, with every rect damaged
     * since. Callable from anywhere, canvas_paint() too (for the frame
     * after). 0 if no such canvas or it has no size yet. */
    int (*canvas_damage)(void *ctx, ms_handle node, const ms_rect *rect);
    /* A GL (GLES 3) function of the core's context, by name
     * ("glDrawArrays"; eglGetProcAddress): build Skia's GrGLInterface
     * from it (GrGLMakeAssembledInterface). NULL if unknown. */
    void *(*gl_proc)(void *ctx, const char *name);
    /* Makes the core's GL context current outside canvas_paint() (where it
     * always is): before freeing GPU state in unload() (Skia's
     * releaseResourcesAndAbandonContext()), or making it in init. 0 if
     * there's no GL context (yet). */
    int (*gl_make_current)(void *ctx);

    /* --- fds: the plugin's own threads and files, woken by the core ---
     * Calls the module's fd_ready() from the compositor's loop while `fd`
     * is readable (events & 1) or writable (events & 2), level-triggered:
     * read until EAGAIN or it comes again. The fd stays the plugin's
     * (borrowed; never closed by the core): fd_unwatch() before closing
     * it. A thread's handoff: an eventfd it writes, watched here, so the
     * compositor thread wakes only when there's something (no polling
     * timer). Watches die with the module, as timers do. 0 on failure. */
    ms_handle (*fd_watch)(void *ctx, int fd, uint32_t events);
    void (*fd_unwatch)(void *ctx, ms_handle watch);
    /* An icon file (PNG or SVG) rasterized by the core's own rasterizer (the
     * one behind ICON nodes) into `out`: size x size premultiplied RGBA8
     * (size * size * 4 bytes), fitted and centred. size 8..512. 1 on
     * success, 0 if the file can't be read. Takes a few ms for an SVG: call
     * it for what's about to show and keep the pixels. */
    int (*icon_rgba)(void *ctx, ms_str path, int32_t size, uint8_t *out);

    /* A VIEW node (node_create(MS_NODE_VIEW)) shows `crop` (texture px of
     * the source canvas, as canvas_size counts them) of canvas `source`,
     * stretched to the node's rect and rounded by its radius, live: a repaint
     * of the source shows. A shared element between two canvases (a bar
     * button flying into a popout's header) is two views crossfading while
     * their rects spring. The view shows nothing until the source has been
     * painted. 0 if either is no such node, `node` is no VIEW or `source`
     * no CANVAS. `source` 0: shows nothing. */
    int (*node_view)(void *ctx, ms_handle node, ms_handle source, const ms_rect *crop);
    /* A node's edge bloom on demand, in the node's rim (ms_rim_params'
     * bloom_strength 0-3 and bloom_px reach, 1-16, for this node alone),
     * springing there on `curve` from where it is (MS_CURVE_INSTANT, or the
     * first call: placed there). Needs the node's rim on (MS_NODE_SET_RIM)
     * and bloom on in the settings. strength < 0: back to the global look.
     * 0 if no such node. A pulse is two calls: up, then down. */
    int (*node_bloom)(void *ctx, ms_handle node, float strength, float reach_px, uint32_t curve);
    /* The keyboard's repeat: `rate` keys a second after `delay` ms held (the
     * settings', as clients get them). A core that has it sends key_up()
     * too, so a plugin taking keys (a text field it draws) repeats them
     * itself: from a press it took until that key's key_up(). */
    void (*key_repeat)(void *ctx, int32_t *rate, int32_t *delay);

    /* --- drag and drop (the plugin's UI as a source and a target) ---
     * A drag of the plugin's data from the button held now (call it from
     * pointer() while one is: a press that has moved far enough): `items`
     * are its types with their bytes (copied), `actions` the ms_dnd_action
     * bits it allows (0: copy). Clients take it like any drag; the plugin's
     * own drop targets too (dnd_drop with own 1). The pointer is the drag's
     * until the release (a grab of the plugin's ends: grab_end); pointer()
     * keeps coming, for the icon the plugin moves itself. dnd_end() says how
     * it ended. 0 if no button is held or the screen is locked. */
    int (*dnd_start)(void *ctx, const ms_dnd_item *items, uint32_t n, uint32_t actions);
    /* A node (a canvas) takes drags (1) or no longer (0): over it, with no
     * client surface or catching node above, the module's dnd_over() is
     * asked what it takes, and gets dnd_drop() on the drop. */
    int (*node_drop)(void *ctx, ms_handle node, uint32_t on);

    /* --- capturing the screen ---
     * A picture of the primary output as composed (every window, layer and
     * plugin node; the pointer too with MS_CAPTURE_CURSOR), `region` logical
     * px of the output (NULL: all of it), at the output's scale. Served right
     * after the output's next frame (one is asked for), answered by the
     * module's output_captured() with this request's handle. Not blanked
     * (capture_blank is for clients). 0 if refused: no output, the screen is
     * locked, or a canvas paint is running. Requests outstanding at a reload
     * are dropped (as timers are). */
    ms_handle (*output_capture)(void *ctx, const ms_rect *region, uint32_t flags);

    /* --- recording the screen ---
     * The frames record_start() would write for `region` (logical px of the
     * primary output; NULL: all of it): their size in px. 0 if nothing is
     * left of the region. The same rounding as record_start's, for the
     * encoder's command line. */
    int (*record_size)(void *ctx, const ms_rect *region, int32_t *w, int32_t *h);
    /* `command` (sh -c) spawned with a pipe on its stdin, and the region's
     * frames written to it: raw RGBA (R first, premultiplied), rows top first,
     * w*4 bytes each, back to back, no timestamps (stamp them on arrival:
     * ffmpeg's -use_wallclock_as_timestamps 1). A frame comes after an output
     * frame that changed something, at most `fps` a second; while nothing
     * changes the last one is sent again four times a second. MS_CAPTURE_CURSOR
     * in `flags` draws the pointer in. The handle is a process handle (as from
     * process_spawn: process_exit when it ends, replayed with `tag` after a
     * reload; the recording goes on across a reload). 0 if refused: no
     * output, the screen is locked, a canvas paint is running, or the command
     * couldn't start. */
    ms_handle (*record_start)(void *ctx, const ms_rect *region, uint32_t flags, uint32_t fps, ms_str command, ms_str tag);
    /* The last frame once more, then the pipe closes: the encoder finishes
     * its file and exits (process_exit). 0 if not a live recording. The
     * compositor quitting stops every recording this way and gives the
     * encoders 3 s. */
    int (*record_stop)(void *ctx, ms_handle recording);

    /* --- typing ---
     * From key(): the character the key being handled types as the keyboard
     * layout and modifiers make it (Shift+8 is '*', Shift+a is 'A', AltGr and
     * dead keys applied), as a Unicode code point; 0 when it types nothing
     * (an arrow, a modifier) or outside key(). key()'s keysym is the key
     * without its modifiers ('8'), for bindings; a text field the plugin
     * draws types this. A held key's repeat is the plugin's: keep it from
     * the press. */
    uint32_t (*key_char)(void *ctx);

    /* --- the desktop ---
     * The wallpaper the core draws under the desktop (and blurs for the
     * desktop picture): a PNG/JPEG path; "" for the built-in one. Decoded
     * on the next frame (that frame waits for it); the same path again does
     * nothing. Lasts across reloads. */
    void (*wallpaper_set)(void *ctx, ms_str path);
    /* The plugin node the pointer is on: the topmost node that catches it
     * there (MS_NODE_SET_CATCH, within its catch_rects), as the core hit-
     * tests; 0 when a surface (or nothing) gets the pointer. With
     * pointer_focus(): who owns a press. */
    ms_handle (*pointer_node)(void *ctx);

    /* --- the pointer's picture ---
     * 1: the core draws no pointer (over any surface or node: a video's
     * controls hiding it with themselves); 0: the client's own again. The
     * pointer still moves and clicks. Yours to undo: the flag stays set
     * across a reload, so unload() clears it. */
    void (*cursor_hide)(void *ctx, uint32_t hidden);

    /* --- a picture on the GPU for the plugin's own drawing ---
     * A SNAPSHOT node's picture as a GL texture (ms_texture), to draw from in
     * canvas_paint() with no copy through memory (a window's picture in a
     * canvas: node_snapshot it into a node that is never shown, then sample
     * this). 0 if `node` is no SNAPSHOT node or has no picture yet. */
    int (*node_texture)(void *ctx, ms_handle node, ms_texture *out);

    /* --- clipboard ---
     * Sets the seat's clipboard selection from the plugin (`items` are MIME
     * type + bytes pairs; empty n clears it). Does not fire clipboard_owner.
     * Returns 1 on success. */
    int (*clipboard_set)(void *ctx, const ms_dnd_item *items, uint32_t n);

    /* --- a canvas the plugin draws whole, backdrop included ---
     * Makes CANVAS `node` a compose canvas: the core draws nothing of its
     * own for it but the texture. `extent` (texture px of the canvas) is the
     * part that needs what is under it, `margin` (px) how far past it the
     * plugin samples (a blur's reach); NULL: an ordinary canvas again.
     * From then on canvas_paint() comes with MS_CANVAS_RECORD (before the
     * frame, host functions as usual: run the frame, keep the draw list)
     * and canvas_compose() draws it, while the frame is built, whenever the
     * canvas was damaged or something under the extent changed. Call again
     * when the extent changes. 0 if `node` is no canvas. */
    int (*canvas_backdrop)(void *ctx, ms_handle node, const ms_rect *extent, int32_t margin);

    /* --- the glass's edge, and glass where the client asked for it --- */
    void (*lens_params)(void *ctx, const ms_lens_params *params);
    /* The rectangles of a wl_region (a request's object argument; read it
     * during that request, the client may destroy it right after): up to
     * `cap` of them into `out`, surface-local logical px. Returns how many
     * the region has (more than `cap`: `out` holds the first `cap`); a
     * region with subtracted rectangles answers with one, the bounding box
     * of what was added. 0: empty, or not a region. */
    uint32_t (*region_rects)(void *ctx, ms_handle region, ms_rect *out, uint32_t cap);
    /* Where a window's or layer surface's glass is: `n` boxes (at most
     * MS_GLASS_BOXES_MAX; surface-local logical px, as region_rects gives
     * them), each with the glass, its lens and rim, and the bloom; a box
     * corner on the item's own corner takes its radius, the others are
     * square. n 0: the whole item again. The item's shadow stays its
     * box's. Returns 0 if `surface` is neither. */
    int (*item_glass_boxes)(void *ctx, ms_handle surface, const ms_rect *boxes, uint32_t n);

    /* --- a key the user didn't press ---
     * Taps the key that types `keysym` (press, release) `count` times to the
     * client holding the keyboard focus, straight to it: no binding, no
     * key() hook. Held modifiers are let go for the taps and come back
     * after (locks such as Caps Lock stay), so a Shift still down from the
     * key just typed doesn't make Left a selection. The client gets them
     * after everything sent to it so far (an input-method commit made
     * earlier in the same request goes first). For an input method that
     * can only insert at the cursor: Left steps it back over what it put
     * in front. Returns 0 with no focus or no key for `keysym`. */
    int (*key_tap)(void *ctx, uint32_t keysym, uint32_t count);

    /* --- the heights the plugin places things at ---
     * The z of a window and of a popout (level 1 and 2 of shadow_model.hpp's
     * zForLevel; the user's Settings > shadow heights). The core places
     * what the plugin gives no z at these, and splits its glass by them:
     * glass at or above the chrome height (a quarter of the way from
     * window to popout) reads the far desktop picture and, when live, the
     * window picture (docs/scene.md). Default 1 and 1.5. */
    void (*shadow_heights)(void *ctx, float window_z, float popout_z);

    /* --- is the app still answering ---
     * Pings the client owning `window` (xdg_wm_base.ping) unless an earlier
     * ping to it is still unanswered. Pings are per client: every window of
     * it shares the one outstanding ping. Returns 0 when a ping was just sent
     * (the previous one, if any, was answered), >0 the ms the unanswered one
     * has waited (nothing sent), -1 for no such window or a dead client.
     * The core only asks; when that counts as hung is the plugin's call
     * (policy/heartbeat.cpp). */
    int64_t (*window_ping)(void *ctx, uint64_t window);

    /* --- painting off the compositor's thread (docs/canvas.md, "Async canvases") ---
     * A GL context sharing textures and sync objects with the core's, for a
     * thread of the plugin's: a handle (0 on failure). gl_worker_bind() is
     * the ONE host function callable from any thread: it makes `context`
     * current on the calling thread (0: unbinds), touching nothing else; 1
     * on success. Destroy it (compositor thread) after the thread unbound it
     * and stopped. Functions from gl_proc work in it. */
    uint64_t (*gl_worker_context)(void *ctx);
    int (*gl_worker_bind)(void *ctx, uint64_t context);
    void (*gl_worker_destroy)(void *ctx, uint64_t context);
    /* Makes CANVAS `node` async (on 1) or not: its texture becomes a ring of
     * them and canvas_paint() comes with MS_CANVAS_ASYNC (see there) from the
     * next paint. While one paint is out the canvas isn't asked again (its
     * damage waits). Its canvas_damage() asks for no frame: the paint starts
     * at the end of that loop iteration and canvas_ready() brings the frame
     * that shows it. Not for a compose canvas (ignored). A reload makes every
     * canvas plain again. 0 if `node` is no canvas. */
    int (*canvas_async)(void *ctx, ms_handle node, uint32_t on);
    /* The async paint into `texture` is done: `sync` a GLsync (as a number)
     * made after the drawing was flushed, which the core waits on (on the
     * GPU) before showing it, and deletes. Compositor thread. 0 if that paint
     * is no longer wanted (resized, destroyed, a reload): the sync is
     * deleted anyway. */
    int (*canvas_ready)(void *ctx, ms_handle node, uint32_t texture, uint64_t sync);

    /* --- the pointer's shape ---
     * A named cursor (xcursor / CSS name: "col-resize", "row-resize",
     * "all-scroll", "grabbing"...) drawn in place of whatever the client
     * under the pointer asked for, over any surface or node, until called
     * again with "" (or a name the core doesn't know). For pointer the
     * plugin owns: its drag handles, a grab. cursor_hide() wins over it.
     * A reload clears it. */
    void (*cursor_named)(void *ctx, ms_str name);

    /* --- paper grain on windows ---
     * A light paper grain drawn over the content of every window (never
     * fullscreen windows, screen-fixed ones such as PiP, layers, the desktop
     * or the shell's own surfaces). strength_pct 0-100 (0 = off; 100 is a
     * quarter opacity), speck_px 1-4 (logical px), texture_pct 0-100 (mottle
     * and fibres mixed into the fine grain). Procedural in the fragment
     * shader, so it costs a blended draw per window and no memory. */
    void (*paper_grain)(void *ctx, uint32_t strength_pct, uint32_t speck_px, uint32_t texture_pct);

    /* --- a canvas's reveal under a zoom ---
     * The size (logical px) the coordinates of `node`'s item_reveal are in;
     * w or h <= 0: its rect's, as before. With it set, the node's rect may
     * spring smaller or larger than that (a popout zooming 85% -> 100% as it
     * is revealed): the box, its outline and the texture scale together, the
     * box staying in the texture's own px. 0 if `node` is no node. */
    int (*node_reveal_size)(void *ctx, ms_handle node, float w, float h);

    /* --- edges fused with a neighbour or the screen ---
     * Where `node`'s glass edge is not an edge: past its side `side`
     * (ms_side), between `from` and `to` along that side (node px: x for
     * top and bottom, y for left and right), another surface carries on (a
     * sheet dropping out of it, the bar it drops from) or the screen does.
     * The core joins that neighbour to the node's box through a round
     * fillet of `fillet` px, and the lens, the ring and the bloom follow the
     * edge that is left: no bend, ring or glow along the fused stretch, the
     * edge beside it bending round the fillet. A neighbour reporting the
     * same join glows its own side of it. Up to MS_FUSED_MAX spans; n 0
     * clears (the core's own guesses again: sides flush with the screen,
     * sheets hanging from it). Kept until changed; spans move with the node.
     * 0 if `node` is no node. */
    int (*node_fused_edges)(void *ctx, ms_handle node, const struct ms_fused_span *spans, uint32_t n);

    /* Reload the compositor's own xcursor theme (when non-empty) and/or pixel size (when > 0). */
    void (*cursor_config)(void *ctx, ms_str theme, uint32_t size);

    /* A MS_SPACE_SCREEN node also drawn on the extra outputs where its rect
     * (main-output px, the layout's coordinates) reaches past the main
     * output: a drag card carried from one monitor to the next. Off by
     * default. 0 if `node` is no node. */
    int (*node_span)(void *ctx, ms_handle node, uint32_t on);

    /* --- fractional geometry (see ms_frect) ---
     * The same as their integer twins, with fractions kept: what follows
     * the pointer or a plugin's own progress stays smooth at scale 1.
     * item_rect_f: item_set() with MS_ITEM_RECT alone, on `curve` (`firm`:
     * without overshoot). A window is still asked to draw at whole px. */
    int (*item_rect_f)(void *ctx, ms_handle surface, const ms_frect *rect, uint32_t curve, uint32_t firm);
    /* node_set() with MS_NODE_SET_RECT alone, on `curve` (`firm` as above). */
    int (*node_rect_f)(void *ctx, ms_handle node, const ms_frect *rect, uint32_t curve, uint32_t firm);
    /* node_set() with MS_NODE_SET_SHAPES alone (up to 8; n 0: the whole rect). */
    int (*node_shapes_f)(void *ctx, ms_handle node, const ms_fshape *shapes, uint32_t n);
    /* item_reveal_outline(): NULL reveal: off; NULL outline: a plain reveal. */
    int (*item_reveal_f)(void *ctx, ms_handle surface, const ms_freveal *reveal, const ms_foutline *outline);
    /* node_picture(). */
    int (*node_picture_f)(void *ctx, ms_handle node, const ms_frect *picture, const ms_frect *clip, float clip_radius,
                          uint32_t curve);

    /* --- xdg-activation tokens for launches ---
     * A new activation token for a program the plugin is about to start (put
     * it in its XDG_ACTIVATION_TOKEN and DESKTOP_STARTUP_ID): a window that
     * activates with it reaches window_activation as MS_ACTIVATION_LAUNCH.
     * `app_id` is kept with it ("" if unknown). Valid for 60 s, for any number
     * of activations. Written NUL-terminated into out (cap bytes); returns
     * its length, 0 if it doesn't fit or there is no activation global. */
    uint32_t (*activation_token_new)(void *ctx, ms_str app_id, char *out, uint32_t cap);

    /* --- sandboxed clients (security-context-v1) ---
     * A window whose client came in through a sandbox's socket (Flatpak's):
     * writes "engine\napp_id\ninstance_id" NUL-terminated into out (cap
     * bytes; parts the sandbox didn't set are empty) and returns its length;
     * 0 if the window isn't sandboxed, is unknown, or it doesn't fit.
     * Sandboxed clients never see the privileged globals (session lock,
     * input method, virtual keyboard, data control, output power, screen
     * capture, layer shell, the toplevel list). */
    uint32_t (*window_sandbox)(void *ctx, uint64_t window, char *out, uint32_t cap);
    /* Whether sandboxed clients see a proto_global(): hidden from them until
     * opened with visible 1 (an app-facing protocol; never one that reaches
     * other clients or the shell). Independent of proto_global_allow. 0 if
     * `global` is unknown. */
    int (*proto_global_sandboxed)(void *ctx, ms_handle global, uint32_t visible);

    /* --- a declared outline (see ms_outline_piece) ---
     * `node`'s glass edge (the lens, the ring, the bloom) is the outline's:
     * the exact distance to `pieces` (node px; a revealed canvas: its
     * reveal's px), so where a neighbour carries on (the bar a sheet hangs
     * from, both given the same outline) there is no edge at all, the lens
     * bending round the fillets. With MS_EDGE_COVER the node is also drawn as
     * the outline: its glass, fill and content inside it, less `cut` (a
     * rounded box: the neighbour, which draws itself; NULL: none), the
     * content kept `gap` px clear of the edge (the ring and a sliver of
     * glass between them). `bound` is the part of the outline that differs
     * from the neighbour's own shape (what a change redraws, with the lens's
     * and the shadow's reach). n 0 clears (its box and spans again). Set it
     * each frame while it moves (frame_request). 0 if `node` is no node. */
    int (*node_edge_outline)(void *ctx, ms_handle node, const ms_outline_piece *pieces, uint32_t n, const ms_fshape *cut,
                             const ms_frect *bound, float gap, uint32_t flags);
    /* Ask for ms_module.frame before the next frame is drawn (once; ask again
     * from it to run on). A frame is drawn for it even if nothing else changed. */
    void (*frame_request)(void *ctx);
    /* node_edge_outline() for an item: a window's or a layer surface's
     * wl_surface handle (a window breaking out of the bar, beside the bar's
     * own outline). Pieces, cut and bound in the item's own px (its reveal's:
     * the surface's logical px), as for a node; MS_EDGE_COVER draws the
     * window's glass, fill and picture inside it. n 0 clears. Set it each
     * frame while it moves. 0 if `item` is neither. */
    int (*item_edge_outline)(void *ctx, ms_handle item, const ms_outline_piece *pieces, uint32_t n, const ms_fshape *cut,
                             const ms_frect *bound, float gap, uint32_t flags);
    /* Sticky modifiers, double taps and the Caps Lock key (ms_key_modes),
     * from now on. Kept across reloads. Sticky turned off lets go of any
     * modifier it holds. */
    void (*key_modes)(void *ctx, const ms_key_modes *modes);

    /* --- screen capture by clients (wlr-screencopy, ext-image-copy-capture) ---
     * Who may capture: `exes` is newline-separated executable paths, replacing
     * the list. Only these clients see the capture globals at all (the rest,
     * and every sandboxed client, never do; the plugin's own output_capture is
     * not affected). A line starting with '?' (e.g. "?/usr/libexec/xdg-desktop-
     * portal-wlr") is a client that gets pictures only of what it was granted
     * (capture_grant); everything else it captures comes out gray. Empty: no
     * client captures. Kept across reloads. */
    void (*capture_clients)(void *ctx, const char *exes);
    /* Grant (on 1) or take back (on 0) process `pid`'s capture of a source:
     * kind MS_CAPTURE_SRC_OUTPUT with `id` an ms_output_info id, or
     * MS_CAPTURE_SRC_WINDOW with `id` a window id. Taking back the last grant
     * of a source stops that process's ext-image-copy sessions of it. */
    void (*capture_grant)(void *ctx, uint32_t pid, uint32_t kind, uint64_t id, uint32_t on);
    /* A window's ext-foreign-toplevel-list identifier (what portals name a
     * window by) into `out` (NUL-terminated, cut to `cap`); its length, 0 if
     * the window has none. */
    uint32_t (*window_identifier)(void *ctx, uint64_t window, char *out, uint32_t cap);

    /* Switch the seat's XKB keymap at run time (`ms_keymap`). Kept across
     * reloads. If `km->keymap` is non-empty, compiles that XKB keymap text;
     * else if `km->layout` / `variant` / `options` are non-empty, compiles
     * that XkbConfig; else resets to the compositor's startup config. Returns
     * 1 on success, 0 if xkbcommon rejected the keymap (previous stands). */
    int (*set_keymap)(void *ctx, const ms_keymap *km);

    /* --- remote desktop (the RemoteDesktop portal) ---
     * One input event of a session the person allowed to control the
     * computer. The core asks nobody: only pass on what was agreed to. It is
     * queued and handled right after the hook that called this, as a mouse's
     * or keyboard's event would be (the plugin's hooks hear it too), but
     * can't switch VTs or quit the session. 0 if refused: the screen is
     * locked, or too many wait. Locking, switching accounts and a reload
     * release whatever is held. */
    int (*remote_input)(void *ctx, const ms_remote_input *ev);
    /* Nonzero while key(), button(), axis() or pointer() runs for one of
     * those events: a prompt must not take its answer from them. */
    uint32_t (*remote_input_now)(void *ctx);

    /* Moves the pointer to (x, y), in the px pointer() speaks (the primary
     * output's; another output is past its edge), as if it had gone there:
     * right after the hook that called this, so pointer() hears it. 0 and
     * nothing done while the screen is locked, a button or drag holds the
     * pointer, or no output is there. */
    int (*pointer_warp)(void *ctx, double x, double y);

    /* --- scroll capture (the core's window_probe.rs) ---
     * What each window's clients said they redrew since the last call, in
     * window-local logical px (the window's geometry): at most `max` rects
     * (more: one box around them), then cleared. A hint only: clients often
     * damage everything, and carets or videos damage all the time. The first
     * call starts watching the window (0 rects; a watched window off screen
     * still gets frame callbacks); max < 0 stops. -1: no such window. */
    int (*window_damage)(void *ctx, uint64_t window, ms_rect *out, int max);
    /* The window's pixels now (RGBA, rows top first, w*4 bytes each), drawn
     * at `scale` (0: the main output's), offscreen or not. *w and *h are
     * always set when the window can be drawn; the pixels are copied only if
     * `cap` >= w*h*4. 1 if copied, 0 otherwise. Not while painting. */
    int (*window_read)(void *ctx, uint64_t window, double scale, uint8_t *rgba, size_t cap, int32_t *w, int32_t *h);
    /* A touchpad-style scroll of (dx, dy) px to the window's surface at
     * (x, y), window-local logical px. The pointer doesn't move: the surface
     * has pointer focus for the scroll only. MS_SCROLL_END: the fingers lift
     * after it (axis_stop) and the focus goes back. MS_SCROLL_HOLD: the surface
     * keeps the focus after it (a stream of small scrolls is one gesture to the
     * client; end it with MS_SCROLL_END). Clients scale the px as they like
     * (Chrome: x12): measure how far it moved. 0 if refused: locked, the pointer held by a
     * button or drag, nothing of the window there. */
    int (*window_scroll)(void *ctx, uint64_t window, double x, double y, double dx, double dy, uint32_t flags);
} ms_host;

enum ms_scroll_flags {
    MS_SCROLL_END = 1u << 0,
    MS_SCROLL_HOLD = 1u << 1,
};

enum ms_capture_flags {
    MS_CAPTURE_CURSOR = 1u << 0, /* output_capture: include the pointer */
};

/* capture_grant's kinds; capture_frame's `protocol`. */
enum ms_capture_source {
    MS_CAPTURE_SRC_OUTPUT = 0,
    MS_CAPTURE_SRC_WINDOW = 1,
};
enum ms_capture_protocol {
    MS_CAPTURE_PROTO_SCREENCOPY = 0, /* wlr-screencopy: an output */
    MS_CAPTURE_PROTO_EXT_OUTPUT = 1, /* ext-image-copy-capture of an output */
    MS_CAPTURE_PROTO_EXT_WINDOW = 2, /* ext-image-copy-capture of a window: capture_frame's `output` is the window id */
};


/* -------- What the plugin offers (filled in by its init) --------------
 * Any callback may be NULL. `self` is passed back to each. */
typedef struct ms_module {
    uint32_t abi_version; /* MS_ABI_VERSION the plugin was built with */
    uint32_t size;        /* sizeof(ms_module) */
    void *self;

    /* Going away (a reload, or the compositor quitting): stash() what the
     * next version needs, stop threads, free everything. */
    void (*unload)(void *self);

    /* The world. After init (and so after every reload) everything that
     * exists comes as MS_ADDED, then changes as they happen. */
    void (*window)(void *self, uint32_t what, const ms_window *window);
    void (*layer)(void *self, uint32_t what, const ms_layer *layer);
    void (*workspaces)(void *self, const ms_workspaces *workspaces);
    void (*output)(void *self, const ms_output *output);

    /* A key, before the compositor's own bindings: return 1 to take it
     * (the release is swallowed too), 0 to let it through. The release of
     * a key let through comes too, with pressed 0: for knowing (a modifier
     * tapped alone); the return is ignored, the client gets it anyway. */
    int (*key)(void *self, uint32_t keysym, uint32_t mods, uint32_t pressed);

    /* Sockets: a connection (tag empty when new, the last socket_set_tag()
     * on the replay after a reload), each line it sends, its end. */
    void (*socket_open)(void *self, ms_handle listener, ms_handle conn, uint32_t pid, ms_str tag);
    void (*socket_data)(void *self, ms_handle conn, const char *line, size_t len);
    void (*socket_closed)(void *self, ms_handle conn);

    /* Protocol objects: a new one (a bind, a request's new_id) or, after a
     * reload, one that was already there (with its tag); its requests; its end. */
    void (*proto_object)(void *self, ms_handle object, ms_str interface_name, uint32_t version,
                         ms_handle client, ms_str tag);
    void (*proto_request)(void *self, ms_handle object, uint32_t opcode, const ms_arg *args, uint32_t nargs);
    void (*proto_destroyed)(void *self, ms_handle object);

    void (*timer)(void *self, ms_handle timer);

    /* `myshell-core msg plugin <command...>`: answer through reply(). */
    void (*command)(void *self, ms_str command, ms_reply_fn reply, void *user);

    /* A surface the plugin knows (a window's, a layer's, a protocol
     * argument's) committed: apply double-buffered protocol state now. */
    void (*surface_commit)(void *self, ms_handle surface);
    /* A gesture (see ms_gesture): return 1 on its begin to take it. */
    int (*gesture)(void *self, const ms_gesture *gesture);
    /* The pointer moved: output-local logical px of the primary output
     * (the layout's coordinates: past its edges on an extra output). */
    void (*pointer)(void *self, double x, double y);
    /* A process from process_spawn(): live after a reload (with its tag),
     * and its end (exit status, or -signal). */
    void (*process_open)(void *self, ms_handle process, uint32_t pid, ms_str tag);
    void (*process_exit)(void *self, ms_handle process, int32_t status);

    /* An animation came to rest: everything `item` (a window's or a layer
     * surface's wl_surface handle, or a node) was moving towards (rect, z,
     * opacity, a window's open/minimize) has arrived. Once per run. */
    void (*settled)(void *self, ms_handle item);
    /* The camera over the spaces moved this frame: position (which space
     * is centred, fractional) and zoom (1 at rest, the overview's below).
     * Every frame while it moves, then once with settled 1 at rest. */
    void (*camera)(void *self, float position, float zoom, uint32_t settled);
    /* A window asks to be moved (a titlebar drag, Mod+drag): return 1 to
     * take it. The pointer is then the plugin's (a grab): clients get no
     * pointer events, pointer() and button() keep coming, and grab_end()
     * says when it's over (all buttons up: cancelled 0; taken away or
     * pointer_grab_end(): 1). Return 0 and the core moves it its own way. */
    int (*move_request)(void *self, uint64_t window);
    /* A pointer button (linux input code, BTN_LEFT = 0x110), always, for
     * knowing: the client under the pointer gets it unless a grab is on. */
    void (*button)(void *self, uint32_t button, uint32_t pressed);
    /* Called with the core's pointer held: pointer_focus() and
     * pointer_node() would deadlock here (use what pointer() last said). */
    void (*grab_end)(void *self, uint32_t cancelled);
    /* A client asked for a frame (`protocol`: ms_capture_protocol): each one,
     * for knowing who captures (grouping frames into recordings vs
     * screenshots is the plugin's). `output` is the client's wl_output
     * handle (0 if none), or for MS_CAPTURE_PROTO_EXT_WINDOW the window id;
     * with_cursor if the frame includes the pointer. */
    void (*capture_frame)(void *self, ms_handle client, uint32_t pid, uint32_t protocol, ms_handle output, uint32_t with_cursor);
    /* The frame reduced to grid_w × grid_h cells (at most 64 a side) of
     * linear luminance 0..1, row-major from the top-left, covering the
     * output's out_w × out_h physical px (borrowed for the call). */
    void (*luminance)(void *self, const float *grid, uint32_t grid_w, uint32_t grid_h, uint32_t out_w, uint32_t out_h);
    /* A window asks for server-side decorations (xdg-decoration): return
     * 1 to grant them (the plugin then draws them; MS_WIN_SSD), 0 and the
     * client draws its own. Can come before the window's first MS_ADDED. */
    int (*decoration)(void *self, uint64_t window, uint32_t server_side);
    /* A window is closing (MS_TAKE_CLOSE): `node` is a SNAPSHOT node of its
     * last frame, placed where it was (its rect, workspace and z), now the
     * plugin's to animate and destroy. Return 0 to leave it to the core
     * (the node is then destroyed). Before the window's MS_REMOVED. */
    int (*closing)(void *self, uint64_t window, ms_handle node);
    /* A window asks to be resized by the pointer (xdg_toplevel.resize):
     * `edges` is the xdg resize_edge (1 top, 2 bottom, 4 left, 8 right,
     * combined). Return 1 to take it: the pointer is the plugin's, as after
     * a taken move_request (pointer/button, then grab_end). */
    int (*resize_request)(void *self, uint64_t window, uint32_t edges);
    /* Input happened (any device, any kind: keys, pointer, scroll, touch,
     * gestures, switches), locked or not, whatever then takes it: what
     * counts as activity for ext-idle-notify. At most every 200 ms; the
     * first input after a quiet spell always comes at once. */
    void (*activity)(void *self);
    /* A scroll (wheel, touchpad, ...), not locked, before any client:
     * dx/dy in logical px with the scroll speed setting applied, v120_x/y
     * the wheel's notches (120 each, 0 for touchpads), source an
     * ms_axis_source. A touchpad's fingers lifting come as 0, 0. Return 1
     * to take it (no client gets it). */
    int (*axis)(void *self, double dx, double dy, int32_t v120_x, int32_t v120_y, uint32_t source);
    /* Paint a CANVAS node (see ms_canvas_target): before a frame, for each
     * canvas damaged since the last. Host functions that render
     * (node_pixels, node_snapshot, surface_capture) refuse while it runs. */
    void (*canvas_paint)(void *self, ms_handle node, const ms_canvas_target *target);
    /* A watched fd is ready (see ms_host.fd_watch): `events` as watched,
     * the ones that hold (4: hung up or in error; unwatch it then). */
    void (*fd_ready)(void *self, ms_handle watch, uint32_t events);
    /* The release of a key whose press was swallowed (key() took it, or a
     * binding of the core's did): `keysym` as the modifiers make it now (a
     * Shift let go first turns "A" into "a"). Not locked. See key_repeat. */
    void (*key_up)(void *self, uint32_t keysym, uint32_t mods);

    /* A drag is over a drop-target node (node_drop) at x, y (the node's own
     * px): `mimes` are its types, `actions` the ms_dnd_action bits its
     * source allows, own 1 for the plugin's own drag (dnd_start). Return the
     * action taken (one bit; 0 refuses) and set *mime to the index of the
     * type wanted. Asked on every motion. */
    uint32_t (*dnd_over)(void *self, ms_handle node, double x, double y, const ms_str *mimes, uint32_t nmimes, uint32_t actions,
                         uint32_t own, uint32_t *mime);
    /* The drag left it (or ended elsewhere). */
    void (*dnd_leave)(void *self, ms_handle node);
    /* Dropped on it at x, y: the data in the type chosen, whole (read by the
     * core first; borrowed for the call), by `action`. */
    void (*dnd_drop)(void *self, ms_handle node, double x, double y, ms_str mime, const void *data, size_t len, uint32_t action,
                     uint32_t own);
    /* The plugin's drag (dnd_start) ended: dropped (1, `action` the one the
     * target took: a move means the original goes) or not (0). */
    void (*dnd_end)(void *self, uint32_t dropped, uint32_t action);
    /* An output_capture() request answered: `cap` the picture (its memfd the
     * plugin's to close, see ms_capture), NULL if it failed. */
    void (*output_captured)(void *self, ms_handle request, const ms_capture *cap);

    /* A client set the clipboard selection: `app_id` is the focused window's
     * app_id ("" if none, or if a layer/lock surface holds the keyboard, or
     * if set via data-control). Only called when a non-empty selection is set. */
    void (*clipboard_owner)(void *self, ms_str app_id);

    /* Unused since 2026-11-21 (the core blurs with its own gaussian); kept so
     * the struct's layout holds. Leave it NULL. */
    int (*blur_texture)(void *self, uint32_t src_tex, uint32_t dst_tex, int32_t width, int32_t height, float sigma);

    /* Draw a compose canvas (canvas_backdrop): `target` is the canvas's own
     * texture as in canvas_paint() (its fbo bound; draw at least
     * target.damage, which is what canvas_damage() named since the last
     * call plus the extent when what is under it changed; all of it when
     * target.fresh), `backdrop` what is under it. Called while the core
     * builds a frame: NO host function may be called from here (as in
     * blur_texture); draw only from what canvas_paint() kept. Returns 1 when
     * drawn, 0 if it could not be (the canvas is not shown this frame). */
    int (*canvas_compose)(void *self, ms_handle node, const ms_canvas_target *target, const ms_canvas_backdrop *backdrop);

    /* Every connected output, the main one included, whenever any of them
     * changes (connected, gone, moved, rescaled, a new main): the whole
     * list, borrowed for the call. After a reload, the current list. */
    void (*outputs)(void *self, const ms_output_info *outputs, uint32_t count);

    /* A window's own icon (xdg-toplevel-icon-v1; an X11 app's _NET_WM_ICON
     * arrives this way through xwayland-satellite), when it sets or changes
     * it, and again after a reload: `name` a theme icon name ("" if none),
     * `rgba` the largest picture it gave, size x size straight
     * (non-premultiplied) RGBA8, NULL with size 0 if none. Both empty: it
     * took its icon away. Borrowed for the call. What shows is the
     * plugin's choice (host.app_icon). */
    void (*window_icon)(void *self, uint64_t window, ms_str name, const uint8_t *rgba, int32_t size);

    /* A window asked to be activated (xdg-activation) with a token that is
     * still good: `kind` an ms_activation_kind, `token` the token. Return 1
     * for the core to bring it up and focus it (also what happens when this
     * is NULL), 0 to leave focus where it is. Tokens that don't hold up (a
     * client's own, asked for without a recent input event while it had
     * focus; any past its time) never get here: the core refuses them. */
    int (*window_activation)(void *self, uint64_t window, uint32_t kind, ms_str token);

    /* Before a frame is drawn, after frame_request(): `now_us` the monotonic
     * clock (CLOCK_MONOTONIC, microseconds). Host functions as usual (what it
     * sets is in this frame). An animation the plugin runs itself steps here,
     * once per frame, and asks for the next. */
    void (*frame)(void *self, uint64_t now_us);

    /* The keyboard's gestures (ms_key_modes): `what` an ms_key_gesture.
     * Not while the screen is locked, except MS_KEY_LATCHED. */
    void (*key_gesture)(void *self, uint32_t what, uint32_t mods);

    /* Part of a window drew on its own: a subsurface committed (a player's
     * video, a browser's page). surface_commit doesn't tell of those; a
     * window's own commits come there, not here. */
    void (*window_content)(void *self, uint64_t window);
} ms_module;

enum ms_activation_kind {
    MS_ACTIVATION_INPUT = 0,  /* a client's own token, made from a recent input event while it had focus */
    MS_ACTIVATION_LAUNCH = 1, /* one from activation_token_new (a launch the plugin made) */
};

enum ms_axis_source {
    MS_AXIS_WHEEL = 0,
    MS_AXIS_FINGER = 1,
    MS_AXIS_CONTINUOUS = 2,
    MS_AXIS_WHEEL_TILT = 3,
};

/* The one symbol a plugin exports:
 *   int myshell_module_init(const ms_host *host, const void *stash,
 *                           size_t stash_len, ms_module *out);
 * `host` stays valid until unload(). Fill `out` and return 0; anything
 * else refuses the load (the previous version keeps running). */
typedef int (*ms_module_init_fn)(const ms_host *host, const void *stash, size_t stash_len, ms_module *out);

#ifdef __cplusplus
}
#endif

#endif /* MYSHELL_PLUGIN_H */
