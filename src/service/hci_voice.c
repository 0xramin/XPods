#include "service/hci_internal.h"
#include <process.h>

static const wp_voice_attempt_t g_voice_attempts[] = {
    { 127, 0x1F40u, 0xFFFFu, 0x0003u, 0xFFu, 0x003Fu },
    { 256, 0x1F40u, 0xFFFFu, 0x0003u, 0xFFu, 0x003Fu },
    {   2, 0x1F40u, 0x000Du, 0x0003u, 0x02u, 0x0380u },
    {   2, 0x1F40u, 0x0008u, 0x0003u, 0x02u, 0x03C8u },
    {   1, 0x1F40u, 0x000Cu, 0x0060u, 0x02u, 0x0380u },
    {   1, 0x1F40u, 0x000Au, 0x0060u, 0x01u, 0x03C8u },
    {   1, 0x1F40u, 0xFFFFu, 0x0060u, 0xFFu, 0x003Fu }
};

static const DWORD g_gateway_retry_ms[] = { 2000u, 4000u, 8000u, 16000u, 30000u };

#define WP_CODEC_ANSWER_TIMEOUT_MS  2000u
#define WP_FIRST_VOICE_TIMEOUT_MS   1500u
#define WP_GATEWAY_RECHECK_MS       1000u

static bool hd_voice_enabled_for(wp_hci_proxy_t *p, uint64_t addr) {
    return p->cbs.hd_voice_on ? p->cbs.hd_voice_on(p->cbs.ctx, addr) : false;
}

static void notify_voice_link(wp_hci_proxy_t *p, const wp_hci_voice_info_t *info) {
    if (p->cbs.on_voice_link_changed) {
        p->cbs.on_voice_link_changed(p->cbs.ctx, info);
    }
}

static void send_own_command(wp_hci_proxy_t *p, const uint8_t *cmd, size_t len) {
    if (p->cbs.send_cmd) {
        p->cbs.send_cmd(p->cbs.ctx, cmd, len);
    }
}

typedef struct recheck_ctx {
    wp_hci_proxy_t *p;
    uint64_t address;
    DWORD delay_ms;
} recheck_ctx_t;

typedef struct voice_timeout_ctx {
    wp_hci_proxy_t *p;
    int handle;
    uint64_t address;
    wp_voice_link_t *v;
    int generation;
    DWORD delay_ms;
    char why[64];
} voice_timeout_ctx_t;

static void check_gateway_locked(wp_hci_proxy_t *p, uint64_t address);
static void try_attempt_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_voice_link_t *v);
static void end_voice_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_voice_link_t *v, uint8_t state, const char *why);
static void disconnect_voice_locked(wp_hci_proxy_t *p, wp_voice_link_t *v);

static void hold_gateway(wp_hci_link_t *link, DWORD delay_ms) {
    uint64_t target = wp_now_ms() + delay_ms;
    if (target > link->gateway_not_before) link->gateway_not_before = target;
}

static unsigned __stdcall recheck_gateway_thread(void *arg) {
    recheck_ctx_t *rc = (recheck_ctx_t *)arg;
    wp_hci_proxy_t *p = rc->p;
    if (hci_timer_wait(p, rc->delay_ms)) {
        AcquireSRWLockExclusive(&p->gate);
        check_gateway_locked(p, rc->address);
        ReleaseSRWLockExclusive(&p->gate);
    }
    free(rc);
    hci_timer_leave(p);
    return 0;
}

static void schedule_recheck(wp_hci_proxy_t *p, uint64_t address, DWORD delay_ms) {
    if (!hci_timer_enter(p)) return;
    recheck_ctx_t *rc = (recheck_ctx_t *)malloc(sizeof(*rc));
    if (!rc) { hci_timer_leave(p); return; }
    rc->p = p;
    rc->address = address;
    rc->delay_ms = delay_ms;
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, recheck_gateway_thread, rc, 0, NULL);
    if (t) CloseHandle(t);
    else { free(rc); hci_timer_leave(p); }
}

