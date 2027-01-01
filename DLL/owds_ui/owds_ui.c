/*
 * owds_ui.c - OWdev Desktop Suite Portable UI Controls Implementation
 *
 * C99 freestanding. Zero dynamic heap allocation. Zero floating point.
 */

#include "owds_ui.h"
#include "ow_distro.h"

/* ── Integer Math & Blending Helpers ──────────────────────────── */

static uint32_t ui_isqrt64(uint64_t n)
{
    uint64_t res = 0u;
    uint64_t bit = (uint64_t)1u << 62;
    while (bit > n) bit >>= 2;
    while (bit != 0u) {
        if (n >= res + bit) { n -= res + bit; res = (res >> 1) + bit; }
        else                { res >>= 1; }
        bit >>= 2;
    }
    return (uint32_t)res;
}

static int32_t ui_abs(int32_t v) { return (v < 0) ? -v : v; }
static int32_t ui_min(int32_t a, int32_t b) { return (a < b) ? a : b; }
static int32_t ui_max(int32_t a, int32_t b) { return (a > b) ? a : b; }
static int32_t ui_clamp(int32_t v, int32_t lo, int32_t hi)
{
    return (v < lo) ? lo : (v > hi) ? hi : v;
}

static uint32_t ui_lerp_rgb(uint32_t c0, uint32_t c1, int32_t t)
{
    if (t <= 0) return c0;
    if (t >= 256) return c1;
    uint32_t it = (uint32_t)(256 - t), ut = (uint32_t)t;
    uint32_t r = (((c0 >> 16) & 0xFFu) * it + ((c1 >> 16) & 0xFFu) * ut) >> 8;
    uint32_t g = (((c0 >>  8) & 0xFFu) * it + ((c1 >>  8) & 0xFFu) * ut) >> 8;
    uint32_t b = (( c0        & 0xFFu) * it + ( c1        & 0xFFu) * ut) >> 8;
    return (r << 16) | (g << 8) | b;
}

static void ui_blend_px(owwm_surface_t *dst, int32_t x, int32_t y,
                        uint32_t rgb, uint32_t alpha)
{
    if (alpha == 0u) return;
    uint32_t *p = &dst->pixels[(size_t)y * (size_t)dst->pitch_pixels + (size_t)x];
    if (alpha >= 255u) { *p = 0xFF000000u | (rgb & 0x00FFFFFFu); return; }
    uint32_t d = *p, inv = 255u - alpha;
    uint32_t r = ((((rgb >> 16) & 0xFFu) * alpha) + (((d >> 16) & 0xFFu) * inv) + 127u) / 255u;
    uint32_t g = ((((rgb >>  8) & 0xFFu) * alpha) + (((d >>  8) & 0xFFu) * inv) + 127u) / 255u;
    uint32_t b = ((( rgb        & 0xFFu) * alpha) + (( d        & 0xFFu) * inv) + 127u) / 255u;
    *p = 0xFF000000u | (r << 16) | (g << 8) | b;
}

static bool ui_ctx_ok(const owds_ui_ctx_t *ctx)
{
    return (ctx && ctx->dst && ctx->dst->pixels && ctx->theme &&
            ctx->dst->width > 0 && ctx->dst->height > 0 &&
            ctx->dst->pitch_pixels >= ctx->dst->width);
}

static void ui_clip(const owds_ui_ctx_t *ctx, int32_t *x0, int32_t *y0,
                    int32_t *x1, int32_t *y1)
{
    *x0 = 0; *y0 = 0; *x1 = ctx->dst->width; *y1 = ctx->dst->height;
    if (ctx->clip) {
        *x0 = ui_max(*x0, ctx->clip->x);
        *y0 = ui_max(*y0, ctx->clip->y);
        *x1 = ui_min(*x1, ctx->clip->x + ctx->clip->width);
        *y1 = ui_min(*y1, ctx->clip->y + ctx->clip->height);
    }
}

static int32_t ui_sd_rrect_q4(int32_t px, int32_t py, int32_t cx, int32_t cy,
                              int32_t hx, int32_t hy, int32_t r)
{
    int32_t dx = ui_abs(px - cx) - (hx - r);
    int32_t dy = ui_abs(py - cy) - (hy - r);
    int32_t ox = (dx > 0) ? dx : 0;
    int32_t oy = (dy > 0) ? dy : 0;
    int32_t inside = ui_min(ui_max(dx, dy), 0);
    uint64_t d2 = (uint64_t)(int64_t)ox * (uint64_t)(int64_t)ox +
                  (uint64_t)(int64_t)oy * (uint64_t)(int64_t)oy;
    return (int32_t)ui_isqrt64(d2) + inside - r;
}

static uint32_t ui_sdf_a(int32_t sd_q4)
{
    int32_t a = ((8 - sd_q4) * 255) / 16;
    return (a <= 0) ? 0u : (a >= 255) ? 255u : (uint32_t)a;
}

