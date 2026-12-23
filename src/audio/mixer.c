#include "audio/mixer.h"
#include "common/log.h"
#include "core/mac.h"
#include "xpods_native.h"
#include <stdlib.h>
#include <string.h>

#define MX_EVENT_LOG_LINE 2
#define MX_FLAG_OWN_MIC   1u

struct wp_mixer {
    wp_conn_mgr_t *connections;
    wp_settings_t *settings;
    wp_mic_pipeline_t *mic;
    wp_mixer_changed_cb on_changed;
    void *ctx;
    bool available;
    CRITICAL_SECTION lock;

    wp_mixer_device_t *devices;
    size_t device_count;
    char **all_ids;
    size_t all_id_count;
    char **own_mic_ids;
    size_t own_mic_count;
    uint64_t *pairs;
    size_t pair_count;
    uint64_t target;
    bool refresh_pending;
    bool refreshing;
    bool disposed;
};

static char *mx_strdup(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s) + 1;
    char *c = (char *)malloc(n);
    if (c) memcpy(c, s, n);
    return c;
}

static char *mx_wide_to_utf8(const wchar_t *w) {
    if (!w) return mx_strdup("");
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return mx_strdup("");
    char *out = (char *)malloc((size_t)n);
    if (!out) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL);
    return out;
}

static wchar_t *mx_utf8_to_wide(const char *s) {
    if (!s) s = "";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *out = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
    if (!out) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n);
    return out;
}

static bool mx_list_contains(char *const *list, size_t count, const char *id) {
    if (!id) return false;
    for (size_t i = 0; i < count; i++) {
        if (list[i] && strcmp(list[i], id) == 0) return true;
    }
    return false;
}

static bool mx_u64_contains(const uint64_t *list, size_t count, uint64_t v) {
    for (size_t i = 0; i < count; i++) {
        if (list[i] == v) return true;
    }
    return false;
}

void wp_mixer_free_devices(wp_mixer_device_t *list, size_t count) {
    if (!list) return;
    for (size_t i = 0; i < count; i++) {
        free(list[i].id);
        free(list[i].name);
    }
    free(list);
}

static void mx_free_strs(char **list, size_t count) {
    if (!list) return;
    for (size_t i = 0; i < count; i++) free(list[i]);
    free(list);
}

static void mx_set_source(wp_mixer_t *m, const char *id, int percent) {
    if (!m->available || !id) return;
    wchar_t *wid = mx_utf8_to_wide(id);
    if (!wid) return;
    float level = (float)percent / 100.0f;
    int32_t hr = wpn_mixer_set_source(wid, level * level);
    free(wid);
    if (hr < 0) WP_LOG_WARN("mixer", "source %s not set: 0x%08X", id, (unsigned)hr);
}

static void mx_remove_source(wp_mixer_t *m, const char *id) {
    if (!m->available || !id) return;
    wchar_t *wid = mx_utf8_to_wide(id);
    if (!wid) return;
    (void)wpn_mixer_remove_source(wid);
    free(wid);
}

static void mx_update_direct_locked(wp_mixer_t *m) {
    bool direct = false;
    if (!m->disposed && m->target != 0) {
        wp_mixer_config_t cfg;
        wp_settings_get_mixer(m->settings, &cfg);
        if (cfg.enabled) {
            for (size_t i = 0; i < cfg.source_count; i++) {
                if (mx_list_contains(m->own_mic_ids, m->own_mic_count, cfg.sources[i])) {
                    direct = true;
                    break;
                }
            }
        }
        wp_mixer_config_free(&cfg);
    }
    wp_mic_pipeline_set_direct_listener(m->mic, direct);
}

static void mx_set_target_locked(wp_mixer_t *m, uint64_t addr) {
    if (m->disposed || m->target == addr || !m->available) return;
    m->target = addr;
    int32_t hr = wpn_mixer_set_target(addr);
    char mac[24];
    wp_mac_format(addr, mac);
    WP_LOG_INFO("mixer", "output %s, hr=0x%08X", addr == 0 ? "none" : mac, (unsigned)hr);
    mx_update_direct_locked(m);
}

typedef struct mx_enum_ctx {
    wp_mixer_device_t *items;
    size_t count;
    size_t cap;
} mx_enum_ctx_t;