static unsigned __stdcall voice_timeout_thread(void *arg) {
    voice_timeout_ctx_t *tc = (voice_timeout_ctx_t *)arg;
    wp_hci_proxy_t *p = tc->p;
    if (hci_timer_wait(p, tc->delay_ms)) {
        AcquireSRWLockExclusive(&p->gate);
        wp_hci_link_t *link = hci_find_link_by_handle(p, tc->handle);
        if (link && link->address == tc->address && link->voice == tc->v && tc->v->generation == tc->generation) {
            char mac[13];
            wp_format_mac_compact(link->address, mac);
            WP_LOG_INFO("hfp", "%s: codec %d: %s", mac, tc->v->attempts[tc->v->index].codec, tc->why);
            if (tc->v->step == WP_VSTEP_CHECKING) {
                tc->v->retrying = true;
                disconnect_voice_locked(p, tc->v);
            } else {
                int codec = tc->v->attempts[tc->v->index].codec;
                tc->v->index++;
                while (tc->v->index < tc->v->attempt_count && tc->v->attempts[tc->v->index].codec == codec) {
                    tc->v->index++;
                }
                try_attempt_locked(p, link, tc->v);
            }
        }
        ReleaseSRWLockExclusive(&p->gate);
    }
    free(tc);
    hci_timer_leave(p);
    return 0;
}

static void schedule_voice_timeout(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_voice_link_t *v,
                                   int generation, DWORD delay_ms, const char *why) {
    if (!hci_timer_enter(p)) return;
    voice_timeout_ctx_t *tc = (voice_timeout_ctx_t *)malloc(sizeof(*tc));
    if (!tc) { hci_timer_leave(p); return; }
    tc->p = p;
    tc->handle = link->handle;
    tc->address = link->address;
    tc->v = v;
    tc->generation = generation;
    tc->delay_ms = delay_ms;
    strncpy_s(tc->why, sizeof(tc->why), why, _TRUNCATE);
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, voice_timeout_thread, tc, 0, NULL);
    if (t) CloseHandle(t);
    else { free(tc); hci_timer_leave(p); }
}

bool wp_hci_own_command_pending(wp_hci_proxy_t *p) {
    return InterlockedCompareExchange(&p->own_opcode, 0, 0) != 0;
}

void wp_hci_own_command_sent(wp_hci_proxy_t *p, uint16_t opcode) {
    InterlockedExchange(&p->own_opcode, (LONG)opcode);
}

static void on_own_status_locked(wp_hci_proxy_t *p, int opcode, uint8_t status) {
    if (!p->voice_link || !p->voice_link->voice || status == 0) return;
    wp_hci_link_t *link = p->voice_link;
    wp_voice_link_t *v = link->voice;
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    if (opcode == 0x0428 && v->step == WP_VSTEP_SETTING) {
        WP_LOG_INFO("hfp", "%s: codec %d: setup refused at once, status 0x%02X",
                    mac, v->attempts[v->index].codec, status);
        v->index++;
        try_attempt_locked(p, link, v);
    } else if (opcode == 0x0406 && v->step == WP_VSTEP_STOPPING) {
        wp_hci_voice_info_t down = { false, -1, 0, false };
        notify_voice_link(p, &down);
        char why[64];
        snprintf(why, sizeof(why), "disconnect refused, status 0x%02X", status);
        end_voice_locked(p, link, v, 0u, why);
    }
}

void wp_hci_own_command_failed(wp_hci_proxy_t *p, uint16_t opcode) {
    AcquireSRWLockExclusive(&p->gate);
    InterlockedExchange(&p->own_opcode, 0);
    on_own_status_locked(p, opcode, 0x1Fu);
    ReleaseSRWLockExclusive(&p->gate);
}

void wp_hci_hd_voice_changed(wp_hci_proxy_t *p, uint64_t address) {
    AcquireSRWLockExclusive(&p->gate);
    wp_hci_link_t *link = hci_find_link_by_addr(p, address);
    if (link) {
        link->gateway_retries = 0;
        link->gateway_not_before = 0;
    }
    check_gateway_locked(p, address);
    ReleaseSRWLockExclusive(&p->gate);
    schedule_recheck(p, address, 2000u);
    schedule_recheck(p, address, 6000u);
}

static bool is_truncated_codec_locked(const wp_hci_proxy_t *p, int codec) {
    if (codec == 1) return false;
    for (size_t i = 0; i < p->voice_truncated_count; i++) {
        if (p->voice_truncated_codecs[i] == codec) return true;
    }
    return false;
}

