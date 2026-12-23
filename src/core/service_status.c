#include "core/service_status.h"
#include "core/service_pipes.h"
#include "core/models.h"
#include "common/log.h"
#include <process.h>

#define MAX_BACKOFF_SHIFT 6
#define MAX_HD_ENTRIES    32

typedef struct hd_entry {
    uint64_t address;
    bool on;
} hd_entry_t;

struct wp_service_status {
    CRITICAL_SECTION lock;
    HANDLE stop_ev;
    HANDLE thread;
    HANDLE pipe;

    wp_service_status_callbacks_t cbs;
    bool has_state;
    wp_app_service_state_t state;
    char detail[256];
    wp_update_info_t update;

    hd_entry_t hd_voice[MAX_HD_ENTRIES];
    size_t hd_count;

    int failures;
    bool announced;
    bool disposed;
};

static bool read_hklm_flag(const wchar_t *value_name) {
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\XPods\\Service", 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD val = 0;
    DWORD sz = sizeof(val);
    DWORD type = 0;
    LSTATUS st = RegQueryValueExW(key, value_name, NULL, &type, (LPBYTE)&val, &sz);
    RegCloseKey(key);
    return st == ERROR_SUCCESS && type == REG_DWORD && val == 1u;
}

bool wp_svc_status_waits_for_restart(void) {
    return read_hklm_flag(L"WaitsForRestart");
}

bool wp_svc_status_hd_voice_allowed(const char *model_number) {
    return !wp_model_has_stereo_mic(model_number);
}

static bool update_info_eq(const wp_update_info_t *a, const wp_update_info_t *b) {
    return a->status == b->status
        && a->auto_update == b->auto_update
        && a->checked == b->checked
        && strcmp(a->installed, b->installed) == 0
        && strcmp(a->available, b->available) == 0
        && strcmp(a->notes_url, b->notes_url) == 0
        && strcmp(a->error, b->error) == 0;
}

static void send_locked(wp_service_status_t *ss, const uint8_t *msg, uint32_t len, const char *what) {
    if (ss->pipe == INVALID_HANDLE_VALUE) {
        WP_LOG_WARN("service", "%s: service pipe not open", what);
        return;
    }
    WP_LOG_INFO("service", "%s", what);
    uint32_t err = 0;
    if (!wp_pipe_write_msg(ss->pipe, msg, len, ss->stop_ev, 5000, &err)) {
        WP_LOG_WARN("service", "%s: write failed: Win32 error %u", what, err);
    }
}

static void send_hd_locked(wp_service_status_t *ss, uint64_t address, bool on) {
    uint8_t msg[10];
    msg[0] = WP_MSG_SET_HD_VOICE;
    wp_put_u64_le(msg + 1, address);
    msg[9] = on ? 1u : 0u;
    char mac[13];
    wp_format_mac_compact(address, mac);
    char label[64];
    snprintf(label, sizeof(label), "HD voice %s for %s", on ? "on" : "off", mac);
    send_locked(ss, msg, sizeof(msg), label);
}

static void set_state_and_notify(wp_service_status_t *ss, wp_app_service_state_t state,
                                 const char *detail) {
    bool fire = false;
    wp_service_status_callbacks_t cbs = {0};
    char detail_copy[256];
    EnterCriticalSection(&ss->lock);
    if (!ss->has_state || ss->state != state || strcmp(ss->detail, detail) != 0) {
        WP_LOG_INFO("service", "state %d -> %d (%s)",
                    ss->has_state ? (int)ss->state : -1, (int)state, detail);
        ss->has_state = true;
        ss->state = state;
        strncpy_s(ss->detail, sizeof(ss->detail), detail, _TRUNCATE);
        strncpy_s(detail_copy, sizeof(detail_copy), ss->detail, _TRUNCATE);
        cbs = ss->cbs;
        fire = true;
    }
    LeaveCriticalSection(&ss->lock);

    if (fire && cbs.on_state_changed) {
        cbs.on_state_changed(cbs.ctx, state, detail_copy);
    }
}

static void extract_nul_field(const uint8_t *buf, size_t len, size_t *pos, char *out, size_t cap) {
    if (*pos >= len) {
        out[0] = '\0';
        return;
    }
    size_t start = *pos;
    size_t end = start;
    while (end < len && buf[end] != 0) {
        end++;
    }
    size_t copy = (end - start) < (cap - 1) ? (end - start) : (cap - 1);
    if (copy > 0) memcpy(out, buf + start, copy);
    out[copy] = '\0';
    *pos = (end < len) ? (end + 1) : len;
}

