/*
 * owwm64.h - OpenWindows Window Manager & Integrated Software Compositor (.owd)
 *
 * Full DWM-style combined window manager and zero-allocation software ARGB32
 * compositor implementing:
 *   - Window types: NORMAL, DIALOG, UTILITY (tool palettes), POPUP
 *   - Transient-for ownership, modal blocking, and group z-order stacking
 *   - 8-way interactive resizing with min/max size constraints (per-window)
 *   - Edge/corner snapping (left/right/quarters/maximize), drag-unsnap, and
 *     translucent snap-preview ghost overlay
 *   - Per-window client ARGB32 backing surfaces (zero-allocation, caller-owned)
 *   - Damage-tracked back-to-front dirty-rect compositing (compose_frame)
 *   - Pointer state machine & fixed-ring WM event queue
 *   - Integrated SuperUnicode variable font (.suf, SUF1) chrome/text renderer
 *
 * C99 freestanding. Zero dynamic heap allocation. Zero floating point.
 */

#ifndef OWWM64_H
#define OWWM64_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define OWWM_MAX_WINDOWS        32u
#define OWWM_MAX_DAMAGE         32u
#define OWWM_MAX_EVENTS         64u
#define OWWM_TITLE_MAX          64u
#define OWWM_SUBTITLE_MAX       64u
#define OWWM_BADGE_MAX          32u

/* Mouse button bits */
#define OWWM_BTN_LEFT           0x01u
#define OWWM_BTN_RIGHT          0x02u
#define OWWM_BTN_MIDDLE         0x04u

/* Window behavior & capability flags */
#define OWWM_WIN_FLAG_NONE          0x00000000u
#define OWWM_WIN_FLAG_NO_CHROME     0x00000001u
#define OWWM_WIN_FLAG_SHOW_STATE    0x00000002u  /* centered state heading/badge */
#define OWWM_WIN_FLAG_RESIZABLE     0x00000004u
#define OWWM_WIN_FLAG_SNAPPABLE     0x00000008u
#define OWWM_WIN_FLAG_MOVABLE       0x00000010u
#define OWWM_WIN_FLAG_MINIMIZABLE   0x00000020u
#define OWWM_WIN_FLAG_MAXIMIZABLE   0x00000040u
#define OWWM_WIN_FLAG_CLOSABLE      0x00000080u
#define OWWM_WIN_FLAG_MODAL         0x00000100u  /* blocks pointer to parent     */
#define OWWM_WIN_FLAG_ALWAYS_ON_TOP 0x00000200u
#define OWWM_WIN_FLAG_DISMISS_OUT   0x00000400u  /* auto-hide on outside click   */

#define OWWM_WIN_FLAG_DEFAULT \
    (OWWM_WIN_FLAG_RESIZABLE | OWWM_WIN_FLAG_SNAPPABLE | \
     OWWM_WIN_FLAG_MOVABLE   | OWWM_WIN_FLAG_MINIMIZABLE | \
     OWWM_WIN_FLAG_MAXIMIZABLE | OWWM_WIN_FLAG_CLOSABLE)

/* ── Window Types, Snap Zones & Hit-Testing ───────────────────── */

typedef enum {
    OWWM_WIN_NORMAL = 0,   /* Resizable, snappable, full titlebar       */
    OWWM_WIN_DIALOG,       /* Fixed-size by default, transient/modal    */
    OWWM_WIN_UTILITY,      /* GIMP/Paint.NET floating tool/palette win  */
    OWWM_WIN_POPUP         /* Frameless transient popup, click-dismiss  */
} owwm_window_type_t;

typedef enum {
    OWWM_SNAP_NONE = 0,
    OWWM_SNAP_LEFT,
    OWWM_SNAP_RIGHT,
    OWWM_SNAP_TOP_LEFT,
    OWWM_SNAP_TOP_RIGHT,
    OWWM_SNAP_BOTTOM_LEFT,
    OWWM_SNAP_BOTTOM_RIGHT,
    OWWM_SNAP_MAXIMIZED
} owwm_snap_zone_t;

typedef enum {
    OWWM_CHROME_NONE = 0,
    OWWM_CHROME_CLIENT,
    OWWM_CHROME_TITLEBAR,
    OWWM_CHROME_ICON,
    OWWM_CHROME_MINIMIZE,
    OWWM_CHROME_MAXIMIZE,
    OWWM_CHROME_CLOSE,
    OWWM_CHROME_RESIZE_N,
    OWWM_CHROME_RESIZE_S,
    OWWM_CHROME_RESIZE_W,
    OWWM_CHROME_RESIZE_E,
    OWWM_CHROME_RESIZE_NW,
    OWWM_CHROME_RESIZE_NE,
    OWWM_CHROME_RESIZE_SW,
    OWWM_CHROME_RESIZE_SE
} owwm_chrome_part_t;

