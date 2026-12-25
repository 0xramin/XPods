#include "core/settings.h"
#include "core/mac.h"
#include "core/native_win.h"
#include "common/log.h"
#include "common/pipe_proto.h"
#include <shlobj.h>
#include <yyjson.h>

/* ---- MicCatalog validation tables (matches Audio/MicCatalog.cs) ---- */

static const char *const g_std_models[] = { "gtcrn-vd", "gtcrn-hbpass" };
static const char *const g_vi_models[] = {
    "dpdfnet8-t4", "dpdfnet8", "dpdfnet2", "nsnet2",
    "fastenhancer-l", "fastenhancer-m", "fastenhancer-s", "fastenhancer-b", "fastenhancer-t",
    "dfn3-residual"
};
static const char *const g_ws_models[] = { "webrtc-ns", "wiener", "raw" };
static const char *const g_enhancements[] = { "appleInspired", "clearAuto", "clearFull" };

const char *wp_mic_catalog_default_model(wp_mic_mode_t mode) {
    switch (mode) {
        case WP_MIC_MODE_STANDARD:        return "gtcrn-vd";
        case WP_MIC_MODE_VOICE_ISOLATION: return "dfn3-residual";
        default:                          return "webrtc-ns";
    }
}

static bool str_in_list(const char *s, const char *const *list, size_t n) {
    if (!s) return false;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(s, list[i]) == 0) return true;
    }
    return false;
}

bool wp_mic_catalog_is_valid_model(wp_mic_mode_t mode, const char *id) {
    switch (mode) {
        case WP_MIC_MODE_STANDARD:        return str_in_list(id, g_std_models, WP_ARRAY_LEN(g_std_models));
        case WP_MIC_MODE_VOICE_ISOLATION: return str_in_list(id, g_vi_models, WP_ARRAY_LEN(g_vi_models));
        case WP_MIC_MODE_WIDE_SPECTRUM:   return str_in_list(id, g_ws_models, WP_ARRAY_LEN(g_ws_models));
        default:                          return false;
    }
}

bool wp_mic_catalog_is_valid_enhancement(const char *id) {
    return str_in_list(id, g_enhancements, WP_ARRAY_LEN(g_enhancements));
}

/* ---- Defaults & copy/free helpers ---- */

wp_host_settings_t wp_host_settings_default(void) {
    wp_host_settings_t hs;
    memset(&hs, 0, sizeof(hs));
    hs.disable_hands_free = true;
    hs.low_latency = false;
    hs.low_latency_mic = false;
    hs.mic_mode = WP_MIC_MODE_STANDARD;
    hs.duck_percent = WP_DEFAULT_DUCK_PERCENT;
    hs.hd_voice = false;
    return hs;
}

bool wp_host_settings_eq(const wp_host_settings_t *a, const wp_host_settings_t *b) {
    if (!a || !b) return a == b;
    return memcmp(a, b, sizeof(*a)) == 0;
}

wp_ui_prefs_t wp_ui_prefs_default(void) {
    wp_ui_prefs_t u;
    memset(&u, 0, sizeof(u));
    strncpy_s(u.theme, sizeof(u.theme), "auto", _TRUNCATE);
    u.use_accent = false;
    u.has_show_case_popup = false;
    u.show_case_popup = true;
    strncpy_s(u.language, sizeof(u.language), "en", _TRUNCATE);
    u.window_height = 640.0;
    u.first_run_done = false;
    u.has_dismissed_update = false;
    u.mixer_hide_disconnected = false;
    u.mixer_hide_disabled = false;
    return u;
}

bool wp_ui_prefs_eq(const wp_ui_prefs_t *a, const wp_ui_prefs_t *b) {
    if (!a || !b) return a == b;
    return strcmp(a->theme, b->theme) == 0
        && a->use_accent == b->use_accent
        && a->has_show_case_popup == b->has_show_case_popup
        && (!a->has_show_case_popup || a->show_case_popup == b->show_case_popup)
        && strcmp(a->language, b->language) == 0
        && a->window_height == b->window_height
        && a->first_run_done == b->first_run_done
        && a->has_dismissed_update == b->has_dismissed_update
        && (!a->has_dismissed_update || strcmp(a->dismissed_update, b->dismissed_update) == 0)
        && a->mixer_hide_disconnected == b->mixer_hide_disconnected
        && a->mixer_hide_disabled == b->mixer_hide_disabled;
}

wp_mic_config_t wp_mic_config_default(void) {
    wp_mic_config_t c;
    memset(&c, 0, sizeof(c));
    c.mode_mask = 0x07u;
    strncpy_s(c.models[0], sizeof(c.models[0]), wp_mic_catalog_default_model(WP_MIC_MODE_STANDARD), _TRUNCATE);
    strncpy_s(c.models[1], sizeof(c.models[1]), wp_mic_catalog_default_model(WP_MIC_MODE_VOICE_ISOLATION), _TRUNCATE);
    strncpy_s(c.models[2], sizeof(c.models[2]), wp_mic_catalog_default_model(WP_MIC_MODE_WIDE_SPECTRUM), _TRUNCATE);
    c.has_enhancement = false;
    return c;
}

wp_mic_mode_t wp_mic_config_effective_mode(const wp_mic_config_t *cfg, wp_mic_mode_t saved) {
    if (!cfg || (cfg->mode_mask & 0x07u) == 0) return saved;
    wp_mic_mode_t mode = saved;
    for (int i = 0; i < 3; i++) {
        if ((cfg->mode_mask & (1u << (int)mode)) != 0) return mode;
        if (mode == WP_MIC_MODE_VOICE_ISOLATION) mode = WP_MIC_MODE_STANDARD;
        else if (mode == WP_MIC_MODE_STANDARD) mode = WP_MIC_MODE_WIDE_SPECTRUM;
        else mode = WP_MIC_MODE_VOICE_ISOLATION;
    }
    return saved;
}

void wp_mixer_config_init_default(wp_mixer_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->enabled = true;
}

void wp_mixer_config_free(wp_mixer_config_t *cfg) {
    if (!cfg) return;
    for (size_t i = 0; i < cfg->source_count; i++) free(cfg->sources[i]);
    free(cfg->sources);
    for (size_t i = 0; i < cfg->volume_count; i++) free(cfg->volumes[i].id);
    free(cfg->volumes);
    memset(cfg, 0, sizeof(*cfg));
}

bool wp_mixer_config_copy(wp_mixer_config_t *dst, const wp_mixer_config_t *src) {
    wp_mixer_config_init_default(dst);
    if (!src) return true;
    dst->enabled = src->enabled;
    if (src->source_count > 0) {
        dst->sources = (char **)calloc(src->source_count, sizeof(char *));
        if (!dst->sources) return false;
        dst->source_count = src->source_count;
        for (size_t i = 0; i < src->source_count; i++) {
            dst->sources[i] = wp_strdup(src->sources[i] ? src->sources[i] : "");
            if (!dst->sources[i]) {
                wp_mixer_config_free(dst);
                return false;
            }
        }
    }
    if (src->volume_count > 0) {
        dst->volumes = (wp_mixer_volume_t *)calloc(src->volume_count, sizeof(wp_mixer_volume_t));
        if (!dst->volumes) {
            wp_mixer_config_free(dst);
            return false;
        }
        dst->volume_count = src->volume_count;
        for (size_t i = 0; i < src->volume_count; i++) {
            dst->volumes[i].id = wp_strdup(src->volumes[i].id ? src->volumes[i].id : "");
            dst->volumes[i].volume = src->volumes[i].volume;
            if (!dst->volumes[i].id) {
                wp_mixer_config_free(dst);
                return false;
            }
        }
    }
    return true;
}

int wp_mixer_config_get_volume(const wp_mixer_config_t *cfg, const char *id) {
    if (!cfg || !id) return WP_DEFAULT_MIXER_VOLUME;
    for (size_t i = 0; i < cfg->volume_count; i++) {
        if (cfg->volumes[i].id && strcmp(cfg->volumes[i].id, id) == 0) {
            return cfg->volumes[i].volume;
        }
    }
    return WP_DEFAULT_MIXER_VOLUME;
}

void wp_hotkey_config_init_default(wp_hotkey_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->has_bindings = false;
    cfg->sounds = true;
}

void wp_hotkey_config_free(wp_hotkey_config_t *cfg) {
    if (!cfg) return;
    for (size_t i = 0; i < cfg->binding_count; i++) free(cfg->bindings[i].action);
    free(cfg->bindings);
    memset(cfg, 0, sizeof(*cfg));
}

bool wp_hotkey_config_copy(wp_hotkey_config_t *dst, const wp_hotkey_config_t *src) {
    wp_hotkey_config_init_default(dst);
    if (!src) return true;
    dst->has_bindings = src->has_bindings;
    dst->sounds = src->sounds;
    if (src->has_bindings && src->binding_count > 0) {
        dst->bindings = (wp_hotkey_binding_t *)calloc(src->binding_count, sizeof(wp_hotkey_binding_t));
        if (!dst->bindings) return false;
        dst->binding_count = src->binding_count;
        for (size_t i = 0; i < src->binding_count; i++) {
            dst->bindings[i].action = wp_strdup(src->bindings[i].action ? src->bindings[i].action : "");
            dst->bindings[i].shortcut = src->bindings[i].shortcut;
            if (!dst->bindings[i].action) {
                wp_hotkey_config_free(dst);
                return false;
            }
        }
    }
    return true;
}

/* ---- Per-device entry table ---- */

typedef struct device_entry {
    uint64_t address;

    bool has_host;
    wp_host_settings_t host;

    bool has_model;
    wp_device_model_t model;

    bool has_caps;
    uint32_t caps;

    bool has_stem;
    wp_stem_modes_t stem;

    bool has_ear_det;
    bool ear_det;

    bool has_allow_off;
    bool allow_off;

    bool has_mic_side;
    wp_mic_side_t mic_side;

    bool has_pod;
    wp_pod_settings_t pod;

    bool has_pairing_date;
    uint64_t pairing_date;

    bool has_keys;
    wp_proximity_keys_t keys;
} device_entry_t;

