#ifndef XPODS_SERVICE_RADIO_LINK_H
#define XPODS_SERVICE_RADIO_LINK_H

#include <stdint.h>
#include <stdbool.h>
#include "common/win32_sync.h"
#include "service/winusb_io.h"
#include "service/hci_proxy.h"

typedef struct wp_radio_link wp_radio_link_t;
typedef void (*wp_radio_reset_cb)(void *ctx);

wp_radio_link_t *wp_radio_link_create(SOCKET client, wp_winusb_dev_t *dev, wp_hci_proxy_t *hci,
                                      wp_radio_reset_cb on_reset, void *ctx);
void wp_radio_link_destroy(wp_radio_link_t *rl);

bool wp_radio_link_device_lost(const wp_radio_link_t *rl);
void wp_radio_link_close_socket(wp_radio_link_t *rl);
void wp_radio_link_set_removing(wp_radio_link_t *rl);
void wp_radio_link_run(wp_radio_link_t *rl);

/* Forwarding hooks invoked by engine's HciProxy callback bridge */
void wp_radio_link_send_internal_acl(wp_radio_link_t *rl, uint32_t seq, const wp_hci_fragment_t *frags, size_t count);
void wp_radio_link_send_own_cmd(wp_radio_link_t *rl, const uint8_t *cmd, size_t len);
void wp_radio_link_on_call_audio_started(wp_radio_link_t *rl);
void wp_radio_link_on_call_audio_ended(wp_radio_link_t *rl);
void wp_radio_link_on_voice_link_changed(wp_radio_link_t *rl, const wp_hci_voice_info_t *info);

#endif /* XPODS_SERVICE_RADIO_LINK_H */
