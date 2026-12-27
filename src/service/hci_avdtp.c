#include "service/hci_internal.h"
#include <process.h>

#define WP_AVDTP_ANSWER_TIMEOUT_MS 1000u

typedef struct avdtp_timeout_ctx {
    wp_hci_proxy_t *p;
    int handle;
    uint64_t address;
    uint8_t signal;
    int sent;
} avdtp_timeout_ctx_t;

static void send_own_avdtp(wp_hci_proxy_t *p, wp_hci_link_t *link, uint8_t signal);

static void complete_dropped(wp_hci_proxy_t *p, int handle) {
    wp_hci_link_t *link = hci_find_link_by_handle(p, handle);
    if (!link || !hci_counted(p, link)) return;
    uint8_t e[7] = {
        0x13u, 5u, 1u,
        (uint8_t)(handle & 0xFF), (uint8_t)((handle >> 8) & 0xFF),
        1u, 0u
    };
    hci_byteq_add(&p->events_out, e, sizeof(e));
    hci_byteq_end(&p->events_out);
}

static void answer_windows(wp_hci_proxy_t *p, wp_hci_link_t *link, uint8_t label, uint8_t signal) {
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("a2dp", "%s: Windows' AVDTP %s answered here (stream held for voice link)",
                mac, signal == WP_AVDTP_START ? "START" : "SUSPEND");
    uint8_t frame[10];
    wp_put_u16_le(frame, (uint16_t)(link->handle | (0x02u << 12)));
    wp_put_u16_le(frame + 2, 6u);
    wp_put_u16_le(frame + 4, 2u);
    wp_put_u16_le(frame + 6, link->avdtp.signal_local);
    frame[8] = (uint8_t)((label << 4) | 0x02u);
    frame[9] = signal;
    hci_byteq_add(&p->acl_out, frame, sizeof(frame));
    hci_byteq_end(&p->acl_out);
}

static void add_avdtp_channel(wp_hci_proxy_t *p, wp_hci_link_t *link, uint16_t local, uint16_t remote) {
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    if (!link->has_avdtp || link->avdtp.media_remote != 0) {
        link->has_avdtp = true;
        ZeroMemory(&link->avdtp, sizeof(link->avdtp));
        link->avdtp.signal_local = local;
        link->avdtp.signal_remote = remote;
        link->avdtp.own_label = -1;
        hci_avdtp_end_restart(p, link);
        WP_LOG_INFO("a2dp", "%s: AVDTP signaling 0x%04X/0x%04X", mac, local, remote);
        return;
    }
    link->avdtp.media_remote = remote;
    WP_LOG_INFO("a2dp", "%s: AVDTP media 0x%04X/0x%04X", mac, local, remote);
}

static void note_windows_signaling(wp_hci_proxy_t *p, wp_hci_link_t *link, const uint8_t *sig, size_t len) {
    for (size_t at = 0; at + 4u <= len;) {
        uint8_t code = sig[at];
        uint8_t id = sig[at + 1];
        size_t slen = wp_get_u16_le(sig + at + 2);
        const uint8_t *d = sig + at + 4u;
        size_t dlen = (slen < len - at - 4u) ? slen : (len - at - 4u);
        if (link->aap_device) {
            char mac[13], hex[32];
            wp_format_mac_compact(link->address, mac);
            wp_hex_dump(d, dlen < 8u ? dlen : 8u, hex, sizeof(hex));
            WP_LOG_INFO("l2cap", "%s: win->airpods sig 0x%02X id 0x%02X %s", mac, code, id, hex);
        }
        if (code == 0x02u && dlen >= 4u && wp_get_u16_le(d) == WP_AVDTP_PSM) {
            u16_map_put(link->avdtp_requests, WP_MAX_U16_MAP, id, wp_get_u16_le(d + 2));
        } else if (code == 0x03u && dlen >= 8u && wp_get_u16_le(d + 4) == 0u &&
                   u16_set_remove(link->avdtp_incoming, WP_MAX_U16_SET, wp_get_u16_le(d + 2))) {
            add_avdtp_channel(p, link, wp_get_u16_le(d), wp_get_u16_le(d + 2));
        }
        at += 4u + slen;
    }
}

