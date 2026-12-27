#include "common/win32_sync.h"
#include "common/pipe_proto.h"
#include "service/rfcomm.h"
#include "service/hfp_ag.h"
#include "service/hci_proxy.h"
#include "service/usbip.h"
#include "service/winusb_io.h"
#include "service/radio_link.h"
#include "xpods_native.h"
#include <cui/cui.h>
#include <cui/cui_render.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

static void check_impl(bool cond, const char *msg, int line) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s (line %d)\n", msg, line);
        g_failures++;
    }
}
#define CHECK(cond, msg) check_impl((cond), (msg), __LINE__)

static void test_pipe_proto(void) {
    uint8_t buf[16] = {0};
    wp_put_u16_le(buf, 0x1234u);
    CHECK(wp_get_u16_le(buf) == 0x1234u, "u16 LE roundtrip");
    wp_put_u32_le(buf, 0xDEADBEEFu);
    CHECK(wp_get_u32_le(buf) == 0xDEADBEEFu, "u32 LE roundtrip");
    wp_put_u64_le(buf, 0x0102030405060708ULL);
    CHECK(wp_get_u64_le(buf) == 0x0102030405060708ULL, "u64 LE roundtrip");
    wp_put_i64_le(buf, -1234567890123LL);
    CHECK(wp_get_i64_le(buf) == -1234567890123LL, "i64 LE roundtrip");

    CHECK(WP_MSG_AAP_DATA == 0x00u, "AAP data opcode");
    CHECK(WP_MSG_MIC_PCM == 0x11u, "Mic PCM opcode");
    CHECK(WP_MSG_STATUS == 0x20u, "Status opcode");
    CHECK(WP_MSG_SET_HD_VOICE == 0x27u, "SetHdVoice opcode");
    printf("[PASS] pipe_proto\n");
}

static void test_rfcomm(void) {
    uint8_t frame[256];
    size_t n = wp_rfcomm_command(0, WP_RFCOMM_SABM, frame, sizeof(frame));
    CHECK(n == 4, "RFCOMM SABM length");
    uint8_t dlci = 99, ctrl = 0;
    const uint8_t *info = NULL;
    size_t info_len = 99;
    CHECK(wp_rfcomm_try_parse(frame, n, &dlci, &ctrl, &info, &info_len), "parse SABM");
    CHECK(dlci == 0 && ctrl == WP_RFCOMM_SABM && info_len == 0, "SABM fields");

    const char *msg = "AT+BRSF=100\r";
    n = wp_rfcomm_data_credits(4, 3, (const uint8_t *)msg, strlen(msg), frame, sizeof(frame));
    CHECK(n > 6, "RFCOMM UIH credits length");
    CHECK(wp_rfcomm_credits(frame, n) == 3u, "RFCOMM credit byte");
    CHECK(wp_rfcomm_try_parse(frame, n, &dlci, &ctrl, &info, &info_len), "parse UIH credits");
    CHECK(dlci == 4 && ctrl == WP_RFCOMM_UIH && info_len == strlen(msg), "UIH fields");
    CHECK(memcmp(info, msg, info_len) == 0, "UIH payload");

    n = wp_rfcomm_param_neg(2, frame, sizeof(frame));
    CHECK(n == 14, "RFCOMM PN length");
    printf("[PASS] rfcomm\n");
}

typedef struct ag_test_state {
    int replies;
    bool connected;
    bool codec_ok;
} ag_test_state_t;

static void on_ag_reply(void *ctx, const wp_hfp_ag_reply_t *r) {
    ag_test_state_t *st = (ag_test_state_t *)ctx;
    st->replies++;
    if (r->event == WP_AG_EVENT_CONNECTED) st->connected = true;
    if (r->event == WP_AG_EVENT_CODEC_CONFIRMED) st->codec_ok = true;
}

