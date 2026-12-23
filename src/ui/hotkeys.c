#include "ui/hotkeys.h"
#include "ui/art.h"
#include "common/log.h"
#include <stdlib.h>
#include <string.h>

const char *const WP_HOTKEY_ACTIONS[WP_HOTKEY_ACTION_COUNT] = {
    "noise.cycle", "noise.off", "noise.transparency", "noise.adaptive", "noise.noiseCancellation",
    "mic.cycle", "mic.standard", "mic.voiceIsolation", "mic.wideSpectrum",
    "mixer.on", "mixer.off",
    "lowLatency.on", "lowLatency.off",
    "lowLatencyMic.on", "lowLatencyMic.off",
    "handsFree.on", "handsFree.off",
    "conversation.on", "conversation.off",
    "hearingAid.on", "hearingAid.off",
    "mediaAssist.on", "mediaAssist.off",
    "connection.on", "connection.off",
    "window.toggle"
};

static char *hk_strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *c = (char *)malloc(n);
    if (c) memcpy(c, s, n);
    return c;
}

static bool sc_eq(wp_shortcut_t a, wp_shortcut_t b) {
    return a.vk == b.vk && a.mods == b.mods;
}

static const wp_shortcut_t g_popup_shortcut = { 0x41, WP_MOD_WIN | WP_MOD_SHIFT };

typedef struct hk_entry {
    char action[40];
    wp_shortcut_t sc;
    wp_hotkey_status_t status;
} hk_entry_t;

typedef struct hk_reg_slot {
    int id;
    wp_shortcut_t sc;
} hk_reg_slot_t;

struct wp_hotkeys {
    wp_hotkey_reg_iface_t reg;
    hk_entry_t entries[WP_HOTKEY_ACTION_COUNT];
    int entry_count;
    hk_reg_slot_t reg_slots[WP_HOTKEY_ACTION_COUNT];
    int reg_count;
    bool paused;
};

bool wp_hotkeys_is_action(const char *action) {
    if (!action) return false;
    for (int i = 0; i < WP_HOTKEY_ACTION_COUNT; i++) {
        if (strcmp(WP_HOTKEY_ACTIONS[i], action) == 0) return true;
    }
    return false;
}

void wp_hotkeys_setting_of(const char *action, char out[32]) {
    out[0] = '\0';
    if (!action) return;
    const char *dot = strchr(action, '.');
    if (!dot) {
        strncpy_s(out, 32, action, _TRUNCATE);
        return;
    }
    size_t n = (size_t)(dot - action);
    if (n > 31) n = 31;
    memcpy(out, action, n);
    out[n] = '\0';
}

void wp_hotkeys_effective(const wp_hotkey_config_t *cfg, wp_hotkey_config_t *out) {
    wp_hotkey_config_init_default(out);
    if (!cfg || !cfg->has_bindings) {
        /* Defaults: Win+Alt+N, Win+Alt+V, Win+Alt+L (on+off toggle pair). */
        static const struct { const char *a; int vk; } defs[4] = {
            { "noise.cycle",       0x4E },
            { "mic.cycle",         0x56 },
            { "lowLatencyMic.on",  0x4C },
            { "lowLatencyMic.off", 0x4C }
        };
        out->has_bindings = true;
        out->sounds = cfg ? cfg->sounds : true;
        out->bindings = (wp_hotkey_binding_t *)calloc(4, sizeof(wp_hotkey_binding_t));
        if (!out->bindings) return;
        for (int i = 0; i < 4; i++) {
            out->bindings[i].action = hk_strdup(defs[i].a);
            out->bindings[i].shortcut.vk = defs[i].vk;
            out->bindings[i].shortcut.mods = WP_MOD_WIN | WP_MOD_ALT;
        }
        out->binding_count = 4;
        return;
    }
    out->has_bindings = true;
    out->sounds = cfg->sounds;
    if (cfg->binding_count == 0) return;
    out->bindings = (wp_hotkey_binding_t *)calloc(cfg->binding_count, sizeof(wp_hotkey_binding_t));
    if (!out->bindings) return;
    for (size_t i = 0; i < cfg->binding_count; i++) {
        if (wp_hotkeys_is_action(cfg->bindings[i].action)) {
            out->bindings[out->binding_count].action = hk_strdup(cfg->bindings[i].action);
            out->bindings[out->binding_count].shortcut = cfg->bindings[i].shortcut;
            out->binding_count++;
        }
    }
}

wp_hotkeys_t *wp_hotkeys_create(const wp_hotkey_reg_iface_t *reg) {
    wp_hotkeys_t *hk = (wp_hotkeys_t *)calloc(1, sizeof(*hk));
    if (!hk) return NULL;
    if (reg) hk->reg = *reg;
    return hk;
}

