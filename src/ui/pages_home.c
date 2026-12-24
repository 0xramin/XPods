#include "ui/ui_state.h"
#include "ui/widgets.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Shared helpers ---- */

const char *wp_ui_page_title(wp_ui_page_t page) {
    switch (page) {
    case WP_PAGE_CONTROLS:    return "Controls";
    case WP_PAGE_HEARING:     return "Hearing Assistance";
    case WP_PAGE_WINDOWS:     return "Windows settings";
    case WP_PAGE_MIC_MODES:   return "Mic modes";
    case WP_PAGE_ENHANCEMENT: return "Voice enhancement";
    case WP_PAGE_MIXER:       return "Mixer";
    case WP_PAGE_HOTKEYS:     return "Hotkeys";
    case WP_PAGE_PAIR:        return "Pair new AirPods";
    case WP_PAGE_LEGAL:       return "Legal";
    default:                  return "";
    }
}

const wp_ui_device_view_t *wp_ui_cur_device(const wp_ui_model_t *m) {
    if (!m || m->selected_idx < 0 || m->selected_idx >= m->device_count) return NULL;
    return &m->devices[m->selected_idx];
}

wp_mic_mode_t wp_ui_effective_mic_mode(const wp_ui_model_t *m, wp_mic_mode_t saved) {
    if (!m) return WP_MIC_MODE_STANDARD;
    return wp_mic_config_effective_mode(&m->mic_cfg, saved);
}

const char *wp_ui_mic_mode_label(wp_mic_mode_t mode) {
    switch (mode) {
    case WP_MIC_MODE_VOICE_ISOLATION: return "Voice Isolation";
    case WP_MIC_MODE_WIDE_SPECTRUM:   return "Wide Spectrum";
    case WP_MIC_MODE_STANDARD:
    default:                          return "Standard";
    }
}

const char *wp_ui_enh_label(const char *id) {
    if (!id || !*id) return "Off";
    if (strcmp(id, "appleInspired") == 0) return "Apple-inspired";
    if (strcmp(id, "clearAuto") == 0)     return "Clear voice, auto level";
    if (strcmp(id, "clearFull") == 0)     return "Clear voice, full-range level";
    return "Off";
}

const char *wp_ui_hk_action_name(const char *action, char *buf, size_t cap) {
    static const struct { const char *act; const char *grp; const char *row; } names[] = {
        { "connection.on",           "Connection",          "Connect" },
        { "connection.off",          "Connection",          "Disconnect" },
        { "noise.cycle",             "Noise control",       "Next mode" },
        { "noise.off",               "Noise control",       "Off" },
        { "noise.transparency",      "Noise control",       "Transparency" },
        { "noise.adaptive",          "Noise control",       "Adaptive" },
        { "noise.noiseCancellation", "Noise control",       "Noise Cancellation" },
        { "mic.cycle",               "Mic mode",            "Next mode" },
        { "mic.standard",            "Mic mode",            "Standard" },
        { "mic.voiceIsolation",      "Mic mode",            "Voice Isolation" },
        { "mic.wideSpectrum",        "Mic mode",            "Wide Spectrum" },
        { "mixer.on",                "Mixer",               "Turn on" },
        { "mixer.off",               "Mixer",               "Turn off" },
        { "lowLatency.on",           "Low audio latency",   "Turn on" },
        { "lowLatency.off",          "Low audio latency",   "Turn off" },
        { "lowLatencyMic.on",        "Low mic latency",     "Turn on" },
        { "lowLatencyMic.off",       "Low mic latency",     "Turn off" },
        { "handsFree.on",            "Hands-Free mode",     "Turn on" },
        { "handsFree.off",           "Hands-Free mode",     "Turn off" },
        { "conversation.on",         "Conversation awareness", "Turn on" },
        { "conversation.off",        "Conversation awareness", "Turn off" },
        { "hearingAid.on",           "Hearing Aid",         "Turn on" },
        { "hearingAid.off",          "Hearing Aid",         "Turn off" },
        { "mediaAssist.on",          "Media Assist",        "Turn on" },
        { "mediaAssist.off",         "Media Assist",        "Turn off" },
        { "window.toggle",           "XPods",               "Show or hide XPods" }
    };
    if (!action || !buf || cap == 0) return "";
    for (size_t i = 0; i < WP_ARRAY_LEN(names); i++) {
        if (strcmp(names[i].act, action) == 0) {
            snprintf(buf, cap, "%s: %s", names[i].grp, names[i].row);
            return buf;
        }
    }
    snprintf(buf, cap, "%s", action);
    return buf;
}

static bool dev_live(const wp_ui_device_view_t *d) {
    return d && d->attached && d->session_status == WP_SESSION_READY;
}

static bool dev_has_cap(const wp_ui_device_view_t *d, uint32_t cap) {
    return d && ((d->capabilities & cap) != 0);
}

static bool dev_both_in_ear(const wp_ui_device_view_t *d) {
    if (!d) return false;
    if (d->single_battery) {
        return d->has_left_ear && d->left_ear == WP_EAR_IN_EAR;
    }
    return d->has_left_ear && d->has_right_ear &&
           d->left_ear == WP_EAR_IN_EAR && d->right_ear == WP_EAR_IN_EAR;
}

static bool dev_any_in_ear(const wp_ui_device_view_t *d) {
    if (!d) return false;
    return (d->has_left_ear && d->left_ear == WP_EAR_IN_EAR) ||
           (d->has_right_ear && d->right_ear == WP_EAR_IN_EAR);
}

/* ---- Local canvas painters ---- */

typedef struct art_p {
    wp_art_id_t art;
    const char *asset_id;
    const wp_ui_palette_t *pal;
} art_p_t;

static void paint_hero_art(cui_ctx *ui, cui_rect r, void *user) {
    const art_p_t *p = (const art_p_t *)user;
    wp_draw_model_art(ui, p->art, p->asset_id, r, p->pal);
}

typedef struct ring_p {
    int pct;
    bool charging;
    wp_glyph_id_t glyph;
    const wp_ui_palette_t *pal;
} ring_p_t;

static void paint_bat_ring(cui_ctx *ui, cui_rect r, void *user) {
    const ring_p_t *p = (const ring_p_t *)user;
    wp_draw_battery_ring(ui, r, p->pct, p->charging, p->glyph, false, p->pal);
}

