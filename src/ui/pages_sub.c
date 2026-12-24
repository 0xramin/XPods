#include "ui/ui_state.h"
#include "ui/widgets.h"
#include "audio/mic_catalog.h"
#include <stdio.h>
#include <string.h>

static bool any_device_has_cap(const wp_ui_model_t *m, uint32_t cap) {
    for (int i = 0; i < m->device_count; i++) {
        if ((m->devices[i].capabilities & cap) != 0) return true;
    }
    return false;
}

static bool dev_has_cap(const wp_ui_device_view_t *d, uint32_t cap) {
    return d && ((d->capabilities & cap) != 0);
}

static bool dev_live(const wp_ui_device_view_t *d) {
    return d && d->attached && d->session_status == WP_SESSION_READY;
}

/* ---- Local painters ---- */

typedef struct art_sub_p {
    wp_art_id_t art;
    const wp_ui_palette_t *pal;
} art_sub_p_t;

static void paint_sub_art(cui_ctx *ui, cui_rect r, void *user) {
    const art_sub_p_t *p = (const art_sub_p_t *)user;
    wp_draw_art(ui, p->art, r, p->pal);
}

typedef struct icon_badge_p {
    wp_icon_id_t icon;
    cui_color bg;
    cui_color fg;
} icon_badge_p_t;

static void paint_icon_badge(cui_ctx *ui, cui_rect r, void *user) {
    const icon_badge_p_t *p = (const icon_badge_p_t *)user;
    cui_draw_rect(ui, r, CUI_CORNERS(r.w * 0.5f), p->bg);
    float s = r.w * 0.5f;
    wp_draw_icon(ui, p->icon, (cui_rect){ r.x + (r.w - s) * 0.5f, r.y + (r.h - s) * 0.5f, s, s }, p->fg);
}

typedef struct num_badge_p {
    const char *num;
    const wp_ui_palette_t *pal;
} num_badge_p_t;

static void paint_num_badge(cui_ctx *ui, cui_rect r, void *user) {
    const num_badge_p_t *p = (const num_badge_p_t *)user;
    cui_draw_rect(ui, r, CUI_CORNERS(r.w * 0.5f), p->pal->accent);
    cui_text_metrics tm = cui_measure_text(ui, CUI_FONT_MEDIUM, 12.0f, p->num, -1);
    cui_draw_text(ui, CUI_FONT_MEDIUM, 12.0f,
                  (cui_vec2){ r.x + (r.w - tm.width) * 0.5f, wp_ui_text_center_y(r, tm, 12.0f) },
                  p->pal->on_accent, p->num, -1);
}

typedef struct keycap_field_p {
    bool recording;
    bool has_sc;
    int vk;
    int mods;
    uint32_t mapped_char;
    const wp_ui_palette_t *pal;
} keycap_field_p_t;

static float measure_keycap(cui_ctx *ui, const wp_keycap_t *kc) {
    if (kc->icon != WP_ICO_NONE && !kc->text[0]) return 26.0f;
    cui_text_metrics m = cui_measure_text(ui, CUI_FONT_MEDIUM, 11.5f, kc->text, -1);
    float w = m.width + 12.0f;
    if (kc->icon != WP_ICO_NONE) w += 14.0f;
    return (w < 24.0f) ? 24.0f : w;
}

static void draw_keycap(cui_ctx *ui, float x, float y, float h, const wp_keycap_t *kc,
                        const wp_ui_palette_t *pal) {
    float w = measure_keycap(ui, kc);
    cui_draw_rect_border(ui, (cui_rect){ x, y, w, h }, CUI_CORNERS(5.0f),
                         pal->fill_control, pal->border_subtle, 1.0f);
    float cx = x + 6.0f;
    if (kc->icon != WP_ICO_NONE) {
        wp_draw_icon(ui, kc->icon, (cui_rect){ cx, y + (h - 11.0f) * 0.5f, 11.0f, 11.0f },
                     pal->text_primary);
        cx += 13.0f;
    }
    if (kc->text[0]) {
        cui_text_metrics m = cui_measure_text(ui, CUI_FONT_MEDIUM, 11.5f, kc->text, -1);
        float tx = (kc->icon != WP_ICO_NONE) ? cx : x + (w - m.width) * 0.5f;
        cui_draw_text(ui, CUI_FONT_MEDIUM, 11.5f,
                      (cui_vec2){ tx, wp_ui_text_center_y((cui_rect){ x, y, w, h }, m, 11.5f) },
                      pal->text_primary, kc->text, -1);
    }
}

static void paint_keycap_field(cui_ctx *ui, cui_rect r, void *user) {
    const keycap_field_p_t *p = (const keycap_field_p_t *)user;
    cui_color bg = p->recording ? p->pal->surface_card : p->pal->fill_sunken;
    cui_color bd = p->recording ? p->pal->accent : p->pal->border_subtle;
    cui_draw_rect_border(ui, r, CUI_CORNERS(7.0f), bg, bd, p->recording ? 1.5f : 1.0f);

    if (p->recording && p->mods == 0) {
        const char *txt = "Press keys...";
        cui_text_metrics m = cui_measure_text(ui, CUI_FONT_BODY, 12.0f, txt, -1);
        cui_draw_text(ui, CUI_FONT_BODY, 12.0f,
                      (cui_vec2){ r.x + (r.w - m.width) * 0.5f, wp_ui_text_center_y(r, m, 12.0f) },
                      p->pal->accent_text, txt, -1);
        return;
    }
    if (!p->recording && !p->has_sc) {
        const char *txt = "Add";
        cui_text_metrics m = cui_measure_text(ui, CUI_FONT_BODY, 12.0f, txt, -1);
        cui_draw_text(ui, CUI_FONT_BODY, 12.0f,
                      (cui_vec2){ r.x + (r.w - m.width) * 0.5f, wp_ui_text_center_y(r, m, 12.0f) },
                      p->pal->text_secondary, txt, -1);
        return;
    }
    wp_keycap_t caps[5];
    int n = wp_keycap_mods(p->mods, caps);
    if (!p->recording && p->has_sc) {
        wp_keycap_t vk_cap;
        if (wp_keycap_vk(p->vk, p->mapped_char, &vk_cap) && n < 5) {
            caps[n++] = vk_cap;
        }
    }
    float total_w = 0.0f;
    for (int i = 0; i < n; i++) {
        total_w += measure_keycap(ui, &caps[i]);
        if (i + 1 < n) total_w += 3.0f;
    }
    float x = r.x + (r.w - total_w) * 0.5f;
    float y = r.y + (r.h - 22.0f) * 0.5f;
    for (int i = 0; i < n; i++) {
        draw_keycap(ui, x, y, 22.0f, &caps[i], p->pal);
        x += measure_keycap(ui, &caps[i]) + 3.0f;
    }
}

typedef struct legal_sec {
    const char *title;
    const char *body;
} legal_sec_t;

static void render_legal_section(cui_ctx *ui, const char *title, const char *body,
                                 const wp_ui_palette_t *pal) {
    cui_box grp = {0};
    grp.dir = CUI_COLUMN;
    grp.width = CUI_FILL;
    grp.gap = 6.0f;
    cui_box_begin(ui, &grp);

    wp_ui_group_title(ui, title, false, pal);
    cui_box card = {0};
    card.dir = CUI_COLUMN;
    card.width = CUI_FILL;
    card.bg = pal->surface_card;
    card.radius = 12.0f;
    card.pad_left = 16.0f; card.pad_right = 16.0f;
    card.pad_top = 12.0f; card.pad_bottom = 12.0f;
    if (!pal->dark) {
        card.border = 1.0f;
        card.border_color = CUI_RGBA(0x0000000d);
    }
    cui_box_begin(ui, &card);

    cui_text_opts to = {0};
    to.size = 13.0f;
    to.color = pal->text_secondary;
    to.width = CUI_FILL;
    cui_text_ex(ui, body, &to);
    cui_box_end(ui);
    cui_box_end(ui);
}

