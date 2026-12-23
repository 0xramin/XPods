#include "service/hfp_ag.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

#define WP_HFP_FEATURES   0x0A00
#define WP_HFP_INDICATORS "(\"service\",(0,1)),(\"call\",(0,1)),(\"callsetup\",(0-3)),(\"callheld\",(0-2)),(\"signal\",(0-5)),(\"roam\",(0,1)),(\"battchg\",(0-5))"
#define WP_HFP_OK         "\r\nOK\r\n"
#define WP_HFP_ERROR      "\r\nERROR\r\n"

void wp_hfp_ag_init(wp_hfp_ag_t *ag) {
    memset(ag, 0, sizeof(*ag));
}

bool wp_hfp_ag_has_codec(const wp_hfp_ag_t *ag, int codec) {
    for (size_t i = 0; i < ag->codec_count; i++) {
        if (ag->codecs[i] == codec) return true;
    }
    return false;
}

size_t wp_hfp_ag_select_codec(wp_hfp_ag_t *ag, int codec, char out[64]) {
    ag->asked = codec;
    int n = snprintf(out, 64, "\r\n+BCS: %d\r\n", codec);
    return (n > 0) ? (size_t)n : 0;
}

static bool starts_with_ci(const char *s, const char *prefix) {
    size_t plen = strlen(prefix);
    for (size_t i = 0; i < plen; i++) {
        if (s[i] == '\0') return false;
        if (toupper((unsigned char)s[i]) != toupper((unsigned char)prefix[i])) return false;
    }
    return true;
}

static bool eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == *b;
}

static void handle_command(wp_hfp_ag_t *ag, const char *cmd, wp_hfp_ag_cb cb, void *ctx) {
    char reply_buf[256];
    const char *reply = WP_HFP_OK;
    wp_ag_event_t ev = WP_AG_EVENT_NONE;

    if (starts_with_ci(cmd, "AT+BRSF=")) {
        snprintf(reply_buf, sizeof(reply_buf), "\r\n+BRSF: %d\r\n%s", WP_HFP_FEATURES, WP_HFP_OK);
        reply = reply_buf;
    } else if (starts_with_ci(cmd, "AT+BAC=")) {
        ag->codec_count = 0;
        const char *p = cmd + 7;
        while (*p && ag->codec_count < WP_HFP_MAX_CODECS) {
            char *end = NULL;
            long id = strtol(p, &end, 10);
            if (end > p) {
                ag->codecs[ag->codec_count++] = (int)id;
                p = end;
            }
            if (*p == ',') p++;
            else if (end == p) break;
        }
    } else if (eq_ci(cmd, "AT+CIND=?")) {
        snprintf(reply_buf, sizeof(reply_buf), "\r\n+CIND: %s\r\n%s", WP_HFP_INDICATORS, WP_HFP_OK);
        reply = reply_buf;
    } else if (eq_ci(cmd, "AT+CIND?")) {
        reply = "\r\n+CIND: 1,0,0,0,5,0,5\r\n\r\nOK\r\n";
    } else if (starts_with_ci(cmd, "AT+CMER=")) {
        ag->connected = true;
        ev = WP_AG_EVENT_CONNECTED;
    } else if (eq_ci(cmd, "AT+CHLD=?")) {
        reply = "\r\n+CHLD: (0,1,2)\r\n\r\nOK\r\n";
    } else if (starts_with_ci(cmd, "AT+BCS=")) {
        char *end = NULL;
        long codec = strtol(cmd + 7, &end, 10);
        if (end > cmd + 7 && ag->asked != 0 && (int)codec == ag->asked) {
            ag->codec = (int)codec;
            ev = WP_AG_EVENT_CODEC_CONFIRMED;
        } else {
            reply = WP_HFP_ERROR;
            ev = WP_AG_EVENT_CODEC_REFUSED;
        }
    } else if (starts_with_ci(cmd, "AT+BVRA") || starts_with_ci(cmd, "ATD")
               || eq_ci(cmd, "ATA") || starts_with_ci(cmd, "AT+CHUP")) {
        reply = WP_HFP_ERROR;
    } else if (eq_ci(cmd, "AT+COPS?")) {
        reply = "\r\n+COPS: 0\r\n\r\nOK\r\n";
    }

    if (cb) {
        wp_hfp_ag_reply_t r;
        r.reply = (const uint8_t *)reply;
        r.reply_len = strlen(reply);
        r.event = ev;
        strncpy_s(r.command, sizeof(r.command), cmd, _TRUNCATE);
        cb(ctx, &r);
    }
}

void wp_hfp_ag_feed(wp_hfp_ag_t *ag, const uint8_t *data, size_t len, wp_hfp_ag_cb cb, void *ctx) {
    for (size_t i = 0; i < len; i++) {
        uint8_t b = data[i];
        if (b == '\r' || b == '\n') {
            if (ag->line_len > 0) {
                ag->line[ag->line_len] = '\0';
                /* Trim leading/trailing ASCII whitespace. */
                size_t start = 0;
                while (start < ag->line_len && (ag->line[start] == ' ' || ag->line[start] == '\t')) start++;
                size_t end = ag->line_len;
                while (end > start && (ag->line[end - 1] == ' ' || ag->line[end - 1] == '\t')) end--;
                ag->line[end] = '\0';
                if (end > start) {
                    handle_command(ag, ag->line + start, cb, ctx);
                }
                ag->line_len = 0;
            }
            continue;
        }
        if (ag->line_len < 256u) {
            ag->line[ag->line_len++] = (char)b;
        }
    }
}
