#include "core/models.h"

#define CAPS_AIRPODS12 (WP_CAP_EAR_DETECTION | WP_CAP_MIC_SIDE)
#define CAPS_CONTROLS  (WP_CAP_PRESS_SPEED | WP_CAP_HOLD_DURATION | WP_CAP_TONE_VOLUME)
#define CAPS_AIRPODS3  (CAPS_AIRPODS12 | CAPS_CONTROLS)
#define CAPS_AIRPODS4  (CAPS_AIRPODS3 | WP_CAP_PERSONALIZED_VOLUME)
#define CAPS_AIRPODS4_ANC (CAPS_AIRPODS4 | WP_CAP_LISTENING_MODE | WP_CAP_ADAPTIVE \
                         | WP_CAP_CONVERSATION_AWARENESS | WP_CAP_ONE_BUD_ANC)
#define CAPS_PRO1      (CAPS_AIRPODS3 | WP_CAP_LISTENING_MODE | WP_CAP_ONE_BUD_ANC)
#define CAPS_PRO2      (CAPS_AIRPODS4_ANC | WP_CAP_ALLOW_OFF | WP_CAP_HEARING_AID | WP_CAP_MEDIA_ASSIST)
#define CAPS_PRO3      (CAPS_PRO2 | WP_CAP_HEART_RATE)
#define CAPS_MAX1      (WP_CAP_EAR_DETECTION | CAPS_CONTROLS | WP_CAP_LISTENING_MODE)
#define CAPS_MAX2      (CAPS_MAX1 | WP_CAP_ADAPTIVE | WP_CAP_CONVERSATION_AWARENESS | WP_CAP_PERSONALIZED_VOLUME)

static const wp_airpods_model_t g_unknown = {
    "AirPods", "airpods", "0f20", "0f20", WP_CAP_NONE, false, true
};

static const wp_airpods_model_t g_models[] = {
    /* 0 */  { "AirPods 1",       "airpods",  "0220", "0f20", CAPS_AIRPODS12,    false, false },
    /* 1 */  { "AirPods 2",       "airpods",  "0f20", "0f20", CAPS_AIRPODS12,    false, false },
    /* 2 */  { "AirPods 3",       "airpods4", "1320", "1320", CAPS_AIRPODS3,     false, false },
    /* 3 */  { "AirPods 4",       "airpods4", "1920", "1920", CAPS_AIRPODS4,     false, true  },
    /* 4 */  { "AirPods 4 (ANC)", "airpods4", "1b20", "1920", CAPS_AIRPODS4_ANC, false, true  },
    /* 5 */  { "AirPods 5",       "airpods4", "3020", "1920", CAPS_AIRPODS4_ANC, false, true  },
    /* 6 */  { "AirPods Pro 1",   "pro",      "0e20", "0e20", CAPS_PRO1,         false, false },
    /* 7 */  { "AirPods Pro 2",   "pro",      "2420", "1420", CAPS_PRO2,         false, true  },
    /* 8 */  { "AirPods Pro 3",   "pro",      "2720", "2720", CAPS_PRO3,         false, true  },
    /* 9 */  { "AirPods Max 1",   "max",      "0a20", "0a20", CAPS_MAX1,         true,  false },
    /* 10 */ { "AirPods Max 2",   "max",      "1f20", "0a20", CAPS_MAX2,         true,  true  }
};

typedef struct id_entry {
    uint16_t id;
    size_t model_idx;
    const char *primary_number;
} id_entry_t;

static const id_entry_t g_by_id[] = {
    { 0x2002u, 0, "A1523" },
    { 0x200Fu, 1, "A2032" },
    { 0x2013u, 2, "A2565" },
    { 0x2019u, 3, "A3053" },
    { 0x201Bu, 4, "A3056" },
    { 0x2030u, 5, "A3531" },
    { 0x2036u, 5, "A3531" },
    { 0x200Eu, 6, "A2084" },
    { 0x2014u, 7, "A2931" },
    { 0x2024u, 7, "A2931" },
    { 0x2027u, 8, "A3063" },
    { 0x200Au, 9, "A2096" },
    { 0x201Fu, 9, "A2096" }
};

typedef struct num_entry {
    const char *number;
    size_t model_idx;
} num_entry_t;

static const num_entry_t g_by_num[] = {
    { "A1523", 0 }, { "A1722", 0 },
    { "A2032", 1 }, { "A2031", 1 },
    { "A2565", 2 }, { "A2564", 2 },
    { "A3053", 3 }, { "A3050", 3 }, { "A3054", 3 },
    { "A3056", 4 }, { "A3055", 4 }, { "A3057", 4 },
    { "A3531", 5 }, { "A3532", 5 }, { "A3533", 5 }, { "A3439", 5 }, { "A3440", 5 }, { "A3441", 5 },
    { "A2084", 6 }, { "A2083", 6 },
    { "A2931", 7 }, { "A2699", 7 }, { "A2698", 7 }, { "A3047", 7 }, { "A3048", 7 }, { "A3049", 7 },
    { "A3063", 8 }, { "A3064", 8 }, { "A3065", 8 },
    { "A2096", 9 }, { "A3184", 9 },
    { "A3454", 10 }
};

const wp_airpods_model_t *wp_model_unknown(void) {
    return &g_unknown;
}

const wp_airpods_model_t *wp_model_from_proximity_id(uint16_t id) {
    for (size_t i = 0; i < WP_ARRAY_LEN(g_by_id); i++) {
        if (g_by_id[i].id == id) {
            return &g_models[g_by_id[i].model_idx];
        }
    }
    return NULL;
}

const char *wp_model_number_of(uint16_t product_id) {
    for (size_t i = 0; i < WP_ARRAY_LEN(g_by_id); i++) {
        if (g_by_id[i].id == product_id) {
            return g_by_id[i].primary_number;
        }
    }
    return NULL;
}

const wp_airpods_model_t *wp_model_from_number(const char *number) {
    if (!number) return NULL;
    for (size_t i = 0; i < WP_ARRAY_LEN(g_by_num); i++) {
        if (wp_eq_ci(g_by_num[i].number, number)) {
            return &g_models[g_by_num[i].model_idx];
        }
    }
    return NULL;
}

bool wp_model_has_stereo_mic(const char *number) {
    const wp_airpods_model_t *m = wp_model_from_number(number);
    return (m ? m : &g_unknown)->stereo_mic;
}