static void __stdcall mx_on_device(void *ctx, const wchar_t *id, const wchar_t *name,
                                   int32_t flow, uint32_t state, uint64_t pair, uint32_t flags) {
    mx_enum_ctx_t *ec = (mx_enum_ctx_t *)ctx;
    if (ec->count >= ec->cap) {
        size_t ncap = ec->cap == 0 ? 16 : ec->cap * 2;
        wp_mixer_device_t *ni = (wp_mixer_device_t *)realloc(ec->items, ncap * sizeof(*ni));
        if (!ni) return;
        ec->items = ni;
        ec->cap = ncap;
    }
    wp_mixer_device_t *d = &ec->items[ec->count++];
    d->id = mx_wide_to_utf8(id);
    d->name = mx_wide_to_utf8(name);
    d->flow = (wp_mixer_flow_t)flow;
    d->state = (wp_mixer_state_t)state;
    d->pair = pair;
    d->own_mic = (flags & MX_FLAG_OWN_MIC) != 0;
}

static int mx_cmp_dev(const void *pa, const void *pb) {
    const wp_mixer_device_t *a = (const wp_mixer_device_t *)pa;
    const wp_mixer_device_t *b = (const wp_mixer_device_t *)pb;
    if (a->flow != b->flow) return (int)b->flow - (int)a->flow; /* inputs first */
    int a_act = (a->state == WP_MIXER_ACTIVE) ? 0 : 1;
    int b_act = (b->state == WP_MIXER_ACTIVE) ? 0 : 1;
    if (a_act != b_act) return a_act - b_act;
    return _stricmp(a->name ? a->name : "", b->name ? b->name : "");
}

static void mx_forget_gone_locked(wp_mixer_t *m) {
    wp_mixer_config_t cfg;
    wp_settings_get_mixer(m->settings, &cfg);
    bool changed = false;

    size_t out_s = 0;
    for (size_t i = 0; i < cfg.source_count; i++) {
        if (mx_list_contains(m->all_ids, m->all_id_count, cfg.sources[i])) {
            cfg.sources[out_s++] = cfg.sources[i];
        } else {
            mx_remove_source(m, cfg.sources[i]);
            WP_LOG_INFO("mixer", "forgot %s: no longer in Windows", cfg.sources[i]);
            free(cfg.sources[i]);
            changed = true;
        }
    }
    cfg.source_count = out_s;

    size_t out_v = 0;
    for (size_t i = 0; i < cfg.volume_count; i++) {
        if (mx_list_contains(m->all_ids, m->all_id_count, cfg.volumes[i].id)) {
            cfg.volumes[out_v++] = cfg.volumes[i];
        } else {
            free(cfg.volumes[i].id);
            changed = true;
        }
    }
    cfg.volume_count = out_v;

    if (changed) wp_settings_set_mixer(m->settings, &cfg);
    wp_mixer_config_free(&cfg);
}

