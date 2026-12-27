#ifndef XPODS_CORE_DEVICE_STATE_H
#define XPODS_CORE_DEVICE_STATE_H

#include "common/win32_sync.h"
#include "core/models.h"

#define WP_DS_NOT_REPORTED          0xFFu
#define WP_DS_SETTINGS_LEN          0x40u
#define WP_DS_MEDIA_ASSIST_LEN      140u
#define WP_DS_MAX_SENT_MODES        32
#define WP_LISTENING_MODE_QUIET_MS  3000u

/* AAP battery component ids (0x04 packet). */
#define WP_AAP_COMP_HEADPHONE 0x01u
#define WP_AAP_COMP_RIGHT     0x02u
#define WP_AAP_COMP_LEFT      0x04u
#define WP_AAP_COMP_CASE      0x08u

/* AAP control-setting ids (opcode 0x09). */
#define WP_AAP_ID_MIC_SIDE              0x01u
#define WP_AAP_ID_EAR_DETECTION         0x0Au
#define WP_AAP_ID_LISTENING_MODE        0x0Du
#define WP_AAP_ID_PRESS_SPEED           0x17u
#define WP_AAP_ID_HOLD_DURATION         0x18u
#define WP_AAP_ID_STEM_MODES            0x1Au
#define WP_AAP_ID_ONE_BUD_ANC           0x1Bu
#define WP_AAP_ID_TONE_VOLUME           0x1Fu
#define WP_AAP_ID_PERSONALIZED_VOLUME   0x26u
#define WP_AAP_ID_CONVERSATION_AWARENESS 0x28u
#define WP_AAP_ID_HEARING_AID           0x2Cu
#define WP_AAP_ID_ADAPTIVE_STRENGTH     0x2Eu
#define WP_AAP_ID_HEART_RATE_STATE      0x30u
#define WP_AAP_ID_HEARING_ASSIST        0x33u
#define WP_AAP_ID_ALLOW_OFF             0x34u

#define WP_AAP_MA_CALLS_OFFSET 10u
#define WP_AAP_MA_MEDIA_OFFSET 11u

/* Change flags returned by apply/mutator calls. */
typedef enum wp_device_change {
    WP_CHG_NONE               = 0,
    WP_CHG_CONNECTION         = 1u << 0,
    WP_CHG_IDENTITY           = 1u << 1,
    WP_CHG_BATTERY            = 1u << 2,
    WP_CHG_EAR                = 1u << 3,
    WP_CHG_LISTENING_MODE     = 1u << 4,
    WP_CHG_SETTINGS           = 1u << 5,
    WP_CHG_CONVERSATION_LEVEL = 1u << 6,
    WP_CHG_HEART_RATE         = 1u << 7,
    WP_CHG_KEYS               = 1u << 8,
    WP_CHG_CAPABILITIES       = 1u << 9,
    WP_CHG_INITIAL_REPORT     = 1u << 10,
    WP_CHG_STEM_MODES         = 1u << 11
} wp_device_change_t;

typedef enum wp_session_status {
    WP_SESSION_INITIALIZING = 0,
    WP_SESSION_READY        = 1,
    WP_SESSION_NO_RESPONSE  = 2
} wp_session_status_t;

typedef enum wp_listening_mode {
    WP_LM_OFF          = 1,
    WP_LM_NC           = 2,
    WP_LM_TRANSPARENCY = 3,
    WP_LM_ADAPTIVE     = 4
} wp_listening_mode_t;

typedef enum wp_mic_side {
    WP_MIC_AUTOMATIC = 0,
    WP_MIC_RIGHT     = 1,
    WP_MIC_LEFT      = 2
} wp_mic_side_t;

typedef enum wp_press_speed {
    WP_PRESS_DEFAULT = 0,
    WP_PRESS_SLOWER  = 1,
    WP_PRESS_SLOWEST = 2
} wp_press_speed_t;

typedef enum wp_hold_duration {
    WP_HOLD_DEFAULT  = 0,
    WP_HOLD_SHORTER  = 1,
    WP_HOLD_SHORTEST = 2
} wp_hold_duration_t;

typedef enum wp_stem_modes {
    WP_STEM_NONE         = 0x00u,
    WP_STEM_OFF          = 0x01u,
    WP_STEM_NC           = 0x02u,
    WP_STEM_TRANSPARENCY = 0x04u,
    WP_STEM_ADAPTIVE     = 0x08u
} wp_stem_modes_t;

