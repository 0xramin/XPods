#include "core/aap_session.h"
#include "core/mac.h"
#include "core/service_pipes.h"
#include "common/log.h"
#include <process.h>

#define READ_BUF_SIZE       65536u
#define WRITE_TIMEOUT_MS    5000u
#define HANDSHAKE_TIMEOUT_MS 10000u
#define KEYS_TIMEOUT_MS     3000u
#define INIT_WINDOW_MS      1000u
#define INIT_TIMEOUT_MS     60000u
#define HR_FIRST_TIMEOUT_MS 12000u
#define HR_ATTEMPTS         3
#define HR_PERIOD_US        1000000u
#define MAX_SESS_LISTENERS  8

enum {
    SAVE_KEYS        = 1u << 0,
    SAVE_EAR_DET     = 1u << 1,
    SAVE_ALLOW_OFF   = 1u << 2,
    SAVE_MIC_SIDE    = 1u << 3,
    SAVE_POD         = 1u << 4,
    SAVE_CAPS        = 1u << 5
};

typedef struct last_inbound {
    int opcode;
    uint8_t *data;
    size_t len;
} last_inbound_t;

struct wp_aap_session {
    uint64_t address;
    HANDLE pipe;
    wp_settings_t *settings;
    CRITICAL_SECTION listener_lock;
    wp_aap_session_callbacks_t listeners[MAX_SESS_LISTENERS];
    size_t listener_count;

    CRITICAL_SECTION state_lock;
    CRITICAL_SECTION write_gate;
    CRITICAL_SECTION stem_gate;
    CRITICAL_SECTION hr_gate;
    CRITICAL_SECTION hearing_gate;
    CRITICAL_SECTION save_lock;
    CONDITION_VARIABLE save_cv;

    wp_device_state_t state;
    uint32_t saved_reported;
    wp_pod_settings_t saved_pod;

    volatile LONG call_audio;
    volatile LONG no_initial_report;
    volatile LONG stream_seq;
    volatile LONG refcount;
    volatile LONG closed;
    bool resume_heart_rate;
    wp_session_end_t end_reason;

    HANDLE stop_ev;
    HANDLE first_packet_ev;
    HANDLE first_setting_ev;
    HANDLE keys_reply_ev;
    HANDLE hr_reading_ev;
    HANDLE hr_cancel_ev;

    HANDLE read_thread;
    HANDLE init_thread;
    HANDLE hr_thread;
    HANDLE save_thread;

    uint32_t pending_saves;
    bool save_stop;
    wp_proximity_keys_t pending_keys;
    bool pending_ear_det;
    bool pending_allow_off;
    wp_mic_side_t pending_mic_side;
    wp_pod_settings_t pending_pod;
    uint32_t pending_caps;

    uint32_t audio_count;
    uint64_t audio_window_start;
    last_inbound_t *last_inbound;
    size_t last_inbound_count;
};

static bool wait_event_or_stop(wp_aap_session_t *s, HANDLE ev, uint32_t timeout_ms) {
    HANDLE handles[2] = { s->stop_ev, ev };
    DWORD w = WaitForMultipleObjects(2, handles, FALSE, timeout_ms);
    return w == WAIT_OBJECT_0 + 1;
}

static bool sleep_stop(wp_aap_session_t *s, uint32_t ms) {
    return WaitForSingleObject(s->stop_ev, ms) != WAIT_OBJECT_0;
}

static bool is_stopping(wp_aap_session_t *s) {
    return WaitForSingleObject(s->stop_ev, 0) == WAIT_OBJECT_0;
}

static bool write_msg(wp_aap_session_t *s, const uint8_t *msg, size_t len, bool log_pkt) {
    EnterCriticalSection(&s->write_gate);
    bool ok = false;
    if (is_stopping(s)) {
        WP_LOG_INFO("aap", "write skipped: session closed");
    } else {
        if (log_pkt) {
            char hex[128];
            size_t show = len < 32 ? len : 32;
            wp_hex_dump(msg, show, hex, sizeof(hex));
            WP_LOG_INFO("aap", "TX (%zu): %s%s", len, hex, len > show ? " ..." : "");
        }
        uint32_t err = 0;
        ok = wp_pipe_write_msg(s->pipe, msg, (uint32_t)len, s->stop_ev, WRITE_TIMEOUT_MS, &err);
        if (!ok && !is_stopping(s)) {
            WP_LOG_WARN("aap", "write failed: Win32 error %u", err);
        }
    }
    LeaveCriticalSection(&s->write_gate);
    return ok;
}

static void queue_save(wp_aap_session_t *s, uint32_t flag) {
    EnterCriticalSection(&s->save_lock);
    s->pending_saves |= flag;
    WakeConditionVariable(&s->save_cv);
    LeaveCriticalSection(&s->save_lock);
}

static size_t copy_sess_listeners(wp_aap_session_t *s, wp_aap_session_callbacks_t out[MAX_SESS_LISTENERS]) {
    EnterCriticalSection(&s->listener_lock);
    size_t n = s->listener_count;
    if (n > 0) memcpy(out, s->listeners, n * sizeof(out[0]));
    LeaveCriticalSection(&s->listener_lock);
    return n;
}

static void notify_changed(wp_aap_session_t *s, uint32_t chg) {
    if (chg == WP_CHG_NONE) return;
    wp_aap_session_callbacks_t ls[MAX_SESS_LISTENERS];
    size_t n = copy_sess_listeners(s, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_changed) ls[i].on_changed(ls[i].ctx, chg);
    }
}

static void notify_packet(wp_aap_session_t *s, const uint8_t *pkt, size_t len) {
    wp_aap_session_callbacks_t ls[MAX_SESS_LISTENERS];
    size_t n = copy_sess_listeners(s, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_packet) ls[i].on_packet(ls[i].ctx, pkt, len);
    }
}

static void notify_call_audio(wp_aap_session_t *s, bool on) {
    wp_aap_session_callbacks_t ls[MAX_SESS_LISTENERS];
    size_t n = copy_sess_listeners(s, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_call_audio) ls[i].on_call_audio(ls[i].ctx, on);
    }
}

static void notify_voice_link(wp_aap_session_t *s, const wp_voice_link_t *vl) {
    wp_aap_session_callbacks_t ls[MAX_SESS_LISTENERS];
    size_t n = copy_sess_listeners(s, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_voice_link) ls[i].on_voice_link(ls[i].ctx, vl);
    }
}

static void notify_voice_data(wp_aap_session_t *s, const uint8_t *data, size_t len) {
    wp_aap_session_callbacks_t ls[MAX_SESS_LISTENERS];
    size_t n = copy_sess_listeners(s, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_voice_data) ls[i].on_voice_data(ls[i].ctx, data, len);
    }
}

