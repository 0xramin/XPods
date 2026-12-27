#include "common/win32_sync.h"
#include "common/log.h"
#include "service/engine.h"
#include "service/updater.h"
#include "service/radio_driver.h"
#include "service/winusb_io.h"
#include "service/usbip.h"
#include "service/hci_proxy.h"
#include "service/radio_link.h"
#include "service/mic_device.h"
#include "service/pipes.h"
#include <bcrypt.h>
#include <process.h>

#define WP_FAILURE_WINDOW_MS        (10u * 60u * 1000u)
#define WP_HEALTHY_SESSION_MS       (60u * 1000u)
#define WP_VIRTUAL_CHECK_MS         (30u * 1000u)
#define WP_RESUME_WATCH_MS          (20u * 1000u)
#define WP_UNANSWERED_LIMIT_MS      3000u
#define WP_REALTEK_MFG              0x005Du
#define WP_MAX_ADAPTER_RESETS       3
#define WP_ADAPTER_RESET_WINDOW_MS  (24ULL * 60ULL * 60ULL * 1000ULL)
#define WP_HD_VOICE_KEY_W           WP_SVC_STATE_KEY_W L"\\HdVoice"
#define WP_MIC_NAMES_KEY_W          WP_SVC_STATE_KEY_W L"\\MicNames"

static bool reg_flag_get(const wchar_t *name) {
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    DWORD type = 0, val = 0, sz = sizeof(val);
    bool ok = (RegQueryValueExW(h, name, NULL, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS && type == REG_DWORD && val == 1u);
    RegCloseKey(h);
    return ok;
}

static void reg_flag_set(const wchar_t *name, bool on) {
    HKEY h = NULL;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL) != ERROR_SUCCESS) return;
    DWORD val = on ? 1u : 0u;
    RegSetValueExW(h, name, 0, REG_DWORD, (const BYTE *)&val, sizeof(val));
    RegCloseKey(h);
}

bool wp_engine_get_guard_tripped(void) { return reg_flag_get(L"GuardTripped"); }
void wp_engine_set_guard_tripped(bool on) { reg_flag_set(L"GuardTripped", on); }
bool wp_engine_get_uninstalling(void) { return reg_flag_get(L"Uninstalling"); }
void wp_engine_set_uninstalling(bool on) { reg_flag_set(L"Uninstalling", on); }
bool wp_engine_get_waits_for_restart(void) { return reg_flag_get(L"WaitsForRestart"); }
void wp_engine_set_waits_for_restart(bool on) { reg_flag_set(L"WaitsForRestart", on); }
bool wp_engine_get_keep_adapter_on_stop(void) { return reg_flag_get(L"KeepAdapterOnStop"); }
void wp_engine_set_keep_adapter_on_stop(bool on) { reg_flag_set(L"KeepAdapterOnStop", on); }