void hci_avdtp_note_inbound_sig(wp_hci_proxy_t *p, wp_hci_link_t *link, const uint8_t *sig, size_t len) {
    for (size_t at = 0; at + 4u <= len;) {
        uint8_t code = sig[at];
        uint8_t id = sig[at + 1];
        size_t slen = wp_get_u16_le(sig + at + 2);
        const uint8_t *d = sig + at + 4u;
        size_t dlen = (slen < len - at - 4u) ? slen : (len - at - 4u);
        at += 4u + slen;
        if (link->aap_device) {
            char mac[13], hex[32];
            wp_format_mac_compact(link->address, mac);
            wp_hex_dump(d, dlen < 8u ? dlen : 8u, hex, sizeof(hex));
            WP_LOG_INFO("l2cap", "%s: airpods->win sig 0x%02X id 0x%02X %s", mac, code, id, hex);
        }
        if (dlen < 4u) continue;

        uint16_t local = 0;
        if (code == 0x03u && dlen >= 6u && u16_map_get(link->avdtp_requests, WP_MAX_U16_MAP, id, &local)) {
            uint16_t result = wp_get_u16_le(d + 4);
            if (result != 1u) {
                u16_map_remove(link->avdtp_requests, WP_MAX_U16_MAP, id, NULL);
            }
            if (result == 0u) {
                add_avdtp_channel(p, link, local, wp_get_u16_le(d));
            }
        } else if (code == 0x02u && wp_get_u16_le(d) == WP_AVDTP_PSM) {
            u16_set_add(link->avdtp_incoming, WP_MAX_U16_SET, wp_get_u16_le(d + 2));
        } else if (code == 0x02u && wp_get_u16_le(d) == 0x0001u) {
            link->sdp_remote = wp_get_u16_le(d + 2);
        } else if ((code == 0x06u || code == 0x07u) && wp_get_u16_le(d + 2) == link->sdp_remote) {
            link->sdp_remote = 0;
        } else {
            hci_voice_note_inbound_rfcomm(p, link, code, id, d, dlen);
        }
    }
}

/* Windows BTHPORT leaks duplicate 0x1200 PnP SDP records across radio restarts.
 * Once the bloated list exceeds AirPods' 64-byte MaximumAttributeByteCount,
 * Windows appends a ContinuationState that AirPods refuse, triggering an infinite
 * SDP retry loop (~20/sec) that starves AVDTP/HFP/AAP and drops ACL (reason 0x13).
 * Deduplicate repeated consecutive records in place so ContinuationState becomes 0. */
static bool try_dedup_sdp_response(uint8_t *sdp, size_t dlen, size_t *out_dlen) {
    if (dlen < 16u || sdp[0] != 0x07u) return false;
    uint16_t param_len = (uint16_t)(((uint16_t)sdp[3] << 8) | sdp[4]);
    if ((size_t)param_len + 5u != dlen) return false;
    uint16_t attr_len = (uint16_t)(((uint16_t)sdp[5] << 8) | sdp[6]);
    size_t cont_off = 7u + (size_t)attr_len;
    if (attr_len < 10u || cont_off >= dlen) return false;
    uint8_t cont_len = sdp[cont_off];
    if (cont_len == 0u || cont_off + 1u + (size_t)cont_len != dlen) return false;

    size_t outer_hdr = 0;
    if (sdp[7] == 0x35u) outer_hdr = 2u;
    else if (sdp[7] == 0x36u) outer_hdr = 3u;
    else return false;
    if ((size_t)attr_len <= outer_hdr + 2u) return false;

    const uint8_t *inner = sdp + 7u + outer_hdr;
    size_t avail = (size_t)attr_len - outer_hdr;
    if (inner[0] != 0x35u) return false;
    size_t rec_len = 2u + (size_t)inner[1];
    if (rec_len < 6u || rec_len > 60u || rec_len + 6u > avail) return false;

    size_t tail = avail - rec_len;
    size_t cmp = (tail < rec_len) ? tail : rec_len;
    if (memcmp(inner, inner + rec_len, cmp) != 0) return false;

    size_t new_attr_len = 2u + rec_len;
    size_t new_param_len = 2u + new_attr_len + 1u;
    size_t new_dlen = 5u + new_param_len;
    if (new_attr_len > (size_t)attr_len || new_dlen >= dlen) return false;

    uint8_t rec_copy[64];
    memcpy(rec_copy, inner, rec_len);
    sdp[3] = (uint8_t)((new_param_len >> 8) & 0xFFu);
    sdp[4] = (uint8_t)(new_param_len & 0xFFu);
    sdp[5] = (uint8_t)((new_attr_len >> 8) & 0xFFu);
    sdp[6] = (uint8_t)(new_attr_len & 0xFFu);
    sdp[7] = 0x35u;
    sdp[8] = (uint8_t)rec_len;
    memcpy(sdp + 9, rec_copy, rec_len);
    sdp[9 + rec_len] = 0x00u;
    *out_dlen = new_dlen;
    return true;
}

