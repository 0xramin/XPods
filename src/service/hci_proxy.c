#include "service/hci_internal.h"
#include <process.h>

#define WP_OPEN_TIMEOUT_MS      10000u
#define WP_DECLINE_TIMEOUT_MS   5000u
#define WP_SILENT_TIMEOUT_MS    1000u
#define WP_MIC_SETTLE_MS        500u
#define WP_MIC_STOP_RETRY_MS    300u
#define WP_MAX_CALL_AUDIO_HOLD  2000u
#define WP_AIRPODS_POLL_US      3750u
#define WP_MAX_QUEUED_AUDIO     4
#define WP_MAX_QUEUED_VOICE     16
#define WP_DOWNLINK_PACKETS     8u
#define WP_CVSD_MAX_DOWNLINK    (60u * 16u)

static const uint8_t g_stop_mic[12] = {
    0x04, 0x00, 0x04, 0x00, 0x58, 0x00, 0x00, 0x00, 0x02, 0x00, 0x03, 0x01
};
static const uint8_t g_at_error[9] = { '\r', '\n', 'E', 'R', 'R', 'O', 'R', '\r', '\n' };
static const uint8_t g_h2_seq[4] = { 0x08, 0x38, 0xC8, 0xF8 };

static SRWLOCK g_repeats_lock = SRWLOCK_INIT;
static wp_repeat_entry_t g_repeats[128];
static uint64_t g_repeats_since = 0;

/* ---- Shared helper functions ---- */

uint64_t hci_read_bdaddr(const uint8_t *b) {
    uint64_t addr = 0;
    for (int i = 0; i < 6; i++) {
        addr |= ((uint64_t)b[i] << (8 * i));
    }
    return addr;
}

uint16_t hci_next_cid(wp_hci_proxy_t *p) {
    uint16_t cid = p->next_cid;
    p->next_cid = (p->next_cid == 0x7FFFu) ? WP_FIRST_CID : (uint16_t)(p->next_cid + 1u);
    return cid;
}

wp_hci_link_t *hci_find_link_by_handle(wp_hci_proxy_t *p, int handle) {
    for (size_t i = 0; i < WP_MAX_LINKS; i++) {
        if (p->links[i].used && p->links[i].handle == handle) return &p->links[i];
    }
    return NULL;
}

wp_hci_link_t *hci_find_link_by_addr(wp_hci_proxy_t *p, uint64_t addr) {
    for (size_t i = 0; i < WP_MAX_LINKS; i++) {
        if (p->links[i].used && !p->links[i].le && p->links[i].address == addr) return &p->links[i];
    }
    return NULL;
}

static wp_hci_link_t *alloc_link(wp_hci_proxy_t *p, int handle, uint64_t addr, bool le) {
    wp_hci_link_t *slot = hci_find_link_by_handle(p, handle);
    if (!slot) {
        for (size_t i = 0; i < WP_MAX_LINKS; i++) {
            if (!p->links[i].used) { slot = &p->links[i]; break; }
        }
    }
    if (!slot) return NULL;
    free(slot->rx_pdu);
    ZeroMemory(slot, sizeof(*slot));
    slot->used = true;
    slot->handle = handle;
    slot->address = addr;
    slot->le = le;
    slot->next_id = 0xC0u;
    slot->avdtp.own_label = -1;
    return slot;
}

bool hci_has_sco(wp_hci_proxy_t *p, uint64_t addr) {
    for (size_t i = 0; i < WP_MAX_SCO_LINKS; i++) {
        if (p->sco_links[i].used && p->sco_links[i].address == addr) return true;
    }
    return false;
}

static void add_sco(wp_hci_proxy_t *p, int handle, uint64_t addr) {
    for (size_t i = 0; i < WP_MAX_SCO_LINKS; i++) {
        if (p->sco_links[i].used && p->sco_links[i].handle == handle) {
            p->sco_links[i].address = addr;
            return;
        }
    }
    for (size_t i = 0; i < WP_MAX_SCO_LINKS; i++) {
        if (!p->sco_links[i].used) {
            p->sco_links[i].used = true;
            p->sco_links[i].handle = handle;
            p->sco_links[i].address = addr;
            return;
        }
    }
}

static bool remove_sco(wp_hci_proxy_t *p, int handle, uint64_t *out_addr) {
    for (size_t i = 0; i < WP_MAX_SCO_LINKS; i++) {
        if (p->sco_links[i].used && p->sco_links[i].handle == handle) {
            if (out_addr) *out_addr = p->sco_links[i].address;
            p->sco_links[i].used = false;
            return true;
        }
    }
    return false;
}

static size_t sco_count(const wp_hci_proxy_t *p) {
    size_t n = 0;
    for (size_t i = 0; i < WP_MAX_SCO_LINKS; i++) if (p->sco_links[i].used) n++;
    return n;
}

bool hci_counted(const wp_hci_proxy_t *p, const wp_hci_link_t *link) {
    return !link->le || p->le_shared;
}

void hci_for_each_packet(const uint8_t *data, size_t len,
                         void (*cb)(void *ctx, int handle, int pb, const uint8_t *payload, size_t plen),
                         void *ctx) {
    for (size_t at = 0; at + 4u <= len;) {
        uint16_t hdr = wp_get_u16_le(data + at);
        size_t plen = wp_get_u16_le(data + at + 2);
        size_t end = at + 4u + plen;
        if (end > len) end = len;
        cb(ctx, (int)(hdr & 0x0FFFu), (int)((hdr >> 12) & 3u), data + at + 4u, end - at - 4u);
        at += 4u + plen;
    }
}

/* ---- ByteQueue ---- */

void hci_byteq_add(wp_byte_queue_t *q, const uint8_t *data, size_t len) {
    if (len == 0) return;
    wp_byte_chunk_t *c = (wp_byte_chunk_t *)malloc(sizeof(*c));
    if (!c) return;
    c->data = (uint8_t *)malloc(len);
    if (!c->data) { free(c); return; }
    memcpy(c->data, data, len);
    c->len = len;
    c->next = NULL;
    if (q->tail) q->tail->next = c;
    else q->head = c;
    q->tail = c;
}

void hci_byteq_end(wp_byte_queue_t *q) {
    wp_byte_chunk_t *c = (wp_byte_chunk_t *)calloc(1, sizeof(*c));
    if (!c) return;
    if (q->tail) q->tail->next = c;
    else q->head = c;
    q->tail = c;
}

void hci_byteq_clear(wp_byte_queue_t *q) {
    wp_byte_chunk_t *c = q->head;
    while (c) {
        wp_byte_chunk_t *next = c->next;
        free(c->data);
        free(c);
        c = next;
    }
    q->head = NULL;
    q->tail = NULL;
    q->offset = 0;
}

void hci_byteq_put_back(wp_byte_queue_t *q, const uint8_t *data, size_t len, bool ended) {
    if (q->head && q->offset > 0 && q->head->len > q->offset) {
        size_t rem = q->head->len - q->offset;
        memmove(q->head->data, q->head->data + q->offset, rem);
        q->head->len = rem;
        q->offset = 0;
    }
    if (ended) {
        wp_byte_chunk_t *m = (wp_byte_chunk_t *)calloc(1, sizeof(*m));
        if (m) {
            m->next = q->head;
            q->head = m;
            if (!q->tail) q->tail = m;
        }
    }
    if (len > 0) {
        wp_byte_chunk_t *c = (wp_byte_chunk_t *)malloc(sizeof(*c));
        if (c) {
            c->data = (uint8_t *)malloc(len);
            if (c->data) {
                memcpy(c->data, data, len);
                c->len = len;
                c->next = q->head;
                q->head = c;
                if (!q->tail) q->tail = c;
            } else {
                free(c);
            }
        }
    }
}

size_t hci_byteq_take(wp_byte_queue_t *q, uint8_t *dest, size_t cap, bool *out_ended) {
    size_t n = 0;
    if (out_ended) *out_ended = false;
    while (n < cap && q->head) {
        wp_byte_chunk_t *c = q->head;
        if (c->len == 0) {
            q->head = c->next;
            if (!q->head) q->tail = NULL;
            free(c->data);
            free(c);
            if (n > 0) {
                if (out_ended) *out_ended = true;
                break;
            }
            continue;
        }
        size_t avail = c->len - q->offset;
        size_t take = (avail < cap - n) ? avail : (cap - n);
        memcpy(dest + n, c->data + q->offset, take);
        n += take;
        q->offset += take;
        if (q->offset == c->len) {
            q->head = c->next;
            if (!q->head) q->tail = NULL;
            free(c->data);
            free(c);
            q->offset = 0;
        }
    }
    return n;
}

/* ---- AapChannel ---- */

static bool is_aap_audio(const uint8_t *p, size_t len) {
    return len >= 8u && p[0] == 0x04u && p[2] == 0x04u &&
           p[4] == 0x58u && p[5] == 0x00u && p[6] == 0x01u;
}

static wp_aap_channel_t *aap_create(wp_hci_link_t *link, uint16_t local_cid) {
    wp_aap_channel_t *ch = (wp_aap_channel_t *)calloc(1, sizeof(*ch));
    if (!ch) return NULL;
    ch->link = link;
    ch->local_cid = local_cid;
    InitializeSRWLock(&ch->msg_lock);
    InitializeConditionVariable(&ch->msg_cv);
    InitializeSRWLock(&ch->downlink_lock);
    ch->max_downlink = WP_DOWNLINK_PACKETS * 60u;
    ch->opened_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    ch->refcount = 1;
    return ch;
}

void hci_aap_add_ref(wp_aap_channel_t *ch) {
    if (ch) InterlockedIncrement(&ch->refcount);
}

void wp_hci_aap_add_ref(wp_aap_channel_t *ch) {
    hci_aap_add_ref(ch);
}

void wp_hci_aap_release(wp_aap_channel_t *ch) {
    hci_aap_release(ch);
}

bool hci_timer_enter(wp_hci_proxy_t *p) {
    if (!p || InterlockedCompareExchange(&p->shutting_down, 0, 0) != 0) return false;
    if (InterlockedIncrement(&p->active_timers) == 1 && p->timers_done_ev) {
        ResetEvent(p->timers_done_ev);
    }
    if (InterlockedCompareExchange(&p->shutting_down, 0, 0) != 0) {
        hci_timer_leave(p);
        return false;
    }
    return true;
}

void hci_timer_leave(wp_hci_proxy_t *p) {
    if (!p) return;
    if (InterlockedDecrement(&p->active_timers) == 0 && p->timers_done_ev) {
        SetEvent(p->timers_done_ev);
    }
}

bool hci_timer_wait(wp_hci_proxy_t *p, DWORD ms) {
    if (!p || !p->stop_event) return false;
    return WaitForSingleObject(p->stop_event, ms) == WAIT_TIMEOUT &&
           InterlockedCompareExchange(&p->shutting_down, 0, 0) == 0;
}

void hci_aap_release(wp_aap_channel_t *ch) {
    if (!ch) return;
    if (InterlockedDecrement(&ch->refcount) == 0) {
        wp_hci_msg_t *m = ch->msg_head;
        while (m) {
            wp_hci_msg_t *next = m->next;
            free(m->data);
            free(m);
            m = next;
        }
        if (ch->opened_event) CloseHandle(ch->opened_event);
        free(ch->downlink);
        free(ch->silence);
        free(ch);
    }
}

