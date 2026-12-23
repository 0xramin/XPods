#ifndef XPODS_SERVICE_HFP_AG_H
#define XPODS_SERVICE_HFP_AG_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef enum wp_ag_event {
    WP_AG_EVENT_NONE = 0,
    WP_AG_EVENT_CONNECTED,
    WP_AG_EVENT_CODEC_CONFIRMED,
    WP_AG_EVENT_CODEC_REFUSED
} wp_ag_event_t;

#define WP_HFP_MAX_CODECS 16

typedef struct wp_hfp_ag {
    char line[257];
    size_t line_len;
    int asked;
    int codecs[WP_HFP_MAX_CODECS];
    size_t codec_count;
    bool connected;
    int codec;
} wp_hfp_ag_t;

typedef struct wp_hfp_ag_reply {
    const uint8_t *reply;
    size_t reply_len;
    wp_ag_event_t event;
    char command[257];
} wp_hfp_ag_reply_t;

typedef void (*wp_hfp_ag_cb)(void *ctx, const wp_hfp_ag_reply_t *r);

void wp_hfp_ag_init(wp_hfp_ag_t *ag);
void wp_hfp_ag_feed(wp_hfp_ag_t *ag, const uint8_t *data, size_t len, wp_hfp_ag_cb cb, void *ctx);
size_t wp_hfp_ag_select_codec(wp_hfp_ag_t *ag, int codec, char out[64]);
bool wp_hfp_ag_has_codec(const wp_hfp_ag_t *ag, int codec);

#endif /* XPODS_SERVICE_HFP_AG_H */
