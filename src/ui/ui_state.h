#ifndef XPODS_UI_STATE_H
#define XPODS_UI_STATE_H

#include "common/win32_sync.h"
#include "core/device_state.h"
#include "core/models.h"
#include "core/settings.h"
#include "core/service_status.h"
#include "audio/mic_pipeline.h"
#include "audio/mixer.h"
#include "nearby/nearby_service.h"
#include "ui/art.h"
#include "ui/hotkeys.h"
#include "ui/theme.h"

#define WP_UI_MAX_DEVICES   16
#define WP_UI_MAX_MIXER     64
#define WP_UI_MAX_OFFERS    8

typedef enum wp_ui_page {
    WP_PAGE_HOME = 0,
    WP_PAGE_CONTROLS,
    WP_PAGE_HEARING,
    WP_PAGE_WINDOWS,
    WP_PAGE_MIC_MODES,
    WP_PAGE_ENHANCEMENT,
    WP_PAGE_MIXER,
    WP_PAGE_HOTKEYS,
    WP_PAGE_FIRST_RUN,
    WP_PAGE_EMPTY,
    WP_PAGE_PAIR,
    WP_PAGE_RESTART_NEEDED,
    WP_PAGE_UNSUPPORTED,
    WP_PAGE_LEGAL,
    WP_PAGE_COUNT
} wp_ui_page_t;

typedef enum wp_ui_toast_id {
    WP_TOAST_NONE = 0,
    WP_TOAST_NO_RESPONSE,
    WP_TOAST_CONNECT_FAILED,
    WP_TOAST_BLUETOOTH_OFF,
    WP_TOAST_MIC_FAILED,
    WP_TOAST_LOW_LATENCY_FAILED,
    WP_TOAST_HANDS_FREE_FAILED,
    WP_TOAST_DISCONNECT_FAILED,
    WP_TOAST_MIC_MODEL_FAILED,
    WP_TOAST_MIC_MODE_STOPPED,
    WP_TOAST_SETTINGS_RESET,
    WP_TOAST_SERVICE_DOWN,
    WP_TOAST_RESTART_TO_FINISH,
    WP_TOAST_BLUETOOTH_NATIVE,
    WP_TOAST_UPDATE_FAILED
} wp_ui_toast_id_t;

typedef enum wp_osd_tone {
    WP_OSD_ON      = 0,
    WP_OSD_MODE    = 1,
    WP_OSD_PENDING = 2,
    WP_OSD_FAIL    = 3
} wp_osd_tone_t;

typedef struct wp_osd_item {
    wp_icon_id_t icon;
    wp_osd_tone_t tone;
    bool busy;
    char title[96];
    char detail[160];
} wp_osd_item_t;

typedef struct wp_ui_device_view {
    uint64_t address;
    char name[248];
    char model_number[32];
    char model_name[64];
    wp_art_id_t art;
    char asset_id[16];
    char anim_id[16];
    bool single_battery;
    bool stereo_mic;
    bool link_up;
    bool has_keys;
    bool attached;
    bool retrying;
    bool idle_user_disconnected;
    bool idle_attach_gave_up;
    bool nearby;
    bool hands_free_changing;
    bool hd_voice_on;
    bool hd_voice_allowed;
    uint32_t capabilities;
    wp_session_status_t session_status;

    /* Display battery (0..100 or -1 for not reported). */
    int bat_left;
    bool chg_left;
    int bat_right;
    bool chg_right;
    int bat_case;
    bool chg_case;
    int bat_headphone;
    bool chg_headphone;

    /* Ear status. */
    bool has_left_ear;
    wp_ear_status_t left_ear;
    bool has_right_ear;
    wp_ear_status_t right_ear;

    /* Pod settings & state. */
    bool has_listening_mode;
    wp_listening_mode_t listening_mode;
    bool has_ear_detection;
    bool ear_detection;
    bool has_conversation_awareness;
    bool conversation_awareness;
    bool has_personalized_volume;
    bool personalized_volume;
    bool has_one_bud_anc;
    bool one_bud_anc;
    bool has_allow_off;
    bool allow_off;
    bool has_mic_side;
    wp_mic_side_t mic_side;
    bool has_press_speed;
    wp_press_speed_t press_speed;
    bool has_hold_duration;
    wp_hold_duration_t hold_duration;
    bool has_tone_volume;
    uint8_t tone_volume;
    bool has_stem_modes;
    wp_stem_modes_t stem_modes;
    bool has_hearing_aid_enrolled;
    bool hearing_aid_enrolled;
    bool hearing_aid_enabled;
    bool has_media_assist_calls;
    bool media_assist_calls;
    bool has_media_assist_media;
    bool media_assist_media;
    bool heart_rate_supported;
    wp_heart_rate_status_t heart_rate_status;
    bool has_heart_rate_bpm;
    uint8_t heart_rate_bpm;

    /* Host settings. */
    wp_host_settings_t host;
} wp_ui_device_view_t;