static void aap_post(wp_aap_channel_t *ch, const uint8_t *msg, size_t len) {
    AcquireSRWLockExclusive(&ch->msg_lock);
    if (ch->msg_closed) {
        ReleaseSRWLockExclusive(&ch->msg_lock);
        return;
    }
    wp_hci_msg_t *node = (wp_hci_msg_t *)malloc(sizeof(*node));
    if (node) {
        node->data = (uint8_t *)malloc(len);
        if (node->data) {
            memcpy(node->data, msg, len);
            node->len = len;
            node->next = NULL;
            if (ch->msg_tail) ch->msg_tail->next = node;
            else ch->msg_head = node;
            ch->msg_tail = node;
            WakeConditionVariable(&ch->msg_cv);
        } else {
            free(node);
        }
    }
    ReleaseSRWLockExclusive(&ch->msg_lock);
}

static void aap_deliver(wp_aap_channel_t *ch, const uint8_t *packet, size_t len) {
    if (is_aap_audio(packet, len)) {
        if (InterlockedIncrement(&ch->queued_audio) > WP_MAX_QUEUED_AUDIO) {
            InterlockedDecrement(&ch->queued_audio);
            LONG64 dropped = InterlockedIncrement64(&ch->dropped_audio);
            if (dropped == 1 || (dropped % 100) == 0) {
                WP_LOG_WARN("aap", "app reads mic slower than real time: %lld audio packets dropped", (long long)dropped);
            }
            return;
        }
    }
    uint8_t stack_buf[WP_MAX_AAP_PACKET + 4];
    uint8_t *buf = (len + 1u <= sizeof(stack_buf)) ? stack_buf : (uint8_t *)malloc(len + 1u);
    if (!buf) return;
    buf[0] = WP_MSG_AAP_DATA;
    memcpy(buf + 1, packet, len);
    aap_post(ch, buf, len + 1u);
    if (buf != stack_buf) free(buf);
}

static void aap_send_call_audio(wp_aap_channel_t *ch, bool on) {
    uint8_t msg[2] = { WP_MSG_AAP_CALL_AUDIO, on ? 1u : 0u };
    aap_post(ch, msg, sizeof(msg));
}

static void aap_set_opened(wp_aap_channel_t *ch, int err) {
    if (!ch->opened_done) {
        ch->opened_done = true;
        ch->opened_err = err;
        if (ch->opened_event) SetEvent(ch->opened_event);
    }
}

static void aap_end(wp_aap_channel_t *ch, int err) {
    bool was_opening = !ch->opened_done;
    aap_set_opened(ch, err == 0 ? (int)WP_ERR_NOT_CONNECTED : err);
    if (!was_opening) {
        uint8_t msg[5];
        msg[0] = WP_MSG_AAP_ENDED;
        wp_put_u32_le(msg + 1, (uint32_t)err);
        aap_post(ch, msg, sizeof(msg));
    }
    AcquireSRWLockExclusive(&ch->msg_lock);
    ch->msg_closed = true;
    WakeAllConditionVariable(&ch->msg_cv);
    ReleaseSRWLockExclusive(&ch->msg_lock);
}

static void aap_stamp_locked(wp_aap_channel_t *ch, uint8_t *units, size_t len) {
    if (ch->codec == 2) {
        for (size_t at = 0; at + 1u < len; at += 60u) {
            units[at + 1u] = g_h2_seq[ch->h2];
            ch->h2 = (ch->h2 + 1) % 4;
        }
        return;
    }
    if (ch->codec == 1) return;
    size_t u = 0;
    while (u + 2u <= len && units[u + 1u] > 0 && u + 2u + units[u + 1u] <= len) {
        units[u] = ch->seq++;
        u += 2u + units[u + 1u];
    }
}

void hci_aap_send_voice_state(wp_aap_channel_t *ch, uint8_t state, int codec, int slots, int rx_len, int tx_len) {
    uint8_t m[9];
    m[0] = WP_MSG_VOICE_STATE;
    m[1] = state;
    wp_put_u16_le(m + 2, (uint16_t)codec);
    m[4] = (uint8_t)slots;
    wp_put_u16_le(m + 5, (uint16_t)rx_len);
    wp_put_u16_le(m + 7, (uint16_t)tx_len);

    AcquireSRWLockExclusive(&ch->downlink_lock);
    ch->codec = (state == 1u) ? codec : 0;
    size_t unit_max = (tx_len > 60) ? (size_t)tx_len : 60u;
    ch->max_downlink = (codec == 1) ? WP_CVSD_MAX_DOWNLINK : (WP_DOWNLINK_PACKETS * unit_max);
    if (state != 1u) {
        ch->downlink_len = 0;
        free(ch->silence);
        ch->silence = NULL;
        ch->silence_len = 0;
        WP_LOG_INFO("hfp", "downlink: %lld silent fills, %lld overflow bytes dropped",
                    (long long)ch->silent_fills, (long long)ch->overflow_bytes);
        ch->silent_fills = 0;
        ch->overflow_bytes = 0;
    }
    ReleaseSRWLockExclusive(&ch->downlink_lock);
    aap_post(ch, m, sizeof(m));
}

void hci_aap_send_voice_data(wp_aap_channel_t *ch, const uint8_t *payload, size_t len) {
    if (InterlockedIncrement(&ch->queued_voice) > WP_MAX_QUEUED_VOICE) {
        InterlockedDecrement(&ch->queued_voice);
        LONG64 dropped = InterlockedIncrement64(&ch->dropped_voice);
        if (dropped == 1 || (dropped % 100) == 0) {
            WP_LOG_WARN("hfp", "app reads voice slower than real time: %lld dropped", (long long)dropped);
        }
        return;
    }
    uint8_t stack_buf[512];
    uint8_t *buf = (len + 1u <= sizeof(stack_buf)) ? stack_buf : (uint8_t *)malloc(len + 1u);
    if (!buf) return;
    buf[0] = WP_MSG_VOICE_DATA;
    memcpy(buf + 1, payload, len);
    aap_post(ch, buf, len + 1u);
    if (buf != stack_buf) free(buf);
}

static void dl_append_locked(wp_aap_channel_t *ch, const uint8_t *data, size_t len) {
    if (ch->downlink_len + len > ch->downlink_cap) {
        size_t ncap = (ch->downlink_cap == 0) ? 1024u : ch->downlink_cap;
        while (ncap < ch->downlink_len + len) ncap *= 2u;
        uint8_t *nb = (uint8_t *)realloc(ch->downlink, ncap);
        if (!nb) return;
        ch->downlink = nb;
        ch->downlink_cap = ncap;
    }
    memcpy(ch->downlink + ch->downlink_len, data, len);
    ch->downlink_len += len;
}

void hci_aap_add_downlink(wp_aap_channel_t *ch, const uint8_t *data, size_t len) {
    if (!data || len == 0) return;
    uint8_t *copy = (uint8_t *)malloc(len);
    if (!copy) return;
    memcpy(copy, data, len);

    AcquireSRWLockExclusive(&ch->downlink_lock);
    if (ch->codec != 0) {
        aap_stamp_locked(ch, copy, len);
        dl_append_locked(ch, copy, len);
        if (ch->downlink_len > ch->max_downlink) {
            size_t unit = (ch->silence_len > 0) ? ch->silence_len : 1u;
            size_t excess = ch->downlink_len - ch->max_downlink;
            size_t drop = ((excess + unit - 1u) / unit) * unit;
            if (drop > ch->downlink_len) drop = ch->downlink_len;
            memmove(ch->downlink, ch->downlink + drop, ch->downlink_len - drop);
            ch->downlink_len -= drop;
            ch->overflow_bytes += (int64_t)drop;
        }
    }
    ReleaseSRWLockExclusive(&ch->downlink_lock);
    free(copy);
}

void hci_aap_set_silence(wp_aap_channel_t *ch, const uint8_t *unit, size_t len) {
    AcquireSRWLockExclusive(&ch->downlink_lock);
    free(ch->silence);
    ch->silence = NULL;
    ch->silence_len = 0;
    if (unit && len > 0) {
        ch->silence = (uint8_t *)malloc(len);
        if (ch->silence) {
            memcpy(ch->silence, unit, len);
            ch->silence_len = len;
        }
    }
    ReleaseSRWLockExclusive(&ch->downlink_lock);
}

size_t hci_aap_take_downlink(wp_aap_channel_t *ch, uint8_t *out, size_t length) {
    memset(out, 0, length);
    AcquireSRWLockExclusive(&ch->downlink_lock);
    if (ch->downlink_len < length && ch->silence_len > 0) {
        ch->silent_fills++;
    }
    uint8_t tmp[512];
    while (ch->downlink_len < length && ch->silence && ch->silence_len > 0) {
        uint8_t *u = (ch->silence_len <= sizeof(tmp)) ? tmp : (uint8_t *)malloc(ch->silence_len);
        if (!u) break;
        memcpy(u, ch->silence, ch->silence_len);
        aap_stamp_locked(ch, u, ch->silence_len);
        dl_append_locked(ch, u, ch->silence_len);
        if (u != tmp) free(u);
    }
    size_t n = (length < ch->downlink_len) ? length : ch->downlink_len;
    if (n > 0) {
        memcpy(out, ch->downlink, n);
        memmove(ch->downlink, ch->downlink + n, ch->downlink_len - n);
        ch->downlink_len -= n;
    }
    ReleaseSRWLockExclusive(&ch->downlink_lock);
    return length;
}

uint8_t *wp_hci_aap_next_msg(wp_hci_proxy_t *p, wp_aap_channel_t *ch, size_t *out_len) {
    (void)p;
    AcquireSRWLockExclusive(&ch->msg_lock);
    while (!ch->msg_head && !ch->msg_closed) {
        SleepConditionVariableSRW(&ch->msg_cv, &ch->msg_lock, INFINITE, 0);
    }
    wp_hci_msg_t *m = ch->msg_head;
    if (!m) {
        ReleaseSRWLockExclusive(&ch->msg_lock);
        return NULL;
    }
    ch->msg_head = m->next;
    if (!ch->msg_head) ch->msg_tail = NULL;
    ReleaseSRWLockExclusive(&ch->msg_lock);

    uint8_t *data = m->data;
    if (out_len) *out_len = m->len;
    free(m);
    return data;
}

void wp_hci_aap_msg_sent(wp_hci_proxy_t *p, wp_aap_channel_t *ch, uint8_t *msg, size_t len) {
    (void)p;
    if (msg && len > 1u && msg[0] == WP_MSG_AAP_DATA && is_aap_audio(msg + 1, len - 1u)) {
        InterlockedDecrement(&ch->queued_audio);
    } else if (msg && len > 0u && msg[0] == WP_MSG_VOICE_DATA) {
        InterlockedDecrement(&ch->queued_voice);
    }
    free(msg);
}

/* ---- Logging helpers ---- */

static bool carries_key(uint16_t op) {
    return op == 0x040Bu || op == 0x040Du || op == 0x0430u || op == 0x0445u ||
           op == 0x0C11u ||
           op == 0x2017u || op == 0x2019u || op == 0x201Au || op == 0x2027u;
}

bool wp_hci_opcode_carries_key(uint16_t op) {
    return carries_key(op);
}

static bool answer_carries_secret(uint16_t op) {
    return op == 0x0C57u || op == 0x0C7Du || op == 0x2017u || op == 0x2018u;
}

