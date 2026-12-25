#include "audio/mic_pipeline.h"
#include "audio/mic_catalog.h"
#include "audio/mic_stage.h"
#include "audio/native_audio_dlls.h"
#include "audio/soft_limiter.h"
#include "audio/virtual_mic.h"
#include "audio/voice_codec.h"
#include "common/log.h"
#include "common/pipe_proto.h"
#include "core/mac.h"
#include "core/models.h"
#include "core/native_win.h"
#include "core/service_status.h"
#include "xpods_native.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MP_HEADER_LEN         22
#define MP_REC_HEADER_LEN     5
#define MP_AU_TICKS           180u
#define MP_PCM_CAPACITY       2048
#define MP_STALL_AFTER_MS     8000
#define MP_RESTART_EVERY_MS   5000
#define MP_MIC_ON_REPORT_MS   400
#define MP_FIRST_AUDIO_MS     1000
#define MP_START_TRIES        5
#define MP_NO_AUDIO_GIVEUP_MS 5000
#define MP_VOICE_NO_AUDIO_MS  (MP_START_TRIES * MP_FIRST_AUDIO_MS + MP_NO_AUDIO_GIVEUP_MS)
#define MP_HF_POLL_MS         50
#define MP_MIC_NAME_WAIT_MS   5000
#define MP_HF_HOLD_MS         3000
#define MP_MAX_CONSEC_ERRORS  8
#define MP_LEVEL_LOG_MS       60000
#define MP_TIMING_LOG_MS      1000
#define MP_MAKE_UP_GAIN       4.0f
#define MP_MAX_BACKLOG_MS     200
#define MP_MAX_LISTENERS      8

static const uint8_t g_start_mic[] = {
    0x04, 0x00, 0x04, 0x00, 0x58, 0x00, 0x00, 0x00, 0x09, 0x00,
    0x00, 0x01, 0x82, 0x00, 0x00, 0x00, 0x04, 0x96, 0x00
};
static const uint8_t g_stop_mic[] = {
    0x04, 0x00, 0x04, 0x00, 0x58, 0x00, 0x00, 0x00, 0x02, 0x00, 0x03, 0x01
};
static const uint8_t g_voice_on[1] = { 1 };
static const uint8_t g_voice_off[1] = { 0 };

typedef struct mp_level_meter {
    double sum;
    float peak;
    int count;
} mp_level_meter_t;

static void meter_add(mp_level_meter_t *m, float s) {
    m->sum += (double)s * (double)s;
    float a = fabsf(s);
    if (a > m->peak) m->peak = a;
    m->count++;
}

static double dbfs(double v) {
    if (v < 1e-6) v = 1e-6;
    return 20.0 * log10(v);
}

static void meter_take(mp_level_meter_t *m, char *out, size_t cap) {
    if (m->count == 0) {
        snprintf(out, cap, "no samples");
    } else {
        snprintf(out, cap, "rms %.1f dBFS, peak %.1f dBFS",
                 dbfs(sqrt(m->sum / (double)m->count)), dbfs((double)m->peak));
    }
    memset(m, 0, sizeof(*m));
}

typedef struct mp_swap {
    const wp_mic_option_t *option;
    wp_mic_stage_t *stage;
} mp_swap_t;

typedef struct mp_stage_slot {
    const char *kind;
    wp_mic_slot_t slot_id;
    wp_mic_pipeline_t *owner;
    char requested[64];
    char published[64];
    bool has_requested;
    bool has_published;
    int generation;
    mp_swap_t *volatile pending;
    wp_mic_stage_t *active;
    const wp_mic_option_t *active_opt;
} mp_stage_slot_t;

typedef enum mp_work_kind {
    MP_WORK_RESET = 0,
    MP_WORK_STEREO_MIC = 1,
    MP_WORK_VOICE_LINK = 2,
    MP_WORK_VOICE = 3,
    MP_WORK_APPLY_STAGES = 4
} mp_work_kind_t;

typedef struct mp_work {
    mp_work_kind_t kind;
    uint8_t *data;
    size_t len;
    uint64_t tick;
    wp_voice_link_t link;
    HANDLE done_ev;
    struct mp_work *next;
} mp_work_t;

typedef struct mp_dispose_item {
    wp_mic_stage_t *stage;
    struct mp_dispose_item *next;
} mp_dispose_item_t;

struct wp_mic_pipeline {
    wp_conn_mgr_t *connections;
    wp_settings_t *settings;
    wp_virtual_mic_t *vmic;

    CRITICAL_SECTION lock;
    CRITICAL_SECTION listener_lock;
    wp_mic_pipeline_listener_t listeners[MP_MAX_LISTENERS];
    size_t listener_count;

    HANDLE timer_q;
    HANDLE timer;
    HANDLE hf_poll;
    HANDLE name_fallback;

    CRITICAL_SECTION q_lock;
    mp_work_t *q_head;
    mp_work_t *q_tail;
    HANDLE q_event;
    HANDLE mic_thread;
    volatile LONG stopping;
    int dropped_packets;

    /* Async stage creation / disposal happens on worker threads. */
    CRITICAL_SECTION dispose_lock;
    mp_dispose_item_t *dispose_head;
    HANDLE dispose_ev;
    HANDLE dispose_thread;

    /* Mic-thread state. */
    float pcm[MP_PCM_CAPACITY];
    int16_t output[MP_PCM_CAPACITY];
    wp_ffmpeg_dec_t *decoder;
    wp_voice_decoder_t *voice;
    wp_voice_encoder_t *downlink;
    bool native_failed;
    bool voice_native_failed;
    int fill;
    int64_t position;
    uint32_t next_timestamp;
    int errors;
    mp_level_meter_t in_meter;
    mp_level_meter_t out_meter;
    uint64_t level_log_tick;
    uint64_t timing_log_tick;
    uint64_t last_flush_log;
    int frames;
    int late_frames;
    LARGE_INTEGER qpc_freq;
    int64_t frame_budget_ticks;
    int64_t slowest_frame_ticks;

    mp_stage_slot_t model;
    mp_stage_slot_t enhancement;

    /* Shared state under lock. */
    wp_aap_session_t *session;
    char pair_name[248];
    bool stereo_mic;
    volatile LONG hd_voice;
    bool voice_failed;
    bool start_sent;
    bool started;
    bool start_failed;
    int start_tries;
    bool no_audio;
    char fault_code[8];
    uint64_t last_start;
    volatile LONG64 last_audio;
    volatile LONG capturing;
    wp_capture_state_t app_capture;
    bool direct_listener;
    bool keep_on;
    bool mic_on;
    bool hf_audio;
    bool reported_call_audio;
    bool link_call_audio;
    bool hf_mic;
    HANDLE hf_ended_ev;
    uint64_t hold_until;
    bool disable_hf;
    volatile LONG flush;
    wp_mic_mode_t mode;
    volatile LONG status;
};

/* ---- Listener notifications ---- */

static void notify_status(wp_mic_pipeline_t *mp, wp_mic_status_t st) {
    wp_mic_pipeline_listener_t copy[MP_MAX_LISTENERS];
    EnterCriticalSection(&mp->listener_lock);
    size_t n = mp->listener_count;
    memcpy(copy, mp->listeners, n * sizeof(copy[0]));
    LeaveCriticalSection(&mp->listener_lock);
    for (size_t i = 0; i < n; i++) {
        if (copy[i].on_status) copy[i].on_status(copy[i].ctx, st);
    }
}

static void notify_capture(wp_mic_pipeline_t *mp, bool cap) {
    wp_mic_pipeline_listener_t copy[MP_MAX_LISTENERS];
    EnterCriticalSection(&mp->listener_lock);
    size_t n = mp->listener_count;
    memcpy(copy, mp->listeners, n * sizeof(copy[0]));
    LeaveCriticalSection(&mp->listener_lock);
    for (size_t i = 0; i < n; i++) {
        if (copy[i].on_capture) copy[i].on_capture(copy[i].ctx, cap);
    }
}

static void notify_written(wp_mic_pipeline_t *mp, const int16_t *pcm, size_t samples, int64_t pos) {
    wp_mic_pipeline_listener_t copy[MP_MAX_LISTENERS];
    EnterCriticalSection(&mp->listener_lock);
    size_t n = mp->listener_count;
    memcpy(copy, mp->listeners, n * sizeof(copy[0]));
    LeaveCriticalSection(&mp->listener_lock);
    for (size_t i = 0; i < n; i++) {
        if (copy[i].on_written) copy[i].on_written(copy[i].ctx, pcm, samples, pos);
    }
}

static void notify_stage(wp_mic_pipeline_t *mp, uint64_t addr, wp_mic_slot_t slot,
                         const char *id, wp_stage_load_t load, const char *code) {
    wp_mic_pipeline_listener_t copy[MP_MAX_LISTENERS];
    EnterCriticalSection(&mp->listener_lock);
    size_t n = mp->listener_count;
    memcpy(copy, mp->listeners, n * sizeof(copy[0]));
    LeaveCriticalSection(&mp->listener_lock);
    for (size_t i = 0; i < n; i++) {
        if (copy[i].on_stage) copy[i].on_stage(copy[i].ctx, addr, slot, id, load, code);
    }
}

