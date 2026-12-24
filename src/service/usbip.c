#include "common/win32_sync.h"
#include "common/log.h"
#include "service/usbip.h"
#include <iphlpapi.h>
#include <process.h>

const uint8_t WP_USBIP_ENGLISH_LANGS[4] = { 4u, 0x03u, 0x09u, 0x04u };

size_t wp_usbip_string_desc(const char *s, uint8_t *out, size_t cap) {
    if (!out || cap < 2u) return 0;
    wchar_t wbuf[128];
    int n = wp_utf8_to_wide(s ? s : "", wbuf, (int)WP_ARRAY_LEN(wbuf));
    size_t bytes = (size_t)n * 2u;
    if (2u + bytes > cap) bytes = (cap - 2u) & ~(size_t)1u;
    if (2u + bytes > 254u) bytes = 252u;
    out[0] = (uint8_t)(2u + bytes);
    out[1] = 0x03u;
    if (bytes > 0) memcpy(out + 2, wbuf, bytes);
    return 2u + bytes;
}

int wp_usbip_errno(int win32_err) {
    switch (win32_err) {
    case 995: return WP_USBIP_ECONNRESET;
    case 31:  return WP_USBIP_EPIPE;
    case 121: return WP_USBIP_ETIMEDOUT;
    default:  return WP_USBIP_EPROTO;
    }
}

void wp_usbip_device_info(const char *bus_id, const uint8_t device[18],
                          const uint8_t *config, size_t cfg_len, uint32_t speed, uint8_t b[312]) {
    ZeroMemory(b, 312);
    snprintf((char *)b, 256, "/sys/devices/platform/xpods/%s", bus_id);
    strncpy_s((char *)(b + 256), 32, bus_id, _TRUNCATE);
    wp_usbip_p32(b, 288, 1u);
    wp_usbip_p32(b, 292, 1u);
    wp_usbip_p32(b, 296, speed);
    b[300] = device[9];
    b[301] = device[8];
    b[302] = device[11];
    b[303] = device[10];
    b[304] = device[13];
    b[305] = device[12];
    b[306] = device[4];
    b[307] = device[5];
    b[308] = device[6];
    b[309] = (cfg_len >= 6u) ? config[5] : 1u;
    b[310] = device[17];
    b[311] = (cfg_len >= 5u) ? config[4] : 1u;
}

uint8_t *wp_usbip_ret(uint32_t seq, int status, uint32_t actual, const uint8_t *data, size_t len, size_t *out_len) {
    size_t total = 48u + len;
    uint8_t *b = (uint8_t *)calloc(1, total);
    if (!b) return NULL;
    wp_usbip_p32(b, 0, WP_USBIP_RET_SUBMIT);
    wp_usbip_p32(b, 4, seq);
    wp_usbip_p32(b, 20, (uint32_t)status);
    wp_usbip_p32(b, 24, actual);
    wp_usbip_p32(b, 32, WP_USBIP_NO_ISO);
    if (len > 0 && data) memcpy(b + 48, data, len);
    if (out_len) *out_len = total;
    return b;
}

void wp_usbip_ret_unlink(uint32_t seq, int status, uint8_t b[48]) {
    ZeroMemory(b, 48);
    wp_usbip_p32(b, 0, WP_USBIP_RET_UNLINK);
    wp_usbip_p32(b, 4, seq);
    wp_usbip_p32(b, 20, (uint32_t)status);
}

