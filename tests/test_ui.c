#include "common/win32_sync.h"
#include "ui/theme.h"
#include "ui/art.h"
#include "ui/tray_icon.h"
#include "ui/sounds.h"
#include "ui/hotkeys.h"
#include "ui/ui_state.h"
#include "cui/cui_render.h"
#include <psapi.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "  [FAIL] %s (line %d)\n", (msg), __LINE__); \
        g_failures++; \
    } \
} while (0)

static void test_theme_and_accent(void) {
    wp_ui_palette_t light, dark, acc;
    wp_theme_build(false, false, NULL, &light);
    wp_theme_build(true, false, NULL, &dark);
    CHECK(!light.dark && dark.dark, "light/dark flags");
    CHECK(wp_color_contrast(light.text_primary, light.bg_window) > 7.0, "light text contrast");
    CHECK(wp_color_contrast(dark.text_primary, dark.bg_window) > 7.0, "dark text contrast");
    CHECK(wp_color_contrast(light.on_accent, light.accent) >= 3.0, "light accent contrast");
    CHECK(wp_color_contrast(dark.on_accent, dark.accent) >= 3.0, "dark accent contrast");

    wp_accent_ramp_t ramp = {
        CUI_RGB(0x002050), CUI_RGB(0x003980), CUI_RGB(0x0052B4),
        CUI_RGB(0x0078D4), CUI_RGB(0x429CE3), CUI_RGB(0x88C4F0),
        CUI_RGB(0xC7E3F9)
    };
    wp_theme_build(true, true, &ramp, &acc);
    CHECK(wp_color_contrast(acc.on_accent, acc.accent) >= 3.0, "custom accent contrast");
    printf("[PASS] theme_and_accent\n");
}

static void test_tray_icon_render(void) {
    static const int sizes[4] = { 16, 20, 24, 32 };
    static const wp_tray_device_t devs[3] = { WP_TRAY_BUDS, WP_TRAY_CASE, WP_TRAY_MAX };
    int rendered = 0;
    for (int si = 0; si < 4; si++) {
        for (int lt = 0; lt < 2; lt++) {
            for (int di = 0; di < 3; di++) {
                wp_tray_glyph_t g;
                memset(&g, 0, sizeof(g));
                g.size = sizes[si];
                g.light_taskbar = (lt != 0);
                g.connected = true;
                g.device = devs[di];
                g.level = (di == 1) ? 12 : 78;
                g.charging = (di == 2);
                g.mic = (si & 1) != 0;
                HICON icon = wp_tray_icon_render(&g);
                CHECK(icon != NULL, "wp_tray_icon_render");
                if (icon) {
                    DestroyIcon(icon);
                    rendered++;
                }
            }
        }
    }
    CHECK(rendered == 24, "all 24 tray icon combos rendered");
    printf("[PASS] tray_icon_render (%d HICONs)\n", rendered);
}

static void test_sounds_synth(void) {
    for (int c = 0; c < WP_CUE_COUNT; c++) {
        float *pcm = NULL;
        size_t frames = 0;
        bool ok = wp_sounds_render_cue((wp_sound_cue_t)c, 48000, &pcm, &frames);
        CHECK(ok && pcm != NULL && frames > 1000, "sound cue synthesized");
        if (ok && pcm) {
            float peak = 0.0f;
            bool finite_ok = true;
            for (size_t i = 0; i < frames * 2; i++) {
                float v = pcm[i];
                if (!isfinite(v)) { finite_ok = false; break; }
                float av = fabsf(v);
                if (av > peak) peak = av;
            }
            CHECK(finite_ok, "sound samples finite");
            CHECK(peak > 0.05f && peak <= 0.27f, "sound peak normalized ~0.25");
            free(pcm);
        }
    }
    printf("[PASS] sounds_synth (%d cues)\n", (int)WP_CUE_COUNT);
}

typedef struct mock_hk_reg {
    int count;
    int ids[64];
    uint32_t mods[64];
    uint32_t vks[64];
    bool fail_vk_z;
} mock_hk_reg_t;

