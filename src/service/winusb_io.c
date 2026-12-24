#include "common/win32_sync.h"
#include "common/log.h"
#include "common/pipe_proto.h"
#include "service/winusb_io.h"
#include "service/usbip.h"
#include <winusb.h>
#include <process.h>

typedef struct pipe_map_entry {
    bool used;
    uint8_t pipe;
    WINUSB_INTERFACE_HANDLE iface;
} pipe_map_entry_t;

struct wp_winusb_dev {
    HANDLE file;
    WINUSB_INTERFACE_HANDLE ifaces[WP_WINUSB_MAX_IFACES];
    size_t iface_count;

    SRWLOCK pipe_lock;
    pipe_map_entry_t pipes[WP_WINUSB_MAX_PIPES];

    uint8_t device_desc[18];
    uint8_t *config_desc;
    size_t config_len;
    bool is_function;
    uint8_t real_ifaces[WP_WINUSB_MAX_IFACES];
    char serial[64];
};

void wp_iso_result_free(wp_iso_result_t *r) {
    if (!r) return;
    free(r->data);
    free(r->offsets);
    free(r->actual);
    free(r->status);
    ZeroMemory(r, sizeof(*r));
}

wp_urb_t *wp_urb_alloc(void) {
    wp_urb_t *u = (wp_urb_t *)calloc(1, sizeof(*u));
    if (u) {
        InitializeSRWLock(&u->lock);
        u->refcount = 1;
    }
    return u;
}

void wp_urb_add_ref(wp_urb_t *u) {
    if (u) InterlockedIncrement(&u->refcount);
}

void wp_urb_free(wp_urb_t *u) {
    if (!u) return;
    if (InterlockedDecrement(&u->refcount) != 0) return;
    free(u->data);
    free(u->iso_desc);
    if (u->frags) {
        for (size_t i = 0; i < u->frag_count; i++) free(u->frags[i].data);
        free(u->frags);
    }
    free(u);
}

bool wp_winusb_is_device_lost(int win32_err) {
    return win32_err == 2 || win32_err == 6 || win32_err == 22 || win32_err == 433 || win32_err == 1167;
}

static void show_function_only(wp_winusb_dev_t *dev) {
    USB_INTERFACE_DESCRIPTOR desc;
    for (size_t i = 0; i < dev->iface_count; i++) {
        if (WinUsb_QueryInterfaceSettings(dev->ifaces[i], 0, &desc)) {
            dev->real_ifaces[i] = desc.bInterfaceNumber;
        }
    }

    bool composite = (dev->iface_count > 1);
    size_t out_cap = dev->config_len + 32u;
    uint8_t *out = (uint8_t *)malloc(out_cap);
    if (!out) return;
    size_t out_len = (dev->config_len < 9u) ? dev->config_len : 9u;
    memcpy(out, dev->config_desc, out_len);

    if (composite) {
        uint8_t iad[8] = { 8u, 0x0Bu, 0u, (uint8_t)dev->iface_count, 0xE0u, 0x01u, 0x01u, 0u };
        memcpy(out + out_len, iad, sizeof(iad));
        out_len += sizeof(iad);
    }

    int current = -1;
    size_t start = (dev->config_len > 0) ? dev->config_desc[0] : 0;
    for (size_t at = start; at + 2u <= dev->config_len && dev->config_desc[at] > 0; at += dev->config_desc[at]) {
        uint8_t dlen = dev->config_desc[at];
        uint8_t dtype = dev->config_desc[at + 1];
        if (dtype == 0x0Bu) continue;
        if (dtype == 0x04u && dlen >= 3u) {
            current = -1;
            for (size_t i = 0; i < dev->iface_count; i++) {
                if (dev->real_ifaces[i] == dev->config_desc[at + 2]) {
                    current = (int)i;
                    break;
                }
            }
        }
        if (current < 0) continue;
        size_t copy = (at + dlen <= dev->config_len) ? dlen : (dev->config_len - at);
        memcpy(out + out_len, dev->config_desc + at, copy);
        if (dtype == 0x04u && copy >= 3u) {
            out[out_len + 2] = (uint8_t)current;
        }
        out_len += copy;
    }

    if (out_len >= 8u) {
        wp_put_u16_le(out + 2, (uint16_t)out_len);
        out[4] = (uint8_t)dev->iface_count;
        out[7] &= (uint8_t)(0xFFu ^ 0x20u);
    }
    free(dev->config_desc);
    dev->config_desc = out;
    dev->config_len = out_len;

    if (composite) {
        dev->device_desc[4] = 0xEFu;
        dev->device_desc[5] = 0x02u;
    } else {
        dev->device_desc[4] = 0xE0u;
        dev->device_desc[5] = 0x01u;
    }
    dev->device_desc[6] = 0x01u;
    dev->device_desc[17] = 1u;
    dev->is_function = true;
    WP_LOG_INFO("usb", "function of composite device: %zu interfaces renumbered 0..%zu",
                dev->iface_count, dev->iface_count > 0 ? dev->iface_count - 1 : 0);
}

