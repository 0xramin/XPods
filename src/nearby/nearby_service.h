#ifndef XPODS_NEARBY_SERVICE_H
#define XPODS_NEARBY_SERVICE_H

#include "common/win32_sync.h"
#include "core/conn_mgr.h"
#include "nearby/proximity.h"

typedef enum wp_offer_state {
    WP_OFFER_OFFER      = 0,
    WP_OFFER_CONNECTING = 1,
    WP_OFFER_CONNECTED  = 2,
    WP_OFFER_FAILED     = 3,
    WP_OFFER_BATTERY    = 4
} wp_offer_state_t;

typedef struct wp_nearby_offer {
    uint64_t address;
    char name[248];
    wp_airpods_model_t model;
    wp_pod_batteries_t batteries;
    wp_offer_state_t state;
} wp_nearby_offer_t;

typedef struct wp_nearby_callbacks {
    void (*on_offers_changed)(void *ctx);
    void (*on_nearby_changed)(void *ctx);
    void (*on_case_opened)(void *ctx, uint64_t address);
    void *ctx;
} wp_nearby_callbacks_t;

typedef struct wp_nearby_service wp_nearby_service_t;

wp_nearby_service_t *wp_nearby_create(wp_conn_mgr_t *conn, const wp_nearby_callbacks_t *cbs);
void wp_nearby_start(wp_nearby_service_t *ns);
void wp_nearby_destroy(wp_nearby_service_t *ns);

bool wp_nearby_is_nearby(wp_nearby_service_t *ns, uint64_t address);
/* Caller frees *out_offers with free(). */
bool wp_nearby_get_offers(wp_nearby_service_t *ns, wp_nearby_offer_t **out_offers, size_t *out_count);

void wp_nearby_connect(wp_nearby_service_t *ns, uint64_t address);
void wp_nearby_cancel_connect(wp_nearby_service_t *ns);
void wp_nearby_dismiss(wp_nearby_service_t *ns, uint64_t address);

#endif /* XPODS_NEARBY_SERVICE_H */