static void ui_rrect(const owds_ui_ctx_t *ctx, int32_t x_q4, int32_t y_q4,
                     int32_t w_q4, int32_t h_q4, int32_t r_q4,
                     int32_t stroke_q4, uint32_t fill_rgb, uint32_t border_rgb,
                     uint8_t fill_a, uint8_t border_a)
{
    int32_t cx0, cy0, cx1, cy1;
    ui_clip(ctx, &cx0, &cy0, &cx1, &cy1);
    int32_t x0 = ui_max(cx0, (x_q4 - 16) >> 4);
    int32_t y0 = ui_max(cy0, (y_q4 - 16) >> 4);
    int32_t x1 = ui_min(cx1, ((x_q4 + w_q4 + 16) >> 4) + 1);
    int32_t y1 = ui_min(cy1, ((y_q4 + h_q4 + 16) >> 4) + 1);
    int32_t hx = w_q4 / 2, hy = h_q4 / 2;
    int32_t mx = x_q4 + hx, my = y_q4 + hy;
    int32_t r = ui_min(r_q4, ui_min(hx, hy));

    for (int32_t y = y0; y < y1; ++y) {
        int32_t py = y * 16 + 8;
        for (int32_t x = x0; x < x1; ++x) {
            int32_t px = x * 16 + 8;
            int32_t sd = ui_sd_rrect_q4(px, py, mx, my, hx, hy, r);
            uint32_t oa = ui_sdf_a(sd);
            if (oa == 0u) continue;
            if (stroke_q4 <= 0) {
                ui_blend_px(ctx->dst, x, y, fill_rgb, (oa * fill_a) / 255u);
                continue;
            }
            uint32_t ia = ui_sdf_a(sd + stroke_q4);
            if (ia >= 255u) {
                ui_blend_px(ctx->dst, x, y, fill_rgb, fill_a);
            } else {
                uint32_t rgb = ui_lerp_rgb(border_rgb, fill_rgb,
                                           (int32_t)((ia * 256u) / 255u));
                uint32_t ba = ((uint32_t)border_a * oa) / 255u;
                uint32_t fa = ((uint32_t)fill_a * oa) / 255u;
                uint32_t a = (ia * fa + (255u - ia) * ba) / 255u;
                ui_blend_px(ctx->dst, x, y, rgb, a);
            }
        }
    }
}

static void ui_rrect_shadow(const owds_ui_ctx_t *ctx, int32_t x_q4, int32_t y_q4,
                            int32_t w_q4, int32_t h_q4, int32_t r_q4,
                            int32_t blur_px, int32_t dy_px, uint8_t peak_a)
{
    int32_t cx0, cy0, cx1, cy1;
    ui_clip(ctx, &cx0, &cy0, &cx1, &cy1);
    int32_t sp = blur_px * 16;
    int32_t x0 = ui_max(cx0, (x_q4 - sp) >> 4);
    int32_t y0 = ui_max(cy0, (y_q4 + dy_px * 16 - sp) >> 4);
    int32_t x1 = ui_min(cx1, ((x_q4 + w_q4 + sp) >> 4) + 1);
    int32_t y1 = ui_min(cy1, ((y_q4 + h_q4 + dy_px * 16 + sp) >> 4) + 1);
    int32_t hx = w_q4 / 2, hy = h_q4 / 2;
    int32_t mx = x_q4 + hx, my = y_q4 + hy + dy_px * 16;
    for (int32_t y = y0; y < y1; ++y) {
        int32_t py = y * 16 + 8;
        for (int32_t x = x0; x < x1; ++x) {
            int32_t px = x * 16 + 8;
            int32_t sd = ui_sd_rrect_q4(px, py, mx, my, hx, hy, r_q4);
            if (sd >= sp) continue;
            int32_t a = (sd <= 0) ? (int32_t)peak_a
                                  : ((sp - sd) * (sp - sd) * (int32_t)peak_a) / (sp * sp);
            if (a > 0) ui_blend_px(ctx->dst, x, y, 0x00181C22u, (uint32_t)a);
        }
    }
}

static uint64_t ui_dist2_seg(int32_t px, int32_t py,
                             int32_t ax, int32_t ay, int32_t bx, int32_t by)
{
    int64_t abx = bx - ax, aby = by - ay;
    int64_t apx = px - ax, apy = py - ay;
    int64_t ab2 = abx * abx + aby * aby;
    int64_t cx = ax, cy = ay;
    if (ab2 > 0) {
        int64_t num = apx * abx + apy * aby;
        if (num >= ab2) { cx = bx; cy = by; }
        else if (num > 0) { cx = ax + (abx * num) / ab2; cy = ay + (aby * num) / ab2; }
    }
    int64_t dx = px - cx, dy = py - cy;
    return (uint64_t)(dx * dx + dy * dy);
}

static void ui_line_q4(const owds_ui_ctx_t *ctx, int32_t ax, int32_t ay,
                       int32_t bx, int32_t by, int32_t w_q4, uint32_t rgb)
{
    int32_t cx0, cy0, cx1, cy1;
    ui_clip(ctx, &cx0, &cy0, &cx1, &cy1);
    int32_t hr = w_q4 / 2, pad = hr + 16;
    int32_t x0 = ui_max(cx0, (ui_min(ax, bx) - pad) >> 4);
    int32_t y0 = ui_max(cy0, (ui_min(ay, by) - pad) >> 4);
    int32_t x1 = ui_min(cx1, ((ui_max(ax, bx) + pad) >> 4) + 1);
    int32_t y1 = ui_min(cy1, ((ui_max(ay, by) + pad) >> 4) + 1);
    for (int32_t y = y0; y < y1; ++y) {
        int32_t py = y * 16 + 8;
        for (int32_t x = x0; x < x1; ++x) {
            int32_t px = x * 16 + 8;
            int32_t d = (int32_t)ui_isqrt64(ui_dist2_seg(px, py, ax, ay, bx, by));
            uint32_t a = ui_sdf_a(d - hr);
            if (a > 0u) ui_blend_px(ctx->dst, x, y, rgb, a);
        }
    }
}

