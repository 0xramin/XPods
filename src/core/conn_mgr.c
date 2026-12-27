#include "core/conn_mgr.h"
#include "core/bt_link.h"
#include "core/handsfree.h"
#include "core/mac.h"
#include "core/native_win.h"
#include "core/service_pipes.h"
#include "core/service_status.h"
#include "common/log.h"
#include "xpods_native.h"
#include <process.h>

#define MAX_LISTENERS        8
#define DISCONNECT_TIMEOUT_MS 3000u
#define CONNECT_TIMEOUT_MS    10000u
#define SLOW_RETRY_MS        30000u
#define NO_REPORT_SESSIONS   3
#define HF_SETTLE_MS         10000u

static const uint32_t g_retry_delays_ms[] = { 500u, 1000u, 2000u, 4000u, 8000u };

typedef struct retry_entry {
    uint64_t address;
    int attempts;
    int no_reports;
    uint64_t due_ms;
    bool pending;
} retry_entry_t;

typedef struct idle_entry {
    uint64_t address;
    wp_idle_reason_t reason;
} idle_entry_t;

typedef enum cm_job_kind {
    CM_JOB_LINK = 0,
    CM_JOB_DEVICES = 1,
    CM_JOB_SESSION_END = 2,
    CM_JOB_CASE_OPENED = 3,
    CM_JOB_HF_ATTACH = 4
} cm_job_kind_t;

typedef struct cm_job {
    cm_job_kind_t kind;
    uint64_t address;
    wp_session_end_t end;
    wp_session_status_t status;
    uint64_t session_id;
    struct cm_job *next;
} cm_job_t;

struct wp_conn_mgr {
    wp_settings_t *settings;
    wp_bt_link_t *link;

    CRITICAL_SECTION gate;
    CRITICAL_SECTION idle_lock;
    CRITICAL_SECTION listener_lock;
    CRITICAL_SECTION q_lock;
    CONDITION_VARIABLE q_cv;

    wp_conn_listener_t listeners[MAX_LISTENERS];
    size_t listener_count;

    wp_aap_session_t *session;
    uint64_t session_id;
    uint64_t next_session_id;
    /* Copies readable under idle_lock so on_session_ended never blocks on gate. */
    uint64_t active_sid_copy;
    uint64_t active_addr_copy;

    bool has_reattaching;
    uint64_t reattaching_addr;
    wp_device_state_t reattaching_state;
    bool reattaching_hr;

    retry_entry_t *retries;
    size_t retry_count;
    size_t retry_cap;

    idle_entry_t *idles;
    size_t idle_count;
    size_t idle_cap;

    cm_job_t *q_head;
    cm_job_t *q_tail;
    HANDLE worker;
    bool stop_worker;
    bool disposed;

    HANDLE link_down_ev;
    uint64_t link_down_addr;
    HANDLE link_up_ev;
    uint64_t link_up_addr;
    HANDLE disc_done_ev;
    uint64_t disc_addr;
    HANDLE stop_ev;
};

static size_t copy_listeners(wp_conn_mgr_t *cm, wp_conn_listener_t out[MAX_LISTENERS]) {
    EnterCriticalSection(&cm->listener_lock);
    size_t n = cm->listener_count;
    if (n > 0) memcpy(out, cm->listeners, n * sizeof(out[0]));
    LeaveCriticalSection(&cm->listener_lock);
    return n;
}

static void emit_devices_changed(wp_conn_mgr_t *cm) {
    wp_conn_listener_t ls[MAX_LISTENERS];
    size_t n = copy_listeners(cm, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_devices_changed) ls[i].on_devices_changed(ls[i].ctx);
    }
}

static void emit_link_changed(wp_conn_mgr_t *cm, uint64_t addr, bool up) {
    wp_conn_listener_t ls[MAX_LISTENERS];
    size_t n = copy_listeners(cm, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_link_changed) ls[i].on_link_changed(ls[i].ctx, addr, up);
    }
}

static void emit_attached(wp_conn_mgr_t *cm, wp_aap_session_t *s) {
    wp_conn_listener_t ls[MAX_LISTENERS];
    size_t n = copy_listeners(cm, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_attached) ls[i].on_attached(ls[i].ctx, s);
    }
}

static void emit_detached(wp_conn_mgr_t *cm, uint64_t addr) {
    wp_conn_listener_t ls[MAX_LISTENERS];
    size_t n = copy_listeners(cm, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_detached) ls[i].on_detached(ls[i].ctx, addr);
    }
}

static void emit_hf_failed(wp_conn_mgr_t *cm, uint64_t addr, uint32_t err) {
    wp_conn_listener_t ls[MAX_LISTENERS];
    size_t n = copy_listeners(cm, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_handsfree_failed) ls[i].on_handsfree_failed(ls[i].ctx, addr, err);
    }
}

static void emit_hf_changing(wp_conn_mgr_t *cm, uint64_t addr, bool changing) {
    wp_conn_listener_t ls[MAX_LISTENERS];
    size_t n = copy_listeners(cm, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_handsfree_changing) ls[i].on_handsfree_changing(ls[i].ctx, addr, changing);
    }
}

static void emit_hd_voice(wp_conn_mgr_t *cm, uint64_t addr, bool on) {
    wp_conn_listener_t ls[MAX_LISTENERS];
    size_t n = copy_listeners(cm, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_hd_voice_changed) ls[i].on_hd_voice_changed(ls[i].ctx, addr, on);
    }
}

static wp_idle_reason_t get_idle(wp_conn_mgr_t *cm, uint64_t addr) {
    EnterCriticalSection(&cm->idle_lock);
    wp_idle_reason_t r = WP_IDLE_NONE;
    for (size_t i = 0; i < cm->idle_count; i++) {
        if (cm->idles[i].address == addr) { r = cm->idles[i].reason; break; }
    }
    LeaveCriticalSection(&cm->idle_lock);
    return r;
}

