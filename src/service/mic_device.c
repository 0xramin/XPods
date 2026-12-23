#include "common/win32_sync.h"
#include "common/log.h"
#include "common/pipe_proto.h"
#include "service/mic_device.h"
#include "service/usbip.h"
#include "service/winusb_io.h"
#include "service/radio_driver.h"
#include "xpods_native.h"
#include <math.h>
#include <process.h>

#define WP_MIC_RATE         48000
#define WP_MIC_MIN_VOL      (-60 * 256)
#define WP_MIC_MAX_JOBS     64

static const uint8_t g_mic_config[] = {
    9, 0x02, 109, 0, 2, 1, 0, 0x80, 50,
    9, 0x04, 0, 0, 0, 0x01, 0x01, 0x00, 0,
    9, 0x24, 0x01, 0x00, 0x01, 39, 0, 1, 1,
    12, 0x24, 0x02, 1, 0x01, 0x02, 0, 1, 0x00, 0x00, 0, 4,
    9, 0x24, 0x03, 3, 0x01, 0x01, 0, 2, 0,
    9, 0x24, 0x06, 2, 1, 1, 0x03, 0x00, 0,
    9, 0x04, 1, 0, 0, 0x01, 0x02, 0x00, 0,
    9, 0x04, 1, 1, 1, 0x01, 0x02, 0x00, 0,
    7, 0x24, 0x01, 3, 1, 0x01, 0x00,
    11, 0x24, 0x02, 1, 1, 2, 16, 1, 0x80, 0xBB, 0x00,
    9, 0x05, 0x81, 0x0D, 96, 0, 1, 0, 0,
    7, 0x25, 0x01, 0x01, 0, 0, 0
};

static void __stdcall on_jitter_log(void *ctx, const wchar_t *line) {
    (void)ctx;
    char u8[256];
    wp_wide_to_utf8(line, u8, (int)sizeof(u8));
    WP_LOG_INFO("mic", "%s", u8);
}

static void *shared_jitter(void) {
    static void *g_jitter = NULL;
    static LONG init = 0;
    if (InterlockedCompareExchange(&init, 1, 0) == 0) {
        g_jitter = wpn_jitter_create(on_jitter_log, NULL);
    }
    return g_jitter;
}

void wp_mic_serial_of(uint64_t address, char out[32]) {
    snprintf(out, 32, "XPODS%012llX", (unsigned long long)(address & 0xFFFFFFFFFFFFULL));
}

typedef struct mic_job {
    bool used;
    uint32_t seq;
    uint8_t *desc;
    int packets;
    uint64_t due_us;
} mic_job_t;

struct wp_mic_device {
    uint64_t address;
    char name[128];
    bool hd;
    char product[128];
    char serial[32];
    uint8_t device_desc[18];

    wp_mic_capture_cb on_capture;
    void *ctx;

    SRWLOCK pcm_lock;
    volatile LONG capturing;
    int peak_in;
    int peak_out;
    volatile LONG muted;
    int16_t volume;
    float gain;
    uint8_t config;
    uint8_t alt;
};

wp_mic_device_t *wp_mic_create(uint64_t address, const char *name_utf8, bool hd,
                               wp_mic_capture_cb on_capture, void *ctx) {
    wp_mic_device_t *m = (wp_mic_device_t *)calloc(1, sizeof(*m));
    if (!m) return NULL;
    m->address = address;
    strncpy_s(m->name, sizeof(m->name), name_utf8 ? name_utf8 : "", _TRUNCATE);
    m->hd = hd;
    snprintf(m->product, sizeof(m->product), "%s%.100s", hd ? "HD, " : "A2DP, ", m->name);
    wp_mic_serial_of(address, m->serial);
    m->on_capture = on_capture;
    m->ctx = ctx;
    m->gain = 1.0f;
    InitializeSRWLock(&m->pcm_lock);

    const uint8_t ddesc[18] = {
        18, 0x01, 0x10, 0x01, 0x00, 0x00, 0x00, 64,
        (uint8_t)(WP_MIC_VID & 0xFFu), (uint8_t)(WP_MIC_VID >> 8),
        (uint8_t)(WP_MIC_PID & 0xFFu), (uint8_t)(WP_MIC_PID >> 8),
        0x00, 0x01, 1, 2, 3, 1
    };
    memcpy(m->device_desc, ddesc, sizeof(ddesc));
    (void)shared_jitter();
    return m;
}