static void ui_circle_q4(const owds_ui_ctx_t *ctx, int32_t cx, int32_t cy,
                         int32_t r_q4, int32_t stroke_q4, bool filled,
                         uint32_t fill_rgb, uint32_t border_rgb)
{
    int32_t cx0, cy0, cx1, cy1;
    ui_clip(ctx, &cx0, &cy0, &cx1, &cy1);
    int32_t pad = r_q4 + stroke_q4 + 16;
    int32_t x0 = ui_max(cx0, (cx - pad) >> 4);
    int32_t y0 = ui_max(cy0, (cy - pad) >> 4);
    int32_t x1 = ui_min(cx1, ((cx + pad) >> 4) + 1);
    int32_t y1 = ui_min(cy1, ((cy + pad) >> 4) + 1);
    for (int32_t y = y0; y < y1; ++y) {
        int32_t py = y * 16 + 8;
        int64_t dy = py - cy;
        for (int32_t x = x0; x < x1; ++x) {
            int32_t px = x * 16 + 8;
            int64_t dx = px - cx;
            int32_t d = (int32_t)ui_isqrt64((uint64_t)(dx * dx + dy * dy));
            if (filled && stroke_q4 <= 0) {
                uint32_t a = ui_sdf_a(d - r_q4);
                if (a > 0u) ui_blend_px(ctx->dst, x, y, fill_rgb, a);
            } else if (filled) {
                uint32_t oa = ui_sdf_a(d - r_q4);
                if (oa == 0u) continue;
                uint32_t ia = ui_sdf_a(d - (r_q4 - stroke_q4));
                uint32_t rgb = ui_lerp_rgb(border_rgb, fill_rgb,
                                           (int32_t)((ia * 256u) / 255u));
                ui_blend_px(ctx->dst, x, y, rgb, oa);
            } else {
                uint32_t a = ui_sdf_a(ui_abs(d - r_q4) - stroke_q4 / 2);
                if (a > 0u) ui_blend_px(ctx->dst, x, y, border_rgb, a);
            }
        }
    }
}

static uint32_t ui_resolve_accent(const owds_ui_theme_t *t, uint32_t custom)
{
    return (custom != 0u) ? (custom & 0x00FFFFFFu) : t->accent;
}

static void ui_text(const owds_ui_ctx_t *ctx, const char *str,
                    int32_t x_q4, int32_t base_y_q4, int32_t size_px_q4,
                    int32_t wght, uint32_t rgb)
{
    if (!ctx->fonts || !str || str[0] == '\0') return;
    owwm_text_style_t st = { size_px_q4, wght, 1600, false };
    owwm64_draw_text_suf(ctx->dst, ctx->clip, ctx->fonts, str,
                         x_q4, base_y_q4, &st, rgb);
}

static int32_t ui_text_w(const owds_ui_ctx_t *ctx, const char *str,
                         int32_t size_px_q4, int32_t wght)
{
    if (!ctx->fonts || !str || str[0] == '\0') return 0;
    owwm_text_style_t st = { size_px_q4, wght, 1600, false };
    return owwm64_measure_text_suf(ctx->fonts, str, &st);
}

/* ── Theme & Tokens ───────────────────────────────────────────── */

void owds_ui_set_accent(owds_ui_theme_t *theme, uint32_t accent_rgb)
{
    if (!theme) return;
    accent_rgb &= 0x00FFFFFFu;
    theme->accent         = accent_rgb;
    theme->accent_hover   = ui_lerp_rgb(accent_rgb, 0x00000000u, 36);
    theme->accent_pressed = ui_lerp_rgb(accent_rgb, 0x00000000u, 64);
    theme->accent_soft_bg = ui_lerp_rgb(accent_rgb, 0x00FFFFFFu, 212);
    theme->accent_ring    = ui_lerp_rgb(accent_rgb, 0x00FFFFFFu, 152);
    /* Auto-contrast foreground for bright vs dark accents */
    uint32_t r = (accent_rgb >> 16) & 0xFFu;
    uint32_t g = (accent_rgb >>  8) & 0xFFu;
    uint32_t b =  accent_rgb        & 0xFFu;
    uint32_t lum = (r * 77u + g * 150u + b * 29u) >> 8;
    theme->accent_fg = (lum > 168u) ? 0x00181C22u : 0x00FFFFFFu;
}