static void test_hfp_ag(void) {
    wp_hfp_ag_t ag;
    wp_hfp_ag_init(&ag);
    ag_test_state_t st = {0};

    const char *seq = "AT+BRSF=123\rAT+BAC=1,2,127\rAT+CIND=?\rAT+CIND?\rAT+CMER=3,0,0,1\r";
    wp_hfp_ag_feed(&ag, (const uint8_t *)seq, strlen(seq), on_ag_reply, &st);
    CHECK(st.replies == 5, "AG replies count");
    CHECK(st.connected && ag.connected, "AG connected");
    CHECK(wp_hfp_ag_has_codec(&ag, 127) && wp_hfp_ag_has_codec(&ag, 2), "AG codecs parsed");

    char bcs[64];
    size_t blen = wp_hfp_ag_select_codec(&ag, 127, bcs);
    CHECK(blen > 0 && strstr(bcs, "+BCS: 127") != NULL, "AG BCS command");

    const char *conf = "AT+BCS=127\r";
    wp_hfp_ag_feed(&ag, (const uint8_t *)conf, strlen(conf), on_ag_reply, &st);
    CHECK(st.codec_ok && ag.codec == 127, "AG codec confirmed");
    printf("[PASS] hfp_ag\n");
}

static void test_hci_proxy(void) {
    wp_hci_callbacks_t cbs = {0};
    wp_hci_proxy_t *p = wp_hci_create(&cbs);
    CHECK(p != NULL, "hci create");

    /* Command Complete for HCI_Reset (0x0C03) */
    uint8_t reset_cc[6] = { 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00 };
    wp_hci_feed_events(p, reset_cc, sizeof(reset_cc), true);
    uint8_t out[64];
    bool ended = false;
    size_t n = wp_hci_take(p, true, out, sizeof(out), &ended);
    CHECK(n == 6 && out[0] == 0x0E, "HCI reset event forwarded");

    /* Command Complete for Read_Buffer_Size (0x1005) */
    uint8_t rbs_cc[13] = { 0x0E, 0x0B, 0x01, 0x05, 0x10, 0x00, 0xFD, 0x03, 0x3C, 0x08, 0x00, 0x04, 0x00 };
    wp_hci_feed_events(p, rbs_cc, sizeof(rbs_cc), true);
    n = wp_hci_take(p, true, out, sizeof(out), &ended);
    CHECK(n == 13, "Read_Buffer_Size forwarded");

    /* Connection Complete for ACL handle 0x0042 */
    uint8_t conn[13] = { 0x03, 0x0B, 0x00, 0x42, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x01, 0x00 };
    wp_hci_feed_events(p, conn, sizeof(conn), true);
    CHECK(wp_hci_link_exists(p, 0x0042), "ACL handle tracked");
    CHECK(wp_hci_acl_up(p, 0x665544332211ULL), "ACL address tracked");

    /* Inbound L2CAP Connection Request for SDP (PSM 0x0001, SCID 0x0104) */
    uint8_t sdp_conn[16] = {
        0x42, 0x20, 0x0C, 0x00, /* HCI handle 0x0042, PB=2, len=12 */
        0x08, 0x00, 0x01, 0x00, /* L2CAP len=8, CID=0x0001 (signaling) */
        0x02, 0x06, 0x04, 0x00, /* ConnReq, id=6, len=4 */
        0x01, 0x00, 0x04, 0x01  /* PSM=0x0001 (SDP), SCID=0x0104 */
    };
    wp_hci_feed_acl(p, sdp_conn, sizeof(sdp_conn));
    n = wp_hci_take(p, false, out, sizeof(out), &ended);
    CHECK(n == sizeof(sdp_conn), "SDP ConnReq forwarded to Windows");

    /* Bloated Windows 0x1200 SDP response with duplicate records + continuation state */
    uint8_t bloated_sdp[82] = {
        0x42, 0x00, 0x4E, 0x00, /* HCI handle 0x0042, len=78 */
        0x4A, 0x00, 0x04, 0x01, /* L2CAP len=74, CID=0x0104 */
        0x07, 0x00, 0x01, 0x00, 0x45, 0x00, 0x40, 0x36, 0x01, 0x04,
        0x35, 0x18, 0x09, 0x02, 0x01, 0x09, 0x00, 0x06, 0x09, 0x02, 0x02, 0x09, 0x00, 0x01,
        0x09, 0x02, 0x03, 0x09, 0x0A, 0x00, 0x09, 0x02, 0x05, 0x09, 0x00, 0x01,
        0x35, 0x18, 0x09, 0x02, 0x01, 0x09, 0x00, 0x06, 0x09, 0x02, 0x02, 0x09, 0x00, 0x01,
        0x09, 0x02, 0x03, 0x09, 0x0A, 0x00, 0x09, 0x02, 0x05, 0x09, 0x00, 0x01,
        0x35, 0x18, 0x09, 0x02, 0x01, 0x09, 0x00, 0x06, 0x09, 0x02, 0x1A, 0x43
    };
    size_t sdp_len = sizeof(bloated_sdp);
    bool dropped = wp_hci_filter_windows_acl(p, bloated_sdp, &sdp_len);
    CHECK(!dropped, "deduped SDP response is sent, not dropped");
    CHECK(sdp_len == 44u, "deduped SDP HCI packet shrunk to 44 bytes");
    CHECK(bloated_sdp[2] == 40u && bloated_sdp[4] == 36u, "HCI and L2CAP lengths updated");
    CHECK(bloated_sdp[8] == 0x07u && bloated_sdp[12] == 0x1Fu && bloated_sdp[14] == 0x1Cu, "SDP header lengths updated");
    CHECK(bloated_sdp[15] == 0x35u && bloated_sdp[16] == 0x1Au && bloated_sdp[43] == 0x00u, "single record + zero continuation");

    /* Disconnection Complete */
    uint8_t disc[6] = { 0x05, 0x04, 0x00, 0x42, 0x00, 0x13 };
    wp_hci_feed_events(p, disc, sizeof(disc), true);
    CHECK(!wp_hci_link_exists(p, 0x0042), "ACL handle removed");

    wp_hci_destroy(p);
    printf("[PASS] hci_proxy\n");
}

