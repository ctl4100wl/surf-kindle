#include "display.h"
#include "font8x8.h"

#ifndef SURF_HEADLESS
#include <fbink.h>
#endif

#include <stdlib.h>
#include <string.h>

struct surf_display {
    int fbfd;
    int width;
    int height;
    uint8_t *curr;      /* Active software compositor (Y8, 0=black..255=white) */
    uint8_t *prev;      /* Last presented framebuffer for dirty-rect diffing */
    uint8_t *scratch;   /* Scratch buffer for packed dirty-rect blit to FBInk */
    int partial_count;
#ifndef SURF_HEADLESS
    FBInkConfig fb_cfg;
#endif
};

surf_display_t *surf_disp_open(void) {
    surf_display_t *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->fbfd = -1;

#ifndef SURF_HEADLESS
    d->fbfd = fbink_open();
    if (d->fbfd < 0) {
        free(d);
        return NULL;
    }
    memset(&d->fb_cfg, 0, sizeof(d->fb_cfg));
    d->fb_cfg.is_quiet = true;
    d->fb_cfg.ignore_alpha = true;
    d->fb_cfg.wfm_mode = WFM_GC16;
    d->fb_cfg.dithering_mode = HWD_PASSTHROUGH;

    if (fbink_init(d->fbfd, &d->fb_cfg) != EXIT_SUCCESS) {
        fbink_close(d->fbfd);
        free(d);
        return NULL;
    }

    FBInkState state;
    memset(&state, 0, sizeof(state));
    fbink_get_state(&d->fb_cfg, &state);
    d->width = (int)state.view_width;
    d->height = (int)state.view_height;
#else
    /* Kindle Paperwhite 5 (11th Gen) native resolution */
    d->width = 1236;
    d->height = 1648;
#endif

    if (d->width <= 0 || d->height <= 0) {
        d->width = 1236;
        d->height = 1648;
    }

    size_t sz = (size_t)d->width * (size_t)d->height;
    d->curr = malloc(sz);
    d->prev = malloc(sz);
    d->scratch = malloc(sz);
    if (!d->curr || !d->prev || !d->scratch) {
        surf_disp_close(d);
        return NULL;
    }

    memset(d->curr, 0xFF, sz);
    memset(d->prev, 0x00, sz); /* Force initial full draw */
    return d;
}

void surf_disp_close(surf_display_t *disp) {
    if (!disp) return;
#ifndef SURF_HEADLESS
    if (disp->fbfd >= 0) {
        fbink_close(disp->fbfd);
    }
#endif
    free(disp->curr);
    free(disp->prev);
    free(disp->scratch);
    free(disp);
}

int surf_disp_width(const surf_display_t *disp) { return disp ? disp->width : 0; }
int surf_disp_height(const surf_display_t *disp) { return disp ? disp->height : 0; }
uint8_t *surf_disp_canvas(surf_display_t *disp) { return disp ? disp->curr : NULL; }

void surf_disp_clear(surf_display_t *disp, uint8_t gray) {
    if (!disp || !disp->curr) return;
    memset(disp->curr, gray, (size_t)disp->width * (size_t)disp->height);
}

static inline void put_px(surf_display_t *d, int x, int y, uint8_t g) {
    if (x >= 0 && x < d->width && y >= 0 && y < d->height) {
        d->curr[(size_t)y * (size_t)d->width + (size_t)x] = g;
    }
}

void surf_disp_fill_rect(surf_display_t *disp, int x, int y, int w, int h, uint8_t gray) {
    if (!disp || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > disp->width ? disp->width : x + w;
    int y1 = y + h > disp->height ? disp->height : y + h;
    if (x0 >= x1 || y0 >= y1) return;
    size_t row_w = (size_t)(x1 - x0);
    for (int row = y0; row < y1; row++) {
        memset(disp->curr + (size_t)row * (size_t)disp->width + (size_t)x0, gray, row_w);
    }
}

void surf_disp_hline(surf_display_t *disp, int x, int y, int w, uint8_t gray) {
    surf_disp_fill_rect(disp, x, y, w, 1, gray);
}

void surf_disp_vline(surf_display_t *disp, int x, int y, int h, uint8_t gray) {
    surf_disp_fill_rect(disp, x, y, 1, h, gray);
}

void surf_disp_stroke_rect(surf_display_t *disp, int x, int y, int w, int h, int t, uint8_t gray) {
    if (t <= 0) return;
    surf_disp_fill_rect(disp, x, y, w, t, gray);
    surf_disp_fill_rect(disp, x, y + h - t, w, t, gray);
    surf_disp_fill_rect(disp, x, y, t, h, gray);
    surf_disp_fill_rect(disp, x + w - t, y, t, h, gray);
}

void surf_disp_fill_circle(surf_display_t *disp, int cx, int cy, int r, uint8_t gray) {
    if (!disp || r <= 0) return;
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        int yy = cy + dy;
        if (yy < 0 || yy >= disp->height) continue;
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r2) {
                put_px(disp, cx + dx, yy, gray);
            }
        }
    }
}