typedef struct sw_btn_p {
    const char *label;
    bool has_chev;
    const wp_ui_palette_t *pal;
} sw_btn_p_t;

static void paint_device_title(cui_ctx *ui, cui_rect r, void *user) {
    const sw_btn_p_t *p = (const sw_btn_p_t *)user;
    cui_text_metrics m = cui_measure_text(ui, CUI_FONT_MEDIUM, 20.0f, p->label, -1);
    float total_w = m.width + (p->has_chev ? 22.0f : 0.0f);
    float x = r.x + (r.w - total_w) * 0.5f;
    float y = wp_ui_text_center_y(r, m, 20.0f);
    cui_draw_text(ui, CUI_FONT_MEDIUM, 20.0f, (cui_vec2){ x, y }, p->pal->text_primary, p->label, -1);
    if (p->has_chev) {
        cui_rect ir = { x + m.width + 6.0f, r.y + (r.h - 16.0f) * 0.5f, 16.0f, 16.0f };
        wp_draw_icon(ui, WP_ICO_CHEVRON_DOWN, ir, p->pal->text_secondary);
    }
}

typedef struct hr_pill_p {
    const char *text;
    bool has_bpm;
    const wp_ui_palette_t *pal;
} hr_pill_p_t;

static void paint_hr_pill(cui_ctx *ui, cui_rect r, void *user) {
    const hr_pill_p_t *p = (const hr_pill_p_t *)user;
    cui_draw_rect(ui, r, CUI_CORNERS(12.0f), p->has_bpm ? p->pal->live_subtle : p->pal->fill_control);
    float x = r.x + 10.0f;
    float cy = r.y + r.h * 0.5f;
    wp_draw_icon(ui, WP_ICO_HEART, (cui_rect){ x, cy - 6.5f, 13.0f, 13.0f },
                 p->has_bpm ? p->pal->live : p->pal->text_tertiary);
    cui_text_metrics m = cui_measure_text(ui, CUI_FONT_MEDIUM, 12.0f, p->text, -1);
    cui_draw_text(ui, CUI_FONT_MEDIUM, 12.0f, (cui_vec2){ x + 18.0f, wp_ui_text_center_y(r, m, 12.0f) },
                  p->has_bpm ? p->pal->live_text : p->pal->text_secondary, p->text, -1);
}

typedef struct menu_row_p {
    const char *label;
    bool active;
    bool is_pair;
    const wp_ui_palette_t *pal;
} menu_row_p_t;

static void paint_menu_row(cui_ctx *ui, cui_rect r, void *user) {
    const menu_row_p_t *p = (const menu_row_p_t *)user;
    float x = r.x + 12.0f;
    if (p->is_pair) {
        wp_draw_icon(ui, WP_ICO_PLUS, (cui_rect){ x, r.y + (r.h - 14.0f) * 0.5f, 14.0f, 14.0f },
                     p->pal->accent_text);
        x += 22.0f;
    }
    cui_text_metrics m = cui_measure_text(ui, p->active ? CUI_FONT_MEDIUM : CUI_FONT_BODY, 13.0f, p->label, -1);
    cui_draw_text(ui, p->active ? CUI_FONT_MEDIUM : CUI_FONT_BODY, 13.0f,
                  (cui_vec2){ x, wp_ui_text_center_y(r, m, 13.0f) },
                  p->is_pair ? p->pal->accent_text : p->pal->text_primary, p->label, -1);
    if (p->active && !p->is_pair) {
        wp_draw_icon(ui, WP_ICO_CHECK, (cui_rect){ r.x + r.w - 28.0f, r.y + (r.h - 14.0f) * 0.5f, 14.0f, 14.0f },
                     p->pal->accent_text);
    }
}

/* ---- Toast formatting ---- */

static void format_toast(const wp_ui_toast_t *t, char *msg, size_t msg_cap,
                         const char **out_action, bool *out_action_reconnect) {
    *out_action = NULL;
    *out_action_reconnect = false;
    switch (t->id) {
    case WP_TOAST_NO_RESPONSE:
        snprintf(msg, msg_cap, "Your AirPods didn't respond. Try reconnecting.");
        *out_action = "Reconnect";
        *out_action_reconnect = true;
        break;
    case WP_TOAST_CONNECT_FAILED:
        snprintf(msg, msg_cap, "Couldn't connect. Make sure the case is open and nearby.");
        *out_action = "Try again";
        *out_action_reconnect = true;
        break;
    case WP_TOAST_BLUETOOTH_OFF:
        snprintf(msg, msg_cap, "Bluetooth is off.");
        *out_action = "Open settings";
        break;
    case WP_TOAST_MIC_FAILED:
        snprintf(msg, msg_cap, "Something went wrong with the microphone (error %s). Try reconnecting your AirPods.", t->code);
        break;
    case WP_TOAST_LOW_LATENCY_FAILED:
        snprintf(msg, msg_cap, "Low audio latency couldn't start. Make sure your AirPods are the output device.");
        break;
    case WP_TOAST_HANDS_FREE_FAILED:
        snprintf(msg, msg_cap, "Couldn't change Hands-Free mode. Try again.");
        break;
    case WP_TOAST_DISCONNECT_FAILED:
        snprintf(msg, msg_cap, "Couldn't disconnect. Try again.");
        break;
    case WP_TOAST_MIC_MODEL_FAILED:
        snprintf(msg, msg_cap, "This model couldn't load (error %s). XPods keeps using the previous one.", t->code);
        break;
    case WP_TOAST_MIC_MODE_STOPPED:
        snprintf(msg, msg_cap, "A microphone mode stopped working and was turned off (error %s). Reconnect your AirPods to try again.", t->code);
        break;
    case WP_TOAST_SETTINGS_RESET:
        snprintf(msg, msg_cap, "Your settings couldn't be read, so XPods started with default settings (error %s).", t->code);
        break;
    case WP_TOAST_SERVICE_DOWN:
        snprintf(msg, msg_cap, "XPods' background service isn't running, so AirPods features are paused (error %s). Restart your PC, or reinstall XPods if this keeps happening.", t->code);
        break;
    case WP_TOAST_RESTART_TO_FINISH:
        snprintf(msg, msg_cap, "Restart Windows to finish setting up XPods. AirPods features start after the restart.");
        break;
    case WP_TOAST_BLUETOOTH_NATIVE:
        snprintf(msg, msg_cap, "XPods handed Bluetooth back to Windows after repeated problems, so AirPods features are paused (error %s).", t->code);
        break;
    case WP_TOAST_UPDATE_FAILED:
        snprintf(msg, msg_cap, "The update couldn't be installed (error %s). Try again later.", t->code);
        break;
    default:
        msg[0] = '\0';
        break;
    }
}

