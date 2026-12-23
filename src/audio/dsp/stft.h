#ifndef XPODS_AUDIO_DSP_STFT_H
#define XPODS_AUDIO_DSP_STFT_H

#include "common/win32_sync.h"

typedef enum wp_stft_window {
    WP_STFT_SQRT_HANN = 0,
    WP_STFT_VORBIS    = 1
} wp_stft_window_t;

typedef struct wp_stft wp_stft_t;

/* window_size == 0 means fft_size. */
wp_stft_t *wp_stft_create(int fft_size, int hop, wp_stft_window_t window, int window_size);
void wp_stft_destroy(wp_stft_t *s);

int wp_stft_hop(const wp_stft_t *s);
int wp_stft_window_size(const wp_stft_t *s);
int wp_stft_bins(const wp_stft_t *s);
int wp_stft_latency_samples(const wp_stft_t *s);

void wp_stft_analyze(wp_stft_t *s, const float *input, float *spectrum);
void wp_stft_synthesize(wp_stft_t *s, const float *spectrum, float *output);

#endif /* XPODS_AUDIO_DSP_STFT_H */
