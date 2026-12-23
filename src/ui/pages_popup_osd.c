#include "ui/ui_state.h"
#include "ui/widgets.h"
#include <stdio.h>
#include <string.h>

typedef struct pop_art_p {
    wp_art_id_t art;
    const char *anim_id;
    const char *asset_id;
    double t;
    const wp_ui_palette_t *pal;
} pop_art_p_t;

static void paint_pop_art(cui_ctx *ui, cui_rect r, void *user) {
    const pop_art_p_t *p = (const pop_art_p_t *)user;
    (void)wp_draw_model_anim(ui, p->art, p->anim_id, p->asset_id, p->t, r, p->pal);
}

typedef struct pop_ring_p {
    int pct;
    bool charging;
    wp_glyph_id_t glyph;
    const wp_ui_palette_t *pal;
} pop_ring_p_t;

static void paint_pop_ring(cui_ctx *ui, cui_rect r, void *user) {
    const pop_ring_p_t *p = (const pop_ring_p_t *)user;
    wp_draw_battery_ring(ui, r, p->pct, p->charging, p->glyph, true, p->pal);
}

typedef struct osd_badge_p {
    wp_icon_id_t icon;
    wp_osd_tone_t tone;
    bool busy;
    double t;
    const wp_ui_palette_t *pal;
} osd_badge_p_t;

static void paint_osd_badge(cui_ctx *ui, cui_rect r, void *user) {
    const osd_badge_p_t *p = (const osd_badge_p_t *)user;
    cui_color bg = p->pal->fill_control;
    cui_color fg = p->pal->text_primary;
    switch (p->tone) {
    case WP_OSD_ON:      bg = p->pal->accent;         fg = p->pal->on_accent;    break;
    case WP_OSD_MODE:    bg = p->pal->fill_control;   fg = p->pal->text_primary; break;
    case WP_OSD_PENDING: bg = p->pal->fill_control;   fg = p->pal->accent;       break;
    case WP_OSD_FAIL:    bg = p->pal->warning_subtle; fg = p->pal->warning;      break;
    }
    cui_draw_rect(ui, r, CUI_CORNERS(r.w * 0.5f), bg);
    if (p->busy) {
        cui_rect sr = { r.x + (r.w - 18.0f) * 0.5f, r.y + (r.h - 18.0f) * 0.5f, 18.0f, 18.0f };
        wp_draw_spinner(ui, sr, fg, p->t);
    } else if (p->icon != WP_ICO_NONE) {
        cui_rect ir = { r.x + (r.w - 18.0f) * 0.5f, r.y + (r.h - 18.0f) * 0.5f, 18.0f, 18.0f };
        wp_draw_icon(ui, p->icon, ir, fg);
    }
}

static void render_popup_bat_row(cui_ctx *ui, const char *prefix,
                                 const wp_nearby_offer_t *off, const wp_ui_palette_t *pal) {
    wp_art_id_t art = wp_art_id_from_name(off->model.art);
    cui_box row = {0};
    row.dir = CUI_ROW;
    row.width = CUI_FILL;
    row.justify = CUI_JUSTIFY_CENTER;
    row.gap = 18.0f;
    row.pad_top = 2.0f;
    row.pad_bottom = 2.0f;
    cui_box_begin(ui, &row);

    struct { const char *sfx; const char *lbl; wp_glyph_id_t g; wp_battery_t b; } slots[3];
    int cnt = 0;
    if (off->model.single_battery) {
        slots[cnt].sfx = "h"; slots[cnt].lbl = "Battery"; slots[cnt].g = WP_GLYPH_MAX; slots[cnt].b = off->batteries.headphone;
        cnt++;
    } else {
        if (off->batteries.left.has_percent) {
            slots[cnt].sfx = "l"; slots[cnt].lbl = "Left"; slots[cnt].g = WP_GLYPH_BUD_LEFT; slots[cnt].b = off->batteries.left;
            cnt++;
        }
        if (off->batteries.right.has_percent) {
            slots[cnt].sfx = "r"; slots[cnt].lbl = "Right"; slots[cnt].g = WP_GLYPH_BUD_RIGHT; slots[cnt].b = off->batteries.right;
            cnt++;
        }
        if (off->batteries.case_bat.has_percent) {
            slots[cnt].sfx = "c"; slots[cnt].lbl = "Case";
            slots[cnt].g = (art == WP_ART_PRO || art == WP_ART_AIRPODS4)
                ? WP_GLYPH_CASE_PRO : WP_GLYPH_CASE;
            slots[cnt].b = off->batteries.case_bat;
            cnt++;
        }
    }
    for (int i = 0; i < cnt; i++) {
        cui_box col = {0};
        col.dir = CUI_COLUMN; col.align = CUI_ALIGN_CENTER; col.gap = 2.0f;
        cui_box_begin(ui, &col);
        int pct = slots[i].b.has_percent ? (int)slots[i].b.percent : -1;
        bool chg = (slots[i].b.status == WP_BAT_CHARGING);
        pop_ring_p_t rp = { pct, chg, slots[i].g, pal };
        char rid[32]; snprintf(rid, sizeof(rid), "%s_%s", prefix, slots[i].sfx);
        (void)cui_canvas(ui, rid, CUI_PX(40.0f), CUI_PX(40.0f), paint_pop_ring, &rp, sizeof(rp));
        char pbuf[16];
        if (pct >= 0) snprintf(pbuf, sizeof(pbuf), "%d%%", pct);
        else snprintf(pbuf, sizeof(pbuf), "--");
        cui_text_opts po = {0}; po.font = CUI_FONT_MEDIUM; po.size = 12.0f; po.tabular = true; po.color = pal->text_primary;
        cui_text_ex(ui, pbuf, &po);
        cui_text_opts lo = {0}; lo.size = 11.0f; lo.color = pal->text_secondary;
        cui_text_ex(ui, slots[i].lbl, &lo);
        cui_box_end(ui);
    }
    cui_box_end(ui);
}

