#ifndef XPODS_AUDIO_DSP_BIQUAD_H
#define XPODS_AUDIO_DSP_BIQUAD_H

#include "common/win32_sync.h"

typedef struct wp_biquad {
    float b0;
    float b1;
    float b2;
    float a1;
    float a2;
    float z1;
    float z2;
} wp_biquad_t;

wp_biquad_t wp_biquad_low_pass(float sample_rate, float frequency, float q);
wp_biquad_t wp_biquad_high_pass(float sample_rate, float frequency, float q);
wp_biquad_t wp_biquad_peaking(float sample_rate, float frequency, float q, float gain_db);
wp_biquad_t wp_biquad_high_shelf(float sample_rate, float frequency, float q, float gain_db);

void wp_biquad_process(wp_biquad_t *b, float *samples, size_t len);

#endif /* XPODS_AUDIO_DSP_BIQUAD_H */
