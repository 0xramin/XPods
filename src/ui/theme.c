#include "ui/theme.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PERSONALIZE_KEY_W L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"
#define ACCENT_KEY_W      L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent"

static bool read_hkcu_flag(const wchar_t *value_name) {
    DWORD data = 1;
    DWORD size = sizeof(data);
    DWORD type = 0;
    LSTATUS st = RegGetValueW(HKEY_CURRENT_USER, PERSONALIZE_KEY_W, value_name,
                              RRF_RT_REG_DWORD, &type, &data, &size);
    if (st != ERROR_SUCCESS) {
        return true;
    }
    return data != 0;
}

bool wp_win_apps_use_light(void) {
    return read_hkcu_flag(L"AppsUseLightTheme");
}

bool wp_win_taskbar_uses_light(void) {
    return read_hkcu_flag(L"SystemUsesLightTheme");
}

static cui_color pal_entry(const uint8_t *p, int idx) {
    const int o = idx * 4;
    cui_color c = { p[o], p[o + 1], p[o + 2], 255 };
    return c;
}

bool wp_win_read_accent(wp_accent_ramp_t *out) {
    if (!out) return false;
    uint8_t buf[64];
    DWORD size = sizeof(buf);
    DWORD type = 0;
    LSTATUS st = RegGetValueW(HKEY_CURRENT_USER, ACCENT_KEY_W, L"AccentPalette",
                              RRF_RT_REG_BINARY, &type, buf, &size);
    if (st != ERROR_SUCCESS || size < 28) {
        return false;
    }
    /* AccentPalette = 8 RGBA entries: Light3, Light2, Light1, Accent, Dark1, Dark2, Dark3, (unused). */
    out->light3 = pal_entry(buf, 0);
    out->light2 = pal_entry(buf, 1);
    out->light1 = pal_entry(buf, 2);
    out->accent = pal_entry(buf, 3);
    out->dark1  = pal_entry(buf, 4);
    out->dark2  = pal_entry(buf, 5);
    out->dark3  = pal_entry(buf, 6);
    return true;
}

static double channel_lin(uint8_t v) {
    double s = (double)v / 255.0;
    return s <= 0.03928 ? (s / 12.92) : pow((s + 0.055) / 1.055, 2.4);
}

double wp_color_luminance(cui_color c) {
    return 0.2126 * channel_lin(c.r)
         + 0.7152 * channel_lin(c.g)
         + 0.0722 * channel_lin(c.b);
}

double wp_color_contrast(cui_color a, cui_color b) {
    double la = wp_color_luminance(a);
    double lb = wp_color_luminance(b);
    double hi = la > lb ? la : lb;
    double lo = la > lb ? lb : la;
    return (hi + 0.05) / (lo + 0.05);
}

static void pick_accent(const wp_accent_ramp_t *r, bool dark, wp_ui_palette_t *out) {
    if (!r) return;
    cui_color steps[7] = {
        r->dark3, r->dark2, r->dark1, r->accent, r->light1, r->light2, r->light3
    };
    const int at = dark ? 5 : 2;
    const cui_color accent = steps[at];
    const cui_color light_on = CUI_RGB(0xffffff);
    const cui_color dark_on = CUI_RGB(0x001b3d);

    bool has_on = false;
    cui_color on = light_on;
    double best = 4.5;
    double c_light = wp_color_contrast(light_on, accent);
    if (c_light >= best) {
        best = c_light;
        on = light_on;
        has_on = true;
    }
    double c_dark = wp_color_contrast(dark_on, accent);
    if (c_dark >= best) {
        on = dark_on;
        has_on = true;
    }
    if (!has_on) return;

    const cui_color card = out->surface_card;
    const int dir = dark ? 1 : -1;
    for (int i = at; i >= 0 && i < 7; i += dir) {
        if (wp_color_contrast(steps[i], card) >= 4.5) {
            out->accent = accent;
            out->accent_hover = steps[dark ? 6 : 3];
            out->accent_pressed = steps[dark ? 4 : 1];
            out->on_accent = on;
            out->accent_text = steps[i];
            out->focus_ring = steps[i];
            return;
        }
    }
}

