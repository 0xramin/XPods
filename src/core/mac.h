#ifndef XPODS_CORE_MAC_H
#define XPODS_CORE_MAC_H

#include "common/win32_sync.h"

/* 12 uppercase hex digits, e.g. "40DA5C668CB3". */
static inline void wp_mac_format(uint64_t addr, char out[13]) {
    wp_format_mac_compact(addr, out);
}

static inline int wp_hex_digit_val(unsigned char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

static inline int wp_hex_wdigit_val(wchar_t c) {
    if (c >= L'0' && c <= L'9') return (int)(c - L'0');
    if (c >= L'a' && c <= L'f') return (int)(c - L'a' + 10);
    if (c >= L'A' && c <= L'F') return (int)(c - L'A' + 10);
    return -1;
}

/* Accepts 12 hex digits, optionally separated by ':' or '-'. */
static inline bool wp_mac_try_parse(const char *text, uint64_t *out_addr) {
    if (!out_addr) return false;
    *out_addr = 0;
    if (!text) return false;

    uint64_t val = 0;
    int count = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0'; p++) {
        if (*p == ':' || *p == '-') {
            continue;
        }
        int d = wp_hex_digit_val(*p);
        if (d < 0 || count >= 12) {
            return false;
        }
        val = (val << 4) | (uint64_t)d;
        count++;
    }
    if (count != 12) return false;
    *out_addr = val;
    return true;
}

/* Finds "&" + 12 hex digits + "_c" (case-insensitive) in an AAP service devnode id. */
static inline bool wp_mac_try_parse_interface_path_w(const wchar_t *path, uint64_t *out_addr) {
    if (!out_addr) return false;
    *out_addr = 0;
    if (!path) return false;

    size_t len = wcslen(path);
    for (size_t i = 0; i + 15 <= len; i++) {
        if (path[i] == L'&' && path[i + 13] == L'_' && (path[i + 14] == L'c' || path[i + 14] == L'C')) {
            uint64_t val = 0;
            bool ok = true;
            for (size_t j = 0; j < 12; j++) {
                int d = wp_hex_wdigit_val(path[i + 1 + j]);
                if (d < 0) {
                    ok = false;
                    break;
                }
                val = (val << 4) | (uint64_t)d;
            }
            if (ok) {
                *out_addr = val;
                return true;
            }
        }
    }
    return false;
}

#endif /* XPODS_CORE_MAC_H */
