#include "common/win32_sync.h"
#include "common/pipe_proto.h"
#include "audio/mic_stage.h"
#include "audio/soft_limiter.h"
#include "audio/dsp/biquad.h"
#include "audio/dsp/fft.h"
#include "audio/dsp/frame_fifo.h"
#include "audio/dsp/resampler.h"
#include "audio/dsp/stft.h"
#include "audio/enhance/enhance.h"
#include "audio/modes/modes.h"
#include "audio/mic_catalog.h"
#include "audio/voice_codec.h"
#include "audio/keep_alive.h"
#include "audio/native_audio_dlls.h"
#include "xpods_native.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_PI 3.14159265358979323846

static int g_failures = 0;

static void check_impl(bool cond, const char *expr, int line) {
    if (!cond) {
        fprintf(stderr, "  FAIL line %d: %s\n", line, expr);
        g_failures++;
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

static float calc_rms(const float *x, size_t n) {
    double s = 0.0;
    for (size_t i = 0; i < n; i++) s += (double)x[i] * (double)x[i];
    return (float)sqrt(s / (double)n);
}

static void test_biquad(void) {
    /* Low-pass 1 kHz at 48 kHz passes 100 Hz and attenuates 12 kHz strongly. */
    wp_biquad_t lp_lo = wp_biquad_low_pass(48000.0f, 1000.0f, 0.7071f);
    wp_biquad_t lp_hi = wp_biquad_low_pass(48000.0f, 1000.0f, 0.7071f);
    float buf_lo[960], buf_hi[960];
    for (int i = 0; i < 960; i++) {
        buf_lo[i] = (float)sin(2.0 * TEST_PI * 100.0 * i / 48000.0);
        buf_hi[i] = (float)sin(2.0 * TEST_PI * 12000.0 * i / 48000.0);
    }
    wp_biquad_process(&lp_lo, buf_lo, 960);
    wp_biquad_process(&lp_hi, buf_hi, 960);
    CHECK(calc_rms(buf_lo + 480, 480) > 0.65f);
    CHECK(calc_rms(buf_hi + 480, 480) < 0.05f);

    /* High-pass 1 kHz attenuates 50 Hz and passes 8 kHz. */
    wp_biquad_t hp_lo = wp_biquad_high_pass(48000.0f, 1000.0f, 0.7071f);
    wp_biquad_t hp_hi = wp_biquad_high_pass(48000.0f, 1000.0f, 0.7071f);
    for (int i = 0; i < 960; i++) {
        buf_lo[i] = (float)sin(2.0 * TEST_PI * 50.0 * i / 48000.0);
        buf_hi[i] = (float)sin(2.0 * TEST_PI * 8000.0 * i / 48000.0);
    }
    wp_biquad_process(&hp_lo, buf_lo, 960);
    wp_biquad_process(&hp_hi, buf_hi, 960);
    CHECK(calc_rms(buf_lo + 480, 480) < 0.05f);
    CHECK(calc_rms(buf_hi + 480, 480) > 0.65f);

    /* Peaking +6 dB boosts center freq (~2x). */
    wp_biquad_t pk = wp_biquad_peaking(48000.0f, 1000.0f, 1.0f, 6.0f);
    float pk_buf[2400];
    for (int i = 0; i < 2400; i++) {
        pk_buf[i] = 0.25f * (float)sin(2.0 * TEST_PI * 1000.0 * i / 48000.0);
    }
    wp_biquad_process(&pk, pk_buf, 2400);
    float out_rms = calc_rms(pk_buf + 1440, 960);
    float in_rms = 0.25f / (float)sqrt(2.0);
    CHECK(out_rms > in_rms * 1.8f && out_rms < in_rms * 2.2f);

    /* High-shelf +6 dB boosts 16 kHz. */
    wp_biquad_t hs = wp_biquad_high_shelf(48000.0f, 8000.0f, 0.7071f, 6.0f);
    float hs_buf[1440];
    for (int i = 0; i < 1440; i++) {
        hs_buf[i] = 0.2f * (float)sin(2.0 * TEST_PI * 16000.0 * i / 48000.0);
    }
    wp_biquad_process(&hs, hs_buf, 1440);
    CHECK(calc_rms(hs_buf + 960, 480) > (0.2f / (float)sqrt(2.0)) * 1.7f);
}

static void test_fft(void) {
    const int sizes[4] = { 480, 512, 960, 1024 };
    for (int si = 0; si < 4; si++) {
        int n = sizes[si];
        wp_real_fft_t *fft = wp_real_fft_create(n);
        CHECK(fft != NULL);
        if (!fft) continue;
        CHECK(wp_real_fft_size(fft) == n);
        CHECK(wp_real_fft_bins(fft) == n / 2 + 1);
        float *in = (float *)calloc((size_t)n, sizeof(float));
        float *spec = (float *)calloc((size_t)(n + 2), sizeof(float));
        float *out = (float *)calloc((size_t)n, sizeof(float));
        for (int i = 0; i < n; i++) {
            in[i] = 0.5f * (float)sin(2.0 * TEST_PI * 7.0 * i / (double)n)
                  + 0.3f * (float)cos(2.0 * TEST_PI * 19.0 * i / (double)n);
        }
        wp_real_fft_forward(fft, in, spec);
        /* Bin 7 should hold strong energy, DC should be ~0. */
        float mag0 = hypotf(spec[0], spec[1]);
        float mag7 = hypotf(spec[2 * 7], spec[2 * 7 + 1]);
        CHECK(mag0 < 1e-3f);
        CHECK(mag7 > 0.2f * (float)n);

        wp_real_fft_inverse(fft, spec, out);
        float max_err = 0.0f;
        for (int i = 0; i < n; i++) {
            float e = fabsf(out[i] - in[i]);
            if (e > max_err) max_err = e;
        }
        CHECK(max_err < 1e-4f);

        free(out);
        free(spec);
        free(in);
        wp_real_fft_destroy(fft);
    }
}

static void test_frame_fifo(void) {
    wp_frame_fifo_t *f = wp_frame_fifo_create(160, 256);
    CHECK(f != NULL);
    if (!f) return;
    int lat = wp_frame_fifo_latency_samples(f);
    CHECK(lat == 224); /* 256 - gcd(160, 256) = 256 - 32 = 224 */

    float in[160], blk[256], out[160];
    int seq_in = 1;
    int seq_out = 1;
    int verified = 0;
    for (int iter = 0; iter < 16; iter++) {
        for (int i = 0; i < 160; i++) in[i] = (float)(seq_in++);
        wp_frame_fifo_push_input(f, in);
        while (wp_frame_fifo_pop_block(f, blk)) {
            wp_frame_fifo_push_block(f, blk);
        }
        CHECK(wp_frame_fifo_pop_output(f, out));
        for (int i = 0; i < 160; i++) {
            int idx = iter * 160 + i;
            if (idx < lat) {
                CHECK(fabsf(out[i]) < 1e-5f);
            } else {
                CHECK(fabsf(out[i] - (float)(seq_out++)) < 1e-5f);
                verified++;
            }
        }
    }
    CHECK(verified > 2000);
    wp_frame_fifo_destroy(f);
}

static void test_resampler(void) {
    wp_downsampler_48_to_16_t ds;
    wp_upsampler_16_to_48_t us;
    wp_downsampler_init(&ds);
    wp_upsampler_init(&us);

    const int frames = 10;
    const int n48 = frames * 480;
    const int n16 = frames * 160;
    float *in = (float *)calloc((size_t)n48, sizeof(float));
    float *low = (float *)calloc((size_t)n16, sizeof(float));
    float *out = (float *)calloc((size_t)n48, sizeof(float));
    float *hf = (float *)calloc((size_t)n48, sizeof(float));
    float *hf_out = (float *)calloc((size_t)n48, sizeof(float));

    for (int i = 0; i < n48; i++) {
        in[i] = 0.5f * (float)sin(2.0 * TEST_PI * 1000.0 * i / 48000.0);
        hf[i] = 0.5f * (float)sin(2.0 * TEST_PI * 16000.0 * i / 48000.0);
    }
    for (int f = 0; f < frames; f++) {
        wp_downsampler_process(&ds, in + f * 480, 480, low + f * 160);
        wp_upsampler_process(&us, low + f * 160, 160, out + f * 480);
    }
    int lat = WP_DOWN_LATENCY_16K * WP_RESAMP_FACTOR + WP_UP_LATENCY_48K; /* 270 */
    float max_err = 0.0f;
    for (int i = 1000; i < n48 - 100; i++) {
        float e = fabsf(out[i] - in[i - lat]);
        if (e > max_err) max_err = e;
    }
    CHECK(max_err < 0.02f);

    /* Reject 16 kHz high-band tone. */
    wp_downsampler_init(&ds);
    for (int f = 0; f < frames; f++) {
        wp_downsampler_process(&ds, hf + f * 480, 480, low + f * 160);
    }
    CHECK(calc_rms(low + 320, (size_t)(n16 - 320)) < 0.01f);

    free(hf_out);
    free(hf);
    free(out);
    free(low);
    free(in);
}

static void test_stft(void) {
    /* Both SqrtHann and Vorbis must satisfy perfect WOLA reconstruction. */
    for (int w = 0; w < 2; w++) {
        wp_stft_window_t win = (w == 0) ? WP_STFT_SQRT_HANN : WP_STFT_VORBIS;
        wp_stft_t *stft = wp_stft_create(960, 480, win, 0);
        CHECK(stft != NULL);
        if (!stft) continue;
        int bins = wp_stft_bins(stft);
        CHECK(bins == 481);
        float *spec = (float *)calloc((size_t)(2 * bins), sizeof(float));
        float in[480 * 6];
        float out[480 * 6];
        for (int i = 0; i < 480 * 6; i++) {
            in[i] = 0.4f * (float)sin(2.0 * TEST_PI * 440.0 * i / 48000.0)
                  + 0.2f * (float)cos(2.0 * TEST_PI * 3100.0 * i / 48000.0);
        }
        for (int f = 0; f < 6; f++) {
            wp_stft_analyze(stft, in + f * 480, spec);
            wp_stft_synthesize(stft, spec, out + f * 480);
        }
        int lat = wp_stft_latency_samples(stft);
        CHECK(lat == 480);
        float max_err = 0.0f;
        for (int i = lat + 480; i < 480 * 6; i++) {
            float e = fabsf(out[i] - in[i - lat]);
            if (e > max_err) max_err = e;
        }
        CHECK(max_err < 1e-3f);
        free(spec);
        wp_stft_destroy(stft);
    }
}

static void test_soft_limiter(void) {
    CHECK(wp_soft_limiter_to_pcm16(0.0f) == 0);
    int16_t lin = wp_soft_limiter_to_pcm16(0.5f);
    CHECK(abs((int)lin - 16384) <= 1);
    int16_t neg = wp_soft_limiter_to_pcm16(-0.5f);
    CHECK(abs((int)neg + 16384) <= 1);
    CHECK(wp_soft_limiter_to_pcm16(10.0f) == 32767);
    CHECK(wp_soft_limiter_to_pcm16(-10.0f) == -32767);
    CHECK(wp_soft_limiter_to_pcm16(0.95f) > wp_soft_limiter_to_pcm16(0.70f));
    CHECK(wp_soft_limiter_to_pcm16(0.95f) < 32767);
}

static void test_enhancements(void) {
    float frame[WP_AUDIO_FRAME_SIZE];
    wp_mic_stage_t *gain = wp_stage_gain_create(6.0206f);
    CHECK(gain != NULL);
    for (int i = 0; i < WP_AUDIO_FRAME_SIZE; i++) frame[i] = 0.1f;
    CHECK(gain->process(gain, frame, WP_AUDIO_FRAME_SIZE));
    CHECK(fabsf(frame[0] - 0.2f) < 0.002f);
    wp_mic_stage_destroy(gain);

    wp_mic_stage_t *clean = wp_enh_clean_eq_create();
    CHECK(clean != NULL);
    for (int i = 0; i < WP_AUDIO_FRAME_SIZE; i++) {
        frame[i] = 0.1f * (float)sin(2.0 * TEST_PI * 1000.0 * i / 48000.0);
    }
    CHECK(clean->process(clean, frame, WP_AUDIO_FRAME_SIZE));
    CHECK(calc_rms(frame, WP_AUDIO_FRAME_SIZE) > 0.05f);
    wp_mic_stage_destroy(clean);

    wp_mic_stage_t *comp = wp_stage_compressor_create(-28.0f, 4.0f, 4.0f, 1.0f, 50.0f);
    CHECK(comp != NULL);
    for (int f = 0; f < 8; f++) {
        for (int i = 0; i < WP_AUDIO_FRAME_SIZE; i++) frame[i] = 0.5f;
        CHECK(comp->process(comp, frame, WP_AUDIO_FRAME_SIZE));
    }
    CHECK(fabsf(frame[WP_AUDIO_FRAME_SIZE - 1]) < 0.4f);
    wp_mic_stage_destroy(comp);

    wp_mic_stage_t *deess = wp_stage_deesser_create(-42.0f, 4.0f, 6.0f);
    CHECK(deess != NULL);
    for (int f = 0; f < 6; f++) {
        for (int i = 0; i < WP_AUDIO_FRAME_SIZE; i++) {
            frame[i] = 0.25f * (float)sin(2.0 * TEST_PI * 6500.0 * (f * 480 + i) / 48000.0);
        }
        CHECK(deess->process(deess, frame, WP_AUDIO_FRAME_SIZE));
    }
    CHECK(calc_rms(frame, WP_AUDIO_FRAME_SIZE) < 0.16f);
    wp_mic_stage_destroy(deess);

    wp_mic_stage_t *expd = wp_stage_expander_create(-20.0f, 2.0f, -12.0f, 1.0f, 200.0f);
    CHECK(expd != NULL);
    for (int f = 0; f < 10; f++) {
        for (int i = 0; i < WP_AUDIO_FRAME_SIZE; i++) frame[i] = 0.01f; /* -40 dBFS */
        CHECK(expd->process(expd, frame, WP_AUDIO_FRAME_SIZE));
    }
    CHECK(fabsf(frame[WP_AUDIO_FRAME_SIZE - 1]) < 0.004f);
    wp_mic_stage_destroy(expd);
}

static void test_modes_and_bandsplit(void) {
    /* BandSplit16k identity: split + merge with zero latency should reconstruct input. */
    wp_band_split_16k_t *bs = wp_band_split_16k_create(0, WP_HIGH_BAND_PASS);
    CHECK(bs != NULL);
    float in[480 * 6], out[480 * 6], low[160];
    for (int i = 0; i < 480 * 6; i++) {
        in[i] = 0.3f * (float)sin(2.0 * TEST_PI * 500.0 * i / 48000.0)
              + 0.2f * (float)sin(2.0 * TEST_PI * 14000.0 * i / 48000.0);
    }
    for (int f = 0; f < 6; f++) {
        wp_band_split_16k_split(bs, in + f * 480, low);
        wp_band_split_16k_merge(bs, low, out + f * 480);
    }
    float max_err = 0.0f;
    for (int i = 960; i < 480 * 6; i++) {
        float e = fabsf(out[i] - in[i - WP_BAND_SPLIT_ROUND_TRIP]);
        if (e > max_err) max_err = e;
    }
    CHECK(max_err < 1e-3f);
    wp_band_split_16k_destroy(bs);

    /* ResidualFilterStage (standalone Wiener) attenuates stationary noise. */
    wp_mic_stage_t *wiener = wp_stage_residual_filter_create(NULL, 0);
    CHECK(wiener != NULL);
    float frame[WP_AUDIO_FRAME_SIZE];
    uint32_t seed = 1234567u;
    float in_rms = 0.0f, last_rms = 0.0f;
    for (int f = 0; f < 40; f++) {
        for (int i = 0; i < WP_AUDIO_FRAME_SIZE; i++) {
            seed = seed * 1664525u + 1013904223u;
            frame[i] = 0.05f * (((float)(seed >> 8) / (float)0xFFFFFF) * 2.0f - 1.0f);
        }
        if (f == 39) in_rms = calc_rms(frame, WP_AUDIO_FRAME_SIZE);
        CHECK(wiener->process(wiener, frame, WP_AUDIO_FRAME_SIZE));
        if (f == 39) last_rms = calc_rms(frame, WP_AUDIO_FRAME_SIZE);
    }
    CHECK(last_rms > 0.0f);
    CHECK(last_rms < in_rms * 0.5f);
    wp_mic_stage_destroy(wiener);
}

static void test_mic_catalog_and_lazy_dlls(void) {
    size_t n_std = 0, n_vi = 0, n_ws = 0, n_enh = 0;
    const wp_mic_option_t *std = wp_mic_catalog_list(WP_MIC_MODE_STANDARD, &n_std);
    const wp_mic_option_t *vi = wp_mic_catalog_list(WP_MIC_MODE_VOICE_ISOLATION, &n_vi);
    const wp_mic_option_t *ws = wp_mic_catalog_list(WP_MIC_MODE_WIDE_SPECTRUM, &n_ws);
    const wp_mic_option_t *enh = wp_mic_catalog_enhancements(&n_enh);
    CHECK(n_std == 2 && std != NULL);
    CHECK(n_vi == 10 && vi != NULL);
    CHECK(n_ws == 3 && ws != NULL);
    CHECK(n_enh == 3 && enh != NULL);
    CHECK(n_std + n_vi + n_ws == 15);

    /* Validate all IDs match settings.c validators. */
    for (size_t i = 0; i < n_std; i++) CHECK(wp_mic_catalog_is_valid_model(WP_MIC_MODE_STANDARD, std[i].id));
    for (size_t i = 0; i < n_vi; i++) CHECK(wp_mic_catalog_is_valid_model(WP_MIC_MODE_VOICE_ISOLATION, vi[i].id));
    for (size_t i = 0; i < n_ws; i++) CHECK(wp_mic_catalog_is_valid_model(WP_MIC_MODE_WIDE_SPECTRUM, ws[i].id));
    for (size_t i = 0; i < n_enh; i++) CHECK(wp_mic_catalog_is_valid_enhancement(enh[i].id));

    /* Built-in DSP stages always succeed. */
    wp_stage_err_t err = WP_STAGE_ERR_OTHER;
    wp_mic_stage_t *raw = wp_mic_catalog_create_model(WP_MIC_MODE_WIDE_SPECTRUM, "raw", &err);
    CHECK(raw == NULL && err == WP_STAGE_OK);
    CHECK(wp_mic_catalog_check_available(wp_mic_catalog_find_model(WP_MIC_MODE_WIDE_SPECTRUM, "raw")) == WP_STAGE_OK);

    wp_mic_stage_t *w = wp_mic_catalog_create_model(WP_MIC_MODE_WIDE_SPECTRUM, "wiener", &err);
    CHECK(w != NULL && err == WP_STAGE_OK);
    wp_mic_stage_destroy(w);

    /* Missing model file reports WP_STAGE_ERR_FILE ("M4") cleanly without crashing. */
    if (!wp_audio_dll_available_w(L"onnxruntime.dll")) {
        wp_mic_stage_t *m = wp_mic_catalog_create_model(WP_MIC_MODE_VOICE_ISOLATION, "dpdfnet8", &err);
        CHECK(m == NULL);
        CHECK(err == WP_STAGE_ERR_FILE || err == WP_STAGE_ERR_OTHER);
    }
    if (!wp_audio_dll_available_w(L"deepfilter.dll")) {
        wp_stage_err_t av = wp_mic_catalog_check_available(
            wp_mic_catalog_find_model(WP_MIC_MODE_VOICE_ISOLATION, "dfn3-residual"));
        CHECK(av == WP_STAGE_ERR_FILE || av == WP_STAGE_ERR_OTHER);
    }
    if (!wp_audio_dll_available_w(L"webrtc_apm.dll")) {
        wp_mic_stage_t *apm = wp_mic_catalog_create_model(WP_MIC_MODE_WIDE_SPECTRUM, "webrtc-ns", &err);
        CHECK(apm == NULL && err == WP_STAGE_ERR_OTHER);
    }
}

static void test_voice_decoder_lc3_and_eld(void) {
    /* 4 AAC-ELD AudioSpecificConfigs. */
    uint8_t c0[8], c1[8], c2[8], c3[8];
    size_t l0 = wp_voice_build_eld_config(true, false, c0, sizeof(c0));
    size_t l1 = wp_voice_build_eld_config(false, false, c1, sizeof(c1));
    size_t l2 = wp_voice_build_eld_config(true, true, c2, sizeof(c2));
    size_t l3 = wp_voice_build_eld_config(false, true, c3, sizeof(c3));
    CHECK(l0 == 4 && l1 == 4 && l2 == 6 && l3 == 6);
    CHECK(memcmp(c0, c1, 4) != 0);
    CHECK(memcmp(c2, c3, 6) != 0);

    /* Live LC3 round-trip via xpods_native.dll + PLC for dropped packet. */
    void *enc = wpn_lc3_encoder_create(WP_VOICE_LC3_FRAME_US, WP_VOICE_LC3_RATE, WP_VOICE_OUTPUT_RATE);
    CHECK(enc != NULL);
    if (!enc) return;

    wp_voice_link_t link = { WP_VOICE_UP, WP_VOICE_CODEC_LC3, 12, 60, 60 };
    bool failed = false;
    wp_voice_decoder_t *dec = wp_voice_decoder_create(&link, &failed);
    CHECK(dec != NULL && !failed);
    if (!dec) {
        wpn_lc3_encoder_free(enc);
        return;
    }

    size_t sil_len = 0;
    uint8_t *sil = wp_voice_decoder_take_silence(dec, &sil_len);
    CHECK(sil != NULL && sil_len == 60 && sil[1] == 58);
    free(sil);

    float in_pcm[WP_VOICE_LC3_FRAME_SAMPLES];
    uint8_t pkt[60];
    float out_pcm[WP_VOICE_MAX_OUT_SAMPLES];

    /* Send seq 0, skip seq 1 (triggers 1 PLC frame), send seq 2. */
    for (int seq = 0; seq < 3; seq++) {
        if (seq == 1) continue;
        for (int i = 0; i < WP_VOICE_LC3_FRAME_SAMPLES; i++) {
            in_pcm[i] = 0.4f * (float)sin(2.0 * TEST_PI * 440.0 * (seq * 360 + i) / 48000.0);
        }
        pkt[0] = (uint8_t)seq;
        pkt[1] = WP_VOICE_LC3_FRAME_BYTES;
        CHECK(wpn_lc3_encode(enc, in_pcm, WP_VOICE_LC3_FRAME_BYTES, pkt + 2) == 0);
        wp_voice_decoder_push(dec, pkt, sizeof(pkt));
    }

    int n0 = wp_voice_decoder_next(dec, out_pcm);
    CHECK(n0 == WP_VOICE_LC3_FRAME_SAMPLES);
    int n_plc = wp_voice_decoder_next(dec, out_pcm);
    CHECK(n_plc == WP_VOICE_LC3_FRAME_SAMPLES);
    int n2 = wp_voice_decoder_next(dec, out_pcm);
    CHECK(n2 == WP_VOICE_LC3_FRAME_SAMPLES);
    CHECK(calc_rms(out_pcm, (size_t)n2) > 0.1f);
    CHECK(wp_voice_decoder_next(dec, out_pcm) == 0);

    wp_voice_decoder_destroy(dec);
    wpn_lc3_encoder_free(enc);
}

static void test_keep_alive_wav(void) {
    uint8_t *wav = (uint8_t *)malloc(WP_KEEP_ALIVE_WAV_LEN);
    CHECK(wav != NULL);
    if (!wav) return;
    CHECK(wp_keep_alive_build_wav(wav, WP_KEEP_ALIVE_WAV_LEN));
    CHECK(memcmp(wav, "RIFF", 4) == 0);
    CHECK(memcmp(wav + 8, "WAVEfmt ", 8) == 0);
    CHECK(memcmp(wav + 36, "data", 4) == 0);
    CHECK(wp_get_u32_le(wav + 24) == 44100u);
    CHECK(wp_get_u16_le(wav + 22) == 2u);
    CHECK(wp_get_u32_le(wav + 40) == WP_KEEP_ALIVE_DATA_LEN);
    int16_t max_abs = 0;
    const int16_t *pcm = (const int16_t *)(wav + WP_KEEP_ALIVE_HEADER_LEN);
    for (int i = 0; i < WP_KEEP_ALIVE_SAMPLE_RATE * 2; i++) {
        int16_t a = (int16_t)abs((int)pcm[i]);
        if (a > max_abs) max_abs = a;
    }
    CHECK(max_abs == 1);
    free(wav);
}

typedef struct test_entry {
    const char *name;
    void (*fn)(void);
} test_entry_t;

int main(void) {
    static const test_entry_t tests[] = {
        { "biquad",                   test_biquad },
        { "fft",                      test_fft },
        { "frame_fifo",               test_frame_fifo },
        { "resampler",                test_resampler },
        { "stft",                     test_stft },
        { "soft_limiter",             test_soft_limiter },
        { "enhancements",             test_enhancements },
        { "modes_and_bandsplit",      test_modes_and_bandsplit },
        { "mic_catalog_and_lazy_dlls",test_mic_catalog_and_lazy_dlls },
        { "voice_decoder_lc3_and_eld",test_voice_decoder_lc3_and_eld },
        { "keep_alive_wav",           test_keep_alive_wav },
    };
    const int count = (int)(sizeof(tests) / sizeof(tests[0]));
    int passed = 0;
    for (int i = 0; i < count; i++) {
        int before = g_failures;
        tests[i].fn();
        if (g_failures == before) {
            printf("PASS %s\n", tests[i].name);
            passed++;
        } else {
            printf("FAIL %s\n", tests[i].name);
        }
    }
    printf("\nResult: %d/%d passed (%d failed assertions)\n", passed, count, g_failures);
    return g_failures == 0 ? 0 : 1;
}