static bool first_of_kind(const char *kind) {
    AcquireSRWLockExclusive(&g_repeats_lock);
    uint64_t now = wp_now_ms();
    if (g_repeats_since == 0) g_repeats_since = now;
    uint64_t elapsed = now - g_repeats_since;
    if (elapsed >= 60000u) {
        for (size_t i = 0; i < WP_ARRAY_LEN(g_repeats); i++) {
            if (g_repeats[i].used && g_repeats[i].count > 0) {
                WP_LOG_INFO("hci", "%s x%d in the last %llu s",
                            g_repeats[i].key, g_repeats[i].count, (unsigned long long)(elapsed / 1000u));
                g_repeats[i].count = 0;
            }
        }
        g_repeats_since = now;
    }
    for (size_t i = 0; i < WP_ARRAY_LEN(g_repeats); i++) {
        if (g_repeats[i].used && strcmp(g_repeats[i].key, kind) == 0) {
            g_repeats[i].count++;
            ReleaseSRWLockExclusive(&g_repeats_lock);
            return false;
        }
    }
    for (size_t i = 0; i < WP_ARRAY_LEN(g_repeats); i++) {
        if (!g_repeats[i].used) {
            g_repeats[i].used = true;
            strncpy_s(g_repeats[i].key, sizeof(g_repeats[i].key), kind, _TRUNCATE);
            g_repeats[i].count = 0;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_repeats_lock);
    return true;
}

static void log_event(const uint8_t *e, size_t len) {
    if (len == 0) return;
    if (e[0] == 0x13u || (e[0] == 0x3Eu && len >= 3u && (e[2] == 0x02u || e[2] == 0x0Bu || e[2] == 0x0Du))) {
        return;
    }
    bool secret = (e[0] == 0x15u || e[0] == 0x18u || (e[0] == 0x3Eu && len >= 3u && e[2] == 0x09u));
    char hex[128];
    if (e[0] == 0x0Eu && len >= 6u) {
        uint16_t op = wp_get_u16_le(e + 3);
        char kind[32];
        snprintf(kind, sizeof(kind), "command complete 0x%04X", op);
        if (e[5] != 0u || first_of_kind(kind)) {
            if (answer_carries_secret(op)) {
                WP_LOG_INFO("hci", "%s status %u (return parameters not logged)", kind, (unsigned)e[5]);
            } else {
                size_t dlen = len - 6u;
                if (dlen > 32u) dlen = 32u;
                wp_hex_dump(e + 6, dlen, hex, sizeof(hex));
                WP_LOG_INFO("hci", "%s status %u %s", kind, (unsigned)e[5], hex);
            }
        }
    } else if (e[0] == 0x0Fu && len >= 6u) {
        uint16_t op = wp_get_u16_le(e + 4);
        char kind[32];
        snprintf(kind, sizeof(kind), "command status 0x%04X", op);
        if (e[2] != 0u || first_of_kind(kind)) {
            WP_LOG_INFO("hci", "%s status %u", kind, (unsigned)e[2]);
        }
    } else {
        char kind[32];
        if (e[0] == 0x3Eu && len >= 3u) snprintf(kind, sizeof(kind), "event 0x%02X/%02X", e[0], e[2]);
        else snprintf(kind, sizeof(kind), "event 0x%02X", e[0]);
        bool always = (e[0] == 0x03u || e[0] == 0x05u || e[0] == 0x08u || e[0] == 0x10u ||
                       e[0] == 0x12u || e[0] == 0x2Cu || e[0] == 0x30u);
        if (always || first_of_kind(kind)) {
            if (secret) {
                WP_LOG_INFO("hci", "%s (parameters not logged)", kind);
            } else {
                size_t dlen = (len > 2u) ? (len - 2u) : 0u;
                if (dlen > 32u) dlen = 32u;
                wp_hex_dump(len > 2u ? e + 2 : e, dlen, hex, sizeof(hex));
                WP_LOG_INFO("hci", "%s %s", kind, hex);
            }
        }
    }
}

/* ---- Owners ring helpers ---- */

static void owners_push(wp_hci_link_t *l, bool ours) {
    if (l->owners_count >= WP_MAX_OWNERS) return;
    size_t idx = (l->owners_head + l->owners_count) % WP_MAX_OWNERS;
    l->owners[idx] = ours ? 1u : 0u;
    l->owners_count++;
}

static bool owners_pop_front(wp_hci_link_t *l, bool *out_ours) {
    if (l->owners_count == 0) return false;
    if (out_ours) *out_ours = (l->owners[l->owners_head] != 0u);
    l->owners_head = (l->owners_head + 1u) % WP_MAX_OWNERS;
    l->owners_count--;
    return true;
}

static bool owners_pop_back(wp_hci_link_t *l) {
    if (l->owners_count == 0) return false;
    l->owners_count--;
    return true;
}

/* ---- L2CAP / Signaling ---- */

static void put_cids(uint8_t out[4], uint16_t a, uint16_t b) {
    wp_put_u16_le(out, a);
    wp_put_u16_le(out + 2, b);
}

void hci_send_l2cap(wp_hci_proxy_t *p, wp_hci_link_t *link, uint16_t cid, const uint8_t *payload, size_t len) {
    if (!p->sender_active || !p->cbs.send_acl) return;
    size_t l2_len = 4u + len;
    uint8_t stack_l2[2048];
    uint8_t *l2 = (l2_len <= sizeof(stack_l2)) ? stack_l2 : (uint8_t *)malloc(l2_len);
    if (!l2) return;
    wp_put_u16_le(l2, (uint16_t)len);
    wp_put_u16_le(l2 + 2, cid);
    if (len > 0 && payload) memcpy(l2 + 4, payload, len);

    wp_hci_fragment_t frags[WP_HCI_MAX_FRAGMENTS];
    size_t fcount = 0;
    size_t max_acl = (p->acl_max_length > 0) ? (size_t)p->acl_max_length : 1021u;

    for (size_t off = 0; off < l2_len && fcount < WP_HCI_MAX_FRAGMENTS; off += max_acl) {
        size_t n = (l2_len - off < max_acl) ? (l2_len - off) : max_acl;
        uint8_t *acl = (uint8_t *)malloc(4u + n);
        if (!acl) break;
        uint16_t pb = (off == 0) ? 0u : 1u;
        wp_put_u16_le(acl, (uint16_t)(link->handle | (pb << 12)));
        wp_put_u16_le(acl + 2, (uint16_t)n);
        memcpy(acl + 4, l2 + off, n);
        frags[fcount].data = acl;
        frags[fcount].len = 4u + n;
        fcount++;
    }
    if (l2 != stack_l2) free(l2);
    if (fcount > 0) {
        p->cbs.send_acl(p->cbs.ctx, (uint32_t)link->handle, frags, fcount);
    }
    for (size_t i = 0; i < fcount; i++) free(frags[i].data);
}

static void send_cmd_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, uint8_t code, uint8_t id,
                            const uint8_t *data, size_t len) {
    uint8_t buf[128];
    if (4u + len > sizeof(buf)) return;
    buf[0] = code;
    buf[1] = id;
    wp_put_u16_le(buf + 2, (uint16_t)len);
    if (len > 0 && data) memcpy(buf + 4, data, len);
    hci_send_l2cap(p, link, 0x0001u, buf, 4u + len);
}

static void req_put(wp_hci_link_t *link, uint8_t id, wp_aap_channel_t *ch, uint8_t code, uint16_t cid) {
    for (size_t i = 0; i < WP_MAX_PENDING_REQS; i++) {
        if (link->reqs[i].used && link->reqs[i].id == id) {
            link->reqs[i].ch = ch; link->reqs[i].code = code; link->reqs[i].cid = cid;
            return;
        }
    }
    for (size_t i = 0; i < WP_MAX_PENDING_REQS; i++) {
        if (!link->reqs[i].used) {
            link->reqs[i].used = true;
            link->reqs[i].id = id;
            link->reqs[i].ch = ch;
            link->reqs[i].code = code;
            link->reqs[i].cid = cid;
            return;
        }
    }
}

static wp_hci_req_t *req_get(wp_hci_link_t *link, uint8_t id) {
    for (size_t i = 0; i < WP_MAX_PENDING_REQS; i++) {
        if (link->reqs[i].used && link->reqs[i].id == id) return &link->reqs[i];
    }
    return NULL;
}

static size_t req_count(const wp_hci_link_t *link) {
    size_t n = 0;
    for (size_t i = 0; i < WP_MAX_PENDING_REQS; i++) if (link->reqs[i].used) n++;
    return n;
}

static void signal_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_aap_channel_t *ch,
                          uint8_t code, const uint8_t *data, size_t len, uint16_t local_cid) {
    uint8_t id = link->next_id;
    link->next_id = (link->next_id == 0xFFu) ? 0xC0u : (uint8_t)(link->next_id + 1u);
    uint16_t cid = (code == 0x06u && len >= 4u) ? wp_get_u16_le(data + 2) : (ch ? ch->local_cid : local_cid);
    req_put(link, id, ch, code, cid);
    {
        char mac[13], hex[48];
        wp_format_mac_compact(link->address, mac);
        wp_hex_dump(data, len < 12u ? len : 12u, hex, sizeof(hex));
        WP_LOG_INFO("aap", "%s: sending signaling 0x%02X id 0x%02X %s", mac, code, id, hex);
    }
    send_cmd_locked(p, link, code, id, data, len);
}

static void connect_aap_locked(wp_hci_proxy_t *p, wp_aap_channel_t *ch) {
    ch->request_sent = true;
    uint8_t cids[4];
    put_cids(cids, WP_AAP_PSM, ch->local_cid);
    signal_locked(p, ch->link, ch, 0x02u, cids, sizeof(cids), ch->local_cid);
}

static void drop_channel_locked(wp_aap_channel_t *ch) {
    ch->is_open = false;
    if (ch->link && ch->link->aap == ch) {
        ch->link->aap = NULL;
        ch->link->mic_streaming = false;
        ch->link->mic_reported = false;
        hci_aap_release(ch);
    }
}

static void end_channel_locked(wp_hci_link_t *link, int error) {
    if (link->aap) {
        wp_aap_channel_t *ch = link->aap;
        aap_end(ch, error);
        drop_channel_locked(ch);
    }
}

static void check_open_locked(wp_aap_channel_t *ch) {
    if (ch->remote_configured && ch->local_configured && !ch->is_open) {
        ch->is_open = true;
        aap_set_opened(ch, 0);
        if (ch->link && ch->link->call_audio) {
            aap_send_call_audio(ch, true);
        }
    }
}

static void set_call_audio_locked(wp_hci_link_t *link, bool on, const char *why) {
    if (link->call_audio == on) return;
    link->call_audio = on;
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("hci", "%s: call audio %s (%s)", mac, on ? "starting" : "ended", why);
    if (link->aap && link->aap->is_open) {
        aap_send_call_audio(link->aap, on);
    }
}

static void stop_mic_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, uint64_t now) {
    if (!link->aap || !link->aap->is_open) return;
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("aap", "%s: mic STOP before call audio setup", mac);
    hci_send_l2cap(p, link, link->aap->remote_cid, g_stop_mic, sizeof(g_stop_mic));
    link->mic_streaming = false;
    link->mic_changed_at = now;
    link->mic_stop_sent_at = now;
}

static bool hold_for_mic_locked(wp_hci_proxy_t *p, wp_hci_link_t *link) {
    uint64_t now = wp_now_ms();
    if (link->mic_streaming || link->mic_reported) {
        stop_mic_locked(p, link, now);
    }
    if (!link->mic_reported && (link->mic_changed_at == 0 || now - link->mic_changed_at >= WP_MIC_SETTLE_MS)) {
        return false;
    }
    p->held_call_audio = link;
    p->held_since = now;
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("hci", "%s: call audio setup held until mic is off", mac);
    return true;
}

