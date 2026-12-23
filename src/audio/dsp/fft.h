#ifndef XPODS_AUDIO_DSP_FFT_H
#define XPODS_AUDIO_DSP_FFT_H

#include "common/win32_sync.h"

typedef struct wp_real_fft wp_real_fft_t;

/* Even size >= 2 whose half factors into 2, 3, and 5 (e.g. 480, 512, 960, 1024). */
wp_real_fft_t *wp_real_fft_create(int size);
void wp_real_fft_destroy(wp_real_fft_t *fft);

int wp_real_fft_size(const wp_real_fft_t *fft);
int wp_real_fft_bins(const wp_real_fft_t *fft);

/* spectrum has size + 2 floats (2 * bins interleaved re/im). */
void wp_real_fft_forward(wp_real_fft_t *fft, const float *input, float *spectrum);
void wp_real_fft_inverse(wp_real_fft_t *fft, const float *spectrum, float *output);

#endif /* XPODS_AUDIO_DSP_FFT_H */
