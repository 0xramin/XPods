#ifndef XPODS_SERVICE_BT_REGISTRY_H
#define XPODS_SERVICE_BT_REGISTRY_H

#include <stdint.h>
#include <stdbool.h>

typedef struct wp_bt_services {
    bool aap;
    uint8_t hands_free_channel;
} wp_bt_services_t;

/* Returns 1 if enabled, 0 if disabled, -1 if unknown/unreadable. */
int wp_bt_registry_hands_free_enabled(uint64_t radio, uint64_t device);

/* Parses Windows' cached SDP records for AAP (L2CAP PSM 0x1001) and HFP RFCOMM channel. */
wp_bt_services_t wp_bt_registry_read_services(uint64_t device);

#endif /* XPODS_SERVICE_BT_REGISTRY_H */
