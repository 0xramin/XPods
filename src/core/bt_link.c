#include "core/bt_link.h"
#include "core/mac.h"
#include "core/native_win.h"
#include "common/log.h"
#include <process.h>

typedef struct link_dev_entry {
    uint64_t address;
    char name[248];
    uint16_t product_id;
    bool up;
    wchar_t **instance_ids;
    size_t id_count;
} link_dev_entry_t;

typedef struct radio_entry {
    wchar_t *path;
    HCMNOTIFICATION notify;
} radio_entry_t;

typedef enum work_kind {
    WORK_ADD_RADIO = 0,
    WORK_REMOVE_RADIO = 1,
    WORK_ADD_DEVICE = 2,
    WORK_REMOVE_DEVICE = 3
} work_kind_t;

typedef struct work_item {
    work_kind_t kind;
    wchar_t *text;
    HCMNOTIFICATION notify;
    struct work_item *next;
} work_item_t;

struct wp_bt_link {
    CRITICAL_SECTION lock;
    CRITICAL_SECTION q_lock;
    CONDITION_VARIABLE q_cv;
    work_item_t *q_head;
    work_item_t *q_tail;
    HANDLE worker;
    bool stop_worker;

    wp_bt_link_callbacks_t cbs;
    HCMNOTIFICATION radio_class_notify;
    HCMNOTIFICATION dev_inst_notify;

    link_dev_entry_t *devices;
    size_t dev_count;
    size_t dev_cap;

    radio_entry_t *radios;
    size_t radio_count;
    size_t radio_cap;

    bool disposed;
};

static uint16_t apple_product_id(const wchar_t *instance_id) {
    static const wchar_t marker[] = L"_VID&0001004C_PID&";
    const size_t mlen = WP_ARRAY_LEN(marker) - 1;
    size_t len = wcslen(instance_id);
    for (size_t i = 0; i + mlen < len; i++) {
        if (_wcsnicmp(instance_id + i, marker, mlen) == 0) {
            uint16_t val = 0;
            size_t avail = len - (i + mlen);
            if (avail > 4) avail = 4;
            bool any = false;
            for (size_t j = 0; j < avail; j++) {
                int d = wp_hex_wdigit_val(instance_id[i + mlen + j]);
                if (d < 0) break;
                val = (uint16_t)((val << 4) | (uint16_t)d);
                any = true;
            }
            return any ? val : 0;
        }
    }
    return 0;
}

static bool query_device(uint64_t address, char out_name[248]) {
    out_name[0] = '\0';
    HANDLE radio = NULL;
    BLUETOOTH_DEVICE_INFO info;
    if (!wp_native_find_paired_device(address, &radio, &info)) {
        return false;
    }
    CloseHandle(radio);
    wp_wide_to_utf8(info.szName, out_name, 248);
    return info.fConnected != 0;
}

static link_dev_entry_t *find_dev(wp_bt_link_t *link, uint64_t address, size_t *out_idx) {
    for (size_t i = 0; i < link->dev_count; i++) {
        if (link->devices[i].address == address) {
            if (out_idx) *out_idx = i;
            return &link->devices[i];
        }
    }
    return NULL;
}

static void free_dev_entry(link_dev_entry_t *e) {
    wp_native_free_wstr_list(e->instance_ids, e->id_count);
    e->instance_ids = NULL;
    e->id_count = 0;
}

static void enqueue_work(wp_bt_link_t *link, work_kind_t kind, const wchar_t *text, HCMNOTIFICATION notify) {
    work_item_t *item = (work_item_t *)calloc(1, sizeof(*item));
    if (!item) return;
    item->kind = kind;
    item->notify = notify;
    if (text) item->text = wp_wcsdup(text);

    EnterCriticalSection(&link->q_lock);
    if (!link->stop_worker) {
        if (link->q_tail) link->q_tail->next = item;
        else link->q_head = item;
        link->q_tail = item;
        WakeConditionVariable(&link->q_cv);
        item = NULL;
    }
    LeaveCriticalSection(&link->q_lock);

    if (item) {
        free(item->text);
        free(item);
    }
}

