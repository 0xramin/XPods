#include "ui/widgets.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Helpers ---- */

static cui_vec2 measure_line(cui_ctx *ui, cui_font font, float size, const char *text) {
    if (!text || !*text) return (cui_vec2){ 0.0f, size * 1.3f };
    cui_text_metrics m = cui_measure_text(ui, font, size, text, -1);
    return (cui_vec2){ m.width, m.height > 0.0f ? m.height : size * 1.3f };
}

static void draw_centered_text(cui_ctx *ui, cui_font font, float size, cui_rect r,
                               cui_color col, const char *text) {
    if (!text || !*text) return;
    cui_text_metrics m = cui_measure_text(ui, font, size, text, -1);
    float tx = r.x + (r.w - m.width) * 0.5f;
    float ty = wp_ui_text_center_y(r, m, size);
    cui_draw_text(ui, font, size, (cui_vec2){ tx, ty }, col, text, -1);
}

static void draw_text_line(cui_ctx *ui, cui_font font, float size, float x, float y,
                           cui_color col, const char *text) {
    if (!text || !*text) return;
    cui_draw_text(ui, font, size, (cui_vec2){ x, y }, col, text, -1);
}

/* ---- Group & List containers ---- */

typedef struct grp_sp_paint {
    cui_color col;
    double t;
} grp_sp_paint_t;

static void paint_group_spinner(cui_ctx *ui, cui_rect r, void *user) {
    const grp_sp_paint_t *p = (const grp_sp_paint_t *)user;
    cui_rect sr = { r.x + (r.w - 14.0f) * 0.5f, r.y + (r.h - 14.0f) * 0.5f, 14.0f, 14.0f };
    wp_draw_spinner(ui, sr, p->col, p->t);
}

void wp_ui_group_title(cui_ctx *ui, const char *title, bool busy, const wp_ui_palette_t *pal) {
    cui_box row = {0};
    row.dir = CUI_ROW;
    row.width = CUI_FILL;
    row.pad_left = 4.0f;
    row.pad_right = 4.0f;
    row.align = CUI_ALIGN_CENTER;
    row.justify = CUI_JUSTIFY_BETWEEN;
    cui_box_begin(ui, &row);

    cui_text_opts to = {0};
    to.font = CUI_FONT_MEDIUM;
    to.size = 12.0f;
    to.color = pal->text_secondary;
    cui_text_ex(ui, title ? title : "", &to);

    if (busy) {
        grp_sp_paint_t sd = { pal->accent, cui_time(ui) };
        cui_request_wakeup(ui, 0.033f);
        static int gsp_seq = 0;
        char id[32];
        snprintf(id, sizeof(id), "gsp_%d", ++gsp_seq & 255);
        (void)cui_canvas(ui, id, CUI_PX(16.0f), CUI_PX(16.0f),
                         paint_group_spinner, &sd, sizeof(sd));
    }
    cui_box_end(ui);
}

void wp_ui_group_foot(cui_ctx *ui, const char *text, const wp_ui_palette_t *pal) {
    if (!text || !*text) return;
    cui_box b = {0};
    b.width = CUI_FILL;
    b.pad_left = 4.0f;
    b.pad_right = 4.0f;
    cui_box_begin(ui, &b);
    cui_text_opts to = {0};
    to.size = 12.0f;
    to.color = pal->text_secondary;
    cui_text_ex(ui, text, &to);
    cui_box_end(ui);
}

void wp_ui_list_begin(cui_ctx *ui, const wp_ui_palette_t *pal) {
    cui_box b = {0};
    b.dir = CUI_COLUMN;
    b.width = CUI_FILL;
    b.bg = pal->surface_card;
    b.radius = 12.0f;
    b.clip = true;
    if (!pal->dark) {
        b.border = 1.0f;
        b.border_color = CUI_RGBA(0x0000000d);
    }
    cui_box_begin(ui, &b);
}

void wp_ui_list_end(cui_ctx *ui) {
    cui_box_end(ui);
}

static float wp_clamp01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

typedef struct wp_hp_state {
    bool hov;
    bool prs;
} wp_hp_state_t;

void wp_ui_row_sep(cui_ctx *ui, const wp_ui_palette_t *pal) {
    cui_box outer = {0};
    outer.dir = CUI_ROW;
    outer.width = CUI_FILL;
    outer.pad_left = 16.0f;
    cui_box_begin(ui, &outer);

    cui_box line = {0};
    line.width = CUI_FILL;
    line.height = CUI_PX(1.0f);
    line.bg = pal->separator;
    cui_box_begin(ui, &line);
    cui_box_end(ui);

    cui_box_end(ui);
}

/* ---- Icon button ---- */

typedef struct ibtn_paint {
    wp_icon_id_t icon;
    cui_color bg;
    cui_color fg;
} ibtn_paint_t;

static void paint_ibtn(cui_ctx *ui, cui_rect r, void *user) {
    const ibtn_paint_t *p = (const ibtn_paint_t *)user;
    if (p->bg.a > 0) {
        cui_draw_rect(ui, r, CUI_CORNERS(6.0f), p->bg);
    }
    cui_rect ir = { r.x + (r.w - 16.0f) * 0.5f, r.y + (r.h - 16.0f) * 0.5f, 16.0f, 16.0f };
    wp_draw_icon(ui, p->icon, ir, p->fg);
}

bool wp_ui_icon_btn(cui_ctx *ui, const char *id, wp_icon_id_t icon,
                    bool close_hover, const wp_ui_palette_t *pal) {
    cui_id cid = cui_make_id(ui, id);
    wp_hp_state_t *st = (wp_hp_state_t *)cui_state(ui, cid ^ 0xF101u, sizeof(wp_hp_state_t));
    float hov = wp_clamp01(cui_animate_spring(ui, cid ^ 0xB101u, st->hov ? 1.0f : 0.0f, 0.16f, 0.0f));
    float prs = wp_clamp01(cui_animate_spring(ui, cid ^ 0xB102u, st->prs ? 1.0f : 0.0f, 0.11f, 0.0f));

    ibtn_paint_t p;
    p.icon = icon;
    if (close_hover) {
        p.bg = cui_mix(CUI_TRANSPARENT, pal->close_hover, hov);
        p.bg = cui_mix(p.bg, pal->danger, prs);
        p.fg = cui_mix(pal->text_secondary, pal->on_danger, hov);
    } else {
        p.bg = cui_mix(CUI_TRANSPARENT, pal->fill_subtle_hover, hov);
        p.bg = cui_mix(p.bg, pal->fill_subtle_pressed, prs);
        p.fg = cui_mix(pal->text_secondary, pal->text_primary, hov);
        p.fg = cui_mix(p.fg, pal->text_secondary, prs * 0.6f);
    }
    cui_canvas_result res = cui_canvas(ui, id, CUI_PX(32.0f), CUI_PX(32.0f), paint_ibtn, &p, sizeof(p));
    bool changed = (st->hov != res.hovered) || (st->prs != res.pressed);
    st->hov = res.hovered;
    st->prs = res.pressed;
    if (res.hovered) cui_set_cursor(ui, CUI_CURSOR_HAND);
    if (changed) cui_request_redraw(ui);
    return res.clicked;
}

