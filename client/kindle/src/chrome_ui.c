#include "chrome_ui.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool pt_in(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

static void copy_sv(char *dst, size_t cap, surf_string_view_t sv) {
    if (!dst || cap == 0) return;
    if (!sv.data || sv.length == 0) {
        dst[0] = '\0';
        return;
    }
    size_t n = sv.length < (cap - 1) ? sv.length : (cap - 1);
    memcpy(dst, sv.data, n);
    dst[n] = '\0';
}

void chrome_ui_init(chrome_ui_state_t *ui, int screen_w, int screen_h,
                    const surf_kindle_config_t *cfg) {
    memset(ui, 0, sizeof(*ui));
    ui->screen_w = screen_w;
    ui->screen_h = screen_h;
    snprintf(ui->pair_host_buf, sizeof(ui->pair_host_buf), "%s", cfg->host);
    snprintf(ui->pair_port_buf, sizeof(ui->pair_port_buf), "%u", (unsigned)cfg->port);
    ui->pairing_open = !cfg->paired;
    ui->kb_target = ui->pairing_open ? KB_TARGET_PAIR_HOST : KB_TARGET_NONE;
    ui->dirty = true;
    ui->needs_full_refresh = true;
}

void chrome_ui_sync_snapshot(chrome_ui_state_t *ui, const surf_snapshot_t *snap) {
    if (!ui || !snap) return;
    copy_sv(ui->current_url, sizeof(ui->current_url), snap->current_url);
    copy_sv(ui->current_title, sizeof(ui->current_title), snap->active_title);
    ui->is_https = (strncmp(ui->current_url, "https://", 8) == 0);
    ui->loading = snap->loading != 0;
    ui->can_go_back = snap->can_go_back != 0;
    ui->can_go_forward = snap->can_go_forward != 0;
    ui->starred = snap->starred != 0;

    ui->tab_count = (int)(snap->tab_count < 32 ? snap->tab_count : 32);
    for (int i = 0; i < ui->tab_count; i++) {
        ui->tabs[i].id = (int32_t)snap->tabs[i].id;
        copy_sv(ui->tabs[i].title, sizeof(ui->tabs[i].title), snap->tabs[i].title);
        copy_sv(ui->tabs[i].url, sizeof(ui->tabs[i].url), snap->tabs[i].url);
        ui->tabs[i].active = snap->tabs[i].active != 0;
    }
    ui->dirty = true;
}

void chrome_ui_viewport_rect(const chrome_ui_state_t *ui,
                             int *x, int *y, int *w, int *h) {
    *x = 0;
    *y = CHROME_BAR_HEIGHT;
    *w = ui->screen_w;
    *h = ui->screen_h - CHROME_BAR_HEIGHT;
    if (ui->kb_target == KB_TARGET_PAGE) {
        *h -= (CHROME_KB_HEIGHT + CHROME_KB_STRIP_H);
    }
}

/* --- Drawing helpers for crisp Android Chrome vector icons --- */

static void draw_home_icon(surf_display_t *d, int cx, int cy) {
    /* Roof triangle */
    for (int i = 0; i < 22; i++) {
        surf_disp_hline(d, cx - i, cy - 22 + i, i * 2 + 1, 0x18);
    }
    /* Hollow roof interior */
    for (int i = 0; i < 16; i++) {
        surf_disp_hline(d, cx - i, cy - 16 + i, i * 2 + 1, 0xFF);
    }
    /* House walls + door */
    surf_disp_stroke_rect(d, cx - 16, cy - 1, 32, 23, 4, 0x18);
    surf_disp_fill_rect(d, cx - 5, cy + 8, 10, 14, 0x18);
}

static void draw_lock_icon(surf_display_t *d, int x, int y, bool secure) {
    if (secure) {
        surf_disp_stroke_round_rect(d, x + 5, y, 16, 16, 8, 3, 0x20);
        surf_disp_fill_round_rect(d, x, y + 11, 26, 20, 4, 0x20);
        surf_disp_fill_circle(d, x + 13, y + 20, 3, 0xEC);
    } else {
        surf_disp_stroke_round_rect(d, x, y + 4, 24, 24, 12, 3, 0x40);
        surf_disp_draw_text(d, x + 8, y + 8, "i", 2, 0x40, 16);
    }
}

