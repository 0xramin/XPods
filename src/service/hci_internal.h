#ifndef XPODS_SERVICE_HCI_INTERNAL_H
#define XPODS_SERVICE_HCI_INTERNAL_H

#include "common/win32_sync.h"
#include "common/pipe_proto.h"
#include "common/log.h"
#include "service/hci_proxy.h"
#include "service/rfcomm.h"
#include "service/hfp_ag.h"
#include "service/bt_registry.h"

#define WP_AAP_PSM              0x1001u
#define WP_RFCOMM_PSM           0x0003u
#define WP_AVDTP_PSM            0x0019u
#define WP_FIRST_CID            0x7F40u
#define WP_OUR_MTU              WP_MAX_AAP_PACKET
#define WP_MAX_OURS_OUTSTANDING 1
#define WP_STALLED_BUFFERS_MS   500

#define WP_AVDTP_SET_CONFIG     0x03u
#define WP_AVDTP_OPEN           0x06u
#define WP_AVDTP_START          0x07u
#define WP_AVDTP_CLOSE          0x08u
#define WP_AVDTP_SUSPEND        0x09u

#define WP_MAX_LINKS            32
#define WP_MAX_SCO_LINKS        8
#define WP_MAX_PENDING_REQS     64
#define WP_MAX_U16_MAP          32
#define WP_MAX_U16_SET          32
#define WP_MAX_OWNERS           512

typedef enum wp_acl_route {
    WP_ROUTE_UNDECIDED = 0,
    WP_ROUTE_WINDOWS   = 1,
    WP_ROUTE_OURS      = 2
} wp_acl_route_t;

typedef enum wp_decline_step {
    WP_DECLINE_WAITING = 0,
    WP_DECLINE_CONNECTING,
    WP_DECLINE_MUX,
    WP_DECLINE_PN,
    WP_DECLINE_DLC,
    WP_DECLINE_OPEN,
    WP_DECLINE_CLOSING_DLC,
    WP_DECLINE_CLOSING_MUX,
    WP_DECLINE_CLOSING
} wp_decline_step_t;

typedef enum wp_voice_step {
    WP_VSTEP_SELECTING = 0,
    WP_VSTEP_SETTING,
    WP_VSTEP_CHECKING,
    WP_VSTEP_UP,
    WP_VSTEP_STOPPING
} wp_voice_step_t;

typedef struct wp_voice_attempt {
    int codec;
    uint32_t bandwidth;
    uint16_t max_latency;
    uint16_t voice_setting;
    uint8_t retransmission;
    uint16_t packet_types;
} wp_voice_attempt_t;

typedef struct wp_hci_msg {
    uint8_t *data;
    size_t len;
    struct wp_hci_msg *next;
} wp_hci_msg_t;

typedef struct wp_hci_link wp_hci_link_t;

struct wp_aap_channel {
    wp_hci_link_t *link;
    uint16_t local_cid;
    uint16_t remote_cid;
    bool request_sent;
    bool remote_configured;
    bool local_configured;
    bool is_open;

    SRWLOCK msg_lock;
    CONDITION_VARIABLE msg_cv;
    wp_hci_msg_t *msg_head;
    wp_hci_msg_t *msg_tail;
    bool msg_closed;

    bool opened_done;
    int opened_err;
    HANDLE opened_event;

    volatile LONG queued_audio;
    volatile LONG64 dropped_audio;
    volatile LONG queued_voice;
    volatile LONG64 dropped_voice;

    SRWLOCK downlink_lock;
    uint8_t *downlink;
    size_t downlink_len;
    size_t downlink_cap;
    size_t max_downlink;
    uint8_t *silence;
    size_t silence_len;
    int64_t silent_fills;
    int64_t overflow_bytes;
    int codec;
    uint8_t seq;
    int h2;

    volatile LONG refcount;
};