static bool mock_reg(void *ctx, int id, uint32_t mods, uint32_t vk) {
    mock_hk_reg_t *m = (mock_hk_reg_t *)ctx;
    if (m->fail_vk_z && vk == 'Z') return false;
    if (m->count < 64) {
        m->ids[m->count] = id;
        m->mods[m->count] = mods;
        m->vks[m->count] = vk;
        m->count++;
    }
    return true;
}

static void mock_unreg(void *ctx, int id) {
    mock_hk_reg_t *m = (mock_hk_reg_t *)ctx;
    for (int i = 0; i < m->count; i++) {
        if (m->ids[i] == id) {
            m->ids[i] = m->ids[--m->count];
            m->mods[i] = m->mods[m->count];
            m->vks[i] = m->vks[m->count];
            return;
        }
    }
}

static void test_hotkeys_logic(void) {
    mock_hk_reg_t mock;
    memset(&mock, 0, sizeof(mock));
    mock.fail_vk_z = true;

    wp_hotkey_reg_iface_t iface = { mock_reg, mock_unreg, &mock };
    wp_hotkeys_t *hk = wp_hotkeys_create(&iface);
    CHECK(hk != NULL, "wp_hotkeys_create");

    /* Defaults check. */
    wp_hotkey_config_t empty, eff;
    wp_hotkey_config_init_default(&empty);
    wp_hotkeys_effective(&empty, &eff);
    CHECK(eff.binding_count == 4, "default binding count == 4");
    wp_hotkeys_apply(hk, &eff);
    CHECK(wp_hotkeys_status_of(hk, "noise.cycle") == WP_HK_OK, "noise.cycle OK");
    CHECK(wp_hotkeys_status_of(hk, "lowLatencyMic.on") == WP_HK_TOGGLE, "lowLatencyMic toggle");
    CHECK(wp_hotkeys_status_of(hk, "lowLatencyMic.off") == WP_HK_TOGGLE, "lowLatencyMic off toggle");
    wp_hotkey_config_free(&eff);

    /* Conflict, reserved, taken. */
    wp_hotkey_config_t cfg;
    wp_hotkey_config_init_default(&cfg);
    cfg.has_bindings = true;
    static const struct { const char *a; int vk; int mods; } test_b[] = {
        { "noise.off",    'Q', WP_MOD_CTRL | WP_MOD_ALT },
        { "mic.standard", 'Q', WP_MOD_CTRL | WP_MOD_ALT },
        { "mixer.on",     'A', WP_MOD_WIN | WP_MOD_SHIFT },
        { "window.toggle",'Z', WP_MOD_CTRL | WP_MOD_ALT }
    };
    cfg.binding_count = WP_ARRAY_LEN(test_b);
    cfg.bindings = (wp_hotkey_binding_t *)calloc(cfg.binding_count, sizeof(wp_hotkey_binding_t));
    for (size_t i = 0; i < cfg.binding_count; i++) {
        size_t len = strlen(test_b[i].a) + 1;
        cfg.bindings[i].action = (char *)malloc(len);
        memcpy(cfg.bindings[i].action, test_b[i].a, len);
        cfg.bindings[i].shortcut.vk = test_b[i].vk;
        cfg.bindings[i].shortcut.mods = test_b[i].mods;
    }
    wp_hotkeys_apply(hk, &cfg);
    CHECK(wp_hotkeys_status_of(hk, "noise.off") == WP_HK_CONFLICT, "noise+mic conflict");
    CHECK(wp_hotkeys_status_of(hk, "mixer.on") == WP_HK_RESERVED, "Win+Shift+A reserved");
    CHECK(wp_hotkeys_status_of(hk, "window.toggle") == WP_HK_TAKEN, "mock taken vk Z");

    wp_hotkeys_pause(hk, true);
    CHECK(mock.count == 0, "pause releases all registrations");
    wp_hotkeys_pause(hk, false);

    wp_hotkey_config_free(&cfg);
    wp_hotkeys_destroy(hk);
    printf("[PASS] hotkeys_logic\n");
}

static void test_keycaps_format(void) {
    char buf[64];
    wp_keycap_format_shortcut('N', WP_MOD_WIN | WP_MOD_ALT, 0, buf, sizeof(buf));
    CHECK(strstr(buf, "N") != NULL, "format contains N");
    CHECK(wp_keycap_is_punctuation(VK_OEM_COMMA), "comma is punctuation");
    wp_keycap_t mods[4];
    int n = wp_keycap_mods(WP_MOD_CTRL | WP_MOD_SHIFT, mods);
    CHECK(n == 2, "2 modifier keycaps");
    printf("[PASS] keycaps_format (%s)\n", buf);
}