void wp_mic_destroy(wp_mic_device_t *m) { free(m); }
uint64_t wp_mic_address(const wp_mic_device_t *m) { return m ? m->address : 0; }
const char *wp_mic_name(const wp_mic_device_t *m) { return m ? m->name : ""; }
bool wp_mic_is_hd(const wp_mic_device_t *m) { return m ? m->hd : false; }
const char *wp_mic_product(const wp_mic_device_t *m) { return m ? m->product : ""; }
const char *wp_mic_serial(const wp_mic_device_t *m) { return m ? m->serial : ""; }
bool wp_mic_is_capturing(const wp_mic_device_t *m) { return m && InterlockedCompareExchange((volatile LONG *)&m->capturing, 0, 0) != 0; }

void wp_mic_device_info(const wp_mic_device_t *m, const char *bus_id, uint8_t out[312]) {
    wp_usbip_device_info(bus_id, m->device_desc, g_mic_config, sizeof(g_mic_config), 2u, out);
}

void wp_mic_push(wp_mic_device_t *m, int64_t pos, const uint8_t *pcm, size_t len) {
    if (!m || !wp_mic_is_capturing(m) || len < 2u) return;
    uint32_t samples = (uint32_t)(len / 2u);
    const int16_t *s = (const int16_t *)pcm;
    AcquireSRWLockExclusive(&m->pcm_lock);
    for (uint32_t i = 0; i < samples; i++) {
        int a = s[i] < 0 ? -(int)s[i] : (int)s[i];
        if (a > m->peak_in) m->peak_in = a;
    }
    ReleaseSRWLockExclusive(&m->pcm_lock);
    wpn_jitter_push(shared_jitter(), s, samples, pos);
}

static void set_alt(wp_mic_device_t *m, uint8_t alt) {
    bool was = wp_mic_is_capturing(m);
    m->alt = alt;
    bool now = (m->config == 1u && m->alt == 1u);
    if (now == was) return;

    if (now) {
        wpn_jitter_reset(shared_jitter());
        AcquireSRWLockExclusive(&m->pcm_lock);
        m->peak_in = 0;
        m->peak_out = 0;
        ReleaseSRWLockExclusive(&m->pcm_lock);
        InterlockedExchange(&m->capturing, 1);
        WP_LOG_INFO("mic", "capture started");
    } else {
        InterlockedExchange(&m->capturing, 0);
        wpn_jitter_stats st;
        wpn_jitter_get_stats(shared_jitter(), &st);
        AcquireSRWLockShared(&m->pcm_lock);
        int pi = m->peak_in, po = m->peak_out;
        ReleaseSRWLockShared(&m->pcm_lock);
        WP_LOG_INFO("mic", "capture stopped: %lld in, %lld out, %lld concealed, delay %d ms, peak %d/%d",
                    (long long)st.received, (long long)st.sent, (long long)st.concealed, st.delayMs, pi, po);
    }
    if (m->on_capture) m->on_capture(m->ctx, m, now);
}

