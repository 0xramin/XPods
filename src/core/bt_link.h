#ifndef XPODS_CORE_BT_LINK_H
#define XPODS_CORE_BT_LINK_H

#include "common/win32_sync.h"

typedef struct wp_link_device {
    uint64_t address;
    char name[248];
    bool up;
    uint16_t product_id;
} wp_link_device_t;

typedef struct wp_bt_link_callbacks {
    void (*on_link_changed)(void *ctx, uint64_t address, bool up);
    void (*on_devices_changed)(void *ctx);
    void *ctx;
} wp_bt_link_callbacks_t;

typedef struct wp_bt_link wp_bt_link_t;

wp_bt_link_t *wp_bt_link_create(const wp_bt_link_callbacks_t *cbs);
void wp_bt_link_start(wp_bt_link_t *link);
void wp_bt_link_destroy(wp_bt_link_t *link);

bool wp_bt_link_is_up(wp_bt_link_t *link, uint64_t address);
bool wp_bt_link_is_listed(wp_bt_link_t *link, uint64_t address);
uint64_t wp_bt_link_first_up(wp_bt_link_t *link);
void wp_bt_link_recheck(wp_bt_link_t *link, uint64_t address);
uint16_t wp_bt_link_product_id(wp_bt_link_t *link, uint64_t address);

/* Caller frees *out_list with free(). */
bool wp_bt_link_snapshot(wp_bt_link_t *link, wp_link_device_t **out_list, size_t *out_count);

#endif /* XPODS_CORE_BT_LINK_H */
