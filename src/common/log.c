#include "common/win32_sync.h"
#include "common/log.h"
#include <process.h>
#include <shlobj.h>

#define WP_LOG_MAX_BYTES        (20LL * 1024LL * 1024LL)
#define WP_LOG_WRITE_INTERVAL   200u
#define WP_LOG_RING_CAP         2048u

typedef struct wp_log_entry {
    SYSTEMTIME local_time;
    char level[8];
    char area[24];
    char *text;
} wp_log_entry_t;

static SRWLOCK g_queue_lock = SRWLOCK_INIT;
static SRWLOCK g_write_lock = SRWLOCK_INIT;
static wp_log_entry_t g_ring[WP_LOG_RING_CAP];
static uint32_t g_ring_head = 0;
static uint32_t g_ring_tail = 0;
static uint32_t g_ring_count = 0;

static HANDLE g_pending_event = NULL;
static HANDLE g_thread = NULL;
static volatile LONG g_stop = 0;
static volatile LONG g_initialized = 0;
static bool g_echo_console = false;

static wchar_t g_dir[MAX_PATH];
static wchar_t g_file_path[MAX_PATH];
static HANDLE g_file = INVALID_HANDLE_VALUE;

static void cut_oldest(const wchar_t *path, int64_t max_bytes) {
    wchar_t tmp_path[MAX_PATH];
    swprintf(tmp_path, MAX_PATH, L"%s.tmp", path);

    HANDLE src = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (src == INVALID_HANDLE_VALUE) return;

    LARGE_INTEGER size;
    if (!GetFileSizeEx(src, &size)) {
        CloseHandle(src);
        return;
    }

    int64_t start = size.QuadPart - (max_bytes / 2);
    if (start < 0) start = 0;
    LARGE_INTEGER pos;
    pos.QuadPart = start;
    if (!SetFilePointerEx(src, pos, NULL, FILE_BEGIN)) {
        CloseHandle(src);
        return;
    }

    uint8_t buf[16384];
    DWORD read = 0;
    if (start > 0) {
        /* Advance to start of next line. */
        bool found = false;
        while (!found && ReadFile(src, buf, sizeof(buf), &read, NULL) && read > 0) {
            for (DWORD i = 0; i < read; i++) {
                if (buf[i] == '\n') {
                    int64_t back = (int64_t)(read - i - 1);
                    LARGE_INTEGER rel;
                    rel.QuadPart = -back;
                    SetFilePointerEx(src, rel, NULL, FILE_CURRENT);
                    found = true;
                    break;
                }
            }
        }
    }

    HANDLE dst = CreateFileW(tmp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (dst == INVALID_HANDLE_VALUE) {
        CloseHandle(src);
        return;
    }

    while (ReadFile(src, buf, sizeof(buf), &read, NULL) && read > 0) {
        DWORD written = 0;
        if (!WriteFile(dst, buf, read, &written, NULL)) break;
    }

    CloseHandle(dst);
    CloseHandle(src);
    MoveFileExW(tmp_path, path, MOVEFILE_REPLACE_EXISTING);
}

static HANDLE open_log_file_locked(void) {
    if (g_file != INVALID_HANDLE_VALUE) return g_file;
    wp_create_dirs_w(g_dir);
    g_file = CreateFileW(g_file_path, FILE_APPEND_DATA | GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    return g_file;
}

static void close_log_file_locked(void) {
    if (g_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
    }
}

static void drain_locked(void) {
    wp_log_entry_t batch[256];
    uint32_t count = 0;

    AcquireSRWLockExclusive(&g_queue_lock);
    while (g_ring_count > 0 && count < WP_ARRAY_LEN(batch)) {
        batch[count++] = g_ring[g_ring_head];
        g_ring[g_ring_head].text = NULL;
        g_ring_head = (g_ring_head + 1u) % WP_LOG_RING_CAP;
        g_ring_count--;
    }
    ReleaseSRWLockExclusive(&g_queue_lock);

    if (count == 0) return;

    HANDLE h = open_log_file_locked();
    for (uint32_t i = 0; i < count; i++) {
        wp_log_entry_t *e = &batch[i];
        char prefix[128];
        int plen = snprintf(prefix, sizeof(prefix),
                            "%04u-%02u-%02u %02u:%02u:%02u.%03u %-5s [%s] ",
                            (unsigned)e->local_time.wYear,
                            (unsigned)e->local_time.wMonth,
                            (unsigned)e->local_time.wDay,
                            (unsigned)e->local_time.wHour,
                            (unsigned)e->local_time.wMinute,
                            (unsigned)e->local_time.wSecond,
                            (unsigned)e->local_time.wMilliseconds,
                            e->level,
                            e->area);
        const char *text = e->text ? e->text : "";
        size_t tlen = strlen(text);
        if (g_echo_console) {
            fwrite(prefix, 1, (size_t)(plen > 0 ? plen : 0), stderr);
            fwrite(text, 1, tlen, stderr);
            fputc('\n', stderr);
        }
        if (h != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            if (plen > 0) WriteFile(h, prefix, (DWORD)plen, &written, NULL);
            if (tlen > 0) WriteFile(h, text, (DWORD)tlen, &written, NULL);
            char nl = '\n';
            WriteFile(h, &nl, 1, &written, NULL);
        }
        free(e->text);
    }

    if (h != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size;
        if (GetFileSizeEx(h, &size) && size.QuadPart > WP_LOG_MAX_BYTES) {
            close_log_file_locked();
            cut_oldest(g_file_path, WP_LOG_MAX_BYTES);
        }
    }
}

static unsigned __stdcall log_thread_proc(void *arg) {
    (void)arg;
    while (!InterlockedCompareExchange(&g_stop, 0, 0)) {
        WaitForSingleObject(g_pending_event, INFINITE);
        if (InterlockedCompareExchange(&g_stop, 0, 0)) break;
        Sleep(WP_LOG_WRITE_INTERVAL);
        wp_log_flush();
    }
    wp_log_flush();
    return 0;
}

void wp_log_init(const wchar_t *dir, const wchar_t *filename, bool echo_console) {
    if (InterlockedCompareExchange(&g_initialized, 1, 0) != 0) return;

    g_echo_console = echo_console;
    if (dir && dir[0]) {
        wcsncpy_s(g_dir, MAX_PATH, dir, _TRUNCATE);
    } else {
        wchar_t base[MAX_PATH];
        if (GetEnvironmentVariableW(L"ProgramData", base, MAX_PATH) == 0) {
            wcscpy_s(base, MAX_PATH, L"C:\\ProgramData");
        }
        swprintf(g_dir, MAX_PATH, L"%s\\XPods\\logs", base);
    }
    swprintf(g_file_path, MAX_PATH, L"%s\\%s", g_dir, (filename && filename[0]) ? filename : L"service.log");

    g_stop = 0;
    g_pending_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_thread = (HANDLE)_beginthreadex(NULL, 0, log_thread_proc, NULL, 0, NULL);
    if (g_thread) {
        SetThreadPriority(g_thread, THREAD_PRIORITY_BELOW_NORMAL);
    }
}

void wp_log_flush(void) {
    if (!InterlockedCompareExchange(&g_initialized, 0, 0)) return;
    AcquireSRWLockExclusive(&g_write_lock);
    for (int iter = 0; iter < 16; iter++) {
        AcquireSRWLockShared(&g_queue_lock);
        bool empty = (g_ring_count == 0);
        ReleaseSRWLockShared(&g_queue_lock);
        if (empty) break;
        drain_locked();
    }
    ReleaseSRWLockExclusive(&g_write_lock);
}

void wp_log_shutdown(void) {
    if (InterlockedCompareExchange(&g_initialized, 0, 1) != 1) return;
    InterlockedExchange(&g_stop, 1);
    if (g_pending_event) SetEvent(g_pending_event);
    if (g_thread) {
        WaitForSingleObject(g_thread, 5000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    AcquireSRWLockExclusive(&g_write_lock);
    drain_locked();
    close_log_file_locked();
    ReleaseSRWLockExclusive(&g_write_lock);
    if (g_pending_event) {
        CloseHandle(g_pending_event);
        g_pending_event = NULL;
    }
}

void wp_log_vwrite(const char *level, const char *area, const char *fmt, va_list ap) {
    if (!InterlockedCompareExchange(&g_initialized, 0, 0)) return;
    if (!fmt) return;

    va_list ap2;
    va_copy(ap2, ap);
    int needed = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    if (needed < 0) return;

    char *text = (char *)malloc((size_t)needed + 1u);
    if (!text) return;
    vsnprintf(text, (size_t)needed + 1u, fmt, ap);

    wp_log_entry_t entry;
    GetLocalTime(&entry.local_time);
    strncpy_s(entry.level, sizeof(entry.level), level ? level : "INFO", _TRUNCATE);
    strncpy_s(entry.area, sizeof(entry.area), area ? area : "svc", _TRUNCATE);
    entry.text = text;

    AcquireSRWLockExclusive(&g_queue_lock);
    if (g_ring_count == WP_LOG_RING_CAP) {
        free(g_ring[g_ring_head].text);
        g_ring[g_ring_head].text = NULL;
        g_ring_head = (g_ring_head + 1u) % WP_LOG_RING_CAP;
        g_ring_count--;
    }
    g_ring[g_ring_tail] = entry;
    g_ring_tail = (g_ring_tail + 1u) % WP_LOG_RING_CAP;
    g_ring_count++;
    ReleaseSRWLockExclusive(&g_queue_lock);

    if (g_pending_event) SetEvent(g_pending_event);
}

void wp_log_write(const char *level, const char *area, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    wp_log_vwrite(level, area, fmt, ap);
    va_end(ap);
}
