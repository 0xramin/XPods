#ifndef XPODS_SERVICE_UPDATER_H
#define XPODS_SERVICE_UPDATER_H

#include <stdint.h>
#include <stdbool.h>
#include "common/pipe_proto.h"

#define WP_SVC_STATE_KEY_W L"SOFTWARE\\XPods\\Service"

typedef struct wp_updater wp_updater_t;

typedef struct wp_updater_state {
    wp_update_status_t status;
    bool auto_update;
    bool checked;
    char current[32];
    char available[32];
    char notes_url[512];
    char error[16];
} wp_updater_state_t;

typedef void (*wp_updater_changed_cb)(void *ctx);
typedef void (*wp_updater_failed_cb)(void *ctx);

const char *wp_updater_current_version(void);
bool wp_updater_get_auto(void);
void wp_updater_set_auto_reg(bool on);

void wp_updater_protect_data_folder(void);
void wp_updater_relaunch_app(void);
bool wp_updater_install_staged_at_start(wp_updater_failed_cb failed, void *ctx);

wp_updater_t *wp_updater_create(wp_updater_changed_cb changed, void *ctx);
void wp_updater_destroy(wp_updater_t *u);

void wp_updater_get_state(wp_updater_t *u, wp_updater_state_t *out);
void wp_updater_set_auto(wp_updater_t *u, bool on);
void wp_updater_check_now(wp_updater_t *u);
void wp_updater_update_now(wp_updater_t *u);
void wp_updater_app_started(wp_updater_t *u);

#endif /* XPODS_SERVICE_UPDATER_H */
