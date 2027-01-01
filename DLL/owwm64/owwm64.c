/*
 * owwm64.c - OpenWindows Window Manager & Integrated Software Compositor (.owd)
 *
 * Full DWM-style combined window manager and zero-allocation software ARGB32
 * compositor:
 *   - Window types: NORMAL, DIALOG, UTILITY (tool palettes), POPUP
 *   - Transient-for ownership, modal blocking, and group z-order stacking
 *   - 8-way interactive resizing with min/max size constraints
 *   - Edge/corner snapping (left/right/quarters/maximize), drag-unsnap, and
 *     translucent snap-preview ghost overlay
 *   - Per-window client ARGB32 backing surfaces (caller-owned, zero heap)
 *   - Dirty-rect damage tracking + back-to-front compose_frame()
 *   - Pointer state machine & fixed-ring WM event queue
 *   - Zero-allocation SuperUnicode (.suf, SUF1) variable font rasterizer
 *
 * C99 freestanding. Zero dynamic heap allocation. Zero floating point.
 */

#include "owwm64.h"

/* ── Integer Fixed-Point Math Helpers (Q4 = 1/16 px) ──────────── */

static uint32_t owwm_isqrt64(uint64_t n)
{
    uint64_t res = 0u;
    uint64_t bit = (uint64_t)1u << 62;
    while (bit > n) bit >>= 2;
    while (bit != 0u) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)res;
}

static int32_t owwm_abs32(int32_t v) { return (v < 0) ? -v : v; }
static int32_t owwm_min32(int32_t a, int32_t b) { return (a < b) ? a : b; }
static int32_t owwm_max32(int32_t a, int32_t b) { return (a > b) ? a : b; }
static int32_t owwm_clamp32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint16_t owwm_rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static int16_t owwm_rd_le_i16(const uint8_t *p) { return (int16_t)owwm_rd_le16(p); }
static uint32_t owwm_rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t owwm_rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}
static int16_t owwm_rd_be_i16(const uint8_t *p) { return (int16_t)owwm_rd_be16(p); }

static void owwm_copy_str(char *dst, const char *src, size_t cap)
{
    size_t i = 0u;
    if (!dst || cap == 0u) return;
    if (src) {
        while (i + 1u < cap && src[i] != '\0') {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static uint32_t owwm_lerp_rgb(uint32_t c0, uint32_t c1, int32_t t)
{
    if (t <= 0) return c0;
    if (t >= 256) return c1;
    uint32_t it = (uint32_t)(256 - t);
    uint32_t ut = (uint32_t)t;
    uint32_t r = (((c0 >> 16) & 0xFFu) * it + ((c1 >> 16) & 0xFFu) * ut) >> 8;
    uint32_t g = (((c0 >>  8) & 0xFFu) * it + ((c1 >>  8) & 0xFFu) * ut) >> 8;
    uint32_t b = (( c0        & 0xFFu) * it + ( c1        & 0xFFu) * ut) >> 8;
    return (r << 16) | (g << 8) | b;
}

static void owwm_blend_px(owwm_surface_t *dst, int32_t x, int32_t y,
                          uint32_t rgb, uint32_t alpha)
{
    if (alpha == 0u) return;
    uint32_t *p = &dst->pixels[(size_t)y * (size_t)dst->pitch_pixels + (size_t)x];
    if (alpha >= 255u) {
        *p = 0xFF000000u | (rgb & 0x00FFFFFFu);
        return;
    }
    uint32_t d = *p;
    uint32_t inv = 255u - alpha;
    uint32_t sr = (rgb >> 16) & 0xFFu;
    uint32_t sg = (rgb >>  8) & 0xFFu;
    uint32_t sb =  rgb        & 0xFFu;
    uint32_t dr = (d >> 16) & 0xFFu;
    uint32_t dg = (d >>  8) & 0xFFu;
    uint32_t db =  d        & 0xFFu;
    uint32_t r = (sr * alpha + dr * inv + 127u) / 255u;
    uint32_t g = (sg * alpha + dg * inv + 127u) / 255u;
    uint32_t b = (sb * alpha + db * inv + 127u) / 255u;
    *p = 0xFF000000u | (r << 16) | (g << 8) | b;
}

static bool owwm_surface_valid(const owwm_surface_t *s)
{
    return (s && s->pixels && s->width > 0 && s->height > 0 &&
            s->pitch_pixels >= s->width);
}

static void owwm_effective_clip(const owwm_surface_t *dst,
                                const owwm_rect_t *clip,
                                int32_t *x0, int32_t *y0,
                                int32_t *x1, int32_t *y1)
{
    *x0 = 0;
    *y0 = 0;
    *x1 = dst->width;
    *y1 = dst->height;
    if (clip) {
        *x0 = owwm_max32(*x0, clip->x);
        *y0 = owwm_max32(*y0, clip->y);
        *x1 = owwm_min32(*x1, clip->x + clip->width);
        *y1 = owwm_min32(*y1, clip->y + clip->height);
    }
}

static bool owwm_pt_in_rect(const owwm_rect_t *r, int32_t x, int32_t y)
{
    return (x >= r->x && x < r->x + r->width &&
            y >= r->y && y < r->y + r->height);
}

static int32_t owwm_sd_rrect_q4(int32_t px_q4, int32_t py_q4,
                                int32_t cx_q4, int32_t cy_q4,
                                int32_t hx_q4, int32_t hy_q4,
                                int32_t r_q4)
{
    int32_t dx = owwm_abs32(px_q4 - cx_q4) - (hx_q4 - r_q4);
    int32_t dy = owwm_abs32(py_q4 - cy_q4) - (hy_q4 - r_q4);
    int32_t ox = (dx > 0) ? dx : 0;
    int32_t oy = (dy > 0) ? dy : 0;
    int32_t inside = owwm_min32(owwm_max32(dx, dy), 0);
    uint64_t dist2 = (uint64_t)(int64_t)ox * (uint64_t)(int64_t)ox +
                     (uint64_t)(int64_t)oy * (uint64_t)(int64_t)oy;
    return (int32_t)owwm_isqrt64(dist2) + inside - r_q4;
}

/* Signed distance with independent corner radii (Q4: TL, TR, BR, BL). */
static int32_t owwm_sd_rrect4_q4(int32_t px_q4, int32_t py_q4,
                                 int32_t cx_q4, int32_t cy_q4,
                                 int32_t hx_q4, int32_t hy_q4,
                                 int32_t r_tl, int32_t r_tr,
                                 int32_t r_br, int32_t r_bl)
{
    int32_t r;
    if (px_q4 < cx_q4) r = (py_q4 < cy_q4) ? r_tl : r_bl;
    else               r = (py_q4 < cy_q4) ? r_tr : r_br;
    return owwm_sd_rrect_q4(px_q4, py_q4, cx_q4, cy_q4, hx_q4, hy_q4, r);
}

/* Compute per-corner radii (in Q4) for a window: any corner sitting on a
 * snapped or screen/work-area edge becomes rigid (radius 0). */
static void owwm_window_corner_radii(const owwm_window_t *win,
                                     const owwm_frame_metrics_t *m,
                                     const owwm_desktop_t *desk,
                                     int32_t *r_tl, int32_t *r_tr,
                                     int32_t *r_br, int32_t *r_bl)
{
    int32_t base_r = (win->type == OWWM_WIN_POPUP ? 4 : m->corner_radius) * 16;
    if (win->is_maximized || win->snap_zone == OWWM_SNAP_MAXIMIZED) {
        *r_tl = *r_tr = *r_br = *r_bl = 0;
        return;
    }

    bool flat_l = false, flat_r = false, flat_t = false, flat_b = false;

    /* Explicit snap zones always square off their snapped edges */
    switch (win->snap_zone) {
    case OWWM_SNAP_LEFT:         flat_l = flat_t = flat_b = true; break;
    case OWWM_SNAP_RIGHT:        flat_r = flat_t = flat_b = true; break;
    case OWWM_SNAP_TOP_LEFT:     flat_l = flat_t = true; break;
    case OWWM_SNAP_TOP_RIGHT:    flat_r = flat_t = true; break;
    case OWWM_SNAP_BOTTOM_LEFT:  flat_l = flat_b = true; break;
    case OWWM_SNAP_BOTTOM_RIGHT: flat_r = flat_b = true; break;
    default: break;
    }

    /* Also flatten any edge physically touching the desktop work-area boundary */
    if (desk) {
        if (win->bounds.x <= desk->work_x)                                   flat_l = true;
        if (win->bounds.y <= desk->work_y)                                   flat_t = true;
        if (win->bounds.x + win->bounds.width  >= desk->work_x + desk->work_width)  flat_r = true;
        if (win->bounds.y + win->bounds.height >= desk->work_y + desk->work_height) flat_b = true;
    }

    *r_tl = (flat_t || flat_l) ? 0 : base_r;
    *r_tr = (flat_t || flat_r) ? 0 : base_r;
    *r_br = (flat_b || flat_r) ? 0 : base_r;
    *r_bl = (flat_b || flat_l) ? 0 : base_r;
}

static uint32_t owwm_sdf_alpha(int32_t sd_q4)
{
    int32_t a = ((8 - sd_q4) * 255) / 16;
    if (a <= 0) return 0u;
    if (a >= 255) return 255u;
    return (uint32_t)a;
}

static const uint8_t owwm_shadow_lut[65] = {
    255, 254, 251, 246, 240, 232, 223, 214,
    203, 192, 181, 169, 158, 146, 135, 124,
    114, 104,  94,  86,  77,  70,  63,  56,
     50,  45,  40,  36,  32,  29,  25,  23,
     20,  18,  16,  14,  13,  11,  10,   9,
      8,   7,   6,   6,   5,   4,   4,   3,
      3,   3,   2,   2,   2,   1,   1,   1,
      1,   1,   1,   0,   0,   0,   0,   0,
      0
};

static uint32_t owwm_shadow_falloff(int32_t sd_q4, int32_t blur_px,
                                    uint8_t peak_alpha)
{
    if (blur_px <= 0 || peak_alpha == 0u) return 0u;
    if (sd_q4 <= 0) return (uint32_t)peak_alpha;
    int32_t blur_q4 = blur_px * 16;
    int32_t idx = (sd_q4 * 64) / (blur_q4 * 2);
    if (idx >= 64) return 0u;
    if (idx < 0) idx = 0;
    return ((uint32_t)owwm_shadow_lut[idx] * (uint32_t)peak_alpha) / 255u;
}

/* ── Default Metrics & Reference Light Theme ──────────────────── */

owwm_frame_metrics_t owwm64_default_metrics(void)
{
    owwm_frame_metrics_t m;
    m.corner_radius        = 6;
    m.titlebar_height      = 24;
    m.utility_titlebar_h   = 20;
    m.resize_border_px     = 6;
    m.snap_threshold_px    = 14;
    m.border_width_q4      = 20;  /* 1.25 px crisp blue accent frame */
    m.inactive_border_q4   = 16;  /* 1.00 px subtle gray frame       */
    m.icon_x_pad           = 8;
    m.icon_width           = 11;
    m.icon_height          = 10;
    m.title_x_pad          = 25;
    m.btn_right_pad        = 16;
    m.btn_spacing          = 29;
    m.btn_hit_width        = 28;
    m.glyph_half_size      = 3;
    m.active_shadow_dy     = 9;
    m.active_shadow_blur   = 20;
    m.inactive_shadow_dy   = 6;
    m.inactive_shadow_blur = 16;
    return m;
}

owwm_theme_t owwm64_default_theme(void)
{
    owwm_theme_t t;
    t.desktop_bg              = 0x00FFFFFFu;

    t.active_border_top       = 0x006E98B8u;
    t.active_border_bot       = 0x004E7EA6u;
    t.active_inner_glow       = 0x00E6F5FCu;
    t.active_title_bg         = 0x00EFF5F9u;
    t.active_client_bg        = 0x00F8FAF9u;
    t.active_title_fg         = 0x0024282Cu;
    t.active_btn_min          = 0x00585D62u;
    t.active_btn_max          = 0x00373D42u;
    t.active_btn_close        = 0x008A5056u;
    t.active_icon_top         = 0x000E5B88u;
    t.active_icon_left_top    = 0x006CDDF8u;
    t.active_icon_left_bot    = 0x004EC4EAu;
    t.active_icon_right_top   = 0x001B8BC2u;
    t.active_icon_right_bot   = 0x00086DA4u;
    t.active_heading_fg       = 0x0014171Au;
    t.active_subtitle_fg      = 0x006E7275u;
    t.active_pill_bg          = 0x00E2EFFCu;
    t.active_pill_border      = 0x00C6DCF0u;
    t.active_pill_dot         = 0x002674C4u;
    t.active_pill_fg          = 0x003A597Cu;
    t.active_shadow_alpha     = 0x52u;

    t.inactive_border         = 0x00C8C8C8u;
    t.inactive_title_bg       = 0x00F3F3F3u;
    t.inactive_client_bg      = 0x00F9F9F9u;
    t.inactive_title_fg       = 0x008E8E8Eu;
    t.inactive_btn_min        = 0x00BFBFBFu;
    t.inactive_btn_max        = 0x00B2B2B2u;
    t.inactive_btn_close      = 0x00ADADAAu;
    t.inactive_icon_top       = 0x007FA6C4u;
    t.inactive_icon_left_top  = 0x00B8DCF4u;
    t.inactive_icon_left_bot  = 0x009CC9E6u;
    t.inactive_icon_right_top = 0x007AA6C7u;
    t.inactive_icon_right_bot = 0x005C8BADu;
    t.inactive_heading_fg     = 0x00878787u;
    t.inactive_subtitle_fg    = 0x00959897u;
    t.inactive_pill_bg        = 0x00F3F3F3u;
    t.inactive_pill_border    = 0x00DFDFDFu;
    t.inactive_pill_dot       = 0x00969696u;
    t.inactive_pill_fg        = 0x00868686u;
    t.inactive_shadow_alpha   = 0x34u;

    t.snap_fill_rgb           = 0x004E8CC4u;
    t.snap_border_rgb         = 0x002674C4u;
    t.snap_fill_alpha         = 0x2Eu;
    t.snap_border_alpha       = 0x99u;
    return t;
}

void owwm64_set_fonts(owwm_desktop_t *desk,
                      const void *regular_suf, size_t regular_size,
                      const void *italic_suf, size_t italic_size)
{
    if (!desk) return;
    desk->fonts.regular_data = regular_suf;
    desk->fonts.regular_size = regular_size;
    desk->fonts.italic_data  = italic_suf;
    desk->fonts.italic_size  = italic_size;
    owwm64_damage_all(desk);
}

void owwm64_set_work_area(owwm_desktop_t *desk,
                          int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (!desk || w <= 0 || h <= 0) return;
    desk->work_x = x;
    desk->work_y = y;
    desk->work_width = w;
    desk->work_height = h;
    owwm64_damage_all(desk);
}

/* ── Event Queue Helpers ──────────────────────────────────────── */

static void owwm_push_event(owwm_desktop_t *desk, owwm_event_kind_t kind,
                            uint32_t wid, int32_t a, int32_t b)
{
    if (!desk) return;
    if (desk->ev_count >= OWWM_MAX_EVENTS) {
        /* Overwrite oldest event to stay non-blocking & zero-alloc */
        desk->ev_head = (desk->ev_head + 1u) % OWWM_MAX_EVENTS;
        desk->ev_count--;
    }
    owwm_wm_event_t *ev = &desk->events[desk->ev_tail];
    ev->kind = kind;
    ev->window_id = wid;
    ev->a = a;
    ev->b = b;
    desk->ev_tail = (desk->ev_tail + 1u) % OWWM_MAX_EVENTS;
    desk->ev_count++;
}

bool owwm64_poll_event(owwm_desktop_t *desk, owwm_wm_event_t *out)
{
    if (!desk || !out) return false;
    if (desk->ev_count == 0u) {
        out->kind = OWWM_EV_NONE;
        out->window_id = 0u;
        out->a = 0;
        out->b = 0;
        return false;
    }
    *out = desk->events[desk->ev_head];
    desk->ev_head = (desk->ev_head + 1u) % OWWM_MAX_EVENTS;
    desk->ev_count--;
    return true;
}

/* ── Internal Slot, Z-Order & Transient Group Helpers ─────────── */

static int32_t owwm_find_slot(const owwm_desktop_t *desk, uint32_t wid)
{
    if (!desk || wid == 0u) return -1;
    for (size_t i = 0u; i < OWWM_MAX_WINDOWS; ++i) {
        if (desk->windows[i].window_id == wid) return (int32_t)i;
    }
    return -1;
}

/* Layer rank for z-order:
 *   0 = NORMAL
 *   1 = UTILITY / DIALOG (floating helpers/dialogs stay above normal)
 *   2 = ALWAYS_ON_TOP / POPUP (topmost) */
static int32_t owwm_layer_rank(const owwm_window_t *w)
{
    if (!w) return 0;
    if (w->type == OWWM_WIN_POPUP || (w->flags & OWWM_WIN_FLAG_ALWAYS_ON_TOP)) {
        return 2;
    }
    if (w->type == OWWM_WIN_UTILITY || w->type == OWWM_WIN_DIALOG) {
        return 1;
    }
    return 0;
}

static bool owwm_is_descendant(const owwm_desktop_t *desk,
                               uint32_t wid, uint32_t ancestor_id)
{
    uint32_t cur = wid;
    for (uint32_t depth = 0u; depth < OWWM_MAX_WINDOWS; ++depth) {
        int32_t s = owwm_find_slot(desk, cur);
        if (s < 0) return false;
        uint32_t pid = desk->windows[s].parent_id;
        if (pid == 0u) return false;
        if (pid == ancestor_id) return true;
        cur = pid;
    }
    return false;
}

static void owwm_z_remove(owwm_desktop_t *desk, uint32_t wid)
{
    uint32_t dst = 0u;
    for (uint32_t i = 0u; i < desk->z_count; ++i) {
        if (desk->z_order[i] != wid) {
            desk->z_order[dst++] = desk->z_order[i];
        }
    }
    desk->z_count = dst;
}

/* Insert `wid` at the top of its layer rank so normal windows never
 * cover floating utility palettes, dialogs, or popups. */
static void owwm_z_insert_layered(owwm_desktop_t *desk, uint32_t wid)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0) return;
    int32_t my_rank = owwm_layer_rank(&desk->windows[slot]);

    owwm_z_remove(desk, wid);
    if (desk->z_count >= OWWM_MAX_WINDOWS) return;

    uint32_t ins = desk->z_count;
    for (uint32_t i = 0u; i < desk->z_count; ++i) {
        int32_t s = owwm_find_slot(desk, desk->z_order[i]);
        if (s >= 0 && owwm_layer_rank(&desk->windows[s]) > my_rank) {
            ins = i;
            break;
        }
    }
    for (uint32_t i = desk->z_count; i > ins; --i) {
        desk->z_order[i] = desk->z_order[i - 1u];
    }
    desk->z_order[ins] = wid;
    desk->z_count++;
}

static void owwm_raise_with_transients(owwm_desktop_t *desk, uint32_t wid)
{
    owwm_z_insert_layered(desk, wid);
    /* Snapshot transient children and raise them in relative order */
    uint32_t children[OWWM_MAX_WINDOWS];
    uint32_t nchild = 0u;
    for (uint32_t i = 0u; i < desk->z_count; ++i) {
        uint32_t cid = desk->z_order[i];
        if (cid != wid && owwm_is_descendant(desk, cid, wid)) {
            children[nchild++] = cid;
        }
    }
    for (uint32_t i = 0u; i < nchild; ++i) {
        owwm_z_insert_layered(desk, children[i]);
    }
}

/* Return the modal child blocking `wid` (0 if unblocked). */
static uint32_t owwm_find_modal_blocker(const owwm_desktop_t *desk, uint32_t wid)
{
    for (int32_t zi = (int32_t)desk->z_count - 1; zi >= 0; --zi) {
        int32_t s = owwm_find_slot(desk, desk->z_order[zi]);
        if (s < 0) continue;
        const owwm_window_t *w = &desk->windows[s];
        if (w->is_visible && !w->is_minimized &&
            (w->flags & OWWM_WIN_FLAG_MODAL) &&
            owwm_is_descendant(desk, w->window_id, wid)) {
            return w->window_id;
        }
    }
    return 0u;
}

/* ── Damage Tracking ──────────────────────────────────────────── */

static void owwm_damage_rect_internal(owwm_desktop_t *desk, const owwm_rect_t *r)
{
    if (!desk || !r || r->width <= 0 || r->height <= 0) return;
    if (desk->full_damage) return;
    if (desk->damage_count >= OWWM_MAX_DAMAGE) {
        desk->full_damage = true;
        desk->damage_count = 0u;
        return;
    }
    /* Merge with an existing overlapping/adjacent damage rect if possible */
    for (uint32_t i = 0u; i < desk->damage_count; ++i) {
        owwm_rect_t *d = &desk->damage[i];
        int32_t dx1 = d->x + d->width;
        int32_t dy1 = d->y + d->height;
        int32_t rx1 = r->x + r->width;
        int32_t ry1 = r->y + r->height;
        if (r->x <= dx1 + 4 && rx1 >= d->x - 4 &&
            r->y <= dy1 + 4 && ry1 >= d->y - 4) {
            int32_t nx0 = owwm_min32(d->x, r->x);
            int32_t ny0 = owwm_min32(d->y, r->y);
            d->x = nx0;
            d->y = ny0;
            d->width  = owwm_max32(dx1, rx1) - nx0;
            d->height = owwm_max32(dy1, ry1) - ny0;
            return;
        }
    }
    desk->damage[desk->damage_count++] = *r;
}

void owwm64_damage_rect(owwm_desktop_t *desk, const owwm_rect_t *rect)
{
    owwm_damage_rect_internal(desk, rect);
}

void owwm64_damage_window(owwm_desktop_t *desk, uint32_t wid)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0) return;
    const owwm_window_t *w = &desk->windows[slot];
    int32_t pad = owwm_max32(desk->metrics.active_shadow_blur,
                             desk->metrics.inactive_shadow_blur) * 2 + 4;
    int32_t dy  = owwm_max32(desk->metrics.active_shadow_dy,
                             desk->metrics.inactive_shadow_dy);
    owwm_rect_t r;
    r.x      = w->bounds.x - pad;
    r.y      = w->bounds.y - pad;
    r.width  = w->bounds.width + pad * 2;
    r.height = w->bounds.height + pad * 2 + dy;
    owwm_damage_rect_internal(desk, &r);
}