static void draw_toolbar(const chrome_ui_state_t *ui, surf_display_t *d) {
    int w = ui->screen_w;
    surf_disp_fill_rect(d, 0, 0, w, CHROME_BAR_HEIGHT, 0xFF);
    surf_disp_fill_rect(d, 0, CHROME_BAR_HEIGHT - 2, w, 2, 0xB8);

    /* Loading progress bar (Android Chrome blue -> dark e-ink bar) */
    if (ui->loading) {
        surf_disp_fill_rect(d, 0, CHROME_BAR_HEIGHT - 7, w / 2, 7, 0x20);
    }

    /* Home button (left) */
    draw_home_icon(d, 58, 60);

    /* Omnibox Pill */
    int pill_x = 112, pill_y = 20, pill_w = w - 360, pill_h = 84;
    bool editing = (ui->kb_target == KB_TARGET_OMNIBOX);
    surf_disp_fill_round_rect(d, pill_x, pill_y, pill_w, pill_h, 42, editing ? 0xFF : 0xEA);
    surf_disp_stroke_round_rect(d, pill_x, pill_y, pill_w, pill_h, 42, editing ? 4 : 2,
                                editing ? 0x10 : 0x90);

    draw_lock_icon(d, pill_x + 24, pill_y + 26, ui->is_https);

    const char *bar_text = editing ? ui->omnibox_buf
        : (ui->current_url[0] ? ui->current_url
        : (ui->connected ? "Search or type URL" : "Tap to pair or enter URL"));

    char disp_url[128];
    snprintf(disp_url, sizeof(disp_url), "%s%s", bar_text, editing ? "_" : "");
    surf_disp_draw_text(d, pill_x + 64, pill_y + 30, disp_url, 3,
                        editing ? 0x00 : 0x20, pill_w - 120);

    if (editing && ui->omnibox_buf[0]) {
        /* Clear [X] button inside omnibox */
        surf_disp_fill_circle(d, pill_x + pill_w - 42, pill_y + 42, 22, 0xD0);
        surf_disp_draw_text(d, pill_x + pill_w - 50, pill_y + 34, "X", 2, 0x10, 24);
    }

    /* Tab Switcher Rounded Square [N] */
    int tab_x = w - 216, tab_y = 34;
    surf_disp_stroke_round_rect(d, tab_x, tab_y, 56, 56, 12, 5, 0x18);
    char tnum[8];
    int tc = ui->tab_count > 0 ? ui->tab_count : 1;
    if (tc > 99) snprintf(tnum, sizeof(tnum), ":D");
    else snprintf(tnum, sizeof(tnum), "%d", tc);
    int tw = surf_disp_measure_text(tnum, 3);
    surf_disp_draw_text(d, tab_x + (56 - tw) / 2, tab_y + 16, tnum, 3, 0x18, 48);

    /* 3-Dot Overflow Menu (⋮) */
    int dot_x = w - 76;
    surf_disp_fill_circle(d, dot_x, 38, 6, 0x18);
    surf_disp_fill_circle(d, dot_x, 62, 6, 0x18);
    surf_disp_fill_circle(d, dot_x, 86, 6, 0x18);
}

static void draw_overflow_menu(const chrome_ui_state_t *ui, surf_display_t *d,
                               const surf_kindle_config_t *cfg) {
    int mw = 560, mh = 860;
    int mx = ui->screen_w - mw - 16;
    int my = CHROME_BAR_HEIGHT + 8;

    /* Shadow + White Card */
    surf_disp_fill_round_rect(d, mx + 8, my + 8, mw, mh, 20, 0x70);
    surf_disp_fill_round_rect(d, mx, my, mw, mh, 20, 0xFF);
    surf_disp_stroke_round_rect(d, mx, my, mw, mh, 20, 4, 0x10);

    /* Top action icon strip: [<-] [->] [R/X] [*] */
    int row_h = 104;
    int cell_w = mw / 4;
    const char *icons[4] = {
        "<", ">", ui->loading ? "X" : "R", ui->starred ? "*" : "+"
    };
    uint8_t colors[4] = {
        ui->can_go_back ? 0x00 : 0x98,
        ui->can_go_forward ? 0x00 : 0x98,
        0x00,
        0x00
    };
    for (int i = 0; i < 4; i++) {
        int ix = mx + i * cell_w;
        surf_disp_draw_text(d, ix + cell_w / 2 - 12, my + 36, icons[i], 4, colors[i], 40);
        if (i > 0) surf_disp_vline(d, ix, my + 16, row_h - 32, 0xD0);
    }
    surf_disp_fill_rect(d, mx + 12, my + row_h, mw - 24, 2, 0xB0);

    /* Menu items */
    char items[8][64];
    snprintf(items[0], 64, "New Tab");
    snprintf(items[1], 64, "Mobile Sites: %s", cfg->mobile_sites ? "ON" : "OFF");
    snprintf(items[2], 64, "Dark Mode: %s", cfg->dark_mode ? "ON" : "OFF");
    const char *mname = "Fast 2x";
    if (cfg->display_mode == SURF_DISPLAY_CRISP) mname = "Crisp";
    else if (cfg->display_mode == SURF_DISPLAY_YOUTUBE) mname = "YouTube";
    snprintf(items[3], 64, "Refresh: %s >", mname);
    snprintf(items[4], 64, "Stream: %s", cfg->stream_paused ? "Paused" : "Live");
    snprintf(items[5], 64, "Update from PC (Wi-Fi)");
    snprintf(items[6], 64, "Full E-Ink Refresh");
    snprintf(items[7], 64, "Pair / Settings  |  Exit");

    int iy = my + row_h + 12;
    int item_h = 90;
    for (int i = 0; i < 8; i++) {
        if (i == 7) {
            /* Split bottom row: [Pair/Settings] | [Exit] */
            surf_disp_draw_text(d, mx + 28, iy + 30, "Pair / Host", 3, 0x10, 260);
            surf_disp_vline(d, mx + mw / 2 + 30, iy + 12, item_h - 24, 0xB0);
            surf_disp_draw_text(d, mx + mw / 2 + 70, iy + 30, "Exit", 3, 0x00, 180);
        } else {
            surf_disp_draw_text(d, mx + 28, iy + 30, items[i], 3, 0x10, mw - 56);
        }
        if (i < 7) surf_disp_hline(d, mx + 20, iy + item_h - 1, mw - 40, 0xD8);
        iy += item_h;
    }
}

