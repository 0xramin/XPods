#include "ui/art.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define WP_ART_PI 3.14159265358979323846f

wp_art_id_t wp_art_id_from_name(const char *name) {
    if (!name) return WP_ART_PRO;
    if (strcmp(name, "pro") == 0) return WP_ART_PRO;
    if (strcmp(name, "airpods") == 0) return WP_ART_AIRPODS;
    if (strcmp(name, "airpods4") == 0) return WP_ART_AIRPODS4;
    if (strcmp(name, "max") == 0) return WP_ART_MAX;
    if (strcmp(name, "empty") == 0) return WP_ART_EMPTY;
    return WP_ART_PRO;
}

wp_icon_id_t wp_icon_id_from_name(const char *name) {
    if (!name) return WP_ICO_NONE;
    if (strcmp(name, "nc-off") == 0) return WP_ICO_NC_OFF;
    if (strcmp(name, "nc-anc") == 0) return WP_ICO_NC_ANC;
    if (strcmp(name, "nc-transparency") == 0) return WP_ICO_NC_TRANSPARENCY;
    if (strcmp(name, "nc-adaptive") == 0) return WP_ICO_NC_ADAPTIVE;
    if (strcmp(name, "mic-standard") == 0) return WP_ICO_MIC_STANDARD;
    if (strcmp(name, "mic-voice") == 0) return WP_ICO_MIC_VOICE;
    if (strcmp(name, "mic-wide") == 0) return WP_ICO_MIC_WIDE;
    if (strcmp(name, "mixer") == 0) return WP_ICO_MIXER;
    if (strcmp(name, "latency") == 0) return WP_ICO_LATENCY;
    if (strcmp(name, "hands-free") == 0) return WP_ICO_HANDS_FREE;
    if (strcmp(name, "conversation") == 0) return WP_ICO_CONVERSATION;
    if (strcmp(name, "ear") == 0) return WP_ICO_EAR;
    if (strcmp(name, "media-assist") == 0) return WP_ICO_MEDIA_ASSIST;
    if (strcmp(name, "window") == 0) return WP_ICO_WINDOW;
    if (strcmp(name, "power") == 0) return WP_ICO_POWER;
    if (strcmp(name, "warning") == 0) return WP_ICO_WARNING;
    if (strcmp(name, "info") == 0) return WP_ICO_INFO;
    if (strcmp(name, "mic") == 0) return WP_ICO_MIC;
    return WP_ICO_INFO;
}

/* ---- Transform helpers from SVG viewBox to cui_rect ---- */

static float poly_sw(cui_ctx *ui, float dip_sw) {
    float dpi = cui_dpi_scale(ui);
    if (dpi < 0.5f) dpi = 1.0f;
    float want = dip_sw * dpi;
    float req = (want > 1.0f) ? (want - 0.85f) : (want * 0.45f);
    if (req < 0.25f) req = 0.25f;
    return req / dpi;
}

typedef struct xform {
    float ox, oy;
    float s;
} xform_t;

static xform_t xf_make(cui_rect r, float vb_w, float vb_h) {
    float sx = r.w / vb_w;
    float sy = r.h / vb_h;
    float s = sx < sy ? sx : sy;
    xform_t xf;
    xf.s = s;
    xf.ox = r.x + (r.w - vb_w * s) * 0.5f;
    xf.oy = r.y + (r.h - vb_h * s) * 0.5f;
    return xf;
}

static cui_vec2 xf_pt(xform_t xf, float x, float y) {
    cui_vec2 p = { xf.ox + x * xf.s, xf.oy + y * xf.s };
    return p;
}

static cui_rect xf_rect(xform_t xf, float x, float y, float w, float h) {
    cui_rect r = { xf.ox + x * xf.s, xf.oy + y * xf.s, w * xf.s, h * xf.s };
    return r;
}

static void xf_line(cui_ctx *ui, xform_t xf, float x0, float y0, float x1, float y1,
                    float thick, cui_color col) {
    cui_draw_line(ui, xf_pt(xf, x0, y0), xf_pt(xf, x1, y1), poly_sw(ui, thick * xf.s), col);
}

static void xf_ring(cui_ctx *ui, xform_t xf, float cx, float cy, float r,
                    float thick, cui_color col) {
    cui_draw_arc(ui, xf_pt(xf, cx, cy), r * xf.s, 0.0f, 2.0f * WP_ART_PI,
                 poly_sw(ui, thick * xf.s), col);
}

static void xf_rrect_stroke(cui_ctx *ui, xform_t xf, float x, float y, float w, float h,
                            float rad, float thick, cui_color col) {
    cui_draw_rect_border(ui, xf_rect(xf, x, y, w, h), CUI_CORNERS(rad * xf.s),
                         CUI_TRANSPARENT, col, thick * xf.s);
}

static void draw_poly_xf(cui_ctx *ui, xform_t xf, const float *xy, int count,
                         float thick, cui_color col, bool closed) {
    cui_vec2 pts[16];
    if (count > 16) count = 16;
    for (int i = 0; i < count; i++) {
        pts[i] = xf_pt(xf, xy[i * 2], xy[i * 2 + 1]);
    }
    cui_draw_polyline(ui, pts, count, poly_sw(ui, thick * xf.s), col, closed);
}

static void draw_fill_poly_xf(cui_ctx *ui, xform_t xf, const float *xy, int count, cui_color col) {
    cui_vec2 pts[16];
    if (count > 16) count = 16;
    for (int i = 0; i < count; i++) {
        pts[i] = xf_pt(xf, xy[i * 2], xy[i * 2 + 1]);
    }
    cui_draw_polygon(ui, pts, count, col);
}

/* ---- 16x16 UI Icons ---- */