static void unreg_all(wp_hotkeys_t *hk) {
    if (hk->reg.unreg) {
        for (int i = 0; i < hk->reg_count; i++) {
            hk->reg.unreg(hk->reg.ctx, hk->reg_slots[i].id);
        }
    }
    hk->reg_count = 0;
}

void wp_hotkeys_destroy(wp_hotkeys_t *hk) {
    if (!hk) return;
    unreg_all(hk);
    free(hk);
}

static int action_order(const char *a) {
    for (int i = 0; i < WP_HOTKEY_ACTION_COUNT; i++) {
        if (strcmp(WP_HOTKEY_ACTIONS[i], a) == 0) return i;
    }
    return 999;
}

static int group_by_setting(const hk_entry_t *entries, int count, wp_shortcut_t sc,
                            wp_hk_group_t out[16]) {
    int gcount = 0;
    for (int ai = 0; ai < WP_HOTKEY_ACTION_COUNT; ai++) {
        const char *act = WP_HOTKEY_ACTIONS[ai];
        bool matched = false;
        for (int ei = 0; ei < count; ei++) {
            if (sc_eq(entries[ei].sc, sc) && strcmp(entries[ei].action, act) == 0) {
                matched = true;
                break;
            }
        }
        if (!matched) continue;
        char setting[32];
        wp_hotkeys_setting_of(act, setting);
        int gi = -1;
        for (int k = 0; k < gcount; k++) {
            if (strcmp(out[k].setting, setting) == 0) { gi = k; break; }
        }
        if (gi < 0 && gcount < 16) {
            gi = gcount++;
            strncpy_s(out[gi].setting, sizeof(out[gi].setting), setting, _TRUNCATE);
            out[gi].count = 0;
        }
        if (gi >= 0 && out[gi].count < 8) {
            out[gi].actions[out[gi].count++] = act;
        }
    }
    return gcount;
}

static bool is_toggle_pair(const wp_hk_group_t *g) {
    if (g->count != 2) return false;
    char on_name[40], off_name[40];
    snprintf(on_name, sizeof(on_name), "%s.on", g->setting);
    snprintf(off_name, sizeof(off_name), "%s.off", g->setting);
    bool has_on = (strcmp(g->actions[0], on_name) == 0 || strcmp(g->actions[1], on_name) == 0);
    bool has_off = (strcmp(g->actions[0], off_name) == 0 || strcmp(g->actions[1], off_name) == 0);
    return has_on && has_off;
}

static void register_all(wp_hotkeys_t *hk) {
    wp_shortcut_t seen[WP_HOTKEY_ACTION_COUNT];
    int seen_count = 0;
    int next_id = WP_HOTKEY_FIRST_ID;

    for (int i = 0; i < hk->entry_count; i++) {
        wp_shortcut_t sc = hk->entries[i].sc;
        bool dup = false;
        for (int j = 0; j < seen_count; j++) {
            if (sc_eq(seen[j], sc)) { dup = true; break; }
        }
        if (dup) continue;
        seen[seen_count++] = sc;

        wp_hotkey_status_t fail = WP_HK_OK;
        if (sc_eq(sc, g_popup_shortcut)) {
            fail = WP_HK_RESERVED;
        } else {
            bool ok = true;
            if (hk->reg.reg) {
                ok = hk->reg.reg(hk->reg.ctx, next_id, (uint32_t)sc.mods, (uint32_t)sc.vk);
            }
            if (ok) {
                hk->reg_slots[hk->reg_count].id = next_id;
                hk->reg_slots[hk->reg_count].sc = sc;
                hk->reg_count++;
            } else {
                fail = WP_HK_TAKEN;
            }
        }
        next_id++;
        if (fail != WP_HK_OK) {
            WP_LOG_INFO("hotkeys", "vk 0x%02X mods %d not registered: %d", sc.vk, sc.mods, (int)fail);
            for (int k = 0; k < hk->entry_count; k++) {
                if (sc_eq(hk->entries[k].sc, sc)) {
                    hk->entries[k].status = fail;
                }
            }
        }
    }
}

