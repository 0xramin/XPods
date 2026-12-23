#ifndef XPODS_SERVICE_USBIP_H
#define XPODS_SERVICE_USBIP_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "common/win32_sync.h"
#include "service/winusb_io.h"

#define WP_USBIP_CMD_SUBMIT     1u
#define WP_USBIP_CMD_UNLINK     2u
#define WP_USBIP_RET_SUBMIT     3u
#define WP_USBIP_RET_UNLINK     4u
#define WP_USBIP_NO_ISO         0xFFFFFFFFu

#define WP_USBIP_ECONNRESET     (-104)
#define WP_USBIP_EPIPE          (-32)
#define WP_USBIP_EPROTO         (-71)
#define WP_USBIP_EOVERFLOW      (-75)
#define WP_USBIP_EXDEV          (-18)
#define WP_USBIP_ETIMEDOUT      (-110)

static inline uint32_t wp_usbip_u32(const uint8_t *b, size_t off) {
    return ((uint32_t)b[off] << 24)
         | ((uint32_t)b[off + 1] << 16)
         | ((uint32_t)b[off + 2] << 8)
         | (uint32_t)b[off + 3];
}

static inline void wp_usbip_p32(uint8_t *b, size_t off, uint32_t v) {
    b[off]     = (uint8_t)((v >> 24) & 0xFFu);
    b[off + 1] = (uint8_t)((v >> 16) & 0xFFu);
    b[off + 2] = (uint8_t)((v >> 8) & 0xFFu);
    b[off + 3] = (uint8_t)(v & 0xFFu);
}

static inline uint16_t wp_usbip_u16(const uint8_t *b, size_t off) {
    return (uint16_t)(((uint16_t)b[off] << 8) | (uint16_t)b[off + 1]);
}

static inline void wp_usbip_p16(uint8_t *b, size_t off, uint16_t v) {
    b[off]     = (uint8_t)((v >> 8) & 0xFFu);
    b[off + 1] = (uint8_t)(v & 0xFFu);
}

extern const uint8_t WP_USBIP_ENGLISH_LANGS[4];

size_t wp_usbip_string_desc(const char *ascii_or_utf8, uint8_t *out, size_t cap);
int wp_usbip_errno(int win32_err);
void wp_usbip_device_info(const char *bus_id, const uint8_t dev_desc[18],
                          const uint8_t *cfg_desc, size_t cfg_len, uint32_t speed, uint8_t out[312]);
uint8_t *wp_usbip_ret(uint32_t seq, int status, uint32_t actual, const uint8_t *data, size_t len, size_t *out_len);
void wp_usbip_ret_unlink(uint32_t seq, int status, uint8_t out[48]);
uint8_t *wp_usbip_ret_iso(uint32_t seq, int status, uint32_t start_frame,
                          const uint8_t *cmd_desc, int packets, bool is_in,
                          const wp_iso_result_t *res, size_t *out_len);

bool wp_sock_read_exact(SOCKET s, uint8_t *buf, size_t len);
bool wp_sock_write_all(SOCKET s, const uint8_t *buf, size_t len);

/* USB/IP Server */
typedef struct wp_usbip_server wp_usbip_server_t;

bool wp_usbip_client_installed(void);
void wp_usbip_set_shutdown_task(bool enabled);
void wp_usbip_detach(int port);

wp_usbip_server_t *wp_usbip_server_create(void);
void wp_usbip_server_destroy(wp_usbip_server_t *srv);
int wp_usbip_server_port(const wp_usbip_server_t *srv);
void wp_usbip_stop_reconnect(wp_usbip_server_t *srv, const char *bus_id);
SOCKET wp_usbip_attach(wp_usbip_server_t *srv, const char *bus_id, const uint8_t dev_info[312],
                       HANDLE stop_event, int *out_port);

#endif /* XPODS_SERVICE_USBIP_H */