void wp_draw_icon(cui_ctx *ui, wp_icon_id_t icon, cui_rect r, cui_color col) {
    if (!ui || icon == WP_ICO_NONE || r.w <= 0.0f || r.h <= 0.0f) return;
    xform_t xf = xf_make(r, 16.0f, 16.0f);
    const float sw = 1.5f;

    switch (icon) {
    case WP_ICO_CHEVRON_DOWN: {
        static const float p[] = { 4.0f, 6.0f, 8.0f, 10.0f, 12.0f, 6.0f };
        draw_poly_xf(ui, xf, p, 3, sw, col, false);
        break;
    }
    case WP_ICO_CHEVRON_RIGHT: {
        static const float p[] = { 6.0f, 4.0f, 10.0f, 8.0f, 6.0f, 12.0f };
        draw_poly_xf(ui, xf, p, 3, sw, col, false);
        break;
    }
    case WP_ICO_CHEVRON_LEFT: {
        static const float p[] = { 10.0f, 4.0f, 6.0f, 8.0f, 10.0f, 12.0f };
        draw_poly_xf(ui, xf, p, 3, sw, col, false);
        break;
    }
    case WP_ICO_CLOSE:
        xf_line(ui, xf, 4.0f, 4.0f, 12.0f, 12.0f, sw, col);
        xf_line(ui, xf, 12.0f, 4.0f, 4.0f, 12.0f, sw, col);
        break;
    case WP_ICO_MINIMIZE:
        xf_line(ui, xf, 3.5f, 8.0f, 12.5f, 8.0f, sw, col);
        break;
    case WP_ICO_CHECK: {
        static const float p[] = { 3.5f, 8.5f, 6.5f, 11.5f, 12.5f, 4.5f };
        draw_poly_xf(ui, xf, p, 3, 1.7f, col, false);
        break;
    }
    case WP_ICO_PLUS:
        xf_line(ui, xf, 8.0f, 3.0f, 8.0f, 13.0f, sw, col);
        xf_line(ui, xf, 3.0f, 8.0f, 13.0f, 8.0f, sw, col);
        break;
    case WP_ICO_DOWNLOAD: {
        static const float v[] = { 4.75f, 7.25f, 8.0f, 10.5f, 11.25f, 7.25f };
        xf_line(ui, xf, 8.0f, 2.25f, 8.0f, 10.25f, sw, col);
        draw_poly_xf(ui, xf, v, 3, sw, col, false);
        xf_line(ui, xf, 3.0f, 13.25f, 13.0f, 13.25f, sw, col);
        break;
    }
    case WP_ICO_BOLT: {
        static const float p1[] = { 9.2f, 1.0f, 3.4f, 9.0f, 8.4f, 9.0f };
        static const float p2[] = { 7.5f, 15.0f, 13.4f, 6.9f, 8.4f, 6.9f };
        draw_fill_poly_xf(ui, xf, p1, 3, col);
        draw_fill_poly_xf(ui, xf, p2, 3, col);
        break;
    }
    case WP_ICO_HEART: {
        cui_draw_circle(ui, xf_pt(xf, 5.2f, 6.2f), 2.95f * xf.s, col);
        cui_draw_circle(ui, xf_pt(xf, 10.8f, 6.2f), 2.95f * xf.s, col);
        static const float tri[] = { 2.6f, 7.6f, 13.4f, 7.6f, 8.0f, 13.8f };
        draw_fill_poly_xf(ui, xf, tri, 3, col);
        break;
    }
    case WP_ICO_INFO:
        xf_ring(ui, xf, 8.0f, 8.0f, 6.25f, sw, col);
        xf_line(ui, xf, 8.0f, 7.25f, 8.0f, 11.25f, sw, col);
        cui_draw_circle(ui, xf_pt(xf, 8.0f, 4.9f), 0.9f * xf.s, col);
        break;
    case WP_ICO_WARNING: {
        static const float tri[] = { 8.0f, 2.5f, 13.8f, 13.0f, 2.2f, 13.0f };
        draw_poly_xf(ui, xf, tri, 3, sw, col, true);
        xf_line(ui, xf, 8.0f, 6.25f, 8.0f, 9.25f, sw, col);
        cui_draw_circle(ui, xf_pt(xf, 8.0f, 11.25f), 0.85f * xf.s, col);
        break;
    }
    case WP_ICO_ERROR:
        xf_ring(ui, xf, 8.0f, 8.0f, 6.25f, sw, col);
        xf_line(ui, xf, 5.9f, 5.9f, 10.1f, 10.1f, sw, col);
        xf_line(ui, xf, 10.1f, 5.9f, 5.9f, 10.1f, sw, col);
        break;
    case WP_ICO_MIC:
    case WP_ICO_MIC_STANDARD:
        xf_rrect_stroke(ui, xf, 5.75f, 1.75f, 4.5f, 8.0f, 2.25f, sw, col);
        cui_draw_arc(ui, xf_pt(xf, 8.0f, 7.75f), 4.75f * xf.s, 0.0f, WP_ART_PI, poly_sw(ui, sw * xf.s), col);
        xf_line(ui, xf, 8.0f, 12.5f, 8.0f, 14.25f, sw, col);
        break;
    case WP_ICO_PC:
        xf_rrect_stroke(ui, xf, 1.75f, 2.75f, 12.5f, 8.5f, 1.5f, sw, col);
        xf_line(ui, xf, 5.5f, 13.75f, 10.5f, 13.75f, sw, col);
        xf_line(ui, xf, 8.0f, 11.25f, 8.0f, 13.75f, sw, col);
        break;
    case WP_ICO_PRESS:
        xf_rrect_stroke(ui, xf, 5.75f, 6.75f, 4.5f, 7.5f, 2.25f, sw, col);
        xf_line(ui, xf, 8.0f, 1.75f, 8.0f, 4.25f, sw, col);
        xf_line(ui, xf, 4.25f, 3.25f, 5.5f, 4.5f, sw, col);
        xf_line(ui, xf, 11.75f, 3.25f, 10.5f, 4.5f, sw, col);
        break;
    case WP_ICO_EXTERNAL: {
        static const float a[] = { 9.5f, 2.25f, 13.75f, 2.25f, 13.75f, 6.5f };
        static const float b[] = { 6.25f, 4.0f, 2.25f, 4.0f, 2.25f, 13.75f, 12.0f, 13.75f, 12.0f, 9.75f };
        draw_poly_xf(ui, xf, a, 3, sw, col, false);
        xf_line(ui, xf, 13.75f, 2.25f, 8.0f, 8.0f, sw, col);
        draw_poly_xf(ui, xf, b, 5, sw, col, false);
        break;
    }
    case WP_ICO_BLUETOOTH: {
        static const float p[] = { 4.5f, 5.25f, 11.5f, 10.75f, 8.0f, 13.75f, 8.0f, 2.25f, 11.5f, 5.25f, 4.5f, 10.75f };
        draw_poly_xf(ui, xf, p, 6, sw, col, false);
        break;
    }
    case WP_ICO_POWER:
        xf_line(ui, xf, 8.0f, 1.75f, 8.0f, 7.25f, sw, col);
        cui_draw_arc(ui, xf_pt(xf, 8.0f, 8.7f), 5.1f * xf.s,
                     -WP_ART_PI * 0.28f, WP_ART_PI * 1.28f, poly_sw(ui, sw * xf.s), col);
        break;
    case WP_ICO_DOUBLE:
        xf_ring(ui, xf, 5.25f, 8.0f, 2.25f, sw, col);
        xf_ring(ui, xf, 10.75f, 8.0f, 2.25f, sw, col);
        break;
    case WP_ICO_HOLD:
        cui_draw_circle(ui, xf_pt(xf, 8.0f, 8.0f), 2.25f * xf.s, col);
        xf_ring(ui, xf, 8.0f, 8.0f, 6.25f, sw, col);
        break;
    case WP_ICO_TONE:
    case WP_ICO_MEDIA_ASSIST: {
        static const float stem[] = { 5.25f, 12.0f, 5.25f, 3.5f, 12.25f, 2.0f, 12.25f, 10.5f };
        draw_poly_xf(ui, xf, stem, 4, sw, col, false);
        xf_ring(ui, xf, 3.75f, 12.0f, 1.75f, sw, col);
        xf_ring(ui, xf, 10.75f, 10.5f, 1.75f, sw, col);
        break;
    }
    case WP_ICO_NC_OFF:
        xf_ring(ui, xf, 8.0f, 8.0f, 5.75f, sw, col);
        xf_line(ui, xf, 4.0f, 12.0f, 12.0f, 4.0f, sw, col);
        break;
    case WP_ICO_NC_ANC:
        xf_ring(ui, xf, 8.0f, 8.0f, 5.75f, sw, col);
        cui_draw_circle(ui, xf_pt(xf, 8.0f, 8.0f), 2.75f * xf.s, col);
        break;
    case WP_ICO_NC_TRANSPARENCY:
        for (int i = 0; i < 10; i++) {
            float a0 = (float)i * (2.0f * WP_ART_PI / 10.0f);
            float a1 = a0 + 0.30f;
            cui_draw_arc(ui, xf_pt(xf, 8.0f, 8.0f), 5.75f * xf.s, a0, a1, poly_sw(ui, sw * xf.s), col);
        }
        cui_draw_circle(ui, xf_pt(xf, 8.0f, 8.0f), 1.5f * xf.s, col);
        break;
    case WP_ICO_NC_ADAPTIVE: {
        xf_ring(ui, xf, 8.0f, 8.0f, 5.75f, sw, col);
        cui_vec2 pts[14];
        for (int i = 0; i < 13; i++) {
            float a = -WP_ART_PI * 0.5f + WP_ART_PI * ((float)i / 12.0f);
            pts[i] = xf_pt(xf, 8.0f + cosf(a) * 5.75f, 8.0f + sinf(a) * 5.75f);
        }
        cui_draw_polygon(ui, pts, 13, col);
        break;
    }
    case WP_ICO_CYCLE:
        cui_draw_arc(ui, xf_pt(xf, 8.0f, 8.0f), 5.25f * xf.s, -2.5f, -0.35f, poly_sw(ui, sw * xf.s), col);
        xf_line(ui, xf, 2.9f, 2.75f, 2.9f, 5.65f, sw, col);
        xf_line(ui, xf, 2.9f, 5.65f, 5.8f, 5.65f, sw, col);
        cui_draw_arc(ui, xf_pt(xf, 8.0f, 8.0f), 5.25f * xf.s, 0.65f, 2.8f, poly_sw(ui, sw * xf.s), col);
        xf_line(ui, xf, 13.1f, 13.25f, 13.1f, 10.35f, sw, col);
        xf_line(ui, xf, 13.1f, 10.35f, 10.2f, 10.35f, sw, col);
        break;
    case WP_ICO_MIC_VOICE:
        xf_line(ui, xf, 8.0f, 3.5f, 8.0f, 12.5f, sw, col);
        xf_line(ui, xf, 5.5f, 5.75f, 5.5f, 10.25f, sw, col);
        xf_line(ui, xf, 10.5f, 5.75f, 10.5f, 10.25f, sw, col);
        xf_line(ui, xf, 3.0f, 7.5f, 3.0f, 8.5f, sw, col);
        xf_line(ui, xf, 13.0f, 7.5f, 13.0f, 8.5f, sw, col);
        break;
    case WP_ICO_MIC_WIDE:
        xf_line(ui, xf, 2.5f, 5.0f, 2.5f, 11.0f, sw, col);
        xf_line(ui, xf, 5.25f, 3.25f, 5.25f, 12.75f, sw, col);
        xf_line(ui, xf, 8.0f, 5.0f, 8.0f, 11.0f, sw, col);
        xf_line(ui, xf, 10.75f, 3.25f, 10.75f, 12.75f, sw, col);
        xf_line(ui, xf, 13.5f, 5.0f, 13.5f, 11.0f, sw, col);
        break;
    case WP_ICO_MIXER:
        xf_line(ui, xf, 4.0f, 2.5f, 4.0f, 13.5f, sw, col);
        xf_line(ui, xf, 8.0f, 2.5f, 8.0f, 13.5f, sw, col);
        xf_line(ui, xf, 12.0f, 2.5f, 12.0f, 13.5f, sw, col);
        cui_draw_circle(ui, xf_pt(xf, 4.0f, 10.0f), 1.75f * xf.s, col);
        cui_draw_circle(ui, xf_pt(xf, 8.0f, 5.5f), 1.75f * xf.s, col);
        cui_draw_circle(ui, xf_pt(xf, 12.0f, 8.75f), 1.75f * xf.s, col);
        break;
    case WP_ICO_LATENCY:
        xf_ring(ui, xf, 8.0f, 9.0f, 5.25f, sw, col);
        xf_line(ui, xf, 8.0f, 9.0f, 8.0f, 6.25f, sw, col);
        xf_line(ui, xf, 6.5f, 1.75f, 9.5f, 1.75f, sw, col);
        xf_line(ui, xf, 12.1f, 4.6f, 13.25f, 3.45f, sw, col);
        break;
    case WP_ICO_HANDS_FREE: {
        static const float p[] = {
            3.2f, 2.8f, 5.4f, 2.8f, 6.6f, 5.6f, 5.1f, 7.0f,
            9.0f, 10.9f, 10.4f, 9.4f, 13.2f, 10.6f, 13.2f, 12.8f,
            11.4f, 13.6f, 7.2f, 12.2f, 3.8f, 8.8f, 2.4f, 4.6f
        };
        draw_poly_xf(ui, xf, p, 12, sw, col, true);
        break;
    }
    case WP_ICO_CONVERSATION: {
        static const float p[] = {
            2.25f, 2.75f, 13.75f, 2.75f, 13.75f, 10.75f,
            7.25f, 10.75f, 4.5f, 13.0f, 4.5f, 10.75f, 2.25f, 10.75f
        };
        draw_poly_xf(ui, xf, p, 7, sw, col, true);
        break;
    }
    case WP_ICO_EAR:
        cui_draw_arc(ui, xf_pt(xf, 8.0f, 6.25f), 3.75f * xf.s, WP_ART_PI, 2.0f * WP_ART_PI + 0.5f, poly_sw(ui, sw * xf.s), col);
        cui_draw_arc(ui, xf_pt(xf, 8.0f, 6.5f), 1.5f * xf.s, WP_ART_PI, 2.0f * WP_ART_PI + 0.4f, poly_sw(ui, sw * xf.s), col);
        xf_line(ui, xf, 9.5f, 10.0f, 8.0f, 12.5f, sw, col);
        cui_draw_arc(ui, xf_pt(xf, 6.2f, 11.7f), 2.0f * xf.s, 0.2f, 2.6f, poly_sw(ui, sw * xf.s), col);
        break;
    case WP_ICO_WINDOW:
        xf_rrect_stroke(ui, xf, 1.75f, 2.75f, 12.5f, 10.5f, 1.5f, sw, col);
        xf_line(ui, xf, 1.75f, 5.75f, 14.25f, 5.75f, sw, col);
        break;
    case WP_ICO_KEYBOARD:
        xf_rrect_stroke(ui, xf, 1.75f, 3.75f, 12.5f, 8.5f, 1.5f, sw, col);
        xf_line(ui, xf, 4.5f, 6.5f, 5.1f, 6.5f, sw, col);
        xf_line(ui, xf, 7.25f, 6.5f, 7.85f, 6.5f, sw, col);
        xf_line(ui, xf, 10.0f, 6.5f, 10.6f, 6.5f, sw, col);
        xf_line(ui, xf, 5.0f, 9.5f, 11.0f, 9.5f, sw, col);
        break;
    case WP_ICO_TRASH: {
        static const float p[] = { 4.0f, 4.25f, 4.6f, 13.75f, 11.4f, 13.75f, 12.0f, 4.25f };
        xf_line(ui, xf, 2.75f, 4.25f, 13.25f, 4.25f, sw, col);
        xf_line(ui, xf, 6.25f, 2.75f, 9.75f, 2.75f, sw, col);
        draw_poly_xf(ui, xf, p, 4, sw, col, false);
        xf_line(ui, xf, 6.75f, 6.75f, 6.75f, 11.25f, sw, col);
        xf_line(ui, xf, 9.25f, 6.75f, 9.25f, 11.25f, sw, col);
        break;
    }
    case WP_ICO_WIN:
        cui_draw_rect(ui, xf_rect(xf, 2.25f, 2.25f, 5.25f, 5.25f), CUI_CORNERS(0.75f * xf.s), col);
        cui_draw_rect(ui, xf_rect(xf, 8.5f, 2.25f, 5.25f, 5.25f), CUI_CORNERS(0.75f * xf.s), col);
        cui_draw_rect(ui, xf_rect(xf, 2.25f, 8.5f, 5.25f, 5.25f), CUI_CORNERS(0.75f * xf.s), col);
        cui_draw_rect(ui, xf_rect(xf, 8.5f, 8.5f, 5.25f, 5.25f), CUI_CORNERS(0.75f * xf.s), col);
        break;
    case WP_ICO_SHIFT: {
        static const float p[] = { 8.0f, 2.5f, 2.75f, 8.25f, 5.5f, 8.25f, 5.5f, 13.25f, 10.5f, 13.25f, 10.5f, 8.25f, 13.25f, 8.25f };
        draw_poly_xf(ui, xf, p, 7, sw, col, true);
        break;
    }
    case WP_ICO_ENTER: {
        static const float p[] = { 13.0f, 3.25f, 13.0f, 9.75f, 3.5f, 9.75f };
        static const float a[] = { 6.25f, 7.0f, 3.5f, 9.75f, 6.25f, 12.5f };
        draw_poly_xf(ui, xf, p, 3, sw, col, false);
        draw_poly_xf(ui, xf, a, 3, sw, col, false);
        break;
    }
    case WP_ICO_BACKSPACE: {
        static const float p[] = { 5.5f, 3.75f, 13.75f, 3.75f, 13.75f, 12.25f, 5.5f, 12.25f, 1.75f, 8.0f };
        draw_poly_xf(ui, xf, p, 5, sw, col, true);
        xf_line(ui, xf, 7.5f, 6.25f, 10.75f, 9.75f, sw, col);
        xf_line(ui, xf, 10.75f, 6.25f, 7.5f, 9.75f, sw, col);
        break;
    }
    case WP_ICO_ARROW_UP: {
        static const float a[] = { 4.0f, 7.0f, 8.0f, 3.0f, 12.0f, 7.0f };
        xf_line(ui, xf, 8.0f, 13.0f, 8.0f, 3.0f, sw, col);
        draw_poly_xf(ui, xf, a, 3, sw, col, false);
        break;
    }
    case WP_ICO_ARROW_DOWN: {
        static const float a[] = { 4.0f, 9.0f, 8.0f, 13.0f, 12.0f, 9.0f };
        xf_line(ui, xf, 8.0f, 3.0f, 8.0f, 13.0f, sw, col);
        draw_poly_xf(ui, xf, a, 3, sw, col, false);
        break;
    }
    case WP_ICO_ARROW_LEFT: {
        static const float a[] = { 7.0f, 4.0f, 3.0f, 8.0f, 7.0f, 12.0f };
        xf_line(ui, xf, 13.0f, 8.0f, 3.0f, 8.0f, sw, col);
        draw_poly_xf(ui, xf, a, 3, sw, col, false);
        break;
    }
    case WP_ICO_ARROW_RIGHT: {
        static const float a[] = { 9.0f, 4.0f, 13.0f, 8.0f, 9.0f, 12.0f };
        xf_line(ui, xf, 3.0f, 8.0f, 13.0f, 8.0f, sw, col);
        draw_poly_xf(ui, xf, a, 3, sw, col, false);
        break;
    }
    default:
        break;
    }
}

