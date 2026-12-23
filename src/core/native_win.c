#include "core/native_win.h"
#include "common/log.h"
#include <avrt.h>
#include <devpkey.h>
#include <dpapi.h>
#include <wincrypt.h>

const GUID WP_GUID_RADIO_INTERFACE = {
    0x0850302Au, 0xB344u, 0x4FDAu, { 0x9Bu, 0xE9u, 0x90u, 0x57u, 0x6Bu, 0x8Du, 0x46u, 0xF0u }
};

const GUID WP_GUID_HCI_EVENT = {
    0xFC240062u, 0x1541u, 0x49BEu, { 0xB4u, 0x63u, 0x84u, 0xC4u, 0xDCu, 0xD7u, 0xBFu, 0x7Fu }
};

const wchar_t WP_AAP_SERVICE_PREFIX_W[] = L"BTHENUM\\{74EC2172-0BAD-4D01-8F77-997B2BE0722A}";

/* DEVPKEY_Device_FirstInstallDate / InstallDate / InstanceId */
static const DEVPROPKEY g_pk_first_install_date = {
    { 0x83DA6326u, 0x97A6u, 0x4088u, { 0x94u, 0x53u, 0xA1u, 0x92u, 0x3Fu, 0x57u, 0x3Bu, 0x29u } }, 101
};
static const DEVPROPKEY g_pk_install_date = {
    { 0x83DA6326u, 0x97A6u, 0x4088u, { 0x94u, 0x53u, 0xA1u, 0x92u, 0x3Fu, 0x57u, 0x3Bu, 0x29u } }, 100
};
static const DEVPROPKEY g_pk_instance_id = {
    { 0x78C34FC8u, 0x104Au, 0x4ACAu, { 0x9Eu, 0xA4u, 0x52u, 0x4Du, 0x52u, 0x99u, 0x6Eu, 0x57u } }, 256
};

/* Cached performance-core CPU set IDs (NULL when all cores have same efficiency class). */
static INIT_ONCE g_cpuset_once = INIT_ONCE_STATIC_INIT;
static ULONG *g_perf_cpu_sets = NULL;
static ULONG g_perf_cpu_set_count = 0;

static BOOL CALLBACK init_perf_cpu_sets(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;

    ULONG len = 0;
    GetSystemCpuSetInformation(NULL, 0, &len, NULL, 0);
    if (len == 0) return TRUE;

    uint8_t *buf = (uint8_t *)malloc(len);
    if (!buf) return TRUE;

    if (!GetSystemCpuSetInformation((PSYSTEM_CPU_SET_INFORMATION)buf, len, &len, NULL, 0)) {
        WP_LOG_WARN("native", "CPU sets not read: Win32 error %lu", GetLastError());
        free(buf);
        return TRUE;
    }

    ULONG *ids = NULL;
    ULONG count = 0;
    ULONG cap = 0;
    uint8_t best = 0;
    bool mixed = false;

    for (ULONG offset = 0; offset + 19 <= len;) {
        ULONG sz = 0;
        ULONG type = 0;
        ULONG id = 0;
        memcpy(&sz, buf + offset, sizeof(sz));
        if (sz == 0 || offset + sz > len) break;
        memcpy(&type, buf + offset + 4, sizeof(type));
        if (type == 0) {
            uint8_t eff = buf[offset + 18];
            memcpy(&id, buf + offset + 8, sizeof(id));
            if (count > 0 && eff != best) {
                mixed = true;
            }
            if (count == 0 || eff > best) {
                best = eff;
                count = 0;
            }
            if (eff == best) {
                if (count == cap) {
                    ULONG new_cap = cap == 0 ? 16 : cap * 2;
                    ULONG *tmp = (ULONG *)realloc(ids, (size_t)new_cap * sizeof(ULONG));
                    if (!tmp) break;
                    ids = tmp;
                    cap = new_cap;
                }
                ids[count++] = id;
            }
        }
        offset += sz;
    }
    free(buf);

    if (mixed && count > 0) {
        g_perf_cpu_sets = ids;
        g_perf_cpu_set_count = count;
        WP_LOG_INFO("native", "performance cores: %lu CPU sets of efficiency class %u",
                    count, (unsigned)best);
    } else {
        free(ids);
        WP_LOG_INFO("native", "no efficiency cores");
    }
    return TRUE;
}

