#ifndef XPODS_NEARBY_PROXIMITY_H
#define XPODS_NEARBY_PROXIMITY_H

#include "core/device_state.h"
#include <bcrypt.h>

typedef struct wp_pod_batteries {
    wp_battery_t left;
    wp_battery_t right;
    wp_battery_t case_bat;
    wp_battery_t headphone;
} wp_pod_batteries_t;

static inline bool wp_pod_batteries_eq(const wp_pod_batteries_t *a, const wp_pod_batteries_t *b) {
    return wp_battery_eq(a->left, b->left)
        && wp_battery_eq(a->right, b->right)
        && wp_battery_eq(a->case_bat, b->case_bat)
        && wp_battery_eq(a->headphone, b->headphone);
}

typedef struct wp_aes_key {
    BCRYPT_KEY_HANDLE handle;
    uint8_t *obj;
    ULONG obj_len;
} wp_aes_key_t;

bool wp_prox_is_valid(uint64_t address, uint8_t address_type, const uint8_t *data, size_t len);
uint16_t wp_prox_model_id(const uint8_t *data);
bool wp_prox_is_lid_open(const uint8_t *data);
bool wp_prox_is_bud_in_case(const uint8_t *data);
bool wp_prox_are_both_in_case(const uint8_t *data);

/* IRK is reversed byte-for-byte before setting AES-128-ECB key; ENC_KEY is used as-is. */
bool wp_prox_aes_init_irk(wp_aes_key_t *key, const uint8_t irk[16]);
bool wp_prox_aes_init_enc(wp_aes_key_t *key, const uint8_t enc_key[16]);
void wp_prox_aes_destroy(wp_aes_key_t *key);

bool wp_prox_aes_encrypt_block(const wp_aes_key_t *key, const uint8_t in[16], uint8_t out[16]);
bool wp_prox_aes_decrypt_block(const wp_aes_key_t *key, const uint8_t in[16], uint8_t out[16]);

bool wp_prox_resolves(const wp_aes_key_t *irk_key, uint64_t address);
bool wp_prox_read_batteries(const uint8_t *data, size_t len, const wp_aes_key_t *enc_key,
                            bool single, const wp_pod_batteries_t *previous,
                            wp_pod_batteries_t *out);

#endif /* XPODS_NEARBY_PROXIMITY_H */