static void on_acl(wp_bt_link_t *link, uint64_t address, bool connected) {
    bool fire = false;
    wp_bt_link_callbacks_t cbs = {0};
    EnterCriticalSection(&link->lock);
    link_dev_entry_t *e = find_dev(link, address, NULL);
    if (e && e->up != connected) {
        e->up = connected;
        cbs = link->cbs;
        fire = true;
    }
    LeaveCriticalSection(&link->lock);

    char mac[13];
    wp_mac_format(address, mac);
    WP_LOG_INFO("link", "HCI ACL %s %s%s", mac, connected ? "up" : "down", fire ? "" : " (ignored)");
    if (fire && cbs.on_link_changed) {
        cbs.on_link_changed(cbs.ctx, address, connected);
    }
}

static DWORD CALLBACK on_cm_notify(HCMNOTIFICATION notify, PVOID ctx, CM_NOTIFY_ACTION action,
                                     PCM_NOTIFY_EVENT_DATA event_data, DWORD event_data_size) {
    wp_bt_link_t *link = (wp_bt_link_t *)ctx;
    (void)event_data_size;
    if (!link || !event_data) return ERROR_SUCCESS;

    switch (action) {
        case CM_NOTIFY_ACTION_DEVICECUSTOMEVENT:
            if (IsEqualGUID(&event_data->u.DeviceHandle.EventGuid, &WP_GUID_HCI_EVENT)
                && event_data->u.DeviceHandle.DataSize >= 10) {
                const uint8_t *hci = event_data->u.DeviceHandle.Data;
                if (hci[8] == 1u) {
                    uint64_t addr = 0;
                    memcpy(&addr, hci, sizeof(addr));
                    on_acl(link, addr, hci[9] != 0);
                }
            }
            break;
        case CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL:
            if (IsEqualGUID(&event_data->u.DeviceInterface.ClassGuid, &WP_GUID_RADIO_INTERFACE)) {
                enqueue_work(link, WORK_ADD_RADIO, event_data->u.DeviceInterface.SymbolicLink, NULL);
            }
            break;
        case CM_NOTIFY_ACTION_DEVICEINSTANCEENUMERATED:
        case CM_NOTIFY_ACTION_DEVICEINSTANCESTARTED:
        case CM_NOTIFY_ACTION_DEVICEINSTANCEREMOVED: {
            const wchar_t *id = event_data->u.DeviceInstance.InstanceId;
            size_t plen = wcslen(WP_AAP_SERVICE_PREFIX_W);
            if (_wcsnicmp(id, WP_AAP_SERVICE_PREFIX_W, plen) != 0) break;
            enqueue_work(link,
                         action == CM_NOTIFY_ACTION_DEVICEINSTANCEREMOVED ? WORK_REMOVE_DEVICE : WORK_ADD_DEVICE,
                         id, NULL);
            break;
        }
        case CM_NOTIFY_ACTION_DEVICEREMOVECOMPLETE:
            enqueue_work(link, WORK_REMOVE_RADIO, NULL, notify);
            break;
        default:
            break;
    }
    return ERROR_SUCCESS;
}