bool wp_engine_hd_voice_on(uint64_t address) {
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_HD_VOICE_KEY_W, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    wchar_t valname[16];
    swprintf(valname, WP_ARRAY_LEN(valname), L"%012llX", (unsigned long long)(address & 0xFFFFFFFFFFFFULL));
    DWORD type = 0, val = 0, sz = sizeof(val);
    bool on = (RegQueryValueExW(h, valname, NULL, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS && type == REG_DWORD && val == 1u);
    RegCloseKey(h);
    return on;
}

static bool give_back_unplugged(const wchar_t *id) {
    if (!wp_radio_bound_to_winusb(id)) return true;
    if (!wp_engine_get_uninstalling()) return false;
    if (wp_radio_mark_for_reinstall(id)) {
        WP_LOG_INFO("radio", "unplugged adapter marked for native driver reinstall");
        return true;
    }
    WP_LOG_WARN("radio", "unplugged adapter still on WinUSB and could not be marked for reinstall");
    return false;
}

static bool restore_others(const wchar_t *keep) {
    bool restored = true;
    wp_str_list_t bound;
    wp_radio_get_bound_instances(&bound);
    for (size_t i = 0; i < bound.count; i++) {
        const wchar_t *b = bound.items[i];
        if ((keep && keep[0] && wp_weq_ci(b, keep)) || !wp_radio_bound_to_winusb(b)) continue;
        if (!wp_radio_is_present(b)) {
            if (!give_back_unplugged(b)) restored = false;
            continue;
        }
        bool reboot = false;
        DWORD err = 0;
        if (wp_radio_restore_native(b, &reboot, &err)) {
            if (reboot) wp_radio_cycle_port(b);
        } else {
            WP_LOG_ERROR("radio", "restore native failed on other instance: error %lu", err);
            restored = false;
        }
    }
    wp_str_list_free(&bound);
    return restored;
}

bool wp_engine_restore_native(void) {
    wchar_t stored[WP_RADIO_ID_CAP] = {0};
    bool has_stored = wp_radio_get_stored_instance(stored);
    bool restored = restore_others(has_stored ? stored : NULL);
    if (!has_stored) return restored;
    if (!wp_radio_is_present(stored)) return give_back_unplugged(stored) && restored;

    wp_str_list_t others;
    wp_radio_other_instances(stored, &others);
    bool uninstalling = wp_engine_get_uninstalling();
    int forgotten = 0;
    for (size_t i = 0; i < others.count; i++) {
        for (int w = 0; w < 50 && wp_radio_is_present(others.items[i]); w++) Sleep(100);
        if (wp_radio_is_present(others.items[i])) {
            WP_LOG_WARN("radio", "virtual adapter still present before native restore");
        }
        if (uninstalling) {
            forgotten += wp_radio_forget_hidden_subtree(others.items[i], false, true);
        }
    }
    wp_str_list_free(&others);
    if (uninstalling) {
        wp_mic_forget_all_devnodes();
        WP_LOG_INFO("radio", "forgot %d hidden audio nodes of virtual adapter", forgotten);
    }

    if (!wp_radio_is_on_winusb(stored)) return restored;
    int carried = wp_radio_carry_le_device_ids();
    if (carried > 0) WP_LOG_INFO("radio", "carried Device IDs of %d LE devices", carried);

    bool reboot = false;
    DWORD err = 0;
    if (!wp_radio_restore_native(stored, &reboot, &err)) {
        WP_LOG_ERROR("radio", "restoring native driver failed: error %lu", err);
        return false;
    }
    if (reboot || wp_engine_get_uninstalling()) wp_radio_cycle_port(stored);
    return restored;
}

struct wp_engine {
    wp_hci_proxy_t *hci;
    wp_pipe_servers_t *pipes;
    wp_updater_t *updater;
    wp_usbip_server_t *server;
    wp_cm_watch_t *removed_watch;

    SRWLOCK lock;
    SRWLOCK bind_lock;
    wp_service_state_t state;
    char detail[256];

    HANDLE stop_event;
    HANDLE retry_event;
    HANDLE running_event;
    HANDLE mic_changed_event;
    HANDLE supervisor_thread;
    HANDLE mic_thread;
    HANDLE unused_thread;
    volatile LONG stopping;
    volatile LONG shutting_down;
    volatile LONG suspended;
    volatile LONG resume_restart;
    volatile LONG virtual_failed;
    volatile LONG bus_ids;
    bool relaunched;

    wp_radio_link_t *link;
    int radio_port;
    char radio_bus[32];
    wp_mic_device_t *mic;
    SOCKET mic_client;
    int mic_port;

    bool has_mic_wanted;
    uint64_t mic_addr;
    char mic_name[128];
    bool mic_hd;

    uint64_t adapter_resets[WP_MAX_ADAPTER_RESETS];
    size_t reset_count;

    volatile LONG trouble_flag;
    char trouble_reason[64];

    volatile LONG active_helpers;
    HANDLE helpers_done_ev;
};

static bool engine_helper_enter(wp_engine_t *e) {
    if (!e || InterlockedCompareExchange(&e->stopping, 0, 0) != 0) return false;
    if (InterlockedIncrement(&e->active_helpers) == 1 && e->helpers_done_ev) {
        ResetEvent(e->helpers_done_ev);
    }
    if (InterlockedCompareExchange(&e->stopping, 0, 0) != 0) {
        if (InterlockedDecrement(&e->active_helpers) == 0 && e->helpers_done_ev) {
            SetEvent(e->helpers_done_ev);
        }
        return false;
    }
    return true;
}

static void engine_helper_leave(wp_engine_t *e) {
    if (!e) return;
    if (InterlockedDecrement(&e->active_helpers) == 0 && e->helpers_done_ev) {
        SetEvent(e->helpers_done_ev);
    }
}

static void set_state(wp_engine_t *e, wp_service_state_t st, const char *detail);
static void detach_mic(wp_engine_t *e);
static void start_running(wp_engine_t *e);

static void make_serial(const wchar_t *instance_id, char out[32]) {
    wchar_t upper[WP_RADIO_ID_CAP];
    wcsncpy_s(upper, WP_RADIO_ID_CAP, instance_id, _TRUNCATE);
    _wcsupr_s(upper, WP_RADIO_ID_CAP);
    char u8[512];
    int ulen = wp_wide_to_utf8(upper, u8, (int)sizeof(u8));

    BCRYPT_ALG_HANDLE alg = NULL;
    uint8_t hash[32] = {0};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0) {
        BCryptHash(alg, NULL, 0, (PUCHAR)u8, (ULONG)ulen, hash, sizeof(hash));
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    strcpy_s(out, 32, "XPODS");
    for (int i = 0; i < 8; i++) snprintf(out + 5 + i * 2, 3, "%02X", hash[i]);
}

static bool known_mic_name(uint64_t addr, char out[128]) {
    out[0] = '\0';
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_MIC_NAMES_KEY_W, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    char ser[32];
    wp_mic_serial_of(addr, ser);
    wchar_t serw[32], nw[128] = {0};
    wp_utf8_to_wide(ser, serw, 32);
    DWORD type = 0, sz = sizeof(nw);
    bool ok = (RegQueryValueExW(h, serw, NULL, &type, (LPBYTE)nw, &sz) == ERROR_SUCCESS && type == REG_SZ && nw[0]);
    RegCloseKey(h);
    if (ok) wp_wide_to_utf8(nw, out, 128);
    return ok;
}

static void next_bus_id(wp_engine_t *e, char out[32]) {
    LONG id = InterlockedIncrement(&e->bus_ids);
    snprintf(out, 32, "1-%ld", id);
}

static void set_state(wp_engine_t *e, wp_service_state_t st, const char *detail) {
    const char *d = detail ? detail : "";
    bool changed = false;
    bool relaunch = false;
    AcquireSRWLockExclusive(&e->lock);
    if (e->state != st || strcmp(e->detail, d) != 0) {
        e->state = st;
        strncpy_s(e->detail, sizeof(e->detail), d, _TRUNCATE);
        changed = true;
    }
    if (st != WP_SVC_STARTING && st != WP_SVC_UPDATING && !e->relaunched) {
        e->relaunched = true;
        relaunch = true;
    }
    ReleaseSRWLockExclusive(&e->lock);

    if (changed) {
        WP_LOG_INFO("engine", "state %d %s", (int)st, d);
        if (st == WP_SVC_RUNNING) SetEvent(e->running_event);
        else ResetEvent(e->running_event);
        wp_pipe_servers_broadcast_status(e->pipes, st, d);
    }
    if (relaunch) wp_updater_relaunch_app();
}

static bool wait_retry(wp_engine_t *e, DWORD ms) {
    HANDLE waits[2] = { e->retry_event, e->stop_event };
    DWORD wr = WaitForMultipleObjects(2, waits, FALSE, ms);
    ResetEvent(e->retry_event);
    return wr == WAIT_OBJECT_0;
}

static void restore_unused(wp_engine_t *e) {
    AcquireSRWLockExclusive(&e->bind_lock);
    if (!InterlockedCompareExchange(&e->stopping, 0, 0)) {
        wchar_t stored[WP_RADIO_ID_CAP] = {0};
        bool keep = !wp_engine_get_guard_tripped() && wp_usbip_client_installed() && wp_radio_get_stored_instance(stored);
        if (!keep || wp_radio_is_present(stored)) {
            restore_others(keep ? stored : NULL);
        }
    }
    ReleaseSRWLockExclusive(&e->bind_lock);
}

static void detach_mic(wp_engine_t *e) {
    AcquireSRWLockExclusive(&e->lock);
    SOCKET c = e->mic_client;
    int port = e->mic_port;
    e->mic_client = INVALID_SOCKET;
    e->mic_port = 0;
    ReleaseSRWLockExclusive(&e->lock);
    if (port != 0) wp_usbip_detach(port);
    if (c != INVALID_SOCKET) { shutdown(c, SD_BOTH); closesocket(c); }
}

static void detach_radio(wp_engine_t *e) {
    int port = 0;
    char bus[32] = {0};
    wp_usbip_server_t *srv = NULL;
    AcquireSRWLockExclusive(&e->lock);
    port = e->radio_port;
    e->radio_port = 0;
    strncpy_s(bus, sizeof(bus), e->radio_bus, _TRUNCATE);
    e->radio_bus[0] = '\0';
    srv = e->server;
    ReleaseSRWLockExclusive(&e->lock);
    if (port != 0) {
        wp_usbip_detach(port);
        if (srv && bus[0]) wp_usbip_stop_reconnect(srv, bus);
    }
}

/* ---- HciProxy callbacks ---- */

static void hci_cb_send_acl(void *ctx, uint32_t seq, const wp_hci_fragment_t *frags, size_t count) {
    wp_engine_t *e = (wp_engine_t *)ctx;
    AcquireSRWLockShared(&e->lock);
    wp_radio_link_t *rl = e->link;
    if (rl) wp_radio_link_send_internal_acl(rl, seq, frags, count);
    ReleaseSRWLockShared(&e->lock);
}

static void hci_cb_send_cmd(void *ctx, const uint8_t *cmd, size_t len) {
    wp_engine_t *e = (wp_engine_t *)ctx;
    AcquireSRWLockShared(&e->lock);
    wp_radio_link_t *rl = e->link;
    if (rl) wp_radio_link_send_own_cmd(rl, cmd, len);
    ReleaseSRWLockShared(&e->lock);
}

static void hci_cb_trouble(void *ctx, const char *reason) {
    wp_engine_t *e = (wp_engine_t *)ctx;
    strncpy_s(e->trouble_reason, sizeof(e->trouble_reason), reason ? reason : "trouble", _TRUNCATE);
    InterlockedExchange(&e->trouble_flag, 1);
}

static void hci_cb_call_started(void *ctx) {
    wp_engine_t *e = (wp_engine_t *)ctx;
    AcquireSRWLockShared(&e->lock);
    wp_radio_link_t *rl = e->link;
    if (rl) wp_radio_link_on_call_audio_started(rl);
    ReleaseSRWLockShared(&e->lock);
}

static void hci_cb_call_ended(void *ctx) {
    wp_engine_t *e = (wp_engine_t *)ctx;
    AcquireSRWLockShared(&e->lock);
    wp_radio_link_t *rl = e->link;
    if (rl) wp_radio_link_on_call_audio_ended(rl);
    ReleaseSRWLockShared(&e->lock);
}

typedef struct acl_chg_ctx {
    wp_engine_t *e;
    uint64_t address;
} acl_chg_ctx_t;

static unsigned __stdcall acl_changed_thread(void *arg) {
    acl_chg_ctx_t *ac = (acl_chg_ctx_t *)arg;
    wp_engine_t *e = ac->e;
    uint64_t addr = ac->address;
    free(ac);

    /* Query HCI proxy before taking e->lock so lock order stays p->gate -> e->lock. */
    bool acl_up = wp_hci_acl_up(e->hci, addr);
    AcquireSRWLockShared(&e->lock);
    bool detach = e->has_mic_wanted && e->mic_addr == addr && !acl_up;
    ReleaseSRWLockShared(&e->lock);
    if (detach) detach_mic(e);
    SetEvent(e->mic_changed_event);
    engine_helper_leave(e);
    return 0;
}

static void hci_cb_acl_changed(void *ctx, uint64_t address) {
    wp_engine_t *e = (wp_engine_t *)ctx;
    if (!engine_helper_enter(e)) return;
    acl_chg_ctx_t *ac = (acl_chg_ctx_t *)malloc(sizeof(*ac));
    if (!ac) { engine_helper_leave(e); return; }
    ac->e = e;
    ac->address = address;
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, acl_changed_thread, ac, 0, NULL);
    if (t) CloseHandle(t);
    else { free(ac); engine_helper_leave(e); }
}