#define WP_MAX_SETTINGS_LISTENERS 8

typedef struct host_listener {
    wp_host_settings_changed_cb cb;
    void *ctx;
} host_listener_t;

typedef struct mic_listener {
    wp_mic_config_changed_cb cb;
    void *ctx;
} mic_listener_t;

struct wp_settings {
    CRITICAL_SECTION lock;
    wchar_t dir[MAX_PATH];
    wchar_t settings_path[MAX_PATH];
    wchar_t keys_path[MAX_PATH];

    bool load_failed;
    uint64_t last_used;
    wp_ui_prefs_t ui;
    wp_mic_config_t mic;
    wp_mixer_config_t mixer;
    wp_hotkey_config_t hotkeys;

    device_entry_t *entries;
    size_t entry_count;
    size_t entry_cap;

    host_listener_t host_listeners[WP_MAX_SETTINGS_LISTENERS];
    size_t host_listener_count;
    mic_listener_t mic_listeners[WP_MAX_SETTINGS_LISTENERS];
    size_t mic_listener_count;
};

static device_entry_t *find_entry(wp_settings_t *s, uint64_t addr) {
    for (size_t i = 0; i < s->entry_count; i++) {
        if (s->entries[i].address == addr) return &s->entries[i];
    }
    return NULL;
}

static device_entry_t *get_or_add_entry(wp_settings_t *s, uint64_t addr) {
    device_entry_t *e = find_entry(s, addr);
    if (e) return e;
    if (s->entry_count == s->entry_cap) {
        size_t new_cap = s->entry_cap == 0 ? 8 : s->entry_cap * 2;
        device_entry_t *tmp = (device_entry_t *)realloc(s->entries, new_cap * sizeof(device_entry_t));
        if (!tmp) return NULL;
        s->entries = tmp;
        s->entry_cap = new_cap;
    }
    e = &s->entries[s->entry_count++];
    memset(e, 0, sizeof(*e));
    e->address = addr;
    return e;
}

/* ---- File I/O helpers ---- */

static uint8_t *read_all_file(const wchar_t *path, size_t *out_len) {
    *out_len = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > (64LL * 1024LL * 1024LL)) {
        CloseHandle(h);
        return NULL;
    }
    size_t len = (size_t)sz.QuadPart;
    uint8_t *buf = (uint8_t *)malloc(len + 1);
    if (!buf) {
        CloseHandle(h);
        return NULL;
    }
    DWORD total = 0;
    while (total < (DWORD)len) {
        DWORD read = 0;
        if (!ReadFile(h, buf + total, (DWORD)len - total, &read, NULL) || read == 0) {
            free(buf);
            CloseHandle(h);
            return NULL;
        }
        total += read;
    }
    buf[len] = 0;
    CloseHandle(h);
    *out_len = len;
    return buf;
}

static bool write_atomic(const wchar_t *dir, const wchar_t *path, const uint8_t *data, size_t len) {
    wp_create_dirs_w(dir);
    wchar_t tmp[MAX_PATH];
    swprintf(tmp, WP_ARRAY_LEN(tmp), L"%s.tmp", path);

    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        WP_LOG_WARN("settings", "cannot create temp file: Win32 error %lu", GetLastError());
        return false;
    }
    size_t off = 0;
    bool ok = true;
    while (off < len) {
        DWORD chunk = (len - off) > 0x1000000u ? 0x1000000u : (DWORD)(len - off);
        DWORD written = 0;
        if (!WriteFile(h, data + off, chunk, &written, NULL) || written == 0) {
            ok = false;
            break;
        }
        off += written;
    }
    if (ok && !FlushFileBuffers(h)) ok = false;
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp);
        return false;
    }
    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        WP_LOG_WARN("settings", "atomic rename failed: Win32 error %lu", GetLastError());
        DeleteFileW(tmp);
        return false;
    }
    return true;
}

static bool file_exists_w(const wchar_t *path) {
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

/* ---- Enum / flag / timestamp serialization ---- */

static int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static const char *mic_mode_pascal(wp_mic_mode_t m) {
    switch (m) {
        case WP_MIC_MODE_STANDARD:        return "Standard";
        case WP_MIC_MODE_VOICE_ISOLATION: return "VoiceIsolation";
        case WP_MIC_MODE_WIDE_SPECTRUM:   return "WideSpectrum";
        default:                          return "Standard";
    }
}

static const char *mic_mode_camel(wp_mic_mode_t m) {
    switch (m) {
        case WP_MIC_MODE_STANDARD:        return "standard";
        case WP_MIC_MODE_VOICE_ISOLATION: return "voiceIsolation";
        case WP_MIC_MODE_WIDE_SPECTRUM:   return "wideSpectrum";
        default:                          return "standard";
    }
}

static bool try_parse_mic_mode(const char *s, bool allow_legacy, wp_mic_mode_t *out) {
    if (!s || s[0] == '\0' || (s[0] >= '0' && s[0] <= '9')) return false;
    if (wp_eq_ci(s, "standard")) { *out = WP_MIC_MODE_STANDARD; return true; }
    if (wp_eq_ci(s, "voiceIsolation")) { *out = WP_MIC_MODE_VOICE_ISOLATION; return true; }
    if (wp_eq_ci(s, "wideSpectrum")) { *out = WP_MIC_MODE_WIDE_SPECTRUM; return true; }
    if (allow_legacy) {
        if (wp_eq_ci(s, "voiceIso1") || wp_eq_ci(s, "voiceIso2")) {
            *out = WP_MIC_MODE_STANDARD;
            return true;
        }
        if (wp_eq_ci(s, "voiceIso3") || wp_eq_ci(s, "voiceIso4")) {
            *out = WP_MIC_MODE_VOICE_ISOLATION;
            return true;
        }
    }
    return false;
}

static bool parse_lm_val(yyjson_val *v, wp_listening_mode_t *out) {
    if (yyjson_is_int(v)) {
        int64_t n = yyjson_get_sint(v);
        if (n >= 1 && n <= 4) { *out = (wp_listening_mode_t)n; return true; }
        return false;
    }
    if (yyjson_is_str(v)) {
        const char *s = yyjson_get_str(v);
        if (wp_eq_ci(s, "Off")) { *out = WP_LM_OFF; return true; }
        if (wp_eq_ci(s, "NoiseCancellation")) { *out = WP_LM_NC; return true; }
        if (wp_eq_ci(s, "Transparency")) { *out = WP_LM_TRANSPARENCY; return true; }
        if (wp_eq_ci(s, "Adaptive")) { *out = WP_LM_ADAPTIVE; return true; }
    }
    return false;
}

static const char *lm_name(wp_listening_mode_t m) {
    switch (m) {
        case WP_LM_OFF:          return "Off";
        case WP_LM_NC:           return "NoiseCancellation";
        case WP_LM_TRANSPARENCY: return "Transparency";
        case WP_LM_ADAPTIVE:     return "Adaptive";
        default:                 return "Off";
    }
}

static bool parse_mic_side_val(yyjson_val *v, wp_mic_side_t *out) {
    if (yyjson_is_int(v)) {
        int64_t n = yyjson_get_sint(v);
        if (n >= 0 && n <= 2) { *out = (wp_mic_side_t)n; return true; }
        return false;
    }
    if (yyjson_is_str(v)) {
        const char *s = yyjson_get_str(v);
        if (wp_eq_ci(s, "Automatic")) { *out = WP_MIC_AUTOMATIC; return true; }
        if (wp_eq_ci(s, "Right")) { *out = WP_MIC_RIGHT; return true; }
        if (wp_eq_ci(s, "Left")) { *out = WP_MIC_LEFT; return true; }
    }
    return false;
}

static const char *mic_side_name(wp_mic_side_t m) {
    switch (m) {
        case WP_MIC_RIGHT: return "Right";
        case WP_MIC_LEFT:  return "Left";
        default:           return "Automatic";
    }
}

static bool parse_press_speed_val(yyjson_val *v, wp_press_speed_t *out) {
    if (yyjson_is_int(v)) {
        int64_t n = yyjson_get_sint(v);
        if (n >= 0 && n <= 2) { *out = (wp_press_speed_t)n; return true; }
        return false;
    }
    if (yyjson_is_str(v)) {
        const char *s = yyjson_get_str(v);
        if (wp_eq_ci(s, "Default")) { *out = WP_PRESS_DEFAULT; return true; }
        if (wp_eq_ci(s, "Slower")) { *out = WP_PRESS_SLOWER; return true; }
        if (wp_eq_ci(s, "Slowest")) { *out = WP_PRESS_SLOWEST; return true; }
    }
    return false;
}

static const char *press_speed_name(wp_press_speed_t p) {
    switch (p) {
        case WP_PRESS_SLOWER:  return "Slower";
        case WP_PRESS_SLOWEST: return "Slowest";
        default:               return "Default";
    }
}

static bool parse_hold_duration_val(yyjson_val *v, wp_hold_duration_t *out) {
    if (yyjson_is_int(v)) {
        int64_t n = yyjson_get_sint(v);
        if (n >= 0 && n <= 2) { *out = (wp_hold_duration_t)n; return true; }
        return false;
    }
    if (yyjson_is_str(v)) {
        const char *s = yyjson_get_str(v);
        if (wp_eq_ci(s, "Default")) { *out = WP_HOLD_DEFAULT; return true; }
        if (wp_eq_ci(s, "Shorter")) { *out = WP_HOLD_SHORTER; return true; }
        if (wp_eq_ci(s, "Shortest")) { *out = WP_HOLD_SHORTEST; return true; }
    }
    return false;
}

static const char *hold_duration_name(wp_hold_duration_t h) {
    switch (h) {
        case WP_HOLD_SHORTER:  return "Shorter";
        case WP_HOLD_SHORTEST: return "Shortest";
        default:               return "Default";
    }
}

typedef struct flag_name {
    uint32_t bit;
    const char *name;
} flag_name_t;

static const flag_name_t g_cap_flags[] = {
    { WP_CAP_LISTENING_MODE,         "ListeningMode" },
    { WP_CAP_ADAPTIVE,               "Adaptive" },
    { WP_CAP_EAR_DETECTION,          "EarDetection" },
    { WP_CAP_CONVERSATION_AWARENESS, "ConversationAwareness" },
    { WP_CAP_ONE_BUD_ANC,            "OneBudAnc" },
    { WP_CAP_PERSONALIZED_VOLUME,    "PersonalizedVolume" },
    { WP_CAP_ALLOW_OFF,              "AllowOff" },
    { WP_CAP_MIC_SIDE,               "MicSide" },
    { WP_CAP_PRESS_SPEED,            "PressSpeed" },
    { WP_CAP_HOLD_DURATION,          "HoldDuration" },
    { WP_CAP_TONE_VOLUME,            "ToneVolume" },
    { WP_CAP_HEARING_AID,            "HearingAid" },
    { WP_CAP_HEART_RATE,             "HeartRate" },
    { WP_CAP_MEDIA_ASSIST,           "MediaAssist" }
};

static const flag_name_t g_stem_flags[] = {
    { WP_STEM_OFF,          "Off" },
    { WP_STEM_NC,           "NoiseCancellation" },
    { WP_STEM_TRANSPARENCY, "Transparency" },
    { WP_STEM_ADAPTIVE,     "Adaptive" }
};

static bool parse_flags_val(yyjson_val *v, const flag_name_t *table, size_t n, uint32_t *out) {
    *out = 0;
    if (yyjson_is_uint(v)) {
        *out = (uint32_t)yyjson_get_uint(v);
        return true;
    }
    if (yyjson_is_int(v)) {
        int64_t val = yyjson_get_sint(v);
        if (val < 0) return false;
        *out = (uint32_t)val;
        return true;
    }
    if (!yyjson_is_str(v)) return false;

    const char *s = yyjson_get_str(v);
    uint32_t mask = 0;
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == ',') s++;
        if (!*s) break;
        const char *start = s;
        while (*s && *s != ',' && *s != ' ' && *s != '\t') s++;
        size_t tlen = (size_t)(s - start);
        if (tlen == 4 && _strnicmp(start, "None", 4) == 0) continue;
        bool matched = false;
        for (size_t i = 0; i < n; i++) {
            if (strlen(table[i].name) == tlen && _strnicmp(start, table[i].name, tlen) == 0) {
                mask |= table[i].bit;
                matched = true;
                break;
            }
        }
        if (!matched) return false;
    }
    *out = mask;
    return true;
}

