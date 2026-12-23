#ifndef XPODS_UI_WIDGETS_H
#define XPODS_UI_WIDGETS_H

#include "common/win32_sync.h"
#include "ui/art.h"
#include "ui/theme.h"

typedef enum wp_btn_style {
    WP_BTN_PRIMARY   = 0,
    WP_BTN_SECONDARY = 1,
    WP_BTN_SUBTLE    = 2
} wp_btn_style_t;

typedef struct wp_seg_item {
    const char *label;
    wp_icon_id_t icon;
    bool visible;
    bool disabled;
} wp_seg_item_t;

/* Visual vertical center helper for single-line canvas text (compensates for line_height = 1.45*size). */
static inline float wp_ui_text_center_y(cui_rect r, cui_text_metrics m, float size) {
    return r.y + r.h * 0.5f - (m.ascent - 0.35f * size);
}

/* Group header + rounded card container helpers. */
void wp_ui_group_title(cui_ctx *ui, const char *title, bool busy, const wp_ui_palette_t *pal);
void wp_ui_group_foot(cui_ctx *ui, const char *text, const wp_ui_palette_t *pal);
void wp_ui_list_begin(cui_ctx *ui, const wp_ui_palette_t *pal);
void wp_ui_list_end(cui_ctx *ui);
void wp_ui_row_sep(cui_ctx *ui, const wp_ui_palette_t *pal);

/* Titlebar: returns bitmask 1=back, 2=minimize, 4=close, 8=drag. */
#define WP_TB_BACK 1
#define WP_TB_MIN  2
#define WP_TB_CLOSE 4
#define WP_TB_DRAG 8
int wp_ui_titlebar(cui_ctx *ui, const char *page_title, const wp_ui_palette_t *pal);

/* Buttons. */
bool wp_ui_btn(cui_ctx *ui, const char *id, const char *label, wp_btn_style_t style,
               wp_icon_id_t icon, bool large, bool full_width, bool loading,
               bool disabled, const wp_ui_palette_t *pal);
bool wp_ui_icon_btn(cui_ctx *ui, const char *id, wp_icon_id_t icon,
                    bool close_hover, const wp_ui_palette_t *pal);
bool wp_ui_link(cui_ctx *ui, const char *id, const char *label, const wp_ui_palette_t *pal);

/* Rows inside wp_ui_list_begin / wp_ui_list_end. */
bool wp_ui_switch_row(cui_ctx *ui, const char *id, const char *title, const char *desc,
                      bool checked, bool disabled, bool spinning, const wp_ui_palette_t *pal);
bool wp_ui_switch_only(cui_ctx *ui, const char *id, bool checked, bool disabled,
                       const wp_ui_palette_t *pal);
bool wp_ui_nav_row(cui_ctx *ui, const char *id, wp_icon_id_t icon, const char *title,
                   const char *desc, const char *value, bool external, bool spinning,
                   const wp_ui_palette_t *pal);
bool wp_ui_choice_row(cui_ctx *ui, const char *id, const char *title, const char *desc,
                      const char *weight, bool checked, bool loading, bool dim_title,
                      const wp_ui_palette_t *pal);

/* Segmented controls (returns newly selected index or -1). */
int wp_ui_segmented(cui_ctx *ui, const char *id, const wp_seg_item_t *items, int count,
                    int selected, bool with_icons, bool locked, const wp_ui_palette_t *pal);

/* Horizontal slider (live preview value in *io_val). Returns true when changed; *out_committed on release. */
bool wp_ui_slider_row(cui_ctx *ui, const char *id, const char *title, const char *desc,
                      wp_icon_id_t icon, int *io_val, int min_v, int max_v, int step,
                      bool pct_suffix, bool disabled, bool busy, bool *out_committed,
                      const wp_ui_palette_t *pal);

/* Inline info / warning note banner. */
void wp_ui_note(cui_ctx *ui, const char *text, bool warning, const wp_ui_palette_t *pal);

/* Status pill & mic status chip. */
void wp_ui_status_pill(cui_ctx *ui, const char *text, const char *kind, const wp_ui_palette_t *pal);
void wp_ui_mic_chip(cui_ctx *ui, const char *text, const char *state, const wp_ui_palette_t *pal);

#endif /* XPODS_UI_WIDGETS_H */
