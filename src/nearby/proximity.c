#include "nearby/proximity.h"
#include "common/log.h"

#define PROX_LEN        27u
#define PROX_MAX_NIBBLE 10
#define PROX_MAX_LEVEL  100
#define PROX_ABSENT     0xFFu

static INIT_ONCE g_aes_once = INIT_ONCE_STATIC_INIT;
static BCRYPT_ALG_HANDLE g_aes_alg = NULL;
static ULONG g_aes_obj_len = 0;

static BOOL CALLBACK init_aes_alg(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    BCRYPT_ALG_HANDLE alg = NULL;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, NULL, 0) < 0) {
        WP_LOG_ERROR("prox", "BCryptOpenAlgorithmProvider AES failed");
        return TRUE;
    }
    if (BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB,
                          sizeof(BCRYPT_CHAIN_MODE_ECB), 0) < 0) {
        WP_LOG_ERROR("prox", "BCryptSetProperty ECB failed");
        BCryptCloseAlgorithmProvider(alg, 0);
        return TRUE;
    }
    ULONG obj_len = 0;
    ULONG cb = 0;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&obj_len, sizeof(obj_len), &cb, 0) < 0 || obj_len == 0) {
        WP_LOG_ERROR("prox", "BCryptGetProperty OBJECT_LENGTH failed");
        BCryptCloseAlgorithmProvider(alg, 0);
        return TRUE;
    }
    g_aes_alg = alg;
    g_aes_obj_len = obj_len;
    return TRUE;
}

static bool ensure_aes_alg(void) {
    InitOnceExecuteOnce(&g_aes_once, init_aes_alg, NULL, NULL);
    return g_aes_alg != NULL;
}

bool wp_prox_is_valid(uint64_t address, uint8_t address_type, const uint8_t *data, size_t len) {
    return address_type == 1u
        && (address >> 46) == 0x01u
        && data != NULL
        && len == PROX_LEN
        && data[0] == 0x07u
        && data[1] == (PROX_LEN - 2u)
        && data[2] == 0x01u;
}

uint16_t wp_prox_model_id(const uint8_t *data) {
    return (uint16_t)((uint16_t)data[3] | ((uint16_t)data[4] << 8));
}

bool wp_prox_is_lid_open(const uint8_t *data) {
    return (data[8] & 0x08u) == 0;
}

bool wp_prox_is_bud_in_case(const uint8_t *data) {
    return (data[5] & 0x54u) != 0;
}

bool wp_prox_are_both_in_case(const uint8_t *data) {
    return (data[5] & 0x04u) != 0;
}

static bool init_aes_raw(wp_aes_key_t *key, const uint8_t raw[16]) {
    memset(key, 0, sizeof(*key));
    if (!ensure_aes_alg()) return false;
    uint8_t *obj = (uint8_t *)calloc(1, g_aes_obj_len);
    if (!obj) return false;
    BCRYPT_KEY_HANDLE kh = NULL;
    NTSTATUS st = BCryptGenerateSymmetricKey(g_aes_alg, &kh, obj, g_aes_obj_len,
                                             (PUCHAR)(uintptr_t)raw, 16, 0);
    if (st < 0 || !kh) {
        free(obj);
        return false;
    }
    key->handle = kh;
    key->obj = obj;
    key->obj_len = g_aes_obj_len;
    return true;
}

bool wp_prox_aes_init_irk(wp_aes_key_t *key, const uint8_t irk[16]) {
    uint8_t rev[16];
    for (int i = 0; i < 16; i++) rev[i] = irk[15 - i];
    bool ok = init_aes_raw(key, rev);
    SecureZeroMemory(rev, sizeof(rev));
    return ok;
}

bool wp_prox_aes_init_enc(wp_aes_key_t *key, const uint8_t enc_key[16]) {
    return init_aes_raw(key, enc_key);
}

void wp_prox_aes_destroy(wp_aes_key_t *key) {
    if (!key) return;
    if (key->handle) BCryptDestroyKey(key->handle);
    if (key->obj) {
        SecureZeroMemory(key->obj, key->obj_len);
        free(key->obj);
    }
    memset(key, 0, sizeof(*key));
}

bool wp_prox_aes_encrypt_block(const wp_aes_key_t *key, const uint8_t in[16], uint8_t out[16]) {
    if (!key || !key->handle) return false;
    ULONG done = 0;
    return BCryptEncrypt(key->handle, (PUCHAR)(uintptr_t)in, 16, NULL, NULL, 0, out, 16, &done, 0) >= 0
        && done == 16;
}