static bool mx_enumerate(wp_mixer_t *m) {
    wp_known_device_t *kdevs = NULL;
    size_t kcount = 0;
    (void)wp_conn_mgr_get_devices(m->connections, &kdevs, &kcount);
    uint64_t *pairs = kcount > 0 ? (uint64_t *)malloc(kcount * sizeof(uint64_t)) : NULL;
    size_t pcount = 0;
    if (pairs) {
        for (size_t i = 0; i < kcount; i++) {
            if (!mx_u64_contains(pairs, pcount, kdevs[i].address)) {
                pairs[pcount++] = kdevs[i].address;
            }
        }
    }
    free(kdevs);

    mx_enum_ctx_t ec = {0};
    int32_t hr = wpn_mixer_enum_devices(pairs, (uint32_t)pcount, mx_on_device, &ec);
    if (hr < 0) {
        WP_LOG_WARN("mixer", "endpoints not listed: 0x%08X", (unsigned)hr);
        wp_mixer_free_devices(ec.items, ec.count);
        free(pairs);
        return false;
    }
    if (ec.count > 1) qsort(ec.items, ec.count, sizeof(ec.items[0]), mx_cmp_dev);

    char **all_ids = ec.count > 0 ? (char **)calloc(ec.count, sizeof(char *)) : NULL;
    char **own_ids = ec.count > 0 ? (char **)calloc(ec.count, sizeof(char *)) : NULL;
    size_t own_count = 0;
    for (size_t i = 0; i < ec.count; i++) {
        if (all_ids) all_ids[i] = mx_strdup(ec.items[i].id);
        if (own_ids && ec.items[i].own_mic && ec.items[i].state != WP_MIXER_NOT_PRESENT) {
            own_ids[own_count++] = mx_strdup(ec.items[i].id);
        }
    }

    wp_mixer_config_t cfg;
    wp_settings_get_mixer(m->settings, &cfg);
    size_t out_n = 0;
    for (size_t i = 0; i < ec.count; i++) {
        if (ec.items[i].state == WP_MIXER_NOT_PRESENT &&
            !mx_list_contains(cfg.sources, cfg.source_count, ec.items[i].id)) {
            free(ec.items[i].id);
            free(ec.items[i].name);
        } else {
            ec.items[out_n++] = ec.items[i];
        }
    }
    wp_mixer_config_free(&cfg);

    EnterCriticalSection(&m->lock);
    if (m->disposed) {
        LeaveCriticalSection(&m->lock);
        wp_mixer_free_devices(ec.items, out_n);
        mx_free_strs(all_ids, ec.count);
        mx_free_strs(own_ids, own_count);
        free(pairs);
        return false;
    }
    wp_mixer_free_devices(m->devices, m->device_count);
    mx_free_strs(m->all_ids, m->all_id_count);
    mx_free_strs(m->own_mic_ids, m->own_mic_count);
    free(m->pairs);
    m->devices = ec.items;
    m->device_count = out_n;
    m->all_ids = all_ids;
    m->all_id_count = ec.count;
    m->own_mic_ids = own_ids;
    m->own_mic_count = own_count;
    m->pairs = pairs;
    m->pair_count = pcount;
    mx_forget_gone_locked(m);
    mx_update_direct_locked(m);
    LeaveCriticalSection(&m->lock);
    return true;
}

static DWORD WINAPI mx_refresh_proc(LPVOID param) {
    wp_mixer_t *m = (wp_mixer_t *)param;
    for (;;) {
        EnterCriticalSection(&m->lock);
        if (!m->refresh_pending || m->disposed) {
            m->refreshing = false;
            LeaveCriticalSection(&m->lock);
            return 0;
        }
        m->refresh_pending = false;
        LeaveCriticalSection(&m->lock);
        if (mx_enumerate(m) && m->on_changed) {
            m->on_changed(m->ctx);
        }
    }
}

static void mx_refresh(wp_mixer_t *m) {
    EnterCriticalSection(&m->lock);
    if (m->disposed) {
        LeaveCriticalSection(&m->lock);
        return;
    }
    m->refresh_pending = true;
    if (m->refreshing) {
        LeaveCriticalSection(&m->lock);
        return;
    }
    m->refreshing = true;
    LeaveCriticalSection(&m->lock);
    if (!QueueUserWorkItem(mx_refresh_proc, m, WT_EXECUTEDEFAULT)) {
        EnterCriticalSection(&m->lock);
        m->refreshing = false;
        LeaveCriticalSection(&m->lock);
    }
}

static void __stdcall mx_on_event(void *ctx, int32_t kind, const wchar_t *id) {
    if (kind == MX_EVENT_LOG_LINE) {
        char *line = mx_wide_to_utf8(id);
        if (line) {
            WP_LOG_INFO("mixer", "%s", line);
            free(line);
        }
        return;
    }
    wp_mixer_t *m = (wp_mixer_t *)ctx;
    if (m) mx_refresh(m);
}

static void mx_push_mic(void *ctx, const int16_t *pcm, size_t samples, int64_t pos) {
    (void)ctx;
    wpn_mixer_push_mic(pcm, (uint32_t)samples, pos);
}

static void mx_on_attached(void *ctx, wp_aap_session_t *session) {
    wp_mixer_t *m = (wp_mixer_t *)ctx;
    EnterCriticalSection(&m->lock);
    mx_set_target_locked(m, wp_aap_session_address(session));
    LeaveCriticalSection(&m->lock);
}

static void mx_on_detached(void *ctx, uint64_t address) {
    wp_mixer_t *m = (wp_mixer_t *)ctx;
    EnterCriticalSection(&m->lock);
    if (m->target == address) mx_set_target_locked(m, 0);
    LeaveCriticalSection(&m->lock);
}