wp_winusb_dev_t *wp_winusb_open(const wchar_t *path, bool is_function, const char *serial, DWORD *out_err) {
    if (out_err) *out_err = 0;
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE,
                              NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        if (out_err) *out_err = GetLastError();
        return NULL;
    }

    wp_winusb_dev_t *dev = (wp_winusb_dev_t *)calloc(1, sizeof(*dev));
    if (!dev) {
        CloseHandle(file);
        if (out_err) *out_err = ERROR_OUTOFMEMORY;
        return NULL;
    }
    dev->file = file;
    InitializeSRWLock(&dev->pipe_lock);

    WINUSB_INTERFACE_HANDLE first = NULL;
    if (!WinUsb_Initialize(file, &first)) {
        if (out_err) *out_err = GetLastError();
        wp_winusb_close(dev);
        return NULL;
    }
    dev->ifaces[dev->iface_count++] = first;

    for (UCHAR i = 0; dev->iface_count < WP_WINUSB_MAX_IFACES; i++) {
        WINUSB_INTERFACE_HANDLE assoc = NULL;
        if (!WinUsb_GetAssociatedInterface(first, i, &assoc)) break;
        dev->ifaces[dev->iface_count++] = assoc;
    }

    ULONG got = 0;
    if (!WinUsb_GetDescriptor(first, 1, 0, 0, dev->device_desc, 18, &got)) {
        if (out_err) *out_err = GetLastError();
        wp_winusb_close(dev);
        return NULL;
    }

    uint8_t head[9];
    if (!WinUsb_GetDescriptor(first, 2, 0, 0, head, 9, &got)) {
        if (out_err) *out_err = GetLastError();
        wp_winusb_close(dev);
        return NULL;
    }
    size_t cfg_len = wp_get_u16_le(head + 2);
    if (cfg_len < 9u) cfg_len = 9u;
    dev->config_desc = (uint8_t *)malloc(cfg_len);
    if (!dev->config_desc) {
        if (out_err) *out_err = ERROR_OUTOFMEMORY;
        wp_winusb_close(dev);
        return NULL;
    }
    if (!WinUsb_GetDescriptor(first, 2, 0, 0, dev->config_desc, (ULONG)cfg_len, &got)) {
        if (out_err) *out_err = GetLastError();
        wp_winusb_close(dev);
        return NULL;
    }
    dev->config_len = cfg_len;

    UCHAR off = 0;
    if (!WinUsb_SetPowerPolicy(first, AUTO_SUSPEND, 1, &off)) {
        WP_LOG_WARN("usb", "auto-suspend not disabled: error %lu", GetLastError());
    }
    if (is_function) {
        show_function_only(dev);
    }
    if (wp_get_u16_le(dev->device_desc + 2) > 0x0200u) {
        wp_put_u16_le(dev->device_desc + 2, 0x0200u);
    }
    dev->device_desc[16] = WP_WINUSB_SERIAL_INDEX;
    strncpy_s(dev->serial, sizeof(dev->serial), serial ? serial : "", _TRUNCATE);
    wp_winusb_map_pipes(dev);

    char path_u8[256];
    wp_wide_to_utf8(path, path_u8, (int)sizeof(path_u8));
    WP_LOG_INFO("usb", "opened %s (%zu interfaces, config %zu bytes)", path_u8, dev->iface_count, dev->config_len);
    return dev;
}