static void draw_tab_switcher(const chrome_ui_state_t *ui, surf_display_t *d) {
    int y0 = CHROME_BAR_HEIGHT;
    int w = ui->screen_w;
    int h = ui->screen_h - y0;
    surf_disp_fill_rect(d, 0, y0, w, h, 0xE8);

    /* Sub-header: [+ New Tab] and [Done] */
    surf_disp_fill_rect(d, 0, y0, w, 96, 0xFF);
    surf_disp_hline(d, 0, y0 + 95, w, 0xA0);

    surf_disp_fill_round_rect(d, 28, y0 + 16, 260, 64, 32, 0x20);
    surf_disp_draw_text(d, 64, y0 + 36, "+ New Tab", 3, 0xFF, 220);

    surf_disp_stroke_round_rect(d, w - 200, y0 + 16, 172, 64, 32, 3, 0x20);
    surf_disp_draw_text(d, w - 160, y0 + 36, "Done", 3, 0x10, 140);

    /* 2-column Android Chrome tab grid */
    int cols = 2;
    int pad = 28;
    int card_w = (w - pad * (cols + 1)) / cols;
    int card_h = 220;
    int start_y = y0 + 124;

    int count = ui->tab_count > 0 ? ui->tab_count : 0;
    if (count == 0) {
        surf_disp_draw_text(d, 40, start_y + 40, "No open tabs yet.", 3, 0x40, w - 80);
        return;
    }

    for (int i = 0; i < count && i < 10; i++) {
        int col = i % cols;
        int row = i / cols;
        int cx = pad + col * (card_w + pad);
        int cy = start_y + row * (card_h + pad);
        bool act = ui->tabs[i].active;

        surf_disp_fill_round_rect(d, cx, cy, card_w, card_h, 20, 0xFF);
        surf_disp_stroke_round_rect(d, cx, cy, card_w, card_h, 20, act ? 6 : 2,
                                    act ? 0x00 : 0x80);

        /* Header bar inside card */
        surf_disp_fill_round_rect(d, cx + 4, cy + 4, card_w - 8, 68, 16, act ? 0x20 : 0xE0);
        const char *title = ui->tabs[i].title[0] ? ui->tabs[i].title : "New Tab";
        surf_disp_draw_text(d, cx + 20, cy + 26, title, 3, act ? 0xFF : 0x10, card_w - 92);

        /* Close [X] button */
        surf_disp_draw_text(d, cx + card_w - 52, cy + 24, "X", 3, act ? 0xFF : 0x10, 36);

        /* URL preview */
        surf_disp_draw_text(d, cx + 20, cy + 100, ui->tabs[i].url, 2, 0x40, card_w - 40);
    }
}