void wp_theme_build(bool dark, bool use_accent, const wp_accent_ramp_t *ramp, wp_ui_palette_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->dark = dark;

    if (!dark) {
        out->bg_window            = CUI_RGB(0xf2f2f4);
        out->surface_card         = CUI_RGB(0xffffff);
        out->surface_card_hover   = CUI_RGB(0xf7f7f9);
        out->surface_card_pressed = CUI_RGB(0xefeff2);
        out->surface_flyout       = CUI_RGB(0xfbfbfc);
        out->fill_control         = CUI_RGB(0xe8e8ec);
        out->fill_control_hover   = CUI_RGB(0xdedee3);
        out->fill_control_pressed = CUI_RGB(0xd4d4da);
        out->fill_subtle_hover    = CUI_RGBA(0x0000000a);
        out->fill_subtle_pressed  = CUI_RGBA(0x00000012);
        out->fill_sunken          = CUI_RGB(0xe4e4e9);
        out->fill_segment         = CUI_RGB(0xffffff);
        out->switch_off           = CUI_RGB(0xe3e3e8);
        out->switch_thumb         = CUI_RGB(0xffffff);
        out->separator            = CUI_RGB(0xe3e3e8);
        out->border_subtle        = CUI_RGB(0xd9d9df);
        out->border_strong        = CUI_RGB(0x86868e);
        out->text_primary         = CUI_RGB(0x1c1c1e);
        out->text_secondary       = CUI_RGB(0x5c5c64);
        out->text_tertiary        = CUI_RGB(0x6b6b73);
        out->text_disabled        = CUI_RGB(0xa8a8b0);
        out->accent               = CUI_RGB(0x0067c0);
        out->accent_hover         = CUI_RGB(0x1a75c8);
        out->accent_pressed       = CUI_RGB(0x005aa8);
        out->accent_disabled      = CUI_RGB(0xa9c8e6);
        out->on_accent            = CUI_RGB(0xffffff);
        out->accent_text          = CUI_RGB(0x005fb8);
        out->focus_ring           = CUI_RGB(0x0067c0);
        out->success              = CUI_RGB(0x2a9d44);
        out->success_text         = CUI_RGB(0x1a7f37);
        out->warning              = CUI_RGB(0xb27500);
        out->warning_text         = CUI_RGB(0x8a5a00);
        out->warning_subtle       = CUI_RGB(0xfbf1dc);
        out->danger               = CUI_RGB(0xd1242f);
        out->danger_text          = CUI_RGB(0xc42b1c);
        out->on_danger            = CUI_RGB(0xffffff);
        out->close_hover          = CUI_RGB(0xc42b1c);
        out->live                 = CUI_RGB(0xd9480f);
        out->live_text            = CUI_RGB(0xb54708);
        out->live_subtle          = CUI_RGB(0xfdebe1);
        out->ring_track           = CUI_RGB(0xe6e6eb);
        out->art_body             = CUI_RGB(0xffffff);
        out->art_shade            = CUI_RGB(0xe2e2e7);
        out->art_line             = CUI_RGB(0xb4b4bc);
        out->art_tip              = CUI_RGB(0xd3d3d9);
        out->art_detail           = CUI_RGB(0x3a3a40);
        out->art_metal            = CUI_RGB(0xc9cbd1);
        out->shadow_card          = CUI_RGBA(0x0000000f);
        out->shadow_flyout        = CUI_RGBA(0x00000024);
    } else {
        out->bg_window            = CUI_RGB(0x1c1c1f);
        out->surface_card         = CUI_RGB(0x2a2a2e);
        out->surface_card_hover   = CUI_RGB(0x313136);
        out->surface_card_pressed = CUI_RGB(0x27272b);
        out->surface_flyout       = CUI_RGB(0x2c2c30);
        out->fill_control         = CUI_RGB(0x3a3a3f);
        out->fill_control_hover   = CUI_RGB(0x444449);
        out->fill_control_pressed = CUI_RGB(0x333338);
        out->fill_subtle_hover    = CUI_RGBA(0xffffff0f);
        out->fill_subtle_pressed  = CUI_RGBA(0xffffff0a);
        out->fill_sunken          = CUI_RGB(0x1f1f23);
        out->fill_segment         = CUI_RGB(0x48484e);
        out->switch_off           = CUI_RGB(0x3a3a3f);
        out->switch_thumb         = CUI_RGB(0xffffff);
        out->separator            = CUI_RGB(0x38383d);
        out->border_subtle        = CUI_RGB(0x3a3a40);
        out->border_strong        = CUI_RGB(0x8a8a93);
        out->text_primary         = CUI_RGB(0xf5f5f7);
        out->text_secondary       = CUI_RGB(0xb2b2ba);
        out->text_tertiary        = CUI_RGB(0x9a9aa3);
        out->text_disabled        = CUI_RGB(0x5f5f67);
        out->accent               = CUI_RGB(0x5aa9ff);
        out->accent_hover         = CUI_RGB(0x78b9ff);
        out->accent_pressed       = CUI_RGB(0x4596f0);
        out->accent_disabled      = CUI_RGB(0x2b4565);
        out->on_accent            = CUI_RGB(0x001b3d);
        out->accent_text          = CUI_RGB(0x78b9ff);
        out->focus_ring           = CUI_RGB(0x78b9ff);
        out->success              = CUI_RGB(0x3fb950);
        out->success_text         = CUI_RGB(0x5fd46f);
        out->warning              = CUI_RGB(0xe3a008);
        out->warning_text         = CUI_RGB(0xf2b84b);
        out->warning_subtle       = CUI_RGB(0x3d3220);
        out->danger               = CUI_RGB(0xff5c55);
        out->danger_text          = CUI_RGB(0xff7b72);
        out->on_danger            = CUI_RGB(0x001b3d);
        out->close_hover          = CUI_RGB(0xc42b1c);
        out->live                 = CUI_RGB(0xff8a3d);
        out->live_text            = CUI_RGB(0xffa060);
        out->live_subtle          = CUI_RGB(0x40271a);
        out->ring_track           = CUI_RGB(0x3a3a40);
        out->art_body             = CUI_RGB(0xececf0);
        out->art_shade            = CUI_RGB(0xc4c4cb);
        out->art_line             = CUI_RGB(0x7d7d86);
        out->art_tip              = CUI_RGB(0xa9a9b1);
        out->art_detail           = CUI_RGB(0x2a2a2e);
        out->art_metal            = CUI_RGB(0x9ea0a8);
        out->shadow_card          = CUI_TRANSPARENT;
        out->shadow_flyout        = CUI_RGBA(0x00000080);
    }

    if (use_accent && ramp) {
        pick_accent(ramp, dark, out);
    }
}