static void add_radio(wp_bt_link_t *link, const wchar_t *path) {
    uint64_t *up_addrs = NULL;
    size_t up_count = 0;
    wp_bt_link_callbacks_t cbs = {0};

    EnterCriticalSection(&link->lock);
    if (link->disposed) {
        LeaveCriticalSection(&link->lock);
        return;
    }
    for (size_t i = 0; i < link->radio_count; i++) {
        if (wp_weq_ci(link->radios[i].path, path)) {
            LeaveCriticalSection(&link->lock);
            return;
        }
    }
    HCMNOTIFICATION notify = wp_native_register_handle_notify(path, link, on_cm_notify);
    if (notify) {
        if (link->radio_count == link->radio_cap) {
            size_t new_cap = link->radio_cap == 0 ? 4 : link->radio_cap * 2;
            radio_entry_t *tmp = (radio_entry_t *)realloc(link->radios, new_cap * sizeof(radio_entry_t));
            if (tmp) {
                link->radios = tmp;
                link->radio_cap = new_cap;
            }
        }
        if (link->radio_count < link->radio_cap) {
            link->radios[link->radio_count].path = wp_wcsdup(path);
            link->radios[link->radio_count].notify = notify;
            link->radio_count++;
        } else {
            wp_native_unregister_notify(notify);
            notify = NULL;
        }
    }
    if (link->dev_count > 0) {
        up_addrs = (uint64_t *)calloc(link->dev_count, sizeof(uint64_t));
        if (up_addrs) {
            for (size_t i = 0; i < link->dev_count; i++) {
                char tmp_name[248];
                if (!link->devices[i].up && query_device(link->devices[i].address, tmp_name)) {
                    link->devices[i].up = true;
                    up_addrs[up_count++] = link->devices[i].address;
                }
            }
        }
    }
    cbs = link->cbs;
    LeaveCriticalSection(&link->lock);

    WP_LOG_INFO("link", "radio added, HCI notify=%d, links found up=%zu", notify ? 1 : 0, up_count);
    for (size_t i = 0; i < up_count; i++) {
        if (cbs.on_link_changed) cbs.on_link_changed(cbs.ctx, up_addrs[i], true);
    }
    free(up_addrs);
}

static void remove_radio(wp_bt_link_t *link, HCMNOTIFICATION notify) {
    uint64_t *down_addrs = NULL;
    size_t down_count = 0;
    bool found = false;
    wp_bt_link_callbacks_t cbs = {0};

    EnterCriticalSection(&link->lock);
    if (link->disposed) {
        LeaveCriticalSection(&link->lock);
        return;
    }
    for (size_t i = 0; i < link->radio_count; i++) {
        if (link->radios[i].notify == notify) {
            free(link->radios[i].path);
            if (i + 1 < link->radio_count) {
                link->radios[i] = link->radios[link->radio_count - 1];
            }
            link->radio_count--;
            found = true;
            break;
        }
    }
    if (!found) {
        LeaveCriticalSection(&link->lock);
        return;
    }
    if (link->dev_count > 0) {
        down_addrs = (uint64_t *)calloc(link->dev_count, sizeof(uint64_t));
        if (down_addrs) {
            for (size_t i = 0; i < link->dev_count; i++) {
                char tmp_name[248];
                if (link->devices[i].up && !query_device(link->devices[i].address, tmp_name)) {
                    link->devices[i].up = false;
                    down_addrs[down_count++] = link->devices[i].address;
                }
            }
        }
    }
    cbs = link->cbs;
    LeaveCriticalSection(&link->lock);

    wp_native_unregister_notify(notify);
    WP_LOG_INFO("link", "radio removed, links now down=%zu", down_count);
    for (size_t i = 0; i < down_count; i++) {
        if (cbs.on_link_changed) cbs.on_link_changed(cbs.ctx, down_addrs[i], false);
    }
    free(down_addrs);
}