static void format_flags(uint32_t mask, const flag_name_t *table, size_t n, char *out, size_t cap) {
    if (mask == 0) {
        strncpy_s(out, cap, "None", _TRUNCATE);
        return;
    }
    size_t pos = 0;
    out[0] = '\0';
    for (size_t i = 0; i < n; i++) {
        if ((mask & table[i].bit) != 0) {
            int w = snprintf(out + pos, cap - pos, "%s%s", pos > 0 ? ", " : "", table[i].name);
            if (w <= 0 || (size_t)w >= cap - pos) break;
            pos += (size_t)w;
        }
    }
}

static void format_filetime_iso8601(uint64_t ft_utc, char out[40]) {
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)(ft_utc & 0xFFFFFFFFULL);
    ft.dwHighDateTime = (DWORD)(ft_utc >> 32);
    SYSTEMTIME st;
    if (!FileTimeToSystemTime(&ft, &st)) {
        strncpy_s(out, 40, "1970-01-01T00:00:00.0000000Z", _TRUNCATE);
        return;
    }
    uint64_t subsec_ticks = ft_utc % 10000000ULL;
    snprintf(out, 40, "%04u-%02u-%02uT%02u:%02u:%02u.%07lluZ",
             (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
             (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
             (unsigned long long)subsec_ticks);
}

static bool parse_iso8601_filetime(const char *s, uint64_t *out_ft_utc) {
    if (!s) return false;
    int yr = 0, mo = 0, dy = 0, hr = 0, mn = 0, sc = 0;
    if (sscanf(s, "%d-%d-%dT%d:%d:%d", &yr, &mo, &dy, &hr, &mn, &sc) != 6) {
        return false;
    }
    SYSTEMTIME st;
    memset(&st, 0, sizeof(st));
    st.wYear = (WORD)yr;
    st.wMonth = (WORD)mo;
    st.wDay = (WORD)dy;
    st.wHour = (WORD)hr;
    st.wMinute = (WORD)mn;
    st.wSecond = (WORD)sc;
    FILETIME ft;
    if (!SystemTimeToFileTime(&st, &ft)) return false;

    uint64_t ticks = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    /* Optional fractional seconds up to 7 digits (100-ns FILETIME ticks). */
    const char *dot = strchr(s, '.');
    if (dot) {
        dot++;
        uint64_t frac = 0;
        int digits = 0;
        while (*dot >= '0' && *dot <= '9') {
            if (digits < 7) {
                frac = frac * 10u + (uint64_t)(*dot - '0');
                digits++;
            }
            dot++;
        }
        while (digits < 7) {
            frac *= 10u;
            digits++;
        }
        ticks += frac;
    }
    *out_ft_utc = ticks;
    return true;
}

/* ---- Load / Save settings.json ---- */

static void reset_settings_in_memory(wp_settings_t *s) {
    s->last_used = 0;
    s->ui = wp_ui_prefs_default();
    s->mic = wp_mic_config_default();
    wp_mixer_config_free(&s->mixer);
    wp_mixer_config_init_default(&s->mixer);
    wp_hotkey_config_free(&s->hotkeys);
    wp_hotkey_config_init_default(&s->hotkeys);
    for (size_t i = 0; i < s->entry_count; i++) {
        device_entry_t *e = &s->entries[i];
        bool hk = e->has_keys;
        wp_proximity_keys_t keys = e->keys;
        memset(e, 0, sizeof(*e));
        e->has_keys = hk;
        e->keys = keys;
    }
}

static void load_settings(wp_settings_t *s) {
    size_t len = 0;
    uint8_t *buf = read_all_file(s->settings_path, &len);
    if (!buf) {
        s->load_failed = true;
        WP_LOG_ERROR("settings", "settings.json unreadable, using defaults");
        return;
    }
    yyjson_doc *doc = yyjson_read((const char *)buf, len, 0);
    free(buf);
    if (!doc) {
        s->load_failed = true;
        WP_LOG_ERROR("settings", "settings.json parse error, using defaults");
        return;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        s->load_failed = true;
        WP_LOG_ERROR("settings", "settings.json root is not object, using defaults");
        return;
    }

    yyjson_val *v;
    if ((v = yyjson_obj_get(root, "lastUsed")) && yyjson_is_str(v)) {
        uint64_t addr = 0;
        if (wp_mac_try_parse(yyjson_get_str(v), &addr)) {
            s->last_used = addr;
        }
    }

    if ((v = yyjson_obj_get(root, "ui")) && yyjson_is_obj(v)) {
        yyjson_val *f;
        if ((f = yyjson_obj_get(v, "theme")) && yyjson_is_str(f)) {
            strncpy_s(s->ui.theme, sizeof(s->ui.theme), yyjson_get_str(f), _TRUNCATE);
        }
        if ((f = yyjson_obj_get(v, "useAccent")) && yyjson_is_bool(f)) {
            s->ui.use_accent = yyjson_get_bool(f);
        }
        if ((f = yyjson_obj_get(v, "showCasePopup")) && yyjson_is_bool(f)) {
            s->ui.has_show_case_popup = true;
            s->ui.show_case_popup = yyjson_get_bool(f);
        }
        if ((f = yyjson_obj_get(v, "language")) && yyjson_is_str(f)) {
            strncpy_s(s->ui.language, sizeof(s->ui.language), yyjson_get_str(f), _TRUNCATE);
        }
        if ((f = yyjson_obj_get(v, "windowHeight")) && yyjson_is_num(f)) {
            s->ui.window_height = yyjson_get_num(f);
        }
        if ((f = yyjson_obj_get(v, "firstRunDone")) && yyjson_is_bool(f)) {
            s->ui.first_run_done = yyjson_get_bool(f);
        }
        if ((f = yyjson_obj_get(v, "dismissedUpdate")) && yyjson_is_str(f)) {
            s->ui.has_dismissed_update = true;
            strncpy_s(s->ui.dismissed_update, sizeof(s->ui.dismissed_update), yyjson_get_str(f), _TRUNCATE);
        }
        if ((f = yyjson_obj_get(v, "mixerHideDisconnected")) && yyjson_is_bool(f)) {
            s->ui.mixer_hide_disconnected = yyjson_get_bool(f);
        }
        if ((f = yyjson_obj_get(v, "mixerHideDisabled")) && yyjson_is_bool(f)) {
            s->ui.mixer_hide_disabled = yyjson_get_bool(f);
        }
    }

    if ((v = yyjson_obj_get(root, "mic")) && yyjson_is_obj(v)) {
        yyjson_val *modes = yyjson_obj_get(v, "modes");
        uint8_t mask = 0;
        bool modes_ok = yyjson_is_arr(modes) && yyjson_arr_size(modes) > 0;
        if (modes_ok) {
            yyjson_arr_iter it;
            yyjson_arr_iter_init(modes, &it);
            yyjson_val *item;
            while ((item = yyjson_arr_iter_next(&it)) != NULL) {
                wp_mic_mode_t m = WP_MIC_MODE_STANDARD;
                if (!yyjson_is_str(item) || !try_parse_mic_mode(yyjson_get_str(item), false, &m)) {
                    modes_ok = false;
                    break;
                }
                mask |= (uint8_t)(1u << (int)m);
            }
        }
        s->mic.mode_mask = modes_ok ? mask : 0x07u;

        yyjson_val *models = yyjson_obj_get(v, "models");
        for (int m = 0; m < 3; m++) {
            const char *key = mic_mode_camel((wp_mic_mode_t)m);
            yyjson_val *mv = yyjson_is_obj(models) ? yyjson_obj_get(models, key) : NULL;
            const char *id = yyjson_is_str(mv) ? yyjson_get_str(mv) : NULL;
            if (!id || !wp_mic_catalog_is_valid_model((wp_mic_mode_t)m, id)) {
                id = wp_mic_catalog_default_model((wp_mic_mode_t)m);
            }
            strncpy_s(s->mic.models[m], sizeof(s->mic.models[m]), id, _TRUNCATE);
        }

        yyjson_val *enh = yyjson_obj_get(v, "enhancement");
        if (yyjson_is_str(enh) && wp_mic_catalog_is_valid_enhancement(yyjson_get_str(enh))) {
            s->mic.has_enhancement = true;
            strncpy_s(s->mic.enhancement, sizeof(s->mic.enhancement), yyjson_get_str(enh), _TRUNCATE);
        } else {
            s->mic.has_enhancement = false;
            s->mic.enhancement[0] = '\0';
        }
    }

    if ((v = yyjson_obj_get(root, "mixer")) && yyjson_is_obj(v)) {
        wp_mixer_config_free(&s->mixer);
        wp_mixer_config_init_default(&s->mixer);
        yyjson_val *en = yyjson_obj_get(v, "enabled");
        if (yyjson_is_bool(en)) s->mixer.enabled = yyjson_get_bool(en);

        yyjson_val *srcs = yyjson_obj_get(v, "sources");
        if (yyjson_is_arr(srcs)) {
            size_t n = yyjson_arr_size(srcs);
            if (n > 0) {
                s->mixer.sources = (char **)calloc(n, sizeof(char *));
                if (s->mixer.sources) {
                    yyjson_arr_iter it;
                    yyjson_arr_iter_init(srcs, &it);
                    yyjson_val *item;
                    while ((item = yyjson_arr_iter_next(&it)) != NULL) {
                        if (yyjson_is_str(item)) {
                            const char *id = yyjson_get_str(item);
                            bool dup = false;
                            for (size_t j = 0; j < s->mixer.source_count; j++) {
                                if (strcmp(s->mixer.sources[j], id) == 0) { dup = true; break; }
                            }
                            if (!dup) s->mixer.sources[s->mixer.source_count++] = wp_strdup(id);
                        }
                    }
                }
            }
        }

        yyjson_val *vols = yyjson_obj_get(v, "volumes");
        if (yyjson_is_obj(vols)) {
            size_t n = yyjson_obj_size(vols);
            if (n > 0) {
                s->mixer.volumes = (wp_mixer_volume_t *)calloc(n, sizeof(wp_mixer_volume_t));
                if (s->mixer.volumes) {
                    yyjson_obj_iter it;
                    yyjson_obj_iter_init(vols, &it);
                    yyjson_val *k, *val;
                    while ((k = yyjson_obj_iter_next(&it)) != NULL) {
                        val = yyjson_obj_iter_get_val(k);
                        if (yyjson_is_int(val)) {
                            size_t idx = s->mixer.volume_count++;
                            s->mixer.volumes[idx].id = wp_strdup(yyjson_get_str(k));
                            s->mixer.volumes[idx].volume = clamp_int((int)yyjson_get_sint(val), 0, 100);
                        }
                    }
                }
            }
        }
    }

    if ((v = yyjson_obj_get(root, "hotkeys")) && yyjson_is_obj(v)) {
        wp_hotkey_config_free(&s->hotkeys);
        wp_hotkey_config_init_default(&s->hotkeys);
        yyjson_val *snd = yyjson_obj_get(v, "sounds");
        if (yyjson_is_bool(snd)) s->hotkeys.sounds = yyjson_get_bool(snd);

        yyjson_val *bnd = yyjson_obj_get(v, "bindings");
        if (yyjson_is_obj(bnd)) {
            s->hotkeys.has_bindings = true;
            size_t n = yyjson_obj_size(bnd);
            if (n > 0) {
                s->hotkeys.bindings = (wp_hotkey_binding_t *)calloc(n, sizeof(wp_hotkey_binding_t));
                if (s->hotkeys.bindings) {
                    yyjson_obj_iter it;
                    yyjson_obj_iter_init(bnd, &it);
                    yyjson_val *k, *val;
                    while ((k = yyjson_obj_iter_next(&it)) != NULL) {
                        val = yyjson_obj_iter_get_val(k);
                        if (!yyjson_is_obj(val)) continue;
                        yyjson_val *vk = yyjson_obj_get(val, "vk");
                        yyjson_val *mods = yyjson_obj_get(val, "mods");
                        if (!yyjson_is_int(vk) || !yyjson_is_int(mods)) continue;
                        int vki = (int)yyjson_get_sint(vk);
                        int modsi = (int)yyjson_get_sint(mods);
                        if (vki > 0 && vki < 0xFF && modsi >= 0 && modsi <= 0xF) {
                            size_t idx = s->hotkeys.binding_count++;
                            s->hotkeys.bindings[idx].action = wp_strdup(yyjson_get_str(k));
                            s->hotkeys.bindings[idx].shortcut.vk = vki;
                            s->hotkeys.bindings[idx].shortcut.mods = modsi;
                        }
                    }
                }
            }
        }
    }

    yyjson_obj_iter it;
    yyjson_val *k, *val;

    if ((v = yyjson_obj_get(root, "devices")) && yyjson_is_obj(v)) {
        yyjson_obj_iter_init(v, &it);
        while ((k = yyjson_obj_iter_next(&it)) != NULL) {
            uint64_t addr = 0;
            val = yyjson_obj_iter_get_val(k);
            if (!yyjson_is_obj(val) || !wp_mac_try_parse(yyjson_get_str(k), &addr)) continue;
            wp_host_settings_t hs = wp_host_settings_default();
            yyjson_val *f;
            if ((f = yyjson_obj_get(val, "disableHandsFree")) && yyjson_is_bool(f)) hs.disable_hands_free = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(val, "lowLatency")) && yyjson_is_bool(f)) hs.low_latency = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(val, "lowLatencyMic")) && yyjson_is_bool(f)) hs.low_latency_mic = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(val, "micMode")) && yyjson_is_str(f)) {
                wp_mic_mode_t m = WP_MIC_MODE_STANDARD;
                if (try_parse_mic_mode(yyjson_get_str(f), true, &m)) hs.mic_mode = m;
            }
            if ((f = yyjson_obj_get(val, "duckPercent")) && yyjson_is_int(f)) {
                int dp = (int)yyjson_get_sint(f);
                hs.duck_percent = (dp == 0) ? WP_DEFAULT_DUCK_PERCENT : clamp_int(dp, WP_MIN_DUCK_PERCENT, WP_MAX_DUCK_PERCENT);
            }
            if ((f = yyjson_obj_get(val, "hdVoice")) && yyjson_is_bool(f)) hs.hd_voice = yyjson_get_bool(f);
            device_entry_t *e = get_or_add_entry(s, addr);
            if (e) { e->has_host = true; e->host = hs; }
        }
    }

    if ((v = yyjson_obj_get(root, "models")) && yyjson_is_obj(v)) {
        yyjson_obj_iter_init(v, &it);
        while ((k = yyjson_obj_iter_next(&it)) != NULL) {
            uint64_t addr = 0;
            val = yyjson_obj_iter_get_val(k);
            if (!yyjson_is_obj(val) || !wp_mac_try_parse(yyjson_get_str(k), &addr)) continue;
            yyjson_val *num = yyjson_obj_get(val, "number");
            yyjson_val *name = yyjson_obj_get(val, "name");
            if (!yyjson_is_str(num) || !yyjson_is_str(name)) continue;
            device_entry_t *e = get_or_add_entry(s, addr);
            if (e) {
                e->has_model = true;
                strncpy_s(e->model.number, sizeof(e->model.number), yyjson_get_str(num), _TRUNCATE);
                strncpy_s(e->model.name, sizeof(e->model.name), yyjson_get_str(name), _TRUNCATE);
            }
        }
    }

    if ((v = yyjson_obj_get(root, "capabilities")) && yyjson_is_obj(v)) {
        yyjson_obj_iter_init(v, &it);
        while ((k = yyjson_obj_iter_next(&it)) != NULL) {
            uint64_t addr = 0;
            val = yyjson_obj_iter_get_val(k);
            uint32_t caps = 0;
            if (!wp_mac_try_parse(yyjson_get_str(k), &addr)) continue;
            if (!parse_flags_val(val, g_cap_flags, WP_ARRAY_LEN(g_cap_flags), &caps)) continue;
            device_entry_t *e = get_or_add_entry(s, addr);
            if (e) { e->has_caps = true; e->caps = caps; }
        }
    }

    if ((v = yyjson_obj_get(root, "stemModes")) && yyjson_is_obj(v)) {
        yyjson_obj_iter_init(v, &it);
        while ((k = yyjson_obj_iter_next(&it)) != NULL) {
            uint64_t addr = 0;
            val = yyjson_obj_iter_get_val(k);
            uint32_t mask = 0;
            if (!wp_mac_try_parse(yyjson_get_str(k), &addr)) continue;
            if (!parse_flags_val(val, g_stem_flags, WP_ARRAY_LEN(g_stem_flags), &mask)) continue;
            if (wp_aap_is_valid_stem_modes((wp_stem_modes_t)mask)) {
                device_entry_t *e = get_or_add_entry(s, addr);
                if (e) { e->has_stem = true; e->stem = (wp_stem_modes_t)mask; }
            }
        }
    }

    if ((v = yyjson_obj_get(root, "earDetection")) && yyjson_is_obj(v)) {
        yyjson_obj_iter_init(v, &it);
        while ((k = yyjson_obj_iter_next(&it)) != NULL) {
            uint64_t addr = 0;
            val = yyjson_obj_iter_get_val(k);
            if (!yyjson_is_bool(val) || !wp_mac_try_parse(yyjson_get_str(k), &addr)) continue;
            device_entry_t *e = get_or_add_entry(s, addr);
            if (e) { e->has_ear_det = true; e->ear_det = yyjson_get_bool(val); }
        }
    }

    if ((v = yyjson_obj_get(root, "allowOff")) && yyjson_is_obj(v)) {
        yyjson_obj_iter_init(v, &it);
        while ((k = yyjson_obj_iter_next(&it)) != NULL) {
            uint64_t addr = 0;
            val = yyjson_obj_iter_get_val(k);
            if (!yyjson_is_bool(val) || !wp_mac_try_parse(yyjson_get_str(k), &addr)) continue;
            device_entry_t *e = get_or_add_entry(s, addr);
            if (e) { e->has_allow_off = true; e->allow_off = yyjson_get_bool(val); }
        }
    }

    if ((v = yyjson_obj_get(root, "micSide")) && yyjson_is_obj(v)) {
        yyjson_obj_iter_init(v, &it);
        while ((k = yyjson_obj_iter_next(&it)) != NULL) {
            uint64_t addr = 0;
            val = yyjson_obj_iter_get_val(k);
            wp_mic_side_t side = WP_MIC_AUTOMATIC;
            if (!wp_mac_try_parse(yyjson_get_str(k), &addr)) continue;
            if (!parse_mic_side_val(val, &side)) continue;
            device_entry_t *e = get_or_add_entry(s, addr);
            if (e) { e->has_mic_side = true; e->mic_side = side; }
        }
    }

    if ((v = yyjson_obj_get(root, "podSettings")) && yyjson_is_obj(v)) {
        yyjson_obj_iter_init(v, &it);
        while ((k = yyjson_obj_iter_next(&it)) != NULL) {
            uint64_t addr = 0;
            val = yyjson_obj_iter_get_val(k);
            if (!yyjson_is_obj(val) || !wp_mac_try_parse(yyjson_get_str(k), &addr)) continue;
            wp_pod_settings_t ps;
            memset(&ps, 0, sizeof(ps));
            yyjson_val *f;
            if ((f = yyjson_obj_get(val, "listeningMode")) && parse_lm_val(f, &ps.listening_mode)) ps.has_listening_mode = true;
            if ((f = yyjson_obj_get(val, "conversationAwareness")) && yyjson_is_bool(f)) { ps.has_conversation_awareness = true; ps.conversation_awareness = yyjson_get_bool(f); }
            if ((f = yyjson_obj_get(val, "personalizedVolume")) && yyjson_is_bool(f)) { ps.has_personalized_volume = true; ps.personalized_volume = yyjson_get_bool(f); }
            if ((f = yyjson_obj_get(val, "oneBudAnc")) && yyjson_is_bool(f)) { ps.has_one_bud_anc = true; ps.one_bud_anc = yyjson_get_bool(f); }
            if ((f = yyjson_obj_get(val, "pressSpeed")) && parse_press_speed_val(f, &ps.press_speed)) ps.has_press_speed = true;
            if ((f = yyjson_obj_get(val, "holdDuration")) && parse_hold_duration_val(f, &ps.hold_duration)) ps.has_hold_duration = true;
            if ((f = yyjson_obj_get(val, "toneVolume")) && yyjson_is_int(f)) {
                int tv = (int)yyjson_get_sint(f);
                if (tv >= 0 && tv <= 255) { ps.has_tone_volume = true; ps.tone_volume = (uint8_t)tv; }
            }
            if ((f = yyjson_obj_get(val, "hearingAidEnrolled")) && yyjson_is_bool(f)) { ps.has_hearing_aid_enrolled = true; ps.hearing_aid_enrolled = yyjson_get_bool(f); }
            if ((f = yyjson_obj_get(val, "hearingAidEnabled")) && yyjson_is_bool(f)) ps.hearing_aid_enabled = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(val, "mediaAssistCalls")) && yyjson_is_bool(f)) { ps.has_media_assist_calls = true; ps.media_assist_calls = yyjson_get_bool(f); }
            if ((f = yyjson_obj_get(val, "mediaAssistMedia")) && yyjson_is_bool(f)) { ps.has_media_assist_media = true; ps.media_assist_media = yyjson_get_bool(f); }
            device_entry_t *e = get_or_add_entry(s, addr);
            if (e) { e->has_pod = true; e->pod = ps; }
        }
    }

    if ((v = yyjson_obj_get(root, "pairingDates")) && yyjson_is_obj(v)) {
        yyjson_obj_iter_init(v, &it);
        while ((k = yyjson_obj_iter_next(&it)) != NULL) {
            uint64_t addr = 0;
            uint64_t ft = 0;
            val = yyjson_obj_iter_get_val(k);
            if (!yyjson_is_str(val) || !wp_mac_try_parse(yyjson_get_str(k), &addr)) continue;
            if (!parse_iso8601_filetime(yyjson_get_str(val), &ft)) continue;
            device_entry_t *e = get_or_add_entry(s, addr);
            if (e) { e->has_pairing_date = true; e->pairing_date = ft; }
        }
    }

    yyjson_doc_free(doc);
}

