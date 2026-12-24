#ifndef XPODS_SERVICE_WINUSB_IO_H
#define XPODS_SERVICE_WINUSB_IO_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "common/win32_sync.h"
#include "service/hci_proxy.h"

#define WP_WINUSB_ERR_ABORTED   995
#define WP_WINUSB_SERIAL_INDEX  0xE0u
#define WP_WINUSB_MAX_IFACES    16
#define WP_WINUSB_MAX_PIPES     32

typedef struct wp_urb {
    uint32_t seq;
    uint8_t pipe;
    bool is_in;
    uint32_t length;
    uint8_t *data;
    size_t data_len;
    volatile LONG cancelled;
    volatile LONG running;
    bool completed;
    SRWLOCK lock;

    /* Isochronous only */
    uint8_t *iso_desc;
    int packets;
    uint32_t start_frame;
    OVERLAPPED *ov;

    bool held;
    bool is_internal;
    volatile LONG refcount;
    wp_hci_fragment_t *frags;
    size_t frag_count;
} wp_urb_t;

typedef struct wp_iso_result {
    uint8_t *data;
    size_t data_len;
    int *offsets;
    int *actual;
    int *status;
    int count;
} wp_iso_result_t;

void wp_iso_result_free(wp_iso_result_t *r);
wp_urb_t *wp_urb_alloc(void);
void wp_urb_add_ref(wp_urb_t *u);
void wp_urb_free(wp_urb_t *u);

typedef struct wp_winusb_dev wp_winusb_dev_t;

wp_winusb_dev_t *wp_winusb_open(const wchar_t *path, bool is_function, const char *serial, DWORD *out_err);
void wp_winusb_close(wp_winusb_dev_t *dev);

HANDLE wp_winusb_file_handle(wp_winusb_dev_t *dev);
const uint8_t *wp_winusb_device_desc(const wp_winusb_dev_t *dev);
const uint8_t *wp_winusb_config_desc(const wp_winusb_dev_t *dev, size_t *out_len);
size_t wp_winusb_iface_count(const wp_winusb_dev_t *dev);
void *wp_winusb_iface_handle(const wp_winusb_dev_t *dev, size_t index);
bool wp_winusb_is_function(const wp_winusb_dev_t *dev);
const char *wp_winusb_serial(const wp_winusb_dev_t *dev);
uint32_t wp_winusb_speed(const wp_winusb_dev_t *dev);

bool wp_winusb_is_device_lost(int win32_err);
void wp_winusb_map_pipes(wp_winusb_dev_t *dev);
bool wp_winusb_pipe_iface(wp_winusb_dev_t *dev, uint8_t pipe, void **out_iface);
void wp_winusb_iso_pipes(wp_winusb_dev_t *dev, int iface_index, uint8_t *out_in, uint8_t *out_out);
int wp_winusb_max_bytes_per_interval(void *iface, uint8_t pipe);

int wp_winusb_control(wp_winusb_dev_t *dev, uint64_t setup, uint8_t *buf, uint32_t len, uint32_t *out_got);
int wp_winusb_read(void *iface, uint8_t pipe, uint8_t *buf, uint32_t len, uint32_t *out_got);
int wp_winusb_write(void *iface, uint8_t pipe, const uint8_t *buf, uint32_t len, uint32_t *out_got);
void wp_winusb_abort(void *iface, uint8_t pipe);
void wp_winusb_reset(void *iface, uint8_t pipe);
int wp_winusb_set_alternate(wp_winusb_dev_t *dev, int iface_index, uint8_t alt);

/* Isochronous pipe */
typedef struct wp_iso_pipe wp_iso_pipe_t;
typedef void (*wp_iso_done_cb)(void *ctx, wp_urb_t *u, int status, wp_iso_result_t *res);

wp_iso_pipe_t *wp_iso_open(wp_winusb_dev_t *dev, void *iface, uint8_t pipe,
                           wp_iso_done_cb done, void *ctx, bool continuous_out, DWORD *out_err);
void wp_iso_close(wp_iso_pipe_t *ip);
void *wp_iso_iface(const wp_iso_pipe_t *ip);
int wp_iso_submit(wp_iso_pipe_t *ip, wp_urb_t *u);
void wp_iso_cancel(wp_iso_pipe_t *ip, wp_urb_t *u);

int64_t wp_iso_now_frame(void);
void wp_iso_out_result(const wp_urb_t *u, wp_iso_result_t *out);

#endif /* XPODS_SERVICE_WINUSB_IO_H */