static void render_offer_single(cui_ctx *ui, const wp_nearby_offer_t *off,
                                bool show_hint, const wp_ui_palette_t *pal,
                                const wp_ui_actions_t *act) {
    wp_art_id_t art = wp_art_id_from_name(off->model.art);

    cui_box top = {0};
    top.dir = CUI_ROW; top.width = CUI_FILL; top.justify = CUI_JUSTIFY_END;
    cui_box_begin(ui, &top);
    if (wp_ui_icon_btn(ui, "pop_close", WP_ICO_CLOSE, false, pal)) {
        if (act && act->popup_close) act->popup_close(act->ctx);
    }
    cui_box_end(ui);

    cui_box body = {0};
    body.dir = CUI_COLUMN; body.width = CUI_FILL; body.align = CUI_ALIGN_CENTER; body.gap = 6.0f;
    cui_box_begin(ui, &body);

    if (wp_art_has_anim(art, off->model.anim_id)) {
        cui_request_wakeup(ui, 1.0f / 60.0f);
    }
    pop_art_p_t ap = {
        art,
        off->model.anim_id ? cui_frame_strdup(ui, off->model.anim_id) : NULL,
        off->model.asset_id ? cui_frame_strdup(ui, off->model.asset_id) : NULL,
        cui_time(ui),
        pal
    };
    (void)cui_canvas(ui, "pop_art", CUI_PX(176.0f), CUI_PX(96.0f), paint_pop_art, &ap, sizeof(ap));

    cui_text_opts nt = {0}; nt.font = CUI_FONT_MEDIUM; nt.size = 16.0f; nt.color = pal->text_primary;
    nt.align = CUI_TEXT_CENTER; nt.width = CUI_FILL;
    cui_text_ex(ui, off->name, &nt);

    if (off->state == WP_OFFER_CONNECTED) {
        wp_ui_status_pill(ui, "Connected", "connected", pal);
        render_popup_bat_row(ui, "pop_cb", off, pal);
        if (wp_ui_btn(ui, "pop_open", show_hint ? "Open XPods (Ctrl+O)" : "Open XPods",
                      WP_BTN_SUBTLE, WP_ICO_NONE, false, true, false, false, pal)) {
            if (act && act->popup_open_main) act->popup_open_main(act->ctx);
        }
    } else if (off->state == WP_OFFER_BATTERY) {
        cui_text_opts st = {0}; st.size = 12.0f; st.color = pal->text_secondary;
        cui_text_ex(ui, "Case open", &st);
        render_popup_bat_row(ui, "pop_bb", off, pal);
        if (wp_ui_btn(ui, "pop_open_b", show_hint ? "Open XPods (Ctrl+O)" : "Open XPods",
                      WP_BTN_SUBTLE, WP_ICO_NONE, false, true, false, false, pal)) {
            if (act && act->popup_open_main) act->popup_open_main(act->ctx);
        }
    } else if (off->state == WP_OFFER_CONNECTING) {
        wp_ui_status_pill(ui, "Connecting...", "busy", pal);
        if (wp_ui_btn(ui, "pop_cancel", "Cancel", WP_BTN_SECONDARY, WP_ICO_NONE,
                      true, true, false, false, pal)) {
            if (act && act->popup_cancel) act->popup_cancel(act->ctx);
        }
    } else if (off->state == WP_OFFER_FAILED) {
        cui_text_opts ft = {0}; ft.font = CUI_FONT_MEDIUM; ft.size = 14.0f; ft.color = pal->danger_text;
        cui_text_ex(ui, "Couldn't connect", &ft);
        cui_text_opts fb = {0}; fb.size = 12.0f; fb.color = pal->text_secondary;
        fb.align = CUI_TEXT_CENTER; fb.width = CUI_FILL;
        cui_text_ex(ui, "Make sure your AirPods are close to your PC and try again.", &fb);
        if (wp_ui_btn(ui, "pop_retry", "Try again", WP_BTN_PRIMARY, WP_ICO_NONE,
                      true, true, false, false, pal)) {
            if (act && act->popup_connect) act->popup_connect(act->ctx, off->address);
        }
        if (wp_ui_btn(ui, "pop_dism_f", "Not now", WP_BTN_SUBTLE, WP_ICO_NONE,
                      false, true, false, false, pal)) {
            if (act && act->popup_dismiss) act->popup_dismiss(act->ctx, off->address);
        }
    } else {
        /* WP_OFFER_OFFER */
        if (off->batteries.left.has_percent || off->batteries.right.has_percent ||
            off->batteries.case_bat.has_percent || off->batteries.headphone.has_percent) {
            render_popup_bat_row(ui, "pop_ob", off, pal);
        }
        if (wp_ui_btn(ui, "pop_conn", "Connect", WP_BTN_PRIMARY, WP_ICO_NONE,
                      true, true, false, false, pal)) {
            if (act && act->popup_connect) act->popup_connect(act->ctx, off->address);
        }
        if (wp_ui_btn(ui, "pop_notnow", "Not now", WP_BTN_SUBTLE, WP_ICO_NONE,
                      false, true, false, false, pal)) {
            if (act && act->popup_dismiss) act->popup_dismiss(act->ctx, off->address);
        }
    }
    cui_box_end(ui);
}

