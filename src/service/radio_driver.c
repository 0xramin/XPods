#include "common/win32_sync.h"
#include "common/log.h"
#include "service/updater.h"
#include "service/radio_driver.h"
#include <setupapi.h>
#include <cfgmgr32.h>
#include <newdev.h>
#include <process.h>
#include <initguid.h>
#include <devpropdef.h>

#define WP_ENUM_KEY_W       L"SYSTEM\\CurrentControlSet\\Enum"
#define WP_PAIRED_KEY_W     L"SYSTEM\\CurrentControlSet\\Services\\BTHPORT\\Parameters\\Devices"
#define WP_USB_DEV_IFACE_W  L"{a5dcbf10-6530-11d2-901f-00c04fb951ed}"
#define WP_FUNC_IFACE_W     L"{7b3c9a52-6e1d-4f0b-9c2a-5d8e1f4a6b37}"
#define WP_AAP_PREFIX_W     L"BTHENUM\\{74EC2172-0BAD-4D01-8F77-997B2BE0722A}"

static const GUID GUID_BT_RADIO_IFACE = { 0x0850302A, 0xB344, 0x4FDA, { 0x9B, 0xE9, 0x90, 0x57, 0x6B, 0x8D, 0x46, 0xF0 } };
static const GUID GUID_USB_DEV_CLASS  = { 0x88BAE032, 0x5A81, 0x49F0, { 0xBC, 0x3D, 0xA4, 0xFF, 0x13, 0x82, 0x16, 0xD6 } };
static const GUID GUID_USB_HUB_IFACE  = { 0xF18A0E88, 0xC30C, 0x11D0, { 0x88, 0x15, 0x00, 0xA0, 0xC9, 0x06, 0xBE, 0xD8 } };
static const DEVPROPKEY PKEY_INSTANCE_ID = {
    { 0x78C34FC8, 0x104A, 0x4ACA, { 0x9E, 0xA4, 0x52, 0x4D, 0x52, 0x99, 0x6E, 0x57 } }, 256
};

static void str_list_push(wp_str_list_t *list, const wchar_t *s) {
    if (list->count == list->cap) {
        size_t ncap = (list->cap == 0) ? 16u : (list->cap * 2u);
        wchar_t **ni = (wchar_t **)realloc(list->items, ncap * sizeof(wchar_t *));
        if (!ni) return;
        list->items = ni;
        list->cap = ncap;
    }
    wchar_t *copy = wp_wcsdup(s);
    if (copy) list->items[list->count++] = copy;
}

void wp_str_list_free(wp_str_list_t *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; i++) free(list->items[i]);
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

static bool w_starts_ci(const wchar_t *s, const wchar_t *prefix) {
    size_t plen = wcslen(prefix);
    return _wcsnicmp(s, prefix, plen) == 0;
}

static bool w_contains_ci(const wchar_t *s, const wchar_t *sub) {
    size_t slen = wcslen(sub);
    if (slen == 0) return true;
    for (; *s; s++) {
        if (_wcsnicmp(s, sub, slen) == 0) return true;
    }
    return false;
}

static bool w_ends_ci(const wchar_t *s, const wchar_t *suffix) {
    size_t slen = wcslen(s), suflen = wcslen(suffix);
    if (suflen > slen) return false;
    return _wcsicmp(s + (slen - suflen), suffix) == 0;
}

bool wp_radio_get_stored_instance(wchar_t out[WP_RADIO_ID_CAP]) {
    out[0] = L'\0';
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    DWORD type = 0, sz = WP_RADIO_ID_CAP * sizeof(wchar_t);
    LSTATUS st = RegQueryValueExW(h, L"RadioInstanceId", NULL, &type, (LPBYTE)out, &sz);
    RegCloseKey(h);
    if (st != ERROR_SUCCESS || type != REG_SZ || out[0] == L'\0') {
        out[0] = L'\0';
        return false;
    }
    out[WP_RADIO_ID_CAP - 1] = L'\0';
    return true;
}

void wp_radio_set_stored_instance(const wchar_t *instance_id) {
    HKEY h = NULL;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL) != ERROR_SUCCESS) return;
    if (!instance_id || !instance_id[0]) {
        RegDeleteValueW(h, L"RadioInstanceId");
    } else {
        DWORD sz = (DWORD)((wcslen(instance_id) + 1) * sizeof(wchar_t));
        RegSetValueExW(h, L"RadioInstanceId", 0, REG_SZ, (const BYTE *)instance_id, sz);
    }
    RegCloseKey(h);
}

void wp_radio_get_bound_instances(wp_str_list_t *out) {
    ZeroMemory(out, sizeof(*out));
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    DWORD type = 0, sz = 0;
    if (RegQueryValueExW(h, L"BoundInstances", NULL, &type, NULL, &sz) == ERROR_SUCCESS && type == REG_MULTI_SZ && sz > sizeof(wchar_t)) {
        wchar_t *buf = (wchar_t *)calloc(1, sz + 2 * sizeof(wchar_t));
        if (buf && RegQueryValueExW(h, L"BoundInstances", NULL, &type, (LPBYTE)buf, &sz) == ERROR_SUCCESS) {
            for (const wchar_t *p = buf; *p; p += wcslen(p) + 1) {
                str_list_push(out, p);
            }
        }
        free(buf);
    }
    RegCloseKey(h);
}