static bool save_settings_locked(wp_settings_t *s) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return false;
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    if (s->last_used != 0) {
        char mac[13];
        wp_mac_format(s->last_used, mac);
        yyjson_mut_obj_add_strcpy(doc, root, "lastUsed", mac);
    } else {
        yyjson_mut_obj_add_null(doc, root, "lastUsed");
    }

    /* ui */
    yyjson_mut_val *ui = yyjson_mut_obj_add_obj(doc, root, "ui");
    yyjson_mut_obj_add_strcpy(doc, ui, "theme", s->ui.theme);
    yyjson_mut_obj_add_bool(doc, ui, "useAccent", s->ui.use_accent);
    if (s->ui.has_show_case_popup) yyjson_mut_obj_add_bool(doc, ui, "showCasePopup", s->ui.show_case_popup);
    else yyjson_mut_obj_add_null(doc, ui, "showCasePopup");
    yyjson_mut_obj_add_strcpy(doc, ui, "language", s->ui.language);
    yyjson_mut_obj_add_real(doc, ui, "windowHeight", s->ui.window_height);
    yyjson_mut_obj_add_bool(doc, ui, "firstRunDone", s->ui.first_run_done);
    if (s->ui.has_dismissed_update) yyjson_mut_obj_add_strcpy(doc, ui, "dismissedUpdate", s->ui.dismissed_update);
    else yyjson_mut_obj_add_null(doc, ui, "dismissedUpdate");
    yyjson_mut_obj_add_bool(doc, ui, "mixerHideDisconnected", s->ui.mixer_hide_disconnected);
    yyjson_mut_obj_add_bool(doc, ui, "mixerHideDisabled", s->ui.mixer_hide_disabled);

    /* mic */
    yyjson_mut_val *mic = yyjson_mut_obj_add_obj(doc, root, "mic");
    yyjson_mut_val *modes = yyjson_mut_obj_add_arr(doc, mic, "modes");
    yyjson_mut_val *models = yyjson_mut_obj_add_obj(doc, mic, "models");
    for (int m = 0; m < 3; m++) {
        const char *name = mic_mode_camel((wp_mic_mode_t)m);
        if ((s->mic.mode_mask & (1u << m)) != 0) yyjson_mut_arr_add_strcpy(doc, modes, name);
        yyjson_mut_obj_add_strcpy(doc, models, name, s->mic.models[m]);
    }
    if (s->mic.has_enhancement) yyjson_mut_obj_add_strcpy(doc, mic, "enhancement", s->mic.enhancement);
    else yyjson_mut_obj_add_null(doc, mic, "enhancement");

    /* mixer */
    yyjson_mut_val *mixer = yyjson_mut_obj_add_obj(doc, root, "mixer");
    yyjson_mut_val *srcs = yyjson_mut_obj_add_arr(doc, mixer, "sources");
    for (size_t i = 0; i < s->mixer.source_count; i++) {
        yyjson_mut_arr_add_strcpy(doc, srcs, s->mixer.sources[i]);
    }
    yyjson_mut_val *vols = yyjson_mut_obj_add_obj(doc, mixer, "volumes");
    for (size_t i = 0; i < s->mixer.volume_count; i++) {
        yyjson_mut_obj_add_int(doc, vols, s->mixer.volumes[i].id, s->mixer.volumes[i].volume);
    }
    yyjson_mut_obj_add_bool(doc, mixer, "enabled", s->mixer.enabled);

    /* hotkeys */
    yyjson_mut_val *hk = yyjson_mut_obj_add_obj(doc, root, "hotkeys");
    if (s->hotkeys.has_bindings) {
        yyjson_mut_val *bnd = yyjson_mut_obj_add_obj(doc, hk, "bindings");
        for (size_t i = 0; i < s->hotkeys.binding_count; i++) {
            yyjson_mut_val *sc = yyjson_mut_obj_add_obj(doc, bnd, s->hotkeys.bindings[i].action);
            yyjson_mut_obj_add_int(doc, sc, "vk", s->hotkeys.bindings[i].shortcut.vk);
            yyjson_mut_obj_add_int(doc, sc, "mods", s->hotkeys.bindings[i].shortcut.mods);
        }
    } else {
        yyjson_mut_obj_add_null(doc, hk, "bindings");
    }
    yyjson_mut_obj_add_bool(doc, hk, "sounds", s->hotkeys.sounds);

    /* per-device maps */
    yyjson_mut_val *devs = yyjson_mut_obj_add_obj(doc, root, "devices");
    yyjson_mut_val *mods = yyjson_mut_obj_add_obj(doc, root, "models");
    yyjson_mut_val *caps = yyjson_mut_obj_add_obj(doc, root, "capabilities");
    yyjson_mut_val *stems = yyjson_mut_obj_add_obj(doc, root, "stemModes");
    yyjson_mut_val *eard = yyjson_mut_obj_add_obj(doc, root, "earDetection");
    yyjson_mut_val *aoff = yyjson_mut_obj_add_obj(doc, root, "allowOff");
    yyjson_mut_val *msid = yyjson_mut_obj_add_obj(doc, root, "micSide");
    yyjson_mut_val *pods = yyjson_mut_obj_add_obj(doc, root, "podSettings");
    yyjson_mut_val *pdat = yyjson_mut_obj_add_obj(doc, root, "pairingDates");

    for (size_t i = 0; i < s->entry_count; i++) {
        const device_entry_t *e = &s->entries[i];
        char mac[13];
        wp_mac_format(e->address, mac);

        if (e->has_host) {
            yyjson_mut_val *o = yyjson_mut_obj_add_obj(doc, devs, mac);
            yyjson_mut_obj_add_bool(doc, o, "disableHandsFree", e->host.disable_hands_free);
            yyjson_mut_obj_add_bool(doc, o, "lowLatency", e->host.low_latency);
            yyjson_mut_obj_add_bool(doc, o, "lowLatencyMic", e->host.low_latency_mic);
            yyjson_mut_obj_add_strcpy(doc, o, "micMode", mic_mode_pascal(e->host.mic_mode));
            yyjson_mut_obj_add_int(doc, o, "duckPercent", e->host.duck_percent);
            yyjson_mut_obj_add_bool(doc, o, "hdVoice", e->host.hd_voice);
        }
        if (e->has_model) {
            yyjson_mut_val *o = yyjson_mut_obj_add_obj(doc, mods, mac);
            yyjson_mut_obj_add_strcpy(doc, o, "number", e->model.number);
            yyjson_mut_obj_add_strcpy(doc, o, "name", e->model.name);
        }
        if (e->has_caps) {
            char tmp[256];
            format_flags(e->caps, g_cap_flags, WP_ARRAY_LEN(g_cap_flags), tmp, sizeof(tmp));
            yyjson_mut_obj_add_strcpy(doc, caps, mac, tmp);
        }
        if (e->has_stem) {
            char tmp[128];
            format_flags((uint32_t)e->stem, g_stem_flags, WP_ARRAY_LEN(g_stem_flags), tmp, sizeof(tmp));
            yyjson_mut_obj_add_strcpy(doc, stems, mac, tmp);
        }
        if (e->has_ear_det) yyjson_mut_obj_add_bool(doc, eard, mac, e->ear_det);
        if (e->has_allow_off) yyjson_mut_obj_add_bool(doc, aoff, mac, e->allow_off);
        if (e->has_mic_side) yyjson_mut_obj_add_strcpy(doc, msid, mac, mic_side_name(e->mic_side));
        if (e->has_pod) {
            yyjson_mut_val *o = yyjson_mut_obj_add_obj(doc, pods, mac);
            if (e->pod.has_listening_mode) yyjson_mut_obj_add_strcpy(doc, o, "listeningMode", lm_name(e->pod.listening_mode));
            else yyjson_mut_obj_add_null(doc, o, "listeningMode");
            if (e->pod.has_conversation_awareness) yyjson_mut_obj_add_bool(doc, o, "conversationAwareness", e->pod.conversation_awareness);
            else yyjson_mut_obj_add_null(doc, o, "conversationAwareness");
            if (e->pod.has_personalized_volume) yyjson_mut_obj_add_bool(doc, o, "personalizedVolume", e->pod.personalized_volume);
            else yyjson_mut_obj_add_null(doc, o, "personalizedVolume");
            if (e->pod.has_one_bud_anc) yyjson_mut_obj_add_bool(doc, o, "oneBudAnc", e->pod.one_bud_anc);
            else yyjson_mut_obj_add_null(doc, o, "oneBudAnc");
            if (e->pod.has_press_speed) yyjson_mut_obj_add_strcpy(doc, o, "pressSpeed", press_speed_name(e->pod.press_speed));
            else yyjson_mut_obj_add_null(doc, o, "pressSpeed");
            if (e->pod.has_hold_duration) yyjson_mut_obj_add_strcpy(doc, o, "holdDuration", hold_duration_name(e->pod.hold_duration));
            else yyjson_mut_obj_add_null(doc, o, "holdDuration");
            if (e->pod.has_tone_volume) yyjson_mut_obj_add_int(doc, o, "toneVolume", e->pod.tone_volume);
            else yyjson_mut_obj_add_null(doc, o, "toneVolume");
            if (e->pod.has_hearing_aid_enrolled) yyjson_mut_obj_add_bool(doc, o, "hearingAidEnrolled", e->pod.hearing_aid_enrolled);
            else yyjson_mut_obj_add_null(doc, o, "hearingAidEnrolled");
            yyjson_mut_obj_add_bool(doc, o, "hearingAidEnabled", e->pod.hearing_aid_enabled);
            if (e->pod.has_media_assist_calls) yyjson_mut_obj_add_bool(doc, o, "mediaAssistCalls", e->pod.media_assist_calls);
            else yyjson_mut_obj_add_null(doc, o, "mediaAssistCalls");
            if (e->pod.has_media_assist_media) yyjson_mut_obj_add_bool(doc, o, "mediaAssistMedia", e->pod.media_assist_media);
            else yyjson_mut_obj_add_null(doc, o, "mediaAssistMedia");
        }
        if (e->has_pairing_date) {
            char iso[40];
            format_filetime_iso8601(e->pairing_date, iso);
            yyjson_mut_obj_add_strcpy(doc, pdat, mac, iso);
        }
    }

    size_t json_len = 0;
    char *json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, &json_len);
    yyjson_mut_doc_free(doc);
    if (!json) return false;

    bool ok = write_atomic(s->dir, s->settings_path, (const uint8_t *)json, json_len);
    free(json);
    return ok;
}