void owwm64_damage_all(owwm_desktop_t *desk)
{
    if (!desk) return;
    desk->full_damage = true;
    desk->damage_count = 0u;
}

/* ── Window Lifecycle & Management Implementation ─────────────── */

static uint32_t owwm_default_flags_for_type(owwm_window_type_t type)
{
    switch (type) {
    case OWWM_WIN_DIALOG:
        /* Non-resizable, non-snappable, non-maximizable dialog */
        return OWWM_WIN_FLAG_MOVABLE | OWWM_WIN_FLAG_CLOSABLE;
    case OWWM_WIN_UTILITY:
        /* GIMP/Paint.NET floating tool palette: movable + closable, stays above owner */
        return OWWM_WIN_FLAG_MOVABLE | OWWM_WIN_FLAG_CLOSABLE;
    case OWWM_WIN_POPUP:
        /* Frameless transient popup: non-resizable, non-movable, click-outside dismiss */
        return OWWM_WIN_FLAG_NO_CHROME | OWWM_WIN_FLAG_ALWAYS_ON_TOP |
               OWWM_WIN_FLAG_DISMISS_OUT;
    case OWWM_WIN_NORMAL:
    default:
        return OWWM_WIN_FLAG_DEFAULT;
    }
}

void owwm64_init(owwm_desktop_t *desk)
{
    if (!desk) return;
    desk->window_count = 0u;
    desk->z_count = 0u;
    desk->focused_window_id = 0u;
    desk->work_x = 0;
    desk->work_y = 0;
    desk->work_width = 1024;
    desk->work_height = 576;
    desk->cursor_x = 512;
    desk->cursor_y = 288;
    desk->pointer_buttons = 0u;
    desk->cursor_visible = true;
    desk->drag_mode = OWWM_DRAG_NONE;
    desk->drag_window_id = 0u;
    desk->drag_part = OWWM_CHROME_NONE;
    desk->drag_start_x = 0;
    desk->drag_start_y = 0;
    desk->drag_orig_bounds.x = 0;
    desk->drag_orig_bounds.y = 0;
    desk->drag_orig_bounds.width = 0;
    desk->drag_orig_bounds.height = 0;
    desk->snap_preview = OWWM_SNAP_NONE;
    desk->snap_preview_rect.x = 0;
    desk->snap_preview_rect.y = 0;
    desk->snap_preview_rect.width = 0;
    desk->snap_preview_rect.height = 0;
    desk->damage_count = 0u;
    desk->full_damage = true;
    desk->frame_count = 0u;
    desk->ev_head = 0u;
    desk->ev_tail = 0u;
    desk->ev_count = 0u;
    desk->metrics = owwm64_default_metrics();
    desk->theme = owwm64_default_theme();
    desk->fonts.regular_data = NULL;
    desk->fonts.regular_size = 0u;
    desk->fonts.italic_data  = NULL;
    desk->fonts.italic_size  = 0u;
    for (size_t i = 0u; i < OWWM_MAX_WINDOWS; ++i) {
        desk->z_order[i] = 0u;
        desk->windows[i].window_id = 0u;
        desk->windows[i].parent_id = 0u;
        desk->windows[i].owner_pid = 0u;
        desk->windows[i].type = OWWM_WIN_NORMAL;
        desk->windows[i].snap_zone = OWWM_SNAP_NONE;
        desk->windows[i].title[0] = '\0';
        desk->windows[i].heading[0] = '\0';
        desk->windows[i].subtitle[0] = '\0';
        desk->windows[i].badge[0] = '\0';
        desk->windows[i].min_width = 160;
        desk->windows[i].min_height = 80;
        desk->windows[i].max_width = 0;
        desk->windows[i].max_height = 0;
        desk->windows[i].flags = OWWM_WIN_FLAG_DEFAULT;
        desk->windows[i].is_visible = false;
        desk->windows[i].is_focused = false;
        desk->windows[i].is_minimized = false;
        desk->windows[i].is_maximized = false;
        desk->windows[i].client_surface.pixels = NULL;
        desk->windows[i].client_surface.width = 0;
        desk->windows[i].client_surface.height = 0;
        desk->windows[i].client_surface.pitch_pixels = 0;
    }
}

int32_t owwm64_create_window_ex(owwm_desktop_t *desk, uint32_t pid,
                                owwm_window_type_t type, uint32_t parent_id,
                                const char *title, int32_t x, int32_t y,
                                int32_t w, int32_t h, uint32_t extra_flags)
{
    if (!desk || w <= 0 || h <= 0) return -1;
    for (size_t i = 0u; i < OWWM_MAX_WINDOWS; ++i) {
        if (desk->windows[i].window_id == 0u) {
            uint32_t wid = (uint32_t)(i + 1u);
            owwm_window_t *win = &desk->windows[i];
            win->window_id = wid;
            win->parent_id = parent_id;
            win->owner_pid = pid;
            win->type = type;
            win->snap_zone = OWWM_SNAP_NONE;
            win->bounds.x = x;
            win->bounds.y = y;
            win->bounds.width = w;
            win->bounds.height = h;
            win->restore_bounds = win->bounds;
            win->min_width = (type == OWWM_WIN_UTILITY) ? 80 :
                             (type == OWWM_WIN_POPUP)   ? 32 : 160;
            win->min_height = (type == OWWM_WIN_UTILITY) ? 60 :
                              (type == OWWM_WIN_POPUP)   ? 24 : 80;
            win->max_width = 0;
            win->max_height = 0;
            win->flags = owwm_default_flags_for_type(type) | extra_flags;
            win->is_visible = true;
            win->is_minimized = false;
            win->is_maximized = false;
            win->heading[0] = '\0';
            win->subtitle[0] = '\0';
            win->badge[0] = '\0';
            win->client_surface.pixels = NULL;
            win->client_surface.width = 0;
            win->client_surface.height = 0;
            win->client_surface.pitch_pixels = 0;
            owwm_copy_str(win->title, title, OWWM_TITLE_MAX);

            desk->window_count++;
            owwm_z_insert_layered(desk, wid);
            owwm64_damage_window(desk, wid);
            if (type != OWWM_WIN_POPUP) {
                owwm64_set_focus(desk, wid);
            }
            return (int32_t)wid;
        }
    }
    return -1;
}

int32_t owwm64_create_window(owwm_desktop_t *desk, uint32_t pid,
                             const char *title, int32_t x, int32_t y,
                             int32_t w, int32_t h)
{
    return owwm64_create_window_ex(desk, pid, OWWM_WIN_NORMAL, 0u,
                                   title, x, y, w, h, OWWM_WIN_FLAG_NONE);
}