/* ---- Hands-Free Decline ---- */

typedef struct decline_timeout_ctx {
    wp_hci_proxy_t *p;
    int handle;
    uint64_t address;
    wp_hf_decline_t *d;
    DWORD delay_ms;
} decline_timeout_ctx_t;

static unsigned __stdcall decline_timeout_thread(void *arg) {
    decline_timeout_ctx_t *tc = (decline_timeout_ctx_t *)arg;
    wp_hci_proxy_t *p = tc->p;
    if (hci_timer_wait(p, tc->delay_ms)) {
        AcquireSRWLockExclusive(&p->gate);
        wp_hci_link_t *link = hci_find_link_by_handle(p, tc->handle);
        if (link && link->address == tc->address && link->decline == tc->d &&
            tc->d->step != WP_DECLINE_CLOSING &&
            !(tc->d->has_gateway && tc->d->step == WP_DECLINE_OPEN)) {
            char mac[13];
            wp_format_mac_compact(link->address, mac);
            WP_LOG_WARN("hfp", "%s: Hands-Free decline timed out (step %d): closing", mac, (int)tc->d->step);
            hci_close_decline_locked(p, link, tc->d);
        }
        ReleaseSRWLockExclusive(&p->gate);
    }
    free(tc);
    hci_timer_leave(p);
    return 0;
}

static void schedule_decline_timeout(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_hf_decline_t *d, DWORD delay_ms) {
    if (!hci_timer_enter(p)) return;
    decline_timeout_ctx_t *tc = (decline_timeout_ctx_t *)malloc(sizeof(*tc));
    if (!tc) { hci_timer_leave(p); return; }
    tc->p = p;
    tc->handle = link->handle;
    tc->address = link->address;
    tc->d = d;
    tc->delay_ms = delay_ms;
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, decline_timeout_thread, tc, 0, NULL);
    if (t) CloseHandle(t);
    else { free(tc); hci_timer_leave(p); }
}

void hci_connect_decline_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_hf_decline_t *d) {
    d->step = WP_DECLINE_CONNECTING;
    uint8_t cids[4];
    put_cids(cids, WP_RFCOMM_PSM, d->local_cid);
    signal_locked(p, link, NULL, 0x02u, cids, sizeof(cids), d->local_cid);
    schedule_decline_timeout(p, link, d, WP_DECLINE_TIMEOUT_MS);
}

void hci_close_decline_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_hf_decline_t *d) {
    if (d->step == WP_DECLINE_CLOSING) return;
    hci_voice_stop(p, link, "Hands-Free closing");
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("hfp", "%s: Hands-Free decline: closing RFCOMM channel", mac);
    d->step = WP_DECLINE_CLOSING;
    if (d->remote_cid == 0) {
        hci_voice_decline_ended(p, link, d);
        return;
    }
    uint8_t cids[4];
    put_cids(cids, d->remote_cid, d->local_cid);
    signal_locked(p, link, NULL, 0x06u, cids, sizeof(cids), d->local_cid);
}

static void prepare_decline_locked(wp_hci_proxy_t *p, wp_hci_link_t *link) {
    wp_bt_services_t svc = wp_bt_registry_read_services(link->address);
    link->aap_device = svc.aap;
    if (!svc.aap || wp_bt_registry_hands_free_enabled(p->local_address, link->address) != 0) {
        return;
    }
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    if (svc.hands_free_channel == 0) {
        WP_LOG_INFO("hfp", "%s: Hands-Free off in Windows, no cached channel", mac);
        return;
    }
    bool hd = p->cbs.hd_voice_on ? p->cbs.hd_voice_on(p->cbs.ctx, link->address) : false;
    wp_hf_decline_t *d = (wp_hf_decline_t *)calloc(1, sizeof(*d));
    if (!d) return;
    d->local_cid = hci_next_cid(p);
    d->dlci = (uint8_t)(svc.hands_free_channel << 1);
    d->has_gateway = hd;
    if (hd) wp_hfp_ag_init(&d->gateway);
    link->decline = d;
    WP_LOG_INFO("hfp", "%s: %s on RFCOMM channel %u once encrypted",
                mac, hd ? "HD voice: running Hands-Free" : "Hands-Free off: declining",
                (unsigned)svc.hands_free_channel);
}

static void on_decline_frame_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_hf_decline_t *d,
                                    const uint8_t *frame, size_t len) {
    uint8_t dlci = 0, ctrl = 0;
    const uint8_t *info = NULL;
    size_t info_len = 0;
    if (!wp_rfcomm_try_parse(frame, len, &dlci, &ctrl, &info, &info_len)) return;
    if (!d->has_gateway || dlci != d->dlci || ctrl != WP_RFCOMM_UIH) {
        char mac[13];
        wp_format_mac_compact(link->address, mac);
        WP_LOG_INFO("hfp", "%s: RFCOMM in: DLC %u, control 0x%02X, %zu bytes, step %d",
                    mac, (unsigned)dlci, (unsigned)ctrl, info_len, (int)d->step);
    }

    if (dlci == d->dlci) d->remote_credits += wp_rfcomm_credits(frame, len);

    uint8_t out[256];
    size_t olen = 0;

    if (ctrl == WP_RFCOMM_UA && dlci == 0u && d->step == WP_DECLINE_MUX) {
        d->step = WP_DECLINE_PN;
        olen = wp_rfcomm_param_neg(d->dlci, out, sizeof(out));
        if (olen) hci_send_l2cap(p, link, d->remote_cid, out, olen);
    } else if (ctrl == WP_RFCOMM_UIH && dlci == 0u && d->step == WP_DECLINE_PN &&
               info_len >= 1u && (info[0] >> 2) == WP_RFCOMM_PN_TYPE && (info[0] & 0x02u) == 0u) {
        d->remote_credits = (info_len >= 10u) ? info[9] : 0;
        d->step = WP_DECLINE_DLC;
        olen = wp_rfcomm_command(d->dlci, WP_RFCOMM_SABM, out, sizeof(out));
        if (olen) hci_send_l2cap(p, link, d->remote_cid, out, olen);
    } else if (ctrl == WP_RFCOMM_UA && dlci == d->dlci && d->step == WP_DECLINE_DLC) {
        d->step = WP_DECLINE_OPEN;
        olen = wp_rfcomm_modem_status(d->dlci, out, sizeof(out));
        if (olen) hci_send_l2cap(p, link, d->remote_cid, out, olen);
        if (!d->has_gateway) schedule_decline_timeout(p, link, d, WP_SILENT_TIMEOUT_MS);
    } else if (ctrl == WP_RFCOMM_UIH && dlci == d->dlci && d->step == WP_DECLINE_OPEN && info_len > 0 && d->has_gateway) {
        hci_voice_on_gateway_data(p, link, d, info, info_len);
    } else if ((ctrl == WP_RFCOMM_UA || ctrl == WP_RFCOMM_DM) && dlci == d->dlci &&
               (d->step == WP_DECLINE_DLC || d->step == WP_DECLINE_CLOSING_DLC)) {
        d->step = WP_DECLINE_CLOSING_MUX;
        olen = wp_rfcomm_command(0u, WP_RFCOMM_DISC, out, sizeof(out));
        if (olen) hci_send_l2cap(p, link, d->remote_cid, out, olen);
    } else if ((ctrl == WP_RFCOMM_UA || ctrl == WP_RFCOMM_DM) && dlci == 0u &&
               (d->step == WP_DECLINE_MUX || d->step == WP_DECLINE_CLOSING_MUX)) {
        hci_close_decline_locked(p, link, d);
    } else if (ctrl == WP_RFCOMM_DISC) {
        olen = wp_rfcomm_response(dlci, WP_RFCOMM_UA, out, sizeof(out));
        if (olen) hci_send_l2cap(p, link, d->remote_cid, out, olen);
        if (dlci == 0u) {
            hci_close_decline_locked(p, link, d);
        } else if (dlci == d->dlci && d->step == WP_DECLINE_OPEN) {
            d->step = WP_DECLINE_CLOSING_MUX;
            olen = wp_rfcomm_command(0u, WP_RFCOMM_DISC, out, sizeof(out));
            if (olen) hci_send_l2cap(p, link, d->remote_cid, out, olen);
        }
    } else if (ctrl == WP_RFCOMM_UIH && dlci == 0u && info_len >= 1u && (info[0] & 0x02u) != 0u) {
        if (info_len <= 128u) {
            uint8_t ans[128];
            memcpy(ans, info, info_len);
            ans[0] &= 0xFDu;
            olen = wp_rfcomm_data(0u, ans, info_len, out, sizeof(out));
            if (olen) hci_send_l2cap(p, link, d->remote_cid, out, olen);
        }
    } else if (ctrl == WP_RFCOMM_UIH && dlci == d->dlci && d->step == WP_DECLINE_OPEN && info_len > 0) {
        char mac[13];
        wp_format_mac_compact(link->address, mac);
        WP_LOG_INFO("hfp", "%s: Hands-Free decline: first command (%zu bytes) answered ERROR, closing", mac, info_len);
        olen = wp_rfcomm_data(d->dlci, g_at_error, sizeof(g_at_error), out, sizeof(out));
        if (olen) hci_send_l2cap(p, link, d->remote_cid, out, olen);
        d->step = WP_DECLINE_CLOSING_DLC;
        olen = wp_rfcomm_command(d->dlci, WP_RFCOMM_DISC, out, sizeof(out));
        if (olen) hci_send_l2cap(p, link, d->remote_cid, out, olen);
    }
}

/* ---- Signaling Routing ---- */

static bool refuses_rfcomm_locked(wp_hci_proxy_t *p, wp_hci_link_t *link) {
    return link->aap_device && (wp_bt_registry_hands_free_enabled(p->local_address, link->address) == 0);
}

static bool has_several_commands(const uint8_t *head, size_t len) {
    return len >= 12u && wp_get_u16_le(head + 4) > 4u + wp_get_u16_le(head + 10);
}

static bool signaling_is_ours(wp_hci_proxy_t *p, wp_hci_link_t *link, const uint8_t *sig, size_t len) {
    if (len < 4u) return false;
    uint8_t code = sig[0];
    uint8_t id = sig[1];
    if (code == 0x01u || code == 0x03u || code == 0x05u || code == 0x07u) {
        wp_hci_req_t *req = req_get(link, id);
        if (!req) return false;
        if (code == 0x01u) return true;
        size_t at = (code == 0x05u) ? 4u : 6u;
        return (code == (uint8_t)(req->code + 1u)) && len >= at + 2u && wp_get_u16_le(sig + at) == req->cid;
    }
    if (code == 0x02u) {
        return len >= 8u && wp_get_u16_le(sig + 4) == WP_RFCOMM_PSM && refuses_rfcomm_locked(p, link);
    }
    if ((code != 0x04u && code != 0x06u) || len < 6u) return false;
    uint16_t dcid = wp_get_u16_le(sig + 4);
    return (link->aap && dcid == link->aap->local_cid) || (link->decline && dcid == link->decline->local_cid);
}