typedef struct wp_ui_mixer_dev {
    char id[192];
    char name[160];
    wp_mixer_flow_t flow;
    wp_mixer_state_t state;
    bool picked;
    int volume;
} wp_ui_mixer_dev_t;

typedef struct wp_ui_hk_view {
    bool has_shortcut;
    wp_shortcut_t sc;
    wp_hotkey_status_t status;
    char other_action[40];
} wp_ui_hk_view_t;

typedef struct wp_ui_toast {
    wp_ui_toast_id_t id;
    char code[32];
} wp_ui_toast_t;

typedef struct wp_ui_model {
    wp_ui_palette_t pal;
    wp_ui_page_t page;
    wp_ui_page_t prev_page;

    /* Window / UI local ephemeral state. */
    bool device_menu_open;
    bool restart_confirm;
    bool startup_enabled;
    wp_ui_prefs_t prefs;
    wp_app_service_state_t svc_state;
    char svc_detail[32];
    wp_update_info_t update;

    /* Devices & selection. */
    wp_ui_device_view_t devices[WP_UI_MAX_DEVICES];
    int device_count;
    int selected_idx; /* -1 if none */

    /* Audio / Mic. */
    wp_mic_status_t mic_status;
    char mic_fault[8];
    wp_mic_config_t mic_cfg;
    char mic_loading_mode[64];
    char mic_loading_enh[64];
    bool mixer_enabled;
    wp_ui_mixer_dev_t mixer_devs[WP_UI_MAX_MIXER];
    int mixer_count;

    /* Hotkeys & recording state. */
    bool hk_sounds;
    wp_ui_hk_view_t hk[WP_HOTKEY_ACTION_COUNT];
    int hk_recording_idx; /* -1 if idle */
    int hk_held_mods;
    bool hk_need_mod;

    /* Toast. */
    wp_ui_toast_t toast;

    /* Nearby popup. */
    wp_nearby_offer_t offers[WP_UI_MAX_OFFERS];
    int offer_count;
    bool popup_show_hint;

    /* OSD. */
    wp_osd_item_t osd;
} wp_ui_model_t;

