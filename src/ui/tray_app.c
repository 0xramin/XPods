#include "ui/tray_app.h"
#include "ui/ui_state.h"
#include "ui/win32_surface.h"
#include "ui/tray_icon.h"
#include "ui/sounds.h"
#include "ui/hotkeys.h"
#include "ui/theme.h"
#include "common/log.h"
#include "core/settings.h"
#include "core/conn_mgr.h"
#include "core/output_watcher.h"
#include "core/service_status.h"
#include "core/startup.h"
#include "core/mac.h"
#include "audio/mic_pipeline.h"
#include "audio/ear_pause.h"
#include "audio/conv_ducker.h"
#include "audio/keep_alive.h"
#include "audio/mixer.h"
#include "nearby/nearby_service.h"
#include <process.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WP_TIMER_OSD_HIDE    1001
#define WP_TIMER_TOAST_HIDE  1002
#define WP_TIMER_POPUP_HIDE  1003

#define WP_DIRTY_DEVICES  (1L << 0)
#define WP_DIRTY_STATE    (1L << 1)
#define WP_DIRTY_MIC      (1L << 2)
#define WP_DIRTY_MIXER    (1L << 3)
#define WP_DIRTY_OFFERS   (1L << 4)
#define WP_DIRTY_SVC      (1L << 5)
#define WP_DIRTY_UPDATE   (1L << 6)
#define WP_DIRTY_THEME    (1L << 7)
#define WP_DIRTY_HOTKEYS  (1L << 8)
#define WP_DIRTY_TRAY       (1L << 9)
#define WP_DIRTY_HIDE_MAIN  (1L << 10)
#define WP_DIRTY_HIDE_POPUP (1L << 11)
#define WP_DIRTY_SHOW_MAIN  (1L << 12)

#define WP_LOW_BAT_PCT    15

static const wchar_t *WP_SUPPORT_URL = L"https://github.com/0xramin/XPods";

typedef enum wp_ui_async_kind {
    WP_ASYNC_CONNECT = 0,
    WP_ASYNC_DISCONNECT = 1,
    WP_ASYNC_SET_HOST = 2
} wp_ui_async_kind_t;

typedef struct wp_ui_async_item {
    wp_ui_async_kind_t kind;
    uint64_t addr;
    wp_host_settings_t hs;
    bool silent_toast;
    struct wp_ui_async_item *next;
} wp_ui_async_item_t;

struct wp_tray_app {
    HINSTANCE hinst;
    bool start_hidden;
    bool quitting;

    CRITICAL_SECTION lock;
    LONG dirty;

    /* Background queue for blocking BT/driver actions (never block UI thread). */
    CRITICAL_SECTION action_lock;
    CONDITION_VARIABLE action_cv;
    wp_ui_async_item_t *action_head;
    wp_ui_async_item_t *action_tail;
    bool action_stop;
    HANDLE action_thread;

    /* Pending cross-thread toast notification. */
    wp_ui_toast_id_t pending_toast;
    char pending_toast_code[32];

    /* Pending mic stage loading state. */
    char pending_load_mode[64];
    char pending_load_enh[64];

    /* Subsystems (Phase 2 & 3). */
    wp_settings_t *settings;
    wp_conn_mgr_t *conn;
    wp_mic_pipeline_t *mic;
    wp_ear_pause_t *ear_pause;
    wp_conv_ducker_t *ducker;
    wp_keep_alive_t *keep_alive;
    wp_mixer_t *mixer;
    wp_output_watcher_t *out_watch;
    wp_nearby_service_t *nearby;
    wp_service_status_t *svc_status;
    wp_hotkeys_t *hotkeys;
    wp_aap_session_t *attached_session;

    /* Windows (created on demand, destroyed on close/hide -> 0 MB idle UI RAM). */
    wp_host_window_t *host;
    wp_cui_window_t *main_win;
    wp_cui_window_t *popup_win;
    wp_cui_window_t *osd_win;
    HICON tray_hicon;
    wp_tray_glyph_t last_glyph;
    bool has_last_glyph;

    /* Low-battery balloon tracking (once per discharge per slot 0..3). */
    bool low_bat_warned[4];
    uint64_t low_bat_addr;

    /* Press-again previous-mode memory for hotkeys. */
    bool has_prev_lm;
    wp_listening_mode_t prev_lm;
    bool has_prev_mic;
    wp_mic_mode_t prev_mic;

    /* Popup auto-dismiss tracking (12s for Connected/Battery cards). */
    uint64_t popup_card_addr;
    wp_offer_state_t popup_card_state;
    bool popup_timer_armed;

    /* UI model & actions. */
    wp_ui_model_t model;
    wp_ui_actions_t actions;
    uint64_t selected_addr;
};

/* ---- Forward declarations ---- */
static void wake_dirty(wp_tray_app_t *app, LONG flags);
static void rebuild_theme(wp_tray_app_t *app);
static void refresh_models(wp_tray_app_t *app, LONG flags);
static void update_tray(wp_tray_app_t *app);
static void show_main(wp_tray_app_t *app, wp_ui_page_t page);
static void hide_main(wp_tray_app_t *app);
static void show_popup(wp_tray_app_t *app);
static void hide_popup(wp_tray_app_t *app);
static void show_osd(wp_tray_app_t *app, wp_icon_id_t icon, wp_osd_tone_t tone,
                     bool busy, const char *title, const char *detail);
static void hide_osd(wp_tray_app_t *app);
static void set_toast(wp_tray_app_t *app, wp_ui_toast_id_t id, const char *code);
static void run_hotkey(wp_tray_app_t *app, int hk_id);

/* ---- Utility helpers ---- */

static void utf8_to_wide(const char *s, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = L'\0';
    if (!s || !*s) return;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap);
    out[cap - 1] = L'\0';
}

static void open_shell_target(const wchar_t *target) {
    if (!target || !*target) return;
    ShellExecuteW(NULL, L"open", target, NULL, NULL, SW_SHOWNORMAL);
}

static void open_exe_file(const wchar_t *filename) {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    wchar_t *slash = wcsrchr(path, L'\\');
    if (slash) *(slash + 1) = L'\0';
    if (wcslen(path) + wcslen(filename) < MAX_PATH) {
        wcscat_s(path, MAX_PATH, filename);
        open_shell_target(path);
    }
}

static void wake_dirty(wp_tray_app_t *app, LONG flags) {
    if (!app) return;
    InterlockedOr(&app->dirty, flags);
    if (app->host) wp_host_window_post_wake(app->host);
}

static void post_toast(wp_tray_app_t *app, wp_ui_toast_id_t id, const char *code) {
    EnterCriticalSection(&app->lock);
    app->pending_toast = id;
    if (code) strncpy_s(app->pending_toast_code, sizeof(app->pending_toast_code), code, _TRUNCATE);
    else app->pending_toast_code[0] = '\0';
    LeaveCriticalSection(&app->lock);
    wake_dirty(app, WP_DIRTY_STATE);
}

static void enqueue_ui_action(wp_tray_app_t *app, wp_ui_async_kind_t kind, uint64_t addr,
                              const wp_host_settings_t *hs, bool silent_toast) {
    if (!app) return;
    EnterCriticalSection(&app->action_lock);
    if (app->action_stop) {
        LeaveCriticalSection(&app->action_lock);
        return;
    }
    /* Deduplicate repeated Connect/Disconnect clicks already queued. */
    if ((kind == WP_ASYNC_CONNECT || kind == WP_ASYNC_DISCONNECT) &&
        app->action_tail && app->action_tail->kind == kind && app->action_tail->addr == addr) {
        LeaveCriticalSection(&app->action_lock);
        return;
    }
    wp_ui_async_item_t *item = (wp_ui_async_item_t *)calloc(1, sizeof(*item));
    if (item) {
        item->kind = kind;
        item->addr = addr;
        if (hs) item->hs = *hs;
        item->silent_toast = silent_toast;
        if (app->action_tail) app->action_tail->next = item;
        else app->action_head = item;
        app->action_tail = item;
        WakeConditionVariable(&app->action_cv);
    }
    LeaveCriticalSection(&app->action_lock);
}

static unsigned __stdcall ui_action_thread(void *param) {
    wp_tray_app_t *app = (wp_tray_app_t *)param;
    for (;;) {
        EnterCriticalSection(&app->action_lock);
        while (!app->action_head && !app->action_stop) {
            SleepConditionVariableCS(&app->action_cv, &app->action_lock, INFINITE);
        }
        if (app->action_stop) {
            LeaveCriticalSection(&app->action_lock);
            break;
        }
        wp_ui_async_item_t *item = app->action_head;
        app->action_head = item->next;
        if (!app->action_head) app->action_tail = NULL;
        LeaveCriticalSection(&app->action_lock);

        if (item->kind == WP_ASYNC_CONNECT) {
            if (!wp_conn_mgr_connect(app->conn, item->addr) && !item->silent_toast) {
                post_toast(app, WP_TOAST_CONNECT_FAILED, NULL);
            }
            wake_dirty(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_TRAY);
        } else if (item->kind == WP_ASYNC_DISCONNECT) {
            if (!wp_conn_mgr_disconnect(app->conn) && !item->silent_toast) {
                post_toast(app, WP_TOAST_DISCONNECT_FAILED, NULL);
            }
            wake_dirty(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_TRAY);
        } else if (item->kind == WP_ASYNC_SET_HOST) {
            wp_conn_mgr_set_host_settings(app->conn, item->addr, &item->hs);
            wake_dirty(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE);
        }
        free(item);
    }
    return 0;
}

static bool is_persistent_toast(wp_ui_toast_id_t id) {
    return id == WP_TOAST_SERVICE_DOWN ||
           id == WP_TOAST_RESTART_TO_FINISH ||
           id == WP_TOAST_BLUETOOTH_NATIVE;
}

static void set_toast(wp_tray_app_t *app, wp_ui_toast_id_t id, const char *code) {
    app->model.toast.id = id;
    if (code) strncpy_s(app->model.toast.code, sizeof(app->model.toast.code), code, _TRUNCATE);
    else app->model.toast.code[0] = '\0';
    if (app->host) {
        if (id == WP_TOAST_NONE || is_persistent_toast(id)) {
            KillTimer(wp_host_window_hwnd(app->host), WP_TIMER_TOAST_HIDE);
        } else {
            SetTimer(wp_host_window_hwnd(app->host), WP_TIMER_TOAST_HIDE, 8000, NULL);
        }
    }
    if (app->main_win) wp_cui_window_invalidate(app->main_win);
}

static void do_system_restart(void) {
    HANDLE tok = NULL;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
        TOKEN_PRIVILEGES tp;
        memset(&tp, 0, sizeof(tp));
        if (LookupPrivilegeValueW(NULL, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid)) {
            tp.PrivilegeCount = 1;
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(tok, FALSE, &tp, 0, NULL, NULL);
        }
        CloseHandle(tok);
    }
    ExitWindowsEx(EWX_REBOOT | EWX_FORCEIFHUNG, SHTDN_REASON_MAJOR_APPLICATION);
}

/* ---- Hotkey registration backend ---- */

static bool hk_reg_cb(void *ctx, int id, uint32_t mods, uint32_t vk) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (!app->host) return false;
    UINT wmods = MOD_NOREPEAT;
    if (mods & WP_MOD_ALT)   wmods |= MOD_ALT;
    if (mods & WP_MOD_CTRL)  wmods |= MOD_CONTROL;
    if (mods & WP_MOD_SHIFT) wmods |= MOD_SHIFT;
    if (mods & WP_MOD_WIN)   wmods |= MOD_WIN;
    return wp_host_register_hotkey(app->host, id, wmods, vk);
}

static void hk_unreg_cb(void *ctx, int id) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (app->host) wp_host_unregister_hotkey(app->host, id);
}

/* ---- Subsystem callbacks (may run on worker threads!) ---- */