/* ---- Analytical 2D SDF SVG Rasterizer + Cached cui_texture ---- */

typedef struct mat2d {
    float a, b, c, d, e, f;
} mat2d_t;

static mat2d_t mat_id(void) {
    mat2d_t m = { 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };
    return m;
}

static mat2d_t mat_mul(mat2d_t p, mat2d_t q) {
    mat2d_t r;
    r.a = p.a * q.a + p.c * q.b;
    r.b = p.b * q.a + p.d * q.b;
    r.c = p.a * q.c + p.c * q.d;
    r.d = p.b * q.c + p.d * q.d;
    r.e = p.a * q.e + p.c * q.f + p.e;
    r.f = p.b * q.e + p.d * q.f + p.f;
    return r;
}

static mat2d_t mat_inv(mat2d_t m) {
    float det = m.a * m.d - m.b * m.c;
    if (fabsf(det) < 1e-8f) return mat_id();
    float inv = 1.0f / det;
    mat2d_t r;
    r.a =  m.d * inv;
    r.b = -m.b * inv;
    r.c = -m.c * inv;
    r.d =  m.a * inv;
    r.e = -(r.a * m.e + r.c * m.f);
    r.f = -(r.b * m.e + r.d * m.f);
    return r;
}

static mat2d_t mat_translate(float tx, float ty) {
    mat2d_t m = { 1.0f, 0.0f, 0.0f, 1.0f, tx, ty };
    return m;
}

static mat2d_t mat_scale(float sx, float sy) {
    mat2d_t m = { sx, 0.0f, 0.0f, sy, 0.0f, 0.0f };
    return m;
}

static mat2d_t mat_rotate_deg(float deg) {
    float rad = deg * (WP_ART_PI / 180.0f);
    float cs = cosf(rad), sn = sinf(rad);
    mat2d_t m = { cs, sn, -sn, cs, 0.0f, 0.0f };
    return m;
}

static float sdf_clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static float sd_circle(float px, float py, float cx, float cy, float r) {
    float dx = px - cx, dy = py - cy;
    return sqrtf(dx * dx + dy * dy) - r;
}

static float sd_rrect(float px, float py, float x, float y, float w, float h, float rx) {
    float hw = w * 0.5f, hh = h * 0.5f;
    float r = rx < 0.0f ? 0.0f : rx;
    float lim = hw < hh ? hw : hh;
    if (r > lim) r = lim;
    float qx = fabsf(px - (x + hw)) - (hw - r);
    float qy = fabsf(py - (y + hh)) - (hh - r);
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float out_d = sqrtf(ox * ox + oy * oy);
    float in_d = (qx > qy ? qx : qy);
    if (in_d > 0.0f) in_d = 0.0f;
    return out_d + in_d - r;
}

static float sd_ellipse(float px, float py, float cx, float cy, float a, float b) {
    float x = fabsf(px - cx);
    float y = fabsf(py - cy);
    if (a <= 1e-5f || b <= 1e-5f) return sqrtf(x * x + y * y);
    if (a < b) {
        float tmp = a; a = b; b = tmp;
        tmp = x; x = y; y = tmp;
    }
    float c2 = a * a - b * b;
    if (c2 < 1e-6f) {
        return sqrtf(x * x + y * y) - a;
    }
    float t;
    if (y < 1e-5f && x < c2 / a) {
        float q = (a * x) / c2;
        if (q > 1.0f) q = 1.0f;
        t = acosf(q);
    } else {
        t = atan2f(a * y, b * x);
    }
    for (int i = 0; i < 4; i++) {
        float ct = cosf(t), st = sinf(t);
        float rx = x - a * ct;
        float ry = y - b * st;
        float f  = a * st * rx - b * ct * ry;
        float df = a * ct * rx + a * a * st * st + b * st * ry + b * b * ct * ct;
        if (df > 1e-4f) {
            t -= f / df;
            if (t < 0.0f) t = 0.0f;
            if (t > WP_ART_PI * 0.5f) t = WP_ART_PI * 0.5f;
        }
    }
    float dx = x - a * cosf(t);
    float dy = y - b * sinf(t);
    float dist = sqrtf(dx * dx + dy * dy);
    float inside = (x * x) / (a * a) + (y * y) / (b * b);
    return (inside < 1.0f) ? -dist : dist;
}

static float sd_segment(float px, float py, float x0, float y0, float x1, float y1) {
    float pax = px - x0, pay = py - y0;
    float bax = x1 - x0, bay = y1 - y0;
    float den = bax * bax + bay * bay;
    float h = (den > 1e-8f) ? sdf_clamp01((pax * bax + pay * bay) / den) : 0.0f;
    float dx = pax - bax * h, dy = pay - bay * h;
    return sqrtf(dx * dx + dy * dy);
}

static float sd_line_butt(float px, float py, float x0, float y0, float x1, float y1, float half_sw) {
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-6f) return 1e6f;
    float ux = dx / len, uy = dy / len;
    float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
    float rx = px - cx, ry = py - cy;
    float lx = fabsf(rx * ux + ry * uy) - len * 0.5f;
    float ly = fabsf(-rx * uy + ry * ux) - half_sw;
    float ox = lx > 0.0f ? lx : 0.0f;
    float oy = ly > 0.0f ? ly : 0.0f;
    float in_d = lx > ly ? lx : ly;
    if (in_d > 0.0f) in_d = 0.0f;
    return sqrtf(ox * ox + oy * oy) + in_d;
}

typedef struct sdf_buf {
    float *pm;       /* premultiplied float RGBA: 4 * w * h */
    int w, h;
    float scale;     /* pixels per viewBox unit */
    float pad_x;
    float pad_y;
} sdf_buf_t;

static void sdf_over(float *dst, cui_color col, float cov) {
    if (cov <= 0.0f || col.a == 0) return;
    float a = ((float)col.a / 255.0f) * cov;
    if (a <= 0.0f) return;
    float ia = 1.0f - a;
    dst[0] = ((float)col.r / 255.0f) * a + dst[0] * ia;
    dst[1] = ((float)col.g / 255.0f) * a + dst[1] * ia;
    dst[2] = ((float)col.b / 255.0f) * a + dst[2] * ia;
    dst[3] = a + dst[3] * ia;
}

static void sdf_bbox_px(const sdf_buf_t *b, mat2d_t m,
                        float lx0, float ly0, float lx1, float ly1, float pad_vb,
                        int *ix0, int *iy0, int *ix1, int *iy1) {
    const float xs[4] = { lx0 - pad_vb, lx1 + pad_vb, lx1 + pad_vb, lx0 - pad_vb };
    const float ys[4] = { ly0 - pad_vb, ly0 - pad_vb, ly1 + pad_vb, ly1 + pad_vb };
    float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
    for (int i = 0; i < 4; i++) {
        float vx = m.a * xs[i] + m.c * ys[i] + m.e;
        float vy = m.b * xs[i] + m.d * ys[i] + m.f;
        if (vx < minx) minx = vx;
        if (vx > maxx) maxx = vx;
        if (vy < miny) miny = vy;
        if (vy > maxy) maxy = vy;
    }
    int x0 = (int)floorf(b->pad_x + minx * b->scale);
    int y0 = (int)floorf(b->pad_y + miny * b->scale);
    int x1 = (int)ceilf(b->pad_x + maxx * b->scale);
    int y1 = (int)ceilf(b->pad_y + maxy * b->scale);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > b->w) x1 = b->w;
    if (y1 > b->h) y1 = b->h;
    *ix0 = x0; *iy0 = y0; *ix1 = x1; *iy1 = y1;
}