static void set_idle(wp_conn_mgr_t *cm, uint64_t addr, wp_idle_reason_t reason, const char *why) {
    bool changed = false;
    wp_idle_reason_t prev = WP_IDLE_NONE;
    EnterCriticalSection(&cm->idle_lock);
    size_t idx = SIZE_MAX;
    for (size_t i = 0; i < cm->idle_count; i++) {
        if (cm->idles[i].address == addr) { idx = i; prev = cm->idles[i].reason; break; }
    }
    if (prev != reason) {
        changed = true;
        if (reason == WP_IDLE_NONE) {
            if (idx != SIZE_MAX) {
                cm->idles[idx] = cm->idles[cm->idle_count - 1];
                cm->idle_count--;
            }
        } else if (idx != SIZE_MAX) {
            cm->idles[idx].reason = reason;
        } else {
            if (cm->idle_count == cm->idle_cap) {
                size_t nc = cm->idle_cap == 0 ? 4 : cm->idle_cap * 2;
                idle_entry_t *tmp = (idle_entry_t *)realloc(cm->idles, nc * sizeof(idle_entry_t));
                if (tmp) { cm->idles = tmp; cm->idle_cap = nc; }
            }
            if (cm->idle_count < cm->idle_cap) {
                cm->idles[cm->idle_count].address = addr;
                cm->idles[cm->idle_count].reason = reason;
                cm->idle_count++;
            }
        }
    }
    LeaveCriticalSection(&cm->idle_lock);
    if (changed) {
        char mac[13];
        wp_mac_format(addr, mac);
        WP_LOG_INFO("conn", "%s: idle %d -> %d (%s)", mac, (int)prev, (int)reason, why);
        emit_devices_changed(cm);
    }
}

static retry_entry_t *find_retry_locked(wp_conn_mgr_t *cm, uint64_t addr, size_t *out_idx) {
    for (size_t i = 0; i < cm->retry_count; i++) {
        if (cm->retries[i].address == addr) {
            if (out_idx) *out_idx = i;
            return &cm->retries[i];
        }
    }
    return NULL;
}

static retry_entry_t *get_or_add_retry_locked(wp_conn_mgr_t *cm, uint64_t addr) {
    retry_entry_t *r = find_retry_locked(cm, addr, NULL);
    if (r) return r;
    if (cm->retry_count == cm->retry_cap) {
        size_t nc = cm->retry_cap == 0 ? 4 : cm->retry_cap * 2;
        retry_entry_t *tmp = (retry_entry_t *)realloc(cm->retries, nc * sizeof(retry_entry_t));
        if (!tmp) return NULL;
        cm->retries = tmp;
        cm->retry_cap = nc;
    }
    r = &cm->retries[cm->retry_count++];
    memset(r, 0, sizeof(*r));
    r->address = addr;
    return r;
}

static void remove_retry_locked(wp_conn_mgr_t *cm, uint64_t addr) {
    size_t idx = 0;
    if (find_retry_locked(cm, addr, &idx)) {
        cm->retries[idx] = cm->retries[cm->retry_count - 1];
        cm->retry_count--;
    }
}

static void enqueue_job(wp_conn_mgr_t *cm, cm_job_kind_t kind, uint64_t addr,
                        wp_session_end_t end, wp_session_status_t st, uint64_t sid) {
    cm_job_t *j = (cm_job_t *)calloc(1, sizeof(*j));
    if (!j) return;
    j->kind = kind;
    j->address = addr;
    j->end = end;
    j->status = st;
    j->session_id = sid;

    EnterCriticalSection(&cm->q_lock);
    if (!cm->stop_worker) {
        if (cm->q_tail) cm->q_tail->next = j;
        else cm->q_head = j;
        cm->q_tail = j;
        WakeConditionVariable(&cm->q_cv);
        j = NULL;
    }
    LeaveCriticalSection(&cm->q_lock);
    free(j);
}

static void seed_host_settings(wp_conn_mgr_t *cm, uint64_t addr, const char *model_num) {
    if (wp_model_has_stereo_mic(model_num)) return;
    wp_host_settings_t hs = wp_host_settings_default();
    hs.disable_hands_free = false;
    hs.mic_mode = WP_MIC_MODE_WIDE_SPECTRUM;
    wp_settings_set_host_if_missing(cm->settings, addr, &hs);
}

static void seed_all_host_settings(wp_conn_mgr_t *cm) {
    wp_link_device_t *list = NULL;
    size_t count = 0;
    if (!wp_bt_link_snapshot(cm->link, &list, &count)) return;
    for (size_t i = 0; i < count; i++) {
        wp_device_model_t dm;
        const char *num = wp_settings_get_model(cm->settings, list[i].address, &dm)
            ? dm.number : wp_model_number_of(list[i].product_id);
        seed_host_settings(cm, list[i].address, num);
    }
    free(list);
}

static bool entry_exists_adapter(uint64_t stored_ft, void *ctx) {
    return wp_native_has_device_entry_dated(*(const uint64_t *)ctx, stored_ft);
}

static bool check_pairing(wp_conn_mgr_t *cm, uint64_t addr) {
    uint64_t ft = 0;
    if (!wp_native_get_device_install_date(addr, &ft)) return false;
    return wp_settings_set_pairing_date(cm->settings, addr, ft, entry_exists_adapter, &addr);
}

static bool check_all_pairings(wp_conn_mgr_t *cm) {
    wp_link_device_t *list = NULL;
    size_t count = 0;
    if (!wp_bt_link_snapshot(cm->link, &list, &count)) return false;
    bool cleared = false;
    for (size_t i = 0; i < count; i++) {
        cleared = check_pairing(cm, list[i].address) || cleared;
    }
    free(list);
    return cleared;
}

static bool can_auto_attach(wp_conn_mgr_t *cm, uint64_t addr) {
    return addr != 0 && wp_bt_link_is_up(cm->link, addr) && get_idle(cm, addr) == WP_IDLE_NONE;
}

static bool can_retry(wp_conn_mgr_t *cm, uint64_t addr) {
    return wp_bt_link_is_up(cm->link, addr) && get_idle(cm, addr) != WP_IDLE_USER_DISCONNECTED;
}

