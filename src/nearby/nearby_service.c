#include "nearby/nearby_service.h"
#include "core/mac.h"
#include "core/native_win.h"
#include "common/log.h"
#include "xpods_native.h"
#include <process.h>

#define GONE_MS              45000u
#define LOST_RSSI            (-127)
#define MISS_LOG_INTERVAL_MS 10000u
#define MAX_RESOLVED_ADDRS   256
#define CONNECT_TIMEOUT_MS   10000u

typedef struct nearby_pair {
    uint64_t address;
    wp_proximity_keys_t keys;
    wp_aes_key_t irk_cipher;
    wp_aes_key_t enc_cipher;
    char name[248];
    bool has_model_number;
    char model_number[32];
    bool link_up;
    bool present;
    bool lid_open;
    bool case_open;
    bool bud_in_case;
    bool in_closed_case;
    wp_pod_batteries_t batteries;
    uint64_t last_seen_ms;
    int generation;
    bool has_offer;
    wp_nearby_offer_t offer;

    bool connect_waiting;
    bool connect_cancelled;
    uint64_t connect_seq;
} nearby_pair_t;

typedef struct rpa_cache_entry {
    uint64_t adv_addr;
    uint64_t pair_addr; /* 0 = not ours */
} rpa_cache_entry_t;

typedef struct connect_task_arg {
    wp_nearby_service_t *ns;
    uint64_t address;
    uint64_t seq;
} connect_task_arg_t;

struct wp_nearby_service {
    wp_conn_mgr_t *conn;
    wp_nearby_callbacks_t cbs;

    /* Lock order: never acquire scan_lock while holding lock. */
    CRITICAL_SECTION lock;
    CRITICAL_SECTION scan_lock;
    CRITICAL_SECTION refresh_lock;
    CONDITION_VARIABLE expiry_cv;

    nearby_pair_t *pairs;
    size_t pair_count;
    size_t pair_cap;

    rpa_cache_entry_t resolved[MAX_RESOLVED_ADDRS];
    size_t resolved_count;

    int generation;
    HCMNOTIFICATION radio_notify;
    HANDLE expiry_thread;
    HANDLE connect_ev;
    HANDLE attach_ev;
    uint64_t attach_ev_addr;
    bool disposed;

    int misses;
    uint64_t miss_window_start;
    int drops;
    uint64_t drop_window_start;

    volatile LONG active_threads;
};

static bool pair_is_nearby(const nearby_pair_t *p) {
    return p->present && !p->link_up && !p->in_closed_case;
}

static nearby_pair_t *find_pair_locked(wp_nearby_service_t *ns, uint64_t addr, size_t *out_idx) {
    for (size_t i = 0; i < ns->pair_count; i++) {
        if (ns->pairs[i].address == addr) {
            if (out_idx) *out_idx = i;
            return &ns->pairs[i];
        }
    }
    return NULL;
}

static void destroy_pair_ciphers(nearby_pair_t *p) {
    wp_prox_aes_destroy(&p->irk_cipher);
    wp_prox_aes_destroy(&p->enc_cipher);
}

static void raise_events(wp_nearby_service_t *ns, bool offers_changed, bool nearby_changed) {
    if (offers_changed && ns->cbs.on_offers_changed) ns->cbs.on_offers_changed(ns->cbs.ctx);
    if (nearby_changed && ns->cbs.on_nearby_changed) ns->cbs.on_nearby_changed(ns->cbs.ctx);
}

static void count_and_log(int *count, uint64_t *window_start, const char *what) {
    uint64_t now = wp_now_ms();
    if ((*count)++ == 0) *window_start = now;
    if (now - *window_start >= MISS_LOG_INTERVAL_MS) {
        WP_LOG_INFO("nearby", "%d proximity adverts %s in the last %llu ms",
                    *count, what, (unsigned long long)(now - *window_start));
        *count = 0;
    }
}