static void sdf_paint_rrect(sdf_buf_t *b, mat2d_t m,
                            float x, float y, float w, float h, float rx,
                            cui_color fill, cui_color stroke, float sw) {
    float eff_sw = (b->scale <= 1.25f && sw > 0.0f && sw <= 1.2f) ? 1.2f : sw;
    float pad = eff_sw * 0.5f + 2.0f / b->scale;
    int ix0, iy0, ix1, iy1;
    sdf_bbox_px(b, m, x, y, x + w, y + h, pad, &ix0, &iy0, &ix1, &iy1);
    mat2d_t inv = mat_inv(m);
    float half_sw = eff_sw * 0.5f;
    for (int iy = iy0; iy < iy1; iy++) {
        float vy = ((float)iy + 0.5f - b->pad_y) / b->scale;
        float *row = b->pm + (size_t)iy * (size_t)b->w * 4;
        for (int ix = ix0; ix < ix1; ix++) {
            float vx = ((float)ix + 0.5f - b->pad_x) / b->scale;
            float lx = inv.a * vx + inv.c * vy + inv.e;
            float ly = inv.b * vx + inv.d * vy + inv.f;
            float d = sd_rrect(lx, ly, x, y, w, h, rx);
            float *px = row + (size_t)ix * 4;
            if (fill.a > 0) {
                float cov = sdf_clamp01(0.5f - d * b->scale);
                sdf_over(px, fill, cov);
            }
            if (stroke.a > 0 && sw > 0.0f) {
                float cov = sdf_clamp01(0.5f - (fabsf(d) - half_sw) * b->scale);
                sdf_over(px, stroke, cov);
            }
        }
    }
}

static void sdf_paint_ellipse(sdf_buf_t *b, mat2d_t m,
                              float cx, float cy, float rx, float ry,
                              cui_color fill, cui_color stroke, float sw) {
    float eff_sw = (b->scale <= 1.25f && sw > 0.0f && sw <= 1.2f) ? 1.2f : sw;
    float pad = eff_sw * 0.5f + 2.0f / b->scale;
    int ix0, iy0, ix1, iy1;
    sdf_bbox_px(b, m, cx - rx, cy - ry, cx + rx, cy + ry, pad, &ix0, &iy0, &ix1, &iy1);
    mat2d_t inv = mat_inv(m);
    float half_sw = eff_sw * 0.5f;
    for (int iy = iy0; iy < iy1; iy++) {
        float vy = ((float)iy + 0.5f - b->pad_y) / b->scale;
        float *row = b->pm + (size_t)iy * (size_t)b->w * 4;
        for (int ix = ix0; ix < ix1; ix++) {
            float vx = ((float)ix + 0.5f - b->pad_x) / b->scale;
            float lx = inv.a * vx + inv.c * vy + inv.e;
            float ly = inv.b * vx + inv.d * vy + inv.f;
            float d = sd_ellipse(lx, ly, cx, cy, rx, ry);
            float *px = row + (size_t)ix * 4;
            if (fill.a > 0) {
                float cov = sdf_clamp01(0.5f - d * b->scale);
                sdf_over(px, fill, cov);
            }
            if (stroke.a > 0 && sw > 0.0f) {
                float cov = sdf_clamp01(0.5f - (fabsf(d) - half_sw) * b->scale);
                sdf_over(px, stroke, cov);
            }
        }
    }
}

static void sdf_paint_line(sdf_buf_t *b, mat2d_t m,
                           float x0, float y0, float x1, float y1,
                           float sw, bool round_cap, cui_color col) {
    if (col.a == 0 || sw <= 0.0f) return;
    float eff_sw = (b->scale <= 1.25f && sw <= 1.2f) ? 1.2f : sw;
    float lx0 = x0 < x1 ? x0 : x1, lx1 = x0 > x1 ? x0 : x1;
    float ly0 = y0 < y1 ? y0 : y1, ly1 = y0 > y1 ? y0 : y1;
    float half_sw = eff_sw * 0.5f;
    int ix0, iy0, ix1, iy1;
    sdf_bbox_px(b, m, lx0, ly0, lx1, ly1, half_sw + 2.0f / b->scale, &ix0, &iy0, &ix1, &iy1);
    mat2d_t inv = mat_inv(m);
    for (int iy = iy0; iy < iy1; iy++) {
        float vy = ((float)iy + 0.5f - b->pad_y) / b->scale;
        float *row = b->pm + (size_t)iy * (size_t)b->w * 4;
        for (int ix = ix0; ix < ix1; ix++) {
            float vx = ((float)ix + 0.5f - b->pad_x) / b->scale;
            float lx = inv.a * vx + inv.c * vy + inv.e;
            float ly = inv.b * vx + inv.d * vy + inv.f;
            float d = round_cap ? (sd_segment(lx, ly, x0, y0, x1, y1) - half_sw)
                                : sd_line_butt(lx, ly, x0, y0, x1, y1, half_sw);
            float cov = sdf_clamp01(0.5f - d * b->scale);
            sdf_over(row + (size_t)ix * 4, col, cov);
        }
    }
}

static void sdf_paint_cubic_round(sdf_buf_t *b,
                                  float x0, float y0, float c1x, float c1y,
                                  float c2x, float c2y, float x1, float y1,
                                  float sw, cui_color col) {
    if (col.a == 0 || sw <= 0.0f) return;
    enum { N = 48 };
    cui_vec2 poly[N + 1];
    float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
    for (int i = 0; i <= N; i++) {
        float t = (float)i / (float)N;
        float u = 1.0f - t;
        float b0 = u * u * u;
        float b1 = 3.0f * u * u * t;
        float b2 = 3.0f * u * t * t;
        float b3 = t * t * t;
        float px = b0 * x0 + b1 * c1x + b2 * c2x + b3 * x1;
        float py = b0 * y0 + b1 * c1y + b2 * c2y + b3 * y1;
        poly[i].x = px;
        poly[i].y = py;
        if (px < minx) minx = px;
        if (px > maxx) maxx = px;
        if (py < miny) miny = py;
        if (py > maxy) maxy = py;
    }
    float half_sw = sw * 0.5f;
    int ix0, iy0, ix1, iy1;
    sdf_bbox_px(b, mat_id(), minx, miny, maxx, maxy, half_sw + 2.0f / b->scale, &ix0, &iy0, &ix1, &iy1);
    for (int iy = iy0; iy < iy1; iy++) {
        float vy = ((float)iy + 0.5f - b->pad_y) / b->scale;
        float *row = b->pm + (size_t)iy * (size_t)b->w * 4;
        for (int ix = ix0; ix < ix1; ix++) {
            float vx = ((float)ix + 0.5f - b->pad_x) / b->scale;
            float dmin = 1e9f;
            for (int i = 0; i < N; i++) {
                float d = sd_segment(vx, vy, poly[i].x, poly[i].y, poly[i + 1].x, poly[i + 1].y);
                if (d < dmin) dmin = d;
            }
            float cov = sdf_clamp01(0.5f - (dmin - half_sw) * b->scale);
            sdf_over(row + (size_t)ix * 4, col, cov);
        }
    }
}

typedef struct dash_seg {
    float x0, y0, x1, y1;
} dash_seg_t;

static void sdf_paint_rrect_dashed(sdf_buf_t *b, float x, float y, float w, float h,
                                   float rx, float sw, cui_color col) {
    float max_r = (w < h ? w : h) * 0.5f;
    if (rx > max_r) rx = max_r;
    const float ccx[4] = { x + w - rx, x + w - rx, x + rx,     x + rx };
    const float ccy[4] = { y + rx,     y + h - rx, y + h - rx, y + rx };
    const float a0s[4] = { -WP_ART_PI * 0.5f, 0.0f, WP_ART_PI * 0.5f, WP_ART_PI };
    cui_vec2 raw[168];
    int n = 0;
    for (int corner = 0; corner < 4; corner++) {
        for (int i = 0; i <= 40; i++) {
            float a = a0s[corner] + (WP_ART_PI * 0.5f) * ((float)i / 40.0f);
            raw[n++] = (cui_vec2){ ccx[corner] + cosf(a) * rx, ccy[corner] + sinf(a) * rx };
        }
    }
    dash_seg_t segs[512];
    int seg_n = 0;
    const float dash_len = 5.0f;
    const float gap_len = 4.0f;
    float accum = 0.0f;
    bool drawing = true;
    for (int i = 0; i < n; i++) {
        cui_vec2 p0 = raw[i];
        cui_vec2 p1 = raw[(i + 1) % n];
        float dx = p1.x - p0.x, dy = p1.y - p0.y;
        float len = sqrtf(dx * dx + dy * dy);
        if (len <= 1e-4f) continue;
        float pos = 0.0f;
        while (pos < len) {
            float limit = drawing ? dash_len : gap_len;
            float take = limit - accum;
            if (take > len - pos) take = len - pos;
            if (drawing && seg_n < 512) {
                float t0 = pos / len;
                float t1 = (pos + take) / len;
                segs[seg_n].x0 = p0.x + dx * t0;
                segs[seg_n].y0 = p0.y + dy * t0;
                segs[seg_n].x1 = p0.x + dx * t1;
                segs[seg_n].y1 = p0.y + dy * t1;
                seg_n++;
            }
            pos += take;
            accum += take;
            if (accum >= limit - 1e-3f) {
                accum = 0.0f;
                drawing = !drawing;
            }
        }
    }
    float half_sw = sw * 0.5f;
    int ix0, iy0, ix1, iy1;
    sdf_bbox_px(b, mat_id(), x, y, x + w, y + h, half_sw + 2.0f / b->scale, &ix0, &iy0, &ix1, &iy1);
    for (int iy = iy0; iy < iy1; iy++) {
        float vy = ((float)iy + 0.5f - b->pad_y) / b->scale;
        float *row = b->pm + (size_t)iy * (size_t)b->w * 4;
        for (int ix = ix0; ix < ix1; ix++) {
            float vx = ((float)ix + 0.5f - b->pad_x) / b->scale;
            /* Fast reject far from the rounded rect perimeter. */
            if (fabsf(sd_rrect(vx, vy, x, y, w, h, rx)) > half_sw + 2.5f / b->scale) continue;
            float dmin = 1e9f;
            for (int i = 0; i < seg_n; i++) {
                float d = sd_line_butt(vx, vy, segs[i].x0, segs[i].y0, segs[i].x1, segs[i].y1, half_sw);
                if (d < dmin) dmin = d;
            }
            float cov = sdf_clamp01(0.5f - dmin * b->scale);
            sdf_over(row + (size_t)ix * 4, col, cov);
        }
    }
}

/* ---- Exact SDF AirPods artworks (icons.tsx:194-285, bundle.css:1016-1059) ---- */

