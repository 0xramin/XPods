#include "audio/dsp/biquad.h"
#include <math.h>

#define WP_PI 3.14159265358979323846

static wp_biquad_t make_biquad(double b0, double b1, double b2, double a0, double a1, double a2) {
    wp_biquad_t b;
    b.b0 = (float)(b0 / a0);
    b.b1 = (float)(b1 / a0);
    b.b2 = (float)(b2 / a0);
    b.a1 = (float)(a1 / a0);
    b.a2 = (float)(a2 / a0);
    b.z1 = 0.0f;
    b.z2 = 0.0f;
    return b;
}

static void angle(float sample_rate, float frequency, float q, double *out_cos, double *out_alpha) {
    double w0 = 2.0 * WP_PI * (double)frequency / (double)sample_rate;
    *out_cos = cos(w0);
    *out_alpha = sin(w0) / (2.0 * (double)q);
}

wp_biquad_t wp_biquad_low_pass(float sample_rate, float frequency, float q) {
    double c = 0.0, a = 0.0;
    angle(sample_rate, frequency, q, &c, &a);
    return make_biquad((1.0 - c) * 0.5, 1.0 - c, (1.0 - c) * 0.5, 1.0 + a, -2.0 * c, 1.0 - a);
}

wp_biquad_t wp_biquad_high_pass(float sample_rate, float frequency, float q) {
    double c = 0.0, a = 0.0;
    angle(sample_rate, frequency, q, &c, &a);
    return make_biquad((1.0 + c) * 0.5, -(1.0 + c), (1.0 + c) * 0.5, 1.0 + a, -2.0 * c, 1.0 - a);
}

wp_biquad_t wp_biquad_peaking(float sample_rate, float frequency, float q, float gain_db) {
    double c = 0.0, alpha = 0.0;
    angle(sample_rate, frequency, q, &c, &alpha);
    double a = pow(10.0, (double)gain_db / 40.0);
    return make_biquad(1.0 + alpha * a, -2.0 * c, 1.0 - alpha * a,
                       1.0 + alpha / a, -2.0 * c, 1.0 - alpha / a);
}

wp_biquad_t wp_biquad_high_shelf(float sample_rate, float frequency, float q, float gain_db) {
    double c = 0.0, alpha = 0.0;
    angle(sample_rate, frequency, q, &c, &alpha);
    double a = pow(10.0, (double)gain_db / 40.0);
    double k = 2.0 * sqrt(a) * alpha;
    return make_biquad(
        a * ((a + 1.0) + (a - 1.0) * c + k),
        -2.0 * a * ((a - 1.0) + (a + 1.0) * c),
        a * ((a + 1.0) + (a - 1.0) * c - k),
        (a + 1.0) - (a - 1.0) * c + k,
        2.0 * ((a - 1.0) - (a + 1.0) * c),
        (a + 1.0) - (a - 1.0) * c - k);
}

void wp_biquad_process(wp_biquad_t *b, float *samples, size_t len) {
    float z1 = b->z1;
    float z2 = b->z2;
    for (size_t i = 0; i < len; i++) {
        float x = samples[i];
        float y = b->b0 * x + z1;
        z1 = b->b1 * x - b->a1 * y + z2;
        z2 = b->b2 * x - b->a2 * y;
        samples[i] = y;
    }
    b->z1 = fabsf(z1) < 1e-25f ? 0.0f : z1;
    b->z2 = fabsf(z2) < 1e-25f ? 0.0f : z2;
}