static void mx_on_pairs_changed(void *ctx) {
    wp_mixer_t *m = (wp_mixer_t *)ctx;
    wp_known_device_t *kdevs = NULL;
    size_t kcount = 0;
    (void)wp_conn_mgr_get_devices(m->connections, &kdevs, &kcount);
    bool all_known = true;
    EnterCriticalSection(&m->lock);
    for (size_t i = 0; i < kcount; i++) {
        if (!mx_u64_contains(m->pairs, m->pair_count, kdevs[i].address)) {
            all_known = false;
            break;
        }
    }
    LeaveCriticalSection(&m->lock);
    free(kdevs);
    if (!all_known) mx_refresh(m);
}

wp_mixer_t *wp_mixer_create(wp_conn_mgr_t *connections, wp_mic_pipeline_t *mic,
                            wp_mixer_changed_cb on_changed, void *ctx) {
    if (!connections || !mic) return NULL;
    wp_mixer_t *m = (wp_mixer_t *)calloc(1, sizeof(*m));
    if (!m) return NULL;
    m->connections = connections;
    m->settings = wp_conn_mgr_get_settings(connections);
    m->mic = mic;
    m->on_changed = on_changed;
    m->ctx = ctx;
    InitializeCriticalSection(&m->lock);

    int32_t hr = wpn_mixer_init(mx_on_event, m);
    m->available = (hr >= 0);
    if (!m->available) {
        WP_LOG_WARN("mixer", "engine not available: init 0x%08X", (unsigned)hr);
    }
    wp_mixer_config_t cfg;
    wp_settings_get_mixer(m->settings, &cfg);
    if (cfg.enabled) {
        for (size_t i = 0; i < cfg.source_count; i++) {
            mx_set_source(m, cfg.sources[i], wp_mixer_config_get_volume(&cfg, cfg.sources[i]));
        }
    }
    wp_mixer_config_free(&cfg);

    wp_conn_listener_t cl = {0};
    cl.on_attached = mx_on_attached;
    cl.on_detached = mx_on_detached;
    cl.on_devices_changed = mx_on_pairs_changed;
    cl.ctx = m;
    wp_conn_mgr_add_listener(connections, &cl);
    if (m->available) {
        wp_mic_pipeline_listener_t ml = {0};
        ml.on_written = mx_push_mic;
        ml.ctx = m;
        wp_mic_pipeline_add_listener(mic, &ml);
    }
    mx_refresh(m);
    return m;
}

void wp_mixer_destroy(wp_mixer_t *m) {
    if (!m) return;
    EnterCriticalSection(&m->lock);
    if (m->disposed) {
        LeaveCriticalSection(&m->lock);
        return;
    }
    m->disposed = true;
    LeaveCriticalSection(&m->lock);

    wp_conn_mgr_remove_listener(m->connections, m);
    wp_mic_pipeline_remove_listener(m->mic, m);
    wp_mic_pipeline_set_direct_listener(m->mic, false);
    wpn_mixer_shutdown();

    wp_mixer_free_devices(m->devices, m->device_count);
    mx_free_strs(m->all_ids, m->all_id_count);
    mx_free_strs(m->own_mic_ids, m->own_mic_count);
    free(m->pairs);
    DeleteCriticalSection(&m->lock);
    free(m);
}

bool wp_mixer_get_devices(wp_mixer_t *m, wp_mixer_device_t **out_list, size_t *out_count) {
    if (!m || !out_list || !out_count) return false;
    *out_list = NULL;
    *out_count = 0;
    EnterCriticalSection(&m->lock);
    size_t n = m->device_count;
    if (n > 0) {
        wp_mixer_device_t *copy = (wp_mixer_device_t *)calloc(n, sizeof(*copy));
        if (!copy) {
            LeaveCriticalSection(&m->lock);
            return false;
        }
        for (size_t i = 0; i < n; i++) {
            copy[i].id = mx_strdup(m->devices[i].id);
            copy[i].name = mx_strdup(m->devices[i].name);
            copy[i].flow = m->devices[i].flow;
            copy[i].state = m->devices[i].state;
            copy[i].pair = m->devices[i].pair;
            copy[i].own_mic = m->devices[i].own_mic;
        }
        *out_list = copy;
        *out_count = n;
    }
    LeaveCriticalSection(&m->lock);
    return true;
}

