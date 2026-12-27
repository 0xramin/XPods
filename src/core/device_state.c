#include "core/device_state.h"
#include "common/log.h"

static const char *pod_name(uint8_t component) {
    switch (component) {
        case WP_AAP_COMP_LEFT:      return "left";
        case WP_AAP_COMP_RIGHT:     return "right";
        case WP_AAP_COMP_HEADPHONE: return "headphone";
        default:                    return "unknown";
    }
}

static bool get_flag(const wp_device_state_t *s, uint8_t id, bool *out) {
    uint8_t v = s->settings[id];
    if (v == WP_DS_NOT_REPORTED) return false;
    if (out) *out = (v == 1u);
    return true;
}

static bool get_media_assist_on(const wp_device_state_t *s, size_t offset, bool *out) {
    if (!s->has_media_assist) return false;
    if (out) *out = (s->media_assist[offset] == 1u && s->settings[WP_AAP_ID_HEARING_ASSIST] == 1u);
    return true;
}

static uint32_t update_capabilities(wp_device_state_t *s) {
    uint32_t caps = s->reported | s->baseline;
    if (s->capabilities == caps) return WP_CHG_NONE;
    s->capabilities = caps;
    return WP_CHG_CAPABILITIES;
}

bool wp_pod_settings_eq(const wp_pod_settings_t *a, const wp_pod_settings_t *b) {
    if (!a || !b) return a == b;
    return memcmp(a, b, sizeof(*a)) == 0;
}

void wp_device_state_init(wp_device_state_t *s, uint32_t remembered, uint32_t baseline,
                          const wp_pod_settings_t *remembered_settings) {
    memset(s, 0, sizeof(*s));
    memset(s->settings, WP_DS_NOT_REPORTED, sizeof(s->settings));
    s->hearing_aid_enabled_byte = WP_DS_NOT_REPORTED;
    s->reported = remembered;
    s->baseline = baseline;
    s->capabilities = remembered | baseline;
    if (remembered_settings) {
        s->remembered_settings = *remembered_settings;
    }
}

void wp_device_state_carry_over(wp_device_state_t *s, const wp_device_state_t *previous) {
    if (!s || !previous) return;
    s->is_carry_over = true;
    for (int i = 0; i < 4; i++) {
        s->carry_batteries[i] = wp_ds_display_battery(previous, i);
        if (s->carry_batteries[i].has_percent) {
            s->last_known_batteries[i] = s->carry_batteries[i];
        }
    }
    s->has_carry_left_ear = wp_ds_display_left_ear(previous, &s->carry_left_ear);
    s->has_carry_right_ear = wp_ds_display_right_ear(previous, &s->carry_right_ear);
}

void wp_device_state_finish_initial_report(wp_device_state_t *s) {
    if (s) s->initial_report_done = true;
}

uint32_t wp_ds_observe(wp_device_state_t *s, uint32_t caps) {
    s->reported |= caps;
    return update_capabilities(s);
}

uint32_t wp_ds_set_baseline(wp_device_state_t *s, uint32_t baseline) {
    s->baseline = baseline;
    return update_capabilities(s);
}

bool wp_ds_set_setting(wp_device_state_t *s, uint8_t id, uint8_t value) {
    if (id >= WP_DS_SETTINGS_LEN) return false;
    if (s->settings[id] == value) return false;
    s->settings[id] = value;
    return true;
}

bool wp_ds_set_hearing_aid_enabled_byte(wp_device_state_t *s, uint8_t value) {
    if (s->hearing_aid_enabled_byte == value) return false;
    s->hearing_aid_enabled_byte = value;
    return true;
}

bool wp_ds_set_media_assist(wp_device_state_t *s, const uint8_t *record, size_t len) {
    if (!record || len != WP_DS_MEDIA_ASSIST_LEN) return false;
    if (s->has_media_assist && memcmp(s->media_assist, record, WP_DS_MEDIA_ASSIST_LEN) == 0) {
        return false;
    }
    memcpy(s->media_assist, record, WP_DS_MEDIA_ASSIST_LEN);
    s->has_media_assist = true;
    return true;
}