static void fill_sample_model(wp_ui_model_t *m, bool dark) {
    memset(m, 0, sizeof(*m));
    wp_theme_build(dark, false, NULL, &m->pal);
    m->prefs = wp_ui_prefs_default();
    m->prefs.first_run_done = true;
    m->mic_cfg = wp_mic_config_default();
    m->mic_status = WP_MIC_LIVE;
    m->mixer_enabled = true;
    m->hk_sounds = true;
    m->hk_recording_idx = -1;
    m->selected_idx = 0;
    m->device_count = 1;

    wp_ui_device_view_t *d = &m->devices[0];
    d->address = 0xAABBCCDDEEFFULL;
    strcpy_s(d->name, sizeof(d->name), "AirPods Pro");
    strcpy_s(d->model_number, sizeof(d->model_number), "A3047");
    strcpy_s(d->model_name, sizeof(d->model_name), "AirPods Pro 2");
    d->art = WP_ART_PRO;
    strcpy_s(d->asset_id, sizeof(d->asset_id), "2420");
    strcpy_s(d->anim_id, sizeof(d->anim_id), "1420");
    d->stereo_mic = true;
    d->link_up = true;
    d->has_keys = true;
    d->attached = true;
    d->hd_voice_allowed = true;
    d->session_status = WP_SESSION_READY;
    d->capabilities = WP_CAP_LISTENING_MODE | WP_CAP_ADAPTIVE | WP_CAP_EAR_DETECTION |
                      WP_CAP_CONVERSATION_AWARENESS | WP_CAP_ONE_BUD_ANC |
                      WP_CAP_PERSONALIZED_VOLUME | WP_CAP_ALLOW_OFF | WP_CAP_MIC_SIDE |
                      WP_CAP_PRESS_SPEED | WP_CAP_HOLD_DURATION | WP_CAP_TONE_VOLUME |
                      WP_CAP_HEARING_AID | WP_CAP_HEART_RATE | WP_CAP_MEDIA_ASSIST;
    d->bat_left = 86;
    d->bat_right = 82;
    d->bat_case = 64;
    d->bat_headphone = -1;
    d->has_left_ear = true; d->left_ear = WP_EAR_IN_EAR;
    d->has_right_ear = true; d->right_ear = WP_EAR_IN_EAR;
    d->has_listening_mode = true; d->listening_mode = WP_LM_NC;
    d->has_ear_detection = true; d->ear_detection = true;
    d->has_conversation_awareness = true; d->conversation_awareness = true;
    d->has_allow_off = true; d->allow_off = true;
    d->has_stem_modes = true; d->stem_modes = WP_STEM_NC | WP_STEM_TRANSPARENCY | WP_STEM_ADAPTIVE;
    d->has_hearing_aid_enrolled = true; d->hearing_aid_enrolled = true;
    d->heart_rate_supported = true; d->heart_rate_status = WP_HR_STREAMING;
    d->has_heart_rate_bpm = true; d->heart_rate_bpm = 72;
    d->host = wp_host_settings_default();
    d->host.low_latency = true;

    m->mixer_count = 2;
    strcpy_s(m->mixer_devs[0].id, sizeof(m->mixer_devs[0].id), "in0");
    strcpy_s(m->mixer_devs[0].name, sizeof(m->mixer_devs[0].name), "Desk Microphone");
    m->mixer_devs[0].flow = WP_MIXER_INPUT;
    m->mixer_devs[0].state = WP_MIXER_ACTIVE;
    m->mixer_devs[0].picked = true;
    m->mixer_devs[0].volume = 75;
    strcpy_s(m->mixer_devs[1].id, sizeof(m->mixer_devs[1].id), "out0");
    strcpy_s(m->mixer_devs[1].name, sizeof(m->mixer_devs[1].name), "System Audio");
    m->mixer_devs[1].flow = WP_MIXER_OUTPUT;
    m->mixer_devs[1].state = WP_MIXER_ACTIVE;
    m->mixer_devs[1].volume = 100;

    m->hk[0].has_shortcut = true;
    m->hk[0].sc.vk = 'N';
    m->hk[0].sc.mods = WP_MOD_WIN | WP_MOD_ALT;
    m->hk[0].status = WP_HK_OK;
    strcpy_s(m->svc_detail, sizeof(m->svc_detail), "B3");
    m->update.status = WP_UPD_IDLE;
    strcpy_s(m->update.installed, sizeof(m->update.installed), "1.0.0");
    strcpy_s(m->update.available, sizeof(m->update.available), "0.4.6");
}

