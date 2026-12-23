#ifndef XPODS_CORE_AAP_H
#define XPODS_CORE_AAP_H

#include "core/device_state.h"

#define WP_AAP_HR_SERVICE        0x54u
#define WP_AAP_HR_LEGACY_SERVICE 0x13u

typedef struct wp_proximity_keys {
    uint8_t irk[16];
    uint8_t enc_key[16];
} wp_proximity_keys_t;

extern const uint8_t WP_AAP_HANDSHAKE[16];
extern const uint8_t WP_AAP_FEATURE_FLAGS[14];
extern const uint8_t WP_AAP_REQUEST_KEYS[8];
extern const uint8_t WP_AAP_HR_CONNECT_0[16];
extern const uint8_t WP_AAP_HR_CAPS_0[7];
extern const uint8_t WP_AAP_HR_CONNECT_4[16];
extern const uint8_t WP_AAP_HR_CAPS_4[7];
extern const uint8_t WP_AAP_HR_POWER_ON[11];

static inline uint8_t wp_aap_bool(bool on) {
    return on ? 0x01u : 0x02u;
}

bool wp_aap_is_valid_stem_modes(wp_stem_modes_t modes);
bool wp_aap_is_setting(const uint8_t *p, size_t len);

void wp_aap_build_request_notifications(bool ear_detection, uint8_t out[10]);
void wp_aap_build_setting(uint8_t id, uint8_t value, uint8_t extra, uint8_t out[11]);
void wp_aap_build_tone_volume(uint8_t volume, uint8_t out[11]);
void wp_aap_build_hearing_aid(bool on, uint8_t out[11]);
void wp_aap_build_media_assist(const uint8_t record[WP_DS_MEDIA_ASSIST_LEN], bool calls, bool media,
                               uint8_t out[WP_DS_MEDIA_ASSIST_LEN]);
void wp_aap_build_heart_rate_stream(uint8_t sequence, uint8_t service, uint32_t period_us,
                                    uint8_t out[29]);

uint32_t wp_aap_apply(const uint8_t *p, size_t len, wp_device_state_t *state);
uint32_t wp_aap_apply_setting(const uint8_t *p, size_t len, wp_device_state_t *state);

/* Returns true if packet is opcode 0x31. *out_has_keys is true iff both 16-byte IRK and ENC_KEY present. */
bool wp_aap_try_parse_keys(const uint8_t *p, size_t len, wp_proximity_keys_t *out_keys, bool *out_has_keys);

#endif /* XPODS_CORE_AAP_H */