uint8_t *wp_usbip_ret_iso(uint32_t seq, int status, uint32_t start_frame,
                          const uint8_t *cmd_desc, int packets, bool is_in,
                          const wp_iso_result_t *r, size_t *out_len) {
    size_t desc_len = (size_t)packets * 16u;
    size_t payload_cap = (r && is_in) ? r->data_len : 0u;
    uint8_t *b = (uint8_t *)calloc(1, 48u + payload_cap + desc_len);
    if (!b) return NULL;

    uint8_t *desc = (uint8_t *)malloc(desc_len);
    if (!desc) { free(b); return NULL; }

    size_t data_len = 0;
    uint32_t total = 0;
    uint32_t errors = 0;
    int next = 0;

    for (int i = 0; i < packets; i++) {
        uint32_t offset = wp_usbip_u32(cmd_desc, (size_t)(16 * i));
        uint32_t length = wp_usbip_u32(cmd_desc, (size_t)(16 * i + 4));
        uint32_t actual = 0;
        int pstatus = WP_USBIP_EXDEV;

        if (r && is_in) {
            pstatus = 0;
            while (next < packets && r->actual[next] <= 0 && r->status[next] == 0) {
                next++;
            }
            if (next < packets) {
                int raw = r->actual[next];
                if (raw < 0) raw = 0;
                if ((uint32_t)raw > length) raw = (int)length;
                actual = (uint32_t)raw;
                pstatus = (r->status[next] == 0) ? 0 : WP_USBIP_EXDEV;
                if (actual > 0 && r->data && data_len + actual <= payload_cap) {
                    memcpy(b + 48u + data_len, r->data + r->offsets[next], actual);
                    data_len += actual;
                }
                next++;
            }
        } else if (r) {
            int raw = r->actual[i];
            if (raw < 0) raw = 0;
            if ((uint32_t)raw > length) raw = (int)length;
            actual = (uint32_t)raw;
            pstatus = (r->status[i] == 0) ? 0 : WP_USBIP_EXDEV;
        }

        if (pstatus != 0) errors++;
        total += actual;
        wp_usbip_p32(desc, (size_t)(16 * i), offset);
        wp_usbip_p32(desc, (size_t)(16 * i + 4), length);
        wp_usbip_p32(desc, (size_t)(16 * i + 8), actual);
        wp_usbip_p32(desc, (size_t)(16 * i + 12), (uint32_t)pstatus);
    }

    wp_usbip_p32(b, 0, WP_USBIP_RET_SUBMIT);
    wp_usbip_p32(b, 4, seq);
    wp_usbip_p32(b, 20, (uint32_t)status);
    wp_usbip_p32(b, 24, total);
    wp_usbip_p32(b, 28, start_frame);
    wp_usbip_p32(b, 32, (uint32_t)packets);
    wp_usbip_p32(b, 36, errors);
    memcpy(b + 48u + data_len, desc, desc_len);
    free(desc);
    if (out_len) *out_len = 48u + data_len + desc_len;
    return b;
}

bool wp_sock_read_exact(SOCKET s, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        int n = recv(s, (char *)(buf + got), (int)(len - got), 0);
        if (n <= 0) return false;
        got += (size_t)n;
    }
    return true;
}

bool wp_sock_write_all(SOCKET s, const uint8_t *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = send(s, (const char *)(buf + sent), (int)(len - sent), 0);
        if (n <= 0) return false;
        sent += (size_t)n;
    }
    return true;
}

/* ---- USB/IP Server ---- */

#define WP_MAX_ARMED 16
#define WP_SYSTEM_PID 4

typedef struct wp_armed {
    bool used;
    char bus_id[32];
    uint8_t info[312];
    DWORD usbip_pid;
    SOCKET client;
    HANDLE done_event;
} wp_armed_t;

struct wp_usbip_server {
    SOCKET listener;
    int port;
    volatile LONG stopping;
    volatile LONG active_hs;
    HANDLE hs_done_ev;
    HANDLE accept_thread;
    SRWLOCK lock;
    wp_armed_t armed[WP_MAX_ARMED];
};

static void get_usbip_exe(wchar_t out[MAX_PATH]) {
    wchar_t pf[MAX_PATH];
    if (GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH) == 0) {
        wcscpy_s(pf, MAX_PATH, L"C:\\Program Files");
    }
    swprintf(out, MAX_PATH, L"%s\\USBip\\usbip.exe", pf);
}