void wp_winusb_close(wp_winusb_dev_t *dev) {
    if (!dev) return;
    for (size_t i = dev->iface_count; i > 0; i--) {
        WinUsb_Free(dev->ifaces[i - 1]);
    }
    dev->iface_count = 0;
    if (dev->file && dev->file != INVALID_HANDLE_VALUE) {
        CloseHandle(dev->file);
        dev->file = INVALID_HANDLE_VALUE;
    }
    free(dev->config_desc);
    free(dev);
}

HANDLE wp_winusb_file_handle(wp_winusb_dev_t *dev) { return dev->file; }
const uint8_t *wp_winusb_device_desc(const wp_winusb_dev_t *dev) { return dev->device_desc; }
const uint8_t *wp_winusb_config_desc(const wp_winusb_dev_t *dev, size_t *out_len) {
    if (out_len) *out_len = dev->config_len;
    return dev->config_desc;
}
size_t wp_winusb_iface_count(const wp_winusb_dev_t *dev) { return dev->iface_count; }
void *wp_winusb_iface_handle(const wp_winusb_dev_t *dev, size_t index) {
    return (index < dev->iface_count) ? dev->ifaces[index] : NULL;
}
bool wp_winusb_is_function(const wp_winusb_dev_t *dev) { return dev->is_function; }
const char *wp_winusb_serial(const wp_winusb_dev_t *dev) { return dev->serial; }

uint32_t wp_winusb_speed(const wp_winusb_dev_t *dev) {
    if (!dev || dev->iface_count == 0) return 2u;
    UCHAR speed = 0;
    ULONG len = 1;
    if (WinUsb_QueryDeviceInformation(dev->ifaces[0], DEVICE_SPEED, &len, &speed) && speed >= 1 && speed <= 3) {
        return (uint32_t)speed;
    }
    return 2u;
}

void wp_winusb_map_pipes(wp_winusb_dev_t *dev) {
    pipe_map_entry_t tmp[WP_WINUSB_MAX_PIPES];
    ZeroMemory(tmp, sizeof(tmp));
    size_t count = 0;

    for (size_t i = 0; i < dev->iface_count; i++) {
        WINUSB_INTERFACE_HANDLE h = dev->ifaces[i];
        UCHAR alt = 0;
        USB_INTERFACE_DESCRIPTOR desc;
        if (!WinUsb_GetCurrentAlternateSetting(h, &alt) || !WinUsb_QueryInterfaceSettings(h, alt, &desc)) {
            continue;
        }
        for (UCHAR p = 0; p < desc.bNumEndpoints && count < WP_WINUSB_MAX_PIPES; p++) {
            WINUSB_PIPE_INFORMATION info;
            if (WinUsb_QueryPipe(h, alt, p, &info)) {
                tmp[count].used = true;
                tmp[count].pipe = info.PipeId;
                tmp[count].iface = h;
                count++;
            }
        }
    }

    AcquireSRWLockExclusive(&dev->pipe_lock);
    memcpy(dev->pipes, tmp, sizeof(tmp));
    ReleaseSRWLockExclusive(&dev->pipe_lock);
}

