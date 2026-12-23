#include "ui/tray_icon.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TI_PI 3.14159265358979323846f

typedef struct ti_geom {
    float c, r, w, gap, dot_x, dot_y, dot_r;
    float head_y, head_r, head_lx, head_rx, stem_w, stem_lx, stem_rx, stem_bottom;
    float case_x, case_y, case_w, case_h, case_rad, seam_y, seam_h;
    float band_y, band_r, band_w, cup_lx, cup_rx, cup_y, cup_h, cup_w;
    float bolt_x, bolt_y, bolt_w, bolt_h;
} ti_geom_t;

typedef struct ti_rgba {
    uint8_t r, g, b, a;
} ti_rgba_t;

typedef struct ti_palette {
    ti_rgba_t ink, track, faint, green, red, orange;
} ti_palette_t;

/* Exact rendition geometries from TrayIconRenderer.cs (16, 20, 24, 32 px). */
static const ti_geom_t g_renditions[4] = {
    { 8.0f, 6.75f, 1.5f, 1.0f, 13.5f, 2.5f, 2.0f,
      5.5f, 1.6f, 5.5f, 10.5f, 1.2f, 5.9f, 8.9f, 11.6f,
      4.0f, 4.5f, 8.0f, 7.0f, 2.25f, 6.5f, 1.0f,
      8.5f, 3.5f, 1.0f, 3.75f, 9.75f, 7.75f, 4.5f, 2.5f,
      5.5f, 3.75f, 5.0f, 8.5f },
    { 10.0f, 8.5f, 1.75f, 1.0f, 16.75f, 3.25f, 2.5f,
      7.0f, 2.0f, 7.0f, 13.0f, 1.5f, 7.5f, 11.0f, 14.5f,
      5.0f, 5.5f, 10.0f, 9.0f, 2.75f, 8.0f, 1.0f,
      10.5f, 4.4f, 1.25f, 4.75f, 12.25f, 9.5f, 5.75f, 3.0f,
      7.0f, 4.75f, 6.0f, 10.5f },
    { 12.0f, 10.25f, 2.0f, 1.25f, 20.0f, 4.0f, 3.0f,
      8.5f, 2.5f, 8.5f, 15.5f, 1.75f, 9.25f, 13.0f, 17.5f,
      6.0f, 6.5f, 12.0f, 11.0f, 3.25f, 9.5f, 1.25f,
      12.5f, 5.3f, 1.5f, 5.75f, 14.5f, 11.5f, 7.0f, 3.75f,
      8.5f, 5.75f, 7.0f, 12.5f },
    { 16.0f, 13.75f, 2.5f, 1.5f, 26.75f, 5.25f, 4.0f,
      11.5f, 3.5f, 11.5f, 20.5f, 2.25f, 12.5f, 17.25f, 23.5f,
      8.0f, 9.0f, 16.0f, 14.0f, 4.25f, 12.5f, 1.5f,
      16.5f, 7.25f, 1.75f, 7.5f, 19.5f, 15.25f, 9.5f, 5.0f,
      11.5f, 7.75f, 9.0f, 16.5f }
};

static const ti_palette_t g_pal_dark_taskbar = {
    { 0xFF, 0xFF, 0xFF, 255 }, { 0xFF, 0xFF, 0xFF, 61 }, { 0xFF, 0xFF, 0xFF, 128 },
    { 0x30, 0xD1, 0x58, 255 }, { 0xFF, 0x45, 0x3A, 255 }, { 0xFF, 0x9F, 0x0A, 255 }
};

static const ti_palette_t g_pal_light_taskbar = {
    { 0x1B, 0x1B, 0x1B, 255 }, { 0x00, 0x00, 0x00, 41 }, { 0x00, 0x00, 0x00, 107 },
    { 0x24, 0x8A, 0x3D, 255 }, { 0xD7, 0x00, 0x15, 255 }, { 0xC9, 0x34, 0x00, 255 }
};

static const float g_bolt[7][2] = {
    { 0.62f, 0.00f }, { 0.04f, 0.56f }, { 0.46f, 0.56f },
    { 0.36f, 1.00f }, { 0.96f, 0.42f }, { 0.54f, 0.42f }, { 0.72f, 0.00f }
};

static float sd_rrect(float px, float py, float x, float y, float w, float h, float rad) {
    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float hx = w * 0.5f - rad;
    float hy = h * 0.5f - rad;
    float dx = fabsf(px - cx) - hx;
    float dy = fabsf(py - cy) - hy;
    float mx = dx > 0.0f ? dx : 0.0f;
    float my = dy > 0.0f ? dy : 0.0f;
    float outside = sqrtf(mx * mx + my * my);
    float inside = (dx > dy ? dx : dy);
    if (inside > 0.0f) inside = 0.0f;
    return outside + inside - rad;
}

static bool pt_in_rrect(float px, float py, float x, float y, float w, float h, float rad) {
    return sd_rrect(px, py, x, y, w, h, rad) <= 0.0f;
}

static bool pt_in_circle(float px, float py, float cx, float cy, float r) {
    float dx = px - cx;
    float dy = py - cy;
    return (dx * dx + dy * dy) <= r * r;
}

