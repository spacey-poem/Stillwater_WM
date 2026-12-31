#pragma once
/*
 * libstillwater_wasm: the runtime for third-party plugins (docs/plugins.md; the ABI the
 * plugins see is the WIT in sdk/wit/). This header is what a host links against: the
 * interface layer, Settings and files-neo.
 *
 * - One wasmtime engine per process, made on first use. The library is linked -z nodelete:
 *   it stays mapped when the hot-reloaded interface layer that loaded it goes away.
 * - A plugin part (shell.wasm, settings.wasm or app.wasm) is an swr_plugin. Use each from one thread at a
 *   time (the host's main loop).
 * - Strings are UTF-8 (ptr, len), not NUL-terminated, borrowed for the call. An *optional* string
 *   is absent when ptr == NULL ("" is present and empty).
 * - What the plugin calls (its WIT imports) arrives through swr_host, a table of C callbacks
 *   the host fills in. Every callback may be NULL: the plugin then gets an empty or neutral
 *   answer. A callback that returns strings or lists writes them into an swr_out with the
 *   swr_out_* functions; the runtime copies them, so they need only live until that call.
 * - Permissions are enforced here, not by the host: an import the manifest didn't grant
 *   never reaches its callback (see SWR_PERM_*).
 * - A call into the plugin returns an swr_status. SWR_TRAP means the plugin crashed or ran past its
 *   deadline: it is dead, every later call returns SWR_DEAD, and swr_plugin_last_error says why.
 *
 * Additive rules (as plugin.h): swr_host and swr_plugin_config start with struct_size and only
 * grow at the end; functions are only added. SWR_API_VERSION changes only for a break.
 */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SWR_API_VERSION 1

/* ---- basics ------------------------------------------------------------------------------- */

typedef struct swr_plugin swr_plugin;
typedef struct swr_out swr_out;  /* a sink a callback writes results into (swr_out_*) */
typedef uint64_t swr_cookie;     /* the host's own handle (a surface, canvas, image), passed back */
typedef uint32_t swr_obj;        /* a plugin object (popout, card, bar, page); 0 = none */
typedef uint32_t swr_color;      /* 0xAARRGGBB */

typedef struct { const char *ptr; size_t len; } swr_str;
typedef struct { const uint8_t *ptr; size_t len; } swr_bytes;
/* Owned by the caller once returned: free with swr_buf_free. NUL-terminated (len excludes it). */
typedef struct { char *ptr; size_t len; } swr_buf;

typedef enum {
    SWR_OK = 0,
    SWR_ERR = 1,     /* the plugin returned an error; its message is in the call's swr_buf */
    SWR_TRAP = 2,    /* the plugin crashed or overran its deadline: it is now dead */
    SWR_DEAD = 3,    /* called after a trap */
    SWR_BAD_ARG = 4, /* NULL plugin, unknown object, bad UTF-8, ... */
} swr_status;

typedef struct { float x, y; } swr_point;
typedef struct { float w, h; } swr_extent;
typedef struct { float x, y, w, h; } swr_rect;
typedef struct { float tl, tr, br, bl; } swr_radii;
typedef struct { swr_str value, label, icon; } swr_segment;

typedef enum { SWR_LOG_DEBUG = 0, SWR_LOG_INFO = 1, SWR_LOG_WARN = 2, SWR_LOG_ERROR = 3 } swr_severity;

/* A settings value (WIT types.value). */
typedef enum {
    SWR_VALUE_BOOLEAN = 0,
    SWR_VALUE_INTEGER = 1,
    SWR_VALUE_NUMBER = 2,
    SWR_VALUE_TEXT = 3,
    SWR_VALUE_CHOICE = 4,
} swr_value_kind;
typedef struct {
    uint32_t kind;  /* swr_value_kind */
    int32_t boolean;
    int64_t integer;
    double number;
    swr_str text;   /* TEXT and CHOICE */
} swr_value;

/* ---- window management (WIT wm) ----------------------------------------------------------- */

enum {
    SWR_WIN_FOCUSED = 1u << 0,
    SWR_WIN_MINIMIZED = 1u << 1,
    SWR_WIN_MAXIMIZED = 1u << 2,
    SWR_WIN_FULLSCREEN = 1u << 3,
    SWR_WIN_FLOATING = 1u << 4,
    SWR_WIN_URGENT = 1u << 5,
};

typedef struct {
    uint64_t id;
    swr_str app_id;
    swr_str title;
    uint64_t workspace;
    uint32_t output;
    uint32_t state; /* SWR_WIN_* */
    swr_rect geometry;
} swr_window;

typedef struct {
    uint64_t id;
    uint32_t index;
    uint32_t output;
    int32_t active;
    const uint64_t *windows;
    size_t n_windows;
} swr_workspace;

typedef struct {
    uint32_t id;
    swr_str name;
    int32_t primary;
    swr_rect geometry;
    float scale;
} swr_output;

typedef enum {
    SWR_WM_OK = 0,
    SWR_WM_NO_SUCH_WINDOW = 1,
    SWR_WM_NO_SUCH_WORKSPACE = 2,
    SWR_WM_NOT_ALLOWED = 3,
    SWR_WM_UNSUPPORTED = 4,
} swr_wm_result;

typedef enum {
    SWR_WM_ACTIVATE = 0,
    SWR_WM_CLOSE = 1,
    SWR_WM_SET_MINIMIZED = 2,  /* arg: on */
    SWR_WM_SET_MAXIMIZED = 3,
    SWR_WM_SET_FULLSCREEN = 4,
    SWR_WM_SET_FLOATING = 5,
    SWR_WM_MOVE_TO_WORKSPACE = 6, /* arg: workspace id */
} swr_wm_action;

typedef struct { swr_str app_id, title; } swr_rule_match; /* optional strings: absent = any */
enum {
    SWR_RULE_WORKSPACE = 1u << 0,
    SWR_RULE_OUTPUT = 1u << 1,
    SWR_RULE_FLOATING = 1u << 2,
    SWR_RULE_SIZE = 1u << 3,
    SWR_RULE_MAXIMIZED = 1u << 4,
};
typedef struct {
    uint32_t has; /* SWR_RULE_*: which fields are set */
    uint32_t workspace_index;
    swr_str output_name;
    int32_t floating;
    swr_extent size;
    int32_t maximized;
} swr_rule_effect;

/* ---- ui (WIT theme, draw, controls, input-types) ------------------------------------------ */

typedef struct {
    swr_color background, surface, surface_variant, on_surface, on_surface_variant;
    swr_color primary, on_primary, accent, outline, error;
} swr_palette;

typedef struct { float radius, window_radius, font_size, scale; } swr_metrics;

typedef struct { swr_color color; float stroke_width; /* 0 fills */ } swr_paint;

typedef enum { SWR_WEIGHT_REGULAR = 0, SWR_WEIGHT_MEDIUM = 1, SWR_WEIGHT_BOLD = 2 } swr_weight;
typedef enum { SWR_ALIGN_START = 0, SWR_ALIGN_CENTER = 1, SWR_ALIGN_END = 2 } swr_align;
typedef struct {
    float size;
    uint32_t weight; /* swr_weight */
    swr_color color;
    uint32_t align;  /* swr_align */
    int32_t has_max_width;
    float max_width;
    uint32_t max_lines; /* 0 unlimited */
} swr_text_style;

typedef enum { SWR_PATH_MOVE = 0, SWR_PATH_LINE = 1, SWR_PATH_QUAD = 2, SWR_PATH_CUBIC = 3, SWR_PATH_CLOSE = 4 } swr_path_verb;
/* MOVE/LINE use p[0]; QUAD p[0] control, p[1] end; CUBIC p[0], p[1] controls, p[2] end. */
typedef struct { uint32_t verb; swr_point p[3]; } swr_path_cmd;

typedef enum { SWR_EMPHASIS_FILLED = 0, SWR_EMPHASIS_TONAL = 1, SWR_EMPHASIS_OUTLINED = 2, SWR_EMPHASIS_TEXT = 3 } swr_emphasis;

typedef enum { SWR_BUTTON_LEFT = 0, SWR_BUTTON_RIGHT = 1, SWR_BUTTON_MIDDLE = 2 } swr_mouse_button;
enum { SWR_MOD_SHIFT = 1u << 0, SWR_MOD_CTRL = 1u << 1, SWR_MOD_ALT = 1u << 2, SWR_MOD_SUPER = 1u << 3 };

typedef enum {
    SWR_POINTER_ENTER = 0,
    SWR_POINTER_MOTION = 1,
    SWR_POINTER_LEAVE = 2,
    SWR_POINTER_PRESS = 3,
    SWR_POINTER_RELEASE = 4,
    SWR_POINTER_SCROLL = 5,
} swr_pointer_kind;
typedef struct {
    uint32_t kind;   /* swr_pointer_kind */
    swr_point pos;   /* all but LEAVE */
    uint32_t button; /* PRESS, RELEASE: swr_mouse_button */
    float dx, dy;    /* SCROLL */
} swr_pointer_event;

typedef struct {
    uint32_t sym;  /* XKB keysym */
    uint32_t mods; /* SWR_MOD_* */
    int32_t pressed;
    swr_str text;  /* optional */
} swr_key_event;

typedef enum {
    SWR_CONTROL_CLICKED = 0,
    SWR_CONTROL_TOGGLED = 1,
    SWR_CONTROL_CHANGED = 2,
    SWR_CONTROL_EDITED = 3,
    SWR_CONTROL_SUBMITTED = 4,
} swr_control_kind;
typedef struct {
    uint32_t kind; /* swr_control_kind */
    int32_t toggled;
    float changed;
    swr_str text;  /* EDITED, SUBMITTED */
} swr_control_value;

/* ---- bars (WIT bar-model) ----------------------------------------------------------------- */

typedef enum { SWR_EDGE_TOP = 0, SWR_EDGE_BOTTOM = 1, SWR_EDGE_LEFT = 2, SWR_EDGE_RIGHT = 3 } swr_edge;
typedef struct { uint64_t window; swr_str app_id, title; int32_t focused; } swr_bar_cell;
typedef struct { uint64_t workspace; int32_t active; const swr_bar_cell *cells; size_t n_cells; } swr_bar_group;
typedef struct { swr_str key, icon, label /* optional */; int32_t active; } swr_status_item;
typedef struct { int32_t playing; swr_str title, artist; } swr_media;
typedef struct {
    float width, height, scale;
    uint32_t edge; /* swr_edge */
    const swr_bar_group *groups;
    size_t n_groups;
    const swr_bar_cell *minimized;
    size_t n_minimized;
    const swr_str *pins;
    size_t n_pins;
    const swr_status_item *status;
    size_t n_status;
    const swr_media *media; /* NULL: nothing playing */
    swr_str clock;
    int32_t overview, fullscreen;
    swr_str open_popout; /* optional */
} swr_bar_state;