uint32_t wp_ds_set_primary_pod(wp_device_state_t *s, uint8_t component, bool from_bud_role) {
    if (!from_bud_role && s->bud_role_seen) {
        if (component != s->primary_pod) {
            WP_LOG_WARN("aap",
                        "0x04 battery order says primary=%s, bud role 0x08 says %s; keeping the bud role",
                        pod_name(component), pod_name(s->primary_pod));
        }
        return WP_CHG_NONE;
    }
    if (from_bud_role) s->bud_role_seen = true;
    if (component == s->primary_pod) return WP_CHG_NONE;

    wp_ear_status_t old_l = WP_EAR_UNKNOWN, old_r = WP_EAR_UNKNOWN;
    bool had_l = wp_ds_get_left_ear(s, &old_l);
    bool had_r = wp_ds_get_right_ear(s, &old_r);

    WP_LOG_INFO("aap", "primary bud %s -> %s (source: %s)",
                pod_name(s->primary_pod), pod_name(component),
                from_bud_role ? "0x08 bud role" : "first pod in 0x04 battery packet");
    s->primary_pod = component;

    wp_ear_status_t new_l = WP_EAR_UNKNOWN, new_r = WP_EAR_UNKNOWN;
    bool has_l = wp_ds_get_left_ear(s, &new_l);
    bool has_r = wp_ds_get_right_ear(s, &new_r);

    bool same_l = (had_l == has_l) && (!has_l || old_l == new_l);
    bool same_r = (had_r == has_r) && (!has_r || old_r == new_r);
    return (same_l && same_r) ? WP_CHG_NONE : WP_CHG_EAR;
}

bool wp_ds_set_battery(wp_device_state_t *s, uint8_t component, wp_battery_t battery) {
    int slot = -1;
    switch (component) {
        case WP_AAP_COMP_HEADPHONE: slot = WP_BAT_SLOT_HEADPHONE; break;
        case WP_AAP_COMP_RIGHT:     slot = WP_BAT_SLOT_RIGHT; break;
        case WP_AAP_COMP_LEFT:      slot = WP_BAT_SLOT_LEFT; break;
        case WP_AAP_COMP_CASE:      slot = WP_BAT_SLOT_CASE; break;
        default: return false;
    }
    if (battery.has_percent) {
        s->last_known_batteries[slot] = battery;
    }
    bool first = !s->battery_reported;
    s->battery_reported = true;
    if (!first && wp_battery_eq(s->batteries[slot], battery)) {
        return false;
    }
    s->batteries[slot] = battery;
    return true;
}

int wp_ds_push_listening_mode(wp_device_state_t *s, uint8_t mode) {
    return wp_ds_push_listening_mode_at(s, mode, wp_now_ms());
}

int wp_ds_push_listening_mode_at(wp_device_state_t *s, uint8_t mode, uint64_t now_ms) {
    int id = ++s->sent_mode_id;
    if (s->sent_modes_count >= WP_DS_MAX_SENT_MODES) {
        memmove(&s->sent_modes[0], &s->sent_modes[1],
                (size_t)(WP_DS_MAX_SENT_MODES - 1) * sizeof(s->sent_modes[0]));
        s->sent_modes_count = WP_DS_MAX_SENT_MODES - 1;
    }
    s->sent_modes[s->sent_modes_count].id = id;
    s->sent_modes[s->sent_modes_count].mode = mode;
    s->sent_modes_count++;
    s->sent_modes_until_ms = now_ms + WP_LISTENING_MODE_QUIET_MS;
    return id;
}

bool wp_ds_is_newest_listening_mode(const wp_device_state_t *s, int id) {
    return s->sent_modes_count > 0 && s->sent_modes[s->sent_modes_count - 1].id == id;
}

bool wp_ds_drop_listening_mode(wp_device_state_t *s, int id) {
    int idx = -1;
    for (int i = 0; i < s->sent_modes_count; i++) {
        if (s->sent_modes[i].id == id) {
            idx = i;
            break;
        }
    }
    if (idx < 0) return false;
    if (idx + 1 < s->sent_modes_count) {
        memmove(&s->sent_modes[idx], &s->sent_modes[idx + 1],
                (size_t)(s->sent_modes_count - idx - 1) * sizeof(s->sent_modes[0]));
    }
    s->sent_modes_count--;
    uint8_t shown = (s->sent_modes_count > 0)
        ? s->sent_modes[s->sent_modes_count - 1].mode
        : s->device_mode;
    return shown != 0 && wp_ds_set_setting(s, WP_AAP_ID_LISTENING_MODE, shown);
}