static bool pt_in_ring(float px, float py, float cx, float cy, float r, float w) {
    float d = hypotf(px - cx, py - cy);
    return fabsf(d - r) <= w * 0.5f;
}

/* Clockwise angle from 12 o'clock in [0, 2*PI). */
static float angle_from_top(float px, float py, float cx, float cy) {
    float a = atan2f(py - cy, px - cx) + TI_PI * 0.5f;
    if (a < 0.0f) a += 2.0f * TI_PI;
    return a;
}

static bool pt_in_arc_cw_top(float px, float py, float cx, float cy, float r, float w, float sweep_rad) {
    float half = w * 0.5f;
    if (sweep_rad >= 2.0f * TI_PI - 1e-4f) {
        return pt_in_ring(px, py, cx, cy, r, w);
    }
    if (pt_in_ring(px, py, cx, cy, r, w)) {
        float a = angle_from_top(px, py, cx, cy);
        if (a <= sweep_rad) return true;
    }
    /* Round caps at 0 and sweep_rad. */
    float x0 = cx;
    float y0 = cy - r;
    if (pt_in_circle(px, py, x0, y0, half)) return true;
    float x1 = cx + sinf(sweep_rad) * r;
    float y1 = cy - cosf(sweep_rad) * r;
    if (pt_in_circle(px, py, x1, y1, half)) return true;
    return false;
}

static bool pt_in_arc_upper(float px, float py, float cx, float cy, float r, float w) {
    float half = w * 0.5f;
    if (py <= cy && pt_in_ring(px, py, cx, cy, r, w)) return true;
    if (pt_in_circle(px, py, cx - r, cy, half)) return true;
    if (pt_in_circle(px, py, cx + r, cy, half)) return true;
    return false;
}

static bool pt_in_poly(float px, float py, const float poly[][2], int n) {
    bool inside = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        float xi = poly[i][0], yi = poly[i][1];
        float xj = poly[j][0], yj = poly[j][1];
        bool intersect = ((yi > py) != (yj > py)) &&
                         (px < (xj - xi) * (py - yi) / (yj - yi + 1e-9f) + xi);
        if (intersect) inside = !inside;
    }
    return inside;
}

static void blend_over(float *dst_r, float *dst_g, float *dst_b, float *dst_a, ti_rgba_t src) {
    float sa = (float)src.a / 255.0f;
    float sr = ((float)src.r / 255.0f) * sa;
    float sg = ((float)src.g / 255.0f) * sa;
    float sb = ((float)src.b / 255.0f) * sa;
    float inv = 1.0f - sa;
    *dst_r = sr + (*dst_r) * inv;
    *dst_g = sg + (*dst_g) * inv;
    *dst_b = sb + (*dst_b) * inv;
    *dst_a = sa + (*dst_a) * inv;
}

static bool hit_device(float x, float y, const ti_geom_t *g, wp_tray_device_t dev) {
    switch (dev) {
    case WP_TRAY_CASE:
        if (!pt_in_rrect(x, y, g->case_x, g->case_y, g->case_w, g->case_h, g->case_rad)) {
            return false;
        }
        /* Lid seam cutout. */
        if (y >= g->seam_y && y <= g->seam_y + g->seam_h) {
            return false;
        }
        return true;
    case WP_TRAY_MAX:
        return pt_in_arc_upper(x, y, g->c, g->band_y, g->band_r, g->band_w) ||
               pt_in_rrect(x, y, g->cup_lx, g->cup_y, g->cup_w, g->cup_h, g->cup_w * 0.42f) ||
               pt_in_rrect(x, y, g->cup_rx, g->cup_y, g->cup_w, g->cup_h, g->cup_w * 0.42f);
    case WP_TRAY_BUDS:
    default:
        return pt_in_circle(x, y, g->head_lx, g->head_y, g->head_r) ||
               pt_in_rrect(x, y, g->stem_lx, g->head_y, g->stem_w, g->stem_bottom - g->head_y, g->stem_w * 0.5f) ||
               pt_in_circle(x, y, g->head_rx, g->head_y, g->head_r) ||
               pt_in_rrect(x, y, g->stem_rx, g->head_y, g->stem_w, g->stem_bottom - g->head_y, g->stem_w * 0.5f);
    }
}

