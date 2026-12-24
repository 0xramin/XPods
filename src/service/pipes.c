#include "common/win32_sync.h"
#include "common/log.h"
#include "service/pipes.h"
#include <sddl.h>
#include <process.h>

#define WP_PIPE_SDDL_W L"D:(D;;GA;;;NU)(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00100183;;;IU)"
#define WP_MAX_STATUS_CLIENTS 64
#define WP_MAX_TRACKED_CLIENTS 64

struct wp_pipe_servers {
    wp_pipe_host_t host;
    HANDLE stop_event;
    volatile LONG stopping;

    HANDLE aap_thread;
    HANDLE mic_thread;
    HANDLE status_thread;

    SRWLOCK clients_lock;
    HANDLE client_pipes[WP_MAX_TRACKED_CLIENTS];
    volatile LONG active_clients;
    HANDLE clients_done_ev;

    SRWLOCK mic_lock;
    HANDLE mic_client;

    SRWLOCK status_lock;
    HANDLE status_clients[WP_MAX_STATUS_CLIENTS];
    size_t status_count;
};

static bool client_enter(wp_pipe_servers_t *ps, HANDLE pipe) {
    if (!ps || InterlockedCompareExchange(&ps->stopping, 0, 0) != 0) return false;
    if (InterlockedIncrement(&ps->active_clients) == 1 && ps->clients_done_ev) {
        ResetEvent(ps->clients_done_ev);
    }
    if (InterlockedCompareExchange(&ps->stopping, 0, 0) != 0) {
        if (InterlockedDecrement(&ps->active_clients) == 0 && ps->clients_done_ev) {
            SetEvent(ps->clients_done_ev);
        }
        return false;
    }
    AcquireSRWLockExclusive(&ps->clients_lock);
    for (size_t i = 0; i < WP_MAX_TRACKED_CLIENTS; i++) {
        if (ps->client_pipes[i] == INVALID_HANDLE_VALUE) {
            ps->client_pipes[i] = pipe;
            break;
        }
    }
    ReleaseSRWLockExclusive(&ps->clients_lock);
    return true;
}

static void client_leave(wp_pipe_servers_t *ps, HANDLE pipe) {
    if (!ps) return;
    AcquireSRWLockExclusive(&ps->clients_lock);
    for (size_t i = 0; i < WP_MAX_TRACKED_CLIENTS; i++) {
        if (ps->client_pipes[i] == pipe) {
            ps->client_pipes[i] = INVALID_HANDLE_VALUE;
            break;
        }
    }
    ReleaseSRWLockExclusive(&ps->clients_lock);
    if (InterlockedDecrement(&ps->active_clients) == 0 && ps->clients_done_ev) {
        SetEvent(ps->clients_done_ev);
    }
}

static bool token_is_admin_or_system(HANDLE tok) {
    WELL_KNOWN_SID_TYPE types[2] = { WinBuiltinAdministratorsSid, WinLocalSystemSid };
    for (int i = 0; i < 2; i++) {
        BYTE sid_buf[SECURITY_MAX_SID_SIZE];
        DWORD sid_sz = sizeof(sid_buf);
        if (CreateWellKnownSid(types[i], NULL, sid_buf, &sid_sz)) {
            BOOL member = FALSE;
            if (CheckTokenMembership(tok, sid_buf, &member) && member) {
                return true;
            }
        }
    }
    return false;
}

static bool authorize_pipe_client(HANDLE pipe, const char *name) {
    ULONG client_sid = 0xFFFFFFFFu;
    DWORD active_sid = WTSGetActiveConsoleSessionId();
    if (GetNamedPipeClientSessionId(pipe, &client_sid) &&
        active_sid != 0xFFFFFFFFu && client_sid == active_sid) {
        return true;
    }

    bool allowed = false;
    if (ImpersonateNamedPipeClient(pipe)) {
        HANDLE tok = NULL;
        if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &tok)) {
            RevertToSelf();
            allowed = token_is_admin_or_system(tok);
            CloseHandle(tok);
        } else {
            RevertToSelf();
        }
    }
    if (!allowed) {
        WP_LOG_WARN("pipe", "%s: rejected client from session %lu (active console %lu)",
                    name, (unsigned long)client_sid, (unsigned long)active_sid);
    }
    return allowed;
}