/* ---- Titlebar ---- */

typedef struct tb_bg_paint {
    wp_glyph_id_t glyph;
    cui_color text_col;
    const char *title;
    bool centered;
} tb_bg_paint_t;

static void paint_tb_center(cui_ctx *ui, cui_rect r, void *user) {
    const tb_bg_paint_t *p = (const tb_bg_paint_t *)user;
    if (p->centered) {
        draw_centered_text(ui, CUI_FONT_MEDIUM, 14.0f, r, p->text_col, p->title);
    } else {
        cui_rect gr = { r.x, r.y + (r.h - 16.0f) * 0.5f, 16.0f, 16.0f };
        wp_draw_glyph(ui, p->glyph, gr, p->text_col);
        cui_text_metrics m = cui_measure_text(ui, CUI_FONT_MEDIUM, 12.0f, "XPods", -1);
        draw_text_line(ui, CUI_FONT_MEDIUM, 12.0f, r.x + 24.0f,
                       wp_ui_text_center_y(r, m, 12.0f), p->text_col, "XPods");
    }
}

int wp_ui_titlebar(cui_ctx *ui, const char *page_title, const wp_ui_palette_t *pal) {
    int flags = 0;
    cui_box bar = {0};
    bar.dir = CUI_ROW;
    bar.width = CUI_FILL;
    bar.height = CUI_PX(48.0f);
    bar.pad_left = 12.0f;
    bar.pad_right = 8.0f;
    bar.gap = 8.0f;
    bar.align = CUI_ALIGN_CENTER;
    cui_box_begin(ui, &bar);

    if (page_title && *page_title) {
        if (wp_ui_icon_btn(ui, "tb_back", WP_ICO_CHEVRON_LEFT, false, pal)) {
            flags |= WP_TB_BACK;
        }
    }

    tb_bg_paint_t tp;
    tp.glyph = WP_GLYPH_PAIR;
    tp.text_col = (page_title && *page_title) ? pal->text_primary : pal->text_secondary;
    tp.title = (page_title && *page_title) ? cui_frame_strdup(ui, page_title) : "";
    tp.centered = (page_title && *page_title);
    cui_canvas_result drag = cui_canvas(ui, "tb_drag", CUI_FILL, CUI_PX(36.0f),
                                        paint_tb_center, &tp, sizeof(tp));
    if (drag.pressed && !drag.clicked && cui_mouse_down(ui, CUI_MOUSE_LEFT)) {
        flags |= WP_TB_DRAG;
    }

    if (wp_ui_icon_btn(ui, "tb_min", WP_ICO_MINIMIZE, false, pal)) {
        flags |= WP_TB_MIN;
    }
    if (wp_ui_icon_btn(ui, "tb_close", WP_ICO_CLOSE, true, pal)) {
        flags |= WP_TB_CLOSE;
    }

    cui_box_end(ui);
    return flags;
}

/* ---- Standard button ---- */

typedef struct btn_paint {
    const char *label;
    wp_icon_id_t icon;
    cui_color bg;
    cui_color fg;
    float press;
    bool loading;
    double time_sec;
} btn_paint_t;

static void paint_btn(cui_ctx *ui, cui_rect r, void *user) {
    const btn_paint_t *p = (const btn_paint_t *)user;
    float inset = 0.6f * p->press;
    cui_rect br = { r.x + inset, r.y + inset, r.w - inset * 2.0f, r.h - inset * 2.0f };
    if (p->bg.a > 0) {
        cui_draw_rect(ui, br, CUI_CORNERS(8.0f), p->bg);
    }
    float label_w = 0.0f;
    cui_text_metrics m = {0};
    if (p->label && *p->label) {
        m = cui_measure_text(ui, CUI_FONT_MEDIUM, 14.0f, p->label, -1);
        label_w = m.width;
    }
    float icon_w = (p->loading || p->icon != WP_ICO_NONE) ? 16.0f : 0.0f;
    float gap = (icon_w > 0.0f && label_w > 0.0f) ? 8.0f : 0.0f;
    float total_w = icon_w + gap + label_w;
    float cx = br.x + (br.w - total_w) * 0.5f;
    if (p->loading) {
        cui_rect sr = { cx, br.y + (br.h - 14.0f) * 0.5f, 14.0f, 14.0f };
        wp_draw_spinner(ui, sr, p->fg, p->time_sec);
        cx += 16.0f + gap;
    } else if (p->icon != WP_ICO_NONE) {
        cui_rect ir = { cx, br.y + (br.h - 16.0f) * 0.5f, 16.0f, 16.0f };
        wp_draw_icon(ui, p->icon, ir, p->fg);
        cx += 16.0f + gap;
    }
    if (label_w > 0.0f) {
        draw_text_line(ui, CUI_FONT_MEDIUM, 14.0f, cx, wp_ui_text_center_y(br, m, 14.0f), p->fg, p->label);
    }
}

bool wp_ui_btn(cui_ctx *ui, const char *id, const char *label, wp_btn_style_t style,
               wp_icon_id_t icon, bool large, bool full_width, bool loading,
               bool disabled, const wp_ui_palette_t *pal) {
    float h = large ? 40.0f : 32.0f;
    float pad_x = large ? 20.0f : 16.0f;
    cui_vec2 tm = measure_line(ui, CUI_FONT_MEDIUM, 14.0f, label);
    float w = tm.x + pad_x * 2.0f + ((icon != WP_ICO_NONE || loading) ? 24.0f : 0.0f);
    if (w < 84.0f) w = 84.0f;

    cui_id cid = cui_make_id(ui, id);
    wp_hp_state_t *st = (wp_hp_state_t *)cui_state(ui, cid ^ 0xF101u, sizeof(wp_hp_state_t));
    bool interactive = !disabled && !loading;
    float hov = interactive ? wp_clamp01(cui_animate_spring(ui, cid ^ 0xB201u, st->hov ? 1.0f : 0.0f, 0.16f, 0.0f)) : 0.0f;
    float prs = interactive ? wp_clamp01(cui_animate_spring(ui, cid ^ 0xB202u, st->prs ? 1.0f : 0.0f, 0.11f, 0.0f)) : 0.0f;

    btn_paint_t p;
    p.label = label ? cui_frame_strdup(ui, label) : NULL;
    p.icon = icon;
    p.press = prs;
    p.loading = loading;
    p.time_sec = cui_time(ui);
    if (style == WP_BTN_PRIMARY) {
        if (disabled) {
            p.bg = pal->accent_disabled;
        } else {
            p.bg = cui_mix(pal->accent, pal->accent_hover, hov);
            p.bg = cui_mix(p.bg, pal->accent_pressed, prs);
        }
        p.fg = pal->on_accent;
    } else if (style == WP_BTN_SECONDARY) {
        p.bg = cui_mix(pal->fill_control, pal->fill_control_hover, hov);
        p.bg = cui_mix(p.bg, pal->fill_control_pressed, prs);
        p.fg = disabled ? pal->text_disabled : pal->text_primary;
    } else {
        p.bg = cui_mix(CUI_TRANSPARENT, pal->fill_subtle_hover, hov);
        p.bg = cui_mix(p.bg, pal->fill_subtle_pressed, prs);
        p.fg = disabled ? pal->text_disabled : pal->accent_text;
    }
    if (loading) cui_request_wakeup(ui, 0.033f);
    cui_canvas_result res = cui_canvas(ui, id, full_width ? CUI_FILL : CUI_PX(w),
                                       CUI_PX(h), paint_btn, &p, sizeof(p));
    bool changed = (st->hov != res.hovered) || (st->prs != res.pressed);
    st->hov = res.hovered;
    st->prs = res.pressed;
    if (changed && interactive) cui_request_redraw(ui);
    if (res.hovered && interactive) {
        cui_set_cursor(ui, CUI_CURSOR_HAND);
    }
    return interactive && res.clicked;
}

