#define COBJMACROS
#include "audio/conv_ducker.h"
#include "common/log.h"
#include <objbase.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <math.h>
#include <stdlib.h>

#define DUCK_NO_REQ      0
#define DUCK_RESTORE_REQ (-1)
#define DUCK_QUIET_REQ   (-2)
#define DUCK_LOWEST_LVL  2
#define DUCK_LAST_STEP   7
#define DUCK_QUIET_MS    2000u
#define DUCK_TOLERANCE   0.005f

static const GUID g_clsid_mm_dev_enum = {
    0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E }
};
static const GUID g_iid_mm_dev_enum = {
    0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 }
};
static const GUID g_iid_endpoint_vol = {
    0x5CDF2C82, 0x841E, 0x4546, { 0x97, 0x22, 0x0C, 0xF7, 0x40, 0x78, 0x22, 0x9A }
};

static const float g_recovery[8] = {
    0.0f, 0.0f, 0.0f, 1.0f / 6.0f, 2.0f / 6.0f, 3.0f / 6.0f, 4.0f / 6.0f, 5.0f / 6.0f
};

struct wp_conv_ducker {
    wp_conn_mgr_t *connections;
    wp_settings_t *settings;
    wp_mic_pipeline_t *mic;

    CRITICAL_SECTION lock;
    HANDLE timer_q;
    HANDLE quiet_timer;
    HANDLE wake_ev;
    HANDLE done_ev;
    HANDLE worker_thread;
    volatile LONG stopping;

    wp_aap_session_t *volatile session;
    volatile LONG pending;
    volatile LONG reapply;
    volatile LONG capturing;
    volatile LONG percent;
    volatile LONG active;

    /* MTA worker thread only. */
    IMMDeviceEnumerator *enumerator;
    IAudioEndpointVolume *volume;
    float start_vol;
    int level;
    float set_vol;
    bool has_set_vol;
};

static void duck_stop_quiet(wp_conv_ducker_t *d) {
    if (d->quiet_timer) {
        (void)ChangeTimerQueueTimer(d->timer_q, d->quiet_timer, INFINITE, 0);
    }
}

static void CALLBACK duck_quiet_cb(PVOID param, BOOLEAN timed_out) {
    (void)timed_out;
    wp_conv_ducker_t *d = (wp_conv_ducker_t *)param;
    if (InterlockedCompareExchange(&d->pending, DUCK_QUIET_REQ, DUCK_NO_REQ) == DUCK_NO_REQ) {
        SetEvent(d->wake_ev);
    }
}

static void duck_start_quiet(wp_conv_ducker_t *d) {
    if (d->quiet_timer) {
        (void)ChangeTimerQueueTimer(d->timer_q, d->quiet_timer, DUCK_QUIET_MS, 0);
    } else {
        (void)CreateTimerQueueTimer(&d->quiet_timer, d->timer_q, duck_quiet_cb, d,
                                    DUCK_QUIET_MS, 0, WT_EXECUTEDEFAULT);
    }
}

static bool duck_get_vol(wp_conv_ducker_t *d, float *out_vol) {
    if (!d->volume) return false;
    return SUCCEEDED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(d->volume, out_vol));
}

static void duck_set_vol(wp_conv_ducker_t *d, float vol) {
    if (!d->volume) return;
    if (SUCCEEDED(IAudioEndpointVolume_SetMasterVolumeLevelScalar(d->volume, vol, NULL))) {
        d->set_vol = vol;
        d->has_set_vol = true;
    }
}

static bool duck_is_still_ours(wp_conv_ducker_t *d) {
    float cur = 0.0f;
    return d->has_set_vol && duck_get_vol(d, &cur) && fabsf(cur - d->set_vol) <= DUCK_TOLERANCE;
}

static bool duck_open_endpoint(wp_conv_ducker_t *d) {
    if (!d->enumerator) {
        HRESULT hr = CoCreateInstance(&g_clsid_mm_dev_enum, NULL, CLSCTX_INPROC_SERVER,
                                      &g_iid_mm_dev_enum, (void **)&d->enumerator);
        if (FAILED(hr) || !d->enumerator) {
            d->enumerator = NULL;
            return false;
        }
    }
    IMMDevice *dev = NULL;
    HRESULT hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(d->enumerator, eRender, eConsole, &dev);
    if (FAILED(hr) || !dev) return false;
    IAudioEndpointVolume *vol = NULL;
    hr = IMMDevice_Activate(dev, &g_iid_endpoint_vol, CLSCTX_ALL, NULL, (void **)&vol);
    IMMDevice_Release(dev);
    if (FAILED(hr) || !vol) return false;
    d->volume = vol;
    return true;
}

static void duck_end_episode(wp_conv_ducker_t *d) {
    duck_stop_quiet(d);
    if (d->volume) {
        IAudioEndpointVolume_Release(d->volume);
        d->volume = NULL;
    }
    d->has_set_vol = false;
    InterlockedExchange(&d->active, 0);
}