/* ── Event Queue Types ────────────────────────────────────────── */

typedef enum {
    OWWM_EV_NONE = 0,
    OWWM_EV_DAMAGE,
    OWWM_EV_FOCUS,
    OWWM_EV_CLOSE_REQUEST,
    OWWM_EV_MINIMIZE,
    OWWM_EV_MAXIMIZE,
    OWWM_EV_RESTORE,
    OWWM_EV_SNAP,
    OWWM_EV_MOVE,
    OWWM_EV_RESIZE,
    OWWM_EV_DISMISS,
    OWWM_EV_FRAME
} owwm_event_kind_t;

typedef struct {
    owwm_event_kind_t kind;
    uint32_t          window_id;
    int32_t           a;
    int32_t           b;
} owwm_wm_event_t;

/* ── Geometry, Metrics & Theme ────────────────────────────────── */

typedef struct {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} owwm_rect_t;

typedef struct {
    int32_t corner_radius;        /* outer rounded corner radius (px)      */
    int32_t titlebar_height;      /* NORMAL/DIALOG titlebar height (px)    */
    int32_t utility_titlebar_h;   /* UTILITY compact titlebar height (px)  */
    int32_t resize_border_px;     /* edge grab thickness for resizing      */
    int32_t snap_threshold_px;    /* edge distance to trigger snap preview */
    int32_t border_width_q4;      /* active border thickness (1/16 px)     */
    int32_t inactive_border_q4;   /* inactive border thickness (1/16 px)   */
    int32_t icon_x_pad;
    int32_t icon_width;
    int32_t icon_height;
    int32_t title_x_pad;
    int32_t btn_right_pad;
    int32_t btn_spacing;
    int32_t btn_hit_width;
    int32_t glyph_half_size;
    int32_t active_shadow_dy;
    int32_t active_shadow_blur;
    int32_t inactive_shadow_dy;
    int32_t inactive_shadow_blur;
} owwm_frame_metrics_t;

typedef struct {
    uint32_t desktop_bg;

    /* Active window colors (0x00RRGGBB) */
    uint32_t active_border_top;
    uint32_t active_border_bot;
    uint32_t active_inner_glow;
    uint32_t active_title_bg;
    uint32_t active_client_bg;
    uint32_t active_title_fg;
    uint32_t active_btn_min;
    uint32_t active_btn_max;
    uint32_t active_btn_close;
    uint32_t active_icon_top;
    uint32_t active_icon_left_top;
    uint32_t active_icon_left_bot;
    uint32_t active_icon_right_top;
    uint32_t active_icon_right_bot;
    uint32_t active_heading_fg;
    uint32_t active_subtitle_fg;
    uint32_t active_pill_bg;
    uint32_t active_pill_border;
    uint32_t active_pill_dot;
    uint32_t active_pill_fg;
    uint8_t  active_shadow_alpha;

    /* Inactive window colors (0x00RRGGBB) */
    uint32_t inactive_border;
    uint32_t inactive_title_bg;
    uint32_t inactive_client_bg;
    uint32_t inactive_title_fg;
    uint32_t inactive_btn_min;
    uint32_t inactive_btn_max;
    uint32_t inactive_btn_close;
    uint32_t inactive_icon_top;
    uint32_t inactive_icon_left_top;
    uint32_t inactive_icon_left_bot;
    uint32_t inactive_icon_right_top;
    uint32_t inactive_icon_right_bot;
    uint32_t inactive_heading_fg;
    uint32_t inactive_subtitle_fg;
    uint32_t inactive_pill_bg;
    uint32_t inactive_pill_border;
    uint32_t inactive_pill_dot;
    uint32_t inactive_pill_fg;
    uint8_t  inactive_shadow_alpha;

    /* Snap preview overlay */
    uint32_t snap_fill_rgb;
    uint32_t snap_border_rgb;
    uint8_t  snap_fill_alpha;
    uint8_t  snap_border_alpha;
} owwm_theme_t;

/* Caller-provided 32-bpp ARGB framebuffer (little-endian: B, G, R, A). */
typedef struct {
    uint32_t *pixels;
    int32_t   width;
    int32_t   height;
    int32_t   pitch_pixels;
} owwm_surface_t;

/* Attached SuperUnicode variable font (.suf, SUF1) pair (zero-allocation). */
typedef struct {
    const void *regular_data;
    size_t      regular_size;
    const void *italic_data;
    size_t      italic_size;
} owwm_font_set_t;