static void notify_stage_stopped(wp_mic_pipeline_t *mp, uint64_t addr) {
    wp_mic_pipeline_listener_t copy[MP_MAX_LISTENERS];
    EnterCriticalSection(&mp->listener_lock);
    size_t n = mp->listener_count;
    memcpy(copy, mp->listeners, n * sizeof(copy[0]));
    LeaveCriticalSection(&mp->listener_lock);
    for (size_t i = 0; i < n; i++) {
        if (copy[i].on_stage_stopped) copy[i].on_stage_stopped(copy[i].ctx, addr);
    }
}

/* ---- Background stage disposal ---- */

static void dispose_later(wp_mic_pipeline_t *mp, wp_mic_stage_t *stage) {
    if (!stage) return;
    mp_dispose_item_t *it = (mp_dispose_item_t *)malloc(sizeof(*it));
    if (!it) {
        wp_mic_stage_destroy(stage);
        return;
    }
    it->stage = stage;
    it->next = NULL;
    EnterCriticalSection(&mp->dispose_lock);
    it->next = mp->dispose_head;
    mp->dispose_head = it;
    LeaveCriticalSection(&mp->dispose_lock);
    SetEvent(mp->dispose_ev);
}

static DWORD WINAPI dispose_thread_proc(LPVOID param) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)param;
    for (;;) {
        WaitForSingleObject(mp->dispose_ev, INFINITE);
        for (;;) {
            EnterCriticalSection(&mp->dispose_lock);
            mp_dispose_item_t *list = mp->dispose_head;
            mp->dispose_head = NULL;
            LeaveCriticalSection(&mp->dispose_lock);
            if (!list) break;
            while (list) {
                mp_dispose_item_t *next = list->next;
                wp_mic_stage_destroy(list->stage);
                free(list);
                list = next;
            }
        }
        if (InterlockedCompareExchange(&mp->stopping, 0, 0)) break;
    }
    return 0;
}

/* ---- StageSlot ---- */

static void report_locked(wp_mic_pipeline_t *mp, wp_mic_slot_t slot,
                          const char *id, wp_stage_load_t load, const char *code) {
    uint64_t addr = mp->session ? wp_aap_session_address(mp->session) : 0;
    notify_stage(mp, addr, slot, id, load, code);
}

static wp_mic_stage_t *slot_publish_locked(mp_stage_slot_t *s, mp_swap_t *swap) {
    if (swap->option && swap->option->id) {
        strncpy_s(s->published, sizeof(s->published), swap->option->id, _TRUNCATE);
        s->has_published = true;
    } else {
        s->published[0] = '\0';
        s->has_published = false;
    }
    mp_swap_t *prev = (mp_swap_t *)InterlockedExchangePointer((PVOID volatile *)&s->pending, swap);
    if (!prev) return NULL;
    wp_mic_stage_t *st = prev->stage;
    free(prev);
    return st;
}

typedef struct slot_load_ctx {
    mp_stage_slot_t *slot;
    const wp_mic_option_t *option;
    wp_mic_mode_t mode;
    int generation;
} slot_load_ctx_t;

static DWORD WINAPI slot_load_proc(LPVOID param) {
    slot_load_ctx_t *lc = (slot_load_ctx_t *)param;
    mp_stage_slot_t *s = lc->slot;
    wp_mic_pipeline_t *mp = s->owner;
    const wp_mic_option_t *opt = lc->option;
    int gen = lc->generation;
    wp_mic_mode_t mode = lc->mode;
    free(lc);

    uint64_t start = GetTickCount64();
    wp_stage_err_t err = WP_STAGE_OK;
    wp_mic_stage_t *stage = (s->slot_id == WP_MIC_SLOT_MODE)
        ? wp_mic_catalog_create_model(mode, opt->id, &err)
        : wp_mic_catalog_create_enhancement(opt->id, &err);

    if (!stage) {
        const char *code = (err == WP_STAGE_ERR_FILE) ? "M4" : "M0";
        EnterCriticalSection(&mp->lock);
        WP_LOG_ERROR("mic", "%s %s could not be created (err=%s), keeping %s",
                     s->kind, opt->id, code, s->has_published ? s->published : "off");
        if (gen == s->generation) {
            strncpy_s(s->requested, sizeof(s->requested), s->published, _TRUNCATE);
            s->has_requested = s->has_published;
            report_locked(mp, s->slot_id, opt->id, WP_STAGE_LOAD_FAILED, code);
        }
        LeaveCriticalSection(&mp->lock);
        return 0;
    }

    WP_LOG_INFO("mic", "%s %s created in %llu ms", s->kind, opt->id,
                (unsigned long long)(GetTickCount64() - start));
    wp_mic_stage_t *unused = NULL;
    mp_swap_t *swap = (mp_swap_t *)malloc(sizeof(*swap));
    if (!swap) {
        wp_mic_stage_destroy(stage);
        return 0;
    }
    swap->option = opt;
    swap->stage = stage;

    EnterCriticalSection(&mp->lock);
    if (gen == s->generation) {
        unused = slot_publish_locked(s, swap);
        report_locked(mp, s->slot_id, opt->id, WP_STAGE_LOAD_READY, NULL);
    } else {
        unused = stage;
        free(swap);
    }
    LeaveCriticalSection(&mp->lock);
    wp_mic_stage_destroy(unused);
    return 0;
}

static bool streaming_locked(const wp_mic_pipeline_t *mp) {
    return (mp->stereo_mic || InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0)) &&
           (InterlockedCompareExchange((LONG *)&mp->capturing, 0, 0) || mp->keep_on);
}

static void enqueue_work(wp_mic_pipeline_t *mp, mp_work_t *w);

static void enqueue_apply_stages(wp_mic_pipeline_t *mp) {
    mp_work_t *w = (mp_work_t *)calloc(1, sizeof(*w));
    if (!w) return;
    w->kind = MP_WORK_APPLY_STAGES;
    enqueue_work(mp, w);
}

static void slot_unload_locked(mp_stage_slot_t *s) {
    s->generation++;
    s->requested[0] = '\0';
    s->has_requested = false;
    mp_swap_t *swap = (mp_swap_t *)calloc(1, sizeof(*swap));
    if (swap) {
        dispose_later(s->owner, slot_publish_locked(s, swap));
        enqueue_apply_stages(s->owner);
    } else {
        s->published[0] = '\0';
        s->has_published = false;
        mp_swap_t *prev = (mp_swap_t *)InterlockedExchangePointer((PVOID volatile *)&s->pending, NULL);
        if (prev) {
            dispose_later(s->owner, prev->stage);
            free(prev);
        }
    }
}

static void slot_request_locked(mp_stage_slot_t *s, wp_mic_mode_t mode,
                                const wp_mic_option_t *opt, bool active_now) {
    const char *id = opt ? opt->id : NULL;

    /* Lazy AI RAM: when idle, unload stages and only verify file/DLL availability. */
    if (!active_now) {
        slot_unload_locked(s);
        if (!opt || opt->is_raw) {
            report_locked(s->owner, s->slot_id, id, WP_STAGE_LOAD_READY, NULL);
            return;
        }
        wp_stage_err_t av = wp_mic_catalog_check_available(opt);
        if (av == WP_STAGE_OK) {
            report_locked(s->owner, s->slot_id, id, WP_STAGE_LOAD_READY, NULL);
        } else {
            report_locked(s->owner, s->slot_id, id, WP_STAGE_LOAD_FAILED,
                          av == WP_STAGE_ERR_FILE ? "M4" : "M0");
        }
        return;
    }

    bool same = (id == NULL && !s->has_requested) ||
                (id != NULL && s->has_requested && strcmp(s->requested, id) == 0);
    if (same) return;

    if (id) {
        strncpy_s(s->requested, sizeof(s->requested), id, _TRUNCATE);
        s->has_requested = true;
    } else {
        s->requested[0] = '\0';
        s->has_requested = false;
    }
    int gen = ++s->generation;

    if (!opt || opt->is_raw) {
        mp_swap_t *swap = (mp_swap_t *)malloc(sizeof(*swap));
        if (swap) {
            swap->option = opt;
            swap->stage = NULL;
            dispose_later(s->owner, slot_publish_locked(s, swap));
        }
        report_locked(s->owner, s->slot_id, id, WP_STAGE_LOAD_READY, NULL);
        return;
    }

    WP_LOG_INFO("mic", "%s %s loading", s->kind, id);
    report_locked(s->owner, s->slot_id, id, WP_STAGE_LOAD_LOADING, NULL);
    slot_load_ctx_t *lc = (slot_load_ctx_t *)malloc(sizeof(*lc));
    if (lc) {
        lc->slot = s;
        lc->option = opt;
        lc->mode = mode;
        lc->generation = gen;
        if (!QueueUserWorkItem(slot_load_proc, lc, WT_EXECUTEDEFAULT)) {
            free(lc);
            s->requested[0] = '\0';
            s->has_requested = false;
            report_locked(s->owner, s->slot_id, id, WP_STAGE_LOAD_FAILED, "M0");
        }
    }
}