static bool set_link_up_locked(wp_nearby_service_t *ns, nearby_pair_t *p, bool up) {
    p->link_up = up;
    if (!up) {
        if (p->has_offer && (p->offer.state == WP_OFFER_CONNECTED || p->offer.state == WP_OFFER_BATTERY)) {
            p->has_offer = false;
            return true;
        }
        return false;
    }
    if (p->connect_waiting && ns->connect_ev) SetEvent(ns->connect_ev);
    if (p->has_offer && (p->offer.state == WP_OFFER_OFFER || p->offer.state == WP_OFFER_FAILED)) {
        p->offer.state = WP_OFFER_CONNECTED;
        return true;
    }
    return false;
}

static uint64_t resolve_rpa_locked(wp_nearby_service_t *ns, uint64_t adv_addr) {
    for (size_t i = 0; i < ns->resolved_count; i++) {
        if (ns->resolved[i].adv_addr == adv_addr) {
            return ns->resolved[i].pair_addr;
        }
    }
    uint64_t matched = 0;
    for (size_t i = 0; i < ns->pair_count; i++) {
        if (wp_prox_resolves(&ns->pairs[i].irk_cipher, adv_addr)) {
            matched = ns->pairs[i].address;
            break;
        }
    }
    if (ns->resolved_count >= MAX_RESOLVED_ADDRS) ns->resolved_count = 0;
    ns->resolved[ns->resolved_count].adv_addr = adv_addr;
    ns->resolved[ns->resolved_count].pair_addr = matched;
    ns->resolved_count++;
    return matched;
}

static bool update_pair_locked(wp_nearby_service_t *ns, nearby_pair_t *p, const uint8_t *data,
                               const wp_airpods_model_t *model, const wp_pod_batteries_t *bats) {
    char mac[13];
    wp_mac_format(p->address, mac);
    p->last_seen_ms = wp_now_ms();
    bool arrived = !p->present;
    if (arrived) {
        WP_LOG_INFO("nearby", "%s arrived (adverts seen), linkUp=%d", mac, (int)p->link_up);
        p->present = true;
        WakeConditionVariable(&ns->expiry_cv);
    }
    bool was_open = p->lid_open;
    bool prev_bud_in_case = p->bud_in_case;
    p->lid_open = wp_prox_is_lid_open(data);
    bool bud_in_case = wp_prox_is_bud_in_case(data);
    if (arrived || was_open != p->lid_open || bud_in_case != prev_bud_in_case) {
        WP_LOG_INFO("nearby", "%s lid %s, bud in case=%d, linkUp=%d",
                    mac, p->lid_open ? "open" : "closed", (int)bud_in_case, (int)p->link_up);
    }
    p->bud_in_case = bud_in_case;
    p->in_closed_case = !p->lid_open && wp_prox_are_both_in_case(data);

    bool case_opened = bud_in_case && p->lid_open && !p->case_open;
    if (bud_in_case) p->case_open = p->lid_open;

    if (p->has_offer) {
        bool connected = (p->offer.state == WP_OFFER_CONNECTED || p->offer.state == WP_OFFER_BATTERY);
        if (!p->offer.model.single_battery && !p->lid_open && p->offer.state != WP_OFFER_CONNECTING
            && (bud_in_case || !connected)) {
            WP_LOG_INFO("nearby", "offer %s removed: lid closed (was %d)", mac, (int)p->offer.state);
            p->has_offer = false;
            return true;
        }
        if (wp_pod_batteries_eq(&p->offer.batteries, bats)) return false;
        p->offer.batteries = *bats;
        return true;
    }

    if (p->link_up) {
        wp_ui_prefs_t ui = wp_settings_get_ui(wp_conn_mgr_get_settings(ns->conn));
        bool show_popup = !ui.has_show_case_popup || ui.show_case_popup;
        if (!case_opened || model->single_battery || !show_popup) return false;
        p->has_offer = true;
        p->offer.address = p->address;
        strncpy_s(p->offer.name, sizeof(p->offer.name), p->name, _TRUNCATE);
        p->offer.model = *model;
        p->offer.batteries = *bats;
        p->offer.state = WP_OFFER_BATTERY;
        WP_LOG_INFO("nearby", "%s case opened while connected: battery shown (%s)", mac, model->name);
        return true;
    }

    if (model->single_battery ? !arrived : (!p->lid_open || was_open || !bud_in_case)) {
        return false;
    }
    p->has_offer = true;
    p->offer.address = p->address;
    strncpy_s(p->offer.name, sizeof(p->offer.name), p->name, _TRUNCATE);
    p->offer.model = *model;
    p->offer.batteries = *bats;
    p->offer.state = WP_OFFER_OFFER;
    WP_LOG_INFO("nearby", "offer %s created (%s)", mac, model->name);
    return true;
}

