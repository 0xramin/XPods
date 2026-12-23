#ifndef XPODS_CORE_SERVICE_STATUS_H
#define XPODS_CORE_SERVICE_STATUS_H

#include "common/win32_sync.h"
#include "common/pipe_proto.h"

typedef enum wp_app_service_state {
    WP_APP_SVC_STARTING    = 0,
    WP_APP_SVC_RUNNING     = 1,
    WP_APP_SVC_NATIVE      = 2,
    WP_APP_SVC_UNSUPPORTED = 3,
    WP_APP_SVC_UPDATING    = 4,
    WP_APP_SVC_NOT_RUNNING = 5
} wp_app_service_state_t;

typedef struct wp_update_info {
    wp_update_status_t status;
    bool auto_update;
    bool checked;
    char installed[32];
    char available[32];
    char notes_url[512];
    char error[32];
} wp_update_info_t;

typedef struct wp_service_status_callbacks {
    void (*on_state_changed)(void *ctx, wp_app_service_state_t state, const char *detail);
    void (*on_update_changed)(void *ctx, const wp_update_info_t *info);
    void *ctx;
} wp_service_status_callbacks_t;

typedef struct wp_service_status wp_service_status_t;

wp_service_status_t *wp_svc_status_create(const wp_service_status_callbacks_t *cbs);
void wp_svc_status_start(wp_service_status_t *ss);
void wp_svc_status_destroy(wp_service_status_t *ss);

void wp_svc_status_retry(wp_service_status_t *ss);
void wp_svc_status_set_auto_update(wp_service_status_t *ss, bool on);
void wp_svc_status_check_update(wp_service_status_t *ss);
void wp_svc_status_update_now(wp_service_status_t *ss);
void wp_svc_status_set_hd_voice(wp_service_status_t *ss, uint64_t address, bool on);

wp_app_service_state_t wp_svc_status_get_state(wp_service_status_t *ss, char *out_detail, size_t cap);
void wp_svc_status_get_update(wp_service_status_t *ss, wp_update_info_t *out_info);

bool wp_svc_status_waits_for_restart(void);
bool wp_svc_status_hd_voice_allowed(const char *model_number);

#endif /* XPODS_CORE_SERVICE_STATUS_H */