static void hci_cb_voice_changed(void *ctx, const wp_hci_voice_info_t *info) {
    wp_engine_t *e = (wp_engine_t *)ctx;
    AcquireSRWLockShared(&e->lock);
    wp_radio_link_t *rl = e->link;
    if (rl) wp_radio_link_on_voice_link_changed(rl, info);
    ReleaseSRWLockShared(&e->lock);
}

static bool hci_cb_hd_voice_on(void *ctx, uint64_t address) {
    (void)ctx;
    return wp_engine_hd_voice_on(address);
}

/* ---- Pipe server hooks ---- */

static int pipe_aap_open(void *hci, uint64_t addr, HANDLE cancel, void **out_ch) {
    return wp_hci_open_aap((wp_hci_proxy_t *)hci, addr, cancel, (wp_aap_channel_t **)out_ch);
}
static void pipe_aap_close(void *hci, void *ch) {
    wp_hci_close_aap((wp_hci_proxy_t *)hci, (wp_aap_channel_t *)ch);
}
static void pipe_aap_add_ref(void *hci, void *ch) {
    (void)hci;
    wp_hci_aap_add_ref((wp_aap_channel_t *)ch);
}
static void pipe_aap_release(void *hci, void *ch) {
    (void)hci;
    wp_hci_aap_release((wp_aap_channel_t *)ch);
}
static bool pipe_aap_send(void *hci, void *ch, const uint8_t *d, size_t l) {
    return wp_hci_send_aap((wp_hci_proxy_t *)hci, (wp_aap_channel_t *)ch, d, l);
}
static void pipe_aap_voice_msg(void *hci, void *ch, const uint8_t *d, size_t l) {
    wp_hci_on_voice_message((wp_hci_proxy_t *)hci, (wp_aap_channel_t *)ch, d, l);
}
static uint8_t *pipe_aap_next_msg(void *hci, void *ch, size_t *out_len) {
    return wp_hci_aap_next_msg((wp_hci_proxy_t *)hci, (wp_aap_channel_t *)ch, out_len);
}
static void pipe_aap_msg_sent(void *hci, void *ch, uint8_t *m, size_t l) {
    wp_hci_aap_msg_sent((wp_hci_proxy_t *)hci, (wp_aap_channel_t *)ch, m, l);
}