static void migrate_legacy(wp_settings_t *s, const wchar_t *legacy_file) {
    size_t len = 0;
    uint8_t *buf = read_all_file(legacy_file, &len);
    if (!buf) return;

    char *p = (char *)buf;
    while (*p) {
        char *eol = strpbrk(p, "\r\n");
        size_t line_len = eol ? (size_t)(eol - p) : strlen(p);
        if (line_len > 0) {
            yyjson_doc *doc = yyjson_read(p, line_len, 0);
            if (doc) {
                yyjson_val *root = yyjson_doc_get_root(doc);
                yyjson_val *mac = yyjson_is_obj(root) ? yyjson_obj_get(root, "mac") : NULL;
                uint64_t addr = 0;
                if (yyjson_is_str(mac) && wp_mac_try_parse(yyjson_get_str(mac), &addr)) {
                    wp_host_settings_t hs = wp_host_settings_default();
                    yyjson_val *f;
                    if ((f = yyjson_obj_get(root, "disableHandsFreeMode")) && yyjson_is_bool(f)) {
                        hs.disable_hands_free = yyjson_get_bool(f);
                    }
                    if ((f = yyjson_obj_get(root, "lowLatencyMode")) && yyjson_is_bool(f)) {
                        hs.low_latency_mic = yyjson_get_bool(f);
                    }
                    if ((f = yyjson_obj_get(root, "micMode")) && yyjson_is_str(f)) {
                        hs.mic_mode = strcmp(yyjson_get_str(f), "noiseCancelling") == 0
                            ? WP_MIC_MODE_VOICE_ISOLATION : WP_MIC_MODE_STANDARD;
                    }
                    device_entry_t *e = get_or_add_entry(s, addr);
                    if (e) { e->has_host = true; e->host = hs; }
                }
                yyjson_doc_free(doc);
            }
        }
        if (!eol) break;
        p = eol;
        while (*p == '\r' || *p == '\n') p++;
    }
    free(buf);
}