static void render_offer_multi(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    cui_box top = {0};
    top.dir = CUI_ROW; top.width = CUI_FILL; top.align = CUI_ALIGN_CENTER; top.justify = CUI_JUSTIFY_BETWEEN;
    cui_box_begin(ui, &top);
    cui_text_opts t = {0}; t.font = CUI_FONT_MEDIUM; t.size = 16.0f; t.color = pal->text_primary;
    cui_text_ex(ui, "Connect AirPods?", &t);
    if (wp_ui_icon_btn(ui, "pop_m_close", WP_ICO_CLOSE, false, pal)) {
        if (act && act->popup_close) act->popup_close(act->ctx);
    }
    cui_box_end(ui);

    char sub[80];
    if (m->offer_count == 2) snprintf(sub, sizeof(sub), "Two of your AirPods are nearby.");
    else if (m->offer_count == 3) snprintf(sub, sizeof(sub), "Three of your AirPods are nearby.");
    else snprintf(sub, sizeof(sub), "%d of your AirPods are nearby.", m->offer_count);
    cui_text_opts st = {0}; st.size = 12.0f; st.color = pal->text_secondary;
    cui_text_ex(ui, sub, &st);

    wp_ui_list_begin(ui, pal);
    for (int i = 0; i < m->offer_count; i++) {
        if (i > 0) wp_ui_row_sep(ui, pal);
        const wp_nearby_offer_t *off = &m->offers[i];
        cui_box row = {0};
        row.dir = CUI_ROW; row.width = CUI_FILL;
        row.pad_left = 12.0f; row.pad_right = 12.0f; row.pad_top = 10.0f; row.pad_bottom = 10.0f;
        row.gap = 10.0f; row.align = CUI_ALIGN_CENTER;
        cui_box_begin(ui, &row);

        cui_box info = {0}; info.dir = CUI_COLUMN; info.width = CUI_FILL; info.gap = 2.0f;
        cui_box_begin(ui, &info);
        cui_text_opts nt = {0}; nt.font = CUI_FONT_MEDIUM; nt.size = 13.0f; nt.color = pal->text_primary;
        cui_text_ex(ui, off->name, &nt);
        char meta[96] = "";
        if (off->model.single_battery && off->batteries.headphone.has_percent) {
            snprintf(meta, sizeof(meta), "%u%%", (unsigned)off->batteries.headphone.percent);
        } else {
            size_t len = 0;
            if (off->batteries.left.has_percent) {
                len += (size_t)snprintf(meta + len, sizeof(meta) - len, "L %u%%", (unsigned)off->batteries.left.percent);
            }
            if (off->batteries.right.has_percent) {
                len += (size_t)snprintf(meta + len, sizeof(meta) - len, "%sR %u%%",
                                        len ? " · " : "", (unsigned)off->batteries.right.percent);
            }
            if (off->batteries.case_bat.has_percent) {
                snprintf(meta + len, sizeof(meta) - len, "%sCase %u%%",
                         len ? " · " : "", (unsigned)off->batteries.case_bat.percent);
            }
        }
        if (meta[0]) {
            cui_text_opts mt = {0}; mt.size = 11.5f; mt.color = pal->text_secondary; mt.tabular = true;
            cui_text_ex(ui, meta, &mt);
        }
        cui_box_end(ui);

        char bid[32]; snprintf(bid, sizeof(bid), "pop_m_btn_%d", i);
        if (wp_ui_btn(ui, bid, "Connect", WP_BTN_PRIMARY, WP_ICO_NONE,
                      false, false, false, false, pal)) {
            if (act && act->popup_connect) act->popup_connect(act->ctx, off->address);
        }
        cui_box_end(ui);
    }
    wp_ui_list_end(ui);
}