/* ---- 1. Controls ---- */

static void page_controls(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    const wp_ui_device_view_t *d = wp_ui_cur_device(m);
    if (!d) return;

    if (dev_has_cap(d, WP_CAP_LISTENING_MODE)) {
        wp_ui_group_title(ui, "Press and hold cycles through", false, pal);
        wp_ui_list_begin(ui, pal);
        wp_stem_modes_t cur = d->has_stem_modes ? d->stem_modes : WP_DEFAULT_STEM_MODES;
        static const struct { wp_stem_modes_t bit; const char *lbl; uint32_t req_cap; } sm_opts[] = {
            { WP_STEM_OFF,          "Off",                WP_CAP_ALLOW_OFF },
            { WP_STEM_NC,           "Noise Cancellation", 0 },
            { WP_STEM_TRANSPARENCY, "Transparency",       0 },
            { WP_STEM_ADAPTIVE,     "Adaptive",           WP_CAP_ADAPTIVE }
        };
        int set_cnt = 0;
        for (size_t i = 0; i < WP_ARRAY_LEN(sm_opts); i++) {
            if (cur & sm_opts[i].bit) set_cnt++;
        }
        bool first = true;
        for (size_t i = 0; i < WP_ARRAY_LEN(sm_opts); i++) {
            if (sm_opts[i].req_cap && !dev_has_cap(d, sm_opts[i].req_cap)) continue;
            if (!first) wp_ui_row_sep(ui, pal);
            first = false;
            bool on = (cur & sm_opts[i].bit) != 0;
            char cid[32];
            snprintf(cid, sizeof(cid), "ctrl_stem_%u", (unsigned)sm_opts[i].bit);
            if (wp_ui_choice_row(ui, cid, sm_opts[i].lbl, NULL, NULL, on, false, false, pal)) {
                if (!on || set_cnt > 1) {
                    wp_stem_modes_t next = on ? (wp_stem_modes_t)(cur & ~sm_opts[i].bit)
                                              : (wp_stem_modes_t)(cur | sm_opts[i].bit);
                    if (act && act->set_stem_modes) act->set_stem_modes(act->ctx, next);
                }
            }
        }
        wp_ui_list_end(ui);
    }

    if (dev_has_cap(d, WP_CAP_PRESS_SPEED) || dev_has_cap(d, WP_CAP_HOLD_DURATION)) {
        wp_ui_group_title(ui, "Press the stem", false, pal);
        cui_box card = {0};
        card.dir = CUI_COLUMN;
        card.width = CUI_FILL;
        card.bg = pal->surface_card;
        card.radius = 12.0f;
        card.pad_left = 16.0f; card.pad_right = 16.0f;
        card.pad_top = 14.0f; card.pad_bottom = 14.0f;
        card.gap = 10.0f;
        if (!pal->dark) {
            card.border = 1.0f;
            card.border_color = CUI_RGBA(0x0000000d);
        }
        cui_box_begin(ui, &card);

        if (dev_has_cap(d, WP_CAP_PRESS_SPEED)) {
            cui_text_opts t1 = {0}; t1.font = CUI_FONT_MEDIUM; t1.size = 14.0f; t1.color = pal->text_primary;
            cui_text_ex(ui, "Double-press speed", &t1);
            cui_text_opts d1 = {0}; d1.size = 12.0f; d1.color = pal->text_secondary;
            cui_text_ex(ui, "How quickly you need to press twice.", &d1);
            wp_seg_item_t ps[3] = {
                { "Default", WP_ICO_NONE, true, false },
                { "Slower",  WP_ICO_NONE, true, false },
                { "Slowest", WP_ICO_NONE, true, false }
            };
            int p = wp_ui_segmented(ui, "ctrl_ps", ps, 3, (int)d->press_speed, false, false, pal);
            if (p >= 0 && act && act->set_press_speed) act->set_press_speed(act->ctx, (wp_press_speed_t)p);
        }
        if (dev_has_cap(d, WP_CAP_HOLD_DURATION)) {
            cui_text_opts t2 = {0}; t2.font = CUI_FONT_MEDIUM; t2.size = 14.0f; t2.color = pal->text_primary;
            cui_text_ex(ui, "Press-and-hold duration", &t2);
            cui_text_opts d2 = {0}; d2.size = 12.0f; d2.color = pal->text_secondary;
            cui_text_ex(ui, "How long to hold before noise control changes.", &d2);
            wp_seg_item_t hd[3] = {
                { "Default",  WP_ICO_NONE, true, false },
                { "Shorter",  WP_ICO_NONE, true, false },
                { "Shortest", WP_ICO_NONE, true, false }
            };
            int h = wp_ui_segmented(ui, "ctrl_hd", hd, 3, (int)d->hold_duration, false, false, pal);
            if (h >= 0 && act && act->set_hold_duration) act->set_hold_duration(act->ctx, (wp_hold_duration_t)h);
        }
        cui_box_end(ui);
    }

    if (dev_has_cap(d, WP_CAP_TONE_VOLUME)) {
        wp_ui_group_title(ui, "Sounds", false, pal);
        wp_ui_list_begin(ui, pal);
        int tv = (int)d->tone_volume;
        bool committed = false;
        if (wp_ui_slider_row(ui, "ctrl_tone", "Tone volume",
                             "The chimes your AirPods play, like the connect sound.",
                             WP_ICO_TONE, &tv, 0, 100, 1, true, false, false, &committed, pal)) {
            if (act && act->set_tone_volume) act->set_tone_volume(act->ctx, (uint8_t)tv, committed);
        }
        wp_ui_list_end(ui);
    }
}

/* ---- 2. Hearing Assistance ---- */

static void page_hearing(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    const wp_ui_device_view_t *d = wp_ui_cur_device(m);
    if (!d) return;

    bool enrolled = !d->has_hearing_aid_enrolled || d->hearing_aid_enrolled;
    if (!enrolled) {
        wp_ui_note(ui, "Hearing Aid and Media Assist stay off until you set up hearing on your iPhone or iPad.", false, pal);
    }

    if (dev_has_cap(d, WP_CAP_HEARING_AID)) {
        wp_ui_list_begin(ui, pal);
        if (wp_ui_switch_row(ui, "hear_aid", "Hearing Aid",
                             "Uses the hearing settings from your iPhone or iPad.",
                             d->hearing_aid_enabled, !enrolled, false, pal)) {
            if (act && act->set_hearing_aid) act->set_hearing_aid(act->ctx, !d->hearing_aid_enabled);
        }
        wp_ui_list_end(ui);
    }

    if (dev_has_cap(d, WP_CAP_MEDIA_ASSIST)) {
        wp_ui_group_title(ui, "Media Assist", false, pal);
        wp_ui_list_begin(ui, pal);
        if (wp_ui_switch_row(ui, "hear_music", "Music and Video", NULL,
                             d->media_assist_media, !enrolled, false, pal)) {
            if (act && act->set_media_assist_media)
                act->set_media_assist_media(act->ctx, !d->media_assist_media);
        }
        wp_ui_row_sep(ui, pal);
        if (wp_ui_switch_row(ui, "hear_calls", "Calls",
                             "Only for calls that use Hands-Free mode.",
                             d->media_assist_calls, !enrolled, false, pal)) {
            if (act && act->set_media_assist_calls)
                act->set_media_assist_calls(act->ctx, !d->media_assist_calls);
        }
        wp_ui_list_end(ui);
    }
}

/* ---- 3. Windows settings (English-only: Language row omitted) ---- */