/* ---- DPAPI keys.bin ---- */

#define KEY_RECORD_SIZE 40u

static void load_keys(wp_settings_t *s) {
    size_t len = 0;
    uint8_t *enc = read_all_file(s->keys_path, &len);
    if (!enc) return;

    uint8_t *plain = NULL;
    size_t plain_len = 0;
    bool ok = wp_native_dpapi(enc, len, false, &plain, &plain_len);
    free(enc);
    if (!ok) {
        WP_LOG_WARN("settings", "keys.bin could not be decrypted");
        return;
    }
    for (size_t off = 0; off + KEY_RECORD_SIZE <= plain_len; off += KEY_RECORD_SIZE) {
        uint64_t addr = wp_get_u64_le(plain + off);
        device_entry_t *e = get_or_add_entry(s, addr);
        if (e) {
            e->has_keys = true;
            memcpy(e->keys.irk, plain + off + 8, 16);
            memcpy(e->keys.enc_key, plain + off + 24, 16);
        }
    }
    if (plain) {
        SecureZeroMemory(plain, plain_len);
        free(plain);
    }
}

static void save_keys_locked(wp_settings_t *s) {
    size_t count = 0;
    for (size_t i = 0; i < s->entry_count; i++) {
        if (s->entries[i].has_keys) count++;
    }
    size_t plain_len = count * KEY_RECORD_SIZE;
    uint8_t *plain = plain_len > 0 ? (uint8_t *)malloc(plain_len) : NULL;
    if (plain_len > 0 && !plain) return;

    size_t off = 0;
    for (size_t i = 0; i < s->entry_count; i++) {
        const device_entry_t *e = &s->entries[i];
        if (!e->has_keys) continue;
        wp_put_u64_le(plain + off, e->address);
        memcpy(plain + off + 8, e->keys.irk, 16);
        memcpy(plain + off + 24, e->keys.enc_key, 16);
        off += KEY_RECORD_SIZE;
    }

    uint8_t *enc = NULL;
    size_t enc_len = 0;
    bool ok = wp_native_dpapi(plain ? plain : (const uint8_t *)"", plain_len, true, &enc, &enc_len);
    if (plain) {
        SecureZeroMemory(plain, plain_len);
        free(plain);
    }
    if (ok) {
        write_atomic(s->dir, s->keys_path, enc, enc_len);
        free(enc);
    }
}

