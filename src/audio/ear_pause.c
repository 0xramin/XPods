#include "audio/ear_pause.h"
#include "common/log.h"
#include "xpods_native.h"
#include <stdlib.h>
#include <string.h>

#define EP_UNKNOWN       (-1)
#define EP_RESUME_WIN_MS 15000u

struct wp_ear_pause {
    wp_conn_mgr_t *connections;
    CRITICAL_SECTION lock;
    HANDLE timer_q;
    HANDLE timer;
    HANDLE worker_ev;
    HANDLE worker_thread;
    volatile LONG stopping;

    wp_aap_session_t *session;
    int latest;
    bool ear_det_on;
    bool work_pending;
    bool reset;
    char forget_reason[64];
    uint64_t timer_deadline;

    /* Worker thread only. */
    int applied;
    bool pending_paused;
};

static void ep_stop_timer_locked(wp_ear_pause_t *ep) {
    ep->timer_deadline = 0;
    if (ep->timer) {
        (void)ChangeTimerQueueTimer(ep->timer_q, ep->timer, INFINITE, 0);
    }
}

static void CALLBACK ep_timer_cb(PVOID param, BOOLEAN timed_out) {
    (void)timed_out;
    wp_ear_pause_t *ep = (wp_ear_pause_t *)param;
    EnterCriticalSection(&ep->lock);
    if (!InterlockedCompareExchange(&ep->stopping, 0, 0) &&
        ep->timer_deadline != 0 &&
        GetTickCount64() >= ep->timer_deadline) {
        ep->timer_deadline = 0;
        strncpy_s(ep->forget_reason, sizeof(ep->forget_reason),
                  "no bud back in ear within 15 s", _TRUNCATE);
        ep->work_pending = true;
        SetEvent(ep->worker_ev);
    }
    LeaveCriticalSection(&ep->lock);
}

static void ep_start_timer_locked(wp_ear_pause_t *ep) {
    ep->timer_deadline = GetTickCount64() + EP_RESUME_WIN_MS;
    if (ep->timer) {
        (void)ChangeTimerQueueTimer(ep->timer_q, ep->timer, EP_RESUME_WIN_MS, 0);
    } else {
        (void)CreateTimerQueueTimer(&ep->timer, ep->timer_q, ep_timer_cb, ep,
                                    EP_RESUME_WIN_MS, 0, WT_EXECUTEDEFAULT);
    }
}

static bool ep_can_act(wp_aap_session_t *session, const char *what) {
    wp_device_state_t st;
    wp_aap_session_get_state(session, &st);
    bool ear_on = false;
    bool has_ear = wp_ds_get_ear_detection(&st, &ear_on);
    if (!has_ear || !ear_on) {
        WP_LOG_INFO("earpause", "%s: skipped, ear detection is %s",
                    what, has_ear ? "off" : "unknown");
        return false;
    }
    int32_t out = wpn_audio_is_default_output(wp_aap_session_address(session));
    if (out != 1) {
        WP_LOG_INFO("earpause", "%s: skipped, AirPods are not default output (ret=%d)",
                    what, (int)out);
        return false;
    }
    return true;
}

static void ep_forget(wp_ear_pause_t *ep, const char *reason) {
    EnterCriticalSection(&ep->lock);
    ep_stop_timer_locked(ep);
    LeaveCriticalSection(&ep->lock);
    if (!ep->pending_paused) return;
    ep->pending_paused = false;
    wpn_media_forget();
    WP_LOG_INFO("earpause", "%s: paused sessions forgotten", reason);
}