static bool pipe_mic_capturing(void *eng) {
    wp_engine_t *e = (wp_engine_t *)eng;
    AcquireSRWLockShared(&e->lock);
    bool cap = e->mic ? wp_mic_is_capturing(e->mic) : false;
    ReleaseSRWLockShared(&e->lock);
    return cap;
}

static void pipe_mic_push(void *eng, int64_t pos, const uint8_t *pcm, size_t len) {
    wp_engine_t *e = (wp_engine_t *)eng;
    AcquireSRWLockShared(&e->lock);
    wp_mic_device_t *m = e->mic;
    if (m) wp_mic_push(m, pos, pcm, len);
    ReleaseSRWLockShared(&e->lock);
}

static void pipe_mic_set_device(void *eng, uint64_t addr, const char *name, bool reported, bool hd) {
    wp_engine_t *e = (wp_engine_t *)eng;
    if (addr == 0) {
        AcquireSRWLockExclusive(&e->lock);
        bool had = e->has_mic_wanted;
        e->has_mic_wanted = false;
        ReleaseSRWLockExclusive(&e->lock);
        if (had) {
            HKEY h = NULL;
            if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL) == ERROR_SUCCESS) {
                RegDeleteValueW(h, L"MicAddress");
                RegDeleteValueW(h, L"MicName");
                RegDeleteValueW(h, L"MicHd");
                RegCloseKey(h);
            }
            detach_mic(e);
            SetEvent(e->mic_changed_event);
        }
        return;
    }

    char resolved[128];
    strncpy_s(resolved, sizeof(resolved), name ? name : "", _TRUNCATE);
    if (!reported) {
        char known[128];
        if (known_mic_name(addr, known)) strncpy_s(resolved, sizeof(resolved), known, _TRUNCATE);
    }

    bool same_mic = false;
    AcquireSRWLockExclusive(&e->lock);
    if (e->has_mic_wanted && e->mic_addr == addr && strcmp(e->mic_name, resolved) == 0 && e->mic_hd == hd) {
        ReleaseSRWLockExclusive(&e->lock);
        return;
    }
    same_mic = e->has_mic_wanted && e->mic_addr == addr;
    e->has_mic_wanted = true;
    e->mic_addr = addr;
    strncpy_s(e->mic_name, sizeof(e->mic_name), resolved, _TRUNCATE);
    e->mic_hd = hd;
    bool cap = e->mic ? wp_mic_is_capturing(e->mic) : false;
    ReleaseSRWLockExclusive(&e->lock);

    HKEY h = NULL;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL) == ERROR_SUCCESS) {
        ULONGLONG qa = addr;
        wchar_t nw[128];
        wp_utf8_to_wide(resolved, nw, (int)WP_ARRAY_LEN(nw));
        RegSetValueExW(h, L"MicAddress", 0, REG_QWORD, (const BYTE *)&qa, sizeof(qa));
        RegSetValueExW(h, L"MicName", 0, REG_SZ, (const BYTE *)nw, (DWORD)((wcslen(nw) + 1) * sizeof(wchar_t)));
        if (hd) { DWORD one = 1; RegSetValueExW(h, L"MicHd", 0, REG_DWORD, (const BYTE *)&one, sizeof(one)); }
        else RegDeleteValueW(h, L"MicHd");
        RegCloseKey(h);
    }
    if (same_mic && cap) {
        WP_LOG_INFO("mic", "rename waits until recording stops");
        return;
    }
    detach_mic(e);
    SetEvent(e->mic_changed_event);
}

static void pipe_get_state(void *eng, wp_service_state_t *out_st, char *out_detail, size_t cap) {
    wp_engine_t *e = (wp_engine_t *)eng;
    AcquireSRWLockShared(&e->lock);
    *out_st = e->state;
    strncpy_s(out_detail, cap, e->detail, _TRUNCATE);
    ReleaseSRWLockShared(&e->lock);
}

static void pipe_get_upd(void *eng, wp_updater_state_t *out_u) {
    wp_engine_t *e = (wp_engine_t *)eng;
    wp_updater_get_state(e->updater, out_u);
}

static void pipe_on_retry(void *eng) {
    wp_engine_t *e = (wp_engine_t *)eng;
    WP_LOG_INFO("engine", "retry requested");
    SetEvent(e->retry_event);
}

static void pipe_on_set_auto(void *eng, bool on) { wp_updater_set_auto(((wp_engine_t *)eng)->updater, on); }
static void pipe_on_check(void *eng) { wp_updater_check_now(((wp_engine_t *)eng)->updater); }
static void pipe_on_update_now(void *eng) { wp_updater_update_now(((wp_engine_t *)eng)->updater); }

static void pipe_on_app_started(void *eng) {
    wp_engine_t *e = (wp_engine_t *)eng;
    if (pipe_mic_capturing(e) || wp_hci_call_audio_active(e->hci)) {
        WP_LOG_INFO("update", "app started during recording/call: update deferred");
        return;
    }
    wp_updater_app_started(e->updater);
}

static void pipe_on_set_hd(void *eng, uint64_t addr, bool on) {
    wp_engine_t *e = (wp_engine_t *)eng;
    if (wp_engine_hd_voice_on(addr) == on) return;
    HKEY h = NULL;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, WP_HD_VOICE_KEY_W, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL) == ERROR_SUCCESS) {
        wchar_t valname[16];
        swprintf(valname, WP_ARRAY_LEN(valname), L"%012llX", (unsigned long long)(addr & 0xFFFFFFFFFFFFULL));
        if (on) { DWORD one = 1; RegSetValueExW(h, valname, 0, REG_DWORD, (const BYTE *)&one, sizeof(one)); }
        else RegDeleteValueW(h, valname);
        RegCloseKey(h);
    }
    wp_hci_hd_voice_changed(e->hci, addr);
}

static void on_updater_changed(void *ctx) {
    wp_engine_t *e = (wp_engine_t *)ctx;
    wp_pipe_servers_broadcast_update(e->pipes);
}

static void on_updater_failed_start(void *ctx) {
    wp_engine_t *e = (wp_engine_t *)ctx;
    if (!InterlockedCompareExchange(&e->stopping, 0, 0)) start_running(e);
}