static int render_and_count_lit(cui_ctx *ui, cui_sw_renderer *sw, uint32_t *fb, int w, int h,
                                wp_ui_model_t *m, int kind) {
    cui_set_viewport(ui, (float)w, (float)h, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    wp_ui_actions_t noop;
    memset(&noop, 0, sizeof(noop));
    if (kind == 0) wp_ui_render_main(ui, m, &noop);
    else if (kind == 1) wp_ui_render_popup(ui, m, &noop);
    else wp_ui_render_osd(ui, m);
    cui_end_frame(ui);
    cui_sw_render(sw, cui_get_draw_data(ui), fb, w, h, w * 4, CUI_SW_BGRA);
    int lit = 0;
    for (int i = 0; i < w * h; i++) {
        if ((fb[i] & 0xFFFFFFu) != 0) lit++;
    }
    return lit;
}

static void test_cui_render_all_pages(void) {
    const int W = 400, H = 720;
    uint32_t *fb = (uint32_t *)calloc((size_t)(W * H), sizeof(uint32_t));
    CHECK(fb != NULL, "framebuffer alloc");

    cui_sw_renderer *sw = cui_sw_create();
    CHECK(sw != NULL, "cui_sw_create");
    cui_sw_set_incremental(sw, true);

    cui_ctx_desc desc = {0};
    desc.renderer = cui_sw_iface(sw);
    cui_ctx *ui = cui_create(&desc);
    CHECK(ui != NULL, "cui_create");

    wp_ui_model_t m;
    int checks = 0;
    for (int dark = 0; dark < 2; dark++) {
        fill_sample_model(&m, dark != 0);
        wp_theme_apply_cui(ui, &m.pal, false);

        /* All 14 main pages. */
        for (int p = 0; p < WP_PAGE_COUNT; p++) {
            m.page = (wp_ui_page_t)p;
            int lit = render_and_count_lit(ui, sw, fb, W, H, &m, 0);
            CHECK(lit > 1000, "main page lit pixels > 1000");
            checks++;
        }

        /* 4 single popup states + multi offer list. */
        static const wp_offer_state_t pstates[4] = {
            WP_OFFER_OFFER, WP_OFFER_CONNECTING, WP_OFFER_CONNECTED, WP_OFFER_BATTERY
        };
        m.offer_count = 1;
        strcpy_s(m.offers[0].name, sizeof(m.offers[0].name), "AirPods Pro");
        m.offers[0].model.art = "pro";
        m.offers[0].batteries.left.has_percent = true;
        m.offers[0].batteries.left.percent = 90;
        m.offers[0].batteries.right.has_percent = true;
        m.offers[0].batteries.right.percent = 88;
        m.offers[0].batteries.case_bat.has_percent = true;
        m.offers[0].batteries.case_bat.percent = 70;
        for (int s = 0; s < 4; s++) {
            m.offers[0].state = pstates[s];
            int lit = render_and_count_lit(ui, sw, fb, 320, 320, &m, 1);
            CHECK(lit > 1000, "popup state lit pixels > 1000");
            checks++;
        }
        m.offer_count = 2;
        m.offers[1] = m.offers[0];
        strcpy_s(m.offers[1].name, sizeof(m.offers[1].name), "AirPods Max");
        {
            int lit = render_and_count_lit(ui, sw, fb, 320, 320, &m, 1);
            CHECK(lit > 1000, "popup multi lit pixels > 1000");
            checks++;
        }

        /* 3 OSD states. */
        static const wp_osd_tone_t tones[3] = { WP_OSD_ON, WP_OSD_PENDING, WP_OSD_FAIL };
        for (int t = 0; t < 3; t++) {
            m.osd.icon = (t == 2) ? WP_ICO_WARNING : WP_ICO_NC_ANC;
            m.osd.tone = tones[t];
            m.osd.busy = (t == 1);
            strcpy_s(m.osd.title, sizeof(m.osd.title), "Noise control");
            strcpy_s(m.osd.detail, sizeof(m.osd.detail), "Noise Cancellation");
            int lit = render_and_count_lit(ui, sw, fb, 260, 74, &m, 2);
            CHECK(lit > 1000, "osd state lit pixels > 1000");
            checks++;
        }
    }

    wp_art_invalidate_ctx(ui);
    cui_destroy(ui);
    cui_sw_destroy(sw);
    free(fb);
    printf("[PASS] cui_render_all_pages (%d Light+Dark renders, incremental ON)\n", checks);
}

static bool query_mem_kb(SIZE_T *out_priv_kb, SIZE_T *out_ws_kb) {
    PROCESS_MEMORY_COUNTERS_EX pmc;
    memset(&pmc, 0, sizeof(pmc));
    pmc.cb = sizeof(pmc);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof(pmc))) {
        return false;
    }
    *out_priv_kb = pmc.PrivateUsage / 1024;
    *out_ws_kb = pmc.WorkingSetSize / 1024;
    return true;
}