static HANDLE create_pipe_instance(const wchar_t *pipe_path, DWORD max_instances, DWORD out_buf,
                                   bool first_instance, DWORD *out_err) {
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(WP_PIPE_SDDL_W, SDDL_REVISION_1, &sd, NULL)) {
        if (out_err) *out_err = GetLastError();
        return INVALID_HANDLE_VALUE;
    }
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;

    DWORD open_mode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
    if (first_instance) open_mode |= FILE_FLAG_FIRST_PIPE_INSTANCE;

    HANDLE h = CreateNamedPipeW(
        pipe_path,
        open_mode,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        max_instances,
        out_buf,
        (1u << 17),
        0,
        &sa);
    DWORD err = GetLastError();
    LocalFree(sd);
    if (out_err) *out_err = err;
    return h;
}

/* Overlapped wait for a client connection; returns true if connected, false on stop/error. */
static bool wait_for_client(HANDLE pipe, HANDLE stop_event) {
    OVERLAPPED ov;
    ZeroMemory(&ov, sizeof(ov));
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return false;

    BOOL ok = ConnectNamedPipe(pipe, &ov);
    DWORD err = GetLastError();
    bool connected = false;

    if (ok || err == ERROR_PIPE_CONNECTED) {
        connected = true;
    } else if (err == ERROR_IO_PENDING) {
        HANDLE waits[2] = { ov.hEvent, stop_event };
        DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (wr == WAIT_OBJECT_0) {
            DWORD dummy = 0;
            connected = (GetOverlappedResult(pipe, &ov, &dummy, FALSE) != FALSE);
        } else {
            CancelIoEx(pipe, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(pipe, &ov, &dummy, TRUE);
        }
    }

    CloseHandle(ov.hEvent);
    return connected;
}

/* Overlapped read of one complete message. Returns >0 bytes, 0 on disconnect/stop, -1 on error/overflow. */
static int read_message_ov(HANDLE pipe, uint8_t *buf, size_t cap, HANDLE stop_event, DWORD timeout_ms) {
    OVERLAPPED ov;
    ZeroMemory(&ov, sizeof(ov));
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return -1;

    size_t total = 0;
    int result = -1;
    uint64_t deadline = (timeout_ms == INFINITE) ? 0 : (wp_now_ms() + timeout_ms);

    for (;;) {
        if (total >= cap) {
            result = -1;
            break;
        }
        ResetEvent(ov.hEvent);
        DWORD nread = 0;
        DWORD want = (DWORD)(cap - total);
        BOOL ok = ReadFile(pipe, buf + total, want, &nread, &ov);
        DWORD err = ok ? ERROR_SUCCESS : GetLastError();

        if (err == ERROR_IO_PENDING) {
            DWORD wait_ms = INFINITE;
            if (timeout_ms != INFINITE) {
                uint64_t now = wp_now_ms();
                if (now >= deadline) {
                    CancelIoEx(pipe, &ov);
                    DWORD dummy = 0;
                    GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                    result = 0;
                    break;
                }
                wait_ms = (DWORD)(deadline - now);
            }
            HANDLE waits[2] = { ov.hEvent, stop_event };
            DWORD wr = WaitForMultipleObjects(2, waits, FALSE, wait_ms);
            if (wr == WAIT_OBJECT_0) {
                ok = GetOverlappedResult(pipe, &ov, &nread, FALSE);
                err = ok ? ERROR_SUCCESS : GetLastError();
            } else {
                CancelIoEx(pipe, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                result = 0;
                break;
            }
        }

        if (err == ERROR_SUCCESS) {
            if (nread == 0) {
                result = 0;
                break;
            }
            total += nread;
            result = (int)total;
            break;
        } else if (err == ERROR_MORE_DATA) {
            total += nread;
            continue;
        } else {
            result = 0;
            break;
        }
    }

    CloseHandle(ov.hEvent);
    return result;
}

/* Overlapped write of one message. */
static bool write_message_ov(HANDLE pipe, const uint8_t *data, size_t len, DWORD timeout_ms) {
    OVERLAPPED ov;
    ZeroMemory(&ov, sizeof(ov));
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return false;

    DWORD written = 0;
    BOOL ok = WriteFile(pipe, data, (DWORD)len, &written, &ov);
    DWORD err = ok ? ERROR_SUCCESS : GetLastError();
    bool res = false;

    if (err == ERROR_SUCCESS) {
        res = (written == (DWORD)len);
    } else if (err == ERROR_IO_PENDING) {
        DWORD wr = WaitForSingleObject(ov.hEvent, timeout_ms);
        if (wr == WAIT_OBJECT_0) {
            res = (GetOverlappedResult(pipe, &ov, &written, FALSE) && written == (DWORD)len);
        } else {
            CancelIoEx(pipe, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(pipe, &ov, &dummy, TRUE);
        }
    }

    CloseHandle(ov.hEvent);
    return res;
}

/* ---- AAP Pipe Server ---- */

typedef struct aap_client_ctx {
    wp_pipe_servers_t *ps;
    HANDLE pipe;
} aap_client_ctx_t;

typedef struct aap_writer_ctx {
    wp_pipe_servers_t *ps;
    HANDLE pipe;
    void *ch;
} aap_writer_ctx_t;

static unsigned __stdcall aap_writer_thread(void *arg) {
    aap_writer_ctx_t *wc = (aap_writer_ctx_t *)arg;
    wp_pipe_servers_t *ps = wc->ps;
    HANDLE pipe = wc->pipe;
    void *ch = wc->ch;

    for (;;) {
        size_t len = 0;
        uint8_t *msg = ps->host.aap_next_msg(ps->host.hci, ch, &len);
        if (!msg) break;
        bool ok = write_message_ov(pipe, msg, len, 10000);
        ps->host.aap_msg_sent(ps->host.hci, ch, msg, len);
        if (!ok) break;
    }

    if (ps->host.aap_release) ps->host.aap_release(ps->host.hci, ch);
    CloseHandle(pipe);
    free(wc);
    return 0;
}

static unsigned __stdcall aap_client_thread(void *arg) {
    aap_client_ctx_t *cc = (aap_client_ctx_t *)arg;
    wp_pipe_servers_t *ps = cc->ps;
    HANDLE pipe = cc->pipe;
    free(cc);

    uint8_t buf[WP_MAX_AAP_PACKET + 16];
    int n = read_message_ov(pipe, buf, sizeof(buf), ps->stop_event, 5000);
    if (n != 10 || buf[0] != 'A' || buf[1] != 'P') {
        WP_LOG_WARN("aap", "bad first message (%d bytes)", n);
        goto done;
    }

    uint64_t address = wp_get_u64_le(buf + 2);
    void *ch = NULL;
    int err = 0;
    if (ps->host.aap_open) {
        err = ps->host.aap_open(ps->host.hci, address, ps->stop_event, &ch);
    } else {
        err = (int)WP_ERR_NOT_CONNECTED;
    }

    uint8_t reply[5];
    reply[0] = WP_MSG_AAP_OPEN_RESULT;
    wp_put_u32_le(reply + 1, (uint32_t)err);
    if (!write_message_ov(pipe, reply, sizeof(reply), 5000)) {
        if (ch && ps->host.aap_close) ps->host.aap_close(ps->host.hci, ch);
        goto done;
    }

    if (!ch) goto done;

    aap_writer_ctx_t *wc = (aap_writer_ctx_t *)calloc(1, sizeof(*wc));
    if (!wc) {
        if (ps->host.aap_close) ps->host.aap_close(ps->host.hci, ch);
        goto done;
    }
    HANDLE writer_pipe = INVALID_HANDLE_VALUE;
    if (!DuplicateHandle(GetCurrentProcess(), pipe, GetCurrentProcess(), &writer_pipe, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        free(wc);
        if (ps->host.aap_close) ps->host.aap_close(ps->host.hci, ch);
        goto done;
    }
    wc->ps = ps;
    wc->pipe = writer_pipe;
    wc->ch = ch;
    if (ps->host.aap_add_ref) ps->host.aap_add_ref(ps->host.hci, ch);

    HANDLE wt = (HANDLE)_beginthreadex(NULL, 0, aap_writer_thread, wc, 0, NULL);
    if (wt) {
        SetThreadPriority(wt, THREAD_PRIORITY_HIGHEST);
    } else {
        if (ps->host.aap_release) ps->host.aap_release(ps->host.hci, ch);
        CloseHandle(writer_pipe);
        free(wc);
    }

    for (;;) {
        n = read_message_ov(pipe, buf, sizeof(buf), ps->stop_event, INFINITE);
        if (n <= 0 || (size_t)n > WP_MAX_AAP_PACKET) break;
        if (buf[0] == WP_MSG_VOICE_CONTROL || buf[0] == WP_MSG_VOICE_DOWNLINK || buf[0] == WP_MSG_VOICE_SILENCE) {
            if (ps->host.aap_voice_msg) ps->host.aap_voice_msg(ps->host.hci, ch, buf, (size_t)n);
        } else {
            if (ps->host.aap_send && !ps->host.aap_send(ps->host.hci, ch, buf, (size_t)n)) break;
        }
    }

    if (ps->host.aap_close) ps->host.aap_close(ps->host.hci, ch);
    if (wt) {
        WaitForSingleObject(wt, 5000);
        CloseHandle(wt);
    }
done:
    client_leave(ps, pipe);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    return 0;
}

static unsigned __stdcall aap_accept_thread(void *arg) {
    wp_pipe_servers_t *ps = (wp_pipe_servers_t *)arg;
    bool first = true;
    while (!InterlockedCompareExchange(&ps->stopping, 0, 0)) {
        DWORD err = 0;
        HANDLE pipe = create_pipe_instance(WP_PIPE_AAP_PATH_W, PIPE_UNLIMITED_INSTANCES, 4096, first, &err);
        if (pipe == INVALID_HANDLE_VALUE) {
            if (err == ERROR_ACCESS_DENIED) {
                WP_LOG_WARN("pipe", "XPods.Aap: pipe name taken; retrying");
                WaitForSingleObject(ps->stop_event, 5000);
            } else {
                WaitForSingleObject(ps->stop_event, 1000);
            }
            continue;
        }
        first = false;
        if (!wait_for_client(pipe, ps->stop_event)) {
            CloseHandle(pipe);
            continue;
        }
        if (!authorize_pipe_client(pipe, "XPods.Aap")) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }
        if (!client_enter(ps, pipe)) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }
        aap_client_ctx_t *cc = (aap_client_ctx_t *)malloc(sizeof(*cc));
        if (!cc) {
            client_leave(ps, pipe);
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }
        cc->ps = ps;
        cc->pipe = pipe;
        HANDLE t = (HANDLE)_beginthreadex(NULL, 0, aap_client_thread, cc, 0, NULL);
        if (t) CloseHandle(t);
        else { free(cc); client_leave(ps, pipe); DisconnectNamedPipe(pipe); CloseHandle(pipe); }
    }
    return 0;
}

/* ---- Mic Pipe Server ---- */

static void send_mic_capture(HANDLE pipe, bool capturing) {
    uint8_t msg[2] = { WP_MSG_MIC_CAPTURE, capturing ? 1u : 0u };
    write_message_ov(pipe, msg, sizeof(msg), 1000);
}

void wp_pipe_servers_notify_capture(wp_pipe_servers_t *ps, bool capturing) {
    if (!ps) return;
    AcquireSRWLockShared(&ps->mic_lock);
    HANDLE c = ps->mic_client;
    if (c != INVALID_HANDLE_VALUE) {
        send_mic_capture(c, capturing);
    }
    ReleaseSRWLockShared(&ps->mic_lock);
}

static unsigned __stdcall mic_accept_thread(void *arg) {
    wp_pipe_servers_t *ps = (wp_pipe_servers_t *)arg;
    uint8_t *buf = (uint8_t *)malloc(WP_MAX_PIPE_MSG);
    if (!buf) return 0;

    bool first = true;
    while (!InterlockedCompareExchange(&ps->stopping, 0, 0)) {
        DWORD err = 0;
        HANDLE pipe = create_pipe_instance(WP_PIPE_MIC_PATH_W, 1, (1u << 17), first, &err);
        if (pipe == INVALID_HANDLE_VALUE) {
            if (err == ERROR_ACCESS_DENIED) {
                WP_LOG_WARN("pipe", "XPods.Mic: pipe name taken; retrying");
                WaitForSingleObject(ps->stop_event, 5000);
            } else {
                WaitForSingleObject(ps->stop_event, 1000);
            }
            continue;
        }
        first = false;
        if (!wait_for_client(pipe, ps->stop_event)) {
            CloseHandle(pipe);
            continue;
        }
        if (!authorize_pipe_client(pipe, "XPods.Mic")) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }

        AcquireSRWLockExclusive(&ps->mic_lock);
        ps->mic_client = pipe;
        bool cap = ps->host.mic_is_capturing ? ps->host.mic_is_capturing(ps->host.engine) : false;
        send_mic_capture(pipe, cap);
        ReleaseSRWLockExclusive(&ps->mic_lock);

        WP_LOG_INFO("mic", "app connected");
        for (;;) {
            int n = read_message_ov(pipe, buf, WP_MAX_PIPE_MSG, ps->stop_event, INFINITE);
            if (n <= 0) break;
            if (buf[0] == WP_MSG_MIC_PCM && n >= 9) {
                if (ps->host.mic_push) {
                    ps->host.mic_push(ps->host.engine, wp_get_i64_le(buf + 1), buf + 9, (size_t)(n - 9));
                }
            } else if (buf[0] == WP_MSG_MIC_DEVICE && n >= 10) {
                if (ps->host.mic_set_device) {
                    uint64_t addr = wp_get_u64_le(buf + 1);
                    uint8_t flags = buf[9];
                    size_t name_len = (size_t)(n - 10);
                    char name[512];
                    if (name_len >= sizeof(name)) name_len = sizeof(name) - 1;
                    memcpy(name, buf + 10, name_len);
                    name[name_len] = '\0';
                    ps->host.mic_set_device(ps->host.engine, addr, name,
                                            (flags & WP_MIC_FLAG_NAME_REPORTED) != 0,
                                            (flags & WP_MIC_FLAG_HD_VOICE) != 0);
                }
            }
        }

        AcquireSRWLockExclusive(&ps->mic_lock);
        if (ps->mic_client == pipe) ps->mic_client = INVALID_HANDLE_VALUE;
        ReleaseSRWLockExclusive(&ps->mic_lock);

        WP_LOG_INFO("mic", "app disconnected");
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }

    free(buf);
    return 0;
}

/* ---- Status Pipe Server ---- */

static size_t build_status_msg(wp_service_state_t state, const char *detail, uint8_t *out, size_t cap) {
    size_t dlen = detail ? strlen(detail) : 0;
    if (2 + dlen > cap) dlen = cap - 2;
    out[0] = WP_MSG_STATUS;
    out[1] = (uint8_t)state;
    if (dlen > 0) memcpy(out + 2, detail, dlen);
    return 2 + dlen;
}

static size_t build_update_msg(const wp_updater_state_t *us, uint8_t *out, size_t cap) {
    uint8_t flags = (uint8_t)((us->auto_update ? WP_UPD_FLAG_AUTO_UPDATE : 0u) |
                              (us->checked ? WP_UPD_FLAG_CHECK_FINISHED : 0u));
    out[0] = WP_MSG_UPDATE_INFO;
    out[1] = (uint8_t)us->status;
    out[2] = flags;
    size_t pos = 3;
    const char *fields[4] = { us->current, us->available, us->notes_url, us->error };
    for (int i = 0; i < 4; i++) {
        size_t fl = strlen(fields[i]);
        if (pos + fl + 1 > cap) break;
        memcpy(out + pos, fields[i], fl);
        pos += fl;
        if (i < 3) out[pos++] = '\0';
    }
    return pos;
}

static void broadcast_raw(wp_pipe_servers_t *ps, const uint8_t *msg, size_t len) {
    AcquireSRWLockShared(&ps->status_lock);
    for (size_t i = 0; i < ps->status_count; i++) {
        write_message_ov(ps->status_clients[i], msg, len, 1000);
    }
    ReleaseSRWLockShared(&ps->status_lock);
}

void wp_pipe_servers_broadcast_status(wp_pipe_servers_t *ps, wp_service_state_t state, const char *detail) {
    if (!ps) return;
    uint8_t msg[512];
    size_t len = build_status_msg(state, detail, msg, sizeof(msg));
    broadcast_raw(ps, msg, len);
}

void wp_pipe_servers_broadcast_update(wp_pipe_servers_t *ps) {
    if (!ps) return;
    wp_updater_state_t us;
    ZeroMemory(&us, sizeof(us));
    if (ps->host.get_updater_state) {
        ps->host.get_updater_state(ps->host.engine, &us);
    } else {
        strncpy_s(us.current, sizeof(us.current), XPODS_VERSION, _TRUNCATE);
        us.auto_update = wp_updater_get_auto();
    }
    uint8_t msg[1024];
    size_t len = build_update_msg(&us, msg, sizeof(msg));
    broadcast_raw(ps, msg, len);
}

typedef struct status_client_ctx {
    wp_pipe_servers_t *ps;
    HANDLE pipe;
} status_client_ctx_t;

static unsigned __stdcall status_client_thread(void *arg) {
    status_client_ctx_t *sc = (status_client_ctx_t *)arg;
    wp_pipe_servers_t *ps = sc->ps;
    HANDLE pipe = sc->pipe;
    free(sc);

    AcquireSRWLockExclusive(&ps->status_lock);
    if (ps->status_count < WP_MAX_STATUS_CLIENTS) {
        ps->status_clients[ps->status_count++] = pipe;
    }
    wp_service_state_t st = WP_SVC_STARTING;
    char detail[256] = {0};
    if (ps->host.get_service_state) {
        ps->host.get_service_state(ps->host.engine, &st, detail, sizeof(detail));
    }
    uint8_t smsg[512];
    size_t slen = build_status_msg(st, detail, smsg, sizeof(smsg));
    write_message_ov(pipe, smsg, slen, 1000);

    wp_updater_state_t us;
    ZeroMemory(&us, sizeof(us));
    if (ps->host.get_updater_state) {
        ps->host.get_updater_state(ps->host.engine, &us);
    }
    uint8_t umsg[1024];
    size_t ulen = build_update_msg(&us, umsg, sizeof(umsg));
    write_message_ov(pipe, umsg, ulen, 1000);
    ReleaseSRWLockExclusive(&ps->status_lock);

    uint8_t buf[64];
    for (;;) {
        int n = read_message_ov(pipe, buf, sizeof(buf), ps->stop_event, INFINITE);
        if (n <= 0) break;
        switch (buf[0]) {
        case WP_MSG_RETRY:
            if (ps->host.on_retry) ps->host.on_retry(ps->host.engine);
            break;
        case WP_MSG_SET_AUTO_UPDATE:
            if (n >= 2 && ps->host.on_set_auto_update) {
                ps->host.on_set_auto_update(ps->host.engine, buf[1] != 0);
            }
            break;
        case WP_MSG_CHECK_UPDATE:
            if (ps->host.on_check_update) ps->host.on_check_update(ps->host.engine);
            break;
        case WP_MSG_UPDATE_NOW:
            if (ps->host.on_update_now) ps->host.on_update_now(ps->host.engine);
            break;
        case WP_MSG_APP_STARTED:
            if (ps->host.on_app_started) ps->host.on_app_started(ps->host.engine);
            break;
        case WP_MSG_SET_HD_VOICE:
            if (n >= 10 && ps->host.on_set_hd_voice) {
                ps->host.on_set_hd_voice(ps->host.engine, wp_get_u64_le(buf + 1), buf[9] != 0);
            }
            break;
        default:
            break;
        }
    }

    AcquireSRWLockExclusive(&ps->status_lock);
    for (size_t i = 0; i < ps->status_count; i++) {
        if (ps->status_clients[i] == pipe) {
            ps->status_clients[i] = ps->status_clients[--ps->status_count];
            break;
        }
    }
    ReleaseSRWLockExclusive(&ps->status_lock);

    client_leave(ps, pipe);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    return 0;
}

static unsigned __stdcall status_accept_thread(void *arg) {
    wp_pipe_servers_t *ps = (wp_pipe_servers_t *)arg;
    bool first = true;
    while (!InterlockedCompareExchange(&ps->stopping, 0, 0)) {
        DWORD err = 0;
        HANDLE pipe = create_pipe_instance(WP_PIPE_STATUS_PATH_W, PIPE_UNLIMITED_INSTANCES, (1u << 17), first, &err);
        if (pipe == INVALID_HANDLE_VALUE) {
            if (err == ERROR_ACCESS_DENIED) {
                WP_LOG_WARN("pipe", "XPods.Service: pipe name taken; retrying");
                WaitForSingleObject(ps->stop_event, 5000);
            } else {
                WaitForSingleObject(ps->stop_event, 1000);
            }
            continue;
        }
        first = false;
        if (!wait_for_client(pipe, ps->stop_event)) {
            CloseHandle(pipe);
            continue;
        }
        if (!authorize_pipe_client(pipe, "XPods.Service")) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }
        if (!client_enter(ps, pipe)) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }
        status_client_ctx_t *sc = (status_client_ctx_t *)malloc(sizeof(*sc));
        if (!sc) {
            client_leave(ps, pipe);
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            continue;
        }
        sc->ps = ps;
        sc->pipe = pipe;
        HANDLE t = (HANDLE)_beginthreadex(NULL, 0, status_client_thread, sc, 0, NULL);
        if (t) CloseHandle(t);
        else { free(sc); client_leave(ps, pipe); DisconnectNamedPipe(pipe); CloseHandle(pipe); }
    }
    return 0;
}

