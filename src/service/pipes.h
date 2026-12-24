#ifndef XPODS_SERVICE_PIPES_H
#define XPODS_SERVICE_PIPES_H

#include <stdint.h>
#include <stdbool.h>
#include "common/pipe_proto.h"
#include "service/updater.h"

typedef struct wp_hci_proxy wp_hci_proxy_t;
typedef struct wp_engine wp_engine_t;

typedef struct wp_aap_pipe_server wp_aap_pipe_server_t;
typedef struct wp_mic_pipe_server wp_mic_pipe_server_t;
typedef struct wp_status_pipe_server wp_status_pipe_server_t;

/* Callback table so pipes.c can talk to HciProxy and Engine cleanly. */
typedef struct wp_pipe_host {
    void *hci;
    void *engine;

    /* HciProxy hooks (implemented in hci_proxy.c) */
    int  (*aap_open)(void *hci, uint64_t address, HANDLE cancel_event, void **out_ch);
    void (*aap_close)(void *hci, void *ch);
    void (*aap_add_ref)(void *hci, void *ch);
    void (*aap_release)(void *hci, void *ch);
    bool (*aap_send)(void *hci, void *ch, const uint8_t *data, size_t len);
    void (*aap_voice_msg)(void *hci, void *ch, const uint8_t *data, size_t len);
    /* Dequeues the next outbound message from ch->messages (blocks until message, close, or error).
     * Returns malloc'd buffer + len (caller frees via aap_msg_sent), or NULL when channel ended. */
    uint8_t *(*aap_next_msg)(void *hci, void *ch, size_t *out_len);
    void (*aap_msg_sent)(void *hci, void *ch, uint8_t *msg, size_t len);

    /* Engine hooks (implemented in engine.c) */
    bool (*mic_is_capturing)(void *engine);
    void (*mic_push)(void *engine, int64_t pos, const uint8_t *pcm, size_t len);
    void (*mic_set_device)(void *engine, uint64_t address, const char *name_utf8, bool reported, bool hd);

    void (*get_service_state)(void *engine, wp_service_state_t *out_state, char *out_detail, size_t detail_cap);
    void (*get_updater_state)(void *engine, wp_updater_state_t *out_upd);
    void (*on_retry)(void *engine);
    void (*on_set_auto_update)(void *engine, bool on);
    void (*on_check_update)(void *engine);
    void (*on_update_now)(void *engine);
    void (*on_app_started)(void *engine);
    void (*on_set_hd_voice)(void *engine, uint64_t address, bool on);
} wp_pipe_host_t;

typedef struct wp_pipe_servers wp_pipe_servers_t;

wp_pipe_servers_t *wp_pipe_servers_start(const wp_pipe_host_t *host);
void wp_pipe_servers_stop(wp_pipe_servers_t *ps);

void wp_pipe_servers_notify_capture(wp_pipe_servers_t *ps, bool capturing);
void wp_pipe_servers_broadcast_status(wp_pipe_servers_t *ps, wp_service_state_t state, const char *detail);
void wp_pipe_servers_broadcast_update(wp_pipe_servers_t *ps);

#endif /* XPODS_SERVICE_PIPES_H */
