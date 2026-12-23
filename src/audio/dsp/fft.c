#include "audio/dsp/fft.h"
#include <math.h>

#define WP_PI      3.14159265358979323846
#define SIN60      0.866025403784438647f
#define COS72      0.309016994374947424f
#define COS144    (-0.809016994374947424f)
#define SIN72      0.951056516295153572f
#define SIN144     0.587785252292473129f

struct wp_real_fft {
    int size;
    int half;
    int stage_count;
    int radix[32];
    int tw_offset[32];
    float *twiddles;
    float *split;
    float *buf_a;
    float *buf_b;
};

static void radix2(const float *x, float *y, int s, int m, const float *tw) {
    int sm = s * m;
    for (int j = 0; j < m; j++) {
        float w1r = tw[2 * j], w1i = tw[2 * j + 1];
        const float *i0 = x + 2 * s * j;
        float *o0 = y + 2 * s * 2 * j;
        for (int q = 0; q < s; q++) {
            const float *a = i0 + 2 * q;
            float *o = o0 + 2 * q;
            float a0r = a[0], a0i = a[1];
            float a1r = a[2 * sm], a1i = a[2 * sm + 1];
            o[0] = a0r + a1r;
            o[1] = a0i + a1i;
            float dr = a0r - a1r, di = a0i - a1i;
            o[2 * s] = dr * w1r - di * w1i;
            o[2 * s + 1] = dr * w1i + di * w1r;
        }
    }
}

static void radix3(const float *x, float *y, int s, int m, const float *tw) {
    int sm = s * m;
    for (int j = 0; j < m; j++) {
        float w1r = tw[4 * j], w1i = tw[4 * j + 1];
        float w2r = tw[4 * j + 2], w2i = tw[4 * j + 3];
        const float *i0 = x + 2 * s * j;
        float *o0 = y + 2 * s * 3 * j;
        for (int q = 0; q < s; q++) {
            const float *a = i0 + 2 * q;
            float *o = o0 + 2 * q;
            float a0r = a[0], a0i = a[1];
            float a1r = a[2 * sm], a1i = a[2 * sm + 1];
            float a2r = a[4 * sm], a2i = a[4 * sm + 1];
            float t1r = a1r + a2r, t1i = a1i + a2i;
            float t2r = a1r - a2r, t2i = a1i - a2i;
            float m1r = a0r - 0.5f * t1r, m1i = a0i - 0.5f * t1i;
            float m2r = SIN60 * t2i, m2i = -SIN60 * t2r;
            o[0] = a0r + t1r;
            o[1] = a0i + t1i;
            float y1r = m1r + m2r, y1i = m1i + m2i;
            float y2r = m1r - m2r, y2i = m1i - m2i;
            o[2 * s] = y1r * w1r - y1i * w1i;
            o[2 * s + 1] = y1r * w1i + y1i * w1r;
            o[4 * s] = y2r * w2r - y2i * w2i;
            o[4 * s + 1] = y2r * w2i + y2i * w2r;
        }
    }
}

static void radix4(const float *x, float *y, int s, int m, const float *tw) {
    int sm = s * m;
    for (int j = 0; j < m; j++) {
        float w1r = tw[6 * j], w1i = tw[6 * j + 1];
        float w2r = tw[6 * j + 2], w2i = tw[6 * j + 3];
        float w3r = tw[6 * j + 4], w3i = tw[6 * j + 5];
        const float *i0 = x + 2 * s * j;
        float *o0 = y + 2 * s * 4 * j;
        for (int q = 0; q < s; q++) {
            const float *a = i0 + 2 * q;
            float *o = o0 + 2 * q;
            float a0r = a[0], a0i = a[1];
            float a1r = a[2 * sm], a1i = a[2 * sm + 1];
            float a2r = a[4 * sm], a2i = a[4 * sm + 1];
            float a3r = a[6 * sm], a3i = a[6 * sm + 1];
            float t0r = a0r + a2r, t0i = a0i + a2i;
            float t1r = a0r - a2r, t1i = a0i - a2i;
            float t2r = a1r + a3r, t2i = a1i + a3i;
            float t3r = a1i - a3i, t3i = a3r - a1r;
            o[0] = t0r + t2r;
            o[1] = t0i + t2i;
            float y1r = t1r + t3r, y1i = t1i + t3i;
            float y2r = t0r - t2r, y2i = t0i - t2i;
            float y3r = t1r - t3r, y3i = t1i - t3i;
            o[2 * s] = y1r * w1r - y1i * w1i;
            o[2 * s + 1] = y1r * w1i + y1i * w1r;
            o[4 * s] = y2r * w2r - y2i * w2i;
            o[4 * s + 1] = y2r * w2i + y2i * w2r;
            o[6 * s] = y3r * w3r - y3i * w3i;
            o[6 * s + 1] = y3r * w3i + y3i * w3r;
        }
    }
}