static void sdf_pro_bud(sdf_buf_t *b, mat2d_t base_m, const wp_ui_palette_t *pal) {
    mat2d_t m = mat_mul(base_m, mat_mul(mat_translate(48.0f, 60.0f), mat_rotate_deg(6.0f)));
    sdf_paint_rrect(b, m, -1.0f, 4.0f, 13.0f, 46.0f, 6.5f, pal->art_body, pal->art_line, 1.0f);
    sdf_paint_rrect(b, m, -1.0f, 39.0f, 13.0f, 11.0f, 5.5f, pal->art_metal, pal->art_line, 1.0f);
    sdf_paint_line(b, m, 5.5f, 18.0f, 5.5f, 30.0f, 1.0f, false, pal->art_line);
    sdf_paint_ellipse(b, m, -15.0f, 1.0f, 8.5f, 10.5f, pal->art_tip, pal->art_line, 1.0f);
    sdf_paint_ellipse(b, m, 0.0f, 0.0f, 18.0f, 16.0f, pal->art_body, pal->art_line, 1.0f);
    sdf_paint_rrect(b, m, 0.0f, -12.0f, 10.0f, 3.0f, 1.5f, pal->art_detail, CUI_TRANSPARENT, 0.0f);
    sdf_paint_ellipse(b, base_m, 48.0f, 117.0f, 11.0f, 2.5f, pal->art_shade, CUI_TRANSPARENT, 0.0f);
}

static void sdf_classic_bud(sdf_buf_t *b, mat2d_t base_m, float tx, float stem,
                            float shade_cx, float shade_cy, const wp_ui_palette_t *pal) {
    mat2d_t m = mat_mul(base_m, mat_mul(mat_translate(tx, 113.0f - stem), mat_rotate_deg(5.0f)));
    sdf_paint_rrect(b, m, 2.0f, 0.0f, 11.0f, stem, 5.5f, pal->art_body, pal->art_line, 1.0f);
    sdf_paint_rrect(b, m, 2.0f, stem - 9.0f, 11.0f, 9.0f, 4.5f, pal->art_metal, pal->art_line, 1.0f);
    sdf_paint_ellipse(b, m, -2.0f, -4.0f, 15.0f, 14.0f, pal->art_body, pal->art_line, 1.0f);
    sdf_paint_ellipse(b, m, -12.0f, -4.0f, 2.2f, 5.5f, cui_alpha(pal->art_detail, 0.7f), CUI_TRANSPARENT, 0.0f);
    sdf_paint_rrect(b, m, -1.0f, -15.0f, 9.0f, 2.5f, 1.25f, pal->art_detail, CUI_TRANSPARENT, 0.0f);
    sdf_paint_ellipse(b, base_m, shade_cx, shade_cy, 10.0f, 2.5f, pal->art_shade, CUI_TRANSPARENT, 0.0f);
}

static void raster_art(sdf_buf_t *b, wp_art_id_t art, const wp_ui_palette_t *pal) {
    mat2d_t id = mat_id();
    mat2d_t mirror = mat_mul(mat_translate(240.0f, 0.0f), mat_scale(-1.0f, 1.0f));
    switch (art) {
    case WP_ART_PRO:
        sdf_paint_ellipse(b, id, 120.0f, 119.0f, 48.0f, 3.5f, pal->art_shade, CUI_TRANSPARENT, 0.0f);
        sdf_paint_rrect(b, id, 78.0f, 50.0f, 84.0f, 66.0f, 22.0f, pal->art_body, pal->art_line, 1.0f);
        sdf_paint_line(b, id, 78.5f, 72.0f, 161.5f, 72.0f, 1.0f, false, pal->art_line);
        sdf_paint_rrect(b, id, 117.5f, 96.0f, 5.0f, 2.5f, 1.25f, pal->art_detail, CUI_TRANSPARENT, 0.0f);
        sdf_pro_bud(b, id, pal);
        sdf_pro_bud(b, mirror, pal);
        break;
    case WP_ART_AIRPODS:
        sdf_paint_ellipse(b, id, 120.0f, 121.0f, 36.0f, 3.5f, pal->art_shade, CUI_TRANSPARENT, 0.0f);
        sdf_paint_rrect(b, id, 90.0f, 32.0f, 60.0f, 86.0f, 20.0f, pal->art_body, pal->art_line, 1.0f);
        sdf_paint_line(b, id, 90.5f, 56.0f, 149.5f, 56.0f, 1.0f, false, pal->art_line);
        sdf_paint_rrect(b, id, 118.5f, 80.0f, 3.0f, 3.0f, 1.5f, pal->art_detail, CUI_TRANSPARENT, 0.0f);
        sdf_classic_bud(b, id, 62.0f, 60.0f, 64.2f, 120.5f, pal);
        sdf_classic_bud(b, mirror, 62.0f, 60.0f, 64.2f, 120.5f, pal);
        break;
    case WP_ART_AIRPODS4:
        sdf_paint_ellipse(b, id, 120.0f, 120.0f, 40.0f, 3.5f, pal->art_shade, CUI_TRANSPARENT, 0.0f);
        sdf_paint_rrect(b, id, 84.0f, 46.0f, 72.0f, 70.0f, 24.0f, pal->art_body, pal->art_line, 1.0f);
        sdf_paint_line(b, id, 84.5f, 66.0f, 155.5f, 66.0f, 1.0f, false, pal->art_line);
        sdf_paint_rrect(b, id, 118.5f, 98.0f, 3.0f, 3.0f, 1.5f, pal->art_detail, CUI_TRANSPARENT, 0.0f);
        sdf_classic_bud(b, id, 57.0f, 44.0f, 60.6f, 119.5f, pal);
        sdf_classic_bud(b, mirror, 57.0f, 44.0f, 60.6f, 119.5f, pal);
        break;
    case WP_ART_MAX:
        sdf_paint_ellipse(b, id, 120.0f, 126.0f, 78.0f, 3.5f, pal->art_shade, CUI_TRANSPARENT, 0.0f);
        sdf_paint_line(b, id, 66.0f, 86.0f, 66.0f, 66.0f, 5.0f, true, pal->art_metal);
        sdf_paint_line(b, id, 174.0f, 86.0f, 174.0f, 66.0f, 5.0f, true, pal->art_metal);
        sdf_paint_cubic_round(b, 66.0f, 68.0f, 66.0f, 14.0f, 174.0f, 14.0f, 174.0f, 68.0f, 14.0f, pal->art_line);
        sdf_paint_cubic_round(b, 66.0f, 68.0f, 66.0f, 14.0f, 174.0f, 14.0f, 174.0f, 68.0f, 12.0f, pal->art_tip);
        sdf_paint_rrect(b, id, 44.0f, 78.0f, 46.0f, 46.0f, 16.0f, pal->art_body, pal->art_line, 1.0f);
        sdf_paint_rrect(b, id, 82.0f, 82.0f, 12.0f, 38.0f, 6.0f, pal->art_shade, CUI_TRANSPARENT, 0.0f);
        sdf_paint_rrect(b, id, 150.0f, 78.0f, 46.0f, 46.0f, 16.0f, pal->art_body, pal->art_line, 1.0f);
        sdf_paint_rrect(b, id, 146.0f, 82.0f, 12.0f, 38.0f, 6.0f, pal->art_shade, CUI_TRANSPARENT, 0.0f);
        sdf_paint_rrect(b, id, 180.0f, 71.0f, 9.0f, 9.0f, 3.0f, pal->art_metal, pal->art_line, 1.0f);
        sdf_paint_rrect(b, id, 58.0f, 84.0f, 3.0f, 10.0f, 1.5f, cui_alpha(pal->art_detail, 0.5f), CUI_TRANSPARENT, 0.0f);
        break;
    case WP_ART_EMPTY:
        sdf_paint_rrect_dashed(b, 82.0f, 18.0f, 76.0f, 100.0f, 24.0f, 1.5f, pal->art_line);
        for (float x = 83.0f; x < 157.0f; x += 9.0f) {
            float x1 = x + 5.0f;
            if (x1 > 157.0f) x1 = 157.0f;
            sdf_paint_line(b, id, x, 46.0f, x1, 46.0f, 1.5f, false, pal->art_line);
        }
        sdf_paint_ellipse(b, id, 120.0f, 88.0f, 3.0f, 3.0f, CUI_TRANSPARENT, pal->art_line, 1.5f);
        break;
    }
}

/* ---- Exact SDF 24x24 device glyphs (icons.tsx:175-191) ---- */

static float sd_bud_left_glyph(float x, float y) {
    float head = sd_circle(x, y, 10.0f, 8.0f, 4.5f);
    float stem = sd_segment(x, y, 13.25f, 8.0f, 13.25f, 19.0f) - 1.25f;
    return head < stem ? head : stem;
}

static float sd_glyph_stroke(wp_glyph_id_t glyph, float x, float y, float half_sw) {
    float d;
    switch (glyph) {
    case WP_GLYPH_BUD_LEFT:
        d = fabsf(sd_bud_left_glyph(x, y));
        break;
    case WP_GLYPH_BUD_RIGHT:
        d = fabsf(sd_bud_left_glyph(24.0f - x, y));
        break;
    case WP_GLYPH_PAIR: {
        float l = fabsf(sd_bud_left_glyph(x + 4.5f, y));
        float r = fabsf(sd_bud_left_glyph(24.0f - (x - 4.5f), y));
        d = l < r ? l : r;
        break;
    }
    case WP_GLYPH_CASE_PRO: {
        float body = fabsf(sd_rrect(x, y, 3.5f, 6.0f, 17.0f, 13.0f, 4.0f));
        float lid  = sd_segment(x, y, 3.5f, 10.5f, 20.5f, 10.5f);
        float led  = sd_segment(x, y, 11.25f, 15.0f, 12.75f, 15.0f);
        d = body < lid ? body : lid;
        if (led < d) d = led;
        break;
    }
    case WP_GLYPH_CASE: {
        float body = fabsf(sd_rrect(x, y, 6.0f, 3.5f, 12.0f, 17.0f, 4.0f));
        float lid  = sd_segment(x, y, 6.0f, 8.5f, 18.0f, 8.5f);
        float led  = sd_segment(x, y, 11.5f, 14.5f, 12.5f, 14.5f);
        d = body < lid ? body : lid;
        if (led < d) d = led;
        break;
    }
    case WP_GLYPH_MAX: {
        float arch;
        if (y <= 11.0f) {
            float dx = x - 12.0f, dy = y - 11.0f;
            arch = fabsf(sqrtf(dx * dx + dy * dy) - 6.5f);
        } else {
            float l = sd_segment(x, y, 5.5f, 11.0f, 5.5f, 13.0f);
            float r = sd_segment(x, y, 18.5f, 11.0f, 18.5f, 13.0f);
            arch = l < r ? l : r;
        }
        float lcup = fabsf(sd_rrect(x, y, 3.75f, 12.25f, 4.5f, 7.5f, 2.0f));
        float rcup = fabsf(sd_rrect(x, y, 15.75f, 12.25f, 4.5f, 7.5f, 2.0f));
        d = arch < lcup ? arch : lcup;
        if (rcup < d) d = rcup;
        break;
    }
    default:
        return 1e6f;
    }
    return d - half_sw;
}

