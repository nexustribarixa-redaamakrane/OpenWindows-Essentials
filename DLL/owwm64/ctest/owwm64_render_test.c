/*
 * owwm64_render_test.c - Full WM + Integrated Compositor Test & Visual Showcase
 *
 * Tests:
 *   1. Window types: NORMAL, DIALOG (non-resizable, modal), UTILITY (palette), POPUP
 *   2. 8-way interactive resize hit-testing + live SE/W drag + min/max clamping
 *   3. Edge/corner snapping + drag-to-snap preview ghost + drag-unsnap
 *   4. Transient ownership, modal blocking, and layered z-order stacking
 *   5. Click-outside popup dismissal + WM event queue
 *   6. Damage-tracked dirty-rect compositor (owwm64_compose_frame)
 *   7. Real ARGB32 client backing surfaces + OpenWindows Sans (.suf) rendering
 *   8. Renders 1024x576 visual showcase -> owwm_wm_showcase.ppm
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>

#include "owwm64.h"
#include "owds_ui.h"
#include "suf/suf_parser.h"

#define FB_W 1024
#define FB_H 576

static uint32_t g_fb[FB_W * FB_H];
static uint32_t g_canvas_buf[512 * 560];
static uint32_t g_tools_buf[146 * 276];
static uint32_t g_dialog_buf[336 * 196];
static uint32_t g_popup_buf[184 * 128];
static owwm_desktop_t g_desk;
static int g_failures = 0;

static void check(bool cond, const char *what, int line)
{
    if (!cond) {
        fprintf(stderr, "FAIL: %s (line %d)\n", what, line);
        g_failures++;
    }
}

static uint8_t *load_file(const char *path, size_t *out_size)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0) { fclose(fp); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(fp); return NULL; }
    if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf); fclose(fp); return NULL;
    }
    fclose(fp);
    *out_size = (size_t)sz;
    return buf;
}

static void save_ppm(const char *path, const uint32_t *fb, int w, int h)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        fprintf(stderr, "ERROR: cannot open %s for writing\n", path);
        g_failures++;
        return;
    }
    fprintf(fp, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; ++i) {
        uint32_t p = fb[i];
        uint8_t rgb[3] = {
            (uint8_t)((p >> 16) & 0xFFu),
            (uint8_t)((p >>  8) & 0xFFu),
            (uint8_t)( p        & 0xFFu)
        };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
}

static void fill_rect(uint32_t *buf, int pitch, int bw, int bh,
                      int x, int y, int w, int h, uint32_t argb)
{
    for (int py = y; py < y + h; ++py) {
        if (py < 0 || py >= bh) continue;
        for (int px = x; px < x + w; ++px) {
            if (px < 0 || px >= bw) continue;
            buf[py * pitch + px] = argb;
        }
    }
}

static void build_canvas_surface(const owwm_font_set_t *fonts)
{
    int w = 510, h = 550;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int cx = x / 16, cy = y / 16;
            bool alt = ((cx + cy) & 1) != 0;
            g_canvas_buf[y * w + x] = alt ? 0xFFF2F4F7u : 0xFFFAFBFCu;
        }
    }
    /* Crisp artboard inset */
    fill_rect(g_canvas_buf, w, w, h, 48, 56, 414, 340, 0xFFCFD6E0u);
    fill_rect(g_canvas_buf, w, w, h, 49, 57, 412, 338, 0xFFFFFFFFu);

    /* Sample painted gradient banner & shape */
    for (int y = 80; y < 230; ++y) {
        for (int x = 76; x < 310; ++x) {
            uint32_t r = (uint32_t)(38 + ((x - 76) * 60) / 234);
            uint32_t g = (uint32_t)(116 + ((y - 80) * 90) / 150);
            uint32_t b = (uint32_t)(196 + ((x - 76) * 45) / 234);
            g_canvas_buf[y * w + x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
    fill_rect(g_canvas_buf, w, w, h, 240, 170, 180, 140, 0xE6E2EFFCu);
    fill_rect(g_canvas_buf, w, w, h, 240, 170, 180, 2,   0xFF4E8CC4u);
    fill_rect(g_canvas_buf, w, w, h, 240, 308, 180, 2,   0xFF4E8CC4u);
    fill_rect(g_canvas_buf, w, w, h, 240, 170, 2,   140, 0xFF4E8CC4u);
    fill_rect(g_canvas_buf, w, w, h, 418, 170, 2,   140, 0xFF4E8CC4u);

    owwm_surface_t cs = { g_canvas_buf, w, h, w };
    owwm_text_style_t hst = { 216, 600, 1600, false };
    owwm_text_style_t sst = { 160, 400, 1600, false };
    owwm64_draw_text_suf(&cs, NULL, fonts, "OWPaint Canvas", 76 * 16, 358 * 16, &hst, 0x001E242Bu);
    owwm64_draw_text_suf(&cs, NULL, fonts, "Snapped Left \xE2\x80\xA2 Resizable \xE2\x80\xA2 8-Way Borders",
                         76 * 16, 380 * 16, &sst, 0x005C6570u);

    /* Status bar */
    fill_rect(g_canvas_buf, w, w, h, 0, h - 26, w, 26, 0xFFEFF3F7u);
    fill_rect(g_canvas_buf, w, w, h, 0, h - 26, w, 1,  0xFFD6DCE4u);
    owwm64_draw_text_suf(&cs, NULL, fonts, "512 x 576 px  |  ARGB32 Backing Surface  |  Zoom 100%",
                         14 * 16, (h - 9) * 16, &sst, 0x004B5563u);
}

static void build_tools_surface(const owwm_font_set_t *fonts)
{
    int w = 146, h = 276;
    fill_rect(g_tools_buf, w, w, h, 0, 0, w, h, 0xFFF4F6F9u);
    owwm_surface_t ts = { g_tools_buf, w, h, w };
    owds_ui_theme_t th = owds_ui_theme_default();
    th.bg = 0x00F4F6F9u;
    owds_ui_set_accent(&th, 0x002674C4u);
    owds_ui_ctx_t ctx = { &ts, NULL, &th, fonts };

    static const char *labels[] = { "Move", "Select", "Brush", "Eraser", "Fill", "Text" };
    for (int i = 0; i < 6; ++i) {
        int col = i & 1, row = i >> 1;
        owwm_rect_t br = { 8 + col * 67, 10 + row * 36, 63, 28 };
        bool active = (i == 2); /* Brush active uses accent button */
        owds_ui_draw_button(&ctx, br, labels[i], OWDS_STATE_DEFAULT, active, 0u);
    }

    owds_ui_draw_separator(&ctx, 10, 126, w - 10, 126);

    owwm_text_style_t st = { 148, 500, 1600, false };
    owwm64_draw_text_suf(&ts, NULL, fonts, "Size", 10 * 16, 146 * 16, &st, 0x004B5563u);
    owds_ui_draw_slider(&ctx, (owwm_rect_t){ 8, 150, w - 16, 20 }, 640, OWDS_STATE_HOVERED, 0u);

    owds_ui_draw_separator(&ctx, 10, 180, w - 10, 180);

    owds_ui_draw_checkbox(&ctx, 10, 190, "Anti-alias", OWDS_CHECK_ON, OWDS_STATE_DEFAULT, 0u);

    /* Color swatches */
    static const uint32_t sw[] = {
        0xFF2674C4u, 0xFF4EC4EAu, 0xFF1E293Bu, 0xFFDC4C64u, 0xFF22A06Bu, 0xFFF59E0Bu
    };
    for (int i = 0; i < 6; ++i) {
        int sx = 10 + (i % 3) * 43, sy = 216 + (i / 3) * 28;
        fill_rect(g_tools_buf, w, w, h, sx, sy, 38, 22, 0xFFC5CCD6u);
        fill_rect(g_tools_buf, w, w, h, sx + 1, sy + 1, 36, 20, sw[i]);
    }
}

static void build_dialog_surface(const owwm_font_set_t *fonts)
{
    int w = 336, h = 196;
    fill_rect(g_dialog_buf, w, w, h, 0, 0, w, h, 0xFFF8FAF9u);
    owwm_surface_t ds = { g_dialog_buf, w, h, w };
    owds_ui_theme_t th = owds_ui_theme_default();
    th.bg = 0x00F8FAF9u;
    owds_ui_set_accent(&th, 0x002674C4u);
    owds_ui_ctx_t ctx = { &ds, NULL, &th, fonts };

    owwm_text_style_t hst = { 188, 600, 1600, false };
    owwm_text_style_t bst = { 156, 400, 1600, false };

    owwm64_draw_text_suf(&ds, NULL, fonts, "Export Image (Fixed Dialog)",
                         18 * 16, 28 * 16, &hst, 0x00181C22u);
    owwm64_draw_text_suf(&ds, NULL, fonts, "Non-resizable \xE2\x80\xA2 Modal \xE2\x80\xA2 No Snap",
                         18 * 16, 48 * 16, &bst, 0x0064748Bu);

    owwm64_draw_text_suf(&ds, NULL, fonts, "Format", 18 * 16, 78 * 16, &bst, 0x00334155u);
    owds_ui_draw_dropdown(&ctx, (owwm_rect_t){ 78, 60, 152, 28 }, "PNG (32-bit ARGB)", OWDS_STATE_DEFAULT);

    owds_ui_draw_checkbox(&ctx, 18, 102, "Include alpha channel", OWDS_CHECK_ON, OWDS_STATE_DEFAULT, 0u);
    owds_ui_draw_toggle(&ctx, 214, 100, "Lossless", true, OWDS_STATE_DEFAULT, 0u);

    owds_ui_draw_separator(&ctx, 16, 138, w - 16, 138);

    /* Action buttons using real owds_ui buttons */
    owds_ui_draw_button(&ctx, (owwm_rect_t){ 16, 150, 82, 30 }, "Reset", OWDS_STATE_DISABLED, false, 0u);
    owds_ui_draw_button(&ctx, (owwm_rect_t){ 152, 150, 80, 30 }, "Cancel", OWDS_STATE_DEFAULT, false, 0u);
    owds_ui_draw_button(&ctx, (owwm_rect_t){ 240, 150, 80, 30 }, "Export", OWDS_STATE_DEFAULT, true, 0u);
}

static void build_popup_surface(const owwm_font_set_t *fonts)
{
    int w = 184, h = 128;
    fill_rect(g_popup_buf, w, w, h, 0, 0, w, h, 0xFFFFFFFFu);
    owwm_surface_t ps = { g_popup_buf, w, h, w };
    owds_ui_theme_t th = owds_ui_theme_default();
    th.bg = 0x00FFFFFFu;
    owds_ui_set_accent(&th, 0x002674C4u);
    owds_ui_ctx_t ctx = { &ps, NULL, &th, fonts };

    owds_ui_draw_nav_item(&ctx, (owwm_rect_t){ 6, 6, w - 12, 26 }, "New Canvas...", OWDS_ICON_FILE, false, OWDS_STATE_DEFAULT, 0u);
    owds_ui_draw_nav_item(&ctx, (owwm_rect_t){ 6, 34, w - 12, 26 }, "Snap Right", OWDS_ICON_FOLDER, true, OWDS_STATE_HOVERED, 0u);
    owds_ui_draw_nav_item(&ctx, (owwm_rect_t){ 6, 62, w - 12, 26 }, "Open Palette", OWDS_ICON_SETTINGS, false, OWDS_STATE_DEFAULT, 0u);
    owds_ui_draw_separator(&ctx, 10, 92, w - 10, 92);
    owds_ui_draw_nav_item(&ctx, (owwm_rect_t){ 6, 96, w - 12, 26 }, "Close Window", OWDS_ICON_TRASH, false, OWDS_STATE_DEFAULT, 0u);
}

static void run_unit_tests(void)
{
    owwm_desktop_t d;
    owwm64_init(&d);
    owwm64_set_work_area(&d, 0, 0, 1024, 576);

    /* 1. Create NORMAL, UTILITY, DIALOG, POPUP */
    int32_t wn = owwm64_create_window_ex(&d, 1u, OWWM_WIN_NORMAL, 0u,
                                         "Editor", 120, 80, 400, 300, 0u);
    check(wn > 0, "create normal", __LINE__);
    check(owwm64_set_window_limits(&d, (uint32_t)wn, 200, 150, 900, 600), "set limits", __LINE__);

    /* 2. 8-way resize hit testing on NORMAL */
    uint32_t hw = 0u;
    check(owwm64_hit_test_chrome(&d, 120, 80, &hw) == OWWM_CHROME_RESIZE_NW, "hit NW", __LINE__);
    check(owwm64_hit_test_chrome(&d, 120 + 399, 80 + 299, &hw) == OWWM_CHROME_RESIZE_SE, "hit SE", __LINE__);
    check(owwm64_hit_test_chrome(&d, 120, 200, &hw) == OWWM_CHROME_RESIZE_W, "hit W", __LINE__);
    check(owwm64_hit_test_chrome(&d, 120 + 399, 200, &hw) == OWWM_CHROME_RESIZE_E, "hit E", __LINE__);
    check(owwm64_hit_test_chrome(&d, 250, 80, &hw) == OWWM_CHROME_RESIZE_N, "hit N", __LINE__);
    check(owwm64_hit_test_chrome(&d, 250, 80 + 299, &hw) == OWWM_CHROME_RESIZE_S, "hit S", __LINE__);

    /* 3. Interactive SE resize drag + min_width clamp */
    owwm64_pointer_event(&d, 120 + 399, 80 + 299, OWWM_BTN_LEFT);
    owwm64_pointer_event(&d, 120 + 499, 80 + 349, OWWM_BTN_LEFT);
    owwm64_pointer_event(&d, 120 + 499, 80 + 349, 0u);
    check(d.windows[0].bounds.width == 500 && d.windows[0].bounds.height == 350, "SE resize ok", __LINE__);

    check(owwm64_resize_window(&d, (uint32_t)wn, 120, 80, 50, 40), "clamp call ok", __LINE__);
    check(d.windows[0].bounds.width == 200 && d.windows[0].bounds.height == 150, "min clamp enforced", __LINE__);

    /* 4. Drag-to-snap left preview + drop + drag-unsnap */
    owwm64_pointer_event(&d, 200, 92, OWWM_BTN_LEFT);
    owwm64_pointer_event(&d, 4, 280, OWWM_BTN_LEFT);
    check(d.snap_preview == OWWM_SNAP_LEFT, "snap preview LEFT", __LINE__);
    owwm64_pointer_event(&d, 4, 280, 0u);
    check(d.windows[0].snap_zone == OWWM_SNAP_LEFT &&
          d.windows[0].bounds.x == 0 && d.windows[0].bounds.width == 512 &&
          d.windows[0].bounds.height == 576, "snapped LEFT bounds", __LINE__);

    /* Drag out to unsnap */
    owwm64_pointer_event(&d, 200, 12, OWWM_BTN_LEFT);
    owwm64_pointer_event(&d, 300, 120, OWWM_BTN_LEFT);
    owwm64_pointer_event(&d, 300, 120, 0u);
    check(d.windows[0].snap_zone == OWWM_SNAP_NONE &&
          d.windows[0].bounds.width == 200 && d.windows[0].bounds.height == 150, "drag-unsnap restored size", __LINE__);

    /* Keyboard snap zones */
    check(owwm64_snap_window(&d, (uint32_t)wn, OWWM_SNAP_BOTTOM_RIGHT), "snap BR", __LINE__);
    check(d.windows[0].bounds.x == 512 && d.windows[0].bounds.y == 288 &&
          d.windows[0].bounds.width == 512 && d.windows[0].bounds.height == 288, "BR rect", __LINE__);

    /* 5. Non-resizable DIALOG (modal) + UTILITY + POPUP */
    int32_t wu = owwm64_create_window_ex(&d, 1u, OWWM_WIN_UTILITY, (uint32_t)wn,
                                         "Brush", 40, 60, 140, 220, 0u);
    int32_t wd = owwm64_create_window_ex(&d, 1u, OWWM_WIN_DIALOG, (uint32_t)wn,
                                         "Options", 320, 160, 300, 180, OWWM_WIN_FLAG_MODAL);
    check(!owwm64_resize_window(&d, (uint32_t)wd, 320, 160, 500, 300), "dialog rejects resize", __LINE__);
    check(!owwm64_snap_window(&d, (uint32_t)wd, OWWM_SNAP_LEFT), "dialog rejects snap", __LINE__);
    check(!owwm64_resize_window(&d, (uint32_t)wu, 40, 60, 220, 300), "utility rejects resize", __LINE__);
    check(owwm64_hit_test_chrome(&d, 320, 160, &hw) != OWWM_CHROME_RESIZE_NW, "dialog has no NW resize", __LINE__);

    /* Modal blocking: focusing parent redirects to modal dialog */
    owwm64_set_focus(&d, (uint32_t)wn);
    check(d.focused_window_id == (uint32_t)wd, "modal blocks parent focus", __LINE__);

    /* Layered z-order: UTILITY & DIALOG stay above NORMAL */
    check(d.z_order[0] == (uint32_t)wn, "normal stays bottom layer", __LINE__);

    /* 6. POPUP click-outside auto-dismiss */
    int32_t wp = owwm64_create_window_ex(&d, 1u, OWWM_WIN_POPUP, (uint32_t)wn,
                                         "", 700, 80, 160, 100, 0u);
    check(wp > 0 && d.windows[3].is_visible, "popup created visible", __LINE__);
    owwm64_pointer_event(&d, 10, 10, OWWM_BTN_LEFT);
    owwm64_pointer_event(&d, 10, 10, 0u);
    check(!d.windows[3].is_visible, "popup dismissed on outside click", __LINE__);

    /* 7. Damage tracking: full frame -> 0 idle -> dirty rects on move */
    owwm_surface_t surf = { g_fb, FB_W, FB_H, FB_W };
    check(owwm64_compose_frame(&surf, &d) == 1u, "first compose full frame", __LINE__);
    check(owwm64_compose_frame(&surf, &d) == 0u, "idle frame has 0 damage", __LINE__);
    owwm64_move_window(&d, (uint32_t)wu, 55, 70);
    check(owwm64_compose_frame(&surf, &d) >= 1u, "move triggers partial damage", __LINE__);
    check(owwm64_compose_frame(&surf, &d) == 0u, "after compose damage cleared", __LINE__);

    /* Event queue contains events */
    owwm_wm_event_t ev;
    uint32_t ev_seen = 0u;
    while (owwm64_poll_event(&d, &ev)) ev_seen++;
    check(ev_seen >= 4u, "event queue populated", __LINE__);
}

int main(int argc, char **argv)
{
    const char *reg_path = (argc > 1) ? argv[1] : "Assets/fonts/OpenWindowsSans.suf";
    const char *ita_path = (argc > 2) ? argv[2] : "Assets/fonts/OpenWindowsSans-Italic.suf";
    const char *out_ppm  = (argc > 3) ? argv[3] : "owwm_wm_showcase.ppm";

    size_t reg_sz = 0u, ita_sz = 0u;
    uint8_t *reg_buf = load_file(reg_path, &reg_sz);
    uint8_t *ita_buf = load_file(ita_path, &ita_sz);
    check(reg_buf != NULL && ita_buf != NULL, "load .suf fonts", __LINE__);
    if (!reg_buf || !ita_buf) return 1;

    run_unit_tests();

    /* Build visual showcase desktop */
    owwm64_init(&g_desk);
    owwm64_set_work_area(&g_desk, 0, 0, FB_W, FB_H);
    owwm64_set_fonts(&g_desk, reg_buf, reg_sz, ita_buf, ita_sz);
    g_desk.theme.desktop_bg = 0x00EEF2F7u;

    build_canvas_surface(&g_desk.fonts);
    build_tools_surface(&g_desk.fonts);
    build_dialog_surface(&g_desk.fonts);
    build_popup_surface(&g_desk.fonts);

    /* 1. Snapped Left NORMAL window (OWPaint) */
    int32_t w_main = owwm64_create_window_ex(
        &g_desk, 1u, OWWM_WIN_NORMAL, 0u,
        "OWPaint \xE2\x80\x94 Untitled Canvas", 60, 40, 600, 420, 0u);
    owwm64_snap_window(&g_desk, (uint32_t)w_main, OWWM_SNAP_LEFT);
    {
        owwm_surface_t cs = { g_canvas_buf, 510, 550, 510 };
        owwm64_set_client_surface(&g_desk, (uint32_t)w_main, &cs);
    }

    /* 2. Floating non-resizable UTILITY tool palette (GIMP/Paint.NET style) */
    int32_t w_tools = owwm64_create_window_ex(
        &g_desk, 1u, OWWM_WIN_UTILITY, (uint32_t)w_main,
        "Tools", 16, 48, 148, 298, 0u);
    {
        owwm_surface_t ts = { g_tools_buf, 146, 276, 146 };
        owwm64_set_client_surface(&g_desk, (uint32_t)w_tools, &ts);
    }

    /* 3. Non-resizable MODAL DIALOG */
    int32_t w_dlg = owwm64_create_window_ex(
        &g_desk, 1u, OWWM_WIN_DIALOG, (uint32_t)w_main,
        "Export Image", 548, 198, 338, 221, OWWM_WIN_FLAG_MODAL);
    {
        owwm_surface_t ds = { g_dialog_buf, 336, 196, 336 };
        owwm64_set_client_surface(&g_desk, (uint32_t)w_dlg, &ds);
    }

    /* 4. Frameless POPUP menu */
    int32_t w_pop = owwm64_create_window_ex(
        &g_desk, 1u, OWWM_WIN_POPUP, (uint32_t)w_main,
        "", 710, 44, 184, 128, 0u);
    {
        owwm_surface_t ps = { g_popup_buf, 184, 128, 184 };
        owwm64_set_client_surface(&g_desk, (uint32_t)w_pop, &ps);
    }

    /* Show translucent RIGHT snap preview ghost behind right-side controls */
    g_desk.snap_preview = OWWM_SNAP_RIGHT;
    owwm64_compute_snap_rect(&g_desk, OWWM_SNAP_RIGHT, &g_desk.snap_preview_rect);
    g_desk.cursor_x = 762;
    g_desk.cursor_y = 84;
    g_desk.cursor_visible = true;

    owwm_surface_t fb_surf = { g_fb, FB_W, FB_H, FB_W };
    owwm64_compose_frame(&fb_surf, &g_desk);
    save_ppm(out_ppm, g_fb, FB_W, FB_H);

    free(reg_buf);
    free(ita_buf);

    if (g_failures == 0) {
        printf("PASS: ALL owwm64 WM + compositor tests passed -> %s\n", out_ppm);
        return 0;
    }
    fprintf(stderr, "FAIL: %d check(s) failed\n", g_failures);
    return 1;
}
