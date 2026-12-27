#include "ui/win32_surface.h"
#include "ui/art.h"
#include <shellapi.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_COLOR_DEFAULT
#define DWMWA_COLOR_DEFAULT 0xFFFFFFFFu
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
#ifndef DWMWA_CLOAK
#define DWMWA_CLOAK 13
#endif

typedef LONG (WINAPI *rtl_get_version_fn)(OSVERSIONINFOEXW *);

static bool is_windows_11(void) {
    static int cached = -1;
    if (cached >= 0) return cached != 0;
    bool win11 = false;
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    if (nt) {
        rtl_get_version_fn fn = (rtl_get_version_fn)(void *)GetProcAddress(nt, "RtlGetVersion");
        if (fn) {
            OSVERSIONINFOEXW vi;
            memset(&vi, 0, sizeof(vi));
            vi.dwOSVersionInfoSize = sizeof(vi);
            if (fn(&vi) == 0) {
                win11 = (vi.dwMajorVersion > 10) ||
                        (vi.dwMajorVersion == 10 && vi.dwBuildNumber >= 22000);
            }
        }
    }
    cached = win11 ? 1 : 0;
    return win11;
}

static void compute_win11_pads(bool layered, float scale, int *pl, int *pt, int *pr, int *pb) {
    if (!layered) {
        if (pl) *pl = 0;
        if (pt) *pt = 0;
        if (pr) *pr = 0;
        if (pb) *pb = 0;
        return;
    }
    float s = (scale > 0.0f) ? scale : 1.0f;
    int px = (int)roundf(22.0f * s);
    if (pl) *pl = px;
    if (pr) *pr = px;
    if (pt) *pt = (int)roundf(16.0f * s);
    if (pb) *pb = (int)roundf(28.0f * s);
}

#define WP_TIMER_REDRAW 7701u

/* ---- Monitor helpers ---- */

typedef HRESULT (WINAPI *get_dpi_for_monitor_fn)(HMONITOR, int, UINT *, UINT *);

static void fill_monitor_info(HMONITOR mon, RECT *out_work, UINT *out_dpi) {
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        *out_work = mi.rcWork;
    } else {
        out_work->left = 0; out_work->top = 0;
        out_work->right = GetSystemMetrics(SM_CXSCREEN);
        out_work->bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    UINT dpi = 96;
    HMODULE shcore = GetModuleHandleW(L"shcore.dll");
    if (!shcore) shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        get_dpi_for_monitor_fn fn = (get_dpi_for_monitor_fn)(void *)GetProcAddress(shcore, "GetDpiForMonitor");
        if (fn) {
            UINT dx = 96, dy = 96;
            if (SUCCEEDED(fn(mon, 0, &dx, &dy)) && dx > 0) dpi = dx;
        }
    }
    *out_dpi = dpi;
}

void wp_monitor_primary(RECT *out_work, UINT *out_dpi) {
    POINT zero = { 0, 0 };
    fill_monitor_info(MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY), out_work, out_dpi);
}

void wp_monitor_at_point(POINT pt, RECT *out_work, UINT *out_dpi) {
    fill_monitor_info(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), out_work, out_dpi);
}

/* ---- Dark mode tray menu ---- */

typedef int (WINAPI *set_preferred_app_mode_fn)(int);
typedef void (WINAPI *flush_menu_themes_fn)(void);
static flush_menu_themes_fn g_flush_menu_themes = NULL;

void wp_tray_menu_allow_dark_mode(void) {
    HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    if (!ux) return;
    set_preferred_app_mode_fn sp = (set_preferred_app_mode_fn)(void *)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    if (sp) (void)sp(1); /* AllowDark */
    g_flush_menu_themes = (flush_menu_themes_fn)(void *)GetProcAddress(ux, MAKEINTRESOURCEA(136));
}

void wp_tray_menu_flush_themes(void) {
    if (g_flush_menu_themes) g_flush_menu_themes();
}

int wp_tray_menu_show(HWND owner, const wchar_t *open_lbl, const wchar_t *startup_lbl,
                      bool startup_checked, const wchar_t *quit_lbl) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return 0;
    AppendMenuW(menu, MF_STRING, WP_TRAY_CMD_OPEN, open_lbl);
    AppendMenuW(menu, MF_STRING | (startup_checked ? MF_CHECKED : 0), WP_TRAY_CMD_STARTUP, startup_lbl);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, WP_TRAY_CMD_QUIT, quit_lbl);
    SetMenuDefaultItem(menu, WP_TRAY_CMD_OPEN, FALSE);

    POINT pt = { 0, 0 };
    GetCursorPos(&pt);
    UINT align = GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
    SetForegroundWindow(owner);
    int cmd = (int)TrackPopupMenuEx(menu, align | TPM_BOTTOMALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
                                    pt.x, pt.y, owner, NULL);
    PostMessageW(owner, WM_NULL, 0, 0);
    DestroyMenu(menu);
    return cmd;
}

/* ---- Host Window ---- */

struct wp_host_window {
    HWND hwnd;
    wp_host_callbacks_t cbs;
    bool tray_added;
};

static const wchar_t g_host_class[] = L"XPodsHostClass";
static bool g_host_class_reg = false;

static LRESULT CALLBACK host_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    wp_host_window_t *hw = (wp_host_window_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        hw = (wp_host_window_t *)cs->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)hw);
        if (hw) hw->hwnd = hwnd;
        return TRUE;
    }
    if (!hw) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_SETTINGCHANGE:
        if (wp == SPI_SETWORKAREA && hw->cbs.on_display_changed) {
            hw->cbs.on_display_changed(hw->cbs.ctx);
        } else if (lp != 0 && wcscmp((const wchar_t *)lp, L"ImmersiveColorSet") == 0 &&
                   hw->cbs.on_colors_changed) {
            hw->cbs.on_colors_changed(hw->cbs.ctx);
        }
        break;
    case WM_DWMCOLORIZATIONCOLORCHANGED:
        if (hw->cbs.on_colors_changed) hw->cbs.on_colors_changed(hw->cbs.ctx);
        break;
    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED:
        if (hw->cbs.on_display_changed) hw->cbs.on_display_changed(hw->cbs.ctx);
        break;
    case WM_HOTKEY:
        if (hw->cbs.on_hotkey) hw->cbs.on_hotkey(hw->cbs.ctx, (int)wp);
        break;
    case WP_WM_TRAY:
        if (hw->cbs.on_tray_msg) hw->cbs.on_tray_msg(hw->cbs.ctx, (UINT)LOWORD(lp));
        break;
    case WP_WM_WAKE:
        if (hw->cbs.on_wake) hw->cbs.on_wake(hw->cbs.ctx);
        break;
    case WM_TIMER:
        if (hw->cbs.on_timer) hw->cbs.on_timer(hw->cbs.ctx, (UINT_PTR)wp);
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

wp_host_window_t *wp_host_window_create(const wp_host_callbacks_t *cbs) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (!g_host_class_reg) {
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = host_wndproc;
        wc.hInstance = inst;
        wc.lpszClassName = g_host_class;
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return NULL;
        }
        g_host_class_reg = true;
    }
    wp_host_window_t *hw = (wp_host_window_t *)calloc(1, sizeof(*hw));
    if (!hw) return NULL;
    if (cbs) hw->cbs = *cbs;
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, g_host_class, L"XPods", WS_POPUP,
                                0, 0, 0, 0, NULL, NULL, inst, hw);
    if (!hwnd) {
        free(hw);
        return NULL;
    }
    hw->hwnd = hwnd;
    return hw;
}

void wp_host_window_destroy(wp_host_window_t *hw) {
    if (!hw) return;
    wp_host_tray_remove(hw);
    if (hw->hwnd) DestroyWindow(hw->hwnd);
    free(hw);
}

HWND wp_host_window_hwnd(const wp_host_window_t *hw) {
    return hw ? hw->hwnd : NULL;
}

void wp_host_window_post_wake(wp_host_window_t *hw) {
    if (hw && hw->hwnd) PostMessageW(hw->hwnd, WP_WM_WAKE, 0, 0);
}

bool wp_host_register_hotkey(wp_host_window_t *hw, int id, uint32_t mods, uint32_t vk) {
    if (!hw || !hw->hwnd) return false;
    return RegisterHotKey(hw->hwnd, id, mods | MOD_NOREPEAT, vk) != FALSE;
}

void wp_host_unregister_hotkey(wp_host_window_t *hw, int id) {
    if (hw && hw->hwnd) UnregisterHotKey(hw->hwnd, id);
}

bool wp_host_tray_set(wp_host_window_t *hw, HICON icon, const wchar_t *tip) {
    if (!hw || !hw->hwnd) return false;
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = hw->hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WP_WM_TRAY;
    nid.hIcon = icon;
    if (tip) wcsncpy_s(nid.szTip, sizeof(nid.szTip) / sizeof(nid.szTip[0]), tip, _TRUNCATE);
    if (!hw->tray_added) {
        if (!Shell_NotifyIconW(NIM_ADD, &nid)) return false;
        hw->tray_added = true;
        return true;
    }
    return Shell_NotifyIconW(NIM_MODIFY, &nid) != FALSE;
}