static void draw_pairing_modal(const chrome_ui_state_t *ui, surf_display_t *d,
                               const surf_kindle_config_t *cfg) {
    int y0 = CHROME_BAR_HEIGHT;
    int w = ui->screen_w;
    int avail_h = ui->screen_h - y0 - (ui->kb_target != KB_TARGET_NONE ? (CHROME_KB_HEIGHT + CHROME_KB_STRIP_H) : 0);
    surf_disp_fill_rect(d, 0, y0, w, avail_h, 0xF0);

    int cw = w - 96;
    int cx = 48;
    int cy = y0 + 40;
    int ch = avail_h - 80;
    if (ch > 860) ch = 860;

    surf_disp_fill_round_rect(d, cx, cy, cw, ch, 28, 0xFF);
    surf_disp_stroke_round_rect(d, cx, cy, cw, ch, 28, 4, 0x18);

    surf_disp_draw_text(d, cx + 40, cy + 36, "Surf Host Setup (Kindle PW5)", 4, 0x00, cw - 80);
    surf_disp_hline(d, cx + 32, cy + 92, cw - 64, 0xC0);

    if (ui->pairing_confirm_step) {
        surf_disp_draw_text(d, cx + 40, cy + 128,
            "Verify these 6 words match your PC:", 3, 0x20, cw - 80);

        surf_disp_fill_round_rect(d, cx + 40, cy + 190, cw - 80, 140, 16, 0xEC);
        surf_disp_stroke_round_rect(d, cx + 40, cy + 190, cw - 80, 140, 16, 3, 0x20);
        surf_disp_draw_text(d, cx + 64, cy + 244, ui->pair_phrase, 3, 0x00, cw - 128);

        /* Confirm & Cancel buttons */
        surf_disp_fill_round_rect(d, cx + 40, cy + 380, 380, 88, 20, 0x10);
        surf_disp_draw_text(d, cx + 88, cy + 412, "Confirm Pair", 3, 0xFF, 300);

        surf_disp_stroke_round_rect(d, cx + 460, cy + 380, 260, 88, 20, 3, 0x20);
        surf_disp_draw_text(d, cx + 520, cy + 412, "Cancel", 3, 0x10, 180);
        return;
    }

    /* Field 1: Host IP */
    int fy = cy + 116;
    surf_disp_draw_text(d, cx + 40, fy, "PC Host IP / Address:", 3, 0x30, cw - 80);
    bool f_host = (ui->kb_target == KB_TARGET_PAIR_HOST);
    surf_disp_fill_round_rect(d, cx + 40, fy + 38, cw - 300, 74, 14, 0xF4);
    surf_disp_stroke_round_rect(d, cx + 40, fy + 38, cw - 300, 74, 14, f_host ? 4 : 2, 0x18);
    char hb[280];
    snprintf(hb, sizeof(hb), "%s%s", ui->pair_host_buf, f_host ? "_" : "");
    surf_disp_draw_text(d, cx + 60, fy + 62, hb, 3, 0x00, cw - 340);

    /* Field 2: Port */
    surf_disp_draw_text(d, cx + cw - 230, fy, "Port:", 3, 0x30, 190);
    bool f_port = (ui->kb_target == KB_TARGET_PAIR_PORT);
    surf_disp_fill_round_rect(d, cx + cw - 230, fy + 38, 190, 74, 14, 0xF4);
    surf_disp_stroke_round_rect(d, cx + cw - 230, fy + 38, 190, 74, 14, f_port ? 4 : 2, 0x18);
    char pb[32];
    snprintf(pb, sizeof(pb), "%s%s", ui->pair_port_buf, f_port ? "_" : "");
    surf_disp_draw_text(d, cx + cw - 210, fy + 62, pb, 3, 0x00, 160);

    /* Field 3: 6-Digit Pairing Code */
    fy += 140;
    surf_disp_draw_text(d, cx + 40, fy, "6-Digit Code (run 'surf pair' on PC):", 3, 0x30, cw - 80);
    bool f_code = (ui->kb_target == KB_TARGET_PAIR_CODE);
    surf_disp_fill_round_rect(d, cx + 40, fy + 38, 420, 74, 14, 0xF4);
    surf_disp_stroke_round_rect(d, cx + 40, fy + 38, 420, 74, 14, f_code ? 4 : 2, 0x18);
    char cb[32];
    snprintf(cb, sizeof(cb), "%s%s", ui->pair_code_buf, f_code ? "_" : "");
    surf_disp_draw_text(d, cx + 60, fy + 62, cb, 3, 0x00, 380);

    /* Primary Button: Pair & Connect */
    surf_disp_fill_round_rect(d, cx + 490, fy + 38, 360, 74, 18, 0x10);
    surf_disp_draw_text(d, cx + 530, fy + 62, "Pair & Connect", 3, 0xFF, 300);

    /* Status & Paired Info */
    fy += 150;
    if (ui->status_banner[0]) {
        surf_disp_draw_text(d, cx + 40, fy, ui->status_banner, 3, 0x00, cw - 80);
    } else if (cfg->paired) {
        char info[256];
        snprintf(info, sizeof(info), "Paired: %s (ID %.12s...)",
                 cfg->server_name[0] ? cfg->server_name : cfg->host, cfg->server_id);
        surf_disp_draw_text(d, cx + 40, fy, info, 3, 0x30, cw - 80);
    } else {
        surf_disp_draw_text(d, cx + 40, fy,
            "Tap a field above to type. Uses RSA-2048 + Pinned TLS.", 2, 0x50, cw - 80);
    }

    /* Bottom row: Close / Reset */
    fy += 88;
    if (cfg->paired) {
        surf_disp_stroke_round_rect(d, cx + 40, fy, 260, 74, 16, 3, 0x20);
        surf_disp_draw_text(d, cx + 92, fy + 24, "Back", 3, 0x10, 180);

        surf_disp_stroke_round_rect(d, cx + 330, fy, 300, 74, 16, 3, 0x50);
        surf_disp_draw_text(d, cx + 368, fy + 24, "Unpair Host", 3, 0x30, 240);
    }
}