bool wp_ds_report_listening_mode(wp_device_state_t *s, uint8_t value) {
    return wp_ds_report_listening_mode_at(s, value, wp_now_ms());
}

bool wp_ds_report_listening_mode_at(wp_device_state_t *s, uint8_t value, uint64_t now_ms) {
    s->device_mode = value;
    if (s->sent_modes_count > 0) {
        int idx = -1;
        for (int i = 0; i < s->sent_modes_count; i++) {
            if (s->sent_modes[i].mode == value) {
                idx = i;
                break;
            }
        }
        if (idx >= 0) {
            int rem = s->sent_modes_count - (idx + 1);
            if (rem > 0) {
                memmove(&s->sent_modes[0], &s->sent_modes[idx + 1],
                        (size_t)rem * sizeof(s->sent_modes[0]));
            }
            s->sent_modes_count = rem;
        }
        if (s->sent_modes_count > 0) {
            s->sent_modes_until_ms = now_ms + WP_LISTENING_MODE_QUIET_MS;
            WP_LOG_INFO("aap", "listening mode report %u %s, %d sent modes still waiting",
                        (unsigned)value, idx >= 0 ? "matched" : "not requested", s->sent_modes_count);
            return false;
        }
        WP_LOG_INFO("aap", "listening mode %u reported, all sent modes confirmed", (unsigned)value);
    }
    return wp_ds_set_setting(s, WP_AAP_ID_LISTENING_MODE, value);
}

bool wp_ds_expire_listening_modes(wp_device_state_t *s, int64_t *out_wait_ms) {
    return wp_ds_expire_listening_modes_at(s, wp_now_ms(), out_wait_ms);
}

bool wp_ds_expire_listening_modes_at(wp_device_state_t *s, uint64_t now_ms, int64_t *out_wait_ms) {
    if (out_wait_ms) *out_wait_ms = 0;
    if (s->sent_modes_count == 0) return false;
    int64_t left = (int64_t)(s->sent_modes_until_ms - now_ms);
    if (left > 0) {
        if (out_wait_ms) *out_wait_ms = left;
        return false;
    }
    WP_LOG_INFO("aap", "%d sent listening modes not reported back, showing the device's %u",
                s->sent_modes_count, (unsigned)s->device_mode);
    s->sent_modes_count = 0;
    return s->device_mode != 0 && wp_ds_set_setting(s, WP_AAP_ID_LISTENING_MODE, s->device_mode);
}

bool wp_ds_get_listening_mode(const wp_device_state_t *s, wp_listening_mode_t *out) {
    uint8_t v = s->settings[WP_AAP_ID_LISTENING_MODE];
    if (v < 1u || v > 4u) return false;
    if (out) *out = (wp_listening_mode_t)v;
    return true;
}

bool wp_ds_get_ear_detection(const wp_device_state_t *s, bool *out) {
    return get_flag(s, WP_AAP_ID_EAR_DETECTION, out);
}

bool wp_ds_get_conversation_awareness(const wp_device_state_t *s, bool *out) {
    return get_flag(s, WP_AAP_ID_CONVERSATION_AWARENESS, out);
}

bool wp_ds_get_personalized_volume(const wp_device_state_t *s, bool *out) {
    return get_flag(s, WP_AAP_ID_PERSONALIZED_VOLUME, out);
}

bool wp_ds_get_allow_off(const wp_device_state_t *s, bool *out) {
    return get_flag(s, WP_AAP_ID_ALLOW_OFF, out);
}

bool wp_ds_get_one_bud_anc(const wp_device_state_t *s, bool *out) {
    return get_flag(s, WP_AAP_ID_ONE_BUD_ANC, out);
}

bool wp_ds_get_stem_modes(const wp_device_state_t *s, wp_stem_modes_t *out) {
    uint8_t v = s->settings[WP_AAP_ID_STEM_MODES];
    if (v == WP_DS_NOT_REPORTED) return false;
    if (out) *out = (wp_stem_modes_t)v;
    return true;
}

bool wp_ds_get_mic_side(const wp_device_state_t *s, wp_mic_side_t *out) {
    uint8_t v = s->settings[WP_AAP_ID_MIC_SIDE];
    if (v > 2u) return false;
    if (out) *out = (wp_mic_side_t)v;
    return true;
}