typedef struct wp_hf_decline {
    uint16_t local_cid;
    uint8_t dlci;
    uint16_t remote_cid;
    bool remote_configured;
    bool local_configured;
    wp_decline_step_t step;
    bool has_gateway;
    wp_hfp_ag_t gateway;
    int remote_credits;
    int received;
} wp_hf_decline_t;

typedef struct wp_voice_link {
    wp_aap_channel_t *owner;
    wp_voice_attempt_t attempts[16];
    size_t attempt_count;
    size_t index;
    wp_voice_step_t step;
    int handle;
    int slots;
    int rx_length;
    int tx_length;
    int generation;
    bool stop_wanted;
    bool retrying;
    bool waiting_for_a2dp;
    uint64_t check_start_ms;
    size_t check_bytes;
} wp_voice_link_t;

typedef struct wp_avdtp_state {
    uint16_t signal_local;
    uint16_t signal_remote;
    uint16_t media_remote;
    uint8_t seid;
    bool streaming;
    bool windows_streaming;
    int last_windows_label;
    int own_label;
    int own_sent;
} wp_avdtp_state_t;

typedef struct wp_hci_req {
    bool used;
    uint8_t id;
    wp_aap_channel_t *ch;
    uint8_t code;
    uint16_t cid;
} wp_hci_req_t;

typedef struct wp_u16_kv {
    bool used;
    uint16_t key;
    uint16_t val;
} wp_u16_kv_t;

typedef struct wp_u16_set_entry {
    bool used;
    uint16_t val;
} wp_u16_set_entry_t;

struct wp_hci_link {
    bool used;
    int handle;
    uint64_t address;
    bool le;
    bool encrypted;
    bool call_audio;
    bool mic_streaming;
    bool mic_reported;
    uint64_t mic_changed_at;
    uint64_t mic_stop_sent_at;

    /* Ring of owner flags: true = ours, false = Windows. */
    uint8_t owners[WP_MAX_OWNERS];
    size_t owners_head;
    size_t owners_count;

    int windows_remaining;
    bool inbound_ours;
    uint8_t *rx_pdu;
    size_t rx_pdu_len;
    size_t rx_have;

    wp_aap_channel_t *aap;
    bool aap_device;
    wp_hf_decline_t *decline;
    wp_voice_link_t *voice;
    wp_aap_channel_t *voice_wanted;
    int gateway_retries;
    uint64_t gateway_not_before;

    wp_u16_set_entry_t windows_rfcomm[WP_MAX_U16_SET];
    wp_u16_kv_t rfcomm_requests[WP_MAX_U16_MAP];
    wp_u16_kv_t rfcomm_answered[WP_MAX_U16_MAP];
    wp_u16_set_entry_t rfcomm_incoming[WP_MAX_U16_SET];

    bool has_avdtp;
    wp_avdtp_state_t avdtp;
    wp_u16_kv_t avdtp_requests[WP_MAX_U16_MAP];
    wp_u16_set_entry_t avdtp_incoming[WP_MAX_U16_SET];

    bool a2dp_held;
    bool a2dp_restart;
    bool dropping_pdu;

    uint16_t sdp_remote;
    bool sdp_dedup_logged;

    uint8_t next_id;
    wp_hci_req_t reqs[WP_MAX_PENDING_REQS];
};

typedef struct wp_byte_chunk {
    uint8_t *data;
    size_t len; /* 0 = packet boundary marker */
    struct wp_byte_chunk *next;
} wp_byte_chunk_t;

typedef struct wp_byte_queue {
    wp_byte_chunk_t *head;
    wp_byte_chunk_t *tail;
    size_t offset;
} wp_byte_queue_t;

typedef struct wp_sco_entry {
    bool used;
    int handle;
    uint64_t address;
} wp_sco_entry_t;

typedef struct wp_repeat_entry {
    bool used;
    char key[48];
    int count;
} wp_repeat_entry_t;

struct wp_hci_proxy {
    wp_hci_callbacks_t cbs;
    SRWLOCK gate;
    CONDITION_VARIABLE buf_cv;

