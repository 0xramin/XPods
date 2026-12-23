#ifndef XPODS_UI_TRAY_ICON_H
#define XPODS_UI_TRAY_ICON_H

#include "common/win32_sync.h"

typedef enum wp_tray_device {
    WP_TRAY_BUDS = 0,
    WP_TRAY_CASE = 1,
    WP_TRAY_MAX  = 2
} wp_tray_device_t;

typedef struct wp_tray_glyph {
    int size;
    bool light_taskbar;
    bool connected;
    wp_tray_device_t device;
    int level; /* 0..100, or -1 for not reported */
    bool charging;
    bool mic;
} wp_tray_glyph_t;

static inline bool wp_tray_glyph_eq(const wp_tray_glyph_t *a, const wp_tray_glyph_t *b) {
    return a->size == b->size &&
           a->light_taskbar == b->light_taskbar &&
           a->connected == b->connected &&
           a->device == b->device &&
           a->level == b->level &&
           a->charging == b->charging &&
           a->mic == b->mic;
}

/* Pure C99 4x4 supersampled renderer returning a 32-bit HICON (caller calls DestroyIcon). */
HICON wp_tray_icon_render(const wp_tray_glyph_t *glyph);

#endif /* XPODS_UI_TRAY_ICON_H */
