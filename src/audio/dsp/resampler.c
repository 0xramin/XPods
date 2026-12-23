#include "audio/dsp/resampler.h"
#include <math.h>

#define WP_PI       3.14159265358979323846
#define CUTOFF_HZ   7500.0
#define SAMPLE_RATE 48000.0
#define KAISER_BETA 8.96

static INIT_ONCE g_resamp_once = INIT_ONCE_STATIC_INIT;
static float g_filter[WP_RESAMP_TAPS];
static float g_phases[WP_RESAMP_FACTOR][WP_RESAMP_PHASE_TAPS];

static double bessel_i0(double x) {
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; k < 50; k++) {
        double f = x / (2.0 * (double)k);
        term *= f * f;
        sum += term;
    }
    return sum;
}

static BOOL CALLBACK design_tables(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    const int center = WP_RESAMP_TAPS / 2;
    double fc = CUTOFF_HZ / SAMPLE_RATE;
    double i0_beta = bessel_i0(KAISER_BETA);
    double taps[WP_RESAMP_TAPS];
    double total = 0.0;

    for (int n = 0; n < WP_RESAMP_TAPS; n++) {
        int t = n - center;
        double sinc = (t == 0) ? (2.0 * fc) : (sin(2.0 * WP_PI * fc * (double)t) / (WP_PI * (double)t));
        double r = (double)t / (double)center;
        double sq = 1.0 - r * r;
        taps[n] = sinc * bessel_i0(KAISER_BETA * sqrt(sq > 0.0 ? sq : 0.0)) / i0_beta;
        total += taps[n];
    }
    for (int n = 0; n < WP_RESAMP_TAPS; n++) {
        g_filter[n] = (float)(taps[n] / total);
    }
    for (int r = 0; r < WP_RESAMP_FACTOR; r++) {
        for (int k = 0; k < WP_RESAMP_PHASE_TAPS; k++) {
            int tap = WP_RESAMP_FACTOR * k + r;
            g_phases[r][WP_RESAMP_PHASE_TAPS - 1 - k] =
                (tap < WP_RESAMP_TAPS) ? ((float)WP_RESAMP_FACTOR * g_filter[tap]) : 0.0f;
        }
    }
    return TRUE;
}

static void ensure_tables(void) {
    InitOnceExecuteOnce(&g_resamp_once, design_tables, NULL, NULL);
}

static float dot_f32(const float *a, const float *b, size_t n) {
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
    size_t i = 0;
    for (; i + 3 < n; i += 4) {
        s0 += a[i] * b[i];
        s1 += a[i + 1] * b[i + 1];
        s2 += a[i + 2] * b[i + 2];
        s3 += a[i + 3] * b[i + 3];
    }
    float sum = (s0 + s1) + (s2 + s3);
    for (; i < n; i++) sum += a[i] * b[i];
    return sum;
}

void wp_downsampler_init(wp_downsampler_48_to_16_t *d) {
    ensure_tables();
    memset(d, 0, sizeof(*d));
}

void wp_downsampler_process(wp_downsampler_48_to_16_t *d, const float *in_48k, size_t in_len, float *out_16k) {
    ensure_tables();
    const size_t history = WP_RESAMP_TAPS - 1;
    if (in_len > WP_RESAMP_MAX_IN_48K) return;
    memcpy(d->buffer + history, in_48k, in_len * sizeof(float));
    size_t out_len = in_len / WP_RESAMP_FACTOR;
    for (size_t i = 0; i < out_len; i++) {
        out_16k[i] = dot_f32(g_filter, d->buffer + WP_RESAMP_FACTOR * i, WP_RESAMP_TAPS);
    }
    memmove(d->buffer, d->buffer + in_len, history * sizeof(float));
}

void wp_upsampler_init(wp_upsampler_16_to_48_t *u) {
    ensure_tables();
    memset(u, 0, sizeof(*u));
}

void wp_upsampler_process(wp_upsampler_16_to_48_t *u, const float *in_16k, size_t in_len, float *out_48k) {
    ensure_tables();
    const size_t history = WP_RESAMP_PHASE_TAPS - 1;
    if (in_len > WP_RESAMP_MAX_IN_16K) return;
    memcpy(u->buffer + history, in_16k, in_len * sizeof(float));
    for (size_t n = 0; n < in_len; n++) {
        const float *win = u->buffer + n;
        for (int r = 0; r < WP_RESAMP_FACTOR; r++) {
            out_48k[WP_RESAMP_FACTOR * n + (size_t)r] = dot_f32(g_phases[r], win, WP_RESAMP_PHASE_TAPS);
        }
    }
    memmove(u->buffer, u->buffer + in_len, history * sizeof(float));
}