static void page_windows(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    const wp_ui_device_view_t *d = wp_ui_cur_device(m);

    if (d) {
        char head[280];
        snprintf(head, sizeof(head), "For %s", d->name);
        wp_ui_group_title(ui, head, false, pal);
        wp_ui_list_begin(ui, pal);

        const char *hf_desc = d->stereo_mic
            ? "Keeps audio in stereo. The microphone comes through XPods."
            : "These AirPods can't send the microphone in stereo. With Hands-Free mode off, they have no microphone.";
        if (wp_ui_switch_row(ui, "win_hf", "Disable Hands-Free mode", hf_desc,
                             d->host.disable_hands_free, false, d->hands_free_changing, pal)) {
            if (act && act->set_hands_free_disabled)
                act->set_hands_free_disabled(act->ctx, !d->host.disable_hands_free);
        }

        if (d->hd_voice_allowed) {
            wp_ui_row_sep(ui, pal);
            if (wp_ui_switch_row(ui, "win_hd", "HD voice (experimental)",
                                 "Clearer mic, with mic modes. Sound turns mono while the mic is on.",
                                 d->host.hd_voice, false, false, pal)) {
                if (act && act->set_hd_voice) act->set_hd_voice(act->ctx, !d->host.hd_voice);
            }
        }

        wp_ui_row_sep(ui, pal);
        if (wp_ui_switch_row(ui, "win_ll", "Low audio latency",
                             "Sounds play right away.",
                             d->host.low_latency, false, false, pal)) {
            if (act && act->set_low_latency) act->set_low_latency(act->ctx, !d->host.low_latency);
        }
        if (d->host.low_latency) {
            cui_box nb = {0}; nb.width = CUI_FILL; nb.pad_left = 16.0f; nb.pad_right = 16.0f; nb.pad_bottom = 10.0f;
            cui_box_begin(ui, &nb);
            wp_ui_note(ui, "The sound stream stays on, so your AirPods may use more battery.", false, pal);
            cui_box_end(ui);
        }

        if (d->stereo_mic || d->host.hd_voice) {
            wp_ui_row_sep(ui, pal);
            if (wp_ui_switch_row(ui, "win_llmic", "Low mic latency",
                                 "Your mic is live the moment an app opens it.",
                                 d->host.low_latency_mic, false, false, pal)) {
                if (act && act->set_low_latency_mic)
                    act->set_low_latency_mic(act->ctx, !d->host.low_latency_mic);
            }
            if (d->host.low_latency_mic) {
                cui_box nb = {0}; nb.width = CUI_FILL; nb.pad_left = 16.0f; nb.pad_right = 16.0f; nb.pad_bottom = 10.0f;
                cui_box_begin(ui, &nb);
                wp_ui_note(ui, d->host.hd_voice
                    ? "Sound stays mono, and your AirPods may use more battery."
                    : "The mic stays on, so your AirPods may use more battery.",
                    false, pal);
                cui_box_end(ui);
            }
        }
        wp_ui_list_end(ui);
    }

    wp_ui_list_begin(ui, pal);
    if (wp_ui_nav_row(ui, "win_modes", WP_ICO_MIC, "Mic modes",
                      "Which modes show up and the model each one uses", NULL, false, false, pal)) {
        if (act && act->navigate) act->navigate(act->ctx, WP_PAGE_MIC_MODES);
    }
    wp_ui_row_sep(ui, pal);
    if (wp_ui_nav_row(ui, "win_mixer", WP_ICO_MIXER, "Mixer",
                      "Hear your mic and other devices in your AirPods", NULL, false, false, pal)) {
        if (act && act->navigate) act->navigate(act->ctx, WP_PAGE_MIXER);
    }
    wp_ui_row_sep(ui, pal);
    if (wp_ui_nav_row(ui, "win_hk", WP_ICO_KEYBOARD, "Hotkeys",
                      "Change noise control, mic modes and more from any app", NULL, false, false, pal)) {
        if (act && act->navigate) act->navigate(act->ctx, WP_PAGE_HOTKEYS);
    }
    wp_ui_list_end(ui);

    wp_ui_list_begin(ui, pal);
    if (wp_ui_switch_row(ui, "win_startup", "Start with Windows",
                         "Opens in the tray when you sign in.",
                         m->startup_enabled, false, false, pal)) {
        if (act && act->set_startup) act->set_startup(act->ctx, !m->startup_enabled);
    }
    wp_ui_row_sep(ui, pal);
    bool show_case = m->prefs.has_show_case_popup ? m->prefs.show_case_popup : true;
    if (wp_ui_switch_row(ui, "win_case", "AirPods case popup",
                         "Show battery information when you open the case of AirPods already connected to this PC.",
                         show_case, false, false, pal)) {
        if (act && act->set_case_popup) act->set_case_popup(act->ctx, !show_case);
    }
    wp_ui_row_sep(ui, pal);

    cui_box th_box = {0};
    th_box.dir = CUI_COLUMN;
    th_box.width = CUI_FILL;
    th_box.pad_left = 16.0f; th_box.pad_right = 16.0f;
    th_box.pad_top = 12.0f; th_box.pad_bottom = 12.0f;
    th_box.gap = 8.0f;
    cui_box_begin(ui, &th_box);
    cui_text_opts tt = {0}; tt.size = 14.0f; tt.color = pal->text_primary;
    cui_text_ex(ui, "Theme", &tt);
    cui_text_opts td = {0}; td.size = 12.0f; td.color = pal->text_secondary;
    cui_text_ex(ui, "Auto follows your Windows app mode.", &td);
    wp_seg_item_t themes[3] = {
        { "Light", WP_ICO_NONE, true, false },
        { "Dark",  WP_ICO_NONE, true, false },
        { "Auto",  WP_ICO_NONE, true, false }
    };
    int tsel = 2;
    if (strcmp(m->prefs.theme, "light") == 0) tsel = 0;
    else if (strcmp(m->prefs.theme, "dark") == 0) tsel = 1;
    int tp = wp_ui_segmented(ui, "win_theme", themes, 3, tsel, false, false, pal);
    if (tp >= 0 && act && act->set_theme) {
        static const char *const names[3] = { "light", "dark", "auto" };
        act->set_theme(act->ctx, names[tp]);
    }
    cui_box_end(ui);

    wp_ui_row_sep(ui, pal);
    if (wp_ui_switch_row(ui, "win_accent", "Use Windows accent color",
                         "Matches the color you chose in Personalization.",
                         m->prefs.use_accent, false, false, pal)) {
        if (act && act->set_use_accent) act->set_use_accent(act->ctx, !m->prefs.use_accent);
    }
    wp_ui_list_end(ui);

    /* Updates group. */
    wp_ui_group_title(ui, "Updates", m->update.status == WP_UPD_CHECKING, pal);
    wp_ui_list_begin(ui, pal);
    cui_box ubox = {0};
    ubox.dir = CUI_COLUMN;
    ubox.width = CUI_FILL;
    ubox.pad_left = 16.0f; ubox.pad_right = 16.0f;
    ubox.pad_top = 12.0f; ubox.pad_bottom = 12.0f;
    ubox.gap = 8.0f;
    cui_box_begin(ui, &ubox);
    char ver_line[96];
    snprintf(ver_line, sizeof(ver_line), "XPods %s",
             m->update.installed[0] ? m->update.installed : XPODS_VERSION);
    cui_text_opts vt = {0}; vt.font = CUI_FONT_MEDIUM; vt.size = 14.0f; vt.color = pal->text_primary;
    cui_text_ex(ui, ver_line, &vt);

    char st_line[160] = "";
    if (m->update.status == WP_UPD_CHECKING) {
        snprintf(st_line, sizeof(st_line), "Checking for updates...");
    } else if (m->update.status == WP_UPD_IDLE && m->update.available[0]) {
        snprintf(st_line, sizeof(st_line), "XPods %s is available.", m->update.available);
    } else if (m->update.status == WP_UPD_DOWNLOADING) {
        snprintf(st_line, sizeof(st_line), "Downloading XPods %s...", m->update.available);
    } else if (m->update.status == WP_UPD_READY) {
        snprintf(st_line, sizeof(st_line), "XPods %s is ready and installs the next time XPods starts.", m->update.available);
    } else if (m->update.status == WP_UPD_INSTALLING) {
        snprintf(st_line, sizeof(st_line), "Installing XPods %s...", m->update.available);
    } else if (m->update.checked) {
        snprintf(st_line, sizeof(st_line), "You're up to date.");
    }
    if (st_line[0]) {
        cui_text_opts so = {0}; so.size = 12.0f; so.color = pal->text_secondary; so.width = CUI_FILL;
        cui_text_ex(ui, st_line, &so);
    }
    cui_box ubtns = {0}; ubtns.dir = CUI_ROW; ubtns.gap = 8.0f;
    cui_box_begin(ui, &ubtns);
#ifndef XPODS_SIGNER_THUMBPRINT
#define XPODS_SIGNER_THUMBPRINT ""
#endif
    bool signed_updates = (sizeof(XPODS_SIGNER_THUMBPRINT) == 65);
    if (m->update.available[0] && (m->update.status == WP_UPD_IDLE || m->update.status == WP_UPD_READY)) {
        if (wp_ui_btn(ui, "win_upd_now", signed_updates ? "Update now" : "Download update", WP_BTN_PRIMARY, WP_ICO_DOWNLOAD,
                      false, false, false, false, pal)) {
            if (act && act->update_now) act->update_now(act->ctx);
        }
    } else {
        if (wp_ui_btn(ui, "win_upd_chk", "Check for updates", WP_BTN_SECONDARY, WP_ICO_NONE,
                      false, false, m->update.status == WP_UPD_CHECKING, false, pal)) {
            if (act && act->check_update) act->check_update(act->ctx);
        }
    }
    if (m->update.notes_url[0]) {
        if (wp_ui_btn(ui, "win_upd_notes", "What's new", WP_BTN_SUBTLE, WP_ICO_NONE,
                      false, false, false, false, pal)) {
            if (act && act->open_release_notes) act->open_release_notes(act->ctx);
        }
    }
    cui_box_end(ui);
    cui_box_end(ui);

    wp_ui_row_sep(ui, pal);
    if (wp_ui_switch_row(ui, "win_auto_upd", "Update automatically",
                         signed_updates
                             ? "Downloads new versions in the background and installs them the next time XPods starts."
                             : "Disabled for unsigned builds. Updates open in your browser for manual installation.",
                         signed_updates ? m->update.auto_update : false,
                         !signed_updates, false, pal)) {
        if (signed_updates && act && act->set_auto_update) act->set_auto_update(act->ctx, !m->update.auto_update);
    }
    wp_ui_list_end(ui);
}

