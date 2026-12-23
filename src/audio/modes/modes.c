#include "audio/modes/modes.h"
#include "audio/native_audio_dlls.h"
#include "audio/dsp/biquad.h"
#include "audio/dsp/frame_fifo.h"
#include "audio/dsp/resampler.h"
#include "audio/dsp/stft.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static void delay_line(float *line, size_t line_len, const float *input, float *output, size_t block_len) {
    size_t delay = line_len - block_len;
    memcpy(line + delay, input, block_len * sizeof(float));
    memcpy(output, line, block_len * sizeof(float));
    memmove(line, line + block_len, delay * sizeof(float));
}

static float sum_squares(const float *x, size_t len) {
    float s = 0.0f;
    for (size_t i = 0; i < len; i++) {
        s += x[i] * x[i];
    }
    return s;
}

/* ---- DfnStage ---- */

typedef struct wp_stage_dfn {
    wp_mic_stage_t base;
    wp_deepfilter_t *df;
} wp_stage_dfn_t;

static bool dfn_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_stage_dfn_t *s = (wp_stage_dfn_t *)self;
    if (len != WP_AUDIO_FRAME_SIZE) return false;
    float out[WP_AUDIO_FRAME_SIZE];
    (void)wp_deepfilter_process(s->df, out, frame);
    memcpy(frame, out, sizeof(out));
    return true;
}

static void dfn_destroy(wp_mic_stage_t *self) {
    wp_stage_dfn_t *s = (wp_stage_dfn_t *)self;
    if (s->df) wp_deepfilter_destroy(s->df);
    free(s);
}

wp_mic_stage_t *wp_stage_dfn_create(float post_filter_beta, wp_stage_err_t *out_err) {
    wp_stage_err_t err = WP_STAGE_OK;
    wp_deepfilter_t *df = wp_deepfilter_create(&err);
    if (!df) {
        if (out_err) *out_err = err;
        return NULL;
    }
    if (post_filter_beta > 0.0f) {
        wp_deepfilter_set_post_filter_beta(df, post_filter_beta);
    }
    wp_stage_dfn_t *s = (wp_stage_dfn_t *)calloc(1, sizeof(*s));
    if (!s) {
        wp_deepfilter_destroy(df);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    s->base.process = dfn_process;
    s->base.destroy = dfn_destroy;
    s->df = df;
    if (out_err) *out_err = WP_STAGE_OK;
    return &s->base;
}

/* ---- ResidualFilterStage ---- */

typedef struct wp_stage_residual {
    wp_mic_stage_t base;
    wp_mic_stage_t *model;
    int model_latency;
    wp_stft_t *output_stft;
    wp_stft_t *ref_stft;
    float *delay;
    size_t delay_len;
    float *out_spec;
    float *ref_spec;
    float *power;
    float *noise;
    float *gain;
    int bins;
    float floor_gain;
    bool started;
} wp_stage_residual_t;

static void residual_update_gains(wp_stage_residual_t *r) {
    const float power_smoothing = 0.8f;
    const float noise_rise_per_hop = 1.0116f;
    const float power_floor = 1e-12f;
    const float oversubtraction = 2.0f;
    const float gain_smoothing = 0.7f;

    for (int k = 0; k < r->bins; k++) {
        float re = r->ref_spec[2 * k];
        float im = r->ref_spec[2 * k + 1];
        float p = re * re + im * im + power_floor;
        float pwr = r->started ? power_smoothing * r->power[k] + (1.0f - power_smoothing) * p : p;
        r->power[k] = pwr;
        if (r->started) {
            float raised = r->noise[k] * noise_rise_per_hop;
            r->noise[k] = pwr < raised ? pwr : raised;
        } else {
            r->noise[k] = pwr;
        }
        float g = 1.0f - oversubtraction * r->noise[k] / p;
        if (g < r->floor_gain) g = r->floor_gain;
        r->gain[k] = gain_smoothing * r->gain[k] + (1.0f - gain_smoothing) * g;
    }
    r->started = true;
}

static bool residual_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_stage_residual_t *r = (wp_stage_residual_t *)self;
    const float silence_level = 1e-6f;
    if (len != WP_AUDIO_FRAME_SIZE) return false;

    const float *ref = frame;
    if (r->model) {
        memmove(r->delay, r->delay + WP_AUDIO_FRAME_SIZE,
                (size_t)r->model_latency * sizeof(float));
        memcpy(r->delay + r->model_latency, frame, WP_AUDIO_FRAME_SIZE * sizeof(float));
        ref = r->delay;
    }

    bool track = false;
    for (size_t i = 0; i < WP_AUDIO_FRAME_SIZE; i++) {
        if (fabsf(ref[i]) > silence_level) {
            track = true;
            break;
        }
    }

    if (!r->model) {
        wp_stft_analyze(r->output_stft, frame, r->out_spec);
        memcpy(r->ref_spec, r->out_spec, (size_t)(2 * r->bins) * sizeof(float));
    } else {
        wp_stft_analyze(r->ref_stft, ref, r->ref_spec);
        if (!r->model->process(r->model, frame, len)) {
            return false;
        }
        wp_stft_analyze(r->output_stft, frame, r->out_spec);
    }

    if (track) {
        residual_update_gains(r);
    }
    for (int k = 0; k < r->bins; k++) {
        float g = r->gain[k];
        r->out_spec[2 * k] *= g;
        r->out_spec[2 * k + 1] *= g;
    }
    wp_stft_synthesize(r->output_stft, r->out_spec, frame);
    return true;
}