static void notify_ended(wp_aap_session_t *s, wp_session_end_t end, wp_session_status_t st) {
    wp_aap_session_callbacks_t ls[MAX_SESS_LISTENERS];
    size_t n = copy_sess_listeners(s, ls);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].on_ended) ls[i].on_ended(ls[i].ctx, end, st);
    }
}

/* Must be called under state_lock. */
static void save_pod_locked(wp_aap_session_t *s, uint32_t chg) {
    if (!s->state.initial_report_done) return;
    if ((chg & (WP_CHG_LISTENING_MODE | WP_CHG_SETTINGS | WP_CHG_INITIAL_REPORT)) == 0) return;
    wp_pod_settings_t ps;
    wp_ds_get_pod_settings(&s->state, &s->saved_pod, &ps);
    if (wp_pod_settings_eq(&ps, &s->saved_pod)) return;
    s->saved_pod = ps;

    EnterCriticalSection(&s->save_lock);
    s->pending_pod = ps;
    s->pending_saves |= SAVE_POD;
    WakeConditionVariable(&s->save_cv);
    LeaveCriticalSection(&s->save_lock);
}

static void save_capabilities(wp_aap_session_t *s) {
    EnterCriticalSection(&s->state_lock);
    uint32_t rep = s->state.reported;
    s->saved_reported = rep;
    LeaveCriticalSection(&s->state_lock);

    EnterCriticalSection(&s->save_lock);
    s->pending_caps = rep;
    s->pending_saves |= SAVE_CAPS;
    WakeConditionVariable(&s->save_cv);
    LeaveCriticalSection(&s->save_lock);
}

static void save_ear_det(wp_aap_session_t *s, bool on) {
    EnterCriticalSection(&s->save_lock);
    s->pending_ear_det = on;
    s->pending_saves |= SAVE_EAR_DET;
    WakeConditionVariable(&s->save_cv);
    LeaveCriticalSection(&s->save_lock);
}

static void save_allow_off(wp_aap_session_t *s, bool on) {
    EnterCriticalSection(&s->save_lock);
    s->pending_allow_off = on;
    s->pending_saves |= SAVE_ALLOW_OFF;
    WakeConditionVariable(&s->save_cv);
    LeaveCriticalSection(&s->save_lock);
}

static void save_mic_side(wp_aap_session_t *s, wp_mic_side_t side) {
    EnterCriticalSection(&s->save_lock);
    s->pending_mic_side = side;
    s->pending_saves |= SAVE_MIC_SIDE;
    WakeConditionVariable(&s->save_cv);
    LeaveCriticalSection(&s->save_lock);
}

static void set_status(wp_aap_session_t *s, wp_session_status_t st) {
    EnterCriticalSection(&s->state_lock);
    WP_LOG_INFO("aap", "status %d -> %d", (int)s->state.status, (int)st);
    s->state.status = st;
    LeaveCriticalSection(&s->state_lock);
    notify_changed(s, WP_CHG_CONNECTION);
}

static void set_hr_status(wp_aap_session_t *s, wp_heart_rate_status_t st, bool clear_reading) {
    bool fire = false;
    EnterCriticalSection(&s->state_lock);
    if (s->state.heart_rate != st || clear_reading) {
        WP_LOG_INFO("aap", "heart rate %d -> %d", (int)s->state.heart_rate, (int)st);
        s->state.heart_rate = st;
        if (clear_reading) {
            s->state.has_heart_rate_bpm = false;
            s->state.heart_rate_bpm = 0;
        }
        fire = true;
    }
    LeaveCriticalSection(&s->state_lock);
    if (fire) notify_changed(s, WP_CHG_HEART_RATE);
}

static void close_without_initial_report(wp_aap_session_t *s) {
    if (!is_stopping(s)) {
        InterlockedExchange(&s->no_initial_report, 1);
        SetEvent(s->stop_ev);
        CancelIoEx(s->pipe, NULL);
    }
}

static wp_stem_modes_t without_off(wp_stem_modes_t modes) {
    uint8_t m = (uint8_t)(modes & ~WP_STEM_OFF);
    if (!wp_aap_is_valid_stem_modes((wp_stem_modes_t)m)) {
        m |= (m & WP_STEM_TRANSPARENCY) == 0 ? WP_STEM_TRANSPARENCY : WP_STEM_NC;
    }
    return (wp_stem_modes_t)m;
}

static bool send_setting(wp_aap_session_t *s, const uint8_t pkt[11]) {
    if (!write_msg(s, pkt, 11, true)) return false;
    uint32_t chg = WP_CHG_NONE;
    EnterCriticalSection(&s->state_lock);
    chg = wp_aap_apply_setting(pkt, 11, &s->state);
    if (chg != WP_CHG_NONE) save_pod_locked(s, chg);
    LeaveCriticalSection(&s->state_lock);
    notify_changed(s, chg);
    return true;
}

static bool send_media_assist(wp_aap_session_t *s, const uint8_t pkt[WP_DS_MEDIA_ASSIST_LEN]) {
    if (!write_msg(s, pkt, WP_DS_MEDIA_ASSIST_LEN, true)) return false;
    uint32_t chg = WP_CHG_NONE;
    EnterCriticalSection(&s->state_lock);
    chg = wp_aap_apply(pkt, WP_DS_MEDIA_ASSIST_LEN, &s->state);
    if (chg != WP_CHG_NONE) save_pod_locked(s, chg);
    LeaveCriticalSection(&s->state_lock);
    notify_changed(s, chg);
    return true;
}

static void drop_lm(wp_aap_session_t *s, int id) {
    bool chg = false;
    EnterCriticalSection(&s->state_lock);
    chg = wp_ds_drop_listening_mode(&s->state, id);
    if (chg) save_pod_locked(s, WP_CHG_LISTENING_MODE);
    LeaveCriticalSection(&s->state_lock);
    if (chg) notify_changed(s, WP_CHG_LISTENING_MODE);
}