bool wp_ui_link(cui_ctx *ui, const char *id, const char *label, const wp_ui_palette_t *pal) {
    (void)pal;
    cui_push_id(ui, id);
    bool clicked = cui_link(ui, label ? label : "");
    cui_pop_id(ui);
    return clicked;
}

/* ---- Switch ---- */

typedef struct sw_paint {
    float t;
    float hov;
    float prs;
    bool checked;
    bool disabled;
    bool spinning;
    double time_sec;
    const wp_ui_palette_t *pal;
} sw_paint_t;

static void paint_switch(cui_ctx *ui, cui_rect r, void *user) {
    const sw_paint_t *p = (const sw_paint_t *)user;
    if (p->spinning) {
        cui_rect sr = { r.x + (r.w - 16.0f) * 0.5f, r.y + (r.h - 16.0f) * 0.5f, 16.0f, 16.0f };
        wp_draw_spinner(ui, sr, p->pal->accent, p->time_sec);
        return;
    }
    float tc = wp_clamp01(p->t);
    cui_color on_track = p->disabled ? p->pal->accent_disabled : cui_mix(p->pal->accent, p->pal->accent_hover, p->hov * 0.6f);
    cui_color off_track = cui_mix(p->pal->switch_off, p->pal->fill_control_hover, p->hov * 0.45f);
    cui_color track = cui_mix(off_track, on_track, tc);
    cui_color border = cui_mix(p->pal->border_strong, on_track, tc);
    cui_draw_rect_border(ui, r, CUI_CORNERS(12.0f), track, border, 1.0f);

    float tw = 18.0f + 3.5f * p->prs;
    float th = 18.0f - 0.6f * p->prs + 0.6f * p->hov * (1.0f - p->prs);
    float base_x = (r.x + 3.0f) + (16.0f * p->t);
    float tx = base_x - (tw - 18.0f) * tc;
    float min_x = r.x + 2.0f;
    float max_x = r.x + r.w - tw - 2.0f;
    if (tx < min_x) tx = min_x;
    if (tx > max_x) tx = max_x;
    float ty = r.y + (r.h - th) * 0.5f;
    cui_rect thumb = { tx, ty, tw, th };
    cui_draw_shadow(ui, thumb, CUI_CORNERS(th * 0.5f), 2.5f, 0.0f, (cui_vec2){ 0.0f, 1.0f },
                    cui_alpha(CUI_RGBA(0x000000FF), p->pal->dark ? 0.30f : 0.14f));
    cui_draw_rect(ui, thumb, CUI_CORNERS(th * 0.5f), p->pal->switch_thumb);
}

bool wp_ui_switch_only(cui_ctx *ui, const char *id, bool checked, bool disabled,
                       const wp_ui_palette_t *pal) {
    cui_id cid = cui_make_id(ui, id);
    wp_hp_state_t *st = (wp_hp_state_t *)cui_state(ui, cid ^ 0xF101u, sizeof(wp_hp_state_t));
    float t = cui_animate_spring(ui, cid ^ 0x5701u, checked ? 1.0f : 0.0f, 0.26f, 0.22f);
    float hov = disabled ? 0.0f : wp_clamp01(cui_animate_spring(ui, cid ^ 0x5702u, st->hov ? 1.0f : 0.0f, 0.16f, 0.0f));
    float prs = disabled ? 0.0f : wp_clamp01(cui_animate_spring(ui, cid ^ 0x5703u, st->prs ? 1.0f : 0.0f, 0.12f, 0.0f));

    sw_paint_t p = { t, hov, prs, checked, disabled, false, 0.0, pal };
    cui_canvas_result res = cui_canvas(ui, id, CUI_PX(40.0f), CUI_PX(24.0f), paint_switch, &p, sizeof(p));
    bool changed = (st->hov != res.hovered) || (st->prs != res.pressed);
    st->hov = res.hovered;
    st->prs = res.pressed;
    if (changed && !disabled) cui_request_redraw(ui);
    if (res.hovered && !disabled) cui_set_cursor(ui, CUI_CURSOR_HAND);
    return !disabled && res.clicked;
}

bool wp_ui_switch_row(cui_ctx *ui, const char *id, const char *title, const char *desc,
                      bool checked, bool disabled, bool spinning, const wp_ui_palette_t *pal) {
    cui_box row = {0};
    row.dir = CUI_ROW;
    row.width = CUI_FILL;
    row.min_height = 48.0f;
    row.pad_left = 16.0f;
    row.pad_right = 16.0f;
    row.pad_top = 12.0f;
    row.pad_bottom = 12.0f;
    row.gap = 12.0f;
    row.align = CUI_ALIGN_CENTER;
    cui_box_begin(ui, &row);

    cui_box txt = {0};
    txt.dir = CUI_COLUMN;
    txt.width = CUI_FILL;
    txt.gap = 2.0f;
    cui_box_begin(ui, &txt);

    cui_text_opts to = {0};
    to.size = 14.0f;
    to.color = disabled ? pal->text_disabled : pal->text_primary;
    cui_text_ex(ui, title ? title : "", &to);

    if (desc && *desc) {
        cui_text_opts dopt = {0};
        dopt.size = 12.0f;
        dopt.color = pal->text_secondary;
        cui_text_ex(ui, desc, &dopt);
    }
    cui_box_end(ui);

    if (spinning) cui_request_wakeup(ui, 0.033f);
    cui_id cid = cui_make_id(ui, id);
    wp_hp_state_t *st = (wp_hp_state_t *)cui_state(ui, cid ^ 0xF101u, sizeof(wp_hp_state_t));
    bool interactive = !disabled && !spinning;
    float t = cui_animate_spring(ui, cid ^ 0x5701u, checked ? 1.0f : 0.0f, 0.26f, 0.22f);
    float hov = interactive ? wp_clamp01(cui_animate_spring(ui, cid ^ 0x5702u, st->hov ? 1.0f : 0.0f, 0.16f, 0.0f)) : 0.0f;
    float prs = interactive ? wp_clamp01(cui_animate_spring(ui, cid ^ 0x5703u, st->prs ? 1.0f : 0.0f, 0.12f, 0.0f)) : 0.0f;

    sw_paint_t p = { t, hov, prs, checked, disabled, spinning, cui_time(ui), pal };
    cui_canvas_result res = cui_canvas(ui, id, CUI_PX(40.0f), CUI_PX(24.0f), paint_switch, &p, sizeof(p));
    bool changed = (st->hov != res.hovered) || (st->prs != res.pressed);
    st->hov = res.hovered;
    st->prs = res.pressed;
    if (changed && interactive) cui_request_redraw(ui);
    if (res.hovered && interactive) cui_set_cursor(ui, CUI_CURSOR_HAND);

    cui_box_end(ui);
    return interactive && res.clicked;
}