static unsigned __stdcall status_thread_proc(void *param) {
    wp_service_status_t *ss = (wp_service_status_t *)param;
    uint8_t buf[4096];

    while (WaitForSingleObject(ss->stop_ev, 0) != WAIT_OBJECT_0) {
        uint32_t err = 0;
        HANDLE pipe = wp_pipe_connect(L"XPods.Service", &err);
        if (pipe == INVALID_HANDLE_VALUE) {
            WP_LOG_WARN("service", "pipe open failed, Win32 error %u", err);
            char detail[96];
            snprintf(detail, sizeof(detail), "pipe not open, Win32 error %u", err);
            bool guard = read_hklm_flag(L"GuardTripped");
            DWORD delay_ms = 0;
            EnterCriticalSection(&ss->lock);
            if (!ss->disposed) {
                delay_ms = 1000u << ss->failures;
                if (ss->failures < MAX_BACKOFF_SHIFT) ss->failures++;
            }
            LeaveCriticalSection(&ss->lock);

            set_state_and_notify(ss, guard ? WP_APP_SVC_NATIVE : WP_APP_SVC_NOT_RUNNING, detail);
            if (delay_ms > 0) {
                WP_LOG_INFO("service", "reconnect in %lu ms", (unsigned long)delay_ms);
                if (WaitForSingleObject(ss->stop_ev, delay_ms) == WAIT_OBJECT_0) break;
            }
            continue;
        }

        WP_LOG_INFO("service", "pipe opened");
        EnterCriticalSection(&ss->lock);
        if (ss->disposed) {
            LeaveCriticalSection(&ss->lock);
            CloseHandle(pipe);
            break;
        }
        ss->pipe = pipe;
        if (!ss->announced) {
            ss->announced = true;
            uint8_t msg = WP_MSG_APP_STARTED;
            send_locked(ss, &msg, 1, "app started");
        }
        for (size_t i = 0; i < ss->hd_count; i++) {
            send_hd_locked(ss, ss->hd_voice[i].address, ss->hd_voice[i].on);
        }
        LeaveCriticalSection(&ss->lock);

        while (WaitForSingleObject(ss->stop_ev, 0) != WAIT_OBJECT_0) {
            uint32_t read = 0;
            if (!wp_pipe_read_msg(pipe, buf, sizeof(buf), ss->stop_ev, INFINITE, &read, &err) || read == 0) {
                WP_LOG_WARN("service", "pipe read ended (Win32 error %u); reconnecting", err);
                break;
            }
            if (buf[0] == WP_MSG_UPDATE_INFO && read >= 3) {
                wp_update_info_t info;
                memset(&info, 0, sizeof(info));
                info.status = (wp_update_status_t)buf[1];
                info.auto_update = (buf[2] & WP_UPD_FLAG_AUTO_UPDATE) != 0;
                info.checked = (buf[2] & WP_UPD_FLAG_CHECK_FINISHED) != 0;
                size_t pos = 3;
                extract_nul_field(buf, read, &pos, info.installed, sizeof(info.installed));
                extract_nul_field(buf, read, &pos, info.available, sizeof(info.available));
                extract_nul_field(buf, read, &pos, info.notes_url, sizeof(info.notes_url));
                extract_nul_field(buf, read, &pos, info.error, sizeof(info.error));

                bool fire = false;
                wp_service_status_callbacks_t cbs = {0};
                EnterCriticalSection(&ss->lock);
                if (!update_info_eq(&ss->update, &info)) {
                    ss->update = info;
                    cbs = ss->cbs;
                    fire = true;
                }
                LeaveCriticalSection(&ss->lock);
                if (fire && cbs.on_update_changed) {
                    WP_LOG_INFO("service", "update: status=%d auto=%d checked=%d avail=%s err=%s",
                                (int)info.status, info.auto_update ? 1 : 0, info.checked ? 1 : 0,
                                info.available, info.error);
                    cbs.on_update_changed(cbs.ctx, &info);
                }
                continue;
            }
            if (buf[0] != WP_MSG_STATUS || read < 2 || buf[1] > (uint8_t)WP_APP_SVC_UPDATING) {
                WP_LOG_WARN("service", "unknown message 0x%02X (%u bytes), ignored",
                            (unsigned)buf[0], read);
                continue;
            }
            char detail[256];
            size_t dlen = (size_t)(read - 2);
            if (dlen >= sizeof(detail)) dlen = sizeof(detail) - 1;
            if (dlen > 0) memcpy(detail, buf + 2, dlen);
            detail[dlen] = '\0';

            EnterCriticalSection(&ss->lock);
            ss->failures = 0;
            LeaveCriticalSection(&ss->lock);
            set_state_and_notify(ss, (wp_app_service_state_t)buf[1], detail);
        }

        DWORD delay_ms = 0;
        EnterCriticalSection(&ss->lock);
        if (ss->pipe == pipe) {
            ss->pipe = INVALID_HANDLE_VALUE;
        }
        if (!ss->disposed) {
            delay_ms = 1000u << ss->failures;
            if (ss->failures < MAX_BACKOFF_SHIFT) ss->failures++;
        }
        LeaveCriticalSection(&ss->lock);
        CloseHandle(pipe);

        if (delay_ms > 0) {
            WP_LOG_INFO("service", "reconnect in %lu ms", (unsigned long)delay_ms);
            if (WaitForSingleObject(ss->stop_ev, delay_ms) == WAIT_OBJECT_0) break;
        }
    }
    return 0;
}