static void __stdcall on_ble_advert(void *ctx, uint64_t address, uint8_t address_type,
                                    int16_t rssi, const uint8_t *data, uint32_t length) {
    wp_nearby_service_t *ns = (wp_nearby_service_t *)ctx;
    if (!ns || rssi == LOST_RSSI) return;
    if (!wp_prox_is_valid(address, address_type, data, (size_t)length)) return;

    bool changed = false;
    bool nearby_changed = false;
    uint64_t case_opened_addr = 0;

    EnterCriticalSection(&ns->lock);
    uint64_t paddr = resolve_rpa_locked(ns, address);
    nearby_pair_t *p = paddr != 0 ? find_pair_locked(ns, paddr, NULL) : NULL;
    if (!p) {
        count_and_log(&ns->misses, &ns->miss_window_start, "matched no paired AirPods");
        LeaveCriticalSection(&ns->lock);
        return;
    }

    const wp_airpods_model_t *model = NULL;
    if (p->has_offer) model = &p->offer.model;
    if (!model) model = wp_model_from_proximity_id(wp_prox_model_id(data));
    if (!model && p->has_model_number) model = wp_model_from_number(p->model_number);
    if (!model) model = wp_model_unknown();

    wp_pod_batteries_t prev_bat;
    memset(&prev_bat, 0, sizeof(prev_bat));
    if (p->present) prev_bat = p->batteries;

    wp_pod_batteries_t new_bat;
    if (!wp_prox_read_batteries(data, (size_t)length, &p->enc_cipher, model->single_battery, &prev_bat, &new_bat)) {
        count_and_log(&ns->drops, &ns->drop_window_start, "dropped (encrypted levels disagree)");
        LeaveCriticalSection(&ns->lock);
        return;
    }

    p->batteries = new_bat;
    bool was_nearby = pair_is_nearby(p);
    bool was_open = p->lid_open;
    bool was_bic = p->bud_in_case;
    changed = update_pair_locked(ns, p, data, model, &new_bat);
    nearby_changed = (pair_is_nearby(p) != was_nearby);
    const wp_airpods_model_t *pm = p->has_model_number ? wp_model_from_number(p->model_number) : NULL;
    if (((!was_open && p->lid_open) || (was_bic && !p->bud_in_case)) && !(pm && pm->single_battery)) {
        case_opened_addr = p->address;
    }
    LeaveCriticalSection(&ns->lock);

    raise_events(ns, changed, nearby_changed);
    if (case_opened_addr != 0 && ns->cbs.on_case_opened) {
        ns->cbs.on_case_opened(ns->cbs.ctx, case_opened_addr);
    }
}

static void restart_scan(wp_nearby_service_t *ns) {
    EnterCriticalSection(&ns->scan_lock);
    if (!ns->disposed) {
        wpn_ble_stop();
        int32_t hr = wpn_ble_start(on_ble_advert, ns);
        WP_LOG_INFO("nearby", "BLE watcher restarted, hr=0x%08X", (unsigned)hr);
    }
    LeaveCriticalSection(&ns->scan_lock);
}

static unsigned __stdcall restart_scan_thread(void *param) {
    wp_nearby_service_t *ns = (wp_nearby_service_t *)param;
    restart_scan(ns);
    InterlockedDecrement(&ns->active_threads);
    return 0;
}