/* What a bar widget shows on the bar (WIT bar-widget.face). Free with swr_face_free. */
typedef struct {
    swr_buf icon;
    swr_buf label; /* ptr NULL: none */
    swr_buf badge; /* ptr NULL: none */
} swr_face;

/* ---- what the host provides --------------------------------------------------------------- */

/* Writing into an swr_out (only inside the callback that was given it). */
void swr_out_str(swr_out *out, swr_str s);           /* a string result, or an error message */
void swr_out_value(swr_out *out, const swr_value *v); /* settings_get */
void swr_out_window(swr_out *out, const swr_window *w);
void swr_out_workspace(swr_out *out, const swr_workspace *ws);
void swr_out_output(swr_out *out, const swr_output *o);

/* files (SWR_PERM_FILES, docs/plugins.md "Access"): one callback, its op an swr_files_op. Paths are
   relative to the granted folder `id`; the host opens them beneath it only. */
typedef enum {
    SWR_FILES_GRANTED = 0, /* return 0 not granted, 1 read-only, 2 read-write */
    SWR_FILES_NAME,        /* the folder's own name: swr_out_str into out */
    SWR_FILES_REQUEST,     /* open the picker after the call; answer with swr_plugin_setting_changed("folder:<id>", boolean) */
    SWR_FILES_LIST,        /* swr_out_entry into out for each entry of `path` */
    SWR_FILES_STAT,        /* swr_out_entry into out, once */
    SWR_FILES_READ,        /* up to `len` bytes from `offset`: swr_out_bytes into out */
    SWR_FILES_WRITE,       /* `data` at `offset` (created if missing; `truncate` cuts it to offset first) */
    SWR_FILES_REMOVE,      /* a file or an empty directory */
    SWR_FILES_MKDIR,
    SWR_FILES_RENAME,      /* path -> path2 */
    SWR_FILES_PICK,        /* the host's file picker after the call: path = title, path2 = the types ('\n' between),
                              truncate = several; the answer goes to a window as control "files.picked" */
    SWR_FILES_KEEP,        /* id "opened:<n>": a name to recall it by in later runs into out */
    SWR_FILES_RECALL,      /* path = that name: its opened id into out */
    SWR_FILES_FORGET,      /* path = that name */
} swr_files_op;
typedef struct {
    uint32_t op;
    swr_str id, path, path2;
    uint64_t offset;
    uint32_t len;
    int32_t truncate;
    swr_bytes data;
} swr_files_call;
typedef struct {
    swr_str name;
    int32_t is_dir;
    uint64_t size;
    int64_t modified; /* seconds since the epoch */
} swr_file_entry;
void swr_out_bytes(swr_out *out, swr_bytes b);
void swr_out_entry(swr_out *out, const swr_file_entry *e);

/* http (SWR_PERM_NET, docs/plugins.md "Access"; WIT sdk/wit/http.wit): one callback, its op an
   swr_http_op. The host checks the URL (and every redirect) against the hosts the person approved. */
typedef enum {
    SWR_HTTP_ALLOWED = 0, /* `url` on the list: return 1, else 0 */
    SWR_HTTP_SEND,        /* start it; return its id (> 0). When it ends, swr_plugin_setting_changed("http:<id>", boolean(ok)) */
    SWR_HTTP_TAKE,        /* request `id`: return 1 with swr_out_response into out; 0 not done (or unknown); < 0 it failed (why into err) */
    SWR_HTTP_CANCEL,      /* stop request `id`; nothing is told */
    SWR_HTTP_CACHE_BYTES, /* swr_out_bytes with uint64_t cache size */
    SWR_HTTP_CLEAR_CACHE, /* deletes disk cache entries */
} swr_http_op;
typedef struct {
    uint32_t op;
    uint32_t id;
    swr_str method, url;
    const swr_str *headers; /* 2 * n_headers: name, value, name, value... */
    size_t n_headers;
    swr_bytes body;
    uint32_t timeout_ms;    /* 0: the host's default */
    uint32_t cache_ttl_s;   /* 0: uncached; > 0: disk cache TTL for unauthenticated 200 GETs */
} swr_http_call;
typedef struct {
    uint32_t status;
    swr_str url;            /* the URL that answered, after redirects */
    const swr_str *headers; /* 2 * n_headers */
    size_t n_headers;
    swr_bytes body;
} swr_http_response;
void swr_out_response(swr_out *out, const swr_http_response *r);

/* ---- web embed resolver (WIT web-resolver, standalone, SWR_PERM_NET) ------------------------ */
typedef enum {
    SWR_RESOLVE_START = 0,     /* returns id (> 0) or < 0 (why into err) */
    SWR_RESOLVE_TAKE,          /* 1 with swr_out_resolve into out; 0 not done; < 0 failed (why into err) */
    SWR_RESOLVE_CANCEL,        /* stop request id */
    SWR_RESOLVE_SIGN_IN,       /* url, extra = done_url_prefix -> id (> 0) */
    SWR_RESOLVE_TAKE_AUTH,     /* 1 with swr_out_resolve_auth into out */
    SWR_RESOLVE_EXTRACT_MEDIA, /* url, extra = cookies, flags (1=want_video), max_height -> id (> 0) */
    SWR_RESOLVE_TAKE_MEDIA,    /* 1 with swr_out_resolve_media into out */
} swr_resolve_op;

typedef struct {
    uint32_t op;           /* swr_resolve_op */
    uint32_t id;
    uint32_t timeout_ms;
    swr_str url;
    swr_str extra;
    uint32_t flags;
    uint32_t max_height;
} swr_resolve_call;

typedef struct {
    swr_str url;
    swr_str cookies;       /* optional */
    swr_str thumbnails;    /* optional */
    const swr_str *headers;/* key, value pairs: n_headers * 2 entries */
    size_t n_headers;
} swr_resolve_result;

typedef struct {
    swr_str url;
    swr_str cookies;
    swr_str cookie_header;
    const swr_str *headers;/* key, value pairs: n_headers * 2 entries */
    size_t n_headers;
} swr_resolve_auth;

typedef struct {
    swr_str lang, name, url;
    int32_t is_auto;
} swr_resolve_subtitle;

typedef struct {
    swr_str url;
    uint32_t width, height, cols, rows, frames;
    float interval_seconds;
} swr_resolve_storyboard;

typedef struct {
    swr_str url;
    swr_str audio_url;     /* optional */
    const swr_str *headers;/* key, value pairs: n_headers * 2 entries */
    size_t n_headers;
    int64_t expires_at;
    uint32_t duration_seconds;
    swr_str codec;
    uint32_t bitrate_kbps;
    const swr_resolve_subtitle *subtitles;
    size_t n_subtitles;
    const swr_resolve_storyboard *storyboards;
    size_t n_storyboards;
} swr_resolve_media;

void swr_out_resolve(swr_out *out, const swr_resolve_result *r);
void swr_out_resolve_auth(swr_out *out, const swr_resolve_auth *r);
void swr_out_resolve_media(swr_out *out, const swr_resolve_media *r);

/* frame (an app window's frame, WIT sdk/wit/frame.wit; stillwater-app only): one callback, its op an
   swr_frame_op, for the window whose surface cookie is `surface`. Returns -1 when the window has no
   frame (or the op is unknown). */
typedef enum {
    SWR_FRAME_AREA = 0,  /* area `text` ("content", "header", "sidebar", "bottom"): 1 and *area, else 0 */
    SWR_FRAME_PAGE,      /* the page shown: swr_out_str into out, return 0 */
    SWR_FRAME_SET_PAGE,  /* show page `text` */
    SWR_FRAME_SET_TITLE, /* the header's title ("" the default) */
    SWR_FRAME_SET_CURSOR, /* the pointer's shape where no control is: `text` a CSS cursor name
                             ("default", "crosshair", "nwse-resize"...); frameless windows too */
} swr_frame_op;
typedef struct {
    uint32_t op;
    swr_cookie surface;
    swr_str text;
    swr_rect *area;
} swr_frame_call;

/* media (SWR_PERM_MEDIA, docs/plugins.md "Access"; WIT sdk/wit/media.wit; stillwater-app only): one
   callback, its op an swr_media_op. Sources are paths beneath granted folders; the host opens them. */