static void ep_on_removed(wp_ear_pause_t *ep, wp_aap_session_t *session,
                          const char *what, int count) {
    if (ep_can_act(session, what)) {
        int32_t paused = wpn_media_pause_all();
        if (paused > 0) ep->pending_paused = true;
        WP_LOG_INFO("earpause", "%s: pause all -> %d", what, (int)paused);
    }
    if (count != 0) return;
    if (!ep->pending_paused) {
        WP_LOG_INFO("earpause", "%s: no bud in ear, nothing to resume", what);
        return;
    }
    EnterCriticalSection(&ep->lock);
    ep_start_timer_locked(ep);
    LeaveCriticalSection(&ep->lock);
    WP_LOG_INFO("earpause", "%s: no bud in ear; 15 s resume window started", what);
}

static void ep_apply(wp_ear_pause_t *ep, wp_aap_session_t *session, int prev, int count) {
    char what[48];
    if (prev == EP_UNKNOWN) {
        snprintf(what, sizeof(what), "in ear ? -> %d", count);
        WP_LOG_INFO("earpause", "%s: first report, no action", what);
        return;
    }
    snprintf(what, sizeof(what), "in ear %d -> %d", prev, count);
    if (count < prev) {
        ep_on_removed(ep, session, what, count);
        return;
    }
    if (!ep->pending_paused) {
        WP_LOG_INFO("earpause", "%s: no resume (nothing paused by XPods)", what);
        return;
    }
    ep->pending_paused = false;
    if (!ep_can_act(session, what)) {
        wpn_media_forget();
        WP_LOG_INFO("earpause", "%s: resume skipped, forgotten", what);
        return;
    }
    int32_t resumed = wpn_media_resume_paused();
    WP_LOG_INFO("earpause", "%s: resume -> %d", what, (int)resumed);
}

static DWORD WINAPI ep_worker_proc(LPVOID param) {
    wp_ear_pause_t *ep = (wp_ear_pause_t *)param;
    for (;;) {
        WaitForSingleObject(ep->worker_ev, INFINITE);
        for (;;) {
            wp_aap_session_t *session = NULL;
            int count = EP_UNKNOWN;
            bool reset = false;
            char forget[64];
            forget[0] = '\0';

            EnterCriticalSection(&ep->lock);
            reset = ep->reset;
            ep->reset = false;
            if (ep->forget_reason[0]) {
                strncpy_s(forget, sizeof(forget), ep->forget_reason, _TRUNCATE);
                ep->forget_reason[0] = '\0';
            }
            session = ep->session;
            count = ep->latest;
            if (count > 0) {
                ep_stop_timer_locked(ep);
            }
            bool nothing = !reset && !forget[0] && (!session || count == ep->applied);
            if (nothing) {
                ep->work_pending = false;
                LeaveCriticalSection(&ep->lock);
                break;
            }
            LeaveCriticalSection(&ep->lock);

            if (reset) ep->applied = EP_UNKNOWN;
            if (forget[0]) ep_forget(ep, forget);
            if (session && count != ep->applied) {
                ep_apply(ep, session, ep->applied, count);
                ep->applied = count;
            }
        }
        if (InterlockedCompareExchange(&ep->stopping, 0, 0)) break;
    }
    return 0;
}

static void ep_on_session_changed(void *ctx, uint32_t flags) {
    wp_ear_pause_t *ep = (wp_ear_pause_t *)ctx;
    if (!(flags & (WP_CHG_EAR | WP_CHG_SETTINGS))) return;

    EnterCriticalSection(&ep->lock);
    if (!ep->session) {
        LeaveCriticalSection(&ep->lock);
        return;
    }
    wp_device_state_t st;
    wp_aap_session_get_state(ep->session, &st);
    bool ear_on = false;
    bool on = wp_ds_get_ear_detection(&st, &ear_on) && ear_on;
    bool kick = false;
    if (ep->ear_det_on && !on) {
        strncpy_s(ep->forget_reason, sizeof(ep->forget_reason),
                  "ear detection turned off", _TRUNCATE);
        kick = true;
    }
    ep->ear_det_on = on;
    if (flags & WP_CHG_EAR) {
        int c = 0;
        if (st.has_primary_ear && st.primary_ear == WP_EAR_IN_EAR) c++;
        if (st.has_secondary_ear && st.secondary_ear == WP_EAR_IN_EAR) c++;
        ep->latest = c;
        kick = true;
    }
    if (kick) {
        ep->work_pending = true;
        SetEvent(ep->worker_ev);
    }
    LeaveCriticalSection(&ep->lock);
}