static void queue_restart_scan(wp_nearby_service_t *ns) {
    InterlockedIncrement(&ns->active_threads);
    uintptr_t th = _beginthreadex(NULL, 0, restart_scan_thread, ns, 0, NULL);
    if (th != 0) CloseHandle((HANDLE)th);
    else InterlockedDecrement(&ns->active_threads);
}

static DWORD CALLBACK on_radio_notify(HCMNOTIFICATION notify, PVOID ctx, CM_NOTIFY_ACTION action,
                                      PCM_NOTIFY_EVENT_DATA event_data, DWORD event_data_size) {
    (void)notify; (void)event_data; (void)event_data_size;
    wp_nearby_service_t *ns = (wp_nearby_service_t *)ctx;
    if (ns && action == CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL) {
        queue_restart_scan(ns);
    }
    return ERROR_SUCCESS;
}

static void refresh_pairs(wp_nearby_service_t *ns) {
    wp_known_device_t *devs = NULL;
    size_t count = 0;
    if (!wp_conn_mgr_get_devices(ns->conn, &devs, &count)) {
        return;
    }
    wp_settings_t *settings = wp_conn_mgr_get_settings(ns->conn);

    bool changed = false;
    bool nearby_changed = false;

    EnterCriticalSection(&ns->refresh_lock);
    EnterCriticalSection(&ns->lock);
    int gen = ++ns->generation;
    bool keys_changed = false;

    for (size_t i = 0; i < count; i++) {
        wp_proximity_keys_t keys;
        if (!wp_settings_get_keys(settings, devs[i].address, &keys)) continue;

        nearby_pair_t *p = find_pair_locked(ns, devs[i].address, NULL);
        if (!p) {
            if (ns->pair_count == ns->pair_cap) {
                size_t nc = ns->pair_cap == 0 ? 4 : ns->pair_cap * 2;
                nearby_pair_t *tmp = (nearby_pair_t *)realloc(ns->pairs, nc * sizeof(nearby_pair_t));
                if (!tmp) continue;
                ns->pairs = tmp;
                ns->pair_cap = nc;
            }
            p = &ns->pairs[ns->pair_count++];
            memset(p, 0, sizeof(*p));
            p->address = devs[i].address;
            wp_prox_aes_init_irk(&p->irk_cipher, keys.irk);
            wp_prox_aes_init_enc(&p->enc_cipher, keys.enc_key);
            p->keys = keys;
            keys_changed = true;
        } else if (memcmp(&p->keys, &keys, sizeof(keys)) != 0) {
            destroy_pair_ciphers(p);
            wp_prox_aes_init_irk(&p->irk_cipher, keys.irk);
            wp_prox_aes_init_enc(&p->enc_cipher, keys.enc_key);
            p->keys = keys;
            keys_changed = true;
        }
        p->generation = gen;
        p->has_model_number = devs[i].has_model_number;
        strncpy_s(p->model_number, sizeof(p->model_number), devs[i].model_number, _TRUNCATE);
        if (strcmp(p->name, devs[i].name) != 0) {
            strncpy_s(p->name, sizeof(p->name), devs[i].name, _TRUNCATE);
            if (p->has_offer) {
                strncpy_s(p->offer.name, sizeof(p->offer.name), devs[i].name, _TRUNCATE);
                changed = true;
            }
        }
        bool was_nearby = pair_is_nearby(p);
        changed = set_link_up_locked(ns, p, devs[i].link_up) || changed;
        nearby_changed = (pair_is_nearby(p) != was_nearby) || nearby_changed;
    }

    for (size_t i = 0; i < ns->pair_count;) {
        if (ns->pairs[i].generation != gen) {
            changed = ns->pairs[i].has_offer || changed;
            nearby_changed = pair_is_nearby(&ns->pairs[i]) || nearby_changed;
            destroy_pair_ciphers(&ns->pairs[i]);
            ns->pairs[i] = ns->pairs[ns->pair_count - 1];
            ns->pair_count--;
            keys_changed = true;
        } else {
            i++;
        }
    }
    if (keys_changed) ns->resolved_count = 0;
    LeaveCriticalSection(&ns->lock);
    free(devs);
    LeaveCriticalSection(&ns->refresh_lock);

    raise_events(ns, changed, nearby_changed);
}