static void log_inbound(wp_aap_session_t *s, const uint8_t *pkt, size_t len) {
    int opcode = -1;
    if (len >= 6 && pkt[0] == 0x04 && pkt[1] == 0x00 && pkt[2] == 0x04 && pkt[3] == 0x00) {
        opcode = (int)wp_get_u16_le(pkt + 4);
    }
    if (opcode == 0x58) {
        if (s->audio_count++ == 0) s->audio_window_start = wp_now_ms();
        return;
    }
    if (opcode == 0x31) {
        WP_LOG_INFO("aap", "RX 0x31 keys reply, %zu bytes (content not logged)", len);
        return;
    }
    for (size_t i = 0; i < s->last_inbound_count; i++) {
        if (s->last_inbound[i].opcode == opcode) {
            if (s->last_inbound[i].len == len && memcmp(s->last_inbound[i].data, pkt, len) == 0) {
                return;
            }
            uint8_t *copy = (uint8_t *)realloc(s->last_inbound[i].data, len > 0 ? len : 1);
            if (copy) {
                if (len > 0) memcpy(copy, pkt, len);
                s->last_inbound[i].data = copy;
                s->last_inbound[i].len = len;
            }
            goto emit;
        }
    }
    {
        last_inbound_t *arr = (last_inbound_t *)realloc(
            s->last_inbound, (s->last_inbound_count + 1) * sizeof(last_inbound_t));
        if (arr) {
            s->last_inbound = arr;
            uint8_t *copy = (uint8_t *)malloc(len > 0 ? len : 1);
            if (copy) {
                if (len > 0) memcpy(copy, pkt, len);
                s->last_inbound[s->last_inbound_count].opcode = opcode;
                s->last_inbound[s->last_inbound_count].data = copy;
                s->last_inbound[s->last_inbound_count].len = len;
                s->last_inbound_count++;
            }
        }
    }
emit:
    {
        char hex[128];
        size_t show = len < 32 ? len : 32;
        wp_hex_dump(pkt, show, hex, sizeof(hex));
        WP_LOG_INFO("aap", "RX (%zu): %s%s", len, hex, len > show ? " ..." : "");
    }
}

static void on_packet(wp_aap_session_t *s, const uint8_t *pkt, size_t len) {
    log_inbound(s, pkt, len);
    notify_packet(s, pkt, len);

    bool is_setting = wp_aap_is_setting(pkt, len);
    SetEvent(s->first_packet_ev);
    if (is_setting) SetEvent(s->first_setting_ev);

    wp_proximity_keys_t keys;
    bool has_keys = false;
    if (wp_aap_try_parse_keys(pkt, len, &keys, &has_keys)) {
        SetEvent(s->keys_reply_ev);
        if (has_keys) {
            EnterCriticalSection(&s->save_lock);
            s->pending_keys = keys;
            s->pending_saves |= SAVE_KEYS;
            WakeConditionVariable(&s->save_cv);
            LeaveCriticalSection(&s->save_lock);
        } else {
            WP_LOG_WARN("aap", "keys reply without IRK and ENC_KEY");
        }
    }

    uint32_t chg = WP_CHG_NONE;
    bool save_caps = false;
    EnterCriticalSection(&s->state_lock);
    chg = wp_aap_apply(pkt, len, &s->state);
    if (chg != WP_CHG_NONE) save_pod_locked(s, chg);
    if (s->state.initial_report_done && s->state.reported != s->saved_reported) {
        save_caps = true;
    }
    LeaveCriticalSection(&s->state_lock);

    notify_changed(s, chg);
    if ((chg & WP_CHG_HEART_RATE) != 0) SetEvent(s->hr_reading_ev);
    if (save_caps) save_capabilities(s);

    if (is_setting && pkt[6] == WP_AAP_ID_EAR_DETECTION && (pkt[7] == 0x01u || pkt[7] == 0x02u)) {
        save_ear_det(s, pkt[7] == 0x01u);
    }
    if (is_setting && pkt[6] == WP_AAP_ID_MIC_SIDE && pkt[7] <= 0x02u) {
        save_mic_side(s, (wp_mic_side_t)pkt[7]);
    }
}

/* ---- Threads ---- */

static unsigned __stdcall save_thread_proc(void *param) {
    wp_aap_session_t *s = (wp_aap_session_t *)param;
    while (true) {
        EnterCriticalSection(&s->save_lock);
        while (s->pending_saves == 0 && !s->save_stop) {
            SleepConditionVariableCS(&s->save_cv, &s->save_lock, INFINITE);
        }
        uint32_t mask = s->pending_saves;
        s->pending_saves = 0;
        wp_proximity_keys_t keys = s->pending_keys;
        bool ear_det = s->pending_ear_det;
        bool allow_off = s->pending_allow_off;
        wp_mic_side_t mic_side = s->pending_mic_side;
        wp_pod_settings_t pod = s->pending_pod;
        uint32_t caps = s->pending_caps;
        bool done = (mask == 0 && s->save_stop);
        LeaveCriticalSection(&s->save_lock);

        if (done) break;
        if (!s->settings) continue;

        if (mask & SAVE_KEYS) {
            if (wp_settings_set_keys(s->settings, s->address, &keys)) {
                WP_LOG_INFO("aap", "keys reply: stored (new or changed)");
                notify_changed(s, WP_CHG_KEYS);
            }
        }
        if (mask & SAVE_EAR_DET) wp_settings_set_ear_detection(s->settings, s->address, ear_det);
        if (mask & SAVE_ALLOW_OFF) wp_settings_set_allow_off(s->settings, s->address, allow_off);
        if (mask & SAVE_MIC_SIDE) wp_settings_set_mic_side(s->settings, s->address, mic_side);
        if (mask & SAVE_POD) wp_settings_set_pod_settings(s->settings, s->address, &pod);
        if (mask & SAVE_CAPS) wp_settings_set_capabilities(s->settings, s->address, caps);
    }
    return 0;
}

