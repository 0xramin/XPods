#ifndef XPODS_AUDIO_KEEP_ALIVE_H
#define XPODS_AUDIO_KEEP_ALIVE_H

#include "common/win32_sync.h"
#include "core/conn_mgr.h"

#define WP_KEEP_ALIVE_SAMPLE_RATE 44100
#define WP_KEEP_ALIVE_TONE_HZ     18500
#define WP_KEEP_ALIVE_CHANNELS    2
#define WP_KEEP_ALIVE_HEADER_LEN  44
#define WP_KEEP_ALIVE_DATA_LEN    (WP_KEEP_ALIVE_SAMPLE_RATE * WP_KEEP_ALIVE_CHANNELS * 2)
#define WP_KEEP_ALIVE_WAV_LEN     (WP_KEEP_ALIVE_HEADER_LEN + WP_KEEP_ALIVE_DATA_LEN)

typedef void (*wp_keep_alive_failed_cb)(void *ctx);

typedef struct wp_keep_alive wp_keep_alive_t;

/* Builds the 1-second 18.5 kHz 1-LSB stereo PCM WAV into out_buf (size WP_KEEP_ALIVE_WAV_LEN). */
bool wp_keep_alive_build_wav(uint8_t *out_buf, size_t out_cap);

wp_keep_alive_t *wp_keep_alive_create(wp_conn_mgr_t *connections,
                                      wp_keep_alive_failed_cb on_failed, void *ctx);
void wp_keep_alive_destroy(wp_keep_alive_t *ka);

#endif /* XPODS_AUDIO_KEEP_ALIVE_H */