static unsigned __stdcall expiry_thread_proc(void *param) {
    wp_nearby_service_t *ns = (wp_nearby_service_t *)param;
    while (true) {
        bool changed = false;
        bool nearby_changed = false;
        DWORD wait_ms = INFINITE;

        EnterCriticalSection(&ns->lock);
        if (ns->disposed) {
            LeaveCriticalSection(&ns->lock);
            break;
        }
        uint64_t now = wp_now_ms();
        uint64_t next_due = UINT64_MAX;
        for (size_t i = 0; i < ns->pair_count; i++) {
            nearby_pair_t *p = &ns->pairs[i];
            if (!p->present) continue;
            uint64_t due = p->last_seen_ms + GONE_MS;
            if (due > now) {
                if (due < next_due) next_due = due;
                continue;
            }
            nearby_changed = pair_is_nearby(p) || nearby_changed;
            p->present = false;
            p->lid_open = false;
            p->case_open = false;
            if (p->has_offer && (p->offer.state == WP_OFFER_OFFER || p->offer.state == WP_OFFER_FAILED || p->offer.state == WP_OFFER_BATTERY)) {
                p->has_offer = false;
                changed = true;
            }
        }
        if (next_due != UINT64_MAX) wait_ms = (DWORD)(next_due - now);
        SleepConditionVariableCS(&ns->expiry_cv, &ns->lock, wait_ms);
        LeaveCriticalSection(&ns->lock);

        raise_events(ns, changed, nearby_changed);
    }
    return 0;
}

static void on_cm_link_changed(void *ctx, uint64_t addr, bool up) {
    wp_nearby_service_t *ns = (wp_nearby_service_t *)ctx;
    bool changed = false;
    bool nearby_changed = false;
    EnterCriticalSection(&ns->lock);
    nearby_pair_t *p = find_pair_locked(ns, addr, NULL);
    if (p) {
        bool was_nearby = pair_is_nearby(p);
        changed = set_link_up_locked(ns, p, up);
        nearby_changed = (pair_is_nearby(p) != was_nearby);
    }
    LeaveCriticalSection(&ns->lock);
    raise_events(ns, changed, nearby_changed);
    if (up) queue_restart_scan(ns);
}

static void on_cm_devices_changed(void *ctx) {
    refresh_pairs((wp_nearby_service_t *)ctx);
}

static void on_cm_attached(void *ctx, wp_aap_session_t *s) {
    wp_nearby_service_t *ns = (wp_nearby_service_t *)ctx;
    EnterCriticalSection(&ns->lock);
    if (ns->attach_ev_addr == wp_aap_session_address(s)) {
        SetEvent(ns->attach_ev);
    }
    LeaveCriticalSection(&ns->lock);
}