/* ---- Session execution ---- */

typedef struct removal_ctx {
    SRWLOCK lock;
    bool removing;
    wp_winusb_dev_t *dev;
    wp_radio_link_t *link;
    HANDLE released_ev;
} removal_ctx_t;

static void on_handle_removed(void *ctx) {
    removal_ctx_t *rc = (removal_ctx_t *)ctx;
    WP_LOG_INFO("radio", "Windows is removing the adapter: letting it go");
    bool wait_release = false;
    AcquireSRWLockExclusive(&rc->lock);
    rc->removing = true;
    if (rc->link) {
        wp_radio_link_set_removing(rc->link);
        wp_radio_link_close_socket(rc->link);
        wait_release = true;
    } else if (rc->dev) {
        wp_winusb_close(rc->dev);
        rc->dev = NULL;
    }
    ReleaseSRWLockExclusive(&rc->lock);
    if (wait_release) {
        WaitForSingleObject(rc->released_ev, 10000);
    }
}

typedef struct reset_ctx {
    wp_engine_t *e;
    wchar_t id[WP_RADIO_ID_CAP];
    wp_radio_link_t *link;
} reset_ctx_t;

static unsigned __stdcall reset_port_thread(void *arg) {
    reset_ctx_t *rc = (reset_ctx_t *)arg;
    wp_engine_t *e = rc->e;
    if (WaitForSingleObject(e->stop_event, 300) == WAIT_TIMEOUT) {
        if (!wp_radio_cycle_port(rc->id)) {
            wp_radio_link_close_socket(rc->link);
        }
    }
    free(rc);
    engine_helper_leave(e);
    return 0;
}

static void on_radio_reset(void *ctx) {
    wp_engine_t *e = (wp_engine_t *)ctx;
    uint64_t now = wp_now_ms();
    AcquireSRWLockExclusive(&e->lock);
    size_t keep = 0;
    for (size_t i = 0; i < e->reset_count; i++) {
        if (now - e->adapter_resets[i] <= WP_ADAPTER_RESET_WINDOW_MS) {
            e->adapter_resets[keep++] = e->adapter_resets[i];
        }
    }
    e->reset_count = keep;
    if (e->reset_count >= WP_MAX_ADAPTER_RESETS) {
        ReleaseSRWLockExclusive(&e->lock);
        WP_LOG_WARN("radio", "driver reset adapter %d times in 24h; skipping", WP_MAX_ADAPTER_RESETS);
        return;
    }
    e->adapter_resets[e->reset_count++] = now;
    wp_radio_link_t *rl = e->link;
    ReleaseSRWLockExclusive(&e->lock);

    wchar_t id[WP_RADIO_ID_CAP];
    if (rl && wp_radio_get_stored_instance(id)) {
        if (!engine_helper_enter(e)) return;
        reset_ctx_t *rc = (reset_ctx_t *)malloc(sizeof(*rc));
        if (rc) {
            rc->e = e;
            wcsncpy_s(rc->id, WP_RADIO_ID_CAP, id, _TRUNCATE);
            rc->link = rl;
            HANDLE t = (HANDLE)_beginthreadex(NULL, 0, reset_port_thread, rc, 0, NULL);
            if (t) CloseHandle(t);
            else { free(rc); engine_helper_leave(e); }
        } else {
            engine_helper_leave(e);
        }
    }
}

static void wait_replugged(wp_engine_t *e, const wchar_t *id) {
    for (int i = 0; i < 60 && !InterlockedCompareExchange(&e->stopping, 0, 0); i++) {
        if (wp_radio_is_present(id) && wp_radio_is_on_winusb(id) && !wp_radio_needs_restart(id)) return;
        Sleep(250);
    }
}

static wp_winusb_dev_t *open_radio_with_retry(wp_engine_t *e, const wchar_t *id, DWORD *out_err) {
    wchar_t path[512];
    wp_radio_device_path(id, path);
    char serial[32];
    make_serial(id, serial);
    bool func = wp_radio_is_function(id);
    for (int i = 0; i < 31 && !InterlockedCompareExchange(&e->stopping, 0, 0); i++) {
        DWORD err = 0;
        wp_winusb_dev_t *dev = wp_winusb_open(path, func, serial, &err);
        if (dev) return dev;
        if (out_err) *out_err = err;
        if (i == 0) WP_LOG_INFO("radio", "waiting for WinUSB (error %lu)", err);
        Sleep(500);
    }
    return NULL;
}