bool owwm64_destroy_window(owwm_desktop_t *desk, uint32_t wid)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0) return false;
    owwm64_damage_window(desk, wid);

    /* Close transient children first */
    uint32_t children[OWWM_MAX_WINDOWS];
    uint32_t nchild = 0u;
    for (size_t i = 0u; i < OWWM_MAX_WINDOWS; ++i) {
        if (desk->windows[i].window_id != 0u &&
            desk->windows[i].parent_id == wid) {
            children[nchild++] = desk->windows[i].window_id;
        }
    }
    for (uint32_t i = 0u; i < nchild; ++i) {
        owwm64_destroy_window(desk, children[i]);
    }

    if (desk->drag_window_id == wid) {
        desk->drag_mode = OWWM_DRAG_NONE;
        desk->drag_window_id = 0u;
        desk->snap_preview = OWWM_SNAP_NONE;
    }

    owwm_window_t *win = &desk->windows[slot];
    win->window_id = 0u;
    win->parent_id = 0u;
    win->is_visible = false;
    win->is_focused = false;
    win->is_minimized = false;
    win->is_maximized = false;
    win->client_surface.pixels = NULL;
    owwm_z_remove(desk, wid);
    if (desk->window_count > 0u) desk->window_count--;

    if (desk->focused_window_id == wid) {
        desk->focused_window_id = 0u;
        for (int32_t zi = (int32_t)desk->z_count - 1; zi >= 0; --zi) {
            int32_t ns = owwm_find_slot(desk, desk->z_order[zi]);
            if (ns >= 0 && desk->windows[ns].is_visible &&
                !desk->windows[ns].is_minimized &&
                desk->windows[ns].type != OWWM_WIN_POPUP) {
                desk->windows[ns].is_focused = true;
                desk->focused_window_id = desk->z_order[zi];
                owwm64_damage_window(desk, desk->z_order[zi]);
                owwm_push_event(desk, OWWM_EV_FOCUS, desk->z_order[zi], 0, 0);
                break;
            }
        }
    }
    return true;
}

bool owwm64_set_window_limits(owwm_desktop_t *desk, uint32_t wid,
                              int32_t min_w, int32_t min_h,
                              int32_t max_w, int32_t max_h)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0) return false;
    owwm_window_t *win = &desk->windows[slot];
    if (min_w > 0) win->min_width = min_w;
    if (min_h > 0) win->min_height = min_h;
    win->max_width = (max_w > 0) ? max_w : 0;
    win->max_height = (max_h > 0) ? max_h : 0;
    return true;
}

bool owwm64_set_client_surface(owwm_desktop_t *desk, uint32_t wid,
                               const owwm_surface_t *surface)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0) return false;
    if (surface && owwm_surface_valid(surface)) {
        desk->windows[slot].client_surface = *surface;
    } else {
        desk->windows[slot].client_surface.pixels = NULL;
        desk->windows[slot].client_surface.width = 0;
        desk->windows[slot].client_surface.height = 0;
        desk->windows[slot].client_surface.pitch_pixels = 0;
    }
    owwm64_damage_window(desk, wid);
    return true;
}

bool owwm64_set_window_visible(owwm_desktop_t *desk, uint32_t wid, bool visible)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0) return false;
    if (desk->windows[slot].is_visible == visible) return true;
    owwm64_damage_window(desk, wid);
    desk->windows[slot].is_visible = visible;
    owwm64_damage_window(desk, wid);
    if (!visible && desk->focused_window_id == wid) {
        desk->windows[slot].is_focused = false;
        desk->focused_window_id = 0u;
    }
    return true;
}

bool owwm64_bring_to_front(owwm_desktop_t *desk, uint32_t wid)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0 || !desk->windows[slot].is_visible) return false;
    owwm_raise_with_transients(desk, wid);
    owwm64_damage_window(desk, wid);
    return true;
}

bool owwm64_set_focus(owwm_desktop_t *desk, uint32_t wid)
{
    if (!desk) return false;
    int32_t target = owwm_find_slot(desk, wid);
    if (target < 0 || !desk->windows[target].is_visible ||
        desk->windows[target].is_minimized) {
        return false;
    }
    /* Respect modal child blocking */
    uint32_t blocker = owwm_find_modal_blocker(desk, wid);
    if (blocker != 0u) {
        wid = blocker;
        target = owwm_find_slot(desk, wid);
        if (target < 0) return false;
    }

    uint32_t prev_focus = desk->focused_window_id;
    for (size_t i = 0u; i < OWWM_MAX_WINDOWS; ++i) {
        if (desk->windows[i].window_id == wid) {
            desk->windows[i].is_focused = true;
            desk->focused_window_id = wid;
        } else {
            desk->windows[i].is_focused = false;
        }
    }
    if (prev_focus != 0u && prev_focus != wid) {
        owwm64_damage_window(desk, prev_focus);
    }
    owwm_raise_with_transients(desk, wid);
    owwm64_damage_window(desk, wid);
    if (prev_focus != wid) {
        owwm_push_event(desk, OWWM_EV_FOCUS, wid, 0, 0);
    }
    return true;
}

bool owwm64_move_window(owwm_desktop_t *desk, uint32_t wid,
                        int32_t x, int32_t y)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0) return false;
    owwm_window_t *w = &desk->windows[slot];
    if (w->bounds.x == x && w->bounds.y == y) return true;
    owwm64_damage_window(desk, wid);
    w->bounds.x = x;
    w->bounds.y = y;
    owwm64_damage_window(desk, wid);
    owwm_push_event(desk, OWWM_EV_MOVE, wid, x, y);
    return true;
}

bool owwm64_resize_window(owwm_desktop_t *desk, uint32_t wid,
                          int32_t x, int32_t y, int32_t w, int32_t h)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0) return false;
    owwm_window_t *win = &desk->windows[slot];
    if (!(win->flags & OWWM_WIN_FLAG_RESIZABLE)) return false;

    if (w < win->min_width) w = win->min_width;
    if (h < win->min_height) h = win->min_height;
    if (win->max_width > 0 && w > win->max_width) w = win->max_width;
    if (win->max_height > 0 && h > win->max_height) h = win->max_height;

    owwm64_damage_window(desk, wid);
    win->bounds.x = x;
    win->bounds.y = y;
    win->bounds.width = w;
    win->bounds.height = h;
    win->is_maximized = false;
    win->snap_zone = OWWM_SNAP_NONE;
    owwm64_damage_window(desk, wid);
    owwm_push_event(desk, OWWM_EV_RESIZE, wid, w, h);
    return true;
}

bool owwm64_minimize_window(owwm_desktop_t *desk, uint32_t wid, bool minimized)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0) return false;
    owwm_window_t *win = &desk->windows[slot];
    if (minimized && !(win->flags & OWWM_WIN_FLAG_MINIMIZABLE)) return false;
    owwm64_damage_window(desk, wid);
    win->is_minimized = minimized;
    if (minimized && desk->focused_window_id == wid) {
        win->is_focused = false;
        desk->focused_window_id = 0u;
    }
    owwm_push_event(desk, minimized ? OWWM_EV_MINIMIZE : OWWM_EV_RESTORE,
                    wid, 0, 0);
    return true;
}

bool owwm64_compute_snap_rect(const owwm_desktop_t *desk,
                              owwm_snap_zone_t zone,
                              owwm_rect_t *out)
{
    if (!desk || !out || zone == OWWM_SNAP_NONE) return false;
    int32_t wx = desk->work_x;
    int32_t wy = desk->work_y;
    int32_t ww = desk->work_width;
    int32_t wh = desk->work_height;
    int32_t hw = ww / 2;
    int32_t hh = wh / 2;

    switch (zone) {
    case OWWM_SNAP_LEFT:
        out->x = wx;      out->y = wy;      out->width = hw;      out->height = wh;
        return true;
    case OWWM_SNAP_RIGHT:
        out->x = wx + hw; out->y = wy;      out->width = ww - hw; out->height = wh;
        return true;
    case OWWM_SNAP_TOP_LEFT:
        out->x = wx;      out->y = wy;      out->width = hw;      out->height = hh;
        return true;
    case OWWM_SNAP_TOP_RIGHT:
        out->x = wx + hw; out->y = wy;      out->width = ww - hw; out->height = hh;
        return true;
    case OWWM_SNAP_BOTTOM_LEFT:
        out->x = wx;      out->y = wy + hh; out->width = hw;      out->height = wh - hh;
        return true;
    case OWWM_SNAP_BOTTOM_RIGHT:
        out->x = wx + hw; out->y = wy + hh; out->width = ww - hw; out->height = wh - hh;
        return true;
    case OWWM_SNAP_MAXIMIZED:
        out->x = wx;      out->y = wy;      out->width = ww;      out->height = wh;
        return true;
    default:
        return false;
    }
}

bool owwm64_snap_window(owwm_desktop_t *desk, uint32_t wid,
                        owwm_snap_zone_t zone)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0) return false;
    owwm_window_t *win = &desk->windows[slot];

    if (zone == OWWM_SNAP_NONE) {
        if (win->snap_zone == OWWM_SNAP_NONE && !win->is_maximized) return true;
        owwm64_damage_window(desk, wid);
        win->bounds = win->restore_bounds;
        win->snap_zone = OWWM_SNAP_NONE;
        win->is_maximized = false;
        owwm64_damage_window(desk, wid);
        owwm_push_event(desk, OWWM_EV_RESTORE, wid, win->bounds.width, win->bounds.height);
        return true;
    }

    if (zone == OWWM_SNAP_MAXIMIZED) {
        if (!(win->flags & OWWM_WIN_FLAG_MAXIMIZABLE)) return false;
    } else {
        if (!(win->flags & OWWM_WIN_FLAG_SNAPPABLE)) return false;
    }

    owwm_rect_t target;
    if (!owwm64_compute_snap_rect(desk, zone, &target)) return false;

    if (win->snap_zone == OWWM_SNAP_NONE && !win->is_maximized) {
        win->restore_bounds = win->bounds;
    }
    owwm64_damage_window(desk, wid);
    win->bounds = target;
    win->snap_zone = zone;
    win->is_maximized = (zone == OWWM_SNAP_MAXIMIZED);
    owwm64_damage_window(desk, wid);
    owwm_push_event(desk,
                    (zone == OWWM_SNAP_MAXIMIZED) ? OWWM_EV_MAXIMIZE : OWWM_EV_SNAP,
                    wid, (int32_t)zone, 0);
    return true;
}

bool owwm64_toggle_maximize(owwm_desktop_t *desk, uint32_t wid,
                            int32_t work_w, int32_t work_h)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0 || work_w <= 0 || work_h <= 0) return false;
    owwm_window_t *win = &desk->windows[slot];
    if (!(win->flags & OWWM_WIN_FLAG_MAXIMIZABLE)) return false;
    desk->work_width = work_w;
    desk->work_height = work_h;
    if (!win->is_maximized) {
        return owwm64_snap_window(desk, wid, OWWM_SNAP_MAXIMIZED);
    }
    return owwm64_snap_window(desk, wid, OWWM_SNAP_NONE);
}

bool owwm64_set_state_content(owwm_desktop_t *desk, uint32_t wid,
                              const char *heading, const char *subtitle,
                              const char *badge)
{
    int32_t slot = owwm_find_slot(desk, wid);
    if (slot < 0) return false;
    owwm_window_t *win = &desk->windows[slot];
    owwm_copy_str(win->heading, heading, OWWM_TITLE_MAX);
    owwm_copy_str(win->subtitle, subtitle, OWWM_SUBTITLE_MAX);
    owwm_copy_str(win->badge, badge, OWWM_BADGE_MAX);
    win->flags |= OWWM_WIN_FLAG_SHOW_STATE;
    owwm64_damage_window(desk, wid);
    return true;
}

/* ── Chrome Geometry & 8-Way Hit-Testing ──────────────────────── */

int32_t owwm64_window_titlebar_h(const owwm_window_t *win,
                                 const owwm_frame_metrics_t *m)
{
    if (!win || !m || (win->flags & OWWM_WIN_FLAG_NO_CHROME)) return 0;
    return (win->type == OWWM_WIN_UTILITY) ? m->utility_titlebar_h
                                           : m->titlebar_height;
}

bool owwm64_get_titlebar_rect(const owwm_window_t *win,
                              const owwm_frame_metrics_t *m,
                              owwm_rect_t *out)
{
    int32_t tbh = owwm64_window_titlebar_h(win, m);
    if (tbh <= 0 || !out) return false;
    out->x = win->bounds.x;
    out->y = win->bounds.y;
    out->width = win->bounds.width;
    out->height = owwm_min32(tbh, win->bounds.height);
    return (out->width > 0 && out->height > 0);
}

bool owwm64_get_client_rect(const owwm_window_t *win,
                            const owwm_frame_metrics_t *m,
                            owwm_rect_t *out)
{
    if (!win || !m || !out) return false;
    if (win->flags & OWWM_WIN_FLAG_NO_CHROME) {
        *out = win->bounds;
        return (out->width > 0 && out->height > 0);
    }
    int32_t tbh = owwm64_window_titlebar_h(win, m);
    out->x = win->bounds.x + 1;
    out->y = win->bounds.y + tbh;
    out->width = win->bounds.width - 2;
    out->height = win->bounds.height - tbh - 1;
    return (out->width > 0 && out->height > 0);
}

bool owwm64_get_button_rect(const owwm_window_t *win,
                            const owwm_frame_metrics_t *m,
                            owwm_chrome_part_t part,
                            owwm_rect_t *out)
{
    if (!win || !m || !out || (win->flags & OWWM_WIN_FLAG_NO_CHROME)) {
        return false;
    }
    int32_t tbh = owwm64_window_titlebar_h(win, m);
    int32_t spacing = (win->type == OWWM_WIN_UTILITY) ? (m->btn_spacing - 5)
                                                      : m->btn_spacing;
    int32_t cx;
    int32_t slot_idx = 0;

    switch (part) {
    case OWWM_CHROME_CLOSE:
        if (!(win->flags & OWWM_WIN_FLAG_CLOSABLE)) return false;
        cx = win->bounds.x + win->bounds.width - m->btn_right_pad;
        break;
    case OWWM_CHROME_MAXIMIZE:
        if (!(win->flags & OWWM_WIN_FLAG_MAXIMIZABLE)) return false;
        if (win->flags & OWWM_WIN_FLAG_CLOSABLE) slot_idx++;
        cx = win->bounds.x + win->bounds.width - m->btn_right_pad - slot_idx * spacing;
        break;
    case OWWM_CHROME_MINIMIZE:
        if (!(win->flags & OWWM_WIN_FLAG_MINIMIZABLE)) return false;
        if (win->flags & OWWM_WIN_FLAG_CLOSABLE) slot_idx++;
        if (win->flags & OWWM_WIN_FLAG_MAXIMIZABLE) slot_idx++;
        cx = win->bounds.x + win->bounds.width - m->btn_right_pad - slot_idx * spacing;
        break;
    case OWWM_CHROME_ICON:
        if (win->type == OWWM_WIN_UTILITY) return false;
        out->x = win->bounds.x + m->icon_x_pad;
        out->y = win->bounds.y + (tbh - m->icon_height) / 2;
        out->width = m->icon_width;
        out->height = m->icon_height;
        return true;
    default:
        return false;
    }
    out->x = cx - m->btn_hit_width / 2;
    out->y = win->bounds.y + 1;
    out->width = m->btn_hit_width;
    out->height = tbh - 2;
    return (out->width > 0 && out->height > 0);
}