static void ep_on_attached(void *ctx, wp_aap_session_t *session) {
    wp_ear_pause_t *ep = (wp_ear_pause_t *)ctx;
    wp_device_state_t st;
    wp_aap_session_get_state(session, &st);
    bool ear_on = false;
    bool on = wp_ds_get_ear_detection(&st, &ear_on) && ear_on;

    EnterCriticalSection(&ep->lock);
    ep->session = session;
    ep->latest = EP_UNKNOWN;
    ep->ear_det_on = on;
    ep->reset = true;
    strncpy_s(ep->forget_reason, sizeof(ep->forget_reason), "session changed", _TRUNCATE);
    ep->work_pending = true;
    SetEvent(ep->worker_ev);
    LeaveCriticalSection(&ep->lock);

    wp_aap_session_callbacks_t cbs = {0};
    cbs.on_changed = ep_on_session_changed;
    cbs.ctx = ep;
    wp_aap_session_add_listener(session, &cbs);
}

static void ep_on_detached(void *ctx, uint64_t address) {
    wp_ear_pause_t *ep = (wp_ear_pause_t *)ctx;
    (void)address;
    EnterCriticalSection(&ep->lock);
    if (ep->session) {
        wp_aap_session_remove_listener(ep->session, ep);
        ep->session = NULL;
        ep->latest = EP_UNKNOWN;
        ep->reset = true;
        strncpy_s(ep->forget_reason, sizeof(ep->forget_reason), "AirPods detached", _TRUNCATE);
        ep->work_pending = true;
        SetEvent(ep->worker_ev);
    }
    LeaveCriticalSection(&ep->lock);
}

wp_ear_pause_t *wp_ear_pause_create(wp_conn_mgr_t *connections) {
    if (!connections) return NULL;
    wp_ear_pause_t *ep = (wp_ear_pause_t *)calloc(1, sizeof(*ep));
    if (!ep) return NULL;
    ep->connections = connections;
    ep->latest = EP_UNKNOWN;
    ep->applied = EP_UNKNOWN;
    InitializeCriticalSection(&ep->lock);
    ep->timer_q = CreateTimerQueue();
    ep->worker_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!ep->timer_q || !ep->worker_ev) {
        wp_ear_pause_destroy(ep);
        return NULL;
    }
    ep->worker_thread = CreateThread(NULL, 0, ep_worker_proc, ep, 0, NULL);
    if (!ep->worker_thread) {
        wp_ear_pause_destroy(ep);
        return NULL;
    }
    wp_conn_listener_t cl = {0};
    cl.on_attached = ep_on_attached;
    cl.on_detached = ep_on_detached;
    cl.ctx = ep;
    wp_conn_mgr_add_listener(connections, &cl);
    return ep;
}

void wp_ear_pause_destroy(wp_ear_pause_t *ep) {
    if (!ep) return;
    InterlockedExchange(&ep->stopping, 1);
    wp_conn_mgr_remove_listener(ep->connections, ep);
    if (ep->timer_q) {
        DeleteTimerQueueEx(ep->timer_q, INVALID_HANDLE_VALUE);
        ep->timer_q = NULL;
    }
    if (ep->worker_ev) SetEvent(ep->worker_ev);
    if (ep->worker_thread) {
        WaitForSingleObject(ep->worker_thread, 5000);
        CloseHandle(ep->worker_thread);
    }
    if (ep->worker_ev) CloseHandle(ep->worker_ev);
    DeleteCriticalSection(&ep->lock);
    free(ep);
}