static void raster_glyph(sdf_buf_t *b, wp_glyph_id_t glyph, cui_color col) {
    const float half_sw = 1.5f * 0.5f;
    for (int iy = 0; iy < b->h; iy++) {
        float vy = ((float)iy + 0.5f - b->pad_y) / b->scale;
        float *row = b->pm + (size_t)iy * (size_t)b->w * 4;
        for (int ix = 0; ix < b->w; ix++) {
            float vx = ((float)ix + 0.5f - b->pad_x) / b->scale;
            float d = sd_glyph_stroke(glyph, vx, vy, half_sw);
            float cov = sdf_clamp01(0.5f - d * b->scale);
            sdf_over(row + (size_t)ix * 4, col, cov);
        }
    }
}

/* ---- Texture cache (straight-alpha RGBA8 for cui_draw_image) ---- */

#define WP_ART_CACHE_CAP 24
#define WP_ART_KIND_ART   1
#define WP_ART_KIND_GLYPH 2

typedef struct art_cache_entry {
    cui_ctx *ui;
    uint8_t kind;
    uint8_t id;
    int px_w;
    int px_h;
    uint64_t color_key;
    cui_texture tex;
    uint32_t stamp;
} art_cache_entry_t;

static art_cache_entry_t g_art_cache[WP_ART_CACHE_CAP];
static uint32_t g_art_stamp = 1;

