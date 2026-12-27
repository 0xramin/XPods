#include "common/win32_sync.h"
#include "common/log.h"
#include "common/pipe_proto.h"
#include "core/mac.h"
#include "core/models.h"
#include "core/device_state.h"
#include "core/aap.h"
#include "core/settings.h"
#include "core/service_pipes.h"
#include "core/service_status.h"
#include "core/aap_session.h"
#include "nearby/proximity.h"
#include <process.h>

static int g_failures = 0;

static void check_impl(bool cond, const char *expr, int line) {
    if (!cond) {
        fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        g_failures++;
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

/* ---- 1. MAC helpers ---- */
static void test_mac(void) {
    uint64_t addr = 0;
    char fmt[13];

    CHECK(wp_mac_try_parse("40DA5C668CB3", &addr));
    CHECK(addr == 0x40DA5C668CB3ULL);
    wp_mac_format(addr, fmt);
    CHECK(strcmp(fmt, "40DA5C668CB3") == 0);

    CHECK(wp_mac_try_parse("40:da:5c:66:8c:b3", &addr));
    CHECK(addr == 0x40DA5C668CB3ULL);
    CHECK(wp_mac_try_parse("40-DA-5C-66-8C-B3", &addr));
    CHECK(addr == 0x40DA5C668CB3ULL);

    CHECK(!wp_mac_try_parse("40DA5C668CB", &addr));
    CHECK(!wp_mac_try_parse("40DA5C668CB30", &addr));
    CHECK(!wp_mac_try_parse("40DA5C668CBZ", &addr));
    CHECK(!wp_mac_try_parse("", &addr));

    CHECK(wp_mac_try_parse_interface_path_w(
        L"BTHENUM\\{74EC2172-0BAD-4D01-8F77-997B2BE0722A}_VID&0001004C_PID&2024\\7&1A2B&0&40DA5C668CB3_C00000000",
        &addr));
    CHECK(addr == 0x40DA5C668CB3ULL);
    CHECK(wp_mac_try_parse_interface_path_w(L"foo&aabbccddeeff_c000", &addr));
    CHECK(addr == 0xAABBCCDDEEFFULL);
    CHECK(!wp_mac_try_parse_interface_path_w(L"BTHENUM\\DEV_40DA5C668CB3\\123", &addr));

    printf("[PASS] mac\n");
}

/* ---- 2. Models table ---- */
static void test_models(void) {
    const wp_airpods_model_t *unk = wp_model_unknown();
    CHECK(unk && strcmp(unk->name, "AirPods") == 0 && unk->stereo_mic && !unk->single_battery);

    CHECK(wp_model_from_proximity_id(0x2002) && strcmp(wp_model_from_proximity_id(0x2002)->name, "AirPods 1") == 0);
    CHECK(wp_model_from_proximity_id(0x200F) && strcmp(wp_model_from_proximity_id(0x200F)->name, "AirPods 2") == 0);
    CHECK(wp_model_from_proximity_id(0x2013) && strcmp(wp_model_from_proximity_id(0x2013)->name, "AirPods 3") == 0);
    CHECK(wp_model_from_proximity_id(0x2019) && strcmp(wp_model_from_proximity_id(0x2019)->name, "AirPods 4") == 0);
    CHECK(wp_model_from_proximity_id(0x201B) && strcmp(wp_model_from_proximity_id(0x201B)->name, "AirPods 4 (ANC)") == 0);
    CHECK(wp_model_from_proximity_id(0x2036) && strcmp(wp_model_from_proximity_id(0x2036)->name, "AirPods 5") == 0);
    CHECK(wp_model_from_proximity_id(0x200E) && strcmp(wp_model_from_proximity_id(0x200E)->name, "AirPods Pro 1") == 0);
    CHECK(wp_model_from_proximity_id(0x2024) && strcmp(wp_model_from_proximity_id(0x2024)->name, "AirPods Pro 2") == 0);
    CHECK(wp_model_from_proximity_id(0x2027) && (wp_model_from_proximity_id(0x2027)->capabilities & WP_CAP_HEART_RATE) != 0);
    CHECK(wp_model_from_proximity_id(0x200A) && wp_model_from_proximity_id(0x200A)->single_battery);
    CHECK(wp_model_from_proximity_id(0xFFFF) == NULL);

    CHECK(wp_model_from_number("a3047") && strcmp(wp_model_from_number("a3047")->name, "AirPods Pro 2") == 0);
    CHECK(wp_model_from_number("A3454") && wp_model_from_number("A3454")->single_battery && wp_model_from_number("A3454")->stereo_mic);
    CHECK(wp_model_number_of(0x2024) && strcmp(wp_model_number_of(0x2024), "A2931") == 0);

    CHECK(!wp_model_has_stereo_mic("A2084")); /* Pro 1 (H1) */
    CHECK(!wp_model_has_stereo_mic("A2096")); /* Max 1 (H1) */
    CHECK(wp_model_has_stereo_mic("A2931"));  /* Pro 2 (H2) */
    CHECK(wp_model_has_stereo_mic("UNKNOWN"));
    CHECK(wp_svc_status_hd_voice_allowed("A2084"));
    CHECK(!wp_svc_status_hd_voice_allowed("A2931"));

    printf("[PASS] models\n");
}

/* ---- 3. DeviceState ---- */
static void test_device_state(void) {
    wp_device_state_t s;
    wp_pod_settings_t fb;
    memset(&fb, 0, sizeof(fb));
    fb.has_tone_volume = true;
    fb.tone_volume = 55;
    wp_device_state_init(&s, WP_CAP_EAR_DETECTION, WP_CAP_LISTENING_MODE, &fb);
    CHECK(s.capabilities == (WP_CAP_EAR_DETECTION | WP_CAP_LISTENING_MODE));
    CHECK(wp_ds_observe(&s, WP_CAP_ADAPTIVE) == WP_CHG_CAPABILITIES);
    CHECK((s.capabilities & WP_CAP_ADAPTIVE) != 0);

    /* 0x08 bud role wins over 0x04 battery order */
    s.has_primary_ear = true;
    s.primary_ear = WP_EAR_IN_EAR;
    s.has_secondary_ear = true;
    s.secondary_ear = WP_EAR_IN_CASE;
    CHECK(wp_ds_set_primary_pod(&s, WP_AAP_COMP_LEFT, false) == WP_CHG_EAR);
    wp_ear_status_t le = WP_EAR_UNKNOWN, re = WP_EAR_UNKNOWN;
    CHECK(wp_ds_get_left_ear(&s, &le) && le == WP_EAR_IN_EAR);
    CHECK(wp_ds_get_right_ear(&s, &re) && re == WP_EAR_IN_CASE);

    CHECK(wp_ds_set_primary_pod(&s, WP_AAP_COMP_RIGHT, true) == WP_CHG_EAR);
    CHECK(wp_ds_get_left_ear(&s, &le) && le == WP_EAR_IN_CASE);
    CHECK(wp_ds_get_right_ear(&s, &re) && re == WP_EAR_IN_EAR);

    /* 0x04 cannot override 0x08 */
    CHECK(wp_ds_set_primary_pod(&s, WP_AAP_COMP_LEFT, false) == WP_CHG_NONE);
    CHECK(s.primary_pod == WP_AAP_COMP_RIGHT);

    /* Listening mode quiet window */
    CHECK(wp_ds_report_listening_mode_at(&s, WP_LM_TRANSPARENCY, 1000));
    int id1 = wp_ds_push_listening_mode_at(&s, WP_LM_NC, 1100);
    int id2 = wp_ds_push_listening_mode_at(&s, WP_LM_ADAPTIVE, 1200);
    CHECK(!wp_ds_is_newest_listening_mode(&s, id1));
    CHECK(wp_ds_is_newest_listening_mode(&s, id2));
    CHECK(wp_ds_set_setting(&s, WP_AAP_ID_LISTENING_MODE, WP_LM_ADAPTIVE));
    /* Echo of id1 still leaves id2 waiting */
    CHECK(!wp_ds_report_listening_mode_at(&s, WP_LM_NC, 1300));
    wp_listening_mode_t lm = WP_LM_OFF;
    CHECK(wp_ds_get_listening_mode(&s, &lm) && lm == WP_LM_ADAPTIVE);

    int64_t wait_ms = 0;
    CHECK(!wp_ds_expire_listening_modes_at(&s, 2000, &wait_ms));
    CHECK(wait_ms == 2300);
    CHECK(wp_ds_expire_listening_modes_at(&s, 5000, &wait_ms));
    CHECK(wp_ds_get_listening_mode(&s, &lm) && lm == WP_LM_NC);

    /* Drop listening mode */
    int id3 = wp_ds_push_listening_mode_at(&s, WP_LM_OFF, 6000);
    wp_ds_set_setting(&s, WP_AAP_ID_LISTENING_MODE, WP_LM_OFF);
    CHECK(wp_ds_drop_listening_mode(&s, id3));
    CHECK(wp_ds_get_listening_mode(&s, &lm) && lm == WP_LM_NC);

    /* Carry-over */
    wp_battery_t bl = { true, 88, WP_BAT_DISCHARGING };
    CHECK(wp_ds_set_battery(&s, WP_AAP_COMP_LEFT, bl));
    wp_device_state_t s2;
    wp_device_state_init(&s2, 0, 0, NULL);
    wp_device_state_carry_over(&s2, &s);
    CHECK(s2.is_carry_over);
    CHECK(wp_ds_display_battery(&s2, WP_BAT_SLOT_LEFT).has_percent);
    CHECK(wp_ds_display_battery(&s2, WP_BAT_SLOT_LEFT).percent == 88);
    CHECK(wp_ds_display_left_ear(&s2, &le) && le == WP_EAR_IN_CASE);
    /* First battery packet ends battery carry-over */
    wp_battery_t bl2 = { true, 85, WP_BAT_DISCHARGING };
    CHECK(wp_ds_set_battery(&s2, WP_AAP_COMP_LEFT, bl2));
    CHECK(wp_ds_display_battery(&s2, WP_BAT_SLOT_LEFT).percent == 85);

    /* Transient 0xFF/disconnected battery during bud handover keeps last known % while bud is in ear */
    wp_ds_set_primary_pod(&s2, WP_AAP_COMP_RIGHT, true);
    s2.has_primary_ear = true;
    s2.primary_ear = WP_EAR_IN_EAR;
    s2.has_secondary_ear = true;
    s2.secondary_ear = WP_EAR_IN_EAR;
    wp_battery_t bl_missing = { false, 0, WP_BAT_DISCONNECTED };
    CHECK(wp_ds_set_battery(&s2, WP_AAP_COMP_LEFT, bl_missing));
    CHECK(wp_ds_display_battery(&s2, WP_BAT_SLOT_LEFT).has_percent);
    CHECK(wp_ds_display_battery(&s2, WP_BAT_SLOT_LEFT).percent == 85);
    /* Once bud is back in case, missing battery displays as unknown again */
    s2.secondary_ear = WP_EAR_IN_CASE;
    CHECK(!wp_ds_display_battery(&s2, WP_BAT_SLOT_LEFT).has_percent);

    /* GetPodSettings merges fallback */
    wp_pod_settings_t merged;
    wp_ds_get_pod_settings(&s, &fb, &merged);
    CHECK(merged.has_listening_mode && merged.listening_mode == WP_LM_NC);
    CHECK(merged.has_tone_volume && merged.tone_volume == 55);

    printf("[PASS] device_state\n");
}

/* ---- 4. AAP protocol ---- */
static void test_aap(void) {
    uint8_t notif[10];
    wp_aap_build_request_notifications(true, notif);
    CHECK(notif[4] == 0x0Fu && notif[8] == 0xFFu);
    wp_aap_build_request_notifications(false, notif);
    CHECK(notif[8] == 0xFDu);

    uint8_t tone[11];
    wp_aap_build_tone_volume(75, tone);
    CHECK(tone[6] == WP_AAP_ID_TONE_VOLUME && tone[7] == 75 && tone[8] == 0x50u);

    uint8_t ha[11];
    wp_aap_build_hearing_aid(true, ha);
    CHECK(ha[6] == WP_AAP_ID_HEARING_AID && ha[7] == 0x01u && ha[8] == 0x01u);

    uint8_t hrs[29];
    wp_aap_build_heart_rate_stream(0x83u, WP_AAP_HR_SERVICE, 1000000u, hrs);
    CHECK(hrs[13] == 0x03u && hrs[19] == 0x54u && wp_get_u32_le(hrs + 25) == 1000000u);

    CHECK(wp_aap_is_valid_stem_modes((wp_stem_modes_t)(WP_STEM_NC | WP_STEM_TRANSPARENCY)));
    CHECK(!wp_aap_is_valid_stem_modes(WP_STEM_NC));
    CHECK(!wp_aap_is_valid_stem_modes((wp_stem_modes_t)0x13u));

    wp_device_state_t s;
    wp_device_state_init(&s, 0, 0, NULL);

    /* 0x1D device info */
    uint8_t info[64];
    memset(info, 0, sizeof(info));
    info[0] = 0x04; info[2] = 0x04; info[4] = 0x1D;
    memcpy(info + 11, "My Pro 2\0A2931\0Apple", 20);
    uint32_t chg = wp_aap_apply(info, 31, &s);
    CHECK((chg & WP_CHG_IDENTITY) != 0 && (chg & WP_CHG_CAPABILITIES) != 0);
    CHECK(strcmp(s.name, "My Pro 2") == 0);
    CHECK(strcmp(s.model_number, "A2931") == 0);
    CHECK(strcmp(s.model_name, "AirPods Pro 2") == 0);

    /* 0x04 battery: Left 90% charging, Right 0xFF absent, Case disconnected */
    uint8_t bat[] = {
        0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 3,
        WP_AAP_COMP_LEFT,  0x01, 90,   0x01, 0x00,
        WP_AAP_COMP_RIGHT, 0x01, 0xFF, 0x02, 0x00,
        WP_AAP_COMP_CASE,  0x01, 50,   0x04, 0x00
    };
    chg = wp_aap_apply(bat, sizeof(bat), &s);
    CHECK((chg & WP_CHG_BATTERY) != 0);
    CHECK(s.batteries[WP_BAT_SLOT_LEFT].has_percent && s.batteries[WP_BAT_SLOT_LEFT].percent == 90 && s.batteries[WP_BAT_SLOT_LEFT].status == WP_BAT_CHARGING);
    CHECK(!s.batteries[WP_BAT_SLOT_RIGHT].has_percent && s.batteries[WP_BAT_SLOT_RIGHT].status == WP_BAT_UNKNOWN);
    CHECK(!s.batteries[WP_BAT_SLOT_CASE].has_percent && s.batteries[WP_BAT_SLOT_CASE].status == WP_BAT_DISCONNECTED);

    /* 0x04 battery: status 0x03 with level 0x00 (AirPods 3 case unavailable) is disconnected, not 0% */
    uint8_t bat03[] = {
        0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 3,
        WP_AAP_COMP_RIGHT, 0x01, 100,  0x02, 0x01,
        WP_AAP_COMP_LEFT,  0x01, 0xFF, 0x03, 0x01,
        WP_AAP_COMP_CASE,  0x01, 0,    0x03, 0x01
    };
    chg = wp_aap_apply(bat03, sizeof(bat03), &s);
    CHECK((chg & WP_CHG_BATTERY) != 0);
    CHECK(s.batteries[WP_BAT_SLOT_RIGHT].has_percent && s.batteries[WP_BAT_SLOT_RIGHT].percent == 100 && s.batteries[WP_BAT_SLOT_RIGHT].status == WP_BAT_DISCHARGING);
    CHECK(!s.batteries[WP_BAT_SLOT_LEFT].has_percent && s.batteries[WP_BAT_SLOT_LEFT].status == WP_BAT_UNKNOWN);
    CHECK(!s.batteries[WP_BAT_SLOT_CASE].has_percent && s.batteries[WP_BAT_SLOT_CASE].status == WP_BAT_DISCONNECTED);

    /* 0x06 ear + 0x04 transitional in-motion keeps previous */
    uint8_t ear1[] = { 0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x00, 0x02 };
    CHECK((wp_aap_apply(ear1, sizeof(ear1), &s) & WP_CHG_EAR) != 0);
    uint8_t ear2[] = { 0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x04, 0x04 };
    CHECK(wp_aap_apply(ear2, sizeof(ear2), &s) == WP_CHG_NONE);

    /* 0x4B conversation level */
    uint8_t conv[] = { 0x04, 0x00, 0x04, 0x00, 0x4B, 0x00, 0x00, 0x00, 0x00, 7 };
    CHECK(wp_aap_apply(conv, sizeof(conv), &s) == WP_CHG_CONVERSATION_LEVEL);
    CHECK(s.has_conversation_level && s.conversation_level == 7);

    /* 0x53 media assist */
    uint8_t ma[WP_DS_MEDIA_ASSIST_LEN];
    memset(ma, 0, sizeof(ma));
    ma[0] = 0x04; ma[2] = 0x04; ma[4] = 0x53;
    ma[6] = 0x84; ma[7] = 0x00; ma[8] = 0x02;
    ma[9] = 0x01; ma[10] = 0x01; ma[11] = 0x02;
    CHECK((wp_aap_apply(ma, sizeof(ma), &s) & WP_CHG_SETTINGS) != 0);
    uint8_t assist_on[] = { 0x04, 0x00, 0x04, 0x00, 0x09, 0x00, WP_AAP_ID_HEARING_ASSIST, 0x01, 0x00 };
    wp_aap_apply(assist_on, sizeof(assist_on), &s);
    bool calls = false, media = true;
    CHECK(wp_ds_get_media_assist_calls(&s, &calls) && calls);
    CHECK(wp_ds_get_media_assist_media(&s, &media) && !media);

    uint8_t ma_mod[WP_DS_MEDIA_ASSIST_LEN];
    wp_aap_build_media_assist(ma, false, true, ma_mod);
    CHECK(ma_mod[10] == 0x02u && ma_mod[11] == 0x01u);

    /* 0x17 RTBuddy protobuf heart rate */
    uint8_t reading[18];
    memset(reading, 0, sizeof(reading));
    reading[1] = 74;
    reading[2] = 0xC0;
    reading[15] = 0x10; reading[16] = 0x00; reading[17] = 0x80;

    uint8_t cmd[32];
    size_t cpos = 0;
    cmd[cpos++] = 0x08; cmd[cpos++] = 84; /* field 1 varint = 84 */
    cmd[cpos++] = 0x1A; cmd[cpos++] = 18; /* field 3 bytes len 18 */
    memcpy(cmd + cpos, reading, 18); cpos += 18;

    uint8_t msg[64];
    size_t mpos = 0;
    msg[mpos++] = 0x10; msg[mpos++] = 1; /* field 2 varint logType = 1 */
    msg[mpos++] = 0x22; msg[mpos++] = (uint8_t)cpos; /* field 4 bytes = cmd */
    memcpy(msg + mpos, cmd, cpos); mpos += cpos;

    uint8_t hr_pkt[96];
    memset(hr_pkt, 0, sizeof(hr_pkt));
    hr_pkt[0] = 0x04; hr_pkt[2] = 0x04; hr_pkt[4] = 0x17;
    hr_pkt[8] = 0x10; hr_pkt[9] = 0x00;
    wp_put_u16_le(hr_pkt + 10, (uint16_t)mpos);
    memcpy(hr_pkt + 12, msg, mpos);
    s.heart_rate = WP_HR_STARTING;
    chg = wp_aap_apply(hr_pkt, 12 + mpos, &s);
    CHECK((chg & WP_CHG_HEART_RATE) != 0);
    CHECK(s.has_heart_rate_bpm && s.heart_rate_bpm == 74 && s.heart_rate_confidence == 0xC0);
    CHECK(s.heart_rate == WP_HR_STREAMING);

    /* Reject low confidence */
    hr_pkt[12 + 2 + 2 + 4 + 2] = 0x7F;
    CHECK(wp_aap_apply(hr_pkt, 12 + mpos, &s) == WP_CHG_NONE);

    /* 0x31 keys reply */
    uint8_t kpkt[7 + 4 + 16 + 4 + 16];
    kpkt[0] = 0x04; kpkt[1] = 0x00; kpkt[2] = 0x04; kpkt[3] = 0x00;
    kpkt[4] = 0x31; kpkt[5] = 0x00; kpkt[6] = 2;
    wp_put_u16_le(kpkt + 7, 0x0001); wp_put_u16_le(kpkt + 9, 16);
    for (int i = 0; i < 16; i++) kpkt[11 + i] = (uint8_t)(0x10 + i);
    wp_put_u16_le(kpkt + 27, 0x0004); wp_put_u16_le(kpkt + 29, 16);
    for (int i = 0; i < 16; i++) kpkt[31 + i] = (uint8_t)(0xA0 + i);
    wp_proximity_keys_t keys;
    bool has_keys = false;
    CHECK(wp_aap_try_parse_keys(kpkt, sizeof(kpkt), &keys, &has_keys));
    CHECK(has_keys && keys.irk[0] == 0x10 && keys.enc_key[15] == 0xAF);

    printf("[PASS] aap\n");
}

/* ---- 5. SettingsStore ---- */
static bool entry_gone(uint64_t ft, void *ctx) {
    (void)ft; (void)ctx;
    return false;
}

static bool entry_present(uint64_t ft, void *ctx) {
    (void)ft; (void)ctx;
    return true;
}

static void delete_tree_w(const wchar_t *dir) {
    wchar_t path[MAX_PATH];
    swprintf(path, WP_ARRAY_LEN(path), L"%s\\settings.json", dir);
    DeleteFileW(path);
    swprintf(path, WP_ARRAY_LEN(path), L"%s\\keys.bin", dir);
    DeleteFileW(path);
    swprintf(path, WP_ARRAY_LEN(path), L"%s\\legacy.jsonl", dir);
    DeleteFileW(path);
    RemoveDirectoryW(dir);
}

static void test_settings(void) {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    wchar_t dir[MAX_PATH];
    swprintf(dir, WP_ARRAY_LEN(dir), L"%sxpods_core_test_%lu", tmp, (unsigned long)GetCurrentProcessId());
    delete_tree_w(dir);
    wp_create_dirs_w(dir);

    const uint64_t mac = 0x40DA5C668CB3ULL;

    /* Round-trip all sections + DPAPI keys */
    wp_settings_t *s = wp_settings_create_at(dir, NULL);
    CHECK(s != NULL && !wp_settings_load_failed(s));
    wp_settings_set_last_used(s, mac);

    wp_ui_prefs_t ui = wp_ui_prefs_default();
    strncpy_s(ui.theme, sizeof(ui.theme), "dark", _TRUNCATE);
    ui.use_accent = true;
    ui.has_show_case_popup = true;
    ui.show_case_popup = false;
    ui.window_height = 720.0;
    ui.first_run_done = true;
    ui.has_dismissed_update = true;
    strncpy_s(ui.dismissed_update, sizeof(ui.dismissed_update), "0.5.0", _TRUNCATE);
    ui.mixer_hide_disconnected = true;
    wp_settings_set_ui(s, &ui);

    wp_mic_config_t mic = wp_mic_config_default();
    mic.mode_mask = 0x05u; /* standard + wideSpectrum */
    strncpy_s(mic.models[1], sizeof(mic.models[1]), "fastenhancer-s", _TRUNCATE);
    mic.has_enhancement = true;
    strncpy_s(mic.enhancement, sizeof(mic.enhancement), "clearAuto", _TRUNCATE);
    wp_settings_set_mic(s, &mic);

    wp_mixer_config_t mix;
    wp_mixer_config_init_default(&mix);
    mix.enabled = false;
    mix.source_count = 1;
    mix.sources = (char **)calloc(1, sizeof(char *));
    mix.sources[0] = wp_strdup("endpoint-1");
    mix.volume_count = 1;
    mix.volumes = (wp_mixer_volume_t *)calloc(1, sizeof(wp_mixer_volume_t));
    mix.volumes[0].id = wp_strdup("endpoint-1");
    mix.volumes[0].volume = 65;
    wp_settings_set_mixer(s, &mix);
    wp_mixer_config_free(&mix);

    wp_hotkey_config_t hk;
    wp_hotkey_config_init_default(&hk);
    hk.has_bindings = true;
    hk.sounds = false;
    hk.binding_count = 1;
    hk.bindings = (wp_hotkey_binding_t *)calloc(1, sizeof(wp_hotkey_binding_t));
    hk.bindings[0].action = wp_strdup("toggleAnc");
    hk.bindings[0].shortcut.vk = 'A';
    hk.bindings[0].shortcut.mods = 3;
    wp_settings_set_hotkeys(s, &hk);
    wp_hotkey_config_free(&hk);

    wp_host_settings_t hs = wp_host_settings_default();
    hs.disable_hands_free = false;
    hs.low_latency = true;
    hs.low_latency_mic = true;
    hs.mic_mode = WP_MIC_MODE_VOICE_ISOLATION;
    hs.duck_percent = 30;
    hs.hd_voice = true;
    wp_settings_set_host(s, mac, &hs);

    wp_device_model_t dm = { "A2931", "AirPods Pro 2" };
    wp_settings_set_model(s, mac, &dm);
    wp_settings_set_capabilities(s, mac, WP_CAP_LISTENING_MODE | WP_CAP_ADAPTIVE | WP_CAP_HEARING_AID);
    wp_settings_set_stem_modes(s, mac, (wp_stem_modes_t)(WP_STEM_NC | WP_STEM_TRANSPARENCY | WP_STEM_ADAPTIVE));
    wp_settings_set_ear_detection(s, mac, false);
    wp_settings_set_allow_off(s, mac, true);
    wp_settings_set_mic_side(s, mac, WP_MIC_LEFT);

    wp_pod_settings_t ps;
    memset(&ps, 0, sizeof(ps));
    ps.has_listening_mode = true; ps.listening_mode = WP_LM_ADAPTIVE;
    ps.has_tone_volume = true; ps.tone_volume = 80;
    wp_settings_set_pod_settings(s, mac, &ps);

    wp_proximity_keys_t keys;
    for (int i = 0; i < 16; i++) {
        keys.irk[i] = (uint8_t)(0x20 + i);
        keys.enc_key[i] = (uint8_t)(0x80 + i);
    }
    CHECK(wp_settings_set_keys(s, mac, &keys));
    CHECK(!wp_settings_set_keys(s, mac, &keys)); /* identical -> false */

    /* Pairing date logic */
    const uint64_t ft1 = 133500000001234567ULL;
    const uint64_t ft2 = 133500000009999999ULL;
    CHECK(!wp_settings_set_pairing_date(s, mac, ft1, entry_gone, NULL));
    CHECK(!wp_settings_set_pairing_date(s, mac, ft2, entry_present, NULL)); /* another radio */
    CHECK(wp_settings_get_capabilities(s, mac) != 0);
    wp_settings_destroy(s);

    /* Reload and verify every field */
    s = wp_settings_create_at(dir, NULL);
    CHECK(!wp_settings_load_failed(s));
    CHECK(wp_settings_get_last_used(s) == mac);
    wp_ui_prefs_t ui2 = wp_settings_get_ui(s);
    CHECK(wp_ui_prefs_eq(&ui, &ui2));
    wp_mic_config_t mic2 = wp_settings_get_mic(s);
    CHECK(mic2.mode_mask == 0x05u && strcmp(mic2.models[1], "fastenhancer-s") == 0);
    CHECK(mic2.has_enhancement && strcmp(mic2.enhancement, "clearAuto") == 0);
    CHECK(wp_mic_config_effective_mode(&mic2, WP_MIC_MODE_VOICE_ISOLATION) == WP_MIC_MODE_STANDARD);

    wp_mixer_config_t mix2;
    wp_settings_get_mixer(s, &mix2);
    CHECK(!mix2.enabled && mix2.source_count == 1 && strcmp(mix2.sources[0], "endpoint-1") == 0);
    CHECK(wp_mixer_config_get_volume(&mix2, "endpoint-1") == 65);
    wp_mixer_config_free(&mix2);

    wp_hotkey_config_t hk2;
    wp_settings_get_hotkeys(s, &hk2);
    CHECK(hk2.has_bindings && !hk2.sounds && hk2.binding_count == 1);
    CHECK(strcmp(hk2.bindings[0].action, "toggleAnc") == 0 && hk2.bindings[0].shortcut.vk == 'A');
    wp_hotkey_config_free(&hk2);

    wp_host_settings_t hs2 = wp_settings_get_host(s, mac);
    CHECK(wp_host_settings_eq(&hs, &hs2));
    wp_device_model_t dm2;
    CHECK(wp_settings_get_model(s, mac, &dm2) && strcmp(dm2.number, "A2931") == 0);
    CHECK(wp_settings_get_capabilities(s, mac) == (WP_CAP_LISTENING_MODE | WP_CAP_ADAPTIVE | WP_CAP_HEARING_AID));
    CHECK(wp_settings_get_stem_modes(s, mac) == (wp_stem_modes_t)(WP_STEM_NC | WP_STEM_TRANSPARENCY | WP_STEM_ADAPTIVE));
    CHECK(!wp_settings_get_ear_detection(s, mac));
    CHECK(wp_settings_get_allow_off(s, mac));
    CHECK(wp_settings_get_mic_side(s, mac) == WP_MIC_LEFT);
    wp_pod_settings_t ps2 = wp_settings_get_pod_settings(s, mac);
    CHECK(wp_pod_settings_eq(&ps, &ps2));

    wp_proximity_keys_t keys2;
    CHECK(wp_settings_get_keys(s, mac, &keys2));
    CHECK(memcmp(&keys, &keys2, sizeof(keys)) == 0);

    /* Re-pair clears caps and pod settings */
    CHECK(wp_settings_set_pairing_date(s, mac, ft1 + 50000000ULL, entry_gone, NULL));
    CHECK(wp_settings_get_capabilities(s, mac) == WP_CAP_NONE);
    wp_pod_settings_t ps3 = wp_settings_get_pod_settings(s, mac);
    CHECK(!ps3.has_listening_mode && !ps3.has_tone_volume);
    wp_settings_destroy(s);

    /* Legacy voiceIso3 + duckPercent clamp */
    delete_tree_w(dir);
    wp_create_dirs_w(dir);
    wchar_t spath[MAX_PATH];
    swprintf(spath, WP_ARRAY_LEN(spath), L"%s\\settings.json", dir);
    const char *legacy_json =
        "{\"devices\":{\"40DA5C668CB3\":{\"micMode\":\"voiceIso3\",\"duckPercent\":999}}}";
    HANDLE hf = CreateFileW(spath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD wr = 0;
    WriteFile(hf, legacy_json, (DWORD)strlen(legacy_json), &wr, NULL);
    CloseHandle(hf);
    s = wp_settings_create_at(dir, NULL);
    hs2 = wp_settings_get_host(s, mac);
    CHECK(hs2.mic_mode == WP_MIC_MODE_VOICE_ISOLATION && hs2.duck_percent == WP_MAX_DUCK_PERCENT);
    wp_settings_destroy(s);

    /* Legacy jsonl migration */
    delete_tree_w(dir);
    wp_create_dirs_w(dir);
    wchar_t lpath[MAX_PATH];
    swprintf(lpath, WP_ARRAY_LEN(lpath), L"%s\\legacy.jsonl", dir);
    const char *jsonl = "{\"mac\":\"40:DA:5C:66:8C:B3\",\"disableHandsFreeMode\":false,\"lowLatencyMode\":true,\"micMode\":\"noiseCancelling\"}\n";
    hf = CreateFileW(lpath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    WriteFile(hf, jsonl, (DWORD)strlen(jsonl), &wr, NULL);
    CloseHandle(hf);
    s = wp_settings_create_at(dir, lpath);
    hs2 = wp_settings_get_host(s, mac);
    CHECK(!hs2.disable_hands_free && hs2.low_latency_mic && hs2.mic_mode == WP_MIC_MODE_VOICE_ISOLATION);
    wp_settings_destroy(s);

    delete_tree_w(dir);
    printf("[PASS] settings\n");
}

/* ---- 6. Proximity AES-128-ECB ---- */
static void test_proximity(void) {
    uint8_t irk[16] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01 };
    uint8_t enc[16] = { 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6, 0x07, 0x18, 0x29, 0x3A, 0x4B, 0x5C, 0x6D, 0x7E, 0x8F, 0x90 };

    wp_aes_key_t irk_k, enc_k;
    CHECK(wp_prox_aes_init_irk(&irk_k, irk));
    CHECK(wp_prox_aes_init_enc(&enc_k, enc));

    /* Construct valid RPA from prand = 0x523456 (top two bits = 01). */
    uint8_t block[16] = {0};
    block[13] = 0x52; block[14] = 0x34; block[15] = 0x56;
    uint8_t ah[16] = {0};
    CHECK(wp_prox_aes_encrypt_block(&irk_k, block, ah));
    uint64_t rpa = ((uint64_t)0x523456u << 24)
                 | ((uint64_t)ah[13] << 16) | ((uint64_t)ah[14] << 8) | (uint64_t)ah[15];
    CHECK(wp_prox_resolves(&irk_k, rpa));
    CHECK(!wp_prox_resolves(&irk_k, rpa ^ 1u));

    /* Dual-bud advert (leftFirst = true, L=82% charging, R=64%, Case=45%) */
    uint8_t adv[27];
    memset(adv, 0, sizeof(adv));
    adv[0] = 0x07; adv[1] = 25; adv[2] = 0x01;
    adv[3] = 0x24; adv[4] = 0x20; /* Pro 2 */
    adv[5] = 0x20 | 0x04;         /* leftFirst + both in case */
    adv[6] = (uint8_t)((6 << 4) | 8);
    adv[7] = (uint8_t)((1 << 4) | 4);
    adv[8] = 0x00;                /* lid open */

    uint8_t plain[16] = {0};
    plain[1] = 0x80u | 82u;
    plain[2] = 64u;
    plain[3] = 45u;
    CHECK(wp_prox_aes_encrypt_block(&enc_k, plain, adv + 11));

    CHECK(wp_prox_is_valid(rpa, 1, adv, sizeof(adv)));
    CHECK(!wp_prox_is_valid(rpa, 0, adv, sizeof(adv)));
    CHECK(wp_prox_model_id(adv) == 0x2024u);
    CHECK(wp_prox_is_lid_open(adv));
    CHECK(wp_prox_is_bud_in_case(adv));
    CHECK(wp_prox_are_both_in_case(adv));

    wp_pod_batteries_t bat;
    CHECK(wp_prox_read_batteries(adv, sizeof(adv), &enc_k, false, NULL, &bat));
    CHECK(bat.left.has_percent && bat.left.percent == 82 && bat.left.status == WP_BAT_CHARGING);
    CHECK(bat.right.has_percent && bat.right.percent == 64 && bat.right.status == WP_BAT_DISCHARGING);
    CHECK(bat.case_bat.has_percent && bat.case_bat.percent == 45 && bat.case_bat.status == WP_BAT_DISCHARGING);

    /* Tamper clear nibble -> rejected */
    adv[6] = (uint8_t)((6 << 4) | 2);
    CHECK(!wp_prox_read_batteries(adv, sizeof(adv), &enc_k, false, NULL, &bat));

    /* Single-battery (AirPods Max) */
    adv[6] = 7; /* 70% */
    adv[7] = 0;
    memset(plain, 0, sizeof(plain));
    plain[1] = 0xFFu;
    plain[2] = 73u;
    CHECK(wp_prox_aes_encrypt_block(&enc_k, plain, adv + 11));
    CHECK(wp_prox_read_batteries(adv, sizeof(adv), &enc_k, true, NULL, &bat));
    CHECK(bat.headphone.has_percent && bat.headphone.percent == 73);

    wp_prox_aes_destroy(&irk_k);
    wp_prox_aes_destroy(&enc_k);
    printf("[PASS] proximity\n");
}

/* ---- 7. AapSession over mock local named pipe ---- */
typedef struct mock_srv {
    wchar_t pipe_name[64];
    HANDLE ready_ev;
    uint64_t got_hello_addr;
    bool got_handshake;
    bool got_lm_nc;
    bool ok;
} mock_srv_t;

typedef struct sess_obs {
    HANDLE ready_ev;
    HANDLE init_done_ev;
    HANDLE keys_ev;
} sess_obs_t;

static void on_sess_changed(void *ctx, uint32_t chg) {
    sess_obs_t *o = (sess_obs_t *)ctx;
    if (chg & WP_CHG_CONNECTION) SetEvent(o->ready_ev);
    if (chg & WP_CHG_INITIAL_REPORT) SetEvent(o->init_done_ev);
    if (chg & WP_CHG_KEYS) SetEvent(o->keys_ev);
}

static bool write_pipe_msg(HANDLE p, const uint8_t *buf, DWORD len) {
    DWORD w = 0;
    return WriteFile(p, buf, len, &w, NULL) && w == len;
}

static unsigned __stdcall mock_server_proc(void *param) {
    mock_srv_t *ms = (mock_srv_t *)param;
    wchar_t path[128];
    swprintf(path, WP_ARRAY_LEN(path), L"\\\\.\\pipe\\%s", ms->pipe_name);
    HANDLE h = CreateNamedPipeW(
        path, PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
        1, 65536, 65536, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        SetEvent(ms->ready_ev);
        return 0;
    }
    SetEvent(ms->ready_ev);
    if (!ConnectNamedPipe(h, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) {
        CloseHandle(h);
        return 0;
    }

    uint8_t buf[2048];
    DWORD rd = 0;
    if (!ReadFile(h, buf, sizeof(buf), &rd, NULL) || rd != 10 || buf[0] != 'A' || buf[1] != 'P') {
        CloseHandle(h);
        return 0;
    }
    ms->got_hello_addr = wp_get_u64_le(buf + 2);

    uint8_t reply[5] = { WP_MSG_AAP_OPEN_RESULT, 0, 0, 0, 0 };
    if (!write_pipe_msg(h, reply, sizeof(reply))) {
        CloseHandle(h);
        return 0;
    }

    /* Read handshake, then send 0x1D, 0x04, 0x06, 0x09, 0x31. */
    while (ReadFile(h, buf, sizeof(buf), &rd, NULL) && rd > 0) {
        if (!ms->got_handshake && rd == sizeof(WP_AAP_HANDSHAKE)
            && memcmp(buf, WP_AAP_HANDSHAKE, sizeof(WP_AAP_HANDSHAKE)) == 0) {
            ms->got_handshake = true;

            uint8_t info[32];
            memset(info, 0, sizeof(info));
            info[0] = WP_MSG_AAP_DATA;
            info[1] = 0x04; info[3] = 0x04; info[5] = 0x1D;
            memcpy(info + 12, "TestPods\0A2931\0Apple", 20);
            write_pipe_msg(h, info, sizeof(info));

            uint8_t bat[] = {
                WP_MSG_AAP_DATA, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 1,
                WP_AAP_COMP_LEFT, 0x01, 77, 0x02, 0x00
            };
            write_pipe_msg(h, bat, sizeof(bat));

            uint8_t ear[] = { WP_MSG_AAP_DATA, 0x04, 0x00, 0x04, 0x00, 0x06, 0x00, 0x00, 0x01 };
            write_pipe_msg(h, ear, sizeof(ear));

            uint8_t lm[] = { WP_MSG_AAP_DATA, 0x04, 0x00, 0x04, 0x00, 0x09, 0x00, WP_AAP_ID_LISTENING_MODE, WP_LM_TRANSPARENCY, 0x00, 0x00 };
            write_pipe_msg(h, lm, sizeof(lm));

            uint8_t kpkt[1 + 7 + 4 + 16 + 4 + 16];
            kpkt[0] = WP_MSG_AAP_DATA;
            kpkt[1] = 0x04; kpkt[2] = 0x00; kpkt[3] = 0x04; kpkt[4] = 0x00;
            kpkt[5] = 0x31; kpkt[6] = 0x00; kpkt[7] = 2;
            wp_put_u16_le(kpkt + 8, 0x0001); wp_put_u16_le(kpkt + 10, 16);
            memset(kpkt + 12, 0x5A, 16);
            wp_put_u16_le(kpkt + 28, 0x0004); wp_put_u16_le(kpkt + 30, 16);
            memset(kpkt + 32, 0xA5, 16);
            write_pipe_msg(h, kpkt, sizeof(kpkt));
        } else if (rd == 11 && buf[4] == 0x09 && buf[6] == WP_AAP_ID_LISTENING_MODE && buf[7] == WP_LM_NC) {
            ms->got_lm_nc = true;
            ms->ok = true;
        }
    }
    CloseHandle(h);
    return 0;
}

static void test_aap_session(void) {
    wchar_t tmp[MAX_PATH], dir[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    swprintf(dir, WP_ARRAY_LEN(dir), L"%sxpods_sess_test_%lu", tmp, (unsigned long)GetCurrentProcessId());
    delete_tree_w(dir);
    wp_create_dirs_w(dir);

    mock_srv_t ms;
    memset(&ms, 0, sizeof(ms));
    swprintf(ms.pipe_name, WP_ARRAY_LEN(ms.pipe_name), L"XPods.TestAap.%lu", (unsigned long)GetCurrentProcessId());
    ms.ready_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE srv_th = (HANDLE)_beginthreadex(NULL, 0, mock_server_proc, &ms, 0, NULL);
    CHECK(srv_th != NULL);
    CHECK(WaitForSingleObject(ms.ready_ev, 2000) == WAIT_OBJECT_0);

    const uint64_t mac = 0x112233445566ULL;
    uint32_t err = 0;
    HANDLE pipe = wp_pipe_open_aap_ex(ms.pipe_name, false, mac, &err);
    CHECK(pipe != INVALID_HANDLE_VALUE && err == ERROR_SUCCESS);

    wp_settings_t *settings = wp_settings_create_at(dir, NULL);
    sess_obs_t obs = {
        CreateEventW(NULL, TRUE, FALSE, NULL),
        CreateEventW(NULL, TRUE, FALSE, NULL),
        CreateEventW(NULL, TRUE, FALSE, NULL)
    };
    wp_aap_session_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_changed = on_sess_changed;
    cbs.ctx = &obs;

    wp_aap_session_t *s = wp_aap_session_create(mac, pipe, settings, 0x2024, &cbs);
    CHECK(s != NULL);
    wp_aap_session_start(s);

    CHECK(WaitForSingleObject(obs.ready_ev, 5000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(obs.keys_ev, 5000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(obs.init_done_ev, 5000) == WAIT_OBJECT_0);
    CHECK(wp_aap_session_set_listening_mode(s, WP_LM_NC));

    wp_device_state_t st;
    wp_aap_session_get_state(s, &st);
    CHECK(st.status == WP_SESSION_READY);
    CHECK(st.initial_report_done);
    CHECK(strcmp(st.name, "TestPods") == 0);
    CHECK(st.batteries[WP_BAT_SLOT_LEFT].percent == 77);
    wp_listening_mode_t lm = WP_LM_OFF;
    CHECK(wp_ds_get_listening_mode(&st, &lm) && lm == WP_LM_NC);
    CHECK(wp_settings_has_keys(settings, mac));

    wp_aap_session_add_ref(s);
    wp_aap_session_close(s);
    /* Session remains readable while caller holds extra ref. */
    wp_device_state_t st_after_close;
    wp_aap_session_get_state(s, &st_after_close);
    CHECK(st_after_close.status == WP_SESSION_READY);
    /* Idempotent close + balanced release frees cleanly. */
    wp_aap_session_close(s);
    wp_aap_session_release(s);
    wp_aap_session_release(s);
    WaitForSingleObject(srv_th, 3000);
    CloseHandle(srv_th);
    CloseHandle(ms.ready_ev);
    CloseHandle(obs.ready_ev);
    CloseHandle(obs.init_done_ev);
    CloseHandle(obs.keys_ev);
    wp_settings_destroy(settings);
    delete_tree_w(dir);

    CHECK(ms.got_hello_addr == mac);
    CHECK(ms.got_handshake);
    CHECK(ms.got_lm_nc);
    printf("[PASS] aap_session\n");
}

int main(void) {
    wp_log_init(NULL, NULL, false);
    test_mac();
    test_models();
    test_device_state();
    test_aap();
    test_settings();
    test_proximity();
    test_aap_session();
    wp_log_shutdown();

    if (g_failures > 0) {
        fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    printf("ALL 7 CORE/NEARBY TESTS PASSED\n");
    return 0;
}
