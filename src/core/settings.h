#ifndef XPODS_CORE_SETTINGS_H
#define XPODS_CORE_SETTINGS_H

#include "common/win32_sync.h"
#include "core/aap.h"

#define WP_DEFAULT_STEM_MODES ((wp_stem_modes_t)(WP_STEM_NC | WP_STEM_TRANSPARENCY))
#define WP_DEFAULT_DUCK_PERCENT 40
#define WP_MIN_DUCK_PERCENT     10
#define WP_MAX_DUCK_PERCENT     90
#define WP_DEFAULT_MIXER_VOLUME 100

typedef enum wp_mic_mode {
    WP_MIC_MODE_STANDARD        = 0,
    WP_MIC_MODE_VOICE_ISOLATION = 1,
    WP_MIC_MODE_WIDE_SPECTRUM   = 2
} wp_mic_mode_t;

const char *wp_mic_catalog_default_model(wp_mic_mode_t mode);
bool wp_mic_catalog_is_valid_model(wp_mic_mode_t mode, const char *id);
bool wp_mic_catalog_is_valid_enhancement(const char *id);

typedef struct wp_host_settings {
    bool disable_hands_free;
    bool low_latency;
    bool low_latency_mic;
    wp_mic_mode_t mic_mode;
    int duck_percent;
    bool hd_voice;
} wp_host_settings_t;

wp_host_settings_t wp_host_settings_default(void);
bool wp_host_settings_eq(const wp_host_settings_t *a, const wp_host_settings_t *b);

typedef struct wp_ui_prefs {
    char theme[16];
    bool use_accent;
    bool has_show_case_popup;
    bool show_case_popup;
    char language[32];
    double window_height;
    bool first_run_done;
    bool has_dismissed_update;
    char dismissed_update[64];
    bool mixer_hide_disconnected;
    bool mixer_hide_disabled;
} wp_ui_prefs_t;

wp_ui_prefs_t wp_ui_prefs_default(void);
bool wp_ui_prefs_eq(const wp_ui_prefs_t *a, const wp_ui_prefs_t *b);

typedef struct wp_mic_config {
    uint8_t mode_mask; /* bits 0..2 for WP_MIC_MODE_* */
    char models[3][64];
    bool has_enhancement;
    char enhancement[64];
} wp_mic_config_t;

wp_mic_config_t wp_mic_config_default(void);
wp_mic_mode_t wp_mic_config_effective_mode(const wp_mic_config_t *cfg, wp_mic_mode_t saved);

typedef struct wp_mixer_volume {
    char *id;
    int volume;
} wp_mixer_volume_t;

typedef struct wp_mixer_config {
    bool enabled;
    char **sources;
    size_t source_count;
    wp_mixer_volume_t *volumes;
    size_t volume_count;
} wp_mixer_config_t;

void wp_mixer_config_init_default(wp_mixer_config_t *cfg);
bool wp_mixer_config_copy(wp_mixer_config_t *dst, const wp_mixer_config_t *src);
void wp_mixer_config_free(wp_mixer_config_t *cfg);
int wp_mixer_config_get_volume(const wp_mixer_config_t *cfg, const char *id);

typedef struct wp_shortcut {
    int vk;
    int mods;
} wp_shortcut_t;

typedef struct wp_hotkey_binding {
    char *action;
    wp_shortcut_t shortcut;
} wp_hotkey_binding_t;

typedef struct wp_hotkey_config {
    bool has_bindings;
    wp_hotkey_binding_t *bindings;
    size_t binding_count;
    bool sounds;
} wp_hotkey_config_t;

void wp_hotkey_config_init_default(wp_hotkey_config_t *cfg);
bool wp_hotkey_config_copy(wp_hotkey_config_t *dst, const wp_hotkey_config_t *src);
void wp_hotkey_config_free(wp_hotkey_config_t *cfg);

typedef struct wp_device_model {
    char number[32];
    char name[64];
} wp_device_model_t;

typedef bool (*wp_entry_exists_cb)(uint64_t stored_ft_utc, void *ctx);
typedef void (*wp_host_settings_changed_cb)(void *ctx, uint64_t addr, const wp_host_settings_t *settings);
typedef void (*wp_mic_config_changed_cb)(void *ctx, const wp_mic_config_t *cfg);

typedef struct wp_settings wp_settings_t;