static void slot_reset_locked(mp_stage_slot_t *s) {
    bool mismatch = (s->has_requested != s->has_published) ||
                    (s->has_requested && strcmp(s->requested, s->published) != 0);
    if (mismatch) {
        WP_LOG_INFO("mic", "%s %s load dropped (detached)", s->kind, s->requested);
        report_locked(s->owner, s->slot_id, s->requested, WP_STAGE_LOAD_FAILED, NULL);
    }
    s->generation++;
    s->requested[0] = '\0';
    s->has_requested = false;
    s->published[0] = '\0';
    s->has_published = false;
    mp_swap_t *prev = (mp_swap_t *)InterlockedExchangePointer((PVOID volatile *)&s->pending, NULL);
    if (prev) {
        dispose_later(s->owner, prev->stage);
        free(prev);
    }
    if (s->active) {
        dispose_later(s->owner, s->active);
        s->active = NULL;
        s->active_opt = NULL;
    }
}

static wp_mic_stage_t *slot_take_swap(mp_stage_slot_t *s) {
    if (s->pending == NULL) return s->active;
    mp_swap_t *swap = (mp_swap_t *)InterlockedExchangePointer((PVOID volatile *)&s->pending, NULL);
    if (!swap) return s->active;
    bool log_change = (s->active != NULL || swap->stage != NULL || swap->option != NULL);
    dispose_later(s->owner, s->active);
    s->active = swap->stage;
    s->active_opt = swap->option;
    if (log_change) {
        WP_LOG_INFO("mic", "%s -> %s", s->kind, swap->option ? swap->option->id : "off");
    }
    free(swap);
    return s->active;
}

static void slot_fail_active(mp_stage_slot_t *s) {
    char id[64];
    id[0] = '\0';
    if (s->active_opt && s->active_opt->id) {
        strncpy_s(id, sizeof(id), s->active_opt->id, _TRUNCATE);
    }
    WP_LOG_ERROR("mic", "%s %s failed while running, dropped", s->kind, id[0] ? id : "?");
    dispose_later(s->owner, s->active);
    s->active = NULL;
    s->active_opt = NULL;

    wp_mic_pipeline_t *mp = s->owner;
    EnterCriticalSection(&mp->lock);
    if (id[0]) {
        if (s->has_requested && strcmp(s->requested, id) == 0) {
            s->requested[0] = '\0';
            s->has_requested = false;
        }
        if (s->has_published && strcmp(s->published, id) == 0) {
            s->published[0] = '\0';
            s->has_published = false;
        }
    }
    uint64_t addr = mp->session ? wp_aap_session_address(mp->session) : 0;
    LeaveCriticalSection(&mp->lock);
    notify_stage_stopped(mp, addr);
}

static void request_stages_locked(wp_mic_pipeline_t *mp, const wp_mic_config_t *cfg) {
    bool active_now = streaming_locked(mp);
    wp_mic_mode_t eff = wp_mic_config_effective_mode(cfg, mp->mode);
    const wp_mic_option_t *mopt = wp_mic_catalog_find_model(eff, cfg->models[eff]);
    const wp_mic_option_t *eopt = cfg->has_enhancement
                                  ? wp_mic_catalog_find_enhancement(cfg->enhancement) : NULL;
    slot_request_locked(&mp->model, eff, mopt, active_now);
    slot_request_locked(&mp->enhancement, eff, eopt, active_now);
}

/* ---- Timer helpers ---- */

static void arm_timer(HANDLE q, HANDLE *h, WAITORTIMERCALLBACK cb, void *ctx, DWORD due_ms) {
    if (*h) {
        (void)ChangeTimerQueueTimer(q, *h, due_ms < 1 ? 1 : due_ms, 0);
    } else {
        (void)CreateTimerQueueTimer(h, q, cb, ctx, due_ms < 1 ? 1 : due_ms, 0, WT_EXECUTEDEFAULT);
    }
}

static void stop_timer(HANDLE q, HANDLE *h) {
    if (*h) {
        (void)ChangeTimerQueueTimer(q, *h, INFINITE, 0);
    }
}

static void CALLBACK on_timer_cb(PVOID param, BOOLEAN timed_out);
static void CALLBACK on_hf_poll_cb(PVOID param, BOOLEAN timed_out);
static void CALLBACK on_name_fallback_cb(PVOID param, BOOLEAN timed_out);

static bool is_ready(wp_aap_session_t *s) {
    wp_device_state_t st;
    wp_aap_session_get_state(s, &st);
    return st.status == WP_SESSION_READY;
}

static bool hd_voice_on(wp_aap_session_t *s, const wp_host_settings_t *hs) {
    wp_device_state_t st;
    wp_aap_session_get_state(s, &st);
    return hs->hd_voice && wp_svc_status_hd_voice_allowed(st.has_model_number ? st.model_number : NULL);
}

static void set_status_locked(wp_mic_pipeline_t *mp, wp_mic_status_t st, const char *reason) {
    wp_mic_status_t cur = (wp_mic_status_t)InterlockedCompareExchange((LONG *)&mp->status, 0, 0);
    if (cur == st) return;
    WP_LOG_INFO("mic", "status %d -> %d (%s)", (int)cur, (int)st, reason);
    InterlockedExchange((LONG *)&mp->status, (LONG)st);
    notify_status(mp, st);
}

static void update_status_locked(wp_mic_pipeline_t *mp, const char *reason) {
    bool hdv = InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) != 0;
    if (mp->session && !mp->stereo_mic && !hdv) {
        mp->fault_code[0] = '\0';
        set_status_locked(mp, WP_MIC_UNSUPPORTED, reason);
        return;
    }
    if (!InterlockedCompareExchange((LONG *)&mp->capturing, 0, 0)) {
        mp->fault_code[0] = '\0';
        set_status_locked(mp, mp->app_capture == WP_CAPTURE_UNAVAILABLE
                              ? WP_MIC_PROBLEM : WP_MIC_NOT_ACTIVE, reason);
        return;
    }
    bool off = !mp->session || mp->hf_audio || mp->hf_mic;
    const char *fault = NULL;
    if (!off) {
        if (mp->native_failed || (hdv && mp->voice_native_failed)) fault = "M1";
        else if (mp->start_failed) fault = "M2";
        else if (hdv && (mp->voice_failed || mp->no_audio)) fault = "M6";
        else if (mp->no_audio) fault = "M5";
    }
    if (fault) {
        strncpy_s(mp->fault_code, sizeof(mp->fault_code), fault, _TRUNCATE);
    } else {
        mp->fault_code[0] = '\0';
    }
    wp_mic_status_t st = off ? WP_MIC_NOT_ACTIVE
                       : fault ? WP_MIC_PROBLEM
                       : mp->started ? WP_MIC_LIVE : WP_MIC_STARTING;
    set_status_locked(mp, st, reason);
}

static DWORD start_wait_ms_locked(const wp_mic_pipeline_t *mp) {
    return mp->mic_on ? MP_FIRST_AUDIO_MS : MP_MIC_ON_REPORT_MS;
}

static void begin_wait_locked(wp_mic_pipeline_t *mp, uint64_t now, const char *reason) {
    mp->start_tries = 0;
    mp->no_audio = false;
    InterlockedExchange64(&mp->last_audio, (LONG64)now);
    arm_timer(mp->timer_q, &mp->timer, on_timer_cb, mp, start_wait_ms_locked(mp));
    update_status_locked(mp, reason);
}

static void complete_hf_ended_locked(wp_mic_pipeline_t *mp) {
    if (mp->hf_ended_ev) SetEvent(mp->hf_ended_ev);
}

static void reset_hf_locked(wp_mic_pipeline_t *mp) {
    mp->hf_audio = false;
    mp->reported_call_audio = false;
    mp->link_call_audio = false;
    mp->hf_mic = false;
    complete_hf_ended_locked(mp);
}

static void send_stop_locked(wp_mic_pipeline_t *mp, wp_aap_session_t *session, const char *reason) {
    bool hdv = InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) != 0;
    mp->start_sent = false;
    mp->started = false;
    mp->start_failed = false;
    mp->no_audio = false;
    mp->voice_failed = false;
    stop_timer(mp->timer_q, &mp->timer);
    char mac[24];
    wp_mac_format(wp_aap_session_address(session), mac);
    WP_LOG_INFO("mic", "%s sent to %s (%s)", hdv ? "voice link stop" : "STOP", mac, reason);
    if (hdv) {
        (void)wp_aap_session_write_voice(session, WP_MSG_VOICE_CONTROL, g_voice_off, sizeof(g_voice_off));
    } else {
        (void)wp_aap_session_write(session, g_stop_mic, sizeof(g_stop_mic));
    }
}

static void send_start_locked(wp_mic_pipeline_t *mp, wp_aap_session_t *session,
                              uint64_t now, const char *reason) {
    bool hdv = InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) != 0;
    char mac[24];
    wp_mac_format(wp_aap_session_address(session), mac);
    WP_LOG_INFO("mic", "%s sent to %s (%s)", hdv ? "voice link start" : "START", mac, reason);
    mp->start_tries++;
    mp->start_sent = true;
    mp->last_start = now;
    mp->voice_failed = false;
    bool ok = hdv
        ? wp_aap_session_write_voice(session, WP_MSG_VOICE_CONTROL, g_voice_on, sizeof(g_voice_on))
        : wp_aap_session_write(session, g_start_mic, sizeof(g_start_mic));
    if (!ok) {
        WP_LOG_WARN("mic", "START write failed");
        if (!wp_aap_session_is_ended(session) && mp->session == session && mp->start_sent) {
            mp->start_failed = true;
            update_status_locked(mp, "START write failed");
        }
    } else {
        mp->start_failed = false;
        update_status_locked(mp, "START written");
    }
}