static void render_toast(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    if (m->toast.id == WP_TOAST_NONE) return;
    char msg[320];
    const char *act_lbl = NULL;
    bool act_reconn = false;
    format_toast(&m->toast, msg, sizeof(msg), &act_lbl, &act_reconn);
    if (!msg[0]) return;

    const wp_ui_palette_t *pal = &m->pal;
    cui_box wrap = {0};
    wrap.width = CUI_FILL;
    wrap.pad_left = 12.0f;
    wrap.pad_right = 12.0f;
    wrap.pad_bottom = 12.0f;
    cui_box_begin(ui, &wrap);

    cui_box card = {0};
    card.dir = CUI_ROW;
    card.width = CUI_FILL;
    card.bg = pal->surface_flyout;
    card.border = 1.0f;
    card.border_color = pal->border_subtle;
    card.radius = 12.0f;
    card.pad_left = 12.0f;
    card.pad_right = 8.0f;
    card.pad_top = 10.0f;
    card.pad_bottom = 10.0f;
    card.gap = 8.0f;
    card.align = CUI_ALIGN_CENTER;
    cui_box_begin(ui, &card);

    cui_text_opts to = {0};
    to.size = 12.0f;
    to.color = pal->text_primary;
    to.width = CUI_FILL;
    cui_text_ex(ui, msg, &to);

    if (act_lbl) {
        if (wp_ui_btn(ui, "toast_act", act_lbl, WP_BTN_SUBTLE, WP_ICO_NONE,
                      false, false, false, false, pal)) {
            if (act_reconn) {
                const wp_ui_device_view_t *d = wp_ui_cur_device(m);
                if (d && act && act->connect_device) act->connect_device(act->ctx, d->address);
            } else if (act && act->open_bluetooth_settings) {
                act->open_bluetooth_settings(act->ctx);
            }
            if (act && act->dismiss_toast) act->dismiss_toast(act->ctx);
        }
    }
    if (wp_ui_icon_btn(ui, "toast_close", WP_ICO_CLOSE, false, pal)) {
        if (act && act->dismiss_toast) act->dismiss_toast(act->ctx);
    }

    cui_box_end(ui);
    cui_box_end(ui);
}

/* ---- Home page ---- */

static void render_update_banner(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    if (m->update.available[0] == '\0') return;
    if (m->update.status != WP_UPD_IDLE &&
        m->update.status != WP_UPD_DOWNLOADING &&
        m->update.status != WP_UPD_READY &&
        m->update.status != WP_UPD_INSTALLING) {
        return;
    }
    if (m->prefs.has_dismissed_update &&
        strcmp(m->prefs.dismissed_update, m->update.available) == 0) {
        return;
    }

    cui_box card = {0};
    card.dir = CUI_COLUMN;
    card.width = CUI_FILL;
    card.bg = pal->surface_card;
    card.radius = 12.0f;
    card.pad_left = 14.0f;
    card.pad_right = 10.0f;
    card.pad_top = 12.0f;
    card.pad_bottom = 12.0f;
    card.gap = 8.0f;
    if (!pal->dark) {
        card.border = 1.0f;
        card.border_color = CUI_RGBA(0x00000008);
    }
    cui_box_begin(ui, &card);

    cui_box top = {0};
    top.dir = CUI_ROW;
    top.width = CUI_FILL;
    top.align = CUI_ALIGN_CENTER;
    top.gap = 8.0f;
    cui_box_begin(ui, &top);

    char msg[160];
    if (m->update.status == WP_UPD_DOWNLOADING) {
        snprintf(msg, sizeof(msg), "Downloading XPods %s...", m->update.available);
    } else if (m->update.status == WP_UPD_READY) {
        snprintf(msg, sizeof(msg), "XPods %s is ready and installs the next time XPods starts.", m->update.available);
    } else if (m->update.status == WP_UPD_INSTALLING) {
        snprintf(msg, sizeof(msg), "Installing XPods %s...", m->update.available);
    } else {
        snprintf(msg, sizeof(msg), "XPods %s is available.", m->update.available);
    }
    cui_text_opts to = {0};
    to.size = 13.0f;
    to.color = pal->text_primary;
    to.width = CUI_FILL;
    cui_text_ex(ui, msg, &to);

    if (wp_ui_icon_btn(ui, "upd_hide", WP_ICO_CLOSE, false, pal)) {
        if (act && act->dismiss_update) act->dismiss_update(act->ctx);
    }
    cui_box_end(ui);

    cui_box btns = {0};
    btns.dir = CUI_ROW;
    btns.width = CUI_FILL;
    btns.gap = 8.0f;
    cui_box_begin(ui, &btns);
    if (m->update.status == WP_UPD_IDLE || m->update.status == WP_UPD_READY) {
#ifndef XPODS_SIGNER_THUMBPRINT
#define XPODS_SIGNER_THUMBPRINT ""
#endif
        const char *upd_label = (sizeof(XPODS_SIGNER_THUMBPRINT) == 65) ? "Update now" : "Download update";
        if (wp_ui_btn(ui, "upd_now", upd_label, WP_BTN_PRIMARY, WP_ICO_DOWNLOAD,
                      false, false, false, false, pal)) {
            if (act && act->update_now) act->update_now(act->ctx);
        }
    }
    if (m->update.notes_url[0]) {
        if (wp_ui_btn(ui, "upd_notes", "What's new", WP_BTN_SUBTLE, WP_ICO_NONE,
                      false, false, false, false, pal)) {
            if (act && act->open_release_notes) act->open_release_notes(act->ctx);
        }
    }
    cui_box_end(ui);
    cui_box_end(ui);
}

