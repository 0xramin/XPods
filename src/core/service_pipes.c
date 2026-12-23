#include "core/service_pipes.h"
#include "common/log.h"

#define WP_PIPE_ACCESS (0x00100183u)
#define WP_PIPE_FLAGS  (FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION)
#define WP_BUSY_WAIT_MS 2000u
#define WP_AAP_REPLY_TIMEOUT_MS 15000u

static bool is_from_service(HANDLE pipe) {
    ULONG server_pid = 0;
    if (!GetNamedPipeServerProcessId(pipe, &server_pid)) {
        return false;
    }
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, L"XPodsService", SERVICE_QUERY_STATUS);
    if (!svc) {
        CloseServiceHandle(scm);
        return false;
    }
    SERVICE_STATUS_PROCESS ssp;
    DWORD needed = 0;
    bool ok = QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof(ssp), &needed)
           && ssp.dwProcessId == server_pid;
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return ok;
}

HANDLE wp_pipe_connect(const wchar_t *pipe_name, uint32_t *out_err) {
    return wp_pipe_connect_ex(pipe_name, true, out_err);
}

HANDLE wp_pipe_connect_ex(const wchar_t *pipe_name, bool verify_service_pid, uint32_t *out_err) {
    if (out_err) *out_err = ERROR_SUCCESS;
    wchar_t path[256];
    swprintf(path, WP_ARRAY_LEN(path), L"\\\\.\\pipe\\%s", pipe_name);

    HANDLE h = CreateFileW(path, WP_PIPE_ACCESS, 0, NULL, OPEN_EXISTING, WP_PIPE_FLAGS, NULL);
    DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : ERROR_SUCCESS;
    if (err == ERROR_PIPE_BUSY && WaitNamedPipeW(path, WP_BUSY_WAIT_MS)) {
        h = CreateFileW(path, WP_PIPE_ACCESS, 0, NULL, OPEN_EXISTING, WP_PIPE_FLAGS, NULL);
        err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : ERROR_SUCCESS;
    }
    if (err == ERROR_SUCCESS && verify_service_pid && !is_from_service(h)) {
        WP_LOG_WARN("pipe", "pipe is not owned by XPodsService");
        err = ERROR_ACCESS_DENIED;
    }
    if (err != ERROR_SUCCESS) {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (out_err) *out_err = (uint32_t)err;
        return INVALID_HANDLE_VALUE;
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(h, &mode, NULL, NULL)) {
        err = GetLastError();
        CloseHandle(h);
        if (out_err) *out_err = (uint32_t)err;
        return INVALID_HANDLE_VALUE;
    }
    return h;
}

static bool wait_overlapped(HANDLE pipe, OVERLAPPED *ov, HANDLE cancel_ev,
                            uint32_t timeout_ms, DWORD *out_transferred, uint32_t *out_err) {
    HANDLE waits[2] = { ov->hEvent, cancel_ev };
    DWORD count = cancel_ev ? 2u : 1u;
    DWORD w = WaitForMultipleObjects(count, waits, FALSE, timeout_ms);
    if (w == WAIT_OBJECT_0) {
        DWORD bytes = 0;
        if (GetOverlappedResult(pipe, ov, &bytes, FALSE)) {
            if (out_transferred) *out_transferred = bytes;
            if (out_err) *out_err = ERROR_SUCCESS;
            return true;
        }
        if (out_err) *out_err = (uint32_t)GetLastError();
        return false;
    }

    CancelIoEx(pipe, ov);
    DWORD bytes = 0;
    BOOL res = GetOverlappedResult(pipe, ov, &bytes, TRUE);
    if (res && w == WAIT_OBJECT_0 + 1) {
        /* Cancelled right as it completed; report cancellation if caller asked. */
        if (out_err) *out_err = ERROR_OPERATION_ABORTED;
        return false;
    }
    if (out_err) {
        if (w == WAIT_OBJECT_0 + 1) *out_err = ERROR_OPERATION_ABORTED;
        else if (w == WAIT_TIMEOUT) *out_err = ERROR_SEM_TIMEOUT;
        else *out_err = (uint32_t)GetLastError();
    }
    return false;
}