bool wp_usbip_client_installed(void) {
    wchar_t exe[MAX_PATH];
    get_usbip_exe(exe);
    DWORD attr = GetFileAttributesW(exe);
    return (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
}

static DWORD run_cmd_capture(const wchar_t *exe, wchar_t *cmd, DWORD timeout_ms, char *out_text, size_t out_cap) {
    if (out_text && out_cap > 0) out_text[0] = '\0';

    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE rd = NULL, wr = NULL;
    CreatePipe(&rd, &wr, &sa, 0);
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return (DWORD)-1;
    }

    size_t len = 0;
    char buf[512];
    DWORD nread = 0;
    while (WaitForSingleObject(pi.hProcess, 50) == WAIT_TIMEOUT) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            if (ReadFile(rd, buf, sizeof(buf) - 1, &nread, NULL) && nread > 0 && out_text && len + 1 < out_cap) {
                size_t copy = (nread < out_cap - 1 - len) ? nread : (out_cap - 1 - len);
                memcpy(out_text + len, buf, copy);
                len += copy;
                out_text[len] = '\0';
            }
        }
        if (timeout_ms != INFINITE) {
            if (timeout_ms <= 50) { TerminateProcess(pi.hProcess, 1); break; }
            timeout_ms -= 50;
        }
    }
    while (ReadFile(rd, buf, sizeof(buf) - 1, &nread, NULL) && nread > 0) {
        if (out_text && len + 1 < out_cap) {
            size_t copy = (nread < out_cap - 1 - len) ? nread : (out_cap - 1 - len);
            memcpy(out_text + len, buf, copy);
            len += copy;
            out_text[len] = '\0';
        }
    }
    DWORD code = (DWORD)-1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(rd);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code;
}

void wp_usbip_set_shutdown_task(bool enabled) {
    wchar_t sys[MAX_PATH], exe[MAX_PATH], cmd[512];
    GetSystemDirectoryW(sys, MAX_PATH);
    swprintf(exe, MAX_PATH, L"%s\\schtasks.exe", sys);
    swprintf(cmd, WP_ARRAY_LEN(cmd),
             L"\"%s\" /Change /TN \"\\USBip Detach All On Reboot Or Shutdown\" %s",
             exe, enabled ? L"/ENABLE" : L"/DISABLE");
    char out[256];
    DWORD code = run_cmd_capture(exe, cmd, 15000, out, sizeof(out));
    WP_LOG_INFO("usbip", "%s shutdown task: exit %lu", enabled ? "enable" : "disable", code);
}

void wp_usbip_detach(int port) {
    wchar_t exe[MAX_PATH], cmd[256];
    get_usbip_exe(exe);
    swprintf(cmd, WP_ARRAY_LEN(cmd), L"\"%s\" detach -p %d", exe, port);
    char out[256];
    DWORD code = run_cmd_capture(exe, cmd, 15000, out, sizeof(out));
    WP_LOG_INFO("usbip", "detach port %d: exit %lu %s", port, code, out);
}

void wp_usbip_stop_reconnect(wp_usbip_server_t *srv, const char *bus_id) {
    wchar_t exe[MAX_PATH], cmd[256];
    get_usbip_exe(exe);
    swprintf(cmd, WP_ARRAY_LEN(cmd), L"\"%s\" -t %d attach -r 127.0.0.1 -b %S --stop", exe, srv->port, bus_id);
    char out[256];
    DWORD code = run_cmd_capture(exe, cmd, 15000, out, sizeof(out));
    WP_LOG_INFO("usbip", "stop reconnect %s: exit %lu %s", bus_id, code, out);
}