typedef enum wp_ear_status {
    WP_EAR_IN_EAR       = 0,
    WP_EAR_OUT_OF_EAR   = 1,
    WP_EAR_IN_CASE      = 2,
    WP_EAR_DISCONNECTED = 3,
    WP_EAR_UNKNOWN      = 4
} wp_ear_status_t;

typedef enum wp_battery_status {
    WP_BAT_UNKNOWN      = 0,
    WP_BAT_CHARGING     = 1,
    WP_BAT_DISCHARGING  = 2,
    WP_BAT_DISCONNECTED = 3
} wp_battery_status_t;

typedef enum wp_heart_rate_status {
    WP_HR_OFF        = 0,
    WP_HR_STARTING   = 1,
    WP_HR_STREAMING  = 2,
    WP_HR_NO_READING = 3,
    WP_HR_FAILED     = 4
} wp_heart_rate_status_t;

enum {
    WP_BAT_SLOT_LEFT      = 0,
    WP_BAT_SLOT_RIGHT     = 1,
    WP_BAT_SLOT_CASE      = 2,
    WP_BAT_SLOT_HEADPHONE = 3
};

typedef struct wp_battery {
    bool has_percent;
    uint8_t percent;
    wp_battery_status_t status;
} wp_battery_t;

static inline bool wp_battery_eq(wp_battery_t a, wp_battery_t b) {
    return a.has_percent == b.has_percent && a.percent == b.percent && a.status == b.status;
}

typedef struct wp_pod_settings {
    bool has_listening_mode;
    wp_listening_mode_t listening_mode;
    bool has_conversation_awareness;
    bool conversation_awareness;
    bool has_personalized_volume;
    bool personalized_volume;
    bool has_one_bud_anc;
    bool one_bud_anc;
    bool has_press_speed;
    wp_press_speed_t press_speed;
    bool has_hold_duration;
    wp_hold_duration_t hold_duration;
    bool has_tone_volume;
    uint8_t tone_volume;
    bool has_hearing_aid_enrolled;
    bool hearing_aid_enrolled;
    bool hearing_aid_enabled;
    bool has_media_assist_calls;
    bool media_assist_calls;
    bool has_media_assist_media;
    bool media_assist_media;
} wp_pod_settings_t;

bool wp_pod_settings_eq(const wp_pod_settings_t *a, const wp_pod_settings_t *b);

typedef struct wp_sent_mode {
    int id;
    uint8_t mode;
} wp_sent_mode_t;

/* Flat POD device state (safe to copy by value for snapshots). */
typedef struct wp_device_state {
    wp_session_status_t status;
    uint32_t capabilities;
    uint32_t reported;
    uint32_t baseline;
    bool initial_report_done;
    wp_pod_settings_t remembered_settings;

    bool has_name;
    char name[128];
    bool has_model_number;
    char model_number[32];
    bool has_model_name;
    char model_name[64];

    uint8_t settings[WP_DS_SETTINGS_LEN];
    uint8_t hearing_aid_enabled_byte;
    bool has_media_assist;
    uint8_t media_assist[WP_DS_MEDIA_ASSIST_LEN];

    wp_battery_t batteries[4];
    wp_battery_t last_known_batteries[4];
    bool battery_reported;

    uint8_t primary_pod;
    bool bud_role_seen;
    bool has_primary_ear;
    wp_ear_status_t primary_ear;
    bool has_secondary_ear;
    wp_ear_status_t secondary_ear;

    bool has_conversation_level;
    uint8_t conversation_level;

    wp_heart_rate_status_t heart_rate;
    bool has_heart_rate_bpm;
    uint8_t heart_rate_bpm;
    uint8_t heart_rate_confidence;
    bool heart_rate_available;

    wp_sent_mode_t sent_modes[WP_DS_MAX_SENT_MODES];
    int sent_modes_count;
    int sent_mode_id;
    uint64_t sent_modes_until_ms;
    uint8_t device_mode;

    /* Carry-over values copied by value from replaced session (no dangling pointers). */
    bool is_carry_over;
    wp_battery_t carry_batteries[4];
    bool has_carry_left_ear;
    wp_ear_status_t carry_left_ear;
    bool has_carry_right_ear;
    wp_ear_status_t carry_right_ear;
} wp_device_state_t;