bool wp_pipe_read_msg(HANDLE pipe, uint8_t *buf, uint32_t cap, HANDLE cancel_ev,
                      uint32_t timeout_ms, uint32_t *out_read, uint32_t *out_err) {
    if (out_read) *out_read = 0;
    if (out_err) *out_err = ERROR_SUCCESS;
    if (pipe == INVALID_HANDLE_VALUE) {
        if (out_err) *out_err = ERROR_INVALID_HANDLE;
        return false;
    }
    if (cancel_ev && WaitForSingleObject(cancel_ev, 0) == WAIT_OBJECT_0) {
        if (out_err) *out_err = ERROR_OPERATION_ABORTED;
        return false;
    }
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ev) {
        if (out_err) *out_err = (uint32_t)GetLastError();
        return false;
    }
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = ev;

    DWORD read = 0;
    BOOL ok = ReadFile(pipe, buf, cap, &read, &ov);
    bool ret = false;
    if (ok) {
        ret = true;
    } else {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            ret = wait_overlapped(pipe, &ov, cancel_ev, timeout_ms, &read, out_err);
        } else {
            if (out_err) *out_err = (uint32_t)err;
        }
    }
    CloseHandle(ev);
    if (ret && out_read) *out_read = (uint32_t)read;
    return ret;
}

bool wp_pipe_write_msg(HANDLE pipe, const uint8_t *buf, uint32_t len, HANDLE cancel_ev,
                       uint32_t timeout_ms, uint32_t *out_err) {
    if (out_err) *out_err = ERROR_SUCCESS;
    if (pipe == INVALID_HANDLE_VALUE) {
        if (out_err) *out_err = ERROR_INVALID_HANDLE;
        return false;
    }
    if (cancel_ev && WaitForSingleObject(cancel_ev, 0) == WAIT_OBJECT_0) {
        if (out_err) *out_err = ERROR_OPERATION_ABORTED;
        return false;
    }
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ev) {
        if (out_err) *out_err = (uint32_t)GetLastError();
        return false;
    }
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = ev;

    DWORD written = 0;
    BOOL ok = WriteFile(pipe, buf, len, &written, &ov);
    bool ret = false;
    if (ok) {
        ret = true;
    } else {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            ret = wait_overlapped(pipe, &ov, cancel_ev, timeout_ms, &written, out_err);
        } else {
            if (out_err) *out_err = (uint32_t)err;
        }
    }
    CloseHandle(ev);
    return ret;
}

HANDLE wp_pipe_open_aap(uint64_t address, uint32_t *out_err) {
    return wp_pipe_open_aap_ex(L"XPods.Aap", true, address, out_err);
}

HANDLE wp_pipe_open_aap_ex(const wchar_t *pipe_name, bool verify_service_pid,
                           uint64_t address, uint32_t *out_err) {
    uint32_t err = ERROR_SUCCESS;
    HANDLE pipe = wp_pipe_connect_ex(pipe_name, verify_service_pid, &err);
    if (pipe == INVALID_HANDLE_VALUE) {
        if (out_err) *out_err = err;
        return INVALID_HANDLE_VALUE;
    }

    uint8_t hello[10];
    hello[0] = (uint8_t)'A';
    hello[1] = (uint8_t)'P';
    wp_put_u64_le(hello + 2, address);

    if (!wp_pipe_write_msg(pipe, hello, sizeof(hello), NULL, WP_AAP_REPLY_TIMEOUT_MS, &err)) {
        CloseHandle(pipe);
        if (out_err) *out_err = err;
        return INVALID_HANDLE_VALUE;
    }

    uint8_t reply[16];
    uint32_t read = 0;
    if (!wp_pipe_read_msg(pipe, reply, sizeof(reply), NULL, WP_AAP_REPLY_TIMEOUT_MS, &read, &err)) {
        CloseHandle(pipe);
        if (out_err) *out_err = err;
        return INVALID_HANDLE_VALUE;
    }

    if (read == 0) {
        err = ERROR_BROKEN_PIPE;
    } else if (read == 5 && reply[0] == WP_MSG_AAP_OPEN_RESULT) {
        err = wp_get_u32_le(reply + 1);
    } else {
        err = ERROR_INVALID_DATA;
    }

    if (err == ERROR_SUCCESS) {
        if (out_err) *out_err = ERROR_SUCCESS;
        return pipe;
    }
    CloseHandle(pipe);
    if (out_err) *out_err = err;
    return INVALID_HANDLE_VALUE;
}