static void add_device(wp_bt_link_t *link, const wchar_t *instance_id, bool raise_events) {
    uint64_t addr = 0;
    if (!wp_mac_try_parse_interface_path_w(instance_id, &addr)) {
        WP_LOG_WARN("link", "AAP service device without an address");
        return;
    }

    bool up = false;
    bool added = false;
    char name[248] = {0};
    wp_bt_link_callbacks_t cbs = {0};

    EnterCriticalSection(&link->lock);
    if (link->disposed) {
        LeaveCriticalSection(&link->lock);
        return;
    }
    link_dev_entry_t *e = find_dev(link, addr, NULL);
    if (e) {
        bool dup = false;
        for (size_t i = 0; i < e->id_count; i++) {
            if (wp_weq_ci(e->instance_ids[i], instance_id)) { dup = true; break; }
        }
        if (!dup) {
            wchar_t **tmp = (wchar_t **)realloc(e->instance_ids, (e->id_count + 1) * sizeof(wchar_t *));
            if (tmp) {
                e->instance_ids = tmp;
                e->instance_ids[e->id_count++] = wp_wcsdup(instance_id);
            }
        }
        LeaveCriticalSection(&link->lock);
        return;
    }

    up = query_device(addr, name);
    if (link->dev_count == link->dev_cap) {
        size_t new_cap = link->dev_cap == 0 ? 4 : link->dev_cap * 2;
        link_dev_entry_t *tmp = (link_dev_entry_t *)realloc(link->devices, new_cap * sizeof(link_dev_entry_t));
        if (tmp) {
            link->devices = tmp;
            link->dev_cap = new_cap;
        }
    }
    if (link->dev_count < link->dev_cap) {
        link_dev_entry_t *ne = &link->devices[link->dev_count++];
        memset(ne, 0, sizeof(*ne));
        ne->address = addr;
        strncpy_s(ne->name, sizeof(ne->name), name, _TRUNCATE);
        ne->product_id = apple_product_id(instance_id);
        ne->up = up;
        ne->instance_ids = (wchar_t **)calloc(1, sizeof(wchar_t *));
        if (ne->instance_ids) {
            ne->instance_ids[0] = wp_wcsdup(instance_id);
            ne->id_count = 1;
        }
        added = true;
    }
    cbs = link->cbs;
    LeaveCriticalSection(&link->lock);

    if (added) {
        char mac[13];
        wp_mac_format(addr, mac);
        WP_LOG_INFO("link", "AAP service device %s %s \"%s\", link %s",
                    raise_events ? "added" : "present", mac, name, up ? "up" : "down");
        if (raise_events) {
            if (cbs.on_devices_changed) cbs.on_devices_changed(cbs.ctx);
            if (up && cbs.on_link_changed) cbs.on_link_changed(cbs.ctx, addr, true);
        }
    }
}

static void remove_device(wp_bt_link_t *link, const wchar_t *instance_id) {
    uint64_t addr = 0;
    if (!wp_mac_try_parse_interface_path_w(instance_id, &addr)) return;

    bool removed = false;
    bool was_up = false;
    wp_bt_link_callbacks_t cbs = {0};

    EnterCriticalSection(&link->lock);
    size_t idx = 0;
    link_dev_entry_t *e = find_dev(link, addr, &idx);
    if (e) {
        for (size_t i = 0; i < e->id_count; i++) {
            if (wp_weq_ci(e->instance_ids[i], instance_id)) {
                free(e->instance_ids[i]);
                if (i + 1 < e->id_count) {
                    e->instance_ids[i] = e->instance_ids[e->id_count - 1];
                }
                e->id_count--;
                break;
            }
        }
        if (e->id_count == 0) {
            was_up = e->up;
            free_dev_entry(e);
            if (idx + 1 < link->dev_count) {
                link->devices[idx] = link->devices[link->dev_count - 1];
            }
            link->dev_count--;
            removed = true;
        }
    }
    cbs = link->cbs;
    LeaveCriticalSection(&link->lock);

    if (removed) {
        char mac[13];
        wp_mac_format(addr, mac);
        WP_LOG_INFO("link", "AAP service device removed %s, link was %s", mac, was_up ? "up" : "down");
        if (cbs.on_devices_changed) cbs.on_devices_changed(cbs.ctx);
        if (was_up && cbs.on_link_changed) cbs.on_link_changed(cbs.ctx, addr, false);
    }
}