static void mark_truncated_codec_locked(wp_hci_proxy_t *p, int codec) {
    if (codec == 1 || is_truncated_codec_locked(p, codec)) return;
    if (p->voice_truncated_count < WP_ARRAY_LEN(p->voice_truncated_codecs)) {
        p->voice_truncated_codecs[p->voice_truncated_count++] = codec;
    }
}

void wp_hci_on_voice_in(wp_hci_proxy_t *p, int handle, const uint8_t *payload, size_t len) {
    if (!payload || len == 0) return;
    AcquireSRWLockExclusive(&p->gate);
    if (p->voice_link && p->voice_link->voice) {
        wp_voice_link_t *v = p->voice_link->voice;
        if (v->handle == handle) {
            if (v->step == WP_VSTEP_CHECKING) {
                int codec = v->attempts[v->index].codec;
                bool transparent = (v->attempts[v->index].voice_setting == 0x0003u);
                if (transparent && v->rx_length > 0 && len < (size_t)v->rx_length && v->slots > 0) {
                    uint64_t now = wp_now_ms();
                    if (v->check_start_ms == 0) v->check_start_ms = now;
                    v->check_bytes += len;
                    uint64_t elapsed = now - v->check_start_ms;
                    uint64_t interval_ms = ((uint64_t)v->slots * 5u + 4u) / 8u;
                    if (interval_ms == 0) interval_ms = 1u;
                    if (elapsed < 120u) {
                        ReleaseSRWLockExclusive(&p->gate);
                        return;
                    }
                    size_t expected = (size_t)((elapsed / interval_ms) + 1u) * (size_t)v->rx_length;
                    if (v->check_bytes * 4u < expected * 3u) {
                        char mac[13];
                        wp_format_mac_compact(p->voice_link->address, mac);
                        WP_LOG_WARN("hfp", "%s: codec %d: truncated SCO packets (%zu bytes in %llu ms, expected ~%zu for %d-byte eSCO); trying next codec",
                                    mac, codec, v->check_bytes, (unsigned long long)elapsed, expected, v->rx_length);
                        mark_truncated_codec_locked(p, codec);
                        v->retrying = true;
                        disconnect_voice_locked(p, v);
                        ReleaseSRWLockExclusive(&p->gate);
                        return;
                    }
                }
                v->step = WP_VSTEP_UP;
                v->generation++;
                char mac[13];
                wp_format_mac_compact(p->voice_link->address, mac);
                WP_LOG_INFO("hfp", "%s: voice link up, codec %d, every %d slots, %d/%d bytes",
                            mac, codec, v->slots, v->rx_length, v->tx_length);
                hci_aap_send_voice_state(v->owner, 1u, codec, v->slots, v->rx_length, v->tx_length);
            }
            if (v->step == WP_VSTEP_UP) {
                hci_aap_send_voice_data(v->owner, payload, len);
            }
        }
    }
    ReleaseSRWLockExclusive(&p->gate);
}

size_t wp_hci_take_voice_out(wp_hci_proxy_t *p, uint8_t *out, size_t length) {
    wp_aap_channel_t *owner = NULL;
    AcquireSRWLockShared(&p->gate);
    if (p->voice_link && p->voice_link->voice) {
        owner = p->voice_link->voice->owner;
        if (owner) hci_aap_add_ref(owner);
    }
    ReleaseSRWLockShared(&p->gate);
    if (!owner) {
        memset(out, 0, length);
        return length;
    }
    size_t n = hci_aap_take_downlink(owner, out, length);
    hci_aap_release(owner);
    return n;
}

static void send_gateway_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_hf_decline_t *hf,
                                const uint8_t *text, size_t len) {
    uint8_t frame[WP_RFCOMM_MAX_FRAME + 16];
    for (size_t at = 0; at < len; at += WP_RFCOMM_MAX_FRAME) {
        size_t part_len = (len - at < WP_RFCOMM_MAX_FRAME) ? (len - at) : WP_RFCOMM_MAX_FRAME;
        uint8_t credits = (uint8_t)(hf->received < 255 ? hf->received : 255);
        hf->received -= credits;
        if (--hf->remote_credits < 0) {
            char mac[13];
            wp_format_mac_compact(link->address, mac);
            WP_LOG_WARN("hfp", "%s: no RFCOMM credits left, sending anyway", mac);
        }
        size_t flen = (credits > 0)
            ? wp_rfcomm_data_credits(hf->dlci, credits, text + at, part_len, frame, sizeof(frame))
            : wp_rfcomm_data(hf->dlci, text + at, part_len, frame, sizeof(frame));
        if (flen > 0) {
            hci_send_l2cap(p, link, hf->remote_cid, frame, flen);
        }
    }
}