typedef enum {
    SWR_MEDIA_SCAN = 0,    /* folder, known_*: return the scan's id (> 0); "media:scan" integer(id) as results come */
    SWR_MEDIA_SCAN_TAKE,   /* id: return 1 with swr_out_tags for each found and swr_out_scan once; 0 nothing yet */
    SWR_MEDIA_SCAN_CANCEL, /* id */
    SWR_MEDIA_PROBE,       /* folder, path: swr_out_tags once */
    SWR_MEDIA_COVER,       /* folder, path, index = size in px: return its id (> 0); "media:cover" integer(id) when done */
    SWR_MEDIA_COVER_TAKE,  /* id: 1 and swr_out_bytes; 0 not done (or unknown); < 0 it failed (why into err) */
    SWR_MEDIA_SET_QUEUE,   /* items, index = start, flag = play */
    SWR_MEDIA_INSERT,      /* items before index */
    SWR_MEDIA_REMOVE,      /* index, count */
    SWR_MEDIA_MOVE,        /* index -> count (from, to) */
    SWR_MEDIA_QUEUE,       /* swr_out_media_item for each */
    SWR_MEDIA_PLAY,
    SWR_MEDIA_PAUSE,
    SWR_MEDIA_TOGGLE,
    SWR_MEDIA_STOP,
    SWR_MEDIA_NEXT,
    SWR_MEDIA_PREVIOUS,
    SWR_MEDIA_JUMP,        /* index */
    SWR_MEDIA_SEEK,        /* number = ms */
    SWR_MEDIA_VOLUME,      /* real, 0..1 */
    SWR_MEDIA_MUTE,        /* flag */
    SWR_MEDIA_SHUFFLE,     /* flag */
    SWR_MEDIA_REPEAT,      /* index: 0 off, 1 all, 2 one */
    SWR_MEDIA_STATUS,      /* swr_out_media_status once */
    SWR_MEDIA_UPCOMING,    /* index = at most how many: swr_out_bytes once, the queue indexes as uint32_t (host order) */
    SWR_MEDIA_SET_STREAM_QUEUE, /* stream_items, index = start, flag = play */
    SWR_MEDIA_INSERT_STREAM,    /* stream_items before index */
    SWR_MEDIA_UPDATE_STREAM,    /* stream_items[0] updates index */
} swr_media_op;
typedef struct {
    swr_str folder, path, title, artist, album;
    uint32_t duration_ms;
} swr_media_item;
typedef struct {
    swr_str key, value;
} swr_media_kv;
typedef struct {
    swr_str url, cookies, art_url, title, artist, album;
    const swr_media_kv *headers;
    size_t n_headers;
    uint32_t duration_ms;
} swr_media_stream_item;
typedef struct {
    uint32_t op;
    uint32_t id, index, count;
    int32_t flag;
    double real;
    uint64_t number;
    swr_str folder, path;
    const swr_media_item *items;
    size_t n_items;
    const swr_str *known_paths; /* n_known each */
    const int64_t *known_mtimes;
    size_t n_known;
    const swr_media_stream_item *stream_items;
    size_t n_stream_items;
} swr_media_call;
typedef struct {
    swr_str path, title, artist, album, album_artist, genre, composer, codec;
    uint32_t year, track, disc, duration_ms, bitrate, sample_rate;
    uint64_t size;
    int64_t modified;
    int32_t has_cover;
} swr_media_tags;
typedef struct {
    const swr_str *removed;
    size_t n_removed;
    uint32_t seen;
    int32_t done;
} swr_media_scan;
typedef struct {
    uint32_t state; /* 0 stopped, 1 playing, 2 paused */
    int32_t current; /* -1 none */
    uint64_t position_ms, duration_ms;
    float volume;
    int32_t muted, shuffle;
    uint32_t repeat; /* 0 off, 1 all, 2 one */
    uint32_t queue_serial;
    swr_str error;
} swr_media_status;
void swr_out_tags(swr_out *out, const swr_media_tags *t);
void swr_out_scan(swr_out *out, const swr_media_scan *s);
void swr_out_media_item(swr_out *out, const swr_media_item *it);
void swr_out_media_status(swr_out *out, const swr_media_status *st);

/* ---- the extended draw API (WIT draw: canvas rotate/clip-path/layer/draw-path/draw-image/draw-run,
   raster, image pixels/encode, fonts) ---------------------------------------------------------- */
typedef enum {
    SWR_DRAW_ROTATE = 0,      /* canvas; a = degrees */
    SWR_DRAW_CLIP_PATH,       /* canvas; cmds */
    SWR_DRAW_LAYER,           /* canvas; has_r1 + r1 = bounds, a = alpha, mode = swr_blend, effects */
    SWR_DRAW_PATH,            /* canvas; cmds, pen */
    SWR_DRAW_IMAGE,           /* canvas; image, r1 = src (image pixels), r2 = dst, a = alpha, mode = swr_sampling */
    SWR_DRAW_RUN,             /* canvas; text, r1.x/r1.y = the baseline's start, font, pen */
    SWR_DRAW_FONT_METRICS,    /* font: metrics_out[0..3] = ascent, descent, line height */
    SWR_DRAW_MEASURE_RUN,     /* text, font: swr_out_bytes into out, one float (host order) per scalar value */
    SWR_DRAW_HAS_FONT,        /* text = a family: return 1 or 0 */
    SWR_DRAW_RASTER_NEW,      /* w, h: *cookie_out = the raster (its canvas cookie too); < 0 and why */
    SWR_DRAW_RASTER_DROP,     /* canvas = the raster */
    SWR_DRAW_RASTER_SNAPSHOT, /* canvas = the raster: *cookie_out = a new image, *w_out, *h_out */
    SWR_DRAW_IMAGE_PIXELS,    /* image: swr_out_bytes, RGBA unpremultiplied */
    SWR_DRAW_IMAGE_ENCODE,    /* image, mode = 0 PNG / 1 JPEG / 2 WebP, w = quality: swr_out_bytes */
    SWR_DRAW_TIP,             /* canvas (a paint's); text = the control's id, 0x1f, the tip; mode = 0 above,
                                 1 below, 2 right, 3 left (controls.tip) */
    SWR_DRAW_IMAGE_DECODE_LATER, /* data = PNG/JPEG/WebP/SVG bytes (copied), w = the longest side it may keep
                                 (0 any): *cookie_out = a ticket at once; decoded on a worker thread, then
                                 the host calls setting_changed("image:<ticket>", boolean ok). < 0: this
                                 host decodes only now (image_decode) */
    SWR_DRAW_IMAGE_TAKE,      /* image = a ticket that finished: *cookie_out = the image, *w_out, *h_out;
                                 once (< 0 and why: unknown, failed, too many images) */
    SWR_DRAW_SCROLL_BOX_BEGIN, /* canvas, text = id, r1 = viewport, r2.h = content_height, a = scroll_y,
                                  image = content_hash; returns 1 to record content, 0 when cached */
    SWR_DRAW_SCROLL_BOX_END,   /* canvas: finishes recording (if active) and blits FBO tiles */
    SWR_DRAW_MESH,             /* canvas; image (0 none), vertices, indices, a = alpha, mode = swr_blend,
                                  w = swr_sampling */
} swr_draw_op;
typedef enum {
    SWR_BLEND_NORMAL = 0, SWR_BLEND_MULTIPLY, SWR_BLEND_SCREEN, SWR_BLEND_OVERLAY, SWR_BLEND_DARKEN,
    SWR_BLEND_LIGHTEN, SWR_BLEND_PLUS, SWR_BLEND_SOURCE, SWR_BLEND_CLEAR, SWR_BLEND_DEST_IN,
    SWR_BLEND_DEST_OUT, SWR_BLEND_SOURCE_IN, SWR_BLEND_SOURCE_ATOP,
} swr_blend;
typedef enum { SWR_SAMPLING_NEAREST = 0, SWR_SAMPLING_LINEAR = 1, SWR_SAMPLING_SMOOTH = 2 } swr_sampling;
typedef struct { float offset; swr_color color; } swr_stop;
typedef struct {
    uint32_t kind;            /* 0 solid (color), 1 linear (a to b), 2 radial (a, radius) */
    swr_color color;
    swr_point a, b;
    float radius;
    const swr_stop *stops;
    size_t n_stops;
    float stroke_width;       /* 0 fills */
    uint32_t cap, join;       /* butt round square; miter round bevel */
    const float *dash;
    size_t n_dash;
    float dash_offset;
    uint32_t blend;           /* swr_blend */
    int32_t antialias;
} swr_pen;
typedef struct {
    uint32_t kind;            /* 0 blur (a, b sigmas), 1 shadow (a dx, b dy, c sigma, color), 2 color matrix
                                 (matrix: 20 floats), 3 posterize (a levels), 4 sharpen (a), 5 pixelate (a cell) */
    float a, b, c;
    swr_color color;
    const float *matrix;
} swr_effect;
typedef struct {
    swr_str family;           /* "" the UI family */
    float size;
    uint32_t weight;          /* 100..900 */
    uint32_t width;           /* 1..9 (5 normal) */
    int32_t italic;
} swr_font;
typedef struct { float x, y, u, v; swr_color color; } swr_vertex; /* u, v: 0..1 across and down the image */
typedef struct {
    uint32_t op;              /* swr_draw_op */
    swr_cookie canvas;
    swr_cookie image;
    const swr_path_cmd *cmds;
    size_t n_cmds;
    swr_rect r1, r2;
    int32_t has_r1;
    float a;
    uint32_t mode;
    uint32_t w, h;
    const swr_pen *pen;
    const swr_effect *effects;
    size_t n_effects;
    const swr_font *font;
    swr_str text;
    swr_cookie *cookie_out;
    uint32_t *w_out, *h_out;
    float *metrics_out;
    swr_bytes data;           /* appended: IMAGE_DECODE_LATER only (older runtimes pass a shorter struct and
                                 never that op) */
    const swr_vertex *vertices; /* appended: MESH only, as `data` */
    size_t n_vertices;
    const uint16_t *indices;    /* three a triangle */
    size_t n_indices;
} swr_draw_call;

/* ---- the clipboard (WIT clipboard, standalone) ---------------------------------------------- */
typedef enum {
    SWR_CLIP_READ = 0,        /* swr_out_bytes into out; return 0 none, 1 text (UTF-8), 2 image (PNG),
                                 3 files (the opened ids, each ended by '\n'); < 0 refused (why) */
    SWR_CLIP_WRITE_TEXT,      /* data: UTF-8 */
    SWR_CLIP_WRITE_IMAGE,     /* data: PNG */
} swr_clip_op;

/* ---- stacks of the app's own files (WIT stacks, standalone) ---------------------------------- */
typedef enum {
    SWR_STACK_PUBLISH = 0,    /* data: "<id>\n<title>\n<accepts, space-separated>\n" then one line per
                                 item, "<path>\t<name>\n" (the runtime refuses tabs and newlines in them) */
    SWR_STACK_WITHDRAW,       /* data: the id */
    SWR_STACK_ANSWER,         /* data: "<file id>\n<1 taken | 0 turned down>\n<reason>" */
    SWR_STACK_PUBLISH_LIBRARY, /* SWR_STACK_PUBLISH, an item's line "<key>\t<folder>\t<path>\t<1 editable | 0>\t<name>\n" */
} swr_stack_op;

/* ---- system video player (WIT video, standalone, SWR_PERM_MEDIA) ---------------------------- */
typedef enum {
    SWR_VIDEO_PLAY = 0,
    SWR_VIDEO_SET_INFO,
    SWR_VIDEO_SET_PAUSED,
    SWR_VIDEO_SEEK,
    SWR_VIDEO_SET_VOLUME,
    SWR_VIDEO_SET_FULLSCREEN,
    SWR_VIDEO_CLOSE,
    SWR_VIDEO_STATUS,
} swr_video_op;