static bool hf_mic_in_use(wp_mic_pipeline_t *mp, uint64_t addr) {
    wp_host_settings_t hs = wp_settings_get_host(mp->settings, addr);
    return !hs.disable_hands_free && wpn_bt_handsfree_mic_in_use(addr) == 1;
}

static void try_start_locked(wp_mic_pipeline_t *mp, wp_aap_session_t *session, const char *reason) {
    uint64_t now = GetTickCount64();
    if (now < mp->hold_until) {
        update_status_locked(mp, reason);
        arm_timer(mp->timer_q, &mp->timer, on_timer_cb, mp, (DWORD)(mp->hold_until - now));
        return;
    }
    bool hdv = InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) != 0;
    if (!hdv) {
        mp->hf_mic = hf_mic_in_use(mp, wp_aap_session_address(session));
        if (mp->hf_mic) {
            WP_LOG_INFO("mic", "Hands-Free mic in use by an app, no START");
            update_status_locked(mp, "Hands-Free mic");
            return;
        }
    }
    begin_wait_locked(mp, now, reason);
    send_start_locked(mp, session, now, reason);
}

static void hold_locked(wp_mic_pipeline_t *mp, const char *reason) {
    mp->hold_until = GetTickCount64() + MP_HF_HOLD_MS;
    WP_LOG_INFO("mic", "no START for %d ms (%s)", MP_HF_HOLD_MS, reason);
    if (mp->start_sent && mp->session) {
        send_stop_locked(mp, mp->session, reason);
        if (streaming_locked(mp) && !mp->hf_audio && !mp->hf_mic) {
            try_start_locked(mp, mp->session, reason);
        }
    }
}

static void set_hf_locked(wp_mic_pipeline_t *mp, bool audio, bool mic, const char *reason) {
    bool was_in_use = mp->hf_audio || mp->hf_mic;
    mp->hf_audio = audio;
    mp->hf_mic = mic;
    bool in_use = audio || mic;
    if (in_use == was_in_use || !mp->session) return;
    if (in_use) {
        hold_locked(mp, reason);
        update_status_locked(mp, reason);
        return;
    }
    complete_hf_ended_locked(mp);
    if (streaming_locked(mp) && !mp->start_sent && is_ready(mp->session)) {
        try_start_locked(mp, mp->session, reason);
    }
}

static void apply_streaming_locked(wp_mic_pipeline_t *mp, const char *reason) {
    bool active = streaming_locked(mp);
    /* Lazy AI stage load/unload tracks active streaming state. */
    if (mp->session) {
        wp_mic_config_t cfg = wp_settings_get_mic(mp->settings);
        request_stages_locked(mp, &cfg);
    } else {
        slot_unload_locked(&mp->model);
        slot_unload_locked(&mp->enhancement);
    }

    if (!active) {
        stop_timer(mp->timer_q, &mp->timer);
        stop_timer(mp->timer_q, &mp->hf_poll);
        mp->hf_mic = false;
        if (!mp->hf_audio) complete_hf_ended_locked(mp);
        if (mp->start_sent && mp->session) {
            send_stop_locked(mp, mp->session, reason);
        }
        return;
    }
    if (!mp->session) return;
    if (!InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0)) {
        arm_timer(mp->timer_q, &mp->hf_poll, on_hf_poll_cb, mp, 1);
    }
    if (!mp->start_sent && !mp->hf_audio && is_ready(mp->session)) {
        try_start_locked(mp, mp->session, reason);
    }
}

static bool set_source_locked(wp_mic_pipeline_t *mp, bool stereo_mic, bool hdv, const char *reason) {
    bool old_hdv = InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) != 0;
    if (stereo_mic == mp->stereo_mic && hdv == old_hdv) return false;
    bool active_changed = (hdv != old_hdv) || !hdv;
    if (active_changed && mp->start_sent && mp->session) {
        send_stop_locked(mp, mp->session, reason);
    }
    mp->stereo_mic = stereo_mic;
    InterlockedExchange((LONG *)&mp->hd_voice, hdv ? 1 : 0);
    WP_LOG_INFO("mic", "stereo mic=%d, HD voice=%d (%s)", stereo_mic ? 1 : 0, hdv ? 1 : 0, reason);
    InterlockedExchange(&mp->flush, 1);
    if (hdv) {
        reset_hf_locked(mp);
        stop_timer(mp->timer_q, &mp->hf_poll);
    }
    return true;
}

static void set_mic_device(wp_mic_pipeline_t *mp, bool allow_pair_name) {
    wp_aap_session_t *session = NULL;
    char pair_name[248];
    bool has_mic = false;
    bool stereo_mic = false;
    EnterCriticalSection(&mp->lock);
    session = mp->session;
    strncpy_s(pair_name, sizeof(pair_name), mp->pair_name, _TRUNCATE);
    has_mic = mp->stereo_mic || (InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) != 0);
    stereo_mic = mp->stereo_mic;
    LeaveCriticalSection(&mp->lock);
    if (!session) return;
    if (!has_mic) {
        stop_timer(mp->timer_q, &mp->name_fallback);
        wp_virtual_mic_clear_device(mp->vmic);
        return;
    }
    wp_device_state_t st;
    wp_aap_session_get_state(session, &st);
    if (st.has_name && st.name[0]) {
        stop_timer(mp->timer_q, &mp->name_fallback);
        wp_virtual_mic_set_device(mp->vmic, wp_aap_session_address(session),
                                  st.name, true, !stereo_mic);
    } else if (allow_pair_name) {
        wp_virtual_mic_set_device(mp->vmic, wp_aap_session_address(session),
                                  pair_name, false, !stereo_mic);
    }
}

/* ---- Timer callbacks ---- */

static void CALLBACK on_timer_cb(PVOID param, BOOLEAN timed_out) {
    (void)timed_out;
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)param;
    EnterCriticalSection(&mp->lock);
    if (!streaming_locked(mp) || mp->hf_audio || mp->hf_mic || !mp->session || !is_ready(mp->session)) {
        LeaveCriticalSection(&mp->lock);
        return;
    }
    uint64_t now = GetTickCount64();
    if (!mp->start_sent) {
        try_start_locked(mp, mp->session, "Hands-Free hold ended");
        LeaveCriticalSection(&mp->lock);
        return;
    }
    bool hdv = InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) != 0;
    uint64_t last_audio = (uint64_t)InterlockedCompareExchange64(&mp->last_audio, 0, 0);
    int64_t silent = (int64_t)(now - last_audio);
    int64_t since_start = (int64_t)(now - mp->last_start);

    if (hdv) {
        if (last_audio > mp->last_start) {
            if (silent >= MP_STALL_AFTER_MS && since_start >= MP_RESTART_EVERY_MS) {
                (void)wp_aap_session_write_voice(mp->session, WP_MSG_VOICE_CONTROL,
                                                 g_voice_off, sizeof(g_voice_off));
                send_start_locked(mp, mp->session, now, "voice stalled");
                arm_timer(mp->timer_q, &mp->timer, on_timer_cb, mp, MP_VOICE_NO_AUDIO_MS);
            } else {
                int64_t d1 = MP_STALL_AFTER_MS - silent;
                int64_t d2 = MP_RESTART_EVERY_MS - since_start;
                arm_timer(mp->timer_q, &mp->timer, on_timer_cb, mp, (DWORD)(d1 > d2 ? d1 : d2));
            }
        } else if (since_start < MP_VOICE_NO_AUDIO_MS) {
            arm_timer(mp->timer_q, &mp->timer, on_timer_cb, mp,
                      (DWORD)(MP_VOICE_NO_AUDIO_MS - since_start));
        } else {
            WP_LOG_WARN("mic", "no HD voice audio after %lld ms", (long long)since_start);
            mp->no_audio = true;
            update_status_locked(mp, "no HD voice audio");
        }
        LeaveCriticalSection(&mp->lock);
        return;
    }

    if (last_audio > mp->last_start) {
        if (silent >= MP_STALL_AFTER_MS && since_start >= MP_RESTART_EVERY_MS) {
            mp->start_tries = 0;
            send_start_locked(mp, mp->session, now, "stalled");
            arm_timer(mp->timer_q, &mp->timer, on_timer_cb, mp, MP_FIRST_AUDIO_MS);
        } else {
            int64_t d1 = MP_STALL_AFTER_MS - silent;
            int64_t d2 = MP_RESTART_EVERY_MS - since_start;
            arm_timer(mp->timer_q, &mp->timer, on_timer_cb, mp, (DWORD)(d1 > d2 ? d1 : d2));
        }
    } else if (mp->start_tries < MP_START_TRIES) {
        int64_t wait = (int64_t)start_wait_ms_locked(mp);
        if (since_start >= wait) {
            send_start_locked(mp, mp->session, now, "no audio after START");
            since_start = 0;
        }
        arm_timer(mp->timer_q, &mp->timer, on_timer_cb, mp, (DWORD)(wait - since_start));
    } else if (since_start < MP_NO_AUDIO_GIVEUP_MS) {
        arm_timer(mp->timer_q, &mp->timer, on_timer_cb, mp,
                  (DWORD)(MP_NO_AUDIO_GIVEUP_MS - since_start));
    } else {
        WP_LOG_WARN("mic", "no audio after %d STARTs", MP_START_TRIES);
        mp->no_audio = true;
        update_status_locked(mp, "no audio from the AirPods");
    }
    LeaveCriticalSection(&mp->lock);
}