bool wp_winusb_pipe_iface(wp_winusb_dev_t *dev, uint8_t pipe, void **out_iface) {
    AcquireSRWLockShared(&dev->pipe_lock);
    for (size_t i = 0; i < WP_WINUSB_MAX_PIPES; i++) {
        if (dev->pipes[i].used && dev->pipes[i].pipe == pipe) {
            if (out_iface) *out_iface = dev->pipes[i].iface;
            ReleaseSRWLockShared(&dev->pipe_lock);
            return true;
        }
    }
    ReleaseSRWLockShared(&dev->pipe_lock);
    return false;
}

void wp_winusb_iso_pipes(wp_winusb_dev_t *dev, int iface_index, uint8_t *out_in, uint8_t *out_out) {
    if (out_in) *out_in = 0;
    if (out_out) *out_out = 0;
    if (iface_index < 0 || (size_t)iface_index >= dev->iface_count) return;
    WINUSB_INTERFACE_HANDLE h = dev->ifaces[iface_index];
    UCHAR alt = 0;
    USB_INTERFACE_DESCRIPTOR desc;
    if (!WinUsb_GetCurrentAlternateSetting(h, &alt) || !WinUsb_QueryInterfaceSettings(h, alt, &desc)) return;
    for (UCHAR p = 0; p < desc.bNumEndpoints; p++) {
        WINUSB_PIPE_INFORMATION info;
        if (WinUsb_QueryPipe(h, alt, p, &info) && info.PipeType == UsbdPipeTypeIsochronous) {
            if (info.PipeId & 0x80u) {
                if (out_in) *out_in = info.PipeId;
            } else {
                if (out_out) *out_out = info.PipeId;
            }
        }
    }
}

int wp_winusb_max_bytes_per_interval(void *iface, uint8_t pipe) {
    UCHAR alt = 0;
    USB_INTERFACE_DESCRIPTOR desc;
    if (!WinUsb_GetCurrentAlternateSetting((WINUSB_INTERFACE_HANDLE)iface, &alt) ||
        !WinUsb_QueryInterfaceSettings((WINUSB_INTERFACE_HANDLE)iface, alt, &desc)) {
        return 0;
    }
    for (UCHAR p = 0; p < desc.bNumEndpoints; p++) {
        WINUSB_PIPE_INFORMATION info;
        if (WinUsb_QueryPipe((WINUSB_INTERFACE_HANDLE)iface, alt, p, &info) && info.PipeId == pipe) {
            return (int)info.MaximumPacketSize;
        }
    }
    return 0;
}

int wp_winusb_control(wp_winusb_dev_t *dev, uint64_t setup, uint8_t *buf, uint32_t len, uint32_t *out_got) {
    uint8_t target = (uint8_t)(setup >> 32);
    WINUSB_INTERFACE_HANDLE iface = ((setup & 0x1Fu) == 1u && target < dev->iface_count)
        ? dev->ifaces[target] : dev->ifaces[0];
    WINUSB_SETUP_PACKET sp;
    memcpy(&sp, &setup, sizeof(sp));
    ULONG got = 0;
    BOOL ok = WinUsb_ControlTransfer(iface, sp, buf, len, &got, NULL);
    if (out_got) *out_got = (uint32_t)got;
    return ok ? 0 : (int)GetLastError();
}

int wp_winusb_read(void *iface, uint8_t pipe, uint8_t *buf, uint32_t len, uint32_t *out_got) {
    ULONG got = 0;
    BOOL ok = WinUsb_ReadPipe((WINUSB_INTERFACE_HANDLE)iface, pipe, buf, len, &got, NULL);
    if (out_got) *out_got = (uint32_t)got;
    return ok ? 0 : (int)GetLastError();
}

int wp_winusb_write(void *iface, uint8_t pipe, const uint8_t *buf, uint32_t len, uint32_t *out_got) {
    ULONG got = 0;
    BOOL ok = WinUsb_WritePipe((WINUSB_INTERFACE_HANDLE)iface, pipe, (PUCHAR)buf, len, &got, NULL);
    if (out_got) *out_got = (uint32_t)got;
    return ok ? 0 : (int)GetLastError();
}