owds_ui_theme_t owds_ui_theme_default(void)
{
    owds_ui_theme_t t;
    t.bg                   = 0x00F6F6F6u;
    t.heading_fg           = 0x002B2B2Bu;
    t.label_fg             = 0x00333333u;
    t.text_fg              = 0x00222222u;
    t.text_muted_fg        = 0x00787878u;
    t.text_disabled_fg     = 0x00AAAAAAu;

    t.ctrl_bg              = 0x00FBFBFBu;
    t.ctrl_hover_bg        = 0x00EDEDEDu;
    t.ctrl_pressed_bg      = 0x00DCDCDCu;
    t.ctrl_disabled_bg     = 0x00F3F3F3u;
    t.ctrl_border          = 0x00BFBFBFu;
    t.ctrl_hover_border    = 0x00A6A6A6u;
    t.ctrl_focus_border    = 0x00404040u;
    t.ctrl_disabled_border = 0x00DDDDDDu;
    t.track_bg             = 0x00D8D8D8u;
    t.separator            = 0x00CFCFCFu;

    t.tooltip_bg           = 0x00FFFFFFu;
    t.tooltip_border       = 0x00DCDCDCu;
    t.tooltip_fg           = 0x00333333u;

    t.radius_sm            = 4;
    t.radius_md            = 6;

    /* Distro-overridable default accent (neutral grey #707070 unless set) */
    owds_ui_set_accent(&t, OW_DISTRO_ACCENT_RGB);
    return t;
}

bool owds_ui_point_in_rect(owwm_rect_t r, int32_t x, int32_t y)
{
    return (x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height);
}

/* ── Small Vector Glyphs (Icons & Chevrons) ───────────────────── */

static void ui_chevron(const owds_ui_ctx_t *ctx, int32_t cx, int32_t cy,
                       int32_t sz, bool up, uint32_t rgb)
{
    int32_t d = up ? -sz : sz;
    ui_line_q4(ctx, cx - sz * 2, cy - d / 2, cx, cy + d, 16, rgb);
    ui_line_q4(ctx, cx, cy + d, cx + sz * 2, cy - d / 2, 16, rgb);
}

static void ui_draw_icon(const owds_ui_ctx_t *ctx, int32_t cx, int32_t cy,
                         owds_icon_kind_t icon, uint32_t rgb)
{
    switch (icon) {
    case OWDS_ICON_REFRESH:
        ui_circle_q4(ctx, cx, cy, 80, 16, false, 0u, rgb);
        /* Tiny arrowhead on top-right */
        ui_line_q4(ctx, cx + 44, cy - 68, cx + 78, cy - 58, 16, rgb);
        ui_line_q4(ctx, cx + 78, cy - 58, cx + 66, cy - 92, 16, rgb);
        break;
    case OWDS_ICON_TRASH:
        ui_line_q4(ctx, cx - 72, cy - 60, cx + 72, cy - 60, 16, rgb);
        ui_line_q4(ctx, cx - 28, cy - 82, cx + 28, cy - 82, 16, rgb);
        ui_line_q4(ctx, cx - 54, cy - 56, cx - 44, cy + 76, 16, rgb);
        ui_line_q4(ctx, cx + 54, cy - 56, cx + 44, cy + 76, 16, rgb);
        ui_line_q4(ctx, cx - 44, cy + 76, cx + 44, cy + 76, 16, rgb);
        ui_line_q4(ctx, cx - 18, cy - 28, cx - 14, cy + 48, 14, rgb);
        ui_line_q4(ctx, cx + 18, cy - 28, cx + 14, cy + 48, 14, rgb);
        break;
    case OWDS_ICON_SETTINGS:
        ui_circle_q4(ctx, cx, cy, 56, 16, false, 0u, rgb);
        ui_circle_q4(ctx, cx, cy, 22, 14, false, 0u, rgb);
        for (int i = 0; i < 4; ++i) {
            int32_t sx = (i == 0) ? 0 : (i == 1) ? 0 : (i == 2) ? -86 : 86;
            int32_t sy = (i == 0) ? -86 : (i == 1) ? 86 : 0;
            ui_line_q4(ctx, cx + (sx * 6) / 10, cy + (sy * 6) / 10,
                       cx + sx, cy + sy, 22, rgb);
        }
        for (int i = 0; i < 4; ++i) {
            int32_t sx = (i & 1) ? 62 : -62;
            int32_t sy = (i & 2) ? 62 : -62;
            ui_line_q4(ctx, cx + (sx * 6) / 10, cy + (sy * 6) / 10,
                       cx + sx, cy + sy, 22, rgb);
        }
        break;
    case OWDS_ICON_FILE:
        ui_rrect(ctx, cx - 58, cy - 76, 116, 152, 16, 15,
                 ctx->theme->bg, rgb, 0u, 255u);
        ui_line_q4(ctx, cx + 14, cy - 74, cx + 56, cy - 32, 14, rgb);
        break;
    case OWDS_ICON_FOLDER:
        ui_rrect(ctx, cx - 80, cy - 52, 160, 114, 18, 0, rgb, rgb, 255u, 255u);
        ui_rrect(ctx, cx - 80, cy - 68, 72, 32, 12, 0, rgb, rgb, 255u, 255u);
        break;
    case OWDS_ICON_SEARCH:
        ui_circle_q4(ctx, cx - 14, cy - 14, 52, 16, false, 0u, rgb);
        ui_line_q4(ctx, cx + 22, cy + 22, cx + 68, cy + 68, 18, rgb);
        break;
    default:
        break;
    }
}

/* ── Core Controls ────────────────────────────────────────────── */