static unsigned __stdcall read_thread_proc(void *param) {
    wp_aap_session_t *s = (wp_aap_session_t *)param;
    uint8_t *buf = (uint8_t *)malloc(1u + READ_BUF_SIZE);
    wp_session_end_t end = WP_SESSION_END_FAILED;

    if (!buf) {
        s->end_reason = WP_SESSION_END_FAILED;
        return 0;
    }

    while (!is_stopping(s)) {
        uint32_t read = 0;
        uint32_t err = 0;
        if (!wp_pipe_read_msg(s->pipe, buf, 1u + READ_BUF_SIZE, s->stop_ev, INFINITE, &read, &err)) {
            if (is_stopping(s)) {
                end = InterlockedCompareExchange(&s->no_initial_report, 0, 0) != 0
                    ? WP_SESSION_END_NO_INITIAL_REPORT
                    : WP_SESSION_END_CLOSED;
            } else {
                WP_LOG_WARN("aap", "read failed: Win32 error %u", err);
                end = WP_SESSION_END_FAILED;
            }
            break;
        }
        if (read == 0) {
            WP_LOG_WARN("aap", "read: end of stream");
            end = WP_SESSION_END_FAILED;
            break;
        }

        uint8_t kind = buf[0];
        if (kind == WP_MSG_AAP_ENDED) {
            if (read >= 5 && wp_get_u32_le(buf + 1) == WP_ERR_NOT_CONNECTED) {
                WP_LOG_WARN("aap", "read: channel ended, 1167 (device not connected)");
                end = WP_SESSION_END_LINK_LOST;
            } else {
                WP_LOG_WARN("aap", "read: channel ended");
                end = WP_SESSION_END_FAILED;
            }
            break;
        }
        if (kind == WP_MSG_AAP_CALL_AUDIO && read >= 2) {
            bool on = buf[1] != 0;
            InterlockedExchange(&s->call_audio, on ? 1 : 0);
            WP_LOG_INFO("aap", "call audio %s on the link", on ? "starting" : "ended");
            notify_call_audio(s, on);
            continue;
        }
        if (kind == WP_MSG_VOICE_STATE && read >= 9) {
            wp_voice_link_t vl;
            vl.state = (wp_voice_state_t)buf[1];
            vl.codec = wp_get_u16_le(buf + 2);
            vl.interval = buf[4];
            vl.packet_in = wp_get_u16_le(buf + 5);
            vl.packet_out = wp_get_u16_le(buf + 7);
            notify_voice_link(s, &vl);
            continue;
        }
        if (kind == WP_MSG_VOICE_DATA) {
            notify_voice_data(s, buf + 1, (size_t)(read - 1));
            continue;
        }
        if (kind != WP_MSG_AAP_DATA) {
            WP_LOG_WARN("aap", "read: unknown message kind 0x%02X (%u bytes), ignored",
                        (unsigned)kind, read);
            continue;
        }
        on_packet(s, buf + 1, (size_t)(read - 1));
    }

    free(buf);
    if (s->audio_count > 0) {
        WP_LOG_INFO("aap", "RX 0x58 audio x%u over %llu ms",
                    s->audio_count, (unsigned long long)(wp_now_ms() - s->audio_window_start));
        s->audio_count = 0;
    }
    s->end_reason = end;
    if (end != WP_SESSION_END_CLOSED) {
        SetEvent(s->stop_ev);
    }
    {
        wp_session_status_t st;
        EnterCriticalSection(&s->state_lock);
        st = s->state.status;
        LeaveCriticalSection(&s->state_lock);
        notify_ended(s, end, st);
    }
    return 0;
}

static bool hr_delay(wp_aap_session_t *s, uint32_t ms) {
    HANDLE hs[2] = { s->stop_ev, s->hr_cancel_ev };
    return WaitForMultipleObjects(2, hs, FALSE, ms) == WAIT_TIMEOUT;
}

static bool send_hr_start(wp_aap_session_t *s) {
    uint8_t st1[29], st2[29];
    uint8_t seq1 = (uint8_t)InterlockedIncrement(&s->stream_seq);
    wp_aap_build_heart_rate_stream(seq1, WP_AAP_HR_SERVICE, HR_PERIOD_US, st1);
    uint8_t seq2 = (uint8_t)InterlockedIncrement(&s->stream_seq);
    wp_aap_build_heart_rate_stream(seq2, WP_AAP_HR_LEGACY_SERVICE, HR_PERIOD_US, st2);

    return write_msg(s, WP_AAP_HR_CONNECT_0, sizeof(WP_AAP_HR_CONNECT_0), true)
        && hr_delay(s, 180)
        && write_msg(s, WP_AAP_HR_CAPS_0, sizeof(WP_AAP_HR_CAPS_0), true)
        && hr_delay(s, 220)
        && write_msg(s, WP_AAP_HR_CONNECT_4, sizeof(WP_AAP_HR_CONNECT_4), true)
        && hr_delay(s, 180)
        && write_msg(s, WP_AAP_HR_CAPS_4, sizeof(WP_AAP_HR_CAPS_4), true)
        && hr_delay(s, 220)
        && write_msg(s, WP_AAP_HR_POWER_ON, sizeof(WP_AAP_HR_POWER_ON), true)
        && hr_delay(s, 120)
        && write_msg(s, st1, sizeof(st1), true)
        && hr_delay(s, 120)
        && write_msg(s, st2, sizeof(st2), true);
}

static unsigned __stdcall hr_thread_proc(void *param) {
    wp_aap_session_t *s = (wp_aap_session_t *)param;
    HANDLE hs[3] = { s->stop_ev, s->hr_cancel_ev, s->hr_reading_ev };
    for (int attempt = 0; attempt < HR_ATTEMPTS; attempt++) {
        ResetEvent(s->hr_reading_ev);
        if (!send_hr_start(s)) {
            if (!is_stopping(s) && WaitForSingleObject(s->hr_cancel_ev, 0) != WAIT_OBJECT_0) {
                set_hr_status(s, WP_HR_FAILED, false);
            }
            return 0;
        }
        DWORD w = WaitForMultipleObjects(3, hs, FALSE, HR_FIRST_TIMEOUT_MS);
        if (w == WAIT_OBJECT_0 + 2) return 0; /* reading arrived */
        if (w == WAIT_OBJECT_0 || w == WAIT_OBJECT_0 + 1) return 0; /* cancelled */
    }
    set_hr_status(s, WP_HR_NO_READING, false);
    return 0;
}

static void write_stem_modes_on_attach(wp_aap_session_t *s) {
    EnterCriticalSection(&s->state_lock);
    uint32_t caps = s->state.capabilities;
    bool allow_off_known_false = false;
    bool ao = true;
    if (wp_ds_get_allow_off(&s->state, &ao) && !ao) allow_off_known_false = true;
    LeaveCriticalSection(&s->state_lock);

    if ((caps & WP_CAP_LISTENING_MODE) == 0) {
        WP_LOG_INFO("aap", "init: stem modes not written (no listening-mode capability)");
        return;
    }

    EnterCriticalSection(&s->stem_gate);
    wp_stem_modes_t stored = wp_settings_get_stem_modes(s->settings, s->address);
    wp_stem_modes_t modes = stored;
    if ((modes & WP_STEM_ADAPTIVE) != 0 && (caps & WP_CAP_ADAPTIVE) == 0) {
        modes = (wp_stem_modes_t)(modes & ~WP_STEM_ADAPTIVE);
        if (!wp_aap_is_valid_stem_modes(modes)) modes = WP_DEFAULT_STEM_MODES;
    }
    bool drop_off = (modes & WP_STEM_OFF) != 0 && (caps & WP_CAP_ALLOW_OFF) != 0 && allow_off_known_false;
    if (drop_off) modes = without_off(modes);

    uint8_t pkt[11];
    wp_aap_build_setting(WP_AAP_ID_STEM_MODES, (uint8_t)modes, 0, pkt);
    bool ok = send_setting(s, pkt);
    if (ok && drop_off) {
        wp_settings_set_stem_modes(s->settings, s->address, modes);
        notify_changed(s, WP_CHG_STEM_MODES);
    }
    LeaveCriticalSection(&s->stem_gate);
}