static void CALLBACK on_hf_poll_cb(PVOID param, BOOLEAN timed_out) {
    (void)timed_out;
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)param;
    uint64_t addr = 0;
    EnterCriticalSection(&mp->lock);
    if (!streaming_locked(mp) || InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) || !mp->session) {
        LeaveCriticalSection(&mp->lock);
        return;
    }
    addr = wp_aap_session_address(mp->session);
    LeaveCriticalSection(&mp->lock);

    bool in_use = hf_mic_in_use(mp, addr);

    EnterCriticalSection(&mp->lock);
    if (!streaming_locked(mp) || InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) ||
        !mp->session || wp_aap_session_address(mp->session) != addr) {
        LeaveCriticalSection(&mp->lock);
        return;
    }
    if (in_use != mp->hf_mic) {
        WP_LOG_INFO("mic", "Hands-Free mic %s by an app", in_use ? "opened" : "closed");
        set_hf_locked(mp, mp->hf_audio, in_use, "Hands-Free mic");
    }
    arm_timer(mp->timer_q, &mp->hf_poll, on_hf_poll_cb, mp, MP_HF_POLL_MS);
    LeaveCriticalSection(&mp->lock);
}

static void CALLBACK on_name_fallback_cb(PVOID param, BOOLEAN timed_out) {
    (void)timed_out;
    set_mic_device((wp_mic_pipeline_t *)param, true);
}

/* ---- Work queue & mic thread ---- */

static void enqueue_work(wp_mic_pipeline_t *mp, mp_work_t *w) {
    EnterCriticalSection(&mp->q_lock);
    w->next = NULL;
    if (mp->q_tail) mp->q_tail->next = w;
    else mp->q_head = w;
    mp->q_tail = w;
    while (mp->q_head && mp->q_head->data && w->tick > mp->q_head->tick &&
           (w->tick - mp->q_head->tick) > MP_MAX_BACKLOG_MS) {
        mp_work_t *old = mp->q_head;
        mp->q_head = old->next;
        if (!mp->q_head) mp->q_tail = NULL;
        free(old->data);
        free(old);
        mp->dropped_packets++;
    }
    LeaveCriticalSection(&mp->q_lock);
    SetEvent(mp->q_event);
}

static void reset_stream(wp_mic_pipeline_t *mp) {
    InterlockedExchange(&mp->flush, 0);
    mp->fill = 0;
    mp->errors = 0;
    memset(&mp->in_meter, 0, sizeof(mp->in_meter));
    memset(&mp->out_meter, 0, sizeof(mp->out_meter));
    mp->level_log_tick = mp->timing_log_tick = GetTickCount64();
}

static void log_timing(wp_mic_pipeline_t *mp) {
    int dropped = 0;
    EnterCriticalSection(&mp->q_lock);
    dropped = mp->dropped_packets;
    mp->dropped_packets = 0;
    LeaveCriticalSection(&mp->q_lock);
    if (mp->late_frames > 0 || dropped > 0) {
        double slowest_ms = (double)mp->slowest_frame_ticks * 1000.0 / (double)mp->qpc_freq.QuadPart;
        WP_LOG_WARN("mic", "behind real time: %d of %d frames over 10 ms (slowest %.1f ms), %d dropped",
                    mp->late_frames, mp->frames, slowest_ms, dropped);
    }
    mp->frames = 0;
    mp->late_frames = 0;
    mp->slowest_frame_ticks = 0;
}

static void emit_pcm(wp_mic_pipeline_t *mp, uint64_t now) {
    wp_mic_stage_t *model = slot_take_swap(&mp->model);
    wp_mic_stage_t *enh = slot_take_swap(&mp->enhancement);
    int ready = 0;
    if (!model && !enh) {
        ready = mp->fill;
        for (int i = 0; i < ready; i++) mp->pcm[i] *= MP_MAKE_UP_GAIN;
    } else {
        for (; mp->fill - ready >= WP_AUDIO_FRAME_SIZE; ready += WP_AUDIO_FRAME_SIZE) {
            float *frame = mp->pcm + ready;
            LARGE_INTEGER t0, t1;
            QueryPerformanceCounter(&t0);
            if (model && !model->process(model, frame, WP_AUDIO_FRAME_SIZE)) {
                slot_fail_active(&mp->model);
                model = NULL;
            }
            for (int i = 0; i < WP_AUDIO_FRAME_SIZE; i++) frame[i] *= MP_MAKE_UP_GAIN;
            if (enh && !enh->process(enh, frame, WP_AUDIO_FRAME_SIZE)) {
                slot_fail_active(&mp->enhancement);
                enh = NULL;
            }
            QueryPerformanceCounter(&t1);
            int64_t took = t1.QuadPart - t0.QuadPart;
            mp->frames++;
            if (took > mp->frame_budget_ticks) mp->late_frames++;
            if (took > mp->slowest_frame_ticks) mp->slowest_frame_ticks = took;
        }
        if (ready == 0) return;
    }

    for (int i = 0; i < ready; i++) {
        int16_t s = wp_soft_limiter_to_pcm16(mp->pcm[i]);
        mp->output[i] = s;
        meter_add(&mp->out_meter, (float)s / 32768.0f);
    }
    wp_virtual_mic_write(mp->vmic, mp->output, (size_t)ready, mp->position);
    notify_written(mp, mp->output, (size_t)ready, mp->position);
    mp->position += ready;
    mp->fill -= ready;
    if (mp->fill > 0) {
        memmove(mp->pcm, mp->pcm + ready, (size_t)mp->fill * sizeof(float));
    }
    if (now - mp->level_log_tick >= MP_LEVEL_LOG_MS) {
        mp->level_log_tick = now;
        char in_buf[64], out_buf[64];
        meter_take(&mp->in_meter, in_buf, sizeof(in_buf));
        meter_take(&mp->out_meter, out_buf, sizeof(out_buf));
        WP_LOG_INFO("mic", "level in %s | out %s | model %s, enh %s",
                    in_buf, out_buf,
                    mp->model.active_opt ? mp->model.active_opt->id : "none",
                    mp->enhancement.active_opt ? mp->enhancement.active_opt->id : "off");
    }
    if (now - mp->timing_log_tick >= MP_TIMING_LOG_MS) {
        mp->timing_log_tick = now;
        log_timing(mp);
    }
}

static void on_decoded(wp_mic_pipeline_t *mp, uint64_t now, bool voice) {
    bool hdv = InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) != 0;
    if (voice != hdv) return;
    InterlockedExchange64(&mp->last_audio, (LONG64)now);
    if ((wp_mic_status_t)InterlockedCompareExchange((LONG *)&mp->status, 0, 0) != WP_MIC_LIVE) {
        EnterCriticalSection(&mp->lock);
        if (InterlockedCompareExchange((LONG *)&mp->capturing, 0, 0) && mp->start_sent &&
            (!mp->started || mp->start_failed || mp->no_audio || mp->voice_failed)) {
            if (mp->no_audio) {
                arm_timer(mp->timer_q, &mp->timer, on_timer_cb, mp, MP_STALL_AFTER_MS);
            }
            mp->started = true;
            mp->start_failed = false;
            mp->no_audio = false;
            mp->voice_failed = false;
            update_status_locked(mp, "decoded audio");
        }
        LeaveCriticalSection(&mp->lock);
    }
}

static bool try_create_stereo_decoder(wp_mic_pipeline_t *mp) {
    if (mp->native_failed) return false;
    mp->decoder = wp_ffmpeg_dec_create_stereo_mic();
    if (!mp->decoder) {
        WP_LOG_ERROR("mic", "stereo mic FFmpeg decoder init failed");
        EnterCriticalSection(&mp->lock);
        mp->native_failed = true;
        update_status_locked(mp, "decoder init failed");
        LeaveCriticalSection(&mp->lock);
        return false;
    }
    WP_LOG_INFO("mic", "stereo mic decoder created");
    return true;
}

static void track_position(wp_mic_pipeline_t *mp, uint32_t ts) {
    if (mp->position < 0) {
        mp->position = (int64_t)ts * 2;
    } else {
        int32_t lost = (int32_t)(ts - mp->next_timestamp);
        if (lost > 0) mp->position += (int64_t)lost * 2;
    }
    mp->next_timestamp = ts + MP_AU_TICKS;
}