static void setup_voice_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_voice_link_t *v) {
    const wp_voice_attempt_t *a = &v->attempts[v->index];
    v->step = WP_VSTEP_SETTING;
    v->generation++;

    uint8_t cmd[20];
    wp_put_u16_le(cmd, 0x0428u);
    cmd[2] = 17u;
    uint8_t *par = cmd + 3;
    wp_put_u16_le(par, (uint16_t)link->handle);
    wp_put_u32_le(par + 2, a->bandwidth);
    wp_put_u32_le(par + 6, a->bandwidth);
    wp_put_u16_le(par + 10, a->max_latency);
    wp_put_u16_le(par + 12, a->voice_setting);
    par[14] = a->retransmission;
    wp_put_u16_le(par + 15, a->packet_types);

    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("hfp", "%s: voice link setup, codec %d", mac, a->codec);
    send_own_command(p, cmd, sizeof(cmd));
}

static void disconnect_voice_locked(wp_hci_proxy_t *p, wp_voice_link_t *v) {
    v->step = WP_VSTEP_STOPPING;
    v->generation++;
    uint8_t cmd[6];
    wp_put_u16_le(cmd, 0x0406u);
    cmd[2] = 3u;
    wp_put_u16_le(cmd + 3, (uint16_t)v->handle);
    cmd[5] = 0x13u;
    send_own_command(p, cmd, sizeof(cmd));
}

static void end_voice_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_voice_link_t *v, uint8_t state, const char *why) {
    if (link->voice != v) return;
    link->voice = NULL;
    if (p->voice_link == link) p->voice_link = NULL;
    if (link->used) {
        hci_avdtp_release_a2dp(p, link);
    } else {
        link->a2dp_held = false;
    }
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("hfp", "%s: voice link %s (%s)", mac, state == 2u ? "failed" : "down", why);
    int codec = (v->index < v->attempt_count) ? v->attempts[v->index].codec : 0;
    hci_aap_send_voice_state(v->owner, state, codec, 0, 0, 0);
    hci_aap_release(v->owner);
    free(v);
}

static void try_attempt_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_voice_link_t *v) {
    if (v->stop_wanted) {
        end_voice_locked(p, link, v, 0u, "stopped");
        return;
    }
    if (v->index >= v->attempt_count) {
        end_voice_locked(p, link, v, 2u, "no codec worked");
        return;
    }
    wp_hf_decline_t *hf = link->decline;
    if (!hf || !hf->has_gateway || hf->step != WP_DECLINE_OPEN) {
        end_voice_locked(p, link, v, 2u, "Hands-Free closed");
        return;
    }
    const wp_voice_attempt_t *a = &v->attempts[v->index];
    if (hf->gateway.codec == a->codec && v->index > 0 && v->attempts[v->index - 1].codec == a->codec) {
        setup_voice_locked(p, link, v);
        return;
    }
    v->step = WP_VSTEP_SELECTING;
    int gen = ++v->generation;
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("hfp", "%s: selecting codec %d", mac, a->codec);
    char bcs[64];
    size_t blen = wp_hfp_ag_select_codec(&hf->gateway, a->codec, bcs);
    send_gateway_locked(p, link, hf, (const uint8_t *)bcs, blen);
    schedule_voice_timeout(p, link, v, gen, WP_CODEC_ANSWER_TIMEOUT_MS, "no codec answer");
}