static bool on_windows_packet(wp_hci_proxy_t *p, wp_hci_link_t *link, int pb, const uint8_t *payload, size_t len) {
    if (pb == 1) return link->dropping_pdu;
    link->dropping_pdu = false;
    if (len < 4u) return false;

    uint16_t cid = wp_get_u16_le(payload + 2);
    const uint8_t *data = payload + 4u;
    size_t dlen = len - 4u;

    if (cid == 0x0001u) {
        note_windows_signaling(p, link, data, dlen);
        hci_voice_note_windows_rfcomm(p, link, data, dlen);
        return false;
    }
    if (!link->has_avdtp) return false;

    wp_avdtp_state_t *a = &link->avdtp;
    if (cid == a->media_remote && link->a2dp_held) {
        link->dropping_pdu = ((size_t)wp_get_u16_le(payload) + 4u > len);
        return true;
    }
    if (cid != a->signal_remote || dlen < 2u || (data[0] & 0x0Fu) != 0u) {
        return false;
    }

    uint8_t label = (uint8_t)(data[0] >> 4);
    uint8_t signal = (uint8_t)(data[1] & 0x3Fu);
    a->last_windows_label = label;
    if ((signal == WP_AVDTP_SET_CONFIG || signal == WP_AVDTP_OPEN ||
         signal == WP_AVDTP_START || signal == WP_AVDTP_SUSPEND) && dlen >= 3u) {
        a->seid = (uint8_t)(data[2] >> 2);
    }

    switch (signal) {
    case WP_AVDTP_START:
        a->windows_streaming = true;
        if (link->a2dp_held) {
            answer_windows(p, link, label, signal);
            return true;
        }
        a->streaming = true;
        break;
    case WP_AVDTP_SUSPEND:
        a->windows_streaming = false;
        if (link->a2dp_held) {
            answer_windows(p, link, label, signal);
            return true;
        }
        a->streaming = false;
        break;
    case WP_AVDTP_CLOSE:
        a->windows_streaming = false;
        a->streaming = false;
        break;
    default:
        break;
    }
    return false;
}

typedef struct filter_ctx {
    wp_hci_proxy_t *p;
    bool any;
    bool drop;
} filter_ctx_t;

static void filter_cb(void *ctx, int handle, int pb, const uint8_t *payload, size_t plen) {
    filter_ctx_t *fc = (filter_ctx_t *)ctx;
    fc->any = true;
    wp_hci_link_t *link = hci_find_link_by_handle(fc->p, handle);
    if (!link || !on_windows_packet(fc->p, link, pb, payload, plen)) {
        fc->drop = false;
    }
}

static void complete_cb(void *ctx, int handle, int pb, const uint8_t *payload, size_t plen) {
    (void)pb; (void)payload; (void)plen;
    complete_dropped((wp_hci_proxy_t *)ctx, handle);
}

