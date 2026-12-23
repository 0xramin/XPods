#include "audio/mic_catalog.h"
#include "audio/enhance/enhance.h"
#include "audio/modes/modes.h"
#include "audio/native_audio_dlls.h"
#include <string.h>

static const wp_mic_option_t g_standard[] = {
    { "gtcrn-vd",     "GTCRN-vd 16k + HB gain",        "light", 1,   55, 35.6f,
      L"onnxruntime.dll", L"models\\fevd_gtcrn_spec.onnx", 0, false },
    { "gtcrn-hbpass", "GTCRN 16k + HB passthrough",    "light", 1,   62, 35.6f,
      L"onnxruntime.dll", L"models\\gtcrn_simple.onnx", 0, false },
};

static const wp_mic_option_t g_voice_isolation[] = {
    { "dpdfnet8-t4",    "DPDFNet-8 48k, 4 threads", "heavy",     4,  8224, 50.0f,
      L"onnxruntime.dll", L"models\\dpdfnet8_48khz_hr.onnx", 0, false },
    { "dpdfnet8",       "DPDFNet-8 48k",            "heavy",     1,  8224, 50.0f,
      L"onnxruntime.dll", L"models\\dpdfnet8_48khz_hr.onnx", 0, false },
    { "dpdfnet2",       "DPDFNet-2 48k",            "heavy",     1,  2689, 50.0f,
      L"onnxruntime.dll", L"models\\dpdfnet2_48khz_hr.onnx", 0, false },
    { "nsnet2",         "NSNet2 48k",               "medium",    1,   592, 19.3f,
      L"onnxruntime.dll", L"models\\nsnet2_48k.onnx", 0, false },
    { "fastenhancer-l", "FastEnhancer-L 48k",       "veryHeavy", 1, 37549, 20.5f,
      L"onnxruntime.dll", L"models\\fastenhancer48k_l.onnx", 0, false },
    { "fastenhancer-m", "FastEnhancer-M 48k",       "heavy",     1,  9628, 18.0f,
      L"onnxruntime.dll", L"models\\fastenhancer48k_m.onnx", 0, false },
    { "fastenhancer-s", "FastEnhancer-S 48k",       "medium",    1,  2302, 20.7f,
      L"onnxruntime.dll", L"models\\fastenhancer48k_s.onnx", 0, false },
    { "fastenhancer-b", "FastEnhancer-B 48k",       "medium",    1,  1016, 20.7f,
      L"onnxruntime.dll", L"models\\fastenhancer48k_b.onnx", 0, false },
    { "fastenhancer-t", "FastEnhancer-T 48k",       "light",     1,   289, 20.7f,
      L"onnxruntime.dll", L"models\\fastenhancer48k_t.onnx", 0, false },
    { "dfn3-residual",  "DFN3 + residual filter",   "light",     1,   359, 40.0f,
      L"deepfilter.dll", WP_DFN_MODEL_FILE_W, WP_DFN_MODEL_SIZE, false },
};

static const wp_mic_option_t g_wide_spectrum[] = {
    { "webrtc-ns", "WebRTC HPF + NS very high", "light", 1, 0,  7.0f,
      L"webrtc_apm.dll", NULL, 0, false },
    { "wiener",    "Residual filter (Wiener)",  "light", 1, 0, 10.0f,
      NULL, NULL, 0, false },
    { "raw",       "Raw",                       "light", 1, 0,  0.0f,
      NULL, NULL, 0, true },
};

static const wp_mic_option_t g_enhancements[] = {
    { "appleInspired", "Apple-inspired",                "light", 1, 0, 0.0f,
      L"rnnoise.dll", NULL, 0, false },
    { "clearAuto",     "Clear voice, auto level",       "light", 1, 0, 0.0f,
      L"webrtc_apm.dll", NULL, 0, false },
    { "clearFull",     "Clear voice, full-range level", "light", 1, 0, 0.0f,
      L"webrtc_apm.dll", NULL, 0, false },
};

const wp_mic_option_t *wp_mic_catalog_list(wp_mic_mode_t mode, size_t *out_count) {
    switch (mode) {
    case WP_MIC_MODE_STANDARD:
        if (out_count) *out_count = WP_ARRAY_LEN(g_standard);
        return g_standard;
    case WP_MIC_MODE_VOICE_ISOLATION:
        if (out_count) *out_count = WP_ARRAY_LEN(g_voice_isolation);
        return g_voice_isolation;
    case WP_MIC_MODE_WIDE_SPECTRUM:
    default:
        if (out_count) *out_count = WP_ARRAY_LEN(g_wide_spectrum);
        return g_wide_spectrum;
    }
}

const wp_mic_option_t *wp_mic_catalog_enhancements(size_t *out_count) {
    if (out_count) *out_count = WP_ARRAY_LEN(g_enhancements);
    return g_enhancements;
}

static const wp_mic_option_t *find_in(const wp_mic_option_t *list, size_t count, const char *id) {
    if (!id) return NULL;
    for (size_t i = 0; i < count; i++) {
        if (strcmp(list[i].id, id) == 0) {
            return &list[i];
        }
    }
    return NULL;
}

