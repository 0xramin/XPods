#ifndef XPODS_AUDIO_MIC_CATALOG_H
#define XPODS_AUDIO_MIC_CATALOG_H

#include "audio/mic_stage.h"
#include "core/settings.h"

typedef struct wp_mic_option {
    const char *id;
    const char *name;
    const char *weight;     /* "light", "medium", "heavy", "veryHeavy" */
    int threads;
    int mmacs;
    float latency_ms;
    const wchar_t *dll_name;   /* optional DLL required */
    const wchar_t *model_rel;  /* optional model path relative to exe dir */
    uint64_t expected_size;    /* optional exact file size check (0 = skip) */
    bool is_raw;
} wp_mic_option_t;

const wp_mic_option_t *wp_mic_catalog_list(wp_mic_mode_t mode, size_t *out_count);
const wp_mic_option_t *wp_mic_catalog_enhancements(size_t *out_count);
const wp_mic_option_t *wp_mic_catalog_find_model(wp_mic_mode_t mode, const char *id);
const wp_mic_option_t *wp_mic_catalog_find_enhancement(const char *id);

/* Creates the stage (NULL with *out_err == WP_STAGE_OK only for "raw"). */
wp_mic_stage_t *wp_mic_catalog_create_model(wp_mic_mode_t mode, const char *id,
                                            wp_stage_err_t *out_err);
wp_mic_stage_t *wp_mic_catalog_create_enhancement(const char *id, wp_stage_err_t *out_err);

/* Idle availability check without loading models or DLLs into memory. */
wp_stage_err_t wp_mic_catalog_check_available(const wp_mic_option_t *opt);

#endif /* XPODS_AUDIO_MIC_CATALOG_H */