static void on_signaling_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, const uint8_t *sig, size_t len) {
    uint8_t code = sig[0];
    uint8_t id = sig[1];
    const uint8_t *d = sig + 4u;
    size_t dlen = len - 4u;
    wp_aap_channel_t *ch = link->aap;
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    {
        char hex[48];
        wp_hex_dump(d, dlen < 12u ? dlen : 12u, hex, sizeof(hex));
        WP_LOG_INFO("aap", "%s: signaling 0x%02X id 0x%02X %s", mac, code, id, hex);
    }

    switch (code) {
    case 0x03u:
        if (dlen >= 8u) {
            uint16_t result = wp_get_u16_le(d + 4);
            if (result == 1u) return;
            wp_hci_req_t *req = req_get(link, id);
            if (!req) return;
            wp_hci_req_t copy = *req;
            req->used = false;
            if (!copy.ch && link->decline && copy.cid == link->decline->local_cid) {
                if (result != 0u) {
                    WP_LOG_INFO("hfp", "%s: Hands-Free decline refused, result %u", mac, result);
                    hci_voice_decline_ended(p, link, link->decline);
                } else {
                    uint16_t rcid = wp_get_u16_le(d);
                    link->decline->remote_cid = rcid;
                    uint8_t cfg[4] = { (uint8_t)rcid, (uint8_t)(rcid >> 8), 0, 0 };
                    signal_locked(p, link, NULL, 0x04u, cfg, sizeof(cfg), link->decline->local_cid);
                }
                return;
            }
            if (!copy.ch) {
                if (copy.code == 0x02u && result == 0u) {
                    uint8_t cids[4];
                    put_cids(cids, wp_get_u16_le(d), copy.cid);
                    signal_locked(p, link, NULL, 0x06u, cids, sizeof(cids), copy.cid);
                }
                return;
            }
            if (copy.ch != ch) {
                if (result == 0u) {
                    uint8_t cids[4];
                    put_cids(cids, wp_get_u16_le(d), copy.ch->local_cid);
                    signal_locked(p, link, NULL, 0x06u, cids, sizeof(cids), copy.ch->local_cid);
                }
                return;
            }
            if (result != 0u) {
                WP_LOG_WARN("aap", "%s: connection refused, result %u", mac, result);
                aap_end(ch, (int)WP_ERR_REFUSED);
                drop_channel_locked(ch);
                return;
            }
            ch->remote_cid = wp_get_u16_le(d);
            uint8_t cfg[8] = {
                (uint8_t)ch->remote_cid, (uint8_t)(ch->remote_cid >> 8), 0, 0,
                0x01u, 2u, (uint8_t)(WP_OUR_MTU & 0xFFu), (uint8_t)(WP_OUR_MTU >> 8)
            };
            signal_locked(p, link, ch, 0x04u, cfg, sizeof(cfg), ch->local_cid);
        }
        break;
    case 0x04u:
        if (dlen >= 2u && link->decline && wp_get_u16_le(d) == link->decline->local_cid) {
            uint8_t rsp[6] = { (uint8_t)link->decline->remote_cid, (uint8_t)(link->decline->remote_cid >> 8), 0, 0, 0, 0 };
            send_cmd_locked(p, link, 0x05u, id, rsp, sizeof(rsp));
            link->decline->remote_configured = true;
            if (link->decline->local_configured && link->decline->step == WP_DECLINE_CONNECTING) {
                link->decline->step = WP_DECLINE_MUX;
                uint8_t sabm[8];
                size_t slen = wp_rfcomm_command(0u, WP_RFCOMM_SABM, sabm, sizeof(sabm));
                if (slen) hci_send_l2cap(p, link, link->decline->remote_cid, sabm, slen);
            }
        } else if (ch) {
            uint8_t rsp[6] = { (uint8_t)ch->remote_cid, (uint8_t)(ch->remote_cid >> 8), 0, 0, 0, 0 };
            send_cmd_locked(p, link, 0x05u, id, rsp, sizeof(rsp));
            ch->remote_configured = true;
            check_open_locked(ch);
        }
        break;
    case 0x05u:
        if (dlen >= 6u) {
            uint16_t result = wp_get_u16_le(d + 4);
            if (result == 4u) return;
            wp_hci_req_t *req = req_get(link, id);
            if (!req) return;
            wp_hci_req_t copy = *req;
            req->used = false;
            if (!copy.ch && link->decline && copy.cid == link->decline->local_cid) {
                if (result != 0u) {
                    WP_LOG_WARN("hfp", "%s: Hands-Free decline config refused, result %u", mac, result);
                    hci_close_decline_locked(p, link, link->decline);
                    return;
                }
                link->decline->local_configured = true;
                if (link->decline->remote_configured && link->decline->step == WP_DECLINE_CONNECTING) {
                    link->decline->step = WP_DECLINE_MUX;
                    uint8_t sabm[8];
                    size_t slen = wp_rfcomm_command(0u, WP_RFCOMM_SABM, sabm, sizeof(sabm));
                    if (slen) hci_send_l2cap(p, link, link->decline->remote_cid, sabm, slen);
                }
                return;
            }
            if (!ch || copy.ch != ch) return;
            if (result != 0u) {
                WP_LOG_WARN("aap", "%s: configuration refused, result %u", mac, result);
                uint8_t cids[4];
                put_cids(cids, ch->remote_cid, ch->local_cid);
                signal_locked(p, link, NULL, 0x06u, cids, sizeof(cids), ch->local_cid);
                aap_end(ch, (int)WP_ERR_REFUSED);
                drop_channel_locked(ch);
                return;
            }
            ch->local_configured = true;
            check_open_locked(ch);
        }
        break;
    case 0x06u:
        if (dlen >= 2u && link->decline && wp_get_u16_le(d) == link->decline->local_cid) {
            uint8_t cids[4];
            put_cids(cids, link->decline->local_cid, link->decline->remote_cid);
            send_cmd_locked(p, link, 0x07u, id, cids, sizeof(cids));
            WP_LOG_INFO("hfp", "%s: Hands-Free decline channel closed by AirPods", mac);
            hci_voice_stop(p, link, "Hands-Free closed by the AirPods");
            hci_voice_decline_ended(p, link, link->decline);
        } else if (ch) {
            uint8_t cids[4];
            put_cids(cids, ch->local_cid, ch->remote_cid);
            send_cmd_locked(p, link, 0x07u, id, cids, sizeof(cids));
            WP_LOG_INFO("aap", "%s: channel closed by AirPods", mac);
            aap_end(ch, 0);
            drop_channel_locked(ch);
        }
        break;
    case 0x07u: {
        wp_hci_req_t *req = req_get(link, id);
        if (req) {
            uint16_t cid = req->cid;
            req->used = false;
            if (link->decline && link->decline->step == WP_DECLINE_CLOSING && cid == link->decline->local_cid) {
                hci_voice_decline_ended(p, link, link->decline);
            }
        }
        break;
    }
    case 0x01u: {
        wp_hci_req_t *req = req_get(link, id);
        if (!req) break;
        wp_hci_req_t copy = *req;
        req->used = false;
        if (ch && copy.ch == ch && !ch->is_open) {
            WP_LOG_WARN("aap", "%s: command rejected", mac);
            aap_end(ch, (int)WP_ERR_REFUSED);
            drop_channel_locked(ch);
        } else if (!copy.ch && link->decline && copy.cid == link->decline->local_cid) {
            WP_LOG_WARN("hfp", "%s: Hands-Free decline command rejected", mac);
            hci_voice_decline_ended(p, link, link->decline);
        }
        break;
    }
    case 0x02u:
        if (dlen >= 4u) {
            WP_LOG_INFO("hfp", "%s: Hands-Free off in Windows: AirPods RFCOMM refused", mac);
            uint8_t rsp[8] = { 0, 0, d[2], d[3], 0x02u, 0x00u, 0, 0 };
            send_cmd_locked(p, link, 0x03u, id, rsp, sizeof(rsp));
        }
        break;
    default:
        break;
    }
}

static void deliver_pdu_locked(wp_hci_proxy_t *p, wp_hci_link_t *link) {
    uint8_t *pdu = link->rx_pdu;
    size_t pdu_len = link->rx_pdu_len;
    link->rx_pdu = NULL;
    link->rx_pdu_len = 0;
    link->rx_have = 0;
    if (!pdu || pdu_len < 4u) { free(pdu); return; }

    uint16_t cid = wp_get_u16_le(pdu + 2);
    if (cid == 0x0001u) {
        uint8_t *win_buf = (uint8_t *)malloc(pdu_len + 8u);
        size_t win_len = 0;
        for (size_t at = 4u; at + 4u <= pdu_len;) {
            size_t end = at + 4u + wp_get_u16_le(pdu + at + 2);
            if (end > pdu_len) end = pdu_len;
            const uint8_t *cmd = pdu + at;
            size_t clen = end - at;
            if (signaling_is_ours(p, link, cmd, clen)) {
                on_signaling_locked(p, link, cmd, clen);
            } else {
                hci_avdtp_note_inbound_sig(p, link, cmd, clen);
                if (win_buf) {
                    memcpy(win_buf + 8u + win_len, cmd, clen);
                    win_len += clen;
                }
            }
            at = end;
        }
        if (win_buf && win_len > 0) {
            wp_put_u16_le(win_buf, (uint16_t)(link->handle | (0x02u << 12)));
            wp_put_u16_le(win_buf + 2, (uint16_t)(4u + win_len));
            wp_put_u16_le(win_buf + 4, (uint16_t)win_len);
            wp_put_u16_le(win_buf + 6, 0x0001u);
            hci_byteq_add(&p->acl_out, win_buf, 8u + win_len);
            hci_byteq_end(&p->acl_out);
        }
        free(win_buf);
    } else if (link->aap && link->aap->is_open && cid == link->aap->local_cid) {
        if (pdu_len == 17u && pdu[4] == 0x04u && pdu[6] == 0x04u && pdu[8] == 0x0Eu && pdu[9] == 0x00u) {
            bool mic = (pdu[16] & 0x20u) != 0u;
            if (mic != link->mic_reported) {
                link->mic_reported = mic;
                if (!mic) {
                    link->mic_changed_at = wp_now_ms();
                    hci_avdtp_restart_after_mic(p, link);
                }
            }
        }
        aap_deliver(link->aap, pdu + 4, pdu_len - 4u);
    } else if (link->decline && cid == link->decline->local_cid) {
        on_decline_frame_locked(p, link, link->decline, pdu + 4, pdu_len - 4u);
    } else if (link->has_avdtp && cid == link->avdtp.signal_local) {
        hci_avdtp_on_own_answer(p, link, pdu + 4, pdu_len - 4u);
    }
    free(pdu);
}

static void start_pdu_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, const uint8_t *l2, size_t len) {
    if (len < 2u) return;
    size_t total = 4u + (size_t)wp_get_u16_le(l2);
    free(link->rx_pdu);
    link->rx_pdu = (uint8_t *)malloc(total);
    if (!link->rx_pdu) return;
    link->rx_pdu_len = total;
    size_t n = (len < total) ? len : total;
    memcpy(link->rx_pdu, l2, n);
    link->rx_have = n;
    if (link->rx_have >= total) {
        deliver_pdu_locked(p, link);
    }
}

static void continue_pdu_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, const uint8_t *frag, size_t len) {
    if (!link->rx_pdu) return;
    size_t n = (len < link->rx_pdu_len - link->rx_have) ? len : (link->rx_pdu_len - link->rx_have);
    memcpy(link->rx_pdu + link->rx_have, frag, n);
    link->rx_have += n;
    if (link->rx_have >= link->rx_pdu_len) {
        deliver_pdu_locked(p, link);
    }
}

/* ---- Events ---- */

