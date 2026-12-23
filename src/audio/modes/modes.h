#ifndef XPODS_AUDIO_MODES_H
#define XPODS_AUDIO_MODES_H

#include "audio/mic_stage.h"

#define WP_DFN_STANDARD_LATENCY_SAMPLES 1440

#define WP_MODEL_GTCRN_VD        "fevd_gtcrn_spec.onnx"
#define WP_MODEL_GTCRN_SIMPLE    "gtcrn_simple.onnx"
#define WP_MODEL_DPDFNET8        "dpdfnet8_48khz_hr.onnx"
#define WP_MODEL_DPDFNET2        "dpdfnet2_48khz_hr.onnx"
#define WP_MODEL_NSNET2          "nsnet2_48k.onnx"
#define WP_MODEL_FASTENHANCER_L  "fastenhancer48k_l.onnx"
#define WP_MODEL_FASTENHANCER_M  "fastenhancer48k_m.onnx"
#define WP_MODEL_FASTENHANCER_S  "fastenhancer48k_s.onnx"
#define WP_MODEL_FASTENHANCER_B  "fastenhancer48k_b.onnx"
#define WP_MODEL_FASTENHANCER_T  "fastenhancer48k_t.onnx"

typedef enum wp_high_band {
    WP_HIGH_BAND_GAIN_TRANSFER = 0,
    WP_HIGH_BAND_PASS          = 1
} wp_high_band_t;

/* BandSplit16k (exposed for unit tests). */
typedef struct wp_band_split_16k wp_band_split_16k_t;
#define WP_BAND_SPLIT_BLOCK      160
#define WP_BAND_SPLIT_ROUND_TRIP 270

wp_band_split_16k_t *wp_band_split_16k_create(int model_latency, wp_high_band_t mode);
void wp_band_split_16k_destroy(wp_band_split_16k_t *bs);
void wp_band_split_16k_split(wp_band_split_16k_t *bs, const float *frame_48k, float *low_16k);
void wp_band_split_16k_merge(wp_band_split_16k_t *bs, const float *enh_16k, float *frame_48k);

/* Modes stages. */
wp_mic_stage_t *wp_stage_dfn_create(float post_filter_beta, wp_stage_err_t *out_err);
/* Takes ownership of model (even if creation fails? No: destroys model on failure). */
wp_mic_stage_t *wp_stage_residual_filter_create(wp_mic_stage_t *model, int model_latency_samples);

/* ONNX stages. */
wp_mic_stage_t *wp_stage_spectrum16k_create(const char *file_name, wp_high_band_t high_band,
                                            wp_stage_err_t *out_err);
wp_mic_stage_t *wp_stage_dpdfnet_create(const char *file_name, int intra_op_threads,
                                        wp_stage_err_t *out_err);
wp_mic_stage_t *wp_stage_fastenhancer_create(const char *file_name, wp_stage_err_t *out_err);
wp_mic_stage_t *wp_stage_nsnet2_create(wp_stage_err_t *out_err);

#endif /* XPODS_AUDIO_MODES_H */