/* --- Header strip drawn just above the X11 svkbd-mobile-intl window --- */

static void draw_kb_strip(const chrome_ui_state_t *ui, surf_display_t *d) {
    int y0 = ui->screen_h - CHROME_KB_HEIGHT - CHROME_KB_STRIP_H;
    int w = ui->screen_w;
    surf_disp_fill_rect(d, 0, y0, w, CHROME_KB_STRIP_H, 0xE6);
    surf_disp_fill_rect(d, 0, y0, w, 3, 0x10);
    surf_disp_fill_rect(d, 0, y0 + CHROME_KB_STRIP_H - 2, w, 2, 0x10);

    const char *hint = "svkbd Keyboard";
    if (ui->kb_target == KB_TARGET_OMNIBOX) hint = "URL / Search (svkbd)";
    else if (ui->kb_target == KB_TARGET_PAGE) hint = "Page Input (svkbd)";
    else if (ui->kb_target == KB_TARGET_PAIR_HOST) hint = "Host IP (svkbd)";
    else if (ui->kb_target == KB_TARGET_PAIR_PORT) hint = "Host Port (svkbd)";
    else if (ui->kb_target == KB_TARGET_PAIR_CODE) hint = "6-Digit Code (svkbd)";
    surf_disp_draw_text(d, 24, y0 + 16, hint, 3, 0x10, w - 420);

    if (ui->kb_target == KB_TARGET_OMNIBOX) {
        surf_disp_fill_round_rect(d, w - 360, y0 + 6, 140, CHROME_KB_STRIP_H - 12, 12, 0x10);
        surf_disp_draw_text(d, w - 314, y0 + 16, "GO", 3, 0xFF, 80);
    }
    surf_disp_fill_round_rect(d, w - 200, y0 + 6, 180, CHROME_KB_STRIP_H - 12, 12, 0xFF);
    surf_disp_stroke_round_rect(d, w - 200, y0 + 6, 180, CHROME_KB_STRIP_H - 12, 12, 3, 0x10);
    surf_disp_draw_text(d, w - 168, y0 + 16, "Hide", 3, 0x00, 120);
}