static bool supports_low_latency(const wchar_t *exe) {
    DWORD dummy = 0;
    DWORD sz = GetFileVersionInfoSizeW(exe, &dummy);
    if (sz == 0) return false;
    void *data = malloc(sz);
    if (!data) return false;
    bool ok = false;
    if (GetFileVersionInfoW(exe, 0, sz, data)) {
        VS_FIXEDFILEINFO *ffi = NULL;
        UINT flen = 0;
        if (VerQueryValueW(data, L"\\", (LPVOID *)&ffi, &flen) && ffi) {
            uint64_t ver = ((uint64_t)ffi->dwFileVersionMS << 32) | ffi->dwFileVersionLS;
            uint64_t min_ver = ((uint64_t)((0u << 16) | 9u) << 32) | ((8u << 16) | 0u);
            ok = (ver >= min_ver);
        }
    }
    free(data);
    return ok;
}

static int peer_process(SOCKET client, int server_port) {
    struct sockaddr_in remote;
    int rlen = sizeof(remote);
    if (getpeername(client, (struct sockaddr *)&remote, &rlen) != 0) return -1;
    int rport = ntohs(remote.sin_port);

    DWORD sz = 0;
    GetExtendedTcpTable(NULL, &sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
    sz += 1024;
    MIB_TCPTABLE_OWNER_PID *tbl = (MIB_TCPTABLE_OWNER_PID *)malloc(sz);
    if (!tbl) return -1;
    int pid = -1;
    if (GetExtendedTcpTable(tbl, &sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0) == NO_ERROR) {
        for (DWORD i = 0; i < tbl->dwNumEntries; i++) {
            int lp = ntohs((u_short)(tbl->table[i].dwLocalPort & 0xFFFFu));
            int rp = ntohs((u_short)(tbl->table[i].dwRemotePort & 0xFFFFu));
            if (lp == rport && rp == server_port) {
                pid = (int)tbl->table[i].dwOwningPid;
                break;
            }
        }
    }
    free(tbl);
    return pid;
}

typedef struct hs_ctx {
    wp_usbip_server_t *srv;
    SOCKET client;
} hs_ctx_t;

static unsigned __stdcall handshake_thread(void *arg) {
    hs_ctx_t *hc = (hs_ctx_t *)arg;
    wp_usbip_server_t *srv = hc->srv;
    SOCKET client = hc->client;
    free(hc);

    BOOL nodelay = TRUE;
    setsockopt(client, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
    DWORD timeout = 10000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));

    uint8_t op[8], bus[32];
    if (!wp_sock_read_exact(client, op, 8) || wp_usbip_u16(op, 2) != 0x8003u || !wp_sock_read_exact(client, bus, 32)) {
        closesocket(client);
        return 0;
    }
    char bus_id[33];
    memcpy(bus_id, bus, 32);
    bus_id[32] = '\0';

    int peer = peer_process(client, srv->port);
    uint8_t info[312];
    bool accepted = false;
    HANDLE done_ev = NULL;
    int slot = -1;

    AcquireSRWLockExclusive(&srv->lock);
    for (int i = 0; i < WP_MAX_ARMED; i++) {
        if (srv->armed[i].used && strcmp(srv->armed[i].bus_id, bus_id) == 0) {
            if (peer == WP_SYSTEM_PID || (peer > 0 && (DWORD)peer == srv->armed[i].usbip_pid)) {
                memcpy(info, srv->armed[i].info, 312);
                srv->armed[i].client = client;
                done_ev = srv->armed[i].done_event;
                slot = i;
                accepted = true;
            }
            break;
        }
    }
    ReleaseSRWLockExclusive(&srv->lock);

    uint8_t reply[8] = { 0x01, 0x11, 0x00, 0x03, 0, 0, 0, accepted ? 0u : 1u };
    if (!wp_sock_write_all(client, reply, 8) || !accepted || !wp_sock_write_all(client, info, 312)) {
        if (accepted && slot >= 0) {
            AcquireSRWLockExclusive(&srv->lock);
            srv->armed[slot].client = INVALID_SOCKET;
            ReleaseSRWLockExclusive(&srv->lock);
        }
        WP_LOG_WARN("usbip", "refused import of %s (peer pid %d)", bus_id, peer);
        closesocket(client);
        if (InterlockedDecrement(&srv->active_hs) == 0 && srv->hs_done_ev) {
            SetEvent(srv->hs_done_ev);
        }
        return 0;
    }

    DWORD inf = 0;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, (const char *)&inf, sizeof(inf));
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, (const char *)&inf, sizeof(inf));
    if (accepted && slot >= 0) {
        AcquireSRWLockExclusive(&srv->lock);
        if (srv->armed[slot].client == client) {
            /* Keep ownership with caller. */
        }
        ReleaseSRWLockExclusive(&srv->lock);
    }
    WP_LOG_INFO("usbip", "import of %s accepted (peer pid %d)", bus_id, peer);
    if (done_ev) SetEvent(done_ev);
    if (InterlockedDecrement(&srv->active_hs) == 0 && srv->hs_done_ev) {
        SetEvent(srv->hs_done_ev);
    }
    return 0;
}

