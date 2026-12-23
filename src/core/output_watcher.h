#ifndef XPODS_CORE_OUTPUT_WATCHER_H
#define XPODS_CORE_OUTPUT_WATCHER_H

#include "common/win32_sync.h"

typedef struct wp_conn_mgr wp_conn_mgr_t;
typedef struct wp_output_watcher wp_output_watcher_t;

wp_output_watcher_t *wp_output_watcher_create(wp_conn_mgr_t *conn);
void wp_output_watcher_destroy(wp_output_watcher_t *w);

#endif /* XPODS_CORE_OUTPUT_WATCHER_H */