void wp_winusb_abort(void *iface, uint8_t pipe) {
    WinUsb_AbortPipe((WINUSB_INTERFACE_HANDLE)iface, pipe);
}

void wp_winusb_reset(void *iface, uint8_t pipe) {
    WinUsb_ResetPipe((WINUSB_INTERFACE_HANDLE)iface, pipe);
}

int wp_winusb_set_alternate(wp_winusb_dev_t *dev, int iface_index, uint8_t alt) {
    if (iface_index < 0 || (size_t)iface_index >= dev->iface_count) return ERROR_INVALID_PARAMETER;
    if (!WinUsb_SetCurrentAlternateSetting(dev->ifaces[iface_index], alt)) {
        return (int)GetLastError();
    }
    wp_winusb_map_pipes(dev);
    return 0;
}

/* ---- Isochronous Pipe ---- */

#define WP_ISO_SLOTS        64
#define WP_ISO_SLOT_SIZE    4096
#define WP_ISO_MAX_PACKETS  256
#define WP_ISO_FRAME_TOL_MS 1000

typedef void (WINAPI *query_interrupt_time_precise_fn)(PULONGLONG);

int64_t wp_iso_now_frame(void) {
    static query_interrupt_time_precise_fn fn = NULL;
    static LONG resolved = 0;
    if (!InterlockedCompareExchange(&resolved, 1, 0)) {
        HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
        if (kb) {
            fn = (query_interrupt_time_precise_fn)GetProcAddress(kb, "QueryInterruptTimePrecise");
        }
    }
    if (fn) {
        ULONGLONG t = 0;
        fn(&t);
        return (int64_t)(t / 10000ULL);
    }
    return (int64_t)GetTickCount64();
}

void wp_iso_out_result(const wp_urb_t *u, wp_iso_result_t *out) {
    ZeroMemory(out, sizeof(*out));
    out->count = u->packets;
    out->offsets = (int *)calloc((size_t)u->packets, sizeof(int));
    out->actual = (int *)calloc((size_t)u->packets, sizeof(int));
    out->status = (int *)calloc((size_t)u->packets, sizeof(int));
    if (!out->actual || !u->iso_desc) return;
    for (int i = 0; i < u->packets; i++) {
        out->actual[i] = (int)wp_usbip_u32(u->iso_desc, (size_t)(16 * i + 4));
    }
}

typedef struct iso_job {
    wp_urb_t *u;
    int slot;
    int64_t end_frame;
} iso_job_t;

struct wp_iso_pipe {
    wp_winusb_dev_t *dev;
    WINUSB_INTERFACE_HANDLE iface;
    uint8_t pipe;
    int bytes_per_interval;
    bool continuous_out;

    uint8_t *buffer;
    uint8_t *descriptors;
    WINUSB_ISOCH_BUFFER_HANDLE reg;
    OVERLAPPED ov[WP_ISO_SLOTS];

    SRWLOCK q_lock;
    CONDITION_VARIABLE q_cv;
    iso_job_t jobs[WP_ISO_SLOTS];
    size_t q_head;
    size_t q_count;
    bool q_closed;

    wp_iso_done_cb done;
    void *ctx;
    HANDLE completer;

    int next_slot;
    int64_t urbs_ok;
    int64_t urbs_failed;
    volatile LONG streaming;
    volatile LONG closing;
    int time_frames; /* -1 unknown, 0 no, 1 yes */
    int64_t next_frame;
};

static int64_t frame_for(wp_iso_pipe_t *ip, uint32_t asked, int64_t now) {
    int64_t nearest = now + (int64_t)(int32_t)(asked - (uint32_t)now);
    if (ip->time_frames < 0 && asked != 0) {
        int64_t diff = nearest - now;
        if (diff < 0) diff = -diff;
        ip->time_frames = (diff <= WP_ISO_FRAME_TOL_MS) ? 1 : 0;
        if (ip->time_frames == 0) {
            WP_LOG_WARN("usb", "iso pipe 0x%02X: start frame %u != system time %lld ms", ip->pipe, asked, (long long)now);
        }
    }
    if (ip->time_frames == 1 && asked != 0) return nearest;
    return (ip->next_frame > now + 1) ? ip->next_frame : (now + 1);
}