static unsigned __stdcall accept_thread(void *arg) {
    wp_usbip_server_t *srv = (wp_usbip_server_t *)arg;
    while (!InterlockedCompareExchange(&srv->stopping, 0, 0)) {
        SOCKET c = accept(srv->listener, NULL, NULL);
        if (c == INVALID_SOCKET) break;
        if (InterlockedCompareExchange(&srv->stopping, 0, 0) != 0) { closesocket(c); break; }
        hs_ctx_t *hc = (hs_ctx_t *)malloc(sizeof(*hc));
        if (!hc) { closesocket(c); continue; }
        hc->srv = srv;
        hc->client = c;
        if (InterlockedIncrement(&srv->active_hs) == 1 && srv->hs_done_ev) {
            ResetEvent(srv->hs_done_ev);
        }
        HANDLE t = (HANDLE)_beginthreadex(NULL, 0, handshake_thread, hc, 0, NULL);
        if (t) CloseHandle(t);
        else {
            free(hc);
            closesocket(c);
            if (InterlockedDecrement(&srv->active_hs) == 0 && srv->hs_done_ev) {
                SetEvent(srv->hs_done_ev);
            }
        }
    }
    return 0;
}

wp_usbip_server_t *wp_usbip_server_create(void) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) return NULL;

    struct sockaddr_in addr;
    ZeroMemory(&addr, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (bind(ls, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(ls, 8) != 0) {
        closesocket(ls);
        return NULL;
    }
    int alen = sizeof(addr);
    getsockname(ls, (struct sockaddr *)&addr, &alen);

    wp_usbip_server_t *srv = (wp_usbip_server_t *)calloc(1, sizeof(*srv));
    if (!srv) { closesocket(ls); return NULL; }
    srv->listener = ls;
    srv->port = ntohs(addr.sin_port);
    srv->hs_done_ev = CreateEventW(NULL, TRUE, TRUE, NULL);
    InitializeSRWLock(&srv->lock);
    for (int i = 0; i < WP_MAX_ARMED; i++) srv->armed[i].client = INVALID_SOCKET;

    WP_LOG_INFO("usbip", "listening on 127.0.0.1:%d", srv->port);
    srv->accept_thread = (HANDLE)_beginthreadex(NULL, 0, accept_thread, srv, 0, NULL);
    return srv;
}

void wp_usbip_server_destroy(wp_usbip_server_t *srv) {
    if (!srv) return;
    InterlockedExchange(&srv->stopping, 1);
    closesocket(srv->listener);
    if (srv->accept_thread) {
        WaitForSingleObject(srv->accept_thread, 3000);
        CloseHandle(srv->accept_thread);
    }
    if (srv->hs_done_ev) {
        WaitForSingleObject(srv->hs_done_ev, 3000);
        CloseHandle(srv->hs_done_ev);
    }
    free(srv);
}

int wp_usbip_server_port(const wp_usbip_server_t *srv) {
    return srv ? srv->port : 0;
}

SOCKET wp_usbip_attach(wp_usbip_server_t *srv, const char *bus_id, const uint8_t dev_info[312],
                       HANDLE stop_event, int *out_port) {
    if (out_port) *out_port = 0;
    HANDLE done_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    int slot = -1;

    AcquireSRWLockExclusive(&srv->lock);
    for (int i = 0; i < WP_MAX_ARMED; i++) {
        if (!srv->armed[i].used) {
            srv->armed[i].used = true;
            strncpy_s(srv->armed[i].bus_id, sizeof(srv->armed[i].bus_id), bus_id, _TRUNCATE);
            memcpy(srv->armed[i].info, dev_info, 312);
            srv->armed[i].usbip_pid = 0;
            srv->armed[i].client = INVALID_SOCKET;
            srv->armed[i].done_event = done_ev;
            slot = i;
            break;
        }
    }
    ReleaseSRWLockExclusive(&srv->lock);
    if (slot < 0) {
        CloseHandle(done_ev);
        return INVALID_SOCKET;
    }

    wchar_t exe[MAX_PATH], cmd[512];
    get_usbip_exe(exe);
    bool ll = supports_low_latency(exe);
    swprintf(cmd, WP_ARRAY_LEN(cmd),
             L"\"%s\" -t %d attach -r 127.0.0.1 -b %S --once%s",
             exe, srv->port, bus_id, ll ? L" --receive-mode low-latency" : L"");

    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE rd = NULL, wr = NULL;
    CreatePipe(&rd, &wr, &sa, 0);
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    SOCKET result = INVALID_SOCKET;
    char text[1024] = {0};
    size_t tlen = 0;

    if (ok) {
        AcquireSRWLockExclusive(&srv->lock);
        srv->armed[slot].usbip_pid = pi.dwProcessId;
        ReleaseSRWLockExclusive(&srv->lock);

        uint64_t deadline = wp_now_ms() + 30000u;
        for (;;) {
            if (stop_event && WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0) {
                TerminateProcess(pi.hProcess, 1);
                break;
            }
            if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) break;
            if (wp_now_ms() >= deadline) { TerminateProcess(pi.hProcess, 1); break; }
            DWORD avail = 0;
            if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
                DWORD n = 0;
                if (ReadFile(rd, text + tlen, (DWORD)(sizeof(text) - 1 - tlen), &n, NULL) && n > 0) {
                    tlen += n;
                    text[tlen] = '\0';
                }
            }
        }
        DWORD n = 0;
        while (tlen + 1 < sizeof(text) && ReadFile(rd, text + tlen, (DWORD)(sizeof(text) - 1 - tlen), &n, NULL) && n > 0) {
            tlen += n;
            text[tlen] = '\0';
        }
        DWORD code = (DWORD)-1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        WP_LOG_INFO("usbip", "attach %s: exit %lu %s", bus_id, code, text);

        if (code == 0 && WaitForSingleObject(done_ev, 5000) == WAIT_OBJECT_0) {
            AcquireSRWLockExclusive(&srv->lock);
            result = srv->armed[slot].client;
            srv->armed[slot].client = INVALID_SOCKET;
            ReleaseSRWLockExclusive(&srv->lock);
            const char *p = strrchr(text, ' ');
            if (p && out_port) *out_port = atoi(p + 1);
        }
    }

    CloseHandle(rd);
    AcquireSRWLockExclusive(&srv->lock);
    if (srv->armed[slot].client != INVALID_SOCKET) {
        closesocket(srv->armed[slot].client);
        srv->armed[slot].client = INVALID_SOCKET;
    }
    srv->armed[slot].used = false;
    srv->armed[slot].done_event = NULL;
    ReleaseSRWLockExclusive(&srv->lock);
    CloseHandle(done_ev);
    return result;
}