void owds_ui_draw_button(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                         const char *label, owds_ctrl_state_t state,
                         bool is_accent, uint32_t custom_accent)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t bg, bdr, fg;
    int32_t stroke = 16;

    if (state == OWDS_STATE_DISABLED) {
        bg = t->ctrl_disabled_bg; bdr = t->ctrl_disabled_border; fg = t->text_disabled_fg;
    } else if (is_accent || custom_accent != 0u) {
        uint32_t ac = ui_resolve_accent(t, custom_accent);
        bg = (state == OWDS_STATE_PRESSED) ? ui_lerp_rgb(ac, 0x00000000u, 52) :
             (state == OWDS_STATE_HOVERED) ? ui_lerp_rgb(ac, 0x00000000u, 28) : ac;
        bdr = bg; fg = t->accent_fg; stroke = 0;
    } else {
        bg = (state == OWDS_STATE_PRESSED) ? t->ctrl_pressed_bg :
             (state == OWDS_STATE_HOVERED) ? t->ctrl_hover_bg   : t->ctrl_bg;
        bdr = (state == OWDS_STATE_FOCUSED) ? t->ctrl_focus_border :
              (state == OWDS_STATE_HOVERED) ? t->ctrl_hover_border : t->ctrl_border;
        fg = t->text_fg;
    }

    ui_rrect(ctx, rect.x * 16, rect.y * 16, rect.width * 16, rect.height * 16,
             t->radius_sm * 16, stroke, bg, bdr, 255u, 255u);

    if (label && label[0]) {
        int32_t sz = 180;
        int32_t wt = (is_accent || custom_accent != 0u) ? 500 : 440;
        int32_t tw = ui_text_w(ctx, label, sz, wt);
        int32_t tx = rect.x * 16 + (rect.width * 16 - tw) / 2;
        int32_t ty = (rect.y + rect.height / 2) * 16 + (sz * 35) / 100;
        ui_text(ctx, label, tx, ty, sz, wt, fg);
    }
}

void owds_ui_draw_slider(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                         int32_t value_0_1000, owds_ctrl_state_t state,
                         uint32_t custom_accent)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t ac = (state == OWDS_STATE_DISABLED) ? t->ctrl_disabled_border
                                                 : ui_resolve_accent(t, custom_accent);
    int32_t v = ui_clamp(value_0_1000, 0, 1000);
    int32_t cy = (rect.y + rect.height / 2) * 16;
    int32_t pad = 80;
    int32_t tx0 = rect.x * 16 + pad;
    int32_t tx1 = (rect.x + rect.width) * 16 - pad;
    int32_t knob_x = tx0 + ((tx1 - tx0) * v) / 1000;

    /* Background track */
    ui_rrect(ctx, tx0, cy - 22, tx1 - tx0, 44, 22, 0, t->track_bg, 0u, 255u, 0u);
    /* Active track fill */
    if (knob_x > tx0) {
        ui_rrect(ctx, tx0, cy - 22, knob_x - tx0, 44, 22, 0, ac, 0u, 255u, 0u);
    }
    /* Thumb */
    if (state == OWDS_STATE_PRESSED) {
        ui_rrect(ctx, knob_x - 46, cy - 104, 92, 208, 46, 0, ac, 0u, 255u, 0u);
    } else if (state == OWDS_STATE_HOVERED) {
        ui_circle_q4(ctx, knob_x, cy, 114, 0, true, 0x00FFFFFFu, 0u);
        ui_circle_q4(ctx, knob_x, cy, 114, 16, false, 0u, t->ctrl_border);
        ui_circle_q4(ctx, knob_x, cy, 78, 0, true, ac, 0u);
    } else {
        ui_circle_q4(ctx, knob_x, cy, 88, 0, true, ac, 0u);
    }
}

void owds_ui_draw_textbox(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                          const char *text, const char *placeholder,
                          owds_ctrl_state_t state, bool is_search,
                          bool show_caret)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t bg = (state == OWDS_STATE_DISABLED) ? t->ctrl_disabled_bg :
                  (state == OWDS_STATE_HOVERED)  ? t->ctrl_hover_bg    : 0x00FFFFFFu;
    uint32_t bdr = (state == OWDS_STATE_FOCUSED)  ? t->ctrl_focus_border :
                   (state == OWDS_STATE_DISABLED) ? t->ctrl_disabled_border :
                   (state == OWDS_STATE_HOVERED)  ? t->ctrl_hover_border : t->ctrl_border;
    int32_t stroke = (state == OWDS_STATE_FOCUSED) ? 24 : 16;

    ui_rrect(ctx, rect.x * 16, rect.y * 16, rect.width * 16, rect.height * 16,
             t->radius_sm * 16, stroke, bg, bdr, 255u, 255u);

    int32_t tx = (rect.x + 10) * 16;
    int32_t cy = (rect.y + rect.height / 2) * 16;
    if (is_search) {
        ui_draw_icon(ctx, (rect.x + 14) * 16, cy, OWDS_ICON_SEARCH,
                     (state == OWDS_STATE_DISABLED) ? t->text_disabled_fg : t->text_muted_fg);
        tx = (rect.x + 26) * 16;
    }

    int32_t sz = 180;
    int32_t base_y = cy + (sz * 35) / 100;
    bool has_text = (text && text[0] != '\0');
    const char *show = has_text ? text : placeholder;
    uint32_t fg = (state == OWDS_STATE_DISABLED) ? t->text_disabled_fg :
                  has_text ? t->text_fg : t->text_muted_fg;
    if (show && show[0]) {
        ui_text(ctx, show, tx, base_y, sz, 420, fg);
    }
    if (show_caret && state == OWDS_STATE_FOCUSED) {
        int32_t tw = has_text ? ui_text_w(ctx, text, sz, 420) : 0;
        int32_t kx = tx + tw + 24;
        ui_line_q4(ctx, kx, cy - 112, kx, cy + 112, 16, t->text_fg);
    }
}