static unsigned __stdcall init_thread_proc(void *param) {
    wp_aap_session_t *s = (wp_aap_session_t *)param;
    char mac[13];
    wp_mac_format(s->address, mac);
    WP_LOG_INFO("aap", "init %s: handshake", mac);

    if (!write_msg(s, WP_AAP_HANDSHAKE, sizeof(WP_AAP_HANDSHAKE), true)
        || !wait_event_or_stop(s, s->first_packet_ev, HANDSHAKE_TIMEOUT_MS)) {
        if (!is_stopping(s)) {
            WP_LOG_WARN("aap", "init: handshake failed or no reply within 10 s");
            set_status(s, WP_SESSION_NO_RESPONSE);
            close_without_initial_report(s);
        }
        return 0;
    }
    if (!sleep_stop(s, 100)) return 0;

    uint8_t notif[10];
    bool ear_det = wp_settings_get_ear_detection(s->settings, s->address);
    wp_aap_build_request_notifications(ear_det, notif);
    if (!write_msg(s, WP_AAP_FEATURE_FLAGS, sizeof(WP_AAP_FEATURE_FLAGS), true)
        || !write_msg(s, notif, sizeof(notif), true)) {
        if (!is_stopping(s)) {
            WP_LOG_WARN("aap", "init: feature flags / notification request not written");
            close_without_initial_report(s);
        }
        return 0;
    }

    uint64_t ready_ms = wp_now_ms();
    set_status(s, WP_SESSION_READY);

    if (s->resume_heart_rate) {
        wp_aap_session_set_heart_rate(s, true);
    }

    /* Wait 1 s before writing persisted host-side settings. */
    if (!sleep_stop(s, INIT_WINDOW_MS)) return 0;

    uint32_t caps = 0;
    EnterCriticalSection(&s->state_lock);
    caps = s->state.capabilities;
    LeaveCriticalSection(&s->state_lock);

    if ((caps & WP_CAP_ALLOW_OFF) != 0) {
        uint8_t pkt[11];
        wp_aap_build_setting(WP_AAP_ID_ALLOW_OFF, wp_aap_bool(wp_settings_get_allow_off(s->settings, s->address)), 0, pkt);
        send_setting(s, pkt);
    }
    write_stem_modes_on_attach(s);
    {
        uint8_t pkt[11];
        wp_aap_build_setting(WP_AAP_ID_EAR_DETECTION, wp_aap_bool(wp_settings_get_ear_detection(s->settings, s->address)), 0, pkt);
        send_setting(s, pkt);
    }
    {
        uint8_t pkt[11];
        wp_aap_build_setting(WP_AAP_ID_MIC_SIDE, (uint8_t)wp_settings_get_mic_side(s->settings, s->address), 0, pkt);
        send_setting(s, pkt);
    }

    bool keys_done = false;
    int keys_attempt = 0;
    uint64_t keys_sent_ms = 0;
    bool initial_done = false;
    bool first_setting_seen = false;
    uint64_t first_setting_ms = 0;

    /* Run keys retry and initial-report completion concurrently (matches AapSession.cs). */
    while (!is_stopping(s)) {
        uint64_t now = wp_now_ms();

        if (!keys_done) {
            if (WaitForSingleObject(s->keys_reply_ev, 0) == WAIT_OBJECT_0) {
                keys_done = true;
            } else if (keys_attempt == 0 || (now - keys_sent_ms >= KEYS_TIMEOUT_MS)) {
                if (keys_attempt > 0) {
                    WP_LOG_WARN("aap", "init: no keys reply within 3 s (attempt %d)", keys_attempt);
                }
                if (keys_attempt >= 2) {
                    keys_done = true;
                } else {
                    keys_attempt++;
                    keys_sent_ms = now;
                    ResetEvent(s->keys_reply_ev);
                    if (!write_msg(s, WP_AAP_REQUEST_KEYS, sizeof(WP_AAP_REQUEST_KEYS), true)) {
                        keys_done = true;
                    }
                }
            }
        }

        if (!initial_done) {
            if (!first_setting_seen && WaitForSingleObject(s->first_setting_ev, 0) == WAIT_OBJECT_0) {
                first_setting_seen = true;
                first_setting_ms = now;
            }
            if (first_setting_seen && (now - first_setting_ms >= INIT_WINDOW_MS)) {
                EnterCriticalSection(&s->state_lock);
                wp_device_state_finish_initial_report(&s->state);
                save_pod_locked(s, WP_CHG_INITIAL_REPORT);
                LeaveCriticalSection(&s->state_lock);
                notify_changed(s, WP_CHG_INITIAL_REPORT);
                save_capabilities(s);
                initial_done = true;
            } else if (!first_setting_seen && (now - ready_ms >= INIT_TIMEOUT_MS)) {
                if (WaitForSingleObject(s->first_packet_ev, 0) == WAIT_OBJECT_0) {
                    WP_LOG_INFO("aap", "init: no 0x09 setting within 60 s on active link; finishing initial report");
                    EnterCriticalSection(&s->state_lock);
                    wp_device_state_finish_initial_report(&s->state);
                    save_pod_locked(s, WP_CHG_INITIAL_REPORT);
                    LeaveCriticalSection(&s->state_lock);
                    notify_changed(s, WP_CHG_INITIAL_REPORT);
                    save_capabilities(s);
                    initial_done = true;
                } else {
                    WP_LOG_WARN("aap", "init: no 0x09 setting within 60 s; closing session");
                    close_without_initial_report(s);
                    break;
                }
            }
        }

        int64_t wait_ms = 0;
        bool expired = false;
        EnterCriticalSection(&s->state_lock);
        expired = wp_ds_expire_listening_modes(&s->state, &wait_ms);
        if (expired) save_pod_locked(s, WP_CHG_LISTENING_MODE);
        LeaveCriticalSection(&s->state_lock);
        if (expired) notify_changed(s, WP_CHG_LISTENING_MODE);

        uint32_t sleep_ms = 100;
        if (wait_ms > 0 && wait_ms < 100) sleep_ms = (uint32_t)wait_ms;
        if (!sleep_stop(s, sleep_ms)) break;
    }
    return 0;
}

/* ---- Public API ---- */