static owwm_chrome_part_t owwm_hit_resize_border(const owwm_window_t *w,
                                                 const owwm_frame_metrics_t *m,
                                                 int32_t x, int32_t y)
{
    if (!(w->flags & OWWM_WIN_FLAG_RESIZABLE) || w->is_maximized) {
        return OWWM_CHROME_NONE;
    }
    int32_t g = m->resize_border_px;
    int32_t lx = x - w->bounds.x;
    int32_t ly = y - w->bounds.y;
    int32_t rx = (w->bounds.x + w->bounds.width) - 1 - x;
    int32_t ry = (w->bounds.y + w->bounds.height) - 1 - y;

    bool left   = (lx >= 0 && lx < g);
    bool right  = (rx >= 0 && rx < g);
    bool top    = (ly >= 0 && ly < g);
    bool bottom = (ry >= 0 && ry < g);

    if (top && left)     return OWWM_CHROME_RESIZE_NW;
    if (top && right)    return OWWM_CHROME_RESIZE_NE;
    if (bottom && left)  return OWWM_CHROME_RESIZE_SW;
    if (bottom && right) return OWWM_CHROME_RESIZE_SE;
    if (top)             return OWWM_CHROME_RESIZE_N;
    if (bottom)          return OWWM_CHROME_RESIZE_S;
    if (left)            return OWWM_CHROME_RESIZE_W;
    if (right)           return OWWM_CHROME_RESIZE_E;
    return OWWM_CHROME_NONE;
}

owwm_chrome_part_t owwm64_hit_test_chrome(const owwm_desktop_t *desk,
                                          int32_t x, int32_t y,
                                          uint32_t *out_wid)
{
    if (out_wid) *out_wid = 0u;
    if (!desk) return OWWM_CHROME_NONE;

    for (int32_t zi = (int32_t)desk->z_count - 1; zi >= 0; --zi) {
        int32_t slot = owwm_find_slot(desk, desk->z_order[zi]);
        if (slot < 0) continue;
        const owwm_window_t *w = &desk->windows[slot];
        if (!w->is_visible || w->is_minimized) continue;
        if (!owwm_pt_in_rect(&w->bounds, x, y)) continue;

        if (out_wid) *out_wid = w->window_id;
        if (w->flags & OWWM_WIN_FLAG_NO_CHROME) return OWWM_CHROME_CLIENT;

        /* Caption buttons take priority inside top-right titlebar corner */
        owwm_rect_t r;
        if (owwm64_get_button_rect(w, &desk->metrics, OWWM_CHROME_CLOSE, &r) &&
            owwm_pt_in_rect(&r, x, y)) return OWWM_CHROME_CLOSE;
        if (owwm64_get_button_rect(w, &desk->metrics, OWWM_CHROME_MAXIMIZE, &r) &&
            owwm_pt_in_rect(&r, x, y)) return OWWM_CHROME_MAXIMIZE;
        if (owwm64_get_button_rect(w, &desk->metrics, OWWM_CHROME_MINIMIZE, &r) &&
            owwm_pt_in_rect(&r, x, y)) return OWWM_CHROME_MINIMIZE;

        /* 8-way resize borders for RESIZABLE windows */
        owwm_chrome_part_t rp = owwm_hit_resize_border(w, &desk->metrics, x, y);
        if (rp != OWWM_CHROME_NONE) return rp;

        if (owwm64_get_button_rect(w, &desk->metrics, OWWM_CHROME_ICON, &r) &&
            owwm_pt_in_rect(&r, x, y)) return OWWM_CHROME_ICON;
        if (owwm64_get_titlebar_rect(w, &desk->metrics, &r) &&
            owwm_pt_in_rect(&r, x, y)) return OWWM_CHROME_TITLEBAR;
        return OWWM_CHROME_CLIENT;
    }
    return OWWM_CHROME_NONE;
}

int32_t owwm64_hit_test(const owwm_desktop_t *desk, int32_t x, int32_t y)
{
    uint32_t wid = 0u;
    if (owwm64_hit_test_chrome(desk, x, y, &wid) != OWWM_CHROME_NONE && wid != 0u) {
        return (int32_t)wid;
    }
    return -1;
}

/* ── Pointer State Machine (Drag, Resize, Snap, Popup Dismiss) ── */

static owwm_snap_zone_t owwm_detect_snap_zone(const owwm_desktop_t *desk,
                                              int32_t x, int32_t y)
{
    int32_t th = desk->metrics.snap_threshold_px;
    int32_t corner_h = owwm_max32(48, desk->work_height / 6);
    bool near_l = (x <= desk->work_x + th);
    bool near_r = (x >= desk->work_x + desk->work_width - 1 - th);
    bool near_t = (y <= desk->work_y + th);
    bool near_b = (y >= desk->work_y + desk->work_height - 1 - th);

    if (near_l && (y <= desk->work_y + corner_h)) return OWWM_SNAP_TOP_LEFT;
    if (near_l && near_b)                         return OWWM_SNAP_BOTTOM_LEFT;
    if (near_r && (y <= desk->work_y + corner_h)) return OWWM_SNAP_TOP_RIGHT;
    if (near_r && near_b)                         return OWWM_SNAP_BOTTOM_RIGHT;
    if (near_l)                                   return OWWM_SNAP_LEFT;
    if (near_r)                                   return OWWM_SNAP_RIGHT;
    if (near_t)                                   return OWWM_SNAP_MAXIMIZED;
    return OWWM_SNAP_NONE;
}

void owwm64_update_cursor(owwm_desktop_t *desk, int32_t dx, int32_t dy,
                          int32_t screen_w, int32_t screen_h)
{
    if (!desk) return;
    owwm_rect_t old_c = { desk->cursor_x - 2, desk->cursor_y - 2, 18, 22 };
    desk->cursor_x = owwm_clamp32(desk->cursor_x + dx, 0, screen_w - 1);
    desk->cursor_y = owwm_clamp32(desk->cursor_y + dy, 0, screen_h - 1);
    owwm_rect_t new_c = { desk->cursor_x - 2, desk->cursor_y - 2, 18, 22 };
    if (desk->cursor_visible) {
        owwm64_damage_rect(desk, &old_c);
        owwm64_damage_rect(desk, &new_c);
    }
}

void owwm64_pointer_event(owwm_desktop_t *desk, int32_t x, int32_t y,
                          uint32_t buttons)
{
    if (!desk) return;
    uint32_t prev = desk->pointer_buttons;
    uint32_t pressed  = (buttons & ~prev);
    uint32_t released = (~buttons & prev);

    owwm_rect_t old_cur = { desk->cursor_x - 2, desk->cursor_y - 2, 18, 22 };
    desk->cursor_x = x;
    desk->cursor_y = y;
    desk->pointer_buttons = buttons;
    if (desk->cursor_visible) {
        owwm_rect_t new_cur = { x - 2, y - 2, 18, 22 };
        owwm64_damage_rect(desk, &old_cur);
        owwm64_damage_rect(desk, &new_cur);
    }

    /* Active drag/resize continuation */
    if (desk->drag_mode != OWWM_DRAG_NONE) {
        int32_t slot = owwm_find_slot(desk, desk->drag_window_id);
        if (slot < 0) {
            desk->drag_mode = OWWM_DRAG_NONE;
            desk->drag_window_id = 0u;
            desk->snap_preview = OWWM_SNAP_NONE;
            return;
        }
        owwm_window_t *w = &desk->windows[slot];
        int32_t dx = x - desk->drag_start_x;
        int32_t dy = y - desk->drag_start_y;

        if (desk->drag_mode == OWWM_DRAG_MOVE) {
            /* Dragging a snapped/maximized window restores its original size */
            if ((w->is_maximized || w->snap_zone != OWWM_SNAP_NONE) &&
                (owwm_abs32(dx) > 4 || owwm_abs32(dy) > 4)) {
                int32_t rw = w->restore_bounds.width;
                int32_t rh = w->restore_bounds.height;
                int32_t nx = x - rw / 2;
                int32_t ny = y - owwm64_window_titlebar_h(w, &desk->metrics) / 2;
                owwm64_damage_window(desk, w->window_id);
                w->bounds.x = nx;
                w->bounds.y = ny;
                w->bounds.width = rw;
                w->bounds.height = rh;
                w->is_maximized = false;
                w->snap_zone = OWWM_SNAP_NONE;
                desk->drag_start_x = x;
                desk->drag_start_y = y;
                desk->drag_orig_bounds = w->bounds;
                owwm64_damage_window(desk, w->window_id);
                owwm_push_event(desk, OWWM_EV_RESTORE, w->window_id, rw, rh);
            } else {
                owwm64_move_window(desk, w->window_id,
                                   desk->drag_orig_bounds.x + dx,
                                   desk->drag_orig_bounds.y + dy);
            }

            /* Update snap preview overlay for snappable windows */
            if (w->flags & OWWM_WIN_FLAG_SNAPPABLE) {
                owwm_snap_zone_t z = owwm_detect_snap_zone(desk, x, y);
                if (z != desk->snap_preview) {
                    if (desk->snap_preview != OWWM_SNAP_NONE) {
                        owwm64_damage_rect(desk, &desk->snap_preview_rect);
                    }
                    desk->snap_preview = z;
                    if (z != OWWM_SNAP_NONE) {
                        owwm64_compute_snap_rect(desk, z, &desk->snap_preview_rect);
                        owwm64_damage_rect(desk, &desk->snap_preview_rect);
                    }
                }
            }

            if (released & OWWM_BTN_LEFT) {
                owwm_snap_zone_t z = desk->snap_preview;
                if (z != OWWM_SNAP_NONE) {
                    owwm64_damage_rect(desk, &desk->snap_preview_rect);
                    desk->snap_preview = OWWM_SNAP_NONE;
                    owwm64_snap_window(desk, w->window_id, z);
                }
                desk->drag_mode = OWWM_DRAG_NONE;
                desk->drag_window_id = 0u;
            }
            return;
        }

        if (desk->drag_mode == OWWM_DRAG_RESIZE) {
            owwm_rect_t nb = desk->drag_orig_bounds;
            int32_t right  = nb.x + nb.width;
            int32_t bottom = nb.y + nb.height;

            switch (desk->drag_part) {
            case OWWM_CHROME_RESIZE_E:
            case OWWM_CHROME_RESIZE_NE:
            case OWWM_CHROME_RESIZE_SE:
                nb.width += dx;
                break;
            case OWWM_CHROME_RESIZE_W:
            case OWWM_CHROME_RESIZE_NW:
            case OWWM_CHROME_RESIZE_SW:
                nb.width -= dx;
                if (nb.width < w->min_width) nb.width = w->min_width;
                if (w->max_width > 0 && nb.width > w->max_width) nb.width = w->max_width;
                nb.x = right - nb.width;
                break;
            default:
                break;
            }
            switch (desk->drag_part) {
            case OWWM_CHROME_RESIZE_S:
            case OWWM_CHROME_RESIZE_SW:
            case OWWM_CHROME_RESIZE_SE:
                nb.height += dy;
                break;
            case OWWM_CHROME_RESIZE_N:
            case OWWM_CHROME_RESIZE_NW:
            case OWWM_CHROME_RESIZE_NE:
                nb.height -= dy;
                if (nb.height < w->min_height) nb.height = w->min_height;
                if (w->max_height > 0 && nb.height > w->max_height) nb.height = w->max_height;
                nb.y = bottom - nb.height;
                break;
            default:
                break;
            }
            owwm64_resize_window(desk, w->window_id, nb.x, nb.y, nb.width, nb.height);

            if (released & OWWM_BTN_LEFT) {
                desk->drag_mode = OWWM_DRAG_NONE;
                desk->drag_window_id = 0u;
                desk->drag_part = OWWM_CHROME_NONE;
            }
            return;
        }
    }

    /* Fresh left-button press */
    if (pressed & OWWM_BTN_LEFT) {
        uint32_t hit_wid = 0u;
        owwm_chrome_part_t part = owwm64_hit_test_chrome(desk, x, y, &hit_wid);

        /* Auto-dismiss any visible popup clicked outside */
        for (size_t i = 0u; i < OWWM_MAX_WINDOWS; ++i) {
            owwm_window_t *pw = &desk->windows[i];
            if (pw->window_id != 0u && pw->is_visible &&
                (pw->flags & OWWM_WIN_FLAG_DISMISS_OUT) &&
                pw->window_id != hit_wid) {
                owwm64_damage_window(desk, pw->window_id);
                pw->is_visible = false;
                owwm_push_event(desk, OWWM_EV_DISMISS, pw->window_id, 0, 0);
            }
        }

        if (hit_wid == 0u || part == OWWM_CHROME_NONE) return;

        int32_t slot = owwm_find_slot(desk, hit_wid);
        if (slot < 0) return;
        owwm_window_t *w = &desk->windows[slot];

        /* Respect modal blocking: focus blocker instead of parent */
        uint32_t blocker = owwm_find_modal_blocker(desk, hit_wid);
        if (blocker != 0u) {
            owwm64_set_focus(desk, blocker);
            return;
        }

        if (w->type != OWWM_WIN_POPUP) {
            owwm64_set_focus(desk, hit_wid);
        }

        if (part == OWWM_CHROME_CLOSE) {
            owwm_push_event(desk, OWWM_EV_CLOSE_REQUEST, hit_wid, 0, 0);
            return;
        }
        if (part == OWWM_CHROME_MINIMIZE) {
            owwm64_minimize_window(desk, hit_wid, true);
            return;
        }
        if (part == OWWM_CHROME_MAXIMIZE) {
            owwm64_toggle_maximize(desk, hit_wid, desk->work_width, desk->work_height);
            return;
        }
        if (part == OWWM_CHROME_TITLEBAR && (w->flags & OWWM_WIN_FLAG_MOVABLE)) {
            desk->drag_mode = OWWM_DRAG_MOVE;
            desk->drag_window_id = hit_wid;
            desk->drag_part = part;
            desk->drag_start_x = x;
            desk->drag_start_y = y;
            desk->drag_orig_bounds = w->bounds;
            return;
        }
        if (part >= OWWM_CHROME_RESIZE_N && part <= OWWM_CHROME_RESIZE_SE &&
            (w->flags & OWWM_WIN_FLAG_RESIZABLE)) {
            desk->drag_mode = OWWM_DRAG_RESIZE;
            desk->drag_window_id = hit_wid;
            desk->drag_part = part;
            desk->drag_start_x = x;
            desk->drag_start_y = y;
            desk->drag_orig_bounds = w->bounds;
            return;
        }
    }
}

/* ── Zero-Allocation SuperUnicode (.suf, SUF1) Variable Font Engine ── */

#define OWWM_SUF_MAGIC             0x53554631u
#define OWWM_SUF_FLAG_OS_VECTOR    0x0002u
#define OWWM_SUF_FLAG_KERNING      0x0010u
#define OWWM_SUF_FLAG_VARIABLE     0x0040u
#define OWWM_SUF_FLAG_GVAR         0x0100u
#define OWWM_SUF_SGV1_MAGIC        0x31564753u

#define OWWM_SUF_CMD_END           0x00u
#define OWWM_SUF_CMD_MOVE          0x01u
#define OWWM_SUF_CMD_LINE          0x02u
#define OWWM_SUF_CMD_QUAD          0x03u
#define OWWM_SUF_CMD_CLOSE         0x05u

#define OWWM_MAX_GLYPH_PTS         512u
#define OWWM_MAX_EDGES             1024u
#define OWWM_MAX_OPS               512u