void owds_ui_draw_radio(const owds_ui_ctx_t *ctx, int32_t x, int32_t y,
                        const char *label, bool checked,
                        owds_ctrl_state_t state, uint32_t custom_accent)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t ac = (state == OWDS_STATE_DISABLED) ? t->ctrl_disabled_border
                                                 : ui_resolve_accent(t, custom_accent);
    int32_t cx = (x + 8) * 16, cy = (y + 8) * 16;

    if (state == OWDS_STATE_FOCUSED) {
        ui_circle_q4(ctx, cx, cy, 128, 22, false, 0u, ui_lerp_rgb(ac, 0x00FFFFFFu, 110));
    }
    if (checked) {
        ui_circle_q4(ctx, cx, cy, 112, 0, true, ac, 0u);
        ui_circle_q4(ctx, cx, cy, 52,  0, true, 0x00FFFFFFu, 0u);
    } else {
        uint32_t bg = (state == OWDS_STATE_HOVERED) ? t->ctrl_hover_bg : t->ctrl_bg;
        uint32_t bd = (state == OWDS_STATE_DISABLED) ? t->ctrl_disabled_border :
                      (state == OWDS_STATE_HOVERED)  ? t->ctrl_hover_border : t->ctrl_border;
        ui_circle_q4(ctx, cx, cy, 112, 16, true, bg, bd);
    }
    if (label && label[0]) {
        uint32_t fg = (state == OWDS_STATE_DISABLED) ? t->text_disabled_fg : t->label_fg;
        ui_text(ctx, label, (x + 23) * 16, cy + 62, 180, 420, fg);
    }
}

void owds_ui_draw_checkbox(const owds_ui_ctx_t *ctx, int32_t x, int32_t y,
                           const char *label, owds_check_state_t check,
                           owds_ctrl_state_t state, uint32_t custom_accent)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t ac = (state == OWDS_STATE_DISABLED) ? t->ctrl_disabled_border
                                                 : ui_resolve_accent(t, custom_accent);
    int32_t bx = x * 16, by = y * 16, sz = 15 * 16;

    if (check == OWDS_CHECK_OFF) {
        uint32_t bg = (state == OWDS_STATE_HOVERED) ? t->ctrl_hover_bg : t->ctrl_bg;
        uint32_t bd = (state == OWDS_STATE_DISABLED) ? t->ctrl_disabled_border :
                      (state == OWDS_STATE_HOVERED)  ? t->ctrl_hover_border : t->ctrl_border;
        ui_rrect(ctx, bx, by, sz, sz, 48, 16, bg, bd, 255u, 255u);
    } else {
        ui_rrect(ctx, bx, by, sz, sz, 48, 0, ac, 0u, 255u, 0u);
        int32_t mx = bx + sz / 2, my = by + sz / 2;
        if (check == OWDS_CHECK_ON) {
            ui_line_q4(ctx, mx - 54, my + 4,  mx - 12, my + 46, 22, 0x00FFFFFFu);
            ui_line_q4(ctx, mx - 12, my + 46, mx + 58, my - 38, 22, 0x00FFFFFFu);
        } else {
            ui_line_q4(ctx, mx - 52, my, mx + 52, my, 24, 0x00FFFFFFu);
        }
    }
    if (label && label[0]) {
        uint32_t fg = (state == OWDS_STATE_DISABLED) ? t->text_disabled_fg : t->label_fg;
        ui_text(ctx, label, (x + 22) * 16, by + sz / 2 + 62, 180, 420, fg);
    }
}

void owds_ui_draw_toggle(const owds_ui_ctx_t *ctx, int32_t x, int32_t y,
                         const char *label, bool on,
                         owds_ctrl_state_t state, uint32_t custom_accent)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t ac = ui_resolve_accent(t, custom_accent);
    int32_t tw = 34 * 16, th = 18 * 16;
    int32_t bx = x * 16, by = y * 16;

    if (on) {
        uint32_t bg = (state == OWDS_STATE_DISABLED) ? t->ctrl_disabled_border :
                      (state == OWDS_STATE_HOVERED)  ? ui_lerp_rgb(ac, 0x00000000u, 30) : ac;
        ui_rrect(ctx, bx, by, tw, th, th / 2, 0, bg, 0u, 255u, 0u);
        ui_circle_q4(ctx, bx + tw - th / 2, by + th / 2, th / 2 - 44, 0, true, 0x00FFFFFFu, 0u);
    } else {
        uint32_t bg = (state == OWDS_STATE_HOVERED) ? 0x00E4E4E4u : 0x00FFFFFFu;
        uint32_t bd = (state == OWDS_STATE_DISABLED) ? t->ctrl_disabled_border : t->ctrl_border;
        uint32_t kn = (state == OWDS_STATE_DISABLED) ? 0x00D0D0D0u :
                      (state == OWDS_STATE_HOVERED)  ? ui_lerp_rgb(ac, 0x00FFFFFFu, 32) : ac;
        ui_rrect(ctx, bx, by, tw, th, th / 2, 18, bg, bd, 255u, 255u);
        ui_circle_q4(ctx, bx + th / 2, by + th / 2, th / 2 - 48, 0, true, kn, 0u);
    }
    if (label && label[0]) {
        uint32_t fg = (state == OWDS_STATE_DISABLED) ? t->text_disabled_fg : t->label_fg;
        ui_text(ctx, label, (x + 42) * 16, by + th / 2 + 62, 180, 420, fg);
    }
}