/* Variable font styling coordinates for .suf rendering. */
typedef struct {
    int32_t size_px_q4;  /* em size in 1/16 px (e.g. 12.0 px = 192)        */
    int32_t wght;        /* 100..900 (400 Regular, 500 Medium, 700 Bold)   */
    int32_t wdth_q4;     /* width * 16 (100% = 1600, 62.5% = 1000)         */
    bool    italic;      /* select italic .suf face when available         */
} owwm_text_style_t;

/* ── Window & Desktop State ───────────────────────────────────── */

typedef struct {
    uint32_t           window_id;
    uint32_t           parent_id;      /* owner window (0 = top-level)      */
    uint32_t           owner_pid;
    owwm_window_type_t type;
    owwm_snap_zone_t   snap_zone;
    char               title[OWWM_TITLE_MAX];
    char               heading[OWWM_TITLE_MAX];
    char               subtitle[OWWM_SUBTITLE_MAX];
    char               badge[OWWM_BADGE_MAX];
    owwm_rect_t        bounds;
    owwm_rect_t        restore_bounds;
    int32_t            min_width;
    int32_t            min_height;
    int32_t            max_width;      /* 0 = unconstrained                 */
    int32_t            max_height;     /* 0 = unconstrained                 */
    uint32_t           flags;
    bool               is_visible;
    bool               is_focused;
    bool               is_minimized;
    bool               is_maximized;
    owwm_surface_t     client_surface; /* optional caller-owned back buffer */
} owwm_window_t;

typedef enum {
    OWWM_DRAG_NONE = 0,
    OWWM_DRAG_MOVE,
    OWWM_DRAG_RESIZE
} owwm_drag_mode_t;

typedef struct {
    owwm_window_t        windows[OWWM_MAX_WINDOWS];
    uint32_t             z_order[OWWM_MAX_WINDOWS]; /* back-to-front IDs   */
    uint32_t             z_count;
    uint32_t             window_count;
    uint32_t             focused_window_id;

    /* Display & work area */
    int32_t              work_x;
    int32_t              work_y;
    int32_t              work_width;
    int32_t              work_height;

    /* Cursor & drag/resize/snap interaction state */
    int32_t              cursor_x;
    int32_t              cursor_y;
    uint32_t             pointer_buttons;
    bool                 cursor_visible;
    owwm_drag_mode_t     drag_mode;
    uint32_t             drag_window_id;
    owwm_chrome_part_t   drag_part;
    int32_t              drag_start_x;
    int32_t              drag_start_y;
    owwm_rect_t          drag_orig_bounds;
    owwm_snap_zone_t     snap_preview;
    owwm_rect_t          snap_preview_rect;

    /* Compositor damage queue (dirty rects) */
    owwm_rect_t          damage[OWWM_MAX_DAMAGE];
    uint32_t             damage_count;
    bool                 full_damage;
    uint64_t             frame_count;

    /* Event queue (fixed ring buffer) */
    owwm_wm_event_t      events[OWWM_MAX_EVENTS];
    uint32_t             ev_head;
    uint32_t             ev_tail;
    uint32_t             ev_count;

    owwm_frame_metrics_t metrics;
    owwm_theme_t         theme;
    owwm_font_set_t      fonts;
} owwm_desktop_t;

/* ── Theme, Fonts & Work Area ─────────────────────────────────── */

owwm_frame_metrics_t owwm64_default_metrics(void);
owwm_theme_t         owwm64_default_theme(void);
void owwm64_set_fonts(owwm_desktop_t *desk,
                      const void *regular_suf, size_t regular_size,
                      const void *italic_suf, size_t italic_size);
void owwm64_set_work_area(owwm_desktop_t *desk,
                          int32_t x, int32_t y, int32_t w, int32_t h);

/* ── Window Lifecycle & Types ─────────────────────────────────── */

void    owwm64_init(owwm_desktop_t *desk);
int32_t owwm64_create_window(owwm_desktop_t *desk, uint32_t pid,
                             const char *title, int32_t x, int32_t y,
                             int32_t w, int32_t h);
int32_t owwm64_create_window_ex(owwm_desktop_t *desk, uint32_t pid,
                                owwm_window_type_t type, uint32_t parent_id,
                                const char *title, int32_t x, int32_t y,
                                int32_t w, int32_t h, uint32_t extra_flags);
bool    owwm64_destroy_window(owwm_desktop_t *desk, uint32_t wid);
bool    owwm64_set_window_limits(owwm_desktop_t *desk, uint32_t wid,
                                 int32_t min_w, int32_t min_h,
                                 int32_t max_w, int32_t max_h);