typedef struct wp_ui_actions {
    void *ctx;
    void (*navigate)(void *ctx, wp_ui_page_t page);
    void (*back)(void *ctx);
    void (*win_minimize)(void *ctx);
    void (*win_close)(void *ctx);
    void (*win_drag)(void *ctx);

    void (*first_run_agree)(void *ctx, bool start_with_windows);
    void (*open_bluetooth_settings)(void *ctx);
    void (*open_add_device)(void *ctx);
    void (*open_license)(void *ctx);
    void (*open_notices)(void *ctx);
    void (*open_release_notes)(void *ctx);
    void (*open_support)(void *ctx);
    void (*restart_now)(void *ctx);
    void (*restart_later)(void *ctx);

    void (*select_device)(void *ctx, uint64_t addr);
    void (*connect_device)(void *ctx, uint64_t addr);
    void (*disconnect_device)(void *ctx);

    void (*set_listening_mode)(void *ctx, wp_listening_mode_t mode);
    void (*set_ear_detection)(void *ctx, bool on);
    void (*set_conversation_awareness)(void *ctx, bool on);
    void (*set_duck_percent)(void *ctx, int pct, bool commit);
    void (*set_one_bud_anc)(void *ctx, bool on);
    void (*set_personalized_volume)(void *ctx, bool on);
    void (*set_allow_off)(void *ctx, bool on);
    void (*set_heart_rate)(void *ctx, bool on);
    void (*set_hearing_aid)(void *ctx, bool on);
    void (*set_media_assist_media)(void *ctx, bool on);
    void (*set_media_assist_calls)(void *ctx, bool on);
    void (*set_mic_side)(void *ctx, wp_mic_side_t side);
    void (*set_stem_modes)(void *ctx, wp_stem_modes_t modes);
    void (*set_press_speed)(void *ctx, wp_press_speed_t speed);
    void (*set_hold_duration)(void *ctx, wp_hold_duration_t dur);
    void (*set_tone_volume)(void *ctx, uint8_t vol, bool commit);

    void (*set_hands_free_disabled)(void *ctx, bool disabled);
    void (*set_hd_voice)(void *ctx, bool on);
    void (*set_low_latency)(void *ctx, bool on);
    void (*set_low_latency_mic)(void *ctx, bool on);
    void (*set_mic_mode)(void *ctx, wp_mic_mode_t mode);
    void (*set_mic_modes_mask)(void *ctx, uint8_t mask);
    void (*set_mic_model)(void *ctx, wp_mic_mode_t mode, const char *id);
    void (*set_mic_enhancement)(void *ctx, const char *id);

    void (*set_mixer_enabled)(void *ctx, bool on);
    void (*set_mixer_hide_disconnected)(void *ctx, bool hide);
    void (*set_mixer_hide_disabled)(void *ctx, bool hide);
    void (*set_mixer_picked)(void *ctx, const char *id, bool on);
    void (*set_mixer_volume)(void *ctx, const char *id, int pct, bool commit);

    void (*set_hotkey_sounds)(void *ctx, bool on);
    void (*hotkey_start_record)(void *ctx, int action_idx);
    void (*hotkey_cancel_record)(void *ctx);
    void (*hotkey_clear)(void *ctx, int action_idx);

    void (*set_startup)(void *ctx, bool on);
    void (*set_case_popup)(void *ctx, bool on);
    void (*set_theme)(void *ctx, const char *theme);
    void (*set_use_accent)(void *ctx, bool on);
    void (*set_auto_update)(void *ctx, bool on);
    void (*check_update)(void *ctx);
    void (*update_now)(void *ctx);
    void (*dismiss_update)(void *ctx);
    void (*dismiss_toast)(void *ctx);

    void (*popup_connect)(void *ctx, uint64_t addr);
    void (*popup_cancel)(void *ctx);
    void (*popup_dismiss)(void *ctx, uint64_t addr);
    void (*popup_close)(void *ctx);
    void (*popup_open_main)(void *ctx);
} wp_ui_actions_t;

/* Render entrypoints implemented in pages_home.c, pages_sub.c, pages_popup_osd.c. */
void wp_ui_render_main(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act);
void wp_ui_render_home(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act);
void wp_ui_render_subpage(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act);
void wp_ui_render_popup(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act);
void wp_ui_render_osd(cui_ctx *ui, wp_ui_model_t *m);

/* Shared helpers in pages_home.c. */
const char *wp_ui_page_title(wp_ui_page_t page);
const wp_ui_device_view_t *wp_ui_cur_device(const wp_ui_model_t *m);
wp_mic_mode_t wp_ui_effective_mic_mode(const wp_ui_model_t *m, wp_mic_mode_t saved);
const char *wp_ui_mic_mode_label(wp_mic_mode_t mode);
const char *wp_ui_enh_label(const char *id);
const char *wp_ui_hk_action_name(const char *action, char *buf, size_t cap);

#endif /* XPODS_UI_STATE_H */