static void process_stereo_packet(wp_mic_pipeline_t *mp, const uint8_t *pkt, size_t len, uint64_t now) {
    if (InterlockedCompareExchange(&mp->flush, 0, 0)) {
        reset_stream(mp);
        if (mp->decoder) wp_ffmpeg_dec_flush(mp->decoder);
        mp->position = -1;
    }
    if (!mp->decoder && !try_create_stereo_decoder(mp)) return;

    bool audio = false;
    size_t off = MP_HEADER_LEN;
    while (len - off >= MP_REC_HEADER_LEN) {
        size_t au_len = pkt[off + 4];
        size_t start = off + MP_REC_HEADER_LEN;
        if (au_len == 0 || start + au_len > len) break;
        track_position(mp, wp_get_u32_le(pkt + off));
        int n = wp_ffmpeg_dec_decode(mp->decoder, pkt + start, au_len,
                                     mp->pcm + mp->fill, MP_PCM_CAPACITY - mp->fill);
        if (n < 0) {
            mp->next_timestamp -= MP_AU_TICKS;
            if (++mp->errors >= MP_MAX_CONSEC_ERRORS) {
                wp_ffmpeg_dec_flush(mp->decoder);
                mp->errors = 0;
                if (now - mp->last_flush_log >= 1000) {
                    mp->last_flush_log = now;
                    WP_LOG_WARN("mic", "%d AUs rejected in a row, decoder flushed", MP_MAX_CONSEC_ERRORS);
                }
            }
        } else {
            mp->errors = 0;
            if (n > 0) {
                for (int i = 0; i < n; i++) meter_add(&mp->in_meter, mp->pcm[mp->fill + i]);
                mp->fill += n;
                emit_pcm(mp, now);
                audio = true;
            }
        }
        off = start + au_len;
    }
    if (audio) on_decoded(mp, now, false);
}

static void apply_voice_link(wp_mic_pipeline_t *mp, const wp_voice_link_t *link) {
    if (mp->voice && link->state == WP_VOICE_UP) {
        wp_voice_link_t cur = wp_voice_decoder_link(mp->voice);
        if (wp_voice_link_eq(&cur, link)) return;
    }
    wp_voice_encoder_destroy(mp->downlink);
    mp->downlink = NULL;
    wp_voice_decoder_destroy(mp->voice);
    mp->voice = NULL;
    if (link->state != WP_VOICE_UP) return;

    bool failed = false;
    mp->voice = wp_voice_decoder_create(link, &failed);
    if (failed) {
        EnterCriticalSection(&mp->lock);
        mp->voice_native_failed = true;
        update_status_locked(mp, "voice decoder init failed");
        LeaveCriticalSection(&mp->lock);
        return;
    }
    EnterCriticalSection(&mp->lock);
    if (mp->voice_native_failed) {
        mp->voice_native_failed = false;
        update_status_locked(mp, "voice decoder created");
    }
    wp_aap_session_t *session = mp->session;
    LeaveCriticalSection(&mp->lock);

    mp->fill = 0;
    mp->position = (int64_t)GetTickCount64() * (WP_VOICE_OUTPUT_RATE / 1000);
    if (mp->voice && session) {
        size_t slen = 0;
        uint8_t *sil = wp_voice_decoder_take_silence(mp->voice, &slen);
        if (sil) {
            (void)wp_aap_session_write_voice(session, WP_MSG_VOICE_SILENCE, sil, slen);
            free(sil);
        }
        bool enc_fail = false;
        mp->downlink = wp_voice_encoder_start(link, session, &enc_fail);
        if (enc_fail) WP_LOG_ERROR("mic", "voice encoder init failed");
    }
}

static void process_voice_data(wp_mic_pipeline_t *mp, const uint8_t *data, size_t len, uint64_t now) {
    if (!mp->voice) return;
    if (InterlockedCompareExchange(&mp->flush, 0, 0)) reset_stream(mp);
    /* Re-anchor voice clock forward after backlog drops so jitter buffer never stays trapped late. */
    int64_t wall_pos = (int64_t)now * (WP_VOICE_OUTPUT_RATE / 1000);
    if (mp->position < 0 ||
        (wall_pos > mp->position && (wall_pos - mp->position) > (WP_VOICE_OUTPUT_RATE / 8))) {
        mp->position = wall_pos;
    }
    wp_voice_decoder_push(mp->voice, data, len);
    bool audio = false;
    int n;
    while (mp->fill + WP_VOICE_MAX_OUT_SAMPLES <= MP_PCM_CAPACITY &&
           (n = wp_voice_decoder_next(mp->voice, mp->pcm + mp->fill)) > 0) {
        audio = true;
        if (mp->downlink) wp_voice_encoder_advance_link(mp->downlink, n);
        if (!InterlockedCompareExchange((LONG *)&mp->capturing, 0, 0)) {
            mp->position += n;
            continue;
        }
        for (int i = 0; i < n; i++) meter_add(&mp->in_meter, mp->pcm[mp->fill + i]);
        mp->fill += n;
        emit_pcm(mp, now);
    }
    size_t slen = 0;
    uint8_t *sil = wp_voice_decoder_take_silence(mp->voice, &slen);
    if (sil) {
        EnterCriticalSection(&mp->lock);
        wp_aap_session_t *session = mp->session;
        LeaveCriticalSection(&mp->lock);
        if (session) (void)wp_aap_session_write_voice(session, WP_MSG_VOICE_SILENCE, sil, slen);
        free(sil);
    }
    if (audio) on_decoded(mp, now, true);
}

static void reset_mic_thread_state(wp_mic_pipeline_t *mp) {
    wp_ffmpeg_dec_destroy(mp->decoder);
    mp->decoder = NULL;
    wp_voice_encoder_destroy(mp->downlink);
    mp->downlink = NULL;
    wp_voice_decoder_destroy(mp->voice);
    mp->voice = NULL;
    mp->fill = 0;
    mp->position = -1;
    EnterCriticalSection(&mp->lock);
    mp->native_failed = false;
    mp->voice_native_failed = false;
    slot_reset_locked(&mp->model);
    slot_reset_locked(&mp->enhancement);
    LeaveCriticalSection(&mp->lock);
}

static DWORD WINAPI mic_thread_proc(LPVOID param) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)param;
    wp_native_make_audio_thread();
    wpn_fp_set_ftz_daz();
    for (;;) {
        WaitForSingleObject(mp->q_event, INFINITE);
        for (;;) {
            EnterCriticalSection(&mp->q_lock);
            mp_work_t *w = mp->q_head;
            if (w) {
                mp->q_head = w->next;
                if (!mp->q_head) mp->q_tail = NULL;
            }
            LeaveCriticalSection(&mp->q_lock);
            if (!w) break;

            if (w->done_ev) {
                reset_mic_thread_state(mp);
                SetEvent(w->done_ev);
                free(w);
                continue;
            }
            switch (w->kind) {
            case MP_WORK_STEREO_MIC:
                process_stereo_packet(mp, w->data, w->len, w->tick);
                break;
            case MP_WORK_VOICE_LINK:
                apply_voice_link(mp, &w->link);
                break;
            case MP_WORK_VOICE:
                process_voice_data(mp, w->data, w->len, w->tick);
                break;
            case MP_WORK_APPLY_STAGES:
                (void)slot_take_swap(&mp->model);
                (void)slot_take_swap(&mp->enhancement);
                break;
            default:
                break;
            }
            free(w->data);
            free(w);
        }
        if (InterlockedCompareExchange(&mp->stopping, 0, 0)) break;
    }
    reset_mic_thread_state(mp);
    return 0;
}

/* ---- Callbacks from Core & VirtualMic ---- */

static void apply_capture_locked(wp_mic_pipeline_t *mp, const char *reason) {
    bool cap = (mp->app_capture == WP_CAPTURE_CAPTURING) || mp->direct_listener;
    bool prev = InterlockedCompareExchange((LONG *)&mp->capturing, 0, 0) != 0;
    WP_LOG_INFO("mic", "%s: capturing=%d, startSent=%d", reason, cap ? 1 : 0, mp->start_sent ? 1 : 0);
    if (cap != prev) {
        InterlockedExchange((LONG *)&mp->capturing, cap ? 1 : 0);
        wp_native_set_speed_throttling(!cap);
        wp_native_set_perf_cores_only(cap);
        notify_capture(mp, cap);
    } else if (cap) {
        return;
    }
    if (!cap) {
        apply_streaming_locked(mp, "capture stopped");
        update_status_locked(mp, reason);
        return;
    }
    InterlockedExchange(&mp->flush, 1);
    if (mp->start_sent) {
        mp->start_tries = 0;
        mp->no_audio = false;
        arm_timer(mp->timer_q, &mp->timer, on_timer_cb, mp, 1);
        update_status_locked(mp, "capture started");
    } else {
        begin_wait_locked(mp, GetTickCount64(), "capture started");
    }
    apply_streaming_locked(mp, "capture started");
}

static void on_vmic_capture(void *ctx, wp_capture_state_t state) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)ctx;
    EnterCriticalSection(&mp->lock);
    mp->app_capture = state;
    apply_capture_locked(mp, "capture state changed");
    LeaveCriticalSection(&mp->lock);
}