static unsigned __stdcall connect_thread_proc(void *param) {
    connect_task_arg_t *arg = (connect_task_arg_t *)param;
    wp_nearby_service_t *ns = arg->ns;
    uint64_t addr = arg->address;
    uint64_t seq = arg->seq;
    free(arg);

    uint64_t deadline = wp_now_ms() + CONNECT_TIMEOUT_MS;
    wpn_bt_connect_audio(addr);

    wp_offer_state_t result = WP_OFFER_FAILED;
    uint64_t now = wp_now_ms();
    uint32_t rem = deadline > now ? (uint32_t)(deadline - now) : 0;
    if (WaitForSingleObject(ns->connect_ev, rem) == WAIT_OBJECT_0) {
        bool attached = wp_conn_mgr_connect(ns->conn, addr);
        if (!attached) {
            now = wp_now_ms();
            rem = deadline > now ? (uint32_t)(deadline - now) : 0;
            if (wp_conn_mgr_get_session_address(ns->conn) == addr
                || WaitForSingleObject(ns->attach_ev, rem) == WAIT_OBJECT_0) {
                attached = true;
            }
        }
        if (attached) result = WP_OFFER_CONNECTED;
    }

    bool changed = false;
    EnterCriticalSection(&ns->lock);
    nearby_pair_t *p = find_pair_locked(ns, addr, NULL);
    if (p && p->connect_waiting && p->connect_seq == seq && !p->connect_cancelled && p->has_offer) {
        p->connect_waiting = false;
        p->offer.state = result;
        changed = true;
    }
    LeaveCriticalSection(&ns->lock);
    raise_events(ns, changed, false);
    InterlockedDecrement(&ns->active_threads);
    return 0;
}

wp_nearby_service_t *wp_nearby_create(wp_conn_mgr_t *conn, const wp_nearby_callbacks_t *cbs) {
    wp_nearby_service_t *ns = (wp_nearby_service_t *)calloc(1, sizeof(*ns));
    if (!ns) return NULL;
    ns->conn = conn;
    if (cbs) ns->cbs = *cbs;
    InitializeCriticalSection(&ns->lock);
    InitializeCriticalSection(&ns->scan_lock);
    InitializeCriticalSection(&ns->refresh_lock);
    InitializeConditionVariable(&ns->expiry_cv);
    ns->connect_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    ns->attach_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    return ns;
}

void wp_nearby_start(wp_nearby_service_t *ns) {
    if (!ns) return;
    WP_LOG_INFO("nearby", "start");
    wp_conn_listener_t l;
    memset(&l, 0, sizeof(l));
    l.on_link_changed = on_cm_link_changed;
    l.on_devices_changed = on_cm_devices_changed;
    l.on_attached = on_cm_attached;
    l.ctx = ns;
    wp_conn_mgr_add_listener(ns->conn, &l);

    refresh_pairs(ns);
    uintptr_t th = _beginthreadex(NULL, 0, expiry_thread_proc, ns, 0, NULL);
    if (th != 0) ns->expiry_thread = (HANDLE)th;
    ns->radio_notify = wp_native_register_interface_notify(&WP_GUID_RADIO_INTERFACE, ns, on_radio_notify);
    queue_restart_scan(ns);
}

void wp_nearby_destroy(wp_nearby_service_t *ns) {
    if (!ns) return;
    wp_conn_mgr_remove_listener(ns->conn, ns);
    wp_native_unregister_notify(ns->radio_notify);
    ns->radio_notify = NULL;

    EnterCriticalSection(&ns->scan_lock);
    ns->disposed = true;
    wpn_ble_stop();
    LeaveCriticalSection(&ns->scan_lock);

    EnterCriticalSection(&ns->lock);
    for (size_t i = 0; i < ns->pair_count; i++) {
        ns->pairs[i].connect_cancelled = true;
    }
    SetEvent(ns->connect_ev);
    SetEvent(ns->attach_ev);
    WakeAllConditionVariable(&ns->expiry_cv);
    LeaveCriticalSection(&ns->lock);

    if (ns->expiry_thread) {
        WaitForSingleObject(ns->expiry_thread, INFINITE);
        CloseHandle(ns->expiry_thread);
    }
    while (InterlockedCompareExchange(&ns->active_threads, 0, 0) > 0) {
        Sleep(10);
    }

    for (size_t i = 0; i < ns->pair_count; i++) destroy_pair_ciphers(&ns->pairs[i]);
    free(ns->pairs);
    CloseHandle(ns->connect_ev);
    CloseHandle(ns->attach_ev);
    DeleteCriticalSection(&ns->refresh_lock);
    DeleteCriticalSection(&ns->scan_lock);
    DeleteCriticalSection(&ns->lock);
    free(ns);
}

