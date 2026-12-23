#ifndef XPODS_AUDIO_CONV_DUCKER_H
#define XPODS_AUDIO_CONV_DUCKER_H

#include "common/win32_sync.h"
#include "audio/mic_pipeline.h"
#include "core/conn_mgr.h"

typedef struct wp_conv_ducker wp_conv_ducker_t;

/* Create before wp_conn_mgr_start(). Restores volume synchronously on destroy. */
wp_conv_ducker_t *wp_conv_ducker_create(wp_conn_mgr_t *connections, wp_mic_pipeline_t *mic);
void wp_conv_ducker_destroy(wp_conv_ducker_t *d);

#endif /* XPODS_AUDIO_CONV_DUCKER_H */