static void render_battery_col(cui_ctx *ui, const char *id, int pct, bool charging,
                               wp_glyph_id_t glyph, const char *part, const char *ear,
                               const wp_ui_palette_t *pal) {
    cui_box col = {0};
    col.dir = CUI_COLUMN;
    col.align = CUI_ALIGN_CENTER;
    col.gap = 4.0f;
    cui_box_begin(ui, &col);

    int ring_pct = pct;
    if (pct >= 0) {
        float ap = cui_animate_spring(ui, cui_make_id(ui, id) ^ 0xBA01u, (float)pct, 0.45f, 0.12f);
        if (ap < 0.0f) ap = 0.0f;
        if (ap > 100.0f) ap = 100.0f;
        ring_pct = (int)roundf(ap);
    }
    ring_p_t rp = { ring_pct, charging, glyph, pal };
    (void)cui_canvas(ui, id, CUI_PX(52.0f), CUI_PX(52.0f), paint_bat_ring, &rp, sizeof(rp));

    char pbuf[16];
    if (pct >= 0) snprintf(pbuf, sizeof(pbuf), "%d%%", pct);
    else snprintf(pbuf, sizeof(pbuf), "--");
    cui_text_opts po = {0};
    po.font = CUI_FONT_MEDIUM;
    po.size = 14.0f;
    po.tabular = true;
    po.color = (pct >= 0 && pct < 20 && !charging) ? pal->danger_text : pal->text_primary;
    cui_text_ex(ui, pbuf, &po);

    cui_text_opts lo = {0};
    lo.size = 11.5f;
    lo.color = pal->text_secondary;
    cui_text_ex(ui, part, &lo);

    if (ear && *ear) {
        cui_text_opts eo = {0};
        eo.size = 10.5f;
        eo.color = pal->text_tertiary;
        cui_text_ex(ui, ear, &eo);
    }
    cui_box_end(ui);
}

static const char *ear_label(bool has, wp_ear_status_t st) {
    if (!has) return NULL;
    switch (st) {
    case WP_EAR_IN_EAR:     return "In ear";
    case WP_EAR_OUT_OF_EAR: return "Out";
    case WP_EAR_IN_CASE:    return "In case";
    default:                return NULL;
    }
}

