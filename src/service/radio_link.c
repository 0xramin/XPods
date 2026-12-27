#include "common/win32_sync.h"
#include "common/log.h"
#include "common/pipe_proto.h"
#include "service/radio_link.h"
#include "service/usbip.h"
#include <process.h>

#define WP_MAX_PIPE_WORKERS     16
#define WP_MAX_LIVE_URBS        256
#define WP_URB_QUEUE_CAP        256
#define WP_SETUP_MS             30000u
#define WP_CVSD_PACKET_BYTES    48u
#define WP_CVSD_LEAD_PACKETS    4
#define WP_MAX_VOICE_FAILURES   20

static const uint8_t g_msbc_silence[57] = {
    0xAD, 0x00, 0x00, 0xC5, 0x00, 0x00, 0x00, 0x00, 0x77, 0x6D, 0xB6, 0xDD, 0xDB, 0x6D, 0xB7, 0x76, 0xDB, 0x6D, 0xDD,
    0xB6, 0xDB, 0x77, 0x6D, 0xB6, 0xDD, 0xDB, 0x6D, 0xB7, 0x76, 0xDB, 0x6D, 0xDD, 0xB6, 0xDB, 0x77, 0x6D, 0xB6, 0xDD,
    0xDB, 0x6D, 0xB7, 0x76, 0xDB, 0x6D, 0xDD, 0xB6, 0xDB, 0x77, 0x6D, 0xB6, 0xDD, 0xDB, 0x6D, 0xB7, 0x76, 0xDB, 0x6C
};
static const uint8_t g_h2_seq[4] = { 0x08, 0x38, 0xC8, 0xF8 };

typedef struct urb_queue {
    uint8_t pipe;
    SRWLOCK lock;
    CONDITION_VARIABLE cv;
    wp_urb_t *items[WP_URB_QUEUE_CAP];
    size_t head;
    size_t count;
    bool closed;
    volatile LONG closing;
    HANDLE thread;
    wp_radio_link_t *owner;
} urb_queue_t;

typedef struct live_urb {
    bool used;
    uint32_t seq;
    wp_urb_t *u;
} live_urb_t;

typedef struct iso_slot {
    bool used;
    uint8_t pipe;
    wp_iso_pipe_t *ip;
} iso_slot_t;

struct wp_radio_link {
    SOCKET client;
    wp_winusb_dev_t *dev;
    wp_hci_proxy_t *hci;
    wp_radio_reset_cb on_reset;
    void *reset_ctx;

    SRWLOCK write_lock;
    SRWLOCK live_lock;
    live_urb_t live[WP_MAX_LIVE_URBS];

    SRWLOCK qmap_lock;
    bool queues_closed;
    urb_queue_t *queues[WP_MAX_PIPE_WORKERS];
    size_t queue_count;

    SRWLOCK iso_lock;
    bool call_audio_ended;
    uint8_t iso_fail_logged[WP_MAX_PIPE_WORKERS];
    size_t iso_fail_count;
    iso_slot_t iso_pipes[WP_MAX_PIPE_WORKERS];
    bool windows_sends_out;
    int64_t silence_packets;
    uint8_t sco_in_hdr[3];
    int sco_in_have;
    int sco_in_skip;
    int silence_seq;

    uint8_t event_pipe;
    uint8_t acl_in;
    uint8_t acl_out;

    uint64_t configured_at;
    bool uhw_logged;
    volatile LONG lost;
    volatile LONG removing;
    volatile LONG64 commands_arrived;
    volatile LONG64 commands_run;

    /* HD voice */
    CONDITION_VARIABLE voice_cv;
    HANDLE voice_thread;
    bool voice_dirty;
    bool voice_wanted_set;
    wp_hci_voice_info_t voice_wanted;
    bool voice_active;
    wp_hci_voice_info_t voice_cur;
    bool voice_closed;
    int voice_iface;
    wp_iso_pipe_t *voice_in;
    wp_iso_pipe_t *voice_out;
    uint8_t voice_hdr[3];
    int voice_hdr_have;
    uint8_t voice_pkt[255];
    int voice_pkt_have;
    int voice_rem;
    int voice_failures;
    bool voice_lead_due;
    int64_t voice_status[4];
    int64_t voice_bytes;

    HANDLE stop_ev;
    volatile LONG active_helpers;
    HANDLE helpers_done_ev;
    bool leaked_worker;
};

static void find_hci_pipes(const uint8_t *c, size_t clen, uint8_t *out_ev, uint8_t *out_in, uint8_t *out_out) {
    uint8_t ev = 0, ai = 0, ao = 0;
    bool in_def = false;
    for (size_t at = 0; at + 2u <= clen && c[at] > 0; at += c[at]) {
        if (c[at + 1] == 4u && at + 4u <= clen) {
            if (ev && ai && ao) break;
            in_def = (c[at + 3] == 0u);
            ev = ai = ao = 0;
        } else if (c[at + 1] == 5u && in_def && at + 4u <= clen) {
            uint8_t addr = c[at + 2];
            int type = c[at + 3] & 3;
            if (type == 3 && (addr & 0x80u)) {
                if (!ev) ev = addr;
            } else if (type == 2 && (addr & 0x80u)) {
                ai = addr;
            } else if (type == 2) {
                ao = addr;
            }
        }
    }
    *out_ev  = (ev && ai && ao) ? ev : 0x81u;
    *out_in  = (ev && ai && ao) ? ai : 0x82u;
    *out_out = (ev && ai && ao) ? ao : 0x02u;
}

static void send_frame(wp_radio_link_t *rl, const uint8_t *data, size_t len) {
    AcquireSRWLockExclusive(&rl->write_lock);
    SOCKET s = rl->client;
    if (s != INVALID_SOCKET) {
        wp_sock_write_all(s, data, len);
    }
    ReleaseSRWLockExclusive(&rl->write_lock);
}

static void live_put(wp_radio_link_t *rl, uint32_t seq, wp_urb_t *u) {
    AcquireSRWLockExclusive(&rl->live_lock);
    for (size_t i = 0; i < WP_MAX_LIVE_URBS; i++) {
        if (!rl->live[i].used) {
            rl->live[i].used = true;
            rl->live[i].seq = seq;
            rl->live[i].u = u;
            break;
        }
    }
    ReleaseSRWLockExclusive(&rl->live_lock);
}

static wp_urb_t *live_take(wp_radio_link_t *rl, uint32_t seq, bool remove) {
    wp_urb_t *u = NULL;
    AcquireSRWLockExclusive(&rl->live_lock);
    for (size_t i = 0; i < WP_MAX_LIVE_URBS; i++) {
        if (rl->live[i].used && rl->live[i].seq == seq) {
            u = rl->live[i].u;
            if (remove) rl->live[i].used = false;
            break;
        }
    }
    ReleaseSRWLockExclusive(&rl->live_lock);
    return u;
}

static wp_urb_t *live_find_ref(wp_radio_link_t *rl, uint32_t seq) {
    wp_urb_t *u = NULL;
    AcquireSRWLockShared(&rl->live_lock);
    for (size_t i = 0; i < WP_MAX_LIVE_URBS; i++) {
        if (rl->live[i].used && rl->live[i].seq == seq) {
            u = rl->live[i].u;
            wp_urb_add_ref(u);
            break;
        }
    }
    ReleaseSRWLockShared(&rl->live_lock);
    return u;
}

static void note_error(wp_radio_link_t *rl, int err) {
    if (wp_winusb_is_device_lost(err) && InterlockedExchange(&rl->lost, 1) == 0) {
        WP_LOG_WARN("radio", "radio lost (Win32 error %d)", err);
        wp_radio_link_close_socket(rl);
    }
}

void wp_radio_link_close_socket(wp_radio_link_t *rl) {
    if (!rl) return;
    AcquireSRWLockExclusive(&rl->write_lock);
    SOCKET s = rl->client;
    rl->client = INVALID_SOCKET;
    ReleaseSRWLockExclusive(&rl->write_lock);
    if (s != INVALID_SOCKET) {
        shutdown(s, SD_BOTH);
        closesocket(s);
    }
}

