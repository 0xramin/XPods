#include "audio/virtual_mic.h"
#include "common/log.h"
#include "common/pipe_proto.h"
#include "core/mac.h"
#include "core/service_pipes.h"
#include <stdlib.h>
#include <string.h>

#define VM_MAX_BACKOFF_SHIFT 6 /* 1 s -> 64 s */

struct wp_virtual_mic {
    wp_capture_state_cb cb;
    void *ctx;
    CRITICAL_SECTION lock;
    HANDLE pipe;
    HANDLE cancel_ev;
    HANDLE stop_ev;
    HANDLE reopen_ev;
    HANDLE read_thread;
    HANDLE reopen_thread;
    volatile LONG stopping;
    uint8_t *device_msg;
    size_t device_msg_len;
    uint8_t pcm_msg[1 + 8 + WP_MAX_PCM_BYTES];
    bool has_state;
    wp_capture_state_t state;
    int failures;
    bool reopen_pending;
    DWORD reopen_delay_ms;
};

static void vm_set_state_locked(wp_virtual_mic_t *vm, wp_capture_state_t state) {
    if (vm->has_state && vm->state == state) return;
    WP_LOG_INFO("vmic", "capture state %d -> %d", vm->has_state ? (int)vm->state : -1, (int)state);
    vm->has_state = true;
    vm->state = state;
    if (vm->cb) vm->cb(vm->ctx, state);
}

static void vm_schedule_reopen_locked(wp_virtual_mic_t *vm) {
    if (InterlockedCompareExchange(&vm->stopping, 0, 0)) return;
    DWORD delay = 1000u << vm->failures;
    WP_LOG_INFO("vmic", "reopen in %lu ms", (unsigned long)delay);
    if (vm->failures < VM_MAX_BACKOFF_SHIFT) vm->failures++;
    vm->reopen_delay_ms = delay;
    vm->reopen_pending = true;
    SetEvent(vm->reopen_ev);
}

static void vm_close_locked(wp_virtual_mic_t *vm) {
    if (vm->pipe != INVALID_HANDLE_VALUE) {
        SetEvent(vm->cancel_ev);
        CloseHandle(vm->pipe);
        vm->pipe = INVALID_HANDLE_VALUE;
    }
    vm_schedule_reopen_locked(vm);
    vm_set_state_locked(vm, WP_CAPTURE_UNAVAILABLE);
}

static void vm_send_locked(wp_virtual_mic_t *vm, HANDLE pipe, const uint8_t *msg,
                           size_t len, const char *what) {
    uint32_t err = 0;
    if (!wp_pipe_write_msg(pipe, msg, (uint32_t)len, vm->cancel_ev, 2000, &err)) {
        WP_LOG_WARN("vmic", "%s write failed: Win32 %u; closing", what, (unsigned)err);
        if (vm->pipe == pipe) vm_close_locked(vm);
    }
}

typedef struct vm_read_ctx {
    wp_virtual_mic_t *vm;
    HANDLE pipe;
} vm_read_ctx_t;

static DWORD WINAPI vm_read_proc(LPVOID param) {
    vm_read_ctx_t *rc = (vm_read_ctx_t *)param;
    wp_virtual_mic_t *vm = rc->vm;
    HANDLE pipe = rc->pipe;
    free(rc);

    uint8_t buf[16];
    while (!InterlockedCompareExchange(&vm->stopping, 0, 0)) {
        uint32_t got = 0;
        uint32_t err = 0;
        if (!wp_pipe_read_msg(pipe, buf, sizeof(buf), vm->cancel_ev, INFINITE, &got, &err)) {
            WP_LOG_WARN("vmic", "capture state read failed (Win32 %u); closing", (unsigned)err);
            break;
        }
        if (got == 0) {
            WP_LOG_WARN("vmic", "capture state pipe closed by service");
            break;
        }
        if (buf[0] != WP_MSG_MIC_CAPTURE || got < 2) {
            WP_LOG_WARN("vmic", "unknown message kind 0x%02X (%u bytes), ignored",
                        (unsigned)buf[0], (unsigned)got);
            continue;
        }
        EnterCriticalSection(&vm->lock);
        if (vm->pipe != pipe) {
            LeaveCriticalSection(&vm->lock);
            return 0;
        }
        vm->failures = 0;
        vm_set_state_locked(vm, buf[1] != 0 ? WP_CAPTURE_CAPTURING : WP_CAPTURE_IDLE);
        LeaveCriticalSection(&vm->lock);
    }

    EnterCriticalSection(&vm->lock);
    if (vm->pipe == pipe) {
        vm_close_locked(vm);
    }
    LeaveCriticalSection(&vm->lock);
    return 0;
}