void wp_ui_render_home(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    const wp_ui_device_view_t *d = wp_ui_cur_device(m);
    if (!d) return;

    bool is_live = dev_live(d);
    bool is_connecting = false;
    bool show_elsewhere = false;
    char sbuf[128];
    const char *skind = "disconnected";
    if (is_live) {
        if (d->model_name[0]) snprintf(sbuf, sizeof(sbuf), "Connected · %s", d->model_name);
        else snprintf(sbuf, sizeof(sbuf), "Connected");
        skind = "connected";
    } else if (d->attached && d->session_status == WP_SESSION_INITIALIZING) {
        is_connecting = true;
        snprintf(sbuf, sizeof(sbuf), "Connecting...");
        skind = "busy";
    } else if (d->idle_user_disconnected) {
        snprintf(sbuf, sizeof(sbuf), "Not connected");
        skind = "disconnected";
    } else if (d->idle_attach_gave_up) {
        snprintf(sbuf, sizeof(sbuf), "Couldn't connect");
        skind = "disconnected";
    } else if (d->link_up) {
        is_connecting = true;
        snprintf(sbuf, sizeof(sbuf), d->retrying ? "Reconnecting..." : "Connecting...");
        skind = "busy";
    } else if (d->nearby) {
        show_elsewhere = true;
        snprintf(sbuf, sizeof(sbuf), "Connected to another device");
        skind = "nearby";
    } else {
        snprintf(sbuf, sizeof(sbuf), "Not connected");
        skind = "disconnected";
    }

    render_update_banner(ui, m, act);

    /* ---- Hero card ---- */
    cui_box hero = {0};
    hero.dir = CUI_COLUMN;
    hero.width = CUI_FILL;
    hero.bg = pal->surface_card;
    hero.radius = 12.0f;
    hero.pad_left = 16.0f;
    hero.pad_right = 16.0f;
    hero.pad_top = 20.0f;
    hero.pad_bottom = 16.0f;
    hero.gap = 12.0f;
    hero.align = CUI_ALIGN_CENTER;
    if (!pal->dark) {
        hero.border = 1.0f;
        hero.border_color = CUI_RGBA(0x00000008);
    }
    cui_box_begin(ui, &hero);

    art_p_t ap = { d->art, d->asset_id[0] ? cui_frame_strdup(ui, d->asset_id) : NULL, pal };
    (void)cui_canvas(ui, "hero_art", CUI_PX(240.0f), CUI_PX(132.0f), paint_hero_art, &ap, sizeof(ap));

    /* Device title + switcher trigger + status pill. */
    cui_box id_box = {0};
    id_box.dir = CUI_COLUMN;
    id_box.width = CUI_FILL;
    id_box.align = CUI_ALIGN_CENTER;
    id_box.gap = 2.0f;
    cui_box_begin(ui, &id_box);

    bool multi = (m->device_count > 1);
    sw_btn_p_t tp = { cui_frame_strdup(ui, d->name), multi, pal };
    cui_canvas_result sw_res = cui_canvas(ui, "dev_switch", CUI_FILL, CUI_PX(30.0f),
                                          paint_device_title, &tp, sizeof(tp));
    if (multi && sw_res.hovered) cui_set_cursor(ui, CUI_CURSOR_HAND);
    if (multi && sw_res.clicked) m->device_menu_open = !m->device_menu_open;

    if (multi && m->device_menu_open) {
        cui_box menu = {0};
        menu.dir = CUI_COLUMN;
        menu.width = CUI_FILL;
        menu.bg = pal->surface_flyout;
        menu.border = 1.0f;
        menu.border_color = pal->border_subtle;
        menu.radius = 10.0f;
        menu.pad_top = 4.0f;
        menu.pad_bottom = 4.0f;
        cui_box_begin(ui, &menu);

        for (int i = 0; i < m->device_count; i++) {
            char mid[32];
            snprintf(mid, sizeof(mid), "dev_m_%d", i);
            menu_row_p_t mp = { cui_frame_strdup(ui, m->devices[i].name), i == m->selected_idx, false, pal };
            cui_canvas_result mr = cui_canvas(ui, mid, CUI_FILL, CUI_PX(34.0f),
                                              paint_menu_row, &mp, sizeof(mp));
            if (mr.hovered) cui_set_cursor(ui, CUI_CURSOR_HAND);
            if (mr.clicked) {
                m->device_menu_open = false;
                if (act && act->select_device) act->select_device(act->ctx, m->devices[i].address);
            }
        }
        wp_ui_row_sep(ui, pal);
        menu_row_p_t pp = { "Pair new AirPods...", false, true, pal };
        cui_canvas_result pr = cui_canvas(ui, "dev_m_pair", CUI_FILL, CUI_PX(34.0f),
                                          paint_menu_row, &pp, sizeof(pp));
        if (pr.hovered) cui_set_cursor(ui, CUI_CURSOR_HAND);
        if (pr.clicked) {
            m->device_menu_open = false;
            if (act && act->navigate) act->navigate(act->ctx, WP_PAGE_PAIR);
        }
        cui_box_end(ui);
    }

    /* Status pill. */
    wp_ui_status_pill(ui, sbuf, skind, pal);
    cui_box_end(ui);

    /* Battery rings (when connected or data reported). */
    bool has_any_bat = (d->bat_left >= 0 || d->bat_right >= 0 || d->bat_case >= 0 || d->bat_headphone >= 0);
    if (is_live || has_any_bat) {
        cui_box bats = {0};
        bats.dir = CUI_ROW;
        bats.width = CUI_FILL;
        bats.justify = CUI_JUSTIFY_CENTER;
        bats.align = CUI_ALIGN_START;
        bats.gap = 24.0f;
        bats.pad_top = 6.0f;
        bats.pad_bottom = 2.0f;
        cui_box_begin(ui, &bats);
        if (d->single_battery) {
            render_battery_col(ui, "bat_max", d->bat_headphone, d->chg_headphone,
                               WP_GLYPH_MAX, "Battery",
                               ear_label(d->has_left_ear, d->left_ear), pal);
        } else {
            render_battery_col(ui, "bat_l", d->bat_left, d->chg_left,
                               WP_GLYPH_BUD_LEFT, "Left",
                               ear_label(d->has_left_ear, d->left_ear), pal);
            render_battery_col(ui, "bat_r", d->bat_right, d->chg_right,
                               WP_GLYPH_BUD_RIGHT, "Right",
                               ear_label(d->has_right_ear, d->right_ear), pal);
            if (d->bat_case >= 0) {
                wp_glyph_id_t cg = (d->art == WP_ART_PRO || d->art == WP_ART_AIRPODS4)
                    ? WP_GLYPH_CASE_PRO : WP_GLYPH_CASE;
                render_battery_col(ui, "bat_c", d->bat_case, d->chg_case,
                                   cg, "Case", NULL, pal);
            }
        }
        cui_box_end(ui);
    }

    /* Hints when not connected. */
    if (!is_live && !is_connecting) {
        const char *hint = show_elsewhere
            ? "Connecting here takes them over from the other device."
            : (d->single_battery
                ? "Take your AirPods Max out of the Smart Case to wake them."
                : "Open the case near your PC, or put your AirPods in your ears.");
        cui_text_opts ho = {0};
        ho.size = 12.0f;
        ho.color = pal->text_secondary;
        ho.align = CUI_TEXT_CENTER;
        ho.width = CUI_FILL;
        cui_text_ex(ui, hint, &ho);
        if (!d->has_keys) {
            cui_text_opts ko = {0};
            ko.size = 12.0f;
            ko.color = pal->text_tertiary;
            ko.align = CUI_TEXT_CENTER;
            ko.width = CUI_FILL;
            cui_text_ex(ui, "Connect once to enable nearby detection.", &ko);
        }
    }

    /* Primary connection action button. */
    const char *btn_lbl = is_connecting ? "Cancel"
                        : is_live       ? "Disconnect"
                        : d->idle_attach_gave_up ? "Reconnect"
                        : "Connect";
    wp_btn_style_t bst = (is_live || is_connecting) ? WP_BTN_SECONDARY : WP_BTN_PRIMARY;
    if (wp_ui_btn(ui, "hero_btn", btn_lbl, bst, WP_ICO_NONE, false, false, false, false, pal)) {
        if (is_live || is_connecting) {
            if (act && act->disconnect_device) act->disconnect_device(act->ctx);
        } else {
            if (act && act->connect_device) act->connect_device(act->ctx, d->address);
        }
    }
    cui_box_end(ui);

    /* ---- Noise control ---- */
    if (is_live && dev_has_cap(d, WP_CAP_LISTENING_MODE)) {
        cui_box grp = {0};
        grp.dir = CUI_COLUMN;
        grp.width = CUI_FILL;
        grp.gap = 8.0f;
        cui_box_begin(ui, &grp);

        wp_ui_group_title(ui, "Noise control", false, pal);

        bool can_off = dev_has_cap(d, WP_CAP_ALLOW_OFF) ? d->allow_off : true;
        bool has_adaptive = dev_has_cap(d, WP_CAP_ADAPTIVE);
        bool one_bud = d->one_bud_anc;
        bool in_ear_any = !dev_has_cap(d, WP_CAP_EAR_DETECTION) || !d->ear_detection || dev_any_in_ear(d);
        bool in_ear_both = !dev_has_cap(d, WP_CAP_EAR_DETECTION) || !d->ear_detection || one_bud || dev_both_in_ear(d);
        bool locked = !in_ear_any;

        wp_seg_item_t items[4] = {
            { "Off",                WP_ICO_NC_OFF,          can_off,      false },
            { "Transparency",       WP_ICO_NC_TRANSPARENCY, true,         false },
            { "Adaptive",           WP_ICO_NC_ADAPTIVE,     has_adaptive, false },
            { "Noise Cancellation", WP_ICO_NC_ANC,          true,         !in_ear_both }
        };
        int cur_sel = 0;
        switch (d->listening_mode) {
        case WP_LM_OFF:          cur_sel = 0; break;
        case WP_LM_TRANSPARENCY: cur_sel = 1; break;
        case WP_LM_ADAPTIVE:     cur_sel = 2; break;
        case WP_LM_NC:           cur_sel = 3; break;
        default:                 cur_sel = -1; break;
        }
        cui_box nc_card = {0};
        nc_card.dir = CUI_COLUMN;
        nc_card.width = CUI_FILL;
        nc_card.bg = pal->surface_card;
        nc_card.radius = 12.0f;
        nc_card.pad_left = 8.0f;
        nc_card.pad_right = 8.0f;
        nc_card.pad_top = 12.0f;
        nc_card.pad_bottom = 12.0f;
        nc_card.gap = 8.0f;
        if (!pal->dark) {
            nc_card.border = 1.0f;
            nc_card.border_color = CUI_RGBA(0x00000008);
        }
        cui_box_begin(ui, &nc_card);

        int picked = wp_ui_segmented(ui, "nc_seg", items, 4, cur_sel, true, locked, pal);
        if (picked >= 0 && act && act->set_listening_mode) {
            static const wp_listening_mode_t map[4] = {
                WP_LM_OFF, WP_LM_TRANSPARENCY, WP_LM_ADAPTIVE, WP_LM_NC
            };
            act->set_listening_mode(act->ctx, map[picked]);
        }

        if (!in_ear_any) {
            wp_ui_note(ui, "Put an AirPod in your ear to change noise control.", false, pal);
        } else if (!in_ear_both) {
            wp_ui_note(ui, "Noise Cancellation needs both AirPods in, or turn on \"Noise cancellation with one AirPod\".", false, pal);
        }
        cui_box_end(ui);
        cui_box_end(ui);
    }

    /* ---- Microphone ---- */
    if (d->stereo_mic || d->host.hd_voice) {
        cui_box grp = {0};
        grp.dir = CUI_COLUMN;
        grp.width = CUI_FILL;
        grp.gap = 8.0f;
        cui_box_begin(ui, &grp);

        wp_ui_group_title(ui, "Microphone", false, pal);

        cui_box card = {0};
        card.dir = CUI_COLUMN;
        card.width = CUI_FILL;
        card.bg = pal->surface_card;
        card.radius = 12.0f;
        card.pad_left = 16.0f;
        card.pad_right = 16.0f;
        card.pad_top = 14.0f;
        card.pad_bottom = 14.0f;
        card.gap = 10.0f;
        if (!pal->dark) {
            card.border = 1.0f;
            card.border_color = CUI_RGBA(0x00000008);
        }
        cui_box_begin(ui, &card);

        const char *chip_txt = "Not active";
        const char *chip_st = "idle";
        char mdesc[256];
        if (!d->stereo_mic && !d->hd_voice_on) {
            chip_txt = "Unsupported";
            chip_st = "idle";
            snprintf(mdesc, sizeof(mdesc),
                     "%s can't send the microphone in stereo. Apps can use it in Hands-Free mode, and the sound turns mono while they do.",
                     d->name);
        } else {
            switch (m->mic_status) {
            case WP_MIC_STARTING:
                chip_txt = "Starting...";
                chip_st = "starting";
                snprintf(mdesc, sizeof(mdesc), "Getting the microphone ready...");
                break;
            case WP_MIC_LIVE:
                chip_txt = "Live";
                chip_st = "live";
                snprintf(mdesc, sizeof(mdesc), "An app is using your AirPods microphone.");
                break;
            case WP_MIC_PROBLEM:
                chip_txt = "Problem";
                chip_st = "problem";
                snprintf(mdesc, sizeof(mdesc), "The microphone isn't coming through. Try reconnecting your AirPods.");
                break;
            default:
                chip_txt = "Not active";
                chip_st = "idle";
                snprintf(mdesc, sizeof(mdesc),
                         "Apps can use your AirPods as the microphone \"Headset (%s, %s)\".",
                         d->stereo_mic ? "A2DP" : "HD", d->name);
                break;
            }
        }
        wp_ui_mic_chip(ui, chip_txt, chip_st, pal);

        cui_text_opts mo = {0};
        mo.size = 12.0f;
        mo.color = pal->text_secondary;
        mo.width = CUI_FILL;
        cui_text_ex(ui, mdesc, &mo);

        bool modes_ok = (d->stereo_mic && d->host.disable_hands_free) || d->host.hd_voice;
        if (modes_ok) {
            wp_mic_mode_t eff = wp_ui_effective_mic_mode(m, d->host.mic_mode);
            wp_seg_item_t mitems[3] = {
                { "Standard",        WP_ICO_NONE, (m->mic_cfg.mode_mask & 1u) != 0, false },
                { "Voice Isolation", WP_ICO_NONE, (m->mic_cfg.mode_mask & 2u) != 0, false },
                { "Wide Spectrum",   WP_ICO_NONE, (m->mic_cfg.mode_mask & 4u) != 0, false }
            };
            int mp = wp_ui_segmented(ui, "mic_seg", mitems, 3, (int)eff, false, false, pal);
            if (mp >= 0 && act && act->set_mic_mode) {
                act->set_mic_mode(act->ctx, (wp_mic_mode_t)mp);
            }
            if (wp_ui_nav_row(ui, "mic_enh_nav", WP_ICO_TONE, "Voice enhancement",
                              wp_ui_enh_label(m->mic_cfg.enhancement), NULL, false,
                              m->mic_loading_enh[0] != '\0', pal)) {
                if (act && act->navigate) act->navigate(act->ctx, WP_PAGE_ENHANCEMENT);
            }
            wp_ui_note(ui, "Not Apple's processing: XPods runs public models locally under these names. Pick them in Windows settings > Mic modes.", false, pal);
        }

        if (is_live && dev_has_cap(d, WP_CAP_MIC_SIDE)) {
            cui_text_opts so = {0};
            so.font = CUI_FONT_MEDIUM;
            so.size = 13.0f;
            so.color = pal->text_primary;
            cui_text_ex(ui, "Microphone side", &so);

            wp_seg_item_t sitems[3] = {
                { "Automatic",    WP_ICO_NONE, true, false },
                { "Always Left",  WP_ICO_NONE, true, false },
                { "Always Right", WP_ICO_NONE, true, false }
            };
            int ssel = (d->mic_side == WP_MIC_LEFT) ? 1 : (d->mic_side == WP_MIC_RIGHT) ? 2 : 0;
            int sp = wp_ui_segmented(ui, "mic_side_seg", sitems, 3, ssel, false, false, pal);
            if (sp >= 0 && act && act->set_mic_side) {
                static const wp_mic_side_t smap[3] = { WP_MIC_AUTOMATIC, WP_MIC_LEFT, WP_MIC_RIGHT };
                act->set_mic_side(act->ctx, smap[sp]);
            }
        }
        cui_box_end(ui);
        cui_box_end(ui);
    }

    /* ---- Features ---- */
    if (is_live) {
        bool any_feat = dev_has_cap(d, WP_CAP_EAR_DETECTION | WP_CAP_CONVERSATION_AWARENESS |
                                       WP_CAP_ONE_BUD_ANC | WP_CAP_PERSONALIZED_VOLUME |
                                       WP_CAP_ALLOW_OFF | WP_CAP_HEART_RATE |
                                       WP_CAP_HEARING_AID | WP_CAP_MEDIA_ASSIST);
        if (any_feat) {
            cui_box grp = {0};
            grp.dir = CUI_COLUMN;
            grp.width = CUI_FILL;
            grp.gap = 8.0f;
            cui_box_begin(ui, &grp);

            wp_ui_group_title(ui, "Features", false, pal);
            wp_ui_list_begin(ui, pal);
            bool need_sep = false;

            if (dev_has_cap(d, WP_CAP_EAR_DETECTION)) {
                const char *desc = d->single_battery
                    ? "Pauses audio when you take them off."
                    : "Pauses audio when you take an AirPod out.";
                if (wp_ui_switch_row(ui, "feat_ear", "Ear detection", desc,
                                     d->ear_detection, false, false, pal)) {
                    if (act && act->set_ear_detection) act->set_ear_detection(act->ctx, !d->ear_detection);
                }
                need_sep = true;
            }
            if (dev_has_cap(d, WP_CAP_CONVERSATION_AWARENESS)) {
                if (need_sep) wp_ui_row_sep(ui, pal);
                if (wp_ui_switch_row(ui, "feat_conv", "Conversation awareness",
                                     "Lowers media and brings voices forward when you speak.",
                                     d->conversation_awareness, false, false, pal)) {
                    if (act && act->set_conversation_awareness)
                        act->set_conversation_awareness(act->ctx, !d->conversation_awareness);
                }
                if (d->conversation_awareness) {
                    int duck = d->host.duck_percent;
                    bool committed = false;
                    if (wp_ui_slider_row(ui, "feat_duck", "Lower media to",
                                         "How low media goes while you're talking.",
                                         WP_ICO_NONE, &duck, WP_MIN_DUCK_PERCENT, WP_MAX_DUCK_PERCENT,
                                         5, true, false, false, &committed, pal)) {
                        if (act && act->set_duck_percent) act->set_duck_percent(act->ctx, duck, committed);
                    }
                }
                need_sep = true;
            }
            if (dev_has_cap(d, WP_CAP_ONE_BUD_ANC)) {
                if (need_sep) wp_ui_row_sep(ui, pal);
                if (wp_ui_switch_row(ui, "feat_onebud", "Noise cancellation with one AirPod",
                                     "Keeps Noise Cancellation on with a single AirPod in.",
                                     d->one_bud_anc, false, false, pal)) {
                    if (act && act->set_one_bud_anc) act->set_one_bud_anc(act->ctx, !d->one_bud_anc);
                }
                need_sep = true;
            }
            if (dev_has_cap(d, WP_CAP_PERSONALIZED_VOLUME)) {
                if (need_sep) wp_ui_row_sep(ui, pal);
                if (wp_ui_switch_row(ui, "feat_pvol", "Personalized Volume",
                                     "Adjusts media volume to your surroundings.",
                                     d->personalized_volume, false, false, pal)) {
                    if (act && act->set_personalized_volume)
                        act->set_personalized_volume(act->ctx, !d->personalized_volume);
                }
                need_sep = true;
            }
            if (dev_has_cap(d, WP_CAP_ALLOW_OFF)) {
                if (need_sep) wp_ui_row_sep(ui, pal);
                const char *desc = d->single_battery
                    ? "Adds Off to the modes you cycle through with the noise control button."
                    : "Adds Off to the modes you cycle through by pressing the stem.";
                if (wp_ui_switch_row(ui, "feat_allowoff", "Allow \"Off\" in listening modes",
                                     desc, d->allow_off, false, false, pal)) {
                    if (act && act->set_allow_off) act->set_allow_off(act->ctx, !d->allow_off);
                }
                need_sep = true;
            }
            if (dev_has_cap(d, WP_CAP_HEART_RATE) && d->heart_rate_supported) {
                if (need_sep) wp_ui_row_sep(ui, pal);
                bool hr_on = (d->heart_rate_status != WP_HR_OFF);
                if (wp_ui_switch_row(ui, "feat_hr", "Heart rate",
                                     "Reads your pulse from the sensors in your AirPods.",
                                     hr_on, false, d->heart_rate_status == WP_HR_STARTING, pal)) {
                    if (act && act->set_heart_rate) act->set_heart_rate(act->ctx, !hr_on);
                }
                if (hr_on) {
                    cui_box hr_box = {0};
                    hr_box.dir = CUI_COLUMN;
                    hr_box.width = CUI_FILL;
                    hr_box.pad_left = 16.0f;
                    hr_box.pad_right = 16.0f;
                    hr_box.pad_bottom = 12.0f;
                    hr_box.gap = 6.0f;
                    cui_box_begin(ui, &hr_box);

                    char htxt[48];
                    bool has_bpm = d->has_heart_rate_bpm && d->heart_rate_status == WP_HR_STREAMING;
                    if (has_bpm) snprintf(htxt, sizeof(htxt), "%u BPM", (unsigned)d->heart_rate_bpm);
                    else snprintf(htxt, sizeof(htxt), "Waiting for a reading...");
                    hr_pill_p_t hp = { cui_frame_strdup(ui, htxt), has_bpm, pal };
                    cui_text_metrics hm = cui_measure_text(ui, CUI_FONT_MEDIUM, 12.0f, htxt, -1);
                    (void)cui_canvas(ui, "hr_pill", CUI_PX(hm.width + 38.0f), CUI_PX(24.0f),
                                     paint_hr_pill, &hp, sizeof(hp));

                    wp_ui_note(ui, "AirPods aren't a medical device. Don't use these readings to diagnose or treat any condition.", false, pal);
                    cui_box_end(ui);
                }
                need_sep = true;
            }
            if (dev_has_cap(d, WP_CAP_HEARING_AID) || dev_has_cap(d, WP_CAP_MEDIA_ASSIST)) {
                if (need_sep) wp_ui_row_sep(ui, pal);
                const char *hval = "Off";
                bool aid = d->hearing_aid_enabled;
                bool assist = d->media_assist_media || d->media_assist_calls;
                if (aid && assist) hval = "Hearing Aid and Media Assist on";
                else if (aid) hval = "Hearing Aid on";
                else if (assist) hval = "Media Assist on";
                if (wp_ui_nav_row(ui, "feat_hearing", WP_ICO_EAR, "Hearing Assistance",
                                  "Hearing Aid and Media Assist", hval, false, false, pal)) {
                    if (act && act->navigate) act->navigate(act->ctx, WP_PAGE_HEARING);
                }
            }
            wp_ui_list_end(ui);
            cui_box_end(ui);
        }
    }

    /* ---- More ---- */
    cui_box more = {0};
    more.dir = CUI_COLUMN;
    more.width = CUI_FILL;
    more.gap = 8.0f;
    cui_box_begin(ui, &more);

    wp_ui_group_title(ui, "More", false, pal);
    wp_ui_list_begin(ui, pal);
    if (is_live) {
        if (wp_ui_nav_row(ui, "more_ctrl", WP_ICO_PRESS, "Controls",
                          "Noise modes, press speed, tone volume", NULL, false, false, pal)) {
            if (act && act->navigate) act->navigate(act->ctx, WP_PAGE_CONTROLS);
        }
        wp_ui_row_sep(ui, pal);
    }
    if (wp_ui_nav_row(ui, "more_win", WP_ICO_PC, "Windows settings",
                      "Hands-Free, mic modes, mixer, hotkeys", NULL, false, false, pal)) {
        if (act && act->navigate) act->navigate(act->ctx, WP_PAGE_WINDOWS);
    }
    wp_ui_list_end(ui);
    cui_box_end(ui);

    /* ---- Footer ---- */
    cui_box foot = {0};
    foot.dir = CUI_COLUMN;
    foot.width = CUI_FILL;
    foot.align = CUI_ALIGN_CENTER;
    foot.gap = 6.0f;
    foot.pad_top = 6.0f;
    foot.pad_bottom = 4.0f;
    cui_box_begin(ui, &foot);

    cui_box sup_row = {0};
    sup_row.dir = CUI_ROW;
    sup_row.gap = 6.0f;
    sup_row.align = CUI_ALIGN_CENTER;
    cui_box_begin(ui, &sup_row);
    cui_text_opts sto = {0};
    sto.size = 12.0f;
    sto.color = pal->text_secondary;
    cui_text_ex(ui, "Like XPods?", &sto);
    if (wp_ui_link(ui, "foot_support", "Support it", pal)) {
        if (act && act->open_support) act->open_support(act->ctx);
    }
    cui_box_end(ui);

    cui_box leg_row = {0};
    leg_row.dir = CUI_ROW;
    leg_row.gap = 6.0f;
    leg_row.align = CUI_ALIGN_CENTER;
    cui_box_begin(ui, &leg_row);
    cui_text_opts lto = {0};
    lto.size = 11.0f;
    lto.color = pal->text_tertiary;
    cui_text_ex(ui, "Not affiliated with Apple. AirPods is a trademark of Apple Inc.", &lto);
    if (wp_ui_link(ui, "foot_legal", "Legal", pal)) {
        if (act && act->navigate) act->navigate(act->ctx, WP_PAGE_LEGAL);
    }
    cui_box_end(ui);

    cui_box_end(ui);
}