static void on_session_changed(void *ctx, uint32_t change_flags) {
    (void)change_flags;
    wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_STATE | WP_DIRTY_TRAY);
}

static void on_session_ended(void *ctx, wp_session_end_t end, wp_session_status_t last_status) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    (void)last_status;
    if (end == WP_SESSION_END_NO_INITIAL_REPORT) {
        post_toast(app, WP_TOAST_NO_RESPONSE, NULL);
    } else if (end == WP_SESSION_END_FAILED) {
        post_toast(app, WP_TOAST_CONNECT_FAILED, NULL);
    }
    wake_dirty(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_TRAY);
}

static void conn_on_attached(void *ctx, wp_aap_session_t *session) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    EnterCriticalSection(&app->lock);
    if (app->attached_session && app->attached_session != session) {
        wp_aap_session_remove_listener(app->attached_session, app);
    }
    app->attached_session = session;
    if (session) {
        wp_aap_session_callbacks_t scbs;
        memset(&scbs, 0, sizeof(scbs));
        scbs.on_changed = on_session_changed;
        scbs.on_ended = on_session_ended;
        scbs.ctx = app;
        wp_aap_session_add_listener(session, &scbs);
    }
    LeaveCriticalSection(&app->lock);
    wake_dirty(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_TRAY);
}

static void conn_on_detached(void *ctx, uint64_t address) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    (void)address;
    EnterCriticalSection(&app->lock);
    if (app->attached_session) {
        wp_aap_session_remove_listener(app->attached_session, app);
        app->attached_session = NULL;
    }
    LeaveCriticalSection(&app->lock);
    wake_dirty(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_TRAY);
}

static void conn_on_link(void *ctx, uint64_t addr, bool up) {
    (void)addr; (void)up;
    wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_TRAY);
}

static void conn_on_devices(void *ctx) {
    wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_DEVICES | WP_DIRTY_TRAY);
}

static void conn_on_hf_failed(void *ctx, uint64_t addr, uint32_t err) {
    (void)addr; (void)err;
    post_toast((wp_tray_app_t *)ctx, WP_TOAST_HANDS_FREE_FAILED, NULL);
}

static void conn_on_hf_changing(void *ctx, uint64_t addr, bool changing) {
    (void)addr; (void)changing;
    wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_DEVICES | WP_DIRTY_STATE);
}

static void conn_on_hd_changed(void *ctx, uint64_t addr, bool on) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (app->svc_status) wp_svc_status_set_hd_voice(app->svc_status, addr, on);
    wake_dirty(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE);
}

static void mic_on_status(void *ctx, wp_mic_status_t status) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (status == WP_MIC_PROBLEM) {
        char code[8] = "";
        if (app->mic) wp_mic_pipeline_fault_code(app->mic, code);
        post_toast(app, WP_TOAST_MIC_FAILED, code[0] ? code : "M1");
    }
    wake_dirty(app, WP_DIRTY_MIC | WP_DIRTY_TRAY);
}

static void mic_on_stage(void *ctx, uint64_t addr, wp_mic_slot_t slot,
                         const char *id, wp_stage_load_t load, const char *code) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    (void)addr;
    EnterCriticalSection(&app->lock);
    char *dst = (slot == WP_MIC_SLOT_ENHANCEMENT) ? app->pending_load_enh : app->pending_load_mode;
    if (load == WP_STAGE_LOAD_LOADING && id) {
        strncpy_s(dst, 64, id, _TRUNCATE);
    } else {
        dst[0] = '\0';
    }
    LeaveCriticalSection(&app->lock);
    if (load == WP_STAGE_LOAD_FAILED) {
        post_toast(app, WP_TOAST_MIC_MODEL_FAILED, code ? code : "M3");
    }
    wake_dirty(app, WP_DIRTY_MIC);
}

static void mic_on_stage_stopped(void *ctx, uint64_t addr) {
    (void)addr;
    post_toast((wp_tray_app_t *)ctx, WP_TOAST_MIC_MODE_STOPPED, "M4");
    wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_MIC);
}

static void mixer_on_changed(void *ctx) {
    wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_MIXER);
}

static void ka_on_failed(void *ctx) {
    post_toast((wp_tray_app_t *)ctx, WP_TOAST_LOW_LATENCY_FAILED, NULL);
}

static void nearby_on_offers(void *ctx) {
    wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_OFFERS);
}

static void nearby_on_nearby(void *ctx) {
    wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_DEVICES | WP_DIRTY_STATE);
}

static void nearby_on_case(void *ctx, uint64_t addr) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (app->conn) wp_conn_mgr_on_case_opened(app->conn, addr);
}

static void svc_on_state(void *ctx, wp_app_service_state_t state, const char *detail) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (state == WP_APP_SVC_NOT_RUNNING) {
        post_toast(app, WP_TOAST_SERVICE_DOWN, "B1");
    } else if (state == WP_APP_SVC_NATIVE) {
        const char *code = (detail && detail[0] && strlen(detail) <= 4) ? detail : "B2";
        post_toast(app, WP_TOAST_BLUETOOTH_NATIVE, code);
    } else if (state == WP_APP_SVC_UNSUPPORTED && detail && strcmp(detail, "usbip-missing") == 0) {
        post_toast(app, WP_TOAST_SERVICE_DOWN, "B1");
    }
    wake_dirty(app, WP_DIRTY_SVC);
}

static void svc_on_update(void *ctx, const wp_update_info_t *info) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (info && info->status == WP_UPD_IDLE && info->error[0]) {
        post_toast(app, WP_TOAST_UPDATE_FAILED, info->error);
    }
    wake_dirty(app, WP_DIRTY_UPDATE);
}

static void settings_on_mic(void *ctx, const wp_mic_config_t *cfg) {
    (void)cfg;
    wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_MIC);
}

static void settings_on_host(void *ctx, uint64_t addr, const wp_host_settings_t *hs) {
    (void)addr; (void)hs;
    wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_DEVICES | WP_DIRTY_STATE);
}

/* ---- Model sync ---- */

static void rebuild_theme(wp_tray_app_t *app) {
    bool dark = false;
    if (strcmp(app->model.prefs.theme, "dark") == 0) dark = true;
    else if (strcmp(app->model.prefs.theme, "light") == 0) dark = false;
    else dark = !wp_win_apps_use_light();

    wp_accent_ramp_t ramp;
    const wp_accent_ramp_t *rp = NULL;
    if (app->model.prefs.use_accent && wp_win_read_accent(&ramp)) {
        rp = &ramp;
    }
    wp_theme_build(dark, app->model.prefs.use_accent && rp != NULL, rp, &app->model.pal);
    if (app->main_win) wp_cui_window_set_theme(app->main_win, &app->model.pal);
    if (app->popup_win) wp_cui_window_set_theme(app->popup_win, &app->model.pal);
    if (app->osd_win) wp_cui_window_set_theme(app->osd_win, &app->model.pal);
}

static void sync_hotkeys_view(wp_tray_app_t *app) {
    wp_hotkey_config_t cfg;
    wp_settings_get_hotkeys(app->settings, &cfg);
    wp_hotkey_config_t eff;
    wp_hotkeys_effective(&cfg, &eff);
    app->model.hk_sounds = eff.sounds;
    for (int i = 0; i < WP_HOTKEY_ACTION_COUNT; i++) {
        wp_ui_hk_view_t *hv = &app->model.hk[i];
        memset(hv, 0, sizeof(*hv));
        hv->has_shortcut = wp_hotkeys_get_binding(app->hotkeys, WP_HOTKEY_ACTIONS[i], &hv->sc);
        hv->status = wp_hotkeys_status_of(app->hotkeys, WP_HOTKEY_ACTIONS[i]);
        const char *shared[WP_HOTKEY_ACTION_COUNT];
        int scnt = wp_hotkeys_shared_with(app->hotkeys, WP_HOTKEY_ACTIONS[i], shared);
        if (scnt > 0) {
            strncpy_s(hv->other_action, sizeof(hv->other_action), shared[0], _TRUNCATE);
        }
    }
    wp_hotkey_config_free(&eff);
    wp_hotkey_config_free(&cfg);
}

static void apply_hotkeys_from_settings(wp_tray_app_t *app) {
    wp_hotkey_config_t cfg;
    wp_settings_get_hotkeys(app->settings, &cfg);
    wp_hotkey_config_t eff;
    wp_hotkeys_effective(&cfg, &eff);
    wp_hotkeys_apply(app->hotkeys, &eff);
    wp_hotkey_config_free(&eff);
    wp_hotkey_config_free(&cfg);
    sync_hotkeys_view(app);
}

static void check_low_battery(wp_tray_app_t *app, const wp_ui_device_view_t *d) {
    if (!d || !d->attached || d->session_status != WP_SESSION_READY) return;
    if (app->low_bat_addr != d->address) {
        app->low_bat_addr = d->address;
        memset(app->low_bat_warned, 0, sizeof(app->low_bat_warned));
    }
    static const char *const parts[4] = { "Left", "Right", "Case", "Battery" };
    int vals[4] = { d->bat_left, d->bat_right, d->bat_case, d->bat_headphone };
    bool chgs[4] = { d->chg_left, d->chg_right, d->chg_case, d->chg_headphone };
    for (int i = 0; i < 4; i++) {
        if (vals[i] < 0) continue;
        if (chgs[i] || vals[i] >= WP_LOW_BAT_PCT + 5) {
            app->low_bat_warned[i] = false;
        } else if (vals[i] < WP_LOW_BAT_PCT && !app->low_bat_warned[i]) {
            app->low_bat_warned[i] = true;
            char body[160];
            snprintf(body, sizeof(body), "%s are low on battery (%s %d%%).", d->name, parts[i], vals[i]);
            wchar_t wbody[160];
            utf8_to_wide(body, wbody, WP_ARRAY_LEN(wbody));
            wp_host_tray_balloon(app->host, L"XPods", wbody);
        }
    }
}

static void update_tray(wp_tray_app_t *app) {
    const wp_ui_device_view_t *d = wp_ui_cur_device(&app->model);
    wp_tray_glyph_t g;
    memset(&g, 0, sizeof(g));
    g.size = GetSystemMetrics(SM_CXSMICON);
    if (g.size < 16) g.size = 16;
    g.light_taskbar = wp_win_taskbar_uses_light();
    g.level = -1;
    g.mic = (app->model.mic_status == WP_MIC_LIVE);

    wchar_t tip[128];
    if (d && d->attached && d->session_status == WP_SESSION_READY) {
        g.connected = true;
        if (d->single_battery) {
            g.device = WP_TRAY_MAX;
            g.level = d->bat_headphone;
            g.charging = d->chg_headphone;
        } else {
            g.device = WP_TRAY_BUDS;
            int lv = d->bat_left, rv = d->bat_right;
            if (lv >= 0 && rv >= 0) {
                g.level = (lv < rv) ? lv : rv;
                g.charging = (lv < rv) ? d->chg_left : d->chg_right;
            } else if (lv >= 0) {
                g.level = lv; g.charging = d->chg_left;
            } else if (rv >= 0) {
                g.level = rv; g.charging = d->chg_right;
            }
        }
        char tbuf[128];
        if (g.level >= 0) snprintf(tbuf, sizeof(tbuf), "%s · %d%%", d->name, g.level);
        else snprintf(tbuf, sizeof(tbuf), "%s · Connected", d->name);
        utf8_to_wide(tbuf, tip, WP_ARRAY_LEN(tip));
    } else {
        g.connected = false;
        g.device = WP_TRAY_BUDS;
        wcscpy_s(tip, WP_ARRAY_LEN(tip), L"XPods");
    }

    if (!app->has_last_glyph || !wp_tray_glyph_eq(&g, &app->last_glyph)) {
        HICON ni = wp_tray_icon_render(&g);
        if (ni) {
            if (app->tray_hicon) DestroyIcon(app->tray_hicon);
            app->tray_hicon = ni;
            app->last_glyph = g;
            app->has_last_glyph = true;
        }
    }
    if (app->host && app->tray_hicon) {
        wp_host_tray_set(app->host, app->tray_hicon, tip);
    }
}