static void radix5(const float *x, float *y, int s, int m, const float *tw) {
    int sm = s * m;
    for (int j = 0; j < m; j++) {
        const float *w = tw + 8 * j;
        const float *i0 = x + 2 * s * j;
        float *o0 = y + 2 * s * 5 * j;
        for (int q = 0; q < s; q++) {
            const float *a = i0 + 2 * q;
            float *o = o0 + 2 * q;
            float a0r = a[0], a0i = a[1];
            float a1r = a[2 * sm], a1i = a[2 * sm + 1];
            float a2r = a[4 * sm], a2i = a[4 * sm + 1];
            float a3r = a[6 * sm], a3i = a[6 * sm + 1];
            float a4r = a[8 * sm], a4i = a[8 * sm + 1];
            float t1r = a1r + a4r, t1i = a1i + a4i;
            float t2r = a2r + a3r, t2i = a2i + a3i;
            float t3r = a1r - a4r, t3i = a1i - a4i;
            float t4r = a2r - a3r, t4i = a2i - a3i;
            float m1r = a0r + COS72 * t1r + COS144 * t2r;
            float m1i = a0i + COS72 * t1i + COS144 * t2i;
            float m2r = a0r + COS144 * t1r + COS72 * t2r;
            float m2i = a0i + COS144 * t1i + COS72 * t2i;
            float u1r = SIN72 * t3r + SIN144 * t4r;
            float u1i = SIN72 * t3i + SIN144 * t4i;
            float u2r = SIN144 * t3r - SIN72 * t4r;
            float u2i = SIN144 * t3i - SIN72 * t4i;
            float n1r = u1i, n1i = -u1r;
            float n2r = u2i, n2i = -u2r;
            o[0] = a0r + t1r + t2r;
            o[1] = a0i + t1i + t2i;
            float y1r = m1r + n1r, y1i = m1i + n1i;
            float y2r = m2r + n2r, y2i = m2i + n2i;
            float y3r = m2r - n2r, y3i = m2i - n2i;
            float y4r = m1r - n1r, y4i = m1i - n1i;
            o[2 * s] = y1r * w[0] - y1i * w[1];
            o[2 * s + 1] = y1r * w[1] + y1i * w[0];
            o[4 * s] = y2r * w[2] - y2i * w[3];
            o[4 * s + 1] = y2r * w[3] + y2i * w[2];
            o[6 * s] = y3r * w[4] - y3i * w[5];
            o[6 * s + 1] = y3r * w[5] + y3i * w[4];
            o[8 * s] = y4r * w[6] - y4i * w[7];
            o[8 * s + 1] = y4r * w[7] + y4i * w[6];
        }
    }
}

static float *transform(wp_real_fft_t *fft, float *x, float *y) {
    int len = fft->half;
    int stride = 1;
    for (int st = 0; st < fft->stage_count; st++) {
        int p = fft->radix[st];
        int m = len / p;
        const float *tw = fft->twiddles + fft->tw_offset[st];
        switch (p) {
            case 4:  radix4(x, y, stride, m, tw); break;
            case 2:  radix2(x, y, stride, m, tw); break;
            case 3:  radix3(x, y, stride, m, tw); break;
            default: radix5(x, y, stride, m, tw); break;
        }
        float *swap = x;
        x = y;
        y = swap;
        len = m;
        stride *= p;
    }
    return x;
}

