#include "audio/enhance/enhance.h"
#include "audio/native_audio_dlls.h"
#include <stdlib.h>
#include <string.h>

/* ---- MicChain (declared in audio/mic_stage.h) ---- */

typedef struct wp_mic_chain {
    wp_mic_stage_t base;
    wp_mic_stage_t **stages;
    size_t count;
} wp_mic_chain_t;

static bool chain_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_mic_chain_t *c = (wp_mic_chain_t *)self;
    for (size_t i = 0; i < c->count; i++) {
        wp_mic_stage_t *st = c->stages[i];
        if (st && st->process && !st->process(st, frame, len)) {
            return false;
        }
    }
    return true;
}

static void chain_destroy(wp_mic_stage_t *self) {
    wp_mic_chain_t *c = (wp_mic_chain_t *)self;
    if (c->stages) {
        for (size_t i = 0; i < c->count; i++) {
            wp_mic_stage_destroy(c->stages[i]);
        }
        free(c->stages);
    }
    free(c);
}

wp_mic_stage_t *wp_mic_chain_create(wp_mic_stage_t **stages, size_t count) {
    wp_mic_chain_t *c = (wp_mic_chain_t *)calloc(1, sizeof(*c));
    if (!c) {
        for (size_t i = 0; i < count; i++) {
            wp_mic_stage_destroy(stages ? stages[i] : NULL);
        }
        return NULL;
    }
    if (count > 0) {
        c->stages = (wp_mic_stage_t **)calloc(count, sizeof(wp_mic_stage_t *));
        if (!c->stages) {
            free(c);
            for (size_t i = 0; i < count; i++) {
                wp_mic_stage_destroy(stages ? stages[i] : NULL);
            }
            return NULL;
        }
        memcpy(c->stages, stages, count * sizeof(wp_mic_stage_t *));
    }
    c->count = count;
    c->base.process = chain_process;
    c->base.destroy = chain_destroy;
    return &c->base;
}

/* ---- Gain ---- */

typedef struct wp_stage_gain {
    wp_mic_stage_t base;
    float gain;
} wp_stage_gain_t;

static bool gain_process(wp_mic_stage_t *self, float *frame, size_t len) {
    const float g = ((wp_stage_gain_t *)self)->gain;
    for (size_t i = 0; i < len; i++) {
        frame[i] *= g;
    }
    return true;
}

static void stage_free_self(wp_mic_stage_t *self) {
    free(self);
}

wp_mic_stage_t *wp_stage_gain_create(float db) {
    wp_stage_gain_t *s = (wp_stage_gain_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->base.process = gain_process;
    s->base.destroy = stage_free_self;
    s->gain = wp_enh_db_to_gain(db);
    return &s->base;
}

/* ---- Equalizer ---- */

typedef struct wp_stage_eq {
    wp_mic_stage_t base;
    wp_biquad_t *filters;
    size_t count;
} wp_stage_eq_t;

static bool eq_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_stage_eq_t *e = (wp_stage_eq_t *)self;
    for (size_t i = 0; i < e->count; i++) {
        wp_biquad_process(&e->filters[i], frame, len);
    }
    return true;
}

static void eq_destroy(wp_mic_stage_t *self) {
    wp_stage_eq_t *e = (wp_stage_eq_t *)self;
    free(e->filters);
    free(e);
}

wp_mic_stage_t *wp_stage_eq_create(const wp_biquad_t *filters, size_t count) {
    wp_stage_eq_t *e = (wp_stage_eq_t *)calloc(1, sizeof(*e));
    if (!e) return NULL;
    if (count > 0) {
        e->filters = (wp_biquad_t *)malloc(count * sizeof(wp_biquad_t));
        if (!e->filters) {
            free(e);
            return NULL;
        }
        memcpy(e->filters, filters, count * sizeof(wp_biquad_t));
    }
    e->count = count;
    e->base.process = eq_process;
    e->base.destroy = eq_destroy;
    return &e->base;
}