void wp_host_tray_balloon(wp_host_window_t *hw, const wchar_t *title, const wchar_t *body) {
    if (!hw || !hw->hwnd || !hw->tray_added) return;
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = hw->hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    if (title) wcsncpy_s(nid.szInfoTitle, 64, title, _TRUNCATE);
    if (body) wcsncpy_s(nid.szInfo, 256, body, _TRUNCATE);
    (void)Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void wp_host_tray_remove(wp_host_window_t *hw) {
    if (!hw || !hw->hwnd || !hw->tray_added) return;
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = hw->hwnd;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    hw->tray_added = false;
}

/* ---- CUI SW-rendered Win32 window ---- */

struct wp_cui_window {
    HWND hwnd;
    wp_win_kind_t kind;
    wp_cui_window_callbacks_t cbs;
    cui_sw_renderer *sw;
    cui_ctx *ui;
    HBITMAP dib;
    void *bits;
    int dib_w;
    int dib_h;
    HDC mem_dc;
    COLORREF bg_color;
    bool dark;
    float scale;
    bool timer_armed;
    bool dest;
    bool tracking_mouse;
    uint64_t last_tick_us;
    uint64_t last_present_us;
    uint64_t frame_us;
    bool dirty_input;
    bool layered_presented;
    HCURSOR cursors[CUI_CURSOR_COUNT];
    cui_cursor last_cursor;
    bool anim_in;
    bool anim_out;
    uint64_t anim_start_us;
    uint32_t anim_dur_ms;
    int anim_target_x;
    int anim_target_y;
    int anim_slide_px;
    BYTE anim_alpha;
    BYTE anim_start_alpha;
    bool in_render;
    bool pending_drag;
    bool pending_minimize;
    bool win11_layered;
    bool active;
    bool shadow_dirty;
    int content_w;
    int content_h;
    uint32_t *content_bits;
    uint32_t *shadow_bits;
    uint8_t *corner_cov;
    uint8_t *corner_b_eff;
    int corner_h;
    int pad_l;
    int pad_t;
    int pad_r;
    int pad_b;
    struct wp_cui_window *next;
};

static wp_cui_window_t *g_windows = NULL;

typedef struct wp_vblank {
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE cv;
    HANDLE thread;
    HANDLE event;
    volatile LONG64 seq;
    volatile LONG failed;
    double min_period;
    bool active;
    bool shutdown;
} wp_vblank_t;

static wp_vblank_t *g_vblank = NULL;
static LONG64 g_last_vblank_seq = 0;
static bool g_vblank_active = false;
static uint64_t g_last_vblank_render_us = 0;

static DWORD WINAPI wp_vblank_thread(LPVOID arg) {
    wp_vblank_t *vb = (wp_vblank_t *)arg;
    int fast_streak = 0;
    for (;;) {
        EnterCriticalSection(&vb->lock);
        bool slept = false;
        while (!vb->shutdown && !vb->active) {
            slept = true;
            SleepConditionVariableCS(&vb->cv, &vb->lock, INFINITE);
        }
        bool stop = vb->shutdown;
        double min_period = vb->min_period > 0.0 ? vb->min_period : (0.5 / 480.0);
        LeaveCriticalSection(&vb->lock);
        if (stop) break;
        if (slept) fast_streak = 0;
        uint64_t t0_us = wp_now_us();
        HRESULT hr = DwmFlush();
        double elapsed_s = (double)(wp_now_us() - t0_us) / 1000000.0;
        bool no_wait = false;
        if (SUCCEEDED(hr)) {
            if (elapsed_s < min_period) {
                if (++fast_streak >= 6) no_wait = true;
            } else {
                fast_streak = 0;
            }
        }
        if (FAILED(hr) || no_wait) {
            InterlockedExchange(&vb->failed, 1);
            EnterCriticalSection(&vb->lock);
            vb->active = false;
            LeaveCriticalSection(&vb->lock);
            SetEvent(vb->event);
            break;
        }
        InterlockedIncrement64(&vb->seq);
        SetEvent(vb->event);
    }
    return 0;
}

static wp_vblank_t *wp_vblank_ensure(void) {
    if (g_vblank) return g_vblank;
    wp_vblank_t *vb = (wp_vblank_t *)calloc(1, sizeof(*vb));
    if (!vb) return NULL;
    vb->event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!vb->event) {
        free(vb);
        return NULL;
    }
    InitializeCriticalSection(&vb->lock);
    InitializeConditionVariable(&vb->cv);
    vb->min_period = 0.5 / 480.0;
    vb->thread = CreateThread(NULL, 0, wp_vblank_thread, vb, 0, NULL);
    if (!vb->thread) {
        DeleteCriticalSection(&vb->lock);
        CloseHandle(vb->event);
        free(vb);
        return NULL;
    }
    g_vblank = vb;
    return vb;
}

static void wp_vblank_set_active(bool active, double min_period) {
    wp_vblank_t *vb = g_vblank;
    if (!vb) return;
    EnterCriticalSection(&vb->lock);
    if (min_period > 0.0) vb->min_period = min_period;
    bool wake = active && !vb->active;
    vb->active = active;
    LeaveCriticalSection(&vb->lock);
    if (wake) WakeAllConditionVariable(&vb->cv);
}

HANDLE wp_cui_vblank_event(void) {
    wp_vblank_t *vb = g_vblank;
    if (!vb || InterlockedCompareExchange(&vb->failed, 0, 0) != 0) return NULL;
    return vb->event;
}

void wp_cui_vblank_shutdown(void) {
    wp_vblank_t *vb = g_vblank;
    if (!vb) return;
    EnterCriticalSection(&vb->lock);
    vb->shutdown = true;
    vb->active = false;
    LeaveCriticalSection(&vb->lock);
    WakeAllConditionVariable(&vb->cv);
    DWORD wr = WAIT_OBJECT_0;
    if (vb->thread) {
        wr = WaitForSingleObject(vb->thread, 250);
        CloseHandle(vb->thread);
    }
    if (wr == WAIT_OBJECT_0) {
        if (vb->event) CloseHandle(vb->event);
        DeleteCriticalSection(&vb->lock);
        free(vb);
    }
    g_vblank = NULL;
    g_last_vblank_seq = 0;
    g_vblank_active = false;
    g_last_vblank_render_us = 0;
}

static uint64_t query_window_frame_us(HWND hwnd) {
    uint32_t hz = 60u;
    if (hwnd) {
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW mi;
        memset(&mi, 0, sizeof(mi));
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, (MONITORINFO *)&mi)) {
            DEVMODEW dm;
            memset(&dm, 0, sizeof(dm));
            dm.dmSize = sizeof(dm);
            if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) {
                hz = dm.dmDisplayFrequency;
            }
        }
    }
    if (hz < 30u) hz = 30u;
    if (hz > 144u) hz = 144u;
    return 1000000ULL / (uint64_t)hz;
}

static const wchar_t g_cui_class[] = L"XPodsCuiWindowClass";
static bool g_cui_class_reg = false;

static void set_dwm_int(HWND hwnd, int attr, int val) {
    DwmSetWindowAttribute(hwnd, (DWORD)attr, &val, sizeof(val));
}

static COLORREF to_colorref(cui_color c) {
    return RGB(c.r, c.g, c.b);
}

static void free_dib(wp_cui_window_t *w) {
    if (w->mem_dc) {
        DeleteDC(w->mem_dc);
        w->mem_dc = NULL;
    }
    if (w->dib) {
        DeleteObject(w->dib);
        w->dib = NULL;
    }
    w->bits = NULL;
    w->dib_w = 0;
    w->dib_h = 0;
    free(w->content_bits);
    w->content_bits = NULL;
    free(w->shadow_bits);
    w->shadow_bits = NULL;
    free(w->corner_cov);
    w->corner_cov = NULL;
    free(w->corner_b_eff);
    w->corner_b_eff = NULL;
    w->corner_h = 0;
    w->content_w = 0;
    w->content_h = 0;
    w->shadow_dirty = true;
    w->layered_presented = false;
}

static bool ensure_dib(wp_cui_window_t *w, int px_w, int px_h) {
    if (px_w <= 0 || px_h <= 0) return false;
    int cw = w->win11_layered ? (px_w - w->pad_l - w->pad_r) : px_w;
    int ch = w->win11_layered ? (px_h - w->pad_t - w->pad_b) : px_h;
    if (cw <= 0 || ch <= 0) return false;
    if (w->dib && w->dib_w == px_w && w->dib_h == px_h &&
        (!w->win11_layered || (w->content_bits && w->shadow_bits && w->content_w == cw && w->content_h == ch))) {
        return true;
    }
    free_dib(w);
    BITMAPINFOHEADER bi;
    memset(&bi, 0, sizeof(bi));
    bi.biSize = sizeof(bi);
    bi.biWidth = px_w;
    bi.biHeight = -px_h; /* top-down */
    bi.biPlanes = 1;
    bi.biBitCount = 32;
    bi.biCompression = BI_RGB;
    HDC screen = GetDC(w->hwnd);
    w->dib = CreateDIBSection(screen, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &w->bits, NULL, 0);
    w->mem_dc = CreateCompatibleDC(screen);
    ReleaseDC(w->hwnd, screen);
    if (!w->dib || !w->mem_dc || !w->bits) {
        free_dib(w);
        return false;
    }
    SelectObject(w->mem_dc, w->dib);
    w->dib_w = px_w;
    w->dib_h = px_h;
    if (w->win11_layered) {
        w->content_bits = (uint32_t *)calloc((size_t)cw * (size_t)ch, 4u);
        w->shadow_bits = (uint32_t *)calloc((size_t)px_w * (size_t)px_h, 4u);
        if (!w->content_bits || !w->shadow_bits) {
            free_dib(w);
            return false;
        }
        w->content_w = cw;
        w->content_h = ch;
        w->shadow_dirty = true;
    }
    /* Force full redraw after buffer resize. */
    if (w->sw) {
        cui_sw_set_incremental(w->sw, false);
        cui_sw_set_incremental(w->sw, true);
    }
    return true;
}