/* ── Additional Controls ──────────────────────────────────────── */

void owds_ui_draw_dropdown(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                           const char *text, owds_ctrl_state_t state)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t bg = (state == OWDS_STATE_DISABLED) ? t->ctrl_disabled_bg :
                  (state == OWDS_STATE_HOVERED)  ? t->ctrl_hover_bg    : 0x00FFFFFFu;
    uint32_t bd = (state == OWDS_STATE_FOCUSED)  ? t->ctrl_focus_border : t->ctrl_border;
    ui_rrect(ctx, rect.x * 16, rect.y * 16, rect.width * 16, rect.height * 16,
             t->radius_sm * 16, 16, bg, bd, 255u, 255u);
    int32_t cy = (rect.y + rect.height / 2) * 16;
    if (text && text[0]) {
        uint32_t fg = (state == OWDS_STATE_DISABLED) ? t->text_disabled_fg : t->text_fg;
        ui_text(ctx, text, (rect.x + 10) * 16, cy + 62, 180, 420, fg);
    }
    ui_chevron(ctx, (rect.x + rect.width - 14) * 16, cy - 8, 28, false, t->text_muted_fg);
}

void owds_ui_draw_numeric_input(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                                const char *value_text, owds_ctrl_state_t state)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t bg = (state == OWDS_STATE_DISABLED) ? t->ctrl_disabled_bg : 0x00FFFFFFu;
    ui_rrect(ctx, rect.x * 16, rect.y * 16, rect.width * 16, rect.height * 16,
             t->radius_sm * 16, 16, bg, t->ctrl_border, 255u, 255u);
    int32_t cy = (rect.y + rect.height / 2) * 16;
    if (value_text && value_text[0]) {
        ui_text(ctx, value_text, (rect.x + 10) * 16, cy + 62, 180, 440, t->text_fg);
    }
    ui_chevron(ctx, (rect.x + rect.width - 34) * 16, cy, 26, true, t->text_muted_fg);
    ui_chevron(ctx, (rect.x + rect.width - 14) * 16, cy - 4, 26, false, t->text_muted_fg);
}

void owds_ui_draw_spin_buttons(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                               owds_ctrl_state_t up_state,
                               owds_ctrl_state_t down_state)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    int32_t mid = rect.x + rect.width / 2;
    int32_t cy = (rect.y + rect.height / 2) * 16;
    ui_rrect(ctx, rect.x * 16, rect.y * 16, rect.width * 16, rect.height * 16,
             t->radius_sm * 16, 16,
             (up_state == OWDS_STATE_HOVERED || down_state == OWDS_STATE_HOVERED)
                 ? t->ctrl_hover_bg : t->ctrl_bg,
             t->ctrl_border, 255u, 255u);
    ui_line_q4(ctx, mid * 16, (rect.y + 4) * 16, mid * 16,
               (rect.y + rect.height - 4) * 16, 12, t->separator);
    ui_chevron(ctx, ((rect.x + mid) / 2) * 16, cy, 26, true, t->text_fg);
    ui_chevron(ctx, ((mid + rect.x + rect.width) / 2) * 16, cy - 4, 26, false, t->text_fg);
}

void owds_ui_draw_progress(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                           int32_t value_0_1000, bool indeterminate,
                           int32_t phase_0_1000, uint32_t custom_accent)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t ac = ui_resolve_accent(t, custom_accent);
    int32_t rx = rect.x * 16, ry = rect.y * 16;
    int32_t rw = rect.width * 16, rh = rect.height * 16;
    ui_rrect(ctx, rx, ry, rw, rh, rh / 2, 0, t->track_bg, 0u, 255u, 0u);
    if (indeterminate) {
        int32_t sw = (rw * 32) / 100;
        int32_t sx = rx + ((rw - sw) * ui_clamp(phase_0_1000, 0, 1000)) / 1000;
        ui_rrect(ctx, sx, ry, sw, rh, rh / 2, 0, ac, 0u, 255u, 0u);
    } else {
        int32_t fw = (rw * ui_clamp(value_0_1000, 0, 1000)) / 1000;
        if (fw > 0) ui_rrect(ctx, rx, ry, fw, rh, rh / 2, 0, ac, 0u, 255u, 0u);
    }
}

void owds_ui_draw_tab(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                      const char *label, bool active,
                      owds_ctrl_state_t state, uint32_t custom_accent)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t ac = ui_resolve_accent(t, custom_accent);
    uint32_t fg = active ? t->text_fg :
                  (state == OWDS_STATE_HOVERED) ? t->label_fg : t->text_muted_fg;
    if (label && label[0]) {
        int32_t sz = 180;
        int32_t wt = active ? 600 : 420;
        int32_t tw = ui_text_w(ctx, label, sz, wt);
        int32_t tx = rect.x * 16 + (rect.width * 16 - tw) / 2;
        ui_text(ctx, label, tx, (rect.y + rect.height / 2) * 16 + 56, sz, wt, fg);
    }
    if (active) {
        int32_t uy = (rect.y + rect.height - 2) * 16;
        ui_line_q4(ctx, (rect.x + 4) * 16, uy, (rect.x + rect.width - 4) * 16, uy, 32, ac);
    }
}

