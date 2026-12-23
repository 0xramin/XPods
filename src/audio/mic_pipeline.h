#ifndef XPODS_AUDIO_MIC_PIPELINE_H
#define XPODS_AUDIO_MIC_PIPELINE_H

#include "common/win32_sync.h"
#include "core/conn_mgr.h"
#include "core/settings.h"

typedef enum wp_mic_status {
    WP_MIC_NOT_ACTIVE  = 0,
    WP_MIC_STARTING    = 1,
    WP_MIC_LIVE        = 2,
    WP_MIC_PROBLEM     = 3,
    WP_MIC_UNSUPPORTED = 4
} wp_mic_status_t;

typedef enum wp_mic_slot {
    WP_MIC_SLOT_MODE        = 0,
    WP_MIC_SLOT_ENHANCEMENT = 1
} wp_mic_slot_t;

typedef enum wp_stage_load {
    WP_STAGE_LOAD_LOADING = 0,
    WP_STAGE_LOAD_READY   = 1,
    WP_STAGE_LOAD_FAILED  = 2
} wp_stage_load_t;

typedef void (*wp_mic_status_cb)(void *ctx, wp_mic_status_t status);
typedef void (*wp_mic_capture_cb)(void *ctx, bool capturing);
typedef void (*wp_mic_pcm_cb)(void *ctx, const int16_t *pcm, size_t samples, int64_t position);
typedef void (*wp_mic_stage_cb)(void *ctx, uint64_t addr, wp_mic_slot_t slot,
                                const char *id, wp_stage_load_t load, const char *code);
typedef void (*wp_mic_stage_stopped_cb)(void *ctx, uint64_t addr);

typedef struct wp_mic_pipeline_listener {
    wp_mic_status_cb on_status;
    wp_mic_capture_cb on_capture;
    wp_mic_pcm_cb on_written;
    wp_mic_stage_cb on_stage;
    wp_mic_stage_stopped_cb on_stage_stopped;
    void *ctx;
} wp_mic_pipeline_listener_t;

typedef struct wp_mic_pipeline wp_mic_pipeline_t;

/* Create before wp_conn_mgr_start(). */
wp_mic_pipeline_t *wp_mic_pipeline_create(wp_conn_mgr_t *connections);
void wp_mic_pipeline_destroy(wp_mic_pipeline_t *mp);

bool wp_mic_pipeline_add_listener(wp_mic_pipeline_t *mp, const wp_mic_pipeline_listener_t *listener);
void wp_mic_pipeline_remove_listener(wp_mic_pipeline_t *mp, void *ctx);

wp_mic_status_t wp_mic_pipeline_status(wp_mic_pipeline_t *mp);
/* Returns "M1", "M2", "M5", "M6", or "" if none. */
void wp_mic_pipeline_fault_code(wp_mic_pipeline_t *mp, char out[8]);
bool wp_mic_pipeline_capturing(wp_mic_pipeline_t *mp);
bool wp_mic_pipeline_handsfree_in_use(wp_mic_pipeline_t *mp);
bool wp_mic_pipeline_wait_handsfree_ended(wp_mic_pipeline_t *mp, uint32_t timeout_ms);
void wp_mic_pipeline_stop_stream(wp_mic_pipeline_t *mp);
void wp_mic_pipeline_set_direct_listener(wp_mic_pipeline_t *mp, bool on);

#endif /* XPODS_AUDIO_MIC_PIPELINE_H */
