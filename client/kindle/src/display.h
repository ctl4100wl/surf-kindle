#ifndef SURF_KINDLE_DISPLAY_H
#define SURF_KINDLE_DISPLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum surf_refresh_kind {
    SURF_REFRESH_FAST        = 0,  /* WFM_A2: rapid, non-flashing (scrolling, video) */
    SURF_REFRESH_FAST_DITHER = 1,  /* WFM_A2 + Bayer 4x4 halftone dithering (YouTube/video) */
    SURF_REFRESH_QUALITY     = 2,  /* WFM_GC16 partial: crisp 16-level grayscale */
    SURF_REFRESH_REAGL       = 3,  /* Lab126 Regal (WFM_REAGL): 16-level crispness without black flash */
    SURF_REFRESH_FULL        = 4   /* WFM_GC16 flashing: full de-ghosting sweep */
} surf_refresh_kind_t;

typedef struct surf_display surf_display_t;

surf_display_t *surf_disp_open(void);
void surf_disp_close(surf_display_t *disp);

int surf_disp_width(const surf_display_t *disp);
int surf_disp_height(const surf_display_t *disp);
uint8_t *surf_disp_canvas(surf_display_t *disp);

/* 2D Grayscale (0=Black .. 255=White) drawing primitives */
void surf_disp_clear(surf_display_t *disp, uint8_t gray);
void surf_disp_fill_rect(surf_display_t *disp, int x, int y, int w, int h, uint8_t gray);
void surf_disp_stroke_rect(surf_display_t *disp, int x, int y, int w, int h, int thickness, uint8_t gray);
void surf_disp_fill_round_rect(surf_display_t *disp, int x, int y, int w, int h, int r, uint8_t gray);
void surf_disp_stroke_round_rect(surf_display_t *disp, int x, int y, int w, int h, int r, int thickness, uint8_t gray);
void surf_disp_fill_circle(surf_display_t *disp, int cx, int cy, int r, uint8_t gray);
void surf_disp_hline(surf_display_t *disp, int x, int y, int w, uint8_t gray);
void surf_disp_vline(surf_display_t *disp, int x, int y, int h, uint8_t gray);

/* Crisp built-in 8x16 scaled bitmap text renderer (zero external font dependency) */
void surf_disp_draw_text(surf_display_t *disp, int x, int y, const char *text,
                         int scale, uint8_t fg_gray, int max_width);
int surf_disp_measure_text(const char *text, int scale);

/* Blit decoded Y8 video frame into target rect (fast 1:1 or 2x integer upscale or nearest) */
void surf_disp_blit_y8(surf_display_t *disp,
                       const uint8_t *src, int src_w, int src_h,
                       int dst_x, int dst_y, int dst_w, int dst_h);

/*
 * Smart E-Ink Commit:
 * Compares curr_fb vs prev_fb using row-level memcmp to find the exact dirty rect.
 * Pushes only the dirty region to FBInk with the requested waveform mode.
 * Returns true if any pixels changed and an EPDC refresh was issued.
 *
 * surf_disp_commit_clipped() restricts scanning/flushing to rows y < max_y so
 * an X11 overlay (such as svkbd docked at the bottom) is never overwritten.
 */
bool surf_disp_commit(surf_display_t *disp, surf_refresh_kind_t kind);
bool surf_disp_commit_clipped(surf_display_t *disp, surf_refresh_kind_t kind, int max_y);

/* Invalidate prev buffer in a rect so the next commit refreshes it (e.g. A2 -> GC16 settle). */
void surf_disp_invalidate_rect(surf_display_t *disp, int x, int y, int w, int h);

/* Force a full-screen flashing GC16 de-ghost refresh immediately. */
void surf_disp_full_refresh(surf_display_t *disp);

#endif