void wp_radio_link_set_removing(wp_radio_link_t *rl) {
    if (!rl) return;
    InterlockedExchange(&rl->removing, 1);
    if (rl->stop_ev) SetEvent(rl->stop_ev);
    HANDLE fh = rl->dev ? wp_winusb_file_handle(rl->dev) : INVALID_HANDLE_VALUE;
    if (fh && fh != INVALID_HANDLE_VALUE) {
        CancelIoEx(fh, NULL);
    }
}

bool wp_radio_link_device_lost(const wp_radio_link_t *rl) {
    return rl && InterlockedCompareExchange((volatile LONG *)&rl->lost, 0, 0) != 0;
}

static void close_iso_for_iface(wp_radio_link_t *rl, void *iface) {
    wp_iso_pipe_t *to_close[WP_MAX_PIPE_WORKERS];
    size_t n = 0;
    AcquireSRWLockExclusive(&rl->iso_lock);
    for (size_t i = 0; i < WP_MAX_PIPE_WORKERS; i++) {
        if (rl->iso_pipes[i].used && wp_iso_iface(rl->iso_pipes[i].ip) == iface) {
            to_close[n++] = rl->iso_pipes[i].ip;
            rl->iso_pipes[i].used = false;
            rl->iso_pipes[i].ip = NULL;
        }
    }
    ReleaseSRWLockExclusive(&rl->iso_lock);
    for (size_t i = 0; i < n; i++) wp_iso_close(to_close[i]);
}

static void iso_done_cb(void *ctx, wp_urb_t *u, int status, wp_iso_result_t *res);

static wp_iso_pipe_t *open_iso_locked(wp_radio_link_t *rl, uint8_t pipe) {
    for (size_t i = 0; i < WP_MAX_PIPE_WORKERS; i++) {
        if (rl->iso_pipes[i].used && rl->iso_pipes[i].pipe == pipe) return rl->iso_pipes[i].ip;
    }
    void *iface = NULL;
    if (!wp_winusb_pipe_iface(rl->dev, pipe, &iface)) return NULL;
    DWORD err = 0;
    wp_iso_pipe_t *ip = wp_iso_open(rl->dev, iface, pipe, iso_done_cb, rl, false, &err);
    if (!ip) {
        bool logged = false;
        for (size_t i = 0; i < rl->iso_fail_count; i++) {
            if (rl->iso_fail_logged[i] == pipe) { logged = true; break; }
        }
        if (!logged && rl->iso_fail_count < WP_MAX_PIPE_WORKERS) {
            rl->iso_fail_logged[rl->iso_fail_count++] = pipe;
            WP_LOG_WARN("radio", "iso pipe 0x%02X open failed, error %lu", pipe, err);
        }
        return NULL;
    }
    for (size_t i = 0; i < WP_MAX_PIPE_WORKERS; i++) {
        if (!rl->iso_pipes[i].used) {
            rl->iso_pipes[i].used = true;
            rl->iso_pipes[i].pipe = pipe;
            rl->iso_pipes[i].ip = ip;
            break;
        }
    }
    return ip;
}

