#ifndef XPODS_UI_TRAY_APP_H
#define XPODS_UI_TRAY_APP_H

#include "common/win32_sync.h"

typedef struct wp_tray_app wp_tray_app_t;

wp_tray_app_t *wp_tray_app_create(HINSTANCE hinst, bool start_hidden);
int wp_tray_app_run(wp_tray_app_t *app, HANDLE activate_event);
void wp_tray_app_destroy(wp_tray_app_t *app);

#endif /* XPODS_UI_TRAY_APP_H */