bool wp_nearby_is_nearby(wp_nearby_service_t *ns, uint64_t address) {
    if (!ns) return false;
    EnterCriticalSection(&ns->lock);
    nearby_pair_t *p = find_pair_locked(ns, address, NULL);
    bool r = p && pair_is_nearby(p);
    LeaveCriticalSection(&ns->lock);
    return r;
}

bool wp_nearby_get_offers(wp_nearby_service_t *ns, wp_nearby_offer_t **out_offers, size_t *out_count) {
    *out_offers = NULL;
    *out_count = 0;
    if (!ns) return false;
    EnterCriticalSection(&ns->lock);
    size_t count = 0;
    for (size_t i = 0; i < ns->pair_count; i++) {
        if (ns->pairs[i].has_offer) count++;
    }
    wp_nearby_offer_t *arr = count > 0 ? (wp_nearby_offer_t *)calloc(count, sizeof(*arr)) : NULL;
    if (count > 0 && !arr) {
        LeaveCriticalSection(&ns->lock);
        return false;
    }
    size_t idx = 0;
    for (size_t i = 0; i < ns->pair_count; i++) {
        if (ns->pairs[i].has_offer) arr[idx++] = ns->pairs[i].offer;
    }
    LeaveCriticalSection(&ns->lock);
    *out_offers = arr;
    *out_count = count;
    return true;
}

void wp_nearby_connect(wp_nearby_service_t *ns, uint64_t address) {
    if (!ns) return;
    uint64_t seq = 0;
    bool start = false;
    EnterCriticalSection(&ns->lock);
    nearby_pair_t *p = find_pair_locked(ns, address, NULL);
    if (p && p->has_offer && (p->offer.state == WP_OFFER_OFFER || p->offer.state == WP_OFFER_FAILED)) {
        p->offer.state = WP_OFFER_CONNECTING;
        p->connect_waiting = true;
        p->connect_cancelled = false;
        seq = ++p->connect_seq;
        ResetEvent(ns->connect_ev);
        ResetEvent(ns->attach_ev);
        ns->attach_ev_addr = address;
        if (p->link_up) SetEvent(ns->connect_ev);
        start = true;
    }
    LeaveCriticalSection(&ns->lock);
    if (!start) return;

    raise_events(ns, true, false);
    connect_task_arg_t *arg = (connect_task_arg_t *)calloc(1, sizeof(*arg));
    if (!arg) return;
    arg->ns = ns;
    arg->address = address;
    arg->seq = seq;
    InterlockedIncrement(&ns->active_threads);
    uintptr_t th = _beginthreadex(NULL, 0, connect_thread_proc, arg, 0, NULL);
    if (th != 0) CloseHandle((HANDLE)th);
    else {
        free(arg);
        InterlockedDecrement(&ns->active_threads);
    }
}

void wp_nearby_cancel_connect(wp_nearby_service_t *ns) {
    if (!ns) return;
    bool changed = false;
    EnterCriticalSection(&ns->lock);
    for (size_t i = 0; i < ns->pair_count; i++) {
        nearby_pair_t *p = &ns->pairs[i];
        if (p->connect_waiting && p->has_offer) {
            p->connect_waiting = false;
            p->connect_cancelled = true;
            p->offer.state = WP_OFFER_OFFER;
            changed = true;
        }
    }
    SetEvent(ns->connect_ev);
    LeaveCriticalSection(&ns->lock);
    raise_events(ns, changed, false);
}

void wp_nearby_dismiss(wp_nearby_service_t *ns, uint64_t address) {
    if (!ns) return;
    bool changed = false;
    EnterCriticalSection(&ns->lock);
    nearby_pair_t *p = find_pair_locked(ns, address, NULL);
    if (p && p->has_offer) {
        p->connect_waiting = false;
        p->connect_cancelled = true;
        p->has_offer = false;
        changed = true;
    }
    SetEvent(ns->connect_ev);
    LeaveCriticalSection(&ns->lock);
    raise_events(ns, changed, false);
}
