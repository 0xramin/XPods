#include "audio/keep_alive.h"
#include "common/log.h"
#include "common/pipe_proto.h"
#include "core/mac.h"
#include <mmsystem.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define WP_PI 3.14159265358979323846

struct wp_keep_alive {
    wp_conn_mgr_t *connections;
    wp_settings_t *settings;
    wp_keep_alive_failed_cb on_failed;
    void *ctx;
    CRITICAL_SECTION lock;
    uint8_t *wave;
    uint64_t address;
    bool playing;
};

bool wp_keep_alive_build_wav(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap < WP_KEEP_ALIVE_WAV_LEN) return false;
    memcpy(out_buf, "RIFF", 4);
    wp_put_u32_le(out_buf + 4, (uint32_t)(WP_KEEP_ALIVE_HEADER_LEN - 8 + WP_KEEP_ALIVE_DATA_LEN));
    memcpy(out_buf + 8, "WAVEfmt ", 8);
    wp_put_u32_le(out_buf + 16, 16u);
    wp_put_u16_le(out_buf + 20, 1u); /* PCM */
    wp_put_u16_le(out_buf + 22, (uint16_t)WP_KEEP_ALIVE_CHANNELS);
    wp_put_u32_le(out_buf + 24, (uint32_t)WP_KEEP_ALIVE_SAMPLE_RATE);
    wp_put_u32_le(out_buf + 28, (uint32_t)(WP_KEEP_ALIVE_SAMPLE_RATE * WP_KEEP_ALIVE_CHANNELS * 2));
    wp_put_u16_le(out_buf + 32, (uint16_t)(WP_KEEP_ALIVE_CHANNELS * 2));
    wp_put_u16_le(out_buf + 34, 16u);
    memcpy(out_buf + 36, "data", 4);
    wp_put_u32_le(out_buf + 40, (uint32_t)WP_KEEP_ALIVE_DATA_LEN);

    int16_t *samples = (int16_t *)(out_buf + WP_KEEP_ALIVE_HEADER_LEN);
    for (int n = 0; n < WP_KEEP_ALIVE_SAMPLE_RATE; n++) {
        double phase = 2.0 * WP_PI * (double)WP_KEEP_ALIVE_TONE_HZ * (double)n
                       / (double)WP_KEEP_ALIVE_SAMPLE_RATE;
        int16_t v = (int16_t)llround(sin(phase));
        samples[2 * n] = v;
        samples[2 * n + 1] = v;
    }
    return true;
}

static void ka_apply_locked(wp_keep_alive_t *ka) {
    bool wanted = false;
    if (ka->address != 0) {
        wp_host_settings_t hs = wp_settings_get_host(ka->settings, ka->address);
        wanted = hs.low_latency;
    }
    if (wanted == ka->playing) return;
    if (!wanted) {
        (void)PlaySoundW(NULL, NULL, SND_PURGE);
        ka->playing = false;
        WP_LOG_INFO("keepalive", "stopped");
        return;
    }
    if (!ka->wave) {
        ka->wave = (uint8_t *)malloc(WP_KEEP_ALIVE_WAV_LEN);
        if (!ka->wave || !wp_keep_alive_build_wav(ka->wave, WP_KEEP_ALIVE_WAV_LEN)) {
            free(ka->wave);
            ka->wave = NULL;
            if (ka->on_failed) ka->on_failed(ka->ctx);
            return;
        }
    }
    ka->playing = PlaySoundW((LPCWSTR)ka->wave, NULL, SND_MEMORY | SND_LOOP | SND_ASYNC) != FALSE;
    char mac[24];
    wp_mac_format(ka->address, mac);
    if (!ka->playing) {
        WP_LOG_WARN("keepalive", "PlaySoundW refused for %s", mac);
        if (ka->on_failed) ka->on_failed(ka->ctx);
        return;
    }
    WP_LOG_INFO("keepalive", "started for %s", mac);
}

static void ka_on_attached(void *ctx, wp_aap_session_t *session) {
    wp_keep_alive_t *ka = (wp_keep_alive_t *)ctx;
    EnterCriticalSection(&ka->lock);
    ka->address = wp_aap_session_address(session);
    ka_apply_locked(ka);
    LeaveCriticalSection(&ka->lock);
}

static void ka_on_detached(void *ctx, uint64_t address) {
    wp_keep_alive_t *ka = (wp_keep_alive_t *)ctx;
    EnterCriticalSection(&ka->lock);
    if (ka->address == address) {
        ka->address = 0;
        ka_apply_locked(ka);
    }
    LeaveCriticalSection(&ka->lock);
}

static void ka_on_host_settings(void *ctx, uint64_t addr, const wp_host_settings_t *hs) {
    wp_keep_alive_t *ka = (wp_keep_alive_t *)ctx;
    (void)hs;
    EnterCriticalSection(&ka->lock);
    if (addr == ka->address) ka_apply_locked(ka);
    LeaveCriticalSection(&ka->lock);
}

wp_keep_alive_t *wp_keep_alive_create(wp_conn_mgr_t *connections,
                                      wp_keep_alive_failed_cb on_failed, void *ctx) {
    if (!connections) return NULL;
    wp_keep_alive_t *ka = (wp_keep_alive_t *)calloc(1, sizeof(*ka));
    if (!ka) return NULL;
    ka->connections = connections;
    ka->settings = wp_conn_mgr_get_settings(connections);
    ka->on_failed = on_failed;
    ka->ctx = ctx;
    InitializeCriticalSection(&ka->lock);

    wp_conn_listener_t cl = {0};
    cl.on_attached = ka_on_attached;
    cl.on_detached = ka_on_detached;
    cl.ctx = ka;
    wp_conn_mgr_add_listener(connections, &cl);
    wp_settings_add_host_listener(ka->settings, ka_on_host_settings, ka);
    return ka;
}

void wp_keep_alive_destroy(wp_keep_alive_t *ka) {
    if (!ka) return;
    wp_conn_mgr_remove_listener(ka->connections, ka);
    wp_settings_remove_host_listener(ka->settings, ka);
    EnterCriticalSection(&ka->lock);
    if (ka->playing) {
        (void)PlaySoundW(NULL, NULL, SND_PURGE);
        ka->playing = false;
    }
    free(ka->wave);
    ka->wave = NULL;
    LeaveCriticalSection(&ka->lock);
    DeleteCriticalSection(&ka->lock);
    free(ka);
}
