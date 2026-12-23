#ifndef XPODS_CORE_MODELS_H
#define XPODS_CORE_MODELS_H

#include "common/win32_sync.h"

/* Feature capability bitmask (matches Core/DeviceState.cs DeviceCapabilities). */
typedef enum wp_device_caps {
    WP_CAP_NONE                   = 0,
    WP_CAP_LISTENING_MODE         = 1u << 0,
    WP_CAP_ADAPTIVE               = 1u << 1,
    WP_CAP_EAR_DETECTION          = 1u << 2,
    WP_CAP_CONVERSATION_AWARENESS = 1u << 3,
    WP_CAP_ONE_BUD_ANC            = 1u << 4,
    WP_CAP_PERSONALIZED_VOLUME    = 1u << 5,
    WP_CAP_ALLOW_OFF              = 1u << 6,
    WP_CAP_MIC_SIDE               = 1u << 7,
    WP_CAP_PRESS_SPEED            = 1u << 8,
    WP_CAP_HOLD_DURATION          = 1u << 9,
    WP_CAP_TONE_VOLUME            = 1u << 10,
    WP_CAP_HEARING_AID            = 1u << 11,
    WP_CAP_HEART_RATE             = 1u << 12,
    WP_CAP_MEDIA_ASSIST           = 1u << 13
} wp_device_caps_t;

typedef struct wp_airpods_model {
    const char *name;
    const char *art;
    const char *asset_id;
    const char *anim_id;
    uint32_t capabilities;
    bool single_battery;
    bool stereo_mic;
} wp_airpods_model_t;

const wp_airpods_model_t *wp_model_unknown(void);
const wp_airpods_model_t *wp_model_from_proximity_id(uint16_t id);
const char *wp_model_number_of(uint16_t product_id);
const wp_airpods_model_t *wp_model_from_number(const char *number);
bool wp_model_has_stereo_mic(const char *number);

#endif /* XPODS_CORE_MODELS_H */
