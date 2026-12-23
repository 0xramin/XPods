#ifndef XPODS_AUDIO_VIRTUAL_MIC_H
#define XPODS_AUDIO_VIRTUAL_MIC_H

#include "common/win32_sync.h"

typedef enum wp_capture_state {
    WP_CAPTURE_IDLE        = 0,
    WP_CAPTURE_CAPTURING   = 1,
    WP_CAPTURE_UNAVAILABLE = 2
} wp_capture_state_t;

typedef void (*wp_capture_state_cb)(void *ctx, wp_capture_state_t state);

typedef struct wp_virtual_mic wp_virtual_mic_t;

wp_virtual_mic_t *wp_virtual_mic_create(wp_capture_state_cb cb, void *ctx);
void wp_virtual_mic_open(wp_virtual_mic_t *vm);
void wp_virtual_mic_set_device(wp_virtual_mic_t *vm, uint64_t address, const char *name,
                               bool reported, bool hd_voice);
void wp_virtual_mic_clear_device(wp_virtual_mic_t *vm);
void wp_virtual_mic_write(wp_virtual_mic_t *vm, const int16_t *pcm, size_t samples, int64_t position);
void wp_virtual_mic_destroy(wp_virtual_mic_t *vm);

#endif /* XPODS_AUDIO_VIRTUAL_MIC_H */