/* ---- Navigation row ---- */

typedef struct wp_row_state {
    bool hov;
    bool prs;
    float last_w;
} wp_row_state_t;

typedef struct wp_wrap_lines {
    int count;
    int start[3];
    int len[3];
} wp_wrap_lines_t;

static void draw_text_ellipsized_n(cui_ctx *ui, cui_font font, float size, float x, float y,
                                   float max_w, cui_color col, const char *text, int len) {
    if (!text || len <= 0 || max_w <= 0.0f) return;
    if (cui_measure_text(ui, font, size, text, len).width <= max_w) {
        cui_draw_text(ui, font, size, (cui_vec2){ x, y }, col, text, len);
        return;
    }
    const char *ell = "\xE2\x80\xA6";
    float ell_w = cui_measure_text(ui, font, size, ell, 3).width;
    if (ell_w > max_w) return;
    float avail = max_w - ell_w;
    int best = 0;
    int pos = 0;
    while (pos < len) {
        int next = pos + 1;
        while (next < len && ((unsigned char)text[next] & 0xC0u) == 0x80u) next++;
        if (cui_measure_text(ui, font, size, text, next).width <= avail) {
            best = next;
            pos = next;
        } else {
            break;
        }
    }
    char buf[256];
    int max_copy = (int)sizeof(buf) - 4;
    if (best > max_copy) {
        best = max_copy;
        while (best > 0 && ((unsigned char)text[best] & 0xC0u) == 0x80u) best--;
    }
    if (best > 0) memcpy(buf, text, (size_t)best);
    memcpy(buf + best, ell, 3u);
    buf[best + 3] = '\0';
    cui_draw_text(ui, font, size, (cui_vec2){ x, y }, col, buf, best + 3);
}

static void draw_text_ellipsized(cui_ctx *ui, cui_font font, float size, float x, float y,
                                 float max_w, cui_color col, const char *text) {
    if (!text || !*text) return;
    draw_text_ellipsized_n(ui, font, size, x, y, max_w, col, text, (int)strlen(text));
}

static void wp_wrap_text(cui_ctx *ui, cui_font font, float size, const char *text,
                         float max_w, wp_wrap_lines_t *out) {
    memset(out, 0, sizeof(*out));
    if (!text || !*text) return;
    int total = (int)strlen(text);
    if (max_w <= 0.0f) {
        out->count = 1;
        out->start[0] = 0;
        out->len[0] = total;
        return;
    }
    int pos = 0;
    while (pos < total && out->count < 3) {
        while (pos < total && text[pos] == ' ') pos++;
        if (pos >= total) break;
        int line_idx = out->count;
        int rem = total - pos;
        if (line_idx == 2 || cui_measure_text(ui, font, size, text + pos, rem).width <= max_w) {
            int end = total;
            while (end > pos && text[end - 1] == ' ') end--;
            out->start[line_idx] = pos;
            out->len[line_idx] = end - pos;
            out->count++;
            break;
        }
        int last_fit_end = -1;
        int scan = pos;
        while (scan < total) {
            while (scan < total && text[scan] == ' ') scan++;
            if (scan >= total) break;
            int wend = scan;
            while (wend < total && text[wend] != ' ') wend++;
            if (cui_measure_text(ui, font, size, text + pos, wend - pos).width <= max_w) {
                last_fit_end = wend;
                scan = wend;
            } else {
                break;
            }
        }
        if (last_fit_end > pos) {
            out->start[line_idx] = pos;
            out->len[line_idx] = last_fit_end - pos;
            out->count++;
            pos = last_fit_end;
        } else {
            /* Single word wider than max_w: break cleanly at UTF-8 char boundary. */
            int best = pos;
            int next = pos;
            while (next < total && text[next] != ' ') {
                int step = next + 1;
                while (step < total && ((unsigned char)text[step] & 0xC0u) == 0x80u) step++;
                if (best == pos || cui_measure_text(ui, font, size, text + pos, step - pos).width <= max_w) {
                    best = step;
                    next = step;
                } else {
                    break;
                }
            }
            if (best <= pos) best = pos + 1;
            out->start[line_idx] = pos;
            out->len[line_idx] = best - pos;
            out->count++;
            pos = best;
        }
    }
}

typedef struct row_paint {
    wp_icon_id_t icon;
    const char *title;
    const char *desc;
    const char *value;
    const char *weight;
    bool is_choice;
    bool checked;
    bool external;
    bool spinning;
    bool dim_title;
    float hov;
    float prs;
    float chk_t;
    double time_sec;
    const wp_ui_palette_t *pal;
} row_paint_t;