static inline uint8_t wp_div255(unsigned x) {
    unsigned t = x + 128u;
    return (uint8_t)((t + (t >> 8)) >> 8);
}

static float clampf01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static float rounded_rect_sdf(float px, float py, float w, float h, float r) {
    float hx = w * 0.5f;
    float hy = h * 0.5f;
    float rad = r;
    if (rad > hx) rad = hx;
    if (rad > hy) rad = hy;
    float qx = fabsf(px - hx) - (hx - rad);
    float qy = fabsf(py - hy) - (hy - rad);
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float out_d = sqrtf(ox * ox + oy * oy);
    float in_m = qx > qy ? qx : qy;
    float in_d = in_m < 0.0f ? in_m : 0.0f;
    return out_d + in_d - rad;
}

static void box_blur_alpha(uint8_t *src, uint8_t *tmp, int w, int h, int radius) {
    if (radius <= 0 || w <= 0 || h <= 0) return;
    int win = radius * 2 + 1;
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < h; y++) {
            const uint8_t *row = src + (size_t)y * (size_t)w;
            uint8_t *dst = tmp + (size_t)y * (size_t)w;
            int sum = (radius + 1) * (int)row[0];
            for (int x = 1; x <= radius; x++) {
                int cx = (x < w) ? x : (w - 1);
                sum += (int)row[cx];
            }
            for (int x = 0; x < w; x++) {
                dst[x] = (uint8_t)((sum + radius) / win);
                int x_out = x - radius;
                int x_in = x + radius + 1;
                if (x_out < 0) x_out = 0;
                if (x_in >= w) x_in = w - 1;
                sum += (int)row[x_in] - (int)row[x_out];
            }
        }
        for (int x = 0; x < w; x++) {
            int sum = (radius + 1) * (int)tmp[x];
            for (int y = 1; y <= radius; y++) {
                int cy = (y < h) ? y : (h - 1);
                sum += (int)tmp[(size_t)cy * (size_t)w + (size_t)x];
            }
            for (int y = 0; y < h; y++) {
                src[(size_t)y * (size_t)w + (size_t)x] = (uint8_t)((sum + radius) / win);
                int y_out = y - radius;
                int y_in = y + radius + 1;
                if (y_out < 0) y_out = 0;
                if (y_in >= h) y_in = h - 1;
                sum += (int)tmp[(size_t)y_in * (size_t)w + (size_t)x] -
                       (int)tmp[(size_t)y_out * (size_t)w + (size_t)x];
            }
        }
    }
}

static void rebuild_win11_shadow(wp_cui_window_t *w) {
    if (!w || !w->shadow_bits || w->dib_w <= 0 || w->dib_h <= 0) return;
    int tw = w->dib_w;
    int th = w->dib_h;
    int cw = w->content_w;
    int ch = w->content_h;
    size_t npx = (size_t)tw * (size_t)th;
    uint8_t *mask_key = (uint8_t *)calloc(npx, 1u);
    uint8_t *mask_amb = (uint8_t *)calloc(npx, 1u);
    uint8_t *tmp = (uint8_t *)malloc(npx);
    if (!mask_key || !mask_amb || !tmp) {
        free(mask_key);
        free(mask_amb);
        free(tmp);
        return;
    }

    float s = (w->scale > 0.0f) ? w->scale : 1.0f;
    float R = 8.0f * s;
    int key_dy = (int)roundf(8.0f * s);
    int amb_dy = (int)roundf(2.0f * s);
    int key_r = (int)roundf(8.0f * s);
    if (key_r < 2) key_r = 2;
    int amb_r = (int)roundf(2.5f * s);
    if (amb_r < 1) amb_r = 1;
    int corner_i = (int)ceilf(R) + 2;

    for (int y = 0; y < ch; y++) {
        bool corner_row = (y < corner_i || y >= ch - corner_i);
        int ky = y + w->pad_t + key_dy;
        int ay = y + w->pad_t + amb_dy;
        for (int x = 0; x < cw; x++) {
            uint8_t a = 255u;
            if (corner_row && (x < corner_i || x >= cw - corner_i)) {
                float d = rounded_rect_sdf((float)x + 0.5f, (float)y + 0.5f, (float)cw, (float)ch, R);
                a = (uint8_t)roundf(clampf01(0.5f - d) * 255.0f);
            }
            int dx = x + w->pad_l;
            if (dx >= 0 && dx < tw) {
                if (ky >= 0 && ky < th) mask_key[(size_t)ky * (size_t)tw + (size_t)dx] = a;
                if (ay >= 0 && ay < th) mask_amb[(size_t)ay * (size_t)tw + (size_t)dx] = a;
            }
        }
    }

    box_blur_alpha(mask_key, tmp, tw, th, key_r);
    box_blur_alpha(mask_amb, tmp, tw, th, amb_r);

    bool hi = (w->active || w->kind == WP_WIN_POPUP);
    float key_a = w->dark ? (hi ? 96.0f : 52.0f) : (hi ? 52.0f : 26.0f);
    float amb_a = w->dark ? (hi ? 56.0f : 32.0f) : (hi ? 32.0f : 18.0f);

    for (size_t i = 0; i < npx; i++) {
        float ka = ((float)mask_key[i] / 255.0f) * (key_a / 255.0f);
        float aa = ((float)mask_amb[i] / 255.0f) * (amb_a / 255.0f);
        float combined = ka + aa * (1.0f - ka);
        uint32_t sa = (uint32_t)roundf(clampf01(combined) * 255.0f);
        w->shadow_bits[i] = sa << 24;
    }

    free(mask_key);
    free(mask_amb);
    free(tmp);

    if (corner_i > ch / 2) corner_i = ch / 2;
    free(w->corner_cov);
    w->corner_cov = NULL;
    free(w->corner_b_eff);
    w->corner_b_eff = NULL;
    w->corner_h = 0;
    if (corner_i > 0 && cw > 0) {
        size_t lut_sz = (size_t)2 * (size_t)corner_i * (size_t)cw;
        uint8_t *ccov = (uint8_t *)malloc(lut_sz);
        uint8_t *cbeff = (uint8_t *)malloc(lut_sz);
        if (ccov && cbeff) {
            float ba_f = w->dark ? (hi ? 0.16f : 0.08f) : (hi ? 0.18f : 0.10f);
            for (int band = 0; band < 2; band++) {
                for (int r_i = 0; r_i < corner_i; r_i++) {
                    int y = (band == 0) ? r_i : (ch - corner_i + r_i);
                    size_t row_off = (size_t)(band * corner_i + r_i) * (size_t)cw;
                    for (int x = 0; x < cw; x++) {
                        float d = rounded_rect_sdf((float)x + 0.5f, (float)y + 0.5f, (float)cw, (float)ch, R);
                        float cov = clampf01(0.5f - d);
                        if (cov <= 0.0f) {
                            ccov[row_off + (size_t)x] = 0u;
                            cbeff[row_off + (size_t)x] = 0u;
                        } else {
                            float inner_cov = clampf01(-0.5f - d);
                            float border_w = cov - inner_cov;
                            float b_eff = ba_f * (border_w / cov);
                            ccov[row_off + (size_t)x] = (uint8_t)roundf(cov * 255.0f);
                            cbeff[row_off + (size_t)x] = (uint8_t)roundf(clampf01(b_eff) * 255.0f);
                        }
                    }
                }
            }
            w->corner_cov = ccov;
            w->corner_b_eff = cbeff;
            w->corner_h = corner_i;
        } else {
            free(ccov);
            free(cbeff);
        }
    }
    w->shadow_dirty = false;
}

static uint32_t blend_border_opaque(uint32_t px, float br, float bg, float bb, float ba) {
    float sr = (float)((px >> 16) & 0xFFu);
    float sg = (float)((px >> 8) & 0xFFu);
    float sb = (float)(px & 0xFFu);
    float inv = 1.0f - ba;
    uint32_t r = (uint32_t)roundf(sr * inv + br * ba);
    uint32_t g = (uint32_t)roundf(sg * inv + bg * ba);
    uint32_t b = (uint32_t)roundf(sb * inv + bb * ba);
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    return b | (g << 8) | (r << 16) | 0xFF000000u;
}