static void reset_locked(wp_hci_proxy_t *p, const char *why, bool drop_queued) {
    ZeroMemory(p->sco_links, sizeof(p->sco_links));
    bool any_links = false;
    for (size_t i = 0; i < WP_MAX_LINKS; i++) {
        if (!p->links[i].used) continue;
        any_links = true;
        wp_hci_link_t *l = &p->links[i];
        end_channel_locked(l, (int)WP_ERR_NOT_CONNECTED);
        uint64_t addr = l->address;
        bool was_le = l->le;
        free(l->rx_pdu);
        free(l->decline);
        l->rx_pdu = NULL;
        l->decline = NULL;
        if (!was_le && p->cbs.on_acl_changed) {
            p->cbs.on_acl_changed(p->cbs.ctx, addr);
        }
        l->used = false;
    }
    if (any_links) WP_LOG_INFO("hci", "link state reset: %s", why);
    if (p->voice_link) {
        hci_voice_end_on_link_loss(p, p->voice_link);
    }
    InterlockedExchange(&p->own_opcode, 0);
    p->outstanding = 0;
    p->acl_head_have = 0;
    p->acl_route = WP_ROUTE_UNDECIDED;
    free(p->acl_ours);
    p->acl_ours = NULL;
    p->acl_ours_len = 0;
    p->acl_ours_have = 0;
    p->acl_framed = false;
    if (drop_queued) {
        p->event_have = 0;
        hci_byteq_clear(&p->events_out);
        hci_byteq_clear(&p->acl_out);
    }
    WakeAllConditionVariable(&p->buf_cv);
}

static bool on_completed_packets_locked(wp_hci_proxy_t *p, uint8_t *e, size_t len) {
    if (len < 3u) return true;
    uint8_t n = e[2];
    if (len < 3u + 4u * (size_t)n) return true;
    bool any = false;
    for (uint8_t i = 0; i < n; i++) {
        size_t o = 3u + (size_t)i * 4u;
        int handle = (int)(wp_get_u16_le(e + o) & 0x0FFFu);
        uint16_t count = wp_get_u16_le(e + o + 2);
        wp_hci_link_t *link = hci_find_link_by_handle(p, handle);
        if (link && hci_counted(p, link)) {
            uint16_t ours = 0;
            for (uint16_t k = 0; k < count; k++) {
                bool is_ours = false;
                if (!owners_pop_front(link, &is_ours)) break;
                if (is_ours) ours++;
                p->outstanding--;
            }
            count = (uint16_t)(count - ours);
            wp_put_u16_le(e + o + 2, count);
        }
        if (count > 0) any = true;
    }
    WakeAllConditionVariable(&p->buf_cv);
    return any;
}

static void on_command_complete_locked(wp_hci_proxy_t *p, const uint8_t *e, size_t len) {
    uint16_t op = wp_get_u16_le(e + 3);
    if (op == 0x0C03u) {
        p->acl_framed = true;
    } else if (op == 0x1005u && len >= 11u) {
        p->acl_max_length = (int)wp_get_u16_le(e + 6);
        p->acl_buffers = (int)wp_get_u16_le(e + 9);
        WP_LOG_INFO("hci", "controller ACL buffers: %d x %d bytes", p->acl_buffers, p->acl_max_length);
    } else if (op == 0x1009u && len >= 12u) {
        p->local_address = hci_read_bdaddr(e + 6);
    } else if ((op == 0x2002u || op == 0x2060u) && len >= 9u) {
        p->le_shared = (wp_get_u16_le(e + 6) == 0u || e[8] == 0u);
        WP_LOG_INFO("hci", "controller LE buffers %s", p->le_shared ? "shared with ACL" : "separate");
    } else if (op == 0x1001u && len >= 14u) {
        if (p->has_local_version && memcmp(p->local_version, e + 6, 8) != 0) {
            WP_LOG_WARN("hci", "controller version changed");
            if (p->cbs.on_trouble) p->cbs.on_trouble(p->cbs.ctx, "firmware changed");
        }
        memcpy(p->local_version, e + 6, 8);
        p->has_local_version = true;
    }
}

static bool on_event_locked(wp_hci_proxy_t *p, uint8_t *e, size_t len) {
    log_event(e, len);
    if (hci_voice_on_event(p, e, len)) return false;
    if (e[0] == 0x0Eu || e[0] == 0x0Fu) {
        InterlockedExchange64(&p->command_sent_at, 0);
    }
    switch (e[0]) {
    case 0x0Eu:
        if (len >= 6u && e[5] == 0u) on_command_complete_locked(p, e, len);
        break;
    case 0x10u:
        WP_LOG_WARN("hci", "controller hardware error 0x%02X", len >= 3u ? e[2] : 0u);
        if (p->cbs.on_trouble) p->cbs.on_trouble(p->cbs.ctx, "hardware error");
        break;
    case 0x0Fu:
        if (len >= 6u && e[2] != 0u) {
            uint16_t op = wp_get_u16_le(e + 4);
            if (op == 0x0428u || op == 0x043Du || op == 0x0429u || op == 0x043Eu) {
                for (size_t i = 0; i < WP_MAX_LINKS; i++) {
                    if (p->links[i].used && !hci_has_sco(p, p->links[i].address)) {
                        char why[64];
                        snprintf(why, sizeof(why), "call audio setup refused, status 0x%02X", e[2]);
                        set_call_audio_locked(&p->links[i], false, why);
                    }
                }
            }
        }
        break;
    case 0x04u:
        if (len >= 12u && (e[11] == 0x00u || e[11] == 0x02u)) {
            wp_hci_link_t *req = hci_find_link_by_addr(p, hci_read_bdaddr(e + 2));
            if (req) set_call_audio_locked(req, true, "device asks for call audio");
        }
        break;
    case 0x2Cu:
        if (len >= 11u) {
            int handle = (int)(wp_get_u16_le(e + 3) & 0x0FFFu);
            uint64_t addr = hci_read_bdaddr(e + 5);
            wp_hci_link_t *acl = hci_find_link_by_addr(p, addr);
            if (e[2] == 0u) {
                add_sco(p, handle, addr);
                WP_LOG_INFO("hci", "call audio link 0x%03X up", handle);
                if (p->cbs.on_call_audio_started) p->cbs.on_call_audio_started(p->cbs.ctx);
                if (acl) set_call_audio_locked(acl, true, "call audio link up");
            } else if (acl) {
                char why[64];
                snprintf(why, sizeof(why), "call audio setup failed, status 0x%02X", e[2]);
                set_call_audio_locked(acl, hci_has_sco(p, addr), why);
            }
        }
        break;
    case 0x03u:
        if (len >= 13u && e[2] == 0u && e[11] == 1u) {
            int handle = (int)(wp_get_u16_le(e + 3) & 0x0FFFu);
            uint64_t addr = hci_read_bdaddr(e + 5);
            wp_hci_link_t *l = alloc_link(p, handle, addr, false);
            if (l) {
                char mac[13];
                wp_format_mac_compact(addr, mac);
                WP_LOG_INFO("hci", "ACL link 0x%03X to %s", handle, mac);
                prepare_decline_locked(p, l);
                if (p->cbs.on_acl_changed) p->cbs.on_acl_changed(p->cbs.ctx, addr);
            }
        }
        break;
    case 0x3Eu:
        if (len >= 6u && (e[2] == 0x01u || e[2] == 0x0Au || e[2] == 0x29u) && e[3] == 0u) {
            int handle = (int)(wp_get_u16_le(e + 4) & 0x0FFFu);
            alloc_link(p, handle, 0, true);
        }
        break;
    case 0x05u:
        if (len >= 6u && e[2] == 0u) {
            int handle = (int)(wp_get_u16_le(e + 3) & 0x0FFFu);
            uint64_t sco_addr = 0;
            if (remove_sco(p, handle, &sco_addr)) {
                WP_LOG_INFO("hci", "call audio link 0x%03X closed, reason 0x%02X", handle, e[5]);
                wp_hci_link_t *acl = hci_find_link_by_addr(p, sco_addr);
                if (acl && !hci_has_sco(p, sco_addr)) {
                    set_call_audio_locked(acl, false, "call audio link closed");
                }
                if (sco_count(p) == 0 && p->cbs.on_call_audio_ended) {
                    p->cbs.on_call_audio_ended(p->cbs.ctx);
                }
            } else {
                wp_hci_link_t *l = hci_find_link_by_handle(p, handle);
                if (l) {
                    p->outstanding -= (int)l->owners_count;
                    WakeAllConditionVariable(&p->buf_cv);
                    uint64_t addr = l->address;
                    bool was_le = l->le;
                    hci_voice_end_on_link_loss(p, l);
                    end_channel_locked(l, (int)WP_ERR_NOT_CONNECTED);
                    free(l->rx_pdu);
                    free(l->decline);
                    l->rx_pdu = NULL;
                    l->decline = NULL;
                    l->used = false;
                    if (!was_le) {
                        char mac[13];
                        wp_format_mac_compact(addr, mac);
                        WP_LOG_INFO("hci", "ACL link 0x%03X to %s closed, reason 0x%02X", handle, mac, e[5]);
                        if (p->cbs.on_acl_changed) p->cbs.on_acl_changed(p->cbs.ctx, addr);
                    }
                }
            }
        }
        break;
    case 0x08u:
    case 0x59u:
        if (len >= 6u && e[2] == 0u) {
            int handle = (int)(wp_get_u16_le(e + 3) & 0x0FFFu);
            wp_hci_link_t *l = hci_find_link_by_handle(p, handle);
            if (l) {
                bool was = l->encrypted;
                l->encrypted = (e[5] != 0u);
                if (!was && l->encrypted && l->aap && !l->aap->request_sent) {
                    connect_aap_locked(p, l->aap);
                }
                if (!was && l->encrypted && l->decline && l->decline->step == WP_DECLINE_WAITING) {
                    hci_connect_decline_locked(p, l, l->decline);
                }
            }
        }
        break;
    case 0x13u:
        return on_completed_packets_locked(p, e, len);
    default:
        break;
    }
    return true;
}

/* ---- Public API ---- */

wp_hci_proxy_t *wp_hci_create(const wp_hci_callbacks_t *cbs) {
    wp_hci_proxy_t *p = (wp_hci_proxy_t *)calloc(1, sizeof(*p));
    if (!p) return NULL;
    if (cbs) p->cbs = *cbs;
    InitializeSRWLock(&p->gate);
    InitializeConditionVariable(&p->buf_cv);
    p->stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    p->timers_done_ev = CreateEventW(NULL, TRUE, TRUE, NULL);
    p->acl_max_length = 1021;
    p->next_cid = WP_FIRST_CID;
    return p;
}

void wp_hci_destroy(wp_hci_proxy_t *p) {
    if (!p) return;
    InterlockedExchange(&p->shutting_down, 1);
    if (p->stop_event) SetEvent(p->stop_event);
    if (p->timers_done_ev) {
        WaitForSingleObject(p->timers_done_ev, 5000);
        CloseHandle(p->timers_done_ev);
        p->timers_done_ev = NULL;
    }
    if (p->stop_event) {
        CloseHandle(p->stop_event);
        p->stop_event = NULL;
    }
    AcquireSRWLockExclusive(&p->gate);
    reset_locked(p, "proxy destroy", true);
    ReleaseSRWLockExclusive(&p->gate);
    free(p);
}

void wp_hci_set_sender_active(wp_hci_proxy_t *p, bool active) {
    AcquireSRWLockExclusive(&p->gate);
    p->sender_active = active;
    p->has_local_version = false;
    reset_locked(p, active ? "radio attached" : "radio detached", true);
    ReleaseSRWLockExclusive(&p->gate);
    InterlockedExchange64(&p->command_sent_at, 0);
}