bool wp_hci_filter_windows_acl(wp_hci_proxy_t *p, uint8_t *packets, size_t *len_inout) {
    size_t len = len_inout ? *len_inout : 0u;
    AcquireSRWLockExclusive(&p->gate);
    if (packets && len >= 12u) {
        size_t hci_plen = (size_t)wp_get_u16_le(packets + 2);
        int pb = (packets[1] >> 4) & 3;
        if (pb != 1 && 4u + hci_plen == len && hci_plen >= 8u) {
            int handle = (int)(wp_get_u16_le(packets) & 0x0FFFu);
            wp_hci_link_t *link = hci_find_link_by_handle(p, handle);
            uint16_t l2_len = wp_get_u16_le(packets + 4);
            uint16_t cid = wp_get_u16_le(packets + 6);
            if (link && link->sdp_remote != 0 && cid == link->sdp_remote &&
                (size_t)l2_len + 4u == hci_plen) {
                size_t new_dlen = 0;
                if (try_dedup_sdp_response(packets + 8, (size_t)l2_len, &new_dlen)) {
                    wp_put_u16_le(packets + 4, (uint16_t)new_dlen);
                    wp_put_u16_le(packets + 2, (uint16_t)(4u + new_dlen));
                    *len_inout = 8u + new_dlen;
                    if (!link->sdp_dedup_logged) {
                        char mac[13];
                        wp_format_mac_compact(link->address, mac);
                        WP_LOG_INFO("sdp", "%s: deduplicated Windows SDP response (%u -> %zu bytes)",
                                    mac, (unsigned)l2_len, new_dlen);
                        link->sdp_dedup_logged = true;
                    }
                    ReleaseSRWLockExclusive(&p->gate);
                    return false;
                }
            }
        }
    }
    filter_ctx_t fc = { p, false, true };
    hci_for_each_packet(packets, len, filter_cb, &fc);
    if (!fc.any || !fc.drop) {
        ReleaseSRWLockExclusive(&p->gate);
        return false;
    }
    hci_for_each_packet(packets, len, complete_cb, p);
    ReleaseSRWLockExclusive(&p->gate);
    return true;
}

bool hci_avdtp_is_own_answer(const wp_hci_link_t *link, uint16_t cid, const uint8_t *l2, size_t len) {
    if (!link->has_avdtp || link->avdtp.own_label < 0) return false;
    if (cid != link->avdtp.signal_local || len < 2u) return false;
    if ((l2[0] >> 4) != link->avdtp.own_label) return false;
    uint8_t msg_type = (uint8_t)(l2[0] & 0x03u);
    return (msg_type == 0x02u || msg_type == 0x03u);
}

void hci_avdtp_on_own_answer(wp_hci_proxy_t *p, wp_hci_link_t *link, const uint8_t *l2, size_t len) {
    if (!link->has_avdtp || len < 2u) return;
    wp_avdtp_state_t *a = &link->avdtp;
    a->own_label = -1;
    bool accepted = ((l2[0] & 0x03u) == 0x02u);
    uint8_t signal = (uint8_t)(l2[1] & 0x3Fu);
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    if (accepted) {
        WP_LOG_INFO("a2dp", "%s: our AVDTP %s accepted", mac, signal == WP_AVDTP_SUSPEND ? "SUSPEND" : "START");
    } else {
        WP_LOG_INFO("a2dp", "%s: our AVDTP %s rejected, error 0x%02X",
                    mac, signal == WP_AVDTP_SUSPEND ? "SUSPEND" : "START", len > 2u ? l2[2] : 0u);
    }
    if (signal == WP_AVDTP_SUSPEND) {
        a->streaming = !accepted;
        hci_voice_continue_after_suspend(p, link);
        if (accepted && !link->a2dp_held && a->windows_streaming) {
            send_own_avdtp(p, link, WP_AVDTP_START);
        }
        hci_avdtp_end_restart(p, link);
    } else if (accepted) {
        a->streaming = true;
    }
}