const wp_mic_option_t *wp_mic_catalog_find_model(wp_mic_mode_t mode, const char *id) {
    size_t count = 0;
    const wp_mic_option_t *list = wp_mic_catalog_list(mode, &count);
    return find_in(list, count, id);
}

const wp_mic_option_t *wp_mic_catalog_find_enhancement(const char *id) {
    return find_in(g_enhancements, WP_ARRAY_LEN(g_enhancements), id);
}

wp_stage_err_t wp_mic_catalog_check_available(const wp_mic_option_t *opt) {
    if (!opt) return WP_STAGE_ERR_OTHER;
    if (opt->is_raw) return WP_STAGE_OK;
    if (opt->model_rel) {
        wchar_t path[MAX_PATH];
        uint64_t size = 0;
        if (!wp_audio_path_rel_w(opt->model_rel, path) || !wp_audio_file_exists_w(path, &size)) {
            return WP_STAGE_ERR_FILE;
        }
        if (opt->expected_size > 0 && size != opt->expected_size) {
            return WP_STAGE_ERR_FILE;
        }
    }
    if (opt->dll_name && !wp_audio_dll_available_w(opt->dll_name)) {
        return WP_STAGE_ERR_OTHER;
    }
    return WP_STAGE_OK;
}

wp_mic_stage_t *wp_mic_catalog_create_model(wp_mic_mode_t mode, const char *id,
                                            wp_stage_err_t *out_err) {
    wp_stage_err_t err = WP_STAGE_ERR_OTHER;
    const wp_mic_option_t *opt = wp_mic_catalog_find_model(mode, id);
    if (!opt) {
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    if (opt->is_raw) {
        if (out_err) *out_err = WP_STAGE_OK;
        return NULL;
    }
    wp_mic_stage_t *st = NULL;
    if (strcmp(id, "gtcrn-vd") == 0) {
        st = wp_stage_spectrum16k_create(WP_MODEL_GTCRN_VD, WP_HIGH_BAND_GAIN_TRANSFER, &err);
    } else if (strcmp(id, "gtcrn-hbpass") == 0) {
        st = wp_stage_spectrum16k_create(WP_MODEL_GTCRN_SIMPLE, WP_HIGH_BAND_PASS, &err);
    } else if (strcmp(id, "dpdfnet8-t4") == 0) {
        st = wp_stage_dpdfnet_create(WP_MODEL_DPDFNET8, 4, &err);
    } else if (strcmp(id, "dpdfnet8") == 0) {
        st = wp_stage_dpdfnet_create(WP_MODEL_DPDFNET8, 1, &err);
    } else if (strcmp(id, "dpdfnet2") == 0) {
        st = wp_stage_dpdfnet_create(WP_MODEL_DPDFNET2, 1, &err);
    } else if (strcmp(id, "nsnet2") == 0) {
        st = wp_stage_nsnet2_create(&err);
    } else if (strcmp(id, "fastenhancer-l") == 0) {
        st = wp_stage_fastenhancer_create(WP_MODEL_FASTENHANCER_L, &err);
    } else if (strcmp(id, "fastenhancer-m") == 0) {
        st = wp_stage_fastenhancer_create(WP_MODEL_FASTENHANCER_M, &err);
    } else if (strcmp(id, "fastenhancer-s") == 0) {
        st = wp_stage_fastenhancer_create(WP_MODEL_FASTENHANCER_S, &err);
    } else if (strcmp(id, "fastenhancer-b") == 0) {
        st = wp_stage_fastenhancer_create(WP_MODEL_FASTENHANCER_B, &err);
    } else if (strcmp(id, "fastenhancer-t") == 0) {
        st = wp_stage_fastenhancer_create(WP_MODEL_FASTENHANCER_T, &err);
    } else if (strcmp(id, "dfn3-residual") == 0) {
        wp_mic_stage_t *dfn = wp_stage_dfn_create(0.02f, &err);
        if (dfn) {
            st = wp_stage_residual_filter_create(dfn, WP_DFN_STANDARD_LATENCY_SAMPLES);
            err = st ? WP_STAGE_OK : WP_STAGE_ERR_OTHER;
        }
    } else if (strcmp(id, "webrtc-ns") == 0) {
        st = wp_stage_webrtc_ns_create(&err);
    } else if (strcmp(id, "wiener") == 0) {
        st = wp_stage_residual_filter_create(NULL, 0);
        err = st ? WP_STAGE_OK : WP_STAGE_ERR_OTHER;
    }
    if (out_err) *out_err = err;
    return st;
}

wp_mic_stage_t *wp_mic_catalog_create_enhancement(const char *id, wp_stage_err_t *out_err) {
    wp_stage_err_t err = WP_STAGE_ERR_OTHER;
    wp_mic_stage_t *st = NULL;
    if (!id) {
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    if (strcmp(id, "appleInspired") == 0) {
        st = wp_enh_apple_inspired_create(&err);
    } else if (strcmp(id, "clearAuto") == 0) {
        st = wp_enh_agc2_clean_eq_create(&err);
    } else if (strcmp(id, "clearFull") == 0) {
        st = wp_enh_agc2_full_clean_eq_create(&err);
    }
    if (out_err) *out_err = err;
    return st;
}