static void duck_restore(wp_conv_ducker_t *d) {
    if (!InterlockedCompareExchange(&d->active, 0, 0)) return;
    if (duck_is_still_ours(d)) {
        duck_set_vol(d, d->start_vol);
        WP_LOG_INFO("ducker", "restore to %.2f", d->start_vol);
    } else {
        WP_LOG_INFO("ducker", "restore skipped: volume changed by user");
    }
    duck_end_episode(d);
}

static void duck_set_level_vol(wp_conv_ducker_t *d, wp_aap_session_t *session, const char *reason) {
    wp_host_settings_t hs = wp_settings_get_host(d->settings, wp_aap_session_address(session));
    int pct = hs.duck_percent;
    float ducked = d->start_vol * (float)pct / 100.0f;
    float vol = ducked + (d->start_vol - ducked) * g_recovery[d->level];
    InterlockedExchange(&d->percent, pct);
    duck_set_vol(d, vol);
    WP_LOG_INFO("ducker", "%s: lower to %d%% = %.2f, volume %.2f (start %.2f)",
                reason, pct, ducked, vol, d->start_vol);
}

static void duck_apply(wp_conv_ducker_t *d, int level) {
    wp_aap_session_t *session = d->session;
    if (!session) return;
    if (InterlockedCompareExchange(&d->capturing, 0, 0)) {
        WP_LOG_INFO("ducker", "level %d ignored: mic in use", level);
        duck_restore(d);
        return;
    }
    if (!InterlockedCompareExchange(&d->active, 0, 0)) {
        if (level > DUCK_LOWEST_LVL) return;
        if (!duck_open_endpoint(d)) {
            WP_LOG_WARN("ducker", "duck skipped: default render endpoint unavailable");
            return;
        }
        float start = 0.0f;
        if (!duck_get_vol(d, &start)) {
            WP_LOG_WARN("ducker", "duck skipped: volume not readable");
            duck_end_episode(d);
            return;
        }
        d->start_vol = start;
        InterlockedExchange(&d->active, 1);
        WP_LOG_INFO("ducker", "episode start: volume %.2f", start);
    } else if (!duck_is_still_ours(d)) {
        WP_LOG_INFO("ducker", "level %d: volume changed by user, episode ended", level);
        duck_end_episode(d);
        return;
    }
    d->level = level;
    if (level > DUCK_LOWEST_LVL) duck_start_quiet(d);
    else duck_stop_quiet(d);
    char reason[32];
    snprintf(reason, sizeof(reason), "level %d", level);
    duck_set_level_vol(d, session, reason);
}

static void duck_reapply(wp_conv_ducker_t *d) {
    wp_aap_session_t *session = d->session;
    if (!InterlockedCompareExchange(&d->active, 0, 0) || !session) return;
    if (!duck_is_still_ours(d)) {
        WP_LOG_INFO("ducker", "lower to changed: volume changed by user, episode ended");
        duck_end_episode(d);
        return;
    }
    duck_set_level_vol(d, session, "lower to changed");
}

static DWORD WINAPI duck_worker_proc(LPVOID param) {
    wp_conv_ducker_t *d = (wp_conv_ducker_t *)param;
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    for (;;) {
        WaitForSingleObject(d->wake_ev, INFINITE);
        EnterCriticalSection(&d->lock);
        LONG req = InterlockedExchange(&d->pending, DUCK_NO_REQ);
        LONG re = InterlockedExchange(&d->reapply, 0);
        if (req == DUCK_RESTORE_REQ) {
            duck_restore(d);
        } else if (req > DUCK_NO_REQ) {
            duck_apply(d, (int)req);
        } else {
            if (req == DUCK_QUIET_REQ && InterlockedCompareExchange(&d->active, 0, 0) &&
                d->level > DUCK_LOWEST_LVL) {
                WP_LOG_INFO("ducker", "no level for %u ms after level %d", DUCK_QUIET_MS, d->level);
                duck_restore(d);
            }
            if (re) duck_reapply(d);
        }
        LeaveCriticalSection(&d->lock);
        if (InterlockedCompareExchange(&d->stopping, 0, 0)) break;
    }
    EnterCriticalSection(&d->lock);
    duck_restore(d);
    if (d->enumerator) {
        IMMDeviceEnumerator_Release(d->enumerator);
        d->enumerator = NULL;
    }
    LeaveCriticalSection(&d->lock);
    if (SUCCEEDED(co_hr)) CoUninitialize();
    SetEvent(d->done_ev);
    return 0;
}

static void duck_post(wp_conv_ducker_t *d, int req) {
    if (req == DUCK_NO_REQ) return;
    InterlockedExchange(&d->pending, req);
    SetEvent(d->wake_ev);
}

