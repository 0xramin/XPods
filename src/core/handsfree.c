#include "core/handsfree.h"
#include "core/native_win.h"

const GUID WP_GUID_HFP_SERVICE = {
    0x0000111Eu, 0x0000u, 0x1000u, { 0x80u, 0x00u, 0x00u, 0x80u, 0x5Fu, 0x9Bu, 0x34u, 0xFBu }
};

static bool try_is_enabled(HANDLE radio, const BLUETOOTH_DEVICE_INFO *dev,
                           bool *out_enabled, uint32_t *out_err) {
    *out_enabled = false;
    DWORD count = 0;
    DWORD res = BluetoothEnumerateInstalledServices(radio, (BLUETOOTH_DEVICE_INFO *)(uintptr_t)dev, &count, NULL);
    *out_err = (uint32_t)res;
    if (res == ERROR_NOT_FOUND) return true;
    if (res != ERROR_SUCCESS && res != ERROR_MORE_DATA) return false;
    if (count == 0) return res == ERROR_SUCCESS;

    for (int attempt = 0; attempt < 3; attempt++) {
        GUID *services = (GUID *)calloc(count, sizeof(GUID));
        if (!services) {
            *out_err = ERROR_OUTOFMEMORY;
            return false;
        }
        DWORD cap = count;
        res = BluetoothEnumerateInstalledServices(radio, (BLUETOOTH_DEVICE_INFO *)(uintptr_t)dev, &cap, services);
        *out_err = (uint32_t)res;
        if (res == ERROR_NOT_FOUND) {
            free(services);
            return true;
        }
        if (res == ERROR_MORE_DATA) {
            free(services);
            count = (cap > count) ? cap : (count + 1);
            continue;
        }
        if (res != ERROR_SUCCESS) {
            free(services);
            return false;
        }
        DWORD n = cap < count ? cap : count;
        for (DWORD i = 0; i < n; i++) {
            if (IsEqualGUID(&services[i], &WP_GUID_HFP_SERVICE)) {
                *out_enabled = true;
                break;
            }
        }
        free(services);
        return true;
    }
    return false;
}

bool wp_handsfree_is_enabled(uint64_t address) {
    HANDLE radio = NULL;
    BLUETOOTH_DEVICE_INFO dev;
    if (!wp_native_find_paired_device(address, &radio, &dev)) {
        return false;
    }
    bool enabled = false;
    uint32_t err = 0;
    bool ok = try_is_enabled(radio, &dev, &enabled, &err);
    CloseHandle(radio);
    return ok && enabled;
}

uint32_t wp_handsfree_set_enabled(uint64_t address, bool enabled,
                                  void (*changing)(void *ctx), void *ctx) {
    HANDLE radio = NULL;
    BLUETOOTH_DEVICE_INFO dev;
    if (!wp_native_find_paired_device(address, &radio, &dev)) {
        return ERROR_NOT_FOUND;
    }

    uint32_t ret = ERROR_SUCCESS;
    bool cur = false;
    uint32_t qerr = 0;
    if (try_is_enabled(radio, &dev, &cur, &qerr) && cur == enabled) {
        CloseHandle(radio);
        return ERROR_SUCCESS;
    }
    if (changing) changing(ctx);

    DWORD res = BluetoothSetServiceState(radio, &dev, &WP_GUID_HFP_SERVICE,
                                         enabled ? BLUETOOTH_SERVICE_ENABLE : BLUETOOTH_SERVICE_DISABLE);
    if (res == ERROR_SUCCESS || res == (DWORD)E_INVALIDARG) {
        ret = ERROR_SUCCESS;
    } else if (res == ERROR_INVALID_PARAMETER && try_is_enabled(radio, &dev, &cur, &qerr) && cur == enabled) {
        ret = ERROR_SUCCESS;
    } else if (!enabled && try_is_enabled(radio, &dev, &cur, &qerr) && !cur) {
        ret = ERROR_SUCCESS;
    } else {
        ret = (uint32_t)res;
    }
    CloseHandle(radio);
    return ret;
}