static void composite_win11_layered(wp_cui_window_t *w, int dx, int dy, int dw, int dh, bool full_frame) {
    if (!w || !w->bits || !w->content_bits || !w->shadow_bits) return;
    if (w->shadow_dirty) {
        rebuild_win11_shadow(w);
        full_frame = true;
    }

    int tw = w->dib_w;
    int th = w->dib_h;
    int cw = w->content_w;
    int ch = w->content_h;
    int x0 = 0, y0 = 0, x1 = cw, y1 = ch;
    if (full_frame) {
        memcpy(w->bits, w->shadow_bits, (size_t)tw * (size_t)th * 4u);
    } else {
        x0 = dx < 0 ? 0 : dx;
        y0 = dy < 0 ? 0 : dy;
        x1 = dx + dw > cw ? cw : dx + dw;
        y1 = dy + dh > ch ? ch : dy + dh;
        if (x1 <= x0 || y1 <= y0) return;
    }

    bool hi = (w->active || w->kind == WP_WIN_POPUP);
    float br = w->dark ? 255.0f : 0.0f;
    float bg = br;
    float bb = br;
    float ba_f = w->dark ? (hi ? 0.16f : 0.08f) : (hi ? 0.18f : 0.10f);
    unsigned br8 = w->dark ? 255u : 0u;
    int corner_i = w->corner_h;

    for (int y = y0; y < y1; y++) {
        size_t row_off = (size_t)(y + w->pad_t) * (size_t)tw + (size_t)w->pad_l;
        uint32_t *dst = (uint32_t *)w->bits + row_off;
        const uint32_t *shd = w->shadow_bits + row_off;
        const uint32_t *src = w->content_bits + (size_t)y * (size_t)cw;
        if (y >= corner_i && y < ch - corner_i) {
            if (x0 == 0) {
                dst[0] = blend_border_opaque(src[0], br, bg, bb, ba_f);
            }
            int mx0 = x0 < 1 ? 1 : x0;
            int mx1 = x1 > cw - 1 ? cw - 1 : x1;
            if (mx1 > mx0) {
                memcpy(dst + mx0, src + mx0, (size_t)(mx1 - mx0) * 4u);
            }
            if (cw > 1 && x1 >= cw) {
                dst[cw - 1] = blend_border_opaque(src[cw - 1], br, bg, bb, ba_f);
            }
        } else if (w->corner_cov && w->corner_b_eff && corner_i > 0) {
            if (!full_frame) {
                memcpy(dst + x0, shd + x0, (size_t)(x1 - x0) * 4u);
            }
            int lut_row = (y < corner_i) ? y : (corner_i + (y - (ch - corner_i)));
            size_t lut_off = (size_t)lut_row * (size_t)cw;
            const uint8_t *cov_row = w->corner_cov + lut_off;
            const uint8_t *beff_row = w->corner_b_eff + lut_off;
            for (int x = x0; x < x1; x++) {
                unsigned cov8 = cov_row[x];
                if (!cov8) continue;
                uint32_t sp = src[x];
                if (cov8 == 255u && beff_row[x] == 0u) {
                    dst[x] = sp | 0xFF000000u;
                    continue;
                }
                unsigned beff8 = beff_row[x];
                unsigned inv_b = 255u - beff8;
                unsigned sr = (sp >> 16) & 0xFFu;
                unsigned sg = (sp >> 8) & 0xFFu;
                unsigned sb = sp & 0xFFu;
                unsigned fg_r = (unsigned)wp_div255(sr * inv_b + br8 * beff8);
                unsigned fg_g = (unsigned)wp_div255(sg * inv_b + br8 * beff8);
                unsigned fg_b = (unsigned)wp_div255(sb * inv_b + br8 * beff8);
                if (cov8 == 255u) {
                    dst[x] = fg_b | (fg_g << 8) | (fg_r << 16) | 0xFF000000u;
                } else {
                    unsigned sa8 = (dst[x] >> 24) & 0xFFu;
                    unsigned inv_c = 255u - cov8;
                    unsigned out_r = (unsigned)wp_div255(fg_r * cov8);
                    unsigned out_g = (unsigned)wp_div255(fg_g * cov8);
                    unsigned out_b = (unsigned)wp_div255(fg_b * cov8);
                    unsigned out_a = cov8 + (unsigned)wp_div255(sa8 * inv_c);
                    if (out_a > 255u) out_a = 255u;
                    dst[x] = out_b | (out_g << 8) | (out_r << 16) | (out_a << 24);
                }
            }
        }
    }
}

static void present_layered(wp_cui_window_t *w, const POINT *pt_dst, const RECT *dirty_rc) {
    if (!w || !w->hwnd || !w->mem_dc || w->dib_w <= 0 || w->dib_h <= 0) return;
    HDC screen = GetDC(NULL);
    SIZE sz = { w->dib_w, w->dib_h };
    POINT pt_src = { 0, 0 };
    BLENDFUNCTION bf;
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = w->anim_alpha;
    bf.AlphaFormat = AC_SRC_ALPHA;
    UPDATELAYEREDWINDOWINFO ulwi;
    memset(&ulwi, 0, sizeof(ulwi));
    ulwi.cbSize = sizeof(ulwi);
    ulwi.hdcDst = screen;
    ulwi.pptDst = (POINT *)pt_dst;
    ulwi.psize = &sz;
    ulwi.hdcSrc = w->mem_dc;
    ulwi.pptSrc = &pt_src;
    ulwi.crKey = 0;
    ulwi.pblend = &bf;
    ulwi.dwFlags = ULW_ALPHA;
    ulwi.prcDirty = (w->layered_presented && !pt_dst) ? dirty_rc : NULL;
    UpdateLayeredWindowIndirect(w->hwnd, &ulwi);
    ReleaseDC(NULL, screen);
    w->layered_presented = true;
}