void wp_hci_set_cmd_sender_active(wp_hci_proxy_t *p, bool active) {
    AcquireSRWLockExclusive(&p->gate);
    p->cmd_sender_active = active;
    InterlockedExchange(&p->own_opcode, 0);
    ReleaseSRWLockExclusive(&p->gate);
}

bool wp_hci_acl_up(wp_hci_proxy_t *p, uint64_t address) {
    AcquireSRWLockShared(&p->gate);
    bool up = (hci_find_link_by_addr(p, address) != NULL);
    ReleaseSRWLockShared(&p->gate);
    return up;
}

bool wp_hci_call_audio_active(wp_hci_proxy_t *p) {
    AcquireSRWLockShared(&p->gate);
    bool active = (sco_count(p) > 0);
    ReleaseSRWLockShared(&p->gate);
    return active;
}

bool wp_hci_get_manufacturer(wp_hci_proxy_t *p, uint16_t *out_mfg) {
    AcquireSRWLockShared(&p->gate);
    bool ok = p->has_local_version;
    if (ok && out_mfg) *out_mfg = wp_get_u16_le(p->local_version + 4);
    ReleaseSRWLockShared(&p->gate);
    return ok;
}

int64_t wp_hci_unanswered_ms(wp_hci_proxy_t *p) {
    LONG64 sent = InterlockedCompareExchange64(&p->command_sent_at, 0, 0);
    return (sent == 0) ? 0 : (int64_t)(wp_now_ms() - (uint64_t)sent);
}

void wp_hci_rewrite_command(wp_hci_proxy_t *p, uint8_t *cmd, size_t len) {
    if (len < 23u || wp_get_u16_le(cmd) != 0x0807u) return;
    AcquireSRWLockShared(&p->gate);
    int handle = (int)(wp_get_u16_le(cmd + 3) & 0x0FFFu);
    wp_hci_link_t *l = hci_find_link_by_handle(p, handle);
    if (l && l->aap_device) {
        uint32_t asked = wp_get_u32_le(cmd + 15);
        wp_put_u32_le(cmd + 15, WP_AIRPODS_POLL_US);
        char mac[13];
        wp_format_mac_compact(l->address, mac);
        WP_LOG_INFO("hci", "%s: QoS_Setup latency %u -> %u us", mac, asked, WP_AIRPODS_POLL_US);
    }
    ReleaseSRWLockShared(&p->gate);
}

bool wp_hci_on_command(wp_hci_proxy_t *p, const uint8_t *cmd, size_t len) {
    if (len < 3u) return false;
    bool held = false;
    uint16_t op = wp_get_u16_le(cmd);
    if ((op >> 10) != 0x3Fu) {
        InterlockedExchange64(&p->command_sent_at, (LONG64)wp_now_ms());
    }
    char kind[32];
    snprintf(kind, sizeof(kind), "command 0x%04X", op);
    if (first_of_kind(kind)) {
        if (carries_key(op)) {
            WP_LOG_INFO("hci", "%s (parameters not logged)", kind);
        } else {
            char hex[128];
            size_t plen = len - 3u;
            if (plen > 32u) plen = 32u;
            wp_hex_dump(cmd + 3, plen, hex, sizeof(hex));
            WP_LOG_INFO("hci", "%s %s", kind, hex);
        }
    }
    if ((op == 0x0428u || op == 0x043Du) && len >= 5u) {
        AcquireSRWLockExclusive(&p->gate);
        wp_hci_link_t *l = hci_find_link_by_handle(p, (int)(wp_get_u16_le(cmd + 3) & 0x0FFFu));
        if (l) {
            set_call_audio_locked(l, true, "Windows sets up call audio");
            held = hold_for_mic_locked(p, l);
        }
        ReleaseSRWLockExclusive(&p->gate);
    } else if ((op == 0x0429u || op == 0x043Eu) && len >= 9u) {
        AcquireSRWLockExclusive(&p->gate);
        wp_hci_link_t *l = hci_find_link_by_addr(p, hci_read_bdaddr(cmd + 3));
        if (l) set_call_audio_locked(l, true, "Windows accepts call audio");
        ReleaseSRWLockExclusive(&p->gate);
    } else if (op == 0x042Au && len >= 9u) {
        AcquireSRWLockExclusive(&p->gate);
        uint64_t addr = hci_read_bdaddr(cmd + 3);
        wp_hci_link_t *l = hci_find_link_by_addr(p, addr);
        if (l) set_call_audio_locked(l, hci_has_sco(p, addr), "Windows rejects call audio");
        ReleaseSRWLockExclusive(&p->gate);
    }
    if (op == 0x0C03u) {
        AcquireSRWLockExclusive(&p->gate);
        reset_locked(p, "HCI_Reset", false);
        p->acl_buffers = 0;
        ReleaseSRWLockExclusive(&p->gate);
    } else if (op == 0x0C31u && len >= 4u && (cmd[3] & 1u) != 0u) {
        WP_LOG_WARN("hci", "Windows enabled controller-to-host ACL flow control");
    }
    return held;
}

bool wp_hci_call_audio_held(wp_hci_proxy_t *p) {
    AcquireSRWLockExclusive(&p->gate);
    wp_hci_link_t *l = p->held_call_audio;
    if (!l) {
        ReleaseSRWLockExclusive(&p->gate);
        return false;
    }
    uint64_t now = wp_now_ms();
    bool gone = !l->used;
    if (!gone && now - p->held_since < WP_MAX_CALL_AUDIO_HOLD) {
        if (l->mic_reported) {
            if (now - l->mic_stop_sent_at >= WP_MIC_STOP_RETRY_MS) {
                stop_mic_locked(p, l, now);
            }
            ReleaseSRWLockExclusive(&p->gate);
            return true;
        }
        if (now - l->mic_changed_at < WP_MIC_SETTLE_MS) {
            ReleaseSRWLockExclusive(&p->gate);
            return true;
        }
    }
    p->held_call_audio = NULL;
    char mac[13];
    wp_format_mac_compact(l->address, mac);
    WP_LOG_INFO("hci", "%s: call audio setup released after %llu ms", mac, (unsigned long long)(now - p->held_since));
    ReleaseSRWLockExclusive(&p->gate);
    return false;
}

void wp_hci_feed_events(wp_hci_proxy_t *p, const uint8_t *data, size_t len, bool complete) {
    AcquireSRWLockExclusive(&p->gate);
    while (len > 0) {
        size_t need = (p->event_have < 2u) ? 2u : (2u + (size_t)p->event_buf[1]);
        size_t n = (need - p->event_have < len) ? (need - p->event_have) : len;
        memcpy(p->event_buf + p->event_have, data, n);
        p->event_have += n;
        data += n;
        len -= n;
        if (p->event_have >= 2u && p->event_have == 2u + (size_t)p->event_buf[1]) {
            if (on_event_locked(p, p->event_buf, p->event_have)) {
                hci_byteq_add(&p->events_out, p->event_buf, p->event_have);
            }
            p->event_have = 0;
        }
    }
    if (complete && p->event_have > 0) {
        WP_LOG_WARN("hci", "incomplete event dropped (%zu bytes of 0x%02X)", p->event_have, p->event_buf[0]);
        p->event_have = 0;
    }
    ReleaseSRWLockExclusive(&p->gate);
}

static size_t acl_header_needed(const wp_hci_proxy_t *p) {
    if (p->acl_head_have < 4u) return 4u;
    size_t total = 4u + (size_t)wp_get_u16_le(p->acl_head + 2);
    int pb = (p->acl_head[1] >> 4) & 3;
    size_t want = (pb != 1) ? sizeof(p->acl_head) : 4u;
    return (total < want) ? total : want;
}

static void decide_acl_locked(wp_hci_proxy_t *p) {
    const uint8_t *head = p->acl_head;
    size_t hlen = p->acl_head_have;
    int handle = (int)(wp_get_u16_le(head) & 0x0FFFu);
    int pb = (head[1] >> 4) & 3;
    size_t total = 4u + (size_t)wp_get_u16_le(head + 2);
    bool ours = false;
    wp_hci_link_t *l = hci_find_link_by_handle(p, handle);
    if (l) {
        if (pb != 1) {
            l->inbound_ours = false;
            if (hlen >= 8u) {
                uint16_t cid = wp_get_u16_le(head + 6);
                l->inbound_ours =
                    (l->aap && cid == l->aap->local_cid) ||
                    (l->decline && cid == l->decline->local_cid) ||
                    (cid == 0x0001u && signaling_is_ours(p, l, head + 8, hlen - 8u)) ||
                    (cid == 0x0001u && (l->aap || l->decline || req_count(l) > 0) && has_several_commands(head, hlen)) ||
                    hci_avdtp_is_own_answer(l, cid, head + 8, hlen - 8u);
                if (cid == 0x0001u && !l->inbound_ours) {
                    hci_avdtp_note_inbound_sig(p, l, head + 8, hlen - 8u);
                    if (req_count(l) > 0 && hlen >= 10u) {
                        char mac[13];
                        wp_format_mac_compact(l->address, mac);
                        WP_LOG_INFO("aap", "%s: signaling 0x%02X id 0x%02X for Windows while ours wait (%zu)",
                                    mac, head[8], head[9], req_count(l));
                    }
                }
            }
        }
        ours = l->inbound_ours;
    }
    p->acl_handle = handle;
    p->acl_remaining = (total > hlen) ? (total - hlen) : 0u;
    if (ours) {
        p->acl_route = WP_ROUTE_OURS;
        free(p->acl_ours);
        p->acl_ours = (uint8_t *)malloc(total);
        p->acl_ours_len = total;
        if (p->acl_ours) {
            memcpy(p->acl_ours, head, hlen);
            p->acl_ours_have = hlen;
        }
    } else {
        p->acl_route = WP_ROUTE_WINDOWS;
        hci_byteq_add(&p->acl_out, head, hlen);
    }
    p->acl_head_have = 0;
}

static void finish_acl_locked(wp_hci_proxy_t *p) {
    if (p->acl_route == WP_ROUTE_OURS) {
        wp_hci_link_t *l = hci_find_link_by_handle(p, p->acl_handle);
        if (l && p->acl_ours && p->acl_ours_have >= 4u) {
            int pb = (p->acl_ours[1] >> 4) & 3;
            if (pb != 1) start_pdu_locked(p, l, p->acl_ours + 4, p->acl_ours_have - 4u);
            else continue_pdu_locked(p, l, p->acl_ours + 4, p->acl_ours_have - 4u);
        }
    } else if (p->acl_route == WP_ROUTE_WINDOWS) {
        hci_byteq_end(&p->acl_out);
    }
    p->acl_route = WP_ROUTE_UNDECIDED;
    free(p->acl_ours);
    p->acl_ours = NULL;
    p->acl_ours_len = 0;
    p->acl_ours_have = 0;
}