typedef struct session_cb_ctx {
    wp_conn_mgr_t *cm;
    uint64_t address;
    uint64_t session_id;
} session_cb_ctx_t;

static void on_session_changed(void *ctx, uint32_t chg) {
    wp_conn_mgr_t *cm = (wp_conn_mgr_t *)ctx;
    if (chg & WP_CHG_IDENTITY) {
        wp_device_state_t st;
        uint64_t addr = 0;
        if (wp_conn_mgr_get_shown_state(cm, &addr, &st) && st.has_model_number && st.has_model_name) {
            wp_device_model_t dm;
            strncpy_s(dm.number, sizeof(dm.number), st.model_number, _TRUNCATE);
            strncpy_s(dm.name, sizeof(dm.name), st.model_name, _TRUNCATE);
            wp_settings_set_model(cm->settings, addr, &dm);
        }
    }
    if (chg & (WP_CHG_IDENTITY | WP_CHG_KEYS | WP_CHG_CAPABILITIES)) {
        emit_devices_changed(cm);
    }
}

static void on_session_ended(void *ctx, wp_session_end_t end, wp_session_status_t st) {
    wp_conn_mgr_t *cm = (wp_conn_mgr_t *)ctx;
    if (end == WP_SESSION_END_CLOSED) return;
    EnterCriticalSection(&cm->idle_lock);
    uint64_t sid = cm->active_sid_copy;
    uint64_t addr = cm->active_addr_copy;
    LeaveCriticalSection(&cm->idle_lock);
    if (addr != 0) {
        enqueue_job(cm, CM_JOB_SESSION_END, addr, end, st, sid);
    }
}

static wp_aap_session_t *detach_locked(wp_conn_mgr_t *cm, const char *reason, uint64_t *out_addr) {
    if (out_addr) *out_addr = 0;
    wp_aap_session_t *s = cm->session;
    if (!s) return NULL;
    uint64_t addr = wp_aap_session_address(s);
    wp_device_state_t st;
    wp_aap_session_get_state(s, &st);
    char mac[13];
    wp_mac_format(addr, mac);
    WP_LOG_INFO("conn", "detach %s (%s), status=%d", mac, reason, (int)st.status);

    cm->session = NULL;
    EnterCriticalSection(&cm->idle_lock);
    cm->active_sid_copy = 0;
    cm->active_addr_copy = 0;
    LeaveCriticalSection(&cm->idle_lock);
    if (st.initial_report_done) {
        retry_entry_t *r = find_retry_locked(cm, addr, NULL);
        if (r) r->no_reports = 0;
    }
    if (out_addr) *out_addr = addr;
    return s;
}

static void finish_detach(wp_conn_mgr_t *cm, wp_aap_session_t *s, uint64_t addr) {
    if (!s) return;
    if (addr) emit_detached(cm, addr);
    wp_aap_session_close(s);
    wp_aap_session_release(s);
    emit_devices_changed(cm);
}

static void schedule_retry_locked(wp_conn_mgr_t *cm, uint64_t addr);

static bool try_attach_locked(wp_conn_mgr_t *cm, uint64_t addr, const char *reason) {
    if (cm->disposed || !wp_bt_link_is_listed(cm->link, addr)) return false;

    uint32_t err = 0;
    HANDLE pipe = wp_pipe_open_aap(addr, &err);
    if (pipe == INVALID_HANDLE_VALUE) {
        char mac[13];
        wp_mac_format(addr, mac);
        WP_LOG_WARN("conn", "attach %s (%s): open failed, Win32 error %u", mac, reason, err);
        if (err == ERROR_DEVICE_NOT_CONNECTED) wp_bt_link_recheck(cm->link, addr);
        return false;
    }

    check_pairing(cm, addr);
    wp_aap_session_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_changed = on_session_changed;
    cbs.on_ended = on_session_ended;
    cbs.ctx = cm;

    uint16_t pid = wp_bt_link_product_id(cm->link, addr);
    wp_aap_session_t *s = wp_aap_session_create(addr, pipe, cm->settings, pid, &cbs);
    if (!s) {
        CloseHandle(pipe);
        return false;
    }

    wp_device_state_t st;
    wp_aap_session_get_state(s, &st);
    seed_host_settings(cm, addr, st.has_model_number ? st.model_number : NULL);
    if (cm->has_reattaching && cm->reattaching_addr == addr) {
        wp_aap_session_carry_over(s, &cm->reattaching_state, cm->reattaching_hr);
    }

    cm->session = s;
    cm->session_id = ++cm->next_session_id;
    EnterCriticalSection(&cm->idle_lock);
    cm->active_sid_copy = cm->session_id;
    cm->active_addr_copy = addr;
    LeaveCriticalSection(&cm->idle_lock);
    wp_settings_set_last_used(cm->settings, addr);
    set_idle(cm, addr, WP_IDLE_NONE, "attached");
    emit_attached(cm, s);
    wp_aap_session_start(s);
    enqueue_job(cm, CM_JOB_HF_ATTACH, addr, WP_SESSION_END_CLOSED, WP_SESSION_INITIALIZING, cm->session_id);
    emit_devices_changed(cm);
    return true;
}

static bool attach_locked(wp_conn_mgr_t *cm, uint64_t addr, const char *reason, bool new_series) {
    if (new_series) remove_retry_locked(cm, addr);
    if (try_attach_locked(cm, addr, reason)) return true;
    schedule_retry_locked(cm, addr);
    return false;
}

static void attach_other_up_locked(wp_conn_mgr_t *cm, uint64_t excluded) {
    if (cm->session || cm->disposed) return;
    uint64_t last = wp_settings_get_last_used(cm->settings);
    if (last != excluded && can_auto_attach(cm, last) && attach_locked(cm, last, "fallback last-used", true)) {
        return;
    }
    wp_link_device_t *list = NULL;
    size_t count = 0;
    if (!wp_bt_link_snapshot(cm->link, &list, &count)) return;
    for (size_t i = 0; i < count; i++) {
        uint64_t a = list[i].address;
        if (a != excluded && a != last && can_auto_attach(cm, a)) {
            if (attach_locked(cm, a, "fallback", true)) break;
        }
    }
    free(list);
}