static int vk_to_mods(void) {
    int m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= CUI_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= CUI_MOD_CTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= CUI_MOD_ALT;
    if ((GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) m |= CUI_MOD_SUPER;
    return m;
}

static int vk_to_wp_mods(void) {
    int m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= WP_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= WP_MOD_CTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= WP_MOD_ALT;
    if ((GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) m |= WP_MOD_WIN;
    return m;
}

static cui_key win_vk_to_cui_key(WPARAM vk) {
    if (vk >= 'A' && vk <= 'Z') return (cui_key)(CUI_KEY_A + (vk - 'A'));
    if (vk >= '0' && vk <= '9') return (cui_key)(CUI_KEY_0 + (vk - '0'));
    if (vk >= VK_F1 && vk <= VK_F12) return (cui_key)(CUI_KEY_F1 + (vk - VK_F1));
    switch (vk) {
    case VK_TAB:    return CUI_KEY_TAB;
    case VK_RETURN: return CUI_KEY_ENTER;
    case VK_ESCAPE: return CUI_KEY_ESCAPE;
    case VK_BACK:   return CUI_KEY_BACKSPACE;
    case VK_DELETE: return CUI_KEY_DELETE;
    case VK_SPACE:  return CUI_KEY_SPACE;
    case VK_LEFT:   return CUI_KEY_LEFT;
    case VK_RIGHT:  return CUI_KEY_RIGHT;
    case VK_UP:     return CUI_KEY_UP;
    case VK_DOWN:   return CUI_KEY_DOWN;
    case VK_HOME:   return CUI_KEY_HOME;
    case VK_END:    return CUI_KEY_END;
    case VK_PRIOR:  return CUI_KEY_PAGE_UP;
    case VK_NEXT:   return CUI_KEY_PAGE_DOWN;
    default:        return CUI_KEY_NONE;
    }
}

static void step_anim_in(wp_cui_window_t *w) {
    if (!w || !w->anim_in || !w->hwnd || w->dest) return;
    uint64_t now_us = wp_now_us();
    float dur_us = (float)w->anim_dur_ms * 1000.0f;
    float u = (dur_us > 0.0f) ? ((float)(now_us >= w->anim_start_us ? now_us - w->anim_start_us : 0ULL) / dur_us) : 1.0f;
    if (u >= 1.0f) {
        u = 1.0f;
        w->anim_in = false;
    }
    float inv = 1.0f - u;
    float ease = 1.0f - inv * inv * inv * inv;
    int y = w->anim_target_y + (int)roundf((float)w->anim_slide_px * (1.0f - ease));
    float at = (u < 0.70f) ? (u / 0.70f) : 1.0f;
    float ae = 1.0f - (1.0f - at) * (1.0f - at);
    BYTE alpha = (BYTE)roundf(255.0f * ae);
    w->anim_alpha = alpha;
    if (w->win11_layered) {
        POINT pt = { w->anim_target_x, y };
        present_layered(w, &pt, NULL);
    } else {
        SetWindowPos(w->hwnd, HWND_TOPMOST, w->anim_target_x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        SetLayeredWindowAttributes(w->hwnd, 0, alpha, LWA_ALPHA);
    }
}

static bool step_anim_out(wp_cui_window_t *w) {
    if (!w || !w->anim_out || !w->hwnd) return false;
    uint64_t now_us = wp_now_us();
    float dur_us = (float)w->anim_dur_ms * 1000.0f;
    float u = (dur_us > 0.0f) ? ((float)(now_us >= w->anim_start_us ? now_us - w->anim_start_us : 0ULL) / dur_us) : 1.0f;
    if (u >= 1.0f) {
        wp_cui_window_destroy(w);
        return true;
    }
    float ease = u * u;
    int y = w->anim_target_y + (int)roundf((float)w->anim_slide_px * ease);
    BYTE alpha = (BYTE)roundf((float)w->anim_start_alpha * (1.0f - ease));
    w->anim_alpha = alpha;
    if (w->win11_layered) {
        POINT pt = { w->anim_target_x, y };
        present_layered(w, &pt, NULL);
    } else {
        SetWindowPos(w->hwnd, HWND_TOPMOST, w->anim_target_x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        SetLayeredWindowAttributes(w->hwnd, 0, alpha, LWA_ALPHA);
    }
    return false;
}

static void schedule_redraw(wp_cui_window_t *w) {
    if (!w || !w->hwnd || !w->ui || w->dest) return;
    if (w->timer_armed) {
        KillTimer(w->hwnd, WP_TIMER_REDRAW);
        w->timer_armed = false;
    }
}

static void run_window_drag(wp_cui_window_t *w) {
    if (!w || !w->hwnd || w->dest) return;
    HWND hwnd = w->hwnd;
    if (GetCapture() == hwnd) ReleaseCapture();
    if (w->ui) {
        cui_input_mouse_button(w->ui, CUI_MOUSE_LEFT, false);
    }
    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    if (IsWindow(hwnd)) {
        wp_cui_window_t *cur = (wp_cui_window_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (cur && !cur->dest && cur->ui) {
            POINT pt;
            if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt)) {
                float s = (cur->scale > 0.0f) ? cur->scale : 1.0f;
                cui_input_mouse_move(cur->ui, (float)(pt.x - cur->pad_l) / s, (float)(pt.y - cur->pad_t) / s);
            }
            cui_input_mouse_button(cur->ui, CUI_MOUSE_LEFT, false);
            wp_cui_window_render_now(cur);
        }
    }
}

void wp_cui_window_render_now(wp_cui_window_t *w) {
    if (!w || !w->hwnd || !w->ui || !w->sw || w->dest || w->anim_out || w->in_render) return;
    RECT rc;
    if (!GetClientRect(w->hwnd, &rc)) return;
    int px_w = rc.right - rc.left;
    int px_h = rc.bottom - rc.top;
    if (px_w <= 0 || px_h <= 0) return;

    UINT dpi = GetDpiForWindow(w->hwnd);
    if (dpi == 0) dpi = 96;
    w->scale = (float)dpi / 96.0f;
    compute_win11_pads(w->win11_layered, w->scale, &w->pad_l, &w->pad_t, &w->pad_r, &w->pad_b);
    if (!ensure_dib(w, px_w, px_h)) return;

    int vis_w = w->win11_layered ? w->content_w : px_w;
    int vis_h = w->win11_layered ? w->content_h : px_h;

    uint64_t now_us = wp_now_us();
    uint64_t step_us = (w->frame_us > 0) ? w->frame_us : 16667ULL;
    uint64_t elapsed_us = (w->last_tick_us != 0 && now_us >= w->last_tick_us) ? (now_us - w->last_tick_us) : step_us;
    float dt;
    if (w->last_tick_us == 0 || elapsed_us > step_us * 3ULL) {
        dt = (float)step_us / 1000000.0f;
    } else {
        dt = (float)elapsed_us / 1000000.0f;
    }
    w->last_tick_us = now_us;
    w->last_present_us = now_us;
    w->dirty_input = false;
    if (dt < 0.002f) dt = 0.002f;
    if (dt > 0.033f) dt = 0.033f;

    w->in_render = true;
    cui_set_viewport(w->ui, (float)vis_w / w->scale, (float)vis_h / w->scale, w->scale);
    cui_begin_frame(w->ui, dt);
    if (w->cbs.render) w->cbs.render(w->ui, w->cbs.ctx);
    cui_end_frame(w->ui);

    const cui_draw_data *dd = cui_get_draw_data(w->ui);
    if (dd) {
        int rects[16][4];
        if (w->win11_layered) {
            bool was_dirty = w->shadow_dirty;
            bool need_full = was_dirty || !w->layered_presented;
            cui_sw_render(w->sw, dd, w->content_bits, vis_w, vis_h, vis_w * 4, CUI_SW_BGRA);
            int nrects = cui_sw_last_damage_rects(w->sw, rects, 16);
            if (nrects > 0 || need_full || w->anim_in) {
                if (need_full) {
                    composite_win11_layered(w, 0, 0, vis_w, vis_h, true);
                    if (!w->anim_in) present_layered(w, NULL, NULL);
                } else {
                    RECT dirty_rc = { w->pad_l + vis_w, w->pad_t + vis_h, w->pad_l, w->pad_t };
                    for (int i = 0; i < nrects; i++) {
                        int rx = rects[i][0], ry = rects[i][1], rw = rects[i][2], rh = rects[i][3];
                        if (rw <= 0 || rh <= 0) continue;
                        composite_win11_layered(w, rx, ry, rw, rh, false);
                        int dl = w->pad_l + rx;
                        int dt_r = w->pad_t + ry;
                        int dr = dl + rw;
                        int db = dt_r + rh;
                        if (dl < dirty_rc.left) dirty_rc.left = dl;
                        if (dt_r < dirty_rc.top) dirty_rc.top = dt_r;
                        if (dr > dirty_rc.right) dirty_rc.right = dr;
                        if (db > dirty_rc.bottom) dirty_rc.bottom = db;
                    }
                    if (!w->anim_in && dirty_rc.right > dirty_rc.left && dirty_rc.bottom > dirty_rc.top) {
                        present_layered(w, NULL, &dirty_rc);
                    }
                }
            }
        } else {
            cui_sw_render(w->sw, dd, w->bits, px_w, px_h, px_w * 4, CUI_SW_BGRA);
            int nrects = cui_sw_last_damage_rects(w->sw, rects, 16);
            if (nrects > 0) {
                HDC hdc = GetDC(w->hwnd);
                if (hdc) {
                    for (int i = 0; i < nrects; i++) {
                        int rx = rects[i][0], ry = rects[i][1], rw = rects[i][2], rh = rects[i][3];
                        if (rw > 0 && rh > 0) BitBlt(hdc, rx, ry, rw, rh, w->mem_dc, rx, ry, SRCCOPY);
                    }
                    ReleaseDC(w->hwnd, hdc);
                }
            }
        }
    }

    cui_cursor cur = cui_get_cursor(w->ui);
    if (cur != w->last_cursor && (int)cur >= 0 && (int)cur < CUI_CURSOR_COUNT) {
        w->last_cursor = cur;
        if (w->cursors[cur]) SetCursor(w->cursors[cur]);
    }
    step_anim_in(w);
    schedule_redraw(w);
    w->in_render = false;

    if (w->pending_minimize) {
        w->pending_minimize = false;
        w->pending_drag = false;
        if (w->ui) {
            cui_input_mouse_button(w->ui, CUI_MOUSE_LEFT, false);
            cui_input_mouse_leave(w->ui);
        }
        ShowWindow(w->hwnd, SW_MINIMIZE);
        return;
    }
    if (w->pending_drag) {
        w->pending_drag = false;
        run_window_drag(w);
        return;
    }
}

static void on_input_render(wp_cui_window_t *w) {
    if (!w || w->dest) return;
    wp_cui_window_render_now(w);
}

static LRESULT CALLBACK cui_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    wp_cui_window_t *w = (wp_cui_window_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        w = (wp_cui_window_t *)cs->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)w);
        if (w) w->hwnd = hwnd;
        return TRUE;
    }
    if (!w || w->dest) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_NCCALCSIZE:
        if (wp) return 0;
        break;
    case WM_ACTIVATE: {
        bool act = (LOWORD(wp) != WA_INACTIVE);
        if (act != w->active) {
            w->active = act;
            if (w->win11_layered) {
                w->shadow_dirty = true;
                on_input_render(w);
            }
        }
        break;
    }
    case WM_NCHITTEST: {
        RECT wr;
        GetWindowRect(hwnd, &wr);
        int lx = GET_X_LPARAM(lp) - wr.left - w->pad_l;
        int ly = GET_Y_LPARAM(lp) - wr.top - w->pad_t;
        int vw = (wr.right - wr.left) - w->pad_l - w->pad_r;
        int vh = (wr.bottom - wr.top) - w->pad_t - w->pad_b;
        if (w->win11_layered && (lx < 0 || ly < 0 || lx >= vw || ly >= vh)) return HTTRANSPARENT;
        if (w->kind == WP_WIN_POPUP) return HTCLIENT;
        int strip = (int)roundf((float)WP_MAIN_RESIZE_STRIP * w->scale);
        if (ly < strip) return HTTOP;
        if (vh - ly <= strip) return HTBOTTOM;
        return HTCLIENT;
    }
    case WM_GETMINMAXINFO:
        if (w->kind == WP_WIN_MAIN) {
            UINT dpi = GetDpiForWindow(hwnd);
            float s = (dpi > 0 ? (float)dpi : 96.0f) / 96.0f;
            int pl = 0, pt = 0, pr = 0, pb = 0;
            compute_win11_pads(w->win11_layered, s, &pl, &pt, &pr, &pb);
            MINMAXINFO *info = (MINMAXINFO *)lp;
            int width = (int)roundf((float)WP_MAIN_WIDTH_DIP * s) + pl + pr;
            info->ptMinTrackSize.x = width;
            info->ptMaxTrackSize.x = width;
            info->ptMinTrackSize.y = (int)roundf((float)WP_MAIN_MIN_HEIGHT_DIP * s) + pt + pb;
            info->ptMaxTrackSize.y = (int)roundf((float)WP_MAIN_MAX_HEIGHT_DIP * s) + pt + pb;
            return 0;
        }
        break;
    case WM_MOUSEACTIVATE:
        if (w->kind == WP_WIN_POPUP) return MA_NOACTIVATE;
        break;
    case WM_CLOSE:
        if (w->cbs.on_close_requested) {
            w->cbs.on_close_requested(w->cbs.ctx);
            return 0;
        }
        break;
    case WM_DPICHANGED: {
        w->frame_us = query_window_frame_us(hwnd);
        if (w->kind == WP_WIN_MAIN) {
            const RECT *nr = (const RECT *)lp;
            SetWindowPos(hwnd, NULL, nr->left, nr->top, nr->right - nr->left, nr->bottom - nr->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        } else if (w->cbs.on_scale_changed) {
            w->cbs.on_scale_changed(w->cbs.ctx);
        }
        on_input_render(w);
        return 0;
    }
    case WM_EXITSIZEMOVE:
        if (w->kind == WP_WIN_MAIN && w->cbs.on_height_changed) {
            RECT wr;
            GetWindowRect(hwnd, &wr);
            int vis_h = (wr.bottom - wr.top) - (w->pad_t + w->pad_b);
            double h_dip = (double)vis_h / (double)(w->scale > 0 ? w->scale : 1.0f);
            w->cbs.on_height_changed(w->cbs.ctx, h_dip);
        }
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (!w->win11_layered) {
            if (w->dib && w->mem_dc) {
                BitBlt(hdc, ps.rcPaint.left, ps.rcPaint.top,
                       ps.rcPaint.right - ps.rcPaint.left,
                       ps.rcPaint.bottom - ps.rcPaint.top,
                       w->mem_dc, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
            } else {
                HBRUSH br = CreateSolidBrush(w->bg_color);
                FillRect(hdc, &ps.rcPaint, br);
                DeleteObject(br);
            }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SIZE:
        on_input_render(w);
        return 0;
    case WM_TIMER:
        if (wp == WP_TIMER_REDRAW) {
            if (w->anim_out) {
                (void)step_anim_out(w);
                return 0;
            }
            wp_cui_window_render_now(w);
            return 0;
        }
        break;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && (int)w->last_cursor >= 0 && (int)w->last_cursor < CUI_CURSOR_COUNT) {
            if (w->cursors[w->last_cursor]) {
                SetCursor(w->cursors[w->last_cursor]);
                return TRUE;
            }
        }
        break;
    case WM_MOUSEMOVE:
        if (w->anim_out) return 0;
        if (!w->tracking_mouse) {
            TRACKMOUSEEVENT tme;
            memset(&tme, 0, sizeof(tme));
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            w->tracking_mouse = true;
        }
        cui_input_mouse_move(w->ui, (float)(GET_X_LPARAM(lp) - w->pad_l) / w->scale,
                             (float)(GET_Y_LPARAM(lp) - w->pad_t) / w->scale);
        w->dirty_input = true;
        return 0;
    case WM_MOUSELEAVE:
        if (w->anim_out) return 0;
        w->tracking_mouse = false;
        cui_input_mouse_leave(w->ui);
        on_input_render(w);
        return 0;
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONDOWN:
        if (w->anim_out) return 0;
        SetCapture(hwnd);
        cui_input_mouse_move(w->ui, (float)(GET_X_LPARAM(lp) - w->pad_l) / w->scale,
                             (float)(GET_Y_LPARAM(lp) - w->pad_t) / w->scale);
        if (w->dirty_input) on_input_render(w);
        cui_input_mouse_button(w->ui, CUI_MOUSE_LEFT, true);
        on_input_render(w);
        return 0;
    case WM_LBUTTONUP:
        if (w->anim_out) return 0;
        if (GetCapture() == hwnd) ReleaseCapture();
        cui_input_mouse_move(w->ui, (float)(GET_X_LPARAM(lp) - w->pad_l) / w->scale,
                             (float)(GET_Y_LPARAM(lp) - w->pad_t) / w->scale);
        cui_input_mouse_button(w->ui, CUI_MOUSE_LEFT, false);
        on_input_render(w);
        return 0;
    case WM_RBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
        if (w->anim_out) return 0;
        cui_input_mouse_button(w->ui, CUI_MOUSE_RIGHT, true);
        on_input_render(w);
        return 0;
    case WM_RBUTTONUP:
        if (w->anim_out) return 0;
        cui_input_mouse_button(w->ui, CUI_MOUSE_RIGHT, false);
        on_input_render(w);
        return 0;
    case WM_MOUSEWHEEL: {
        if (w->anim_out) return 0;
        float dy = (float)GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA * 1.5f;
        cui_input_scroll(w->ui, 0.0f, dy);
        w->dirty_input = true;
        return 0;
    }
    case WM_SETFOCUS:
        cui_input_focus(w->ui, true);
        on_input_render(w);
        return 0;
    case WM_KILLFOCUS:
        cui_input_focus(w->ui, false);
        on_input_render(w);
        return 0;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        if (!w->anim_out && !w->in_render && w->ui) {
            cui_input_mouse_button(w->ui, CUI_MOUSE_LEFT, false);
            cui_input_mouse_button(w->ui, CUI_MOUSE_RIGHT, false);
            on_input_render(w);
        }
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        if (w->anim_out) return 0;
        bool repeat = (lp & (1L << 30)) != 0;
        if (w->cbs.on_raw_key) {
            uint32_t ch = MapVirtualKeyW((UINT)wp, MAPVK_VK_TO_CHAR) & 0xFFFFu;
            w->cbs.on_raw_key(w->cbs.ctx, (UINT)wp, vk_to_wp_mods(), true, repeat, ch);
        }
        cui_key ck = win_vk_to_cui_key(wp);
        if (ck != CUI_KEY_NONE) cui_input_key(w->ui, ck, true, vk_to_mods());
        on_input_render(w);
        return 0;
    }
    case WM_KEYUP:
    case WM_SYSKEYUP: {
        if (w->anim_out) return 0;
        if (w->cbs.on_raw_key) {
            uint32_t ch = MapVirtualKeyW((UINT)wp, MAPVK_VK_TO_CHAR) & 0xFFFFu;
            w->cbs.on_raw_key(w->cbs.ctx, (UINT)wp, vk_to_wp_mods(), false, false, ch);
        }
        cui_key ck = win_vk_to_cui_key(wp);
        if (ck != CUI_KEY_NONE) cui_input_key(w->ui, ck, false, vk_to_mods());
        on_input_render(w);
        return 0;
    }
    case WM_CHAR:
        if (w->anim_out) return 0;
        if (wp >= 0x20 && wp != 0x7F) {
            wchar_t wc_in[2] = { (wchar_t)wp, 0 };
            char utf8[8];
            int n = WideCharToMultiByte(CP_UTF8, 0, wc_in, 1, utf8, (int)sizeof(utf8) - 1, NULL, NULL);
            if (n > 0) {
                utf8[n] = '\0';
                cui_input_text(w->ui, utf8);
                on_input_render(w);
            }
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

wp_cui_window_t *wp_cui_window_create(wp_win_kind_t kind, const RECT *bounds,
                                      const wchar_t *title, HICON icon,
                                      const wp_ui_palette_t *pal,
                                      const wp_cui_window_callbacks_t *cbs) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (!g_cui_class_reg) {
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.style = 0;
        wc.lpfnWndProc = cui_wndproc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = g_cui_class;
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return NULL;
        }
        g_cui_class_reg = true;
    }

    wp_cui_window_t *w = (wp_cui_window_t *)calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->kind = kind;
    if (cbs) w->cbs = *cbs;
    w->scale = 1.0f;
    w->dark = pal ? pal->dark : false;
    w->bg_color = pal ? to_colorref(kind == WP_WIN_POPUP ? pal->surface_flyout : pal->bg_window)
                      : RGB(242, 242, 244);

    w->cursors[CUI_CURSOR_ARROW]       = LoadCursorW(NULL, IDC_ARROW);
    w->cursors[CUI_CURSOR_HAND]        = LoadCursorW(NULL, IDC_HAND);
    w->cursors[CUI_CURSOR_TEXT]        = LoadCursorW(NULL, IDC_IBEAM);
    w->cursors[CUI_CURSOR_RESIZE_EW]   = LoadCursorW(NULL, IDC_SIZEWE);
    w->cursors[CUI_CURSOR_RESIZE_NS]   = LoadCursorW(NULL, IDC_SIZENS);
    w->cursors[CUI_CURSOR_MOVE]        = LoadCursorW(NULL, IDC_SIZEALL);
    w->cursors[CUI_CURSOR_NOT_ALLOWED] = LoadCursorW(NULL, IDC_NO);

    w->sw = cui_sw_create();
    if (!w->sw) {
        free(w);
        return NULL;
    }
    cui_sw_set_incremental(w->sw, true);

    cui_ctx_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.renderer = cui_sw_iface(w->sw);
    desc.theme = w->dark ? CUI_THEME_DARK : CUI_THEME_LIGHT;
    w->ui = cui_create(&desc);
    if (!w->ui) {
        cui_sw_destroy(w->sw);
        free(w);
        return NULL;
    }
    if (pal) wp_theme_apply_cui(w->ui, pal, true);

    w->win11_layered = !is_windows_11();
    w->active = (kind == WP_WIN_MAIN);
    w->shadow_dirty = true;

    DWORD style = (kind == WP_WIN_POPUP)
        ? (WS_POPUP | WS_THICKFRAME)
        : (WS_OVERLAPPED | WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX);
    DWORD ex_style = (kind == WP_WIN_POPUP)
        ? (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED)
        : (w->win11_layered ? WS_EX_LAYERED : 0);

    int x = bounds ? bounds->left : CW_USEDEFAULT;
    int y = bounds ? bounds->top : CW_USEDEFAULT;
    int bw = bounds ? (bounds->right - bounds->left) : WP_MAIN_WIDTH_DIP;
    int bh = bounds ? (bounds->bottom - bounds->top) : 640;

    if (w->win11_layered) {
        RECT work;
        UINT init_dpi = 96;
        if (bounds) {
            POINT c = { (bounds->left + bounds->right) / 2, (bounds->top + bounds->bottom) / 2 };
            wp_monitor_at_point(c, &work, &init_dpi);
        } else {
            wp_monitor_primary(&work, &init_dpi);
        }
        w->scale = (init_dpi > 0 ? (float)init_dpi : 96.0f) / 96.0f;
        compute_win11_pads(true, w->scale, &w->pad_l, &w->pad_t, &w->pad_r, &w->pad_b);
        if (bounds) {
            x -= w->pad_l;
            y -= w->pad_t;
        }
        bw += w->pad_l + w->pad_r;
        bh += w->pad_t + w->pad_b;
    }

    HWND hwnd = CreateWindowExW(ex_style, g_cui_class, title ? title : L"XPods",
                                style, x, y, bw, bh, NULL, NULL, inst, w);
    if (!hwnd) {
        cui_destroy(w->ui);
        cui_sw_destroy(w->sw);
        free(w);
        return NULL;
    }
    w->hwnd = hwnd;
    if (kind == WP_WIN_POPUP) {
        w->anim_alpha = 0;
        if (!w->win11_layered) SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);
    } else {
        w->anim_alpha = 255;
    }
    if (icon) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)icon);
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)icon);
    }
    set_dwm_int(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, w->dark ? 1 : 0);
    if (!w->win11_layered) {
        set_dwm_int(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, DWMWCP_ROUND);
        set_dwm_int(hwnd, DWMWA_BORDER_COLOR, (int)DWMWA_COLOR_DEFAULT);
        MARGINS margins = { 0, 0, 0, 1 };
        DwmExtendFrameIntoClientArea(hwnd, &margins);
    }
    SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    UINT dpi = GetDpiForWindow(hwnd);
    if (dpi > 0) w->scale = (float)dpi / 96.0f;
    compute_win11_pads(w->win11_layered, w->scale, &w->pad_l, &w->pad_t, &w->pad_r, &w->pad_b);
    w->frame_us = query_window_frame_us(hwnd);
    w->next = g_windows;
    g_windows = w;
    (void)wp_vblank_ensure();
    return w;
}