static void ensure_cpu_sets(void) {
    InitOnceExecuteOnce(&g_cpuset_once, init_perf_cpu_sets, NULL, NULL);
}

void wp_native_set_speed_throttling(bool allowed) {
    PROCESS_POWER_THROTTLING_STATE state;
    memset(&state, 0, sizeof(state));
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = allowed ? 0u : PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = 0u;
    if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state))) {
        WP_LOG_WARN("native", "power throttling %s not set: Win32 error %lu",
                    allowed ? "default" : "off", GetLastError());
    }
}

void wp_native_set_perf_cores_only(bool on) {
    ensure_cpu_sets();
    if (!g_perf_cpu_sets || g_perf_cpu_set_count == 0) return;
    BOOL ok = on
        ? SetProcessDefaultCpuSets(GetCurrentProcess(), g_perf_cpu_sets, g_perf_cpu_set_count)
        : SetProcessDefaultCpuSets(GetCurrentProcess(), NULL, 0);
    if (!ok) {
        WP_LOG_WARN("native", "performance cores %s not set: Win32 error %lu",
                    on ? "only" : "default", GetLastError());
    }
}

void wp_native_make_audio_thread(void) {
    DWORD task_idx = 0;
    if (!AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx)) {
        WP_LOG_WARN("native", "MMCSS Pro Audio not set: Win32 error %lu", GetLastError());
    }
    THREAD_POWER_THROTTLING_STATE state;
    memset(&state, 0, sizeof(state));
    state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = 0u;
    if (!SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &state, sizeof(state))) {
        WP_LOG_WARN("native", "thread power throttling not disabled: Win32 error %lu", GetLastError());
    }
    ensure_cpu_sets();
    if (g_perf_cpu_sets && g_perf_cpu_set_count > 0) {
        if (!SetThreadSelectedCpuSets(GetCurrentThread(), g_perf_cpu_sets, g_perf_cpu_set_count)) {
            WP_LOG_WARN("native", "thread CPU sets not set: Win32 error %lu", GetLastError());
        }
    }
}

HCMNOTIFICATION wp_native_register_interface_notify(const GUID *iface_class, void *ctx,
                                                    PCM_NOTIFY_CALLBACK cb) {
    CM_NOTIFY_FILTER filter;
    memset(&filter, 0, sizeof(filter));
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
    filter.u.DeviceInterface.ClassGuid = *iface_class;
    HCMNOTIFICATION notify = NULL;
    return CM_Register_Notification(&filter, ctx, cb, &notify) == CR_SUCCESS ? notify : NULL;
}

HCMNOTIFICATION wp_native_register_handle_notify(const wchar_t *path, void *ctx,
                                                 PCM_NOTIFY_CALLBACK cb) {
    HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    CM_NOTIFY_FILTER filter;
    memset(&filter, 0, sizeof(filter));
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE;
    filter.u.DeviceHandle.hTarget = h;
    HCMNOTIFICATION notify = NULL;
    CONFIGRET cr = CM_Register_Notification(&filter, ctx, cb, &notify);
    CloseHandle(h);
    return cr == CR_SUCCESS ? notify : NULL;
}

HCMNOTIFICATION wp_native_register_device_instance_notify(void *ctx, PCM_NOTIFY_CALLBACK cb) {
    CM_NOTIFY_FILTER filter;
    memset(&filter, 0, sizeof(filter));
    filter.cbSize = sizeof(filter);
    filter.Flags = CM_NOTIFY_FILTER_FLAG_ALL_DEVICE_INSTANCES;
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINSTANCE;
    HCMNOTIFICATION notify = NULL;
    return CM_Register_Notification(&filter, ctx, cb, &notify) == CR_SUCCESS ? notify : NULL;
}