static unsigned __stdcall worker_proc(void *param) {
    wp_bt_link_t *link = (wp_bt_link_t *)param;
    while (true) {
        EnterCriticalSection(&link->q_lock);
        while (!link->q_head && !link->stop_worker) {
            SleepConditionVariableCS(&link->q_cv, &link->q_lock, INFINITE);
        }
        work_item_t *item = link->q_head;
        if (item) {
            link->q_head = item->next;
            if (!link->q_head) link->q_tail = NULL;
        }
        bool done = (item == NULL && link->stop_worker);
        LeaveCriticalSection(&link->q_lock);

        if (done) break;
        if (!item) continue;

        switch (item->kind) {
            case WORK_ADD_RADIO:    add_radio(link, item->text); break;
            case WORK_REMOVE_RADIO: remove_radio(link, item->notify); break;
            case WORK_ADD_DEVICE:   add_device(link, item->text, true); break;
            case WORK_REMOVE_DEVICE: remove_device(link, item->text); break;
        }
        free(item->text);
        free(item);
    }
    return 0;
}

wp_bt_link_t *wp_bt_link_create(const wp_bt_link_callbacks_t *cbs) {
    wp_bt_link_t *link = (wp_bt_link_t *)calloc(1, sizeof(*link));
    if (!link) return NULL;
    InitializeCriticalSection(&link->lock);
    InitializeCriticalSection(&link->q_lock);
    InitializeConditionVariable(&link->q_cv);
    if (cbs) link->cbs = *cbs;
    return link;
}

void wp_bt_link_start(wp_bt_link_t *link) {
    if (!link) return;
    uintptr_t th = _beginthreadex(NULL, 0, worker_proc, link, 0, NULL);
    if (th != 0) link->worker = (HANDLE)th;

    link->radio_class_notify = wp_native_register_interface_notify(&WP_GUID_RADIO_INTERFACE, link, on_cm_notify);
    link->dev_inst_notify = wp_native_register_device_instance_notify(link, on_cm_notify);

    wchar_t **radios = NULL;
    size_t radio_count = 0;
    if (wp_native_get_interfaces(&WP_GUID_RADIO_INTERFACE, &radios, &radio_count)) {
        for (size_t i = 0; i < radio_count; i++) {
            add_radio(link, radios[i]);
        }
        wp_native_free_wstr_list(radios, radio_count);
    }

    wchar_t **ids = NULL;
    size_t id_count = 0;
    if (wp_native_get_present_device_ids(WP_AAP_SERVICE_PREFIX_W, &ids, &id_count)) {
        for (size_t i = 0; i < id_count; i++) {
            add_device(link, ids[i], false);
        }
        wp_native_free_wstr_list(ids, id_count);
    }
    WP_LOG_INFO("link", "start: radio notify=%d, AAP service device notify=%d",
                link->radio_class_notify ? 1 : 0, link->dev_inst_notify ? 1 : 0);
}

void wp_bt_link_destroy(wp_bt_link_t *link) {
    if (!link) return;

    HCMNOTIFICATION rcn = NULL;
    HCMNOTIFICATION din = NULL;
    HCMNOTIFICATION *radio_notifies = NULL;
    size_t rn_count = 0;

    EnterCriticalSection(&link->lock);
    link->disposed = true;
    rcn = link->radio_class_notify; link->radio_class_notify = NULL;
    din = link->dev_inst_notify; link->dev_inst_notify = NULL;
    if (link->radio_count > 0) {
        radio_notifies = (HCMNOTIFICATION *)calloc(link->radio_count, sizeof(HCMNOTIFICATION));
        if (radio_notifies) {
            for (size_t i = 0; i < link->radio_count; i++) {
                radio_notifies[rn_count++] = link->radios[i].notify;
                link->radios[i].notify = NULL;
            }
        }
    }
    LeaveCriticalSection(&link->lock);

    wp_native_unregister_notify(rcn);
    wp_native_unregister_notify(din);
    for (size_t i = 0; i < rn_count; i++) {
        wp_native_unregister_notify(radio_notifies[i]);
    }
    free(radio_notifies);

    EnterCriticalSection(&link->q_lock);
    link->stop_worker = true;
    WakeAllConditionVariable(&link->q_cv);
    LeaveCriticalSection(&link->q_lock);
    if (link->worker) {
        WaitForSingleObject(link->worker, INFINITE);
        CloseHandle(link->worker);
    }

    work_item_t *it = link->q_head;
    while (it) {
        work_item_t *next = it->next;
        free(it->text);
        free(it);
        it = next;
    }
    for (size_t i = 0; i < link->radio_count; i++) free(link->radios[i].path);
    free(link->radios);
    for (size_t i = 0; i < link->dev_count; i++) free_dev_entry(&link->devices[i]);
    free(link->devices);

    DeleteCriticalSection(&link->q_lock);
    DeleteCriticalSection(&link->lock);
    free(link);
}