typedef struct { swr_str key, value; } swr_video_kv;
typedef struct { swr_str id, icon, label; int32_t checked; } swr_video_action;
typedef struct { swr_str url, name, lang; swr_bytes data; } swr_video_subtitle;
typedef struct {
    int32_t open, paused, fullscreen;
    double position_seconds, duration_seconds;
    float volume;
} swr_video_status;
typedef struct {
    uint32_t op;              /* swr_video_op */
    uint32_t max_bitrate;
    swr_str url, audio_url, title, subtitle, art_url, user_agent, cookies, storyboard_url;
    double start_seconds, seek_seconds;
    float volume;
    int32_t flag;
    const swr_video_kv *headers;
    size_t n_headers;
    const swr_video_action *actions;
    size_t n_actions;
    const swr_video_subtitle *subtitles;
    size_t n_subtitles;
    swr_video_status *status_out;
} swr_video_call;

/* ---- content controls (WIT controls: art, media-tile, shelf-header, hero-banner, ...; the kit's
   ui/kit/media.hpp). One callback, its op an swr_control_op; the fields each op reads: ---------- */
typedef enum {
    SWR_CONTROL_ART = 0,        /* canvas, r, image (0 none), icon = placeholder, a = radius (< 0 the kit's),
                                   flags 1 round */
    SWR_CONTROL_MEDIA_TILE,     /* canvas, id, r, image, title, subtitle, icon = placeholder, a = aspect,
                                   b = progress (< 0 none), flags 1 round 2 menu 4 loading 8 disabled 16 selected,
                                   items = badges (icon, flag = accent) */
    SWR_CONTROL_TILE_HEIGHT,    /* canvas, r.w = width, a = aspect: *value_out */
    SWR_CONTROL_SHELF_HEADER,   /* canvas, id, r, title, subtitle, extra = action text, flags 1 paging
                                   2 can go back 4 can go forward */
    SWR_CONTROL_HERO,           /* canvas, id, r, image, title, subtitle = meta, body, extra = eyebrow,
                                   items = actions (value, label, icon) */
    SWR_CONTROL_BACKDROP,       /* canvas, r, image, a = opacity */
    SWR_CONTROL_RATING,         /* canvas, id, r, a = value 0..10, flags 1 editable */
    SWR_CONTROL_PROGRESS,       /* canvas, r, a = value 0..1 */
    SWR_CONTROL_MEDIA_ROW,      /* canvas, id, r, image, title, subtitle = meta, body, icon = placeholder,
                                   a = art width, b = art height, c = body lines, flags 1 dimmed 2 selected,
                                   items = actions (value, label = tip, icon, flag = filled) */
    SWR_CONTROL_ROW_HEIGHT,     /* as MEDIA_ROW, r.w = width: *value_out */
    SWR_CONTROL_DISCLOSURE,     /* canvas, id, r, title, subtitle, a = progress (< 0 none), flags 1 expanded,
                                   items = actions */
    SWR_CONTROL_PAGE_STATE,     /* canvas, id, r, icon, title, subtitle = message, extra = action text,
                                   flags 1 loading */
    SWR_CONTROL_SKELETON,       /* canvas, r, a = radius (< 0 the kit's) */
    SWR_CONTROL_CARD,           /* canvas, r */
    SWR_CONTROL_ICON_BUTTON,    /* canvas, id, r, icon, title = tip, flags 0..3 = swr_emphasis, 4 selected */
    SWR_CONTROL_EASE,           /* canvas, id = key, a = target, flags = curve (0 standard 1 quick
                                   2 emphasized 3 fade 4 snap): *value_out */
    SWR_CONTROL_CHIP_WIDTH,     /* canvas, title = label, icon (optional), flags 1 selected: *value_out */
    SWR_CONTROL_SEGMENTED_WIDTH,/* canvas, items = segments (value, label, icon): *value_out */
    SWR_CONTROL_SEEK_SLIDER,    /* canvas, id, r, a = position-s, b = duration-s */
    SWR_CONTROL_TOAST,          /* canvas, r, title = message, icon (optional), flags = 0 info 1 warn 2 error */
    SWR_CONTROL_DRAG_TEXT,      /* canvas, id, r, body = the text a drag from there carries */
    SWR_CONTROL_DROP_TEXT,      /* canvas, id, r: *value_out 1 while a text drag is over it */
    SWR_CONTROL_REGION,         /* canvas, id, r, title = name, subtitle = description, flags = kind (0 button 1 link 2 row
                                   3 tab 4 toggle 5 menu item 6 heading) | SWR_REGION_*: something the plugin drew itself */
    SWR_CONTROL_GROUP,          /* canvas, id, title = name, flags = kind (0 panel 1 toolbar 2 list 3 menu 4 dialog) */
    SWR_CONTROL_GROUP_END,      /* canvas */
    SWR_CONTROL_NAME,           /* canvas, id, title = name, subtitle = what more it says */
    SWR_CONTROL_TEXT_INPUT,     /* canvas, r, flags 1 secret: a field the plugin drew itself has the keyboard */
} swr_control_op;

enum {
    SWR_REGION_SELECTED = 0x100, /* a toggle: on */
    SWR_REGION_DISABLED = 0x200,
    SWR_REGION_OPENS_MENU = 0x400,
    SWR_REGION_HAS_MENU = 0x800, /* a right click opens one */
};

typedef struct { swr_str value, label, icon; int32_t flag; } swr_control_item;
typedef struct {
    uint32_t op;                /* swr_control_op */
    swr_cookie canvas;
    swr_cookie image;           /* an image cookie, 0 none */
    swr_str id;
    swr_rect r;
    swr_str title, subtitle, body, extra, icon;
    float a, b, c;
    uint32_t flags;
    const swr_control_item *items;
    size_t n_items;
    float *value_out;
} swr_control_call;

/* ---- the bar's own settings (WIT bar-settings, settings-ui) ------------------------------------ */
typedef enum {
    SWR_BAR_SETTINGS_GET = 0,
    SWR_BAR_SETTINGS_THICKNESS, /* value: px */
    SWR_BAR_SETTINGS_FLOATS,    /* value: 0|1 */
    SWR_BAR_SETTINGS_SHRINKS,   /* value: 0|1 */
} swr_bar_settings_op;