static void paint_row_card(cui_ctx *ui, cui_rect r, void *user) {
    const row_paint_t *p = (const row_paint_t *)user;
    if (p->hov > 0.005f || p->prs > 0.005f) {
        cui_color hbg = cui_mix(CUI_TRANSPARENT, p->pal->fill_subtle_hover, p->hov);
        hbg = cui_mix(hbg, p->pal->fill_subtle_pressed, p->prs);
        if (hbg.a > 0) cui_draw_rect(ui, r, CUI_CORNERS(0.0f), hbg);
    }
    float x = r.x + 16.0f;
    if (p->icon != WP_ICO_NONE) {
        cui_rect ir = { x + 4.0f, r.y + (r.h - 16.0f) * 0.5f, 16.0f, 16.0f };
        wp_draw_icon(ui, p->icon, ir, p->pal->text_secondary);
        x += 40.0f;
    }

    float rx = r.x + r.w - 16.0f - 16.0f;
    float right_edge = rx - 12.0f;
    cui_text_metrics vm = {0};
    float val_w = 0.0f;
    if (!p->is_choice && !p->spinning && p->value && *p->value) {
        float avail_w = right_edge - x;
        float val_max_w = (avail_w > 0.0f) ? (avail_w * 0.45f) : 0.0f;
        vm = cui_measure_text(ui, CUI_FONT_BODY, 14.0f, p->value, -1);
        val_w = (vm.width < val_max_w) ? vm.width : val_max_w;
        right_edge -= val_w + 8.0f;
    }
    float title_max_w = right_edge - x;

    cui_font tfont = (p->is_choice && p->checked) ? CUI_FONT_MEDIUM : CUI_FONT_BODY;
    cui_color tcol = p->dim_title ? p->pal->text_secondary : p->pal->text_primary;
    bool has_desc = (p->desc && *p->desc);
    if (has_desc) {
        cui_text_metrics tm = cui_measure_text(ui, tfont, 14.0f, p->title, -1);
        cui_text_metrics dm = cui_measure_text(ui, CUI_FONT_BODY, 12.0f, "Ag", -1);
        float h1 = tm.ascent - tm.descent;
        float h2 = dm.ascent - dm.descent;
        float line_step = h2 + 4.0f;
        float dx = x + ((p->weight && *p->weight) ? 26.0f : 0.0f);
        float desc_max_w = right_edge - dx;

        wp_wrap_lines_t wl;
        wp_wrap_text(ui, CUI_FONT_BODY, 12.0f, p->desc, desc_max_w, &wl);
        if (wl.count < 1) wl.count = 1;
        float desc_h = (wl.count > 1) ? (h2 + (float)(wl.count - 1) * line_step) : h2;
        float block_h = h1 + 3.0f + desc_h;
        float ty = r.y + (r.h - block_h) * 0.5f;
        draw_text_ellipsized(ui, tfont, 14.0f, x, ty, title_max_w, tcol, p->title);
        float dy = ty + h1 + 3.0f;
        if (p->weight && *p->weight) {
            cui_rect mr = { x, dy + (h2 - 12.0f) * 0.5f + 1.0f, 20.0f, 12.0f };
            wp_draw_weight_meter(ui, mr, p->weight, p->pal);
        }
        for (int i = 0; i < wl.count; i++) {
            if (wl.len[i] <= 0) continue;
            float ly = dy + (float)i * line_step;
            bool is_last = (i == wl.count - 1);
            if (is_last || cui_measure_text(ui, CUI_FONT_BODY, 12.0f, p->desc + wl.start[i], wl.len[i]).width > desc_max_w) {
                draw_text_ellipsized_n(ui, CUI_FONT_BODY, 12.0f, dx, ly, desc_max_w,
                                       p->pal->text_secondary, p->desc + wl.start[i], wl.len[i]);
            } else {
                cui_draw_text(ui, CUI_FONT_BODY, 12.0f, (cui_vec2){ dx, ly },
                              p->pal->text_secondary, p->desc + wl.start[i], wl.len[i]);
            }
        }
    } else {
        cui_text_metrics tm = cui_measure_text(ui, tfont, 14.0f, p->title, -1);
        draw_text_ellipsized(ui, tfont, 14.0f, x, wp_ui_text_center_y(r, tm, 14.0f),
                             title_max_w, tcol, p->title);
    }

    if (p->spinning) {
        wp_draw_spinner(ui, (cui_rect){ rx, r.y + (r.h - 14.0f) * 0.5f, 14.0f, 14.0f },
                        p->pal->accent, p->time_sec);
    } else if (p->is_choice) {
        if (p->chk_t > 0.01f) {
            float ca = wp_clamp01(p->chk_t);
            float sz = 16.0f * (0.6f + 0.4f * p->chk_t);
            float cx = rx + 8.0f;
            float cy = r.y + r.h * 0.5f;
            wp_draw_icon(ui, WP_ICO_CHECK, (cui_rect){ cx - sz * 0.5f, cy - sz * 0.5f, sz, sz },
                         cui_alpha(p->pal->accent_text, ca));
        }
    } else {
        float nudge = p->external ? 0.0f : (2.5f * p->hov);
        wp_draw_icon(ui, p->external ? WP_ICO_EXTERNAL : WP_ICO_CHEVRON_RIGHT,
                     (cui_rect){ rx + nudge, r.y + (r.h - 16.0f) * 0.5f, 16.0f, 16.0f },
                     cui_mix(p->pal->text_tertiary, p->pal->text_secondary, p->hov));
        if (p->value && *p->value) {
            draw_text_ellipsized(ui, CUI_FONT_BODY, 14.0f, rx - 8.0f - val_w,
                                 wp_ui_text_center_y(r, vm, 14.0f), val_w,
                                 p->pal->text_secondary, p->value);
        }
    }
}

static float compute_row_height(cui_ctx *ui, float est_w, wp_icon_id_t icon, const char *desc,
                                const char *value, const char *weight, bool has_value) {
    if (!desc || !*desc) return 48.0f;
    float left_w = 16.0f + (icon != WP_ICO_NONE ? 40.0f : 0.0f) + ((weight && *weight) ? 26.0f : 0.0f);
    float right_w = 44.0f + ((has_value && value && *value)
                             ? (cui_measure_text(ui, CUI_FONT_BODY, 14.0f, value, -1).width + 8.0f)
                             : 0.0f);
    float desc_max_w = est_w - left_w - right_w;
    wp_wrap_lines_t wl;
    wp_wrap_text(ui, CUI_FONT_BODY, 12.0f, desc, desc_max_w, &wl);
    if (wl.count <= 1) return 58.0f;
    cui_text_metrics dm = cui_measure_text(ui, CUI_FONT_BODY, 12.0f, "Ag", -1);
    float h2 = dm.ascent - dm.descent;
    return 58.0f + (float)(wl.count - 1) * (h2 + 4.0f);
}

bool wp_ui_nav_row(cui_ctx *ui, const char *id, wp_icon_id_t icon, const char *title,
                   const char *desc, const char *value, bool external, bool spinning,
                   const wp_ui_palette_t *pal) {
    if (spinning) cui_request_wakeup(ui, 0.033f);
    cui_id cid = cui_make_id(ui, id);
    wp_row_state_t *st = (wp_row_state_t *)cui_state(ui, cid ^ 0xF102u, sizeof(wp_row_state_t));
    float est_w = (st->last_w > 1.0f) ? st->last_w : 366.0f;
    float h = compute_row_height(ui, est_w, icon, desc, value, NULL, !spinning);
    float hov = wp_clamp01(cui_animate_spring(ui, cid ^ 0xC001u, st->hov ? 1.0f : 0.0f, 0.16f, 0.0f));
    float prs = wp_clamp01(cui_animate_spring(ui, cid ^ 0xC002u, st->prs ? 1.0f : 0.0f, 0.11f, 0.0f));

    row_paint_t p;
    memset(&p, 0, sizeof(p));
    p.icon = icon;
    p.title = title ? cui_frame_strdup(ui, title) : "";
    p.desc = desc ? cui_frame_strdup(ui, desc) : NULL;
    p.value = value ? cui_frame_strdup(ui, value) : NULL;
    p.external = external;
    p.spinning = spinning;
    p.hov = hov;
    p.prs = prs;
    p.time_sec = cui_time(ui);
    p.pal = pal;
    cui_canvas_result res = cui_canvas(ui, id, CUI_FILL, CUI_PX(h), paint_row_card, &p, sizeof(p));
    if (res.rect.w > 1.0f) st->last_w = res.rect.w;
    bool changed = (st->hov != res.hovered) || (st->prs != res.pressed);
    st->hov = res.hovered;
    st->prs = res.pressed;
    if (changed) cui_request_redraw(ui);
    if (res.hovered) cui_set_cursor(ui, CUI_CURSOR_HAND);
    return res.clicked;
}