/* ---- 4. Mic modes (all 15 models + WeightMeter + MMAC/GMAC/DSP + latency) ---- */

static void page_mic_modes(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    const wp_ui_device_view_t *d = wp_ui_cur_device(m);
    wp_mic_mode_t eff_mode = d ? wp_ui_effective_mic_mode(m, d->host.mic_mode) : WP_MIC_MODE_STANDARD;
    bool is_live = dev_live(d);

    wp_ui_note(ui, "Not Apple's processing: XPods runs public models locally under these names. Pick them in Windows settings > Mic modes.", false, pal);

    wp_ui_group_title(ui, "Modes", false, pal);
    wp_ui_list_begin(ui, pal);
    uint8_t mask = m->mic_cfg.mode_mask;
    int enabled_cnt = ((mask & 1u) ? 1 : 0) + ((mask & 2u) ? 1 : 0) + ((mask & 4u) ? 1 : 0);
    for (int i = 0; i < 3; i++) {
        if (i > 0) wp_ui_row_sep(ui, pal);
        bool on = (mask & (uint8_t)(1u << i)) != 0;
        char id[24];
        snprintf(id, sizeof(id), "mm_en_%d", i);
        if (wp_ui_choice_row(ui, id, wp_ui_mic_mode_label((wp_mic_mode_t)i), NULL, NULL,
                             on, false, false, pal)) {
            if (!on || enabled_cnt > 1) {
                uint8_t next = (uint8_t)(on ? (mask & ~(1u << i)) : (mask | (1u << i)));
                if (act && act->set_mic_modes_mask) act->set_mic_modes_mask(act->ctx, next);
            }
        }
    }
    wp_ui_list_end(ui);
    wp_ui_group_foot(ui, "Modes you turn off disappear from the Home page. Keep at least one.", pal);

    for (int mode = 0; mode < 3; mode++) {
        wp_ui_group_title(ui, wp_ui_mic_mode_label((wp_mic_mode_t)mode), false, pal);
        wp_ui_list_begin(ui, pal);
        size_t count = 0;
        const wp_mic_option_t *opts = wp_mic_catalog_list((wp_mic_mode_t)mode, &count);
        for (size_t i = 0; i < count; i++) {
            if (i > 0) wp_ui_row_sep(ui, pal);
            const wp_mic_option_t *opt = &opts[i];
            bool checked = (strcmp(m->mic_cfg.models[mode], opt->id) == 0);
            bool loading = is_live && (mode == (int)eff_mode) &&
                           (strcmp(m->mic_loading_mode, opt->id) == 0);
            char id[80];
            snprintf(id, sizeof(id), "mm_%d_%s", mode, opt->id);
            if (opt->is_raw) {
                if (wp_ui_choice_row(ui, id, "Raw",
                                     "No model, no processing: the mic exactly as it comes in.",
                                     NULL, checked, loading, false, pal)) {
                    if (act && act->set_mic_model) act->set_mic_model(act->ctx, (wp_mic_mode_t)mode, opt->id);
                }
            } else {
                char comp[48];
                if (opt->mmacs == 0) {
                    snprintf(comp, sizeof(comp), "DSP, negligible");
                } else if (opt->mmacs >= 1000) {
                    snprintf(comp, sizeof(comp), "%.1f GMAC/s", (double)opt->mmacs / 1000.0);
                } else {
                    snprintf(comp, sizeof(comp), "%d MMAC/s", opt->mmacs);
                }
                char hint[128];
                if (opt->threads > 1) {
                    snprintf(hint, sizeof(hint), "%d threads · %s · ~%.1fms delay",
                             opt->threads, comp, (double)opt->latency_ms);
                } else {
                    snprintf(hint, sizeof(hint), "%s · ~%.1fms delay",
                             comp, (double)opt->latency_ms);
                }
                if (wp_ui_choice_row(ui, id, opt->name, hint, opt->weight,
                                     checked, loading, false, pal)) {
                    if (act && act->set_mic_model) act->set_mic_model(act->ctx, (wp_mic_mode_t)mode, opt->id);
                }
            }
        }
        wp_ui_list_end(ui);
    }
}

/* ---- 5. Voice enhancement ---- */

static void page_enhancement(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    bool is_live = dev_live(wp_ui_cur_device(m));
    wp_ui_list_begin(ui, pal);

    bool off_chk = !m->mic_cfg.has_enhancement || m->mic_cfg.enhancement[0] == '\0';
    if (wp_ui_choice_row(ui, "enh_off", "Off", NULL, NULL, off_chk, false, true, pal)) {
        if (act && act->set_mic_enhancement) act->set_mic_enhancement(act->ctx, "");
    }
    size_t count = 0;
    const wp_mic_option_t *opts = wp_mic_catalog_enhancements(&count);
    for (size_t i = 0; i < count; i++) {
        wp_ui_row_sep(ui, pal);
        bool chk = m->mic_cfg.has_enhancement && strcmp(m->mic_cfg.enhancement, opts[i].id) == 0;
        bool load = is_live && strcmp(m->mic_loading_enh, opts[i].id) == 0;
        char id[64];
        snprintf(id, sizeof(id), "enh_%s", opts[i].id);
        if (wp_ui_choice_row(ui, id, opts[i].name, NULL, NULL, chk, load, false, pal)) {
            if (act && act->set_mic_enhancement) act->set_mic_enhancement(act->ctx, opts[i].id);
        }
    }
    wp_ui_list_end(ui);
}