typedef struct swr_host {
    size_t struct_size; /* sizeof(swr_host) as the host was built */

    /* host */
    void (*log)(void *ctx, uint32_t severity, swr_str message);
    uint32_t (*timer_start)(void *ctx, uint32_t ms, int32_t repeat);
    void (*timer_cancel)(void *ctx, uint32_t id);
    /* 0 on success; else write a reason into err. Only http(s) URLs get here. */
    int32_t (*open_url)(void *ctx, swr_str url, swr_out *err);

    /* settings: the plugin's declared keys. get: 1 and swr_out_value if known (stored or default),
       0 for an undeclared key. set: 0 on success, else a reason into err. */
    int32_t (*settings_get)(void *ctx, swr_str key, swr_out *value);
    int32_t (*settings_set)(void *ctx, swr_str key, const swr_value *value, swr_out *err);

    /* wm (SWR_PERM_WM_READ) */
    void (*wm_windows)(void *ctx, swr_out *windows);     /* swr_out_window for each */
    void (*wm_workspaces)(void *ctx, swr_out *workspaces);
    void (*wm_outputs)(void *ctx, swr_out *outputs);
    int32_t (*wm_focused)(void *ctx, uint64_t *window); /* 1 and *window if a window has focus */
    /* wm (SWR_PERM_WM_MANAGE): an swr_wm_result */
    uint32_t (*wm_action)(void *ctx, uint32_t action, uint64_t window, uint64_t arg);
    uint32_t (*wm_set_geometry)(void *ctx, uint64_t window, swr_rect r);
    uint32_t (*wm_activate_workspace)(void *ctx, uint64_t workspace);
    uint32_t (*wm_set_overview)(void *ctx, int32_t on);
    /* wm (SWR_PERM_WM_RULES): an swr_wm_result, and *id on success */
    uint32_t (*wm_add_rule)(void *ctx, const swr_rule_match *m, const swr_rule_effect *e, uint32_t *id);
    void (*wm_remove_rule)(void *ctx, uint32_t id);

    /* notify (SWR_PERM_NOTIFY) */
    uint32_t (*notify_send)(void *ctx, swr_str title, swr_str body, swr_str icon /* optional */);
    void (*notify_withdraw)(void *ctx, uint32_t id);
    void (*notify_osd)(void *ctx, swr_str icon, swr_str text, int32_t has_level, float level);
    /* launch (SWR_PERM_LAUNCH): 0 on success, else a reason into err */
    int32_t (*launch_app)(void *ctx, swr_str desktop_id, swr_out *err);

    /* theme */
    void (*theme_palette)(void *ctx, swr_palette *out);
    void (*theme_metrics)(void *ctx, swr_metrics *out);
    int32_t (*theme_dark)(void *ctx);

    /* surface: the cookie the host passed when it made the object */
    swr_extent (*surface_extent)(void *ctx, swr_cookie surface);
    void (*surface_invalidate)(void *ctx, swr_cookie surface);
    void (*surface_request_frame)(void *ctx, swr_cookie surface);
    void (*surface_close)(void *ctx, swr_cookie surface);

    /* draw: the canvas cookie is the one the host passed to swr_obj_paint */
    swr_extent (*canvas_extent)(void *ctx, swr_cookie canvas);
    void (*canvas_save)(void *ctx, swr_cookie canvas);
    void (*canvas_restore)(void *ctx, swr_cookie canvas);
    void (*canvas_translate)(void *ctx, swr_cookie canvas, float dx, float dy);
    void (*canvas_scale)(void *ctx, swr_cookie canvas, float sx, float sy);
    void (*canvas_clip)(void *ctx, swr_cookie canvas, swr_rect r, swr_radii corners);
    void (*canvas_opacity)(void *ctx, swr_cookie canvas, float alpha);
    void (*canvas_clear)(void *ctx, swr_cookie canvas, swr_color c);
    void (*canvas_rect)(void *ctx, swr_cookie canvas, swr_rect r, swr_radii corners, swr_paint p);
    void (*canvas_oval)(void *ctx, swr_cookie canvas, swr_rect r, swr_paint p);
    void (*canvas_line)(void *ctx, swr_cookie canvas, swr_point a, swr_point b, swr_paint p);
    void (*canvas_path)(void *ctx, swr_cookie canvas, const swr_path_cmd *cmds, size_t n, swr_paint p);
    void (*canvas_text)(void *ctx, swr_cookie canvas, swr_str s, swr_point at, const swr_text_style *style);
    void (*canvas_icon)(void *ctx, swr_cookie canvas, swr_str name, swr_rect r, int32_t has_tint, swr_color tint);
    void (*canvas_image)(void *ctx, swr_cookie canvas, swr_cookie image, swr_rect r, swr_radii corners);
    void (*canvas_shadow)(void *ctx, swr_cookie canvas, swr_rect r, swr_radii corners, float elevation);
    void (*canvas_glass)(void *ctx, swr_cookie canvas, swr_rect r, swr_radii corners);
    swr_extent (*measure_text)(void *ctx, swr_str s, const swr_text_style *style);
    /* images: return the host's cookie (0 on failure, with a reason into err) */
    swr_cookie (*image_from_rgba)(void *ctx, uint32_t width, uint32_t height, swr_bytes pixels, swr_out *err);
    swr_cookie (*image_decode)(void *ctx, swr_bytes bytes, uint32_t *width, uint32_t *height, swr_out *err);
    void (*image_drop)(void *ctx, swr_cookie image);

    /* controls: drawn on a canvas, interactive by id (the host calls swr_obj_control) */
    void (*control_button)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r, swr_str label,
                           swr_str icon /* optional */, uint32_t emphasis);
    void (*control_icon_button)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r, swr_str icon);
    void (*control_toggle)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r, int32_t on);
    void (*control_slider)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r, float v, float min, float max);
    void (*control_text_field)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r, swr_str text, swr_str placeholder);
    void (*control_list_row)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r, swr_str title,
                             swr_str subtitle /* optional */, swr_str icon /* optional */);

    /* bar-widget-host */
    void (*refresh_face)(void *ctx, swr_str widget_id);

    /* ---- appended (check struct_size before relying on these) ---- */
    /* controls.text-area: a multi-line editor the host owns (caret, selection, undo, clipboard,
       scrolling); report each change with swr_obj_control(EDITED). `text` differing from what the
       host last reported replaces the editor's text. */
    void (*control_text_area)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r, swr_str text, swr_str placeholder);
    /* surface.begin-move: an app window starts an interactive move (xdg_toplevel.move); others ignore */
    void (*surface_begin_move)(void *ctx, swr_cookie surface);
    /* app-host (standalone world): open (or raise) a manifest window; 0 on success, else a reason
       into err. The host makes the window's surface and calls swr_window_new after the current
       call returns (the plugin is never re-entered). */
    int32_t (*app_open_window)(void *ctx, swr_str window_id, swr_out *err);
    /* app-host.quit: end the app after the current call returns (no close-requested) */
    void (*app_quit)(void *ctx);
    /* controls.focus (select 0): give a field or text area the keyboard. controls.select (select 1):
       select bytes [start, end) of a text area's text and scroll them into view, the keyboard
       staying where it is. Both at the next paint that draws the control. */
    void (*control_focus)(void *ctx, swr_str id, int32_t select, uint32_t start, uint32_t end);
    /* files (SWR_PERM_FILES): see swr_files_op. Returns < 0 on failure, with a reason into err
       (swr_out_str); else 0, or the GRANTED answer. */
    int32_t (*files)(void *ctx, const swr_files_call *call, swr_out *out, swr_out *err);
    /* http (SWR_PERM_NET): see swr_http_op. Returns < 0 on failure, with a reason into err. */
    int32_t (*http)(void *ctx, const swr_http_call *call, swr_out *out, swr_out *err);
    /* frame (stillwater-app): see swr_frame_op. */
    int32_t (*frame)(void *ctx, const swr_frame_call *call, swr_out *out);
    /* media (SWR_PERM_MEDIA): see swr_media_op. Returns < 0 on failure, with a reason into err. */
    int32_t (*media)(void *ctx, const swr_media_call *call, swr_out *out, swr_out *err);
    /* controls.nav-row: a navigation row (title, optional icon) in the theme's radius; `selected`
       fills it from the click point (or its centre) and empties it the same way. Clicked as a whole. */
    void (*control_nav_row)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r, swr_str title,
                            swr_str icon /* optional */, int32_t selected);
    /* the extended draw API: see swr_draw_op. Returns < 0 on failure, with a reason into err. A raster's
       cookie is a canvas cookie too: the canvas_* callbacks draw into it any time (not only in a paint). */
    int32_t (*draw_ex)(void *ctx, const swr_draw_call *call, swr_out *out, swr_out *err);
    /* clipboard (standalone): see swr_clip_op. */
    int32_t (*clipboard)(void *ctx, uint32_t op, swr_bytes data, swr_out *out, swr_out *err);
    /* controls (appended): chip, segmented, search-field, play-button, scroll-bar, menu-card, menu-row */
    void (*control_chip)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r, swr_str label,
                         swr_str icon /* optional */, int32_t selected);
    void (*control_segmented)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r,
                              const swr_segment *options, size_t n_options, swr_str value);
    void (*control_search_field)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r,
                                 swr_str text, swr_str placeholder);
    void (*control_play_button)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r,
                                int32_t playing, int32_t loading);
    void (*control_scroll_bar)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r,
                               float offset, float content, float viewport, int32_t horizontal);
    void (*control_menu_card)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r);
    void (*control_menu_row)(void *ctx, swr_cookie canvas, swr_str id, swr_rect r, swr_str label,
                             swr_str icon /* optional */, swr_str shortcut /* optional */,
                             int32_t checked, int32_t destructive);
    /* video (SWR_PERM_MEDIA): see swr_video_op. Returns < 0 on failure, with a reason into err. */
    int32_t (*video)(void *ctx, const swr_video_call *call, swr_out *err);
    /* web-resolver (SWR_PERM_NET): see swr_resolve_op. */
    int32_t (*web_resolver)(void *ctx, const swr_resolve_call *call, swr_out *out, swr_out *err);
    /* content controls (appended): see swr_control_op. Returns < 0 for an unknown op. */
    int32_t (*control_ex)(void *ctx, const swr_control_call *call);
    /* stacks (standalone, appended): see swr_stack_op. Returns < 0 on failure, with a reason into err. */
    int32_t (*stacks)(void *ctx, uint32_t op, swr_bytes data, swr_out *err);
    /* i18n (host.locale / host.is-rtl, appended): swr_out_str writes locale tag ("default", "en_US", ...). */
    void (*locale)(void *ctx, swr_out *out);
    int32_t (*is_rtl)(void *ctx);
    /* files-host (files-plugin, appended): op is swr_files_host_op. Returns < 0 on failure (err), else 0 or port/bool. */
    int32_t (*files_host)(void *ctx, uint32_t op, const swr_str *args, size_t n_args,
                          uint32_t limit, swr_out *out, swr_out *err);
    /* bar-layout (shell, appended): a laid-out sealed bar's slots and placements; op is
     * swr_bar_layout_op, the formats are below. Returns < 0 when the surface is no such bar. */
    int32_t (*bar_layout)(void *ctx, swr_cookie surface, uint32_t op, swr_bytes in, swr_out *out);
    /* bar-widget-host.publish (shell, appended): data packed as u32 n, then n times u32 key length,
     * key bytes, u32 value length, value bytes (the runtime caps them first). */
    void (*bar_widget_publish)(void *ctx, swr_str widget_id, swr_bytes data);
    /* feeds (shell, standalone; appended): op is swr_feeds_op, the formats are below. Returns < 0 when refused. */
    int32_t (*feeds)(void *ctx, uint32_t op, swr_bytes in, swr_out *out);
    /* system (shell, appended; WIT sdk/wit/system.wit): op is swr_system_op, the formats are below. Returns
     * < 0 when refused. The host checks the permission each part and action needs. */
    int32_t (*system)(void *ctx, uint32_t op, swr_bytes in, swr_out *out);
    /* storage-kv (optional, appended): fills out[32] with this plugin's 256-bit KV encryption key
     * (domain-separated by class and package id). Returns 1 when unlocked, 0 when locked or
     * unavailable. */
    int32_t (*storage_key)(void *ctx, uint8_t *out);
    /* bar-settings (settings-ui, appended; WIT sdk/wit/bar-settings.wit): op is swr_bar_settings_op. GET writes
     * "style thickness min max canFloat floats canShrink shrinks" (numbers in decimal, 0|1); the others take `value`.
     * Returns < 0 when refused, with a reason into out. */
    int32_t (*bar_settings)(void *ctx, uint32_t op, uint32_t value, swr_out *out);
    /* lexicon (corrector, appended; WIT sdk/wit/corrector.wit): op is swr_lexicon_op, the formats are below. */
    int32_t (*lexicon)(void *ctx, uint32_t op, swr_bytes in, swr_out *out);
    /* sockets (SWR_PERM_SOCKETS, standalone, appended; WIT sdk/wit/sockets.wit): op is swr_socket_op. Returns < 0 on failure,
     * with a reason into out. */
    int64_t (*sockets)(void *ctx, uint32_t op, uint32_t id, uint32_t n, swr_bytes in, swr_out *out);
    /* montage (SWR_PERM_MEDIA, standalone, appended; WIT sdk/wit/montage.wit): op is swr_montage_op. Returns < 0 on failure,
     * with a reason into out. */
    int64_t (*montage)(void *ctx, uint32_t op, uint32_t id, double a, double b, swr_bytes in, swr_out *out);
    /* files-archive-host (world files-archive, appended; WIT sdk/wit/files-archive.wit): op is swr_archive_host_op.
     * Returns < 0 on failure (reason into err), else 0. */
    int32_t (*archive_host)(void *ctx, uint32_t op, uint32_t id, uint64_t offset, uint32_t len, int32_t flag,
                            swr_str path, swr_bytes data, swr_out *out, swr_out *err);
    /* player (standalone, appended; WIT sdk/wit/player.wit; the system's own video player only): op is swr_player_op.
     * Returns < 0 when refused. */
    int64_t (*player)(void *ctx, uint32_t op, double a, swr_str text, swr_out *out);
    /* ears (spatial, appended; WIT sdk/wit/spatial.wit): 1 with (swr_out_bytes) as many floats for the left ear as for the
     * right, one after the other; 0: no ears. Asked for only inside swr_spatial_start. */
    int32_t (*ears)(void *ctx, float azimuth, float elevation, swr_out *out);
} swr_host;