static void pick_initial_page(wp_tray_app_t *app) {
    if (app->model.svc_state == WP_APP_SVC_UNSUPPORTED &&
        strcmp(app->model.svc_detail, "not-usb") == 0) {
        app->model.page = WP_PAGE_UNSUPPORTED;
    } else if (wp_svc_status_waits_for_restart()) {
        app->model.page = WP_PAGE_RESTART_NEEDED;
    } else if (!app->model.prefs.first_run_done) {
        app->model.page = WP_PAGE_FIRST_RUN;
    } else if (app->model.device_count == 0) {
        app->model.page = WP_PAGE_EMPTY;
    } else if (app->model.page == WP_PAGE_FIRST_RUN || app->model.page == WP_PAGE_EMPTY ||
               app->model.page == WP_PAGE_UNSUPPORTED || app->model.page == WP_PAGE_RESTART_NEEDED) {
        app->model.page = WP_PAGE_HOME;
    }
}

static void refresh_models(wp_tray_app_t *app, LONG flags) {
    app->model.prefs = wp_settings_get_ui(app->settings);
    app->model.startup_enabled = wp_startup_is_enabled();

    if (flags & WP_DIRTY_THEME) rebuild_theme(app);

    if (flags & WP_DIRTY_SVC) {
        app->model.svc_state = wp_svc_status_get_state(app->svc_status, app->model.svc_detail, sizeof(app->model.svc_detail));
        if (app->model.svc_state == WP_APP_SVC_RUNNING &&
            (app->model.toast.id == WP_TOAST_SERVICE_DOWN ||
             app->model.toast.id == WP_TOAST_BLUETOOTH_NATIVE)) {
            set_toast(app, WP_TOAST_NONE, NULL);
        }
        pick_initial_page(app);
    }
    if (flags & WP_DIRTY_UPDATE) {
        wp_svc_status_get_update(app->svc_status, &app->model.update);
    }
    if (flags & WP_DIRTY_MIC) {
        app->model.mic_status = wp_mic_pipeline_status(app->mic);
        wp_mic_pipeline_fault_code(app->mic, app->model.mic_fault);
        app->model.mic_cfg = wp_settings_get_mic(app->settings);
        EnterCriticalSection(&app->lock);
        strncpy_s(app->model.mic_loading_mode, sizeof(app->model.mic_loading_mode), app->pending_load_mode, _TRUNCATE);
        strncpy_s(app->model.mic_loading_enh, sizeof(app->model.mic_loading_enh), app->pending_load_enh, _TRUNCATE);
        LeaveCriticalSection(&app->lock);
    }
    if (flags & (WP_DIRTY_DEVICES | WP_DIRTY_STATE)) {
        wp_known_device_t *list = NULL;
        size_t count = 0;
        if (wp_conn_mgr_get_devices(app->conn, &list, &count)) {
            int n = (count > WP_UI_MAX_DEVICES) ? WP_UI_MAX_DEVICES : (int)count;
            uint64_t shown_addr = 0;
            wp_device_state_t st;
            memset(&st, 0, sizeof(st));
            bool has_st = wp_conn_mgr_get_shown_state(app->conn, &shown_addr, &st);

            app->model.device_count = n;
            int sel = -1;
            for (int i = 0; i < n; i++) {
                wp_ui_device_view_t *dv = &app->model.devices[i];
                memset(dv, 0, sizeof(*dv));
                dv->address = list[i].address;
                strncpy_s(dv->name, sizeof(dv->name), list[i].name, _TRUNCATE);
                if (list[i].has_model_number) {
                    strncpy_s(dv->model_number, sizeof(dv->model_number), list[i].model_number, _TRUNCATE);
                }
                const wp_airpods_model_t *mod = list[i].has_model_number
                    ? wp_model_from_number(list[i].model_number) : wp_model_unknown();
                if (!mod) mod = wp_model_unknown();
                strncpy_s(dv->model_name, sizeof(dv->model_name), mod->name, _TRUNCATE);
                dv->art = wp_art_id_from_name(mod->art);
                if (mod->asset_id) strncpy_s(dv->asset_id, sizeof(dv->asset_id), mod->asset_id, _TRUNCATE);
                if (mod->anim_id) strncpy_s(dv->anim_id, sizeof(dv->anim_id), mod->anim_id, _TRUNCATE);
                dv->single_battery = mod->single_battery;
                dv->stereo_mic = mod->stereo_mic;
                dv->link_up = list[i].link_up;
                dv->has_keys = list[i].has_keys;
                dv->attached = list[i].attached;
                dv->retrying = wp_conn_mgr_is_retrying(app->conn, list[i].address);
                dv->idle_user_disconnected = (list[i].idle == WP_IDLE_USER_DISCONNECTED);
                dv->idle_attach_gave_up = (list[i].idle == WP_IDLE_ATTACH_GAVE_UP);
                dv->nearby = app->nearby && wp_nearby_is_nearby(app->nearby, list[i].address);
                dv->capabilities = list[i].capabilities;
                dv->hd_voice_allowed = wp_svc_status_hd_voice_allowed(dv->model_number);
                dv->host = wp_settings_get_host(app->settings, list[i].address);
                dv->hd_voice_on = wp_conn_mgr_hd_voice_on(app->conn, list[i].address, &dv->host);
                dv->bat_left = dv->bat_right = dv->bat_case = dv->bat_headphone = -1;
                dv->has_stem_modes = true;
                dv->stem_modes = list[i].stem_modes ? list[i].stem_modes : WP_DEFAULT_STEM_MODES;

                if (has_st && shown_addr == list[i].address) {
                    dv->session_status = st.status;
                    dv->capabilities |= st.capabilities;
                    wp_battery_t bl = wp_ds_display_battery(&st, WP_BAT_SLOT_LEFT);
                    wp_battery_t br = wp_ds_display_battery(&st, WP_BAT_SLOT_RIGHT);
                    wp_battery_t bc = wp_ds_display_battery(&st, WP_BAT_SLOT_CASE);
                    wp_battery_t bh = wp_ds_display_battery(&st, WP_BAT_SLOT_HEADPHONE);
                    if (bl.has_percent) { dv->bat_left = (int)bl.percent; dv->chg_left = (bl.status == WP_BAT_CHARGING); }
                    if (br.has_percent) { dv->bat_right = (int)br.percent; dv->chg_right = (br.status == WP_BAT_CHARGING); }
                    if (bc.has_percent) { dv->bat_case = (int)bc.percent; dv->chg_case = (bc.status == WP_BAT_CHARGING); }
                    if (bh.has_percent) { dv->bat_headphone = (int)bh.percent; dv->chg_headphone = (bh.status == WP_BAT_CHARGING); }
                    dv->has_left_ear = wp_ds_display_left_ear(&st, &dv->left_ear);
                    dv->has_right_ear = wp_ds_display_right_ear(&st, &dv->right_ear);
                    dv->has_listening_mode = wp_ds_get_listening_mode(&st, &dv->listening_mode);
                    dv->has_ear_detection = wp_ds_get_ear_detection(&st, &dv->ear_detection);
                    dv->has_conversation_awareness = wp_ds_get_conversation_awareness(&st, &dv->conversation_awareness);
                    dv->has_personalized_volume = wp_ds_get_personalized_volume(&st, &dv->personalized_volume);
                    dv->has_one_bud_anc = wp_ds_get_one_bud_anc(&st, &dv->one_bud_anc);
                    dv->has_allow_off = wp_ds_get_allow_off(&st, &dv->allow_off);
                    dv->has_mic_side = wp_ds_get_mic_side(&st, &dv->mic_side);
                    dv->has_press_speed = wp_ds_get_press_speed(&st, &dv->press_speed);
                    dv->has_hold_duration = wp_ds_get_hold_duration(&st, &dv->hold_duration);
                    dv->has_tone_volume = wp_ds_get_tone_volume(&st, &dv->tone_volume);
                    dv->has_stem_modes = wp_ds_get_stem_modes(&st, &dv->stem_modes);
                    dv->has_hearing_aid_enrolled = wp_ds_get_hearing_aid_enrolled(&st, &dv->hearing_aid_enrolled);
                    dv->hearing_aid_enabled = wp_ds_get_hearing_aid_enabled(&st);
                    dv->has_media_assist_calls = wp_ds_get_media_assist_calls(&st, &dv->media_assist_calls);
                    dv->has_media_assist_media = wp_ds_get_media_assist_media(&st, &dv->media_assist_media);
                    dv->heart_rate_supported = wp_ds_get_heart_rate_supported(&st);
                    dv->heart_rate_status = st.heart_rate;
                    dv->has_heart_rate_bpm = st.has_heart_rate_bpm;
                    dv->heart_rate_bpm = st.heart_rate_bpm;
                }
                if (dv->address == app->selected_addr) sel = i;
            }
            free(list);
            if (sel < 0 && n > 0) {
                uint64_t last = wp_settings_get_last_used(app->settings);
                for (int i = 0; i < n; i++) {
                    if (app->model.devices[i].address == last) { sel = i; break; }
                }
                if (sel < 0) sel = 0;
                app->selected_addr = app->model.devices[sel].address;
            }
            app->model.selected_idx = sel;
            if (sel >= 0) check_low_battery(app, &app->model.devices[sel]);
        } else {
            app->model.device_count = 0;
            app->model.selected_idx = -1;
        }
        pick_initial_page(app);
    }
    if (flags & WP_DIRTY_MIXER) {
        wp_mixer_config_t mc;
        wp_settings_get_mixer(app->settings, &mc);
        app->model.mixer_enabled = mc.enabled;
        wp_mixer_device_t *md = NULL;
        size_t mcnt = 0;
        if (app->mixer && wp_mixer_get_devices(app->mixer, &md, &mcnt)) {
            int n = (mcnt > WP_UI_MAX_MIXER) ? WP_UI_MAX_MIXER : (int)mcnt;
            app->model.mixer_count = n;
            for (int i = 0; i < n; i++) {
                wp_ui_mixer_dev_t *out = &app->model.mixer_devs[i];
                memset(out, 0, sizeof(*out));
                strncpy_s(out->id, sizeof(out->id), md[i].id ? md[i].id : "", _TRUNCATE);
                strncpy_s(out->name, sizeof(out->name), md[i].name ? md[i].name : "", _TRUNCATE);
                out->flow = md[i].flow;
                out->state = md[i].state;
                out->volume = wp_mixer_config_get_volume(&mc, out->id);
                for (size_t s = 0; s < mc.source_count; s++) {
                    if (mc.sources[s] && strcmp(mc.sources[s], out->id) == 0) {
                        out->picked = true;
                        break;
                    }
                }
            }
            wp_mixer_free_devices(md, mcnt);
        } else {
            app->model.mixer_count = 0;
        }
        wp_mixer_config_free(&mc);
    }
    if (flags & WP_DIRTY_OFFERS) {
        wp_nearby_offer_t *offs = NULL;
        size_t ocnt = 0;
        bool show_case = app->model.prefs.has_show_case_popup ? app->model.prefs.show_case_popup : true;
        if (app->nearby && wp_nearby_get_offers(app->nearby, &offs, &ocnt)) {
            int out_n = 0;
            for (size_t i = 0; i < ocnt && out_n < WP_UI_MAX_OFFERS; i++) {
                if (offs[i].state == WP_OFFER_BATTERY && !show_case) continue;
                app->model.offers[out_n++] = offs[i];
            }
            free(offs);
            app->model.offer_count = out_n;
            UINT hide_ms = 0;
            uint64_t card_addr = 0;
            wp_offer_state_t card_state = WP_OFFER_OFFER;
            if (out_n == 1) {
                card_addr = app->model.offers[0].address;
                card_state = app->model.offers[0].state;
                switch (card_state) {
                case WP_OFFER_CONNECTED:  hide_ms = 5000;  break;
                case WP_OFFER_BATTERY:    hide_ms = 6000;  break;
                case WP_OFFER_OFFER:      hide_ms = 15000; break;
                case WP_OFFER_FAILED:     hide_ms = 10000; break;
                case WP_OFFER_CONNECTING: hide_ms = 0;     break;
                }
            } else if (out_n > 1) {
                hide_ms = 15000;
            }
            if (hide_ms > 0) {
                if (!app->popup_timer_armed ||
                    app->popup_card_addr != card_addr ||
                    app->popup_card_state != card_state) {
                    app->popup_card_addr = card_addr;
                    app->popup_card_state = card_state;
                    app->popup_timer_armed = true;
                    SetTimer(wp_host_window_hwnd(app->host), WP_TIMER_POPUP_HIDE, hide_ms, NULL);
                }
            } else if (app->popup_timer_armed) {
                KillTimer(wp_host_window_hwnd(app->host), WP_TIMER_POPUP_HIDE);
                app->popup_timer_armed = false;
                app->popup_card_addr = 0;
            }
            if (out_n > 0) show_popup(app);
            else hide_popup(app);
        } else {
            app->model.offer_count = 0;
            if (app->popup_timer_armed) {
                KillTimer(wp_host_window_hwnd(app->host), WP_TIMER_POPUP_HIDE);
                app->popup_timer_armed = false;
                app->popup_card_addr = 0;
            }
            hide_popup(app);
        }
    }
    if (flags & WP_DIRTY_HOTKEYS) {
        sync_hotkeys_view(app);
    }
    if (flags & (WP_DIRTY_TRAY | WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_MIC)) {
        update_tray(app);
    }

    EnterCriticalSection(&app->lock);
    wp_ui_toast_id_t pt = app->pending_toast;
    char pcode[32];
    strncpy_s(pcode, sizeof(pcode), app->pending_toast_code, _TRUNCATE);
    app->pending_toast = WP_TOAST_NONE;
    app->pending_toast_code[0] = '\0';
    LeaveCriticalSection(&app->lock);
    if (pt != WP_TOAST_NONE) set_toast(app, pt, pcode);

    if (app->main_win) wp_cui_window_invalidate(app->main_win);
    if (app->popup_win) wp_cui_window_invalidate(app->popup_win);
    if (app->osd_win) wp_cui_window_invalidate(app->osd_win);
}