static void wait_for_frame(wp_iso_pipe_t *ip, int64_t frame) {
    while (!InterlockedCompareExchange(&ip->closing, 0, 0)) {
        int64_t ms = frame - wp_iso_now_frame();
        if (ms <= 0) return;
        Sleep((DWORD)(ms < 50 ? ms : 50));
    }
}

static unsigned __stdcall iso_complete_thread(void *arg) {
    wp_iso_pipe_t *ip = (wp_iso_pipe_t *)arg;
    for (;;) {
        AcquireSRWLockExclusive(&ip->q_lock);
        while (ip->q_count == 0 && !ip->q_closed) {
            SleepConditionVariableSRW(&ip->q_cv, &ip->q_lock, INFINITE, 0);
        }
        if (ip->q_count == 0 && ip->q_closed) {
            ReleaseSRWLockExclusive(&ip->q_lock);
            break;
        }
        iso_job_t job = ip->jobs[ip->q_head];
        ip->q_head = (ip->q_head + 1u) % WP_ISO_SLOTS;
        ip->q_count--;
        ReleaseSRWLockExclusive(&ip->q_lock);

        ULONG got = 0;
        BOOL ok = WinUsb_GetOverlappedResult(ip->iface, job.u->ov, &got, TRUE);
        DWORD err = ok ? 0 : GetLastError();
        InterlockedExchange(&job.u->running, 0);

        if (!ok) {
            if (err != WP_WINUSB_ERR_ABORTED && ++ip->urbs_failed <= 3) {
                WP_LOG_WARN("usb", "iso 0x%02X transfer failed, error %lu", ip->pipe, err);
            }
            InterlockedExchange(&ip->streaming, 0);
            ip->done(ip->ctx, job.u, err == WP_WINUSB_ERR_ABORTED ? WP_USBIP_ECONNRESET : WP_USBIP_EPROTO, NULL);
            continue;
        }

        ip->urbs_ok++;
        if (!job.u->is_in) {
            wait_for_frame(ip, job.end_frame);
            if (job.u->is_internal) {
                ip->done(ip->ctx, job.u, 0, NULL);
            } else {
                wp_iso_result_t res;
                wp_iso_out_result(job.u, &res);
                ip->done(ip->ctx, job.u, 0, &res);
                wp_iso_result_free(&res);
            }
            continue;
        }

        int n = job.u->packets;
        wp_iso_result_t res;
        ZeroMemory(&res, sizeof(res));
        res.count = n;
        res.data_len = (size_t)n * (size_t)ip->bytes_per_interval;
        res.data = (uint8_t *)malloc(res.data_len);
        res.offsets = (int *)calloc((size_t)n, sizeof(int));
        res.actual = (int *)calloc((size_t)n, sizeof(int));
        res.status = (int *)calloc((size_t)n, sizeof(int));
        if (res.data && res.offsets && res.actual && res.status) {
            memcpy(res.data, ip->buffer + (size_t)job.slot * WP_ISO_SLOT_SIZE, res.data_len);
            const USBD_ISO_PACKET_DESCRIPTOR *d =
                (const USBD_ISO_PACKET_DESCRIPTOR *)(ip->descriptors + (size_t)job.slot * WP_ISO_MAX_PACKETS * sizeof(USBD_ISO_PACKET_DESCRIPTOR));
            for (int i = 0; i < n; i++) {
                res.offsets[i] = (int)d[i].Offset;
                res.actual[i] = (int)d[i].Length;
                res.status[i] = (int)d[i].Status;
            }
        }
        ip->done(ip->ctx, job.u, 0, &res);
        wp_iso_result_free(&res);
    }
    return 0;
}