static void on_session_changed(void *ctx, uint32_t flags) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)ctx;
    if (flags & WP_CHG_IDENTITY) {
        EnterCriticalSection(&mp->lock);
        if (mp->session) {
            wp_device_state_t st;
            wp_aap_session_get_state(mp->session, &st);
            wp_host_settings_t hs = wp_settings_get_host(mp->settings, wp_aap_session_address(mp->session));
            if (set_source_locked(mp, wp_model_has_stereo_mic(st.has_model_number ? st.model_number : NULL),
                                  hd_voice_on(mp->session, &hs), "model reported")) {
                apply_streaming_locked(mp, "model reported");
                update_status_locked(mp, "model reported");
            }
        }
        LeaveCriticalSection(&mp->lock);
        set_mic_device(mp, false);
    }
    if (flags & WP_CHG_CONNECTION) {
        EnterCriticalSection(&mp->lock);
        if (streaming_locked(mp) && !mp->start_sent && !mp->hf_audio && mp->session && is_ready(mp->session)) {
            try_start_locked(mp, mp->session, "session ready");
        }
        LeaveCriticalSection(&mp->lock);
    }
}

static void on_session_packet(void *ctx, const uint8_t *pkt, size_t len) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)ctx;
    if (len == 13 && pkt[0] == 0x04 && pkt[2] == 0x04 && pkt[4] == 0x0E) {
        EnterCriticalSection(&mp->lock);
        bool hdv = InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) != 0;
        bool call_audio = ((pkt[12] & 0x01u) != 0) && !mp->disable_hf;
        mp->mic_on = (pkt[12] & 0x20u) != 0;
        if (mp->mic_on && mp->start_sent && !mp->started && !hdv) {
            mp->started = true;
            update_status_locked(mp, "mic on reported");
        }
        if (call_audio != mp->reported_call_audio && mp->session && !hdv) {
            mp->reported_call_audio = call_audio;
            WP_LOG_INFO("mic", "Hands-Free call audio %s (report)", call_audio ? "started" : "ended");
            set_hf_locked(mp, mp->reported_call_audio || mp->link_call_audio,
                          mp->hf_mic, "Hands-Free call audio");
        }
        LeaveCriticalSection(&mp->lock);
        return;
    }
    if (len < MP_HEADER_LEN || pkt[0] != 0x04 || pkt[2] != 0x04 ||
        pkt[4] != 0x58 || pkt[6] != 0x01 || pkt[7] != 0x00) {
        return;
    }
    if (!InterlockedCompareExchange((LONG *)&mp->capturing, 0, 0)) {
        InterlockedExchange64(&mp->last_audio, (LONG64)GetTickCount64());
        return;
    }
    mp_work_t *w = (mp_work_t *)calloc(1, sizeof(*w));
    uint8_t *copy = (uint8_t *)malloc(len);
    if (!w || !copy) {
        free(w);
        free(copy);
        return;
    }
    memcpy(copy, pkt, len);
    w->kind = MP_WORK_STEREO_MIC;
    w->data = copy;
    w->len = len;
    w->tick = GetTickCount64();
    enqueue_work(mp, w);
}

static void on_session_call_audio(void *ctx, bool on) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)ctx;
    EnterCriticalSection(&mp->lock);
    bool hdv = InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) != 0;
    if (on == mp->link_call_audio || !mp->session || hdv) {
        LeaveCriticalSection(&mp->lock);
        return;
    }
    mp->link_call_audio = on;
    WP_LOG_INFO("mic", "Hands-Free call audio %s (link)", on ? "starting" : "ended");
    set_hf_locked(mp, mp->reported_call_audio || mp->link_call_audio,
                  mp->hf_mic, "Hands-Free call audio link");
    LeaveCriticalSection(&mp->lock);
}

static void on_session_voice_link(void *ctx, const wp_voice_link_t *link) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)ctx;
    EnterCriticalSection(&mp->lock);
    bool hdv = InterlockedCompareExchange((LONG *)&mp->hd_voice, 0, 0) != 0;
    if (link->state == WP_VOICE_FAILED && hdv && mp->start_sent && !mp->voice_failed) {
        WP_LOG_WARN("mic", "voice link failed: no codec worked");
        mp->voice_failed = true;
        update_status_locked(mp, "voice link failed");
    }
    LeaveCriticalSection(&mp->lock);
    mp_work_t *w = (mp_work_t *)calloc(1, sizeof(*w));
    if (!w) return;
    w->kind = MP_WORK_VOICE_LINK;
    w->link = *link;
    w->tick = GetTickCount64();
    enqueue_work(mp, w);
}

static void on_session_voice_data(void *ctx, const uint8_t *data, size_t len) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)ctx;
    if (!data || len == 0) return;
    mp_work_t *w = (mp_work_t *)calloc(1, sizeof(*w));
    uint8_t *copy = (uint8_t *)malloc(len);
    if (!w || !copy) {
        free(w);
        free(copy);
        return;
    }
    memcpy(copy, data, len);
    w->kind = MP_WORK_VOICE;
    w->data = copy;
    w->len = len;
    w->tick = GetTickCount64();
    enqueue_work(mp, w);
}

static void on_attached(void *ctx, wp_aap_session_t *session) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)ctx;
    uint64_t addr = wp_aap_session_address(session);
    char pair_name[248];
    pair_name[0] = '\0';
    wp_known_device_t *devs = NULL;
    size_t dcnt = 0;
    if (wp_conn_mgr_get_devices(mp->connections, &devs, &dcnt)) {
        for (size_t i = 0; i < dcnt; i++) {
            if (devs[i].address == addr) {
                strncpy_s(pair_name, sizeof(pair_name), devs[i].name, _TRUNCATE);
                break;
            }
        }
        free(devs);
    }
    wp_device_state_t st;
    wp_aap_session_get_state(session, &st);
    bool stereo_mic = wp_model_has_stereo_mic(st.has_model_number ? st.model_number : NULL);
    wp_host_settings_t hs = wp_settings_get_host(mp->settings, addr);
    wp_mic_config_t cfg = wp_settings_get_mic(mp->settings);
    bool hdv = hd_voice_on(session, &hs);
    bool has_mic = stereo_mic || hdv;

    EnterCriticalSection(&mp->lock);
    mp->session = session;
    strncpy_s(mp->pair_name, sizeof(mp->pair_name), pair_name, _TRUNCATE);
    mp->stereo_mic = stereo_mic;
    InterlockedExchange((LONG *)&mp->hd_voice, hdv ? 1 : 0);
    mp->start_sent = false;
    mp->started = false;
    mp->start_failed = false;
    mp->no_audio = false;
    mp->voice_failed = false;
    mp->mic_on = false;
    reset_hf_locked(mp);
    mp->mode = hs.mic_mode;
    mp->disable_hf = hs.disable_hands_free || hdv;
    mp->keep_on = hs.low_latency_mic;
    request_stages_locked(mp, &cfg);
    update_status_locked(mp, "session attached");
    if (streaming_locked(mp) && !hdv) {
        arm_timer(mp->timer_q, &mp->hf_poll, on_hf_poll_cb, mp, 1);
    }
    LeaveCriticalSection(&mp->lock);

    wp_aap_session_callbacks_t cbs = {0};
    cbs.on_changed = on_session_changed;
    cbs.on_packet = on_session_packet;
    cbs.on_call_audio = on_session_call_audio;
    cbs.on_voice_link = on_session_voice_link;
    cbs.on_voice_data = on_session_voice_data;
    cbs.ctx = mp;
    wp_aap_session_add_listener(session, &cbs);

    on_session_call_audio(mp, wp_aap_session_get_call_audio(session));
    if ((!st.has_name || !st.name[0]) && has_mic) {
        arm_timer(mp->timer_q, &mp->name_fallback, on_name_fallback_cb, mp, MP_MIC_NAME_WAIT_MS);
    } else {
        set_mic_device(mp, false);
    }
}

static void on_detached(void *ctx, uint64_t address) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)ctx;
    (void)address;
    EnterCriticalSection(&mp->lock);
    wp_aap_session_t *session = mp->session;
    if (session) {
        wp_aap_session_remove_listener(session, mp);
        mp->session = NULL;
        mp->keep_on = false;
        reset_hf_locked(mp);
        update_status_locked(mp, "session detached");
    }
    LeaveCriticalSection(&mp->lock);

    HANDLE done = CreateEventW(NULL, TRUE, FALSE, NULL);
    mp_work_t *w = (mp_work_t *)calloc(1, sizeof(*w));
    if (w && done) {
        w->kind = MP_WORK_RESET;
        w->done_ev = done;
        enqueue_work(mp, w);
        WaitForSingleObject(done, 5000);
    } else {
        free(w);
    }
    if (done) CloseHandle(done);
}