void wp_native_unregister_notify(HCMNOTIFICATION notify) {
    if (notify) {
        CM_Unregister_Notification(notify);
    }
}

void wp_native_free_wstr_list(wchar_t **list, size_t count) {
    if (!list) return;
    for (size_t i = 0; i < count; i++) {
        free(list[i]);
    }
    free(list);
}

static bool split_multi_sz_prefix(const wchar_t *buf, const wchar_t *prefix,
                                  wchar_t ***out_list, size_t *out_count) {
    *out_list = NULL;
    *out_count = 0;
    size_t prefix_len = prefix ? wcslen(prefix) : 0;

    wchar_t **list = NULL;
    size_t count = 0;
    size_t cap = 0;

    const wchar_t *p = buf;
    while (*p != L'\0') {
        size_t len = wcslen(p);
        if (prefix_len == 0 || _wcsnicmp(p, prefix, prefix_len) == 0) {
            if (count == cap) {
                size_t new_cap = cap == 0 ? 8 : cap * 2;
                wchar_t **tmp = (wchar_t **)realloc(list, new_cap * sizeof(wchar_t *));
                if (!tmp) {
                    wp_native_free_wstr_list(list, count);
                    return false;
                }
                list = tmp;
                cap = new_cap;
            }
            list[count] = wp_wcsdup(p);
            if (!list[count]) {
                wp_native_free_wstr_list(list, count);
                return false;
            }
            count++;
        }
        p += len + 1;
    }

    *out_list = list;
    *out_count = count;
    return true;
}

