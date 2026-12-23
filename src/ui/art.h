#ifndef XPODS_UI_ART_H
#define XPODS_UI_ART_H

#include "common/win32_sync.h"
#include "ui/theme.h"

typedef enum wp_icon_id {
    WP_ICO_NONE = 0,
    WP_ICO_CHEVRON_DOWN,
    WP_ICO_CHEVRON_RIGHT,
    WP_ICO_CHEVRON_LEFT,
    WP_ICO_CLOSE,
    WP_ICO_MINIMIZE,
    WP_ICO_CHECK,
    WP_ICO_PLUS,
    WP_ICO_DOWNLOAD,
    WP_ICO_BOLT,
    WP_ICO_HEART,
    WP_ICO_INFO,
    WP_ICO_WARNING,
    WP_ICO_ERROR,
    WP_ICO_MIC,
    WP_ICO_PC,
    WP_ICO_PRESS,
    WP_ICO_EXTERNAL,
    WP_ICO_BLUETOOTH,
    WP_ICO_POWER,
    WP_ICO_DOUBLE,
    WP_ICO_HOLD,
    WP_ICO_TONE,
    WP_ICO_NC_OFF,
    WP_ICO_NC_ANC,
    WP_ICO_NC_TRANSPARENCY,
    WP_ICO_NC_ADAPTIVE,
    WP_ICO_CYCLE,
    WP_ICO_MIC_STANDARD,
    WP_ICO_MIC_VOICE,
    WP_ICO_MIC_WIDE,
    WP_ICO_MIXER,
    WP_ICO_LATENCY,
    WP_ICO_HANDS_FREE,
    WP_ICO_CONVERSATION,
    WP_ICO_EAR,
    WP_ICO_MEDIA_ASSIST,
    WP_ICO_WINDOW,
    WP_ICO_KEYBOARD,
    WP_ICO_TRASH,
    WP_ICO_WIN,
    WP_ICO_SHIFT,
    WP_ICO_ENTER,
    WP_ICO_BACKSPACE,
    WP_ICO_ARROW_UP,
    WP_ICO_ARROW_DOWN,
    WP_ICO_ARROW_LEFT,
    WP_ICO_ARROW_RIGHT
} wp_icon_id_t;

typedef enum wp_glyph_id {
    WP_GLYPH_BUD_LEFT = 0,
    WP_GLYPH_BUD_RIGHT,
    WP_GLYPH_CASE_PRO,
    WP_GLYPH_CASE,
    WP_GLYPH_MAX,
    WP_GLYPH_PAIR
} wp_glyph_id_t;

typedef enum wp_art_id {
    WP_ART_PRO = 0,
    WP_ART_AIRPODS,
    WP_ART_AIRPODS4,
    WP_ART_MAX,
    WP_ART_EMPTY
} wp_art_id_t;

wp_art_id_t wp_art_id_from_name(const char *name);
wp_icon_id_t wp_icon_id_from_name(const char *name);

void wp_draw_icon(cui_ctx *ui, wp_icon_id_t icon, cui_rect r, cui_color color);
void wp_draw_glyph(cui_ctx *ui, wp_glyph_id_t glyph, cui_rect r, cui_color color);
void wp_draw_art(cui_ctx *ui, wp_art_id_t art, cui_rect r, const wp_ui_palette_t *pal);
void wp_draw_model_art(cui_ctx *ui, wp_art_id_t fallback_art, const char *asset_id,
                       cui_rect r, const wp_ui_palette_t *pal);
bool wp_art_has_anim(wp_art_id_t fallback_art, const char *anim_id);
bool wp_draw_model_anim(cui_ctx *ui, wp_art_id_t fallback_art, const char *anim_id,
                        const char *asset_id, double time_sec, cui_rect r,
                        const wp_ui_palette_t *pal);
void wp_art_invalidate_ctx(cui_ctx *ui);
void wp_draw_spinner(cui_ctx *ui, cui_rect r, cui_color color, double time_sec);
void wp_draw_battery_ring(cui_ctx *ui, cui_rect r, int pct, bool charging,
                          wp_glyph_id_t glyph, bool compact, const wp_ui_palette_t *pal);
void wp_draw_weight_meter(cui_ctx *ui, cui_rect r, const char *weight, const wp_ui_palette_t *pal);

/* Keycap helpers (matches ref/xpods/ui/src/components/keycaps.tsx). */
#define WP_MOD_ALT   1
#define WP_MOD_CTRL  2
#define WP_MOD_SHIFT 4
#define WP_MOD_WIN   8

typedef struct wp_keycap {
    char label[24];
    char text[24];
    wp_icon_id_t icon;
} wp_keycap_t;

bool wp_keycap_is_punctuation(int vk);
int wp_keycap_mods(int mods, wp_keycap_t out[4]);
bool wp_keycap_vk(int vk, uint32_t mapped_char, wp_keycap_t *out);
void wp_keycap_format_shortcut(int vk, int mods, uint32_t mapped_char, char *out, size_t cap);

#endif /* XPODS_UI_ART_H */