bool    owwm64_set_client_surface(owwm_desktop_t *desk, uint32_t wid,
                                  const owwm_surface_t *surface);
bool    owwm64_set_window_visible(owwm_desktop_t *desk, uint32_t wid,
                                  bool visible);
bool    owwm64_set_focus(owwm_desktop_t *desk, uint32_t wid);
bool    owwm64_bring_to_front(owwm_desktop_t *desk, uint32_t wid);
bool    owwm64_move_window(owwm_desktop_t *desk, uint32_t wid,
                           int32_t x, int32_t y);
bool    owwm64_resize_window(owwm_desktop_t *desk, uint32_t wid,
                             int32_t x, int32_t y, int32_t w, int32_t h);
bool    owwm64_minimize_window(owwm_desktop_t *desk, uint32_t wid,
                               bool minimized);
bool    owwm64_toggle_maximize(owwm_desktop_t *desk, uint32_t wid,
                               int32_t work_w, int32_t work_h);
bool    owwm64_compute_snap_rect(const owwm_desktop_t *desk,
                                 owwm_snap_zone_t zone,
                                 owwm_rect_t *out);
bool    owwm64_snap_window(owwm_desktop_t *desk, uint32_t wid,
                           owwm_snap_zone_t zone);
bool    owwm64_set_state_content(owwm_desktop_t *desk, uint32_t wid,
                                 const char *heading, const char *subtitle,
                                 const char *badge);

/* ── Pointer State Machine & Event Queue ──────────────────────── */

void owwm64_update_cursor(owwm_desktop_t *desk, int32_t dx, int32_t dy,
                          int32_t screen_w, int32_t screen_h);
void owwm64_pointer_event(owwm_desktop_t *desk, int32_t x, int32_t y,
                          uint32_t buttons);
bool owwm64_poll_event(owwm_desktop_t *desk, owwm_wm_event_t *out);

/* ── Chrome Geometry & 8-Way Hit-Testing ──────────────────────── */

int32_t owwm64_window_titlebar_h(const owwm_window_t *win,
                                 const owwm_frame_metrics_t *m);
bool    owwm64_get_titlebar_rect(const owwm_window_t *win,
                                 const owwm_frame_metrics_t *m,
                                 owwm_rect_t *out);
bool    owwm64_get_client_rect(const owwm_window_t *win,
                               const owwm_frame_metrics_t *m,
                               owwm_rect_t *out);
bool    owwm64_get_button_rect(const owwm_window_t *win,
                               const owwm_frame_metrics_t *m,
                               owwm_chrome_part_t part,
                               owwm_rect_t *out);
int32_t owwm64_hit_test(const owwm_desktop_t *desk, int32_t x, int32_t y);
owwm_chrome_part_t owwm64_hit_test_chrome(const owwm_desktop_t *desk,
                                          int32_t x, int32_t y,
                                          uint32_t *out_wid);

/* ── Damage Tracking & Software Compositor ────────────────────── */

void owwm64_damage_rect(owwm_desktop_t *desk, const owwm_rect_t *rect);
void owwm64_damage_window(owwm_desktop_t *desk, uint32_t wid);
void owwm64_damage_all(owwm_desktop_t *desk);

/* Composite all damaged regions into `dst`, draw snap ghost & cursor,
 * clear the damage queue, and increment `frame_count`. Returns the number
 * of dirty rects composited (0 if nothing was damaged). */
uint32_t owwm64_compose_frame(owwm_surface_t *dst, owwm_desktop_t *desk);

void owwm64_render_window(owwm_surface_t *dst, const owwm_window_t *win,
                          const owwm_frame_metrics_t *m,
                          const owwm_theme_t *theme,
                          const owwm_font_set_t *fonts,
                          const owwm_rect_t *clip);
void owwm64_render_desktop(owwm_surface_t *dst, const owwm_desktop_t *desk,
                           const owwm_rect_t *clip);

/* ── Variable .suf Text Rendering ─────────────────────────────── */

int32_t owwm64_measure_text_suf(const owwm_font_set_t *fonts,
                                const char *utf8,
                                const owwm_text_style_t *style);
void    owwm64_draw_text_suf(owwm_surface_t *dst, const owwm_rect_t *clip,
                             const owwm_font_set_t *fonts,
                             const char *utf8,
                             int32_t x_q4, int32_t baseline_y_q4,
                             const owwm_text_style_t *style,
                             uint32_t rgb);

#endif /* OWWM64_H */