/* ---- On-demand window management (0 MB idle UI RAM) ---- */

static void main_render_cb(cui_ctx *ui, void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_ui_render_main(ui, &app->model, &app->actions);
}

static void main_close_cb(void *ctx) {
    wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_HIDE_MAIN);
}

static void main_height_cb(void *ctx, double h_dip) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_ui_prefs_t p = wp_settings_get_ui(app->settings);
    p.window_height = h_dip;
    wp_settings_set_ui(app->settings, &p);
}

static void main_raw_key_cb(void *ctx, UINT vk, int mods, bool down, bool repeat, uint32_t mapped_char) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    (void)mapped_char;
    if (app->model.hk_recording_idx < 0) return;
    if (!down) {
        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN) {
            app->model.hk_held_mods = mods;
            if (app->main_win) wp_cui_window_invalidate(app->main_win);
        }
        return;
    }
    if (repeat) return;
    if (vk == VK_ESCAPE) {
        app->model.hk_recording_idx = -1;
        app->model.hk_held_mods = 0;
        app->model.hk_need_mod = false;
        wp_hotkeys_pause(app->hotkeys, false);
        if (app->main_win) wp_cui_window_invalidate(app->main_win);
        return;
    }
    if (vk == VK_BACK || vk == VK_DELETE) {
        int idx = app->model.hk_recording_idx;
        app->model.hk_recording_idx = -1;
        app->model.hk_held_mods = 0;
        app->model.hk_need_mod = false;
        wp_hotkeys_pause(app->hotkeys, false);
        app->actions.hotkey_clear(app, idx);
        return;
    }
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN) {
        app->model.hk_held_mods = mods;
        app->model.hk_need_mod = false;
        if (app->main_win) wp_cui_window_invalidate(app->main_win);
        return;
    }
    if ((mods & (WP_MOD_CTRL | WP_MOD_ALT | WP_MOD_WIN)) == 0 && !(vk >= VK_F13 && vk <= VK_F24)) {
        app->model.hk_need_mod = true;
        if (app->main_win) wp_cui_window_invalidate(app->main_win);
        return;
    }
    int idx = app->model.hk_recording_idx;
    const char *act_name = WP_HOTKEY_ACTIONS[idx];
    wp_hotkey_config_t cfg;
    wp_settings_get_hotkeys(app->settings, &cfg);
    wp_hotkey_config_t eff;
    wp_hotkeys_effective(&cfg, &eff);
    bool updated = false;
    for (size_t i = 0; i < eff.binding_count; i++) {
        if (eff.bindings[i].action && strcmp(eff.bindings[i].action, act_name) == 0) {
            eff.bindings[i].shortcut.vk = (int)vk;
            eff.bindings[i].shortcut.mods = mods;
            updated = true;
            break;
        }
    }
    if (!updated) {
        wp_hotkey_binding_t *nb = (wp_hotkey_binding_t *)realloc(
            eff.bindings, (eff.binding_count + 1) * sizeof(wp_hotkey_binding_t));
        if (nb) {
            eff.bindings = nb;
            size_t len = strlen(act_name) + 1;
            eff.bindings[eff.binding_count].action = (char *)malloc(len);
            if (eff.bindings[eff.binding_count].action) {
                memcpy(eff.bindings[eff.binding_count].action, act_name, len);
                eff.bindings[eff.binding_count].shortcut.vk = (int)vk;
                eff.bindings[eff.binding_count].shortcut.mods = mods;
                eff.binding_count++;
            }
        }
    }
    eff.has_bindings = true;
    wp_settings_set_hotkeys(app->settings, &eff);
    wp_hotkey_config_free(&eff);
    wp_hotkey_config_free(&cfg);

    app->model.hk_recording_idx = -1;
    app->model.hk_held_mods = 0;
    app->model.hk_need_mod = false;
    wp_hotkeys_pause(app->hotkeys, false);
    apply_hotkeys_from_settings(app);
    if (app->main_win) wp_cui_window_invalidate(app->main_win);
}

static void show_main(wp_tray_app_t *app, wp_ui_page_t page) {
    if (page != WP_PAGE_COUNT) app->model.page = page;
    WP_LOG_INFO("ui", "show_main page=%d", (int)app->model.page);
    refresh_models(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_MIC |
                        WP_DIRTY_MIXER | WP_DIRTY_SVC | WP_DIRTY_UPDATE |
                        WP_DIRTY_THEME | WP_DIRTY_HOTKEYS);
    if (!app->main_win) {
        RECT work; UINT dpi = 96;
        wp_monitor_primary(&work, &dpi);
        float sc = (float)dpi / 96.0f;
        int h_dip = (app->model.prefs.window_height >= WP_MAIN_MIN_HEIGHT_DIP &&
                     app->model.prefs.window_height <= WP_MAIN_MAX_HEIGHT_DIP)
                    ? (int)app->model.prefs.window_height : 640;
        int w_px = (int)(WP_MAIN_WIDTH_DIP * sc);
        int h_px = (int)(h_dip * sc);
        RECT b;
        b.right = work.right - (int)(12 * sc);
        b.left = b.right - w_px;
        b.bottom = work.bottom - (int)(12 * sc);
        b.top = b.bottom - h_px;
        if (b.top < work.top) { b.top = work.top; }

        wp_cui_window_callbacks_t cbs;
        memset(&cbs, 0, sizeof(cbs));
        cbs.render = main_render_cb;
        cbs.on_close_requested = main_close_cb;
        cbs.on_height_changed = main_height_cb;
        cbs.on_raw_key = main_raw_key_cb;
        cbs.ctx = app;
        app->main_win = wp_cui_window_create(WP_WIN_MAIN, &b, L"XPods",
                                             LoadIconW(app->hinst, MAKEINTRESOURCEW(1)),
                                             &app->model.pal, &cbs);
    }
    if (app->main_win) {
        wp_cui_window_show(app->main_win, true);
        wp_cui_window_render_now(app->main_win);
    }
}

static void hide_main(wp_tray_app_t *app) {
    WP_LOG_INFO("ui", "hide_main");
    if (app->model.hk_recording_idx >= 0) {
        app->model.hk_recording_idx = -1;
        wp_hotkeys_pause(app->hotkeys, false);
    }
    app->model.device_menu_open = false;
    app->model.restart_confirm = false;
    if (app->main_win) {
        wp_cui_window_destroy(app->main_win);
        app->main_win = NULL;
    }
}

static void popup_render_cb(cui_ctx *ui, void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_ui_render_popup(ui, &app->model, &app->actions);
}

static void dismiss_all_offers(wp_tray_app_t *app) {
    if (app->popup_timer_armed) {
        KillTimer(wp_host_window_hwnd(app->host), WP_TIMER_POPUP_HIDE);
        app->popup_timer_armed = false;
        app->popup_card_addr = 0;
    }
    int n = app->model.offer_count;
    uint64_t addrs[WP_UI_MAX_OFFERS];
    bool any_connecting = false;
    for (int i = 0; i < n && i < WP_UI_MAX_OFFERS; i++) {
        addrs[i] = app->model.offers[i].address;
        if (app->model.offers[i].state == WP_OFFER_CONNECTING) any_connecting = true;
    }
    app->model.offer_count = 0;
    if (any_connecting && app->nearby) {
        wp_nearby_cancel_connect(app->nearby);
    }
    if (app->nearby) {
        for (int i = 0; i < n && i < WP_UI_MAX_OFFERS; i++) {
            wp_nearby_dismiss(app->nearby, addrs[i]);
        }
    }
}

static void popup_close_cb(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    dismiss_all_offers(app);
    wake_dirty(app, WP_DIRTY_HIDE_POPUP);
}

static void show_popup(wp_tray_app_t *app) {
    if (app->model.offer_count <= 0) return;
    WP_LOG_INFO("ui", "show_popup count=%d state=%d",
                app->model.offer_count, (int)app->model.offers[0].state);
    RECT work; UINT dpi = 96;
    wp_monitor_primary(&work, &dpi);
    float sc = (float)dpi / 96.0f;
    int h_dip = 356;
    if (app->model.offer_count > 1) {
        h_dip = 150 + app->model.offer_count * 64;
        if (h_dip > 460) h_dip = 460;
    } else {
        const wp_nearby_offer_t *o = &app->model.offers[0];
        bool has_bats = o->batteries.left.has_percent || o->batteries.right.has_percent ||
                        o->batteries.case_bat.has_percent || o->batteries.headphone.has_percent;
        switch (o->state) {
        case WP_OFFER_CONNECTED:
        case WP_OFFER_BATTERY:
            h_dip = has_bats ? 356 : 272;
            break;
        case WP_OFFER_OFFER:
            h_dip = has_bats ? 386 : 296;
            break;
        case WP_OFFER_CONNECTING:
            h_dip = 288;
            break;
        case WP_OFFER_FAILED:
            h_dip = 352;
            break;
        }
    }
    int w_px = (int)(WP_POPUP_WIDTH_DIP * sc);
    int h_px = (int)(h_dip * sc);
    RECT b;
    b.right = work.right - (int)(WP_POPUP_MARGIN_DIP * sc);
    b.left = b.right - w_px;
    b.bottom = work.bottom - (int)(WP_POPUP_MARGIN_DIP * sc);
    b.top = b.bottom - h_px;
    if (b.top < work.top) b.top = work.top;

    if (!app->popup_win) {
        wp_cui_window_callbacks_t cbs;
        memset(&cbs, 0, sizeof(cbs));
        cbs.render = popup_render_cb;
        cbs.on_close_requested = popup_close_cb;
        cbs.ctx = app;
        app->popup_win = wp_cui_window_create(WP_WIN_POPUP, &b, L"XPods Nearby", NULL,
                                              &app->model.pal, &cbs);
    } else {
        wp_cui_window_set_bounds(app->popup_win, &b);
    }
    if (app->popup_win) {
        wp_cui_window_show(app->popup_win, false);
        wp_cui_window_invalidate(app->popup_win);
    }
}