static void residual_destroy(wp_mic_stage_t *self) {
    wp_stage_residual_t *r = (wp_stage_residual_t *)self;
    wp_mic_stage_destroy(r->model);
    wp_stft_destroy(r->output_stft);
    wp_stft_destroy(r->ref_stft);
    free(r->delay);
    free(r->out_spec);
    free(r->ref_spec);
    free(r->power);
    free(r->noise);
    free(r->gain);
    free(r);
}

wp_mic_stage_t *wp_stage_residual_filter_create(wp_mic_stage_t *model, int model_latency_samples) {
    if (model_latency_samples < 0) model_latency_samples = 0;
    wp_stage_residual_t *r = (wp_stage_residual_t *)calloc(1, sizeof(*r));
    if (!r) {
        wp_mic_stage_destroy(model);
        return NULL;
    }
    r->model = model;
    r->model_latency = model_latency_samples;
    r->output_stft = wp_stft_create(960, WP_AUDIO_FRAME_SIZE, WP_STFT_SQRT_HANN, 0);
    r->ref_stft = wp_stft_create(960, WP_AUDIO_FRAME_SIZE, WP_STFT_SQRT_HANN, 0);
    if (!r->output_stft || !r->ref_stft) {
        residual_destroy(&r->base);
        return NULL;
    }
    r->bins = wp_stft_bins(r->output_stft);
    r->delay_len = (size_t)model_latency_samples + WP_AUDIO_FRAME_SIZE;
    r->delay = (float *)calloc(r->delay_len, sizeof(float));
    r->out_spec = (float *)calloc((size_t)(2 * r->bins), sizeof(float));
    r->ref_spec = (float *)calloc((size_t)(2 * r->bins), sizeof(float));
    r->power = (float *)calloc((size_t)r->bins, sizeof(float));
    r->noise = (float *)calloc((size_t)r->bins, sizeof(float));
    r->gain = (float *)calloc((size_t)r->bins, sizeof(float));
    if (!r->delay || !r->out_spec || !r->ref_spec || !r->power || !r->noise || !r->gain) {
        residual_destroy(&r->base);
        return NULL;
    }
    for (int k = 0; k < r->bins; k++) {
        r->gain[k] = 1.0f;
    }
    r->floor_gain = powf(10.0f, -20.0f / 20.0f);
    r->base.process = residual_process;
    r->base.destroy = residual_destroy;
    return &r->base;
}

/* ---- BandSplit16k ---- */

struct wp_band_split_16k {
    wp_high_band_t mode;
    wp_downsampler_48_to_16_t down;
    wp_upsampler_16_to_48_t up_enhanced;
    wp_upsampler_16_to_48_t up_noisy;
    wp_biquad_t noisy_band;
    wp_biquad_t enhanced_band;
    float input_delay[WP_BAND_SPLIT_ROUND_TRIP + WP_AUDIO_FRAME_SIZE];
    float *high_delay;
    size_t high_delay_len;
    float *noisy_delay;
    size_t noisy_delay_len;
    float high[WP_AUDIO_FRAME_SIZE];
    float low_up[WP_AUDIO_FRAME_SIZE];
    float scratch[WP_BAND_SPLIT_BLOCK];
    float gain;
    float noisy_energy;
};