static void schedule_retry_locked(wp_conn_mgr_t *cm, uint64_t addr) {
    if (cm->disposed || !can_retry(cm, addr)) {
        remove_retry_locked(cm, addr);
        return;
    }
    retry_entry_t *r = get_or_add_retry_locked(cm, addr);
    if (!r) return;

    uint32_t delay = 0;
    if (r->attempts >= (int)WP_ARRAY_LEN(g_retry_delays_ms)) {
        if (get_idle(cm, addr) != WP_IDLE_ATTACH_GAVE_UP) {
            set_idle(cm, addr, WP_IDLE_ATTACH_GAVE_UP, "retries exhausted");
            attach_other_up_locked(cm, addr);
        }
        delay = SLOW_RETRY_MS;
    } else {
        delay = g_retry_delays_ms[r->attempts++];
    }
    r->pending = true;
    r->due_ms = wp_now_ms() + delay;
    EnterCriticalSection(&cm->q_lock);
    WakeConditionVariable(&cm->q_cv);
    LeaveCriticalSection(&cm->q_lock);
}

static void follow_locked(wp_conn_mgr_t *cm, uint64_t addr, const char *why,
                          wp_aap_session_t **out_detached, uint64_t *out_detached_addr) {
    if (out_detached) *out_detached = NULL;
    if (out_detached_addr) *out_detached_addr = 0;
    if (cm->session && wp_aap_session_address(cm->session) == addr) return;
    if (!wp_bt_link_is_up(cm->link, addr)) return;
    if (get_idle(cm, addr) == WP_IDLE_USER_DISCONNECTED) return;
    char mac[13];
    wp_mac_format(addr, mac);
    WP_LOG_INFO("follow", "%s (%s): switching", mac, why);
    if (cm->session) {
        wp_aap_session_t *ds = detach_locked(cm, "follow default output", out_detached_addr);
        if (out_detached) *out_detached = ds;
    }
    attach_locked(cm, addr, "follow default output", true);
}

static uint32_t apply_handsfree(uint64_t addr, bool disable, void (*changing)(void *), void *ctx,
                                int retries, uint32_t retry_delay_ms) {
    for (int attempt = 1; ; attempt++) {
        uint32_t err = wp_handsfree_set_enabled(addr, !disable, changing, ctx);
        if (err == ERROR_SUCCESS) return ERROR_SUCCESS;
        bool transient = (err == ERROR_SERVICE_DOES_NOT_EXIST || err == ERROR_NOT_FOUND || err == ERROR_INVALID_PARAMETER);
        if (!transient || attempt > retries) return err;
        Sleep(retry_delay_ms);
    }
}

typedef struct hf_change_ctx {
    wp_conn_mgr_t *cm;
    uint64_t addr;
    bool changing;
} hf_change_ctx_t;

static void on_hf_changing_cb(void *ctx) {
    hf_change_ctx_t *h = (hf_change_ctx_t *)ctx;
    if (!h->changing) {
        h->changing = true;
        emit_hf_changing(h->cm, h->addr, true);
    }
}

static void handle_hf_attach(wp_conn_mgr_t *cm, uint64_t addr, uint64_t sid) {
    wp_host_settings_t hs = wp_settings_get_host(cm->settings, addr);
    bool hd = wp_conn_mgr_hd_voice_on(cm, addr, &hs);
    emit_hd_voice(cm, addr, hd);
    bool disable = hs.disable_hands_free || hd;

    if (disable && wp_handsfree_is_enabled(addr)) {
        do {
            Sleep(HF_SETTLE_MS);
            EnterCriticalSection(&cm->gate);
            bool same = !cm->disposed && cm->session && cm->session_id == sid;
            bool call = same && wp_aap_session_get_call_audio(cm->session);
            LeaveCriticalSection(&cm->gate);
            if (!same) return;
            if (!call) break;
        } while (true);

        hs = wp_settings_get_host(cm->settings, addr);
        if (!(hs.disable_hands_free || wp_conn_mgr_hd_voice_on(cm, addr, &hs))) return;
    }

    hf_change_ctx_t hc = { cm, addr, false };
    uint32_t err = apply_handsfree(addr, disable, on_hf_changing_cb, &hc, 1, 750);
    if (err != ERROR_SUCCESS) {
        WP_LOG_WARN("conn", "hands-free on attach failed: Win32 error %u", err);
        emit_hf_failed(cm, addr, err);
    }
    if (hc.changing) emit_hf_changing(cm, addr, false);
}

static void handle_link_job(wp_conn_mgr_t *cm, uint64_t addr) {
    EnterCriticalSection(&cm->gate);
    if (cm->disposed) {
        LeaveCriticalSection(&cm->gate);
        return;
    }
    bool up = addr != 0 && wp_bt_link_is_up(cm->link, addr);
    wp_aap_session_t *detached = NULL;
    uint64_t detached_addr = 0;
    if (addr != 0 && !up) {
        remove_retry_locked(cm, addr);
        set_idle(cm, addr, WP_IDLE_NONE, "link down");
        if (cm->session && wp_aap_session_address(cm->session) == addr) {
            detached = detach_locked(cm, "link down", &detached_addr);
        }
        attach_other_up_locked(cm, addr);
        LeaveCriticalSection(&cm->gate);
        finish_detach(cm, detached, detached_addr);
        return;
    }
    if (addr != 0) {
        remove_retry_locked(cm, addr);
        if (get_idle(cm, addr) == WP_IDLE_ATTACH_GAVE_UP) {
            set_idle(cm, addr, WP_IDLE_NONE, "link up again");
        }
    }
    if (cm->session) {
        if (addr != 0 && wp_aap_session_address(cm->session) != addr) {
            if (wpn_audio_is_default_output(addr) == 1) {
                follow_locked(cm, addr, "link up as default output", &detached, &detached_addr);
            }
        }
        LeaveCriticalSection(&cm->gate);
        finish_detach(cm, detached, detached_addr);
        return;
    }
    uint64_t last = wp_settings_get_last_used(cm->settings);
    if (can_auto_attach(cm, last) && attach_locked(cm, last, addr == 0 ? "startup last-used" : "link-up last-used", false)) {
        LeaveCriticalSection(&cm->gate);
        return;
    }
    uint64_t cand = addr != 0 ? addr : wp_bt_link_first_up(cm->link);
    if (cand != last && can_auto_attach(cm, cand)) {
        attach_locked(cm, cand, addr == 0 ? "startup first-up" : "link-up", false);
    }
    LeaveCriticalSection(&cm->gate);
}