/* ---- 6. Mixer ---- */

static void render_mixer_group(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act,
                               const char *title, wp_mixer_flow_t flow) {
    const wp_ui_palette_t *pal = &m->pal;
    int shown = 0;
    for (int i = 0; i < m->mixer_count; i++) {
        const wp_ui_mixer_dev_t *dv = &m->mixer_devs[i];
        if (dv->flow != flow) continue;
        bool is_disc = (dv->state == WP_MIXER_NOT_PRESENT || dv->state == WP_MIXER_UNPLUGGED);
        bool is_dis = (dv->state == WP_MIXER_DISABLED);
        if (is_disc && m->prefs.mixer_hide_disconnected) continue;
        if (is_dis && m->prefs.mixer_hide_disabled) continue;
        shown++;
    }
    if (shown == 0) return;

    wp_ui_group_title(ui, title, false, pal);
    wp_ui_list_begin(ui, pal);
    bool first = true;
    for (int i = 0; i < m->mixer_count; i++) {
        wp_ui_mixer_dev_t *dv = &m->mixer_devs[i];
        if (dv->flow != flow) continue;
        bool is_disc = (dv->state == WP_MIXER_NOT_PRESENT || dv->state == WP_MIXER_UNPLUGGED);
        bool is_dis = (dv->state == WP_MIXER_DISABLED);
        if (is_disc && m->prefs.mixer_hide_disconnected) continue;
        if (is_dis && m->prefs.mixer_hide_disabled) continue;
        if (!first) wp_ui_row_sep(ui, pal);
        first = false;

        const char *desc = is_disc ? "Not connected" : is_dis ? "Disabled" : NULL;
        char sw_id[32], sl_id[32];
        snprintf(sw_id, sizeof(sw_id), "mix_sw_%d", i);
        snprintf(sl_id, sizeof(sl_id), "mix_sl_%d", i);
        if (wp_ui_switch_row(ui, sw_id, dv->name, desc, dv->picked, false, false, pal)) {
            if (act && act->set_mixer_picked) act->set_mixer_picked(act->ctx, dv->id, !dv->picked);
        }
        if (dv->picked) {
            bool committed = false;
            if (wp_ui_slider_row(ui, sl_id, NULL, NULL, WP_ICO_NONE,
                                 &dv->volume, 0, 100, 1, true, !m->mixer_enabled, false,
                                 &committed, pal)) {
                if (act && act->set_mixer_volume)
                    act->set_mixer_volume(act->ctx, dv->id, dv->volume, committed);
            }
        }
    }
    wp_ui_list_end(ui);
}

static void page_mixer(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    wp_ui_note(ui, "Windows audio plays in your AirPods as usual. Devices you tick play on top of it, each at its own volume.", false, pal);

    wp_ui_list_begin(ui, pal);
    if (wp_ui_switch_row(ui, "mix_en", "Play ticked devices",
                         "Turn off to silence them all at once. Your picks and volumes stay.",
                         m->mixer_enabled, false, false, pal)) {
        if (act && act->set_mixer_enabled) act->set_mixer_enabled(act->ctx, !m->mixer_enabled);
    }
    wp_ui_row_sep(ui, pal);
    if (wp_ui_switch_row(ui, "mix_disc", "Show disconnected devices", NULL,
                         !m->prefs.mixer_hide_disconnected, false, false, pal)) {
        if (act && act->set_mixer_hide_disconnected)
            act->set_mixer_hide_disconnected(act->ctx, !m->prefs.mixer_hide_disconnected);
    }
    wp_ui_row_sep(ui, pal);
    if (wp_ui_switch_row(ui, "mix_dis", "Show disabled devices", NULL,
                         !m->prefs.mixer_hide_disabled, false, false, pal)) {
        if (act && act->set_mixer_hide_disabled)
            act->set_mixer_hide_disabled(act->ctx, !m->prefs.mixer_hide_disabled);
    }
    wp_ui_list_end(ui);

    render_mixer_group(ui, m, act, "Input devices", WP_MIXER_INPUT);
    render_mixer_group(ui, m, act, "Output devices", WP_MIXER_OUTPUT);
}

/* ---- 7. Hotkeys (all 11 groups / 26 actions) ---- */

typedef struct hk_row_def {
    const char *action;
    const char *title;
    const char *desc;
    wp_icon_id_t icon;
    uint32_t cap;
} hk_row_def_t;

typedef struct hk_grp_def {
    const char *title;
    uint32_t cap;
    const char *foot;
    const hk_row_def_t *rows;
    int count;
} hk_grp_def_t;

static int find_hk_idx(const char *action) {
    for (int i = 0; i < WP_HOTKEY_ACTION_COUNT; i++) {
        if (strcmp(WP_HOTKEY_ACTIONS[i], action) == 0) return i;
    }
    return -1;
}