wp_band_split_16k_t *wp_band_split_16k_create(int model_latency, wp_high_band_t mode) {
    if (model_latency < 0) model_latency = 0;
    wp_band_split_16k_t *bs = (wp_band_split_16k_t *)calloc(1, sizeof(*bs));
    if (!bs) return NULL;
    bs->mode = mode;
    wp_downsampler_init(&bs->down);
    wp_upsampler_init(&bs->up_enhanced);
    wp_upsampler_init(&bs->up_noisy);
    bs->noisy_band = wp_biquad_high_pass(16000.0f, 4000.0f, 0.707f);
    bs->enhanced_band = wp_biquad_high_pass(16000.0f, 4000.0f, 0.707f);
    bs->high_delay_len = (size_t)(WP_RESAMP_FACTOR * model_latency) + WP_AUDIO_FRAME_SIZE;
    bs->noisy_delay_len = (size_t)model_latency + WP_BAND_SPLIT_BLOCK;
    bs->high_delay = (float *)calloc(bs->high_delay_len, sizeof(float));
    bs->noisy_delay = (float *)calloc(bs->noisy_delay_len, sizeof(float));
    if (!bs->high_delay || !bs->noisy_delay) {
        wp_band_split_16k_destroy(bs);
        return NULL;
    }
    bs->gain = 1.0f;
    return bs;
}

void wp_band_split_16k_destroy(wp_band_split_16k_t *bs) {
    if (!bs) return;
    free(bs->high_delay);
    free(bs->noisy_delay);
    free(bs);
}

void wp_band_split_16k_split(wp_band_split_16k_t *bs, const float *frame_48k, float *low_16k) {
    wp_downsampler_process(&bs->down, frame_48k, WP_AUDIO_FRAME_SIZE, low_16k);
    wp_upsampler_process(&bs->up_noisy, low_16k, WP_BAND_SPLIT_BLOCK, bs->low_up);
    delay_line(bs->input_delay, sizeof(bs->input_delay) / sizeof(bs->input_delay[0]),
               frame_48k, bs->high, WP_AUDIO_FRAME_SIZE);
    for (int i = 0; i < WP_AUDIO_FRAME_SIZE; i++) {
        bs->high[i] -= bs->low_up[i];
    }
    delay_line(bs->high_delay, bs->high_delay_len, bs->high, bs->high, WP_AUDIO_FRAME_SIZE);
    if (bs->mode == WP_HIGH_BAND_GAIN_TRANSFER) {
        delay_line(bs->noisy_delay, bs->noisy_delay_len, low_16k, bs->scratch, WP_BAND_SPLIT_BLOCK);
        wp_biquad_process(&bs->noisy_band, bs->scratch, WP_BAND_SPLIT_BLOCK);
        bs->noisy_energy = sum_squares(bs->scratch, WP_BAND_SPLIT_BLOCK);
    }
}

void wp_band_split_16k_merge(wp_band_split_16k_t *bs, const float *enh_16k, float *frame_48k) {
    const float band_floor = 1e-10f;
    wp_upsampler_process(&bs->up_enhanced, enh_16k, WP_BAND_SPLIT_BLOCK, frame_48k);
    float target = 1.0f;
    if (bs->mode == WP_HIGH_BAND_GAIN_TRANSFER) {
        memcpy(bs->scratch, enh_16k, WP_BAND_SPLIT_BLOCK * sizeof(float));
        wp_biquad_process(&bs->enhanced_band, bs->scratch, WP_BAND_SPLIT_BLOCK);
        float enh_energy = sum_squares(bs->scratch, WP_BAND_SPLIT_BLOCK);
        float ratio = sqrtf((enh_energy + band_floor) / (bs->noisy_energy + band_floor));
        target = ratio < 1.0f ? ratio : 1.0f;
    }
    float step = (target - bs->gain) / (float)WP_AUDIO_FRAME_SIZE;
    for (int i = 0; i < WP_AUDIO_FRAME_SIZE; i++) {
        bs->gain += step;
        frame_48k[i] += bs->gain * bs->high[i];
    }
    bs->gain = target;
}

/* ---- Spectrum16kStage (GTCRN / GTCRN-vd) ---- */