bool wp_native_get_interfaces(const GUID *iface_class, wchar_t ***out_list, size_t *out_count) {
    *out_list = NULL;
    *out_count = 0;
    for (int attempt = 0; attempt < 4; attempt++) {
        ULONG len = 0;
        GUID cls = *iface_class;
        if (CM_Get_Device_Interface_List_SizeW(&len, &cls, NULL, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || len <= 1) {
            return true;
        }
        wchar_t *buf = (wchar_t *)calloc((size_t)len, sizeof(wchar_t));
        if (!buf) return false;
        CONFIGRET cr = CM_Get_Device_Interface_ListW(&cls, NULL, buf, len, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (cr == CR_BUFFER_SMALL) {
            free(buf);
            continue;
        }
        if (cr != CR_SUCCESS) {
            free(buf);
            return true;
        }
        bool ok = split_multi_sz_prefix(buf, NULL, out_list, out_count);
        free(buf);
        return ok;
    }
    return true;
}

static bool get_device_ids_with_flags(const wchar_t *prefix, ULONG flags,
                                      wchar_t ***out_list, size_t *out_count) {
    *out_list = NULL;
    *out_count = 0;
    for (int attempt = 0; attempt < 4; attempt++) {
        ULONG len = 0;
        if (CM_Get_Device_ID_List_SizeW(&len, L"BTHENUM", flags) != CR_SUCCESS || len <= 1) {
            return true;
        }
        wchar_t *buf = (wchar_t *)calloc((size_t)len, sizeof(wchar_t));
        if (!buf) return false;
        CONFIGRET cr = CM_Get_Device_ID_ListW(L"BTHENUM", buf, len, flags);
        if (cr == CR_BUFFER_SMALL) {
            free(buf);
            continue;
        }
        if (cr != CR_SUCCESS) {
            free(buf);
            return true;
        }
        bool ok = split_multi_sz_prefix(buf, prefix, out_list, out_count);
        free(buf);
        return ok;
    }
    return true;
}

bool wp_native_get_present_device_ids(const wchar_t *prefix, wchar_t ***out_list, size_t *out_count) {
    return get_device_ids_with_flags(prefix, CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT,
                                     out_list, out_count);
}

static bool read_filetime_prop(DEVINST dev_inst, const DEVPROPKEY *key, uint64_t *out_ft) {
    DEVPROPTYPE type = 0;
    uint64_t val = 0;
    ULONG sz = sizeof(val);
    if (CM_Get_DevNode_PropertyW(dev_inst, key, &type, (PBYTE)&val, &sz, 0) == CR_SUCCESS
        && type == DEVPROP_TYPE_FILETIME && sz == sizeof(val)) {
        *out_ft = val;
        return true;
    }
    return false;
}

static bool is_connected_through_radio(const wchar_t *radio_path, uint64_t address) {
    HANDLE radio = CreateFileW(radio_path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
    if (radio == INVALID_HANDLE_VALUE) return false;
    BLUETOOTH_DEVICE_INFO info;
    memset(&info, 0, sizeof(info));
    info.dwSize = sizeof(info);
    info.Address.ullLong = address;
    bool ok = (BluetoothGetDeviceInfo(radio, &info) == ERROR_SUCCESS) && info.fConnected != 0;
    CloseHandle(radio);
    return ok;
}

static bool get_interface_devnode(const wchar_t *path, DEVINST *out_inst) {
    wchar_t id[MAX_DEVICE_ID_LEN + 1];
    memset(id, 0, sizeof(id));
    DEVPROPTYPE type = 0;
    ULONG sz = sizeof(id);
    if (CM_Get_Device_Interface_PropertyW(path, &g_pk_instance_id, &type, (PBYTE)id, &sz, 0) != CR_SUCCESS
        || type != DEVPROP_TYPE_STRING) {
        return false;
    }
    return CM_Locate_DevNodeW(out_inst, id, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS;
}

static bool get_connected_entry(uint64_t address, const DEVINST *entries, size_t count, DEVINST *out) {
    wchar_t **radios = NULL;
    size_t radio_count = 0;
    if (!wp_native_get_interfaces(&WP_GUID_RADIO_INTERFACE, &radios, &radio_count)) return false;

    bool found = false;
    for (size_t i = 0; i < radio_count && !found; i++) {
        DEVINST radio_node = 0;
        if (!is_connected_through_radio(radios[i], address)) continue;
        if (!get_interface_devnode(radios[i], &radio_node)) continue;
        for (size_t j = 0; j < count; j++) {
            DEVINST bus = 0, parent = 0;
            if (CM_Get_Parent(&bus, entries[j], 0) == CR_SUCCESS
                && CM_Get_Parent(&parent, bus, 0) == CR_SUCCESS
                && parent == radio_node) {
                *out = entries[j];
                found = true;
                break;
            }
        }
    }
    wp_native_free_wstr_list(radios, radio_count);
    return found;
}

bool wp_native_get_device_install_date(uint64_t address, uint64_t *out_filetime_utc) {
    *out_filetime_utc = 0;
    wchar_t prefix[64];
    swprintf(prefix, WP_ARRAY_LEN(prefix), L"BTHENUM\\DEV_%012llX\\", (unsigned long long)(address & 0xFFFFFFFFFFFFULL));

    wchar_t **ids = NULL;
    size_t id_count = 0;
    if (!wp_native_get_present_device_ids(prefix, &ids, &id_count) || id_count == 0) {
        wp_native_free_wstr_list(ids, id_count);
        return false;
    }

    DEVINST *nodes = (DEVINST *)calloc(id_count, sizeof(DEVINST));
    size_t node_count = 0;
    if (nodes) {
        for (size_t i = 0; i < id_count; i++) {
            DEVINST inst = 0;
            if (CM_Locate_DevNodeW(&inst, ids[i], CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
                nodes[node_count++] = inst;
            }
        }
    }
    wp_native_free_wstr_list(ids, id_count);

    bool ok = false;
    if (node_count > 0) {
        DEVINST entry = nodes[0];
        bool have_entry = true;
        if (node_count > 1) {
            have_entry = get_connected_entry(address, nodes, node_count, &entry);
        }
        if (have_entry) {
            ok = read_filetime_prop(entry, &g_pk_first_install_date, out_filetime_utc)
              || read_filetime_prop(entry, &g_pk_install_date, out_filetime_utc);
        }
    }
    free(nodes);
    return ok;
}

bool wp_native_has_device_entry_dated(uint64_t address, uint64_t filetime_utc) {
    wchar_t prefix[64];
    swprintf(prefix, WP_ARRAY_LEN(prefix), L"BTHENUM\\DEV_%012llX\\", (unsigned long long)(address & 0xFFFFFFFFFFFFULL));

    wchar_t **ids = NULL;
    size_t id_count = 0;
    if (!get_device_ids_with_flags(prefix, CM_GETIDLIST_FILTER_ENUMERATOR, &ids, &id_count)) {
        return false;
    }
    bool found = false;
    for (size_t i = 0; i < id_count; i++) {
        DEVINST inst = 0;
        uint64_t ft = 0;
        if (CM_Locate_DevNodeW(&inst, ids[i], CM_LOCATE_DEVNODE_PHANTOM) == CR_SUCCESS) {
            if ((read_filetime_prop(inst, &g_pk_first_install_date, &ft)
                 || read_filetime_prop(inst, &g_pk_install_date, &ft))
                && ft == filetime_utc) {
                found = true;
                break;
            }
        }
    }
    wp_native_free_wstr_list(ids, id_count);
    return found;
}

bool wp_native_find_paired_device(uint64_t address, HANDLE *out_radio,
                                  BLUETOOTH_DEVICE_INFO *out_info) {
    if (out_radio) *out_radio = NULL;
    if (out_info) memset(out_info, 0, sizeof(*out_info));

    BLUETOOTH_FIND_RADIO_PARAMS params;
    memset(&params, 0, sizeof(params));
    params.dwSize = sizeof(params);

    HANDLE radio = NULL;
    HBLUETOOTH_RADIO_FIND find = BluetoothFindFirstRadio(&params, &radio);
    if (!find) return false;

    bool found = false;
    while (true) {
        BLUETOOTH_DEVICE_INFO info;
        memset(&info, 0, sizeof(info));
        info.dwSize = sizeof(info);
        info.Address.ullLong = address;
        if (BluetoothGetDeviceInfo(radio, &info) == ERROR_SUCCESS) {
            if (out_radio) *out_radio = radio;
            else CloseHandle(radio);
            if (out_info) *out_info = info;
            found = true;
            break;
        }
        CloseHandle(radio);
        if (!BluetoothFindNextRadio(find, &radio)) break;
    }
    BluetoothFindRadioClose(find);
    return found;
}

bool wp_native_dpapi(const uint8_t *in_data, size_t in_len, bool protect,
                     uint8_t **out_data, size_t *out_len) {
    *out_data = NULL;
    *out_len = 0;

    DATA_BLOB in_blob;
    in_blob.cbData = (DWORD)in_len;
    in_blob.pbData = (BYTE *)(uintptr_t)in_data;
    DATA_BLOB out_blob;
    memset(&out_blob, 0, sizeof(out_blob));

    BOOL ok = protect
        ? CryptProtectData(&in_blob, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out_blob)
        : CryptUnprotectData(&in_blob, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out_blob);
    if (!ok) return false;

    uint8_t *copy = NULL;
    if (out_blob.cbData > 0) {
        copy = (uint8_t *)malloc(out_blob.cbData);
        if (!copy) {
            SecureZeroMemory(out_blob.pbData, out_blob.cbData);
            LocalFree(out_blob.pbData);
            return false;
        }
        memcpy(copy, out_blob.pbData, out_blob.cbData);
    }
    SecureZeroMemory(out_blob.pbData, out_blob.cbData);
    LocalFree(out_blob.pbData);

    *out_data = copy;
    *out_len = out_blob.cbData;
    return true;
}