void surf_disp_fill_round_rect(surf_display_t *disp, int x, int y, int w, int h, int r, uint8_t gray) {
    if (!disp || w <= 0 || h <= 0) return;
    if (r <= 0) {
        surf_disp_fill_rect(disp, x, y, w, h, gray);
        return;
    }
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;

    /* Center bands */
    surf_disp_fill_rect(disp, x, y + r, w, h - 2 * r, gray);
    surf_disp_fill_rect(disp, x + r, y, w - 2 * r, r, gray);
    surf_disp_fill_rect(disp, x + r, y + h - r, w - 2 * r, r, gray);

    /* 4 rounded corners */
    int r2 = r * r;
    for (int dy = 0; dy < r; dy++) {
        for (int dx = 0; dx < r; dx++) {
            int ox = r - dx;
            int oy = r - dy;
            if (ox * ox + oy * oy <= r2) {
                put_px(disp, x + dx, y + dy, gray);
                put_px(disp, x + w - 1 - dx, y + dy, gray);
                put_px(disp, x + dx, y + h - 1 - dy, gray);
                put_px(disp, x + w - 1 - dx, y + h - 1 - dy, gray);
            }
        }
    }
}

void surf_disp_stroke_round_rect(surf_display_t *disp, int x, int y, int w, int h,
                                 int r, int t, uint8_t gray) {
    if (!disp || w <= 0 || h <= 0 || t <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;

    surf_disp_fill_rect(disp, x + r, y, w - 2 * r, t, gray);
    surf_disp_fill_rect(disp, x + r, y + h - t, w - 2 * r, t, gray);
    surf_disp_fill_rect(disp, x, y + r, t, h - 2 * r, gray);
    surf_disp_fill_rect(disp, x + w - t, y + r, t, h - 2 * r, gray);

    int outer2 = r * r;
    int inner = r > t ? (r - t) : 0;
    int inner2 = inner * inner;
    for (int dy = 0; dy < r; dy++) {
        for (int dx = 0; dx < r; dx++) {
            int ox = r - dx;
            int oy = r - dy;
            int d2 = ox * ox + oy * oy;
            if (d2 <= outer2 && d2 >= inner2) {
                put_px(disp, x + dx, y + dy, gray);
                put_px(disp, x + w - 1 - dx, y + dy, gray);
                put_px(disp, x + dx, y + h - 1 - dy, gray);
                put_px(disp, x + w - 1 - dx, y + h - 1 - dy, gray);
            }
        }
    }
}

int surf_disp_measure_text(const char *text, int scale) {
    if (!text || scale <= 0) return 0;
    return (int)strlen(text) * 8 * scale;
}

void surf_disp_draw_text(surf_display_t *disp, int x, int y, const char *text,
                         int scale, uint8_t fg_gray, int max_width) {
    if (!disp || !text || scale <= 0) return;
    int adv = 8 * scale;
    int cur_x = x;
    int limit_x = (max_width > 0) ? (x + max_width) : disp->width;

    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (cur_x + adv > limit_x) break;
        unsigned char ch = *p;
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t *glyph = SURF_FONT8X8[ch - 32];
        for (int row = 0; row < 8; row++) {
            uint8_t bits = glyph[row];
            if (!bits) continue;
            for (int col = 0; col < 8; col++) {
                if (bits & (1u << col)) {
                    surf_disp_fill_rect(disp, cur_x + col * scale, y + row * scale,
                                        scale, scale, fg_gray);
                }
            }
        }
        cur_x += adv;
    }
}