typedef struct wp_stage_spec16k {
    wp_mic_stage_t base;
    wp_onnx_model_t *model;
    wp_stft_t *stft;
    wp_frame_fifo_t *fifo;
    wp_band_split_16k_t *split;
    float low[WP_BAND_SPLIT_BLOCK];
    float block[256];
} wp_stage_spec16k_t;

static bool spec16k_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_stage_spec16k_t *s = (wp_stage_spec16k_t *)self;
    if (len != WP_AUDIO_FRAME_SIZE) return false;
    wp_band_split_16k_split(s->split, frame, s->low);
    wp_frame_fifo_push_input(s->fifo, s->low);
    while (wp_frame_fifo_pop_block(s->fifo, s->block)) {
        wp_stft_analyze(s->stft, s->block, wp_onnx_input(s->model));
        if (!wp_onnx_run(s->model)) return false;
        wp_stft_synthesize(s->stft, wp_onnx_output(s->model), s->block);
        wp_frame_fifo_push_block(s->fifo, s->block);
    }
    (void)wp_frame_fifo_pop_output(s->fifo, s->low);
    wp_band_split_16k_merge(s->split, s->low, frame);
    return true;
}

static void spec16k_destroy(wp_mic_stage_t *self) {
    wp_stage_spec16k_t *s = (wp_stage_spec16k_t *)self;
    wp_band_split_16k_destroy(s->split);
    wp_frame_fifo_destroy(s->fifo);
    wp_stft_destroy(s->stft);
    wp_onnx_destroy(s->model);
    free(s);
}