static void handle_session_end(wp_conn_mgr_t *cm, uint64_t addr, wp_session_end_t end,
                               wp_session_status_t status, uint64_t sid) {
    EnterCriticalSection(&cm->gate);
    if (!cm->session || cm->session_id != sid) {
        LeaveCriticalSection(&cm->gate);
        return;
    }
    bool ready = (status == WP_SESSION_READY);
    bool reattach = (end == WP_SESSION_END_NO_INITIAL_REPORT) && can_auto_attach(cm, addr);
    if (reattach) {
        cm->has_reattaching = true;
        cm->reattaching_addr = addr;
        wp_aap_session_get_state(cm->session, &cm->reattaching_state);
        cm->reattaching_hr = (cm->reattaching_state.heart_rate != WP_HR_OFF);
    }
    uint64_t detached_addr = 0;
    wp_aap_session_t *detached = detach_locked(cm, end == WP_SESSION_END_LINK_LOST ? "read error 1167"
                                                  : end == WP_SESSION_END_NO_INITIAL_REPORT ? "no initial report"
                                                  : "read error", &detached_addr);
    if (reattach) {
        retry_entry_t *r = get_or_add_retry_locked(cm, addr);
        if (r && ++r->no_reports >= NO_REPORT_SESSIONS) {
            cm->has_reattaching = false;
            remove_retry_locked(cm, addr);
            set_idle(cm, addr, WP_IDLE_ATTACH_GAVE_UP, "no initial report");
            attach_other_up_locked(cm, addr);
        } else {
            bool ok = attach_locked(cm, addr, "no initial report reattach", false);
            cm->has_reattaching = false;
            if (!ok) emit_devices_changed(cm);
        }
        LeaveCriticalSection(&cm->gate);
        finish_detach(cm, detached, detached_addr);
        return;
    }
    if (can_auto_attach(cm, addr)) {
        if (ready) remove_retry_locked(cm, addr);
        schedule_retry_locked(cm, addr);
        LeaveCriticalSection(&cm->gate);
        return;
    }
    attach_other_up_locked(cm, addr);
    LeaveCriticalSection(&cm->gate);
    finish_detach(cm, detached, detached_addr);
}

static unsigned __stdcall cm_worker_proc(void *param) {
    wp_conn_mgr_t *cm = (wp_conn_mgr_t *)param;
    while (true) {
        uint64_t now = wp_now_ms();
        uint64_t due_addr = 0;
        DWORD wait_ms = INFINITE;

        EnterCriticalSection(&cm->gate);
        for (size_t i = 0; i < cm->retry_count; i++) {
            if (!cm->retries[i].pending) continue;
            if (cm->retries[i].due_ms <= now) {
                due_addr = cm->retries[i].address;
                cm->retries[i].pending = false;
                break;
            }
            uint64_t rem = cm->retries[i].due_ms - now;
            if (rem < (uint64_t)wait_ms) wait_ms = (DWORD)rem;
        }
        if (due_addr != 0 && !cm->disposed) {
            if (!cm->session && can_retry(cm, due_addr)) {
                if (!try_attach_locked(cm, due_addr, "retry")) {
                    schedule_retry_locked(cm, due_addr);
                }
            } else if (!can_retry(cm, due_addr)) {
                remove_retry_locked(cm, due_addr);
            }
            LeaveCriticalSection(&cm->gate);
            continue;
        }
        LeaveCriticalSection(&cm->gate);

        EnterCriticalSection(&cm->q_lock);
        while (!cm->q_head && !cm->stop_worker) {
            if (!SleepConditionVariableCS(&cm->q_cv, &cm->q_lock, wait_ms)) break;
        }
        cm_job_t *j = cm->q_head;
        if (j) {
            cm->q_head = j->next;
            if (!cm->q_head) cm->q_tail = NULL;
        }
        bool done = (j == NULL && cm->stop_worker);
        LeaveCriticalSection(&cm->q_lock);

        if (done) break;
        if (!j) continue;

        switch (j->kind) {
            case CM_JOB_LINK:
                handle_link_job(cm, j->address);
                break;
            case CM_JOB_DEVICES:
                seed_all_host_settings(cm);
                if (check_all_pairings(cm)) emit_devices_changed(cm);
                break;
            case CM_JOB_SESSION_END:
                handle_session_end(cm, j->address, j->end, j->status, j->session_id);
                break;
            case CM_JOB_CASE_OPENED:
                EnterCriticalSection(&cm->gate);
                if (!cm->disposed && get_idle(cm, j->address) != WP_IDLE_NONE && wp_bt_link_is_up(cm->link, j->address)) {
                    set_idle(cm, j->address, WP_IDLE_NONE, "lid opened or bud out of case");
                }
                LeaveCriticalSection(&cm->gate);
                handle_link_job(cm, j->address);
                break;
            case CM_JOB_HF_ATTACH:
                handle_hf_attach(cm, j->address, j->session_id);
                break;
        }
        free(j);
    }
    return 0;
}