static void page_hotkeys(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    static const hk_row_def_t r_conn[] = {
        { "connection.on",  "Connect",    NULL, WP_ICO_NONE, 0 },
        { "connection.off", "Disconnect", NULL, WP_ICO_NONE, 0 }
    };
    static const hk_row_def_t r_noise[] = {
        { "noise.cycle",             "Next mode",          "Same modes and order as press and hold", WP_ICO_CYCLE,           0 },
        { "noise.off",               "Off",                NULL,                                     WP_ICO_NC_OFF,          0 },
        { "noise.transparency",      "Transparency",       NULL,                                     WP_ICO_NC_TRANSPARENCY, 0 },
        { "noise.adaptive",          "Adaptive",           NULL,                                     WP_ICO_NC_ADAPTIVE,     WP_CAP_ADAPTIVE },
        { "noise.noiseCancellation", "Noise Cancellation", NULL,                                     WP_ICO_NC_ANC,          0 }
    };
    static const hk_row_def_t r_mic[] = {
        { "mic.cycle",          "Next mode",       "Goes through the mic modes you turned on", WP_ICO_CYCLE,        0 },
        { "mic.standard",       "Standard",        NULL,                                       WP_ICO_MIC_STANDARD, 0 },
        { "mic.voiceIsolation", "Voice Isolation", NULL,                                       WP_ICO_MIC_VOICE,    0 },
        { "mic.wideSpectrum",   "Wide Spectrum",   NULL,                                       WP_ICO_MIC_WIDE,     0 }
    };
    static const hk_row_def_t r_mixer[] = {
        { "mixer.on",  "Turn on",  NULL, WP_ICO_NONE, 0 },
        { "mixer.off", "Turn off", NULL, WP_ICO_NONE, 0 }
    };
    static const hk_row_def_t r_ll[] = {
        { "lowLatency.on",  "Turn on",  NULL, WP_ICO_NONE, 0 },
        { "lowLatency.off", "Turn off", NULL, WP_ICO_NONE, 0 }
    };
    static const hk_row_def_t r_llmic[] = {
        { "lowLatencyMic.on",  "Turn on",  NULL, WP_ICO_NONE, 0 },
        { "lowLatencyMic.off", "Turn off", NULL, WP_ICO_NONE, 0 }
    };
    static const hk_row_def_t r_hf[] = {
        { "handsFree.on",  "Turn on",  NULL, WP_ICO_NONE, 0 },
        { "handsFree.off", "Turn off", NULL, WP_ICO_NONE, 0 }
    };
    static const hk_row_def_t r_conv[] = {
        { "conversation.on",  "Turn on",  NULL, WP_ICO_NONE, 0 },
        { "conversation.off", "Turn off", NULL, WP_ICO_NONE, 0 }
    };
    static const hk_row_def_t r_ha[] = {
        { "hearingAid.on",  "Turn on",  NULL, WP_ICO_NONE, 0 },
        { "hearingAid.off", "Turn off", NULL, WP_ICO_NONE, 0 }
    };
    static const hk_row_def_t r_ma[] = {
        { "mediaAssist.on",  "Turn on",  NULL, WP_ICO_NONE, 0 },
        { "mediaAssist.off", "Turn off", NULL, WP_ICO_NONE, 0 }
    };
    static const hk_row_def_t r_win[] = {
        { "window.toggle", "Show or hide XPods", NULL, WP_ICO_WINDOW, 0 }
    };
    static const hk_grp_def_t groups[] = {
        { "Connection",             0,                             NULL,                                                              r_conn,  2 },
        { "Noise control",          WP_CAP_LISTENING_MODE,         "Press a mode's hotkey again to go back to the mode you had before.", r_noise, 5 },
        { "Mic mode",               0,                             "Press a mode's hotkey again to go back to the mode you had before.", r_mic,   4 },
        { "Mixer",                  0,                             NULL,                                                              r_mixer, 2 },
        { "Low audio latency",      0,                             NULL,                                                              r_ll,    2 },
        { "Low mic latency",        0,                             NULL,                                                              r_llmic, 2 },
        { "Hands-Free mode",        0,                             NULL,                                                              r_hf,    2 },
        { "Conversation awareness", WP_CAP_CONVERSATION_AWARENESS, NULL,                                                              r_conv,  2 },
        { "Hearing Aid",            WP_CAP_HEARING_AID,            NULL,                                                              r_ha,    2 },
        { "Media Assist",           WP_CAP_MEDIA_ASSIST,           "For music and video.",                                            r_ma,    2 },
        { "XPods",                  0,                             NULL,                                                              r_win,   1 }
    };

    const wp_ui_palette_t *pal = &m->pal;
    wp_ui_note(ui, "Hotkeys work anywhere in Windows, even with XPods in the tray. To switch something on and off with one key, give Turn on and Turn off the same hotkey.", false, pal);

    wp_ui_list_begin(ui, pal);
    if (wp_ui_switch_row(ui, "hk_sounds", "Play sounds",
                         "A short sound confirms each change. For noise control, your AirPods play their own.",
                         m->hk_sounds, false, false, pal)) {
        if (act && act->set_hotkey_sounds) act->set_hotkey_sounds(act->ctx, !m->hk_sounds);
    }
    wp_ui_list_end(ui);

    for (size_t gi = 0; gi < WP_ARRAY_LEN(groups); gi++) {
        const hk_grp_def_t *g = &groups[gi];
        bool show_grp = (g->cap == 0) || any_device_has_cap(m, g->cap);
        if (!show_grp) {
            for (int ri = 0; ri < g->count; ri++) {
                int idx = find_hk_idx(g->rows[ri].action);
                if (idx >= 0 && m->hk[idx].has_shortcut) { show_grp = true; break; }
            }
        }
        if (!show_grp) continue;

        wp_ui_group_title(ui, g->title, false, pal);
        wp_ui_list_begin(ui, pal);
        bool first = true;
        for (int ri = 0; ri < g->count; ri++) {
            const hk_row_def_t *rd = &g->rows[ri];
            int idx = find_hk_idx(rd->action);
            if (idx < 0) continue;
            const wp_ui_hk_view_t *hv = &m->hk[idx];
            if (rd->cap && !any_device_has_cap(m, rd->cap) && !hv->has_shortcut) continue;
            if (!first) wp_ui_row_sep(ui, pal);
            first = false;

            bool recording = (m->hk_recording_idx == idx);
            cui_box row = {0};
            row.dir = CUI_COLUMN;
            row.width = CUI_FILL;
            row.pad_left = 16.0f; row.pad_right = 12.0f;
            row.pad_top = 10.0f; row.pad_bottom = 10.0f;
            row.gap = 6.0f;
            cui_box_begin(ui, &row);

            cui_box top = {0};
            top.dir = CUI_ROW;
            top.width = CUI_FILL;
            top.align = CUI_ALIGN_CENTER;
            top.gap = 10.0f;
            cui_box_begin(ui, &top);

            cui_box txt = {0};
            txt.dir = CUI_COLUMN;
            txt.width = CUI_FILL;
            txt.gap = 2.0f;
            cui_box_begin(ui, &txt);
            cui_text_opts to = {0}; to.size = 14.0f; to.color = pal->text_primary;
            cui_text_ex(ui, rd->title, &to);
            if (rd->desc) {
                cui_text_opts dopt = {0}; dopt.size = 12.0f; dopt.color = pal->text_secondary;
                cui_text_ex(ui, rd->desc, &dopt);
            }
            cui_box_end(ui);

            keycap_field_p_t kp = {
                recording,
                hv->has_shortcut,
                hv->sc.vk,
                recording ? m->hk_held_mods : hv->sc.mods,
                0,
                pal
            };
            char fid[32], cid[32];
            snprintf(fid, sizeof(fid), "hk_f_%d", idx);
            snprintf(cid, sizeof(cid), "hk_c_%d", idx);
            cui_canvas_result fr = cui_canvas(ui, fid, CUI_PX(128.0f), CUI_PX(30.0f),
                                              paint_keycap_field, &kp, sizeof(kp));
            if (fr.hovered) cui_set_cursor(ui, CUI_CURSOR_HAND);
            if (fr.clicked && act) {
                if (recording && act->hotkey_cancel_record) act->hotkey_cancel_record(act->ctx);
                else if (!recording && act->hotkey_start_record) act->hotkey_start_record(act->ctx, idx);
            }
            if (hv->has_shortcut && !recording) {
                if (wp_ui_icon_btn(ui, cid, WP_ICO_TRASH, false, pal)) {
                    if (act && act->hotkey_clear) act->hotkey_clear(act->ctx, idx);
                }
            }
            cui_box_end(ui);

            if (recording) {
                wp_ui_note(ui, m->hk_need_mod
                    ? "Add Ctrl, Alt or the Windows key, so the hotkey doesn't get in the way of typing."
                    : "Press the keys you want. Esc cancels, Backspace removes the hotkey.",
                    m->hk_need_mod, pal);
            } else if (hv->has_shortcut) {
                char abuf[96], msg[220];
                switch (hv->status) {
                case WP_HK_TOGGLE:
                    wp_ui_note(ui, "Switches on and off with one key.", false, pal);
                    break;
                case WP_HK_CONFLICT:
                    snprintf(msg, sizeof(msg), "Also set for %s. Neither runs until you change one of them.",
                             wp_ui_hk_action_name(hv->other_action, abuf, sizeof(abuf)));
                    wp_ui_note(ui, msg, true, pal);
                    break;
                case WP_HK_TAKEN:
                    wp_ui_note(ui, "Windows or another app already uses this hotkey. Pick another one.", true, pal);
                    break;
                case WP_HK_RESERVED:
                    wp_ui_note(ui, "XPods already uses this hotkey to focus the nearby popup. Pick another one.", true, pal);
                    break;
                default:
                    if (hv->other_action[0]) {
                        snprintf(msg, sizeof(msg), "Also runs %s.",
                                 wp_ui_hk_action_name(hv->other_action, abuf, sizeof(abuf)));
                        wp_ui_note(ui, msg, false, pal);
                    }
                    break;
                }
            }
            cui_box_end(ui);
        }
        wp_ui_list_end(ui);
        if (g->foot) wp_ui_group_foot(ui, g->foot, pal);
    }
}