static int mic_control(wp_mic_device_t *m, const uint8_t setup[8], const uint8_t *out_data, size_t out_len,
                       uint8_t *reply, size_t reply_cap, size_t *out_reply_len) {
    *out_reply_len = 0;
    uint8_t rt = setup[0], req = setup[1];
    uint16_t val = wp_get_u16_le(setup + 2);
    uint16_t idx = wp_get_u16_le(setup + 4);

    if ((rt & 0x60u) == 0u) {
        switch (req) {
        case 0x06u: {
            int type = val >> 8;
            if (type == 1) {
                memcpy(reply, m->device_desc, 18);
                *out_reply_len = 18;
                return 0;
            }
            if (type == 2) {
                size_t n = sizeof(g_mic_config) < reply_cap ? sizeof(g_mic_config) : reply_cap;
                memcpy(reply, g_mic_config, n);
                *out_reply_len = n;
                return 0;
            }
            if (type == 3) {
                uint8_t si = (uint8_t)(val & 0xFFu);
                if (si == 0) { memcpy(reply, WP_USBIP_ENGLISH_LANGS, 4); *out_reply_len = 4; return 0; }
                const char *s = (si == 1) ? "XPods" : (si == 2) ? m->product : (si == 3) ? m->serial : (si == 4) ? "Headset" : NULL;
                if (s) { *out_reply_len = wp_usbip_string_desc(s, reply, reply_cap); return 0; }
            }
            return WP_USBIP_EPIPE;
        }
        case 0x05u: return 0;
        case 0x09u: m->config = (uint8_t)val; set_alt(m, 0); return 0;
        case 0x08u: reply[0] = m->config; *out_reply_len = 1; return 0;
        case 0x0Bu:
            if (idx == 1u) { set_alt(m, (uint8_t)val); return 0; }
            return (idx == 0u && val == 0u) ? 0 : WP_USBIP_EPIPE;
        case 0x0Au: reply[0] = (idx == 1u) ? m->alt : 0u; *out_reply_len = 1; return 0;
        case 0x00u: reply[0] = 0; reply[1] = 0; *out_reply_len = 2; return 0;
        case 0x01u:
        case 0x03u: return 0;
        default: return WP_USBIP_EPIPE;
        }
    }

    int recipient = rt & 0x1F;
    if (recipient == 2 && (val >> 8) == 1 && (idx & 0xFFu) == 0x81u) {
        if (req == 0x01u) {
            int rate = (out_len >= 3u) ? (out_data[0] | (out_data[1] << 8) | (out_data[2] << 16)) : 0;
            return (rate == WP_MIC_RATE || rate == 0) ? 0 : WP_USBIP_EPIPE;
        }
        if (req == 0x81u || req == 0x82u || req == 0x83u) {
            reply[0] = 0x80u; reply[1] = 0xBBu; reply[2] = 0x00u; *out_reply_len = 3; return 0;
        }
        if (req == 0x84u) {
            reply[0] = 1u; reply[1] = 0u; reply[2] = 0u; *out_reply_len = 3; return 0;
        }
    }

    if (recipient == 1 && (idx >> 8) == 2) {
        int sel = val >> 8;
        if (sel == 1) {
            if (req == 0x01u && out_len >= 1u) {
                InterlockedExchange(&m->muted, out_data[0] != 0u ? 1 : 0);
                return 0;
            }
            reply[0] = InterlockedCompareExchange(&m->muted, 0, 0) ? 1u : 0u;
            *out_reply_len = 1;
            return 0;
        }
        if (sel == 2) {
            if (req == 0x01u && out_len >= 2u) {
                int16_t v = (int16_t)wp_get_u16_le(out_data);
                if (v < WP_MIC_MIN_VOL) v = WP_MIC_MIN_VOL;
                if (v > 0) v = 0;
                m->volume = v;
                m->gain = powf(10.0f, ((float)v / 256.0f) / 20.0f);
                return 0;
            }
            int16_t v = (req == 0x81u) ? m->volume : (req == 0x82u) ? (int16_t)WP_MIC_MIN_VOL : (req == 0x84u) ? 256 : 0;
            wp_put_u16_le(reply, (uint16_t)v);
            *out_reply_len = 2;
            return 0;
        }
    }
    return WP_USBIP_EPIPE;
}

typedef struct mic_pacer_ctx {
    wp_mic_device_t *m;
    SOCKET s;
    SRWLOCK write_lock;
    SRWLOCK q_lock;
    CONDITION_VARIABLE q_cv;
    mic_job_t jobs[WP_MIC_MAX_JOBS];
    size_t head;
    size_t count;
    bool closed;
} mic_pacer_ctx_t;

static void fill_iso(wp_mic_device_t *m, const uint8_t *desc, int packets, wp_iso_result_t *out) {
    ZeroMemory(out, sizeof(*out));
    out->count = packets;
    out->offsets = (int *)calloc((size_t)packets, sizeof(int));
    out->actual = (int *)calloc((size_t)packets, sizeof(int));
    out->status = (int *)calloc((size_t)packets, sizeof(int));
    if (!out->offsets || !out->actual || !out->status) return;

    int total = 0;
    for (int i = 0; i < packets; i++) {
        out->offsets[i] = total;
        out->actual[i] = (int)(wp_usbip_u32(desc, (size_t)(16 * i + 4)) & ~1u);
        total += out->actual[i];
    }
    out->data_len = (size_t)total;
    out->data = (uint8_t *)calloc(1, total ? (size_t)total : 1u);
    if (!out->data || !wp_mic_is_capturing(m) || total < 2) return;

    uint32_t want = (uint32_t)(total / 2);
    float *pulled = (float *)malloc(want * sizeof(float));
    if (!pulled) return;
    wpn_jitter_pull(shared_jitter(), pulled, want);

    bool muted = (InterlockedCompareExchange(&m->muted, 0, 0) != 0);
    float gain = m->gain;
    AcquireSRWLockExclusive(&m->pcm_lock);
    for (uint32_t i = 0; i < want; i++) {
        int16_t s = muted ? 0 : (gain == 1.0f ? (int16_t)pulled[i] : (int16_t)(pulled[i] * gain));
        int a = s < 0 ? -(int)s : (int)s;
        if (a > m->peak_out) m->peak_out = a;
        wp_put_u16_le(out->data + (size_t)i * 2u, (uint16_t)s);
    }
    ReleaseSRWLockExclusive(&m->pcm_lock);
    free(pulled);
}