static void draw_refresh_popup(const chrome_ui_state_t *ui, surf_display_t *d,
                               const surf_kindle_config_t *cfg) {
    int pw = 1000, ph = 980;
    int px = (ui->screen_w - pw) / 2;
    int py = CHROME_BAR_HEIGHT + 110;

    /* Shadow + Opaque White Card */
    surf_disp_fill_round_rect(d, px + 10, py + 10, pw, ph, 24, 0x60);
    surf_disp_fill_round_rect(d, px, py, pw, ph, 24, 0xFF);
    surf_disp_stroke_round_rect(d, px, py, pw, ph, 24, 5, 0x10);

    surf_disp_draw_text(d, px + 40, py + 36, "E-Ink Refresh Mode", 4, 0x00, pw - 80);
    surf_disp_fill_rect(d, px + 32, py + 92, pw - 64, 3, 0xA0);

    const char *titles[3] = {
        "Fast 2x (Browse)",
        "Crisp 300ppi (Read)",
        "YouTube / Video (A2 Max)"
    };
    const char *subs[3] = {
        "618x760 A2 scroll + REAGL settle when still",
        "1236x1520 native, Lab126 Regal (no-flash)",
        "Zero-throttle A2 FPS + periodic flash + settle"
    };

    int ry = py + 118;
    for (int i = 0; i < 3; i++) {
        bool sel = ((int)cfg->display_mode == i);
        surf_disp_fill_round_rect(d, px + 36, ry, pw - 72, 132, 18, sel ? 0xEC : 0xFF);
        surf_disp_stroke_round_rect(d, px + 36, ry, pw - 72, 132, 18, sel ? 5 : 2,
                                    sel ? 0x00 : 0x70);
        /* Radio circle */
        surf_disp_stroke_round_rect(d, px + 64, ry + 44, 42, 42, 21, 4, 0x10);
        if (sel) {
            surf_disp_fill_circle(d, px + 85, ry + 65, 13, 0x00);
        }
        surf_disp_draw_text(d, px + 132, ry + 26, titles[i], 3, 0x00, pw - 190);
        surf_disp_draw_text(d, px + 132, ry + 76, subs[i], 2, 0x38, pw - 190);
        ry += 152;
    }

    surf_disp_fill_rect(d, px + 32, ry + 4, pw - 64, 2, 0xB0);
    ry += 24;

    /* Dither toggle row */
    surf_disp_fill_round_rect(d, px + 36, ry, pw - 72, 92, 16, 0xF6);
    surf_disp_stroke_round_rect(d, px + 36, ry, pw - 72, 92, 16, 2, 0x60);
    char dtxt[96];
    snprintf(dtxt, sizeof(dtxt), "Dither (Bayer 4x4 for A2):  %s",
             cfg->dither_enabled ? "ON" : "OFF");
    surf_disp_draw_text(d, px + 64, ry + 32, dtxt, 3, 0x00, pw - 140);
    ry += 112;

    /* YouTube periodic flash interval row */
    surf_disp_fill_round_rect(d, px + 36, ry, pw - 72, 92, 16, 0xF6);
    surf_disp_stroke_round_rect(d, px + 36, ry, pw - 72, 92, 16, 2, 0x60);
    char ftxt[96];
    if (cfg->yt_flash_sec > 0) {
        snprintf(ftxt, sizeof(ftxt), "YouTube Auto-Flash Every:  %ds", cfg->yt_flash_sec);
    } else {
        snprintf(ftxt, sizeof(ftxt), "YouTube Auto-Flash Every:  OFF");
    }
    surf_disp_draw_text(d, px + 64, ry + 32, ftxt, 3, 0x00, pw - 140);
    ry += 126;

    /* Bottom action buttons */
    surf_disp_stroke_round_rect(d, px + 36, ry, 440, 84, 18, 4, 0x10);
    surf_disp_draw_text(d, px + 88, ry + 28, "Full Refresh Now", 3, 0x00, 380);

    surf_disp_fill_round_rect(d, px + pw - 340, ry, 304, 84, 18, 0x10);
    surf_disp_draw_text(d, px + pw - 246, ry + 28, "Done", 3, 0xFF, 200);
}

void chrome_ui_render(const chrome_ui_state_t *ui, surf_display_t *disp,
                      const surf_kindle_config_t *cfg) {
    draw_toolbar(ui, disp);
    if (ui->pairing_open) {
        draw_pairing_modal(ui, disp, cfg);
    } else if (ui->tabs_open) {
        draw_tab_switcher(ui, disp);
    } else if (ui->refresh_menu_open) {
        draw_refresh_popup(ui, disp, cfg);
    } else if (ui->menu_open) {
        draw_overflow_menu(ui, disp, cfg);
    }
    if (ui->kb_target != KB_TARGET_NONE) {
        draw_kb_strip(ui, disp);
    }
}

/* --- Touch Handling --- */

