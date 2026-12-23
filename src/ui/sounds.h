#ifndef XPODS_UI_SOUNDS_H
#define XPODS_UI_SOUNDS_H

#include "common/win32_sync.h"

typedef enum wp_sound_cue {
    WP_CUE_ON              = 0,
    WP_CUE_OFF             = 1,
    WP_CUE_STANDARD        = 2,
    WP_CUE_VOICE_ISOLATION = 3,
    WP_CUE_WIDE_SPECTRUM   = 4,
    WP_CUE_ERROR           = 5,
    WP_CUE_COUNT           = 6
} wp_sound_cue_t;

/* Synthesizes interleaved stereo float PCM peak-normalized to 0.25f. Caller frees *out_stereo. */
bool wp_sounds_render_cue(wp_sound_cue_t cue, int sample_rate,
                          float **out_stereo, size_t *out_frames);

/* Plays asynchronously on the default multimedia output via WASAPI. */
void wp_sounds_play(wp_sound_cue_t cue);

#endif /* XPODS_UI_SOUNDS_H */