/* ---- Main window entrypoint ---- */

void wp_ui_render_main(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;

    if (cui_key_pressed(ui, CUI_KEY_ESCAPE)) {
        if (m->device_menu_open) {
            m->device_menu_open = false;
        } else if (m->restart_confirm) {
            m->restart_confirm = false;
        } else if (m->hk_recording_idx >= 0) {
            if (act && act->hotkey_cancel_record) act->hotkey_cancel_record(act->ctx);
        } else if (m->page != WP_PAGE_HOME && m->page != WP_PAGE_FIRST_RUN &&
                   m->page != WP_PAGE_EMPTY && m->page != WP_PAGE_RESTART_NEEDED &&
                   m->page != WP_PAGE_UNSUPPORTED) {
            if (act && act->back) act->back(act->ctx);
        }
    }

    cui_box root = {0};
    root.dir = CUI_COLUMN;
    root.width = CUI_FILL;
    root.height = CUI_FILL;
    root.bg = pal->bg_window;
    cui_box_begin(ui, &root);

    int tb = wp_ui_titlebar(ui, wp_ui_page_title(m->page), pal);
    if ((tb & WP_TB_BACK) && act && act->back) act->back(act->ctx);
    if ((tb & WP_TB_MIN) && act && act->win_minimize) act->win_minimize(act->ctx);
    if ((tb & WP_TB_CLOSE) && act && act->win_close) act->win_close(act->ctx);
    if ((tb & WP_TB_DRAG) && act && act->win_drag) act->win_drag(act->ctx);

    cui_scroll_opts sc = {0};
    sc.id = "main_scroll";
    sc.width = CUI_FILL;
    sc.height = CUI_FILL;
    sc.pad = 0.0f;
    sc.gap = 0.0f;
    cui_scroll_begin(ui, &sc);

    typedef struct page_anim_state {
        wp_ui_page_t last_page;
        bool init;
        uint32_t gen;
    } page_anim_state_t;
    page_anim_state_t *past = (page_anim_state_t *)cui_state(ui, cui_make_id(ui, "main_page_anim"),
                                                             sizeof(page_anim_state_t));
    bool just_switched = false;
    if (!past->init) {
        past->init = true;
        past->last_page = m->page;
        past->gen = 1u;
    } else if (past->last_page != m->page) {
        past->last_page = m->page;
        past->gen++;
        just_switched = true;
        cui_scroll_to(ui, "main_scroll", 0.0f);
    }
    cui_id pid = cui_make_id(ui, "main_page_anim") ^ (past->gen * 0x9E3779B9u);
    float page_off = 0.0f;
    if (just_switched) {
        page_off = cui_animate_spring(ui, pid, 1.0f, 0.26f, 0.10f);
        cui_request_redraw(ui);
    } else {
        page_off = cui_animate_spring(ui, pid, 0.0f, 0.26f, 0.10f);
    }
    if (page_off < 0.0f) page_off = 0.0f;

    cui_box body = {0};
    body.dir = CUI_COLUMN;
    body.width = CUI_FILL;
    body.pad_top = 4.0f + 10.0f * page_off;
    body.pad_left = 16.0f;
    body.pad_right = 16.0f;
    body.pad_bottom = 16.0f;
    body.gap = 16.0f;
    cui_box_begin(ui, &body);

    if (m->page == WP_PAGE_HOME) {
        wp_ui_render_home(ui, m, act);
    } else {
        wp_ui_render_subpage(ui, m, act);
    }

    cui_box_end(ui);
    cui_scroll_end(ui);
    render_toast(ui, m, act);
    cui_box_end(ui);
}