void surf_disp_blit_y8(surf_display_t *disp,
                       const uint8_t *src, int src_w, int src_h,
                       int dst_x, int dst_y, int dst_w, int dst_h) {
    if (!disp || !src || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return;

    /* Fast path 1: exact 1:1 copy (Crisp 300 PPI Native Mode) */
    if (src_w == dst_w && src_h == dst_h &&
        dst_x >= 0 && dst_y >= 0 &&
        dst_x + dst_w <= disp->width && dst_y + dst_h <= disp->height) {
        for (int r = 0; r < dst_h; r++) {
            memcpy(disp->curr + (size_t)(dst_y + r) * (size_t)disp->width + (size_t)dst_x,
                   src + (size_t)r * (size_t)src_w,
                   (size_t)dst_w);
        }
        return;
    }

    /* Fast path 2: exact 2x integer upscale (Fast Mode: 618x760 -> 1236x1520) */
    if (src_w * 2 == dst_w && src_h * 2 == dst_h &&
        dst_x >= 0 && dst_y >= 0 &&
        dst_x + dst_w <= disp->width && dst_y + dst_h <= disp->height) {
        for (int sy = 0; sy < src_h; sy++) {
            const uint8_t *srow = src + (size_t)sy * (size_t)src_w;
            uint8_t *drow0 = disp->curr + (size_t)(dst_y + sy * 2) * (size_t)disp->width + (size_t)dst_x;
            uint8_t *drow1 = drow0 + disp->width;
            for (int sx = 0; sx < src_w; sx++) {
                uint8_t v = srow[sx];
                drow0[sx * 2]     = v;
                drow0[sx * 2 + 1] = v;
            }
            memcpy(drow1, drow0, (size_t)dst_w);
        }
        return;
    }

    /* General fixed-point nearest-neighbor scaling */
    uint32_t x_step = (uint32_t)(((uint64_t)src_w << 16) / (uint32_t)dst_w);
    uint32_t y_step = (uint32_t)(((uint64_t)src_h << 16) / (uint32_t)dst_h);
    uint32_t sy_fp = 0;

    for (int dy = 0; dy < dst_h; dy++) {
        int yy = dst_y + dy;
        if (yy >= 0 && yy < disp->height) {
            int sy = (int)(sy_fp >> 16);
            if (sy >= src_h) sy = src_h - 1;
            const uint8_t *srow = src + (size_t)sy * (size_t)src_w;
            uint8_t *drow = disp->curr + (size_t)yy * (size_t)disp->width;
            uint32_t sx_fp = 0;
            for (int dx = 0; dx < dst_w; dx++) {
                int xx = dst_x + dx;
                if (xx >= 0 && xx < disp->width) {
                    int sx = (int)(sx_fp >> 16);
                    drow[xx] = srow[sx < src_w ? sx : src_w - 1];
                }
                sx_fp += x_step;
            }
        }
        sy_fp += y_step;
    }
}

bool surf_disp_commit(surf_display_t *disp, surf_refresh_kind_t kind) {
    return disp ? surf_disp_commit_clipped(disp, kind, disp->height) : false;
}

bool surf_disp_commit_clipped(surf_display_t *disp, surf_refresh_kind_t kind, int max_y_limit) {
    if (!disp || !disp->curr || !disp->prev) return false;

    const int w = disp->width;
    const int h = (max_y_limit > 0 && max_y_limit < disp->height) ? max_y_limit : disp->height;
    int min_x = w, min_y = h, max_x = -1, max_y = -1;

    /* Fast row-level memcmp + byte-level bounds scan */
    for (int y = 0; y < h; y++) {
        const uint8_t *c = disp->curr + (size_t)y * (size_t)w;
        const uint8_t *p = disp->prev + (size_t)y * (size_t)w;
        if (memcmp(c, p, (size_t)w) == 0) continue;

        if (y < min_y) min_y = y;
        if (y > max_y) max_y = y;

        int lx = 0;
        while (lx < w && c[lx] == p[lx]) lx++;
        int rx = w - 1;
        while (rx > lx && c[rx] == p[rx]) rx--;

        if (lx < min_x) min_x = lx;
        if (rx > max_x) max_x = rx;
    }

    if (max_x < min_x || max_y < min_y) {
        return false; /* Nothing changed — skip EPDC refresh completely! */
    }

    /* Align dirty rect to 4-pixel boundaries for EPDC efficiency */
    min_x &= ~3;
    max_x = ((max_x + 4) & ~3) - 1;
    if (max_x >= w) max_x = w - 1;

    int dw = max_x - min_x + 1;
    int dh = max_y - min_y + 1;

    /* 4x4 Bayer ordered dithering threshold matrix (0..255) for crisp halftone WFM_A2 video */
    static const uint8_t BAYER4[4][4] = {
        {  8, 136,  40, 168 },
        { 200,  72, 232, 104 },
        {  56, 184,  24, 152 },
        { 248, 120, 216,  88 }
    };

    /* Pack dirty rect into scratch & update prev */
    if (kind == SURF_REFRESH_FAST_DITHER) {
        for (int r = 0; r < dh; r++) {
            int sy = min_y + r;
            const uint8_t *src = disp->curr + (size_t)sy * (size_t)w + (size_t)min_x;
            uint8_t *dst_prev  = disp->prev + (size_t)sy * (size_t)w + (size_t)min_x;
            uint8_t *dst_pack  = disp->scratch + (size_t)r * (size_t)dw;
            const uint8_t *brow = BAYER4[sy & 3];
            memcpy(dst_prev, src, (size_t)dw);
            for (int c = 0; c < dw; c++) {
                dst_pack[c] = (src[c] > brow[(min_x + c) & 3]) ? 0xFF : 0x00;
            }
        }
    } else {
        for (int r = 0; r < dh; r++) {
            const uint8_t *src = disp->curr + (size_t)(min_y + r) * (size_t)w + (size_t)min_x;
            uint8_t *dst_prev  = disp->prev + (size_t)(min_y + r) * (size_t)w + (size_t)min_x;
            uint8_t *dst_pack  = disp->scratch + (size_t)r * (size_t)dw;
            memcpy(dst_prev, src, (size_t)dw);
            memcpy(dst_pack, src, (size_t)dw);
        }
    }

#ifndef SURF_HEADLESS
    FBInkConfig cfg = disp->fb_cfg;
    if (kind == SURF_REFRESH_FAST || kind == SURF_REFRESH_FAST_DITHER) {
        cfg.wfm_mode = WFM_A2;
        cfg.is_flashing = false;
    } else if (kind == SURF_REFRESH_REAGL) {
        /* Lab126 Regal EPDC algorithm: 16-level crispness with minimal ghosting & NO black flash */
        cfg.wfm_mode = WFM_REAGL;
        cfg.is_flashing = false;
    } else if (kind == SURF_REFRESH_FULL) {
        cfg.wfm_mode = WFM_GC16;
        cfg.is_flashing = true;
    } else {
        cfg.wfm_mode = WFM_GC16;
        cfg.is_flashing = false;
    }
    fbink_print_raw_data(disp->fbfd, disp->scratch, dw, dh,
                         (size_t)dw * (size_t)dh,
                         (short int)min_x, (short int)min_y, &cfg);
#else
    (void)kind;
#endif
    return true;
}

void surf_disp_invalidate_rect(surf_display_t *disp, int x, int y, int w, int h) {
    if (!disp || !disp->prev || !disp->curr || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w > disp->width) ? disp->width : (x + w);
    int y1 = (y + h > disp->height) ? disp->height : (y + h);
    if (x0 >= x1 || y0 >= y1) return;
    for (int r = y0; r < y1; r++) {
        size_t off = (size_t)r * (size_t)disp->width + (size_t)x0;
        /* Flip first & last byte of each row in prev so memcmp detects full rect cleanly */
        disp->prev[off] = (uint8_t)(disp->curr[off] ^ 0xFF);
        disp->prev[off + (size_t)(x1 - x0 - 1)] = (uint8_t)(disp->curr[off + (size_t)(x1 - x0 - 1)] ^ 0xFF);
    }
}

void surf_disp_full_refresh(surf_display_t *disp) {
    if (!disp) return;
    /* Invalidate prev so entire screen is pushed with flashing GC16 */
    memset(disp->prev, 0x7F, (size_t)disp->width * (size_t)disp->height);
    disp->prev[0] = (uint8_t)(disp->curr[0] ^ 0xFF);
    surf_disp_commit(disp, SURF_REFRESH_FULL);
}