    bool sender_active;
    bool cmd_sender_active;
    volatile LONG64 command_sent_at;
    volatile LONG own_opcode;

    wp_hci_link_t links[WP_MAX_LINKS];
    wp_sco_entry_t sco_links[WP_MAX_SCO_LINKS];
    wp_hci_link_t *voice_link;
    int voice_truncated_codecs[8];
    size_t voice_truncated_count;
    wp_hci_link_t *held_call_audio;
    uint64_t held_since;

    int acl_buffers;
    int acl_max_length;
    bool le_shared;
    int outstanding;
    uint16_t next_cid;

    uint8_t event_buf[257];
    size_t event_have;
    wp_byte_queue_t events_out;

    uint8_t acl_head[20];
    size_t acl_head_have;
    wp_acl_route_t acl_route;
    size_t acl_remaining;
    int acl_handle;
    uint8_t *acl_ours;
    size_t acl_ours_len;
    size_t acl_ours_have;
    wp_byte_queue_t acl_out;

    bool acl_framed;
    bool has_local_version;
    uint8_t local_version[8];
    uint64_t local_address;

    HANDLE stop_event;
    volatile LONG active_timers;
    HANDLE timers_done_ev;
    volatile LONG shutting_down;
};

/* Helpers shared across hci_proxy.c, hci_avdtp.c, hci_voice.c (caller holds p->gate). */
wp_hci_link_t *hci_find_link_by_handle(wp_hci_proxy_t *p, int handle);
wp_hci_link_t *hci_find_link_by_addr(wp_hci_proxy_t *p, uint64_t addr);
bool hci_has_sco(wp_hci_proxy_t *p, uint64_t addr);
bool hci_counted(const wp_hci_proxy_t *p, const wp_hci_link_t *link);
uint16_t hci_next_cid(wp_hci_proxy_t *p);
uint64_t hci_read_bdaddr(const uint8_t *b);
void hci_byteq_add(wp_byte_queue_t *q, const uint8_t *data, size_t len);
void hci_byteq_end(wp_byte_queue_t *q);
void hci_byteq_clear(wp_byte_queue_t *q);
void hci_byteq_put_back(wp_byte_queue_t *q, const uint8_t *data, size_t len, bool ended);
size_t hci_byteq_take(wp_byte_queue_t *q, uint8_t *dest, size_t cap, bool *out_ended);
void hci_send_l2cap(wp_hci_proxy_t *p, wp_hci_link_t *link, uint16_t cid, const uint8_t *payload, size_t len);
void hci_for_each_packet(const uint8_t *data, size_t len,
                         void (*cb)(void *ctx, int handle, int pb, const uint8_t *payload, size_t plen),
                         void *ctx);
void hci_aap_add_ref(wp_aap_channel_t *ch);
void hci_aap_release(wp_aap_channel_t *ch);
bool hci_timer_enter(wp_hci_proxy_t *p);
void hci_timer_leave(wp_hci_proxy_t *p);
bool hci_timer_wait(wp_hci_proxy_t *p, DWORD ms);
void hci_aap_send_voice_state(wp_aap_channel_t *ch, uint8_t state, int codec, int slots, int rx_len, int tx_len);
void hci_aap_send_voice_data(wp_aap_channel_t *ch, const uint8_t *payload, size_t len);
void hci_aap_add_downlink(wp_aap_channel_t *ch, const uint8_t *data, size_t len);
void hci_aap_set_silence(wp_aap_channel_t *ch, const uint8_t *unit, size_t len);
size_t hci_aap_take_downlink(wp_aap_channel_t *ch, uint8_t *out, size_t length);

/* Decline helpers implemented in hci_proxy.c */
void hci_connect_decline_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_hf_decline_t *d);
void hci_close_decline_locked(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_hf_decline_t *d);