bool wp_ui_choice_row(cui_ctx *ui, const char *id, const char *title, const char *desc,
                      const char *weight, bool checked, bool loading, bool dim_title,
                      const wp_ui_palette_t *pal) {
    if (loading) cui_request_wakeup(ui, 0.033f);
    cui_id cid = cui_make_id(ui, id);
    wp_row_state_t *st = (wp_row_state_t *)cui_state(ui, cid ^ 0xF102u, sizeof(wp_row_state_t));
    float est_w = (st->last_w > 1.0f) ? st->last_w : 366.0f;
    float h = compute_row_height(ui, est_w, WP_ICO_NONE, desc, NULL, weight, false);
    float hov = wp_clamp01(cui_animate_spring(ui, cid ^ 0xC001u, st->hov ? 1.0f : 0.0f, 0.16f, 0.0f));
    float prs = wp_clamp01(cui_animate_spring(ui, cid ^ 0xC002u, st->prs ? 1.0f : 0.0f, 0.11f, 0.0f));
    float chk_t = cui_animate_spring(ui, cid ^ 0xC003u, checked ? 1.0f : 0.0f, 0.24f, 0.22f);

    row_paint_t p;
    memset(&p, 0, sizeof(p));
    p.title = title ? cui_frame_strdup(ui, title) : "";
    p.desc = desc ? cui_frame_strdup(ui, desc) : NULL;
    p.weight = weight ? cui_frame_strdup(ui, weight) : NULL;
    p.is_choice = true;
    p.checked = checked;
    p.spinning = loading;
    p.dim_title = dim_title;
    p.hov = hov;
    p.prs = prs;
    p.chk_t = chk_t;
    p.time_sec = cui_time(ui);
    p.pal = pal;
    cui_canvas_result res = cui_canvas(ui, id, CUI_FILL, CUI_PX(h), paint_row_card, &p, sizeof(p));
    if (res.rect.w > 1.0f) st->last_w = res.rect.w;
    bool changed = (st->hov != res.hovered) || (st->prs != res.pressed);
    st->hov = res.hovered;
    st->prs = res.pressed;
    if (changed) cui_request_redraw(ui);
    if (res.hovered) cui_set_cursor(ui, CUI_CURSOR_HAND);
    return res.clicked;
}

/* ---- Segmented control ---- */

typedef struct seg_paint {
    wp_seg_item_t items[6];
    int vis_idx[6];
    float item_t[6];
    int vis_count;
    int selected;
    float pill_vi;
    bool has_pill;
    bool with_icons;
    bool locked;
    const wp_ui_palette_t *pal;
} seg_paint_t;

static void paint_seg(cui_ctx *ui, cui_rect r, void *user) {
    const seg_paint_t *p = (const seg_paint_t *)user;
    cui_draw_rect(ui, r, CUI_CORNERS(10.0f), p->pal->fill_sunken);
    if (p->vis_count <= 0) return;
    float pad = 3.0f;
    float gap = 3.0f;
    float cw = (r.w - pad * 2.0f - gap * (float)(p->vis_count - 1)) / (float)p->vis_count;
    float ch = r.h - pad * 2.0f;

    if (p->has_pill) {
        cui_rect pill = { r.x + pad + p->pill_vi * (cw + gap), r.y + pad, cw, ch };
        cui_draw_shadow(ui, pill, CUI_CORNERS(8.0f), 4.0f, 0.0f, (cui_vec2){ 0.0f, 1.0f },
                        cui_alpha(CUI_RGBA(0x000000FF), p->pal->dark ? 0.35f : 0.12f));
        cui_draw_rect(ui, pill, CUI_CORNERS(8.0f), p->pal->fill_segment);
    }

    for (int vi = 0; vi < p->vis_count; vi++) {
        int idx = p->vis_idx[vi];
        const wp_seg_item_t *it = &p->items[idx];
        cui_rect cell = { r.x + pad + (float)vi * (cw + gap), r.y + pad, cw, ch };
        float at = wp_clamp01(p->item_t[vi]);
        bool dis = p->locked || it->disabled;
        if (p->with_icons) {
            float dsz = 32.0f;
            float sc = 0.85f + 0.15f * p->item_t[vi];
            float ddraw = dsz * sc;
            cui_rect disc = { cell.x + (cell.w - ddraw) * 0.5f, cell.y + 10.0f + (dsz - ddraw) * 0.5f, ddraw, ddraw };
            if (at > 0.01f) {
                cui_color dbg = dis ? p->pal->accent_disabled : p->pal->accent;
                cui_draw_rect(ui, disc, CUI_CORNERS(ddraw * 0.5f), cui_alpha(dbg, at));
            }
            cui_color base_fg = dis ? p->pal->text_disabled : p->pal->text_primary;
            cui_color dfg = cui_mix(base_fg, p->pal->on_accent, at);
            cui_rect ir = { cell.x + (cell.w - 16.0f) * 0.5f, cell.y + 18.0f, 16.0f, 16.0f };
            wp_draw_icon(ui, it->icon, ir, dfg);

            cui_color base_tc = dis ? p->pal->text_disabled : p->pal->text_secondary;
            cui_color tcol = cui_mix(base_tc, p->pal->text_primary, at);
            cui_rect tr = { cell.x + 2.0f, cell.y + 46.0f, cell.w - 4.0f, cell.h - 52.0f };
            const char *lbl = it->label ? it->label : "";
            cui_text_metrics lm = cui_measure_text(ui, CUI_FONT_BODY, 11.5f, lbl, -1);
            if (lm.width > tr.w && strchr(lbl, ' ') != NULL) {
                const char *best = NULL;
                const char *fallback = NULL;
                size_t len = strlen(lbl);
                float mid = (float)len * 0.5f;
                float best_dist = 1e9f;
                for (const char *sp = lbl; *sp; sp++) {
                    if (*sp != ' ') continue;
                    size_t left_len = (size_t)(sp - lbl);
                    float d = fabsf((float)left_len - mid);
                    if (d < best_dist) { best_dist = d; fallback = sp; }
                    cui_text_metrics pm = cui_measure_text(ui, CUI_FONT_BODY, 11.5f, lbl, (int)left_len);
                    if (pm.width <= tr.w) best = sp;
                }
                const char *split = best ? best : fallback;
                if (split) {
                    char l1[64], l2[64];
                    size_t n1 = (size_t)(split - lbl);
                    if (n1 >= sizeof(l1)) n1 = sizeof(l1) - 1;
                    memcpy(l1, lbl, n1);
                    l1[n1] = '\0';
                    strncpy_s(l2, sizeof(l2), split + 1, _TRUNCATE);
                    cui_text_metrics m1 = cui_measure_text(ui, CUI_FONT_BODY, 11.5f, l1, -1);
                    cui_text_metrics m2 = cui_measure_text(ui, CUI_FONT_BODY, 11.5f, l2, -1);
                    const float step = 13.5f;
                    float glyphs_h = m1.ascent - m1.descent;
                    float total_h = step + glyphs_h;
                    float base1 = tr.y + (tr.h - total_h) * 0.5f;
                    float base2 = base1 + step;
                    cui_draw_text(ui, CUI_FONT_BODY, 11.5f,
                                  (cui_vec2){ tr.x + (tr.w - m1.width) * 0.5f, base1 }, tcol, l1, -1);
                    cui_draw_text(ui, CUI_FONT_BODY, 11.5f,
                                  (cui_vec2){ tr.x + (tr.w - m2.width) * 0.5f, base2 }, tcol, l2, -1);
                } else {
                    draw_centered_text(ui, CUI_FONT_BODY, 11.5f, tr, tcol, lbl);
                }
            } else {
                draw_centered_text(ui, CUI_FONT_BODY, 11.5f, tr, tcol, lbl);
            }
        } else {
            cui_color base_tc = dis ? p->pal->text_disabled : p->pal->text_secondary;
            cui_color tcol = cui_mix(base_tc, p->pal->text_primary, at);
            draw_centered_text(ui, at > 0.5f ? CUI_FONT_MEDIUM : CUI_FONT_BODY, 13.0f, cell, tcol, it->label);
        }
    }
}