typedef struct {
    const uint8_t *base;
    size_t         size;
    uint16_t       flags;
    uint32_t       glyph_count;
    uint16_t       upem;
    uint32_t       cmap_off, cmap_sz;
    uint32_t       met_off, met_sz;
    uint32_t       out_off, out_sz;
    uint32_t       kern_off, kern_sz;
    uint32_t       axes_off, axes_sz;
    uint32_t       gvar_off, gvar_sz;
} owwm_suf_view_t;

static bool owwm_suf_bounds(size_t total, uint32_t off, uint32_t len)
{
    return ((uint64_t)off + (uint64_t)len <= (uint64_t)total);
}

static bool owwm_suf_open(const void *data, size_t size, owwm_suf_view_t *v)
{
    if (!data || size < 128u) return false;
    const uint8_t *b = (const uint8_t *)data;
    if (owwm_rd_le32(b + 0x00) != OWWM_SUF_MAGIC) return false;
    if (owwm_rd_le16(b + 0x04) != 1u) return false;
    uint16_t flags = owwm_rd_le16(b + 0x06);
    if (!(flags & OWWM_SUF_FLAG_OS_VECTOR)) return false;

    v->base        = b;
    v->size        = size;
    v->flags       = flags;
    v->glyph_count = owwm_rd_le32(b + 0x08);
    v->upem        = owwm_rd_le16(b + 0x0C);
    v->cmap_off    = owwm_rd_le32(b + 0x20);
    v->cmap_sz     = owwm_rd_le32(b + 0x24);
    v->met_off     = owwm_rd_le32(b + 0x28);
    v->met_sz      = owwm_rd_le32(b + 0x2C);
    v->out_off     = owwm_rd_le32(b + 0x38);
    v->out_sz      = owwm_rd_le32(b + 0x3C);
    v->kern_off    = owwm_rd_le32(b + 0x40);
    v->kern_sz     = owwm_rd_le32(b + 0x44);
    v->axes_off    = owwm_rd_le32(b + 0x50);
    v->axes_sz     = owwm_rd_le32(b + 0x54);
    v->gvar_off    = owwm_rd_le32(b + 0x64);
    v->gvar_sz     = owwm_rd_le32(b + 0x68);

    if (v->upem == 0u || v->glyph_count == 0u) return false;
    if (!owwm_suf_bounds(size, v->cmap_off, v->cmap_sz)) return false;
    if (!owwm_suf_bounds(size, v->met_off, v->met_sz)) return false;
    if (!owwm_suf_bounds(size, v->out_off, v->out_sz)) return false;
    if (v->kern_sz && !owwm_suf_bounds(size, v->kern_off, v->kern_sz)) return false;
    if (v->axes_sz && !owwm_suf_bounds(size, v->axes_off, v->axes_sz)) return false;
    if (v->gvar_sz && !owwm_suf_bounds(size, v->gvar_off, v->gvar_sz)) return false;
    return true;
}

static bool owwm_suf_select_face(const owwm_font_set_t *fonts, bool italic,
                                 owwm_suf_view_t *out)
{
    if (!fonts) return false;
    if (italic && fonts->italic_data && fonts->italic_size >= 128u) {
        if (owwm_suf_open(fonts->italic_data, fonts->italic_size, out)) return true;
    }
    if (fonts->regular_data && fonts->regular_size >= 128u) {
        return owwm_suf_open(fonts->regular_data, fonts->regular_size, out);
    }
    return false;
}

static bool owwm_suf_lookup(const owwm_suf_view_t *v, uint32_t cp, uint32_t *out_gid)
{
    uint32_t count = v->cmap_sz / 8u;
    const uint8_t *entries = v->base + v->cmap_off;
    uint32_t lo = 0u, hi = count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        uint32_t e_cp = owwm_rd_le32(entries + (size_t)mid * 8u);
        if (e_cp == cp) {
            *out_gid = owwm_rd_le32(entries + (size_t)mid * 8u + 4u);
            return (*out_gid < v->glyph_count);
        } else if (e_cp < cp) lo = mid + 1u;
        else hi = mid;
    }
    return false;
}

static int16_t owwm_suf_kern(const owwm_suf_view_t *v, uint32_t lg, uint32_t rg)
{
    if (!(v->flags & OWWM_SUF_FLAG_KERNING) || v->kern_sz < 12u) return 0;
    uint32_t count = v->kern_sz / 12u;
    const uint8_t *pairs = v->base + v->kern_off;
    uint32_t lo = 0u, hi = count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        const uint8_t *rec = pairs + (size_t)mid * 12u;
        uint32_t l = owwm_rd_le32(rec);
        uint32_t r = owwm_rd_le32(rec + 4u);
        if (l == lg) {
            if (r == rg) return owwm_rd_le_i16(rec + 8u);
            else if (r < rg) lo = mid + 1u;
            else hi = mid;
        } else if (l < lg) lo = mid + 1u;
        else hi = mid;
    }
    return 0;
}

static const uint8_t *owwm_unpack_deltas(const uint8_t *p, const uint8_t *end,
                                         int32_t *out_vals, uint32_t count)
{
    uint32_t idx = 0u;
    while (idx < count && p < end) {
        uint8_t ctrl = *p++;
        uint32_t run = (uint32_t)(ctrl & 0x3Fu) + 1u;
        if (ctrl & 0x80u) {
            for (uint32_t k = 0u; k < run && idx < count; ++k) out_vals[idx++] = 0;
        } else if (ctrl & 0x40u) {
            for (uint32_t k = 0u; k < run && idx < count; ++k) {
                if (p + 2 > end) return NULL;
                out_vals[idx++] = (int32_t)owwm_rd_be_i16(p);
                p += 2;
            }
        } else {
            for (uint32_t k = 0u; k < run && idx < count; ++k) {
                if (p >= end) return NULL;
                out_vals[idx++] = (int32_t)(int8_t)*p++;
            }
        }
    }
    return (idx == count) ? p : NULL;
}

/* Piecewise-linear integer map in Q14 matching Noto Sans's official 'avar' table. */
static int32_t owwm_avar_map_q14(int32_t x, const int32_t *from,
                                 const int32_t *to, size_t n)
{
    if (x <= from[0]) return to[0];
    if (x >= from[n - 1u]) return to[n - 1u];
    for (size_t i = 0u; i + 1u < n; ++i) {
        if (x >= from[i] && x <= from[i + 1u]) {
            int32_t span = from[i + 1u] - from[i];
            if (span <= 0) return to[i];
            return to[i] + (int32_t)(((int64_t)(x - from[i]) *
                                      (int64_t)(to[i + 1u] - to[i])) / span);
        }
    }
    return x;
}

static void owwm_style_to_norm_q14(const owwm_text_style_t *style, int32_t out_q14[3])
{
    /* Official Noto Sans VF avar segments (F2Dot14 = value * 16384) */
    static const int32_t wght_from[9] = {
        -16384, -10923, -5461, 0, 3277, 6554, 9830, 13107, 16384
    };
    static const int32_t wght_to[9] = {
        -16384, -13056, -8192, 0, 2949, 6226, 9994, 12943, 16384
    };
    static const int32_t wdth_from[5] = {
        -16384, -10923, -5461, 0, 16384
    };
    static const int32_t wdth_to[5] = {
        -16384, -11469, -6007, 0, 16384
    };

    int32_t wght = owwm_clamp32(style ? style->wght : 400, 100, 900);
    int32_t wdth = owwm_clamp32(style ? style->wdth_q4 : 1600, 1000, 1600);
    int32_t wn = (wght < 400) ? ((wght - 400) * 16384) / 300 :
                 (wght > 400) ? ((wght - 400) * 16384) / 500 : 0;
    int32_t dn = ((wdth - 1600) * 16384) / 600;

    out_q14[0] = owwm_avar_map_q14(wn, wght_from, wght_to, 9u);
    out_q14[1] = owwm_avar_map_q14(dn, wdth_from, wdth_to, 5u);
    out_q14[2] = 0;
}

static void owwm_apply_gvar_deltas(const owwm_suf_view_t *v, uint32_t gid,
                                   const owwm_text_style_t *style,
                                   int32_t *pts_x, int32_t *pts_y,
                                   uint32_t pt_count, int32_t *adv_io)
{
    if (!(v->flags & OWWM_SUF_FLAG_GVAR) || v->gvar_sz < 8u || !style) return;
    int32_t coord[3];
    owwm_style_to_norm_q14(style, coord);
    if (coord[0] == 0 && coord[1] == 0) return;

    const uint8_t *blob = v->base + v->gvar_off;
    if (owwm_rd_le32(blob) != OWWM_SUF_SGV1_MAGIC) return;
    uint32_t gcount = owwm_rd_le32(blob + 4u);
    if (gid >= gcount || v->axes_sz < 48u) return;
    uint32_t axis_count = v->axes_sz / 48u;
    if (axis_count > 3u) axis_count = 3u;

    size_t hdr_bytes = 8u + (size_t)gcount * 4u;
    if (hdr_bytes > v->gvar_sz) return;
    uint32_t blk_sz = owwm_rd_le32(blob + 8u + (size_t)gid * 4u);
    if (blk_sz < 4u) return;

    size_t prefix = 0u;
    for (uint32_t i = 0u; i < gid; ++i) {
        prefix += (size_t)owwm_rd_le32(blob + 8u + (size_t)i * 4u);
    }
    if (hdr_bytes + prefix + blk_sz > v->gvar_sz) return;

    const uint8_t *blk = blob + hdr_bytes + prefix;
    uint16_t tcount = owwm_rd_be16(blk) & 0x0FFFu;
    uint16_t data_off = owwm_rd_be16(blk + 2u);
    if (data_off > blk_sz) return;

    uint32_t n_full = pt_count + 4u;
    if (n_full > OWWM_MAX_GLYPH_PTS + 4u) return;
    int32_t dx_tmp[OWWM_MAX_GLYPH_PTS + 4u];
    int32_t dy_tmp[OWWM_MAX_GLYPH_PTS + 4u];

    const uint8_t *hp = blk + 4u;
    const uint8_t *dp = blk + data_off;
    const uint8_t *blk_end = blk + blk_sz;

    for (uint16_t t = 0u; t < tcount; ++t) {
        if (hp + 4u > blk + data_off) break;
        uint16_t vlen = owwm_rd_be16(hp);
        uint16_t tidx = owwm_rd_be16(hp + 2u);
        hp += 4u;
        if (dp + vlen > blk_end) break;

        int32_t scalar_q14 = 16384;
        if (tidx & 0x8000u) {
            if (hp + (size_t)axis_count * 2u > blk + data_off) break;
            for (uint32_t a = 0u; a < axis_count; ++a) {
                int32_t peak = (int32_t)owwm_rd_be_i16(hp + (size_t)a * 2u);
                int32_t cv = coord[a];
                if (peak == 0) continue;
                if ((peak > 0 && (cv <= 0 || cv > peak)) ||
                    (peak < 0 && (cv >= 0 || cv < peak))) {
                    scalar_q14 = 0;
                } else {
                    int32_t as = (int32_t)(((int64_t)cv * 16384) / peak);
                    scalar_q14 = (int32_t)(((int64_t)scalar_q14 * as) / 16384);
                }
            }
            hp += (size_t)axis_count * 2u;
        }
        if (tidx & 0x4000u) hp += (size_t)axis_count * 4u;

        const uint8_t *seg_end = dp + vlen;
        if (scalar_q14 != 0 && vlen >= 1u && dp[0] == 0x00u) {
            const uint8_t *p = dp + 1u;
            p = owwm_unpack_deltas(p, seg_end, dx_tmp, n_full);
            if (p) p = owwm_unpack_deltas(p, seg_end, dy_tmp, n_full);
            if (p) {
                for (uint32_t i = 0u; i < pt_count; ++i) {
                    pts_x[i] += (int32_t)(((int64_t)dx_tmp[i] * scalar_q14 + 8192) / 16384);
                    pts_y[i] += (int32_t)(((int64_t)dy_tmp[i] * scalar_q14 + 8192) / 16384);
                }
                if (adv_io) {
                    *adv_io += (int32_t)(((int64_t)dx_tmp[pt_count + 1u] * scalar_q14 + 8192) / 16384);
                }
            }
        }
        dp = seg_end;
    }
}

typedef struct { int32_t x0, y0, x1, y1; int8_t dir; } owwm_edge_t;
typedef struct { uint8_t cmd; uint16_t p0, p1; } owwm_op_t;

static bool owwm_load_glyph_outline(const owwm_suf_view_t *v, uint32_t gid,
                                    const owwm_text_style_t *style,
                                    int32_t *pts_x, int32_t *pts_y,
                                    uint32_t *out_pt_count,
                                    owwm_op_t *ops, uint32_t *out_op_count,
                                    int32_t *out_adv)
{
    if (gid >= v->glyph_count || (size_t)(gid + 1u) * 16u > v->met_sz) return false;
    const uint8_t *met = v->base + v->met_off + (size_t)gid * 16u;
    int32_t adv = (int32_t)owwm_rd_le_i16(met + 0u);
    uint32_t off = owwm_rd_le32(met + 12u);

    uint32_t npt = 0u, nop = 0u;
    if (off + 2u <= v->out_sz) {
        const uint8_t *s = v->base + v->out_off + off;
        uint16_t len = owwm_rd_le16(s);
        if (off + 2u + len <= v->out_sz) {
            const uint8_t *p = s + 2u;
            const uint8_t *end = p + len;
            while (p < end && nop < OWWM_MAX_OPS) {
                uint8_t cmd = *p++;
                if (cmd == OWWM_SUF_CMD_END) break;
                if (cmd == OWWM_SUF_CMD_CLOSE) {
                    ops[nop].cmd = cmd; ops[nop].p0 = 0u; ops[nop].p1 = 0u; nop++;
                } else if (cmd == OWWM_SUF_CMD_MOVE || cmd == OWWM_SUF_CMD_LINE) {
                    if (p + 4 > end || npt >= OWWM_MAX_GLYPH_PTS) break;
                    pts_x[npt] = (int32_t)owwm_rd_le_i16(p);
                    pts_y[npt] = (int32_t)owwm_rd_le_i16(p + 2);
                    p += 4;
                    ops[nop].cmd = cmd; ops[nop].p0 = (uint16_t)npt; ops[nop].p1 = 0u;
                    npt++; nop++;
                } else if (cmd == OWWM_SUF_CMD_QUAD) {
                    if (p + 8 > end || npt + 2u > OWWM_MAX_GLYPH_PTS) break;
                    pts_x[npt]     = (int32_t)owwm_rd_le_i16(p);
                    pts_y[npt]     = (int32_t)owwm_rd_le_i16(p + 2);
                    pts_x[npt + 1] = (int32_t)owwm_rd_le_i16(p + 4);
                    pts_y[npt + 1] = (int32_t)owwm_rd_le_i16(p + 6);
                    p += 8;
                    ops[nop].cmd = cmd;
                    ops[nop].p0 = (uint16_t)npt;
                    ops[nop].p1 = (uint16_t)(npt + 1u);
                    npt += 2u; nop++;
                } else break;
            }
        }
    }

    owwm_apply_gvar_deltas(v, gid, style, pts_x, pts_y, npt, &adv);
    *out_pt_count = npt;
    *out_op_count = nop;
    *out_adv = adv;
    return true;
}