void wp_ui_render_popup(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    if (cui_key_pressed(ui, CUI_KEY_ESCAPE)) {
        if (act && act->popup_close) act->popup_close(act->ctx);
    }
    if (cui_key_pressed(ui, CUI_KEY_O) && (cui_key_mods(ui) & CUI_MOD_CTRL)) {
        if (act && act->popup_open_main) act->popup_open_main(act->ctx);
    }

    cui_box root = {0};
    root.dir = CUI_COLUMN;
    root.width = CUI_FILL;
    root.height = CUI_FILL;
    root.bg = pal->surface_flyout;
    root.pad_left = 16.0f;
    root.pad_right = 16.0f;
    root.pad_top = 8.0f;
    root.pad_bottom = 14.0f;
    root.gap = 4.0f;
    cui_box_begin(ui, &root);

    if (m->offer_count > 1) {
        render_offer_multi(ui, m, act);
    } else if (m->offer_count == 1) {
        render_offer_single(ui, &m->offers[0], m->popup_show_hint, pal, act);
    }
    cui_box_end(ui);
}

void wp_ui_render_osd(cui_ctx *ui, wp_ui_model_t *m) {
    const wp_ui_palette_t *pal = &m->pal;
    if (m->osd.busy) cui_request_wakeup(ui, 0.033f);

    cui_box root = {0};
    root.dir = CUI_ROW;
    root.width = CUI_FILL;
    root.height = CUI_FILL;
    root.bg = pal->surface_flyout;
    root.border = 1.0f;
    root.border_color = pal->border_subtle;
    root.radius = 12.0f;
    root.pad_left = 14.0f;
    root.pad_right = 16.0f;
    root.pad_top = 12.0f;
    root.pad_bottom = 12.0f;
    root.gap = 12.0f;
    root.align = CUI_ALIGN_CENTER;
    cui_box_begin(ui, &root);

    osd_badge_p_t bp = { m->osd.icon, m->osd.tone, m->osd.busy, cui_time(ui), pal };
    (void)cui_canvas(ui, "osd_badge", CUI_PX(36.0f), CUI_PX(36.0f), paint_osd_badge, &bp, sizeof(bp));

    cui_box txt = {0};
    txt.dir = CUI_COLUMN;
    txt.width = CUI_FILL;
    txt.gap = 2.0f;
    cui_box_begin(ui, &txt);

    cui_text_opts tt = {0};
    tt.font = CUI_FONT_MEDIUM;
    tt.size = 14.0f;
    tt.color = pal->text_primary;
    cui_text_ex(ui, m->osd.title, &tt);

    if (m->osd.detail[0]) {
        cui_text_opts dt = {0};
        dt.size = 12.0f;
        dt.color = pal->text_secondary;
        dt.width = CUI_FILL;
        cui_text_ex(ui, m->osd.detail, &dt);
    }
    cui_box_end(ui);
    cui_box_end(ui);
}