/* player operations. Packed as feeds'.
 *  STATUS:  0 nothing open; 1: "position duration volume speed flags" into out, flags 1 paused, 2 loading, 4 has video,
 *           8 full screen, 16 filled.
 *  STREAM:  0 nothing open; 1 with (swr_out_bytes): u32 serial, text title, text subtitle, u32 has (1 previous, 2 next,
 *           4 details), previous and next: text title, text subtitle each (empty without); details: text description,
 *           text channel, text published, u64 views; text subtitle shown; u32 n, per action: text id, icon, label, u32
 *           checked; u32 n, per subtitle: text id, name; u32 n, per chapter: f64 start, text title.
 *  FRAME, ART (a = 0 current, 1 previous, 2 next), PREVIEW (a = seconds): the image's cookie, 0 without one; "width height"
 *           into out.
 *  The rest does as its name says with a, or with text (ACTION, SUBTITLE: the id). */
typedef enum {
    SWR_PLAYER_STATUS = 0, SWR_PLAYER_STREAM, SWR_PLAYER_FRAME, SWR_PLAYER_ART, SWR_PLAYER_PREVIEW,
    SWR_PLAYER_PAUSED, SWR_PLAYER_SEEK, SWR_PLAYER_STEP, SWR_PLAYER_VOLUME, SWR_PLAYER_SPEED, SWR_PLAYER_FULLSCREEN, SWR_PLAYER_FILL,
    SWR_PLAYER_PREVIOUS, SWR_PLAYER_NEXT, SWR_PLAYER_ACTION, SWR_PLAYER_SUBTITLE, SWR_PLAYER_CLOSE, SWR_PLAYER_POINTER
} swr_player_op;

/* files-archive-host operations (SWR_WORLD_FILES_ARCHIVE). */
typedef enum {
    SWR_AH_HANDLE_STAT = 0,     /* id = handle -> out: swr_out_bytes with 16 bytes (u64 size, i64 mtime_sec) + name bytes */
    SWR_AH_HANDLE_READ = 1,     /* id = handle, offset, len (capped at 4 MiB) -> out: swr_out_bytes */
    SWR_AH_EXTRACT_MKDIR = 2,   /* id = job, path = rel_path */
    SWR_AH_EXTRACT_WRITE = 3,   /* id = job, path = rel_path, offset, data, flag = truncate */
    SWR_AH_EXTRACT_PROGRESS = 4,/* id = job, offset = done, len = (0: use data u64 total), path = current */
    SWR_AH_TOAST = 5,           /* id = severity (0..3), path = message */
    SWR_AH_DIR_LIST = 6,        /* id = dir handle, path = rel_path -> out: packed (u32 name_len, u8 is_dir, u64 size, name) */
    SWR_AH_DIR_READ = 7,        /* id = dir handle, path = rel_path, offset, len (<= 4 MiB) -> out: bytes */
} swr_archive_host_op;

/* montage operations. `id` is a source or a ticket; JSON is described at tools/app-host/montage_graph.hpp. */
typedef enum {
    SWR_MONTAGE_OPEN = 0,    /* in = folder id '\n' path: the source */
    SWR_MONTAGE_ABOUT,       /* 0 being read, 1 with "duration width height fps video audio" into out, 2 no use, the reason into out */
    SWR_MONTAGE_CLOSE,
    SWR_MONTAGE_STILL,       /* a = seconds, b = height: a ticket */
    SWR_MONTAGE_TAKE_STILL,  /* the image's cookie, "width height" into out */
    SWR_MONTAGE_PEAKS,       /* a = how many a second: a ticket */
    SWR_MONTAGE_TAKE_PEAKS,  /* swr_out_bytes into out */
    SWR_MONTAGE_FORGET,
    SWR_MONTAGE_SHOW,        /* in = JSON {"at", "playing", "timeline"} */
    SWR_MONTAGE_SHOW_SOURCE, /* in = JSON {"from", "to", "at", "playing"} */
    SWR_MONTAGE_RANGE,       /* a to b */
    SWR_MONTAGE_HIDE,
    SWR_MONTAGE_PLAY,        /* id = 1 play, 0 pause */
    SWR_MONTAGE_SEEK,        /* a */
    SWR_MONTAGE_MUTE,        /* id = 1 muted */
    SWR_MONTAGE_STATUS,      /* "position duration playing loading error" into out */
    SWR_MONTAGE_FRAME,       /* the image's cookie (0 none), "width height" into out */
    SWR_MONTAGE_LISTEN,
    SWR_MONTAGE_UNLISTEN,
    SWR_MONTAGE_SAVE,        /* id = 0 mp4, 1 mkv, 2 webm; in = JSON {"folder", "path", "timeline"} */
    SWR_MONTAGE_SAVING,      /* "running done error" into out */
    SWR_MONTAGE_CANCEL_SAVE,
} swr_montage_op;

/* sockets operations; `in` is an endpoint's id for the first three, `id` a socket for the others.
 *  ADDRESS: out: its address. Returns 1, or 0 without one.    ASK: returns 0.    CONNECT: returns the socket's id.
 *  STATUS:  returns 0 connecting, 1 open, 2 closed (out: why).
 *  READ:    at most n bytes into out (swr_out_bytes).         WRITE: in: the bytes. Returns how many were taken.    CLOSE. */
typedef enum {
    SWR_SOCKET_ADDRESS = 0, SWR_SOCKET_ASK = 1, SWR_SOCKET_CONNECT = 2, SWR_SOCKET_STATUS = 3, SWR_SOCKET_READ = 4, SWR_SOCKET_WRITE = 5, SWR_SOCKET_CLOSE = 6
} swr_socket_op;

/* lexicon operations. Packed as feeds'; out by swr_out_bytes.
 *  CONTAINS:    in: text word. Returns 1 or 0.
 *  PROBABILITY: in: text word. Out: f32. Returns 1 when it has the word, else 0.
 *  NEAREST:     in: u32 max, text word. Out per word: text, f32 log probability, f32 cost, f32 confidence.
 *  STANDARD:    in: u32 sentence start, text word. Returns 1 when that is a word, else 0 with, per suggestion:
 *               text, f32 confidence. */
typedef enum {
    SWR_LEXICON_CONTAINS = 0, SWR_LEXICON_PROBABILITY = 1, SWR_LEXICON_NEAREST = 2, SWR_LEXICON_STANDARD = 3
} swr_lexicon_op;

/* system operations. Packed as feeds'.
 *  READ:  in: the part's name. Out (swr_out_bytes) per item: text id, data.
 *  COVER: in: the player's id. Out: u64 image cookie, u32 width, u32 height.
 *  ACT:   in: f64 value, text action, text target. Returns 1 when it will be done, 0 when not. */
typedef enum { SWR_SYSTEM_READ = 0, SWR_SYSTEM_COVER = 1, SWR_SYSTEM_ACT = 2 } swr_system_op;

/* feeds operations. Packed, host order; "text" is u32 length then its bytes; data as bar_widget_publish.
 *  PUBLISH: in: text kind, data (none: withdrawn).
 *  READ (SWR_PERM_FEEDS_READ): out (swr_out_bytes) per feed: text source, text name, text kind, i64
 *        published (seconds since the epoch), data. */
typedef enum { SWR_FEEDS_PUBLISH = 0, SWR_FEEDS_READ = 1 } swr_feeds_op;

/* bar-layout operations. Packed, host order, no padding beyond what is written:
 *  SLOTS: out (swr_out_bytes) per slot: u32 handle, u8 kind (swr_bar_slot_kind), u8 flags
 *         (1 pinned, 2 running, 4 focused, 8 minimized), u16 0, u32 group, u32 status length, status bytes,
 *         u32 app id length, app id bytes, u32 title length, title bytes (both empty without desktop.read),
 *         u32 widget length, widget bytes, then the widget's data as bar_widget_publish packs it.
 *  PLACE: in: u8 axis (0 horizontal, 1 vertical), u8 scroll, u16 0, f32 x y w h (the scroll area), u32 n,
 *         then n times: u32 handle, f32 x y w h, f32 icon size, f32 opacity, u32 scrolls.
 *  SCROLL: out: one f32, the scroll offset. */
/*  PAINTING (any sealed bar): out: one u32, what bar.paint paints now: 0 the bar, 1 the launcher's
 *         backdrop, 2 a popout's frame, 3 a desktop card's frame. */
/*  DRAWS: out: one u32, 1 when the plugin draws the slots' content.
 *  LOOKS: out per slot: u32 handle, u32 flags (1 hovered, 2 pressed, 4 open, 8 active, 16 has a colour),
 *         u32 colour, u32 icon length, icon bytes, u32 label length, label bytes.
 *  DRAW:  in: u64 canvas, u32 handle, f32 x y w h, u32 has tint, u32 tint. */
/*  FLIGHT (window-motion.flying): out: u64 window, u32 flags (1 minimizing, 2 translucent), f32 progress,
 *         f32 x y w h (the window), f32 its radius, f32 x y w h (its tile), f32 its radius, f32 icon size,
 *         u32 body colour, u32 app id length, app id bytes. Refused while nothing flies.
 *  FLIGHT_WINDOW: in: u64 canvas, f32 alpha, u32 vertices, u32 indices, the vertices (swr_vertex), the
 *         indices (u16).
 *  FLIGHT_ICON: in: u64 canvas, f32 x y w h, f32 alpha.
 *  FLIGHT_GLASS: in: u64 canvas, f32 alpha, u32 points (3 to 512), then f32 x y each.
 *  LOOK (popout-look, flight-look): in: u32 0 at rest, 1 the flight painted now, u32 1 a look follows (0: the theme's),
 *         f32 band bend curve split light blur brightness saturation tint.
 *  WORKSPACES: out per workspace on the strip: u32 group, u32 its number (0: none), u32 1 when on screen.
 *  MENUS: out per menu title: u32 handle, u32 kind (0 the app, 1 a menu, 2 more), u32 flags (1 hovered, 2 pressed,
 *         4 open), u32 label length, label bytes.
 *  TRAY: out per tray icon among the slots: u32 handle, u32 flags (1 asks for attention).
 *  FIT: the surface is a popout's of the bar's own; in: f32 its width (0: as it is), f32 its height. */