static void hide_popup(wp_tray_app_t *app) {
    if (app->popup_win) {
        WP_LOG_INFO("ui", "hide_popup");
        if (app->quitting) wp_cui_window_destroy(app->popup_win);
        else wp_cui_window_close_animated(app->popup_win);
        app->popup_win = NULL;
    }
}

static void osd_render_cb(cui_ctx *ui, void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_ui_render_osd(ui, &app->model);
}

static void show_osd(wp_tray_app_t *app, wp_icon_id_t icon, wp_osd_tone_t tone,
                     bool busy, const char *title, const char *detail) {
    app->model.osd.icon = icon;
    app->model.osd.tone = tone;
    app->model.osd.busy = busy;
    strncpy_s(app->model.osd.title, sizeof(app->model.osd.title), title ? title : "", _TRUNCATE);
    strncpy_s(app->model.osd.detail, sizeof(app->model.osd.detail), detail ? detail : "", _TRUNCATE);

    RECT work; UINT dpi = 96;
    wp_monitor_primary(&work, &dpi);
    float sc = (float)dpi / 96.0f;
    int w_px = (int)(260 * sc);
    int h_px = (int)((detail && *detail ? 74 : 60) * sc);
    RECT b;
    b.left = work.left + ((work.right - work.left) - w_px) / 2;
    b.right = b.left + w_px;
    b.bottom = work.bottom - (int)(WP_OSD_MARGIN_DIP * sc);
    b.top = b.bottom - h_px;

    if (!app->osd_win) {
        wp_cui_window_callbacks_t cbs;
        memset(&cbs, 0, sizeof(cbs));
        cbs.render = osd_render_cb;
        cbs.ctx = app;
        app->osd_win = wp_cui_window_create(WP_WIN_POPUP, &b, L"XPods OSD", NULL,
                                            &app->model.pal, &cbs);
    } else {
        wp_cui_window_set_bounds(app->osd_win, &b);
    }
    if (app->osd_win) {
        wp_cui_window_show(app->osd_win, false);
        wp_cui_window_invalidate(app->osd_win);
    }
    if (app->host) {
        SetTimer(wp_host_window_hwnd(app->host), WP_TIMER_OSD_HIDE, 2400, NULL);
    }
}

static void hide_osd(wp_tray_app_t *app) {
    if (app->host) KillTimer(wp_host_window_hwnd(app->host), WP_TIMER_OSD_HIDE);
    if (app->osd_win) {
        if (app->quitting) wp_cui_window_destroy(app->osd_win);
        else wp_cui_window_close_animated(app->osd_win);
        app->osd_win = NULL;
    }
}

/* ---- Hotkey execution ---- */

static void play_cue(wp_tray_app_t *app, wp_sound_cue_t cue) {
    if (app->model.hk_sounds) wp_sounds_play(cue);
}

static void run_hotkey(wp_tray_app_t *app, int hk_id) {
    if (hk_id == WP_POPUP_HOTKEY_ID) {
        if (app->popup_win) {
            app->model.popup_show_hint = true;
            SetForegroundWindow(wp_cui_window_hwnd(app->popup_win));
            wp_cui_window_invalidate(app->popup_win);
        }
        return;
    }
    wp_hk_group_t groups[16];
    bool conflicted = false;
    int gcnt = wp_hotkeys_resolve(app->hotkeys, hk_id, groups, &conflicted);
    if (conflicted) {
        play_cue(app, WP_CUE_ERROR);
        show_osd(app, WP_ICO_WARNING, WP_OSD_FAIL, false, "Hotkey conflict",
                 "This hotkey is set for two things that clash. Change it in XPods.");
        return;
    }
    const wp_ui_device_view_t *d = wp_ui_cur_device(&app->model);
    wp_aap_session_t *sess = wp_conn_mgr_acquire_session(app->conn);

    for (int gi = 0; gi < gcnt; gi++) {
        const wp_hk_group_t *g = &groups[gi];
        const char *act = g->actions[0];
        bool is_toggle = (g->count == 2);

        if (strcmp(g->setting, "window") == 0) {
            if (app->main_win) hide_main(app);
            else show_main(app, WP_PAGE_COUNT);
            continue;
        }
        if (strcmp(g->setting, "connection") == 0) {
            if (!d) continue;
            bool conn = d->attached;
            bool want_on = is_toggle ? !conn : (strcmp(act, "connection.on") == 0);
            if (want_on) {
                enqueue_ui_action(app, WP_ASYNC_CONNECT, d->address, NULL, true);
                play_cue(app, WP_CUE_ON);
                show_osd(app, WP_ICO_BLUETOOTH, WP_OSD_PENDING, true, d->name, "Connecting...");
            } else {
                enqueue_ui_action(app, WP_ASYNC_DISCONNECT, d->address, NULL, true);
                play_cue(app, WP_CUE_OFF);
                show_osd(app, WP_ICO_BLUETOOTH, WP_OSD_MODE, false, d->name, "Not connected");
            }
            continue;
        }
        if (strcmp(g->setting, "mixer") == 0) {
            wp_mixer_config_t mc;
            wp_settings_get_mixer(app->settings, &mc);
            bool want_on = is_toggle ? !mc.enabled : (strcmp(act, "mixer.on") == 0);
            wp_mixer_config_free(&mc);
            wp_mixer_set_enabled(app->mixer, want_on);
            play_cue(app, want_on ? WP_CUE_ON : WP_CUE_OFF);
            show_osd(app, WP_ICO_MIXER, want_on ? WP_OSD_ON : WP_OSD_MODE, false, "Mixer",
                     want_on ? "On" : "Off");
            wake_dirty(app, WP_DIRTY_MIXER);
            continue;
        }
        if (!d) {
            play_cue(app, WP_CUE_ERROR);
            show_osd(app, WP_ICO_WARNING, WP_OSD_FAIL, false, "XPods", "Connect your AirPods first.");
            continue;
        }
        if (strcmp(g->setting, "lowLatency") == 0 || strcmp(g->setting, "lowLatencyMic") == 0 ||
            strcmp(g->setting, "handsFree") == 0) {
            wp_host_settings_t hs = wp_settings_get_host(app->settings, d->address);
            if (strcmp(g->setting, "lowLatency") == 0) {
                bool on = is_toggle ? !hs.low_latency : (strcmp(act, "lowLatency.on") == 0);
                hs.low_latency = on;
                enqueue_ui_action(app, WP_ASYNC_SET_HOST, d->address, &hs, true);
                play_cue(app, on ? WP_CUE_ON : WP_CUE_OFF);
                show_osd(app, WP_ICO_LATENCY, on ? WP_OSD_ON : WP_OSD_MODE, false, "Low audio latency", on ? "On" : "Off");
            } else if (strcmp(g->setting, "lowLatencyMic") == 0) {
                bool on = is_toggle ? !hs.low_latency_mic : (strcmp(act, "lowLatencyMic.on") == 0);
                hs.low_latency_mic = on;
                enqueue_ui_action(app, WP_ASYNC_SET_HOST, d->address, &hs, true);
                play_cue(app, on ? WP_CUE_ON : WP_CUE_OFF);
                show_osd(app, WP_ICO_LATENCY, on ? WP_OSD_ON : WP_OSD_MODE, false, "Low mic latency", on ? "On" : "Off");
            } else {
                bool on = is_toggle ? hs.disable_hands_free : (strcmp(act, "handsFree.on") == 0);
                hs.disable_hands_free = !on;
                enqueue_ui_action(app, WP_ASYNC_SET_HOST, d->address, &hs, true);
                play_cue(app, on ? WP_CUE_ON : WP_CUE_OFF);
                show_osd(app, WP_ICO_HANDS_FREE, on ? WP_OSD_ON : WP_OSD_MODE, false, "Hands-Free mode", on ? "On" : "Off");
            }
            continue;
        }
        if (strcmp(g->setting, "mic") == 0) {
            wp_host_settings_t hs = wp_settings_get_host(app->settings, d->address);
            wp_mic_mode_t cur = wp_ui_effective_mic_mode(&app->model, hs.mic_mode);
            wp_mic_mode_t target = cur;
            if (strcmp(act, "mic.cycle") == 0) {
                uint8_t mask = app->model.mic_cfg.mode_mask;
                int en = ((mask & 1u) ? 1 : 0) + ((mask & 2u) ? 1 : 0) + ((mask & 4u) ? 1 : 0);
                if (en <= 1) {
                    play_cue(app, WP_CUE_ERROR);
                    show_osd(app, WP_ICO_WARNING, WP_OSD_FAIL, false, "Mic mode",
                             "Only one mic mode is on. Turn on more in Mic modes.");
                    continue;
                }
                for (int step = 1; step <= 3; step++) {
                    int cand = ((int)cur + step) % 3;
                    if (mask & (uint8_t)(1u << cand)) { target = (wp_mic_mode_t)cand; break; }
                }
            } else {
                if (strcmp(act, "mic.standard") == 0) target = WP_MIC_MODE_STANDARD;
                else if (strcmp(act, "mic.voiceIsolation") == 0) target = WP_MIC_MODE_VOICE_ISOLATION;
                else target = WP_MIC_MODE_WIDE_SPECTRUM;
                if ((app->model.mic_cfg.mode_mask & (uint8_t)(1u << (int)target)) == 0) {
                    char msg[96];
                    snprintf(msg, sizeof(msg), "Turn on %s in Mic modes first.", wp_ui_mic_mode_label(target));
                    play_cue(app, WP_CUE_ERROR);
                    show_osd(app, WP_ICO_WARNING, WP_OSD_FAIL, false, "Mic mode", msg);
                    continue;
                }
                if (target == cur && app->has_prev_mic && app->prev_mic != cur) {
                    target = app->prev_mic;
                }
            }
            app->prev_mic = cur;
            app->has_prev_mic = true;
            hs.mic_mode = target;
            wp_settings_set_host(app->settings, d->address, &hs);
            wp_sound_cue_t cue = (target == WP_MIC_MODE_VOICE_ISOLATION) ? WP_CUE_VOICE_ISOLATION
                               : (target == WP_MIC_MODE_WIDE_SPECTRUM)   ? WP_CUE_WIDE_SPECTRUM
                               : WP_CUE_STANDARD;
            wp_icon_id_t ico = (target == WP_MIC_MODE_VOICE_ISOLATION) ? WP_ICO_MIC_VOICE
                             : (target == WP_MIC_MODE_WIDE_SPECTRUM)   ? WP_ICO_MIC_WIDE
                             : WP_ICO_MIC_STANDARD;
            play_cue(app, cue);
            show_osd(app, ico, WP_OSD_MODE, false, "Mic mode", wp_ui_mic_mode_label(target));
            wake_dirty(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_MIC);
            continue;
        }
        /* AAP live settings require active session. */
        if (!sess || !d->attached || d->session_status != WP_SESSION_READY) {
            play_cue(app, WP_CUE_ERROR);
            show_osd(app, WP_ICO_WARNING, WP_OSD_FAIL, false, "XPods", "Connect your AirPods first.");
            continue;
        }
        if (strcmp(g->setting, "noise") == 0) {
            if ((d->capabilities & WP_CAP_LISTENING_MODE) == 0) {
                play_cue(app, WP_CUE_ERROR);
                show_osd(app, WP_ICO_WARNING, WP_OSD_FAIL, false, "Noise control", "Your AirPods don't have this.");
                continue;
            }
            wp_listening_mode_t cur = d->has_listening_mode ? d->listening_mode : WP_LM_TRANSPARENCY;
            wp_listening_mode_t target = cur;
            if (strcmp(act, "noise.cycle") == 0) {
                wp_stem_modes_t sm = d->has_stem_modes ? d->stem_modes : WP_DEFAULT_STEM_MODES;
                static const struct { wp_stem_modes_t bit; wp_listening_mode_t lm; } order[4] = {
                    { WP_STEM_OFF, WP_LM_OFF },
                    { WP_STEM_TRANSPARENCY, WP_LM_TRANSPARENCY },
                    { WP_STEM_ADAPTIVE, WP_LM_ADAPTIVE },
                    { WP_STEM_NC, WP_LM_NC }
                };
                int cur_i = 0;
                for (int i = 0; i < 4; i++) if (order[i].lm == cur) cur_i = i;
                for (int step = 1; step <= 4; step++) {
                    int idx = (cur_i + step) % 4;
                    if (sm & order[idx].bit) { target = order[idx].lm; break; }
                }
            } else {
                if (strcmp(act, "noise.off") == 0) target = WP_LM_OFF;
                else if (strcmp(act, "noise.transparency") == 0) target = WP_LM_TRANSPARENCY;
                else if (strcmp(act, "noise.adaptive") == 0) target = WP_LM_ADAPTIVE;
                else target = WP_LM_NC;
                if (target == WP_LM_OFF && (d->capabilities & WP_CAP_ALLOW_OFF) && !d->allow_off) {
                    show_osd(app, WP_ICO_WARNING, WP_OSD_FAIL, false, "Noise control",
                             "Turn on Allow \"Off\" in listening modes first.");
                    continue;
                }
                if (target == cur && app->has_prev_lm && app->prev_lm != cur) {
                    target = app->prev_lm;
                }
            }
            app->prev_lm = cur;
            app->has_prev_lm = true;
            wp_aap_session_set_listening_mode(sess, target);
            const char *lbl = (target == WP_LM_OFF) ? "Off"
                            : (target == WP_LM_NC)  ? "Noise Cancellation"
                            : (target == WP_LM_ADAPTIVE) ? "Adaptive" : "Transparency";
            wp_icon_id_t ico = (target == WP_LM_OFF) ? WP_ICO_NC_OFF
                             : (target == WP_LM_NC)  ? WP_ICO_NC_ANC
                             : (target == WP_LM_ADAPTIVE) ? WP_ICO_NC_ADAPTIVE : WP_ICO_NC_TRANSPARENCY;
            show_osd(app, ico, WP_OSD_MODE, false, "Noise control", lbl);
        } else if (strcmp(g->setting, "conversation") == 0) {
            bool on = is_toggle ? !d->conversation_awareness : (strcmp(act, "conversation.on") == 0);
            wp_aap_session_set_conversation_awareness(sess, on);
            play_cue(app, on ? WP_CUE_ON : WP_CUE_OFF);
            show_osd(app, WP_ICO_CONVERSATION, on ? WP_OSD_ON : WP_OSD_MODE, false, "Conversation awareness", on ? "On" : "Off");
        } else if (strcmp(g->setting, "hearingAid") == 0) {
            bool on = is_toggle ? !d->hearing_aid_enabled : (strcmp(act, "hearingAid.on") == 0);
            wp_aap_session_set_hearing_aid(sess, on);
            play_cue(app, on ? WP_CUE_ON : WP_CUE_OFF);
            show_osd(app, WP_ICO_EAR, on ? WP_OSD_ON : WP_OSD_MODE, false, "Hearing Aid", on ? "On" : "Off");
        } else if (strcmp(g->setting, "mediaAssist") == 0) {
            bool on = is_toggle ? !d->media_assist_media : (strcmp(act, "mediaAssist.on") == 0);
            wp_aap_session_set_media_assist_media(sess, on);
            play_cue(app, on ? WP_CUE_ON : WP_CUE_OFF);
            show_osd(app, WP_ICO_MEDIA_ASSIST, on ? WP_OSD_ON : WP_OSD_MODE, false, "Media Assist", on ? "On" : "Off");
        }
    }
    if (sess) wp_aap_session_release(sess);
}