static void on_bt_link_changed(void *ctx, uint64_t addr, bool up) {
    wp_conn_mgr_t *cm = (wp_conn_mgr_t *)ctx;
    EnterCriticalSection(&cm->idle_lock);
    if (!up && cm->link_down_addr == addr && cm->link_down_ev) {
        SetEvent(cm->link_down_ev);
    } else if (up && cm->link_up_addr == addr && cm->link_up_ev) {
        SetEvent(cm->link_up_ev);
    }
    LeaveCriticalSection(&cm->idle_lock);
    emit_link_changed(cm, addr, up);
    emit_devices_changed(cm);
    enqueue_job(cm, CM_JOB_LINK, addr, WP_SESSION_END_CLOSED, WP_SESSION_INITIALIZING, 0);
}

static void on_bt_devices_changed(void *ctx) {
    wp_conn_mgr_t *cm = (wp_conn_mgr_t *)ctx;
    emit_devices_changed(cm);
    enqueue_job(cm, CM_JOB_DEVICES, 0, WP_SESSION_END_CLOSED, WP_SESSION_INITIALIZING, 0);
}

/* ---- Public API ---- */

wp_conn_mgr_t *wp_conn_mgr_create(wp_settings_t *settings) {
    wp_conn_mgr_t *cm = (wp_conn_mgr_t *)calloc(1, sizeof(*cm));
    if (!cm) return NULL;
    cm->settings = settings;
    InitializeCriticalSection(&cm->gate);
    InitializeCriticalSection(&cm->idle_lock);
    InitializeCriticalSection(&cm->listener_lock);
    InitializeCriticalSection(&cm->q_lock);
    InitializeConditionVariable(&cm->q_cv);
    cm->link_down_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    cm->link_up_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    cm->disc_done_ev = CreateEventW(NULL, TRUE, TRUE, NULL);
    cm->stop_ev = CreateEventW(NULL, TRUE, FALSE, NULL);

    wp_bt_link_callbacks_t cbs;
    cbs.on_link_changed = on_bt_link_changed;
    cbs.on_devices_changed = on_bt_devices_changed;
    cbs.ctx = cm;
    cm->link = wp_bt_link_create(&cbs);
    return cm;
}

void wp_conn_mgr_start(wp_conn_mgr_t *cm) {
    if (!cm) return;
    uintptr_t th = _beginthreadex(NULL, 0, cm_worker_proc, cm, 0, NULL);
    if (th != 0) cm->worker = (HANDLE)th;
    wp_bt_link_start(cm->link);
    check_all_pairings(cm);
    seed_all_host_settings(cm);
    emit_devices_changed(cm);
    enqueue_job(cm, CM_JOB_LINK, 0, WP_SESSION_END_CLOSED, WP_SESSION_INITIALIZING, 0);
}

void wp_conn_mgr_cancel_waits(wp_conn_mgr_t *cm) {
    if (cm && cm->stop_ev) SetEvent(cm->stop_ev);
}

void wp_conn_mgr_destroy(wp_conn_mgr_t *cm) {
    if (!cm) return;
    if (cm->stop_ev) SetEvent(cm->stop_ev);
    wp_bt_link_destroy(cm->link);
    cm->link = NULL;

    EnterCriticalSection(&cm->q_lock);
    cm->stop_worker = true;
    WakeAllConditionVariable(&cm->q_cv);
    LeaveCriticalSection(&cm->q_lock);
    if (cm->worker) {
        WaitForSingleObject(cm->worker, INFINITE);
        CloseHandle(cm->worker);
    }

    wp_aap_session_t *detached = NULL;
    uint64_t detached_addr = 0;
    EnterCriticalSection(&cm->gate);
    cm->disposed = true;
    cm->retry_count = 0;
    if (cm->session) detached = detach_locked(cm, "exit", &detached_addr);
    LeaveCriticalSection(&cm->gate);
    finish_detach(cm, detached, detached_addr);

    cm_job_t *j = cm->q_head;
    while (j) { cm_job_t *n = j->next; free(j); j = n; }
    free(cm->retries);
    free(cm->idles);
    CloseHandle(cm->link_down_ev);
    if (cm->link_up_ev) CloseHandle(cm->link_up_ev);
    CloseHandle(cm->disc_done_ev);
    if (cm->stop_ev) CloseHandle(cm->stop_ev);
    DeleteCriticalSection(&cm->q_lock);
    DeleteCriticalSection(&cm->listener_lock);
    DeleteCriticalSection(&cm->idle_lock);
    DeleteCriticalSection(&cm->gate);
    free(cm);
}

bool wp_conn_mgr_add_listener(wp_conn_mgr_t *cm, const wp_conn_listener_t *listener) {
    if (!cm || !listener) return false;
    bool ok = false;
    EnterCriticalSection(&cm->listener_lock);
    if (cm->listener_count < MAX_LISTENERS) {
        cm->listeners[cm->listener_count++] = *listener;
        ok = true;
    }
    LeaveCriticalSection(&cm->listener_lock);
    return ok;
}

void wp_conn_mgr_remove_listener(wp_conn_mgr_t *cm, void *ctx) {
    if (!cm) return;
    EnterCriticalSection(&cm->listener_lock);
    for (size_t i = 0; i < cm->listener_count; i++) {
        if (cm->listeners[i].ctx == ctx) {
            cm->listeners[i] = cm->listeners[cm->listener_count - 1];
            cm->listener_count--;
            break;
        }
    }
    LeaveCriticalSection(&cm->listener_lock);
}

wp_settings_t *wp_conn_mgr_get_settings(wp_conn_mgr_t *cm) {
    return cm ? cm->settings : NULL;
}

