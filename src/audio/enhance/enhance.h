#ifndef XPODS_AUDIO_ENHANCE_H
#define XPODS_AUDIO_ENHANCE_H

#include "audio/mic_stage.h"
#include "audio/dsp/biquad.h"
#include <math.h>

#define WP_ENH_SAMPLE_RATE      48000.0f
#define WP_ENH_POWER_DB_PER_L2  3.01029996f
#define WP_ENH_LOG2_PER_DB      0.166096404f

static inline float wp_enh_db_to_gain(float db) {
    return powf(10.0f, db / 20.0f);
}

static inline float wp_enh_power_to_db(float power) {
    return 10.0f * log10f(power + 1e-12f);
}

static inline float wp_enh_coeff(float ms) {
    return expf(-1.0f / (ms * 0.001f * WP_ENH_SAMPLE_RATE));
}

wp_mic_stage_t *wp_stage_gain_create(float db);
wp_mic_stage_t *wp_stage_eq_create(const wp_biquad_t *filters, size_t count);
wp_mic_stage_t *wp_stage_compressor_create(float threshold_db, float ratio, float knee_db,
                                           float attack_ms, float release_ms);
wp_mic_stage_t *wp_stage_deesser_create(float threshold_db, float ratio, float max_reduction_db);
wp_mic_stage_t *wp_stage_expander_create(float threshold_db, float ratio, float floor_db,
                                         float hold_ms, float release_db_per_sec);
wp_mic_stage_t *wp_stage_leveller_create(float target_db, float max_gain_db, float noise_ceiling_db,
                                         wp_stage_err_t *out_err);

/* Voice enhancement chains (matching VoiceEnhancements.cs / WebRtcEnhancements.cs). */
wp_mic_stage_t *wp_enh_clean_eq_create(void);
wp_mic_stage_t *wp_enh_apple_inspired_create(wp_stage_err_t *out_err);
wp_mic_stage_t *wp_enh_agc2_clean_eq_create(wp_stage_err_t *out_err);
wp_mic_stage_t *wp_enh_agc2_full_clean_eq_create(wp_stage_err_t *out_err);

#endif /* XPODS_AUDIO_ENHANCE_H */