static void duck_on_changed(void *ctx, uint32_t flags) {
    wp_conv_ducker_t *d = (wp_conv_ducker_t *)ctx;
    wp_aap_session_t *session = d->session;
    if (!session) return;
    wp_device_state_t st;
    wp_aap_session_get_state(session, &st);
    if ((flags & WP_CHG_CONVERSATION_LEVEL) && st.has_conversation_level) {
        uint8_t lvl = st.conversation_level;
        WP_LOG_INFO("ducker", "conversation level %u", (unsigned)lvl);
        if (lvl >= 1 && lvl <= DUCK_LAST_STEP) duck_post(d, (int)lvl);
        else if (lvl == 8 || lvl == 9) duck_post(d, DUCK_RESTORE_REQ);
    }
    if ((flags & WP_CHG_SETTINGS) && InterlockedCompareExchange(&d->active, 0, 0)) {
        bool ca = false;
        if (wp_ds_get_conversation_awareness(&st, &ca) && !ca) {
            WP_LOG_INFO("ducker", "conversation awareness turned off");
            duck_post(d, DUCK_RESTORE_REQ);
        }
    }
}

static void duck_on_attached(void *ctx, wp_aap_session_t *session) {
    wp_conv_ducker_t *d = (wp_conv_ducker_t *)ctx;
    InterlockedExchangePointer((PVOID volatile *)&d->session, session);
    wp_aap_session_callbacks_t cbs = {0};
    cbs.on_changed = duck_on_changed;
    cbs.ctx = d;
    wp_aap_session_add_listener(session, &cbs);
}

static void duck_on_detached(void *ctx, uint64_t address) {
    wp_conv_ducker_t *d = (wp_conv_ducker_t *)ctx;
    (void)address;
    wp_aap_session_t *session = (wp_aap_session_t *)InterlockedExchangePointer((PVOID volatile *)&d->session, NULL);
    if (session) wp_aap_session_remove_listener(session, d);
    duck_post(d, DUCK_RESTORE_REQ);
}

static void duck_on_host_settings(void *ctx, uint64_t addr, const wp_host_settings_t *hs) {
    wp_conv_ducker_t *d = (wp_conv_ducker_t *)ctx;
    wp_aap_session_t *session = d->session;
    if (InterlockedCompareExchange(&d->active, 0, 0) &&
        hs->duck_percent != InterlockedCompareExchange(&d->percent, 0, 0) &&
        session && wp_aap_session_address(session) == addr) {
        InterlockedExchange(&d->reapply, 1);
        SetEvent(d->wake_ev);
    }
}

static void duck_on_capture(void *ctx, bool capturing) {
    wp_conv_ducker_t *d = (wp_conv_ducker_t *)ctx;
    InterlockedExchange(&d->capturing, capturing ? 1 : 0);
    if (capturing) duck_post(d, DUCK_RESTORE_REQ);
}

wp_conv_ducker_t *wp_conv_ducker_create(wp_conn_mgr_t *connections, wp_mic_pipeline_t *mic) {
    if (!connections || !mic) return NULL;
    wp_conv_ducker_t *d = (wp_conv_ducker_t *)calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->connections = connections;
    d->settings = wp_conn_mgr_get_settings(connections);
    d->mic = mic;
    InitializeCriticalSection(&d->lock);
    d->timer_q = CreateTimerQueue();
    d->wake_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    d->done_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!d->timer_q || !d->wake_ev || !d->done_ev) {
        wp_conv_ducker_destroy(d);
        return NULL;
    }
    d->worker_thread = CreateThread(NULL, 0, duck_worker_proc, d, 0, NULL);
    if (!d->worker_thread) {
        wp_conv_ducker_destroy(d);
        return NULL;
    }
    wp_conn_listener_t cl = {0};
    cl.on_attached = duck_on_attached;
    cl.on_detached = duck_on_detached;
    cl.ctx = d;
    wp_conn_mgr_add_listener(connections, &cl);
    wp_settings_add_host_listener(d->settings, duck_on_host_settings, d);
    wp_mic_pipeline_listener_t ml = {0};
    ml.on_capture = duck_on_capture;
    ml.ctx = d;
    wp_mic_pipeline_add_listener(mic, &ml);
    InterlockedExchange(&d->capturing, wp_mic_pipeline_capturing(mic) ? 1 : 0);
    return d;
}

void wp_conv_ducker_destroy(wp_conv_ducker_t *d) {
    if (!d) return;
    wp_conn_mgr_remove_listener(d->connections, d);
    wp_settings_remove_host_listener(d->settings, d);
    wp_mic_pipeline_remove_listener(d->mic, d);

    InterlockedExchange(&d->stopping, 1);
    InterlockedExchange(&d->pending, DUCK_RESTORE_REQ);
    if (d->wake_ev) SetEvent(d->wake_ev);
    if (d->worker_thread) {
        WaitForSingleObject(d->worker_thread, 5000);
        CloseHandle(d->worker_thread);
    }
    if (d->timer_q) {
        DeleteTimerQueueEx(d->timer_q, INVALID_HANDLE_VALUE);
        d->timer_q = NULL;
    }
    if (d->wake_ev) CloseHandle(d->wake_ev);
    if (d->done_ev) CloseHandle(d->done_ev);
    DeleteCriticalSection(&d->lock);
    free(d);
}