/* ---- 8. First run ---- */

static void page_first_run(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    static bool s_startup_pick = true;

    cui_box head = {0};
    head.dir = CUI_COLUMN; head.width = CUI_FILL; head.align = CUI_ALIGN_CENTER; head.gap = 8.0f;
    cui_box_begin(ui, &head);
    art_sub_p_t ap = { WP_ART_PRO, pal };
    (void)cui_canvas(ui, "fr_art", CUI_PX(240.0f), CUI_PX(132.0f), paint_sub_art, &ap, sizeof(ap));
    cui_text_opts t = {0}; t.font = CUI_FONT_MEDIUM; t.size = 22.0f; t.color = pal->text_primary; t.align = CUI_TEXT_CENTER; t.width = CUI_FILL;
    cui_text_ex(ui, "Welcome to XPods", &t);
    cui_text_opts b = {0}; b.size = 13.0f; b.color = pal->text_secondary; b.align = CUI_TEXT_CENTER; b.width = CUI_FILL;
    cui_text_ex(ui, "Control your AirPods from Windows: battery, noise control, microphone and more.", &b);
    cui_box_end(ui);

    wp_ui_list_begin(ui, pal);
    cui_box r1 = {0}; r1.dir = CUI_COLUMN; r1.width = CUI_FILL; r1.pad_left = 16.0f; r1.pad_right = 16.0f; r1.pad_top = 12.0f; r1.pad_bottom = 12.0f; r1.gap = 2.0f;
    cui_box_begin(ui, &r1);
    cui_text_opts rt1 = {0}; rt1.font = CUI_FONT_MEDIUM; rt1.size = 14.0f; rt1.color = pal->text_primary;
    cui_text_ex(ui, "Lives in the tray", &rt1);
    cui_text_opts rd1 = {0}; rd1.size = 12.0f; rd1.color = pal->text_secondary;
    cui_text_ex(ui, "Closing the window keeps XPods running.", &rd1);
    cui_box_end(ui);
    wp_ui_row_sep(ui, pal);
    cui_box r2 = {0}; r2.dir = CUI_COLUMN; r2.width = CUI_FILL; r2.pad_left = 16.0f; r2.pad_right = 16.0f; r2.pad_top = 12.0f; r2.pad_bottom = 12.0f; r2.gap = 2.0f;
    cui_box_begin(ui, &r2);
    cui_text_ex(ui, "Uses your AirPods mic", &rt1);
    cui_text_ex(ui, "As \"Headset (XPods, AirPods)\", so your audio stays in stereo.", &rd1);
    cui_box_end(ui);
    wp_ui_row_sep(ui, pal);
    if (wp_ui_switch_row(ui, "fr_startup", "Start with Windows",
                         "So battery and the mic are ready when you are.",
                         s_startup_pick, false, false, pal)) {
        s_startup_pick = !s_startup_pick;
    }
    wp_ui_list_end(ui);

    render_legal_section(ui, "Not an Apple app",
        "XPods is an independent, open-source project. It isn't made, sponsored, endorsed or supported by Apple. "
        "AirPods and the names of their features belong to Apple Inc.; XPods uses them only to say what it works with. "
        "XPods comes with no warranty: you use it at your own risk.", pal);
    render_legal_section(ui, "Bluetooth adapter",
        "XPods' background service takes over your Bluetooth adapter and passes it back to Windows as a virtual adapter "
        "through usbip-win2 by Vadym Hrynchyshyn, so all your Bluetooth devices keep working. When you uninstall XPods, "
        "or if this keeps failing, the adapter goes back to Windows' own driver.", pal);

    cui_box lrow = {0}; lrow.width = CUI_FILL; lrow.align = CUI_ALIGN_CENTER;
    cui_box_begin(ui, &lrow);
    if (wp_ui_link(ui, "fr_terms", "Read the full terms", pal)) {
        if (act && act->navigate) act->navigate(act->ctx, WP_PAGE_LEGAL);
    }
    cui_box_end(ui);

    if (wp_ui_btn(ui, "fr_agree", "Agree and get started", WP_BTN_PRIMARY, WP_ICO_NONE,
                  true, true, false, false, pal)) {
        if (act && act->first_run_agree) act->first_run_agree(act->ctx, s_startup_pick);
    }
}

/* ---- 9. Empty ---- */

static void page_empty(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    cui_box box = {0};
    box.dir = CUI_COLUMN; box.width = CUI_FILL; box.align = CUI_ALIGN_CENTER; box.gap = 12.0f; box.pad_top = 48.0f;
    cui_box_begin(ui, &box);
    art_sub_p_t ap = { WP_ART_EMPTY, pal };
    (void)cui_canvas(ui, "emp_art", CUI_PX(240.0f), CUI_PX(132.0f), paint_sub_art, &ap, sizeof(ap));
    cui_text_opts t = {0}; t.font = CUI_FONT_MEDIUM; t.size = 20.0f; t.color = pal->text_primary; t.align = CUI_TEXT_CENTER; t.width = CUI_FILL;
    cui_text_ex(ui, "No AirPods yet", &t);
    cui_text_opts b = {0}; b.size = 13.0f; b.color = pal->text_secondary; b.align = CUI_TEXT_CENTER; b.width = CUI_FILL;
    cui_text_ex(ui, "Pair your AirPods with this PC in Windows Bluetooth settings, then come back here.", &b);
    if (wp_ui_btn(ui, "emp_bt", "Open Bluetooth settings", WP_BTN_PRIMARY, WP_ICO_BLUETOOTH,
                  true, true, false, false, pal)) {
        if (act && act->open_bluetooth_settings) act->open_bluetooth_settings(act->ctx);
    }
    cui_box_end(ui);
}

/* ---- 10. Pair guide ---- */

static void page_pair(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    wp_ui_list_begin(ui, pal);
    static const struct { const char *n; const char *t; const char *d; } steps[3] = {
        { "1", "Open the case lid",                 "Keep the AirPods inside." },
        { "2", "Hold the button on the back",       "Until the light flashes white." },
        { "3", "Choose them in \"Add a device\"",   "XPods finds them on its own after that." }
    };
    for (int i = 0; i < 3; i++) {
        if (i > 0) wp_ui_row_sep(ui, pal);
        cui_box row = {0};
        row.dir = CUI_ROW; row.width = CUI_FILL;
        row.pad_left = 16.0f; row.pad_right = 16.0f; row.pad_top = 12.0f; row.pad_bottom = 12.0f;
        row.gap = 12.0f; row.align = CUI_ALIGN_CENTER;
        cui_box_begin(ui, &row);
        num_badge_p_t np = { cui_frame_strdup(ui, steps[i].n), pal };
        char nid[16]; snprintf(nid, sizeof(nid), "pair_n_%d", i);
        (void)cui_canvas(ui, nid, CUI_PX(24.0f), CUI_PX(24.0f), paint_num_badge, &np, sizeof(np));
        cui_box txt = {0}; txt.dir = CUI_COLUMN; txt.width = CUI_FILL; txt.gap = 2.0f;
        cui_box_begin(ui, &txt);
        cui_text_opts tt = {0}; tt.font = CUI_FONT_MEDIUM; tt.size = 14.0f; tt.color = pal->text_primary;
        cui_text_ex(ui, steps[i].t, &tt);
        cui_text_opts td = {0}; td.size = 12.0f; td.color = pal->text_secondary;
        cui_text_ex(ui, steps[i].d, &td);
        cui_box_end(ui);
        cui_box_end(ui);
    }
    wp_ui_list_end(ui);

    if (wp_ui_btn(ui, "pair_add", "Add a device", WP_BTN_PRIMARY, WP_ICO_BLUETOOTH,
                  true, true, false, false, pal)) {
        if (act && act->open_add_device) act->open_add_device(act->ctx);
    }
}