void wp_theme_apply_cui(cui_ctx *ui, const wp_ui_palette_t *pal, bool load_system_fonts) {
    if (!ui || !pal) return;
    cui_set_theme(ui, pal->dark ? CUI_THEME_DARK : CUI_THEME_LIGHT);
    cui_theme *t = cui_theme_get(ui);
    if (!t) return;

    t->colors[CUI_TOKEN_BACKGROUND]          = pal->bg_window;
    t->colors[CUI_TOKEN_SURFACE]             = pal->surface_card;
    t->colors[CUI_TOKEN_SURFACE_RAISED]      = pal->surface_flyout;
    t->colors[CUI_TOKEN_SURFACE_MUTED]       = pal->fill_sunken;
    t->colors[CUI_TOKEN_FOREGROUND]          = pal->text_primary;
    t->colors[CUI_TOKEN_TEXT_SECONDARY]      = pal->text_secondary;
    t->colors[CUI_TOKEN_TEXT_MUTED]          = pal->text_tertiary;
    t->colors[CUI_TOKEN_BORDER]              = pal->separator;
    t->colors[CUI_TOKEN_BORDER_SUBTLE]       = pal->border_subtle;
    t->colors[CUI_TOKEN_BORDER_STRONG]       = pal->border_strong;
    t->colors[CUI_TOKEN_ACCENT]              = pal->accent;
    t->colors[CUI_TOKEN_ACCENT_STRONG]       = pal->accent_pressed;
    t->colors[CUI_TOKEN_ACCENT_SUBTLE]       = cui_alpha(pal->accent, 0.16f);
    t->colors[CUI_TOKEN_ACCENT_FOREGROUND]   = pal->on_accent;
    t->colors[CUI_TOKEN_SUCCESS]             = pal->success;
    t->colors[CUI_TOKEN_WARNING]             = pal->warning;
    t->colors[CUI_TOKEN_DANGER]              = pal->danger;
    t->colors[CUI_TOKEN_INFO]                = pal->accent_text;
    t->colors[CUI_TOKEN_CONTROL_ON]          = pal->accent;
    t->colors[CUI_TOKEN_CONTROL_GLYPH]       = pal->on_accent;
    t->colors[CUI_TOKEN_CONTROL_TRACK]       = pal->switch_off;
    t->colors[CUI_TOKEN_CONTROL_TRACK_HOVER] = pal->fill_control_hover;
    t->colors[CUI_TOKEN_CONTROL_THUMB]       = pal->switch_thumb;
    t->colors[CUI_TOKEN_CONTROL_THUMB_ON]    = pal->switch_thumb;
    t->colors[CUI_TOKEN_HOVER]               = pal->fill_subtle_hover;
    t->colors[CUI_TOKEN_ACTIVE]              = pal->fill_subtle_pressed;
    t->colors[CUI_TOKEN_FOCUS_RING]          = pal->focus_ring;

    t->radius_control = 8.0f;
    t->radius_panel   = 12.0f;
    t->radius_surface = 12.0f;
    t->control_sm     = 28.0f;
    t->control_md     = 32.0f;
    t->control_lg     = 40.0f;
    t->text_xs        = 11.0f;
    t->text_sm        = 12.0f;
    t->text_body      = 14.0f;
    t->text_lg        = 15.0f;
    t->heading[0]     = 28.0f;
    t->heading[1]     = 20.0f;
    t->heading[2]     = 16.0f;
    t->heading[3]     = 14.0f;

    if (load_system_fonts) {
        cui_font reg = cui_font_load_file(ui, "C:\\Windows\\Fonts\\segoeui.ttf");
        cui_font semi = cui_font_load_file(ui, "C:\\Windows\\Fonts\\seguisb.ttf");
        if (reg >= 0) {
            cui_font_set_role(ui, CUI_FONT_BODY, reg);
        }
        if (semi >= 0) {
            cui_font_set_role(ui, CUI_FONT_MEDIUM, semi);
            cui_font_set_role(ui, CUI_FONT_DISPLAY, semi);
        } else if (reg >= 0) {
            cui_font_set_role(ui, CUI_FONT_MEDIUM, reg);
            cui_font_set_role(ui, CUI_FONT_DISPLAY, reg);
        }
    }
}
