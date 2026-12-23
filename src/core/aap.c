#include "core/aap.h"
#include "common/pipe_proto.h"

#define AAP_HEADER      0x00040004u
#define AAP_KEYS_OPCODE 0x0031u

#define MAX_PROTO_LEN    (16 * 1024)
#define MAX_PROTO_FIELDS 96
#define MAX_PROTO_FIELD  4096
#define MAX_PROTO_DEPTH  3

const uint8_t WP_AAP_HANDSHAKE[16] = {
    0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x02, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
const uint8_t WP_AAP_FEATURE_FLAGS[14] = {
    0x04, 0x00, 0x04, 0x00, 0x4D, 0x00, 0xFF, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
const uint8_t WP_AAP_REQUEST_KEYS[8] = {
    0x04, 0x00, 0x04, 0x00, 0x30, 0x00, 0x05, 0x00
};
const uint8_t WP_AAP_HR_CONNECT_0[16] = {
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x03, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
const uint8_t WP_AAP_HR_CAPS_0[7] = {
    0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00
};
const uint8_t WP_AAP_HR_CONNECT_4[16] = {
    0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x03, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
const uint8_t WP_AAP_HR_CAPS_4[7] = {
    0x04, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00
};
const uint8_t WP_AAP_HR_POWER_ON[11] = {
    0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x30, 0x01,
    0x00, 0x00, 0x00
};

static int popcount_u8(uint8_t v) {
    int c = 0;
    while (v) {
        c += (int)(v & 1u);
        v >>= 1;
    }
    return c;
}

bool wp_aap_is_valid_stem_modes(wp_stem_modes_t modes) {
    uint8_t m = (uint8_t)modes;
    uint8_t allowed = (uint8_t)(WP_STEM_OFF | WP_STEM_NC | WP_STEM_TRANSPARENCY | WP_STEM_ADAPTIVE);
    return (m & (uint8_t)(0xFFu ^ allowed)) == 0 && popcount_u8(m) >= 2;
}

bool wp_aap_is_setting(const uint8_t *p, size_t len) {
    return p && len >= 8 && wp_get_u32_le(p) == AAP_HEADER && p[4] == 0x09u && p[5] == 0x00u;
}

void wp_aap_build_request_notifications(bool ear_detection, uint8_t out[10]) {
    out[0] = 0x04; out[1] = 0x00; out[2] = 0x04; out[3] = 0x00;
    out[4] = 0x0F; out[5] = 0x00;
    out[6] = 0xFF; out[7] = 0xFF;
    out[8] = ear_detection ? 0xFFu : 0xFDu;
    out[9] = 0xFF;
}

void wp_aap_build_setting(uint8_t id, uint8_t value, uint8_t extra, uint8_t out[11]) {
    out[0] = 0x04; out[1] = 0x00; out[2] = 0x04; out[3] = 0x00;
    out[4] = 0x09; out[5] = 0x00;
    out[6] = id; out[7] = value; out[8] = extra;
    out[9] = 0x00; out[10] = 0x00;
}

void wp_aap_build_tone_volume(uint8_t volume, uint8_t out[11]) {
    wp_aap_build_setting(WP_AAP_ID_TONE_VOLUME, volume, 0x50u, out);
}

void wp_aap_build_hearing_aid(bool on, uint8_t out[11]) {
    wp_aap_build_setting(WP_AAP_ID_HEARING_AID, 0x01u, wp_aap_bool(on), out);
}

void wp_aap_build_media_assist(const uint8_t record[WP_DS_MEDIA_ASSIST_LEN], bool calls, bool media,
                               uint8_t out[WP_DS_MEDIA_ASSIST_LEN]) {
    memcpy(out, record, WP_DS_MEDIA_ASSIST_LEN);
    out[WP_AAP_MA_CALLS_OFFSET] = wp_aap_bool(calls);
    out[WP_AAP_MA_MEDIA_OFFSET] = wp_aap_bool(media);
}

void wp_aap_build_heart_rate_stream(uint8_t sequence, uint8_t service, uint32_t period_us,
                                    uint8_t out[29]) {
    static const uint8_t hdr[25] = {
        0x04, 0x00, 0x04, 0x00, 0x17, 0x00, 0x00, 0x00,
        0x10, 0x00, 0x11, 0x00, 0x08, 0x00, 0x10, 0x02,
        0x42, 0x0B, 0x08, 0x00, 0x10, 0x02, 0x1A, 0x05,
        0x01
    };
    memcpy(out, hdr, 25);
    out[13] = (uint8_t)(sequence & 0x7Fu);
    out[19] = service;
    wp_put_u32_le(out + 25, period_us);
}

static uint32_t capability_of(uint8_t id, uint8_t value) {
    switch (id) {
        case WP_AAP_ID_LISTENING_MODE:
            return value == (uint8_t)WP_LM_ADAPTIVE
                ? (WP_CAP_LISTENING_MODE | WP_CAP_ADAPTIVE)
                : WP_CAP_LISTENING_MODE;
        case WP_AAP_ID_ADAPTIVE_STRENGTH:      return WP_CAP_ADAPTIVE;
        case WP_AAP_ID_EAR_DETECTION:          return WP_CAP_EAR_DETECTION;
        case WP_AAP_ID_CONVERSATION_AWARENESS: return WP_CAP_CONVERSATION_AWARENESS;
        case WP_AAP_ID_ONE_BUD_ANC:            return WP_CAP_ONE_BUD_ANC;
        case WP_AAP_ID_PERSONALIZED_VOLUME:    return WP_CAP_PERSONALIZED_VOLUME;
        case WP_AAP_ID_ALLOW_OFF:              return WP_CAP_ALLOW_OFF;
        case WP_AAP_ID_MIC_SIDE:               return WP_CAP_MIC_SIDE;
        case WP_AAP_ID_PRESS_SPEED:            return WP_CAP_PRESS_SPEED;
        case WP_AAP_ID_HOLD_DURATION:          return WP_CAP_HOLD_DURATION;
        case WP_AAP_ID_TONE_VOLUME:            return WP_CAP_TONE_VOLUME;
        case WP_AAP_ID_HEARING_AID:            return WP_CAP_HEARING_AID;
        case WP_AAP_ID_HEART_RATE_STATE:       return WP_CAP_HEART_RATE;
        default:                               return WP_CAP_NONE;
    }
}

static uint32_t apply_battery(const uint8_t *p, size_t len, wp_device_state_t *state) {
    bool changed = false;
    uint8_t first_pod = 0;
    int count = (int)p[6];
    for (int i = 0; i < count; i++) {
        size_t offset = 7u + (size_t)i * 5u;
        if (offset + 4u >= len) break;

        uint8_t comp = p[offset];
        uint8_t level = p[offset + 2];
        uint8_t st = p[offset + 3];
        wp_battery_t bat = { false, 0, WP_BAT_UNKNOWN };
        if (level != 0xFFu) {
            uint8_t clamped = level > 100u ? 100u : level;
            switch (st) {
                case 0x03u:
                case 0x04u:
                    bat.has_percent = false;
                    bat.percent = 0;
                    bat.status = WP_BAT_DISCONNECTED;
                    break;
                case 0x01u:
                case 0x05u:
                    bat.has_percent = true;
                    bat.percent = clamped;
                    bat.status = WP_BAT_CHARGING;
                    break;
                case 0x02u:
                    bat.has_percent = true;
                    bat.percent = clamped;
                    bat.status = WP_BAT_DISCHARGING;
                    break;
                default:
                    bat.has_percent = true;
                    bat.percent = clamped;
                    bat.status = WP_BAT_UNKNOWN;
                    break;
            }
        }
        changed = wp_ds_set_battery(state, comp, bat) || changed;
        if (first_pod == 0 && (comp == WP_AAP_COMP_LEFT || comp == WP_AAP_COMP_RIGHT || comp == WP_AAP_COMP_HEADPHONE)) {
            first_pod = comp;
        }
    }
    uint32_t chg = changed ? WP_CHG_BATTERY : WP_CHG_NONE;
    if (first_pod != 0) {
        chg |= wp_ds_set_primary_pod(state, first_pod, false);
    }
    return chg;
}

static bool decode_ear(uint8_t value, bool has_prev, wp_ear_status_t prev,
                       bool *out_has, wp_ear_status_t *out_status) {
    switch (value) {
        case 0x00u: *out_has = true; *out_status = WP_EAR_IN_EAR; return true;
        case 0x01u: *out_has = true; *out_status = WP_EAR_OUT_OF_EAR; return true;
        case 0x02u: *out_has = true; *out_status = WP_EAR_IN_CASE; return true;
        case 0x03u: *out_has = true; *out_status = WP_EAR_DISCONNECTED; return true;
        case 0x04u: *out_has = has_prev; *out_status = prev; return true; /* transitional */
        default:    *out_has = true; *out_status = WP_EAR_UNKNOWN; return true;
    }
}

static uint32_t apply_ear(const uint8_t *p, wp_device_state_t *state) {
    bool has_p = false, has_s = false;
    wp_ear_status_t ep = WP_EAR_UNKNOWN, es = WP_EAR_UNKNOWN;
    decode_ear(p[6], state->has_primary_ear, state->primary_ear, &has_p, &ep);
    decode_ear(p[7], state->has_secondary_ear, state->secondary_ear, &has_s, &es);
    bool same_p = (has_p == state->has_primary_ear) && (!has_p || ep == state->primary_ear);
    bool same_s = (has_s == state->has_secondary_ear) && (!has_s || es == state->secondary_ear);
    if (same_p && same_s) return WP_CHG_NONE;
    state->has_primary_ear = has_p;
    state->primary_ear = ep;
    state->has_secondary_ear = has_s;
    state->secondary_ear = es;
    return WP_CHG_EAR;
}

static bool is_media_assist_record(const uint8_t *p, size_t len) {
    return len == WP_DS_MEDIA_ASSIST_LEN
        && p[6] == 0x84u && p[7] == 0x00u && p[8] == 0x02u
        && p[9] <= 2u && p[WP_AAP_MA_CALLS_OFFSET] <= 2u && p[WP_AAP_MA_MEDIA_OFFSET] <= 2u;
}

static void trim_ascii_whitespace(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n') {
        start++;
    }
    if (start > 0) {
        memmove(s, s + start, len - start + 1);
    }
}

static void next_cstr(const uint8_t **rest, size_t *rem, char *out, size_t out_cap) {
    if (*rem == 0) {
        out[0] = '\0';
        return;
    }
    size_t end = 0;
    while (end < *rem && (*rest)[end] != 0) {
        end++;
    }
    size_t copy = end < out_cap - 1 ? end : out_cap - 1;
    if (copy > 0) {
        memcpy(out, *rest, copy);
    }
    out[copy] = '\0';
    trim_ascii_whitespace(out);
    if (end < *rem) {
        *rest += end + 1;
        *rem -= end + 1;
    } else {
        *rest += *rem;
        *rem = 0;
    }
}

static uint32_t apply_device_info(const uint8_t *p, size_t len, wp_device_state_t *state) {
    const uint8_t *rest = p + 11;
    size_t rem = len - 11;
    char name[128];
    char model_number[32];
    next_cstr(&rest, &rem, name, sizeof(name));
    next_cstr(&rest, &rem, model_number, sizeof(model_number));

    bool same_name = state->has_name && strcmp(state->name, name) == 0;
    bool same_num = state->has_model_number && strcmp(state->model_number, model_number) == 0;
    if (same_name && same_num) return WP_CHG_NONE;

    state->has_name = true;
    strncpy_s(state->name, sizeof(state->name), name, _TRUNCATE);
    state->has_model_number = true;
    strncpy_s(state->model_number, sizeof(state->model_number), model_number, _TRUNCATE);

    const wp_airpods_model_t *m = wp_model_from_number(model_number);
    if (!m) m = wp_model_unknown();
    state->has_model_name = true;
    strncpy_s(state->model_name, sizeof(state->model_name), m->name, _TRUNCATE);
    return WP_CHG_IDENTITY | wp_ds_set_baseline(state, m->capabilities);
}

/* ---- Heart rate (0x17 RTBuddy protobuf frame) ---- */

static bool read_varint(const uint8_t *data, size_t len, size_t *pos, uint64_t *out_val) {
    uint64_t value = 0;
    for (int shift = 0; *pos < len && shift < 64; shift += 7) {
        uint8_t cur = data[(*pos)++];
        if (shift == 63 && cur > 1u) return false;
        value |= (uint64_t)(cur & 0x7Fu) << shift;
        if ((cur & 0x80u) == 0) {
            *out_val = value;
            return true;
        }
    }
    return false;
}

static bool read_field(const uint8_t *data, size_t len, size_t *pos,
                       int *out_num, int *out_wire, uint64_t *out_scalar,
                       const uint8_t **out_bytes, size_t *out_blen) {
    *out_num = 0;
    *out_wire = 0;
    *out_scalar = 0;
    *out_bytes = NULL;
    *out_blen = 0;

    uint64_t key = 0;
    if (*pos >= len || !read_varint(data, len, pos, &key)) return false;

    uint64_t num_u = key >> 3;
    int number = num_u > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)num_u;
    int wire = (int)(key & 7u);
    if (number == 0 || number > MAX_PROTO_FIELD) return false;

    *out_num = number;
    *out_wire = wire;
    switch (wire) {
        case 0:
            return read_varint(data, len, pos, out_scalar);
        case 2: {
            uint64_t flen = 0;
            if (!read_varint(data, len, pos, &flen) || flen > (uint64_t)(len - *pos)) {
                return false;
            }
            *out_bytes = data + *pos;
            *out_blen = (size_t)flen;
            *pos += (size_t)flen;
            return true;
        }
        case 1:
        case 5: {
            size_t sz = (wire == 1) ? 8u : 4u;
            if (len - *pos < sz) return false;
            *out_bytes = data + *pos;
            *out_blen = sz;
            *pos += sz;
            return true;
        }
        default:
            return false;
    }
}

static bool is_message(const uint8_t *data, size_t len) {
    if (len > MAX_PROTO_LEN) return false;
    size_t pos = 0;
    int fields = 0;
    while (pos < len) {
        int n = 0, w = 0;
        uint64_t s = 0;
        const uint8_t *b = NULL;
        size_t bl = 0;
        if (fields++ >= MAX_PROTO_FIELDS || !read_field(data, len, &pos, &n, &w, &s, &b, &bl)) {
            return false;
        }
    }
    return true;
}

static bool is_reading(const uint8_t *data, uint8_t *out_bpm, uint8_t *out_conf) {
    uint8_t bpm = data[1];
    uint8_t conf = data[2];
    if (bpm < 30u || bpm > 220u || conf < 0x80u) return false;
    uint8_t a = data[15], b = data[16], c = data[17];
    bool ok = (a == 0x10u && b == 0x00u && (c == 0x00u || c == 0x80u))
           || (a == 0x20u && b == 0x00u && c == 0x00u)
           || (a == 0x20u && b == 0x80u && c == 0x00u)
           || (a == 0x20u && b == 0x02u && c == 0x80u)
           || (a == 0x20u && b == 0x82u && c == 0x80u);
    if (!ok) return false;
    *out_bpm = bpm;
    *out_conf = conf;
    return true;
}

static bool find_payload(const uint8_t *data, size_t len, int depth,
                         uint8_t *out_bpm, uint8_t *out_conf) {
    if (len == 18 && is_reading(data, out_bpm, out_conf)) return true;
    *out_bpm = 0;
    *out_conf = 0;
    if (depth >= MAX_PROTO_DEPTH || !is_message(data, len)) return false;

    size_t pos = 0;
    int n = 0, w = 0;
    uint64_t s = 0;
    const uint8_t *b = NULL;
    size_t bl = 0;
    while (read_field(data, len, &pos, &n, &w, &s, &b, &bl)) {
        if (w == 2 && find_payload(b, bl, depth + 1, out_bpm, out_conf)) {
            return true;
        }
    }
    return false;
}

static bool find_command(const uint8_t *data, size_t len, int depth,
                         uint8_t *out_bpm, uint8_t *out_conf) {
    *out_bpm = 0;
    *out_conf = 0;
    if (depth > MAX_PROTO_DEPTH || !is_message(data, len)) return false;

    size_t pos = 0;
    int num = 0, wire = 0;
    uint64_t svc = 0;
    const uint8_t *b = NULL;
    size_t bl = 0;
    while (read_field(data, len, &pos, &num, &wire, &svc, &b, &bl)) {
        if (num == 1 && wire == 0) {
            if (svc == 19u || svc == 20u || svc == 84u) {
                size_t inner = 0;
                int inum = 0, iwire = 0;
                uint64_t iscal = 0;
                const uint8_t *payload = NULL;
                size_t plen = 0;
                while (read_field(data, len, &inner, &inum, &iwire, &iscal, &payload, &plen)) {
                    if (inum == 3 && iwire == 2 && find_payload(payload, plen, 0, out_bpm, out_conf)) {
                        return true;
                    }
                }
            }
            break;
        }
    }

    pos = 0;
    while (read_field(data, len, &pos, &num, &wire, &svc, &b, &bl)) {
        if (wire == 2 && find_command(b, bl, depth + 1, out_bpm, out_conf)) {
            return true;
        }
    }
    return false;
}

static bool try_parse_heart_rate(const uint8_t *p, size_t len, uint8_t *out_bpm, uint8_t *out_conf) {
    *out_bpm = 0;
    *out_conf = 0;
    if (len < 12 || p[8] != 0x10u || p[9] != 0x00u) return false;
    size_t mlen = (size_t)p[10] | ((size_t)p[11] << 8);
    if (mlen > len - 12u) return false;
    const uint8_t *msg = p + 12;
    if (!is_message(msg, mlen)) return false;

    uint64_t log_type = 0;
    size_t pos = 0;
    int num = 0, wire = 0;
    uint64_t scalar = 0;
    const uint8_t *b = NULL;
    size_t bl = 0;
    while (read_field(msg, mlen, &pos, &num, &wire, &scalar, &b, &bl)) {
        if (num == 2 && wire == 0) {
            log_type = scalar;
            break;
        }
    }
    if (log_type != 1u && log_type != 3u) return false;

    pos = 0;
    while (read_field(msg, mlen, &pos, &num, &wire, &scalar, &b, &bl)) {
        if (wire == 2 && find_command(b, bl, 0, out_bpm, out_conf)) {
            return true;
        }
    }
    return false;
}

static uint32_t apply_heart_rate(const uint8_t *p, size_t len, wp_device_state_t *state) {
    uint8_t bpm = 0, conf = 0;
    if (!try_parse_heart_rate(p, len, &bpm, &conf)) return WP_CHG_NONE;
    state->has_heart_rate_bpm = true;
    state->heart_rate_bpm = bpm;
    state->heart_rate_confidence = conf;
    state->heart_rate_available = true;
    if (state->heart_rate != WP_HR_OFF) {
        state->heart_rate = WP_HR_STREAMING;
    }
    return WP_CHG_HEART_RATE | wp_ds_observe(state, WP_CAP_HEART_RATE);
}

uint32_t wp_aap_apply_setting(const uint8_t *p, size_t len, wp_device_state_t *state) {
    if (!p || len < 8 || !state) return WP_CHG_NONE;
    uint8_t id = p[6];
    uint8_t value = p[7];
    switch (id) {
        case WP_AAP_ID_LISTENING_MODE:
            return wp_ds_set_setting(state, id, value) ? WP_CHG_LISTENING_MODE : WP_CHG_NONE;
        case WP_AAP_ID_HEARING_AID: {
            if (len < 9) return WP_CHG_NONE;
            bool c1 = wp_ds_set_setting(state, id, value);
            bool c2 = wp_ds_set_hearing_aid_enabled_byte(state, p[8]);
            return (c1 || c2) ? WP_CHG_SETTINGS : WP_CHG_NONE;
        }
        case WP_AAP_ID_MIC_SIDE:
        case WP_AAP_ID_EAR_DETECTION:
        case WP_AAP_ID_PRESS_SPEED:
        case WP_AAP_ID_HOLD_DURATION:
        case WP_AAP_ID_ONE_BUD_ANC:
        case WP_AAP_ID_TONE_VOLUME:
        case WP_AAP_ID_PERSONALIZED_VOLUME:
        case WP_AAP_ID_CONVERSATION_AWARENESS:
        case WP_AAP_ID_HEARING_ASSIST:
        case WP_AAP_ID_ALLOW_OFF:
        case WP_AAP_ID_STEM_MODES:
            return wp_ds_set_setting(state, id, value) ? WP_CHG_SETTINGS : WP_CHG_NONE;
        default:
            return WP_CHG_NONE;
    }
}

uint32_t wp_aap_apply(const uint8_t *p, size_t len, wp_device_state_t *state) {
    if (!p || len < 6 || !state || wp_get_u32_le(p) != AAP_HEADER) {
        return WP_CHG_NONE;
    }
    uint16_t opcode = wp_get_u16_le(p + 4);
    switch (opcode) {
        case 0x04u:
            return len >= 7 ? apply_battery(p, len, state) : WP_CHG_NONE;
        case 0x06u:
            return len >= 8 ? apply_ear(p, state) : WP_CHG_NONE;
        case 0x08u:
            if (len >= 7 && (p[6] == 0x01u || p[6] == 0x02u)) {
                return wp_ds_set_primary_pod(state,
                    p[6] == 0x01u ? WP_AAP_COMP_LEFT : WP_AAP_COMP_RIGHT, true);
            }
            return WP_CHG_NONE;
        case 0x09u: {
            if (len < 8) return WP_CHG_NONE;
            uint32_t setting = (p[6] == WP_AAP_ID_LISTENING_MODE)
                ? (wp_ds_report_listening_mode(state, p[7]) ? WP_CHG_LISTENING_MODE : WP_CHG_NONE)
                : wp_aap_apply_setting(p, len, state);
            return setting | wp_ds_observe(state, capability_of(p[6], p[7]));
        }
        case 0x17u:
            return apply_heart_rate(p, len, state);
        case 0x1Du:
            return len >= 12 ? apply_device_info(p, len, state) : WP_CHG_NONE;
        case 0x4Bu:
            if (len < 10) return WP_CHG_NONE;
            if (state->has_conversation_level && state->conversation_level == p[9]) {
                return WP_CHG_NONE;
            }
            state->has_conversation_level = true;
            state->conversation_level = p[9];
            return WP_CHG_CONVERSATION_LEVEL;
        case 0x53u:
            if (!is_media_assist_record(p, len)) return WP_CHG_NONE;
            return (wp_ds_set_media_assist(state, p, len) ? WP_CHG_SETTINGS : WP_CHG_NONE)
                 | wp_ds_observe(state, WP_CAP_MEDIA_ASSIST);
        default:
            return WP_CHG_NONE;
    }
}

bool wp_aap_try_parse_keys(const uint8_t *p, size_t len, wp_proximity_keys_t *out_keys, bool *out_has_keys) {
    if (out_has_keys) *out_has_keys = false;
    if (!p || len < 7 || wp_get_u32_le(p) != AAP_HEADER || wp_get_u16_le(p + 4) != AAP_KEYS_OPCODE) {
        return false;
    }
    const uint8_t *irk = NULL;
    const uint8_t *enc_key = NULL;
    size_t offset = 7;
    int count = (int)p[6];
    for (int i = 0; i < count && offset + 4 <= len; i++) {
        uint16_t type = wp_get_u16_le(p + offset);
        uint16_t klen = wp_get_u16_le(p + offset + 2);
        offset += 4;
        if ((size_t)klen > len - offset) break;
        const uint8_t *key = p + offset;
        offset += klen;
        if (klen != 16u) continue;
        if (type == 0x0001u) irk = key;
        else if (type == 0x0004u) enc_key = key;
    }
    if (irk && enc_key) {
        if (out_keys) {
            memcpy(out_keys->irk, irk, 16);
            memcpy(out_keys->enc_key, enc_key, 16);
        }
        if (out_has_keys) *out_has_keys = true;
    }
    return true;
}