void wp_radio_remember_bound(const wchar_t *instance_id) {
    wp_str_list_t list;
    wp_radio_get_bound_instances(&list);
    for (size_t i = 0; i < list.count; i++) {
        if (wp_weq_ci(list.items[i], instance_id)) {
            wp_str_list_free(&list);
            return;
        }
    }
    str_list_push(&list, instance_id);

    size_t total_chars = 1;
    for (size_t i = 0; i < list.count; i++) total_chars += wcslen(list.items[i]) + 1;
    wchar_t *multi = (wchar_t *)calloc(total_chars, sizeof(wchar_t));
    if (multi) {
        size_t pos = 0;
        for (size_t i = 0; i < list.count; i++) {
            size_t len = wcslen(list.items[i]) + 1;
            memcpy(multi + pos, list.items[i], len * sizeof(wchar_t));
            pos += len;
        }
        HKEY h = NULL;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL) == ERROR_SUCCESS) {
            RegSetValueExW(h, L"BoundInstances", 0, REG_MULTI_SZ, (const BYTE *)multi, (DWORD)(total_chars * sizeof(wchar_t)));
            RegCloseKey(h);
        }
        free(multi);
    }
    wp_str_list_free(&list);
}

static bool get_service_of_dev(DEVINST dev, wchar_t out[128]) {
    out[0] = L'\0';
    ULONG sz = 128 * sizeof(wchar_t);
    ULONG type = 0;
    return CM_Get_DevNode_Registry_PropertyW(dev, CM_DRP_SERVICE, &type, out, &sz, 0) == CR_SUCCESS;
}

static bool get_instance_id_of_dev(DEVINST dev, wchar_t out[WP_RADIO_ID_CAP]) {
    out[0] = L'\0';
    return CM_Get_Device_IDW(dev, out, WP_RADIO_ID_CAP, 0) == CR_SUCCESS;
}

bool wp_radio_bound_to_winusb(const wchar_t *instance_id) {
    wchar_t key_path[512];
    swprintf(key_path, WP_ARRAY_LEN(key_path), L"%s\\%s", WP_ENUM_KEY_W, instance_id);
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key_path, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    wchar_t svc[128] = {0};
    DWORD type = 0, sz = sizeof(svc);
    bool ok = (RegQueryValueExW(h, L"Service", NULL, &type, (LPBYTE)svc, &sz) == ERROR_SUCCESS && type == REG_SZ);
    RegCloseKey(h);
    return ok && wp_weq_ci(svc, L"WinUSB");
}

bool wp_radio_is_function(const wchar_t *instance_id) {
    return w_contains_ci(instance_id, L"&MI_");
}

void wp_radio_device_path(const wchar_t *instance_id, wchar_t out[512]) {
    wchar_t norm[WP_RADIO_ID_CAP];
    wcsncpy_s(norm, WP_RADIO_ID_CAP, instance_id, _TRUNCATE);
    for (wchar_t *p = norm; *p; p++) {
        if (*p == L'\\') *p = L'#';
    }
    swprintf(out, 512, L"\\\\?\\%s#%s", norm, wp_radio_is_function(instance_id) ? WP_FUNC_IFACE_W : WP_USB_DEV_IFACE_W);
}

