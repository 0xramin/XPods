#include "common/win32_sync.h"
#include "common/log.h"
#include "service/bt_registry.h"

#define BT_DEVICES_KEY_W    L"SYSTEM\\CurrentControlSet\\Services\\BTHPORT\\Parameters\\Devices"
#define BT_HFP_SERVICE_W    L"{0000111e-0000-1000-8000-00805f9b34fb}"
#define BT_UUID_HFP         0x111Eu
#define BT_UUID_L2CAP       0x0100u
#define BT_UUID_RFCOMM      0x0003u
#define BT_PSM_AAP          0x1001u

static uint16_t read_u16_be(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_u32_be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24)
         | ((uint32_t)p[1] << 16)
         | ((uint32_t)p[2] << 8)
         | (uint32_t)p[3];
}

typedef struct sdp_slice {
    const uint8_t *ptr;
    size_t len;
} sdp_slice_t;

static bool sdp_try_element(sdp_slice_t *data, uint8_t *out_type, sdp_slice_t *out_content) {
    *out_type = 0;
    out_content->ptr = NULL;
    out_content->len = 0;
    if (data->len < 1) return false;

    uint8_t header = data->ptr[0];
    uint8_t type = (uint8_t)(header >> 3);
    int index = header & 7;
    size_t at = 1;
    uint64_t size = 0;

    if (index < 5) {
        size = (type == 0) ? 0u : (1ULL << index);
    } else {
        size_t width = (size_t)(1u << (index - 5));
        if (data->len < 1u + width) return false;
        if (width == 1) size = data->ptr[1];
        else if (width == 2) size = read_u16_be(data->ptr + 1);
        else size = read_u32_be(data->ptr + 1);
        at += width;
    }

    if (size > data->len - at) return false;
    *out_type = type;
    out_content->ptr = data->ptr + at;
    out_content->len = (size_t)size;
    data->ptr += at + (size_t)size;
    data->len -= at + (size_t)size;
    return true;
}

static void read_sdp_record(const uint8_t *record, size_t record_len, bool *aap, uint8_t *channel) {
    sdp_slice_t s = { record, record_len };
    uint8_t type = 0;
    sdp_slice_t attrs;
    if (!sdp_try_element(&s, &type, &attrs) || type != 6) return;

    bool hands_free = false;
    int rfcomm = 0;

    while (attrs.len > 0) {
        uint8_t id_type = 0, val_type = 0;
        sdp_slice_t id, val;
        if (!sdp_try_element(&attrs, &id_type, &id) || !sdp_try_element(&attrs, &val_type, &val)) {
            return;
        }
        if (id_type != 1 || id.len != 2 || val_type != 6) {
            continue;
        }
        uint16_t attr_id = read_u16_be(id.ptr);
        if (attr_id == 0x0001u) {
            uint8_t uuid_type = 0;
            sdp_slice_t uuid;
            while (sdp_try_element(&val, &uuid_type, &uuid)) {
                if (uuid_type == 3 && uuid.len == 2 && read_u16_be(uuid.ptr) == BT_UUID_HFP) {
                    hands_free = true;
                }
            }
        } else if (attr_id == 0x0004u) {
            uint8_t layer_type = 0;
            sdp_slice_t layer;
            while (sdp_try_element(&val, &layer_type, &layer)) {
                uint8_t uuid_type = 0;
                sdp_slice_t uuid;
                if (layer_type != 6 || !sdp_try_element(&layer, &uuid_type, &uuid) || uuid_type != 3 || uuid.len != 2) {
                    continue;
                }
                uint16_t proto = read_u16_be(uuid.ptr);
                int param = -1;
                uint8_t param_type = 0;
                sdp_slice_t p;
                if (sdp_try_element(&layer, &param_type, &p) && param_type == 1) {
                    if (p.len == 1) param = p.ptr[0];
                    else if (p.len == 2) param = (int)read_u16_be(p.ptr);
                }
                if (proto == BT_UUID_L2CAP && param == (int)BT_PSM_AAP) {
                    *aap = true;
                }
                if (proto == BT_UUID_RFCOMM && param > 0 && param <= 30) {
                    rfcomm = param;
                }
            }
        }
    }

    if (hands_free && rfcomm != 0) {
        *channel = (uint8_t)rfcomm;
    }
}

int wp_bt_registry_hands_free_enabled(uint64_t radio, uint64_t device) {
    wchar_t path[256];
    swprintf(path, WP_ARRAY_LEN(path),
             L"%s\\%012llx\\ServicesFor%012llx\\%s",
             BT_DEVICES_KEY_W,
             (unsigned long long)(device & 0xFFFFFFFFFFFFULL),
             (unsigned long long)(radio & 0xFFFFFFFFFFFFULL),
             BT_HFP_SERVICE_W);

    HKEY hsvc = NULL;
    LSTATUS st = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &hsvc);
    if (st != ERROR_SUCCESS) {
        return -1;
    }

    int enabled = -1;
    DWORD idx = 0;
    wchar_t subname[256];
    for (;;) {
        DWORD sublen = (DWORD)WP_ARRAY_LEN(subname);
        st = RegEnumKeyExW(hsvc, idx++, subname, &sublen, NULL, NULL, NULL, NULL);
        if (st == ERROR_NO_MORE_ITEMS) break;
        if (st != ERROR_SUCCESS) break;

        HKEY hinst = NULL;
        if (RegOpenKeyExW(hsvc, subname, 0, KEY_READ, &hinst) == ERROR_SUCCESS) {
            DWORD val = 0, type = 0, sz = sizeof(val);
            if (RegQueryValueExW(hinst, L"Enabled", NULL, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS && type == REG_DWORD) {
                if (val != 0) {
                    RegCloseKey(hinst);
                    RegCloseKey(hsvc);
                    return 1;
                }
                enabled = 0;
            }
            RegCloseKey(hinst);
        }
    }

    RegCloseKey(hsvc);
    return enabled;
}

wp_bt_services_t wp_bt_registry_read_services(uint64_t device) {
    wp_bt_services_t result = { false, 0 };
    wchar_t path[256];
    swprintf(path, WP_ARRAY_LEN(path),
             L"%s\\%012llx\\CachedServices",
             BT_DEVICES_KEY_W,
             (unsigned long long)(device & 0xFFFFFFFFFFFFULL));

    HKEY hkey = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return result;
    }

    DWORD idx = 0;
    wchar_t valname[256];
    for (;;) {
        DWORD vlen = (DWORD)WP_ARRAY_LEN(valname);
        DWORD type = 0;
        DWORD data_sz = 0;
        LSTATUS st = RegEnumValueW(hkey, idx++, valname, &vlen, NULL, &type, NULL, &data_sz);
        if (st == ERROR_NO_MORE_ITEMS) break;
        if (st != ERROR_SUCCESS || type != REG_BINARY || data_sz == 0 || data_sz > 65536) continue;

        uint8_t *buf = (uint8_t *)malloc(data_sz);
        if (!buf) continue;
        vlen = (DWORD)WP_ARRAY_LEN(valname);
        if (RegQueryValueExW(hkey, valname, NULL, &type, buf, &data_sz) == ERROR_SUCCESS && type == REG_BINARY) {
            read_sdp_record(buf, data_sz, &result.aap, &result.hands_free_channel);
        }
        free(buf);
    }

    RegCloseKey(hkey);
    return result;
}