wp_pipe_servers_t *wp_pipe_servers_start(const wp_pipe_host_t *host) {
    wp_pipe_servers_t *ps = (wp_pipe_servers_t *)calloc(1, sizeof(*ps));
    if (!ps) return NULL;
    if (host) ps->host = *host;
    ps->stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    InitializeSRWLock(&ps->clients_lock);
    for (size_t i = 0; i < WP_MAX_TRACKED_CLIENTS; i++) ps->client_pipes[i] = INVALID_HANDLE_VALUE;
    ps->clients_done_ev = CreateEventW(NULL, TRUE, TRUE, NULL);
    InitializeSRWLock(&ps->mic_lock);
    ps->mic_client = INVALID_HANDLE_VALUE;
    InitializeSRWLock(&ps->status_lock);

    ps->aap_thread = (HANDLE)_beginthreadex(NULL, 0, aap_accept_thread, ps, 0, NULL);
    ps->mic_thread = (HANDLE)_beginthreadex(NULL, 0, mic_accept_thread, ps, 0, NULL);
    ps->status_thread = (HANDLE)_beginthreadex(NULL, 0, status_accept_thread, ps, 0, NULL);
    return ps;
}

void wp_pipe_servers_stop(wp_pipe_servers_t *ps) {
    if (!ps) return;
    InterlockedExchange(&ps->stopping, 1);
    if (ps->stop_event) SetEvent(ps->stop_event);

    HANDLE threads[3] = { ps->aap_thread, ps->mic_thread, ps->status_thread };
    for (int i = 0; i < 3; i++) {
        if (threads[i]) {
            WaitForSingleObject(threads[i], 5000);
            CloseHandle(threads[i]);
        }
    }

    AcquireSRWLockShared(&ps->clients_lock);
    for (size_t i = 0; i < WP_MAX_TRACKED_CLIENTS; i++) {
        if (ps->client_pipes[i] != INVALID_HANDLE_VALUE) {
            CancelIoEx(ps->client_pipes[i], NULL);
        }
    }
    ReleaseSRWLockShared(&ps->clients_lock);

    if (ps->clients_done_ev) {
        WaitForSingleObject(ps->clients_done_ev, 5000);
        CloseHandle(ps->clients_done_ev);
    }
    if (ps->stop_event) CloseHandle(ps->stop_event);
    free(ps);
}