void wp_hci_feed_acl(wp_hci_proxy_t *p, const uint8_t *data, size_t len) {
    AcquireSRWLockExclusive(&p->gate);
    if (!p->acl_framed) {
        hci_byteq_add(&p->acl_out, data, len);
        hci_byteq_end(&p->acl_out);
        InterlockedExchange64(&p->command_sent_at, 0);
        ReleaseSRWLockExclusive(&p->gate);
        return;
    }
    while (len > 0) {
        if (p->acl_route == WP_ROUTE_UNDECIDED) {
            size_t need = acl_header_needed(p);
            if (p->acl_head_have < need) {
                size_t n = (need - p->acl_head_have < len) ? (need - p->acl_head_have) : len;
                memcpy(p->acl_head + p->acl_head_have, data, n);
                p->acl_head_have += n;
                data += n;
                len -= n;
                if (p->acl_head_have < acl_header_needed(p)) continue;
            }
            decide_acl_locked(p);
        } else {
            size_t n = (p->acl_remaining < len) ? p->acl_remaining : len;
            if (p->acl_route == WP_ROUTE_WINDOWS) {
                hci_byteq_add(&p->acl_out, data, n);
            } else if (p->acl_ours && p->acl_ours_have + n <= p->acl_ours_len) {
                memcpy(p->acl_ours + p->acl_ours_have, data, n);
                p->acl_ours_have += n;
            }
            p->acl_remaining -= n;
            data += n;
            len -= n;
        }
        if (p->acl_route != WP_ROUTE_UNDECIDED && p->acl_remaining == 0u) {
            finish_acl_locked(p);
        }
    }
    ReleaseSRWLockExclusive(&p->gate);
}

size_t wp_hci_take(wp_hci_proxy_t *p, bool events, uint8_t *dest, size_t cap, bool *out_ended) {
    AcquireSRWLockExclusive(&p->gate);
    size_t n = hci_byteq_take(events ? &p->events_out : &p->acl_out, dest, cap, out_ended);
    ReleaseSRWLockExclusive(&p->gate);
    return n;
}

void wp_hci_put_back(wp_hci_proxy_t *p, bool events, const uint8_t *data, size_t len, bool ended) {
    AcquireSRWLockExclusive(&p->gate);
    hci_byteq_put_back(events ? &p->events_out : &p->acl_out, data, len, ended);
    ReleaseSRWLockExclusive(&p->gate);
}

typedef struct count_ctx {
    wp_hci_proxy_t *p;
    int n;
} count_ctx_t;

static void count_cb(void *ctx, int handle, int pb, const uint8_t *payload, size_t plen) {
    (void)pb; (void)payload; (void)plen;
    count_ctx_t *cc = (count_ctx_t *)ctx;
    wp_hci_link_t *l = hci_find_link_by_handle(cc->p, handle);
    if (l && hci_counted(cc->p, l)) cc->n++;
}

typedef struct rec_ctx {
    wp_hci_proxy_t *p;
    bool ours;
} rec_ctx_t;

static void rec_cb(void *ctx, int handle, int pb, const uint8_t *payload, size_t plen) {
    rec_ctx_t *rc = (rec_ctx_t *)ctx;
    wp_hci_link_t *l = hci_find_link_by_handle(rc->p, handle);
    if (!l) return;
    if (hci_counted(rc->p, l)) {
        owners_push(l, rc->ours);
        rc->p->outstanding++;
    }
    if (!rc->ours) {
        if (pb != 1 && plen >= 2u) {
            int tot = 4 + (int)wp_get_u16_le(payload);
            l->windows_remaining = (tot > (int)plen) ? (tot - (int)plen) : 0;
        } else if (pb == 1) {
            l->windows_remaining = (l->windows_remaining > (int)plen) ? (l->windows_remaining - (int)plen) : 0;
        }
    }
}

bool wp_hci_reserve_out(wp_hci_proxy_t *p, const uint8_t *packets, size_t len, bool (*cancelled)(void *ctx), void *ctx) {
    AcquireSRWLockExclusive(&p->gate);
    uint64_t wait_start = 0;
    for (;;) {
        if (cancelled && cancelled(ctx)) {
            ReleaseSRWLockExclusive(&p->gate);
            return false;
        }
        count_ctx_t cc = { p, 0 };
        hci_for_each_packet(packets, len, count_cb, &cc);
        if (p->acl_buffers == 0 || cc.n == 0 || p->outstanding + cc.n <= p->acl_buffers) {
            break;
        }
        if (wait_start == 0) wait_start = wp_now_ms();
        else if (wp_now_ms() - wait_start > WP_STALLED_BUFFERS_MS) {
            WP_LOG_WARN("hci", "ACL OUT waiting for controller buffers: %d/%d outstanding", p->outstanding, p->acl_buffers);
            wait_start = wp_now_ms() + 10000u;
        }
        SleepConditionVariableSRW(&p->buf_cv, &p->gate, 100, 0);
    }
    rec_ctx_t rc = { p, false };
    hci_for_each_packet(packets, len, rec_cb, &rc);
    ReleaseSRWLockExclusive(&p->gate);
    return true;
}

bool wp_hci_try_reserve_own(wp_hci_proxy_t *p, const wp_hci_fragment_t *frags, size_t count) {
    AcquireSRWLockExclusive(&p->gate);
    int needed = 0;
    for (size_t i = 0; i < count; i++) {
        count_ctx_t cc = { p, 0 };
        hci_for_each_packet(frags[i].data, frags[i].len, count_cb, &cc);
        needed += cc.n;
    }
    int ours_out = 0;
    for (size_t i = 0; i < WP_MAX_LINKS; i++) {
        if (!p->links[i].used) continue;
        wp_hci_link_t *l = &p->links[i];
        for (size_t k = 0; k < l->owners_count; k++) {
            if (l->owners[(l->owners_head + k) % WP_MAX_OWNERS]) ours_out++;
        }
    }
    int max_ours = (WP_MAX_OURS_OUTSTANDING > needed) ? WP_MAX_OURS_OUTSTANDING : needed;
    if (p->acl_buffers != 0 && needed != 0 &&
        (p->outstanding + needed > p->acl_buffers || ours_out + needed > max_ours)) {
        ReleaseSRWLockExclusive(&p->gate);
        return false;
    }
    rec_ctx_t rc = { p, true };
    for (size_t i = 0; i < count; i++) {
        hci_for_each_packet(frags[i].data, frags[i].len, rec_cb, &rc);
    }
    ReleaseSRWLockExclusive(&p->gate);
    return true;
}

static void unrec_cb(void *ctx, int handle, int pb, const uint8_t *payload, size_t plen) {
    (void)pb; (void)payload; (void)plen;
    wp_hci_proxy_t *p = (wp_hci_proxy_t *)ctx;
    wp_hci_link_t *l = hci_find_link_by_handle(p, handle);
    if (l && hci_counted(p, l) && owners_pop_back(l)) {
        p->outstanding--;
    }
}

void wp_hci_unreserve_out(wp_hci_proxy_t *p, const uint8_t *packets, size_t len) {
    AcquireSRWLockExclusive(&p->gate);
    hci_for_each_packet(packets, len, unrec_cb, p);
    WakeAllConditionVariable(&p->buf_cv);
    ReleaseSRWLockExclusive(&p->gate);
}

bool wp_hci_must_defer(wp_hci_proxy_t *p, int handle) {
    AcquireSRWLockShared(&p->gate);
    wp_hci_link_t *l = hci_find_link_by_handle(p, handle);
    bool defer = (l && l->windows_remaining > 0);
    ReleaseSRWLockShared(&p->gate);
    return defer;
}

bool wp_hci_link_exists(wp_hci_proxy_t *p, int handle) {
    AcquireSRWLockShared(&p->gate);
    bool ok = (hci_find_link_by_handle(p, handle) != NULL);
    ReleaseSRWLockShared(&p->gate);
    return ok;
}

int wp_hci_open_aap(wp_hci_proxy_t *p, uint64_t address, HANDLE cancel_event, wp_aap_channel_t **out_ch) {
    *out_ch = NULL;
    AcquireSRWLockExclusive(&p->gate);
    wp_hci_link_t *link = hci_find_link_by_addr(p, address);
    if (!link) {
        ReleaseSRWLockExclusive(&p->gate);
        return (int)WP_ERR_NOT_CONNECTED;
    }
    if (link->aap) {
        ReleaseSRWLockExclusive(&p->gate);
        return (int)WP_ERR_BUSY;
    }
    wp_aap_channel_t *ch = aap_create(link, hci_next_cid(p));
    if (!ch) {
        ReleaseSRWLockExclusive(&p->gate);
        return (int)ERROR_OUTOFMEMORY;
    }
    link->aap = ch;
    hci_aap_add_ref(ch);
    if (link->encrypted) {
        connect_aap_locked(p, ch);
    }
    char mac[13];
    wp_format_mac_compact(address, mac);
    WP_LOG_INFO("aap", "%s: opening channel 0x%04X%s", mac, ch->local_cid, link->encrypted ? "" : " after encryption");
    ReleaseSRWLockExclusive(&p->gate);

    HANDLE waits[2] = { ch->opened_event, cancel_event };
    DWORD cnt = cancel_event ? 2u : 1u;
    DWORD wr = WaitForMultipleObjects(cnt, waits, FALSE, WP_OPEN_TIMEOUT_MS);
    int err = (wr == WAIT_OBJECT_0) ? ch->opened_err : (int)WP_ERR_TIMEOUT;
    if (err != 0) {
        WP_LOG_WARN("aap", "%s: channel not opened, error %d", mac, err);
        wp_hci_close_aap(p, ch);
        return err;
    }
    WP_LOG_INFO("aap", "%s: channel open (local 0x%04X, remote 0x%04X)", mac, ch->local_cid, ch->remote_cid);
    *out_ch = ch;
    return 0;
}

bool wp_hci_send_aap(wp_hci_proxy_t *p, wp_aap_channel_t *ch, const uint8_t *data, size_t len) {
    AcquireSRWLockExclusive(&p->gate);
    if (!ch->is_open || !ch->link || ch->link->aap != ch) {
        ReleaseSRWLockExclusive(&p->gate);
        return false;
    }
    wp_hci_link_t *link = ch->link;
    if (len >= 9u && data[0] == 0x04u && data[2] == 0x04u &&
        data[4] == 0x58u && data[5] == 0x00u && data[6] == 0x00u) {
        if (data[8] == 0x09u || data[8] == 0x02u) {
            bool start = (data[8] == 0x09u);
            if (start && link->call_audio) {
                char mac[13];
                wp_format_mac_compact(link->address, mac);
                WP_LOG_INFO("aap", "%s: mic START dropped, call audio active", mac);
                ReleaseSRWLockExclusive(&p->gate);
                return true;
            }
            link->mic_streaming = start;
            link->mic_changed_at = wp_now_ms();
        }
    }
    hci_send_l2cap(p, link, ch->remote_cid, data, len);
    ReleaseSRWLockExclusive(&p->gate);
    return true;
}

void wp_hci_close_aap(wp_hci_proxy_t *p, wp_aap_channel_t *ch) {
    if (!ch) return;
    AcquireSRWLockExclusive(&p->gate);
    wp_hci_link_t *link = ch->link;
    if (link && ((link->voice && link->voice->owner == ch) || link->voice_wanted == ch)) {
        hci_voice_stop(p, link, "the app closed its channel");
    }
    if (link && link->aap == ch) {
        if (ch->remote_cid != 0 && link->used) {
            uint8_t cids[4];
            put_cids(cids, ch->remote_cid, ch->local_cid);
            signal_locked(p, link, NULL, 0x06u, cids, sizeof(cids), ch->local_cid);
        }
        char mac[13];
        wp_format_mac_compact(link->address, mac);
        WP_LOG_INFO("aap", "%s: channel 0x%04X closed by app", mac, ch->local_cid);
        aap_end(ch, 0);
        drop_channel_locked(ch);
    }
    ReleaseSRWLockExclusive(&p->gate);
    hci_aap_release(ch);
}