static uint64_t fnv_mix_color(uint64_t h, cui_color c) {
    const uint8_t b[4] = { c.r, c.g, c.b, c.a };
    for (int i = 0; i < 4; i++) {
        h ^= (uint64_t)b[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t art_pal_key(const wp_ui_palette_t *pal) {
    uint64_t h = 14695981039346656037ULL;
    h = fnv_mix_color(h, pal->art_body);
    h = fnv_mix_color(h, pal->art_shade);
    h = fnv_mix_color(h, pal->art_line);
    h = fnv_mix_color(h, pal->art_tip);
    h = fnv_mix_color(h, pal->art_detail);
    h = fnv_mix_color(h, pal->art_metal);
    return h;
}

static uint64_t color_key_one(cui_color c) {
    return ((uint64_t)c.r << 24) | ((uint64_t)c.g << 16) | ((uint64_t)c.b << 8) | (uint64_t)c.a;
}

static cui_texture art_cache_get(cui_ctx *ui, uint8_t kind, uint8_t id,
                                 int px_w, int px_h, uint64_t color_key,
                                 float vb_w, float vb_h,
                                 const wp_ui_palette_t *pal, cui_color glyph_col) {
    if (px_w < 1) px_w = 1;
    if (px_h < 1) px_h = 1;
    if (px_w > 1024) px_w = 1024;
    if (px_h > 1024) px_h = 1024;

    int free_idx = -1;
    int lru_idx = 0;
    uint32_t lru_stamp = 0xFFFFFFFFu;
    for (int i = 0; i < WP_ART_CACHE_CAP; i++) {
        art_cache_entry_t *e = &g_art_cache[i];
        if (e->tex && e->ui == ui && e->kind == kind && e->id == id &&
            e->px_w == px_w && e->px_h == px_h && e->color_key == color_key) {
            e->stamp = ++g_art_stamp;
            return e->tex;
        }
        if (!e->tex && free_idx < 0) free_idx = i;
        if (e->ui == ui && e->stamp < lru_stamp) {
            lru_stamp = e->stamp;
            lru_idx = i;
        }
    }
    if (free_idx < 0) {
        /* Prefer evicting an entry belonging to the same cui_ctx so we can destroy its texture. */
        free_idx = (lru_stamp != 0xFFFFFFFFu) ? lru_idx : 0;
        if (g_art_cache[free_idx].tex && g_art_cache[free_idx].ui == ui) {
            cui_image_destroy(ui, g_art_cache[free_idx].tex);
        }
        memset(&g_art_cache[free_idx], 0, sizeof(g_art_cache[free_idx]));
    }

    size_t npx = (size_t)px_w * (size_t)px_h;
    float *pm = (float *)calloc(npx * 4, sizeof(float));
    uint8_t *rgba = (uint8_t *)malloc(npx * 4);
    if (!pm || !rgba) {
        free(pm);
        free(rgba);
        return 0;
    }

    float sx = (float)px_w / vb_w;
    float sy = (float)px_h / vb_h;
    float s = sx < sy ? sx : sy;
    sdf_buf_t buf;
    buf.pm = pm;
    buf.w = px_w;
    buf.h = px_h;
    buf.scale = s;
    buf.pad_x = ((float)px_w - vb_w * s) * 0.5f;
    buf.pad_y = ((float)px_h - vb_h * s) * 0.5f;

    if (kind == WP_ART_KIND_ART) {
        raster_art(&buf, (wp_art_id_t)id, pal);
    } else {
        raster_glyph(&buf, (wp_glyph_id_t)id, glyph_col);
    }

    /* Convert premultiplied float RGBA -> straight-alpha RGBA8 for cui__sample_rgba. */
    for (size_t i = 0; i < npx; i++) {
        const float *p = pm + i * 4;
        uint8_t *o = rgba + i * 4;
        float pa = p[3];
        if (pa > 1e-5f) {
            float inv = 1.0f / pa;
            o[0] = (uint8_t)(sdf_clamp01(p[0] * inv) * 255.0f + 0.5f);
            o[1] = (uint8_t)(sdf_clamp01(p[1] * inv) * 255.0f + 0.5f);
            o[2] = (uint8_t)(sdf_clamp01(p[2] * inv) * 255.0f + 0.5f);
            o[3] = (uint8_t)(sdf_clamp01(pa) * 255.0f + 0.5f);
        } else {
            o[0] = o[1] = o[2] = o[3] = 0;
        }
    }
    free(pm);

    cui_texture tex = cui_image_create(ui, px_w, px_h, rgba);
    free(rgba);
    if (!tex) return 0;

    art_cache_entry_t *e = &g_art_cache[free_idx];
    e->ui = ui;
    e->kind = kind;
    e->id = id;
    e->px_w = px_w;
    e->px_h = px_h;
    e->color_key = color_key;
    e->tex = tex;
    e->stamp = ++g_art_stamp;
    return tex;
}

/* ---- Lazy static PNG + WPA animation caches ---- */

#define WP_PNG_CACHE_CAP  8
#define WP_ANIM_CACHE_CAP 2
#define WP_WPA_MAX_FRAMES 720u
#define WP_WPA_MAX_FPS    120u
#define WP_WPA_MAX_FRAME_BYTES (2u * 1024u * 1024u)

typedef struct wp_png_entry {
    cui_ctx *ui;
    char asset_id[16];
    cui_texture tex;
    int img_w;
    int img_h;
    bool missing;
    uint32_t stamp;
} wp_png_entry_t;

typedef struct wp_anim_slot {
    cui_ctx *ui;
    char anim_id[16];
    HANDLE file;
    uint16_t width;
    uint16_t height;
    uint16_t frame_count;
    uint16_t fps;
    uint32_t *offsets;
    uint32_t *sizes;
    uint8_t *scratch;
    size_t scratch_cap;
    int current_frame;
    cui_texture tex;
    bool missing;
    uint32_t stamp;
} wp_anim_slot_t;

static wp_png_entry_t g_png_cache[WP_PNG_CACHE_CAP];
static wp_anim_slot_t g_anim_cache[WP_ANIM_CACHE_CAP];

static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static uint16_t read_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static bool read_file_exact(HANDLE f, void *buf, DWORD bytes) {
    uint8_t *p = (uint8_t *)buf;
    DWORD rem = bytes;
    while (rem > 0) {
        DWORD got = 0;
        if (!ReadFile(f, p, rem, &got, NULL) || got == 0) return false;
        p += got;
        rem -= got;
    }
    return true;
}

static const char *resolve_asset_id(wp_art_id_t fallback_art, const char *override_id, bool is_anim) {
    if (fallback_art == WP_ART_EMPTY && (!override_id || !override_id[0])) {
        return NULL;
    }
    if (override_id && override_id[0]) {
        return override_id;
    }
    switch (fallback_art) {
    case WP_ART_PRO:      return is_anim ? "1420" : "2420";
    case WP_ART_AIRPODS:  return "0f20";
    case WP_ART_AIRPODS4: return "1320";
    case WP_ART_MAX:      return "0a20";
    case WP_ART_EMPTY:
    default:              return NULL;
    }
}

static bool file_exists_regular_w(const wchar_t *path) {
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static bool find_asset_file_utf8(const char *subdir, const char *id, const char *ext,
                                 char out_utf8[MAX_PATH * 3], wchar_t out_wide[MAX_PATH]) {
    if (!subdir || !id || !id[0] || !ext || strlen(id) >= 16) return false;

    wchar_t exe_dir[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    wchar_t *slash = wcsrchr(exe_dir, L'\\');
    if (!slash) return false;
    *slash = L'\0';

    wchar_t subdir_w[32], id_w[32], ext_w[16];
    wp_utf8_to_wide(subdir, subdir_w, (int)WP_ARRAY_LEN(subdir_w));
    wp_utf8_to_wide(id, id_w, (int)WP_ARRAY_LEN(id_w));
    wp_utf8_to_wide(ext, ext_w, (int)WP_ARRAY_LEN(ext_w));

    wchar_t cand[MAX_PATH];
    int len = swprintf(cand, MAX_PATH, L"%s\\assets\\%s\\%s.%s", exe_dir, subdir_w, id_w, ext_w);
    if (len <= 0 || len >= MAX_PATH || !file_exists_regular_w(cand)) {
        len = swprintf(cand, MAX_PATH, L"%s\\..\\assets\\%s\\%s.%s", exe_dir, subdir_w, id_w, ext_w);
        if (len <= 0 || len >= MAX_PATH || !file_exists_regular_w(cand)) {
            return false;
        }
    }
    if (out_wide) {
        wcsncpy_s(out_wide, MAX_PATH, cand, _TRUNCATE);
    }
    if (out_utf8) {
        if (wp_wide_to_utf8(cand, out_utf8, MAX_PATH * 3) <= 0) return false;
    }
    return true;
}

static cui_rect fit_rect_aspect(cui_rect outer, int img_w, int img_h) {
    if (img_w <= 0 || img_h <= 0 || outer.w <= 0.0f || outer.h <= 0.0f) return outer;
    float sx = outer.w / (float)img_w;
    float sy = outer.h / (float)img_h;
    float s = sx < sy ? sx : sy;
    float dw = (float)img_w * s;
    float dh = (float)img_h * s;
    cui_rect dst = {
        outer.x + (outer.w - dw) * 0.5f,
        outer.y + (outer.h - dh) * 0.5f,
        dw,
        dh
    };
    return dst;
}

static void anim_slot_free(wp_anim_slot_t *s, cui_ctx *ui_for_destroy) {
    if (!s) return;
    if (s->tex && s->ui && s->ui == ui_for_destroy) {
        cui_image_destroy(ui_for_destroy, s->tex);
    }
    if (s->file && s->file != INVALID_HANDLE_VALUE) {
        CloseHandle(s->file);
    }
    free(s->offsets);
    free(s->sizes);
    free(s->scratch);
    memset(s, 0, sizeof(*s));
}

static wp_png_entry_t *png_cache_get(cui_ctx *ui, const char *asset_id) {
    if (!ui || !asset_id || !asset_id[0]) return NULL;
    int free_idx = -1;
    int lru_idx = 0;
    uint32_t lru_stamp = 0xFFFFFFFFu;
    for (int i = 0; i < WP_PNG_CACHE_CAP; i++) {
        wp_png_entry_t *e = &g_png_cache[i];
        if (e->ui == ui && strcmp(e->asset_id, asset_id) == 0) {
            e->stamp = ++g_art_stamp;
            return e;
        }
        if (!e->ui && free_idx < 0) free_idx = i;
        if (e->ui == ui && e->stamp < lru_stamp) {
            lru_stamp = e->stamp;
            lru_idx = i;
        }
    }
    if (free_idx < 0) {
        free_idx = (lru_stamp != 0xFFFFFFFFu) ? lru_idx : 0;
        wp_png_entry_t *ev = &g_png_cache[free_idx];
        if (ev->tex && ev->ui == ui) {
            cui_image_destroy(ui, ev->tex);
        }
        memset(ev, 0, sizeof(*ev));
    }

    wp_png_entry_t *e = &g_png_cache[free_idx];
    e->ui = ui;
    strncpy_s(e->asset_id, sizeof(e->asset_id), asset_id, _TRUNCATE);
    e->stamp = ++g_art_stamp;

    char path_u8[MAX_PATH * 3];
    if (!find_asset_file_utf8("models", asset_id, "png", path_u8, NULL)) {
        e->missing = true;
        return e;
    }
    int iw = 0, ih = 0;
    cui_texture tex = cui_image_load(ui, path_u8, &iw, &ih);
    if (!tex || iw <= 0 || ih <= 0) {
        if (tex) cui_image_destroy(ui, tex);
        e->missing = true;
        return e;
    }
    e->tex = tex;
    e->img_w = iw;
    e->img_h = ih;
    e->missing = false;
    return e;
}

static wp_anim_slot_t *anim_cache_get(cui_ctx *ui, const char *anim_id) {
    if (!ui || !anim_id || !anim_id[0]) return NULL;
    int free_idx = -1;
    int lru_idx = 0;
    uint32_t lru_stamp = 0xFFFFFFFFu;
    for (int i = 0; i < WP_ANIM_CACHE_CAP; i++) {
        wp_anim_slot_t *s = &g_anim_cache[i];
        if (s->ui == ui && strcmp(s->anim_id, anim_id) == 0) {
            s->stamp = ++g_art_stamp;
            return s;
        }
        if (!s->ui && free_idx < 0) free_idx = i;
        if (s->ui == ui && s->stamp < lru_stamp) {
            lru_stamp = s->stamp;
            lru_idx = i;
        }
    }
    if (free_idx < 0) {
        free_idx = (lru_stamp != 0xFFFFFFFFu) ? lru_idx : 0;
        anim_slot_free(&g_anim_cache[free_idx], ui);
    }

    wp_anim_slot_t *s = &g_anim_cache[free_idx];
    s->ui = ui;
    strncpy_s(s->anim_id, sizeof(s->anim_id), anim_id, _TRUNCATE);
    s->current_frame = -1;
    s->stamp = ++g_art_stamp;

    wchar_t path_w[MAX_PATH];
    if (!find_asset_file_utf8("anim", anim_id, "wpa", NULL, path_w)) {
        s->missing = true;
        return s;
    }

    HANDLE f = CreateFileW(path_w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        s->missing = true;
        return s;
    }

    LARGE_INTEGER file_sz = {0};
    uint8_t hdr[16];
    if (!GetFileSizeEx(f, &file_sz) || file_sz.QuadPart < 16 ||
        !read_file_exact(f, hdr, sizeof(hdr)) ||
        memcmp(hdr, "WPA1", 4) != 0) {
        CloseHandle(f);
        s->missing = true;
        return s;
    }

    uint16_t width = read_u16_le(hdr + 4);
    uint16_t height = read_u16_le(hdr + 6);
    uint16_t count = read_u16_le(hdr + 8);
    uint16_t fps = read_u16_le(hdr + 10);
    if (width == 0 || height == 0 || count == 0 || count > WP_WPA_MAX_FRAMES ||
        fps == 0 || fps > WP_WPA_MAX_FPS) {
        CloseHandle(f);
        s->missing = true;
        return s;
    }

    int64_t idx_bytes = (int64_t)count * 8;
    if (file_sz.QuadPart < 16 + idx_bytes) {
        CloseHandle(f);
        s->missing = true;
        return s;
    }

    uint32_t *offsets = (uint32_t *)malloc((size_t)count * sizeof(uint32_t));
    uint32_t *sizes = (uint32_t *)malloc((size_t)count * sizeof(uint32_t));
    uint8_t *raw_idx = (uint8_t *)malloc((size_t)idx_bytes);
    if (!offsets || !sizes || !raw_idx || !read_file_exact(f, raw_idx, (DWORD)idx_bytes)) {
        free(offsets);
        free(sizes);
        free(raw_idx);
        CloseHandle(f);
        s->missing = true;
        return s;
    }

    bool valid = true;
    for (uint16_t i = 0; i < count; i++) {
        uint32_t off = read_u32_le(raw_idx + (size_t)i * 8);
        uint32_t sz = read_u32_le(raw_idx + (size_t)i * 8 + 4);
        if (sz == 0 || sz > WP_WPA_MAX_FRAME_BYTES ||
            (int64_t)off + (int64_t)sz > file_sz.QuadPart) {
            valid = false;
            break;
        }
        offsets[i] = off;
        sizes[i] = sz;
    }
    free(raw_idx);
    if (!valid) {
        free(offsets);
        free(sizes);
        CloseHandle(f);
        s->missing = true;
        return s;
    }

    s->file = f;
    s->width = width;
    s->height = height;
    s->frame_count = count;
    s->fps = fps;
    s->offsets = offsets;
    s->sizes = sizes;
    s->missing = false;
    return s;
}

static bool anim_slot_load_frame(wp_anim_slot_t *s, int frame) {
    if (!s || s->missing || !s->file || s->file == INVALID_HANDLE_VALUE ||
        frame < 0 || frame >= (int)s->frame_count) {
        return false;
    }
    if (frame == s->current_frame && s->tex) {
        return true;
    }
    uint32_t off = s->offsets[frame];
    uint32_t sz = s->sizes[frame];
    if (sz > s->scratch_cap) {
        uint8_t *nb = (uint8_t *)realloc(s->scratch, sz);
        if (!nb) return false;
        s->scratch = nb;
        s->scratch_cap = sz;
    }
    LARGE_INTEGER pos;
    pos.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(s->file, pos, NULL, FILE_BEGIN) ||
        !read_file_exact(s->file, s->scratch, (DWORD)sz)) {
        return false;
    }
    int iw = 0, ih = 0;
    cui_texture new_tex = cui_image_load_memory(s->ui, s->scratch, (size_t)sz, &iw, &ih);
    if (!new_tex || iw <= 0 || ih <= 0) {
        if (new_tex) cui_image_destroy(s->ui, new_tex);
        return false;
    }
    if (s->tex) {
        cui_image_destroy(s->ui, s->tex);
    }
    s->tex = new_tex;
    s->width = (uint16_t)iw;
    s->height = (uint16_t)ih;
    s->current_frame = frame;
    return true;
}

void wp_art_invalidate_ctx(cui_ctx *ui) {
    if (!ui) return;
    for (int i = 0; i < WP_ART_CACHE_CAP; i++) {
        if (g_art_cache[i].ui == ui) {
            if (g_art_cache[i].tex) {
                cui_image_destroy(ui, g_art_cache[i].tex);
            }
            memset(&g_art_cache[i], 0, sizeof(g_art_cache[i]));
        }
    }
    for (int i = 0; i < WP_PNG_CACHE_CAP; i++) {
        if (g_png_cache[i].ui == ui) {
            if (g_png_cache[i].tex) {
                cui_image_destroy(ui, g_png_cache[i].tex);
            }
            memset(&g_png_cache[i], 0, sizeof(g_png_cache[i]));
        }
    }
    for (int i = 0; i < WP_ANIM_CACHE_CAP; i++) {
        if (g_anim_cache[i].ui == ui) {
            anim_slot_free(&g_anim_cache[i], ui);
        }
    }
}

void wp_draw_glyph(cui_ctx *ui, wp_glyph_id_t glyph, cui_rect r, cui_color col) {
    if (!ui || col.a == 0 || r.w <= 0.0f || r.h <= 0.0f) return;
    float dpi = cui_dpi_scale(ui);
    if (dpi < 0.5f) dpi = 1.0f;
    int px_w = (int)floorf(r.w * dpi + 0.5f);
    int px_h = (int)floorf(r.h * dpi + 0.5f);
    cui_texture tex = art_cache_get(ui, WP_ART_KIND_GLYPH, (uint8_t)glyph,
                                    px_w, px_h, color_key_one(col),
                                    24.0f, 24.0f, NULL, col);
    if (tex) {
        cui_draw_image(ui, tex, r, (cui_rect){ 0.0f, 0.0f, 1.0f, 1.0f },
                       CUI_CORNERS(0.0f), CUI_RGB(0xffffff));
    }
}

static void draw_procedural_art(cui_ctx *ui, wp_art_id_t art, cui_rect r, const wp_ui_palette_t *pal) {
    float dpi = cui_dpi_scale(ui);
    if (dpi < 0.5f) dpi = 1.0f;
    int px_w = (int)floorf(r.w * dpi + 0.5f);
    int px_h = (int)floorf(r.h * dpi + 0.5f);
    cui_texture tex = art_cache_get(ui, WP_ART_KIND_ART, (uint8_t)art,
                                    px_w, px_h, art_pal_key(pal),
                                    240.0f, 132.0f, pal, CUI_TRANSPARENT);
    if (tex) {
        cui_draw_image(ui, tex, r, (cui_rect){ 0.0f, 0.0f, 1.0f, 1.0f },
                       CUI_CORNERS(0.0f), CUI_RGB(0xffffff));
    }
}

void wp_draw_model_art(cui_ctx *ui, wp_art_id_t fallback_art, const char *asset_id,
                       cui_rect r, const wp_ui_palette_t *pal) {
    if (!ui || !pal || r.w <= 0.0f || r.h <= 0.0f) return;
    const char *id = resolve_asset_id(fallback_art, asset_id, false);
    if (id) {
        wp_png_entry_t *e = png_cache_get(ui, id);
        if (e && !e->missing && e->tex) {
            cui_rect dst = fit_rect_aspect(r, e->img_w, e->img_h);
                        cui_draw_image(ui, e->tex, dst, (cui_rect){ 0.0f, 0.0f, 1.0f, 1.0f },
                           CUI_CORNERS(0.0f), CUI_RGB(0xffffff));
            return;
        }
    }
    draw_procedural_art(ui, fallback_art, r, pal);
}

bool wp_art_has_anim(wp_art_id_t fallback_art, const char *anim_id) {
    const char *id = resolve_asset_id(fallback_art, anim_id, true);
    if (!id) return false;
    return find_asset_file_utf8("anim", id, "wpa", NULL, NULL);
}

bool wp_draw_model_anim(cui_ctx *ui, wp_art_id_t fallback_art, const char *anim_id,
                        const char *asset_id, double time_sec, cui_rect r,
                        const wp_ui_palette_t *pal) {
    if (!ui || !pal || r.w <= 0.0f || r.h <= 0.0f) return false;
    const char *id = resolve_asset_id(fallback_art, anim_id, true);
    if (id) {
        wp_anim_slot_t *s = anim_cache_get(ui, id);
        if (s && !s->missing && s->frame_count > 0 && s->fps > 0) {
            int frame = ((int)floor(time_sec * (double)s->fps)) % (int)s->frame_count;
            if (frame < 0) frame += (int)s->frame_count;
            if (anim_slot_load_frame(s, frame) && s->tex) {
                cui_rect dst = fit_rect_aspect(r, (int)s->width, (int)s->height);
                                cui_draw_image(ui, s->tex, dst, (cui_rect){ 0.0f, 0.0f, 1.0f, 1.0f },
                               CUI_CORNERS(0.0f), CUI_RGB(0xffffff));
                return true;
            }
        }
    }
    wp_draw_model_art(ui, fallback_art, asset_id, r, pal);
    return false;
}

void wp_draw_art(cui_ctx *ui, wp_art_id_t art, cui_rect r, const wp_ui_palette_t *pal) {
    wp_draw_model_art(ui, art, NULL, r, pal);
}

/* ---- Spinner, Battery Ring, Weight Meter ---- */

void wp_draw_spinner(cui_ctx *ui, cui_rect r, cui_color col, double time_sec) {
    if (!ui || r.w <= 0.0f) return;
    float cx = r.x + r.w * 0.5f;
    float cy = r.y + r.h * 0.5f;
    float rad = (r.w < r.h ? r.w : r.h) * 0.375f;
    float thick = rad * 0.32f;
    if (thick < 1.5f) thick = 1.5f;
    cui_vec2 c = { cx, cy };
    cui_draw_arc(ui, c, rad, 0.0f, 2.0f * WP_ART_PI, thick, cui_alpha(col, 0.22f));
    float a0 = (float)fmod(time_sec * 2.0 * WP_ART_PI / 0.8, 2.0 * WP_ART_PI);
    cui_draw_arc(ui, c, rad, a0, a0 + 1.85f, thick, col);
}

void wp_draw_battery_ring(cui_ctx *ui, cui_rect r, int pct, bool charging,
                          wp_glyph_id_t glyph, bool compact, const wp_ui_palette_t *pal) {
    if (!ui || !pal) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    float size = r.w < r.h ? r.w : r.h;
    cui_vec2 c = { r.x + r.w * 0.5f, r.y + r.h * 0.5f };
    float scale = size / 52.0f;
    float rad = 23.0f * scale;
    float thick = 4.0f * scale;

    cui_color arc_col = charging ? pal->success
                      : pct < 10 ? pal->danger
                      : pct < 30 ? pal->warning
                      : pal->success;

    cui_draw_arc(ui, c, rad, 0.0f, 2.0f * WP_ART_PI, poly_sw(ui, thick), pal->ring_track);
    if (pct > 0) {
        float a0 = -WP_ART_PI * 0.5f;
        float span = 2.0f * WP_ART_PI * ((float)pct / 100.0f);
        float a1 = a0 + span;
        cui_draw_arc(ui, c, rad, a0, a1, poly_sw(ui, thick), arc_col);
        if (pct < 100) {
            float cr = thick * 0.5f;
            cui_draw_circle(ui, (cui_vec2){ c.x + cosf(a0) * rad, c.y + sinf(a0) * rad }, cr, arc_col);
            cui_draw_circle(ui, (cui_vec2){ c.x + cosf(a1) * rad, c.y + sinf(a1) * rad }, cr, arc_col);
        }
    }

    float gsz = compact ? 18.0f : 22.0f;
    cui_rect gr = { c.x - gsz * 0.5f, c.y - gsz * 0.5f, gsz, gsz };
    wp_draw_glyph(ui, glyph, gr, pal->text_secondary);

    if (charging) {
        float bsz = compact ? 16.0f : 20.0f;
        float bx = r.x + r.w - bsz + 2.0f;
        float by = r.y + r.h - bsz + 2.0f;
        cui_draw_circle(ui, (cui_vec2){ bx + bsz * 0.5f, by + bsz * 0.5f }, bsz * 0.5f,
                        compact ? pal->surface_flyout : pal->surface_card);
        float isz = compact ? 10.0f : 12.0f;
        cui_rect ir = { bx + (bsz - isz) * 0.5f, by + (bsz - isz) * 0.5f, isz, isz };
        wp_draw_icon(ui, WP_ICO_BOLT, ir, pal->success_text);
    }
}

void wp_draw_weight_meter(cui_ctx *ui, cui_rect r, const char *weight, const wp_ui_palette_t *pal) {
    if (!ui || !pal) return;
    int filled = 1;
    if (weight) {
        if (strcmp(weight, "medium") == 0) filled = 2;
        else if (strcmp(weight, "heavy") == 0) filled = 3;
        else if (strcmp(weight, "veryHeavy") == 0) filled = 4;
    }
    const float bar_w = 3.0f;
    const float gap = 2.0f;
    for (int i = 0; i < 4; i++) {
        float h = 4.0f + (float)i * 2.5f;
        cui_rect br = { r.x + (float)i * (bar_w + gap), r.y + r.h - h, bar_w, h };
        cui_color col = (i < filled) ? pal->text_secondary : pal->fill_control_hover;
        if (i < filled && filled == 4) col = pal->danger;
        else if (i < filled && filled == 3) col = pal->warning;
        cui_draw_rect(ui, br, CUI_CORNERS(1.0f), col);
    }
}

/* ---- Keycaps ---- */

bool wp_keycap_is_punctuation(int vk) {
    return (vk >= 0xBA && vk <= 0xC0) || (vk >= 0xDB && vk <= 0xDF) || vk == 0xE2;
}

static void set_plain_cap(wp_keycap_t *c, const char *text) {
    strncpy_s(c->label, sizeof(c->label), text, _TRUNCATE);
    strncpy_s(c->text, sizeof(c->text), text, _TRUNCATE);
    c->icon = WP_ICO_NONE;
}

int wp_keycap_mods(int mods, wp_keycap_t out[4]) {
    int n = 0;
    if (mods & WP_MOD_WIN) {
        strncpy_s(out[n].label, sizeof(out[n].label), "Windows", _TRUNCATE);
        out[n].text[0] = '\0';
        out[n].icon = WP_ICO_WIN;
        n++;
    }
    if (mods & WP_MOD_CTRL) {
        set_plain_cap(&out[n++], "Ctrl");
    }
    if (mods & WP_MOD_ALT) {
        set_plain_cap(&out[n++], "Alt");
    }
    if (mods & WP_MOD_SHIFT) {
        strncpy_s(out[n].label, sizeof(out[n].label), "Shift", _TRUNCATE);
        strncpy_s(out[n].text, sizeof(out[n].text), "Shift", _TRUNCATE);
        out[n].icon = WP_ICO_SHIFT;
        n++;
    }
    return n;
}

bool wp_keycap_vk(int vk, uint32_t mapped_char, wp_keycap_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if ((vk >= 0x30 && vk <= 0x39) || (vk >= 0x41 && vk <= 0x5A)) {
        char buf[2] = { (char)vk, '\0' };
        set_plain_cap(out, buf);
        return true;
    }
    if (vk >= 0x60 && vk <= 0x69) {
        snprintf(out->label, sizeof(out->label), "Num %d", vk - 0x60);
        strncpy_s(out->text, sizeof(out->text), out->label, _TRUNCATE);
        return true;
    }
    switch (vk) {
    case 0x6A: set_plain_cap(out, "Num *"); return true;
    case 0x6B: set_plain_cap(out, "Num +"); return true;
    case 0x6D: set_plain_cap(out, "Num -"); return true;
    case 0x6E: set_plain_cap(out, "Num ."); return true;
    case 0x6F: set_plain_cap(out, "Num /"); return true;
    case 0x08:
        strncpy_s(out->label, sizeof(out->label), "Backspace", _TRUNCATE);
        out->icon = WP_ICO_BACKSPACE;
        return true;
    case 0x09: set_plain_cap(out, "Tab"); return true;
    case 0x0D:
        strncpy_s(out->label, sizeof(out->label), "Enter", _TRUNCATE);
        out->icon = WP_ICO_ENTER;
        return true;
    case 0x13: set_plain_cap(out, "Pause"); return true;
    case 0x20: set_plain_cap(out, "Space"); return true;
    case 0x21: set_plain_cap(out, "PgUp"); return true;
    case 0x22: set_plain_cap(out, "PgDn"); return true;
    case 0x23: set_plain_cap(out, "End"); return true;
    case 0x24: set_plain_cap(out, "Home"); return true;
    case 0x25:
        strncpy_s(out->label, sizeof(out->label), "Left arrow", _TRUNCATE);
        out->icon = WP_ICO_ARROW_LEFT;
        return true;
    case 0x26:
        strncpy_s(out->label, sizeof(out->label), "Up arrow", _TRUNCATE);
        out->icon = WP_ICO_ARROW_UP;
        return true;
    case 0x27:
        strncpy_s(out->label, sizeof(out->label), "Right arrow", _TRUNCATE);
        out->icon = WP_ICO_ARROW_RIGHT;
        return true;
    case 0x28:
        strncpy_s(out->label, sizeof(out->label), "Down arrow", _TRUNCATE);
        out->icon = WP_ICO_ARROW_DOWN;
        return true;
    case 0x2D: set_plain_cap(out, "Ins"); return true;
    case 0x2E: set_plain_cap(out, "Del"); return true;
    default: break;
    }
    if (vk >= 0x70 && vk <= 0x87) {
        snprintf(out->label, sizeof(out->label), "F%d", vk - 0x6F);
        strncpy_s(out->text, sizeof(out->text), out->label, _TRUNCATE);
        return true;
    }
    if (wp_keycap_is_punctuation(vk)) {
        if (mapped_char >= 0x21 && mapped_char <= 0x7E) {
            char ch = (char)mapped_char;
            if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
            char buf[2] = { ch, '\0' };
            set_plain_cap(out, buf);
        } else {
            set_plain_cap(out, "?");
        }
        return true;
    }
    return false;
}

void wp_keycap_format_shortcut(int vk, int mods, uint32_t mapped_char, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    wp_keycap_t mc[4];
    int n = wp_keycap_mods(mods, mc);
    wp_keycap_t kc;
    bool has_k = wp_keycap_vk(vk, mapped_char, &kc);
    size_t pos = 0;
    for (int i = 0; i < n && pos < cap; i++) {
        int w = snprintf(out + pos, cap - pos, "%s%s", pos > 0 ? " + " : "", mc[i].label);
        if (w > 0) pos += (size_t)w;
    }
    if (has_k && pos < cap) {
        (void)snprintf(out + pos, cap - pos, "%s%s", pos > 0 ? " + " : "", kc.label);
    }
}