/* ---- Compressor ---- */

typedef struct wp_stage_comp {
    wp_mic_stage_t base;
    float threshold_db;
    float slope;
    float knee_db;
    float detect;
    float attack;
    float release;
    float knee_start_power;
    float power;
    float gain_db;
} wp_stage_comp_t;

static float comp_gain_db(const wp_stage_comp_t *c, float level_db) {
    float over = level_db - c->threshold_db;
    if (2.0f * over <= -c->knee_db) {
        return 0.0f;
    }
    if (2.0f * over < c->knee_db) {
        float x = over + c->knee_db * 0.5f;
        return -c->slope * x * x / (2.0f * c->knee_db);
    }
    return -c->slope * over;
}

static bool comp_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_stage_comp_t *c = (wp_stage_comp_t *)self;
    for (size_t i = 0; i < len; i++) {
        float x = frame[i];
        c->power = x * x + c->detect * (c->power - x * x);
        float target_db = c->power <= c->knee_start_power
            ? 0.0f
            : comp_gain_db(c, WP_ENH_POWER_DB_PER_L2 * log2f(c->power + 1e-12f));
        float coeff = target_db < c->gain_db ? c->attack : c->release;
        c->gain_db = target_db + coeff * (c->gain_db - target_db);
        frame[i] = x * exp2f(c->gain_db * WP_ENH_LOG2_PER_DB);
    }
    return true;
}

wp_mic_stage_t *wp_stage_compressor_create(float threshold_db, float ratio, float knee_db,
                                           float attack_ms, float release_ms) {
    wp_stage_comp_t *c = (wp_stage_comp_t *)calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->base.process = comp_process;
    c->base.destroy = stage_free_self;
    c->threshold_db = threshold_db;
    c->slope = 1.0f - 1.0f / ratio;
    c->knee_db = knee_db;
    c->detect = wp_enh_coeff(10.0f);
    c->attack = wp_enh_coeff(attack_ms);
    c->release = wp_enh_coeff(release_ms);
    c->knee_start_power = powf(10.0f, (threshold_db - knee_db * 0.5f) / 10.0f);
    return &c->base;
}

/* ---- DeEsser ---- */

typedef struct wp_stage_deesser {
    wp_mic_stage_t base;
    wp_biquad_t split;
    wp_biquad_t side_hp;
    wp_biquad_t side_lp;
    float low[WP_AUDIO_FRAME_SIZE];
    float side[WP_AUDIO_FRAME_SIZE];
    float threshold_db;
    float threshold_lin;
    float slope;
    float max_reduction_db;
    float attack;
    float release;
    float envelope;
} wp_stage_deesser_t;

static bool deesser_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_stage_deesser_t *d = (wp_stage_deesser_t *)self;
    if (len > WP_AUDIO_FRAME_SIZE) return false;
    memcpy(d->low, frame, len * sizeof(float));
    wp_biquad_process(&d->split, d->low, len);
    memcpy(d->side, frame, len * sizeof(float));
    wp_biquad_process(&d->side_hp, d->side, len);
    wp_biquad_process(&d->side_lp, d->side, len);
    for (size_t i = 0; i < len; i++) {
        float mag = fabsf(d->side[i]);
        float coeff = mag > d->envelope ? d->attack : d->release;
        d->envelope = mag + coeff * (d->envelope - mag);
        if (d->envelope <= d->threshold_lin) {
            continue;
        }
        float over_db = WP_ENH_POWER_DB_PER_L2 * log2f(d->envelope * d->envelope + 1e-12f)
                        - d->threshold_db;
        if (over_db > 0.0f) {
            float red = over_db * d->slope;
            if (red > d->max_reduction_db) red = d->max_reduction_db;
            float gain = exp2f(-red * WP_ENH_LOG2_PER_DB);
            frame[i] = d->low[i] + (frame[i] - d->low[i]) * gain;
        }
    }
    return true;
}