static void start_voice_locked(wp_hci_proxy_t *p, wp_aap_channel_t *ch) {
    wp_hci_link_t *link = ch->link;
    if (!link) return;
    if (link->voice) {
        link->voice->stop_wanted = false;
        return;
    }
    if (!link->decline || !link->decline->has_gateway || !link->decline->gateway.connected) {
        link->voice_wanted = ch;
        char mac[13];
        wp_format_mac_compact(link->address, mac);
        WP_LOG_INFO("hfp", "%s: voice link wanted, Hands-Free not connected yet", mac);
        return;
    }
    bool any_sco = false;
    for (size_t i = 0; i < WP_MAX_SCO_LINKS; i++) {
        if (p->sco_links[i].used) { any_sco = true; break; }
    }
    if (p->voice_link || any_sco) {
        char mac[13];
        wp_format_mac_compact(link->address, mac);
        WP_LOG_WARN("hfp", "%s: voice link not started: another call audio link is up", mac);
        hci_aap_send_voice_state(ch, 2u, 0, 0, 0, 0);
        return;
    }

    wp_voice_link_t *v = (wp_voice_link_t *)calloc(1, sizeof(*v));
    if (!v) return;
    v->owner = ch;
    hci_aap_add_ref(ch);
    v->handle = -1;
    for (size_t i = 0; i < WP_ARRAY_LEN(g_voice_attempts); i++) {
        int c = g_voice_attempts[i].codec;
        if (is_truncated_codec_locked(p, c)) continue;
        if (c == 1 || wp_hfp_ag_has_codec(&link->decline->gateway, c)) {
            if (v->attempt_count < WP_ARRAY_LEN(v->attempts)) {
                v->attempts[v->attempt_count++] = g_voice_attempts[i];
            }
        }
    }
    link->voice = v;
    p->voice_link = link;
    if (hci_avdtp_hold_a2dp(p, link)) {
        v->waiting_for_a2dp = true;
        return;
    }
    try_attempt_locked(p, link, v);
}

void hci_voice_continue_after_suspend(wp_hci_proxy_t *p, wp_hci_link_t *link) {
    if (link->voice && link->voice->waiting_for_a2dp) {
        link->voice->waiting_for_a2dp = false;
        try_attempt_locked(p, link, link->voice);
    }
}

void hci_voice_stop(wp_hci_proxy_t *p, wp_hci_link_t *link, const char *why) {
    link->voice_wanted = NULL;
    wp_voice_link_t *v = link->voice;
    if (!v) return;
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("hfp", "%s: stopping the voice link (%s)", mac, why);
    switch (v->step) {
    case WP_VSTEP_CHECKING:
    case WP_VSTEP_UP:
        v->retrying = false;
        disconnect_voice_locked(p, v);
        break;
    case WP_VSTEP_SETTING:
        v->stop_wanted = true;
        break;
    case WP_VSTEP_STOPPING:
        v->retrying = false;
        break;
    case WP_VSTEP_SELECTING:
        end_voice_locked(p, link, v, 0u, why);
        break;
    }
}

void hci_voice_end_on_link_loss(wp_hci_proxy_t *p, wp_hci_link_t *link) {
    link->voice_wanted = NULL;
    wp_voice_link_t *v = link->voice;
    if (!v) return;
    if (v->handle >= 0) {
        wp_hci_voice_info_t down = { false, -1, 0, false };
        notify_voice_link(p, &down);
    }
    end_voice_locked(p, link, v, 0u, "ACL link lost");
}

void wp_hci_on_voice_message(wp_hci_proxy_t *p, wp_aap_channel_t *ch, const uint8_t *msg, size_t len) {
    if (!p || !ch || !msg || len == 0) return;
    switch (msg[0]) {
    case WP_MSG_VOICE_CONTROL:
        if (len >= 2u) {
            AcquireSRWLockExclusive(&p->gate);
            if (msg[1] != 0u) {
                start_voice_locked(p, ch);
            } else if (ch->link && ch->link->voice && ch->link->voice->owner == ch) {
                hci_voice_stop(p, ch->link, "the app stopped it");
            } else if (ch->link) {
                ch->link->voice_wanted = NULL;
            }
            ReleaseSRWLockExclusive(&p->gate);
        }
        break;
    case WP_MSG_VOICE_DOWNLINK:
        hci_aap_add_downlink(ch, msg + 1, len - 1u);
        break;
    case WP_MSG_VOICE_SILENCE:
        hci_aap_set_silence(ch, msg + 1, len - 1u);
        break;
    default:
        break;
    }
}