void wp_mixer_set_picked(wp_mixer_t *m, const char *id, bool on) {
    if (!m || !id) return;
    EnterCriticalSection(&m->lock);
    if (m->disposed || !mx_list_contains(m->all_ids, m->all_id_count, id)) {
        LeaveCriticalSection(&m->lock);
        return;
    }
    wp_mixer_config_t cfg;
    wp_settings_get_mixer(m->settings, &cfg);
    bool has = mx_list_contains(cfg.sources, cfg.source_count, id);
    if (has == on) {
        wp_mixer_config_free(&cfg);
        LeaveCriticalSection(&m->lock);
        return;
    }
    if (on) {
        char **ns = (char **)realloc(cfg.sources, (cfg.source_count + 1) * sizeof(char *));
        if (ns) {
            cfg.sources = ns;
            cfg.sources[cfg.source_count++] = mx_strdup(id);
            if (cfg.enabled) mx_set_source(m, id, wp_mixer_config_get_volume(&cfg, id));
        }
    } else {
        size_t out_n = 0;
        for (size_t i = 0; i < cfg.source_count; i++) {
            if (strcmp(cfg.sources[i], id) == 0) free(cfg.sources[i]);
            else cfg.sources[out_n++] = cfg.sources[i];
        }
        cfg.source_count = out_n;
        mx_remove_source(m, id);
    }
    wp_settings_set_mixer(m->settings, &cfg);
    wp_mixer_config_free(&cfg);
    WP_LOG_INFO("mixer", "%s %s", on ? "picked" : "unpicked", id);
    mx_update_direct_locked(m);
    LeaveCriticalSection(&m->lock);
}

void wp_mixer_set_volume(wp_mixer_t *m, const char *id, int percent, bool save) {
    if (!m || !id) return;
    EnterCriticalSection(&m->lock);
    if (m->disposed || !mx_list_contains(m->all_ids, m->all_id_count, id)) {
        LeaveCriticalSection(&m->lock);
        return;
    }
    wp_mixer_config_t cfg;
    wp_settings_get_mixer(m->settings, &cfg);
    if (cfg.enabled && mx_list_contains(cfg.sources, cfg.source_count, id)) {
        mx_set_source(m, id, percent);
    }
    if (save) {
        bool found = false;
        for (size_t i = 0; i < cfg.volume_count; i++) {
            if (strcmp(cfg.volumes[i].id, id) == 0) {
                cfg.volumes[i].volume = percent;
                found = true;
                break;
            }
        }
        if (!found) {
            wp_mixer_volume_t *nv = (wp_mixer_volume_t *)realloc(
                cfg.volumes, (cfg.volume_count + 1) * sizeof(*nv));
            if (nv) {
                cfg.volumes = nv;
                cfg.volumes[cfg.volume_count].id = mx_strdup(id);
                cfg.volumes[cfg.volume_count].volume = percent;
                cfg.volume_count++;
            }
        }
        wp_settings_set_mixer(m->settings, &cfg);
    }
    wp_mixer_config_free(&cfg);
    LeaveCriticalSection(&m->lock);
}

void wp_mixer_set_enabled(wp_mixer_t *m, bool on) {
    if (!m) return;
    EnterCriticalSection(&m->lock);
    if (m->disposed) {
        LeaveCriticalSection(&m->lock);
        return;
    }
    wp_mixer_config_t cfg;
    wp_settings_get_mixer(m->settings, &cfg);
    if (cfg.enabled == on) {
        wp_mixer_config_free(&cfg);
        LeaveCriticalSection(&m->lock);
        return;
    }
    for (size_t i = 0; i < cfg.source_count; i++) {
        if (on) mx_set_source(m, cfg.sources[i], wp_mixer_config_get_volume(&cfg, cfg.sources[i]));
        else mx_remove_source(m, cfg.sources[i]);
    }
    cfg.enabled = on;
    wp_settings_set_mixer(m->settings, &cfg);
    wp_mixer_config_free(&cfg);
    WP_LOG_INFO("mixer", "%s", on ? "turned on" : "turned off");
    mx_update_direct_locked(m);
    LeaveCriticalSection(&m->lock);
}
