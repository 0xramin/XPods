#ifndef XPODS_UI_THEME_H
#define XPODS_UI_THEME_H

#include "common/win32_sync.h"
#include "cui/cui.h"

/* Windows accent ramp (UISettings Accent, AccentDark1..3, AccentLight1..3). */
typedef struct wp_accent_ramp {
    cui_color dark3;
    cui_color dark2;
    cui_color dark1;
    cui_color accent;
    cui_color light1;
    cui_color light2;
    cui_color light3;
} wp_accent_ramp_t;

/* Exact color tokens from ref/xpods/ui/src/styles/tokens.css. */
typedef struct wp_ui_palette {
    bool dark;
    cui_color bg_window;
    cui_color surface_card;
    cui_color surface_card_hover;
    cui_color surface_card_pressed;
    cui_color surface_flyout;
    cui_color fill_control;
    cui_color fill_control_hover;
    cui_color fill_control_pressed;
    cui_color fill_subtle_hover;
    cui_color fill_subtle_pressed;
    cui_color fill_sunken;
    cui_color fill_segment;
    cui_color switch_off;
    cui_color switch_thumb;
    cui_color separator;
    cui_color border_subtle;
    cui_color border_strong;
    cui_color text_primary;
    cui_color text_secondary;
    cui_color text_tertiary;
    cui_color text_disabled;
    cui_color accent;
    cui_color accent_hover;
    cui_color accent_pressed;
    cui_color accent_disabled;
    cui_color on_accent;
    cui_color accent_text;
    cui_color focus_ring;
    cui_color success;
    cui_color success_text;
    cui_color warning;
    cui_color warning_text;
    cui_color warning_subtle;
    cui_color danger;
    cui_color danger_text;
    cui_color on_danger;
    cui_color close_hover;
    cui_color live;
    cui_color live_text;
    cui_color live_subtle;
    cui_color ring_track;
    cui_color art_body;
    cui_color art_shade;
    cui_color art_line;
    cui_color art_tip;
    cui_color art_detail;
    cui_color art_metal;
    cui_color shadow_card;
    cui_color shadow_flyout;
} wp_ui_palette_t;

bool wp_win_apps_use_light(void);
bool wp_win_taskbar_uses_light(void);
bool wp_win_read_accent(wp_accent_ramp_t *out);

double wp_color_luminance(cui_color c);
double wp_color_contrast(cui_color a, cui_color b);

void wp_theme_build(bool dark, bool use_accent, const wp_accent_ramp_t *ramp, wp_ui_palette_t *out);
void wp_theme_apply_cui(cui_ctx *ui, const wp_ui_palette_t *pal, bool load_system_fonts);

#endif /* XPODS_UI_THEME_H */