static void iso_free_mem(wp_iso_pipe_t *ip) {
    for (int i = 0; i < WP_ISO_SLOTS; i++) {
        if (ip->ov[i].hEvent) CloseHandle(ip->ov[i].hEvent);
    }
    free(ip->buffer);
    free(ip->descriptors);
    free(ip);
}

wp_iso_pipe_t *wp_iso_open(wp_winusb_dev_t *dev, void *iface, uint8_t pipe,
                           wp_iso_done_cb done, void *ctx, bool continuous_out, DWORD *out_err) {
    if (out_err) *out_err = 0;
    int bpi = wp_winusb_max_bytes_per_interval(iface, pipe);
    if (bpi == 0) {
        if (out_err) *out_err = ERROR_INVALID_PARAMETER;
        return NULL;
    }
    wp_iso_pipe_t *ip = (wp_iso_pipe_t *)calloc(1, sizeof(*ip));
    if (!ip) return NULL;
    ip->dev = dev;
    ip->iface = (WINUSB_INTERFACE_HANDLE)iface;
    ip->pipe = pipe;
    ip->bytes_per_interval = bpi;
    ip->continuous_out = continuous_out;
    ip->done = done;
    ip->ctx = ctx;
    ip->time_frames = -1;
    InitializeSRWLock(&ip->q_lock);
    InitializeConditionVariable(&ip->q_cv);

    ip->buffer = (uint8_t *)malloc((size_t)WP_ISO_SLOTS * WP_ISO_SLOT_SIZE);
    ip->descriptors = (uint8_t *)malloc((size_t)WP_ISO_SLOTS * WP_ISO_MAX_PACKETS * sizeof(USBD_ISO_PACKET_DESCRIPTOR));
    if (!ip->buffer || !ip->descriptors) {
        iso_free_mem(ip);
        if (out_err) *out_err = ERROR_OUTOFMEMORY;
        return NULL;
    }
    for (int i = 0; i < WP_ISO_SLOTS; i++) {
        ip->ov[i].hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    }
    if (!WinUsb_RegisterIsochBuffer(ip->iface, pipe, ip->buffer, (ULONG)(WP_ISO_SLOTS * WP_ISO_SLOT_SIZE), &ip->reg)) {
        if (out_err) *out_err = GetLastError();
        iso_free_mem(ip);
        return NULL;
    }
    WP_LOG_INFO("usb", "iso pipe 0x%02X open, %d bytes per interval", pipe, bpi);
    ip->completer = (HANDLE)_beginthreadex(NULL, 0, iso_complete_thread, ip, 0, NULL);
    if (ip->completer) SetThreadPriority(ip->completer, THREAD_PRIORITY_HIGHEST);
    return ip;
}

void *wp_iso_iface(const wp_iso_pipe_t *ip) {
    return ip ? ip->iface : NULL;
}

static DWORD iso_start(wp_iso_pipe_t *ip, wp_urb_t *u, int slot, ULONG offset, ULONG len, bool cont) {
    BOOL ok = FALSE;
    if (u->is_in) {
        PUSBD_ISO_PACKET_DESCRIPTOR d =
            (PUSBD_ISO_PACKET_DESCRIPTOR)(ip->descriptors + (size_t)slot * WP_ISO_MAX_PACKETS * sizeof(USBD_ISO_PACKET_DESCRIPTOR));
        ok = WinUsb_ReadIsochPipeAsap(ip->reg, offset, len, cont, (ULONG)u->packets, d, u->ov);
    } else {
        ok = WinUsb_WriteIsochPipeAsap(ip->reg, offset, len, cont, u->ov);
    }
    if (ok) return 0;
    DWORD err = GetLastError();
    return (err == ERROR_IO_PENDING) ? 0 : err;
}