wp_real_fft_t *wp_real_fft_create(int size) {
    if (size < 2 || (size % 2) != 0) return NULL;
    int half = size / 2;
    int radix[32];
    int stage_count = 0;
    int rest = half;
    static const int primes[4] = { 4, 2, 3, 5 };
    for (int pi = 0; pi < 4; pi++) {
        while ((rest % primes[pi]) == 0) {
            if (stage_count >= 32) return NULL;
            radix[stage_count++] = primes[pi];
            rest /= primes[pi];
        }
    }
    if (rest != 1) return NULL;

    wp_real_fft_t *fft = (wp_real_fft_t *)calloc(1, sizeof(*fft));
    if (!fft) return NULL;
    fft->size = size;
    fft->half = half;
    fft->stage_count = stage_count;
    memcpy(fft->radix, radix, (size_t)stage_count * sizeof(int));

    int count = 0;
    int len = half;
    for (int st = 0; st < stage_count; st++) {
        fft->tw_offset[st] = count;
        count += 2 * (len - len / radix[st]);
        len /= radix[st];
    }

    fft->twiddles = (float *)calloc((size_t)(count > 0 ? count : 1), sizeof(float));
    fft->split = (float *)calloc((size_t)(2 * half), sizeof(float));
    fft->buf_a = (float *)calloc((size_t)(2 * half), sizeof(float));
    fft->buf_b = (float *)calloc((size_t)(2 * half), sizeof(float));
    if (!fft->twiddles || !fft->split || !fft->buf_a || !fft->buf_b) {
        wp_real_fft_destroy(fft);
        return NULL;
    }

    len = half;
    for (int st = 0; st < stage_count; st++) {
        int p = radix[st];
        int m = len / p;
        int at = fft->tw_offset[st];
        for (int j = 0; j < m; j++) {
            for (int r = 1; r < p; r++) {
                double ang = -2.0 * WP_PI * (double)(r * j) / (double)len;
                fft->twiddles[at++] = (float)cos(ang);
                fft->twiddles[at++] = (float)sin(ang);
            }
        }
        len = m;
    }

    for (int k = 0; k < half; k++) {
        double ang = -2.0 * WP_PI * (double)k / (double)size;
        fft->split[2 * k] = (float)cos(ang);
        fft->split[2 * k + 1] = (float)sin(ang);
    }
    return fft;
}

void wp_real_fft_destroy(wp_real_fft_t *fft) {
    if (!fft) return;
    free(fft->twiddles);
    free(fft->split);
    free(fft->buf_a);
    free(fft->buf_b);
    free(fft);
}

int wp_real_fft_size(const wp_real_fft_t *fft) {
    return fft ? fft->size : 0;
}

int wp_real_fft_bins(const wp_real_fft_t *fft) {
    return fft ? fft->half + 1 : 0;
}

void wp_real_fft_forward(wp_real_fft_t *fft, const float *input, float *spectrum) {
    int h = fft->half;
    memcpy(fft->buf_a, input, (size_t)fft->size * sizeof(float));
    const float *z = transform(fft, fft->buf_a, fft->buf_b);
    const float *w = fft->split;

    spectrum[0] = z[0] + z[1];
    spectrum[1] = 0.0f;
    spectrum[2 * h] = z[0] - z[1];
    spectrum[2 * h + 1] = 0.0f;
    for (int k = 1; k < h; k++) {
        float zr = z[2 * k], zi = z[2 * k + 1];
        float cr = z[2 * (h - k)], ci = -z[2 * (h - k) + 1];
        float er = 0.5f * (zr + cr), ei = 0.5f * (zi + ci);
        float or_ = 0.5f * (zi - ci), oi = -0.5f * (zr - cr);
        float wr = w[2 * k], wi = w[2 * k + 1];
        spectrum[2 * k] = er + wr * or_ - wi * oi;
        spectrum[2 * k + 1] = ei + wr * oi + wi * or_;
    }
}

void wp_real_fft_inverse(wp_real_fft_t *fft, const float *spectrum, float *output) {
    int h = fft->half;
    float *a = fft->buf_a;
    const float *w = fft->split;

    a[0] = 0.5f * (spectrum[0] + spectrum[2 * h]);
    a[1] = -0.5f * (spectrum[0] - spectrum[2 * h]);
    for (int k = 1; k < h; k++) {
        float xr = spectrum[2 * k], xi = spectrum[2 * k + 1];
        float cr = spectrum[2 * (h - k)], ci = -spectrum[2 * (h - k) + 1];
        float er = 0.5f * (xr + cr), ei = 0.5f * (xi + ci);
        float dr = 0.5f * (xr - cr), di = 0.5f * (xi - ci);
        float wr = w[2 * k], wi = -w[2 * k + 1];
        float or_ = wr * dr - wi * di, oi = wr * di + wi * dr;
        a[2 * k] = er - oi;
        a[2 * k + 1] = -(ei + or_);
    }
    const float *z = transform(fft, a, fft->buf_b);
    float scale = 1.0f / (float)h;
    for (int k = 0; k < h; k++) {
        output[2 * k] = z[2 * k] * scale;
        output[2 * k + 1] = -z[2 * k + 1] * scale;
    }
}
