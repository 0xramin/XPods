#include "audio/dsp/stft.h"
#include "audio/dsp/fft.h"
#include <math.h>

#define WP_PI 3.14159265358979323846

struct wp_stft {
    wp_real_fft_t *fft;
    int fft_size;
    int hop;
    int window_size;
    float *analysis_win;
    float *synthesis_win;
    float *input;
    float *frame;
    float *overlap;
};

wp_stft_t *wp_stft_create(int fft_size, int hop, wp_stft_window_t window, int window_size) {
    if (window_size == 0) window_size = fft_size;
    if (window_size < 1 || window_size > fft_size) return NULL;
    if (hop < 1 || hop > window_size) return NULL;

    wp_stft_t *s = (wp_stft_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->fft = wp_real_fft_create(fft_size);
    if (!s->fft) { free(s); return NULL; }
    s->fft_size = fft_size;
    s->hop = hop;
    s->window_size = window_size;

    s->analysis_win = (float *)calloc((size_t)window_size, sizeof(float));
    s->synthesis_win = (float *)calloc((size_t)window_size, sizeof(float));
    s->input = (float *)calloc((size_t)window_size, sizeof(float));
    s->frame = (float *)calloc((size_t)fft_size, sizeof(float));
    s->overlap = (float *)calloc((size_t)window_size, sizeof(float));
    if (!s->analysis_win || !s->synthesis_win || !s->input || !s->frame || !s->overlap) {
        wp_stft_destroy(s);
        return NULL;
    }

    for (int n = 0; n < window_size; n++) {
        double hann = 0.5 - 0.5 * cos(2.0 * WP_PI * (double)n / (double)window_size);
        double sine = sin(WP_PI * ((double)n + 0.5) / (double)window_size);
        s->analysis_win[n] = (float)(window == WP_STFT_SQRT_HANN
            ? sqrt(hann)
            : sin(0.5 * WP_PI * sine * sine));
    }

    for (int n = 0; n < window_size; n++) {
        double sum = 0.0;
        for (int j = n % hop; j < window_size; j += hop) {
            sum += (double)s->analysis_win[j] * (double)s->analysis_win[j];
        }
        if (sum <= 1e-9) {
            wp_stft_destroy(s);
            return NULL;
        }
        s->synthesis_win[n] = (float)((double)s->analysis_win[n] / sum);
    }
    return s;
}

void wp_stft_destroy(wp_stft_t *s) {
    if (!s) return;
    wp_real_fft_destroy(s->fft);
    free(s->analysis_win);
    free(s->synthesis_win);
    free(s->input);
    free(s->frame);
    free(s->overlap);
    free(s);
}

int wp_stft_hop(const wp_stft_t *s) { return s ? s->hop : 0; }
int wp_stft_window_size(const wp_stft_t *s) { return s ? s->window_size : 0; }
int wp_stft_bins(const wp_stft_t *s) { return s ? wp_real_fft_bins(s->fft) : 0; }
int wp_stft_latency_samples(const wp_stft_t *s) { return s ? (s->window_size - s->hop) : 0; }

void wp_stft_analyze(wp_stft_t *s, const float *input, float *spectrum) {
    int keep = s->window_size - s->hop;
    if (keep > 0) {
        memmove(s->input, s->input + s->hop, (size_t)keep * sizeof(float));
    }
    memcpy(s->input + keep, input, (size_t)s->hop * sizeof(float));
    for (int n = 0; n < s->window_size; n++) {
        s->frame[n] = s->input[n] * s->analysis_win[n];
    }
    if (s->fft_size > s->window_size) {
        memset(s->frame + s->window_size, 0, (size_t)(s->fft_size - s->window_size) * sizeof(float));
    }
    wp_real_fft_forward(s->fft, s->frame, spectrum);
}

void wp_stft_synthesize(wp_stft_t *s, const float *spectrum, float *output) {
    wp_real_fft_inverse(s->fft, spectrum, s->frame);
    for (int n = 0; n < s->window_size; n++) {
        s->overlap[n] += s->frame[n] * s->synthesis_win[n];
    }
    memcpy(output, s->overlap, (size_t)s->hop * sizeof(float));
    int keep = s->window_size - s->hop;
    if (keep > 0) {
        memmove(s->overlap, s->overlap + s->hop, (size_t)keep * sizeof(float));
    }
    memset(s->overlap + keep, 0, (size_t)s->hop * sizeof(float));
}