wp_aap_session_t *wp_aap_session_create(uint64_t address, HANDLE pipe, wp_settings_t *settings,
                                        uint16_t product_id, const wp_aap_session_callbacks_t *cbs) {
    wp_aap_session_t *s = (wp_aap_session_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->address = address;
    s->pipe = pipe;
    s->settings = settings;
    s->refcount = 1;
    s->closed = 0;
    InitializeCriticalSection(&s->listener_lock);
    if (cbs) {
        s->listeners[s->listener_count++] = *cbs;
    }

    InitializeCriticalSection(&s->state_lock);
    InitializeCriticalSection(&s->write_gate);
    InitializeCriticalSection(&s->stem_gate);
    InitializeCriticalSection(&s->hr_gate);
    InitializeCriticalSection(&s->hearing_gate);
    InitializeCriticalSection(&s->save_lock);
    InitializeConditionVariable(&s->save_cv);

    s->stop_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    s->first_packet_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    s->first_setting_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    s->keys_reply_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    s->hr_reading_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    s->hr_cancel_ev = CreateEventW(NULL, TRUE, FALSE, NULL);

    wp_device_model_t dm;
    const char *model_num = NULL;
    if (settings && wp_settings_get_model(settings, address, &dm)) {
        model_num = dm.number;
    } else {
        model_num = wp_model_number_of(product_id);
    }
    const wp_airpods_model_t *m = wp_model_from_number(model_num);
    uint32_t baseline = m ? m->capabilities : WP_CAP_NONE;
    uint32_t remembered = settings ? wp_settings_get_capabilities(settings, address) : WP_CAP_NONE;
    wp_pod_settings_t ps;
    memset(&ps, 0, sizeof(ps));
    if (settings) ps = wp_settings_get_pod_settings(settings, address);

    s->saved_pod = ps;
    wp_device_state_init(&s->state, remembered, baseline, &ps);
    if (model_num) {
        s->state.has_model_number = true;
        strncpy_s(s->state.model_number, sizeof(s->state.model_number), model_num, _TRUNCATE);
    }
    s->saved_reported = s->state.reported;

    wp_ds_set_setting(&s->state, WP_AAP_ID_EAR_DETECTION,
                      wp_aap_bool(settings ? wp_settings_get_ear_detection(settings, address) : true));
    wp_ds_set_setting(&s->state, WP_AAP_ID_MIC_SIDE,
                      (uint8_t)(settings ? wp_settings_get_mic_side(settings, address) : WP_MIC_AUTOMATIC));
    wp_ds_set_setting(&s->state, WP_AAP_ID_ALLOW_OFF,
                      wp_aap_bool(settings ? wp_settings_get_allow_off(settings, address) : false));
    return s;
}

void wp_aap_session_carry_over(wp_aap_session_t *s, const wp_device_state_t *previous_state,
                               bool resume_heart_rate) {
    if (!s || !previous_state) return;
    EnterCriticalSection(&s->state_lock);
    wp_device_state_carry_over(&s->state, previous_state);
    LeaveCriticalSection(&s->state_lock);
    s->resume_heart_rate = resume_heart_rate;
}

void wp_aap_session_start(wp_aap_session_t *s) {
    if (!s) return;
    uintptr_t th;
    th = _beginthreadex(NULL, 0, save_thread_proc, s, 0, NULL);
    if (th != 0) s->save_thread = (HANDLE)th;
    th = _beginthreadex(NULL, 0, read_thread_proc, s, 0, NULL);
    if (th != 0) s->read_thread = (HANDLE)th;
    th = _beginthreadex(NULL, 0, init_thread_proc, s, 0, NULL);
    if (th != 0) s->init_thread = (HANDLE)th;
}

void wp_aap_session_add_ref(wp_aap_session_t *s) {
    if (s) InterlockedIncrement(&s->refcount);
}

void wp_aap_session_close(wp_aap_session_t *s) {
    if (!s) return;
    if (InterlockedExchange(&s->closed, 1) != 0) return;

    char mac[13];
    wp_mac_format(s->address, mac);
    WP_LOG_INFO("aap", "close session %s", mac);

    SetEvent(s->stop_ev);
    SetEvent(s->hr_cancel_ev);
    if (s->pipe != INVALID_HANDLE_VALUE) {
        CancelIoEx(s->pipe, NULL);
    }

    if (s->init_thread) { WaitForSingleObject(s->init_thread, INFINITE); CloseHandle(s->init_thread); s->init_thread = NULL; }
    if (s->read_thread) { WaitForSingleObject(s->read_thread, INFINITE); CloseHandle(s->read_thread); s->read_thread = NULL; }
    if (s->hr_thread) { WaitForSingleObject(s->hr_thread, INFINITE); CloseHandle(s->hr_thread); s->hr_thread = NULL; }

    EnterCriticalSection(&s->save_lock);
    s->save_stop = true;
    WakeAllConditionVariable(&s->save_cv);
    LeaveCriticalSection(&s->save_lock);
    if (s->save_thread) { WaitForSingleObject(s->save_thread, INFINITE); CloseHandle(s->save_thread); s->save_thread = NULL; }

    if (s->pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(s->pipe);
        s->pipe = INVALID_HANDLE_VALUE;
    }
}

void wp_aap_session_release(wp_aap_session_t *s) {
    if (!s) return;
    if (InterlockedDecrement(&s->refcount) != 0) return;

    wp_aap_session_close(s);

    CloseHandle(s->stop_ev);
    CloseHandle(s->first_packet_ev);
    CloseHandle(s->first_setting_ev);
    CloseHandle(s->keys_reply_ev);
    CloseHandle(s->hr_reading_ev);
    CloseHandle(s->hr_cancel_ev);

    for (size_t i = 0; i < s->last_inbound_count; i++) free(s->last_inbound[i].data);
    free(s->last_inbound);

    DeleteCriticalSection(&s->save_lock);
    DeleteCriticalSection(&s->hearing_gate);
    DeleteCriticalSection(&s->hr_gate);
    DeleteCriticalSection(&s->stem_gate);
    DeleteCriticalSection(&s->write_gate);
    DeleteCriticalSection(&s->state_lock);
    DeleteCriticalSection(&s->listener_lock);
    free(s);
}

void wp_aap_session_destroy(wp_aap_session_t *s) {
    if (!s) return;
    wp_aap_session_close(s);
    wp_aap_session_release(s);
}

bool wp_aap_session_add_listener(wp_aap_session_t *s, const wp_aap_session_callbacks_t *cbs) {
    if (!s || !cbs) return false;
    bool ok = false;
    EnterCriticalSection(&s->listener_lock);
    if (s->listener_count < MAX_SESS_LISTENERS) {
        s->listeners[s->listener_count++] = *cbs;
        ok = true;
    }
    LeaveCriticalSection(&s->listener_lock);
    return ok;
}

void wp_aap_session_remove_listener(wp_aap_session_t *s, void *ctx) {
    if (!s) return;
    EnterCriticalSection(&s->listener_lock);
    for (size_t i = 0; i < s->listener_count; i++) {
        if (s->listeners[i].ctx == ctx) {
            s->listeners[i] = s->listeners[s->listener_count - 1];
            s->listener_count--;
            break;
        }
    }
    LeaveCriticalSection(&s->listener_lock);
}

bool wp_aap_session_is_ended(wp_aap_session_t *s) {
    return !s || WaitForSingleObject(s->stop_ev, 0) == WAIT_OBJECT_0;
}

uint64_t wp_aap_session_address(const wp_aap_session_t *s) {
    return s ? s->address : 0;
}

void wp_aap_session_get_state(wp_aap_session_t *s, wp_device_state_t *out_state) {
    if (!out_state) return;
    memset(out_state, 0, sizeof(*out_state));
    if (!s) return;
    EnterCriticalSection(&s->state_lock);
    *out_state = s->state;
    LeaveCriticalSection(&s->state_lock);
}

bool wp_aap_session_get_call_audio(wp_aap_session_t *s) {
    return s && InterlockedCompareExchange(&s->call_audio, 0, 0) != 0;
}

wp_session_end_t wp_aap_session_get_end(wp_aap_session_t *s) {
    return s ? s->end_reason : WP_SESSION_END_CLOSED;
}

bool wp_aap_session_write(wp_aap_session_t *s, const uint8_t *packet, size_t len) {
    if (!s || !packet) return false;
    return write_msg(s, packet, len, true);
}

bool wp_aap_session_write_voice(wp_aap_session_t *s, uint8_t kind, const uint8_t *payload, size_t len) {
    if (!s) return false;
    uint8_t *msg = (uint8_t *)malloc(1 + len);
    if (!msg) return false;
    msg[0] = kind;
    if (len > 0 && payload) memcpy(msg + 1, payload, len);
    bool ok = write_msg(s, msg, 1 + len, false);
    free(msg);
    return ok;
}

bool wp_aap_session_set_listening_mode(wp_aap_session_t *s, wp_listening_mode_t mode) {
    if (!s || (mode < WP_LM_OFF || mode > WP_LM_ADAPTIVE)) return false;
    EnterCriticalSection(&s->state_lock);
    int id = wp_ds_push_listening_mode(&s->state, (uint8_t)mode);
    LeaveCriticalSection(&s->state_lock);

    uint8_t pkt[11];
    wp_aap_build_setting(WP_AAP_ID_LISTENING_MODE, (uint8_t)mode, 0, pkt);
    if (!write_msg(s, pkt, sizeof(pkt), true)) {
        drop_lm(s, id);
        return false;
    }

    uint32_t chg = WP_CHG_NONE;
    EnterCriticalSection(&s->state_lock);
    if (wp_ds_is_newest_listening_mode(&s->state, id)) {
        chg = wp_aap_apply_setting(pkt, sizeof(pkt), &s->state);
        if (chg != WP_CHG_NONE) save_pod_locked(s, chg);
    }
    LeaveCriticalSection(&s->state_lock);
    notify_changed(s, chg);
    return true;
}

bool wp_aap_session_set_ear_detection(wp_aap_session_t *s, bool on) {
    if (!s) return false;
    uint8_t pkt[11];
    wp_aap_build_setting(WP_AAP_ID_EAR_DETECTION, wp_aap_bool(on), 0, pkt);
    if (!send_setting(s, pkt)) return false;
    save_ear_det(s, on);
    return true;
}

bool wp_aap_session_set_conversation_awareness(wp_aap_session_t *s, bool on) {
    if (!s) return false;
    uint8_t pkt[11];
    wp_aap_build_setting(WP_AAP_ID_CONVERSATION_AWARENESS, wp_aap_bool(on), 0, pkt);
    return send_setting(s, pkt);
}

bool wp_aap_session_set_personalized_volume(wp_aap_session_t *s, bool on) {
    if (!s) return false;
    uint8_t pkt[11];
    wp_aap_build_setting(WP_AAP_ID_PERSONALIZED_VOLUME, wp_aap_bool(on), 0, pkt);
    return send_setting(s, pkt);
}

bool wp_aap_session_set_one_bud_anc(wp_aap_session_t *s, bool on) {
    if (!s) return false;
    uint8_t pkt[11];
    wp_aap_build_setting(WP_AAP_ID_ONE_BUD_ANC, wp_aap_bool(on), 0, pkt);
    return send_setting(s, pkt);
}

bool wp_aap_session_set_allow_off(wp_aap_session_t *s, bool on) {
    if (!s) return false;
    EnterCriticalSection(&s->state_lock);
    uint32_t caps = s->state.capabilities;
    LeaveCriticalSection(&s->state_lock);
    if ((caps & WP_CAP_ALLOW_OFF) == 0) return false;

    uint8_t pkt[11];
    wp_aap_build_setting(WP_AAP_ID_ALLOW_OFF, wp_aap_bool(on), 0, pkt);
    if (!send_setting(s, pkt)) return false;
    save_allow_off(s, on);

    if (!on) {
        EnterCriticalSection(&s->stem_gate);
        wp_stem_modes_t stored = wp_settings_get_stem_modes(s->settings, s->address);
        if ((stored & WP_STEM_OFF) != 0) {
            wp_stem_modes_t modes = without_off(stored);
            uint8_t spkt[11];
            wp_aap_build_setting(WP_AAP_ID_STEM_MODES, (uint8_t)modes, 0, spkt);
            if (send_setting(s, spkt)) {
                wp_settings_set_stem_modes(s->settings, s->address, modes);
                notify_changed(s, WP_CHG_STEM_MODES);
            }
        }
        LeaveCriticalSection(&s->stem_gate);

        wp_listening_mode_t cur = WP_LM_OFF;
        bool has_cur = false;
        EnterCriticalSection(&s->state_lock);
        has_cur = wp_ds_get_listening_mode(&s->state, &cur);
        LeaveCriticalSection(&s->state_lock);
        if (has_cur && cur == WP_LM_OFF) {
            wp_aap_session_set_listening_mode(s, WP_LM_TRANSPARENCY);
        }
    }
    return true;
}

bool wp_aap_session_set_mic_side(wp_aap_session_t *s, wp_mic_side_t side) {
    if (!s || side > WP_MIC_LEFT) return false;
    uint8_t pkt[11];
    wp_aap_build_setting(WP_AAP_ID_MIC_SIDE, (uint8_t)side, 0, pkt);
    if (!send_setting(s, pkt)) return false;
    save_mic_side(s, side);
    return true;
}

bool wp_aap_session_set_press_speed(wp_aap_session_t *s, wp_press_speed_t speed) {
    if (!s || speed > WP_PRESS_SLOWEST) return false;
    uint8_t pkt[11];
    wp_aap_build_setting(WP_AAP_ID_PRESS_SPEED, (uint8_t)speed, 0, pkt);
    return send_setting(s, pkt);
}

bool wp_aap_session_set_hold_duration(wp_aap_session_t *s, wp_hold_duration_t duration) {
    if (!s || duration > WP_HOLD_SHORTEST) return false;
    uint8_t pkt[11];
    wp_aap_build_setting(WP_AAP_ID_HOLD_DURATION, (uint8_t)duration, 0, pkt);
    return send_setting(s, pkt);
}

bool wp_aap_session_set_stem_modes(wp_aap_session_t *s, wp_stem_modes_t modes) {
    if (!s || !wp_aap_is_valid_stem_modes(modes)) return false;
    EnterCriticalSection(&s->state_lock);
    uint32_t caps = s->state.capabilities;
    LeaveCriticalSection(&s->state_lock);
    if ((caps & WP_CAP_LISTENING_MODE) == 0) return false;
    if ((modes & WP_STEM_ADAPTIVE) != 0 && (caps & WP_CAP_ADAPTIVE) == 0) return false;

    EnterCriticalSection(&s->stem_gate);
    uint8_t pkt[11];
    wp_aap_build_setting(WP_AAP_ID_STEM_MODES, (uint8_t)modes, 0, pkt);
    bool ok = send_setting(s, pkt);
    if (ok && s->settings) wp_settings_set_stem_modes(s->settings, s->address, modes);
    LeaveCriticalSection(&s->stem_gate);
    return ok;
}

bool wp_aap_session_set_tone_volume(wp_aap_session_t *s, uint8_t volume) {
    if (!s || volume > 100u) return false;
    uint8_t pkt[11];
    wp_aap_build_tone_volume(volume, pkt);
    return send_setting(s, pkt);
}

static bool set_hearing_modes(wp_aap_session_t *s, bool has_aid, bool aid_v,
                              bool has_calls, bool calls_v, bool has_media, bool media_v) {
    EnterCriticalSection(&s->hearing_gate);
    wp_device_state_t st;
    wp_aap_session_get_state(s, &st);

    bool enrolled = false;
    if (!wp_ds_get_hearing_aid_enrolled(&st, &enrolled) || !enrolled) {
        LeaveCriticalSection(&s->hearing_gate);
        return false;
    }
    if (!st.has_media_assist && (has_calls || has_media)) {
        LeaveCriticalSection(&s->hearing_gate);
        return false;
    }

    bool aid = has_aid ? aid_v : wp_ds_get_hearing_aid_enabled(&st);
    bool cur_calls = false, cur_media = false;
    wp_ds_get_media_assist_calls(&st, &cur_calls);
    wp_ds_get_media_assist_media(&st, &cur_media);
    bool calls = has_calls ? calls_v : cur_calls;
    bool media = has_media ? media_v : cur_media;

    bool send_aid = st.hearing_aid_enabled_byte != wp_aap_bool(aid);
    uint8_t aid_pkt[11];
    if (send_aid) wp_aap_build_hearing_aid(aid, aid_pkt);

    bool send_ma = st.has_media_assist &&
        (st.media_assist[WP_AAP_MA_CALLS_OFFSET] != wp_aap_bool(calls) ||
         st.media_assist[WP_AAP_MA_MEDIA_OFFSET] != wp_aap_bool(media));
    uint8_t ma_pkt[WP_DS_MEDIA_ASSIST_LEN];
    if (send_ma) wp_aap_build_media_assist(st.media_assist, calls, media, ma_pkt);

    bool assist = aid || calls || media;
    bool cur_assist = false;
    bool has_cur_assist = wp_ds_get_hearing_assist(&st, &cur_assist);
    bool ok = true;

    if (has_cur_assist && cur_assist == assist) {
        if (send_aid && !send_setting(s, aid_pkt)) ok = false;
        if (ok && send_ma && !send_media_assist(s, ma_pkt)) ok = false;
    } else {
        uint8_t ha_pkt[11];
        wp_aap_build_setting(WP_AAP_ID_HEARING_ASSIST, wp_aap_bool(assist), 0, ha_pkt);
        if (assist) {
            if (send_aid && !send_setting(s, aid_pkt)) ok = false;
            if (ok && send_ma && !send_media_assist(s, ma_pkt)) ok = false;
            if (ok && (send_aid || send_ma)) sleep_stop(s, 300);
            if (ok && !send_setting(s, ha_pkt)) ok = false;
        } else {
            if (!send_setting(s, ha_pkt)) ok = false;
            if (ok && (send_aid || send_ma)) sleep_stop(s, 300);
            if (ok && send_aid && !send_setting(s, aid_pkt)) ok = false;
            if (ok && send_ma && !send_media_assist(s, ma_pkt)) ok = false;
        }
    }
    LeaveCriticalSection(&s->hearing_gate);
    return ok;
}

bool wp_aap_session_set_hearing_aid(wp_aap_session_t *s, bool on) {
    return s && set_hearing_modes(s, true, on, false, false, false, false);
}

bool wp_aap_session_set_media_assist_calls(wp_aap_session_t *s, bool on) {
    return s && set_hearing_modes(s, false, false, true, on, false, false);
}

bool wp_aap_session_set_media_assist_media(wp_aap_session_t *s, bool on) {
    return s && set_hearing_modes(s, false, false, false, false, true, on);
}

bool wp_aap_session_set_heart_rate(wp_aap_session_t *s, bool on) {
    if (!s) return false;
    if (on) {
        wp_device_state_t st;
        wp_aap_session_get_state(s, &st);
        if (!wp_ds_get_heart_rate_supported(&st)) return false;
    }

    EnterCriticalSection(&s->hr_gate);
    if (s->hr_thread) {
        SetEvent(s->hr_cancel_ev);
        WaitForSingleObject(s->hr_thread, INFINITE);
        CloseHandle(s->hr_thread);
        s->hr_thread = NULL;
    }
    bool ok = true;
    if (on) {
        ResetEvent(s->hr_cancel_ev);
        set_hr_status(s, WP_HR_STARTING, false);
        uintptr_t th = _beginthreadex(NULL, 0, hr_thread_proc, s, 0, NULL);
        if (th != 0) s->hr_thread = (HANDLE)th;
        else ok = false;
    } else {
        set_hr_status(s, WP_HR_OFF, true);
        uint8_t st1[29], st2[29];
        wp_aap_build_heart_rate_stream((uint8_t)InterlockedIncrement(&s->stream_seq), WP_AAP_HR_SERVICE, 0, st1);
        wp_aap_build_heart_rate_stream((uint8_t)InterlockedIncrement(&s->stream_seq), WP_AAP_HR_LEGACY_SERVICE, 0, st2);
        ok = write_msg(s, st1, sizeof(st1), true) && write_msg(s, st2, sizeof(st2), true);
    }
    LeaveCriticalSection(&s->hr_gate);
    return ok;
}