bool wp_prox_aes_decrypt_block(const wp_aes_key_t *key, const uint8_t in[16], uint8_t out[16]) {
    if (!key || !key->handle) return false;
    ULONG done = 0;
    return BCryptDecrypt(key->handle, (PUCHAR)(uintptr_t)in, 16, NULL, NULL, 0, out, 16, &done, 0) >= 0
        && done == 16;
}

bool wp_prox_resolves(const wp_aes_key_t *irk_key, uint64_t address) {
    uint8_t block[16];
    uint8_t output[16];
    memset(block, 0, sizeof(block));
    block[13] = (uint8_t)((address >> 40) & 0xFFu);
    block[14] = (uint8_t)((address >> 32) & 0xFFu);
    block[15] = (uint8_t)((address >> 24) & 0xFFu);
    if (!wp_prox_aes_encrypt_block(irk_key, block, output)) return false;
    uint32_t hash = ((uint32_t)output[13] << 16) | ((uint32_t)output[14] << 8) | (uint32_t)output[15];
    return hash == (uint32_t)(address & 0xFFFFFFu);
}

static wp_battery_t from_nibble(int nibble, bool charging) {
    wp_battery_t b = { false, 0, WP_BAT_UNKNOWN };
    if (nibble <= PROX_MAX_NIBBLE) {
        b.has_percent = true;
        b.percent = (uint8_t)(nibble * 10);
        b.status = charging ? WP_BAT_CHARGING : WP_BAT_DISCHARGING;
    }
    return b;
}

static wp_battery_t from_level(uint8_t value, wp_battery_t previous) {
    wp_battery_t empty = { false, 0, WP_BAT_UNKNOWN };
    if (value == PROX_ABSENT) return empty;
    int level = (int)(value & 0x7Fu);
    if (level <= PROX_MAX_LEVEL) {
        wp_battery_t b;
        b.has_percent = true;
        b.percent = (uint8_t)level;
        b.status = (value >= 0x80u) ? WP_BAT_CHARGING : WP_BAT_DISCHARGING;
        return b;
    }
    return previous;
}

/* Returns -1 = null (not comparable), 0 = false (disagree), 1 = true (agree). */
static int agree_bat(wp_battery_t clear_b, wp_battery_t dec_b) {
    if (!clear_b.has_percent || !dec_b.has_percent) return -1;
    int diff = (int)dec_b.percent - (int)clear_b.percent;
    if (diff < 0) diff = -diff;
    return diff <= 10 ? 1 : 0;
}

bool wp_prox_read_batteries(const uint8_t *data, size_t len, const wp_aes_key_t *enc_key,
                            bool single, const wp_pod_batteries_t *previous,
                            wp_pod_batteries_t *out) {
    if (!data || len < PROX_LEN || !enc_key || !out) return false;
    wp_pod_batteries_t prev;
    if (previous) prev = *previous;
    else memset(&prev, 0, sizeof(prev));

    bool left_first = (data[5] & 0x20u) != 0;
    int low = (int)(data[6] & 0x0Fu);
    int high = (int)(data[6] >> 4);
    int flags = (int)(data[7] >> 4);

    uint8_t plain[16];
    if (!wp_prox_aes_decrypt_block(enc_key, data + 11, plain)) return false;

    if (single) {
        wp_battery_t clear_hp = from_nibble(low, (flags & 1) != 0);
        wp_battery_t hp = prev.headphone;
        for (int i = 1; i <= 3; i++) {
            if ((plain[i] & 0x7Fu) <= PROX_MAX_LEVEL) {
                hp = from_level(plain[i], prev.headphone);
                break;
            }
        }
        if (agree_bat(clear_hp, hp) != 1) return false;
        memset(out, 0, sizeof(*out));
        out->headphone = hp;
        return true;
    }

    wp_battery_t clear_l = from_nibble(left_first ? low : high, (flags & (left_first ? 1 : 2)) != 0);
    wp_battery_t clear_r = from_nibble(left_first ? high : low, (flags & (left_first ? 2 : 1)) != 0);
    wp_battery_t clear_c = from_nibble((int)(data[7] & 0x0Fu), (flags & 4) != 0);
    wp_battery_t left = from_level(plain[left_first ? 1 : 2], prev.left);
    wp_battery_t right = from_level(plain[left_first ? 2 : 1], prev.right);
    wp_battery_t cbat = from_level(plain[3], prev.case_bat);

    int l = agree_bat(clear_l, left);
    int r = agree_bat(clear_r, right);
    int c = agree_bat(clear_c, cbat);
    bool ok = (l != 0 && r != 0 && c != 0) && (l == 1 || r == 1 || c == 1);
    if (!ok) return false;
    memset(out, 0, sizeof(*out));
    out->left = left;
    out->right = right;
    out->case_bat = cbat;
    return true;
}
