#ifndef XPODS_UI_HOTKEYS_H
#define XPODS_UI_HOTKEYS_H

#include "common/win32_sync.h"
#include "core/settings.h"

#define WP_HOTKEY_ACTION_COUNT 26
#define WP_HOTKEY_FIRST_ID     100
#define WP_POPUP_HOTKEY_ID     1

typedef enum wp_hotkey_status {
    WP_HK_OK       = 0,
    WP_HK_TOGGLE   = 1,
    WP_HK_CONFLICT = 2,
    WP_HK_TAKEN    = 3,
    WP_HK_RESERVED = 4
} wp_hotkey_status_t;

typedef struct wp_hotkey_reg_iface {
    bool (*reg)(void *ctx, int id, uint32_t mods, uint32_t vk);
    void (*unreg)(void *ctx, int id);
    void *ctx;
} wp_hotkey_reg_iface_t;

typedef struct wp_hk_group {
    char setting[32];
    const char *actions[8];
    int count;
} wp_hk_group_t;

typedef struct wp_hotkeys wp_hotkeys_t;

extern const char *const WP_HOTKEY_ACTIONS[WP_HOTKEY_ACTION_COUNT];

bool wp_hotkeys_is_action(const char *action);
void wp_hotkeys_setting_of(const char *action, char out[32]);

wp_hotkeys_t *wp_hotkeys_create(const wp_hotkey_reg_iface_t *reg);
void wp_hotkeys_destroy(wp_hotkeys_t *hk);

/* Builds effective bindings from config (defaults if !cfg->has_bindings). Caller frees with wp_hotkey_config_free. */
void wp_hotkeys_effective(const wp_hotkey_config_t *cfg, wp_hotkey_config_t *out);

void wp_hotkeys_apply(wp_hotkeys_t *hk, const wp_hotkey_config_t *bindings);
void wp_hotkeys_pause(wp_hotkeys_t *hk, bool paused);

wp_hotkey_status_t wp_hotkeys_status_of(const wp_hotkeys_t *hk, const char *action);
bool wp_hotkeys_get_binding(const wp_hotkeys_t *hk, const char *action, wp_shortcut_t *out);
int wp_hotkeys_shared_with(const wp_hotkeys_t *hk, const char *action,
                           const char *out_actions[WP_HOTKEY_ACTION_COUNT]);

/* Resolves a WM_HOTKEY id into runnable setting groups. Returns group count. */
int wp_hotkeys_resolve(const wp_hotkeys_t *hk, int id,
                       wp_hk_group_t out_groups[16], bool *out_conflicted);

#endif /* XPODS_UI_HOTKEYS_H */