int wp_iso_submit(wp_iso_pipe_t *ip, wp_urb_t *u) {
    if (!ip || !u || InterlockedCompareExchange(&ip->closing, 0, 0) != 0) {
        return WP_USBIP_EPROTO;
    }
    int slot = ip->next_slot;
    ip->next_slot = (ip->next_slot + 1) % WP_ISO_SLOTS;
    size_t len = u->is_in ? (size_t)u->packets * (size_t)ip->bytes_per_interval : u->data_len;
    if (len > WP_ISO_SLOT_SIZE || u->packets > WP_ISO_MAX_PACKETS) {
        WP_LOG_WARN("usb", "iso 0x%02X URB too large (%zu bytes, %d packets)", ip->pipe, len, u->packets);
        return WP_USBIP_EOVERFLOW;
    }

    OVERLAPPED *ov = &ip->ov[slot];
    HANDLE ev = ov->hEvent;
    ZeroMemory(ov, sizeof(*ov));
    ov->hEvent = ev;
    ResetEvent(ev);
    u->ov = ov;

    ULONG offset = (ULONG)(slot * WP_ISO_SLOT_SIZE);
    if (!u->is_in && len > 0 && u->data) {
        memcpy(ip->buffer + offset, u->data, len);
    }

    int64_t end_frame = 0;
    if (!u->is_in && !u->is_internal) {
        end_frame = frame_for(ip, u->start_frame, wp_iso_now_frame()) + u->packets;
        ip->next_frame = end_frame;
    }

    bool cont = (u->is_in || ip->continuous_out) && (InterlockedCompareExchange(&ip->streaming, 0, 0) != 0);
    DWORD err = iso_start(ip, u, slot, offset, (ULONG)len, cont);
    if (err != 0 && cont) {
        err = iso_start(ip, u, slot, offset, (ULONG)len, false);
    }
    if (err != 0) {
        WP_LOG_WARN("usb", "iso 0x%02X submit failed, error %lu", ip->pipe, err);
        InterlockedExchange(&ip->streaming, 0);
        u->ov = NULL;
        return WP_USBIP_EPROTO;
    }

    InterlockedExchange(&ip->streaming, 1);
    InterlockedExchange(&u->running, 1);

    AcquireSRWLockExclusive(&ip->q_lock);
    if (ip->q_count < WP_ISO_SLOTS) {
        size_t idx = (ip->q_head + ip->q_count) % WP_ISO_SLOTS;
        ip->jobs[idx].u = u;
        ip->jobs[idx].slot = slot;
        ip->jobs[idx].end_frame = end_frame;
        ip->q_count++;
        WakeConditionVariable(&ip->q_cv);
        ReleaseSRWLockExclusive(&ip->q_lock);
        return 0;
    }
    ReleaseSRWLockExclusive(&ip->q_lock);
    WP_LOG_WARN("usb", "iso 0x%02X queue full", ip->pipe);
    return WP_USBIP_EPROTO;
}

void wp_iso_cancel(wp_iso_pipe_t *ip, wp_urb_t *u) {
    if (InterlockedCompareExchange(&u->running, 0, 0) && u->ov) {
        CancelIoEx(ip->dev->file, u->ov);
    }
}

void wp_iso_close(wp_iso_pipe_t *ip) {
    if (!ip) return;
    InterlockedExchange(&ip->closing, 1);
    wp_winusb_abort(ip->iface, ip->pipe);

    AcquireSRWLockExclusive(&ip->q_lock);
    ip->q_closed = true;
    WakeAllConditionVariable(&ip->q_cv);
    ReleaseSRWLockExclusive(&ip->q_lock);

    DWORD wr = ip->completer ? WaitForSingleObject(ip->completer, 2000) : WAIT_OBJECT_0;
    if (ip->completer) CloseHandle(ip->completer);
    WP_LOG_INFO("usb", "iso pipe 0x%02X closed: %lld ok, %lld failed",
                ip->pipe, (long long)ip->urbs_ok, (long long)ip->urbs_failed);
    if (wr == WAIT_OBJECT_0) {
        WinUsb_UnregisterIsochBuffer(ip->reg);
        iso_free_mem(ip);
    }
}