void wp_cui_window_destroy(wp_cui_window_t *w) {
    if (!w) return;
    wp_cui_window_t **pp = &g_windows;
    while (*pp) {
        if (*pp == w) {
            *pp = w->next;
            break;
        }
        pp = &(*pp)->next;
    }
    w->next = NULL;
    w->dest = true;
    if (w->hwnd) {
        if (w->timer_armed) KillTimer(w->hwnd, WP_TIMER_REDRAW);
        SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, 0);
        DestroyWindow(w->hwnd);
        w->hwnd = NULL;
    }
    free_dib(w);
    if (w->ui) {
        wp_art_invalidate_ctx(w->ui);
        cui_destroy(w->ui);
        w->ui = NULL;
    }
    if (w->sw) {
        cui_sw_destroy(w->sw);
        w->sw = NULL;
    }
    free(w);
}

void wp_cui_window_close_animated(wp_cui_window_t *w) {
    if (!w) return;
    if (w->kind != WP_WIN_POPUP || !w->hwnd || !IsWindowVisible(w->hwnd) || w->dest) {
        wp_cui_window_destroy(w);
        return;
    }
    memset(&w->cbs, 0, sizeof(w->cbs));
    LONG_PTR ex = GetWindowLongPtrW(w->hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(w->hwnd, GWL_EXSTYLE, ex | WS_EX_TRANSPARENT);
    RECT wr;
    GetWindowRect(w->hwnd, &wr);
    float s = (w->scale > 0.0f) ? w->scale : 1.0f;
    w->anim_in = false;
    w->anim_out = true;
    w->anim_start_us = wp_now_us();
    w->last_present_us = w->anim_start_us;
    w->anim_dur_ms = 140u;
    w->anim_target_x = wr.left;
    w->anim_target_y = wr.top;
    w->anim_slide_px = (int)roundf(14.0f * s);
    w->anim_start_alpha = w->anim_alpha > 0 ? w->anim_alpha : 255;
    if (w->timer_armed) {
        KillTimer(w->hwnd, WP_TIMER_REDRAW);
        w->timer_armed = false;
    }
    PostMessageW(w->hwnd, WM_NULL, 0, 0);
}

HWND wp_cui_window_hwnd(const wp_cui_window_t *w) {
    return w ? w->hwnd : NULL;
}

cui_ctx *wp_cui_window_ctx(wp_cui_window_t *w) {
    return w ? w->ui : NULL;
}

float wp_cui_window_scale(const wp_cui_window_t *w) {
    return w ? w->scale : 1.0f;
}

void wp_cui_window_set_theme(wp_cui_window_t *w, const wp_ui_palette_t *pal) {
    if (!w || !pal) return;
    w->dark = pal->dark;
    w->shadow_dirty = true;
    w->bg_color = to_colorref(w->kind == WP_WIN_POPUP ? pal->surface_flyout : pal->bg_window);
    if (w->hwnd) set_dwm_int(w->hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, w->dark ? 1 : 0);
    if (w->ui) wp_theme_apply_cui(w->ui, pal, false);
    wp_cui_window_invalidate(w);
}

void wp_cui_window_set_bounds(wp_cui_window_t *w, const RECT *bounds) {
    if (!w || !w->hwnd || !bounds) return;
    int bx = bounds->left - w->pad_l;
    int by = bounds->top - w->pad_t;
    int bw = (bounds->right - bounds->left) + w->pad_l + w->pad_r;
    int bh = (bounds->bottom - bounds->top) + w->pad_t + w->pad_b;
    if (w->anim_in) {
        w->anim_target_x = bx;
        w->anim_target_y = by;
        uint64_t now_us = wp_now_us();
        float dur_us = (float)w->anim_dur_ms * 1000.0f;
        float u = (dur_us > 0.0f) ? ((float)(now_us >= w->anim_start_us ? now_us - w->anim_start_us : 0ULL) / dur_us) : 1.0f;
        if (u > 1.0f) u = 1.0f;
        float inv = 1.0f - u;
        float ease = 1.0f - inv * inv * inv * inv;
        int y = w->anim_target_y + (int)roundf((float)w->anim_slide_px * (1.0f - ease));
        SetWindowPos(w->hwnd, HWND_TOPMOST, bx, y, bw, bh, SWP_NOACTIVATE);
        return;
    }
    SetWindowPos(w->hwnd, NULL, bx, by, bw, bh,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

void wp_cui_window_set_height_dip(wp_cui_window_t *w, double height_dip) {
    if (!w || !w->hwnd) return;
    if (height_dip < WP_MAIN_MIN_HEIGHT_DIP) height_dip = WP_MAIN_MIN_HEIGHT_DIP;
    if (height_dip > WP_MAIN_MAX_HEIGHT_DIP) height_dip = WP_MAIN_MAX_HEIGHT_DIP;
    RECT wr, work;
    UINT dpi = 96;
    GetWindowRect(w->hwnd, &wr);
    POINT c = { (wr.left + wr.right) / 2, (wr.top + wr.bottom) / 2 };
    wp_monitor_at_point(c, &work, &dpi);
    float s = (float)dpi / 96.0f;
    int pl = 0, pt = 0, pr = 0, pb = 0;
    compute_win11_pads(w->win11_layered, s, &pl, &pt, &pr, &pb);
    int h = (int)ceil(height_dip * (double)s) + pt + pb;
    int max_h = (work.bottom - work.top) + pt + pb;
    if (h > max_h) h = max_h;
    int old_h = wr.bottom - wr.top;
    int top = wr.top - (h - old_h) / 2;
    if (top < work.top - pt) top = work.top - pt;
    if (top + h > work.bottom + pb) top = work.bottom + pb - h;
    SetWindowPos(w->hwnd, NULL, wr.left, top, wr.right - wr.left, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

void wp_cui_window_show(wp_cui_window_t *w, bool activate) {
    if (!w || !w->hwnd) return;
    if (activate) {
        if (w->win11_layered) wp_cui_window_render_now(w);
        ShowWindow(w->hwnd, IsIconic(w->hwnd) ? SW_RESTORE : SW_SHOW);
        BringWindowToTop(w->hwnd);
        SetForegroundWindow(w->hwnd);
    } else if (w->kind == WP_WIN_POPUP) {
        if (!IsWindowVisible(w->hwnd)) {
            RECT wr;
            GetWindowRect(w->hwnd, &wr);
            float s = (w->scale > 0.0f) ? w->scale : 1.0f;
            w->anim_in = true;
            w->anim_out = false;
            w->anim_start_us = wp_now_us();
            w->anim_dur_ms = 220u;
            w->anim_target_x = wr.left;
            w->anim_target_y = wr.top;
            w->anim_slide_px = (int)roundf(24.0f * s);
            w->anim_alpha = 0;
            if (w->win11_layered) {
                wp_cui_window_render_now(w);
                SetWindowPos(w->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                return;
            }
            SetLayeredWindowAttributes(w->hwnd, 0, 0, LWA_ALPHA);
            SetWindowPos(w->hwnd, HWND_TOPMOST, w->anim_target_x,
                         w->anim_target_y + w->anim_slide_px, 0, 0,
                         SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else {
            SetWindowPos(w->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
    } else {
        if (w->win11_layered) wp_cui_window_render_now(w);
        ShowWindow(w->hwnd, SW_SHOWNOACTIVATE);
    }
    wp_cui_window_render_now(w);
}

void wp_cui_window_hide(wp_cui_window_t *w) {
    if (!w || !w->hwnd) return;
    if (w->timer_armed) {
        KillTimer(w->hwnd, WP_TIMER_REDRAW);
        w->timer_armed = false;
    }
    ShowWindow(w->hwnd, SW_HIDE);
}

void wp_cui_window_set_cloak(wp_cui_window_t *w, bool cloaked) {
    if (!w || !w->hwnd) return;
    set_dwm_int(w->hwnd, DWMWA_CLOAK, cloaked ? 1 : 0);
}

void wp_cui_window_minimize(wp_cui_window_t *w) {
    if (!w || !w->hwnd || w->dest) return;
    if (w->in_render) {
        w->pending_minimize = true;
        return;
    }
    ShowWindow(w->hwnd, SW_MINIMIZE);
}

void wp_cui_window_begin_drag(wp_cui_window_t *w) {
    if (!w || !w->hwnd || w->dest) return;
    if (w->in_render) {
        w->pending_drag = true;
        return;
    }
    run_window_drag(w);
}

void wp_cui_window_invalidate(wp_cui_window_t *w) {
    if (!w || !w->hwnd || w->dest) return;
    w->dirty_input = true;
    if (w->ui) cui_request_redraw(w->ui);
    PostMessageW(w->hwnd, WM_NULL, 0, 0);
}

int64_t wp_cui_windows_tick_all(void) {
    int64_t min_wait = -1;
    uint64_t now_us = wp_now_us();

    bool any_active = false;
    double max_hz = 60.0;
    uint64_t min_step_us = 16667ULL;

    for (wp_cui_window_t *w = g_windows; w; w = w->next) {
        if (!w->hwnd || w->dest) continue;
        uint64_t step_us = (w->frame_us > 0) ? w->frame_us : 16667ULL;
        bool active = false;
        if (w->anim_out) {
            active = true;
        } else if (IsWindowVisible(w->hwnd)) {
            active = w->dirty_input || w->anim_in || (w->ui && cui_needs_redraw(w->ui));
        }
        if (active) {
            if (!any_active || step_us < min_step_us) min_step_us = step_us;
            double hz = 1000000.0 / (double)step_us;
            if (!any_active || hz > max_hz) max_hz = hz;
            any_active = true;
        }
    }

    if (!any_active) {
        wp_vblank_set_active(false, 0.0);
        g_vblank_active = false;
        if (g_vblank) g_last_vblank_seq = InterlockedCompareExchange64(&g_vblank->seq, 0, 0);

        wp_cui_window_t *w = g_windows;
        while (w) {
            wp_cui_window_t *next = w->next;
            if (!w->hwnd || w->dest || !IsWindowVisible(w->hwnd)) {
                w = next;
                continue;
            }
            float wake_s = w->ui ? cui_next_wakeup(w->ui) : -1.0f;
            if (wake_s >= 0.0f) {
                uint64_t wake_us = (uint64_t)(wake_s * 1000000.0f);
                if (w->last_present_us == 0 || now_us >= w->last_present_us + wake_us) {
                    wp_cui_window_render_now(w);
                    now_us = wp_now_us();
                    if (w->anim_in || w->dirty_input || (w->ui && cui_needs_redraw(w->ui))) {
                        any_active = true;
                        break;
                    }
                    float nw = w->ui ? cui_next_wakeup(w->ui) : -1.0f;
                    if (nw >= 0.0f) {
                        int64_t rem = (int64_t)(nw * 1000000.0f);
                        if (rem < 1000) rem = 1000;
                        if (rem > 60000000) rem = 60000000;
                        if (min_wait < 0 || rem < min_wait) min_wait = rem;
                    }
                } else {
                    int64_t rem = (int64_t)((w->last_present_us + wake_us) - now_us);
                    if (rem < 1000) rem = 1000;
                    if (rem > 60000000) rem = 60000000;
                    if (min_wait < 0 || rem < min_wait) min_wait = rem;
                }
            }
            w = next;
        }
        return any_active ? 1000 : min_wait;
    }

    wp_vblank_t *vb = wp_vblank_ensure();
    bool vb_ok = (vb && InterlockedCompareExchange(&vb->failed, 0, 0) == 0);
    if (vb_ok) {
        double min_period = 0.5 / (max_hz > 480.0 ? max_hz : 480.0);
        wp_vblank_set_active(true, min_period);
        LONG64 cur_seq = InterlockedCompareExchange64(&vb->seq, 0, 0);
        uint64_t safety_us = (min_step_us * 2ULL > 25000ULL) ? (min_step_us * 2ULL) : 25000ULL;
        bool should_render = false;
        if (!g_vblank_active) {
            g_vblank_active = true;
            g_last_vblank_seq = cur_seq;
            should_render = true;
        } else if (cur_seq > g_last_vblank_seq) {
            g_last_vblank_seq = cur_seq;
            should_render = true;
        } else if (now_us >= g_last_vblank_render_us + safety_us) {
            should_render = true;
        }

        if (!should_render) {
            uint64_t target = g_last_vblank_render_us + safety_us;
            int64_t rem = (target > now_us) ? (int64_t)(target - now_us) : 1000;
            if (rem < 1000) rem = 1000;
            if (rem > (int64_t)safety_us) rem = (int64_t)safety_us;
            return rem;
        }

        g_last_vblank_render_us = wp_now_us();
        wp_cui_window_t *w = g_windows;
        while (w) {
            wp_cui_window_t *next = w->next;
            if (!w->hwnd || w->dest) {
                w = next;
                continue;
            }
            if (w->anim_out) {
                bool destroyed = step_anim_out(w);
                if (!destroyed) w->last_present_us = wp_now_us();
                w = next;
                continue;
            }
            if (IsWindowVisible(w->hwnd) &&
                (w->dirty_input || w->anim_in || (w->ui && cui_needs_redraw(w->ui)))) {
                wp_cui_window_render_now(w);
            }
            w = next;
        }

        bool still_active = false;
        for (w = g_windows; w; w = w->next) {
            if (!w->hwnd || w->dest) continue;
            if (w->anim_out ||
                (IsWindowVisible(w->hwnd) &&
                 (w->dirty_input || w->anim_in || (w->ui && cui_needs_redraw(w->ui))))) {
                still_active = true;
                break;
            }
        }
        if (!still_active) {
            wp_vblank_set_active(false, 0.0);
            g_vblank_active = false;
            g_last_vblank_seq = InterlockedCompareExchange64(&vb->seq, 0, 0);
            for (w = g_windows; w; w = w->next) {
                if (!w->hwnd || w->dest || !IsWindowVisible(w->hwnd)) continue;
                float wake_s = w->ui ? cui_next_wakeup(w->ui) : -1.0f;
                if (wake_s >= 0.0f) {
                    int64_t rem = (int64_t)(wake_s * 1000000.0f);
                    if (rem < 1000) rem = 1000;
                    if (rem > 60000000) rem = 60000000;
                    if (min_wait < 0 || rem < min_wait) min_wait = rem;
                }
            }
            return min_wait;
        }
        return (int64_t)safety_us;
    }

    /* Fallback timer pacing when DwmFlush is unavailable/failed. */
    wp_cui_window_t *w = g_windows;
    while (w) {
        wp_cui_window_t *next = w->next;
        if (!w->hwnd || w->dest) {
            w = next;
            continue;
        }
        uint64_t step_us = (w->frame_us > 0) ? w->frame_us : 16667ULL;
        if (w->anim_out) {
            if (w->last_present_us == 0 || now_us >= w->last_present_us + step_us) {
                bool destroyed = step_anim_out(w);
                if (!destroyed) {
                    w->last_present_us = wp_now_us();
                    int64_t rem = (int64_t)step_us;
                    if (min_wait < 0 || rem < min_wait) min_wait = rem;
                }
            } else {
                int64_t rem = (int64_t)((w->last_present_us + step_us) - now_us);
                if (rem < 1000) rem = 1000;
                if (min_wait < 0 || rem < min_wait) min_wait = rem;
            }
            w = next;
            continue;
        }
        if (!IsWindowVisible(w->hwnd)) {
            w = next;
            continue;
        }
        bool active_anim = w->anim_in || (w->ui && cui_needs_redraw(w->ui));
        float wake_s = w->ui ? cui_next_wakeup(w->ui) : -1.0f;
        if (w->dirty_input || active_anim) {
            if (w->last_present_us == 0 || now_us >= w->last_present_us + step_us) {
                wp_cui_window_render_now(w);
                now_us = wp_now_us();
                active_anim = w->anim_in || (w->ui && cui_needs_redraw(w->ui));
                wake_s = w->ui ? cui_next_wakeup(w->ui) : -1.0f;
            }
            if (w->dirty_input || active_anim) {
                int64_t rem = (int64_t)((w->last_present_us + step_us > now_us)
                                        ? ((w->last_present_us + step_us) - now_us)
                                        : step_us);
                if (rem < 1000) rem = 1000;
                if (min_wait < 0 || rem < min_wait) min_wait = rem;
            } else if (wake_s >= 0.0f) {
                int64_t rem = (int64_t)(wake_s * 1000000.0f);
                if (rem < 1000) rem = 1000;
                if (rem > 60000000) rem = 60000000;
                if (min_wait < 0 || rem < min_wait) min_wait = rem;
            }
        } else if (wake_s >= 0.0f) {
            uint64_t wake_us = (uint64_t)(wake_s * 1000000.0f);
            if (w->last_present_us == 0 || now_us >= w->last_present_us + wake_us) {
                wp_cui_window_render_now(w);
                now_us = wp_now_us();
                if (w->anim_in || (w->ui && cui_needs_redraw(w->ui))) {
                    int64_t rem = (int64_t)step_us;
                    if (min_wait < 0 || rem < min_wait) min_wait = rem;
                } else {
                    float nw = w->ui ? cui_next_wakeup(w->ui) : -1.0f;
                    if (nw >= 0.0f) {
                        int64_t rem = (int64_t)(nw * 1000000.0f);
                        if (rem < 1000) rem = 1000;
                        if (rem > 60000000) rem = 60000000;
                        if (min_wait < 0 || rem < min_wait) min_wait = rem;
                    }
                }
            } else {
                int64_t rem = (int64_t)((w->last_present_us + wake_us) - now_us);
                if (rem < 1000) rem = 1000;
                if (rem > 60000000) rem = 60000000;
                if (min_wait < 0 || rem < min_wait) min_wait = rem;
            }
        }
        w = next;
    }
    return min_wait;
}