bool wp_bt_link_is_up(wp_bt_link_t *link, uint64_t address) {
    if (!link) return false;
    EnterCriticalSection(&link->lock);
    link_dev_entry_t *e = find_dev(link, address, NULL);
    bool up = e && e->up;
    LeaveCriticalSection(&link->lock);
    return up;
}

bool wp_bt_link_is_listed(wp_bt_link_t *link, uint64_t address) {
    if (!link) return false;
    EnterCriticalSection(&link->lock);
    bool ok = find_dev(link, address, NULL) != NULL;
    LeaveCriticalSection(&link->lock);
    return ok;
}

uint64_t wp_bt_link_first_up(wp_bt_link_t *link) {
    if (!link) return 0;
    EnterCriticalSection(&link->lock);
    uint64_t addr = 0;
    for (size_t i = 0; i < link->dev_count; i++) {
        if (link->devices[i].up) {
            addr = link->devices[i].address;
            break;
        }
    }
    LeaveCriticalSection(&link->lock);
    return addr;
}

void wp_bt_link_recheck(wp_bt_link_t *link, uint64_t address) {
    if (!link) return;
    bool fire = false;
    bool up = false;
    wp_bt_link_callbacks_t cbs = {0};
    EnterCriticalSection(&link->lock);
    link_dev_entry_t *e = find_dev(link, address, NULL);
    if (e) {
        char tmp_name[248];
        up = query_device(address, tmp_name);
        if (e->up != up) {
            e->up = up;
            cbs = link->cbs;
            fire = true;
        }
    }
    LeaveCriticalSection(&link->lock);
    if (fire) {
        char mac[13];
        wp_mac_format(address, mac);
        WP_LOG_INFO("link", "recheck %s: link actually %s", mac, up ? "up" : "down");
        if (cbs.on_link_changed) cbs.on_link_changed(cbs.ctx, address, up);
    }
}

uint16_t wp_bt_link_product_id(wp_bt_link_t *link, uint64_t address) {
    if (!link) return 0;
    EnterCriticalSection(&link->lock);
    link_dev_entry_t *e = find_dev(link, address, NULL);
    uint16_t pid = e ? e->product_id : 0;
    LeaveCriticalSection(&link->lock);
    return pid;
}

bool wp_bt_link_snapshot(wp_bt_link_t *link, wp_link_device_t **out_list, size_t *out_count) {
    *out_list = NULL;
    *out_count = 0;
    if (!link) return false;
    EnterCriticalSection(&link->lock);
    size_t n = link->dev_count;
    wp_link_device_t *arr = NULL;
    if (n > 0) {
        arr = (wp_link_device_t *)calloc(n, sizeof(wp_link_device_t));
        if (!arr) {
            LeaveCriticalSection(&link->lock);
            return false;
        }
        for (size_t i = 0; i < n; i++) {
            arr[i].address = link->devices[i].address;
            strncpy_s(arr[i].name, sizeof(arr[i].name), link->devices[i].name, _TRUNCATE);
            arr[i].up = link->devices[i].up;
            arr[i].product_id = link->devices[i].product_id;
        }
    }
    LeaveCriticalSection(&link->lock);
    *out_list = arr;
    *out_count = n;
    return true;
}
