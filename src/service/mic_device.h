#ifndef XPODS_SERVICE_MIC_DEVICE_H
#define XPODS_SERVICE_MIC_DEVICE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "common/win32_sync.h"

#define WP_MIC_VID 0x1209u
#define WP_MIC_PID 0x0001u

typedef struct wp_mic_device wp_mic_device_t;
typedef void (*wp_mic_capture_cb)(void *ctx, wp_mic_device_t *mic, bool capturing);

void wp_mic_serial_of(uint64_t address, char out[32]);
void wp_mic_forget_devnodes(const char *serial);
void wp_mic_forget_all_devnodes(void);

wp_mic_device_t *wp_mic_create(uint64_t address, const char *name_utf8, bool hd,
                               wp_mic_capture_cb on_capture, void *ctx);
void wp_mic_destroy(wp_mic_device_t *m);

uint64_t wp_mic_address(const wp_mic_device_t *m);
const char *wp_mic_name(const wp_mic_device_t *m);
bool wp_mic_is_hd(const wp_mic_device_t *m);
const char *wp_mic_product(const wp_mic_device_t *m);
const char *wp_mic_serial(const wp_mic_device_t *m);
bool wp_mic_is_capturing(const wp_mic_device_t *m);

void wp_mic_device_info(const wp_mic_device_t *m, const char *bus_id, uint8_t out[312]);
void wp_mic_push(wp_mic_device_t *m, int64_t pos, const uint8_t *pcm, size_t len);
void wp_mic_serve(wp_mic_device_t *m, SOCKET client);

#endif /* XPODS_SERVICE_MIC_DEVICE_H */
