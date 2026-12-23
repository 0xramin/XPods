#ifndef XPODS_SERVICE_RFCOMM_H
#define XPODS_SERVICE_RFCOMM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define WP_RFCOMM_SABM          0x2Fu
#define WP_RFCOMM_UA            0x63u
#define WP_RFCOMM_DM            0x0Fu
#define WP_RFCOMM_DISC          0x43u
#define WP_RFCOMM_UIH           0xEFu
#define WP_RFCOMM_PN_TYPE       0x20u
#define WP_RFCOMM_POLL_FINAL    0x10u
#define WP_RFCOMM_INITIAL_CRED  7u
#define WP_RFCOMM_MAX_FRAME     127u

/* Builds into out (must be >= info_len + 6). Returns frame length, or 0 on overflow. */
size_t wp_rfcomm_command(uint8_t dlci, uint8_t control, uint8_t *out, size_t out_cap);
size_t wp_rfcomm_response(uint8_t dlci, uint8_t control, uint8_t *out, size_t out_cap);
size_t wp_rfcomm_data(uint8_t dlci, const uint8_t *info, size_t info_len, uint8_t *out, size_t out_cap);
size_t wp_rfcomm_data_credits(uint8_t dlci, uint8_t credits, const uint8_t *info, size_t info_len, uint8_t *out, size_t out_cap);
size_t wp_rfcomm_modem_status(uint8_t dlci, uint8_t *out, size_t out_cap);
size_t wp_rfcomm_param_neg(uint8_t dlci, uint8_t *out, size_t out_cap);

uint8_t wp_rfcomm_credits(const uint8_t *frame, size_t len);
uint8_t wp_rfcomm_fcs(const uint8_t *bytes, size_t len);

bool wp_rfcomm_try_parse(const uint8_t *frame, size_t len,
                         uint8_t *out_dlci, uint8_t *out_control,
                         const uint8_t **out_info, size_t *out_info_len);

#endif /* XPODS_SERVICE_RFCOMM_H */