wp_service_status_t *wp_svc_status_create(const wp_service_status_callbacks_t *cbs) {
    wp_service_status_t *ss = (wp_service_status_t *)calloc(1, sizeof(*ss));
    if (!ss) return NULL;
    InitializeCriticalSection(&ss->lock);
    ss->stop_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    ss->pipe = INVALID_HANDLE_VALUE;
    ss->update.auto_update = true;
    ss->state = WP_APP_SVC_NOT_RUNNING;
    if (cbs) ss->cbs = *cbs;
    return ss;
}

void wp_svc_status_start(wp_service_status_t *ss) {
    if (!ss) return;
    EnterCriticalSection(&ss->lock);
    if (!ss->thread && !ss->disposed) {
        uintptr_t th = _beginthreadex(NULL, 0, status_thread_proc, ss, 0, NULL);
        if (th != 0) ss->thread = (HANDLE)th;
    }
    LeaveCriticalSection(&ss->lock);
}

void wp_svc_status_destroy(wp_service_status_t *ss) {
    if (!ss) return;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    HANDLE thread = NULL;
    EnterCriticalSection(&ss->lock);
    ss->disposed = true;
    if (ss->stop_ev) SetEvent(ss->stop_ev);
    pipe = ss->pipe;
    thread = ss->thread;
    ss->thread = NULL;
    LeaveCriticalSection(&ss->lock);

    if (pipe != INVALID_HANDLE_VALUE) {
        CancelIoEx(pipe, NULL);
    }
    if (thread) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
    if (ss->pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(ss->pipe);
        ss->pipe = INVALID_HANDLE_VALUE;
    }
    if (ss->stop_ev) CloseHandle(ss->stop_ev);
    DeleteCriticalSection(&ss->lock);
    free(ss);
}

void wp_svc_status_retry(wp_service_status_t *ss) {
    if (!ss) return;
    uint8_t msg = WP_MSG_RETRY;
    EnterCriticalSection(&ss->lock);
    send_locked(ss, &msg, 1, "retry adapter takeover");
    LeaveCriticalSection(&ss->lock);
}

void wp_svc_status_set_auto_update(wp_service_status_t *ss, bool on) {
    if (!ss) return;
    uint8_t msg[2] = { WP_MSG_SET_AUTO_UPDATE, on ? 1u : 0u };
    EnterCriticalSection(&ss->lock);
    send_locked(ss, msg, sizeof(msg), "auto-update");
    LeaveCriticalSection(&ss->lock);
}

void wp_svc_status_check_update(wp_service_status_t *ss) {
    if (!ss) return;
    uint8_t msg = WP_MSG_CHECK_UPDATE;
    EnterCriticalSection(&ss->lock);
    send_locked(ss, &msg, 1, "check for updates");
    LeaveCriticalSection(&ss->lock);
}

void wp_svc_status_update_now(wp_service_status_t *ss) {
    if (!ss) return;
    uint8_t msg = WP_MSG_UPDATE_NOW;
    EnterCriticalSection(&ss->lock);
    send_locked(ss, &msg, 1, "update now");
    LeaveCriticalSection(&ss->lock);
}

void wp_svc_status_set_hd_voice(wp_service_status_t *ss, uint64_t address, bool on) {
    if (!ss) return;
    EnterCriticalSection(&ss->lock);
    bool found = false;
    for (size_t i = 0; i < ss->hd_count; i++) {
        if (ss->hd_voice[i].address == address) {
            ss->hd_voice[i].on = on;
            found = true;
            break;
        }
    }
    if (!found && ss->hd_count < MAX_HD_ENTRIES) {
        ss->hd_voice[ss->hd_count].address = address;
        ss->hd_voice[ss->hd_count].on = on;
        ss->hd_count++;
    }
    send_hd_locked(ss, address, on);
    LeaveCriticalSection(&ss->lock);
}

wp_app_service_state_t wp_svc_status_get_state(wp_service_status_t *ss, char *out_detail, size_t cap) {
    if (!ss) {
        if (out_detail && cap > 0) out_detail[0] = '\0';
        return WP_APP_SVC_NOT_RUNNING;
    }
    EnterCriticalSection(&ss->lock);
    wp_app_service_state_t st = ss->state;
    if (out_detail && cap > 0) {
        strncpy_s(out_detail, cap, ss->detail, _TRUNCATE);
    }
    LeaveCriticalSection(&ss->lock);
    return st;
}

void wp_svc_status_get_update(wp_service_status_t *ss, wp_update_info_t *out_info) {
    if (!out_info) return;
    memset(out_info, 0, sizeof(*out_info));
    if (!ss) return;
    EnterCriticalSection(&ss->lock);
    *out_info = ss->update;
    LeaveCriticalSection(&ss->lock);
}