static unsigned __stdcall mic_pacer_thread(void *arg) {
    mic_pacer_ctx_t *pc = (mic_pacer_ctx_t *)arg;
    for (;;) {
        AcquireSRWLockExclusive(&pc->q_lock);
        while (pc->count == 0 && !pc->closed) {
            SleepConditionVariableSRW(&pc->q_cv, &pc->q_lock, INFINITE, 0);
        }
        if (pc->count == 0 && pc->closed) {
            ReleaseSRWLockExclusive(&pc->q_lock);
            break;
        }
        mic_job_t job = pc->jobs[pc->head];
        pc->head = (pc->head + 1u) % WP_MIC_MAX_JOBS;
        pc->count--;
        ReleaseSRWLockExclusive(&pc->q_lock);

        for (;;) {
            uint64_t now = wp_now_us();
            if (now >= job.due_us) break;
            DWORD ms = (DWORD)((job.due_us - now) / 1000u);
            Sleep(ms > 0 ? ms : 1u);
        }
        if (job.used) {
            wp_iso_result_t r;
            fill_iso(pc->m, job.desc, job.packets, &r);
            uint32_t sf = (uint32_t)(wp_iso_now_frame() - job.packets);
            size_t flen = 0;
            uint8_t *frame = wp_usbip_ret_iso(job.seq, 0, sf, job.desc, job.packets, true, &r, &flen);
            wp_iso_result_free(&r);
            if (frame) {
                AcquireSRWLockExclusive(&pc->write_lock);
                bool ok = wp_sock_write_all(pc->s, frame, flen);
                ReleaseSRWLockExclusive(&pc->write_lock);
                free(frame);
                if (!ok) { free(job.desc); break; }
            }
        }
        free(job.desc);
    }
    return 0;
}