void hci_voice_decline_ended(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_hf_decline_t *d) {
    bool had_gw = d->has_gateway;
    link->decline = NULL;
    free(d);
    if (!hd_voice_enabled_for(p, link->address)) return;
    if (!had_gw) {
        schedule_recheck(p, link->address, WP_GATEWAY_RECHECK_MS);
        return;
    }
    if ((size_t)link->gateway_retries >= WP_ARRAY_LEN(g_gateway_retry_ms)) {
        char mac[13];
        wp_format_mac_compact(link->address, mac);
        WP_LOG_WARN("hfp", "%s: HD voice: Hands-Free not set up after %zu tries",
                    mac, WP_ARRAY_LEN(g_gateway_retry_ms));
        return;
    }
    DWORD delay = g_gateway_retry_ms[link->gateway_retries++];
    hold_gateway(link, delay);
    schedule_recheck(p, link->address, delay);
}

static void add_windows_rfcomm(wp_hci_link_t *link, uint16_t cid) {
    u16_set_add(link->windows_rfcomm, WP_MAX_U16_SET, cid);
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("hfp", "%s: Windows' RFCOMM channel 0x%04X open", mac, cid);
}

static void remove_windows_rfcomm(wp_hci_proxy_t *p, wp_hci_link_t *link, uint16_t cid) {
    if (!u16_set_remove(link->windows_rfcomm, WP_MAX_U16_SET, cid)) return;
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("hfp", "%s: Windows' RFCOMM channel 0x%04X closing", mac, cid);
    if (u16_set_count(link->windows_rfcomm, WP_MAX_U16_SET) == 0 && hd_voice_enabled_for(p, link->address)) {
        hold_gateway(link, WP_GATEWAY_RECHECK_MS);
        schedule_recheck(p, link->address, WP_GATEWAY_RECHECK_MS);
    }
}

void hci_voice_note_windows_rfcomm(wp_hci_proxy_t *p, wp_hci_link_t *link, const uint8_t *sig, size_t len) {
    for (size_t at = 0; at + 4u <= len;) {
        uint8_t code = sig[at];
        uint8_t id = sig[at + 1];
        size_t slen = wp_get_u16_le(sig + at + 2);
        const uint8_t *d = sig + at + 4u;
        size_t dlen = (slen < len - at - 4u) ? slen : (len - at - 4u);
        uint16_t val = 0;

        switch (code) {
        case 0x02u:
            if (dlen >= 4u) {
                uint16_t cid = wp_get_u16_le(d + 2);
                for (size_t i = 0; i < WP_MAX_U16_MAP; i++) {
                    if (link->rfcomm_answered[i].used && link->rfcomm_answered[i].val == cid) {
                        link->rfcomm_answered[i].used = false;
                        break;
                    }
                }
                if (wp_get_u16_le(d) == WP_RFCOMM_PSM) {
                    u16_map_put(link->rfcomm_requests, WP_MAX_U16_MAP, id, cid);
                } else {
                    u16_map_remove(link->rfcomm_requests, WP_MAX_U16_MAP, id, NULL);
                }
            }
            break;
        case 0x03u:
            if (dlen >= 6u && wp_get_u16_le(d + 4) != 1u &&
                u16_set_remove(link->rfcomm_incoming, WP_MAX_U16_SET, wp_get_u16_le(d + 2))) {
                if (wp_get_u16_le(d + 4) == 0u) {
                    add_windows_rfcomm(link, wp_get_u16_le(d));
                }
            }
            break;
        case 0x04u:
            if (dlen >= 2u && u16_map_remove(link->rfcomm_answered, WP_MAX_U16_MAP, wp_get_u16_le(d), &val)) {
                add_windows_rfcomm(link, val);
            }
            break;
        case 0x06u:
            if (dlen >= 4u) remove_windows_rfcomm(p, link, wp_get_u16_le(d + 2));
            break;
        case 0x07u:
            if (dlen >= 2u) remove_windows_rfcomm(p, link, wp_get_u16_le(d));
            break;
        default:
            break;
        }
        at += 4u + slen;
    }
}