void wp_device_state_init(wp_device_state_t *s, uint32_t remembered, uint32_t baseline,
                          const wp_pod_settings_t *remembered_settings);
void wp_device_state_carry_over(wp_device_state_t *s, const wp_device_state_t *previous);
void wp_device_state_finish_initial_report(wp_device_state_t *s);

uint32_t wp_ds_observe(wp_device_state_t *s, uint32_t caps);
uint32_t wp_ds_set_baseline(wp_device_state_t *s, uint32_t baseline);
bool wp_ds_set_setting(wp_device_state_t *s, uint8_t id, uint8_t value);
bool wp_ds_set_hearing_aid_enabled_byte(wp_device_state_t *s, uint8_t value);
bool wp_ds_set_media_assist(wp_device_state_t *s, const uint8_t *record, size_t len);
uint32_t wp_ds_set_primary_pod(wp_device_state_t *s, uint8_t component, bool from_bud_role);
bool wp_ds_set_battery(wp_device_state_t *s, uint8_t component, wp_battery_t battery);

int wp_ds_push_listening_mode(wp_device_state_t *s, uint8_t mode);
int wp_ds_push_listening_mode_at(wp_device_state_t *s, uint8_t mode, uint64_t now_ms);
bool wp_ds_is_newest_listening_mode(const wp_device_state_t *s, int id);
bool wp_ds_drop_listening_mode(wp_device_state_t *s, int id);
bool wp_ds_report_listening_mode(wp_device_state_t *s, uint8_t value);
bool wp_ds_report_listening_mode_at(wp_device_state_t *s, uint8_t value, uint64_t now_ms);
bool wp_ds_expire_listening_modes(wp_device_state_t *s, int64_t *out_wait_ms);
bool wp_ds_expire_listening_modes_at(wp_device_state_t *s, uint64_t now_ms, int64_t *out_wait_ms);

/* Typed getters. */
bool wp_ds_get_listening_mode(const wp_device_state_t *s, wp_listening_mode_t *out);
bool wp_ds_get_ear_detection(const wp_device_state_t *s, bool *out);
bool wp_ds_get_conversation_awareness(const wp_device_state_t *s, bool *out);
bool wp_ds_get_personalized_volume(const wp_device_state_t *s, bool *out);
bool wp_ds_get_allow_off(const wp_device_state_t *s, bool *out);
bool wp_ds_get_one_bud_anc(const wp_device_state_t *s, bool *out);
bool wp_ds_get_stem_modes(const wp_device_state_t *s, wp_stem_modes_t *out);
bool wp_ds_get_mic_side(const wp_device_state_t *s, wp_mic_side_t *out);
bool wp_ds_get_press_speed(const wp_device_state_t *s, wp_press_speed_t *out);
bool wp_ds_get_hold_duration(const wp_device_state_t *s, wp_hold_duration_t *out);
bool wp_ds_get_tone_volume(const wp_device_state_t *s, uint8_t *out);
bool wp_ds_get_hearing_aid_enrolled(const wp_device_state_t *s, bool *out);
bool wp_ds_get_hearing_aid_enabled(const wp_device_state_t *s);
bool wp_ds_get_hearing_assist(const wp_device_state_t *s, bool *out);
bool wp_ds_get_media_assist_calls(const wp_device_state_t *s, bool *out);
bool wp_ds_get_media_assist_media(const wp_device_state_t *s, bool *out);
bool wp_ds_get_heart_rate_supported(const wp_device_state_t *s);

bool wp_ds_get_left_ear(const wp_device_state_t *s, wp_ear_status_t *out);
bool wp_ds_get_right_ear(const wp_device_state_t *s, wp_ear_status_t *out);

/* Display accessors that apply carry-over until this session reports its own data. */
wp_battery_t wp_ds_display_battery(const wp_device_state_t *s, int slot);
bool wp_ds_display_left_ear(const wp_device_state_t *s, wp_ear_status_t *out);
bool wp_ds_display_right_ear(const wp_device_state_t *s, wp_ear_status_t *out);

void wp_ds_get_pod_settings(const wp_device_state_t *s, const wp_pod_settings_t *fallback,
                            wp_pod_settings_t *out);

#endif /* XPODS_CORE_DEVICE_STATE_H */
