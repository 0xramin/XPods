#ifndef XPODS_COMMON_PIPE_PROTO_H
#define XPODS_COMMON_PIPE_PROTO_H

#include <stdint.h>
#include <stddef.h>

/* Pipe names (matches XPods.Service/Protocol.cs byte-for-byte). */
#define WP_PIPE_AAP_NAME        "XPods.Aap"
#define WP_PIPE_MIC_NAME        "XPods.Mic"
#define WP_PIPE_STATUS_NAME     "XPods.Service"

#define WP_PIPE_AAP_PATH_W      L"\\\\.\\pipe\\XPods.Aap"
#define WP_PIPE_MIC_PATH_W      L"\\\\.\\pipe\\XPods.Mic"
#define WP_PIPE_STATUS_PATH_W   L"\\\\.\\pipe\\XPods.Service"

/* Message kinds (first byte). */
#define WP_MSG_AAP_DATA         0x00u
#define WP_MSG_AAP_ENDED        0x01u
#define WP_MSG_AAP_OPEN_RESULT  0x02u
#define WP_MSG_AAP_CALL_AUDIO   0x03u
#define WP_MSG_VOICE_STATE      0x04u
#define WP_MSG_VOICE_DATA       0x05u
#define WP_MSG_VOICE_CONTROL    0xF1u
#define WP_MSG_VOICE_DOWNLINK   0xF2u
#define WP_MSG_VOICE_SILENCE    0xF3u

#define WP_MSG_MIC_DEVICE       0x10u
#define WP_MIC_FLAG_NAME_REPORTED 0x01u
#define WP_MIC_FLAG_HD_VOICE    0x02u
#define WP_MSG_MIC_PCM          0x11u
#define WP_MSG_MIC_CAPTURE      0x12u

#define WP_MSG_STATUS           0x20u
#define WP_MSG_RETRY            0x21u
#define WP_MSG_UPDATE_INFO      0x22u
#define WP_MSG_SET_AUTO_UPDATE  0x23u
#define WP_MSG_CHECK_UPDATE     0x24u
#define WP_MSG_UPDATE_NOW       0x25u
#define WP_MSG_APP_STARTED      0x26u
#define WP_MSG_SET_HD_VOICE     0x27u

/* Limits. */
#define WP_MAX_AAP_PACKET       1691u
#define WP_MAX_PCM_BYTES        65536u
#define WP_MAX_PIPE_MSG         (1u + 8u + WP_MAX_PCM_BYTES)

/* Win32 error codes returned over the AAP pipe. */
#define WP_ERR_TIMEOUT          121u
#define WP_ERR_BUSY             170u
#define WP_ERR_NOT_CONNECTED    1167u
#define WP_ERR_REFUSED          1225u

/* Service state (0x20 status message). */
typedef enum wp_service_state {
    WP_SVC_STARTING    = 0,
    WP_SVC_RUNNING     = 1,
    WP_SVC_NATIVE      = 2,
    WP_SVC_UNSUPPORTED = 3,
    WP_SVC_UPDATING    = 4
} wp_service_state_t;

/* Update status (0x22 message). */
typedef enum wp_update_status {
    WP_UPD_IDLE        = 0,
    WP_UPD_CHECKING    = 1,
    WP_UPD_DOWNLOADING = 2,
    WP_UPD_READY       = 3,
    WP_UPD_INSTALLING  = 4
} wp_update_status_t;

#define WP_UPD_FLAG_AUTO_UPDATE    0x01u
#define WP_UPD_FLAG_CHECK_FINISHED 0x02u

/* Voice link state (0x04 message). */
typedef enum wp_voice_state {
    WP_VOICE_DOWN   = 0,
    WP_VOICE_UP     = 1,
    WP_VOICE_FAILED = 2
} wp_voice_state_t;

/* Little-endian encode/decode helpers. */
static inline uint16_t wp_get_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t wp_get_u32_le(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static inline uint64_t wp_get_u64_le(const uint8_t *p) {
    return (uint64_t)wp_get_u32_le(p) | ((uint64_t)wp_get_u32_le(p + 4) << 32);
}

static inline int64_t wp_get_i64_le(const uint8_t *p) {
    return (int64_t)wp_get_u64_le(p);
}

static inline void wp_put_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void wp_put_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void wp_put_u64_le(uint8_t *p, uint64_t v) {
    wp_put_u32_le(p, (uint32_t)(v & 0xFFFFFFFFULL));
    wp_put_u32_le(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFULL));
}

static inline void wp_put_i64_le(uint8_t *p, int64_t v) {
    wp_put_u64_le(p, (uint64_t)v);
}

#endif /* XPODS_COMMON_PIPE_PROTO_H */