/* ---- Host window callbacks ---- */

static void host_on_colors(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_tray_menu_flush_themes();
    refresh_models(app, WP_DIRTY_THEME | WP_DIRTY_TRAY);
}

static void host_on_display(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    update_tray(app);
}

static void host_on_hotkey(void *ctx, int id) {
    run_hotkey((wp_tray_app_t *)ctx, id);
}

static void host_on_tray(void *ctx, UINT msg) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK) {
        if (app->main_win) hide_main(app);
        else show_main(app, WP_PAGE_COUNT);
    } else if (msg == WM_RBUTTONUP || msg == WM_CONTEXTMENU) {
        bool startup = wp_startup_is_enabled();
        int cmd = wp_tray_menu_show(wp_host_window_hwnd(app->host),
                                    L"Open XPods", L"Start with Windows", startup, L"Quit XPods");
        if (cmd == WP_TRAY_CMD_OPEN) {
            show_main(app, WP_PAGE_COUNT);
        } else if (cmd == WP_TRAY_CMD_STARTUP) {
            wp_startup_set_enabled(!startup);
            refresh_models(app, WP_DIRTY_STATE);
        } else if (cmd == WP_TRAY_CMD_QUIT) {
            app->quitting = true;
            PostQuitMessage(0);
        }
    }
}

static void host_on_wake(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    LONG flags = InterlockedExchange(&app->dirty, 0);
    if (flags & WP_DIRTY_HIDE_MAIN)  hide_main(app);
    if (flags & WP_DIRTY_HIDE_POPUP) hide_popup(app);
    if (flags & WP_DIRTY_SHOW_MAIN)  show_main(app, WP_PAGE_HOME);
    flags &= ~(WP_DIRTY_HIDE_MAIN | WP_DIRTY_HIDE_POPUP | WP_DIRTY_SHOW_MAIN);
    if (flags != 0) refresh_models(app, flags);
}

static void host_on_timer(void *ctx, UINT_PTR tid) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (tid == WP_TIMER_OSD_HIDE) {
        hide_osd(app);
    } else if (tid == WP_TIMER_TOAST_HIDE) {
        KillTimer(wp_host_window_hwnd(app->host), WP_TIMER_TOAST_HIDE);
        set_toast(app, WP_TOAST_NONE, NULL);
    } else if (tid == WP_TIMER_POPUP_HIDE) {
        KillTimer(wp_host_window_hwnd(app->host), WP_TIMER_POPUP_HIDE);
        app->popup_timer_armed = false;
        app->popup_card_addr = 0;
        dismiss_all_offers(app);
        hide_popup(app);
    }
}

/* ---- UI action callbacks ---- */

static void act_navigate(void *ctx, wp_ui_page_t page) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    app->model.prev_page = app->model.page;
    app->model.page = page;
    app->model.device_menu_open = false;
    if (page == WP_PAGE_MIXER) refresh_models(app, WP_DIRTY_MIXER);
    if (page == WP_PAGE_HOTKEYS) refresh_models(app, WP_DIRTY_HOTKEYS);
    if (app->main_win) wp_cui_window_invalidate(app->main_win);
}

static void act_back(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (app->model.hk_recording_idx >= 0) {
        app->model.hk_recording_idx = -1;
        wp_hotkeys_pause(app->hotkeys, false);
    }
    if (app->model.page == WP_PAGE_MIC_MODES || app->model.page == WP_PAGE_MIXER ||
        app->model.page == WP_PAGE_HOTKEYS) {
        app->model.page = WP_PAGE_WINDOWS;
    } else if (app->model.page == WP_PAGE_LEGAL && !app->model.prefs.first_run_done) {
        app->model.page = WP_PAGE_FIRST_RUN;
    } else {
        app->model.page = (app->model.device_count == 0) ? WP_PAGE_EMPTY : WP_PAGE_HOME;
    }
    if (app->main_win) wp_cui_window_invalidate(app->main_win);
}

static void act_win_min(void *ctx)   { wp_tray_app_t *a = (wp_tray_app_t *)ctx; if (a->main_win) wp_cui_window_minimize(a->main_win); }
static void act_win_close(void *ctx) { wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_HIDE_MAIN); }
static void act_win_drag(void *ctx)  { wp_tray_app_t *a = (wp_tray_app_t *)ctx; if (a->main_win) wp_cui_window_begin_drag(a->main_win); }

static void act_first_run_agree(void *ctx, bool startup) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_startup_set_enabled(startup);
    wp_ui_prefs_t p = wp_settings_get_ui(app->settings);
    p.first_run_done = true;
    wp_settings_set_ui(app->settings, &p);
    refresh_models(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE);
}

static void act_open_bt(void *ctx)      { (void)ctx; open_shell_target(L"ms-settings:bluetooth"); }
static void act_open_add(void *ctx)     { (void)ctx; open_shell_target(L"ms-settings-connectabledevices:devicediscovery"); }
static void act_open_lic(void *ctx) {
    (void)ctx;
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        wchar_t *slash = wcsrchr(path, L'\\');
        if (slash) *(slash + 1) = L'\0';
        if (wcslen(path) + wcslen(L"LICENSE.txt") < MAX_PATH) {
            wcscat_s(path, MAX_PATH, L"LICENSE.txt");
            if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
                open_shell_target(path);
                return;
            }
        }
    }
    open_exe_file(L"LICENSE");
}
static void act_open_notices(void *ctx) { (void)ctx; open_exe_file(L"THIRD-PARTY-NOTICES.txt"); }
static void act_open_support(void *ctx) { (void)ctx; open_shell_target(WP_SUPPORT_URL); }
static bool is_trusted_release_url(const char *url) {
    if (!url || !url[0]) return false;
    const char *prefix = "https://github.com/0xramin/XPods/releases/";
    return _strnicmp(url, prefix, strlen(prefix)) == 0;
}

static void act_open_notes(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (!is_trusted_release_url(app->model.update.notes_url)) return;
    wchar_t wurl[512];
    utf8_to_wide(app->model.update.notes_url, wurl, WP_ARRAY_LEN(wurl));
    open_shell_target(wurl);
}
static void act_restart_now(void *ctx)   { (void)ctx; do_system_restart(); }
static void act_restart_later(void *ctx) { wake_dirty((wp_tray_app_t *)ctx, WP_DIRTY_HIDE_MAIN); }

static void act_select_dev(void *ctx, uint64_t addr) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    app->selected_addr = addr;
    wp_settings_set_last_used(app->settings, addr);
    refresh_models(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_TRAY);
}

static void act_connect_dev(void *ctx, uint64_t addr) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    enqueue_ui_action(app, WP_ASYNC_CONNECT, addr, NULL, false);
}

static void act_disconnect_dev(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    enqueue_ui_action(app, WP_ASYNC_DISCONNECT, 0, NULL, false);
}