void owds_ui_draw_nav_item(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                           const char *label, owds_icon_kind_t icon,
                           bool active, owds_ctrl_state_t state,
                           uint32_t custom_accent)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t ac = ui_resolve_accent(t, custom_accent);
    if (active) {
        ui_rrect(ctx, rect.x * 16, rect.y * 16, rect.width * 16, rect.height * 16,
                 t->radius_sm * 16, 0, ui_lerp_rgb(ac, 0x00FFFFFFu, 208), 0u, 255u, 0u);
    } else if (state == OWDS_STATE_HOVERED) {
        ui_rrect(ctx, rect.x * 16, rect.y * 16, rect.width * 16, rect.height * 16,
                 t->radius_sm * 16, 0, t->ctrl_hover_bg, 0u, 255u, 0u);
    }
    int32_t cy = (rect.y + rect.height / 2) * 16;
    if (icon != OWDS_ICON_NONE) {
        ui_draw_icon(ctx, (rect.x + 14) * 16, cy, icon, active ? ac : t->text_muted_fg);
    }
    if (label && label[0]) {
        uint32_t fg = active ? t->text_fg : t->label_fg;
        ui_text(ctx, label, (rect.x + 28) * 16, cy + 62, 180, active ? 560 : 420, fg);
    }
}

void owds_ui_draw_icon_button(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                              owds_icon_kind_t icon, owds_ctrl_state_t state)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    uint32_t bg = (state == OWDS_STATE_PRESSED) ? t->ctrl_pressed_bg :
                  (state == OWDS_STATE_HOVERED) ? t->ctrl_hover_bg   : t->ctrl_bg;
    ui_rrect(ctx, rect.x * 16, rect.y * 16, rect.width * 16, rect.height * 16,
             t->radius_sm * 16, 16, bg, t->ctrl_border, 255u, 255u);
    ui_draw_icon(ctx, (rect.x + rect.width / 2) * 16,
                 (rect.y + rect.height / 2) * 16, icon,
                 (state == OWDS_STATE_DISABLED) ? t->text_disabled_fg : t->label_fg);
}

void owds_ui_draw_split_button(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                               const char *label, owds_ctrl_state_t main_state,
                               owds_ctrl_state_t drop_state)
{
    if (!ui_ctx_ok(ctx)) return;
    const owds_ui_theme_t *t = ctx->theme;
    int32_t div_x = rect.x + rect.width - 26;
    uint32_t bg = (main_state == OWDS_STATE_PRESSED || drop_state == OWDS_STATE_PRESSED)
                  ? t->ctrl_pressed_bg :
                  (main_state == OWDS_STATE_HOVERED || drop_state == OWDS_STATE_HOVERED)
                  ? t->ctrl_hover_bg : t->ctrl_bg;
    ui_rrect(ctx, rect.x * 16, rect.y * 16, rect.width * 16, rect.height * 16,
             t->radius_sm * 16, 16, bg, t->ctrl_border, 255u, 255u);
    ui_line_q4(ctx, div_x * 16, (rect.y + 4) * 16, div_x * 16,
               (rect.y + rect.height - 4) * 16, 12, t->separator);
    int32_t cy = (rect.y + rect.height / 2) * 16;
    if (label && label[0]) {
        int32_t tw = ui_text_w(ctx, label, 180, 440);
        ui_text(ctx, label, rect.x * 16 + ((div_x - rect.x) * 16 - tw) / 2,
                cy + 62, 180, 440, t->text_fg);
    }
    ui_chevron(ctx, (div_x + 13) * 16, cy - 8, 26, false, t->text_muted_fg);
}

void owds_ui_draw_tooltip(const owds_ui_ctx_t *ctx, int32_t x, int32_t y,
                          const char *text)
{
    if (!ui_ctx_ok(ctx) || !text) return;
    const owds_ui_theme_t *t = ctx->theme;
    int32_t tw_q4 = ui_text_w(ctx, text, 168, 420);
    int32_t w_q4 = tw_q4 + 28 * 16;
    int32_t h_q4 = 30 * 16;
    ui_rrect_shadow(ctx, x * 16, y * 16, w_q4, h_q4, 80, 10, 4, 0x26u);
    ui_rrect(ctx, x * 16, y * 16, w_q4, h_q4, 80, 16,
             t->tooltip_bg, t->tooltip_border, 255u, 255u);
    ui_text(ctx, text, (x + 14) * 16, y * 16 + h_q4 / 2 + 56, 168, 420, t->tooltip_fg);
}

void owds_ui_draw_separator(const owds_ui_ctx_t *ctx, int32_t x0, int32_t y0,
                            int32_t x1, int32_t y1)
{
    if (!ui_ctx_ok(ctx)) return;
    ui_line_q4(ctx, x0 * 16, y0 * 16, x1 * 16, y1 * 16, 14, ctx->theme->separator);
}