static void vm_connect(wp_virtual_mic_t *vm) {
    if (InterlockedCompareExchange(&vm->stopping, 0, 0)) return;
    uint32_t err = 0;
    HANDLE pipe = wp_pipe_connect(L"" WP_PIPE_MIC_NAME, &err);

    EnterCriticalSection(&vm->lock);
    if (InterlockedCompareExchange(&vm->stopping, 0, 0)) {
        LeaveCriticalSection(&vm->lock);
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
        return;
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        WP_LOG_WARN("vmic", "open failed, Win32 error %u", (unsigned)err);
        vm_schedule_reopen_locked(vm);
        vm_set_state_locked(vm, WP_CAPTURE_UNAVAILABLE);
        LeaveCriticalSection(&vm->lock);
        return;
    }
    WP_LOG_INFO("vmic", "opened");
    ResetEvent(vm->cancel_ev);
    vm->pipe = pipe;
    if (vm->device_msg && vm->device_msg_len > 0) {
        vm_send_locked(vm, pipe, vm->device_msg, vm->device_msg_len, "device");
    }
    if (vm->pipe != pipe) {
        LeaveCriticalSection(&vm->lock);
        return;
    }
    HANDLE prev_reader = vm->read_thread;
    vm->read_thread = NULL;
    vm_read_ctx_t *rc = (vm_read_ctx_t *)malloc(sizeof(*rc));
    if (rc) {
        rc->vm = vm;
        rc->pipe = pipe;
        vm->read_thread = CreateThread(NULL, 0, vm_read_proc, rc, 0, NULL);
        if (!vm->read_thread) {
            free(rc);
            vm_close_locked(vm);
        }
    } else {
        vm_close_locked(vm);
    }
    LeaveCriticalSection(&vm->lock);

    if (prev_reader) {
        WaitForSingleObject(prev_reader, 1000);
        CloseHandle(prev_reader);
    }
}

static DWORD WINAPI vm_reopen_proc(LPVOID param) {
    wp_virtual_mic_t *vm = (wp_virtual_mic_t *)param;
    HANDLE waits[2] = { vm->stop_ev, vm->reopen_ev };
    for (;;) {
        DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (w == WAIT_OBJECT_0 || InterlockedCompareExchange(&vm->stopping, 0, 0)) break;
        DWORD delay = 0;
        EnterCriticalSection(&vm->lock);
        bool pending = vm->reopen_pending;
        delay = vm->reopen_delay_ms;
        vm->reopen_pending = false;
        LeaveCriticalSection(&vm->lock);
        if (!pending) continue;
        if (delay > 0) {
            if (WaitForSingleObject(vm->stop_ev, delay) == WAIT_OBJECT_0) break;
        }
        if (InterlockedCompareExchange(&vm->stopping, 0, 0)) break;
        vm_connect(vm);
    }
    return 0;
}

wp_virtual_mic_t *wp_virtual_mic_create(wp_capture_state_cb cb, void *ctx) {
    wp_virtual_mic_t *vm = (wp_virtual_mic_t *)calloc(1, sizeof(*vm));
    if (!vm) return NULL;
    vm->cb = cb;
    vm->ctx = ctx;
    vm->pipe = INVALID_HANDLE_VALUE;
    vm->pcm_msg[0] = WP_MSG_MIC_PCM;
    InitializeCriticalSection(&vm->lock);
    vm->cancel_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    vm->stop_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    vm->reopen_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!vm->cancel_ev || !vm->stop_ev || !vm->reopen_ev) {
        wp_virtual_mic_destroy(vm);
        return NULL;
    }
    vm->reopen_thread = CreateThread(NULL, 0, vm_reopen_proc, vm, 0, NULL);
    if (!vm->reopen_thread) {
        wp_virtual_mic_destroy(vm);
        return NULL;
    }
    return vm;
}