void hci_voice_note_inbound_rfcomm(wp_hci_proxy_t *p, wp_hci_link_t *link, uint8_t code, uint8_t id, const uint8_t *d, size_t dlen) {
    uint16_t windows = 0;
    switch (code) {
    case 0x03u:
        if (dlen >= 2u) {
            uint16_t remote = wp_get_u16_le(d);
            if (remote != 0u && u16_map_remove(link->rfcomm_requests, WP_MAX_U16_MAP, id, &windows)) {
                u16_map_put(link->rfcomm_answered, WP_MAX_U16_MAP, remote, windows);
            }
        }
        break;
    case 0x02u:
        if (dlen >= 4u && wp_get_u16_le(d) == WP_RFCOMM_PSM) {
            u16_set_add(link->rfcomm_incoming, WP_MAX_U16_SET, wp_get_u16_le(d + 2));
        }
        break;
    case 0x06u:
        if (dlen >= 2u) remove_windows_rfcomm(p, link, wp_get_u16_le(d));
        break;
    default:
        break;
    }
}

static void check_gateway_locked(wp_hci_proxy_t *p, uint64_t address) {
    wp_hci_link_t *link = hci_find_link_by_addr(p, address);
    if (!link || !link->aap_device) return;

    bool wanted = hd_voice_enabled_for(p, address) &&
                  (wp_bt_registry_hands_free_enabled(p->local_address, address) == 0);
    char mac[13];
    wp_format_mac_compact(address, mac);

    if (!wanted && link->decline && link->decline->has_gateway) {
        WP_LOG_INFO("hfp", "%s: HD voice off: ending our Hands-Free session", mac);
        hci_voice_stop(p, link, "HD voice off");
        hci_close_decline_locked(p, link, link->decline);
        return;
    }
    if (!wanted || link->decline || !link->encrypted) return;
    if (u16_set_count(link->windows_rfcomm, WP_MAX_U16_SET) > 0) {
        WP_LOG_INFO("hfp", "%s: HD voice: waiting for Windows' Hands-Free to close", mac);
        return;
    }
    uint64_t now = wp_now_ms();
    if (now + 50u < link->gateway_not_before) return;

    wp_bt_services_t svc = wp_bt_registry_read_services(address);
    if (svc.hands_free_channel == 0) {
        WP_LOG_INFO("hfp", "%s: HD voice: no cached Hands-Free channel", mac);
        return;
    }
    wp_hf_decline_t *d = (wp_hf_decline_t *)calloc(1, sizeof(*d));
    if (!d) return;
    d->local_cid = hci_next_cid(p);
    d->dlci = (uint8_t)(svc.hands_free_channel << 1);
    d->has_gateway = true;
    wp_hfp_ag_init(&d->gateway);
    link->decline = d;
    WP_LOG_INFO("hfp", "%s: HD voice: running Hands-Free on RFCOMM channel %u", mac, (unsigned)svc.hands_free_channel);
    hci_connect_decline_locked(p, link, d);
}

typedef struct gw_reply_ctx {
    wp_hci_proxy_t *p;
    wp_hci_link_t *link;
    wp_hf_decline_t *hf;
} gw_reply_ctx_t;

static void gw_reply_cb(void *ctx, const wp_hfp_ag_reply_t *r) {
    gw_reply_ctx_t *gc = (gw_reply_ctx_t *)ctx;
    char mac[13];
    wp_format_mac_compact(gc->link->address, mac);
    WP_LOG_INFO("hfp", "%s: AT in: %s", mac, r->command);
    send_gateway_locked(gc->p, gc->link, gc->hf, r->reply, r->reply_len);
    wp_voice_link_t *v = gc->link->voice;
    switch (r->event) {
    case WP_AG_EVENT_CONNECTED:
        WP_LOG_INFO("hfp", "%s: Hands-Free connected (%zu codecs)", mac, gc->hf->gateway.codec_count);
        if (gc->link->voice_wanted) {
            wp_aap_channel_t *w = gc->link->voice_wanted;
            gc->link->voice_wanted = NULL;
            start_voice_locked(gc->p, w);
        }
        break;
    case WP_AG_EVENT_CODEC_CONFIRMED:
        if (v && v->step == WP_VSTEP_SELECTING && v->attempts[v->index].codec == gc->hf->gateway.codec) {
            setup_voice_locked(gc->p, gc->link, v);
        }
        break;
    case WP_AG_EVENT_CODEC_REFUSED:
        if (v && v->step == WP_VSTEP_SELECTING) {
            int codec = v->attempts[v->index].codec;
            WP_LOG_INFO("hfp", "%s: codec %d refused", mac, codec);
            v->index++;
            while (v->index < v->attempt_count && v->attempts[v->index].codec == codec) {
                v->index++;
            }
            try_attempt_locked(gc->p, gc->link, v);
        }
        break;
    default:
        break;
    }
}