static unsigned __stdcall own_avdtp_timeout_thread(void *arg) {
    avdtp_timeout_ctx_t *tc = (avdtp_timeout_ctx_t *)arg;
    wp_hci_proxy_t *p = tc->p;
    if (hci_timer_wait(p, WP_AVDTP_ANSWER_TIMEOUT_MS)) {
        AcquireSRWLockExclusive(&p->gate);
        wp_hci_link_t *link = hci_find_link_by_handle(p, tc->handle);
        if (link && link->address == tc->address && link->has_avdtp &&
            link->avdtp.own_label >= 0 && link->avdtp.own_sent == tc->sent) {
            char mac[13];
            wp_format_mac_compact(link->address, mac);
            WP_LOG_WARN("a2dp", "%s: no answer to our AVDTP %s",
                        mac, tc->signal == WP_AVDTP_SUSPEND ? "SUSPEND" : "START");
            link->avdtp.own_label = -1;
            if (tc->signal == WP_AVDTP_SUSPEND) {
                link->avdtp.streaming = false;
                hci_voice_continue_after_suspend(p, link);
                hci_avdtp_end_restart(p, link);
            }
        }
        ReleaseSRWLockExclusive(&p->gate);
    }
    free(tc);
    hci_timer_leave(p);
    return 0;
}

static void send_own_avdtp(wp_hci_proxy_t *p, wp_hci_link_t *link, uint8_t signal) {
    if (!p || !link->has_avdtp) return;
    wp_avdtp_state_t *a = &link->avdtp;
    a->own_label = (a->last_windows_label + 8) & 0x0F;
    int sent = ++a->own_sent;
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("a2dp", "%s: our AVDTP %s for SEID %u",
                mac, signal == WP_AVDTP_SUSPEND ? "SUSPEND" : "START", (unsigned)a->seid);
    uint8_t payload[3] = { (uint8_t)(a->own_label << 4), signal, (uint8_t)(a->seid << 2) };
    hci_send_l2cap(p, link, a->signal_remote, payload, sizeof(payload));

    if (!hci_timer_enter(p)) return;
    avdtp_timeout_ctx_t *tc = (avdtp_timeout_ctx_t *)malloc(sizeof(*tc));
    if (tc) {
        tc->p = p;
        tc->handle = link->handle;
        tc->address = link->address;
        tc->signal = signal;
        tc->sent = sent;
        HANDLE t = (HANDLE)_beginthreadex(NULL, 0, own_avdtp_timeout_thread, tc, 0, NULL);
        if (t) CloseHandle(t);
        else { free(tc); hci_timer_leave(p); }
    } else {
        hci_timer_leave(p);
    }
}

bool hci_avdtp_hold_a2dp(wp_hci_proxy_t *p, wp_hci_link_t *link) {
    link->a2dp_held = true;
    if (!link->has_avdtp || !link->avdtp.streaming || link->avdtp.seid == 0) {
        return false;
    }
    send_own_avdtp(p, link, WP_AVDTP_SUSPEND);
    return true;
}

void hci_avdtp_release_a2dp(wp_hci_proxy_t *p, wp_hci_link_t *link) {
    if (!link->a2dp_held) return;
    link->a2dp_held = false;
    if (link->has_avdtp && link->avdtp.windows_streaming && !link->avdtp.streaming && link->avdtp.seid > 0) {
        send_own_avdtp(p, link, WP_AVDTP_START);
    }
}

void hci_avdtp_restart_after_mic(wp_hci_proxy_t *p, wp_hci_link_t *link) {
    if (link->a2dp_held || link->call_audio || link->voice != NULL) return;
    if (!link->has_avdtp || !link->avdtp.streaming || !link->avdtp.windows_streaming ||
        link->avdtp.seid == 0 || link->avdtp.own_label >= 0) {
        return;
    }
    char mac[13];
    wp_format_mac_compact(link->address, mac);
    WP_LOG_INFO("a2dp", "%s: the mic stopped: restarting the stream", mac);
    link->a2dp_restart = true;
    hci_avdtp_hold_a2dp(p, link);
}

void hci_avdtp_end_restart(wp_hci_proxy_t *p, wp_hci_link_t *link) {
    if (link->a2dp_restart) {
        link->a2dp_restart = false;
        hci_avdtp_release_a2dp(p, link);
    }
}
