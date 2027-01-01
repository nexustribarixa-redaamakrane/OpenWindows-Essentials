/*
 * owds_ui.h - OWdev Desktop Suite Portable UI Controls Toolkit
 *
 * OS- and kernel-agnostic freestanding C99 widget renderer built above the
 * OWWM compositor surface & SuperUnicode (.suf) text API (owwm64.h).
 *
 * Design tokens support a single customizable accent color (neutral grey by
 * default — any 0x00RRGGBB color can be applied globally via
 * owds_ui_set_accent() or per-control via `custom_accent`).
 *
 * Controls implemented:
 *   - Button (Default, Hovered, Pressed, Disabled, Accent, Custom)
 *   - Slider (track fill, round thumb, hovered halo, active pill thumb)
 *   - Textbox / Search / Placeholder (Empty, Filled, Focused+caret, Hovered, Disabled)
 *   - Radio button (Unchecked, Checked, Hovered, Focused, Disabled)
 *   - Checkbox (Unchecked, Checked, Indeterminate, Hovered, Disabled)
 *   - Toggle switch (OFF, ON, Hovered OFF/ON, Disabled)
 *   - Dropdown / ComboBox
 *   - Numeric input & Spin buttons
 *   - Progress bar (Determinate, Indeterminate)
 *   - Tabs (Inactive, Hovered, Active underline)
 *   - Navigation items (Inactive, Active pill + icon)
 *   - Icon buttons (Refresh, Trash, Settings)
 *   - Split button (Action + divider + chevron)
 *   - Tooltip (floating rounded card)
 *   - Separator (horizontal / vertical hairline)
 *
 * C99 freestanding. Zero dynamic heap allocation. Zero floating point.
 */

#ifndef OWDS_UI_H
#define OWDS_UI_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "owwm64.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── Control States ───────────────────────────────────────────── */

typedef enum {
    OWDS_STATE_DEFAULT = 0,
    OWDS_STATE_HOVERED,
    OWDS_STATE_PRESSED,
    OWDS_STATE_FOCUSED,
    OWDS_STATE_DISABLED
} owds_ctrl_state_t;

typedef enum {
    OWDS_CHECK_OFF = 0,
    OWDS_CHECK_ON,
    OWDS_CHECK_INDETERMINATE
} owds_check_state_t;

typedef enum {
    OWDS_ICON_NONE = 0,
    OWDS_ICON_REFRESH,
    OWDS_ICON_TRASH,
    OWDS_ICON_SETTINGS,
    OWDS_ICON_FILE,
    OWDS_ICON_FOLDER,
    OWDS_ICON_SEARCH
} owds_icon_kind_t;

/* ── Theme & Design Tokens (0x00RRGGBB) ───────────────────────── */

typedef struct {
    uint32_t bg;
    uint32_t heading_fg;
    uint32_t label_fg;
    uint32_t text_fg;
    uint32_t text_muted_fg;
    uint32_t text_disabled_fg;

    /* Neutral surface / border tokens */
    uint32_t ctrl_bg;
    uint32_t ctrl_hover_bg;
    uint32_t ctrl_pressed_bg;
    uint32_t ctrl_disabled_bg;
    uint32_t ctrl_border;
    uint32_t ctrl_hover_border;
    uint32_t ctrl_focus_border;
    uint32_t ctrl_disabled_border;
    uint32_t track_bg;
    uint32_t separator;

    /* Customizable accent palette (grey by default; replace with any color) */
    uint32_t accent;
    uint32_t accent_hover;
    uint32_t accent_pressed;
    uint32_t accent_fg;
    uint32_t accent_soft_bg;
    uint32_t accent_ring;

    /* Tooltip */
    uint32_t tooltip_bg;
    uint32_t tooltip_border;
    uint32_t tooltip_fg;

    /* Corner radii (px) */
    int32_t  radius_sm;
    int32_t  radius_md;
} owds_ui_theme_t;

owds_ui_theme_t owds_ui_theme_default(void);
void            owds_ui_set_accent(owds_ui_theme_t *theme, uint32_t accent_rgb);

/* ── Drawing Context ──────────────────────────────────────────── */

typedef struct {
    owwm_surface_t        *dst;
    const owwm_rect_t     *clip;
    const owds_ui_theme_t *theme;
    const owwm_font_set_t *fonts;
} owds_ui_ctx_t;

/* ── Core Controls ────────────────────────────────────────────── */

void owds_ui_draw_button(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                         const char *label, owds_ctrl_state_t state,
                         bool is_accent, uint32_t custom_accent);

void owds_ui_draw_slider(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                         int32_t value_0_1000, owds_ctrl_state_t state,
                         uint32_t custom_accent);

void owds_ui_draw_textbox(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                          const char *text, const char *placeholder,
                          owds_ctrl_state_t state, bool is_search,
                          bool show_caret);

void owds_ui_draw_radio(const owds_ui_ctx_t *ctx, int32_t x, int32_t y,
                        const char *label, bool checked,
                        owds_ctrl_state_t state, uint32_t custom_accent);

void owds_ui_draw_checkbox(const owds_ui_ctx_t *ctx, int32_t x, int32_t y,
                           const char *label, owds_check_state_t check,
                           owds_ctrl_state_t state, uint32_t custom_accent);

void owds_ui_draw_toggle(const owds_ui_ctx_t *ctx, int32_t x, int32_t y,
                         const char *label, bool on,
                         owds_ctrl_state_t state, uint32_t custom_accent);

/* ── Additional Controls ──────────────────────────────────────── */

void owds_ui_draw_dropdown(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                           const char *text, owds_ctrl_state_t state);

void owds_ui_draw_numeric_input(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                                const char *value_text, owds_ctrl_state_t state);

void owds_ui_draw_spin_buttons(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                               owds_ctrl_state_t up_state,
                               owds_ctrl_state_t down_state);

void owds_ui_draw_progress(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                           int32_t value_0_1000, bool indeterminate,
                           int32_t phase_0_1000, uint32_t custom_accent);

void owds_ui_draw_tab(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                      const char *label, bool active,
                      owds_ctrl_state_t state, uint32_t custom_accent);

void owds_ui_draw_nav_item(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                           const char *label, owds_icon_kind_t icon,
                           bool active, owds_ctrl_state_t state,
                           uint32_t custom_accent);

void owds_ui_draw_icon_button(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                              owds_icon_kind_t icon, owds_ctrl_state_t state);

void owds_ui_draw_split_button(const owds_ui_ctx_t *ctx, owwm_rect_t rect,
                               const char *label, owds_ctrl_state_t main_state,
                               owds_ctrl_state_t drop_state);

void owds_ui_draw_tooltip(const owds_ui_ctx_t *ctx, int32_t x, int32_t y,
                          const char *text);

void owds_ui_draw_separator(const owds_ui_ctx_t *ctx, int32_t x0, int32_t y0,
                            int32_t x1, int32_t y1);

/* ── Hit-Testing Utility ──────────────────────────────────────── */

bool owds_ui_point_in_rect(owwm_rect_t r, int32_t x, int32_t y);

#ifdef __cplusplus
}
#endif
#endif /* OWDS_UI_H */