/* ---- Public API ---- */

wp_settings_t *wp_settings_create(void) {
    wchar_t exe_dir[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        wchar_t *slash = wcsrchr(exe_dir, L'\\');
        if (slash) *slash = L'\0';
        wchar_t marker[MAX_PATH] = {0};
        if (swprintf(marker, WP_ARRAY_LEN(marker), L"%s\\portable.txt", exe_dir) > 0 &&
            GetFileAttributesW(marker) != INVALID_FILE_ATTRIBUTES) {
            wchar_t data_dir[MAX_PATH] = {0};
            if (swprintf(data_dir, WP_ARRAY_LEN(data_dir), L"%s\\data", exe_dir) > 0) {
                return wp_settings_create_at(data_dir, NULL);
            }
        }
    }

    wchar_t dir[MAX_PATH] = {0};
    wchar_t legacy[MAX_PATH] = {0};
    wchar_t *local = NULL;
    wchar_t *profile = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &local)) && local) {
        swprintf(dir, WP_ARRAY_LEN(dir), L"%s\\XPods", local);
        CoTaskMemFree(local);
    } else {
        wcscpy_s(dir, WP_ARRAY_LEN(dir), L".\\XPods");
    }
    if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Profile, 0, NULL, &profile)) && profile) {
        swprintf(legacy, WP_ARRAY_LEN(legacy), L"%s\\.xpods\\device_settings.jsonl", profile);
        CoTaskMemFree(profile);
    }
    return wp_settings_create_at(dir, legacy[0] ? legacy : NULL);
}