static void act_set_lm(void *ctx, wp_listening_mode_t m) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_listening_mode(s, m); wp_aap_session_release(s); }
}
static void act_set_ear(void *ctx, bool on) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_ear_detection(s, on); wp_aap_session_release(s); }
}
static void act_set_conv(void *ctx, bool on) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_conversation_awareness(s, on); wp_aap_session_release(s); }
}
static void act_set_duck(void *ctx, int pct, bool commit) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    const wp_ui_device_view_t *d = wp_ui_cur_device(&app->model);
    if (!d) return;
    if (commit) {
        wp_host_settings_t hs = wp_settings_get_host(app->settings, d->address);
        hs.duck_percent = pct;
        wp_settings_set_host(app->settings, d->address, &hs);
    }
    app->model.devices[app->model.selected_idx].host.duck_percent = pct;
}
static void act_set_one_bud(void *ctx, bool on) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_one_bud_anc(s, on); wp_aap_session_release(s); }
}
static void act_set_pvol(void *ctx, bool on) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_personalized_volume(s, on); wp_aap_session_release(s); }
}
static void act_set_allow_off(void *ctx, bool on) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_allow_off(s, on); wp_aap_session_release(s); }
}
static void act_set_hr(void *ctx, bool on) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_heart_rate(s, on); wp_aap_session_release(s); }
}
static void act_set_ha(void *ctx, bool on) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_hearing_aid(s, on); wp_aap_session_release(s); }
}
static void act_set_ma_media(void *ctx, bool on) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_media_assist_media(s, on); wp_aap_session_release(s); }
}
static void act_set_ma_calls(void *ctx, bool on) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_media_assist_calls(s, on); wp_aap_session_release(s); }
}
static void act_set_mic_side(void *ctx, wp_mic_side_t side) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_mic_side(s, side); wp_aap_session_release(s); }
}
static void act_set_stem(void *ctx, wp_stem_modes_t modes) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_stem_modes(s, modes); wp_aap_session_release(s); }
}
static void act_set_ps(void *ctx, wp_press_speed_t sp) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_press_speed(s, sp); wp_aap_session_release(s); }
}
static void act_set_hd(void *ctx, wp_hold_duration_t hd) {
    wp_aap_session_t *s = wp_conn_mgr_acquire_session(((wp_tray_app_t *)ctx)->conn);
    if (s) { wp_aap_session_set_hold_duration(s, hd); wp_aap_session_release(s); }
}
static void act_set_tone(void *ctx, uint8_t vol, bool commit) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    if (app->model.selected_idx >= 0) app->model.devices[app->model.selected_idx].tone_volume = vol;
    if (commit) {
        wp_aap_session_t *s = wp_conn_mgr_acquire_session(app->conn);
        if (s) { wp_aap_session_set_tone_volume(s, vol); wp_aap_session_release(s); }
    }
}

static void act_set_hf_dis(void *ctx, bool disabled) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    const wp_ui_device_view_t *d = wp_ui_cur_device(&app->model);
    if (!d) return;
    wp_host_settings_t hs = wp_settings_get_host(app->settings, d->address);
    hs.disable_hands_free = disabled;
    enqueue_ui_action(app, WP_ASYNC_SET_HOST, d->address, &hs, false);
}
static void act_set_hd_voice(void *ctx, bool on) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    const wp_ui_device_view_t *d = wp_ui_cur_device(&app->model);
    if (!d) return;
    wp_host_settings_t hs = wp_settings_get_host(app->settings, d->address);
    hs.hd_voice = on;
    enqueue_ui_action(app, WP_ASYNC_SET_HOST, d->address, &hs, false);
}
static void act_set_ll(void *ctx, bool on) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    const wp_ui_device_view_t *d = wp_ui_cur_device(&app->model);
    if (!d) return;
    wp_host_settings_t hs = wp_settings_get_host(app->settings, d->address);
    hs.low_latency = on;
    enqueue_ui_action(app, WP_ASYNC_SET_HOST, d->address, &hs, false);
}
static void act_set_ll_mic(void *ctx, bool on) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    const wp_ui_device_view_t *d = wp_ui_cur_device(&app->model);
    if (!d) return;
    wp_host_settings_t hs = wp_settings_get_host(app->settings, d->address);
    hs.low_latency_mic = on;
    enqueue_ui_action(app, WP_ASYNC_SET_HOST, d->address, &hs, false);
}
static void act_set_mic_mode(void *ctx, wp_mic_mode_t mode) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    const wp_ui_device_view_t *d = wp_ui_cur_device(&app->model);
    if (!d) return;
    wp_host_settings_t hs = wp_settings_get_host(app->settings, d->address);
    hs.mic_mode = mode;
    wp_settings_set_host(app->settings, d->address, &hs);
    wake_dirty(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_MIC);
}
static void act_set_mic_mask(void *ctx, uint8_t mask) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_mic_config_t mc = wp_settings_get_mic(app->settings);
    mc.mode_mask = mask;
    wp_settings_set_mic(app->settings, &mc);
    wake_dirty(app, WP_DIRTY_MIC);
}
static void act_set_mic_model(void *ctx, wp_mic_mode_t mode, const char *id) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_mic_config_t mc = wp_settings_get_mic(app->settings);
    strncpy_s(mc.models[(int)mode], 64, id ? id : "", _TRUNCATE);
    wp_settings_set_mic(app->settings, &mc);
    wake_dirty(app, WP_DIRTY_MIC);
}
static void act_set_mic_enh(void *ctx, const char *id) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_mic_config_t mc = wp_settings_get_mic(app->settings);
    mc.has_enhancement = (id && *id);
    strncpy_s(mc.enhancement, 64, mc.has_enhancement ? id : "", _TRUNCATE);
    wp_settings_set_mic(app->settings, &mc);
    wake_dirty(app, WP_DIRTY_MIC);
}

static void act_set_mixer_en(void *ctx, bool on) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_mixer_set_enabled(app->mixer, on);
    wake_dirty(app, WP_DIRTY_MIXER);
}
static void act_set_mix_hdisc(void *ctx, bool hide) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_ui_prefs_t p = wp_settings_get_ui(app->settings);
    p.mixer_hide_disconnected = hide;
    wp_settings_set_ui(app->settings, &p);
    refresh_models(app, WP_DIRTY_MIXER);
}
static void act_set_mix_hdis(void *ctx, bool hide) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_ui_prefs_t p = wp_settings_get_ui(app->settings);
    p.mixer_hide_disabled = hide;
    wp_settings_set_ui(app->settings, &p);
    refresh_models(app, WP_DIRTY_MIXER);
}
static void act_set_mix_pick(void *ctx, const char *id, bool on) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_mixer_set_picked(app->mixer, id, on);
    wake_dirty(app, WP_DIRTY_MIXER);
}
static void act_set_mix_vol(void *ctx, const char *id, int pct, bool commit) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_mixer_set_volume(app->mixer, id, pct, commit);
}

static void act_set_hk_sounds(void *ctx, bool on) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_hotkey_config_t cfg;
    wp_settings_get_hotkeys(app->settings, &cfg);
    wp_hotkey_config_t eff;
    wp_hotkeys_effective(&cfg, &eff);
    eff.sounds = on;
    wp_settings_set_hotkeys(app->settings, &eff);
    wp_hotkey_config_free(&eff);
    wp_hotkey_config_free(&cfg);
    app->model.hk_sounds = on;
    if (app->main_win) wp_cui_window_invalidate(app->main_win);
}
static void act_hk_start(void *ctx, int idx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    app->model.hk_recording_idx = idx;
    app->model.hk_held_mods = 0;
    app->model.hk_need_mod = false;
    wp_hotkeys_pause(app->hotkeys, true);
    if (app->main_win) wp_cui_window_invalidate(app->main_win);
}
static void act_hk_cancel(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    app->model.hk_recording_idx = -1;
    app->model.hk_held_mods = 0;
    app->model.hk_need_mod = false;
    wp_hotkeys_pause(app->hotkeys, false);
    if (app->main_win) wp_cui_window_invalidate(app->main_win);
}
static void act_hk_clear(void *ctx, int idx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    const char *act_name = WP_HOTKEY_ACTIONS[idx];
    wp_hotkey_config_t cfg;
    wp_settings_get_hotkeys(app->settings, &cfg);
    wp_hotkey_config_t eff;
    wp_hotkeys_effective(&cfg, &eff);
    for (size_t i = 0; i < eff.binding_count; i++) {
        if (eff.bindings[i].action && strcmp(eff.bindings[i].action, act_name) == 0) {
            free(eff.bindings[i].action);
            eff.bindings[i] = eff.bindings[eff.binding_count - 1];
            eff.binding_count--;
            break;
        }
    }
    eff.has_bindings = true;
    wp_settings_set_hotkeys(app->settings, &eff);
    wp_hotkey_config_free(&eff);
    wp_hotkey_config_free(&cfg);
    apply_hotkeys_from_settings(app);
    if (app->main_win) wp_cui_window_invalidate(app->main_win);
}

static void act_set_startup(void *ctx, bool on) {
    wp_startup_set_enabled(on);
    refresh_models((wp_tray_app_t *)ctx, WP_DIRTY_STATE);
}
static void act_set_case_popup(void *ctx, bool on) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_ui_prefs_t p = wp_settings_get_ui(app->settings);
    p.has_show_case_popup = true;
    p.show_case_popup = on;
    wp_settings_set_ui(app->settings, &p);
    refresh_models(app, WP_DIRTY_OFFERS | WP_DIRTY_STATE);
}
static void act_set_theme(void *ctx, const char *theme) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_ui_prefs_t p = wp_settings_get_ui(app->settings);
    strncpy_s(p.theme, sizeof(p.theme), theme, _TRUNCATE);
    wp_settings_set_ui(app->settings, &p);
    refresh_models(app, WP_DIRTY_THEME);
}
static void act_set_accent(void *ctx, bool on) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_ui_prefs_t p = wp_settings_get_ui(app->settings);
    p.use_accent = on;
    wp_settings_set_ui(app->settings, &p);
    refresh_models(app, WP_DIRTY_THEME);
}
static void act_set_auto_upd(void *ctx, bool on) { wp_svc_status_set_auto_update(((wp_tray_app_t *)ctx)->svc_status, on); }
static void act_chk_upd(void *ctx)              { wp_svc_status_check_update(((wp_tray_app_t *)ctx)->svc_status); }
static void act_upd_now(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
#ifndef XPODS_SIGNER_THUMBPRINT
#define XPODS_SIGNER_THUMBPRINT ""
#endif
    if (strlen(XPODS_SIGNER_THUMBPRINT) != 64) {
        if (is_trusted_release_url(app->model.update.notes_url)) {
            wchar_t wurl[512];
            utf8_to_wide(app->model.update.notes_url, wurl, WP_ARRAY_LEN(wurl));
            open_shell_target(wurl);
        } else {
            open_shell_target(L"https://github.com/0xramin/XPods/releases/latest");
        }
        return;
    }
    wp_svc_status_update_now(app->svc_status);
}
static void act_dismiss_upd(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    wp_ui_prefs_t p = wp_settings_get_ui(app->settings);
    p.has_dismissed_update = true;
    strncpy_s(p.dismissed_update, sizeof(p.dismissed_update), app->model.update.available, _TRUNCATE);
    wp_settings_set_ui(app->settings, &p);
    refresh_models(app, WP_DIRTY_UPDATE);
}
static void act_dismiss_toast(void *ctx) { set_toast((wp_tray_app_t *)ctx, WP_TOAST_NONE, NULL); }

static void act_pop_conn(void *ctx, uint64_t addr)    { wp_nearby_connect(((wp_tray_app_t *)ctx)->nearby, addr); }
static void act_pop_cancel(void *ctx)                 { wp_nearby_cancel_connect(((wp_tray_app_t *)ctx)->nearby); }
static void act_pop_dismiss(void *ctx, uint64_t addr) { wp_nearby_dismiss(((wp_tray_app_t *)ctx)->nearby, addr); }
static void act_pop_close(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    dismiss_all_offers(app);
    wake_dirty(app, WP_DIRTY_HIDE_POPUP);
}
static void act_pop_open(void *ctx) {
    wp_tray_app_t *app = (wp_tray_app_t *)ctx;
    dismiss_all_offers(app);
    wake_dirty(app, WP_DIRTY_HIDE_POPUP | WP_DIRTY_SHOW_MAIN);
}