static void owwm_push_edge(owwm_edge_t *edges, uint32_t *nedge,
                           int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    if (y0 == y1 || *nedge >= OWWM_MAX_EDGES) return;
    owwm_edge_t *e = &edges[(*nedge)++];
    if (y0 < y1) { e->x0 = x0; e->y0 = y0; e->x1 = x1; e->y1 = y1; e->dir = 1; }
    else         { e->x0 = x1; e->y0 = y1; e->x1 = x0; e->y1 = y0; e->dir = -1; }
}

static int32_t owwm_draw_suf_glyph(owwm_surface_t *dst, const owwm_rect_t *clip,
                                   const owwm_suf_view_t *v, uint32_t gid,
                                   int32_t pen_x_q4, int32_t base_y_q4,
                                   const owwm_text_style_t *style, uint32_t rgb)
{
    int32_t pts_x[OWWM_MAX_GLYPH_PTS];
    int32_t pts_y[OWWM_MAX_GLYPH_PTS];
    owwm_op_t ops[OWWM_MAX_OPS];
    uint32_t npt = 0u, nop = 0u;
    int32_t adv = 0;

    if (!owwm_load_glyph_outline(v, gid, style, pts_x, pts_y, &npt, ops, &nop, &adv)) return 0;
    int32_t adv_q4 = (int32_t)(((int64_t)adv * style->size_px_q4) / (int64_t)v->upem);
    if (!dst || nop == 0u) return adv_q4;

    owwm_edge_t edges[OWWM_MAX_EDGES];
    uint32_t nedge = 0u;
    int32_t scale = style->size_px_q4;
    int32_t upem = (int32_t)v->upem;

    int32_t sx = 0, sy = 0, cx = 0, cy = 0;
    int32_t min_x = 0, max_x = 0, min_y = 0, max_y = 0;
    bool has_pt = false;

    for (uint32_t i = 0u; i < nop; ++i) {
        uint8_t cmd = ops[i].cmd;
        if (cmd == OWWM_SUF_CMD_MOVE) {
            sx = cx = pen_x_q4 + (int32_t)(((int64_t)pts_x[ops[i].p0] * scale) / upem);
            sy = cy = base_y_q4 - (int32_t)(((int64_t)pts_y[ops[i].p0] * scale) / upem);
            if (!has_pt) { min_x = max_x = sx; min_y = max_y = sy; has_pt = true; }
            else {
                if (sx < min_x) min_x = sx;
                if (sx > max_x) max_x = sx;
                if (sy < min_y) min_y = sy;
                if (sy > max_y) max_y = sy;
            }
        } else if (cmd == OWWM_SUF_CMD_LINE) {
            int32_t nx = pen_x_q4 + (int32_t)(((int64_t)pts_x[ops[i].p0] * scale) / upem);
            int32_t ny = base_y_q4 - (int32_t)(((int64_t)pts_y[ops[i].p0] * scale) / upem);
            owwm_push_edge(edges, &nedge, cx, cy, nx, ny);
            cx = nx; cy = ny;
            if (nx < min_x) min_x = nx;
            if (nx > max_x) max_x = nx;
            if (ny < min_y) min_y = ny;
            if (ny > max_y) max_y = ny;
        } else if (cmd == OWWM_SUF_CMD_QUAD) {
            int32_t qx = pen_x_q4 + (int32_t)(((int64_t)pts_x[ops[i].p0] * scale) / upem);
            int32_t qy = base_y_q4 - (int32_t)(((int64_t)pts_y[ops[i].p0] * scale) / upem);
            int32_t ex = pen_x_q4 + (int32_t)(((int64_t)pts_x[ops[i].p1] * scale) / upem);
            int32_t ey = base_y_q4 - (int32_t)(((int64_t)pts_y[ops[i].p1] * scale) / upem);
            int32_t px0 = cx, py0 = cy;
            const int32_t steps = 6;
            for (int32_t s = 1; s <= steps; ++s) {
                int32_t it = steps - s;
                int32_t den = steps * steps;
                int32_t nx = (it * it * cx + 2 * it * s * qx + s * s * ex) / den;
                int32_t ny = (it * it * cy + 2 * it * s * qy + s * s * ey) / den;
                owwm_push_edge(edges, &nedge, px0, py0, nx, ny);
                if (nx < min_x) min_x = nx;
                if (nx > max_x) max_x = nx;
                if (ny < min_y) min_y = ny;
                if (ny > max_y) max_y = ny;
                px0 = nx; py0 = ny;
            }
            cx = ex; cy = ey;
        } else if (cmd == OWWM_SUF_CMD_CLOSE) {
            owwm_push_edge(edges, &nedge, cx, cy, sx, sy);
            cx = sx; cy = sy;
        }
    }

    if (nedge == 0u) return adv_q4;

    int32_t cx0, cy0, cx1, cy1;
    owwm_effective_clip(dst, clip, &cx0, &cy0, &cx1, &cy1);
    int32_t gx0 = owwm_max32(cx0, (min_x >> 4) - 1);
    int32_t gy0 = owwm_max32(cy0, (min_y >> 4) - 1);
    int32_t gx1 = owwm_min32(cx1, (max_x >> 4) + 2);
    int32_t gy1 = owwm_min32(cy1, (max_y >> 4) + 2);
    if (gx0 >= gx1 || gy0 >= gy1) return adv_q4;

    uint8_t row_cov[256];
    int32_t span_w = owwm_min32(gx1 - gx0, 256);
    int32_t x_inters[64];
    int8_t  d_inters[64];

    for (int32_t py = gy0; py < gy1; ++py) {
        for (int32_t k = 0; k < span_w; ++k) row_cov[k] = 0u;
        for (int32_t sy_sub = 0; sy_sub < 4; ++sy_sub) {
            int32_t scan_y = py * 16 + sy_sub * 4 + 2;
            int32_t nint = 0;
            for (uint32_t ei = 0u; ei < nedge; ++ei) {
                const owwm_edge_t *e = &edges[ei];
                if (scan_y >= e->y0 && scan_y < e->y1 && nint < 64) {
                    int64_t ix = (int64_t)e->x0 +
                        ((int64_t)(e->x1 - e->x0) * (int64_t)(scan_y - e->y0)) /
                        (int64_t)(e->y1 - e->y0);
                    x_inters[nint] = (int32_t)ix;
                    d_inters[nint] = e->dir;
                    nint++;
                }
            }
            for (int32_t a = 1; a < nint; ++a) {
                int32_t tx = x_inters[a]; int8_t td = d_inters[a]; int32_t b = a - 1;
                while (b >= 0 && x_inters[b] > tx) {
                    x_inters[b + 1] = x_inters[b]; d_inters[b + 1] = d_inters[b]; b--;
                }
                x_inters[b + 1] = tx; d_inters[b + 1] = td;
            }
            int32_t winding = 0;
            for (int32_t a = 0; a + 1 < nint; ++a) {
                winding += d_inters[a];
                if (winding != 0) {
                    int32_t lx = x_inters[a], rx = x_inters[a + 1];
                    if (rx <= lx) continue;
                    int32_t px0 = owwm_max32(0, (lx >> 4) - gx0);
                    int32_t px1 = owwm_min32(span_w - 1, (rx >> 4) - gx0);
                    for (int32_t k = px0; k <= px1; ++k) {
                        int32_t pix_l = (gx0 + k) * 16;
                        int32_t ol = owwm_max32(lx, pix_l);
                        int32_t or_ = owwm_min32(rx, pix_l + 16);
                        if (or_ > ol) row_cov[k] = (uint8_t)(row_cov[k] + (uint32_t)(or_ - ol));
                    }
                }
            }
        }
        for (int32_t k = 0; k < span_w; ++k) {
            if (row_cov[k] > 0u) {
                uint32_t a = ((uint32_t)row_cov[k] * 255u + 32u) / 64u;
                if (a > 255u) a = 255u;
                owwm_blend_px(dst, gx0 + k, py, rgb, a);
            }
        }
    }
    return adv_q4;
}

