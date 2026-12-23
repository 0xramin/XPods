#ifndef XPODS_AUDIO_MIXER_H
#define XPODS_AUDIO_MIXER_H

#include "common/win32_sync.h"
#include "audio/mic_pipeline.h"
#include "core/conn_mgr.h"

typedef enum wp_mixer_flow {
    WP_MIXER_OUTPUT = 0,
    WP_MIXER_INPUT  = 1
} wp_mixer_flow_t;

typedef enum wp_mixer_state {
    WP_MIXER_ACTIVE      = 1,
    WP_MIXER_DISABLED    = 2,
    WP_MIXER_NOT_PRESENT = 4,
    WP_MIXER_UNPLUGGED   = 8
} wp_mixer_state_t;

typedef struct wp_mixer_device {
    char *id;
    char *name;
    wp_mixer_flow_t flow;
    wp_mixer_state_t state;
    uint64_t pair;
    bool own_mic;
} wp_mixer_device_t;

typedef void (*wp_mixer_changed_cb)(void *ctx);

typedef struct wp_mixer wp_mixer_t;

wp_mixer_t *wp_mixer_create(wp_conn_mgr_t *connections, wp_mic_pipeline_t *mic,
                            wp_mixer_changed_cb on_changed, void *ctx);
void wp_mixer_destroy(wp_mixer_t *m);

/* Caller frees with wp_mixer_free_devices(). */
bool wp_mixer_get_devices(wp_mixer_t *m, wp_mixer_device_t **out_list, size_t *out_count);
void wp_mixer_free_devices(wp_mixer_device_t *list, size_t count);

void wp_mixer_set_picked(wp_mixer_t *m, const char *id, bool on);
void wp_mixer_set_volume(wp_mixer_t *m, const char *id, int percent, bool save);
void wp_mixer_set_enabled(wp_mixer_t *m, bool on);

#endif /* XPODS_AUDIO_MIXER_H */