wp_settings_t *wp_settings_create(void);
wp_settings_t *wp_settings_create_at(const wchar_t *dir, const wchar_t *legacy_file);
void wp_settings_destroy(wp_settings_t *s);

void wp_settings_set_host_listener(wp_settings_t *s, wp_host_settings_changed_cb cb, void *ctx);
void wp_settings_set_mic_listener(wp_settings_t *s, wp_mic_config_changed_cb cb, void *ctx);
bool wp_settings_add_host_listener(wp_settings_t *s, wp_host_settings_changed_cb cb, void *ctx);
void wp_settings_remove_host_listener(wp_settings_t *s, void *ctx);
bool wp_settings_add_mic_listener(wp_settings_t *s, wp_mic_config_changed_cb cb, void *ctx);
void wp_settings_remove_mic_listener(wp_settings_t *s, void *ctx);

bool wp_settings_load_failed(wp_settings_t *s);

uint64_t wp_settings_get_last_used(wp_settings_t *s);
void wp_settings_set_last_used(wp_settings_t *s, uint64_t address);

wp_ui_prefs_t wp_settings_get_ui(wp_settings_t *s);
void wp_settings_set_ui(wp_settings_t *s, const wp_ui_prefs_t *prefs);

wp_mic_config_t wp_settings_get_mic(wp_settings_t *s);
void wp_settings_set_mic(wp_settings_t *s, const wp_mic_config_t *cfg);

void wp_settings_get_mixer(wp_settings_t *s, wp_mixer_config_t *out_cfg);
void wp_settings_set_mixer(wp_settings_t *s, const wp_mixer_config_t *cfg);

void wp_settings_get_hotkeys(wp_settings_t *s, wp_hotkey_config_t *out_cfg);
void wp_settings_set_hotkeys(wp_settings_t *s, const wp_hotkey_config_t *cfg);

wp_host_settings_t wp_settings_get_host(wp_settings_t *s, uint64_t address);
void wp_settings_set_host(wp_settings_t *s, uint64_t address, const wp_host_settings_t *hs);
void wp_settings_set_host_if_missing(wp_settings_t *s, uint64_t address, const wp_host_settings_t *hs);

bool wp_settings_get_model(wp_settings_t *s, uint64_t address, wp_device_model_t *out_model);
void wp_settings_set_model(wp_settings_t *s, uint64_t address, const wp_device_model_t *model);

uint32_t wp_settings_get_capabilities(wp_settings_t *s, uint64_t address);
void wp_settings_set_capabilities(wp_settings_t *s, uint64_t address, uint32_t caps);

wp_stem_modes_t wp_settings_get_stem_modes(wp_settings_t *s, uint64_t address);
void wp_settings_set_stem_modes(wp_settings_t *s, uint64_t address, wp_stem_modes_t modes);

bool wp_settings_get_ear_detection(wp_settings_t *s, uint64_t address);
void wp_settings_set_ear_detection(wp_settings_t *s, uint64_t address, bool on);

bool wp_settings_get_allow_off(wp_settings_t *s, uint64_t address);
void wp_settings_set_allow_off(wp_settings_t *s, uint64_t address, bool on);

wp_mic_side_t wp_settings_get_mic_side(wp_settings_t *s, uint64_t address);
void wp_settings_set_mic_side(wp_settings_t *s, uint64_t address, wp_mic_side_t side);

wp_pod_settings_t wp_settings_get_pod_settings(wp_settings_t *s, uint64_t address);
void wp_settings_set_pod_settings(wp_settings_t *s, uint64_t address, const wp_pod_settings_t *ps);

bool wp_settings_has_keys(wp_settings_t *s, uint64_t address);
bool wp_settings_get_keys(wp_settings_t *s, uint64_t address, wp_proximity_keys_t *out_keys);
/* Returns true if keys were new or changed (and written to keys.bin). */
bool wp_settings_set_keys(wp_settings_t *s, uint64_t address, const wp_proximity_keys_t *keys);

/* Returns true if re-paired (old entry gone -> remembered caps & pod settings cleared). */
bool wp_settings_set_pairing_date(wp_settings_t *s, uint64_t address, uint64_t filetime_utc,
                                  wp_entry_exists_cb entry_exists, void *ctx);

#endif /* XPODS_CORE_SETTINGS_H */