bool wp_ds_get_press_speed(const wp_device_state_t *s, wp_press_speed_t *out) {
    uint8_t v = s->settings[WP_AAP_ID_PRESS_SPEED];
    if (v > 2u) return false;
    if (out) *out = (wp_press_speed_t)v;
    return true;
}

bool wp_ds_get_hold_duration(const wp_device_state_t *s, wp_hold_duration_t *out) {
    uint8_t v = s->settings[WP_AAP_ID_HOLD_DURATION];
    if (v > 2u) return false;
    if (out) *out = (wp_hold_duration_t)v;
    return true;
}

bool wp_ds_get_tone_volume(const wp_device_state_t *s, uint8_t *out) {
    uint8_t v = s->settings[WP_AAP_ID_TONE_VOLUME];
    if (v == WP_DS_NOT_REPORTED) return false;
    if (out) *out = v > 100u ? 100u : v;
    return true;
}

bool wp_ds_get_hearing_aid_enrolled(const wp_device_state_t *s, bool *out) {
    return get_flag(s, WP_AAP_ID_HEARING_AID, out);
}

bool wp_ds_get_hearing_aid_enabled(const wp_device_state_t *s) {
    return s->hearing_aid_enabled_byte == 1u && s->settings[WP_AAP_ID_HEARING_ASSIST] == 1u;
}

bool wp_ds_get_hearing_assist(const wp_device_state_t *s, bool *out) {
    return get_flag(s, WP_AAP_ID_HEARING_ASSIST, out);
}

bool wp_ds_get_media_assist_calls(const wp_device_state_t *s, bool *out) {
    return get_media_assist_on(s, WP_AAP_MA_CALLS_OFFSET, out);
}

bool wp_ds_get_media_assist_media(const wp_device_state_t *s, bool *out) {
    return get_media_assist_on(s, WP_AAP_MA_MEDIA_OFFSET, out);
}

bool wp_ds_get_heart_rate_supported(const wp_device_state_t *s) {
    return (s->capabilities & WP_CAP_HEART_RATE) != 0;
}

bool wp_ds_get_left_ear(const wp_device_state_t *s, wp_ear_status_t *out) {
    if (s->primary_pod == WP_AAP_COMP_LEFT) {
        if (!s->has_primary_ear) return false;
        if (out) *out = s->primary_ear;
        return true;
    }
    if (s->primary_pod == WP_AAP_COMP_RIGHT) {
        if (!s->has_secondary_ear) return false;
        if (out) *out = s->secondary_ear;
        return true;
    }
    return false;
}

bool wp_ds_get_right_ear(const wp_device_state_t *s, wp_ear_status_t *out) {
    if (s->primary_pod == WP_AAP_COMP_LEFT) {
        if (!s->has_secondary_ear) return false;
        if (out) *out = s->secondary_ear;
        return true;
    }
    if (s->primary_pod == WP_AAP_COMP_RIGHT) {
        if (!s->has_primary_ear) return false;
        if (out) *out = s->primary_ear;
        return true;
    }
    return false;
}

wp_battery_t wp_ds_display_battery(const wp_device_state_t *s, int slot) {
    wp_battery_t empty = { false, 0, WP_BAT_UNKNOWN };
    if (slot < 0 || slot >= 4) return empty;
    if (s->battery_reported || !s->is_carry_over) {
        wp_battery_t cur = s->batteries[slot];
        if (!cur.has_percent &&
            (slot == WP_BAT_SLOT_LEFT || slot == WP_BAT_SLOT_RIGHT) &&
            s->last_known_batteries[slot].has_percent) {
            wp_ear_status_t ear = WP_EAR_UNKNOWN;
            bool has_ear = (slot == WP_BAT_SLOT_LEFT)
                ? wp_ds_get_left_ear(s, &ear)
                : wp_ds_get_right_ear(s, &ear);
            if (has_ear && (ear == WP_EAR_IN_EAR || ear == WP_EAR_OUT_OF_EAR)) {
                wp_battery_t fb = s->last_known_batteries[slot];
                fb.status = WP_BAT_DISCHARGING;
                return fb;
            }
        }
        return cur;
    }
    return s->carry_batteries[slot];
}