bool wp_conn_mgr_get_devices(wp_conn_mgr_t *cm, wp_known_device_t **out_list, size_t *out_count) {
    *out_list = NULL;
    *out_count = 0;
    if (!cm || !cm->link) return false;

    wp_link_device_t *raw = NULL;
    size_t count = 0;
    if (!wp_bt_link_snapshot(cm->link, &raw, &count)) return false;

    uint64_t shown_addr = 0;
    wp_device_state_t shown_state;
    bool have_shown = wp_conn_mgr_get_shown_state(cm, &shown_addr, &shown_state);

    wp_known_device_t *out = count > 0 ? (wp_known_device_t *)calloc(count, sizeof(*out)) : NULL;
    if (count > 0 && !out) { free(raw); return false; }

    for (size_t i = 0; i < count; i++) {
        wp_known_device_t *d = &out[i];
        d->address = raw[i].address;
        d->link_up = raw[i].up;
        d->attached = have_shown && (shown_addr == raw[i].address);
        d->has_keys = wp_settings_has_keys(cm->settings, d->address);
        d->idle = d->attached ? WP_IDLE_NONE : get_idle(cm, d->address);
        d->stem_modes = wp_settings_get_stem_modes(cm->settings, d->address);

        wp_device_model_t dm;
        const char *mnum = NULL;
        if (d->attached && shown_state.has_model_number) mnum = shown_state.model_number;
        else if (wp_settings_get_model(cm->settings, d->address, &dm)) mnum = dm.number;
        else mnum = wp_model_number_of(raw[i].product_id);
        if (mnum) {
            d->has_model_number = true;
            strncpy_s(d->model_number, sizeof(d->model_number), mnum, _TRUNCATE);
        }

        const char *nm = (d->attached && shown_state.has_name) ? shown_state.name : raw[i].name;
        strncpy_s(d->name, sizeof(d->name), nm, _TRUNCATE);

        if (d->attached) {
            d->capabilities = shown_state.capabilities;
        } else {
            const wp_airpods_model_t *m = wp_model_from_number(mnum);
            d->capabilities = wp_settings_get_capabilities(cm->settings, d->address)
                            | (m ? m->capabilities : WP_CAP_NONE);
        }
    }
    free(raw);
    *out_list = out;
    *out_count = count;
    return true;
}

uint64_t wp_conn_mgr_get_session_address(wp_conn_mgr_t *cm) {
    if (!cm) return 0;
    EnterCriticalSection(&cm->gate);
    uint64_t a = cm->session ? wp_aap_session_address(cm->session) : 0;
    LeaveCriticalSection(&cm->gate);
    return a;
}

uint64_t wp_conn_mgr_get_shown_session_address(wp_conn_mgr_t *cm) {
    if (!cm) return 0;
    EnterCriticalSection(&cm->gate);
    uint64_t a = cm->session ? wp_aap_session_address(cm->session)
               : cm->has_reattaching ? cm->reattaching_addr : 0;
    LeaveCriticalSection(&cm->gate);
    return a;
}

wp_aap_session_t *wp_conn_mgr_acquire_session(wp_conn_mgr_t *cm) {
    if (!cm) return NULL;
    EnterCriticalSection(&cm->gate);
    wp_aap_session_t *s = cm->session;
    if (s) wp_aap_session_add_ref(s);
    LeaveCriticalSection(&cm->gate);
    return s;
}

bool wp_conn_mgr_get_shown_state(wp_conn_mgr_t *cm, uint64_t *out_addr, wp_device_state_t *out_state) {
    if (!cm || !out_addr || !out_state) return false;
    EnterCriticalSection(&cm->gate);
    bool ok = false;
    if (cm->session) {
        *out_addr = wp_aap_session_address(cm->session);
        wp_aap_session_get_state(cm->session, out_state);
        ok = true;
    } else if (cm->has_reattaching) {
        *out_addr = cm->reattaching_addr;
        *out_state = cm->reattaching_state;
        ok = true;
    }
    LeaveCriticalSection(&cm->gate);
    return ok;
}

bool wp_conn_mgr_connect(wp_conn_mgr_t *cm, uint64_t addr) {
    if (!cm || addr == 0) return false;
    wp_aap_session_t *detached = NULL;
    uint64_t detached_addr = 0;
    EnterCriticalSection(&cm->gate);
    if (cm->disposed) {
        LeaveCriticalSection(&cm->gate);
        return false;
    }
    remove_retry_locked(cm, addr);
    set_idle(cm, addr, WP_IDLE_NONE, "user connect");
    if (cm->session && wp_aap_session_address(cm->session) == addr) {
        LeaveCriticalSection(&cm->gate);
        return true;
    }
    bool link_up = wp_bt_link_is_up(cm->link, addr);
    if (!link_up) {
        EnterCriticalSection(&cm->idle_lock);
        cm->link_up_addr = addr;
        if (cm->link_up_ev) ResetEvent(cm->link_up_ev);
        LeaveCriticalSection(&cm->idle_lock);
        LeaveCriticalSection(&cm->gate);

        int32_t hr = wpn_bt_connect_audio(addr);
        char mac[13];
        wp_mac_format(addr, mac);
        WP_LOG_INFO("conn", "user connect audio %s: hr=0x%08X", mac, (unsigned)hr);
        if (hr >= 0 && !wp_bt_link_is_up(cm->link, addr) && cm->link_up_ev) {
            HANDLE waits[2] = { cm->link_up_ev, cm->stop_ev };
            DWORD cnt = cm->stop_ev ? 2u : 1u;
            WaitForMultipleObjects(cnt, waits, FALSE, CONNECT_TIMEOUT_MS);
        }

        EnterCriticalSection(&cm->idle_lock);
        if (cm->link_up_addr == addr) cm->link_up_addr = 0;
        LeaveCriticalSection(&cm->idle_lock);

        EnterCriticalSection(&cm->gate);
        if (cm->disposed) {
            LeaveCriticalSection(&cm->gate);
            return false;
        }
        if (cm->session && wp_aap_session_address(cm->session) == addr) {
            LeaveCriticalSection(&cm->gate);
            return true;
        }
        link_up = wp_bt_link_is_up(cm->link, addr);
    }
    bool ok = false;
    if (link_up) {
        if (cm->session) detached = detach_locked(cm, "switch", &detached_addr);
        ok = attach_locked(cm, addr, "user", true);
    }
    LeaveCriticalSection(&cm->gate);
    finish_detach(cm, detached, detached_addr);
    return ok;
}