static const char *run_session(wp_engine_t *e, const wchar_t *id, bool *out_failed) {
    *out_failed = false;
    AcquireSRWLockExclusive(&e->bind_lock);
    wp_radio_set_stored_instance(id);
    wp_radio_remember_bound(id);
    ReleaseSRWLockExclusive(&e->bind_lock);

    bool replugged = false;
    while (!wp_radio_is_on_winusb(id) || wp_radio_needs_restart(id)) {
        if (InterlockedCompareExchange(&e->stopping, 0, 0)) return "service stopping";
        bool reboot = false;
        DWORD err = 0;
        if (!wp_radio_bind_winusb(id, &reboot, &err) && !wp_radio_needs_restart(id)) {
            *out_failed = true;
            return "bind winusb failed";
        }
        if (!replugged && !InterlockedCompareExchange(&e->stopping, 0, 0) && wp_radio_cycle_port(id)) {
            replugged = true;
            wait_replugged(e, id);
            continue;
        }
        set_state(e, WP_SVC_STARTING, "waiting for the Bluetooth adapter to be free");
        wait_retry(e, 5000);
    }

    int forgotten = wp_radio_forget_hidden_subtree(id, false, true);
    if (forgotten > 0) WP_LOG_INFO("radio", "forgot %d hidden audio nodes", forgotten);

    DWORD oerr = 0;
    wp_winusb_dev_t *dev = open_radio_with_retry(e, id, &oerr);
    if (!dev && !InterlockedCompareExchange(&e->stopping, 0, 0)) {
        WP_LOG_WARN("radio", "WinUSB open failed (%lu): re-plugging adapter", oerr);
        if (wp_radio_cycle_port(id)) {
            for (int i = 0; i < 12 && !InterlockedCompareExchange(&e->stopping, 0, 0) && wp_radio_is_present(id); i++) Sleep(250);
            wait_replugged(e, id);
            dev = open_radio_with_retry(e, id, &oerr);
        }
    }
    if (!dev) {
        *out_failed = true;
        return "WinUSB open failed";
    }

    removal_ctx_t rc;
    ZeroMemory(&rc, sizeof(rc));
    InitializeSRWLock(&rc.lock);
    rc.dev = dev;
    rc.released_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    wp_cm_watch_t *watch = wp_radio_watch_handle_removal(wp_winusb_file_handle(dev), on_handle_removed, &rc);

    wp_radio_link_t *rl = NULL;
    char bus[32] = {0};
    int port = 0;
    uint64_t started = wp_now_ms();

    if (!e->server) e->server = wp_usbip_server_create();
    if (e->server) {
        next_bus_id(e, bus);
        size_t clen = 0;
        const uint8_t *cfg = wp_winusb_config_desc(dev, &clen);
        uint8_t info[312];
        wp_usbip_device_info(bus, wp_winusb_device_desc(dev), cfg, clen, wp_winusb_speed(dev), info);
        SOCKET client = wp_usbip_attach(e->server, bus, info, e->stop_event, &port);
        if (client != INVALID_SOCKET) {
            AcquireSRWLockExclusive(&rc.lock);
            if (!rc.removing) {
                rl = wp_radio_link_create(client, dev, e->hci, on_radio_reset, e);
                rc.link = rl;
            }
            ReleaseSRWLockExclusive(&rc.lock);
            if (!rl) {
                closesocket(client);
            } else {
                AcquireSRWLockExclusive(&e->lock);
                e->link = rl;
                e->radio_port = port;
                strncpy_s(e->radio_bus, sizeof(e->radio_bus), bus, _TRUNCATE);
                ReleaseSRWLockExclusive(&e->lock);
                set_state(e, WP_SVC_RUNNING, "");
                wp_radio_link_run(rl);
                AcquireSRWLockExclusive(&e->lock);
                e->link = NULL;
                ReleaseSRWLockExclusive(&e->lock);
            }
        } else {
            *out_failed = true;
        }
    } else {
        *out_failed = true;
    }

    AcquireSRWLockExclusive(&rc.lock);
    if (rl) wp_radio_link_destroy(rl);
    rc.link = NULL;
    if (rc.dev) wp_winusb_close(rc.dev);
    rc.dev = NULL;
    ReleaseSRWLockExclusive(&rc.lock);
    SetEvent(rc.released_ev);
    wp_radio_unwatch(watch);
    CloseHandle(rc.released_ev);

    ResetEvent(e->running_event);
    detach_mic(e);
    if (!InterlockedCompareExchange(&e->shutting_down, 0, 0)) {
        if (rl) {
            detach_radio(e);
        } else if (port != 0) {
            wp_usbip_detach(port);
            if (e->server && bus[0]) wp_usbip_stop_reconnect(e->server, bus);
        }
    }

    uint64_t elapsed = wp_now_ms() - started;
    if ((elapsed < WP_HEALTHY_SESSION_MS || InterlockedCompareExchange(&e->virtual_failed, 0, 0)) &&
        !InterlockedCompareExchange(&e->resume_restart, 0, 0)) {
        *out_failed = true;
    }
    InterlockedExchange(&e->resume_restart, 0);
    InterlockedExchange(&e->virtual_failed, 0);

    if (InterlockedCompareExchange(&e->stopping, 0, 0)) return "service stopping";
    return rl ? "USB/IP connection closed" : "adapter removed or attach failed";
}

static unsigned __stdcall supervisor_thread(void *arg) {
    wp_engine_t *e = (wp_engine_t *)arg;
    uint64_t failures[4];
    size_t fail_count = 0;

    while (!InterlockedCompareExchange(&e->stopping, 0, 0)) {
        if (wp_engine_get_guard_tripped()) {
            set_state(e, WP_SVC_NATIVE, "");
            if (!wait_retry(e, INFINITE)) continue;
            AcquireSRWLockExclusive(&e->bind_lock);
            wp_engine_set_guard_tripped(false);
            ReleaseSRWLockExclusive(&e->bind_lock);
            fail_count = 0;
        }
        if (!wp_usbip_client_installed()) {
            set_state(e, WP_SVC_UNSUPPORTED, "usbip-missing");
            restore_unused(e);
            wait_retry(e, 30000);
            continue;
        }
        wchar_t id[WP_RADIO_ID_CAP];
        const char *reason = "";
        if (!wp_radio_find(id, &reason)) {
            set_state(e, WP_SVC_UNSUPPORTED, reason);
            wait_retry(e, 10000);
            continue;
        }
        if (wp_radio_is_disabled(id)) {
            set_state(e, WP_SVC_STARTING, "the Bluetooth adapter is disabled in Device Manager");
            wait_retry(e, 10000);
            continue;
        }
        set_state(e, WP_SVC_STARTING, "");
        wp_usbip_set_shutdown_task(false);
        bool failed = false;
        const char *ended = run_session(e, id, &failed);
        WP_LOG_INFO("engine", "session ended: %s", ended);
        if (InterlockedCompareExchange(&e->stopping, 0, 0)) break;

        if (failed) {
            uint64_t now = wp_now_ms();
            size_t keep = 0;
            for (size_t i = 0; i < fail_count; i++) {
                if (now - failures[i] <= WP_FAILURE_WINDOW_MS) failures[keep++] = failures[i];
            }
            fail_count = keep;
            if (fail_count < WP_ARRAY_LEN(failures)) failures[fail_count++] = now;
            if (fail_count >= 3) {
                WP_LOG_WARN("engine", "3 failed takeovers in 10 min: restoring native driver");
                ResetEvent(e->running_event);
                wp_engine_restore_native();
                wp_engine_set_guard_tripped(true);
                continue;
            }
        }
        set_state(e, WP_SVC_STARTING, "");
        wait_retry(e, 2000);
    }
    return 0;
}

typedef struct cap_cb_ctx {
    wp_engine_t *e;
} cap_cb_ctx_t;

static unsigned __stdcall mic_reattach_thread(void *arg) {
    wp_engine_t *e = (wp_engine_t *)arg;
    detach_mic(e);
    SetEvent(e->mic_changed_event);
    engine_helper_leave(e);
    return 0;
}