bool wp_radio_is_present(const wchar_t *instance_id) {
    DEVINST dev = 0;
    return CM_Locate_DevNodeW(&dev, (DEVINSTID_W)instance_id, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS;
}

bool wp_radio_is_disabled(const wchar_t *instance_id) {
    DEVINST dev = 0;
    ULONG st = 0, prob = 0;
    return CM_Locate_DevNodeW(&dev, (DEVINSTID_W)instance_id, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS &&
           CM_Get_DevNode_Status(&st, &prob, dev, 0) == CR_SUCCESS &&
           prob == 22u;
}

bool wp_radio_is_on_winusb(const wchar_t *instance_id) {
    DEVINST dev = 0;
    wchar_t svc[128];
    if (CM_Locate_DevNodeW(&dev, (DEVINSTID_W)instance_id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return false;
    return get_service_of_dev(dev, svc) && wp_weq_ci(svc, L"WinUSB");
}

bool wp_radio_needs_restart(const wchar_t *instance_id) {
    DEVINST dev = 0;
    ULONG st = 0, prob = 0;
    return CM_Locate_DevNodeW(&dev, (DEVINSTID_W)instance_id, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS &&
           CM_Get_DevNode_Status(&st, &prob, dev, 0) == CR_SUCCESS &&
           (st & DN_NEED_RESTART) != 0;
}

void wp_radio_describe_state(const wchar_t *instance_id, char *out, size_t cap) {
    DEVINST dev = 0;
    if (CM_Locate_DevNodeW(&dev, (DEVINSTID_W)instance_id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) {
        strncpy_s(out, cap, "not present", _TRUNCATE);
        return;
    }
    ULONG st = 0, prob = 0;
    if (CM_Get_DevNode_Status(&st, &prob, dev, 0) != CR_SUCCESS) {
        strncpy_s(out, cap, "status unreadable", _TRUNCATE);
        return;
    }
    wchar_t svc[128];
    char svc_u8[128] = "none";
    if (get_service_of_dev(dev, svc) && svc[0]) wp_wide_to_utf8(svc, svc_u8, (int)sizeof(svc_u8));
    snprintf(out, cap, "devnode status 0x%08lX, problem %lu, service %s", st, prob, svc_u8);
}

static bool is_virtual_adapter(const wchar_t *instance_id) {
    DEVINST dev = 0;
    if (CM_Locate_DevNodeW(&dev, (DEVINSTID_W)instance_id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return false;
    for (int i = 0; i < 4; i++) {
        DEVINST parent = 0;
        if (CM_Get_Parent(&parent, dev, 0) != CR_SUCCESS) break;
        wchar_t svc[128];
        if (get_service_of_dev(parent, svc) && wp_weq_ci(svc, L"usbip2_ude")) return true;
        dev = parent;
    }
    return false;
}

static bool walk_descendant_prefix(DEVINST node, const wchar_t *prefix, int depth) {
    if (depth <= 0) return false;
    DEVINST child = 0;
    if (CM_Get_Child(&child, node, 0) != CR_SUCCESS) return false;
    for (;;) {
        wchar_t id[WP_RADIO_ID_CAP];
        if (get_instance_id_of_dev(child, id) && w_starts_ci(id, prefix)) return true;
        if (walk_descendant_prefix(child, prefix, depth - 1)) return true;
        DEVINST sib = 0;
        if (CM_Get_Sibling(&sib, child, 0) != CR_SUCCESS) break;
        child = sib;
    }
    return false;
}

static bool get_interfaces(const GUID *cls, const wchar_t *dev_id, wp_str_list_t *out) {
    ZeroMemory(out, sizeof(*out));
    ULONG len = 0;
    if (CM_Get_Device_Interface_List_SizeW(&len, (LPGUID)cls, (DEVINSTID_W)dev_id, 0) != CR_SUCCESS || len <= 1) {
        return false;
    }
    wchar_t *buf = (wchar_t *)calloc(len, sizeof(wchar_t));
    if (!buf) return false;
    if (CM_Get_Device_Interface_ListW((LPGUID)cls, (DEVINSTID_W)dev_id, buf, len, 0) == CR_SUCCESS) {
        for (const wchar_t *p = buf; *p; p += wcslen(p) + 1) {
            str_list_push(out, p);
        }
    }
    free(buf);
    return out->count > 0;
}

bool wp_radio_find(wchar_t out[WP_RADIO_ID_CAP], const char **out_reason) {
    out[0] = L'\0';
    if (out_reason) *out_reason = "";

    wchar_t stored[WP_RADIO_ID_CAP];
    if (wp_radio_get_stored_instance(stored) && wp_radio_is_present(stored)) {
        wcsncpy_s(out, WP_RADIO_ID_CAP, stored, _TRUNCATE);
        return true;
    }

    wp_str_list_t bound;
    wp_radio_get_bound_instances(&bound);
    for (size_t i = 0; i < bound.count; i++) {
        if (wp_radio_is_present(bound.items[i]) && wp_radio_is_on_winusb(bound.items[i])) {
            wcsncpy_s(out, WP_RADIO_ID_CAP, bound.items[i], _TRUNCATE);
            wp_str_list_free(&bound);
            return true;
        }
    }
    wp_str_list_free(&bound);

    wp_str_list_t ifaces;
    wp_str_list_t cands = {0};
    const char *reason = WP_RADIO_NO_ADAPTER;

    if (get_interfaces(&GUID_BT_RADIO_IFACE, NULL, &ifaces)) {
        for (size_t i = 0; i < ifaces.count; i++) {
            wchar_t id[WP_RADIO_ID_CAP];
            DEVPROPTYPE type = 0;
            ULONG sz = sizeof(id);
            if (CM_Get_Device_Interface_PropertyW(ifaces.items[i], &PKEY_INSTANCE_ID, &type, (PBYTE)id, &sz, 0) != CR_SUCCESS ||
                type != DEVPROP_TYPE_STRING) {
                continue;
            }
            if (!w_starts_ci(id, L"USB\\VID_")) {
                reason = WP_RADIO_NOT_USB;
                continue;
            }
            if (is_virtual_adapter(id)) continue;
            str_list_push(&cands, id);
        }
        wp_str_list_free(&ifaces);
    }

    if (cands.count == 0) {
        if (out_reason) *out_reason = reason;
        return false;
    }

    /* Whole USB devices first, then composite functions. */
    for (size_t pass = 0; pass < 2; pass++) {
        bool want_func = (pass == 1);
        for (size_t i = 0; i < cands.count; i++) {
            if (wp_radio_is_function(cands.items[i]) != want_func) continue;
            DEVINST dev = 0;
            if (CM_Locate_DevNodeW(&dev, cands.items[i], CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS &&
                walk_descendant_prefix(dev, WP_AAP_PREFIX_W, 3)) {
                wcsncpy_s(out, WP_RADIO_ID_CAP, cands.items[i], _TRUNCATE);
                wp_str_list_free(&cands);
                return true;
            }
        }
    }
    for (size_t pass = 0; pass < 2; pass++) {
        bool want_func = (pass == 1);
        for (size_t i = 0; i < cands.count; i++) {
            if (wp_radio_is_function(cands.items[i]) == want_func) {
                wcsncpy_s(out, WP_RADIO_ID_CAP, cands.items[i], _TRUNCATE);
                wp_str_list_free(&cands);
                return true;
            }
        }
    }
    wp_str_list_free(&cands);
    return false;
}

bool wp_radio_cycle_port(const wchar_t *instance_id) {
    const DWORD IOCTL_USB_HUB_CYCLE_PORT = 0x00220444u;
    DEVINST dev = 0;
    if (CM_Locate_DevNodeW(&dev, (DEVINSTID_W)instance_id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return false;
    if (wp_radio_is_function(instance_id)) {
        DEVINST comp = 0;
        if (CM_Get_Parent(&comp, dev, 0) == CR_SUCCESS) dev = comp;
    }
    DEVINST hub = 0;
    wchar_t hub_id[WP_RADIO_ID_CAP];
    if (CM_Get_Parent(&hub, dev, 0) != CR_SUCCESS || !get_instance_id_of_dev(hub, hub_id)) return false;

    DWORD port = 0;
    ULONG sz = sizeof(port), type = 0;
    if (CM_Get_DevNode_Registry_PropertyW(dev, CM_DRP_ADDRESS, &type, &port, &sz, 0) != CR_SUCCESS || port == 0) {
        return false;
    }

    wp_str_list_t hubs;
    bool ok = false;
    if (get_interfaces(&GUID_USB_HUB_IFACE, hub_id, &hubs)) {
        for (size_t i = 0; i < hubs.count; i++) {
            HANDLE h = CreateFileW(hubs.items[i], GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   NULL, OPEN_EXISTING, 0, NULL);
            if (h == INVALID_HANDLE_VALUE) continue;
            DWORD params[2] = { port, 0 };
            DWORD ret = 0;
            ok = (DeviceIoControl(h, IOCTL_USB_HUB_CYCLE_PORT, params, sizeof(params), params, sizeof(params), &ret, NULL) != FALSE);
            CloseHandle(h);
            char id_u8[256];
            wp_wide_to_utf8(instance_id, id_u8, (int)sizeof(id_u8));
            WP_LOG_INFO("radio", "re-plugged %s (port %lu): %s", id_u8, port, ok ? "ok" : "failed");
            break;
        }
        wp_str_list_free(&hubs);
    }
    return ok;
}

static bool is_audio_profile(const wchar_t *instance_id) {
    static const wchar_t *const uuids[] = {
        L"0000110a", L"0000110b", L"0000110c", L"0000110e", L"0000110f",
        L"0000111e", L"0000111f", L"00001108", L"00001112", L"00001131"
    };
    if (!w_starts_ci(instance_id, L"BTHENUM\\{") || wcslen(instance_id) < 17) return false;
    for (size_t i = 0; i < WP_ARRAY_LEN(uuids); i++) {
        if (_wcsnicmp(instance_id + 9, uuids[i], 8) == 0) return true;
    }
    return false;
}

static void collect_subtree(HKEY root, const wp_str_list_t *all, const wchar_t *id,
                            bool take, bool audio_only, wp_str_list_t *found, int depth) {
    if (depth > 8) return;
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, id, 0, KEY_READ, &hk) != ERROR_SUCCESS) return;
    wchar_t prefix[128] = {0};
    DWORD type = 0, sz = sizeof(prefix);
    bool has_prefix = (RegQueryValueExW(hk, L"ParentIdPrefix", NULL, &type, (LPBYTE)prefix, &sz) == ERROR_SUCCESS &&
                       type == REG_SZ && prefix[0] != L'\0');
    RegCloseKey(hk);
    if (!has_prefix) return;

    wchar_t pamp[132];
    swprintf(pamp, WP_ARRAY_LEN(pamp), L"%s&", prefix);
    for (size_t i = 0; i < all->count; i++) {
        const wchar_t *child = all->items[i];
        const wchar_t *leaf = wcsrchr(child, L'\\');
        leaf = leaf ? (leaf + 1) : child;
        if (w_starts_ci(leaf, pamp)) {
            bool take_child = take || (audio_only && is_audio_profile(child));
            collect_subtree(root, all, child, take_child, audio_only, found, depth + 1);
            if (take_child) str_list_push(found, child);
        }
    }
}

int wp_radio_forget_hidden_subtree(const wchar_t *instance_id, bool include_root, bool audio_only) {
    HKEY root = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_ENUM_KEY_W, 0, KEY_READ, &root) != ERROR_SUCCESS) return 0;

    wp_str_list_t all = {0};
    wchar_t en[128], dv[256], inst[256], full[WP_RADIO_ID_CAP];
    for (DWORD i = 0; ; i++) {
        DWORD el = (DWORD)WP_ARRAY_LEN(en);
        if (RegEnumKeyExW(root, i, en, &el, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        HKEY he = NULL;
        if (RegOpenKeyExW(root, en, 0, KEY_READ, &he) != ERROR_SUCCESS) continue;
        for (DWORD j = 0; ; j++) {
            DWORD dl = (DWORD)WP_ARRAY_LEN(dv);
            if (RegEnumKeyExW(he, j, dv, &dl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            HKEY hd = NULL;
            if (RegOpenKeyExW(he, dv, 0, KEY_READ, &hd) != ERROR_SUCCESS) continue;
            for (DWORD k = 0; ; k++) {
                DWORD il = (DWORD)WP_ARRAY_LEN(inst);
                if (RegEnumKeyExW(hd, k, inst, &il, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
                swprintf(full, WP_RADIO_ID_CAP, L"%s\\%s\\%s", en, dv, inst);
                str_list_push(&all, full);
            }
            RegCloseKey(hd);
        }
        RegCloseKey(he);
    }

    wp_str_list_t found = {0};
    collect_subtree(root, &all, instance_id, !audio_only, audio_only, &found, 0);
    if (include_root) str_list_push(&found, instance_id);
    RegCloseKey(root);
    wp_str_list_free(&all);

    int removed = 0;
    for (size_t i = 0; i < found.count; i++) {
        DEVINST dev = 0;
        if (CM_Locate_DevNodeW(&dev, found.items[i], CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS &&
            CM_Locate_DevNodeW(&dev, found.items[i], CM_LOCATE_DEVNODE_PHANTOM) == CR_SUCCESS &&
            CM_Uninstall_DevNode(dev, 0) == CR_SUCCESS) {
            removed++;
        }
    }
    wp_str_list_free(&found);
    return removed;
}

static bool parse_le_dev_id(const wchar_t *name, DWORD *src, DWORD *vid, DWORD *pid, DWORD *rev, wchar_t addr[13]) {
    const wchar_t *p = wcsstr(name, L"_Dev_VID&");
    if (!p) p = wcsstr(name, L"_dev_vid&");
    if (!p) return false;
    unsigned s = 0, v = 0, pi = 0, r = 0;
    wchar_t a[16] = {0};
    if (swscanf_s(p + 9, L"%2x%4x_PID&%4x_REV&%4x_%12s", &s, &v, &pi, &r, a, (unsigned)WP_ARRAY_LEN(a)) != 5) {
        return false;
    }
    if (wcslen(a) != 12) return false;
    *src = s; *vid = v; *pid = pi; *rev = r;
    wcsncpy_s(addr, 13, a, _TRUNCATE);
    return true;
}

int wp_radio_carry_le_device_ids(void) {
    HKEY hsvc = NULL, hpaired = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_ENUM_KEY_W L"\\BTHLEDevice", 0, KEY_READ, &hsvc) != ERROR_SUCCESS) return 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_PAIRED_KEY_W, 0, KEY_READ | KEY_WRITE, &hpaired) != ERROR_SUCCESS) {
        RegCloseKey(hsvc);
        return 0;
    }
    int carried = 0;
    wchar_t name[256];
    for (DWORD i = 0; ; i++) {
        DWORD nlen = (DWORD)WP_ARRAY_LEN(name);
        if (RegEnumKeyExW(hsvc, i, name, &nlen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        DWORD src = 0, vid = 0, pid = 0, rev = 0;
        wchar_t addr[13];
        if (!parse_le_dev_id(name, &src, &vid, &pid, &rev, addr)) continue;
        HKEY hdev = NULL;
        if (RegOpenKeyExW(hpaired, addr, 0, KEY_READ | KEY_SET_VALUE, &hdev) == ERROR_SUCCESS) {
            DWORD dummy = 0, sz = sizeof(dummy);
            if (RegQueryValueExW(hdev, L"VID", NULL, NULL, (LPBYTE)&dummy, &sz) != ERROR_SUCCESS) {
                RegSetValueExW(hdev, L"VIDType", 0, REG_DWORD, (const BYTE *)&src, sizeof(src));
                RegSetValueExW(hdev, L"VID", 0, REG_DWORD, (const BYTE *)&vid, sizeof(vid));
                RegSetValueExW(hdev, L"PID", 0, REG_DWORD, (const BYTE *)&pid, sizeof(pid));
                RegSetValueExW(hdev, L"Version", 0, REG_DWORD, (const BYTE *)&rev, sizeof(rev));
                carried++;
            }
            RegCloseKey(hdev);
        }
    }
    RegCloseKey(hpaired);
    RegCloseKey(hsvc);
    return carried;
}

int wp_radio_forget_twins_of_removed(const wchar_t *removed_id) {
    const wchar_t *slash = wcsrchr(removed_id, L'\\');
    if (!slash) return 0;
    wchar_t dev[WP_RADIO_ID_CAP];
    size_t dlen = (size_t)(slash - removed_id);
    if (dlen >= WP_RADIO_ID_CAP) return 0;
    memcpy(dev, removed_id, dlen * sizeof(wchar_t));
    dev[dlen] = L'\0';
    if (!w_starts_ci(dev, L"BTHLE\\DEV_") && !w_starts_ci(dev, L"BTHENUM\\DEV_")) return 0;

    wchar_t key_path[512];
    swprintf(key_path, WP_ARRAY_LEN(key_path), L"%s\\%s", WP_ENUM_KEY_W, dev);
    HKEY hinst = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key_path, 0, KEY_READ, &hinst) != ERROR_SUCCESS) return 0;

    HKEY hstill = NULL;
    if (RegOpenKeyExW(hinst, slash + 1, 0, KEY_READ, &hstill) == ERROR_SUCCESS) {
        RegCloseKey(hstill);
        RegCloseKey(hinst);
        return 0;
    }

    int forgotten = 0;
    wchar_t name[256];
    for (DWORD i = 0; ; i++) {
        DWORD nlen = (DWORD)WP_ARRAY_LEN(name);
        if (RegEnumKeyExW(hinst, i, name, &nlen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        wchar_t twin[WP_RADIO_ID_CAP];
        swprintf(twin, WP_RADIO_ID_CAP, L"%s\\%s", dev, name);
        if (!wp_radio_is_present(twin)) {
            forgotten += wp_radio_forget_hidden_subtree(twin, true, false);
        }
    }
    RegCloseKey(hinst);
    return forgotten;
}

static void get_device_id_base(const wchar_t *instance_id, wchar_t out[WP_RADIO_ID_CAP]) {
    wcsncpy_s(out, WP_RADIO_ID_CAP, instance_id, _TRUNCATE);
    wchar_t *slash = wcsrchr(out, L'\\');
    if (slash) *slash = L'\0';
    wchar_t *mi = wcsstr(out, L"&MI_");
    if (!mi) mi = wcsstr(out, L"&mi_");
    if (mi) *mi = L'\0';
}

void wp_radio_other_instances(const wchar_t *instance_id, wp_str_list_t *out) {
    ZeroMemory(out, sizeof(*out));
    wchar_t dev[WP_RADIO_ID_CAP], key_path[512];
    get_device_id_base(instance_id, dev);
    swprintf(key_path, WP_ARRAY_LEN(key_path), L"%s\\%s", WP_ENUM_KEY_W, dev);
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key_path, 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    wchar_t inst[256];
    for (DWORD i = 0; ; i++) {
        DWORD il = (DWORD)WP_ARRAY_LEN(inst);
        if (RegEnumKeyExW(h, i, inst, &il, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        wchar_t full[WP_RADIO_ID_CAP];
        swprintf(full, WP_RADIO_ID_CAP, L"%s\\%s", dev, inst);
        if (!wp_weq_ci(full, instance_id)) str_list_push(out, full);
    }
    RegCloseKey(h);
}

uint32_t wp_radio_virtual_adapter_problem(const wchar_t *instance_id, const char *serial) {
    wchar_t base[WP_RADIO_ID_CAP], target[WP_RADIO_ID_CAP];
    get_device_id_base(instance_id, base);
    swprintf(target, WP_RADIO_ID_CAP, L"%s\\%S", base, serial);

    DEVINST dev = 0;
    if (CM_Locate_DevNodeW(&dev, target, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return 0;
    ULONG st = 0, prob = 0;
    if (CM_Get_DevNode_Status(&st, &prob, dev, 0) != CR_SUCCESS) prob = 0;
    if (prob == 0) {
        DEVINST child = 0;
        if (CM_Get_Child(&child, dev, 0) == CR_SUCCESS) {
            for (;;) {
                wchar_t cid[WP_RADIO_ID_CAP];
                if (get_instance_id_of_dev(child, cid) && wp_radio_is_function(cid)) {
                    if (CM_Get_DevNode_Status(&st, &prob, child, 0) != CR_SUCCESS) prob = 0;
                    if (prob != 0) break;
                }
                DEVINST sib = 0;
                if (CM_Get_Sibling(&sib, child, 0) != CR_SUCCESS) break;
                child = sib;
            }
        }
    }
    return (prob == 14u || prob == 22u) ? 0u : (uint32_t)prob;
}

static bool install_driver(const wchar_t *instance_id, bool winusb, bool *out_reboot, DWORD *out_err) {
    if (out_reboot) *out_reboot = false;
    if (out_err) *out_err = 0;

    HDEVINFO set = SetupDiCreateDeviceInfoList(NULL, NULL);
    if (set == INVALID_HANDLE_VALUE) {
        if (out_err) *out_err = GetLastError();
        return false;
    }

    SP_DEVINFO_DATA dev;
    ZeroMemory(&dev, sizeof(dev));
    dev.cbSize = sizeof(dev);
    bool ok = false;

    if (!SetupDiOpenDeviceInfoW(set, instance_id, NULL, 0, &dev)) {
        if (out_err) *out_err = GetLastError();
        goto done;
    }

    SP_DEVINSTALL_PARAMS_W params;
    ZeroMemory(&params, sizeof(params));
    params.cbSize = sizeof(params);
    if (!SetupDiGetDeviceInstallParamsW(set, &dev, &params)) {
        if (out_err) *out_err = GetLastError();
        goto done;
    }

    DWORD list_type = SPDIT_COMPATDRIVER;
    if (winusb) {
        params.Flags |= DI_ENUMSINGLEINF;
        params.FlagsEx |= DI_FLAGSEX_ALLOWEXCLUDEDDRVS;
        ExpandEnvironmentStringsW(L"%SystemRoot%\\INF\\winusb.inf", params.DriverPath, MAX_PATH);
        list_type = SPDIT_CLASSDRIVER;
        const wchar_t *cls_str = L"{88bae032-5a81-49f0-bc3d-a4ff138216d6}";
        if (!SetupDiSetDeviceRegistryPropertyW(set, &dev, SPDRP_CLASSGUID,
                                               (const BYTE *)cls_str,
                                               (DWORD)((wcslen(cls_str) + 1) * sizeof(wchar_t)))) {
            if (out_err) *out_err = GetLastError();
            goto done;
        }
        dev.ClassGuid = GUID_USB_DEV_CLASS;
    }

    if (!SetupDiSetDeviceInstallParamsW(set, &dev, &params) ||
        !SetupDiBuildDriverInfoList(set, &dev, list_type)) {
        if (out_err) *out_err = GetLastError();
        goto done;
    }

    if (winusb) {
        SP_DRVINFO_DATA_W di, picked;
        bool found = false;
        ZeroMemory(&picked, sizeof(picked));
        for (DWORD idx = 0; ; idx++) {
            ZeroMemory(&di, sizeof(di));
            di.cbSize = sizeof(di);
            if (!SetupDiEnumDriverInfoW(set, &dev, list_type, idx, &di)) break;
            if (w_contains_ci(di.Description, L"WinUsb")) {
                picked = di;
                found = true;
                break;
            }
        }
        if (!found) {
            if (out_err) *out_err = ERROR_NOT_FOUND;
            goto done;
        }
        if (!SetupDiSetSelectedDriverW(set, &dev, &picked)) {
            if (out_err) *out_err = GetLastError();
            goto done;
        }
    } else {
        if (!SetupDiCallClassInstaller(DIF_SELECTBESTCOMPATDRV, set, &dev)) {
            if (out_err) *out_err = GetLastError();
            goto done;
        }
    }

    SP_DRVINFO_DATA_W chosen;
    ZeroMemory(&chosen, sizeof(chosen));
    chosen.cbSize = sizeof(chosen);
    BOOL reboot = FALSE;
    if (!SetupDiGetSelectedDriverW(set, &dev, &chosen) ||
        !DiInstallDevice(NULL, set, &dev, &chosen, 0, &reboot)) {
        if (out_err) *out_err = GetLastError();
        goto done;
    }
    if (out_reboot) *out_reboot = (reboot != FALSE);
    char desc_u8[256], id_u8[256];
    wp_wide_to_utf8(chosen.Description, desc_u8, (int)sizeof(desc_u8));
    wp_wide_to_utf8(instance_id, id_u8, (int)sizeof(id_u8));
    WP_LOG_INFO("radio", "installed \"%s\" on %s, restart needed: %d", desc_u8, id_u8, reboot ? 1 : 0);
    ok = true;

done:
    SetupDiDestroyDeviceInfoList(set);
    return ok;
}

bool wp_radio_bind_winusb(const wchar_t *instance_id, bool *out_reboot, DWORD *out_err) {
    char id_u8[256];
    wp_wide_to_utf8(instance_id, id_u8, (int)sizeof(id_u8));
    WP_LOG_INFO("radio", "binding WinUSB to %s", id_u8);
    if (wp_radio_is_function(instance_id)) {
        wchar_t key_path[512];
        swprintf(key_path, WP_ARRAY_LEN(key_path), L"%s\\%s\\Device Parameters", WP_ENUM_KEY_W, instance_id);
        HKEY h = NULL;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, key_path, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL) == ERROR_SUCCESS) {
            const wchar_t multi[] = WP_FUNC_IFACE_W L"\0";
            RegSetValueExW(h, L"DeviceInterfaceGUIDs", 0, REG_MULTI_SZ, (const BYTE *)multi, sizeof(multi));
            RegCloseKey(h);
        }
    }
    return install_driver(instance_id, true, out_reboot, out_err);
}

bool wp_radio_restore_native(const wchar_t *instance_id, bool *out_reboot, DWORD *out_err) {
    char id_u8[256];
    wp_wide_to_utf8(instance_id, id_u8, (int)sizeof(id_u8));
    WP_LOG_INFO("radio", "restoring native driver on %s", id_u8);
    return install_driver(instance_id, false, out_reboot, out_err);
}

bool wp_radio_mark_for_reinstall(const wchar_t *instance_id) {
    DEVINST dev = 0;
    if (CM_Locate_DevNodeW(&dev, (DEVINSTID_W)instance_id, CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS) return false;
    DWORD flags = 0;
    ULONG sz = sizeof(flags), type = 0;
    CM_Get_DevNode_Registry_PropertyW(dev, CM_DRP_CONFIGFLAGS, &type, &flags, &sz, 0);
    flags |= 0x20u; /* CONFIGFLAG_REINSTALL */
    return CM_Set_DevNode_Registry_PropertyW(dev, CM_DRP_CONFIGFLAGS, &flags, sizeof(flags), 0) == CR_SUCCESS;
}

/* ---- CM Notifications ---- */

struct wp_cm_watch {
    HCMNOTIFICATION notify;
    bool is_handle;
    wp_radio_removed_cb removed_cb;
    wp_radio_handle_remove_cb handle_cb;
    void *ctx;
    volatile LONG fired;
};

static DWORD CALLBACK on_instance_notify(HCMNOTIFICATION h, PVOID ctx, CM_NOTIFY_ACTION action,
                                         PCM_NOTIFY_EVENT_DATA data, DWORD size) {
    (void)h; (void)size;
    wp_cm_watch_t *w = (wp_cm_watch_t *)ctx;
    if (action == CM_NOTIFY_ACTION_DEVICEINSTANCEREMOVED && data) {
        const wchar_t *id = data->u.DeviceInstance.InstanceId;
        if (w_starts_ci(id, L"BTHLE\\DEV_") || w_starts_ci(id, L"BTHENUM\\DEV_")) {
            if (w->removed_cb) w->removed_cb(w->ctx, id);
        }
    }
    return ERROR_SUCCESS;
}

static DWORD CALLBACK on_handle_notify(HCMNOTIFICATION h, PVOID ctx, CM_NOTIFY_ACTION action,
                                       PCM_NOTIFY_EVENT_DATA data, DWORD size) {
    (void)h; (void)data; (void)size;
    wp_cm_watch_t *w = (wp_cm_watch_t *)ctx;
    if (action == CM_NOTIFY_ACTION_DEVICEQUERYREMOVE || action == CM_NOTIFY_ACTION_DEVICEREMOVEPENDING) {
        if (InterlockedExchange(&w->fired, 1) == 0 && w->handle_cb) {
            w->handle_cb(w->ctx);
        }
    }
    return ERROR_SUCCESS;
}

wp_cm_watch_t *wp_radio_watch_removed_bt(wp_radio_removed_cb cb, void *ctx) {
    wp_cm_watch_t *w = (wp_cm_watch_t *)calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->is_handle = false;
    w->removed_cb = cb;
    w->ctx = ctx;

    CM_NOTIFY_FILTER filter;
    ZeroMemory(&filter, sizeof(filter));
    filter.cbSize = sizeof(filter);
    filter.Flags = CM_NOTIFY_FILTER_FLAG_ALL_DEVICE_INSTANCES;
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINSTANCE;
    CONFIGRET cr = CM_Register_Notification(&filter, w, on_instance_notify, &w->notify);
    if (cr != CR_SUCCESS) {
        WP_LOG_WARN("radio", "removed BT devices not watched: CONFIGRET %lu", cr);
        free(w);
        return NULL;
    }
    return w;
}

wp_cm_watch_t *wp_radio_watch_handle_removal(HANDLE file_handle, wp_radio_handle_remove_cb cb, void *ctx) {
    wp_cm_watch_t *w = (wp_cm_watch_t *)calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->is_handle = true;
    w->handle_cb = cb;
    w->ctx = ctx;

    CM_NOTIFY_FILTER filter;
    ZeroMemory(&filter, sizeof(filter));
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE;
    filter.u.DeviceHandle.hTarget = file_handle;
    CONFIGRET cr = CM_Register_Notification(&filter, w, on_handle_notify, &w->notify);
    if (cr != CR_SUCCESS) {
        WP_LOG_WARN("radio", "adapter removal not watched: CONFIGRET %lu", cr);
        free(w);
        return NULL;
    }
    return w;
}

void wp_radio_unwatch(wp_cm_watch_t *watch) {
    if (!watch) return;
    if (watch->notify) CM_Unregister_Notification(watch->notify);
    free(watch);
}
