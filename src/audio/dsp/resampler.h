#ifndef XPODS_AUDIO_DSP_RESAMPLER_H
#define XPODS_AUDIO_DSP_RESAMPLER_H

#include "common/win32_sync.h"

#define WP_RESAMP_FACTOR        3
#define WP_RESAMP_HALF_ORDER16K 45
#define WP_RESAMP_TAPS          (6 * WP_RESAMP_HALF_ORDER16K + 1) /* 271 */
#define WP_RESAMP_MAX_IN_48K    480
#define WP_RESAMP_MAX_IN_16K    (WP_RESAMP_MAX_IN_48K / WP_RESAMP_FACTOR) /* 160 */
#define WP_RESAMP_PHASE_TAPS    ((WP_RESAMP_TAPS + WP_RESAMP_FACTOR - 1) / WP_RESAMP_FACTOR) /* 91 */
#define WP_DOWN_LATENCY_16K     WP_RESAMP_HALF_ORDER16K /* 45 */
#define WP_UP_LATENCY_48K       (WP_RESAMP_HALF_ORDER16K * WP_RESAMP_FACTOR) /* 135 */

typedef struct wp_downsampler_48_to_16 {
    float buffer[(WP_RESAMP_TAPS - 1) + WP_RESAMP_MAX_IN_48K];
} wp_downsampler_48_to_16_t;

typedef struct wp_upsampler_16_to_48 {
    float buffer[(WP_RESAMP_PHASE_TAPS - 1) + WP_RESAMP_MAX_IN_16K];
} wp_upsampler_16_to_48_t;

void wp_downsampler_init(wp_downsampler_48_to_16_t *d);
void wp_downsampler_process(wp_downsampler_48_to_16_t *d, const float *in_48k, size_t in_len, float *out_16k);

void wp_upsampler_init(wp_upsampler_16_to_48_t *u);
void wp_upsampler_process(wp_upsampler_16_to_48_t *u, const float *in_16k, size_t in_len, float *out_48k);

#endif /* XPODS_AUDIO_DSP_RESAMPLER_H */