int wp_ui_segmented(cui_ctx *ui, const char *id, const wp_seg_item_t *items, int count,
                    int selected, bool with_icons, bool locked, const wp_ui_palette_t *pal) {
    seg_paint_t p;
    memset(&p, 0, sizeof(p));
    int copy_n = (count > 6) ? 6 : count;
    int active_vi = -1;
    for (int i = 0; i < copy_n; i++) {
        p.items[i] = items[i];
        if (items[i].label) p.items[i].label = cui_frame_strdup(ui, items[i].label);
        if (items[i].visible) {
            if (i == selected) active_vi = p.vis_count;
            p.vis_idx[p.vis_count++] = i;
        }
    }
    p.selected = selected;
    p.with_icons = with_icons;
    p.locked = locked;
    p.pal = pal;
    if (p.vis_count == 0) return -1;

    cui_id cid = cui_make_id(ui, id);
    if (active_vi >= 0) {
        p.has_pill = true;
        p.pill_vi = cui_animate_spring(ui, cid ^ 0x5E01u, (float)active_vi, 0.28f, 0.18f);
    }
    for (int vi = 0; vi < p.vis_count; vi++) {
        int idx = p.vis_idx[vi];
        p.item_t[vi] = cui_animate_spring(ui, cid ^ (0x5E10u + (uint32_t)vi),
                                          (idx == selected) ? 1.0f : 0.0f, 0.20f, 0.0f);
    }

    float h = with_icons ? 88.0f : 32.0f;
    cui_canvas_result res = cui_canvas(ui, id, CUI_FILL, CUI_PX(h), paint_seg, &p, sizeof(p));
    if (res.hovered && !locked) cui_set_cursor(ui, CUI_CURSOR_HAND);
    if (res.clicked && !locked && res.rect.w > 0.0f) {
        int vi = (int)((res.mouse.x / res.rect.w) * (float)p.vis_count);
        if (vi >= 0 && vi < p.vis_count) {
            int idx = p.vis_idx[vi];
            if (!items[idx].disabled) return idx;
        }
    }
    return -1;
}

/* ---- Slider row ---- */

bool wp_ui_slider_row(cui_ctx *ui, const char *id, const char *title, const char *desc,
                      wp_icon_id_t icon, int *io_val, int min_v, int max_v, int step,
                      bool pct_suffix, bool disabled, bool busy, bool *out_committed,
                      const wp_ui_palette_t *pal) {
    if (out_committed) *out_committed = false;
    cui_box row = {0};
    row.dir = CUI_COLUMN;
    row.width = CUI_FILL;
    row.pad_left = 16.0f;
    row.pad_right = 16.0f;
    row.pad_top = (title && *title) ? 12.0f : 0.0f;
    row.pad_bottom = 12.0f;
    row.gap = 8.0f;
    cui_box_begin(ui, &row);

    if (title && *title) {
        cui_box head = {0};
        head.dir = CUI_ROW;
        head.width = CUI_FILL;
        head.justify = CUI_JUSTIFY_BETWEEN;
        head.align = CUI_ALIGN_CENTER;
        cui_box_begin(ui, &head);

        cui_box txt = {0};
        txt.dir = CUI_COLUMN;
        txt.width = CUI_FILL;
        txt.gap = 2.0f;
        cui_box_begin(ui, &txt);
        cui_text_opts to = {0};
        to.size = 14.0f;
        to.color = pal->text_primary;
        cui_text_ex(ui, title, &to);
        if (desc && *desc) {
            cui_text_opts dopt = {0};
            dopt.size = 12.0f;
            dopt.color = pal->text_secondary;
            cui_text_ex(ui, desc, &dopt);
        }
        cui_box_end(ui);
        if (busy) cui_request_wakeup(ui, 0.033f);
        cui_box_end(ui);
    }

    cui_box sr = {0};
    sr.dir = CUI_ROW;
    sr.width = CUI_FILL;
    sr.gap = 12.0f;
    sr.align = CUI_ALIGN_CENTER;
    cui_box_begin(ui, &sr);

    (void)icon;
    float fv = (float)(*io_val);
    cui_slider_opts so = {0};
    so.step = (float)step;
    so.show_value = false;
    so.disabled = disabled;
    so.width = CUI_FILL;
    char sid[64];
    snprintf(sid, sizeof(sid), "##%s", id);
    bool changed = cui_slider_ex(ui, sid, &fv, (float)min_v, (float)max_v, &so);
    int nv = (int)roundf(fv);
    if (step > 1) nv = ((nv + step / 2) / step) * step;
    if (nv < min_v) nv = min_v;
    if (nv > max_v) nv = max_v;
    if (changed) *io_val = nv;
    if (out_committed && changed && !cui_mouse_down(ui, CUI_MOUSE_LEFT)) {
        *out_committed = true;
    }

    char vbuf[16];
    if (pct_suffix) snprintf(vbuf, sizeof(vbuf), "%d%%", *io_val);
    else snprintf(vbuf, sizeof(vbuf), "%d", *io_val);
    cui_text_opts vo = {0};
    vo.size = 14.0f;
    vo.tabular = true;
    vo.color = pal->text_secondary;
    vo.width = CUI_PX(36.0f);
    vo.align = CUI_TEXT_RIGHT;
    cui_text_ex(ui, vbuf, &vo);

    cui_box_end(ui);
    cui_box_end(ui);
    return changed;
}

