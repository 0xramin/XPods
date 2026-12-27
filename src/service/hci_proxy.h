#ifndef XPODS_SERVICE_HCI_PROXY_H
#define XPODS_SERVICE_HCI_PROXY_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "common/win32_sync.h"

#define WP_HCI_MAX_FRAGMENTS 16

typedef struct wp_hci_fragment {
    uint8_t *data;
    size_t len;
} wp_hci_fragment_t;

typedef struct wp_hci_voice_info {
    bool active;
    int handle;
    int tx_length;
    bool transparent;
} wp_hci_voice_info_t;

typedef struct wp_hci_proxy wp_hci_proxy_t;
typedef struct wp_aap_channel wp_aap_channel_t;

typedef struct wp_hci_callbacks {
    void *ctx;
    void (*send_acl)(void *ctx, uint32_t seq, const wp_hci_fragment_t *frags, size_t count);
    void (*send_cmd)(void *ctx, const uint8_t *cmd, size_t len);
    void (*on_trouble)(void *ctx, const char *reason);
    void (*on_call_audio_started)(void *ctx);
    void (*on_call_audio_ended)(void *ctx);
    void (*on_acl_changed)(void *ctx, uint64_t address);
    void (*on_voice_link_changed)(void *ctx, const wp_hci_voice_info_t *info);
    bool (*hd_voice_on)(void *ctx, uint64_t address);
} wp_hci_callbacks_t;

wp_hci_proxy_t *wp_hci_create(const wp_hci_callbacks_t *cbs);
void wp_hci_destroy(wp_hci_proxy_t *p);

void wp_hci_set_sender_active(wp_hci_proxy_t *p, bool active);
void wp_hci_set_cmd_sender_active(wp_hci_proxy_t *p, bool active);

bool wp_hci_acl_up(wp_hci_proxy_t *p, uint64_t address);
bool wp_hci_call_audio_active(wp_hci_proxy_t *p);
bool wp_hci_get_manufacturer(wp_hci_proxy_t *p, uint16_t *out_mfg);
int64_t wp_hci_unanswered_ms(wp_hci_proxy_t *p);
bool wp_hci_own_command_pending(wp_hci_proxy_t *p);
void wp_hci_own_command_sent(wp_hci_proxy_t *p, uint16_t opcode);
void wp_hci_own_command_failed(wp_hci_proxy_t *p, uint16_t opcode);
bool wp_hci_opcode_carries_key(uint16_t op);

void wp_hci_rewrite_command(wp_hci_proxy_t *p, uint8_t *cmd, size_t len);
bool wp_hci_on_command(wp_hci_proxy_t *p, const uint8_t *cmd, size_t len);
bool wp_hci_call_audio_held(wp_hci_proxy_t *p);

void wp_hci_feed_events(wp_hci_proxy_t *p, const uint8_t *data, size_t len, bool complete);
void wp_hci_feed_acl(wp_hci_proxy_t *p, const uint8_t *data, size_t len);
size_t wp_hci_take(wp_hci_proxy_t *p, bool events, uint8_t *dest, size_t cap, bool *out_ended);
void wp_hci_put_back(wp_hci_proxy_t *p, bool events, const uint8_t *data, size_t len, bool ended);

bool wp_hci_filter_windows_acl(wp_hci_proxy_t *p, uint8_t *packets, size_t *len_inout);
bool wp_hci_reserve_out(wp_hci_proxy_t *p, const uint8_t *packets, size_t len, bool (*cancelled)(void *ctx), void *ctx);
bool wp_hci_try_reserve_own(wp_hci_proxy_t *p, const wp_hci_fragment_t *frags, size_t count);
void wp_hci_unreserve_out(wp_hci_proxy_t *p, const uint8_t *packets, size_t len);
bool wp_hci_must_defer(wp_hci_proxy_t *p, int handle);
bool wp_hci_link_exists(wp_hci_proxy_t *p, int handle);

/* AAP channel pipe API. */
int wp_hci_open_aap(wp_hci_proxy_t *p, uint64_t address, HANDLE cancel_event, wp_aap_channel_t **out_ch);
void wp_hci_close_aap(wp_hci_proxy_t *p, wp_aap_channel_t *ch);
void wp_hci_aap_add_ref(wp_aap_channel_t *ch);
void wp_hci_aap_release(wp_aap_channel_t *ch);
bool wp_hci_send_aap(wp_hci_proxy_t *p, wp_aap_channel_t *ch, const uint8_t *data, size_t len);
uint8_t *wp_hci_aap_next_msg(wp_hci_proxy_t *p, wp_aap_channel_t *ch, size_t *out_len);
void wp_hci_aap_msg_sent(wp_hci_proxy_t *p, wp_aap_channel_t *ch, uint8_t *msg, size_t len);

/* HD voice API. */
void wp_hci_hd_voice_changed(wp_hci_proxy_t *p, uint64_t address);
void wp_hci_on_voice_message(wp_hci_proxy_t *p, wp_aap_channel_t *ch, const uint8_t *msg, size_t len);
void wp_hci_on_voice_in(wp_hci_proxy_t *p, int handle, const uint8_t *payload, size_t len);
size_t wp_hci_take_voice_out(wp_hci_proxy_t *p, uint8_t *out, size_t length);

#endif /* XPODS_SERVICE_HCI_PROXY_H */