static uint32_t owwm_next_utf8(const char **sp)
{
    const uint8_t *p = (const uint8_t *)*sp;
    uint32_t c0 = p[0];
    if (c0 == 0u) return 0u;
    if (c0 < 0x80u) { *sp += 1; return c0; }
    if ((c0 & 0xE0u) == 0xC0u && p[1]) {
        *sp += 2; return ((c0 & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
    }
    if ((c0 & 0xF0u) == 0xE0u && p[1] && p[2]) {
        *sp += 3;
        return ((c0 & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) | (uint32_t)(p[2] & 0x3Fu);
    }
    if ((c0 & 0xF8u) == 0xF0u && p[1] && p[2] && p[3]) {
        *sp += 4;
        return ((c0 & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) |
               ((uint32_t)(p[2] & 0x3Fu) << 6) | (uint32_t)(p[3] & 0x3Fu);
    }
    *sp += 1;
    return c0;
}

int32_t owwm64_measure_text_suf(const owwm_font_set_t *fonts, const char *utf8,
                                const owwm_text_style_t *style)
{
    if (!fonts || !utf8 || !style || style->size_px_q4 <= 0) return 0;
    owwm_suf_view_t v;
    if (!owwm_suf_select_face(fonts, style->italic, &v)) return 0;

    const char *p = utf8;
    int32_t width_q4 = 0;
    uint32_t prev_gid = 0u;
    bool has_prev = false;
    uint32_t cp;
    while ((cp = owwm_next_utf8(&p)) != 0u) {
        uint32_t gid = 0u;
        if (!owwm_suf_lookup(&v, cp, &gid)) gid = 0u;
        if (has_prev) {
            int16_t kv = owwm_suf_kern(&v, prev_gid, gid);
            width_q4 += (int32_t)(((int64_t)kv * style->size_px_q4) / (int64_t)v.upem);
        }
        width_q4 += owwm_draw_suf_glyph(NULL, NULL, &v, gid, 0, 0, style, 0u);
        prev_gid = gid;
        has_prev = true;
    }
    return width_q4;
}

void owwm64_draw_text_suf(owwm_surface_t *dst, const owwm_rect_t *clip,
                          const owwm_font_set_t *fonts, const char *utf8,
                          int32_t x_q4, int32_t baseline_y_q4,
                          const owwm_text_style_t *style, uint32_t rgb)
{
    if (!owwm_surface_valid(dst) || !fonts || !utf8 || !style || style->size_px_q4 <= 0) return;
    owwm_suf_view_t v;
    if (!owwm_suf_select_face(fonts, style->italic, &v)) return;

    const char *p = utf8;
    int32_t pen_x = x_q4;
    uint32_t prev_gid = 0u;
    bool has_prev = false;
    uint32_t cp;
    while ((cp = owwm_next_utf8(&p)) != 0u) {
        uint32_t gid = 0u;
        if (!owwm_suf_lookup(&v, cp, &gid)) gid = 0u;
        if (has_prev) {
            int16_t kv = owwm_suf_kern(&v, prev_gid, gid);
            pen_x += (int32_t)(((int64_t)kv * style->size_px_q4) / (int64_t)v.upem);
        }
        pen_x += owwm_draw_suf_glyph(dst, clip, &v, gid, pen_x, baseline_y_q4, style, rgb);
        prev_gid = gid;
        has_prev = true;
    }
}

/* ── Anti-Aliased Vector Chrome Primitives ────────────────────── */

static uint64_t owwm_dist2_seg(int32_t px, int32_t py,
                               int32_t ax, int32_t ay, int32_t bx, int32_t by)
{
    int64_t abx = (int64_t)(bx - ax), aby = (int64_t)(by - ay);
    int64_t apx = (int64_t)(px - ax), apy = (int64_t)(py - ay);
    int64_t ab2 = abx * abx + aby * aby;
    int64_t cx, cy;
    if (ab2 <= 0) { cx = (int64_t)ax; cy = (int64_t)ay; }
    else {
        int64_t num = apx * abx + apy * aby;
        if (num <= 0)        { cx = (int64_t)ax; cy = (int64_t)ay; }
        else if (num >= ab2) { cx = (int64_t)bx; cy = (int64_t)by; }
        else { cx = (int64_t)ax + (abx * num) / ab2; cy = (int64_t)ay + (aby * num) / ab2; }
    }
    int64_t dx = (int64_t)px - cx, dy = (int64_t)py - cy;
    return (uint64_t)(dx * dx + dy * dy);
}

static void owwm_draw_aa_line_q4(owwm_surface_t *dst, const owwm_rect_t *clip,
                                 int32_t ax_q4, int32_t ay_q4,
                                 int32_t bx_q4, int32_t by_q4,
                                 int32_t width_q4, uint32_t rgb)
{
    int32_t cx0, cy0, cx1, cy1;
    int32_t hr = width_q4 / 2, pad = hr + 16;
    owwm_effective_clip(dst, clip, &cx0, &cy0, &cx1, &cy1);
    int32_t x0 = owwm_max32(cx0, (owwm_min32(ax_q4, bx_q4) - pad) >> 4);
    int32_t y0 = owwm_max32(cy0, (owwm_min32(ay_q4, by_q4) - pad) >> 4);
    int32_t x1 = owwm_min32(cx1, ((owwm_max32(ax_q4, bx_q4) + pad) >> 4) + 1);
    int32_t y1 = owwm_min32(cy1, ((owwm_max32(ay_q4, by_q4) + pad) >> 4) + 1);
    for (int32_t y = y0; y < y1; ++y) {
        int32_t py = y * 16 + 8;
        for (int32_t x = x0; x < x1; ++x) {
            int32_t px = x * 16 + 8;
            int32_t d = (int32_t)owwm_isqrt64(owwm_dist2_seg(px, py, ax_q4, ay_q4, bx_q4, by_q4));
            uint32_t a = owwm_sdf_alpha(d - hr);
            if (a > 0u) owwm_blend_px(dst, x, y, rgb, a);
        }
    }
}

static void owwm_draw_aa_circle_q4(owwm_surface_t *dst, const owwm_rect_t *clip,
                                   int32_t ccx_q4, int32_t ccy_q4,
                                   int32_t r_q4, int32_t stroke_q4,
                                   bool filled, uint32_t rgb)
{
    int32_t cx0, cy0, cx1, cy1;
    int32_t hs = stroke_q4 / 2, pad = r_q4 + hs + 16;
    owwm_effective_clip(dst, clip, &cx0, &cy0, &cx1, &cy1);
    int32_t x0 = owwm_max32(cx0, (ccx_q4 - pad) >> 4);
    int32_t y0 = owwm_max32(cy0, (ccy_q4 - pad) >> 4);
    int32_t x1 = owwm_min32(cx1, ((ccx_q4 + pad) >> 4) + 1);
    int32_t y1 = owwm_min32(cy1, ((ccy_q4 + pad) >> 4) + 1);
    for (int32_t y = y0; y < y1; ++y) {
        int32_t py = y * 16 + 8;
        int64_t dy = (int64_t)(py - ccy_q4);
        for (int32_t x = x0; x < x1; ++x) {
            int32_t px = x * 16 + 8;
            int64_t dx = (int64_t)(px - ccx_q4);
            int32_t d = (int32_t)owwm_isqrt64((uint64_t)(dx * dx + dy * dy));
            int32_t sd = filled ? (d - r_q4) : (owwm_abs32(d - r_q4) - hs);
            uint32_t a = owwm_sdf_alpha(sd);
            if (a > 0u) owwm_blend_px(dst, x, y, rgb, a);
        }
    }
}

static void owwm_draw_aa_rrect_outline(owwm_surface_t *dst, const owwm_rect_t *clip,
                                       int32_t x_q4, int32_t y_q4,
                                       int32_t w_q4, int32_t h_q4,
                                       int32_t r_q4, int32_t stroke_q4,
                                       uint32_t fill_rgb, uint32_t border_rgb,
                                       uint8_t fill_a, uint8_t border_a)
{
    int32_t cx0, cy0, cx1, cy1;
    owwm_effective_clip(dst, clip, &cx0, &cy0, &cx1, &cy1);
    int32_t x0 = owwm_max32(cx0, (x_q4 - 16) >> 4);
    int32_t y0 = owwm_max32(cy0, (y_q4 - 16) >> 4);
    int32_t x1 = owwm_min32(cx1, ((x_q4 + w_q4 + 16) >> 4) + 1);
    int32_t y1 = owwm_min32(cy1, ((y_q4 + h_q4 + 16) >> 4) + 1);
    int32_t hx = w_q4 / 2, hy = h_q4 / 2;
    int32_t mx = x_q4 + hx, my = y_q4 + hy;

    for (int32_t y = y0; y < y1; ++y) {
        int32_t py = y * 16 + 8;
        for (int32_t x = x0; x < x1; ++x) {
            int32_t px = x * 16 + 8;
            int32_t sd = owwm_sd_rrect_q4(px, py, mx, my, hx, hy, r_q4);
            uint32_t outer_a = owwm_sdf_alpha(sd);
            if (outer_a == 0u) continue;
            uint32_t inner_a = owwm_sdf_alpha(sd + stroke_q4);
            if (inner_a >= 255u) {
                owwm_blend_px(dst, x, y, fill_rgb, fill_a);
            } else {
                uint32_t ba = ((uint32_t)border_a * outer_a) / 255u;
                uint32_t rgb = owwm_lerp_rgb(border_rgb, fill_rgb,
                                             (int32_t)((inner_a * 256u) / 255u));
                uint32_t a = (inner_a * (uint32_t)fill_a + (255u - inner_a) * ba) / 255u;
                owwm_blend_px(dst, x, y, rgb, a);
            }
        }
    }
}

static void owwm_draw_window_icon(owwm_surface_t *dst, const owwm_rect_t *clip,
                                  int32_t ix, int32_t iy, int32_t iw, int32_t ih,
                                  bool focused, const owwm_theme_t *t)
{
    uint32_t top_c = focused ? t->active_icon_top       : t->inactive_icon_top;
    uint32_t lt_c  = focused ? t->active_icon_left_top  : t->inactive_icon_left_top;
    uint32_t lb_c  = focused ? t->active_icon_left_bot  : t->inactive_icon_left_bot;
    uint32_t rt_c  = focused ? t->active_icon_right_top : t->inactive_icon_right_top;
    uint32_t rb_c  = focused ? t->active_icon_right_bot : t->inactive_icon_right_bot;

    int32_t cx0, cy0, cx1, cy1;
    owwm_effective_clip(dst, clip, &cx0, &cy0, &cx1, &cy1);
    int32_t x0 = owwm_max32(cx0, ix - 1), y0 = owwm_max32(cy0, iy - 1);
    int32_t x1 = owwm_min32(cx1, ix + iw + 1), y1 = owwm_min32(cy1, iy + ih + 1);
    int32_t hx = (iw * 16) / 2, hy = (ih * 16) / 2;
    int32_t mx = ix * 16 + hx, my = iy * 16 + hy;
    int32_t top_bar_h = owwm_max32(2, ih / 4), mid_x = ix + iw / 2;

    for (int32_t y = y0; y < y1; ++y) {
        int32_t py = y * 16 + 8, ry = y - iy;
        int32_t v_t = (ih > top_bar_h) ? ((ry - top_bar_h) * 256) / (ih - top_bar_h) : 0;
        for (int32_t x = x0; x < x1; ++x) {
            int32_t px = x * 16 + 8;
            int32_t sd = owwm_sd_rrect_q4(px, py, mx, my, hx, hy, 24);
            uint32_t a = owwm_sdf_alpha(sd);
            if (a == 0u) continue;
            uint32_t rgb = (ry < top_bar_h) ? top_c :
                           (x < mid_x)      ? owwm_lerp_rgb(lt_c, lb_c, v_t) :
                                              owwm_lerp_rgb(rt_c, rb_c, v_t);
            if (sd > -12) rgb = owwm_lerp_rgb(rgb, top_c, 96);
            owwm_blend_px(dst, x, y, rgb, a);
        }
    }
}

static void owwm_draw_caption_buttons(owwm_surface_t *dst, const owwm_rect_t *clip,
                                      const owwm_window_t *win,
                                      const owwm_frame_metrics_t *m,
                                      const owwm_theme_t *t)
{
    bool foc = win->is_focused;
    uint32_t c_min   = foc ? t->active_btn_min   : t->inactive_btn_min;
    uint32_t c_max   = foc ? t->active_btn_max   : t->inactive_btn_max;
    uint32_t c_close = foc ? t->active_btn_close : t->inactive_btn_close;

    int32_t tbh = owwm64_window_titlebar_h(win, m);
    int32_t cy_q4 = (win->bounds.y + tbh / 2) * 16;
    int32_t hs_q4 = (win->type == OWWM_WIN_UTILITY) ? (m->glyph_half_size * 14)
                                                    : (m->glyph_half_size * 16 + 4);
    owwm_rect_t br;

    if (owwm64_get_button_rect(win, m, OWWM_CHROME_MINIMIZE, &br)) {
        int32_t cx = (br.x + br.width / 2) * 16;
        owwm_draw_aa_line_q4(dst, clip, cx - hs_q4, cy_q4, cx + hs_q4, cy_q4, 16, c_min);
    }
    if (owwm64_get_button_rect(win, m, OWWM_CHROME_MAXIMIZE, &br)) {
        int32_t cx = (br.x + br.width / 2) * 16;
        if (win->is_maximized) {
            /* Crisp pixel-aligned restore (multiple-window) icon */
            int32_t cx_px = br.x + br.width / 2;
            int32_t cy_px = win->bounds.y + tbh / 2;
            int32_t fx0 = (cx_px - 4) * 16 + 8;
            int32_t fy0 = (cy_px - 2) * 16 + 8;
            int32_t fx1 = (cx_px + 2) * 16 + 8;
            int32_t fy1 = (cy_px + 4) * 16 + 8;
            int32_t bx0 = (cx_px - 2) * 16 + 8;
            int32_t by0 = (cy_px - 4) * 16 + 8;
            int32_t bx1 = (cx_px + 4) * 16 + 8;
            int32_t by1 = (cy_px + 2) * 16 + 8;
            /* Back square (visible top + right L-bracket) */
            owwm_draw_aa_line_q4(dst, clip, bx0, by0, bx1, by0, 14, c_max);
            owwm_draw_aa_line_q4(dst, clip, bx1, by0, bx1, by1, 14, c_max);
            owwm_draw_aa_line_q4(dst, clip, bx0, by0, bx0, fy0, 14, c_max);
            owwm_draw_aa_line_q4(dst, clip, fx1, by1, bx1, by1, 14, c_max);
            /* Front square */
            owwm_draw_aa_line_q4(dst, clip, fx0, fy0, fx1, fy0, 14, c_max);
            owwm_draw_aa_line_q4(dst, clip, fx0, fy1, fx1, fy1, 14, c_max);
            owwm_draw_aa_line_q4(dst, clip, fx0, fy0, fx0, fy1, 14, c_max);
            owwm_draw_aa_line_q4(dst, clip, fx1, fy0, fx1, fy1, 14, c_max);
        } else {
            /* Maximize icon: single hollow square */
            owwm_draw_aa_line_q4(dst, clip, cx - hs_q4, cy_q4 - hs_q4, cx + hs_q4, cy_q4 - hs_q4, 15, c_max);
            owwm_draw_aa_line_q4(dst, clip, cx - hs_q4, cy_q4 + hs_q4, cx + hs_q4, cy_q4 + hs_q4, 15, c_max);
            owwm_draw_aa_line_q4(dst, clip, cx - hs_q4, cy_q4 - hs_q4, cx - hs_q4, cy_q4 + hs_q4, 15, c_max);
            owwm_draw_aa_line_q4(dst, clip, cx + hs_q4, cy_q4 - hs_q4, cx + hs_q4, cy_q4 + hs_q4, 15, c_max);
        }
    }
    if (owwm64_get_button_rect(win, m, OWWM_CHROME_CLOSE, &br)) {
        int32_t cx = (br.x + br.width / 2) * 16;
        int32_t xs = hs_q4 - 4;
        owwm_draw_aa_line_q4(dst, clip, cx - xs, cy_q4 - xs, cx + xs, cy_q4 + xs, 16, c_close);
        owwm_draw_aa_line_q4(dst, clip, cx + xs, cy_q4 - xs, cx - xs, cy_q4 + xs, 16, c_close);
    }
}

static void owwm_draw_state_content(owwm_surface_t *dst, const owwm_rect_t *clip,
                                    const owwm_window_t *win,
                                    const owwm_frame_metrics_t *m,
                                    const owwm_theme_t *t,
                                    const owwm_font_set_t *fonts)
{
    bool foc = win->is_focused;
    owwm_rect_t cr;
    if (!owwm64_get_client_rect(win, m, &cr)) return;

    int32_t mid_x_q4 = (win->bounds.x + win->bounds.width / 2) * 16;
    int32_t base_cy  = cr.y + cr.height / 2;

    uint32_t h_fg   = foc ? t->active_heading_fg  : t->inactive_heading_fg;
    uint32_t sub_fg = foc ? t->active_subtitle_fg : t->inactive_subtitle_fg;
    uint32_t p_bg   = foc ? t->active_pill_bg     : t->inactive_pill_bg;
    uint32_t p_bdr  = foc ? t->active_pill_border : t->inactive_pill_border;
    uint32_t p_dot  = foc ? t->active_pill_dot    : t->inactive_pill_dot;
    uint32_t p_fg   = foc ? t->active_pill_fg     : t->inactive_pill_fg;

    if (win->heading[0] != '\0') {
        owwm_text_style_t st = { 312, foc ? 460 : 400, 1600, false };
        int32_t hw_q4 = owwm64_measure_text_suf(fonts, win->heading, &st);
        owwm64_draw_text_suf(dst, clip, fonts, win->heading,
                             mid_x_q4 - hw_q4 / 2, (base_cy - 13) * 16, &st, h_fg);
    }
    if (win->subtitle[0] != '\0') {
        owwm_text_style_t st = { 152, 400, 1600, false };
        int32_t sw_q4 = owwm64_measure_text_suf(fonts, win->subtitle, &st);
        owwm64_draw_text_suf(dst, clip, fonts, win->subtitle,
                             mid_x_q4 - sw_q4 / 2, (base_cy + 5) * 16, &st, sub_fg);
    }
    if (win->badge[0] != '\0') {
        owwm_text_style_t st = { 148, foc ? 520 : 450, 1600, false };
        int32_t btw_q4  = owwm64_measure_text_suf(fonts, win->badge, &st);
        int32_t dot_d   = 72, gap_q4 = 52, pad_x = 112, pill_h = 248;
        int32_t pill_w  = dot_d + gap_q4 + btw_q4 + pad_x * 2;
        int32_t pill_cy = (base_cy + 25) * 16;
        int32_t pill_x  = mid_x_q4 - pill_w / 2;
        int32_t pill_y  = pill_cy - pill_h / 2;

        owwm_draw_aa_rrect_outline(dst, clip, pill_x, pill_y, pill_w, pill_h,
                                   pill_h / 2, 14, p_bg, p_bdr, 255u, 255u);
        owwm_draw_aa_circle_q4(dst, clip, pill_x + pad_x + dot_d / 2, pill_cy,
                               34, 13, foc, p_dot);
        owwm64_draw_text_suf(dst, clip, fonts, win->badge,
                             pill_x + pad_x + dot_d + gap_q4,
                             pill_cy + (st.size_px_q4 * 36) / 100 - 4, &st, p_fg);
    }
}

/* Blit caller-owned client ARGB32 surface into the window client rect,
 * rounded-clipped to the window body. */
static void owwm_blit_client_surface(owwm_surface_t *dst, const owwm_rect_t *clip,
                                     const owwm_window_t *win,
                                     const owwm_frame_metrics_t *m,
                                     int32_t r_tl, int32_t r_tr,
                                     int32_t r_br, int32_t r_bl)
{
    if (!owwm_surface_valid(&win->client_surface)) return;
    owwm_rect_t cr;
    if (!owwm64_get_client_rect(win, m, &cr)) return;

    int32_t cx0, cy0, cx1, cy1;
    owwm_effective_clip(dst, clip, &cx0, &cy0, &cx1, &cy1);
    int32_t x0 = owwm_max32(cx0, cr.x);
    int32_t y0 = owwm_max32(cy0, cr.y);
    int32_t x1 = owwm_min32(cx1, owwm_min32(cr.x + cr.width,
                                            cr.x + win->client_surface.width));
    int32_t y1 = owwm_min32(cy1, owwm_min32(cr.y + cr.height,
                                            cr.y + win->client_surface.height));
    if (x0 >= x1 || y0 >= y1) return;

    int32_t hx_q4 = (win->bounds.width * 16) / 2;
    int32_t hy_q4 = (win->bounds.height * 16) / 2;
    int32_t mx_q4 = win->bounds.x * 16 + hx_q4;
    int32_t my_q4 = win->bounds.y * 16 + hy_q4;
    int32_t inset = (win->is_focused ? m->border_width_q4 : m->inactive_border_q4) - 4;

    for (int32_t y = y0; y < y1; ++y) {
        int32_t sy = y - cr.y;
        const uint32_t *src_row =
            &win->client_surface.pixels[(size_t)sy * (size_t)win->client_surface.pitch_pixels];
        int32_t py_q4 = y * 16 + 8;
        for (int32_t x = x0; x < x1; ++x) {
            int32_t sx = x - cr.x;
            uint32_t sp = src_row[sx];
            uint32_t sa = (sp >> 24) & 0xFFu;
            if (sa == 0u) continue;
            int32_t px_q4 = x * 16 + 8;
            int32_t sd = owwm_sd_rrect4_q4(px_q4, py_q4, mx_q4, my_q4,
                                           hx_q4, hy_q4, r_tl, r_tr, r_br, r_bl) + inset;
            if (sd >= 8) continue;
            uint32_t ma = owwm_sdf_alpha(sd);
            owwm_blend_px(dst, x, y, sp & 0x00FFFFFFu, (sa * ma) / 255u);
        }
    }
}

/* Crisp anti-aliased arrow cursor drawn by the compositor. */
static void owwm_draw_cursor(owwm_surface_t *dst, const owwm_rect_t *clip,
                             int32_t cx, int32_t cy)
{
    int32_t xq = cx * 16, yq = cy * 16;
    owwm_draw_aa_line_q4(dst, clip, xq, yq, xq, yq + 192, 34, 0x00FFFFFFu);
    owwm_draw_aa_line_q4(dst, clip, xq, yq, xq + 136, yq + 136, 34, 0x00FFFFFFu);
    owwm_draw_aa_line_q4(dst, clip, xq, yq + 192, xq + 48, yq + 148, 34, 0x00FFFFFFu);
    owwm_draw_aa_line_q4(dst, clip, xq + 48, yq + 148, xq + 136, yq + 136, 34, 0x00FFFFFFu);
    owwm_draw_aa_line_q4(dst, clip, xq, yq, xq, yq + 192, 16, 0x00181C22u);
    owwm_draw_aa_line_q4(dst, clip, xq, yq, xq + 136, yq + 136, 16, 0x00181C22u);
    owwm_draw_aa_line_q4(dst, clip, xq, yq + 192, xq + 48, yq + 148, 16, 0x00181C22u);
    owwm_draw_aa_line_q4(dst, clip, xq + 48, yq + 148, xq + 136, yq + 136, 16, 0x00181C22u);
}

/* ── Window & Desktop Compositor ──────────────────────────────── */

static void owwm_render_window_ex(owwm_surface_t *dst, const owwm_window_t *win,
                                  const owwm_frame_metrics_t *m,
                                  const owwm_theme_t *theme,
                                  const owwm_font_set_t *fonts,
                                  const owwm_desktop_t *desk,
                                  const owwm_rect_t *clip)
{
    if (!owwm_surface_valid(dst) || !win || !m || !theme) return;
    if (!win->is_visible || win->is_minimized) return;
    if (win->bounds.width <= 0 || win->bounds.height <= 0) return;

    bool foc = win->is_focused;
    int32_t wx = win->bounds.x, wy = win->bounds.y;
    int32_t ww = win->bounds.width, wh = win->bounds.height;
    int32_t tbh = owwm64_window_titlebar_h(win, m);

    int32_t cx0, cy0, cx1, cy1;
    owwm_effective_clip(dst, clip, &cx0, &cy0, &cx1, &cy1);

    int32_t r_tl, r_tr, r_br, r_bl;
    owwm_window_corner_radii(win, m, desk, &r_tl, &r_tr, &r_br, &r_bl);
    int32_t hx_q4 = (ww * 16) / 2;
    int32_t hy_q4 = (wh * 16) / 2;
    int32_t mx_q4 = wx * 16 + hx_q4;
    int32_t my_q4 = wy * 16 + hy_q4;

    /* 1. Analytical rounded-box drop shadow */
    if (!win->is_maximized) {
        int32_t s_dy   = foc ? m->active_shadow_dy    : m->inactive_shadow_dy;
        int32_t s_blur = foc ? m->active_shadow_blur  : m->inactive_shadow_blur;
        uint8_t s_a    = foc ? theme->active_shadow_alpha : theme->inactive_shadow_alpha;
        if (win->type == OWWM_WIN_POPUP) { s_dy = 5; s_blur = 12; s_a = 0x3Eu; }
        int32_t spread = s_blur * 2;
        int32_t sx0 = owwm_max32(cx0, wx - spread);
        int32_t sy0 = owwm_max32(cy0, wy + s_dy - spread);
        int32_t sx1 = owwm_min32(cx1, wx + ww + spread);
        int32_t sy1 = owwm_min32(cy1, wy + wh + s_dy + spread);
        int32_t smy_q4 = my_q4 + s_dy * 16;

        for (int32_t y = sy0; y < sy1; ++y) {
            int32_t py = y * 16 + 8;
            for (int32_t x = sx0; x < sx1; ++x) {
                int32_t px = x * 16 + 8;
                if (x >= wx + m->corner_radius && x < wx + ww - m->corner_radius &&
                    y >= wy + m->corner_radius && y < wy + wh - m->corner_radius) {
                    x = wx + ww - m->corner_radius - 1;
                    continue;
                }
                int32_t sd = owwm_sd_rrect4_q4(px, py, mx_q4, smy_q4,
                                               hx_q4, hy_q4, r_tl, r_tr, r_br, r_bl);
                uint32_t sa = owwm_shadow_falloff(sd, s_blur, s_a);
                if (sa > 0u) owwm_blend_px(dst, x, y, 0x00181C22u, sa);
            }
        }
    }

    /* 2. Rounded window body + titlebar tint + border + active inner glow */
    int32_t bw_q4 = (win->type == OWWM_WIN_POPUP) ? 16 :
                    foc ? m->border_width_q4 : m->inactive_border_q4;
    uint32_t title_bg  = foc ? theme->active_title_bg  : theme->inactive_title_bg;
    uint32_t client_bg = (win->type == OWWM_WIN_POPUP) ? 0x00FFFFFFu :
                         foc ? theme->active_client_bg : theme->inactive_client_bg;

    int32_t bx0 = owwm_max32(cx0, wx - 1), by0 = owwm_max32(cy0, wy - 1);
    int32_t bx1 = owwm_min32(cx1, wx + ww + 1), by1 = owwm_min32(cy1, wy + wh + 1);

    for (int32_t y = by0; y < by1; ++y) {
        int32_t py = y * 16 + 8, ry = y - wy;
        uint32_t body_rgb;
        if (tbh <= 0) {
            body_rgb = client_bg;
        } else if (ry < tbh - 1) {
            body_rgb = title_bg;
        } else if (ry <= tbh + 2) {
            int32_t ft = ((ry - (tbh - 2)) * 256) / 5;
            body_rgb = owwm_lerp_rgb(title_bg, client_bg, ft);
        } else {
            body_rgb = client_bg;
        }

        uint32_t bdr_rgb = (win->type == OWWM_WIN_POPUP) ? 0x00D0D5DCu :
            foc ? owwm_lerp_rgb(theme->active_border_top, theme->active_border_bot,
                                (wh > 1) ? (owwm_clamp32(ry, 0, wh) * 256) / wh : 0)
                : theme->inactive_border;

        for (int32_t x = bx0; x < bx1; ++x) {
            int32_t px = x * 16 + 8;
            int32_t sd = owwm_sd_rrect4_q4(px, py, mx_q4, my_q4,
                                           hx_q4, hy_q4, r_tl, r_tr, r_br, r_bl);
            uint32_t outer_a = owwm_sdf_alpha(sd);
            if (outer_a == 0u) continue;
            uint32_t inner_a = owwm_sdf_alpha(sd + bw_q4);
            if (inner_a >= 255u) {
                uint32_t fill = body_rgb;
                if (foc && win->type != OWWM_WIN_POPUP && sd > -(bw_q4 + 20)) {
                    fill = owwm_lerp_rgb(theme->active_inner_glow, body_rgb, 90);
                }
                owwm_blend_px(dst, x, y, fill, 255u);
            } else {
                uint32_t rgb = owwm_lerp_rgb(bdr_rgb, body_rgb,
                                             (int32_t)((inner_a * 256u) / 255u));
                owwm_blend_px(dst, x, y, rgb, outer_a);
            }
        }
    }

    /* 3. Per-window client ARGB32 backing surface (compositor payload) */
    owwm_blit_client_surface(dst, clip, win, m, r_tl, r_tr, r_br, r_bl);

    /* 4. Titlebar chrome: icon, title caption, caption controls */
    if (tbh > 0) {
        owwm_rect_t tb, eff_tb;
        if (owwm64_get_titlebar_rect(win, m, &tb)) {
            eff_tb.x = owwm_max32(cx0, tb.x);
            eff_tb.y = owwm_max32(cy0, tb.y);
            eff_tb.width  = owwm_min32(cx1, tb.x + tb.width)  - eff_tb.x;
            eff_tb.height = owwm_min32(cy1, tb.y + tb.height) - eff_tb.y;
            if (eff_tb.width > 0 && eff_tb.height > 0) {
                int32_t title_x = wx + 10;
                if (win->type != OWWM_WIN_UTILITY) {
                    int32_t icon_y = wy + (tbh - m->icon_height) / 2;
                    owwm_draw_window_icon(dst, &eff_tb, wx + m->icon_x_pad, icon_y,
                                          m->icon_width, m->icon_height, foc, theme);
                    title_x = wx + m->title_x_pad;
                }
                uint32_t title_fg = foc ? theme->active_title_fg : theme->inactive_title_fg;
                owwm_text_style_t title_st = {
                    (win->type == OWWM_WIN_UTILITY) ? 152 : 172,
                    foc ? 520 : 400, 1600, false
                };
                int32_t base_y_q4 = (wy + tbh / 2) * 16 + (title_st.size_px_q4 * 36) / 100;
                owwm_rect_t title_clip = eff_tb;
                int32_t max_text_x = wx + ww - m->btn_right_pad - m->btn_hit_width;
                owwm_rect_t br;
                if (owwm64_get_button_rect(win, m, OWWM_CHROME_MINIMIZE, &br)) {
                    max_text_x = br.x - 4;
                } else if (owwm64_get_button_rect(win, m, OWWM_CHROME_MAXIMIZE, &br)) {
                    max_text_x = br.x - 4;
                } else if (owwm64_get_button_rect(win, m, OWWM_CHROME_CLOSE, &br)) {
                    max_text_x = br.x - 4;
                }
                if (title_clip.x + title_clip.width > max_text_x) {
                    title_clip.width = max_text_x - title_clip.x;
                }
                if (title_clip.width > 0) {
                    owwm64_draw_text_suf(dst, &title_clip, fonts, win->title,
                                         title_x * 16, base_y_q4, &title_st, title_fg);
                }
                owwm_draw_caption_buttons(dst, &eff_tb, win, m, theme);
            }
        }
    }

    /* 5. Optional centered state label, subtitle & pill badge */
    if (win->flags & OWWM_WIN_FLAG_SHOW_STATE) {
        owwm_rect_t cr, eff_cr;
        if (owwm64_get_client_rect(win, m, &cr)) {
            eff_cr.x = owwm_max32(cx0, cr.x);
            eff_cr.y = owwm_max32(cy0, cr.y);
            eff_cr.width  = owwm_min32(cx1, cr.x + cr.width)  - eff_cr.x;
            eff_cr.height = owwm_min32(cy1, cr.y + cr.height) - eff_cr.y;
            if (eff_cr.width > 0 && eff_cr.height > 0) {
                owwm_draw_state_content(dst, &eff_cr, win, m, theme, fonts);
            }
        }
    }
}

void owwm64_render_window(owwm_surface_t *dst, const owwm_window_t *win,
                          const owwm_frame_metrics_t *m,
                          const owwm_theme_t *theme,
                          const owwm_font_set_t *fonts,
                          const owwm_rect_t *clip)
{
    owwm_render_window_ex(dst, win, m, theme, fonts, NULL, clip);
}

void owwm64_render_desktop(owwm_surface_t *dst, const owwm_desktop_t *desk,
                           const owwm_rect_t *clip)
{
    if (!owwm_surface_valid(dst) || !desk) return;

    int32_t x0, y0, x1, y1;
    owwm_effective_clip(dst, clip, &x0, &y0, &x1, &y1);
    uint32_t bg = 0xFF000000u | (desk->theme.desktop_bg & 0x00FFFFFFu);
    for (int32_t y = y0; y < y1; ++y) {
        uint32_t *row = &dst->pixels[(size_t)y * (size_t)dst->pitch_pixels];
        for (int32_t x = x0; x < x1; ++x) row[x] = bg;
    }

    /* Draw translucent snap-preview ghost behind the dragged/floating windows
     * (so dialogs, popups, and the active dragged window stay crisp on top). */
    bool snap_drawn = false;
    bool have_snap = (desk->snap_preview != OWWM_SNAP_NONE &&
                      desk->snap_preview_rect.width > 0 &&
                      desk->snap_preview_rect.height > 0);

    for (uint32_t zi = 0u; zi < desk->z_count; ++zi) {
        uint32_t wid = desk->z_order[zi];
        int32_t slot = owwm_find_slot(desk, wid);
        if (slot < 0) continue;
        const owwm_window_t *w = &desk->windows[slot];
        if (have_snap && !snap_drawn &&
            (wid == desk->drag_window_id || owwm_layer_rank(w) > 0)) {
            const owwm_rect_t *sr = &desk->snap_preview_rect;
            owwm_draw_aa_rrect_outline(dst, clip,
                                       (sr->x + 6) * 16, (sr->y + 6) * 16,
                                       (sr->width - 12) * 16, (sr->height - 12) * 16,
                                       128, 32,
                                       desk->theme.snap_fill_rgb,
                                       desk->theme.snap_border_rgb,
                                       desk->theme.snap_fill_alpha,
                                       desk->theme.snap_border_alpha);
            snap_drawn = true;
        }
        owwm_render_window_ex(dst, w, &desk->metrics, &desk->theme,
                              &desk->fonts, desk, clip);
    }

    if (have_snap && !snap_drawn) {
        const owwm_rect_t *sr = &desk->snap_preview_rect;
        owwm_draw_aa_rrect_outline(dst, clip,
                                   (sr->x + 6) * 16, (sr->y + 6) * 16,
                                   (sr->width - 12) * 16, (sr->height - 12) * 16,
                                   128, 32,
                                   desk->theme.snap_fill_rgb,
                                   desk->theme.snap_border_rgb,
                                   desk->theme.snap_fill_alpha,
                                   desk->theme.snap_border_alpha);
    }

    /* Software cursor */
    if (desk->cursor_visible) {
        owwm_draw_cursor(dst, clip, desk->cursor_x, desk->cursor_y);
    }
}

uint32_t owwm64_compose_frame(owwm_surface_t *dst, owwm_desktop_t *desk)
{
    if (!owwm_surface_valid(dst) || !desk) return 0u;

    if (desk->full_damage) {
        owwm64_render_desktop(dst, desk, NULL);
        desk->full_damage = false;
        desk->damage_count = 0u;
        desk->frame_count++;
        owwm_push_event(desk, OWWM_EV_FRAME, 0u, (int32_t)desk->frame_count, 1);
        return 1u;
    }

    uint32_t n = desk->damage_count;
    if (n == 0u) return 0u;

    for (uint32_t i = 0u; i < n; ++i) {
        owwm64_render_desktop(dst, desk, &desk->damage[i]);
    }
    desk->damage_count = 0u;
    desk->frame_count++;
    owwm_push_event(desk, OWWM_EV_FRAME, 0u, (int32_t)desk->frame_count, (int32_t)n);
    return n;
}
