#ifndef XPODS_CORE_NATIVE_WIN_H
#define XPODS_CORE_NATIVE_WIN_H

#include "common/win32_sync.h"
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4201)
#endif
#include <bluetoothapis.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <cfgmgr32.h>

extern const GUID WP_GUID_RADIO_INTERFACE;
extern const GUID WP_GUID_HCI_EVENT;
extern const wchar_t WP_AAP_SERVICE_PREFIX_W[];

/* Power throttling & P-core scheduling. */
void wp_native_set_speed_throttling(bool allowed);
void wp_native_set_perf_cores_only(bool on);
void wp_native_make_audio_thread(void);

/* CfgMgr32 helpers. */
HCMNOTIFICATION wp_native_register_interface_notify(const GUID *iface_class, void *ctx,
                                                    PCM_NOTIFY_CALLBACK cb);
HCMNOTIFICATION wp_native_register_handle_notify(const wchar_t *path, void *ctx,
                                                 PCM_NOTIFY_CALLBACK cb);
HCMNOTIFICATION wp_native_register_device_instance_notify(void *ctx, PCM_NOTIFY_CALLBACK cb);
void wp_native_unregister_notify(HCMNOTIFICATION notify);

bool wp_native_get_interfaces(const GUID *iface_class, wchar_t ***out_list, size_t *out_count);
bool wp_native_get_present_device_ids(const wchar_t *prefix, wchar_t ***out_list, size_t *out_count);
void wp_native_free_wstr_list(wchar_t **list, size_t count);

/* Pairing install dates (UTC FILETIME as uint64_t). */
bool wp_native_get_device_install_date(uint64_t address, uint64_t *out_filetime_utc);
bool wp_native_has_device_entry_dated(uint64_t address, uint64_t filetime_utc);

/* BluetoothApis helpers. */
bool wp_native_find_paired_device(uint64_t address, HANDLE *out_radio,
                                  BLUETOOTH_DEVICE_INFO *out_info);

/* DPAPI (CurrentUser, CRYPTPROTECT_UI_FORBIDDEN). Caller frees *out with free(). */
bool wp_native_dpapi(const uint8_t *in_data, size_t in_len, bool protect,
                     uint8_t **out_data, size_t *out_len);

#endif /* XPODS_CORE_NATIVE_WIN_H */