/* AVDTP helpers implemented in hci_avdtp.c */
void hci_avdtp_note_inbound_sig(wp_hci_proxy_t *p, wp_hci_link_t *link, const uint8_t *sig, size_t len);
bool hci_avdtp_is_own_answer(const wp_hci_link_t *link, uint16_t cid, const uint8_t *l2, size_t len);
void hci_avdtp_on_own_answer(wp_hci_proxy_t *p, wp_hci_link_t *link, const uint8_t *l2, size_t len);
bool hci_avdtp_hold_a2dp(wp_hci_proxy_t *p, wp_hci_link_t *link);
void hci_avdtp_release_a2dp(wp_hci_proxy_t *p, wp_hci_link_t *link);
void hci_avdtp_restart_after_mic(wp_hci_proxy_t *p, wp_hci_link_t *link);
void hci_avdtp_end_restart(wp_hci_proxy_t *p, wp_hci_link_t *link);

/* Voice / HD-voice helpers implemented in hci_voice.c */
void hci_voice_note_windows_rfcomm(wp_hci_proxy_t *p, wp_hci_link_t *link, const uint8_t *sig, size_t len);
void hci_voice_note_inbound_rfcomm(wp_hci_proxy_t *p, wp_hci_link_t *link, uint8_t code, uint8_t id, const uint8_t *d, size_t len);
void hci_voice_decline_ended(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_hf_decline_t *d);
void hci_voice_on_gateway_data(wp_hci_proxy_t *p, wp_hci_link_t *link, wp_hf_decline_t *d, const uint8_t *info, size_t len);
void hci_voice_continue_after_suspend(wp_hci_proxy_t *p, wp_hci_link_t *link);
void hci_voice_stop(wp_hci_proxy_t *p, wp_hci_link_t *link, const char *why);
void hci_voice_end_on_link_loss(wp_hci_proxy_t *p, wp_hci_link_t *link);
bool hci_voice_on_event(wp_hci_proxy_t *p, const uint8_t *e, size_t len);

/* Small u16 map/set helpers */
static inline bool u16_set_contains(const wp_u16_set_entry_t *set, size_t cap, uint16_t val) {
    for (size_t i = 0; i < cap; i++) if (set[i].used && set[i].val == val) return true;
    return false;
}
static inline void u16_set_add(wp_u16_set_entry_t *set, size_t cap, uint16_t val) {
    if (u16_set_contains(set, cap, val)) return;
    for (size_t i = 0; i < cap; i++) {
        if (!set[i].used) { set[i].used = true; set[i].val = val; return; }
    }
}
static inline bool u16_set_remove(wp_u16_set_entry_t *set, size_t cap, uint16_t val) {
    for (size_t i = 0; i < cap; i++) {
        if (set[i].used && set[i].val == val) { set[i].used = false; return true; }
    }
    return false;
}
static inline size_t u16_set_count(const wp_u16_set_entry_t *set, size_t cap) {
    size_t n = 0;
    for (size_t i = 0; i < cap; i++) if (set[i].used) n++;
    return n;
}
static inline void u16_map_put(wp_u16_kv_t *m, size_t cap, uint16_t key, uint16_t val) {
    for (size_t i = 0; i < cap; i++) {
        if (m[i].used && m[i].key == key) { m[i].val = val; return; }
    }
    for (size_t i = 0; i < cap; i++) {
        if (!m[i].used) { m[i].used = true; m[i].key = key; m[i].val = val; return; }
    }
}
static inline bool u16_map_get(const wp_u16_kv_t *m, size_t cap, uint16_t key, uint16_t *out_val) {
    for (size_t i = 0; i < cap; i++) {
        if (m[i].used && m[i].key == key) { if (out_val) *out_val = m[i].val; return true; }
    }
    return false;
}
static inline bool u16_map_remove(wp_u16_kv_t *m, size_t cap, uint16_t key, uint16_t *out_val) {
    for (size_t i = 0; i < cap; i++) {
        if (m[i].used && m[i].key == key) {
            if (out_val) *out_val = m[i].val;
            m[i].used = false;
            return true;
        }
    }
    return false;
}

#endif /* XPODS_SERVICE_HCI_INTERNAL_H */