typedef enum {
    SWR_BAR_LAYOUT_SLOTS = 0, SWR_BAR_LAYOUT_PLACE = 1, SWR_BAR_LAYOUT_SCROLL = 2, SWR_BAR_LAYOUT_PAINTING = 3,
    SWR_BAR_LAYOUT_DRAWS = 4, SWR_BAR_LAYOUT_LOOKS = 5, SWR_BAR_LAYOUT_DRAW = 6,
    SWR_BAR_LAYOUT_FLIGHT = 7, SWR_BAR_LAYOUT_FLIGHT_WINDOW = 8, SWR_BAR_LAYOUT_FLIGHT_ICON = 9,
    SWR_BAR_LAYOUT_WORKSPACES = 10, SWR_BAR_LAYOUT_FLIGHT_GLASS = 11,
    SWR_BAR_LAYOUT_MENUS = 12, SWR_BAR_LAYOUT_FIT = 13, SWR_BAR_LAYOUT_TRAY = 14,
    SWR_BAR_LAYOUT_LOOK = 15
} swr_bar_layout_op;
typedef enum {
    SWR_BAR_SLOT_START = 0, SWR_BAR_SLOT_APP, SWR_BAR_SLOT_STATUS, SWR_BAR_SLOT_SHORTCUT, SWR_BAR_SLOT_CLOCK,
    SWR_BAR_SLOT_NOTIFICATIONS
} swr_bar_slot_kind;

/* files-host operations (SWR_WORLD_FILES_PLUGIN). All but WAKE, NAVIGATE and READ_ASSET need
 * SWR_PERM_MOUNTS; the host treats every argument as untrusted. */
typedef enum {
    SWR_FH_WAKE = 0,
    SWR_FH_NAVIGATE = 1,            /* args[0]: path */
    SWR_FH_READ_ASSET = 2,          /* args[0]: path -> out: bytes */
    SWR_FH_OAUTH_LISTEN = 3,        /* -> return port (> 0) */
    SWR_FH_OAUTH_POLL = 4,          /* -> return 0 waiting, 1 ok (out: query), 2 err (err: msg) */
    SWR_FH_OAUTH_CANCEL = 5,
    SWR_FH_MOUNT_BASE = 6,          /* -> out: path */
    SWR_FH_FUSE_MOUNTS = 7,         /* args[0]: fstype, args[1]: prefix -> out: NUL-separated paths */
    SWR_FH_FUSE_UNMOUNT = 8,        /* args[0]: mountpoint */
    SWR_FH_MOUNT_HELPER_START = 9,  /* args[0]: helper, args[1]: account_id, args[2]: mountpoint, args[3]: token_json */
    SWR_FH_MOUNT_HELPER_FORGET = 10,/* args[0]: helper, args[1]: account_id */
    SWR_FH_MOUNT_HELPER_STATUS = 11,/* args[0]: account_id -> return 1 if starting else 0; out: last_error */
    SWR_FH_READ_MOUNTED_FILE = 12,  /* args[0]: path, limit: max_bytes -> out: bytes */
} swr_files_host_op;

/* ---- loading ------------------------------------------------------------------------------ */

typedef enum {
    SWR_WORLD_SHELL = 0,
    SWR_WORLD_SETTINGS_UI = 1,
    SWR_WORLD_STANDALONE = 2,
    SWR_WORLD_IME = 3,
    SWR_WORLD_FILES_PLUGIN = 4,
    /* 5 was a lock screen; not to be used again */
    SWR_WORLD_CORRECTOR = 6, /* has no storage: data_dir is not made */
    SWR_WORLD_SPATIAL = 8, /* a spatial sound engine: no storage */
    SWR_WORLD_FILES_ARCHIVE = 7, /* lazy headless archive provider (world files-archive) */
} swr_world;

enum {
    SWR_PERM_WM_READ = 1u << 0,
    SWR_PERM_WM_MANAGE = 1u << 1,
    SWR_PERM_WM_RULES = 1u << 2,
    SWR_PERM_NOTIFY = 1u << 3,
    SWR_PERM_LAUNCH = 1u << 4,
    SWR_PERM_FILES = 1u << 5,
    SWR_PERM_NET = 1u << 6,
    SWR_PERM_MEDIA = 1u << 7,
    SWR_PERM_MOUNTS = 1u << 8,
    SWR_PERM_FEEDS_READ = 1u << 9,
    SWR_PERM_BACKGROUND = 1u << 10, /* the hosts' to keep: the runtime has no call for it */
    SWR_PERM_SYSTEM_READ = 1u << 11,
    SWR_PERM_MEDIA_READ = 1u << 12,
    SWR_PERM_CALENDAR_READ = 1u << 13,
    SWR_PERM_SYSTEM_CONTROL = 1u << 14,
    SWR_PERM_APPS_READ = 1u << 15,
    SWR_PERM_APPS_CONTROL = 1u << 16,
    SWR_PERM_NOTES_READ = 1u << 17,
    SWR_PERM_WINDOWS_ANIMATE = 1u << 18, /* the host's to keep, as BACKGROUND */
    SWR_PERM_MENUS_READ = 1u << 19,      /* the same */
    SWR_PERM_SOCKETS = 1u << 21,
};

typedef struct swr_plugin_config {
    size_t struct_size;  /* sizeof(swr_plugin_config) */
    swr_str id;          /* the manifest id: prefixes the plugin's log lines */
    uint32_t world;      /* swr_world: which world wasm_path targets */
    swr_str wasm_path;
    swr_str data_dir;    /* storage lives here (created 0700) */
    swr_str assets_dir;  /* draw.asset reads here; optional */
    uint32_t permissions; /* SWR_PERM_* */
    uint32_t memory_mib;  /* linear memory cap; 0: 64 */
    uint32_t storage_mib; /* storage quota; 0: 16 */
    uint32_t deadline_ms; /* a call past this traps; 0: 250 */
    uint32_t slow_ms;     /* a call past this is logged; 0: 8 */
    swr_str downloads_dir; /* ime-assets reads "downloads/..." here; optional. A host from before it is served too */
} swr_plugin_config;

/* Compiled plugins. A plugin is compiled when it is loaded, in memory, once per process. A host may
   name the folder of the compile service (system/wasm-compiler), read before compiling: it and its
   files must belong to another account and be writable by nobody else, or they are ignored. */
void swr_set_compiled_dir(swr_str dir);
/* 1: the service's folder has this wasm file compiled, for this runtime and CPU. */
int32_t swr_has_compiled(swr_str wasm_path);
/* Compiles a wasm file on a thread of the runtime's, for a host whose thread mustn't wait. 1: load it
   now (compiled, or it can't be and swr_plugin_load says why); 0: in progress, ask again. */
int32_t swr_precompile(swr_str wasm_path);
/* For the service: the file name a wasm's compiled form goes by, and that form. On SWR_ERR *out is the
   reason. */
swr_status swr_compile_name(swr_bytes wasm, swr_buf *out);
swr_status swr_compile(swr_bytes wasm, swr_buf *out);

/* NULL on failure, with the reason in *err (if err). `host` is copied; `ctx` is passed back to
   every callback. Compiles if it must (above) and instantiates; call swr_plugin_init next. */
swr_plugin *swr_plugin_load(const swr_plugin_config *cfg, const swr_host *host, void *ctx, swr_buf *err);
/* 1: loading it had to compile it here. */
int32_t swr_plugin_compiled(const swr_plugin *p);
/* Drops every object the plugin still has and frees it. */
void swr_plugin_free(swr_plugin *p);

int32_t swr_plugin_alive(const swr_plugin *p);
/* Why it died (a trap's message), or empty. */
void swr_plugin_last_error(const swr_plugin *p, swr_buf *out);

void swr_buf_free(swr_buf *b);
void swr_face_free(swr_face *f);

/* ---- calling the plugin (WIT exports) ----------------------------------------------------- */
/* Every call returns an swr_status. An swr_buf out-param is filled on SWR_OK (a result) or SWR_ERR
   (the plugin's error message); free it either way. */

/* plugin */
swr_status swr_plugin_init(swr_plugin *p, const swr_bytes *stash /* NULL: none */, swr_buf *err);
swr_status swr_plugin_stash(swr_plugin *p, swr_buf *out);
swr_status swr_plugin_timer(swr_plugin *p, uint32_t id);
swr_status swr_plugin_setting_changed(swr_plugin *p, swr_str key, const swr_value *v);
swr_status swr_plugin_run_command(swr_plugin *p, swr_str id, const swr_str *args, size_t n_args, swr_buf *out);

/* wm-events (shell) */
swr_status swr_wm_window_opened(swr_plugin *p, const swr_window *w);
swr_status swr_wm_window_closed(swr_plugin *p, uint64_t id);
swr_status swr_wm_window_changed(swr_plugin *p, const swr_window *w);
swr_status swr_wm_focus_changed(swr_plugin *p, int32_t has_window, uint64_t id);
swr_status swr_wm_workspace_changed(swr_plugin *p, uint64_t active);

/* bar-widget (shell) */
swr_status swr_bar_widget_face(swr_plugin *p, swr_str widget_id, swr_face *out);

/* Making objects. `surface` is the host's cookie for the object's surface (surface_* callbacks). */
swr_status swr_popout_new(swr_plugin *p, swr_str widget_id, swr_cookie surface, swr_obj *out);
swr_status swr_card_new(swr_plugin *p, swr_str widget_id, uint32_t instance, swr_cookie surface, swr_obj *out);
swr_status swr_bar_new(swr_plugin *p, swr_str style_id, swr_cookie surface, const swr_bytes *stash /* NULL */, swr_obj *out);
swr_status swr_page_new(swr_plugin *p, swr_str page_id, swr_cookie surface, swr_obj *out); /* settings-ui */

/* Any object. key: popout, bar, page (a card returns SWR_OK, not handled). control: popout, card,
   page (a bar ignores it). `handled` may be NULL. */
swr_status swr_obj_frame(swr_plugin *p, swr_obj o, uint64_t now_ms);
swr_status swr_obj_paint(swr_plugin *p, swr_obj o, swr_cookie canvas);
swr_status swr_obj_pointer(swr_plugin *p, swr_obj o, const swr_pointer_event *e, int32_t *handled);
swr_status swr_obj_key(swr_plugin *p, swr_obj o, const swr_key_event *e, int32_t *handled);
swr_status swr_obj_control(swr_plugin *p, swr_obj o, swr_str id, const swr_control_value *v);
swr_status swr_obj_drop(swr_plugin *p, swr_obj o);

/* bar only */
swr_status swr_bar_update(swr_plugin *p, swr_obj bar, const swr_bar_state *s);
swr_status swr_bar_hovered(swr_plugin *p, swr_obj bar, swr_buf *out /* ptr NULL: nothing */);
swr_status swr_bar_target_rect(swr_plugin *p, swr_obj bar, swr_str target, swr_rect *out, int32_t *found);
swr_status swr_bar_stash(swr_plugin *p, swr_obj bar, swr_buf *out);