HICON wp_tray_icon_render(const wp_tray_glyph_t *glyph) {
    if (!glyph || glyph->size < 8) return NULL;
    int size = glyph->size;
    int idx = size >= 32 ? 3 : size >= 24 ? 2 : size >= 20 ? 1 : 0;
    const ti_geom_t *g = &g_renditions[idx];
    const ti_palette_t *pal = glyph->light_taskbar ? &g_pal_light_taskbar : &g_pal_dark_taskbar;

    bool on = glyph->connected;
    int level = glyph->level < 0 ? 0 : (glyph->level > 100 ? 100 : glyph->level);
    bool show_arc = on && level > 0;
    bool show_mic = on && glyph->mic;

    float scale = ((float)size * 0.5f) / (g->r + g->w * 0.5f);
    float inv_scale = 1.0f / scale;
    float sweep = 0.0f;
    ti_rgba_t arc_col = pal->ink;
    if (show_arc) {
        arc_col = glyph->charging ? pal->green : (level < 10 ? pal->red : pal->ink);
        float circ = 2.0f * TI_PI * g->r;
        float len = circ * (float)level / 100.0f;
        if (len < g->w) len = g->w;
        sweep = 2.0f * TI_PI * (len / circ);
        if (sweep > 2.0f * TI_PI) sweep = 2.0f * TI_PI;
    }
    ti_rgba_t ink_col = on ? pal->ink : pal->faint;

    float bolt_pts[7][2];
    for (int i = 0; i < 7; i++) {
        bolt_pts[i][0] = g->bolt_x + g_bolt[i][0] * g->bolt_w;
        bolt_pts[i][1] = g->bolt_y + g_bolt[i][1] * g->bolt_h;
    }

    BITMAPINFOHEADER bi;
    memset(&bi, 0, sizeof(bi));
    bi.biSize = sizeof(bi);
    bi.biWidth = size;
    bi.biHeight = -size; /* top-down */
    bi.biPlanes = 1;
    bi.biBitCount = 32;
    bi.biCompression = BI_RGB;

    void *bits = NULL;
    HBITMAP color_bmp = CreateDIBSection(NULL, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!color_bmp || !bits) {
        if (color_bmp) DeleteObject(color_bmp);
        return NULL;
    }
    HBITMAP mask_bmp = CreateBitmap(size, size, 1, 1, NULL);
    if (!mask_bmp) {
        DeleteObject(color_bmp);
        return NULL;
    }

    uint8_t *px = (uint8_t *)bits;
    const int ss = 4;
    const float inv_ss2 = 1.0f / (float)(ss * ss);

    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            float acc_r = 0.0f, acc_g = 0.0f, acc_b = 0.0f, acc_a = 0.0f;
            for (int sy = 0; sy < ss; sy++) {
                float py_px = (float)y + ((float)sy + 0.5f) / (float)ss;
                float gy = (py_px - (float)size * 0.5f) * inv_scale + g->c;
                for (int sx = 0; sx < ss; sx++) {
                    float px_px = (float)x + ((float)sx + 0.5f) / (float)ss;
                    float gx = (px_px - (float)size * 0.5f) * inv_scale + g->c;

                    float sr = 0.0f, sg = 0.0f, sb = 0.0f, sa = 0.0f;
                    if (pt_in_ring(gx, gy, g->c, g->c, g->r, g->w)) {
                        blend_over(&sr, &sg, &sb, &sa, pal->track);
                    }
                    if (show_arc && pt_in_arc_cw_top(gx, gy, g->c, g->c, g->r, g->w, sweep)) {
                        blend_over(&sr, &sg, &sb, &sa, arc_col);
                    }
                    if (on && glyph->charging) {
                        if (pt_in_poly(gx, gy, bolt_pts, 7)) {
                            blend_over(&sr, &sg, &sb, &sa, pal->green);
                        }
                    } else if (hit_device(gx, gy, g, glyph->device)) {
                        blend_over(&sr, &sg, &sb, &sa, ink_col);
                    }
                    if (show_mic) {
                        if (pt_in_circle(gx, gy, g->dot_x, g->dot_y, g->dot_r + g->gap)) {
                            sr = 0.0f; sg = 0.0f; sb = 0.0f; sa = 0.0f;
                        }
                        if (pt_in_circle(gx, gy, g->dot_x, g->dot_y, g->dot_r)) {
                            blend_over(&sr, &sg, &sb, &sa, pal->orange);
                        }
                    }
                    acc_r += sr;
                    acc_g += sg;
                    acc_b += sb;
                    acc_a += sa;
                }
            }
            acc_r *= inv_ss2;
            acc_g *= inv_ss2;
            acc_b *= inv_ss2;
            acc_a *= inv_ss2;
            uint8_t out_a = (uint8_t)(acc_a > 1.0f ? 255.0f : (acc_a * 255.0f + 0.5f));
            uint8_t out_r = 0, out_g = 0, out_b = 0;
            if (acc_a > 1e-4f) {
                float ir = acc_r / acc_a;
                float ig = acc_g / acc_a;
                float ib = acc_b / acc_a;
                out_r = (uint8_t)(ir > 1.0f ? 255.0f : (ir * 255.0f + 0.5f));
                out_g = (uint8_t)(ig > 1.0f ? 255.0f : (ig * 255.0f + 0.5f));
                out_b = (uint8_t)(ib > 1.0f ? 255.0f : (ib * 255.0f + 0.5f));
            }
            size_t off = ((size_t)y * (size_t)size + (size_t)x) * 4u;
            px[off + 0] = out_b;
            px[off + 1] = out_g;
            px[off + 2] = out_r;
            px[off + 3] = out_a;
        }
    }

    ICONINFO ii;
    memset(&ii, 0, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmMask = mask_bmp;
    ii.hbmColor = color_bmp;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color_bmp);
    DeleteObject(mask_bmp);
    return icon;
}