wp_mic_stage_t *wp_stage_deesser_create(float threshold_db, float ratio, float max_reduction_db) {
    wp_stage_deesser_t *d = (wp_stage_deesser_t *)calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->base.process = deesser_process;
    d->base.destroy = stage_free_self;
    d->split = wp_biquad_low_pass(WP_ENH_SAMPLE_RATE, 5000.0f, 0.7071f);
    d->side_hp = wp_biquad_high_pass(WP_ENH_SAMPLE_RATE, 5000.0f, 0.7071f);
    d->side_lp = wp_biquad_low_pass(WP_ENH_SAMPLE_RATE, 9000.0f, 0.7071f);
    d->threshold_db = threshold_db;
    d->threshold_lin = wp_enh_db_to_gain(threshold_db);
    d->slope = 1.0f - 1.0f / ratio;
    d->max_reduction_db = max_reduction_db;
    d->attack = wp_enh_coeff(1.0f);
    d->release = wp_enh_coeff(50.0f);
    return &d->base;
}

/* ---- Expander ---- */

typedef struct wp_stage_expander {
    wp_mic_stage_t base;
    float threshold_db;
    float ratio_minus_one;
    float floor_db;
    int hold_samples;
    float release_db_per_sample;
    float detect;
    float power;
    float envelope_db;
    float envelope_power;
    int hold;
} wp_stage_expander_t;

static bool expander_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_stage_expander_t *e = (wp_stage_expander_t *)self;
    for (size_t i = 0; i < len; i++) {
        float x = frame[i];
        e->power = x * x + e->detect * (e->power - x * x);
        float pwr = e->power + 1e-12f;
        if (e->hold > 0 && pwr < e->envelope_power) {
            e->hold--;
        } else {
            float level_db = WP_ENH_POWER_DB_PER_L2 * log2f(pwr);
            if (level_db >= e->envelope_db) {
                e->envelope_db = level_db;
                e->envelope_power = pwr;
                e->hold = e->hold_samples;
            } else {
                float dec = e->envelope_db - e->release_db_per_sample;
                e->envelope_db = level_db > dec ? level_db : dec;
            }
        }
        float under_db = e->envelope_db - e->threshold_db;
        if (under_db < 0.0f) {
            float atten = under_db * e->ratio_minus_one;
            if (atten < e->floor_db) atten = e->floor_db;
            frame[i] = x * exp2f(atten * WP_ENH_LOG2_PER_DB);
        }
    }
    return true;
}

wp_mic_stage_t *wp_stage_expander_create(float threshold_db, float ratio, float floor_db,
                                         float hold_ms, float release_db_per_sec) {
    wp_stage_expander_t *e = (wp_stage_expander_t *)calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->base.process = expander_process;
    e->base.destroy = stage_free_self;
    e->threshold_db = threshold_db;
    e->ratio_minus_one = ratio - 1.0f;
    e->floor_db = floor_db;
    e->hold_samples = (int)(hold_ms * WP_ENH_SAMPLE_RATE / 1000.0f);
    e->release_db_per_sample = release_db_per_sec / WP_ENH_SAMPLE_RATE;
    e->detect = wp_enh_coeff(10.0f);
    e->envelope_db = -120.0f;
    return &e->base;
}

/* ---- Leveller (RNNoise VAD) ---- */

typedef struct wp_stage_leveller {
    wp_mic_stage_t base;
    wp_rnnoise_t *vad;
    float target_db;
    float max_gain_db;
    float noise_ceiling_db;
    float speech_power;
    float noise_db;
    float gain_db;
} wp_stage_leveller_t;