static void on_mic_capture(void *ctx, wp_mic_device_t *mic, bool capturing) {
    wp_engine_t *e = (wp_engine_t *)ctx;
    wp_pipe_servers_notify_capture(e->pipes, capturing);
    bool renamed = false;
    AcquireSRWLockShared(&e->lock);
    if (!capturing && e->has_mic_wanted) {
        renamed = (e->mic_addr != wp_mic_address(mic) ||
                   strcmp(e->mic_name, wp_mic_name(mic)) != 0 ||
                   e->mic_hd != wp_mic_is_hd(mic));
    }
    ReleaseSRWLockShared(&e->lock);
    if (renamed && engine_helper_enter(e)) {
        HANDLE t = (HANDLE)_beginthreadex(NULL, 0, mic_reattach_thread, e, 0, NULL);
        if (t) CloseHandle(t);
        else engine_helper_leave(e);
    }
}

static unsigned __stdcall mic_thread_proc(void *arg) {
    wp_engine_t *e = (wp_engine_t *)arg;
    HANDLE waits[2] = { e->mic_changed_event, e->stop_event };
    HANDLE rwaits[2] = { e->running_event, e->stop_event };

    while (!InterlockedCompareExchange(&e->stopping, 0, 0)) {
        if (WaitForMultipleObjects(2, rwaits, FALSE, 0) != WAIT_OBJECT_0) {
            WaitForMultipleObjects(2, rwaits, FALSE, 1000);
            continue;
        }
        bool has = false, hd = false;
        uint64_t addr = 0;
        char name[128] = {0};
        AcquireSRWLockShared(&e->lock);
        has = e->has_mic_wanted;
        addr = e->mic_addr;
        hd = e->mic_hd;
        strncpy_s(name, sizeof(name), e->mic_name, _TRUNCATE);
        ReleaseSRWLockShared(&e->lock);

        if (!has || !e->server || !wp_hci_acl_up(e->hci, addr)) {
            WaitForMultipleObjects(2, waits, FALSE, 5000);
            continue;
        }

        wp_mic_device_t *mic = wp_mic_create(addr, name, hd, on_mic_capture, e);
        if (!mic) { WaitForMultipleObjects(2, waits, FALSE, 2000); continue; }

        char bus[32];
        next_bus_id(e, bus);
        uint8_t info[312];
        wp_mic_device_info(mic, bus, info);
        int port = 0;
        SOCKET client = wp_usbip_attach(e->server, bus, info, e->stop_event, &port);
        if (client != INVALID_SOCKET) {
            /* Query HCI proxy outside e->lock so lock order stays p->gate -> e->lock. */
            bool acl_up = wp_hci_acl_up(e->hci, addr);
            bool current = false;
            AcquireSRWLockExclusive(&e->lock);
            current = e->has_mic_wanted && e->mic_addr == addr && e->mic_hd == hd &&
                      strcmp(e->mic_name, name) == 0 && acl_up;
            if (current) {
                e->mic_client = client;
                e->mic_port = port;
                e->mic = mic;
            }
            ReleaseSRWLockExclusive(&e->lock);
            if (current) {
                WP_LOG_INFO("mic", "attached \"Headset (%s)\" (%s)", wp_mic_product(mic), wp_mic_serial(mic));
                wp_mic_serve(mic, client);
                AcquireSRWLockExclusive(&e->lock);
                e->mic = NULL;
                int stale_port = 0;
                if (e->mic_client == client) {
                    e->mic_client = INVALID_SOCKET;
                    stale_port = e->mic_port;
                    e->mic_port = 0;
                }
                ReleaseSRWLockExclusive(&e->lock);
                if (stale_port != 0) {
                    wp_usbip_detach(stale_port);
                    wp_usbip_stop_reconnect(e->server, bus);
                }
            } else {
                wp_usbip_detach(port);
                closesocket(client);
            }
        }
        wp_mic_destroy(mic);
        WaitForMultipleObjects(2, waits, FALSE, 2000);
    }
    return 0;
}

static unsigned __stdcall unused_timer_thread(void *arg) {
    wp_engine_t *e = (wp_engine_t *)arg;
    while (WaitForSingleObject(e->stop_event, 30000) == WAIT_TIMEOUT) {
        restore_unused(e);
    }
    return 0;
}

static void on_bt_device_removed(void *ctx, const wchar_t *instance_id) {
    (void)ctx;
    int n = wp_radio_forget_twins_of_removed(instance_id);
    if (n > 0) WP_LOG_INFO("radio", "removed device: forgot %d hidden twins", n);
}

static void start_running(wp_engine_t *e) {
    e->updater = wp_updater_create(on_updater_changed, e);
    e->removed_watch = wp_radio_watch_removed_bt(on_bt_device_removed, e);
    e->supervisor_thread = (HANDLE)_beginthreadex(NULL, 0, supervisor_thread, e, 0, NULL);
    e->mic_thread = (HANDLE)_beginthreadex(NULL, 0, mic_thread_proc, e, 0, NULL);
    e->unused_thread = (HANDLE)_beginthreadex(NULL, 0, unused_timer_thread, e, 0, NULL);
}

wp_engine_t *wp_engine_create(void) {
    wp_engine_t *e = (wp_engine_t *)calloc(1, sizeof(*e));
    if (!e) return NULL;
    InitializeSRWLock(&e->lock);
    InitializeSRWLock(&e->bind_lock);
    e->stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    e->retry_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    e->running_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    e->mic_changed_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    e->helpers_done_ev = CreateEventW(NULL, TRUE, TRUE, NULL);
    e->mic_client = INVALID_SOCKET;
    e->state = WP_SVC_STARTING;

    wp_hci_callbacks_t cbs = {
        e,
        hci_cb_send_acl,
        hci_cb_send_cmd,
        hci_cb_trouble,
        hci_cb_call_started,
        hci_cb_call_ended,
        hci_cb_acl_changed,
        hci_cb_voice_changed,
        hci_cb_hd_voice_on
    };
    e->hci = wp_hci_create(&cbs);

    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, KEY_READ, &h) == ERROR_SUCCESS) {
        ULONGLONG qa = 0;
        DWORD type = 0, sz = sizeof(qa);
        wchar_t nw[128] = {0};
        DWORD nsz = sizeof(nw);
        if (RegQueryValueExW(h, L"MicAddress", NULL, &type, (LPBYTE)&qa, &sz) == ERROR_SUCCESS &&
            RegQueryValueExW(h, L"MicName", NULL, &type, (LPBYTE)nw, &nsz) == ERROR_SUCCESS && nw[0]) {
            DWORD hd = 0, hsz = sizeof(hd);
            RegQueryValueExW(h, L"MicHd", NULL, &type, (LPBYTE)&hd, &hsz);
            e->has_mic_wanted = true;
            e->mic_addr = qa;
            wp_wide_to_utf8(nw, e->mic_name, (int)sizeof(e->mic_name));
            e->mic_hd = (hd == 1u);
        }
        RegCloseKey(h);
    }
    return e;
}