/* ---- Note banner ---- */

typedef struct note_icon_p {
    wp_icon_id_t icon;
    cui_color col;
} note_icon_p_t;

static void paint_note_icon(cui_ctx *ui, cui_rect r, void *user) {
    const note_icon_p_t *p = (const note_icon_p_t *)user;
    wp_draw_icon(ui, p->icon, (cui_rect){ r.x, r.y + 1.0f, 14.0f, 14.0f }, p->col);
}

void wp_ui_note(cui_ctx *ui, const char *text, bool warning, const wp_ui_palette_t *pal) {
    if (!text || !*text) return;
    cui_box b = {0};
    b.dir = CUI_ROW;
    b.width = CUI_FILL;
    b.gap = 8.0f;
    b.align = CUI_ALIGN_START;
    if (warning) {
        b.bg = pal->warning_subtle;
        b.radius = 8.0f;
        b.pad_left = 12.0f; b.pad_right = 12.0f;
        b.pad_top = 8.0f; b.pad_bottom = 8.0f;
    }
    cui_box_begin(ui, &b);

    note_icon_p_t np = { warning ? WP_ICO_WARNING : WP_ICO_INFO,
                         warning ? pal->warning : pal->text_tertiary };
    static int nseq = 0;
    char nid[32];
    snprintf(nid, sizeof(nid), "note_i_%d", ++nseq & 1023);
    (void)cui_canvas(ui, nid, CUI_PX(14.0f), CUI_PX(16.0f), paint_note_icon, &np, sizeof(np));

    cui_text_opts to = {0};
    to.size = 12.0f;
    to.color = warning ? pal->warning_text : pal->text_secondary;
    to.width = CUI_FILL;
    cui_text_ex(ui, text, &to);
    cui_box_end(ui);
}

/* ---- Status pill & Mic chip ---- */

typedef struct pill_p {
    const char *text;
    cui_color bg;
    cui_color fg;
    cui_color dot;
    bool hollow_dot;
    bool busy;
    bool warn;
    double time_sec;
} pill_p_t;

static void paint_status_pill(cui_ctx *ui, cui_rect r, void *user) {
    const pill_p_t *p = (const pill_p_t *)user;
    cui_text_metrics m = cui_measure_text(ui, CUI_FONT_BODY, 13.0f, p->text, -1);
    float total_w = 8.0f + 6.0f + m.width;
    float x = r.x + (r.w - total_w) * 0.5f;
    float cy = r.y + r.h * 0.5f;
    if (p->busy) {
        wp_draw_spinner(ui, (cui_rect){ x - 2.0f, cy - 6.0f, 12.0f, 12.0f }, p->fg, p->time_sec);
    } else if (p->hollow_dot) {
        cui_draw_arc(ui, (cui_vec2){ x + 4.0f, cy }, 3.25f, 0.0f, 6.28318f, 1.5f, p->dot);
    } else {
        cui_draw_circle(ui, (cui_vec2){ x + 4.0f, cy }, 4.0f, p->dot);
    }
    draw_text_line(ui, CUI_FONT_BODY, 13.0f, x + 14.0f, wp_ui_text_center_y(r, m, 13.0f), p->fg, p->text);
}

void wp_ui_status_pill(cui_ctx *ui, const char *text, const char *kind, const wp_ui_palette_t *pal) {
    pill_p_t p;
    memset(&p, 0, sizeof(p));
    p.text = text ? cui_frame_strdup(ui, text) : "";
    p.fg = pal->text_secondary;
    p.dot = pal->text_tertiary;
    p.time_sec = cui_time(ui);
    if (kind && strcmp(kind, "connected") == 0) {
        p.dot = pal->success;
    } else if (kind && strcmp(kind, "disconnected") == 0) {
        p.hollow_dot = true;
    } else if (kind && strcmp(kind, "nearby") == 0) {
        p.dot = pal->accent;
        p.fg = pal->accent_text;
    } else if (kind && strcmp(kind, "busy") == 0) {
        p.busy = true;
        cui_request_wakeup(ui, 0.033f);
    }
    (void)cui_canvas(ui, "hero_status", CUI_FILL, CUI_PX(20.0f), paint_status_pill, &p, sizeof(p));
}

static void paint_mic_chip(cui_ctx *ui, cui_rect r, void *user) {
    const pill_p_t *p = (const pill_p_t *)user;
    cui_draw_rect(ui, r, CUI_CORNERS(12.0f), p->bg);
    float x = r.x + 10.0f;
    float cy = r.y + r.h * 0.5f;
    if (p->busy) {
        wp_draw_spinner(ui, (cui_rect){ x, cy - 6.0f, 12.0f, 12.0f }, p->fg, p->time_sec);
        x += 18.0f;
    } else if (p->warn) {
        wp_draw_icon(ui, WP_ICO_WARNING, (cui_rect){ x, cy - 6.0f, 12.0f, 12.0f }, p->dot);
        x += 18.0f;
    } else if (p->hollow_dot) {
        cui_draw_arc(ui, (cui_vec2){ x + 3.0f, cy }, 2.5f, 0.0f, 6.28318f, 1.4f, p->fg);
        x += 12.0f;
    } else {
        cui_draw_circle(ui, (cui_vec2){ x + 3.0f, cy }, 3.0f, p->dot);
        x += 12.0f;
    }
    cui_text_metrics m = cui_measure_text(ui, CUI_FONT_MEDIUM, 12.0f, p->text, -1);
    draw_text_line(ui, CUI_FONT_MEDIUM, 12.0f, x, wp_ui_text_center_y(r, m, 12.0f), p->fg, p->text);
}

void wp_ui_mic_chip(cui_ctx *ui, const char *text, const char *state, const wp_ui_palette_t *pal) {
    pill_p_t p;
    memset(&p, 0, sizeof(p));
    p.text = text ? cui_frame_strdup(ui, text) : "";
    p.bg = pal->fill_control;
    p.fg = pal->text_secondary;
    p.dot = pal->text_secondary;
    p.time_sec = cui_time(ui);
    float icon_w = 12.0f;
    if (state && strcmp(state, "live") == 0) {
        p.bg = pal->live_subtle;
        p.fg = pal->live_text;
        p.dot = pal->live;
    } else if (state && strcmp(state, "problem") == 0) {
        p.bg = pal->warning_subtle;
        p.fg = pal->warning_text;
        p.dot = pal->warning;
        p.warn = true;
        icon_w = 18.0f;
    } else if (state && strcmp(state, "starting") == 0) {
        p.busy = true;
        icon_w = 18.0f;
        cui_request_wakeup(ui, 0.033f);
    } else {
        p.hollow_dot = true;
    }
    cui_text_metrics m = cui_measure_text(ui, CUI_FONT_MEDIUM, 12.0f, p.text, -1);
    float w = 20.0f + icon_w + m.width;
    (void)cui_canvas(ui, "mic_chip", CUI_PX(w), CUI_PX(24.0f), paint_mic_chip, &p, sizeof(p));
}
