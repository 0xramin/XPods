#include "service/rfcomm.h"
#include <string.h>

uint8_t wp_rfcomm_fcs(const uint8_t *bytes, size_t len) {
    uint32_t crc = 0xFFu;
    for (size_t idx = 0; idx < len; idx++) {
        crc ^= bytes[idx];
        for (int i = 0; i < 8; i++) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xE0u) : (crc >> 1);
        }
    }
    return (uint8_t)(0xFFu - crc);
}

static size_t build_frame(uint8_t address, uint8_t control,
                          const uint8_t *info, size_t info_len,
                          size_t fcs_len, uint8_t *out, size_t out_cap) {
    size_t header = (info_len < 128u) ? 3u : 4u;
    size_t total = header + info_len + 1u;
    if (!out || total > out_cap) return 0;

    out[0] = address;
    out[1] = control;
    if (header == 3u) {
        out[2] = (uint8_t)((info_len << 1) | 1u);
    } else {
        out[2] = (uint8_t)((info_len << 1) & 0xFEu);
        out[3] = (uint8_t)(info_len >> 7);
    }
    if (info_len > 0 && info) {
        memcpy(out + header, info, info_len);
    }
    out[header + info_len] = wp_rfcomm_fcs(out, fcs_len);
    return total;
}

size_t wp_rfcomm_command(uint8_t dlci, uint8_t control, uint8_t *out, size_t out_cap) {
    return build_frame((uint8_t)((dlci << 2) | 0x03u),
                       (uint8_t)(control | WP_RFCOMM_POLL_FINAL),
                       NULL, 0, 3u, out, out_cap);
}

size_t wp_rfcomm_response(uint8_t dlci, uint8_t control, uint8_t *out, size_t out_cap) {
    return build_frame((uint8_t)((dlci << 2) | 0x01u),
                       (uint8_t)(control | WP_RFCOMM_POLL_FINAL),
                       NULL, 0, 3u, out, out_cap);
}

size_t wp_rfcomm_data(uint8_t dlci, const uint8_t *info, size_t info_len, uint8_t *out, size_t out_cap) {
    return build_frame((uint8_t)((dlci << 2) | 0x03u),
                       WP_RFCOMM_UIH, info, info_len, 2u, out, out_cap);
}

size_t wp_rfcomm_data_credits(uint8_t dlci, uint8_t credits,
                              const uint8_t *info, size_t info_len,
                              uint8_t *out, size_t out_cap) {
    size_t header = (info_len < 128u) ? 3u : 4u;
    size_t total = header + 1u + info_len + 1u;
    if (!out || total > out_cap) return 0;

    out[0] = (uint8_t)((dlci << 2) | 0x03u);
    out[1] = (uint8_t)(WP_RFCOMM_UIH | WP_RFCOMM_POLL_FINAL);
    if (header == 3u) {
        out[2] = (uint8_t)((info_len << 1) | 1u);
    } else {
        out[2] = (uint8_t)((info_len << 1) & 0xFEu);
        out[3] = (uint8_t)(info_len >> 7);
    }
    out[header] = credits;
    if (info_len > 0 && info) {
        memcpy(out + header + 1u, info, info_len);
    }
    out[header + 1u + info_len] = wp_rfcomm_fcs(out, 2u);
    return total;
}

size_t wp_rfcomm_modem_status(uint8_t dlci, uint8_t *out, size_t out_cap) {
    uint8_t info[4] = { 0xE3u, 0x05u, (uint8_t)((dlci << 2) | 0x03u), 0x8Du };
    return wp_rfcomm_data(0u, info, sizeof(info), out, out_cap);
}

size_t wp_rfcomm_param_neg(uint8_t dlci, uint8_t *out, size_t out_cap) {
    uint8_t info[10] = {
        (uint8_t)((WP_RFCOMM_PN_TYPE << 2) | 0x03u),
        0x11u,
        dlci,
        0xF0u,
        0x07u,
        0x00u,
        WP_RFCOMM_MAX_FRAME,
        0x00u,
        0x00u,
        WP_RFCOMM_INITIAL_CRED
    };
    return wp_rfcomm_data(0u, info, sizeof(info), out, out_cap);
}

uint8_t wp_rfcomm_credits(const uint8_t *frame, size_t len) {
    if (!frame || len < 4u) return 0u;
    if ((frame[1] & (uint8_t)(0xFFu ^ WP_RFCOMM_POLL_FINAL)) != WP_RFCOMM_UIH) return 0u;
    if ((frame[1] & WP_RFCOMM_POLL_FINAL) == 0u) return 0u;
    size_t idx = (frame[2] & 1u) ? 3u : 4u;
    if (idx >= len) return 0u;
    return frame[idx];
}

bool wp_rfcomm_try_parse(const uint8_t *frame, size_t len,
                         uint8_t *out_dlci, uint8_t *out_control,
                         const uint8_t **out_info, size_t *out_info_len) {
    if (!frame || len < 4u) return false;
    uint8_t dlci = (uint8_t)(frame[0] >> 2);
    uint8_t ctrl = (uint8_t)(frame[1] & (uint8_t)(0xFFu ^ WP_RFCOMM_POLL_FINAL));
    size_t info_len = (size_t)(frame[2] >> 1);
    size_t header = 3u;
    if ((frame[2] & 1u) == 0u) {
        if (len < 5u) return false;
        info_len |= ((size_t)frame[3] << 7);
        header = 4u;
    }
    if (ctrl == WP_RFCOMM_UIH && (frame[1] & WP_RFCOMM_POLL_FINAL) != 0u) {
        header++;
    }
    if (header + info_len + 1u > len) return false;

    if (out_dlci) *out_dlci = dlci;
    if (out_control) *out_control = ctrl;
    if (out_info) *out_info = frame + header;
    if (out_info_len) *out_info_len = info_len;
    return true;
}