static void test_jitter_native(void) {
    void *j = wpn_jitter_create(NULL, NULL);
    CHECK(j != NULL, "wpn_jitter_create");
    wpn_jitter_reset(j);
    int16_t in[480];
    for (int i = 0; i < 480; i++) in[i] = (int16_t)(i * 10);
    wpn_jitter_push(j, in, 480, 0);
    float out[480];
    wpn_jitter_pull(j, out, 480);
    wpn_jitter_stats st = {0};
    wpn_jitter_get_stats(j, &st);
    CHECK(st.received == 480 && st.sent == 480, "jitter stats tracked");
    printf("[PASS] xpods_native jitter\n");
}

static void test_cui_sw_headless(void) {
    cui_sw_renderer *sw = cui_sw_create();
    CHECK(sw != NULL, "cui_sw_create");
    cui_ctx_desc desc = {0};
    desc.renderer = cui_sw_iface(sw);
    cui_ctx *ui = cui_create(&desc);
    CHECK(ui != NULL, "cui_create");

    const int W = 360, H = 200;
    uint32_t *pixels = (uint32_t *)calloc((size_t)(W * H), sizeof(uint32_t));
    CHECK(pixels != NULL, "framebuffer alloc");

    cui_set_viewport(ui, (float)W, (float)H, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    cui_column(ui, .pad = 16, .gap = 8) {
        cui_heading(ui, "XPods C99", 2);
        cui_button(ui, "Connect", .variant = CUI_BUTTON_PRIMARY);
    }
    cui_end_frame(ui);
    cui_sw_render(sw, cui_get_draw_data(ui), pixels, W, H, W * 4, CUI_SW_BGRA);

    int non_zero = 0;
    for (int i = 0; i < W * H; i++) {
        if (pixels[i] != 0) non_zero++;
    }
    CHECK(non_zero > 1000, "CUI software render produced non-blank pixels");

    free(pixels);
    cui_destroy(ui);
    cui_sw_destroy(sw);
    printf("[PASS] yappologistic/CUI headless SW render (%d lit pixels)\n", non_zero);
}

static void test_security_and_refcount_regressions(void) {
    /* 1. Link key redaction includes Write_Stored_Link_Key (0x0C11). */
    CHECK(wp_hci_opcode_carries_key(0x0C11u), "0x0C11 redacted");
    CHECK(wp_hci_opcode_carries_key(0x040Bu), "0x040B redacted");
    CHECK(!wp_hci_opcode_carries_key(0x0C03u), "HCI_Reset not redacted");

    /* 2. URB refcounting keeps URB alive until final wp_urb_free. */
    wp_urb_t *u = wp_urb_alloc();
    CHECK(u != NULL && u->refcount == 1, "URB starts with refcount 1");
    u->data = (uint8_t *)malloc(16);
    CHECK(u->data != NULL, "URB payload allocated");
    wp_urb_add_ref(u);
    CHECK(u->refcount == 2, "URB refcount incremented to 2");
    wp_urb_free(u);
    CHECK(u->refcount == 1 && u->data != NULL, "URB alive after first release");
    wp_urb_free(u);

    /* 3. AAP open cancel + link-drop cleanup leaves no busy leak and tears down cleanly. */
    wp_hci_callbacks_t cbs = {0};
    wp_hci_proxy_t *p = wp_hci_create(&cbs);
    CHECK(p != NULL, "hci create for AAP refcount test");
    uint8_t conn[13] = { 0x03, 0x0B, 0x00, 0x55, 0x00, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01, 0x00 };
    wp_hci_feed_events(p, conn, sizeof(conn), true);
    HANDLE cancel = CreateEventW(NULL, TRUE, TRUE, NULL);
    wp_aap_channel_t *ch = NULL;
    int err = wp_hci_open_aap(p, 0xFFEEDDCCBBAAULL, cancel, &ch);
    CHECK(err != 0 && ch == NULL, "cancelled open fails cleanly");
    /* A second attempt must not return WP_ERR_BUSY. */
    int err2 = wp_hci_open_aap(p, 0xFFEEDDCCBBAAULL, cancel, &ch);
    CHECK(err2 == err && ch == NULL, "second open after cancel is not busy");
    CloseHandle(cancel);
    wp_hci_destroy(p);

    /* 4. radio_link teardown drains pending EP0 worker and rejects post-close enqueues. */
    wp_hci_proxy_t *p2 = wp_hci_create(&cbs);
    CHECK(p2 != NULL, "hci create for radio_link teardown test");
    wp_radio_link_t *rl = wp_radio_link_create(INVALID_SOCKET, NULL, p2, NULL, NULL);
    CHECK(rl != NULL, "radio_link create with NULL dev");
    const uint8_t hci_reset[3] = { 0x03u, 0x0Cu, 0x00u };
    wp_radio_link_send_own_cmd(rl, hci_reset, sizeof(hci_reset));
    wp_radio_link_run(rl);
    wp_radio_link_send_own_cmd(rl, hci_reset, sizeof(hci_reset));
    wp_radio_link_destroy(rl);
    wp_hci_destroy(p2);
    printf("[PASS] security_and_refcount_regressions\n");
}

int main(void) {
    test_pipe_proto();
    test_rfcomm();
    test_hfp_ag();
    test_hci_proxy();
    test_security_and_refcount_regressions();
    test_jitter_native();
    test_cui_sw_headless();
    if (g_failures == 0) {
        printf("\nALL PHASE 1 TESTS PASSED.\n");
        return 0;
    }
    fprintf(stderr, "\n%d TEST(S) FAILED.\n", g_failures);
    return 1;
}