static float clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static bool leveller_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wp_stage_leveller_t *lv = (wp_stage_leveller_t *)self;
    const float rnnoise_scale = 32768.0f;
    const float min_gain_db = -24.0f;
    const float speech_threshold = 0.90f;
    const float noise_threshold = 0.20f;
    const float speech_alpha = 0.02f;
    const float noise_rise_per_frame = 5.0f / 100.0f;
    const float noise_fall_alpha = 0.5f;
    const float max_up_per_frame = 6.0f / 100.0f;
    const float max_down_per_frame = 20.0f / 100.0f;

    if (len != WP_AUDIO_FRAME_SIZE) return false;
    float input[WP_AUDIO_FRAME_SIZE];
    float unused[WP_AUDIO_FRAME_SIZE];
    float power = 0.0f;
    for (size_t i = 0; i < WP_AUDIO_FRAME_SIZE; i++) {
        float x = frame[i];
        power += x * x;
        input[i] = x * rnnoise_scale;
    }
    power /= (float)WP_AUDIO_FRAME_SIZE;
    float voice = wp_rnnoise_process(lv->vad, unused, input);
    if (voice >= speech_threshold) {
        lv->speech_power += speech_alpha * (power - lv->speech_power);
    } else if (voice < noise_threshold) {
        float frame_db = wp_enh_power_to_db(power);
        if (frame_db < lv->noise_db) {
            lv->noise_db += noise_fall_alpha * (frame_db - lv->noise_db);
        } else {
            float raised = lv->noise_db + noise_rise_per_frame;
            lv->noise_db = frame_db < raised ? frame_db : raised;
        }
    }
    float target_gain_db = clampf(lv->target_db - wp_enh_power_to_db(lv->speech_power),
                                  min_gain_db, lv->max_gain_db);
    float noise_cap = lv->noise_ceiling_db - lv->noise_db;
    if (noise_cap < target_gain_db) {
        target_gain_db = noise_cap;
    }
    float start_gain = wp_enh_db_to_gain(lv->gain_db);
    lv->gain_db += clampf(target_gain_db - lv->gain_db, -max_down_per_frame, max_up_per_frame);
    float step = (wp_enh_db_to_gain(lv->gain_db) - start_gain) / (float)WP_AUDIO_FRAME_SIZE;
    for (size_t i = 0; i < WP_AUDIO_FRAME_SIZE; i++) {
        frame[i] *= start_gain + step * (float)(i + 1);
    }
    return true;
}

static void leveller_destroy(wp_mic_stage_t *self) {
    wp_stage_leveller_t *lv = (wp_stage_leveller_t *)self;
    if (lv->vad) wp_rnnoise_destroy(lv->vad);
    free(lv);
}