void wp_virtual_mic_open(wp_virtual_mic_t *vm) {
    if (!vm) return;
    EnterCriticalSection(&vm->lock);
    vm->reopen_delay_ms = 0;
    vm->reopen_pending = true;
    SetEvent(vm->reopen_ev);
    LeaveCriticalSection(&vm->lock);
}

void wp_virtual_mic_set_device(wp_virtual_mic_t *vm, uint64_t address, const char *name,
                               bool reported, bool hd_voice) {
    if (!vm) return;
    if (!name) name = "";
    size_t nlen = strlen(name);
    size_t mlen = 10u + nlen;
    uint8_t *msg = (uint8_t *)malloc(mlen);
    if (!msg) return;
    msg[0] = WP_MSG_MIC_DEVICE;
    wp_put_u64_le(msg + 1, address);
    msg[9] = (uint8_t)((reported ? WP_MIC_FLAG_NAME_REPORTED : 0u) |
                       (hd_voice ? WP_MIC_FLAG_HD_VOICE : 0u));
    if (nlen > 0) memcpy(msg + 10, name, nlen);

    EnterCriticalSection(&vm->lock);
    if (vm->device_msg && vm->device_msg_len == mlen && memcmp(vm->device_msg, msg, mlen) == 0) {
        LeaveCriticalSection(&vm->lock);
        free(msg);
        return;
    }
    char mac[24];
    wp_mac_format(address, mac);
    WP_LOG_INFO("vmic", "device %s \"%s\"%s", mac, name, hd_voice ? " (HD voice)" : "");
    free(vm->device_msg);
    vm->device_msg = msg;
    vm->device_msg_len = mlen;
    if (vm->pipe != INVALID_HANDLE_VALUE) {
        vm_send_locked(vm, vm->pipe, msg, mlen, "device");
    }
    LeaveCriticalSection(&vm->lock);
}

void wp_virtual_mic_clear_device(wp_virtual_mic_t *vm) {
    wp_virtual_mic_set_device(vm, 0, "", false, false);
}

void wp_virtual_mic_write(wp_virtual_mic_t *vm, const int16_t *pcm, size_t samples, int64_t position) {
    if (!vm || !pcm || samples == 0) return;
    size_t bytes = samples * sizeof(int16_t);
    if (bytes > WP_MAX_PCM_BYTES) return;
    EnterCriticalSection(&vm->lock);
    if (vm->pipe != INVALID_HANDLE_VALUE) {
        wp_put_i64_le(vm->pcm_msg + 1, position);
        memcpy(vm->pcm_msg + 9, pcm, bytes);
        vm_send_locked(vm, vm->pipe, vm->pcm_msg, 9u + bytes, "PCM");
    }
    LeaveCriticalSection(&vm->lock);
}

void wp_virtual_mic_destroy(wp_virtual_mic_t *vm) {
    if (!vm) return;
    InterlockedExchange(&vm->stopping, 1);
    if (vm->stop_ev) SetEvent(vm->stop_ev);
    if (vm->cancel_ev) SetEvent(vm->cancel_ev);

    EnterCriticalSection(&vm->lock);
    if (vm->pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(vm->pipe);
        vm->pipe = INVALID_HANDLE_VALUE;
    }
    HANDLE reader = vm->read_thread;
    vm->read_thread = NULL;
    LeaveCriticalSection(&vm->lock);

    if (vm->reopen_thread) {
        WaitForSingleObject(vm->reopen_thread, 5000);
        CloseHandle(vm->reopen_thread);
    }
    if (reader) {
        WaitForSingleObject(reader, 5000);
        CloseHandle(reader);
    }
    if (vm->cancel_ev) CloseHandle(vm->cancel_ev);
    if (vm->stop_ev) CloseHandle(vm->stop_ev);
    if (vm->reopen_ev) CloseHandle(vm->reopen_ev);
    free(vm->device_msg);
    DeleteCriticalSection(&vm->lock);
    free(vm);
}