static void init_actions(wp_tray_app_t *app) {
    wp_ui_actions_t *a = &app->actions;
    a->ctx = app;
    a->navigate = act_navigate;
    a->back = act_back;
    a->win_minimize = act_win_min;
    a->win_close = act_win_close;
    a->win_drag = act_win_drag;
    a->first_run_agree = act_first_run_agree;
    a->open_bluetooth_settings = act_open_bt;
    a->open_add_device = act_open_add;
    a->open_license = act_open_lic;
    a->open_notices = act_open_notices;
    a->open_release_notes = act_open_notes;
    a->open_support = act_open_support;
    a->restart_now = act_restart_now;
    a->restart_later = act_restart_later;
    a->select_device = act_select_dev;
    a->connect_device = act_connect_dev;
    a->disconnect_device = act_disconnect_dev;
    a->set_listening_mode = act_set_lm;
    a->set_ear_detection = act_set_ear;
    a->set_conversation_awareness = act_set_conv;
    a->set_duck_percent = act_set_duck;
    a->set_one_bud_anc = act_set_one_bud;
    a->set_personalized_volume = act_set_pvol;
    a->set_allow_off = act_set_allow_off;
    a->set_heart_rate = act_set_hr;
    a->set_hearing_aid = act_set_ha;
    a->set_media_assist_media = act_set_ma_media;
    a->set_media_assist_calls = act_set_ma_calls;
    a->set_mic_side = act_set_mic_side;
    a->set_stem_modes = act_set_stem;
    a->set_press_speed = act_set_ps;
    a->set_hold_duration = act_set_hd;
    a->set_tone_volume = act_set_tone;
    a->set_hands_free_disabled = act_set_hf_dis;
    a->set_hd_voice = act_set_hd_voice;
    a->set_low_latency = act_set_ll;
    a->set_low_latency_mic = act_set_ll_mic;
    a->set_mic_mode = act_set_mic_mode;
    a->set_mic_modes_mask = act_set_mic_mask;
    a->set_mic_model = act_set_mic_model;
    a->set_mic_enhancement = act_set_mic_enh;
    a->set_mixer_enabled = act_set_mixer_en;
    a->set_mixer_hide_disconnected = act_set_mix_hdisc;
    a->set_mixer_hide_disabled = act_set_mix_hdis;
    a->set_mixer_picked = act_set_mix_pick;
    a->set_mixer_volume = act_set_mix_vol;
    a->set_hotkey_sounds = act_set_hk_sounds;
    a->hotkey_start_record = act_hk_start;
    a->hotkey_cancel_record = act_hk_cancel;
    a->hotkey_clear = act_hk_clear;
    a->set_startup = act_set_startup;
    a->set_case_popup = act_set_case_popup;
    a->set_theme = act_set_theme;
    a->set_use_accent = act_set_accent;
    a->set_auto_update = act_set_auto_upd;
    a->check_update = act_chk_upd;
    a->update_now = act_upd_now;
    a->dismiss_update = act_dismiss_upd;
    a->dismiss_toast = act_dismiss_toast;
    a->popup_connect = act_pop_conn;
    a->popup_cancel = act_pop_cancel;
    a->popup_dismiss = act_pop_dismiss;
    a->popup_close = act_pop_close;
    a->popup_open_main = act_pop_open;
}

/* ---- Lifecycle ---- */

wp_tray_app_t *wp_tray_app_create(HINSTANCE hinst, bool start_hidden) {
    wp_tray_app_t *app = (wp_tray_app_t *)calloc(1, sizeof(*app));
    if (!app) return NULL;
    app->hinst = hinst;
    app->start_hidden = start_hidden;
    app->model.selected_idx = -1;
    app->model.hk_recording_idx = -1;
    InitializeCriticalSection(&app->lock);
    init_actions(app);

    wp_host_callbacks_t hcbs;
    memset(&hcbs, 0, sizeof(hcbs));
    hcbs.on_colors_changed = host_on_colors;
    hcbs.on_display_changed = host_on_display;
    hcbs.on_hotkey = host_on_hotkey;
    hcbs.on_tray_msg = host_on_tray;
    hcbs.on_wake = host_on_wake;
    hcbs.on_timer = host_on_timer;
    hcbs.ctx = app;
    app->host = wp_host_window_create(&hcbs);

    app->settings = wp_settings_create();
    wp_settings_add_host_listener(app->settings, settings_on_host, app);
    wp_settings_add_mic_listener(app->settings, settings_on_mic, app);

    wp_service_status_callbacks_t sscbs;
    memset(&sscbs, 0, sizeof(sscbs));
    sscbs.on_state_changed = svc_on_state;
    sscbs.on_update_changed = svc_on_update;
    sscbs.ctx = app;
    app->svc_status = wp_svc_status_create(&sscbs);

    app->conn = wp_conn_mgr_create(app->settings);
    wp_conn_listener_t cl;
    memset(&cl, 0, sizeof(cl));
    cl.on_attached = conn_on_attached;
    cl.on_detached = conn_on_detached;
    cl.on_link_changed = conn_on_link;
    cl.on_devices_changed = conn_on_devices;
    cl.on_handsfree_failed = conn_on_hf_failed;
    cl.on_handsfree_changing = conn_on_hf_changing;
    cl.on_hd_voice_changed = conn_on_hd_changed;
    cl.ctx = app;
    wp_conn_mgr_add_listener(app->conn, &cl);

    app->mic = wp_mic_pipeline_create(app->conn);
    wp_mic_pipeline_listener_t ml;
    memset(&ml, 0, sizeof(ml));
    ml.on_status = mic_on_status;
    ml.on_stage = mic_on_stage;
    ml.on_stage_stopped = mic_on_stage_stopped;
    ml.ctx = app;
    wp_mic_pipeline_add_listener(app->mic, &ml);

    app->ear_pause = wp_ear_pause_create(app->conn);
    app->ducker = wp_conv_ducker_create(app->conn, app->mic);
    app->keep_alive = wp_keep_alive_create(app->conn, ka_on_failed, app);
    app->mixer = wp_mixer_create(app->conn, app->mic, mixer_on_changed, app);
    app->out_watch = wp_output_watcher_create(app->conn);

    wp_nearby_callbacks_t ncbs;
    memset(&ncbs, 0, sizeof(ncbs));
    ncbs.on_offers_changed = nearby_on_offers;
    ncbs.on_nearby_changed = nearby_on_nearby;
    ncbs.on_case_opened = nearby_on_case;
    ncbs.ctx = app;
    app->nearby = wp_nearby_create(app->conn, &ncbs);

    wp_hotkey_reg_iface_t hri = { hk_reg_cb, hk_unreg_cb, app };
    app->hotkeys = wp_hotkeys_create(&hri);

    wp_svc_status_start(app->svc_status);
    wp_conn_mgr_start(app->conn);
    wp_nearby_start(app->nearby);

    InitializeCriticalSection(&app->action_lock);
    InitializeConditionVariable(&app->action_cv);
    uintptr_t ath = _beginthreadex(NULL, 0, ui_action_thread, app, 0, NULL);
    if (ath != 0) app->action_thread = (HANDLE)ath;

    apply_hotkeys_from_settings(app);
    refresh_models(app, WP_DIRTY_DEVICES | WP_DIRTY_STATE | WP_DIRTY_MIC |
                        WP_DIRTY_MIXER | WP_DIRTY_SVC | WP_DIRTY_UPDATE |
                        WP_DIRTY_THEME | WP_DIRTY_HOTKEYS | WP_DIRTY_TRAY);

    if (wp_settings_load_failed(app->settings)) {
        set_toast(app, WP_TOAST_SETTINGS_RESET, "S1");
    } else if (wp_svc_status_waits_for_restart()) {
        set_toast(app, WP_TOAST_RESTART_TO_FINISH, NULL);
    }

    if (!start_hidden) {
        show_main(app, WP_PAGE_COUNT);
    }
    return app;
}

typedef HANDLE (WINAPI *create_waitable_timer_ex_fn)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);

int wp_tray_app_run(wp_tray_app_t *app, HANDLE activate_event) {
    if (!app) return 1;
    HANDLE frame_timer = NULL;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (k32) {
        create_waitable_timer_ex_fn cwt =
            (create_waitable_timer_ex_fn)(void *)GetProcAddress(k32, "CreateWaitableTimerExW");
        if (cwt) {
            frame_timer = cwt(NULL, NULL, 0x2u /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        }
    }
    if (!frame_timer) {
        frame_timer = CreateWaitableTimerW(NULL, TRUE, NULL);
    }

    const DWORD wake_mask = QS_KEY | QS_MOUSE | QS_POSTMESSAGE | QS_TIMER |
                            QS_PAINT | QS_SENDMESSAGE | QS_HOTKEY | QS_ALLPOSTMESSAGE;
    MSG msg;
    while (!app->quitting) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                app->quitting = true;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (app->quitting) break;

        int64_t wait_us = wp_cui_windows_tick_all();
        HANDLE waits[3];
        DWORD n_wait = 0;
        DWORD activate_idx = (DWORD)-1;
        if (activate_event) {
            activate_idx = n_wait;
            waits[n_wait++] = activate_event;
        }
        HANDLE vblank_ev = wp_cui_vblank_event();
        if (wait_us >= 0 && vblank_ev) {
            waits[n_wait++] = vblank_ev;
        }
        if (wait_us >= 0 && frame_timer) {
            LARGE_INTEGER due;
            int64_t clamped_us = wait_us > 500 ? wait_us : 500;
            due.QuadPart = -(LONGLONG)(clamped_us * 10LL);
            if (SetWaitableTimer(frame_timer, &due, 0, NULL, NULL, FALSE)) {
                waits[n_wait++] = frame_timer;
            }
        }
        DWORD r = MsgWaitForMultipleObjectsEx(n_wait, n_wait ? waits : NULL,
                                              INFINITE, wake_mask, MWMO_INPUTAVAILABLE);
        if (activate_idx != (DWORD)-1 && r == WAIT_OBJECT_0 + activate_idx) {
            show_main(app, WP_PAGE_COUNT);
        }
    }
    if (frame_timer) CloseHandle(frame_timer);
    return 0;
}

void wp_tray_app_destroy(wp_tray_app_t *app) {
    if (!app) return;
    app->quitting = true;
    hide_osd(app);
    hide_popup(app);
    hide_main(app);
    wp_cui_vblank_shutdown();
    if (app->hotkeys) wp_hotkeys_destroy(app->hotkeys);

    bool action_stopped = true;
    EnterCriticalSection(&app->action_lock);
    app->action_stop = true;
    WakeAllConditionVariable(&app->action_cv);
    LeaveCriticalSection(&app->action_lock);
    if (app->conn) wp_conn_mgr_cancel_waits(app->conn);
    if (app->action_thread) {
        DWORD wr = WaitForSingleObject(app->action_thread, 4000);
        if (wr == WAIT_OBJECT_0) {
            CloseHandle(app->action_thread);
            app->action_thread = NULL;
        } else {
            action_stopped = false;
            WP_LOG_WARN("ui", "async action thread still blocked in driver on exit; skipping conn teardown");
        }
    }

    if (app->host) {
        wp_host_tray_remove(app->host);
        wp_host_window_destroy(app->host);
        app->host = NULL;
    }
    if (app->tray_hicon) {
        DestroyIcon(app->tray_hicon);
        app->tray_hicon = NULL;
    }
    if (!action_stopped) {
        return;
    }

    wp_ui_async_item_t *it = app->action_head;
    while (it) { wp_ui_async_item_t *n = it->next; free(it); it = n; }
    app->action_head = app->action_tail = NULL;
    DeleteCriticalSection(&app->action_lock);

    if (app->nearby) wp_nearby_destroy(app->nearby);
    if (app->out_watch) wp_output_watcher_destroy(app->out_watch);
    if (app->mixer) wp_mixer_destroy(app->mixer);
    if (app->keep_alive) wp_keep_alive_destroy(app->keep_alive);
    if (app->ducker) wp_conv_ducker_destroy(app->ducker);
    if (app->ear_pause) wp_ear_pause_destroy(app->ear_pause);
    if (app->mic) wp_mic_pipeline_destroy(app->mic);
    if (app->conn) wp_conn_mgr_destroy(app->conn);
    if (app->svc_status) wp_svc_status_destroy(app->svc_status);
    if (app->settings) wp_settings_destroy(app->settings);
    DeleteCriticalSection(&app->lock);
    free(app);
}