/* ---- 11. Restart needed (2-step confirmation) ---- */

static void page_restart_needed(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    cui_box box = {0};
    box.dir = CUI_COLUMN; box.width = CUI_FILL; box.align = CUI_ALIGN_CENTER; box.gap = 12.0f; box.pad_top = 48.0f;
    cui_box_begin(ui, &box);
    icon_badge_p_t bp = { WP_ICO_POWER, pal->fill_control, pal->accent };
    (void)cui_canvas(ui, "rst_badge", CUI_PX(64.0f), CUI_PX(64.0f), paint_icon_badge, &bp, sizeof(bp));

    cui_text_opts t = {0}; t.font = CUI_FONT_MEDIUM; t.size = 20.0f; t.color = pal->text_primary; t.align = CUI_TEXT_CENTER; t.width = CUI_FILL;
    cui_text_ex(ui, "Restart needed", &t);
    cui_text_opts b = {0}; b.size = 13.0f; b.color = pal->text_secondary; b.align = CUI_TEXT_CENTER; b.width = CUI_FILL;
    cui_text_ex(ui, m->restart_confirm
        ? "Save your work first. Restart now?"
        : "XPods needs a restart to work. Restart your PC now, or later when it suits you.", &b);

    if (!m->restart_confirm) {
        if (wp_ui_btn(ui, "rst_now", "Restart now", WP_BTN_PRIMARY, WP_ICO_NONE,
                      true, true, false, false, pal)) {
            m->restart_confirm = true;
        }
        if (wp_ui_btn(ui, "rst_later", "Later", WP_BTN_SECONDARY, WP_ICO_NONE,
                      true, true, false, false, pal)) {
            if (act && act->restart_later) act->restart_later(act->ctx);
        }
    } else {
        if (wp_ui_btn(ui, "rst_confirm", "Restart", WP_BTN_PRIMARY, WP_ICO_NONE,
                      true, true, false, false, pal)) {
            if (act && act->restart_now) act->restart_now(act->ctx);
        }
        if (wp_ui_btn(ui, "rst_cancel", "Cancel", WP_BTN_SECONDARY, WP_ICO_NONE,
                      true, true, false, false, pal)) {
            m->restart_confirm = false;
        }
    }
    cui_box_end(ui);
}

/* ---- 12. Unsupported adapter (B3) ---- */

static void page_unsupported(cui_ctx *ui, wp_ui_model_t *m) {
    const wp_ui_palette_t *pal = &m->pal;
    cui_box box = {0};
    box.dir = CUI_COLUMN; box.width = CUI_FILL; box.align = CUI_ALIGN_CENTER; box.gap = 12.0f; box.pad_top = 48.0f;
    cui_box_begin(ui, &box);
    icon_badge_p_t bp = { WP_ICO_WARNING, pal->warning_subtle, pal->warning };
    (void)cui_canvas(ui, "uns_badge", CUI_PX(64.0f), CUI_PX(64.0f), paint_icon_badge, &bp, sizeof(bp));

    cui_text_opts t = {0}; t.font = CUI_FONT_MEDIUM; t.size = 20.0f; t.color = pal->text_primary; t.align = CUI_TEXT_CENTER; t.width = CUI_FILL;
    cui_text_ex(ui, "XPods can't use this Bluetooth adapter", &t);

    char body[360];
    snprintf(body, sizeof(body),
             "Your PC's Bluetooth adapter isn't connected over USB, so XPods can't work with it (error %s). "
             "A USB Bluetooth adapter, such as a small USB dongle, works: plug one in and pair your AirPods with it.",
             "B3");
    cui_text_opts b = {0}; b.size = 13.0f; b.color = pal->text_secondary; b.align = CUI_TEXT_CENTER; b.width = CUI_FILL;
    cui_text_ex(ui, body, &b);
    cui_box_end(ui);
}

/* ---- 13. Legal (adapter disclaimer + 7 sections + License/Notices) ---- */

static void page_legal(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    const wp_ui_palette_t *pal = &m->pal;
    render_legal_section(ui, "Not affiliated with Apple",
        "XPods is an independent project. It isn't made, sponsored, endorsed or supported by Apple Inc.", pal);
    render_legal_section(ui, "Trademarks",
        "Apple, AirPods, AirPods Pro, AirPods Max, iPhone, iPad and Mac are trademarks of Apple Inc., registered in the U.S. and other countries. "
        "Feature names such as Noise Cancellation, Transparency, Adaptive, Conversation Awareness, Personalized Volume, Hearing Aid, Standard, "
        "Voice Isolation and Wide Spectrum are Apple's names. XPods uses them only to describe which AirPods and features it works with, and claims no rights to them.", pal);
    render_legal_section(ui, "XPods' own features",
        "Where XPods runs its own processing under one of Apple's names, like the mic modes, it is XPods' own implementation and not Apple's technology.", pal);
    render_legal_section(ui, "Bluetooth adapter",
        "XPods' background service takes over your Bluetooth adapter and passes it back to Windows as a virtual adapter through usbip-win2 by Vadym Hrynchyshyn, "
        "so all your Bluetooth devices keep working. When you uninstall XPods, or if this keeps failing, the adapter goes back to Windows' own driver.", pal);
    render_legal_section(ui, "Third-party software",
        "The noise-reduction models and libraries XPods ships belong to their authors and are used under their licenses. XPods claims no ownership of them.", pal);
    wp_ui_list_begin(ui, pal);
    if (wp_ui_nav_row(ui, "leg_notices", WP_ICO_NONE, "Third-party notices", NULL, NULL, true, false, pal)) {
        if (act && act->open_notices) act->open_notices(act->ctx);
    }
    wp_ui_list_end(ui);
    render_legal_section(ui, "License",
        "XPods is free software under the GNU General Public License, version 3. Source code is available at https://github.com/0xramin/XPods.", pal);
    wp_ui_list_begin(ui, pal);
    if (wp_ui_nav_row(ui, "leg_lic", WP_ICO_NONE, "License", NULL, NULL, true, false, pal)) {
        if (act && act->open_license) act->open_license(act->ctx);
    }
    wp_ui_list_end(ui);
    render_legal_section(ui, "No warranty",
        "XPods is provided as is, without any warranty, to the extent the law allows. You use it at your own risk. The author isn't liable for any damage or loss.", pal);
    render_legal_section(ui, "Requests",
        "If you hold rights to something in XPods and want it changed or removed, open an issue at https://github.com/0xramin/XPods. Requests are handled promptly.", pal);
}

void wp_ui_render_subpage(cui_ctx *ui, wp_ui_model_t *m, const wp_ui_actions_t *act) {
    switch (m->page) {
    case WP_PAGE_CONTROLS:       page_controls(ui, m, act); break;
    case WP_PAGE_HEARING:        page_hearing(ui, m, act); break;
    case WP_PAGE_WINDOWS:        page_windows(ui, m, act); break;
    case WP_PAGE_MIC_MODES:      page_mic_modes(ui, m, act); break;
    case WP_PAGE_ENHANCEMENT:    page_enhancement(ui, m, act); break;
    case WP_PAGE_MIXER:          page_mixer(ui, m, act); break;
    case WP_PAGE_HOTKEYS:        page_hotkeys(ui, m, act); break;
    case WP_PAGE_FIRST_RUN:      page_first_run(ui, m, act); break;
    case WP_PAGE_EMPTY:          page_empty(ui, m, act); break;
    case WP_PAGE_PAIR:           page_pair(ui, m, act); break;
    case WP_PAGE_RESTART_NEEDED: page_restart_needed(ui, m, act); break;
    case WP_PAGE_UNSUPPORTED:    page_unsupported(ui, m); break;
    case WP_PAGE_LEGAL:          page_legal(ui, m, act); break;
    default:                     break;
    }
}