void wp_mic_serve(wp_mic_device_t *m, SOCKET client) {
    mic_pacer_ctx_t pc;
    ZeroMemory(&pc, sizeof(pc));
    pc.m = m;
    pc.s = client;
    InitializeSRWLock(&pc.write_lock);
    InitializeSRWLock(&pc.q_lock);
    InitializeConditionVariable(&pc.q_cv);

    HANDLE pacer = (HANDLE)_beginthreadex(NULL, 0, mic_pacer_thread, &pc, 0, NULL);
    if (pacer) SetThreadPriority(pacer, THREAD_PRIORITY_HIGHEST);

    uint64_t next_due = 0;
    uint8_t hdr[48];
    uint8_t reply_buf[512];

    for (;;) {
        if (!wp_sock_read_exact(client, hdr, sizeof(hdr))) break;
        uint32_t cmd = wp_usbip_u32(hdr, 0);
        uint32_t seq = wp_usbip_u32(hdr, 4);
        uint32_t dir = wp_usbip_u32(hdr, 12);
        uint32_t ep  = wp_usbip_u32(hdr, 16);

        if (cmd == WP_USBIP_CMD_UNLINK) {
            uint32_t victim = wp_usbip_u32(hdr, 20);
            bool found = false;
            AcquireSRWLockExclusive(&pc.q_lock);
            for (size_t i = 0; i < pc.count; i++) {
                size_t idx = (pc.head + i) % WP_MIC_MAX_JOBS;
                if (pc.jobs[idx].used && pc.jobs[idx].seq == victim) {
                    pc.jobs[idx].used = false;
                    found = true;
                    break;
                }
            }
            ReleaseSRWLockExclusive(&pc.q_lock);
            uint8_t uret[48];
            wp_usbip_ret_unlink(seq, found ? WP_USBIP_ECONNRESET : 0, uret);
            AcquireSRWLockExclusive(&pc.write_lock);
            wp_sock_write_all(client, uret, sizeof(uret));
            ReleaseSRWLockExclusive(&pc.write_lock);
            continue;
        }
        if (cmd != WP_USBIP_CMD_SUBMIT) break;

        uint32_t length = wp_usbip_u32(hdr, 24);
        uint32_t packets = wp_usbip_u32(hdr, 32);
        uint8_t *out_data = NULL;
        if (dir == 0 && length > 0) {
            out_data = (uint8_t *)malloc(length);
            if (!out_data || !wp_sock_read_exact(client, out_data, length)) { free(out_data); break; }
        }
        uint8_t *desc = NULL;
        if (packets != WP_USBIP_NO_ISO && packets > 0) {
            desc = (uint8_t *)malloc((size_t)packets * 16u);
            if (!desc || !wp_sock_read_exact(client, desc, (size_t)packets * 16u)) { free(out_data); free(desc); break; }
        }

        if (ep == 0) {
            size_t rlen = 0;
            int st = mic_control(m, hdr + 40, out_data, dir == 0 ? length : 0u, reply_buf, sizeof(reply_buf), &rlen);
            if (rlen > length) rlen = length;
            uint32_t actual = (dir == 0) ? (st == 0 ? length : 0u) : (uint32_t)rlen;
            size_t flen = 0;
            uint8_t *frame = wp_usbip_ret(seq, st, actual, dir == 1 ? reply_buf : NULL, dir == 1 ? rlen : 0u, &flen);
            if (frame) {
                AcquireSRWLockExclusive(&pc.write_lock);
                wp_sock_write_all(client, frame, flen);
                ReleaseSRWLockExclusive(&pc.write_lock);
                free(frame);
            }
            free(out_data);
            free(desc);
            continue;
        }

        free(out_data);
        if (ep == 1 && dir == 1 && desc) {
            uint64_t now = wp_now_us();
            if (next_due < now) next_due = now;
            next_due += (uint64_t)packets * 1000u;
            AcquireSRWLockExclusive(&pc.q_lock);
            if (pc.count < WP_MIC_MAX_JOBS) {
                size_t idx = (pc.head + pc.count) % WP_MIC_MAX_JOBS;
                pc.jobs[idx].used = true;
                pc.jobs[idx].seq = seq;
                pc.jobs[idx].desc = desc;
                pc.jobs[idx].packets = (int)packets;
                pc.jobs[idx].due_us = next_due;
                pc.count++;
                WakeConditionVariable(&pc.q_cv);
                desc = NULL;
            }
            ReleaseSRWLockExclusive(&pc.q_lock);
            free(desc);
            continue;
        }

        free(desc);
        size_t flen = 0;
        uint8_t *frame = wp_usbip_ret(seq, WP_USBIP_EPIPE, 0, NULL, 0, &flen);
        if (frame) {
            AcquireSRWLockExclusive(&pc.write_lock);
            wp_sock_write_all(client, frame, flen);
            ReleaseSRWLockExclusive(&pc.write_lock);
            free(frame);
        }
    }

    AcquireSRWLockExclusive(&pc.q_lock);
    pc.closed = true;
    WakeAllConditionVariable(&pc.q_cv);
    ReleaseSRWLockExclusive(&pc.q_lock);
    closesocket(client);
    if (pacer) {
        WaitForSingleObject(pacer, 1000);
        CloseHandle(pacer);
    }
    for (size_t i = 0; i < pc.count; i++) {
        free(pc.jobs[(pc.head + i) % WP_MIC_MAX_JOBS].desc);
    }
    m->config = 0;
    set_alt(m, 0);
}

void wp_mic_forget_devnodes(const char *serial) {
    wchar_t parent[128];
    swprintf(parent, WP_ARRAY_LEN(parent), L"USB\\VID_%04X&PID_%04X\\%S", WP_MIC_VID, WP_MIC_PID, serial);
    for (int i = 0; i < 30 && wp_radio_is_present(parent); i++) Sleep(100);
    int n = wp_radio_forget_hidden_subtree(parent, true, false);
    WP_LOG_INFO("mic", "forgot %d device nodes of %s", n, serial);
}

void wp_mic_forget_all_devnodes(void) {
    wchar_t key_path[128];
    swprintf(key_path, WP_ARRAY_LEN(key_path), L"SYSTEM\\CurrentControlSet\\Enum\\USB\\VID_%04X&PID_%04X", WP_MIC_VID, WP_MIC_PID);
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key_path, 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    wchar_t serial[128];
    for (DWORD i = 0; ; i++) {
        DWORD sl = (DWORD)WP_ARRAY_LEN(serial);
        if (RegEnumKeyExW(h, i, serial, &sl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (_wcsnicmp(serial, L"XPODS", 5) == 0) {
            wchar_t parent[256];
            swprintf(parent, WP_ARRAY_LEN(parent), L"USB\\VID_%04X&PID_%04X\\%s", WP_MIC_VID, WP_MIC_PID, serial);
            wp_radio_forget_hidden_subtree(parent, true, false);
        }
    }
    RegCloseKey(h);
}
