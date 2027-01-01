/*
 * owwm.c - OpenWindows Window Manager Main Process (.owx)
 *
 * Runs the real DWM-style window manager and reports window hierarchy,
 * types (NORMAL, UTILITY, DIALOG, POPUP), snapping capability, and focus
 * over the Ring 3 console (Software/owx_gate.h).
 *
 * C99 freestanding. Zero dynamic heap allocation.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../../DLL/owwm64/owwm64.h"
#include "../../Extensions/ow_distro.h"
#include "../owx_gate.h"

static owwm_desktop_t g_desktop;

static const char *owwm_type_name(owwm_window_type_t t)
{
    switch (t) {
    case OWWM_WIN_DIALOG:  return "dialog";
    case OWWM_WIN_UTILITY: return "utility";
    case OWWM_WIN_POPUP:   return "popup";
    case OWWM_WIN_NORMAL:
    default:               return "normal";
    }
}

static void owwm_desktop_report(const owwm_desktop_t *desk)
{
    uint32_t i;

    owx_puts("owwm: desktop holds ");
    owx_put_u64(desk->window_count);
    owx_puts(" window(s); focused id ");
    owx_put_u64(desk->focused_window_id);
    owx_puts("\r\n");

    for (i = 0u; i < desk->z_count; i++) {
        uint32_t wid = desk->z_order[i];
        uint32_t j;
        for (j = 0u; j < OWWM_MAX_WINDOWS; j++) {
            const owwm_window_t *w = &desk->windows[j];
            if (w->window_id != wid) continue;

            owx_puts("  [");
            owx_put_u64(w->window_id);
            owx_puts("] (");
            owx_puts(owwm_type_name(w->type));
            owx_puts(") '");
            owx_puts(w->title);
            owx_puts("' at (");
            owx_put_i64(w->bounds.x);
            owx_puts(", ");
            owx_put_i64(w->bounds.y);
            owx_puts(") ");
            owx_put_i64(w->bounds.width);
            owx_puts("x");
            owx_put_i64(w->bounds.height);
            if (w->flags & OWWM_WIN_FLAG_RESIZABLE) owx_puts(" [resize]");
            if (w->flags & OWWM_WIN_FLAG_SNAPPABLE) owx_puts(" [snap]");
            if (w->flags & OWWM_WIN_FLAG_MODAL)     owx_puts(" [modal]");
            if (w->is_focused)                      owx_puts(" [focus]");
            owx_puts("\r\n");
            break;
        }
    }
}

int owwm_main(int argc, const char *const argv[])
{
    int32_t main_id;
    int32_t tools_id;
    int32_t dlg_id;

    (void)argc;
    (void)argv;

    owx_puts("owwm: " OW_DISTRO_NAME " window manager + compositor\r\n");

    owwm64_init(&g_desktop);
    owwm64_set_work_area(&g_desktop, 0, 0, 1024, 576);

    main_id = owwm64_create_window_ex(
        &g_desktop, 1u, OWWM_WIN_NORMAL, 0u,
        "OWPaint \xE2\x80\x94 Untitled Canvas", 80, 48, 620, 420,
        OWWM_WIN_FLAG_NONE);
    if (main_id > 0) {
        owwm64_snap_window(&g_desktop, (uint32_t)main_id, OWWM_SNAP_LEFT);
    }

    tools_id = owwm64_create_window_ex(
        &g_desktop, 1u, OWWM_WIN_UTILITY, (uint32_t)main_id,
        "Tools", 18, 56, 130, 280, OWWM_WIN_FLAG_NONE);
    (void)tools_id;

    dlg_id = owwm64_create_window_ex(
        &g_desktop, 1u, OWWM_WIN_DIALOG, (uint32_t)main_id,
        "Export Image", 560, 180, 320, 180, OWWM_WIN_FLAG_MODAL);
    (void)dlg_id;

    owwm_desktop_report(&g_desktop);

    return (g_desktop.window_count == 3u) ? 0 : 1;
}