bool chrome_ui_handle_touch(chrome_ui_state_t *ui,
                            const surf_touch_event_t *ev,
                            chrome_action_t *out_action) {
    memset(out_action, 0, sizeof(*out_action));
    int px = ev->x;
    int py = ev->y;
    int w = ui->screen_w;

    /* When svkbd is visible, ignore touches inside its X11 region so Xorg handles them */
    if (ui->kb_target != KB_TARGET_NONE) {
        int strip_y = ui->screen_h - CHROME_KB_HEIGHT - CHROME_KB_STRIP_H;
        if (py >= ui->screen_h - CHROME_KB_HEIGHT) {
            return true;
        }
        if (py >= strip_y) {
            if (ev->phase == SURF_TOUCH_DOWN) {
                if (px >= w - 210) {
                    ui->kb_target = KB_TARGET_NONE;
                    ui->dirty = true;
                    ui->needs_full_refresh = true;
                } else if (ui->kb_target == KB_TARGET_OMNIBOX && px >= w - 370) {
                    out_action->kind = CHROME_ACT_NAVIGATE;
                    snprintf(out_action->text, sizeof(out_action->text), "%s", ui->omnibox_buf);
                    ui->kb_target = KB_TARGET_NONE;
                    ui->dirty = true;
                    ui->needs_full_refresh = true;
                }
            }
            return true;
        }
    }

    /* Top Chrome Toolbar intercepts y < CHROME_BAR_HEIGHT */
    if (py < CHROME_BAR_HEIGHT) {
        if (ev->phase != SURF_TOUCH_DOWN) return true;

        /* Home button */
        if (px < 108) {
            ui->menu_open = false;
            ui->tabs_open = false;
            ui->pairing_open = false;
            ui->kb_target = KB_TARGET_NONE;
            out_action->kind = CHROME_ACT_HOME_NEW_TAB;
            ui->dirty = true;
            return true;
        }
        /* 3-Dot Menu button */
        if (px >= w - 120) {
            ui->menu_open = !ui->menu_open;
            ui->refresh_menu_open = false;
            ui->tabs_open = false;
            ui->kb_target = KB_TARGET_NONE;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        /* Tab Switcher button */
        if (px >= w - 240) {
            ui->tabs_open = !ui->tabs_open;
            ui->menu_open = false;
            ui->refresh_menu_open = false;
            ui->pairing_open = false;
            ui->kb_target = KB_TARGET_NONE;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        /* Omnibox Pill */
        int pill_x = 112, pill_w = w - 360;
        if (ui->kb_target == KB_TARGET_OMNIBOX && px >= pill_x + pill_w - 84) {
            ui->omnibox_buf[0] = '\0';
            ui->dirty = true;
            return true;
        }
        ui->menu_open = false;
        ui->refresh_menu_open = false;
        ui->tabs_open = false;
        ui->pairing_open = false;
        snprintf(ui->omnibox_buf, sizeof(ui->omnibox_buf), "%s", ui->current_url);
        ui->kb_target = KB_TARGET_OMNIBOX;
        ui->dirty = true;
        ui->needs_full_refresh = true;
        return true;
    }

    /* Pairing modal intercepts everything below toolbar */
    if (ui->pairing_open) {
        if (ev->phase != SURF_TOUCH_DOWN) return true;
        int cw = w - 96, cx = 48, cy = CHROME_BAR_HEIGHT + 40;

        if (ui->pairing_confirm_step) {
            if (pt_in(px, py, cx + 40, cy + 380, 380, 88)) {
                out_action->kind = CHROME_ACT_PAIR_CONFIRM;
            } else if (pt_in(px, py, cx + 460, cy + 380, 260, 88)) {
                out_action->kind = CHROME_ACT_PAIR_CANCEL;
            }
            return true;
        }

        /* Generous hitboxes covering both field labels and input boxes */
        int fy = cy + 116;
        if (pt_in(px, py, cx + 20, fy - 8, cw - 260, 128)) {
            ui->kb_target = KB_TARGET_PAIR_HOST;
            ui->kb_symbols = true;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        if (pt_in(px, py, cx + cw - 240, fy - 8, 220, 128)) {
            ui->kb_target = KB_TARGET_PAIR_PORT;
            ui->kb_symbols = true;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        fy += 140;
        if (pt_in(px, py, cx + 20, fy - 8, 460, 128)) {
            ui->kb_target = KB_TARGET_PAIR_CODE;
            ui->kb_symbols = true;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        if (pt_in(px, py, cx + 480, fy + 20, 380, 108)) {
            ui->kb_target = KB_TARGET_NONE;
            out_action->kind = CHROME_ACT_PAIR_START;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        fy += 238;
        if (pt_in(px, py, cx + 20, fy - 8, 290, 96)) {
            ui->pairing_open = false;
            ui->kb_target = KB_TARGET_NONE;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        if (pt_in(px, py, cx + 320, fy - 8, 320, 96)) {
            out_action->kind = CHROME_ACT_PAIR_RESET;
            ui->needs_full_refresh = true;
            return true;
        }
        return true;
    }

    /* Tab Switcher overlay */
    if (ui->tabs_open) {
        if (ev->phase != SURF_TOUCH_DOWN) return true;
        int y0 = CHROME_BAR_HEIGHT;
        if (pt_in(px, py, 28, y0 + 16, 260, 64)) {
            ui->tabs_open = false;
            out_action->kind = CHROME_ACT_TAB_NEW;
            ui->dirty = true;
            return true;
        }
        if (pt_in(px, py, w - 200, y0 + 16, 172, 64)) {
            ui->tabs_open = false;
            ui->dirty = true;
            return true;
        }
        int pad = 28, card_w = (w - pad * 3) / 2, card_h = 220, start_y = y0 + 124;
        for (int i = 0; i < ui->tab_count && i < 10; i++) {
            int cx = pad + (i % 2) * (card_w + pad);
            int cy = start_y + (i / 2) * (card_h + pad);
            if (pt_in(px, py, cx, cy, card_w, card_h)) {
                if (pt_in(px, py, cx + card_w - 76, cy, 76, 72)) {
                    out_action->kind = CHROME_ACT_TAB_CLOSE;
                    out_action->tab_id = ui->tabs[i].id;
                } else {
                    out_action->kind = CHROME_ACT_TAB_SELECT;
                    out_action->tab_id = ui->tabs[i].id;
                    ui->tabs_open = false;
                }
                ui->dirty = true;
                return true;
            }
        }
        return true;
    }

    /* Refresh Mode Popup overlay */
    if (ui->refresh_menu_open) {
        if (ev->phase != SURF_TOUCH_DOWN) return true;
        int pw = 1000, ph = 980;
        int rx = (w - pw) / 2;
        int ry0 = CHROME_BAR_HEIGHT + 110;
        if (!pt_in(px, py, rx, ry0, pw, ph)) {
            ui->refresh_menu_open = false;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        int ry = ry0 + 118;
        for (int i = 0; i < 3; i++) {
            if (pt_in(px, py, rx + 24, ry, pw - 48, 136)) {
                out_action->kind = CHROME_ACT_SET_DISPLAY_MODE;
                out_action->tab_id = i; /* 0=Fast, 1=Crisp, 2=YouTube */
                ui->dirty = true;
                ui->needs_full_refresh = true;
                return true;
            }
            ry += 152;
        }
        ry += 24;
        if (pt_in(px, py, rx + 24, ry, pw - 48, 96)) {
            out_action->kind = CHROME_ACT_TOGGLE_DITHER;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        ry += 112;
        if (pt_in(px, py, rx + 24, ry, pw - 48, 96)) {
            out_action->kind = CHROME_ACT_CYCLE_YT_FLASH;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        ry += 126;
        if (pt_in(px, py, rx + 24, ry, 460, 92)) {
            ui->refresh_menu_open = false;
            out_action->kind = CHROME_ACT_FULL_REFRESH;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        if (pt_in(px, py, rx + pw - 360, ry, 340, 92)) {
            ui->refresh_menu_open = false;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        return true;
    }

    /* Overflow Menu dropdown */
    if (ui->menu_open) {
        if (ev->phase != SURF_TOUCH_DOWN) return true;
        int mw = 560, mh = 860;
        int mx = w - mw - 16, my = CHROME_BAR_HEIGHT + 8;
        if (!pt_in(px, py, mx, my, mw, mh)) {
            ui->menu_open = false;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        int row_h = 104;
        if (py < my + row_h) {
            int idx = (px - mx) / (mw / 4);
            if (idx == 0) out_action->kind = CHROME_ACT_BACK;
            else if (idx == 1) out_action->kind = CHROME_ACT_FORWARD;
            else if (idx == 2) out_action->kind = ui->loading ? CHROME_ACT_STOP : CHROME_ACT_RELOAD;
            else out_action->kind = CHROME_ACT_TOGGLE_STAR;
            ui->menu_open = false;
            ui->dirty = true;
            ui->needs_full_refresh = true;
            return true;
        }
        int item_idx = (py - (my + row_h + 12)) / 90;
        ui->menu_open = false;
        ui->dirty = true;
        ui->needs_full_refresh = true;
        switch (item_idx) {
            case 0: out_action->kind = CHROME_ACT_TAB_NEW; break;
            case 1: out_action->kind = CHROME_ACT_TOGGLE_MOBILE; break;
            case 2: out_action->kind = CHROME_ACT_TOGGLE_DARK; break;
            case 3:
                ui->refresh_menu_open = true;
                break;
            case 4: out_action->kind = CHROME_ACT_TOGGLE_PAUSE; break;
            case 5: out_action->kind = CHROME_ACT_UPDATE_FROM_PC; break;
            case 6: out_action->kind = CHROME_ACT_FULL_REFRESH; break;
            case 7:
                if (px > mx + mw / 2 + 30) {
                    out_action->kind = CHROME_ACT_EXIT;
                } else {
                    ui->pairing_open = true;
                }
                break;
            default: break;
        }
        return true;
    }

    /* Not handled by Chrome UI -> forward to Surf web viewport! */
    return false;
}