void hci_voice_on_gateway_data(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_hf_decline_t *d,
                               const uint8_t *info, size_t len) {
    d->received++;
    gw_reply_ctx_t gc = { p, link, d };
    wp_hfp_ag_feed(&d->gateway, info, len, gw_reply_cb, &gc);
}

bool hci_voice_on_event(wp_hci_proxy_t *p, const uint8_t *e, size_t len) {
    int answered = -1;
    if (e[0] == 0x0Fu && len >= 6u) answered = (int)wp_get_u16_le(e + 4);
    else if (e[0] == 0x0Eu && len >= 6u) answered = (int)wp_get_u16_le(e + 3);

    LONG own = InterlockedCompareExchange(&p->own_opcode, 0, 0);
    if (own != 0 && answered == (int)own) {
        InterlockedExchange(&p->own_opcode, 0);
        on_own_status_locked(p, (int)own, e[0] == 0x0Fu ? e[2] : e[5]);
        return true;
    }

    if (!p->voice_link || !p->voice_link->voice) return false;
    wp_hci_link_t *owner = p->voice_link;
    wp_voice_link_t *voice = owner->voice;

    if (e[0] == 0x2Cu && len >= 19u && voice->step == WP_VSTEP_SETTING && hci_read_bdaddr(e + 5) == owner->address) {
        char mac[13];
        wp_format_mac_compact(owner->address, mac);
        if (e[2] != 0u) {
            WP_LOG_INFO("hfp", "%s: codec %d: setup failed, status 0x%02X",
                        mac, voice->attempts[voice->index].codec, e[2]);
            voice->index++;
            try_attempt_locked(p, owner, voice);
            return true;
        }
        voice->handle = (int)(wp_get_u16_le(e + 3) & 0x0FFFu);
        voice->slots = e[12];
        voice->rx_length = (int)wp_get_u16_le(e + 14);
        voice->tx_length = (int)wp_get_u16_le(e + 16);
        voice->check_start_ms = 0;
        voice->check_bytes = 0;
        voice->step = WP_VSTEP_CHECKING;
        int gen = ++voice->generation;
        WP_LOG_INFO("hfp", "%s: codec %d: eSCO 0x%03X, every %d slots, %d/%d bytes, air mode %u",
                    mac, voice->attempts[voice->index].codec, voice->handle,
                    voice->slots, voice->rx_length, voice->tx_length, (unsigned)e[18]);
        wp_hci_voice_info_t info = {
            true, voice->handle, voice->tx_length, voice->attempts[voice->index].voice_setting == 0x0003u
        };
        notify_voice_link(p, &info);
        if (voice->stop_wanted) {
            disconnect_voice_locked(p, voice);
        } else {
            schedule_voice_timeout(p, owner, voice, gen, WP_FIRST_VOICE_TIMEOUT_MS, "no voice data");
        }
        return true;
    }

    if (e[0] == 0x05u && len >= 6u && e[2] == 0u &&
        (int)(wp_get_u16_le(e + 3) & 0x0FFFu) == voice->handle) {
        wp_hci_voice_info_t down = { false, -1, 0, false };
        notify_voice_link(p, &down);
        voice->handle = -1;
        if (voice->retrying && !voice->stop_wanted) {
            voice->retrying = false;
            voice->index++;
            while (voice->index < voice->attempt_count &&
                   is_truncated_codec_locked(p, voice->attempts[voice->index].codec)) {
                voice->index++;
            }
            try_attempt_locked(p, owner, voice);
        } else {
            char why[64];
            snprintf(why, sizeof(why), "link closed, reason 0x%02X", e[5]);
            end_voice_locked(p, owner, voice, 0u, why);
        }
        return true;
    }
    return false;
}
