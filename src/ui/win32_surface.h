#ifndef XPODS_UI_WIN32_SURFACE_H
#define XPODS_UI_WIN32_SURFACE_H

#include "common/win32_sync.h"
#include "cui/cui.h"
#include "cui/cui_render.h"
#include "ui/theme.h"

#define WP_MAIN_WIDTH_DIP       400
#define WP_MAIN_MIN_HEIGHT_DIP  480
#define WP_MAIN_MAX_HEIGHT_DIP  960
#define WP_MAIN_RESIZE_STRIP    4
#define WP_POPUP_WIDTH_DIP      320
#define WP_POPUP_MARGIN_DIP     12
#define WP_OSD_MARGIN_DIP       24

#define WP_WM_TRAY (WM_APP + 1)
#define WP_WM_WAKE (WM_APP + 2)

#define WP_TRAY_CMD_OPEN    1
#define WP_TRAY_CMD_STARTUP 2
#define WP_TRAY_CMD_QUIT    3

/* ---- Hidden host window (broadcasts, hotkeys, tray icon, wake messages) ---- */
typedef struct wp_host_callbacks {
    void (*on_colors_changed)(void *ctx);
    void (*on_display_changed)(void *ctx);
    void (*on_hotkey)(void *ctx, int id);
    void (*on_tray_msg)(void *ctx, UINT msg);
    void (*on_wake)(void *ctx);
    void (*on_timer)(void *ctx, UINT_PTR timer_id);
    void *ctx;
} wp_host_callbacks_t;

typedef struct wp_host_window wp_host_window_t;

wp_host_window_t *wp_host_window_create(const wp_host_callbacks_t *cbs);
void wp_host_window_destroy(wp_host_window_t *hw);
HWND wp_host_window_hwnd(const wp_host_window_t *hw);
void wp_host_window_post_wake(wp_host_window_t *hw);

bool wp_host_register_hotkey(wp_host_window_t *hw, int id, uint32_t mods, uint32_t vk);
void wp_host_unregister_hotkey(wp_host_window_t *hw, int id);

bool wp_host_tray_set(wp_host_window_t *hw, HICON icon, const wchar_t *tip);
void wp_host_tray_balloon(wp_host_window_t *hw, const wchar_t *title, const wchar_t *body);
void wp_host_tray_remove(wp_host_window_t *hw);

/* Dark-mode Win32 popup menu (uxtheme ordinals 135/136). */
void wp_tray_menu_allow_dark_mode(void);
void wp_tray_menu_flush_themes(void);
int wp_tray_menu_show(HWND owner, const wchar_t *open_lbl, const wchar_t *startup_lbl,
                      bool startup_checked, const wchar_t *quit_lbl);

/* ---- Monitor helpers ---- */
void wp_monitor_primary(RECT *out_work, UINT *out_dpi);
void wp_monitor_at_point(POINT pt, RECT *out_work, UINT *out_dpi);

/* ---- CUI SW-rendered Win32 window (incremental DIBs, 0 MB when destroyed) ---- */
typedef enum wp_win_kind {
    WP_WIN_MAIN  = 0,
    WP_WIN_POPUP = 1
} wp_win_kind_t;

typedef struct wp_cui_window wp_cui_window_t;

typedef struct wp_cui_window_callbacks {
    void (*render)(cui_ctx *ui, void *ctx);
    void (*on_close_requested)(void *ctx);
    void (*on_height_changed)(void *ctx, double height_dip);
    void (*on_scale_changed)(void *ctx);
    void (*on_raw_key)(void *ctx, UINT vk, int mods, bool down, bool repeat, uint32_t mapped_char);
    void *ctx;
} wp_cui_window_callbacks_t;

wp_cui_window_t *wp_cui_window_create(wp_win_kind_t kind, const RECT *bounds,
                                      const wchar_t *title, HICON icon,
                                      const wp_ui_palette_t *pal,
                                      const wp_cui_window_callbacks_t *cbs);
void wp_cui_window_destroy(wp_cui_window_t *w);
void wp_cui_window_close_animated(wp_cui_window_t *w);

HWND wp_cui_window_hwnd(const wp_cui_window_t *w);
cui_ctx *wp_cui_window_ctx(wp_cui_window_t *w);
float wp_cui_window_scale(const wp_cui_window_t *w);

void wp_cui_window_set_theme(wp_cui_window_t *w, const wp_ui_palette_t *pal);
void wp_cui_window_set_bounds(wp_cui_window_t *w, const RECT *bounds);
void wp_cui_window_set_height_dip(wp_cui_window_t *w, double height_dip);
void wp_cui_window_show(wp_cui_window_t *w, bool activate);
void wp_cui_window_hide(wp_cui_window_t *w);
void wp_cui_window_set_cloak(wp_cui_window_t *w, bool cloaked);
void wp_cui_window_minimize(wp_cui_window_t *w);
void wp_cui_window_begin_drag(wp_cui_window_t *w);
void wp_cui_window_invalidate(wp_cui_window_t *w);
void wp_cui_window_render_now(wp_cui_window_t *w);
int64_t wp_cui_windows_tick_all(void);
HANDLE wp_cui_vblank_event(void);
void wp_cui_vblank_shutdown(void);

#endif /* XPODS_UI_WIN32_SURFACE_H */
