#ifndef XPODS_AUDIO_NATIVE_AUDIO_DLLS_H
#define XPODS_AUDIO_NATIVE_AUDIO_DLLS_H

#include "audio/mic_stage.h"

#define WP_DFN_MODEL_FILE_W L"DeepFilterNet3_onnx.tar.gz"
#define WP_DFN_MODEL_SIZE   7983136ULL

/* Path helpers relative to the executable directory. */
bool wp_audio_exe_dir_w(wchar_t out[MAX_PATH]);
bool wp_audio_path_rel_w(const wchar_t *rel, wchar_t out[MAX_PATH]);
bool wp_audio_file_exists_w(const wchar_t *path, uint64_t *out_size);
bool wp_audio_dll_available_w(const wchar_t *dll_name);

/* ---- RNNoise (rnnoise.dll, lazy) ---- */
typedef struct wp_rnnoise wp_rnnoise_t;
wp_rnnoise_t *wp_rnnoise_create(wp_stage_err_t *out_err);
float wp_rnnoise_process(wp_rnnoise_t *r, float *output, const float *input);
void wp_rnnoise_destroy(wp_rnnoise_t *r);

/* ---- DeepFilterNet 3 (deepfilter.dll, lazy) ---- */
typedef struct wp_deepfilter wp_deepfilter_t;
wp_deepfilter_t *wp_deepfilter_create(wp_stage_err_t *out_err);
void wp_deepfilter_set_post_filter_beta(wp_deepfilter_t *df, float beta);
float wp_deepfilter_process(wp_deepfilter_t *df, float *output, const float *input);
void wp_deepfilter_destroy(wp_deepfilter_t *df);

/* ---- WebRTC APM (webrtc_apm.dll, lazy) ---- */
wp_mic_stage_t *wp_stage_webrtc_ns_create(wp_stage_err_t *out_err);
wp_mic_stage_t *wp_stage_webrtc_agc2_create(float headroom_db, float initial_gain_db,
                                            wp_stage_err_t *out_err);

/* ---- ONNX Runtime (onnxruntime.dll, OrtApi v20, lazy) ---- */
typedef struct wp_onnx_model wp_onnx_model_t;
wp_onnx_model_t *wp_onnx_create(const char *file_name, int intra_op_threads, wp_stage_err_t *out_err);
void wp_onnx_destroy(wp_onnx_model_t *m);
float *wp_onnx_input(wp_onnx_model_t *m);
size_t wp_onnx_input_len(const wp_onnx_model_t *m);
const float *wp_onnx_output(const wp_onnx_model_t *m);
size_t wp_onnx_output_len(const wp_onnx_model_t *m);
float *wp_onnx_state(wp_onnx_model_t *m, int index);
size_t wp_onnx_state_len(const wp_onnx_model_t *m, int index);
bool wp_onnx_run(wp_onnx_model_t *m);
/* Returns malloc'd UTF-8 string or NULL if absent. Caller frees. */
char *wp_onnx_metadata(wp_onnx_model_t *m, const char *key);

/* ---- FFmpeg 7.1 (avcodec-61.dll / avutil-59.dll / swresample-5.dll, lazy) ---- */
typedef struct wp_ffmpeg_dec wp_ffmpeg_dec_t;
wp_ffmpeg_dec_t *wp_ffmpeg_dec_create(const char *codec, const uint8_t *config, size_t config_len,
                                      int context_rate, int stream_rate);
wp_ffmpeg_dec_t *wp_ffmpeg_dec_create_pcm(int pcm_rate);
wp_ffmpeg_dec_t *wp_ffmpeg_dec_create_stereo_mic(void);
int wp_ffmpeg_dec_decode(wp_ffmpeg_dec_t *d, const uint8_t *unit, size_t len,
                         float *output, int out_cap);
void wp_ffmpeg_dec_flush(wp_ffmpeg_dec_t *d);
void wp_ffmpeg_dec_destroy(wp_ffmpeg_dec_t *d);

typedef struct wp_ffmpeg_enc wp_ffmpeg_enc_t;
wp_ffmpeg_enc_t *wp_ffmpeg_enc_create(const char *codec, const char *const *opt_keys,
                                      const char *const *opt_vals, size_t opt_count,
                                      int rate, int frame_samples);
wp_ffmpeg_enc_t *wp_ffmpeg_enc_create_pcm(int pcm_rate);
bool wp_ffmpeg_enc_push(wp_ffmpeg_enc_t *e, const float *pcm, int count);
int wp_ffmpeg_enc_next(wp_ffmpeg_enc_t *e, uint8_t *output, int out_cap);
void wp_ffmpeg_enc_destroy(wp_ffmpeg_enc_t *e);

#endif /* XPODS_AUDIO_NATIVE_AUDIO_DLLS_H */