void wp_hotkeys_apply(wp_hotkeys_t *hk, const wp_hotkey_config_t *bindings) {
    if (!hk) return;
    unreg_all(hk);
    hk->entry_count = 0;
    if (bindings) {
        for (size_t i = 0; i < bindings->binding_count && hk->entry_count < WP_HOTKEY_ACTION_COUNT; i++) {
            const char *a = bindings->bindings[i].action;
            if (!wp_hotkeys_is_action(a)) continue;
            /* Replace if duplicate action appears. */
            int slot = -1;
            for (int j = 0; j < hk->entry_count; j++) {
                if (strcmp(hk->entries[j].action, a) == 0) { slot = j; break; }
            }
            if (slot < 0) slot = hk->entry_count++;
            strncpy_s(hk->entries[slot].action, sizeof(hk->entries[slot].action), a, _TRUNCATE);
            hk->entries[slot].sc = bindings->bindings[i].shortcut;
            hk->entries[slot].status = WP_HK_OK;
        }
    }

    wp_shortcut_t seen[WP_HOTKEY_ACTION_COUNT];
    int seen_count = 0;
    for (int i = 0; i < hk->entry_count; i++) {
        wp_shortcut_t sc = hk->entries[i].sc;
        bool dup = false;
        for (int j = 0; j < seen_count; j++) {
            if (sc_eq(seen[j], sc)) { dup = true; break; }
        }
        if (dup) continue;
        seen[seen_count++] = sc;

        wp_hk_group_t groups[16];
        int gcount = group_by_setting(hk->entries, hk->entry_count, sc, groups);
        bool has_noise = false, has_mic = false;
        for (int gi = 0; gi < gcount; gi++) {
            if (strcmp(groups[gi].setting, "noise") == 0) has_noise = true;
            if (strcmp(groups[gi].setting, "mic") == 0) has_mic = true;
        }
        bool noise_and_mic = has_noise && has_mic;
        for (int gi = 0; gi < gcount; gi++) {
            wp_hotkey_status_t st;
            if (noise_and_mic && (strcmp(groups[gi].setting, "noise") == 0 ||
                                  strcmp(groups[gi].setting, "mic") == 0)) {
                st = WP_HK_CONFLICT;
            } else if (groups[gi].count == 1) {
                st = WP_HK_OK;
            } else if (is_toggle_pair(&groups[gi])) {
                st = WP_HK_TOGGLE;
            } else {
                st = WP_HK_CONFLICT;
            }
            for (int ai = 0; ai < groups[gi].count; ai++) {
                for (int ei = 0; ei < hk->entry_count; ei++) {
                    if (strcmp(hk->entries[ei].action, groups[gi].actions[ai]) == 0) {
                        hk->entries[ei].status = st;
                    }
                }
            }
        }
    }

    if (!hk->paused) {
        register_all(hk);
    }
}

void wp_hotkeys_pause(wp_hotkeys_t *hk, bool paused) {
    if (!hk || hk->paused == paused) return;
    hk->paused = paused;
    if (paused) {
        unreg_all(hk);
    } else {
        register_all(hk);
    }
}

wp_hotkey_status_t wp_hotkeys_status_of(const wp_hotkeys_t *hk, const char *action) {
    if (!hk || !action) return WP_HK_OK;
    for (int i = 0; i < hk->entry_count; i++) {
        if (strcmp(hk->entries[i].action, action) == 0) return hk->entries[i].status;
    }
    return WP_HK_OK;
}

bool wp_hotkeys_get_binding(const wp_hotkeys_t *hk, const char *action, wp_shortcut_t *out) {
    if (!hk || !action) return false;
    for (int i = 0; i < hk->entry_count; i++) {
        if (strcmp(hk->entries[i].action, action) == 0) {
            if (out) *out = hk->entries[i].sc;
            return true;
        }
    }
    return false;
}

int wp_hotkeys_shared_with(const wp_hotkeys_t *hk, const char *action,
                           const char *out_actions[WP_HOTKEY_ACTION_COUNT]) {
    if (!hk || !action) return 0;
    wp_shortcut_t sc;
    if (!wp_hotkeys_get_binding(hk, action, &sc)) return 0;
    int n = 0;
    for (int i = 0; i < hk->entry_count; i++) {
        if (sc_eq(hk->entries[i].sc, sc) && strcmp(hk->entries[i].action, action) != 0) {
            out_actions[n++] = WP_HOTKEY_ACTIONS[action_order(hk->entries[i].action)];
        }
    }
    return n;
}

int wp_hotkeys_resolve(const wp_hotkeys_t *hk, int id,
                       wp_hk_group_t out_groups[16], bool *out_conflicted) {
    if (out_conflicted) *out_conflicted = false;
    if (!hk || !out_groups) return 0;
    bool found = false;
    wp_shortcut_t sc = { 0, 0 };
    for (int i = 0; i < hk->reg_count; i++) {
        if (hk->reg_slots[i].id == id) { sc = hk->reg_slots[i].sc; found = true; break; }
    }
    if (!found) return 0;

    wp_hk_group_t all[16];
    int gcount = group_by_setting(hk->entries, hk->entry_count, sc, all);
    int out_n = 0;
    for (int i = 0; i < gcount; i++) {
        if (wp_hotkeys_status_of(hk, all[i].actions[0]) == WP_HK_CONFLICT) {
            if (out_conflicted) *out_conflicted = true;
        } else {
            out_groups[out_n++] = all[i];
        }
    }
    return out_n;
}