wp_mic_stage_t *wp_stage_spectrum16k_create(const char *file_name, wp_high_band_t high_band,
                                            wp_stage_err_t *out_err) {
    wp_stage_err_t err = WP_STAGE_OK;
    wp_onnx_model_t *model = wp_onnx_create(file_name, 1, &err);
    if (!model) {
        if (out_err) *out_err = err;
        return NULL;
    }
    wp_stage_spec16k_t *s = (wp_stage_spec16k_t *)calloc(1, sizeof(*s));
    if (!s) {
        wp_onnx_destroy(model);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    s->model = model;
    s->stft = wp_stft_create(512, 256, WP_STFT_SQRT_HANN, 0);
    s->fifo = wp_frame_fifo_create(WP_BAND_SPLIT_BLOCK, 256);
    if (!s->stft || !s->fifo) {
        spec16k_destroy(&s->base);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    size_t expected = (size_t)(2 * wp_stft_bins(s->stft));
    if (wp_onnx_input_len(model) != expected || wp_onnx_output_len(model) != expected) {
        spec16k_destroy(&s->base);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    int lat = wp_stft_latency_samples(s->stft) + wp_frame_fifo_latency_samples(s->fifo);
    s->split = wp_band_split_16k_create(lat, high_band);
    if (!s->split) {
        spec16k_destroy(&s->base);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    s->base.process = spec16k_process;
    s->base.destroy = spec16k_destroy;
    if (out_err) *out_err = WP_STAGE_OK;
    return &s->base;
}

/* ---- DpdfNetStage ---- */

typedef struct wp_stage_dpdf {
    wp_mic_stage_t base;
    wp_onnx_model_t *model;
    wp_stft_t *stft;
} wp_stage_dpdf_t;

static bool dpdf_fill_csv(float *state, size_t state_len, size_t *io_offset, const char *values) {
    if (!values || !*values) return false;
    const char *p = values;
    while (*p) {
        if (*io_offset >= state_len) return false;
        char *end = NULL;
        float v = strtof(p, &end);
        if (end == p) return false;
        state[(*io_offset)++] = v;
        if (*end == ',') {
            p = end + 1;
        } else if (*end == '\0') {
            break;
        } else {
            return false;
        }
    }
    return true;
}

static bool dpdf_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_stage_dpdf_t *s = (wp_stage_dpdf_t *)self;
    if (len != WP_AUDIO_FRAME_SIZE) return false;
    wp_stft_analyze(s->stft, frame, wp_onnx_input(s->model));
    if (!wp_onnx_run(s->model)) return false;
    wp_stft_synthesize(s->stft, wp_onnx_output(s->model), frame);
    return true;
}

static void dpdf_destroy(wp_mic_stage_t *self) {
    wp_stage_dpdf_t *s = (wp_stage_dpdf_t *)self;
    wp_stft_destroy(s->stft);
    wp_onnx_destroy(s->model);
    free(s);
}

wp_mic_stage_t *wp_stage_dpdfnet_create(const char *file_name, int intra_op_threads,
                                        wp_stage_err_t *out_err) {
    wp_stage_err_t err = WP_STAGE_OK;
    wp_onnx_model_t *model = wp_onnx_create(file_name, intra_op_threads, &err);
    if (!model) {
        if (out_err) *out_err = err;
        return NULL;
    }
    char *sr_str = wp_onnx_metadata(model, "sample_rate");
    int sr = sr_str ? atoi(sr_str) : 48000;
    free(sr_str);
    if (sr != 48000) {
        wp_onnx_destroy(model);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    wp_stft_t *stft = wp_stft_create(2 * WP_AUDIO_FRAME_SIZE, WP_AUDIO_FRAME_SIZE,
                                     WP_STFT_VORBIS, 0);
    if (!stft || wp_onnx_input_len(model) != (size_t)(2 * wp_stft_bins(stft))) {
        wp_stft_destroy(stft);
        wp_onnx_destroy(model);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    float *state = wp_onnx_state(model, 1);
    size_t state_len = wp_onnx_state_len(model, 1);
    char *erb = wp_onnx_metadata(model, "erb_norm_init");
    char *spec = wp_onnx_metadata(model, "spec_norm_init");
    size_t off = 0;
    bool ok = state && erb && spec &&
              dpdf_fill_csv(state, state_len, &off, erb) &&
              dpdf_fill_csv(state, state_len, &off, spec);
    free(erb);
    free(spec);
    if (!ok) {
        wp_stft_destroy(stft);
        wp_onnx_destroy(model);
        if (out_err) *out_err = WP_STAGE_ERR_FILE;
        return NULL;
    }
    wp_stage_dpdf_t *s = (wp_stage_dpdf_t *)calloc(1, sizeof(*s));
    if (!s) {
        wp_stft_destroy(stft);
        wp_onnx_destroy(model);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    s->base.process = dpdf_process;
    s->base.destroy = dpdf_destroy;
    s->model = model;
    s->stft = stft;
    if (out_err) *out_err = WP_STAGE_OK;
    return &s->base;
}

/* ---- FastEnhancerStage ---- */

typedef struct wp_stage_fastenh {
    wp_mic_stage_t base;
    wp_onnx_model_t *model;
    wp_frame_fifo_t *fifo;
    float *block;
    size_t hop;
} wp_stage_fastenh_t;

static bool fastenh_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_stage_fastenh_t *s = (wp_stage_fastenh_t *)self;
    if (len != WP_AUDIO_FRAME_SIZE) return false;
    wp_frame_fifo_push_input(s->fifo, frame);
    float *input = wp_onnx_input(s->model);
    size_t in_len = wp_onnx_input_len(s->model);
    while (wp_frame_fifo_pop_block(s->fifo, s->block)) {
        if (in_len > s->hop) {
            memmove(input, input + s->hop, (in_len - s->hop) * sizeof(float));
        }
        memcpy(input + (in_len - s->hop), s->block, s->hop * sizeof(float));
        if (!wp_onnx_run(s->model)) return false;
        wp_frame_fifo_push_block(s->fifo, wp_onnx_output(s->model));
    }
    (void)wp_frame_fifo_pop_output(s->fifo, frame);
    return true;
}

static void fastenh_destroy(wp_mic_stage_t *self) {
    wp_stage_fastenh_t *s = (wp_stage_fastenh_t *)self;
    free(s->block);
    wp_frame_fifo_destroy(s->fifo);
    wp_onnx_destroy(s->model);
    free(s);
}

wp_mic_stage_t *wp_stage_fastenhancer_create(const char *file_name, wp_stage_err_t *out_err) {
    wp_stage_err_t err = WP_STAGE_OK;
    wp_onnx_model_t *model = wp_onnx_create(file_name, 1, &err);
    if (!model) {
        if (out_err) *out_err = err;
        return NULL;
    }
    size_t hop = wp_onnx_output_len(model);
    if (hop == 0 || hop > wp_onnx_input_len(model)) {
        wp_onnx_destroy(model);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    wp_stage_fastenh_t *s = (wp_stage_fastenh_t *)calloc(1, sizeof(*s));
    if (!s) {
        wp_onnx_destroy(model);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    s->model = model;
    s->hop = hop;
    s->block = (float *)calloc(hop, sizeof(float));
    s->fifo = wp_frame_fifo_create(WP_AUDIO_FRAME_SIZE, (int)hop);
    if (!s->block || !s->fifo) {
        fastenh_destroy(&s->base);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    s->base.process = fastenh_process;
    s->base.destroy = fastenh_destroy;
    if (out_err) *out_err = WP_STAGE_OK;
    return &s->base;
}

/* ---- NsNet2Stage ---- */

typedef struct wp_stage_nsnet2 {
    wp_mic_stage_t base;
    wp_onnx_model_t *model;
    wp_stft_t *stft;
    wp_frame_fifo_t *fifo;
    float *block;
    float *spectrum;
} wp_stage_nsnet2_t;

static bool nsnet2_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_stage_nsnet2_t *s = (wp_stage_nsnet2_t *)self;
    const float min_power = 1e-12f;
    const float min_gain = 1e-4f;
    if (len != WP_AUDIO_FRAME_SIZE) return false;
    wp_frame_fifo_push_input(s->fifo, frame);
    float *feature = wp_onnx_input(s->model);
    size_t feat_len = wp_onnx_input_len(s->model);
    while (wp_frame_fifo_pop_block(s->fifo, s->block)) {
        wp_stft_analyze(s->stft, s->block, s->spectrum);
        for (size_t k = 0; k < feat_len; k++) {
            float re = s->spectrum[2 * k];
            float im = s->spectrum[2 * k + 1];
            float p = re * re + im * im;
            if (p < min_power) p = min_power;
            feature[k] = log10f(p);
        }
        if (!wp_onnx_run(s->model)) return false;
        const float *gain = wp_onnx_output(s->model);
        size_t gain_len = wp_onnx_output_len(s->model);
        for (size_t k = 0; k < gain_len; k++) {
            float g = gain[k] > min_gain ? gain[k] : min_gain;
            s->spectrum[2 * k] *= g;
            s->spectrum[2 * k + 1] *= g;
        }
        wp_stft_synthesize(s->stft, s->spectrum, s->block);
        wp_frame_fifo_push_block(s->fifo, s->block);
    }
    (void)wp_frame_fifo_pop_output(s->fifo, frame);
    return true;
}

static void nsnet2_destroy(wp_mic_stage_t *self) {
    wp_stage_nsnet2_t *s = (wp_stage_nsnet2_t *)self;
    free(s->spectrum);
    free(s->block);
    wp_frame_fifo_destroy(s->fifo);
    wp_stft_destroy(s->stft);
    wp_onnx_destroy(s->model);
    free(s);
}

wp_mic_stage_t *wp_stage_nsnet2_create(wp_stage_err_t *out_err) {
    wp_stage_err_t err = WP_STAGE_OK;
    wp_onnx_model_t *model = wp_onnx_create(WP_MODEL_NSNET2, 1, &err);
    if (!model) {
        if (out_err) *out_err = err;
        return NULL;
    }
    wp_stft_t *stft = wp_stft_create(1024, 512, WP_STFT_SQRT_HANN, 960);
    if (!stft) {
        wp_onnx_destroy(model);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    size_t bins = (size_t)wp_stft_bins(stft);
    if (wp_onnx_input_len(model) != bins || wp_onnx_output_len(model) != bins) {
        wp_stft_destroy(stft);
        wp_onnx_destroy(model);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    wp_stage_nsnet2_t *s = (wp_stage_nsnet2_t *)calloc(1, sizeof(*s));
    if (!s) {
        wp_stft_destroy(stft);
        wp_onnx_destroy(model);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    s->model = model;
    s->stft = stft;
    s->block = (float *)calloc((size_t)wp_stft_hop(stft), sizeof(float));
    s->spectrum = (float *)calloc(2 * bins, sizeof(float));
    s->fifo = wp_frame_fifo_create(WP_AUDIO_FRAME_SIZE, wp_stft_hop(stft));
    if (!s->block || !s->spectrum || !s->fifo) {
        nsnet2_destroy(&s->base);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    s->base.process = nsnet2_process;
    s->base.destroy = nsnet2_destroy;
    if (out_err) *out_err = WP_STAGE_OK;
    return &s->base;
}
