#ifndef XPODS_AUDIO_EAR_PAUSE_H
#define XPODS_AUDIO_EAR_PAUSE_H

#include "common/win32_sync.h"
#include "core/conn_mgr.h"

typedef struct wp_ear_pause wp_ear_pause_t;

wp_ear_pause_t *wp_ear_pause_create(wp_conn_mgr_t *connections);
void wp_ear_pause_destroy(wp_ear_pause_t *ep);

#endif /* XPODS_AUDIO_EAR_PAUSE_H */
