#ifndef XPODS_COMMON_WIN32_SYNC_H
#define XPODS_COMMON_WIN32_SYNC_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WP_ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

static inline uint64_t wp_now_ms(void) {
    static LARGE_INTEGER freq = {0};
    LARGE_INTEGER counter;
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    QueryPerformanceCounter(&counter);
    uint64_t f = (uint64_t)freq.QuadPart;
    if (f == 0) return 0;
    uint64_t c = (uint64_t)counter.QuadPart;
    return (c / f) * 1000ULL + ((c % f) * 1000ULL) / f;
}

static inline uint64_t wp_now_us(void) {
    static LARGE_INTEGER freq = {0};
    LARGE_INTEGER counter;
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    QueryPerformanceCounter(&counter);
    uint64_t f = (uint64_t)freq.QuadPart;
    if (f == 0) return 0;
    uint64_t c = (uint64_t)counter.QuadPart;
    return (c / f) * 1000000ULL + ((c % f) * 1000000ULL) / f;
}

static inline int wp_utf8_to_wide(const char *src, wchar_t *dst, int dst_chars) {
    if (!dst || dst_chars <= 0) return 0;
    if (!src || src[0] == '\0') {
        dst[0] = L'\0';
        return 0;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, dst_chars);
    if (n <= 0) {
        dst[0] = L'\0';
        return 0;
    }
    return n - 1;
}

static inline int wp_wide_to_utf8(const wchar_t *src, char *dst, int dst_bytes) {
    if (!dst || dst_bytes <= 0) return 0;
    if (!src || src[0] == L'\0') {
        dst[0] = '\0';
        return 0;
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, dst_bytes, NULL, NULL);
    if (n <= 0) {
        dst[0] = '\0';
        return 0;
    }
    return n - 1;
}

static inline char *wp_strdup(const char *s) {
    if (!s) return NULL;
    size_t len = strlen(s) + 1;
    char *copy = (char *)malloc(len);
    if (copy) memcpy(copy, s, len);
    return copy;
}

static inline wchar_t *wp_wcsdup(const wchar_t *s) {
    if (!s) return NULL;
    size_t len = (wcslen(s) + 1) * sizeof(wchar_t);
    wchar_t *copy = (wchar_t *)malloc(len);
    if (copy) memcpy(copy, s, len);
    return copy;
}

static inline bool wp_eq_ci(const char *a, const char *b) {
    if (!a || !b) return a == b;
    return _stricmp(a, b) == 0;
}

static inline bool wp_weq_ci(const wchar_t *a, const wchar_t *b) {
    if (!a || !b) return a == b;
    return _wcsicmp(a, b) == 0;
}

static inline void wp_format_mac(uint64_t addr, char out[18]) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             (unsigned)((addr >> 40) & 0xFF),
             (unsigned)((addr >> 32) & 0xFF),
             (unsigned)((addr >> 24) & 0xFF),
             (unsigned)((addr >> 16) & 0xFF),
             (unsigned)((addr >> 8) & 0xFF),
             (unsigned)(addr & 0xFF));
}

static inline void wp_format_mac_compact(uint64_t addr, char out[13]) {
    snprintf(out, 13, "%012llX", (unsigned long long)(addr & 0xFFFFFFFFFFFFULL));
}

static inline void wp_format_mac_w(uint64_t addr, wchar_t out[18]) {
    swprintf(out, 18, L"%02X:%02X:%02X:%02X:%02X:%02X",
             (unsigned)((addr >> 40) & 0xFF),
             (unsigned)((addr >> 32) & 0xFF),
             (unsigned)((addr >> 24) & 0xFF),
             (unsigned)((addr >> 16) & 0xFF),
             (unsigned)((addr >> 8) & 0xFF),
             (unsigned)(addr & 0xFF));
}

static inline void wp_hex_dump(const uint8_t *data, size_t len, char *out, size_t out_cap) {
    if (!out || out_cap == 0) return;
    size_t pos = 0;
    for (size_t i = 0; i < len && pos + 4 < out_cap; i++) {
        if (i > 0) out[pos++] = ' ';
        int n = snprintf(out + pos, out_cap - pos, "%02X", data[i]);
        if (n <= 0) break;
        pos += (size_t)n;
    }
    out[pos] = '\0';
}

static inline void wp_create_dirs_w(const wchar_t *dir) {
    if (!dir || !dir[0]) return;
    wchar_t tmp[MAX_PATH];
    wcsncpy_s(tmp, MAX_PATH, dir, _TRUNCATE);
    size_t len = wcslen(tmp);
    while (len > 3 && (tmp[len - 1] == L'\\' || tmp[len - 1] == L'/')) {
        tmp[--len] = L'\0';
    }
    for (wchar_t *p = tmp + 1; *p; p++) {
        if (*p == L'\\' || *p == L'/') {
            wchar_t saved = *p;
            *p = L'\0';
            if (wcslen(tmp) > 2 || tmp[1] != L':') {
                CreateDirectoryW(tmp, NULL);
            }
            *p = saved;
        }
    }
    CreateDirectoryW(tmp, NULL);
}

#endif /* XPODS_COMMON_WIN32_SYNC_H */
