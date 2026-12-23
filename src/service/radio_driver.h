#ifndef XPODS_SERVICE_RADIO_DRIVER_H
#define XPODS_SERVICE_RADIO_DRIVER_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "common/win32_sync.h"

#define WP_RADIO_NOT_USB    "not-usb"
#define WP_RADIO_NO_ADAPTER "none"
#define WP_RADIO_ID_CAP     260

typedef struct wp_str_list {
    wchar_t **items;
    size_t count;
    size_t cap;
} wp_str_list_t;

void wp_str_list_free(wp_str_list_t *list);

bool wp_radio_get_stored_instance(wchar_t out[WP_RADIO_ID_CAP]);
void wp_radio_set_stored_instance(const wchar_t *instance_id);
void wp_radio_get_bound_instances(wp_str_list_t *out);
void wp_radio_remember_bound(const wchar_t *instance_id);

bool wp_radio_bound_to_winusb(const wchar_t *instance_id);
bool wp_radio_is_function(const wchar_t *instance_id);
void wp_radio_device_path(const wchar_t *instance_id, wchar_t out[512]);
bool wp_radio_is_present(const wchar_t *instance_id);
bool wp_radio_is_disabled(const wchar_t *instance_id);
bool wp_radio_is_on_winusb(const wchar_t *instance_id);
bool wp_radio_needs_restart(const wchar_t *instance_id);
void wp_radio_describe_state(const wchar_t *instance_id, char *out, size_t cap);

bool wp_radio_find(wchar_t out[WP_RADIO_ID_CAP], const char **out_reason);
bool wp_radio_cycle_port(const wchar_t *instance_id);
int  wp_radio_forget_hidden_subtree(const wchar_t *instance_id, bool include_root, bool audio_only);
int  wp_radio_carry_le_device_ids(void);
int  wp_radio_forget_twins_of_removed(const wchar_t *removed_id);
void wp_radio_other_instances(const wchar_t *instance_id, wp_str_list_t *out);
uint32_t wp_radio_virtual_adapter_problem(const wchar_t *instance_id, const char *serial);

bool wp_radio_bind_winusb(const wchar_t *instance_id, bool *out_reboot, DWORD *out_err);
bool wp_radio_restore_native(const wchar_t *instance_id, bool *out_reboot, DWORD *out_err);
bool wp_radio_mark_for_reinstall(const wchar_t *instance_id);

typedef struct wp_cm_watch wp_cm_watch_t;
typedef void (*wp_radio_removed_cb)(void *ctx, const wchar_t *instance_id);
typedef void (*wp_radio_handle_remove_cb)(void *ctx);

wp_cm_watch_t *wp_radio_watch_removed_bt(wp_radio_removed_cb cb, void *ctx);
wp_cm_watch_t *wp_radio_watch_handle_removal(HANDLE file_handle, wp_radio_handle_remove_cb cb, void *ctx);
void wp_radio_unwatch(wp_cm_watch_t *watch);

#endif /* XPODS_SERVICE_RADIO_DRIVER_H */