static void render_and_dump_png(cui_ctx *ui, cui_sw_renderer *sw, uint32_t *fb, int w, int h,
                                wp_ui_model_t *m, int kind, const char *path) {
    cui_set_viewport(ui, (float)w, (float)h, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    wp_ui_actions_t noop;
    memset(&noop, 0, sizeof(noop));
    if (kind == 0) wp_ui_render_main(ui, m, &noop);
    else if (kind == 1) wp_ui_render_popup(ui, m, &noop);
    else wp_ui_render_osd(ui, m);
    cui_end_frame(ui);
    cui_sw_render(sw, cui_get_draw_data(ui), fb, w, h, w * 4, CUI_SW_RGBA);
    bool ok = cui_write_png(path, fb, w, h, w * 4);
    CHECK(ok, "cui_write_png succeeded");
}

typedef struct anim_test_p {
    wp_art_id_t art;
    const char *anim_id;
    const char *asset_id;
    double t;
    const wp_ui_palette_t *pal;
    bool used_anim;
} anim_test_p_t;

static void paint_anim_test(cui_ctx *ui, cui_rect r, void *user) {
    anim_test_p_t *p = (anim_test_p_t *)user;
    p->used_anim = wp_draw_model_anim(ui, p->art, p->anim_id, p->asset_id, p->t, r, p->pal);
}

typedef struct art_test_p {
    wp_art_id_t art;
    const char *asset_id;
    const wp_ui_palette_t *pal;
} art_test_p_t;

static void paint_art_test(cui_ctx *ui, cui_rect r, void *user) {
    const art_test_p_t *p = (const art_test_p_t *)user;
    wp_draw_model_art(ui, p->art, p->asset_id, r, p->pal);
}

static void test_model_assets_and_anim(void) {
    CHECK(wp_art_has_anim(WP_ART_PRO, "1420"), "anim 1420 (Pro 2) available");
    CHECK(wp_art_has_anim(WP_ART_PRO, "0e20"), "anim 0e20 (Pro 1) available");
    CHECK(wp_art_has_anim(WP_ART_PRO, "2720"), "anim 2720 (Pro 3) available");
    CHECK(wp_art_has_anim(WP_ART_AIRPODS, "0f20"), "anim 0f20 (AirPods 2) available");
    CHECK(wp_art_has_anim(WP_ART_AIRPODS4, "1320"), "anim 1320 (AirPods 3) available");
    CHECK(wp_art_has_anim(WP_ART_AIRPODS4, "1920"), "anim 1920 (AirPods 4) available");
    CHECK(wp_art_has_anim(WP_ART_MAX, "0a20"), "anim 0a20 (Max) available");
    CHECK(!wp_art_has_anim(WP_ART_EMPTY, NULL), "WP_ART_EMPTY has no anim");

    const int W = 220, H = 120;
    uint32_t *fb0 = (uint32_t *)calloc((size_t)(W * H), sizeof(uint32_t));
    uint32_t *fb1 = (uint32_t *)calloc((size_t)(W * H), sizeof(uint32_t));
    CHECK(fb0 != NULL && fb1 != NULL, "anim test fb alloc");

    cui_sw_renderer *sw = cui_sw_create();
    CHECK(sw != NULL, "anim test sw create");
    cui_ctx_desc desc = {0};
    desc.renderer = cui_sw_iface(sw);
    cui_ctx *ui = cui_create(&desc);
    CHECK(ui != NULL, "anim test cui create");

    wp_ui_palette_t dark, light;
    wp_theme_build(true, false, NULL, &dark);
    wp_theme_build(false, false, NULL, &light);
    wp_theme_apply_cui(ui, &dark, false);

    /* Render animation frame at t=0.0s (frame 0) and t=1.0s (frame 30). */
    anim_test_p_t p0 = { WP_ART_AIRPODS4, "1320", "1320", 0.0, &dark, false };
    cui_set_viewport(ui, (float)W, (float)H, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    (void)cui_canvas(ui, "anim_t", CUI_PX((float)W), CUI_PX((float)H), paint_anim_test, &p0, sizeof(p0));
    cui_end_frame(ui);
    cui_sw_render(sw, cui_get_draw_data(ui), fb0, W, H, W * 4, CUI_SW_RGBA);

    anim_test_p_t p1 = { WP_ART_AIRPODS4, "1320", "1320", 1.0, &dark, false };
    cui_set_viewport(ui, (float)W, (float)H, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    (void)cui_canvas(ui, "anim_t", CUI_PX((float)W), CUI_PX((float)H), paint_anim_test, &p1, sizeof(p1));
    cui_end_frame(ui);
    cui_sw_render(sw, cui_get_draw_data(ui), fb1, W, H, W * 4, CUI_SW_RGBA);

    CHECK(memcmp(fb0, fb1, (size_t)(W * H) * sizeof(uint32_t)) != 0,
          "animation frame at t=1.0 differs from t=0.0");

    /* Also exercise static model PNG rendering in Light and Dark themes. */
    static const char *const ids[] = { "0220", "0f20", "1320", "1920", "1b20", "3020", "0e20", "1420", "2420", "2720", "0a20", "1f20" };
    for (size_t i = 0; i < WP_ARRAY_LEN(ids); i++) {
        art_test_p_t ap = { WP_ART_PRO, ids[i], (i & 1) ? &light : &dark };
        cui_set_viewport(ui, (float)W, (float)H, 1.0f);
        cui_begin_frame(ui, 1.0f / 60.0f);
        (void)cui_canvas(ui, "art_t", CUI_PX((float)W), CUI_PX((float)H), paint_art_test, &ap, sizeof(ap));
        cui_end_frame(ui);
        cui_sw_render(sw, cui_get_draw_data(ui), fb0, W, H, W * 4, CUI_SW_RGBA);
    }

    wp_art_invalidate_ctx(ui);
    cui_destroy(ui);
    cui_sw_destroy(sw);
    free(fb0);
    free(fb1);
    printf("[PASS] model_assets_and_anim (12 PNGs + 7 WPA packs, frame advance verified)\n");
}

static void test_idle_memory_and_zero_ai_dlls(const char *dump_dir) {
    static const wchar_t *const ai_dlls[] = {
        L"onnxruntime.dll",
        L"deepfilter.dll",
        L"rnnoise.dll",
        L"webrtc_apm.dll",
        L"avcodec-61.dll"
    };
    for (size_t i = 0; i < WP_ARRAY_LEN(ai_dlls); i++) {
        CHECK(GetModuleHandleW(ai_dlls[i]) == NULL, "AI/codec DLL not loaded while idle");
    }

    SIZE_T priv_before = 0, ws_before = 0;
    SIZE_T priv_active = 0, ws_active = 0;
    SIZE_T priv_after = 0, ws_after = 0;
    CHECK(query_mem_kb(&priv_before, &ws_before), "query mem before");

    const int W = 400, H = 720;
    uint32_t *fb = (uint32_t *)calloc((size_t)(W * H), sizeof(uint32_t));
    CHECK(fb != NULL, "mem test fb alloc");
    cui_sw_renderer *sw = cui_sw_create();
    CHECK(sw != NULL, "mem test cui_sw_create");
    cui_ctx_desc desc = {0};
    desc.renderer = cui_sw_iface(sw);
    cui_ctx *ui = cui_create(&desc);
    CHECK(ui != NULL, "mem test cui_create");

    wp_ui_model_t m;
    fill_sample_model(&m, false);
    wp_theme_apply_cui(ui, &m.pal, false);
    for (int p = 0; p < WP_PAGE_COUNT; p++) {
        m.page = (wp_ui_page_t)p;
        (void)render_and_count_lit(ui, sw, fb, W, H, &m, 0);
    }

    if (dump_dir && dump_dir[0]) {
        CreateDirectoryA(dump_dir, NULL);
        char path[MAX_PATH];

        fill_sample_model(&m, false);
        m.update.available[0] = '\0';
        m.device_count = 1;
        wp_theme_apply_cui(ui, &m.pal, false);
        m.page = WP_PAGE_HOME;
        snprintf(path, sizeof(path), "%s\\home-light.png", dump_dir);
        render_and_dump_png(ui, sw, fb, W, H, &m, 0, path);

        fill_sample_model(&m, true);
        m.update.available[0] = '\0';
        m.device_count = 1;
        wp_theme_apply_cui(ui, &m.pal, false);
        m.page = WP_PAGE_HOME;
        snprintf(path, sizeof(path), "%s\\home-dark.png", dump_dir);
        render_and_dump_png(ui, sw, fb, W, H, &m, 0, path);

        m.page = WP_PAGE_MIC_MODES;
        snprintf(path, sizeof(path), "%s\\mic-modes-dark.png", dump_dir);
        render_and_dump_png(ui, sw, fb, W, H, &m, 0, path);

        m.page = WP_PAGE_HOTKEYS;
        snprintf(path, sizeof(path), "%s\\hotkeys-dark.png", dump_dir);
        render_and_dump_png(ui, sw, fb, W, H, &m, 0, path);

        m.offer_count = 1;
        strcpy_s(m.offers[0].name, sizeof(m.offers[0].name), "AirPods Pro");
        m.offers[0].model.art = "pro";
        m.offers[0].model.asset_id = "2420";
        m.offers[0].model.anim_id = "1420";
        m.offers[0].state = WP_OFFER_OFFER;
        m.offers[0].batteries.left.has_percent = true;
        m.offers[0].batteries.left.percent = 90;
        m.offers[0].batteries.right.has_percent = true;
        m.offers[0].batteries.right.percent = 88;
        m.offers[0].batteries.case_bat.has_percent = true;
        m.offers[0].batteries.case_bat.percent = 70;
        snprintf(path, sizeof(path), "%s\\popup-dark.png", dump_dir);
        render_and_dump_png(ui, sw, fb, 320, 386, &m, 1, path);

        fill_sample_model(&m, false);
        wp_theme_apply_cui(ui, &m.pal, false);
        m.offer_count = 1;
        strcpy_s(m.offers[0].name, sizeof(m.offers[0].name), "AirPods");
        m.offers[0].model.art = "airpods4";
        m.offers[0].model.asset_id = "1320";
        m.offers[0].model.anim_id = "1320";
        m.offers[0].state = WP_OFFER_CONNECTED;
        m.offers[0].batteries.left.has_percent = true;
        m.offers[0].batteries.left.percent = 69;
        m.offers[0].batteries.left.status = WP_BAT_CHARGING;
        m.offers[0].batteries.right.has_percent = true;
        m.offers[0].batteries.right.percent = 70;
        m.offers[0].batteries.right.status = WP_BAT_CHARGING;
        m.offers[0].batteries.case_bat.has_percent = true;
        m.offers[0].batteries.case_bat.percent = 18;
        m.offers[0].batteries.case_bat.status = WP_BAT_CHARGING;
        snprintf(path, sizeof(path), "%s\\popup-connected-light.png", dump_dir);
        render_and_dump_png(ui, sw, fb, 320, 356, &m, 1, path);

        m.osd.icon = WP_ICO_NC_ANC;
        m.osd.tone = WP_OSD_ON;
        m.osd.busy = false;
        strcpy_s(m.osd.title, sizeof(m.osd.title), "Noise control");
        strcpy_s(m.osd.detail, sizeof(m.osd.detail), "Noise Cancellation");
        snprintf(path, sizeof(path), "%s\\osd-dark.png", dump_dir);
        render_and_dump_png(ui, sw, fb, 260, 74, &m, 2, path);
        fill_sample_model(&m, false);
        m.update.available[0] = '\0';
        m.device_count = 1;
        wp_theme_apply_cui(ui, &m.pal, false);
        m.page = WP_PAGE_HOME;
        m.devices[0].art = WP_ART_AIRPODS;
        strcpy_s(m.devices[0].asset_id, sizeof(m.devices[0].asset_id), "0f20");
        strcpy_s(m.devices[0].anim_id, sizeof(m.devices[0].anim_id), "0f20");
        strcpy_s(m.devices[0].name, sizeof(m.devices[0].name), "AirPods");
        strcpy_s(m.devices[0].model_name, sizeof(m.devices[0].model_name), "AirPods 2");
        snprintf(path, sizeof(path), "%s\\home-airpods-light.png", dump_dir);
        render_and_dump_png(ui, sw, fb, W, H, &m, 0, path);

        m.devices[0].art = WP_ART_AIRPODS4;
        strcpy_s(m.devices[0].asset_id, sizeof(m.devices[0].asset_id), "1320");
        strcpy_s(m.devices[0].anim_id, sizeof(m.devices[0].anim_id), "1320");
        strcpy_s(m.devices[0].name, sizeof(m.devices[0].name), "AirPods");
        strcpy_s(m.devices[0].model_name, sizeof(m.devices[0].model_name), "AirPods 3");
        snprintf(path, sizeof(path), "%s\\home-airpods4-light.png", dump_dir);
        render_and_dump_png(ui, sw, fb, W, H, &m, 0, path);

        m.devices[0].art = WP_ART_MAX;
        strcpy_s(m.devices[0].asset_id, sizeof(m.devices[0].asset_id), "0a20");
        strcpy_s(m.devices[0].anim_id, sizeof(m.devices[0].anim_id), "0a20");
        m.devices[0].single_battery = true;
        m.devices[0].bat_headphone = 85;
        strcpy_s(m.devices[0].name, sizeof(m.devices[0].name), "AirPods Max");
        strcpy_s(m.devices[0].model_name, sizeof(m.devices[0].model_name), "AirPods Max 1");
        snprintf(path, sizeof(path), "%s\\home-max-light.png", dump_dir);
        render_and_dump_png(ui, sw, fb, W, H, &m, 0, path);
    }

    CHECK(query_mem_kb(&priv_active, &ws_active), "query mem active");

    wp_art_invalidate_ctx(ui);
    cui_destroy(ui);
    cui_sw_destroy(sw);
    free(fb);

    CHECK(query_mem_kb(&priv_after, &ws_after), "query mem after");
    CHECK(priv_after <= priv_active, "private bytes released after destroy");
    CHECK(ws_after <= ws_active, "working set released after destroy");

    printf("[PASS] idle_memory_and_zero_ai_dlls (priv: %llu->%llu->%llu KB, ws: %llu->%llu->%llu KB%s)\n",
           (unsigned long long)priv_before, (unsigned long long)priv_active, (unsigned long long)priv_after,
           (unsigned long long)ws_before, (unsigned long long)ws_active, (unsigned long long)ws_after,
           (dump_dir && dump_dir[0]) ? ", 10 PNGs dumped" : "");
}

int main(int argc, char **argv) {
    const char *dump_dir = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dump-png") == 0 && i + 1 < argc) {
            dump_dir = argv[++i];
        }
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    test_theme_and_accent();
    test_tray_icon_render();
    test_sounds_synth();
    test_hotkeys_logic();
    test_keycaps_format();
    test_cui_render_all_pages();
    test_model_assets_and_anim();
    test_idle_memory_and_zero_ai_dlls(dump_dir);
    if (g_failures == 0) {
        printf("\nALL PHASE 4 UI TESTS PASSED.\n");
        return 0;
    }
    fprintf(stderr, "\n%d TEST(S) FAILED.\n", g_failures);
    return 1;
}