/* page only */
swr_status swr_page_height(swr_plugin *p, swr_obj page, float width, float *out);

/* standalone (app.wasm, run in its own process by stillwater-app) */
swr_status swr_app_activate(swr_plugin *p, swr_str app_id, const swr_str *args, size_t n_args);
/* A window the plugin asked for (app_open_window); the frame/paint/pointer/key/control/drop calls
   take it as any object. */
swr_status swr_window_new(swr_plugin *p, swr_str window_id, swr_cookie surface, swr_obj *out);
/* *close: 1 when the plugin agrees to close it (it saved), 0 to keep it open. */
swr_status swr_window_close_requested(swr_plugin *p, swr_obj window, int32_t *close);

/* palette (shell; manifest "palette"). The caller times each call against its own ceiling;
   deadline_ms is a hard stop for that one call (0: the plugin's own), past it the plugin traps. */
typedef struct {
    swr_str id, title, detail, icon, parent;
    int32_t query; /* a query row: activate gets the text typed after the group's word */
} swr_palette_entry;
/* Each row goes to each(ud, entry); its strings are borrowed for that call. */
swr_status swr_palette_entries(swr_plugin *p, uint32_t deadline_ms,
                               void (*each)(void *ud, const swr_palette_entry *e), void *ud);
/* On SWR_OK, *open is 1 when the plugin asks to start one of its package's apps: *app_id its id,
   *args the args, each ended by a NUL. Free both buffers. */
swr_status swr_palette_activate(swr_plugin *p, uint32_t deadline_ms, swr_str id, swr_str query,
                                int32_t *open, swr_buf *app_id, swr_buf *args);

/* ---- ime (ime.wasm, world ime) ------------------------------------------------------------ */

typedef struct {
    swr_str text;
    swr_str annotation; /* optional */
} swr_ime_candidate;

typedef struct {
    int32_t handled;
    int32_t has_commit;
    swr_str commit;
    uint32_t delete_before;
    uint32_t delete_after;
    int32_t has_preedit;
    swr_str preedit_text;
    uint32_t preedit_cursor_begin;
    uint32_t preedit_cursor_end;
    uint32_t selected;
    const swr_ime_candidate *candidates;
    size_t n_candidates;
} swr_ime_outcome;

typedef void (*swr_ime_outcome_fn)(void *ud, const swr_ime_outcome *out);

swr_status swr_ime_focus(swr_plugin *p, int32_t active, uint32_t hint, uint32_t purpose);
swr_status swr_ime_reset(swr_plugin *p);
swr_status swr_ime_key(swr_plugin *p, const swr_key_event *e, swr_ime_outcome_fn cb, void *ud);
swr_status swr_ime_surrounding(swr_plugin *p, swr_str text, uint32_t cursor, int32_t *has_outcome,
                               swr_ime_outcome_fn cb, void *ud);
swr_status swr_ime_pick(swr_plugin *p, uint32_t index, swr_ime_outcome_fn cb, void *ud);

/* ---- corrector (corrector.wasm, world corrector) ------------------------------------------ */
typedef struct {
    swr_str before, word, after;
    int32_t sentence_start;
} swr_check_request;
typedef struct {
    swr_str text;
    float confidence; /* as the plugin gave it: any float */
} swr_check_suggestion;
/* known: a word. Else at most 16 suggestions, valid during the call. */
typedef void (*swr_check_fn)(void *ud, int32_t known, const swr_check_suggestion *s, size_t n);
swr_status swr_corrector_check(swr_plugin *p, const swr_check_request *r, uint32_t deadline_ms, swr_check_fn cb, void *ud);

/* ---- spatial engine (spatial.wasm, world spatial) ----------------------------------------- */
typedef struct {
    float left, right, top, bottom, away, aspect;
    uint32_t minimized; /* 0 or 1 */
} swr_spatial_place;
/* output: 0 speakers, 1 headphones. SWR_ERR: it can't be done, *err says why. */
swr_status swr_spatial_start(swr_plugin *p, uint32_t rate, uint32_t output, uint32_t most, uint32_t deadline_ms, uint32_t *latency, swr_buf *err);
/* For the sound thread; never while another call into this plugin runs. SWR_ERR: it gave back another number of samples. */
swr_status swr_spatial_process(swr_plugin *p, const swr_spatial_place *at, const float *left, const float *right,
                               float *out_left, float *out_right, uint32_t n, uint32_t deadline_ms);
swr_status swr_spatial_reset(swr_plugin *p);

/* ---- files-plugin (files.wasm, world files-plugin) ---------------------------------------- */

typedef struct {
    swr_str id, section, name, icon, path, subtitle;
    int32_t ejectable, removable, busy;
} swr_files_place;

typedef struct {
    swr_str path, name, icon;
} swr_files_named_root;

typedef struct {
    swr_str name, path;
} swr_files_crumb;

typedef struct {
    swr_str name, display_name, path, icon;
    int32_t is_dir, is_link, is_hidden;
    swr_str kind, mime, size;
    int64_t size_bytes;
    swr_str modified;
    int64_t mtime_sec;
    swr_str permissions, source, source_icon;
} swr_files_item;

typedef struct {
    swr_str id, label, icon, shortcut;
    int32_t destructive, separator, checked;
} swr_files_menu_item;

typedef struct {
    swr_str section, action_id, label, icon;
} swr_files_panel_extra;

typedef struct {
    swr_str id, title, icon;
} swr_files_settings_page;

swr_status swr_files_id(swr_plugin *p, swr_buf *out);
swr_status swr_files_display_name(swr_plugin *p, swr_buf *out);
swr_status swr_files_sidebar_section(swr_plugin *p, swr_buf *out);
swr_status swr_files_sidebar_places(swr_plugin *p, void (*cb)(void *ud, const swr_files_place *items, size_t n), void *ud);
swr_status swr_files_named_roots(swr_plugin *p, void (*cb)(void *ud, const swr_files_named_root *items, size_t n), void *ud);
swr_status swr_files_can_handle(swr_plugin *p, swr_str path, int32_t *out);
swr_status swr_files_crumbs(swr_plugin *p, swr_str path, void (*cb)(void *ud, const swr_files_crumb *items, size_t n), void *ud);
swr_status swr_files_load(swr_plugin *p, swr_str path, int32_t show_hidden, int32_t *handled,
                          void (*cb)(void *ud, const swr_files_item *items, size_t n), void *ud);
swr_status swr_files_refresh(swr_plugin *p, int32_t *out);
swr_status swr_files_panel_extras(swr_plugin *p, swr_str path, void (*cb)(void *ud, const swr_files_panel_extra *items, size_t n), void *ud);
swr_status swr_files_context_menu_items(swr_plugin *p, const swr_str *paths, size_t n_paths, swr_str current_dir,
                                        void (*cb)(void *ud, const swr_files_menu_item *items, size_t n), void *ud);
swr_status swr_files_execute_action(swr_plugin *p, swr_str action_id, const swr_str *paths, size_t n_paths, swr_str current_dir, int32_t *handled);
swr_status swr_files_tick(swr_plugin *p);
swr_status swr_files_on_service_start(swr_plugin *p);
swr_status swr_files_settings_pages(swr_plugin *p, void (*cb)(void *ud, const swr_files_settings_page *items, size_t n), void *ud);

/* ---- files-archive (archive.wasm, world files-archive) ------------------------------------ */

typedef struct {
    swr_str format, method, one_folder;
    uint64_t file_count, folder_count, unpacked_bytes;
    int32_t encrypted, has_unsafe_paths;
} swr_archive_meta;

typedef struct {
    swr_str name, path;
    int32_t is_dir, is_hidden, encrypted;
    uint64_t size_bytes, packed_bytes;
    int64_t mtime_sec;
} swr_archive_entry;

typedef struct {
    int32_t ok;
    const swr_str *created;
    size_t n_created;
    const swr_str *skipped;
    size_t n_skipped;
    swr_str message;
} swr_archive_job_result;

swr_status swr_archive_extensions(swr_plugin *p, void (*cb)(void *ud, const swr_str *exts, size_t n), void *ud);
swr_status swr_archive_open(swr_plugin *p, uint32_t handle, swr_str archive_name, swr_str password /* NULL ptr = none */,
                            void (*cb)(void *ud, const swr_archive_meta *meta), void *ud, swr_buf *err);
swr_status swr_archive_close(swr_plugin *p, uint32_t handle);
swr_status swr_archive_list_dir(swr_plugin *p, uint32_t handle, swr_str inner_path, int32_t show_hidden,
                                void (*cb)(void *ud, const swr_archive_entry *items, size_t n), void *ud, swr_buf *err);
swr_status swr_archive_peek_entry(swr_plugin *p, uint32_t handle, swr_str inner_path, uint32_t max_bytes,
                                  swr_buf *out, swr_buf *err);
swr_status swr_archive_extract(swr_plugin *p, uint32_t handle, swr_str inner_path, uint32_t job,
                               void (*cb)(void *ud, const swr_archive_job_result *res), void *ud);
swr_status swr_archive_verify(swr_plugin *p, uint32_t handle, uint32_t job,
                              void (*cb)(void *ud, const swr_archive_job_result *res), void *ud);

/* Declarative right-click inspector page structs (reusable across file-type plugins). */
typedef struct {
    swr_str label, value;
} swr_inspector_stat;

typedef struct {
    swr_str label, value, tone;
} swr_inspector_row;

typedef struct {
    swr_str id, label, icon;
    int32_t primary;
} swr_inspector_action;

typedef struct {
    swr_str title, icon, tone, body;
    const swr_inspector_row *rows;
    size_t n_rows;
    const swr_inspector_action *actions;
    size_t n_actions;
} swr_inspector_card;

typedef struct {
    swr_str format, subtitle;
    const swr_inspector_stat *stats;
    size_t n_stats;
    const swr_inspector_card *cards;
    size_t n_cards;
    const swr_inspector_action *actions;
    size_t n_actions;
} swr_inspector_doc;

swr_status swr_archive_inspect(swr_plugin *p, uint32_t handle,
                               void (*cb)(void *ud, const swr_inspector_doc *doc), void *ud, swr_buf *err);

#ifdef __cplusplus
}
#endif