void wp_conn_mgr_follow_default_output(wp_conn_mgr_t *cm, uint64_t addr) {
    if (!cm) return;
    wp_aap_session_t *detached = NULL;
    uint64_t detached_addr = 0;
    EnterCriticalSection(&cm->gate);
    if (!cm->disposed) follow_locked(cm, addr, "default output changed", &detached, &detached_addr);
    LeaveCriticalSection(&cm->gate);
    finish_detach(cm, detached, detached_addr);
}

bool wp_conn_mgr_disconnect(wp_conn_mgr_t *cm) {
    if (!cm) return false;
    uint64_t addr = 0;
    uint64_t detached_addr = 0;
    wp_aap_session_t *detached = NULL;
    EnterCriticalSection(&cm->gate);
    if (!cm->session) {
        LeaveCriticalSection(&cm->gate);
        return false;
    }
    addr = wp_aap_session_address(cm->session);
    EnterCriticalSection(&cm->idle_lock);
    cm->disc_addr = addr;
    ResetEvent(cm->disc_done_ev);
    cm->link_down_addr = addr;
    ResetEvent(cm->link_down_ev);
    LeaveCriticalSection(&cm->idle_lock);

    remove_retry_locked(cm, addr);
    set_idle(cm, addr, WP_IDLE_USER_DISCONNECTED, "user disconnect");
    detached = detach_locked(cm, "user disconnect", &detached_addr);
    attach_other_up_locked(cm, addr);
    LeaveCriticalSection(&cm->gate);
    finish_detach(cm, detached, detached_addr);

    bool accepted = false;
    bool cancelled = false;
    for (int attempt = 1; attempt <= 2 && wp_bt_link_is_up(cm->link, addr) && get_idle(cm, addr) == WP_IDLE_USER_DISCONNECTED; attempt++) {
        if (cm->stop_ev && WaitForSingleObject(cm->stop_ev, 0) == WAIT_OBJECT_0) {
            cancelled = true;
            break;
        }
        int32_t hr = wpn_bt_disconnect_audio(addr);
        if (hr < 0) continue;
        accepted = true;
        HANDLE waits[2] = { cm->link_down_ev, cm->stop_ev };
        DWORD cnt = cm->stop_ev ? 2u : 1u;
        DWORD wr = WaitForMultipleObjects(cnt, waits, FALSE, DISCONNECT_TIMEOUT_MS);
        if (wr == WAIT_OBJECT_0) break;
        if (wr == WAIT_OBJECT_0 + 1) {
            cancelled = true;
            break;
        }
    }

    EnterCriticalSection(&cm->idle_lock);
    cm->link_down_addr = 0;
    SetEvent(cm->disc_done_ev);
    LeaveCriticalSection(&cm->idle_lock);

    if (cancelled || accepted || !wp_bt_link_is_up(cm->link, addr)) return true;

    EnterCriticalSection(&cm->gate);
    if (get_idle(cm, addr) == WP_IDLE_USER_DISCONNECTED) {
        set_idle(cm, addr, WP_IDLE_NONE, "disconnect failed");
        if (!cm->session && wp_bt_link_is_up(cm->link, addr)) {
            attach_locked(cm, addr, "disconnect failed", true);
        }
    }
    LeaveCriticalSection(&cm->gate);
    return false;
}

void wp_conn_mgr_wait_disconnect_finished(wp_conn_mgr_t *cm, uint64_t addr, uint32_t timeout_ms) {
    if (!cm) return;
    bool wait = false;
    EnterCriticalSection(&cm->idle_lock);
    wait = (cm->disc_addr == addr);
    LeaveCriticalSection(&cm->idle_lock);
    if (wait) WaitForSingleObject(cm->disc_done_ev, timeout_ms);
}

bool wp_conn_mgr_hd_voice_on(wp_conn_mgr_t *cm, uint64_t addr, const wp_host_settings_t *hs) {
    if (!cm || !hs || !hs->hd_voice) return false;
    uint64_t saddr = 0;
    wp_device_state_t st;
    if (wp_conn_mgr_get_shown_state(cm, &saddr, &st) && saddr == addr) {
        return wp_svc_status_hd_voice_allowed(st.has_model_number ? st.model_number : NULL);
    }
    wp_device_model_t dm;
    const char *num = wp_settings_get_model(cm->settings, addr, &dm) ? dm.number : NULL;
    return wp_svc_status_hd_voice_allowed(num);
}

uint32_t wp_conn_mgr_set_host_settings(wp_conn_mgr_t *cm, uint64_t addr, const wp_host_settings_t *hs) {
    if (!cm || !hs) return ERROR_INVALID_PARAMETER;
    wp_host_settings_t prev = wp_settings_get_host(cm->settings, addr);
    bool hd = wp_conn_mgr_hd_voice_on(cm, addr, hs);
    bool hf_off = hs->disable_hands_free || hd;
    bool hf_changed = (prev.disable_hands_free || wp_conn_mgr_hd_voice_on(cm, addr, &prev)) != hf_off;

    if (prev.hd_voice != hs->hd_voice) emit_hd_voice(cm, addr, hd);
    wp_settings_set_host(cm->settings, addr, hs);

    if (hf_changed && wp_conn_mgr_get_session_address(cm) == addr) {
        return hf_off
            ? apply_handsfree(addr, true, NULL, NULL, 1, 750)
            : apply_handsfree(addr, false, NULL, NULL, 3, 1000);
    }
    return ERROR_SUCCESS;
}

void wp_conn_mgr_on_case_opened(wp_conn_mgr_t *cm, uint64_t addr) {
    if (!cm) return;
    if (get_idle(cm, addr) != WP_IDLE_NONE && wp_bt_link_is_up(cm->link, addr)) {
        enqueue_job(cm, CM_JOB_CASE_OPENED, addr, WP_SESSION_END_CLOSED, WP_SESSION_INITIALIZING, 0);
    }
}

bool wp_conn_mgr_is_retrying(wp_conn_mgr_t *cm, uint64_t addr) {
    if (!cm) return false;
    EnterCriticalSection(&cm->gate);
    bool r = find_retry_locked(cm, addr, NULL) != NULL;
    LeaveCriticalSection(&cm->gate);
    return r;
}
