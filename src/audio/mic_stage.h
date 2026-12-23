#ifndef XPODS_AUDIO_MIC_STAGE_H
#define XPODS_AUDIO_MIC_STAGE_H

#include "common/win32_sync.h"

#define WP_AUDIO_SAMPLE_RATE 48000
#define WP_AUDIO_FRAME_SIZE  480

typedef enum wp_stage_err {
    WP_STAGE_OK        = 0,
    WP_STAGE_ERR_FILE  = 1, /* "M4": missing, unreadable or damaged model file */
    WP_STAGE_ERR_OTHER = 2  /* "M0": missing DLL, init error, invalid config */
} wp_stage_err_t;

typedef struct wp_mic_stage wp_mic_stage_t;

struct wp_mic_stage {
    bool (*process)(wp_mic_stage_t *self, float *frame, size_t len);
    void (*destroy)(wp_mic_stage_t *self);
};

static inline void wp_mic_stage_destroy(wp_mic_stage_t *stage) {
    if (stage && stage->destroy) {
        stage->destroy(stage);
    }
}

/* Takes ownership of all stages in the array (frees all on failure). */
wp_mic_stage_t *wp_mic_chain_create(wp_mic_stage_t **stages, size_t count);

#endif /* XPODS_AUDIO_MIC_STAGE_H */