static void feed_silence(wp_radio_link_t *rl, const wp_urb_t *in_urb, const wp_iso_result_t *r) {
    if (!TryAcquireSRWLockExclusive(&rl->iso_lock)) return;
    if (rl->windows_sends_out || rl->call_audio_ended) {
        ReleaseSRWLockExclusive(&rl->iso_lock);
        return;
    }

    uint8_t sil[2048];
    size_t slen = 0;
    int count = 0;

    for (int i = 0; i < in_urb->packets; i++) {
        if (r->status[i] != 0) continue;
        int start = r->offsets[i];
        int end = start + r->actual[i];
        for (int b = start; b < end; b++) {
            if (rl->sco_in_skip > 0) { rl->sco_in_skip--; continue; }
            rl->sco_in_hdr[rl->sco_in_have++] = r->data[b];
            if (rl->sco_in_have < 3) continue;
            rl->sco_in_have = 0;
            uint8_t plen = rl->sco_in_hdr[2];
            rl->sco_in_skip = plen;
            if (slen + 3u + plen > sizeof(sil)) continue;

            sil[slen++] = rl->sco_in_hdr[0];
            sil[slen++] = (uint8_t)(rl->sco_in_hdr[1] & 0x0Fu);
            sil[slen++] = plen;
            uint8_t *pay = sil + slen;
            memset(pay, 0, plen);
            if (plen >= 2u + sizeof(g_msbc_silence) && b + 3 < (int)r->data_len &&
                r->data[b + 1] == 0x01u && (r->data[b + 2] & 0x0Fu) == 0x08u && r->data[b + 3] == 0xADu) {
                pay[0] = 0x01u;
                pay[1] = g_h2_seq[rl->silence_seq];
                rl->silence_seq = (rl->silence_seq + 1) % 4;
                memcpy(pay + 2, g_msbc_silence, sizeof(g_msbc_silence));
            }
            slen += plen;
            count++;
        }
    }

    if (count > 0) {
        uint8_t out_pipe = (uint8_t)(in_urb->pipe & 0x7Fu);
        wp_iso_pipe_t *ip = open_iso_locked(rl, out_pipe);
        if (ip) {
            if (rl->silence_packets == 0) {
                WP_LOG_INFO("radio", "call audio: sending silence until Windows sends");
            }
            rl->silence_packets += count;
            wp_urb_t *su = wp_urb_alloc();
            if (su) {
                su->pipe = out_pipe;
                su->is_in = false;
                su->is_internal = true;
                su->data = (uint8_t *)malloc(slen);
                if (su->data) {
                    memcpy(su->data, sil, slen);
                    su->data_len = slen;
                    su->packets = count;
                    if (wp_iso_submit(ip, su) != 0) {
                        wp_urb_free(su);
                    }
                } else {
                    wp_urb_free(su);
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&rl->iso_lock);
}

static void drop_voice_packet(wp_radio_link_t *rl) {
    rl->voice_hdr_have = 0;
    rl->voice_pkt_have = 0;
    rl->voice_rem = 0;
}

static void on_voice_iso(wp_radio_link_t *rl, wp_urb_t *u, int status, const wp_iso_result_t *r) {
    if (status == WP_USBIP_ECONNRESET) { wp_urb_free(u); return; }

    AcquireSRWLockShared(&rl->iso_lock);
    bool active = rl->voice_active;
    wp_hci_voice_info_t voice = rl->voice_cur;
    ReleaseSRWLockShared(&rl->iso_lock);
    if (!active) { wp_urb_free(u); return; }

    uint8_t uplink[2048];
    size_t ulen = 0;
    uint8_t downlink[4096];
    size_t dlen = 0;
    int count = 0;

    if (status == 0 && r) {
        rl->voice_failures = 0;
        for (int i = 0; i < u->packets; i++) {
            if (r->status[i] != 0) { drop_voice_packet(rl); continue; }
            int start = r->offsets[i];
            int end = start + r->actual[i];
            for (int b = start; b < end; b++) {
                if (rl->voice_rem > 0) {
                    if (rl->voice_pkt_have < (int)sizeof(rl->voice_pkt)) {
                        rl->voice_pkt[rl->voice_pkt_have++] = r->data[b];
                    }
                    if (--rl->voice_rem == 0) {
                        if (ulen + (size_t)rl->voice_pkt_have <= sizeof(uplink)) {
                            memcpy(uplink + ulen, rl->voice_pkt, (size_t)rl->voice_pkt_have);
                            ulen += (size_t)rl->voice_pkt_have;
                        }
                        rl->voice_pkt_have = 0;
                    }
                    continue;
                }
                rl->voice_hdr[rl->voice_hdr_have++] = r->data[b];
                if (rl->voice_hdr_have < 3) continue;
                rl->voice_hdr_have = 0;
                int h = (int)rl->voice_hdr[0] | (((int)rl->voice_hdr[1] & 0x0F) << 8);
                if (h != voice.handle) break;
                rl->voice_rem = rl->voice_hdr[2];
                rl->voice_status[(rl->voice_hdr[1] >> 4) & 3]++;
                rl->voice_bytes += rl->voice_rem;
                size_t want = voice.transparent ? (size_t)voice.tx_length : (size_t)rl->voice_rem;
                if (dlen + 3u + want <= sizeof(downlink)) {
                    downlink[dlen++] = (uint8_t)(voice.handle & 0xFF);
                    downlink[dlen++] = (uint8_t)((voice.handle >> 8) & 0xFF);
                    downlink[dlen++] = (uint8_t)want;
                    wp_hci_take_voice_out(rl->hci, downlink + dlen, want);
                    dlen += want;
                    count++;
                }
            }
        }
    } else {
        drop_voice_packet(rl);
        if (++rl->voice_failures >= WP_MAX_VOICE_FAILURES) {
            if (rl->voice_failures == WP_MAX_VOICE_FAILURES) {
                WP_LOG_WARN("radio", "voice link: %d IN failures, stopping stream", WP_MAX_VOICE_FAILURES);
            }
            wp_urb_free(u);
            return;
        }
    }

    if (ulen > 0) wp_hci_on_voice_in(rl->hci, voice.handle, uplink, ulen);

    AcquireSRWLockExclusive(&rl->iso_lock);
    if (rl->voice_active && rl->voice_cur.handle == voice.handle && rl->voice_in) {
        if (count > 0 && rl->voice_out) {
            wp_urb_t *ou = wp_urb_alloc();
            if (ou) {
                size_t lead = 0;
                if (rl->voice_lead_due) {
                    rl->voice_lead_due = false;
                    lead = (size_t)WP_CVSD_LEAD_PACKETS * (3u + WP_CVSD_PACKET_BYTES);
                    count += WP_CVSD_LEAD_PACKETS;
                }
                ou->data = (uint8_t *)calloc(1, lead + dlen);
                if (ou->data) {
                    for (size_t at = 0; at < lead; at += 3u + WP_CVSD_PACKET_BYTES) {
                        ou->data[at] = (uint8_t)(voice.handle & 0xFF);
                        ou->data[at + 1] = (uint8_t)((voice.handle >> 8) & 0xFF);
                        ou->data[at + 2] = WP_CVSD_PACKET_BYTES;
                    }
                    memcpy(ou->data + lead, downlink, dlen);
                    ou->data_len = lead + dlen;
                    ou->pipe = (uint8_t)(u->pipe & 0x7Fu);
                    ou->is_in = false;
                    ou->is_internal = true;
                    ou->packets = count;
                    if (wp_iso_submit(rl->voice_out, ou) != 0) {
                        wp_urb_free(ou);
                    }
                } else {
                    wp_urb_free(ou);
                }
            }
        }
        if (wp_iso_submit(rl->voice_in, u) != 0) {
            drop_voice_packet(rl);
            rl->voice_failures++;
            ReleaseSRWLockExclusive(&rl->iso_lock);
            wp_urb_free(u);
            return;
        }
    } else {
        wp_urb_free(u);
    }
    ReleaseSRWLockExclusive(&rl->iso_lock);
}

static void iso_done_cb(void *ctx, wp_urb_t *u, int status, wp_iso_result_t *res) {
    wp_radio_link_t *rl = (wp_radio_link_t *)ctx;
    if (u->is_internal) {
        if (u->is_in) on_voice_iso(rl, u, status, res);
        else wp_urb_free(u);
        return;
    }
    live_take(rl, u->seq, true);
    if (!InterlockedCompareExchange(&u->cancelled, 0, 0)) {
        size_t flen = 0;
        uint8_t *frame = wp_usbip_ret_iso(u->seq, status, u->start_frame, u->iso_desc, u->packets, u->is_in, res, &flen);
        if (frame) {
            send_frame(rl, frame, flen);
            free(frame);
        }
        if (u->is_in && status == 0 && res) feed_silence(rl, u, res);
    }
    wp_urb_free(u);
}

static bool urb_is_cancelled(void *ctx) {
    wp_urb_t *u = (wp_urb_t *)ctx;
    return InterlockedCompareExchange(&u->cancelled, 0, 0) != 0;
}

static int control_transfer(wp_radio_link_t *rl, wp_urb_t *u, uint32_t *out_got, uint8_t **out_data, size_t *out_len) {
    *out_got = 0;
    *out_data = NULL;
    *out_len = 0;
    if (!u || !u->data || u->data_len < 8u) return WP_USBIP_EPROTO;
    const uint8_t *sp = u->data;
    uint8_t rt = sp[0];
    uint8_t req = sp[1];
    uint16_t val = wp_get_u16_le(sp + 2);
    uint16_t idx = wp_get_u16_le(sp + 4);

    if (rt == 0x00u && req == 0x09u) {
        uint64_t now = wp_now_ms();
        bool again = false;
        if (val == 0) rl->configured_at = 0;
        else if (rl->configured_at == 0) rl->configured_at = now;
        else again = (now - rl->configured_at > WP_SETUP_MS);
        WP_LOG_INFO("radio", "SET_CONFIGURATION %u%s", val, again ? " (reset requested)" : "");
        if (again && rl->on_reset) rl->on_reset(rl->reset_ctx);
        return 0;
    }

    if (rt == 0x01u && req == 0x0Bu) {
        int ifn = idx & 0xFF;
        void *ih = wp_winusb_iface_handle(rl->dev, (size_t)ifn);
        if (ih) close_iso_for_iface(rl, ih);
        AcquireSRWLockExclusive(&rl->iso_lock);
        rl->call_audio_ended = false;
        rl->iso_fail_count = 0;
        rl->windows_sends_out = false;
        rl->silence_packets = 0;
        rl->sco_in_have = 0;
        rl->sco_in_skip = 0;
        ReleaseSRWLockExclusive(&rl->iso_lock);
        int err = wp_winusb_set_alternate(rl->dev, ifn, (uint8_t)val);
        WP_LOG_INFO("radio", "SET_INTERFACE %d alt %u: error %d", ifn, val, err);
        return (err == 0) ? 0 : WP_USBIP_EPIPE;
    }

    if (rt == 0x02u && req == 0x01u && val == 0) {
        void *ih = NULL;
        if (wp_winusb_pipe_iface(rl->dev, (uint8_t)idx, &ih)) {
            wp_winusb_reset(ih, (uint8_t)idx);
        }
        return 0;
    }

    if (rt == 0x80u && req == 0x06u &&
        ((val >> 8) == 1 || ((val >> 8) == 2 && wp_winusb_is_function(rl->dev)) ||
         val == (0x0300u | WP_WINUSB_SERIAL_INDEX))) {
        uint8_t str_buf[256];
        const uint8_t *src = NULL;
        size_t slen = 0;
        if ((val >> 8) == 1) {
            src = wp_winusb_device_desc(rl->dev);
            slen = 18;
        } else if ((val >> 8) == 2) {
            src = wp_winusb_config_desc(rl->dev, &slen);
        } else {
            slen = wp_usbip_string_desc(wp_winusb_serial(rl->dev), str_buf, sizeof(str_buf));
            src = str_buf;
        }
        size_t take = (slen < u->length) ? slen : u->length;
        *out_data = (uint8_t *)malloc(take ? take : 1u);
        if (*out_data && take > 0) memcpy(*out_data, src, take);
        *out_len = take;
        *out_got = (uint32_t)take;
        return 0;
    }

    uint64_t setup = wp_get_u64_le(sp);
    uint8_t *buf = NULL;
    uint32_t blen = u->is_in ? u->length : (uint32_t)(u->data_len > 8u ? u->data_len - 8u : 0u);
    if (u->is_in) {
        buf = (uint8_t *)calloc(1, blen ? blen : 1u);
    } else if (blen > 0) {
        buf = (uint8_t *)malloc(blen);
        if (buf) memcpy(buf, u->data + 8, blen);
    }

    void *tmp_ih = NULL;
    if (u->length == 4u && req == (u->is_in ? 0x01u : 0x02u) &&
        ((rt == (u->is_in ? 0xC2u : 0x42u) && !wp_winusb_pipe_iface(rl->dev, (uint8_t)idx, &tmp_ih)) ||
         rt == (u->is_in ? 0xDEu : 0x5Eu))) {
        if (!rl->uhw_logged) {
            rl->uhw_logged = true;
            WP_LOG_INFO("radio", "MediaTek register requests handled in place");
        }
        free(buf);
        if (!u->is_in) { *out_got = u->length; return 0; }
        setup = (setup & ~0xFFFFULL) | 0x63C0ULL;
        buf = (uint8_t *)calloc(1, blen ? blen : 1u);
    }

    uint32_t got = 0;
    int err = wp_winusb_control(rl->dev, setup, buf, blen, &got);
    if (err != 0 && rt == 0x80u && req == 0x06u && val == 0x0300u) {
        size_t take = (4u < u->length) ? 4u : u->length;
        free(buf);
        *out_data = (uint8_t *)malloc(take ? take : 1u);
        if (*out_data && take > 0) memcpy(*out_data, WP_USBIP_ENGLISH_LANGS, take);
        *out_len = take;
        *out_got = (uint32_t)take;
        return 0;
    }
    if (err != 0) {
        free(buf);
        note_error(rl, err);
        return wp_usbip_errno(err);
    }
    if (u->is_in && rt == 0x80u && req == 0x06u && (val >> 8) == 2 && got >= 8u && buf) {
        buf[7] &= (uint8_t)(0xFFu ^ 0x20u);
    }
    *out_got = got;
    if (u->is_in) {
        *out_data = buf;
        *out_len = got;
    } else {
        free(buf);
    }
    return 0;
}

static bool write_internal_acl(wp_radio_link_t *rl, wp_urb_t *u) {
    void *iface = NULL;
    if (!wp_winusb_pipe_iface(rl->dev, rl->acl_out, &iface)) return true;
    if (!wp_hci_try_reserve_own(rl->hci, u->frags, u->frag_count)) return false;

    for (size_t i = 0; i < u->frag_count; i++) {
        uint32_t got = 0;
        int err = wp_winusb_write(iface, rl->acl_out, u->frags[i].data, (uint32_t)u->frags[i].len, &got);
        if (err != 0) {
            for (size_t k = u->frag_count; k > i; k--) {
                wp_hci_unreserve_out(rl->hci, u->frags[k - 1].data, u->frags[k - 1].len);
            }
            note_error(rl, err);
            WP_LOG_WARN("radio", "own ACL packet not sent, error %d", err);
            return true;
        }
        if (u->frags[i].len >= 8u && wp_get_u16_le(u->frags[i].data + 6) == 0x0001u) {
            char hex[96];
            size_t show = u->frags[i].len < 24u ? u->frags[i].len : 24u;
            wp_hex_dump(u->frags[i].data, show, hex, sizeof(hex));
            WP_LOG_INFO("radio", "own signaling packet written: %s (%lu bytes)", hex, (unsigned long)got);
        }
    }
    return true;
}

static void execute_urb(wp_radio_link_t *rl, uint8_t pipe, wp_urb_t *u) {
    InterlockedExchange(&u->running, 1);
    int status = 0;
    uint32_t got = 0;
    uint8_t *result = NULL;
    size_t rlen = 0;
    bool taken = false, ended = false;
    void *iface = NULL;

    if (pipe == 0) {
        status = control_transfer(rl, u, &got, &result, &rlen);
    } else if (!wp_winusb_pipe_iface(rl->dev, pipe, &iface)) {
        status = WP_USBIP_EPIPE;
    } else if (u->is_in) {
        bool events = (pipe == rl->event_pipe);
        bool hci = events || (pipe == rl->acl_in);
        uint8_t *buf = (uint8_t *)malloc(u->length ? u->length : 1u);
        uint8_t *rd = hci ? (uint8_t *)malloc(u->length ? u->length : 1u) : buf;
        if (!buf || !rd) {
            free(buf);
            if (hci) free(rd);
            status = WP_USBIP_EPROTO;
        } else {
            for (;;) {
                if (hci) {
                    if (InterlockedCompareExchange(&u->cancelled, 0, 0)) {
                        status = WP_USBIP_ECONNRESET;
                        break;
                    }
                    size_t q = wp_hci_take(rl->hci, events, buf, u->length, &ended);
                    if (q > 0) {
                        result = buf;
                        rlen = q;
                        got = (uint32_t)q;
                        taken = true;
                        buf = NULL;
                        break;
                    }
                }
                int err = wp_winusb_read(iface, pipe, rd, u->length, &got);
                if (err != 0) {
                    note_error(rl, err);
                    status = wp_usbip_errno(err);
                    break;
                }
                if (!hci) {
                    result = buf;
                    rlen = got;
                    buf = NULL;
                    break;
                }
                if (events) wp_hci_feed_events(rl->hci, rd, got, got < u->length);
                else wp_hci_feed_acl(rl->hci, rd, got);
            }
            if (hci) free(rd);
            free(buf);
        }
    } else {
        bool acl = (pipe == rl->acl_out);
        size_t send_len = u->data_len;
        if (acl && wp_hci_filter_windows_acl(rl->hci, u->data, &send_len)) {
            got = (uint32_t)u->data_len;
        } else if (acl && !wp_hci_reserve_out(rl->hci, u->data, send_len, urb_is_cancelled, u)) {
            InterlockedExchange(&u->running, 0);
            live_take(rl, u->seq, true);
            wp_urb_free(u);
            return;
        } else {
            int err = wp_winusb_write(iface, pipe, u->data, (uint32_t)send_len, &got);
            if (err != 0) {
                if (acl) wp_hci_unreserve_out(rl->hci, u->data, send_len);
                note_error(rl, err);
                status = wp_usbip_errno(err);
            } else if (send_len != u->data_len) {
                got = (uint32_t)u->data_len;
            }
        }
    }

    InterlockedExchange(&u->running, 0);
    AcquireSRWLockExclusive(&u->lock);
    bool was_cancelled = (InterlockedCompareExchange(&u->cancelled, 0, 0) != 0);
    if (was_cancelled) {
        ReleaseSRWLockExclusive(&u->lock);
        if (taken && result) wp_hci_put_back(rl->hci, pipe == rl->event_pipe, result, rlen, ended);
        free(result);
        live_take(rl, u->seq, true);
        wp_urb_free(u);
        return;
    }
    u->completed = true;
    size_t flen = 0;
    uint8_t *frame = wp_usbip_ret(u->seq, status, u->is_in ? (uint32_t)rlen : got,
                                  u->is_in ? result : NULL, u->is_in ? rlen : 0u, &flen);
    ReleaseSRWLockExclusive(&u->lock);
    if (frame) {
        send_frame(rl, frame, flen);
        free(frame);
    }
    free(result);
    live_take(rl, u->seq, true);
    wp_urb_free(u);
}

static void flush_deferred(wp_radio_link_t *rl, wp_urb_t *deferred[64], size_t *dhead, size_t *dcount) {
    while (*dcount > 0) {
        wp_urb_t *du = deferred[*dhead];
        if (!wp_hci_link_exists(rl->hci, (int)du->seq)) {
            wp_urb_free(du);
            *dhead = (*dhead + 1u) % 64u;
            (*dcount)--;
            continue;
        }
        if (wp_hci_must_defer(rl->hci, (int)du->seq) || !write_internal_acl(rl, du)) break;
        wp_urb_free(du);
        *dhead = (*dhead + 1u) % 64u;
        (*dcount)--;
    }
}

static unsigned __stdcall pipe_worker_thread(void *arg) {
    urb_queue_t *q = (urb_queue_t *)arg;
    wp_radio_link_t *rl = q->owner;

    wp_urb_t *deferred[64];
    size_t dhead = 0, dcount = 0;

    for (;;) {
        AcquireSRWLockExclusive(&q->lock);
        while (q->count == 0 && !q->closed) {
            BOOL woken = SleepConditionVariableSRW(&q->cv, &q->lock, dcount > 0 ? 50 : INFINITE, 0);
            if (!woken) break;
        }
        if (q->closed) {
            wp_urb_t *drop[WP_URB_QUEUE_CAP];
            size_t ndrop = 0;
            while (q->count > 0 && ndrop < WP_URB_QUEUE_CAP) {
                drop[ndrop++] = q->items[q->head];
                q->head = (q->head + 1u) % WP_URB_QUEUE_CAP;
                q->count--;
            }
            ReleaseSRWLockExclusive(&q->lock);
            for (size_t i = 0; i < ndrop; i++) {
                if (!drop[i]->is_internal) live_take(rl, drop[i]->seq, true);
                wp_urb_free(drop[i]);
            }
            break;
        }
        wp_urb_t *u = NULL;
        if (q->count > 0) {
            u = q->items[q->head];
            q->head = (q->head + 1u) % WP_URB_QUEUE_CAP;
            q->count--;
        }
        ReleaseSRWLockExclusive(&q->lock);

        if (!u) {
            flush_deferred(rl, deferred, &dhead, &dcount);
            continue;
        }

        if (u->is_internal && q->pipe == 0) {
            for (int i = 0; i < 50; i++) {
                if (InterlockedCompareExchange(&q->closing, 0, 0) != 0) break;
                bool wait_win = (wp_hci_unanswered_ms(rl->hci) > 0 &&
                                 InterlockedCompareExchange64(&rl->commands_arrived, 0, 0) ==
                                 InterlockedCompareExchange64(&rl->commands_run, 0, 0));
                if (!wait_win && !wp_hci_own_command_pending(rl->hci)) break;
                if (rl->stop_ev) (void)WaitForSingleObject(rl->stop_ev, 20);
                else Sleep(20);
            }
            if (InterlockedCompareExchange(&q->closing, 0, 0) != 0 ||
                !rl->dev || !u->data || u->data_len < 10u) {
                wp_urb_free(u);
                break;
            }
            uint16_t op = wp_get_u16_le(u->data + 8);
            wp_hci_own_command_sent(rl->hci, op);
            uint32_t got = 0;
            int err = wp_winusb_control(rl->dev, wp_get_u64_le(u->data), u->data + 8, (uint32_t)(u->data_len - 8u), &got);
            if (err != 0) {
                wp_hci_own_command_failed(rl->hci, op);
                note_error(rl, err);
                WP_LOG_WARN("radio", "own HCI command 0x%04X failed, error %d", op, err);
            }
            wp_urb_free(u);
            continue;
        }

        if (u->is_internal) {
            if (dcount > 0 || wp_hci_must_defer(rl->hci, (int)u->seq) || !write_internal_acl(rl, u)) {
                if (dcount < 64u) {
                    deferred[(dhead + dcount) % 64u] = u;
                    dcount++;
                } else {
                    wp_urb_free(u);
                }
            } else {
                wp_urb_free(u);
            }
            continue;
        }

        while (u->held && wp_hci_call_audio_held(rl->hci) &&
               InterlockedCompareExchange(&q->closing, 0, 0) == 0) {
            if (rl->stop_ev) (void)WaitForSingleObject(rl->stop_ev, 20);
            else Sleep(20);
        }
        bool cmd = (q->pipe == 0 && u->data_len > 8u && u->data[0] == 0x20u);
        for (int i = 0; cmd && wp_hci_own_command_pending(rl->hci) &&
                        InterlockedCompareExchange(&q->closing, 0, 0) == 0 && i < 100; i++) {
            if (rl->stop_ev) (void)WaitForSingleObject(rl->stop_ev, 20);
            else Sleep(20);
        }
        if (InterlockedCompareExchange(&q->closing, 0, 0) != 0) {
            live_take(rl, u->seq, true);
            wp_urb_free(u);
            break;
        }
        if (cmd) InterlockedIncrement64(&rl->commands_run);
        if (InterlockedCompareExchange(&u->cancelled, 0, 0)) {
            live_take(rl, u->seq, true);
            wp_urb_free(u);
            continue;
        }
        execute_urb(rl, q->pipe, u);
        if (dcount > 0) flush_deferred(rl, deferred, &dhead, &dcount);
    }

    while (dcount > 0) {
        wp_urb_free(deferred[dhead]);
        dhead = (dhead + 1u) % 64u;
        dcount--;
    }
    return 0;
}

static urb_queue_t *get_queue(wp_radio_link_t *rl, uint8_t pipe) {
    AcquireSRWLockExclusive(&rl->qmap_lock);
    if (rl->queues_closed) {
        ReleaseSRWLockExclusive(&rl->qmap_lock);
        return NULL;
    }
    for (size_t i = 0; i < rl->queue_count; i++) {
        if (rl->queues[i]->pipe == pipe) {
            urb_queue_t *q = rl->queues[i];
            ReleaseSRWLockExclusive(&rl->qmap_lock);
            return q;
        }
    }
    if (rl->queue_count >= WP_MAX_PIPE_WORKERS) {
        ReleaseSRWLockExclusive(&rl->qmap_lock);
        return NULL;
    }
    urb_queue_t *q = (urb_queue_t *)calloc(1, sizeof(*q));
    if (!q) { ReleaseSRWLockExclusive(&rl->qmap_lock); return NULL; }
    q->pipe = pipe;
    q->owner = rl;
    InitializeSRWLock(&q->lock);
    InitializeConditionVariable(&q->cv);
    rl->queues[rl->queue_count++] = q;
    q->thread = (HANDLE)_beginthreadex(NULL, 0, pipe_worker_thread, q, 0, NULL);
    if (q->thread && (pipe == rl->event_pipe || pipe == rl->acl_in || pipe == rl->acl_out)) {
        SetThreadPriority(q->thread, THREAD_PRIORITY_ABOVE_NORMAL);
    }
    ReleaseSRWLockExclusive(&rl->qmap_lock);
    return q;
}

static void enqueue_urb(wp_radio_link_t *rl, uint8_t pipe, wp_urb_t *u) {
    urb_queue_t *q = get_queue(rl, pipe);
    if (!q) {
        if (!u->is_internal) {
            live_take(rl, u->seq, true);
            if (!InterlockedCompareExchange(&u->cancelled, 0, 0) &&
                !InterlockedCompareExchange(&rl->lost, 0, 0)) {
                size_t flen = 0;
                uint8_t *frame = wp_usbip_ret(u->seq, WP_USBIP_EPIPE, 0, NULL, 0, &flen);
                if (frame) { send_frame(rl, frame, flen); free(frame); }
            }
        }
        wp_urb_free(u);
        return;
    }
    bool accepted = false;
    AcquireSRWLockExclusive(&q->lock);
    if (!q->closed && q->count < WP_URB_QUEUE_CAP) {
        q->items[(q->head + q->count) % WP_URB_QUEUE_CAP] = u;
        q->count++;
        WakeConditionVariable(&q->cv);
        accepted = true;
    }
    ReleaseSRWLockExclusive(&q->lock);
    if (!accepted) {
        if (!u->is_internal) {
            live_take(rl, u->seq, true);
            if (!InterlockedCompareExchange(&u->cancelled, 0, 0) &&
                !InterlockedCompareExchange(&rl->lost, 0, 0)) {
                size_t flen = 0;
                uint8_t *frame = wp_usbip_ret(u->seq, WP_USBIP_EPIPE, 0, NULL, 0, &flen);
                if (frame) { send_frame(rl, frame, flen); free(frame); }
            }
        }
        wp_urb_free(u);
    }
}

void wp_radio_link_send_internal_acl(wp_radio_link_t *rl, uint32_t seq, const wp_hci_fragment_t *frags, size_t count) {
    if (!rl || count == 0) return;
    wp_urb_t *u = wp_urb_alloc();
    if (!u) return;
    u->is_internal = true;
    u->seq = seq;
    u->pipe = rl->acl_out;
    u->frags = (wp_hci_fragment_t *)calloc(count, sizeof(wp_hci_fragment_t));
    if (!u->frags) { wp_urb_free(u); return; }
    for (size_t i = 0; i < count; i++) {
        u->frags[i].data = (uint8_t *)malloc(frags[i].len);
        if (u->frags[i].data) {
            memcpy(u->frags[i].data, frags[i].data, frags[i].len);
            u->frags[i].len = frags[i].len;
        }
    }
    u->frag_count = count;
    enqueue_urb(rl, rl->acl_out, u);
}

void wp_radio_link_send_own_cmd(wp_radio_link_t *rl, const uint8_t *cmd, size_t len) {
    if (!rl || !cmd || len == 0) return;
    wp_urb_t *u = wp_urb_alloc();
    if (!u) return;
    u->pipe = 0;
    u->is_internal = true;
    u->length = (uint32_t)len;
    u->data_len = 8u + len;
    u->data = (uint8_t *)calloc(1, u->data_len);
    if (!u->data) { wp_urb_free(u); return; }
    u->data[0] = 0x20u;
    wp_put_u16_le(u->data + 6, (uint16_t)len);
    memcpy(u->data + 8, cmd, len);
    enqueue_urb(rl, 0, u);
}

static unsigned __stdcall call_audio_end_thread(void *arg) {
    wp_radio_link_t *rl = (wp_radio_link_t *)arg;
    wp_iso_pipe_t *to_close[WP_MAX_PIPE_WORKERS];
    size_t n = 0;
    AcquireSRWLockExclusive(&rl->iso_lock);
    for (size_t i = 0; i < WP_MAX_PIPE_WORKERS; i++) {
        if (rl->iso_pipes[i].used && !(rl->iso_pipes[i].pipe & 0x80u)) {
            to_close[n++] = rl->iso_pipes[i].ip;
            rl->iso_pipes[i].used = false;
            rl->iso_pipes[i].ip = NULL;
        }
    }
    ReleaseSRWLockExclusive(&rl->iso_lock);
    for (size_t i = 0; i < n; i++) wp_iso_close(to_close[i]);
    WP_LOG_INFO("radio", "call audio ended: outgoing call audio stopped");
    if (InterlockedDecrement(&rl->active_helpers) == 0 && rl->helpers_done_ev) {
        SetEvent(rl->helpers_done_ev);
    }
    return 0;
}

void wp_radio_link_on_call_audio_ended(wp_radio_link_t *rl) {
    if (!rl || (rl->stop_ev && WaitForSingleObject(rl->stop_ev, 0) == WAIT_OBJECT_0)) return;
    AcquireSRWLockExclusive(&rl->iso_lock);
    rl->call_audio_ended = true;
    ReleaseSRWLockExclusive(&rl->iso_lock);
    if (InterlockedIncrement(&rl->active_helpers) == 1 && rl->helpers_done_ev) {
        ResetEvent(rl->helpers_done_ev);
    }
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, call_audio_end_thread, rl, 0, NULL);
    if (t) CloseHandle(t);
    else if (InterlockedDecrement(&rl->active_helpers) == 0 && rl->helpers_done_ev) {
        SetEvent(rl->helpers_done_ev);
    }
}

void wp_radio_link_on_call_audio_started(wp_radio_link_t *rl) {
    if (!rl) return;
    AcquireSRWLockExclusive(&rl->iso_lock);
    rl->call_audio_ended = false;
    ReleaseSRWLockExclusive(&rl->iso_lock);
}

static int call_audio_iface_index(wp_radio_link_t *rl) {
    void *hci = NULL;
    if (wp_winusb_pipe_iface(rl->dev, rl->acl_in, &hci)) {
        size_t cnt = wp_winusb_iface_count(rl->dev);
        for (size_t i = 0; i < cnt; i++) {
            if (wp_winusb_iface_handle(rl->dev, i) == hci) return (int)(i + 1);
        }
    }
    return 1;
}

static unsigned __stdcall voice_worker_thread(void *arg) {
    wp_radio_link_t *rl = (wp_radio_link_t *)arg;
    for (;;) {
        AcquireSRWLockExclusive(&rl->iso_lock);
        while (!rl->voice_dirty && !rl->voice_closed) {
            SleepConditionVariableSRW(&rl->voice_cv, &rl->iso_lock, INFINITE, 0);
        }
        if (rl->voice_closed) {
            wp_iso_pipe_t *old_in = rl->voice_in, *old_out = rl->voice_out;
            rl->voice_in = NULL;
            rl->voice_out = NULL;
            rl->voice_active = false;
            ReleaseSRWLockExclusive(&rl->iso_lock);
            wp_iso_close(old_in);
            wp_iso_close(old_out);
            break;
        }
        rl->voice_dirty = false;
        bool wanted_set = rl->voice_wanted_set;
        wp_hci_voice_info_t info = rl->voice_wanted;
        wp_iso_pipe_t *old_in = rl->voice_in, *old_out = rl->voice_out;
        rl->voice_in = NULL;
        rl->voice_out = NULL;
        rl->voice_active = false;
        ReleaseSRWLockExclusive(&rl->iso_lock);

        wp_iso_close(old_in);
        wp_iso_close(old_out);

        AcquireSRWLockExclusive(&rl->iso_lock);
        if (rl->voice_closed) {
            ReleaseSRWLockExclusive(&rl->iso_lock);
            break;
        }
        if (rl->voice_dirty) {
            ReleaseSRWLockExclusive(&rl->iso_lock);
            continue;
        }
        if (!wanted_set || !info.active) {
            wp_winusb_set_alternate(rl->dev, rl->voice_iface, 0);
            WP_LOG_INFO("radio", "voice link stopped: interface %d alt 0; %lld bytes in, SCO packets by status %lld/%lld/%lld/%lld",
                        rl->voice_iface, (long long)rl->voice_bytes,
                        (long long)rl->voice_status[0], (long long)rl->voice_status[1],
                        (long long)rl->voice_status[2], (long long)rl->voice_status[3]);
            ReleaseSRWLockExclusive(&rl->iso_lock);
            continue;
        }

        int idx = call_audio_iface_index(rl);
        if ((size_t)idx >= wp_winusb_iface_count(rl->dev)) {
            ReleaseSRWLockExclusive(&rl->iso_lock);
            continue;
        }
        rl->voice_iface = idx;
        void *ih = wp_winusb_iface_handle(rl->dev, (size_t)idx);

        wp_iso_pipe_t *win_close[WP_MAX_PIPE_WORKERS];
        size_t nwin = 0;
        for (size_t i = 0; i < WP_MAX_PIPE_WORKERS; i++) {
            if (rl->iso_pipes[i].used && wp_iso_iface(rl->iso_pipes[i].ip) == ih) {
                win_close[nwin++] = rl->iso_pipes[i].ip;
                rl->iso_pipes[i].used = false;
                rl->iso_pipes[i].ip = NULL;
            }
        }
        if (nwin > 0) {
            ReleaseSRWLockExclusive(&rl->iso_lock);
            for (size_t i = 0; i < nwin; i++) wp_iso_close(win_close[i]);
            AcquireSRWLockExclusive(&rl->iso_lock);
            if (rl->voice_closed) {
                ReleaseSRWLockExclusive(&rl->iso_lock);
                break;
            }
            if (rl->voice_dirty) {
                ReleaseSRWLockExclusive(&rl->iso_lock);
                continue;
            }
        }

        uint8_t alt = info.transparent ? 6u : 2u;
        int err = wp_winusb_set_alternate(rl->dev, idx, alt);
        static const DWORD busy_delays[] = {
            10u, 10u, 15u, 15u, 20u, 25u, 30u, 40u, 50u, 50u,
            75u, 75u, 100u, 100u, 150u, 150u, 200u, 200u, 200u, 200u
        };
        for (size_t i = 0; err == 170 && i < WP_ARRAY_LEN(busy_delays); i++) {
            Sleep(busy_delays[i]);
            err = wp_winusb_set_alternate(rl->dev, idx, alt);
        }
        if (err != 0 && info.transparent) {
            alt = 1u;
            err = wp_winusb_set_alternate(rl->dev, idx, alt);
        }
        uint8_t pin = 0, pout = 0;
        if (err == 0) wp_winusb_iso_pipes(rl->dev, idx, &pin, &pout);
        if (!pin || !pout) {
            WP_LOG_WARN("radio", "voice link: interface %d alt %u not usable (error %d)", idx, (unsigned)alt, err);
            if (err == 0) wp_winusb_set_alternate(rl->dev, idx, 0);
            ReleaseSRWLockExclusive(&rl->iso_lock);
            continue;
        }
        DWORD oerr = 0;
        rl->voice_in = wp_iso_open(rl->dev, ih, pin, iso_done_cb, rl, false, &oerr);
        rl->voice_out = wp_iso_open(rl->dev, ih, pout, iso_done_cb, rl, !info.transparent, &oerr);
        if (!rl->voice_in || !rl->voice_out) {
            WP_LOG_WARN("radio", "voice link: iso pipes not opened (error %lu)", oerr);
            wp_iso_pipe_t *ti = rl->voice_in, *to = rl->voice_out;
            rl->voice_in = rl->voice_out = NULL;
            wp_winusb_set_alternate(rl->dev, idx, 0);
            ReleaseSRWLockExclusive(&rl->iso_lock);
            wp_iso_close(ti);
            wp_iso_close(to);
            continue;
        }
        rl->voice_active = true;
        rl->voice_cur = info;
        drop_voice_packet(rl);
        rl->voice_failures = 0;
        ZeroMemory(rl->voice_status, sizeof(rl->voice_status));
        rl->voice_bytes = 0;
        rl->voice_lead_due = !info.transparent;
        WP_LOG_INFO("radio", "voice link 0x%03X: interface %d alt %u, pipes 0x%02X/0x%02X",
                    info.handle, idx, (unsigned)alt, pin, pout);
        int nurbs = 8;
        int nframes = info.transparent ? 2 : 8;
        for (int i = 0; i < nurbs; i++) {
            wp_urb_t *u = wp_urb_alloc();
            if (u) {
                u->pipe = pin;
                u->is_in = true;
                u->is_internal = true;
                u->packets = nframes;
                if (wp_iso_submit(rl->voice_in, u) != 0) {
                    wp_urb_free(u);
                }
            }
        }
        ReleaseSRWLockExclusive(&rl->iso_lock);
    }
    return 0;
}

void wp_radio_link_on_voice_link_changed(wp_radio_link_t *rl, const wp_hci_voice_info_t *info) {
    if (!rl) return;
    AcquireSRWLockExclusive(&rl->iso_lock);
    rl->voice_wanted_set = true;
    if (info) rl->voice_wanted = *info;
    else ZeroMemory(&rl->voice_wanted, sizeof(rl->voice_wanted));
    rl->voice_dirty = true;
    WakeConditionVariable(&rl->voice_cv);
    ReleaseSRWLockExclusive(&rl->iso_lock);
}

wp_radio_link_t *wp_radio_link_create(SOCKET client, wp_winusb_dev_t *dev, wp_hci_proxy_t *hci,
                                      wp_radio_reset_cb on_reset, void *ctx) {
    wp_radio_link_t *rl = (wp_radio_link_t *)calloc(1, sizeof(*rl));
    if (!rl) return NULL;
    rl->client = client;
    rl->dev = dev;
    rl->hci = hci;
    rl->on_reset = on_reset;
    rl->reset_ctx = ctx;
    rl->voice_iface = 1;
    InitializeSRWLock(&rl->write_lock);
    InitializeSRWLock(&rl->live_lock);
    InitializeSRWLock(&rl->qmap_lock);
    InitializeSRWLock(&rl->iso_lock);
    InitializeConditionVariable(&rl->voice_cv);
    rl->stop_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    rl->helpers_done_ev = CreateEventW(NULL, TRUE, TRUE, NULL);

    if (dev) {
        size_t clen = 0;
        const uint8_t *cfg = wp_winusb_config_desc(dev, &clen);
        find_hci_pipes(cfg, clen, &rl->event_pipe, &rl->acl_in, &rl->acl_out);
    } else {
        rl->event_pipe = 0x81u;
        rl->acl_in = 0x82u;
        rl->acl_out = 0x02u;
    }
    WP_LOG_INFO("radio", "HCI pipes: events 0x%02X, ACL in 0x%02X, ACL out 0x%02X",
                rl->event_pipe, rl->acl_in, rl->acl_out);
    return rl;
}

void wp_radio_link_run(wp_radio_link_t *rl) {
    rl->voice_thread = (HANDLE)_beginthreadex(NULL, 0, voice_worker_thread, rl, 0, NULL);
    wp_hci_set_sender_active(rl->hci, true);
    wp_hci_set_cmd_sender_active(rl->hci, true);

    uint8_t hdr[48];
    for (;;) {
        if (!wp_sock_read_exact(rl->client, hdr, sizeof(hdr))) break;
        uint32_t cmd = wp_usbip_u32(hdr, 0);
        uint32_t seq = wp_usbip_u32(hdr, 4);
        uint32_t dir = wp_usbip_u32(hdr, 12);
        uint32_t ep  = wp_usbip_u32(hdr, 16);

        if (cmd == WP_USBIP_CMD_UNLINK) {
            uint32_t victim = wp_usbip_u32(hdr, 20);
            wp_urb_t *vu = live_find_ref(rl, victim);
            uint8_t reply[48];
            if (!vu) {
                wp_usbip_ret_unlink(seq, 0, reply);
                send_frame(rl, reply, sizeof(reply));
            } else if (vu->iso_desc) {
                InterlockedExchange(&vu->cancelled, 1);
                AcquireSRWLockShared(&rl->iso_lock);
                for (size_t i = 0; i < WP_MAX_PIPE_WORKERS; i++) {
                    if (rl->iso_pipes[i].used && rl->iso_pipes[i].pipe == vu->pipe) {
                        wp_iso_cancel(rl->iso_pipes[i].ip, vu);
                        break;
                    }
                }
                ReleaseSRWLockShared(&rl->iso_lock);
                wp_usbip_ret_unlink(seq, WP_USBIP_ECONNRESET, reply);
                send_frame(rl, reply, sizeof(reply));
                wp_urb_free(vu);
            } else {
                AcquireSRWLockExclusive(&vu->lock);
                if (vu->completed) {
                    ReleaseSRWLockExclusive(&vu->lock);
                    wp_usbip_ret_unlink(seq, 0, reply);
                    send_frame(rl, reply, sizeof(reply));
                } else {
                    InterlockedExchange(&vu->cancelled, 1);
                    if (InterlockedCompareExchange(&vu->running, 0, 0) && vu->pipe != 0) {
                        void *ih = NULL;
                        if (wp_winusb_pipe_iface(rl->dev, vu->pipe, &ih)) {
                            wp_winusb_abort(ih, vu->pipe);
                        }
                    }
                    ReleaseSRWLockExclusive(&vu->lock);
                    wp_usbip_ret_unlink(seq, WP_USBIP_ECONNRESET, reply);
                    send_frame(rl, reply, sizeof(reply));
                }
                wp_urb_free(vu);
            }
            continue;
        }
        if (cmd != WP_USBIP_CMD_SUBMIT) break;

        uint32_t length = wp_usbip_u32(hdr, 24);
        uint32_t packets = wp_usbip_u32(hdr, 32);
        uint8_t *data = NULL;
        if (dir == 0 && length > 0) {
            data = (uint8_t *)malloc(length);
            if (!data || !wp_sock_read_exact(rl->client, data, length)) { free(data); break; }
        }
        uint8_t pipe = (uint8_t)(ep | (dir == 1u ? 0x80u : 0u));

        if (packets != WP_USBIP_NO_ISO && packets > 0) {
            size_t dsz = (size_t)packets * 16u;
            uint8_t *desc = (uint8_t *)malloc(dsz);
            if (!desc || !wp_sock_read_exact(rl->client, desc, dsz)) { free(data); free(desc); break; }
            if (ep > 15u) { free(data); free(desc); break; }
            wp_urb_t *iu = wp_urb_alloc();
            if (!iu) { free(data); free(desc); break; }
            iu->seq = seq;
            iu->pipe = pipe;
            iu->is_in = (dir == 1u);
            iu->length = length;
            iu->data = data;
            iu->data_len = (dir == 0 && length > 0) ? length : 0u;
            iu->iso_desc = desc;
            iu->packets = (int)packets;
            iu->start_frame = wp_usbip_u32(hdr, 28);
            live_put(rl, seq, iu);

            AcquireSRWLockExclusive(&rl->iso_lock);
            if (!iu->is_in && rl->call_audio_ended) {
                wp_iso_result_t r;
                wp_iso_out_result(iu, &r);
                ReleaseSRWLockExclusive(&rl->iso_lock);
                iso_done_cb(rl, iu, 0, &r);
                wp_iso_result_free(&r);
            } else {
                wp_iso_pipe_t *ip = open_iso_locked(rl, iu->pipe);
                if (!ip) {
                    ReleaseSRWLockExclusive(&rl->iso_lock);
                    iso_done_cb(rl, iu, WP_USBIP_EPIPE, NULL);
                } else {
                    if (!iu->is_in && !rl->windows_sends_out) rl->windows_sends_out = true;
                    int sub_err = wp_iso_submit(ip, iu);
                    ReleaseSRWLockExclusive(&rl->iso_lock);
                    if (sub_err != 0) {
                        iso_done_cb(rl, iu, sub_err, NULL);
                    }
                }
            }
            continue;
        }

        if (ep > 15u) {
            free(data);
            size_t flen = 0;
            uint8_t *frame = wp_usbip_ret(seq, WP_USBIP_EPIPE, 0, NULL, 0, &flen);
            if (frame) { send_frame(rl, frame, flen); free(frame); }
            continue;
        }
        wp_urb_t *u = wp_urb_alloc();
        if (!u) { free(data); break; }
        u->seq = seq;
        u->pipe = (ep == 0) ? 0u : pipe;
        u->is_in = (dir == 1u);
        u->length = length;

        if (ep == 0) {
            size_t dlen = (dir == 0 && length > 0) ? length : 0u;
            u->data_len = 8u + dlen;
            u->data = (uint8_t *)malloc(u->data_len);
            if (!u->data) { free(data); wp_urb_free(u); break; }
            memcpy(u->data, hdr + 40, 8);
            if (dlen > 0 && data) memcpy(u->data + 8, data, dlen);
            free(data);
            if (hdr[40] == 0x20u) {
                wp_hci_rewrite_command(rl->hci, u->data + 8, dlen);
                u->held = wp_hci_on_command(rl->hci, u->data + 8, dlen);
                InterlockedIncrement64(&rl->commands_arrived);
            }
        } else {
            u->data = data;
            u->data_len = (dir == 0 && length > 0) ? length : 0u;
        }

        live_put(rl, seq, u);
        if (ep == 0 && hdr[40] == 0x01u && hdr[41] == 0x0Bu) {
            execute_urb(rl, 0, u);
        } else {
            enqueue_urb(rl, u->pipe, u);
        }
    }

    if (rl->stop_ev) SetEvent(rl->stop_ev);
    wp_hci_set_cmd_sender_active(rl->hci, false);
    wp_hci_set_sender_active(rl->hci, false);
    wp_radio_link_close_socket(rl);

    AcquireSRWLockExclusive(&rl->iso_lock);
    rl->voice_closed = true;
    WakeAllConditionVariable(&rl->voice_cv);
    wp_iso_pipe_t *vi = NULL, *vo = NULL;
    if (!rl->voice_thread) {
        vi = rl->voice_in;
        vo = rl->voice_out;
        rl->voice_in = rl->voice_out = NULL;
        rl->voice_active = false;
    }
    wp_iso_pipe_t *to_close[WP_MAX_PIPE_WORKERS];
    size_t nclose = 0;
    for (size_t i = 0; i < WP_MAX_PIPE_WORKERS; i++) {
        if (rl->iso_pipes[i].used) {
            to_close[nclose++] = rl->iso_pipes[i].ip;
            rl->iso_pipes[i].used = false;
            rl->iso_pipes[i].ip = NULL;
        }
    }
    ReleaseSRWLockExclusive(&rl->iso_lock);
    if (rl->voice_thread) {
        WaitForSingleObject(rl->voice_thread, 5000);
        CloseHandle(rl->voice_thread);
        rl->voice_thread = NULL;
    }
    wp_iso_close(vi);
    wp_iso_close(vo);
    for (size_t i = 0; i < nclose; i++) wp_iso_close(to_close[i]);

    if (rl->dev && !InterlockedCompareExchange(&rl->removing, 0, 0) &&
        !InterlockedCompareExchange(&rl->lost, 0, 0)) {
        size_t if_cnt = wp_winusb_iface_count(rl->dev);
        for (size_t i = 1; i < if_cnt; i++) wp_winusb_set_alternate(rl->dev, (int)i, 0);
    }

    urb_queue_t *local_q[WP_MAX_PIPE_WORKERS];
    size_t local_cnt = 0;
    AcquireSRWLockExclusive(&rl->qmap_lock);
    rl->queues_closed = true;
    local_cnt = rl->queue_count;
    for (size_t i = 0; i < local_cnt; i++) {
        local_q[i] = rl->queues[i];
        rl->queues[i] = NULL;
    }
    rl->queue_count = 0;
    for (size_t i = 0; i < local_cnt; i++) {
        urb_queue_t *q = local_q[i];
        InterlockedExchange(&q->closing, 1);
        AcquireSRWLockExclusive(&q->lock);
        q->closed = true;
        WakeAllConditionVariable(&q->cv);
        ReleaseSRWLockExclusive(&q->lock);
    }
    ReleaseSRWLockExclusive(&rl->qmap_lock);

    HANDLE fh = rl->dev ? wp_winusb_file_handle(rl->dev) : INVALID_HANDLE_VALUE;
    for (size_t i = 0; i < local_cnt; i++) {
        if (rl->dev && local_q[i]->pipe != 0) {
            void *ih = NULL;
            if (wp_winusb_pipe_iface(rl->dev, local_q[i]->pipe, &ih)) {
                wp_winusb_abort(ih, local_q[i]->pipe);
            }
        }
    }
    if (fh && fh != INVALID_HANDLE_VALUE) CancelIoEx(fh, NULL);

    for (size_t i = 0; i < local_cnt; i++) {
        urb_queue_t *q = local_q[i];
        bool exited = true;
        if (q->thread) {
            exited = false;
            for (int attempt = 0; attempt < 16; attempt++) {
                if (WaitForSingleObject(q->thread, 500) == WAIT_OBJECT_0) {
                    exited = true;
                    break;
                }
                if (rl->dev && q->pipe != 0) {
                    void *ih = NULL;
                    if (wp_winusb_pipe_iface(rl->dev, q->pipe, &ih)) wp_winusb_abort(ih, q->pipe);
                }
                if (fh && fh != INVALID_HANDLE_VALUE) CancelIoEx(fh, NULL);
            }
            CloseHandle(q->thread);
            q->thread = NULL;
        }
        if (exited) {
            for (size_t k = 0; k < q->count; k++) {
                wp_urb_t *du = q->items[(q->head + k) % WP_URB_QUEUE_CAP];
                if (!du->is_internal) live_take(rl, du->seq, true);
                wp_urb_free(du);
            }
            free(q);
        } else {
            WP_LOG_WARN("radio", "pipe 0x%02X worker still blocked on teardown; preserving queue to prevent UAF", q->pipe);
            rl->leaked_worker = true;
        }
    }
}

void wp_radio_link_destroy(wp_radio_link_t *rl) {
    if (!rl) return;
    if (rl->stop_ev) SetEvent(rl->stop_ev);
    wp_radio_link_close_socket(rl);
    if (rl->helpers_done_ev) {
        WaitForSingleObject(rl->helpers_done_ev, 5000);
    }
    if (rl->leaked_worker) {
        WP_LOG_WARN("radio", "preserving radio link after leaked worker to prevent UAF");
        return;
    }
    if (rl->helpers_done_ev) CloseHandle(rl->helpers_done_ev);
    if (rl->stop_ev) CloseHandle(rl->stop_ev);
    free(rl);
}
