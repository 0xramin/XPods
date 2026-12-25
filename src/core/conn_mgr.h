#ifndef XPODS_CORE_CONN_MGR_H
#define XPODS_CORE_CONN_MGR_H

#include "common/win32_sync.h"
#include "core/aap_session.h"

typedef enum wp_idle_reason {
    WP_IDLE_NONE              = 0,
    WP_IDLE_USER_DISCONNECTED = 1,
    WP_IDLE_ATTACH_GAVE_UP    = 2
} wp_idle_reason_t;

typedef struct wp_known_device {
    uint64_t address;
    char name[248];
    bool has_model_number;
    char model_number[32];
    bool link_up;
    bool has_keys;
    bool attached;
    uint32_t capabilities;
    wp_idle_reason_t idle;
    wp_stem_modes_t stem_modes;
} wp_known_device_t;

typedef struct wp_conn_listener {
    void (*on_attached)(void *ctx, wp_aap_session_t *session);
    void (*on_detached)(void *ctx, uint64_t address);
    void (*on_link_changed)(void *ctx, uint64_t address, bool up);
    void (*on_devices_changed)(void *ctx);
    void (*on_handsfree_failed)(void *ctx, uint64_t address, uint32_t win32_err);
    void (*on_handsfree_changing)(void *ctx, uint64_t address, bool changing);
    void (*on_hd_voice_changed)(void *ctx, uint64_t address, bool on);
    void *ctx;
} wp_conn_listener_t;

typedef struct wp_conn_mgr wp_conn_mgr_t;

wp_conn_mgr_t *wp_conn_mgr_create(wp_settings_t *settings);
void wp_conn_mgr_start(wp_conn_mgr_t *cm);
void wp_conn_mgr_cancel_waits(wp_conn_mgr_t *cm);
void wp_conn_mgr_destroy(wp_conn_mgr_t *cm);

bool wp_conn_mgr_add_listener(wp_conn_mgr_t *cm, const wp_conn_listener_t *listener);
void wp_conn_mgr_remove_listener(wp_conn_mgr_t *cm, void *ctx);

wp_settings_t *wp_conn_mgr_get_settings(wp_conn_mgr_t *cm);

/* Caller frees *out_list with free(). */
bool wp_conn_mgr_get_devices(wp_conn_mgr_t *cm, wp_known_device_t **out_list, size_t *out_count);

uint64_t wp_conn_mgr_get_session_address(wp_conn_mgr_t *cm);
uint64_t wp_conn_mgr_get_shown_session_address(wp_conn_mgr_t *cm);
/* Returns a refcounted session pointer; caller must call wp_aap_session_release(). */
wp_aap_session_t *wp_conn_mgr_acquire_session(wp_conn_mgr_t *cm);
bool wp_conn_mgr_get_shown_state(wp_conn_mgr_t *cm, uint64_t *out_addr, wp_device_state_t *out_state);

bool wp_conn_mgr_connect(wp_conn_mgr_t *cm, uint64_t address);
void wp_conn_mgr_follow_default_output(wp_conn_mgr_t *cm, uint64_t address);
bool wp_conn_mgr_disconnect(wp_conn_mgr_t *cm);
void wp_conn_mgr_wait_disconnect_finished(wp_conn_mgr_t *cm, uint64_t address, uint32_t timeout_ms);

uint32_t wp_conn_mgr_set_host_settings(wp_conn_mgr_t *cm, uint64_t address, const wp_host_settings_t *hs);
bool wp_conn_mgr_hd_voice_on(wp_conn_mgr_t *cm, uint64_t address, const wp_host_settings_t *hs);
void wp_conn_mgr_on_case_opened(wp_conn_mgr_t *cm, uint64_t address);
bool wp_conn_mgr_is_retrying(wp_conn_mgr_t *cm, uint64_t address);

#endif /* XPODS_CORE_CONN_MGR_H */