wp_settings_t *wp_settings_create_at(const wchar_t *dir, const wchar_t *legacy_file) {
    wp_settings_t *s = (wp_settings_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    InitializeCriticalSection(&s->lock);
    wcsncpy_s(s->dir, WP_ARRAY_LEN(s->dir), dir, _TRUNCATE);
    swprintf(s->settings_path, WP_ARRAY_LEN(s->settings_path), L"%s\\settings.json", s->dir);
    swprintf(s->keys_path, WP_ARRAY_LEN(s->keys_path), L"%s\\keys.bin", s->dir);
    reset_settings_in_memory(s);

    if (file_exists_w(s->settings_path)) {
        load_settings(s);
    } else if (legacy_file && file_exists_w(legacy_file)) {
        migrate_legacy(s, legacy_file);
        save_settings_locked(s);
    }
    if (file_exists_w(s->keys_path)) {
        load_keys(s);
    }

    char last[16] = "none";
    if (s->last_used != 0) wp_mac_format(s->last_used, last);
    WP_LOG_INFO("settings", "loaded: lastUsed=%s entries=%zu language=%s theme=%s",
                last, s->entry_count, s->ui.language, s->ui.theme);
    return s;
}

void wp_settings_destroy(wp_settings_t *s) {
    if (!s) return;
    wp_mixer_config_free(&s->mixer);
    wp_hotkey_config_free(&s->hotkeys);
    free(s->entries);
    DeleteCriticalSection(&s->lock);
    free(s);
}

void wp_settings_set_host_listener(wp_settings_t *s, wp_host_settings_changed_cb cb, void *ctx) {
    if (!s) return;
    EnterCriticalSection(&s->lock);
    s->host_listener_count = 0;
    if (cb) {
        s->host_listeners[0].cb = cb;
        s->host_listeners[0].ctx = ctx;
        s->host_listener_count = 1;
    }
    LeaveCriticalSection(&s->lock);
}

void wp_settings_set_mic_listener(wp_settings_t *s, wp_mic_config_changed_cb cb, void *ctx) {
    if (!s) return;
    EnterCriticalSection(&s->lock);
    s->mic_listener_count = 0;
    if (cb) {
        s->mic_listeners[0].cb = cb;
        s->mic_listeners[0].ctx = ctx;
        s->mic_listener_count = 1;
    }
    LeaveCriticalSection(&s->lock);
}

bool wp_settings_add_host_listener(wp_settings_t *s, wp_host_settings_changed_cb cb, void *ctx) {
    if (!s || !cb) return false;
    bool ok = false;
    EnterCriticalSection(&s->lock);
    if (s->host_listener_count < WP_MAX_SETTINGS_LISTENERS) {
        s->host_listeners[s->host_listener_count].cb = cb;
        s->host_listeners[s->host_listener_count].ctx = ctx;
        s->host_listener_count++;
        ok = true;
    }
    LeaveCriticalSection(&s->lock);
    return ok;
}

void wp_settings_remove_host_listener(wp_settings_t *s, void *ctx) {
    if (!s) return;
    EnterCriticalSection(&s->lock);
    for (size_t i = 0; i < s->host_listener_count; i++) {
        if (s->host_listeners[i].ctx == ctx) {
            s->host_listeners[i] = s->host_listeners[s->host_listener_count - 1];
            s->host_listener_count--;
            break;
        }
    }
    LeaveCriticalSection(&s->lock);
}

bool wp_settings_add_mic_listener(wp_settings_t *s, wp_mic_config_changed_cb cb, void *ctx) {
    if (!s || !cb) return false;
    bool ok = false;
    EnterCriticalSection(&s->lock);
    if (s->mic_listener_count < WP_MAX_SETTINGS_LISTENERS) {
        s->mic_listeners[s->mic_listener_count].cb = cb;
        s->mic_listeners[s->mic_listener_count].ctx = ctx;
        s->mic_listener_count++;
        ok = true;
    }
    LeaveCriticalSection(&s->lock);
    return ok;
}

void wp_settings_remove_mic_listener(wp_settings_t *s, void *ctx) {
    if (!s) return;
    EnterCriticalSection(&s->lock);
    for (size_t i = 0; i < s->mic_listener_count; i++) {
        if (s->mic_listeners[i].ctx == ctx) {
            s->mic_listeners[i] = s->mic_listeners[s->mic_listener_count - 1];
            s->mic_listener_count--;
            break;
        }
    }
    LeaveCriticalSection(&s->lock);
}

bool wp_settings_load_failed(wp_settings_t *s) {
    if (!s) return true;
    EnterCriticalSection(&s->lock);
    bool f = s->load_failed;
    LeaveCriticalSection(&s->lock);
    return f;
}

uint64_t wp_settings_get_last_used(wp_settings_t *s) {
    if (!s) return 0;
    EnterCriticalSection(&s->lock);
    uint64_t v = s->last_used;
    LeaveCriticalSection(&s->lock);
    return v;
}

void wp_settings_set_last_used(wp_settings_t *s, uint64_t address) {
    if (!s) return;
    EnterCriticalSection(&s->lock);
    if (s->last_used != address) {
        s->last_used = address;
        save_settings_locked(s);
    }
    LeaveCriticalSection(&s->lock);
}

wp_ui_prefs_t wp_settings_get_ui(wp_settings_t *s) {
    if (!s) return wp_ui_prefs_default();
    EnterCriticalSection(&s->lock);
    wp_ui_prefs_t u = s->ui;
    LeaveCriticalSection(&s->lock);
    return u;
}

void wp_settings_set_ui(wp_settings_t *s, const wp_ui_prefs_t *prefs) {
    if (!s || !prefs) return;
    EnterCriticalSection(&s->lock);
    if (!wp_ui_prefs_eq(&s->ui, prefs)) {
        s->ui = *prefs;
        save_settings_locked(s);
    }
    LeaveCriticalSection(&s->lock);
}

wp_mic_config_t wp_settings_get_mic(wp_settings_t *s) {
    if (!s) return wp_mic_config_default();
    EnterCriticalSection(&s->lock);
    wp_mic_config_t c = s->mic;
    LeaveCriticalSection(&s->lock);
    return c;
}

void wp_settings_set_mic(wp_settings_t *s, const wp_mic_config_t *cfg) {
    if (!s || !cfg) return;
    mic_listener_t ls[WP_MAX_SETTINGS_LISTENERS];
    size_t n = 0;
    EnterCriticalSection(&s->lock);
    s->mic = *cfg;
    save_settings_locked(s);
    n = s->mic_listener_count;
    if (n > 0) memcpy(ls, s->mic_listeners, n * sizeof(ls[0]));
    LeaveCriticalSection(&s->lock);
    for (size_t i = 0; i < n; i++) {
        if (ls[i].cb) ls[i].cb(ls[i].ctx, cfg);
    }
}

void wp_settings_get_mixer(wp_settings_t *s, wp_mixer_config_t *out_cfg) {
    if (!out_cfg) return;
    wp_mixer_config_init_default(out_cfg);
    if (!s) return;
    EnterCriticalSection(&s->lock);
    wp_mixer_config_copy(out_cfg, &s->mixer);
    LeaveCriticalSection(&s->lock);
}

void wp_settings_set_mixer(wp_settings_t *s, const wp_mixer_config_t *cfg) {
    if (!s || !cfg) return;
    EnterCriticalSection(&s->lock);
    wp_mixer_config_free(&s->mixer);
    wp_mixer_config_copy(&s->mixer, cfg);
    save_settings_locked(s);
    LeaveCriticalSection(&s->lock);
}

void wp_settings_get_hotkeys(wp_settings_t *s, wp_hotkey_config_t *out_cfg) {
    if (!out_cfg) return;
    wp_hotkey_config_init_default(out_cfg);
    if (!s) return;
    EnterCriticalSection(&s->lock);
    wp_hotkey_config_copy(out_cfg, &s->hotkeys);
    LeaveCriticalSection(&s->lock);
}

void wp_settings_set_hotkeys(wp_settings_t *s, const wp_hotkey_config_t *cfg) {
    if (!s || !cfg) return;
    EnterCriticalSection(&s->lock);
    wp_hotkey_config_free(&s->hotkeys);
    wp_hotkey_config_copy(&s->hotkeys, cfg);
    save_settings_locked(s);
    LeaveCriticalSection(&s->lock);
}

wp_host_settings_t wp_settings_get_host(wp_settings_t *s, uint64_t address) {
    wp_host_settings_t def = wp_host_settings_default();
    if (!s) return def;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = find_entry(s, address);
    wp_host_settings_t out = (e && e->has_host) ? e->host : def;
    LeaveCriticalSection(&s->lock);
    return out;
}

void wp_settings_set_host(wp_settings_t *s, uint64_t address, const wp_host_settings_t *hs) {
    if (!s || !hs) return;
    bool changed = false;
    host_listener_t ls[WP_MAX_SETTINGS_LISTENERS];
    size_t n = 0;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = get_or_add_entry(s, address);
    if (e && (!e->has_host || !wp_host_settings_eq(&e->host, hs))) {
        e->has_host = true;
        e->host = *hs;
        changed = true;
        save_settings_locked(s);
        n = s->host_listener_count;
        if (n > 0) memcpy(ls, s->host_listeners, n * sizeof(ls[0]));
    }
    LeaveCriticalSection(&s->lock);
    if (changed) {
        for (size_t i = 0; i < n; i++) {
            if (ls[i].cb) ls[i].cb(ls[i].ctx, address, hs);
        }
    }
}

void wp_settings_set_host_if_missing(wp_settings_t *s, uint64_t address, const wp_host_settings_t *hs) {
    if (!s || !hs) return;
    bool added = false;
    host_listener_t ls[WP_MAX_SETTINGS_LISTENERS];
    size_t n = 0;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = get_or_add_entry(s, address);
    if (e && !e->has_host) {
        e->has_host = true;
        e->host = *hs;
        added = true;
        save_settings_locked(s);
        n = s->host_listener_count;
        if (n > 0) memcpy(ls, s->host_listeners, n * sizeof(ls[0]));
    }
    LeaveCriticalSection(&s->lock);
    if (added) {
        for (size_t i = 0; i < n; i++) {
            if (ls[i].cb) ls[i].cb(ls[i].ctx, address, hs);
        }
    }
}

bool wp_settings_get_model(wp_settings_t *s, uint64_t address, wp_device_model_t *out_model) {
    if (!s || !out_model) return false;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = find_entry(s, address);
    bool ok = e && e->has_model;
    if (ok) *out_model = e->model;
    LeaveCriticalSection(&s->lock);
    return ok;
}

void wp_settings_set_model(wp_settings_t *s, uint64_t address, const wp_device_model_t *model) {
    if (!s || !model) return;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = get_or_add_entry(s, address);
    if (e && (!e->has_model || strcmp(e->model.number, model->number) != 0 || strcmp(e->model.name, model->name) != 0)) {
        e->has_model = true;
        e->model = *model;
        save_settings_locked(s);
    }
    LeaveCriticalSection(&s->lock);
}

uint32_t wp_settings_get_capabilities(wp_settings_t *s, uint64_t address) {
    if (!s) return WP_CAP_NONE;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = find_entry(s, address);
    uint32_t c = (e && e->has_caps) ? e->caps : WP_CAP_NONE;
    LeaveCriticalSection(&s->lock);
    return c;
}

void wp_settings_set_capabilities(wp_settings_t *s, uint64_t address, uint32_t caps) {
    if (!s) return;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = get_or_add_entry(s, address);
    if (e && (!e->has_caps || e->caps != caps)) {
        e->has_caps = true;
        e->caps = caps;
        save_settings_locked(s);
    }
    LeaveCriticalSection(&s->lock);
}

wp_stem_modes_t wp_settings_get_stem_modes(wp_settings_t *s, uint64_t address) {
    if (!s) return WP_DEFAULT_STEM_MODES;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = find_entry(s, address);
    wp_stem_modes_t m = (e && e->has_stem) ? e->stem : WP_DEFAULT_STEM_MODES;
    LeaveCriticalSection(&s->lock);
    return m;
}

void wp_settings_set_stem_modes(wp_settings_t *s, uint64_t address, wp_stem_modes_t modes) {
    if (!s) return;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = get_or_add_entry(s, address);
    if (e && (!e->has_stem || e->stem != modes)) {
        e->has_stem = true;
        e->stem = modes;
        save_settings_locked(s);
    }
    LeaveCriticalSection(&s->lock);
}

bool wp_settings_get_ear_detection(wp_settings_t *s, uint64_t address) {
    if (!s) return true;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = find_entry(s, address);
    bool v = (e && e->has_ear_det) ? e->ear_det : true;
    LeaveCriticalSection(&s->lock);
    return v;
}

void wp_settings_set_ear_detection(wp_settings_t *s, uint64_t address, bool on) {
    if (!s) return;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = get_or_add_entry(s, address);
    if (e && (!e->has_ear_det || e->ear_det != on)) {
        e->has_ear_det = true;
        e->ear_det = on;
        save_settings_locked(s);
    }
    LeaveCriticalSection(&s->lock);
}

bool wp_settings_get_allow_off(wp_settings_t *s, uint64_t address) {
    if (!s) return false;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = find_entry(s, address);
    bool v = (e && e->has_allow_off) ? e->allow_off : false;
    LeaveCriticalSection(&s->lock);
    return v;
}

void wp_settings_set_allow_off(wp_settings_t *s, uint64_t address, bool on) {
    if (!s) return;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = get_or_add_entry(s, address);
    if (e && (!e->has_allow_off || e->allow_off != on)) {
        e->has_allow_off = true;
        e->allow_off = on;
        save_settings_locked(s);
    }
    LeaveCriticalSection(&s->lock);
}

wp_mic_side_t wp_settings_get_mic_side(wp_settings_t *s, uint64_t address) {
    if (!s) return WP_MIC_AUTOMATIC;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = find_entry(s, address);
    wp_mic_side_t v = (e && e->has_mic_side) ? e->mic_side : WP_MIC_AUTOMATIC;
    LeaveCriticalSection(&s->lock);
    return v;
}

void wp_settings_set_mic_side(wp_settings_t *s, uint64_t address, wp_mic_side_t side) {
    if (!s) return;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = get_or_add_entry(s, address);
    if (e && (!e->has_mic_side || e->mic_side != side)) {
        e->has_mic_side = true;
        e->mic_side = side;
        save_settings_locked(s);
    }
    LeaveCriticalSection(&s->lock);
}

wp_pod_settings_t wp_settings_get_pod_settings(wp_settings_t *s, uint64_t address) {
    wp_pod_settings_t none;
    memset(&none, 0, sizeof(none));
    if (!s) return none;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = find_entry(s, address);
    wp_pod_settings_t out = (e && e->has_pod) ? e->pod : none;
    LeaveCriticalSection(&s->lock);
    return out;
}

void wp_settings_set_pod_settings(wp_settings_t *s, uint64_t address, const wp_pod_settings_t *ps) {
    if (!s || !ps) return;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = get_or_add_entry(s, address);
    if (e && (!e->has_pod || !wp_pod_settings_eq(&e->pod, ps))) {
        e->has_pod = true;
        e->pod = *ps;
        save_settings_locked(s);
    }
    LeaveCriticalSection(&s->lock);
}

bool wp_settings_has_keys(wp_settings_t *s, uint64_t address) {
    if (!s) return false;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = find_entry(s, address);
    bool has = e && e->has_keys;
    LeaveCriticalSection(&s->lock);
    return has;
}

bool wp_settings_get_keys(wp_settings_t *s, uint64_t address, wp_proximity_keys_t *out_keys) {
    if (!s || !out_keys) return false;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = find_entry(s, address);
    bool has = e && e->has_keys;
    if (has) *out_keys = e->keys;
    LeaveCriticalSection(&s->lock);
    return has;
}

bool wp_settings_set_keys(wp_settings_t *s, uint64_t address, const wp_proximity_keys_t *keys) {
    if (!s || !keys) return false;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = get_or_add_entry(s, address);
    if (!e) {
        LeaveCriticalSection(&s->lock);
        return false;
    }
    if (e->has_keys
        && memcmp(e->keys.irk, keys->irk, 16) == 0
        && memcmp(e->keys.enc_key, keys->enc_key, 16) == 0) {
        LeaveCriticalSection(&s->lock);
        return false;
    }
    e->has_keys = true;
    e->keys = *keys;
    save_keys_locked(s);
    LeaveCriticalSection(&s->lock);
    return true;
}

bool wp_settings_set_pairing_date(wp_settings_t *s, uint64_t address, uint64_t filetime_utc,
                                  wp_entry_exists_cb entry_exists, void *ctx) {
    if (!s) return false;
    EnterCriticalSection(&s->lock);
    device_entry_t *e = get_or_add_entry(s, address);
    if (!e) {
        LeaveCriticalSection(&s->lock);
        return false;
    }
    bool known = e->has_pairing_date;
    uint64_t stored = e->pairing_date;
    if (known && stored == filetime_utc) {
        LeaveCriticalSection(&s->lock);
        return false;
    }
    bool repaired = known && (!entry_exists || !entry_exists(stored, ctx));
    e->has_pairing_date = true;
    e->pairing_date = filetime_utc;
    if (repaired) {
        e->has_caps = false;
        e->caps = WP_CAP_NONE;
        e->has_pod = false;
        memset(&e->pod, 0, sizeof(e->pod));
    }
    save_settings_locked(s);
    LeaveCriticalSection(&s->lock);
    return repaired;
}