static void on_host_settings(void *ctx, uint64_t addr, const wp_host_settings_t *hs) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)ctx;
    bool source_changed = false;
    EnterCriticalSection(&mp->lock);
    if (!mp->session || wp_aap_session_address(mp->session) != addr) {
        LeaveCriticalSection(&mp->lock);
        return;
    }
    if (mp->mode != hs->mic_mode) {
        mp->mode = hs->mic_mode;
        wp_mic_config_t cfg = wp_settings_get_mic(mp->settings);
        request_stages_locked(mp, &cfg);
    }
    bool hdv = hd_voice_on(mp->session, hs);
    source_changed = set_source_locked(mp, mp->stereo_mic, hdv, hdv ? "HD voice on" : "HD voice off");
    bool dis_hf = hs->disable_hands_free || hdv;
    if (mp->disable_hf && !dis_hf) {
        hold_locked(mp, "Hands-Free enabled");
    } else if (source_changed && hdv) {
        hold_locked(mp, "HD voice on");
    }
    mp->disable_hf = dis_hf;
    if (dis_hf && mp->reported_call_audio) {
        mp->reported_call_audio = false;
        set_hf_locked(mp, mp->link_call_audio, mp->hf_mic, "Hands-Free disabled");
    }
    if (mp->keep_on != hs->low_latency_mic) {
        mp->keep_on = hs->low_latency_mic;
        apply_streaming_locked(mp, mp->keep_on ? "low mic latency on" : "low mic latency off");
    } else if (source_changed) {
        apply_streaming_locked(mp, hdv ? "HD voice on" : "HD voice off");
    }
    if (source_changed) {
        update_status_locked(mp, hdv ? "HD voice on" : "HD voice off");
    }
    LeaveCriticalSection(&mp->lock);
    if (source_changed) set_mic_device(mp, true);
}

static void on_mic_config(void *ctx, const wp_mic_config_t *cfg) {
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)ctx;
    EnterCriticalSection(&mp->lock);
    if (mp->session) request_stages_locked(mp, cfg);
    LeaveCriticalSection(&mp->lock);
}

/* ---- Public API ---- */

wp_mic_pipeline_t *wp_mic_pipeline_create(wp_conn_mgr_t *connections) {
    if (!connections) return NULL;
    wp_mic_pipeline_t *mp = (wp_mic_pipeline_t *)calloc(1, sizeof(*mp));
    if (!mp) return NULL;
    mp->connections = connections;
    mp->settings = wp_conn_mgr_get_settings(connections);
    mp->position = -1;
    QueryPerformanceFrequency(&mp->qpc_freq);
    mp->frame_budget_ticks = (mp->qpc_freq.QuadPart * WP_AUDIO_FRAME_SIZE) / 48000;

    mp->model.kind = "mode model";
    mp->model.slot_id = WP_MIC_SLOT_MODE;
    mp->model.owner = mp;
    mp->enhancement.kind = "enhancement";
    mp->enhancement.slot_id = WP_MIC_SLOT_ENHANCEMENT;
    mp->enhancement.owner = mp;

    InitializeCriticalSection(&mp->lock);
    InitializeCriticalSection(&mp->listener_lock);
    InitializeCriticalSection(&mp->q_lock);
    InitializeCriticalSection(&mp->dispose_lock);
    mp->timer_q = CreateTimerQueue();
    mp->q_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    mp->dispose_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    mp->hf_ended_ev = CreateEventW(NULL, TRUE, TRUE, NULL);
    mp->vmic = wp_virtual_mic_create(on_vmic_capture, mp);
    if (!mp->timer_q || !mp->q_event || !mp->dispose_ev || !mp->hf_ended_ev || !mp->vmic) {
        wp_mic_pipeline_destroy(mp);
        return NULL;
    }

    mp->dispose_thread = CreateThread(NULL, 0, dispose_thread_proc, mp, 0, NULL);
    mp->mic_thread = CreateThread(NULL, 0, mic_thread_proc, mp, 0, NULL);
    if (!mp->dispose_thread || !mp->mic_thread) {
        wp_mic_pipeline_destroy(mp);
        return NULL;
    }

    wp_conn_listener_t cl = {0};
    cl.on_attached = on_attached;
    cl.on_detached = on_detached;
    cl.ctx = mp;
    wp_conn_mgr_add_listener(connections, &cl);
    wp_settings_add_host_listener(mp->settings, on_host_settings, mp);
    wp_settings_add_mic_listener(mp->settings, on_mic_config, mp);
    wp_virtual_mic_open(mp->vmic);
    return mp;
}

void wp_mic_pipeline_destroy(wp_mic_pipeline_t *mp) {
    if (!mp) return;
    InterlockedExchange(&mp->stopping, 1);
    wp_conn_mgr_remove_listener(mp->connections, mp);
    wp_settings_remove_host_listener(mp->settings, mp);
    wp_settings_remove_mic_listener(mp->settings, mp);

    if (mp->timer_q) {
        DeleteTimerQueueEx(mp->timer_q, INVALID_HANDLE_VALUE);
        mp->timer_q = NULL;
    }
    if (mp->q_event) SetEvent(mp->q_event);
    if (mp->mic_thread) {
        WaitForSingleObject(mp->mic_thread, 5000);
        CloseHandle(mp->mic_thread);
    }
    if (mp->dispose_ev) SetEvent(mp->dispose_ev);
    if (mp->dispose_thread) {
        WaitForSingleObject(mp->dispose_thread, 5000);
        CloseHandle(mp->dispose_thread);
    }
    wp_virtual_mic_destroy(mp->vmic);

    while (mp->q_head) {
        mp_work_t *next = mp->q_head->next;
        free(mp->q_head->data);
        free(mp->q_head);
        mp->q_head = next;
    }
    if (mp->q_event) CloseHandle(mp->q_event);
    if (mp->dispose_ev) CloseHandle(mp->dispose_ev);
    if (mp->hf_ended_ev) CloseHandle(mp->hf_ended_ev);
    DeleteCriticalSection(&mp->dispose_lock);
    DeleteCriticalSection(&mp->q_lock);
    DeleteCriticalSection(&mp->listener_lock);
    DeleteCriticalSection(&mp->lock);
    free(mp);
}

bool wp_mic_pipeline_add_listener(wp_mic_pipeline_t *mp, const wp_mic_pipeline_listener_t *listener) {
    if (!mp || !listener) return false;
    bool ok = false;
    EnterCriticalSection(&mp->listener_lock);
    if (mp->listener_count < MP_MAX_LISTENERS) {
        mp->listeners[mp->listener_count++] = *listener;
        ok = true;
    }
    LeaveCriticalSection(&mp->listener_lock);
    return ok;
}

void wp_mic_pipeline_remove_listener(wp_mic_pipeline_t *mp, void *ctx) {
    if (!mp) return;
    EnterCriticalSection(&mp->listener_lock);
    for (size_t i = 0; i < mp->listener_count; ) {
        if (mp->listeners[i].ctx == ctx) {
            mp->listeners[i] = mp->listeners[--mp->listener_count];
        } else {
            i++;
        }
    }
    LeaveCriticalSection(&mp->listener_lock);
}

wp_mic_status_t wp_mic_pipeline_status(wp_mic_pipeline_t *mp) {
    if (!mp) return WP_MIC_NOT_ACTIVE;
    return (wp_mic_status_t)InterlockedCompareExchange((LONG *)&mp->status, 0, 0);
}

void wp_mic_pipeline_fault_code(wp_mic_pipeline_t *mp, char out[8]) {
    if (!out) return;
    if (!mp) {
        out[0] = '\0';
        return;
    }
    EnterCriticalSection(&mp->lock);
    strncpy_s(out, 8, mp->fault_code, _TRUNCATE);
    LeaveCriticalSection(&mp->lock);
}

bool wp_mic_pipeline_capturing(wp_mic_pipeline_t *mp) {
    if (!mp) return false;
    return InterlockedCompareExchange((LONG *)&mp->capturing, 0, 0) != 0;
}

bool wp_mic_pipeline_handsfree_in_use(wp_mic_pipeline_t *mp) {
    if (!mp) return false;
    EnterCriticalSection(&mp->lock);
    bool r = mp->hf_audio || mp->hf_mic;
    LeaveCriticalSection(&mp->lock);
    return r;
}

bool wp_mic_pipeline_wait_handsfree_ended(wp_mic_pipeline_t *mp, uint32_t timeout_ms) {
    if (!mp) return true;
    EnterCriticalSection(&mp->lock);
    bool in_use = mp->hf_audio || mp->hf_mic;
    if (!in_use) {
        LeaveCriticalSection(&mp->lock);
        return true;
    }
    ResetEvent(mp->hf_ended_ev);
    LeaveCriticalSection(&mp->lock);
    return WaitForSingleObject(mp->hf_ended_ev, timeout_ms) == WAIT_OBJECT_0;
}

void wp_mic_pipeline_stop_stream(wp_mic_pipeline_t *mp) {
    if (!mp) return;
    EnterCriticalSection(&mp->lock);
    if (mp->start_sent && mp->session) {
        send_stop_locked(mp, mp->session, "before detach");
    }
    LeaveCriticalSection(&mp->lock);
}

void wp_mic_pipeline_set_direct_listener(wp_mic_pipeline_t *mp, bool on) {
    if (!mp) return;
    EnterCriticalSection(&mp->lock);
    if (mp->direct_listener != on) {
        mp->direct_listener = on;
        apply_capture_locked(mp, on ? "mixer plays the mic" : "mixer stopped playing the mic");
    }
    LeaveCriticalSection(&mp->lock);
}