wp_mic_stage_t *wp_stage_leveller_create(float target_db, float max_gain_db, float noise_ceiling_db,
                                         wp_stage_err_t *out_err) {
    wp_stage_err_t err = WP_STAGE_OK;
    wp_rnnoise_t *vad = wp_rnnoise_create(&err);
    if (!vad) {
        if (out_err) *out_err = err;
        return NULL;
    }
    wp_stage_leveller_t *lv = (wp_stage_leveller_t *)calloc(1, sizeof(*lv));
    if (!lv) {
        wp_rnnoise_destroy(vad);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    lv->base.process = leveller_process;
    lv->base.destroy = leveller_destroy;
    lv->vad = vad;
    lv->target_db = target_db;
    lv->max_gain_db = max_gain_db;
    lv->noise_ceiling_db = noise_ceiling_db;
    lv->noise_db = -60.0f;
    lv->gain_db = 0.0f;
    lv->speech_power = powf(10.0f, target_db / 10.0f);
    if (out_err) *out_err = WP_STAGE_OK;
    return &lv->base;
}

/* ---- VoiceEnhancements / WebRtcEnhancements ---- */

wp_mic_stage_t *wp_enh_clean_eq_create(void) {
    wp_biquad_t filters[3];
    filters[0] = wp_biquad_high_pass(WP_ENH_SAMPLE_RATE, 80.0f, 0.7071f);
    filters[1] = wp_biquad_peaking(WP_ENH_SAMPLE_RATE, 275.0f, 1.0f, -3.0f);
    filters[2] = wp_biquad_peaking(WP_ENH_SAMPLE_RATE, 3500.0f, 0.9f, 2.5f);

    wp_mic_stage_t *stages[2];
    stages[0] = wp_stage_eq_create(filters, 3);
    stages[1] = wp_stage_gain_create(0.5f);
    if (!stages[0] || !stages[1]) {
        wp_mic_stage_destroy(stages[0]);
        wp_mic_stage_destroy(stages[1]);
        return NULL;
    }
    return wp_mic_chain_create(stages, 2);
}

wp_mic_stage_t *wp_enh_apple_inspired_create(wp_stage_err_t *out_err) {
    wp_biquad_t filters[4];
    filters[0] = wp_biquad_high_pass(WP_ENH_SAMPLE_RATE, 90.0f, 0.7071f);
    filters[1] = wp_biquad_peaking(WP_ENH_SAMPLE_RATE, 300.0f, 1.0f, -2.0f);
    filters[2] = wp_biquad_peaking(WP_ENH_SAMPLE_RATE, 3000.0f, 0.7f, 2.0f);
    filters[3] = wp_biquad_high_shelf(WP_ENH_SAMPLE_RATE, 10000.0f, 0.7071f, 1.5f);

    wp_stage_err_t err = WP_STAGE_OK;
    wp_mic_stage_t *stages[6] = {0};
    stages[1] = wp_stage_leveller_create(-23.6f, 18.0f, -50.0f, &err);
    if (!stages[1]) {
        if (out_err) *out_err = err;
        return NULL;
    }
    stages[0] = wp_stage_eq_create(filters, 4);
    stages[2] = wp_stage_deesser_create(-42.0f, 4.0f, 6.0f);
    stages[3] = wp_stage_compressor_create(-28.0f, 2.5f, 8.0f, 5.0f, 150.0f);
    stages[4] = wp_stage_expander_create(-48.0f, 2.0f, -10.0f, 100.0f, 100.0f);
    stages[5] = wp_stage_gain_create(3.9f);
    for (int i = 0; i < 6; i++) {
        if (!stages[i]) {
            for (int j = 0; j < 6; j++) wp_mic_stage_destroy(stages[j]);
            if (out_err) *out_err = WP_STAGE_ERR_OTHER;
            return NULL;
        }
    }
    if (out_err) *out_err = WP_STAGE_OK;
    return wp_mic_chain_create(stages, 6);
}

wp_mic_stage_t *wp_enh_agc2_clean_eq_create(wp_stage_err_t *out_err) {
    wp_stage_err_t err = WP_STAGE_OK;
    wp_mic_stage_t *stages[2] = {0};
    stages[1] = wp_stage_webrtc_agc2_create(8.0f, 0.0f, &err);
    if (!stages[1]) {
        if (out_err) *out_err = err;
        return NULL;
    }
    stages[0] = wp_enh_clean_eq_create();
    if (!stages[0]) {
        wp_mic_stage_destroy(stages[1]);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    if (out_err) *out_err = WP_STAGE_OK;
    return wp_mic_chain_create(stages, 2);
}

wp_mic_stage_t *wp_enh_agc2_full_clean_eq_create(wp_stage_err_t *out_err) {
    wp_stage_err_t err = WP_STAGE_OK;
    wp_mic_stage_t *stages[3] = {0};
    stages[2] = wp_stage_webrtc_agc2_create(6.8f, 15.0f, &err);
    if (!stages[2]) {
        if (out_err) *out_err = err;
        return NULL;
    }
    stages[0] = wp_stage_gain_create(-12.04f);
    stages[1] = wp_enh_clean_eq_create();
    if (!stages[0] || !stages[1]) {
        for (int i = 0; i < 3; i++) wp_mic_stage_destroy(stages[i]);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    if (out_err) *out_err = WP_STAGE_OK;
    return wp_mic_chain_create(stages, 3);
}