void wp_engine_start(wp_engine_t *e) {
    wp_engine_set_keep_adapter_on_stop(false);
    wp_engine_set_waits_for_restart(false);
    wp_updater_protect_data_folder();

    wp_pipe_host_t host = {
        e->hci, e,
        pipe_aap_open, pipe_aap_close, pipe_aap_add_ref, pipe_aap_release,
        pipe_aap_send, pipe_aap_voice_msg, pipe_aap_next_msg, pipe_aap_msg_sent,
        pipe_mic_capturing, pipe_mic_push, pipe_mic_set_device,
        pipe_get_state, pipe_get_upd, pipe_on_retry, pipe_on_set_auto,
        pipe_on_check, pipe_on_update_now, pipe_on_app_started, pipe_on_set_hd
    };
    e->pipes = wp_pipe_servers_start(&host);

    if (wp_updater_install_staged_at_start(on_updater_failed_start, e)) {
        set_state(e, WP_SVC_UPDATING, "installing an update");
        return;
    }
    start_running(e);
}

void wp_engine_stop(wp_engine_t *e, bool restore_native, bool os_shutdown) {
    if (!e) return;
    if (os_shutdown) InterlockedExchange(&e->shutting_down, 1);
    InterlockedExchange(&e->stopping, 1);
    SetEvent(e->stop_event);
    SetEvent(e->mic_changed_event);
    wp_radio_unwatch(e->removed_watch);
    e->removed_watch = NULL;

    detach_mic(e);
    if (!os_shutdown) detach_radio(e);
    AcquireSRWLockShared(&e->lock);
    if (e->link) wp_radio_link_close_socket(e->link);
    ReleaseSRWLockShared(&e->lock);

    HANDLE threads[3] = { e->supervisor_thread, e->mic_thread, e->unused_thread };
    for (int i = 0; i < 3; i++) {
        if (threads[i]) {
            WaitForSingleObject(threads[i], (i == 0) ? 10000 : 5000);
            CloseHandle(threads[i]);
        }
    }
    e->supervisor_thread = e->mic_thread = e->unused_thread = NULL;

    if (e->helpers_done_ev) {
        WaitForSingleObject(e->helpers_done_ev, 5000);
    }

    wp_pipe_servers_stop(e->pipes);
    e->pipes = NULL;
    wp_usbip_server_destroy(e->server);
    e->server = NULL;
    wp_updater_destroy(e->updater);
    e->updater = NULL;
    if (restore_native) wp_engine_restore_native();
}

void wp_engine_destroy(wp_engine_t *e) {
    if (!e) return;
    wp_hci_destroy(e->hci);
    if (e->helpers_done_ev) CloseHandle(e->helpers_done_ev);
    if (e->stop_event) CloseHandle(e->stop_event);
    if (e->retry_event) CloseHandle(e->retry_event);
    if (e->running_event) CloseHandle(e->running_event);
    if (e->mic_changed_event) CloseHandle(e->mic_changed_event);
    free(e);
}

void wp_engine_on_suspend(wp_engine_t *e) {
    WP_LOG_INFO("engine", "going to sleep");
    InterlockedExchange(&e->suspended, 1);
}

static unsigned __stdcall resume_watch_thread(void *arg) {
    wp_engine_t *e = (wp_engine_t *)arg;
    uint64_t until = wp_now_ms() + WP_RESUME_WATCH_MS;
    AcquireSRWLockShared(&e->lock);
    wp_radio_link_t *watched = e->link;
    ReleaseSRWLockShared(&e->lock);

    while (wp_now_ms() < until && !InterlockedCompareExchange(&e->stopping, 0, 0)) {
        AcquireSRWLockShared(&e->lock);
        wp_radio_link_t *cur = e->link;
        ReleaseSRWLockShared(&e->lock);
        if (cur != watched || !watched) break;

        if (InterlockedCompareExchange(&e->trouble_flag, 0, 0) ||
            wp_hci_unanswered_ms(e->hci) > (int64_t)WP_UNANSWERED_LIMIT_MS) {
            WP_LOG_INFO("engine", "after wake: adapter lost state, restarting virtual adapter");
            InterlockedExchange(&e->resume_restart, 1);
            wp_radio_link_close_socket(watched);
            break;
        }
        if (WaitForSingleObject(e->stop_event, 250) != WAIT_TIMEOUT) break;
    }
    engine_helper_leave(e);
    return 0;
}

void wp_engine_on_resume(wp_engine_t *e) {
    if (!InterlockedExchange(&e->suspended, 0)) return;
    AcquireSRWLockShared(&e->lock);
    wp_radio_link_t *watched = e->link;
    ReleaseSRWLockShared(&e->lock);
    if (!watched) {
        WP_LOG_INFO("engine", "resumed from sleep: no session running");
        return;
    }
    uint16_t mfg = 0;
    if (wp_hci_get_manufacturer(e->hci, &mfg) && mfg == WP_REALTEK_MFG) {
        WP_LOG_INFO("engine", "resumed from sleep: Realtek adapter, restarting virtual adapter");
        InterlockedExchange(&e->resume_restart, 1);
        wp_radio_link_close_socket(watched);
        return;
    }
    InterlockedExchange(&e->trouble_flag, 0);
    if (engine_helper_enter(e)) {
        HANDLE t = (HANDLE)_beginthreadex(NULL, 0, resume_watch_thread, e, 0, NULL);
        if (t) CloseHandle(t);
        else engine_helper_leave(e);
    }
}