bool wp_ds_display_left_ear(const wp_device_state_t *s, wp_ear_status_t *out) {
    wp_ear_status_t tmp;
    if (wp_ds_get_left_ear(s, &tmp) || wp_ds_get_right_ear(s, &tmp) || !s->is_carry_over) {
        return wp_ds_get_left_ear(s, out);
    }
    if (!s->has_carry_left_ear) return false;
    if (out) *out = s->carry_left_ear;
    return true;
}

bool wp_ds_display_right_ear(const wp_device_state_t *s, wp_ear_status_t *out) {
    wp_ear_status_t tmp;
    if (wp_ds_get_left_ear(s, &tmp) || wp_ds_get_right_ear(s, &tmp) || !s->is_carry_over) {
        return wp_ds_get_right_ear(s, out);
    }
    if (!s->has_carry_right_ear) return false;
    if (out) *out = s->carry_right_ear;
    return true;
}

void wp_ds_get_pod_settings(const wp_device_state_t *s, const wp_pod_settings_t *fallback,
                            wp_pod_settings_t *out) {
    wp_pod_settings_t fb;
    if (fallback) {
        fb = *fallback;
    } else {
        memset(&fb, 0, sizeof(fb));
    }
    wp_pod_settings_t res;
    memset(&res, 0, sizeof(res));

    res.has_listening_mode = wp_ds_get_listening_mode(s, &res.listening_mode);
    if (!res.has_listening_mode && fb.has_listening_mode) {
        res.has_listening_mode = true;
        res.listening_mode = fb.listening_mode;
    }

    res.has_conversation_awareness = wp_ds_get_conversation_awareness(s, &res.conversation_awareness);
    if (!res.has_conversation_awareness && fb.has_conversation_awareness) {
        res.has_conversation_awareness = true;
        res.conversation_awareness = fb.conversation_awareness;
    }

    res.has_personalized_volume = wp_ds_get_personalized_volume(s, &res.personalized_volume);
    if (!res.has_personalized_volume && fb.has_personalized_volume) {
        res.has_personalized_volume = true;
        res.personalized_volume = fb.personalized_volume;
    }

    res.has_one_bud_anc = wp_ds_get_one_bud_anc(s, &res.one_bud_anc);
    if (!res.has_one_bud_anc && fb.has_one_bud_anc) {
        res.has_one_bud_anc = true;
        res.one_bud_anc = fb.one_bud_anc;
    }

    res.has_press_speed = wp_ds_get_press_speed(s, &res.press_speed);
    if (!res.has_press_speed && fb.has_press_speed) {
        res.has_press_speed = true;
        res.press_speed = fb.press_speed;
    }

    res.has_hold_duration = wp_ds_get_hold_duration(s, &res.hold_duration);
    if (!res.has_hold_duration && fb.has_hold_duration) {
        res.has_hold_duration = true;
        res.hold_duration = fb.hold_duration;
    }

    res.has_tone_volume = wp_ds_get_tone_volume(s, &res.tone_volume);
    if (!res.has_tone_volume && fb.has_tone_volume) {
        res.has_tone_volume = true;
        res.tone_volume = fb.tone_volume;
    }

    res.has_hearing_aid_enrolled = wp_ds_get_hearing_aid_enrolled(s, &res.hearing_aid_enrolled);
    if (!res.has_hearing_aid_enrolled) {
        res.has_hearing_aid_enrolled = fb.has_hearing_aid_enrolled;
        res.hearing_aid_enrolled = fb.hearing_aid_enrolled;
        res.hearing_aid_enabled = fb.hearing_aid_enabled;
    } else {
        res.hearing_aid_enabled = wp_ds_get_hearing_aid_enabled(s);
    }

    res.has_media_assist_calls = wp_ds_get_media_assist_calls(s, &res.media_assist_calls);
    if (!res.has_media_assist_calls && fb.has_media_assist_calls) {
        res.has_media_assist_calls = true;
        res.media_assist_calls = fb.media_assist_calls;
    }

    res.has_media_assist_media = wp_ds_get_media_assist_media(s, &res.media_assist_media);
    if (!res.has_media_assist_media && fb.has_media_assist_media) {
        res.has_media_assist_media = true;
        res.media_assist_media = fb.media_assist_media;
    }

    *out = res;
}
