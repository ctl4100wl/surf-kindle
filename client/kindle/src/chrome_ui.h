#ifndef SURF_KINDLE_CHROME_UI_H
#define SURF_KINDLE_CHROME_UI_H

#include "config.h"
#include "display.h"
#include "input.h"
#include "surf/core.h"

#include <stdbool.h>
#include <stdint.h>

#define CHROME_BAR_HEIGHT     124
#define CHROME_KB_HEIGHT      460
#define CHROME_KB_STRIP_H     56

typedef enum chrome_kb_target {
    KB_TARGET_NONE = 0,
    KB_TARGET_OMNIBOX,
    KB_TARGET_PAGE,
    KB_TARGET_PAIR_HOST,
    KB_TARGET_PAIR_PORT,
    KB_TARGET_PAIR_CODE
} chrome_kb_target_t;

typedef enum chrome_action_kind {
    CHROME_ACT_NONE = 0,
    CHROME_ACT_NAVIGATE,
    CHROME_ACT_BACK,
    CHROME_ACT_FORWARD,
    CHROME_ACT_RELOAD,
    CHROME_ACT_STOP,
    CHROME_ACT_HOME_NEW_TAB,
    CHROME_ACT_TAB_SELECT,
    CHROME_ACT_TAB_CLOSE,
    CHROME_ACT_TAB_NEW,
    CHROME_ACT_TOGGLE_STAR,
    CHROME_ACT_TOGGLE_MOBILE,
    CHROME_ACT_TOGGLE_DARK,
    CHROME_ACT_SET_DISPLAY_MODE,
    CHROME_ACT_TOGGLE_DITHER,
    CHROME_ACT_CYCLE_YT_FLASH,
    CHROME_ACT_TOGGLE_PAUSE,
    CHROME_ACT_READER_MODE,
    CHROME_ACT_FULL_REFRESH,
    CHROME_ACT_PAIR_START,
    CHROME_ACT_PAIR_CONFIRM,
    CHROME_ACT_PAIR_CANCEL,
    CHROME_ACT_PAIR_RESET,
    CHROME_ACT_PAGE_KEY_TEXT,
    CHROME_ACT_PAGE_KEY_BACKSPACE,
    CHROME_ACT_PAGE_KEY_ENTER,
    CHROME_ACT_UPDATE_FROM_PC,
    CHROME_ACT_EXIT
} chrome_action_kind_t;

typedef struct chrome_action {
    chrome_action_kind_t kind;
    int32_t tab_id;
    char text[512];
} chrome_action_t;

typedef struct chrome_ui_state {
    int screen_w;
    int screen_h;

    /* Overlays */
    bool menu_open;
    bool refresh_menu_open;
    bool tabs_open;
    bool pairing_open;
    bool pairing_confirm_step;

    /* On-screen keyboard */
    chrome_kb_target_t kb_target;
    bool kb_shift;
    bool kb_symbols;

    /* Editable text buffers */
    char omnibox_buf[512];
    char pair_host_buf[256];
    char pair_port_buf[16];
    char pair_code_buf[16];
    char pair_phrase[256];
    char status_banner[256];

    /* Cached browser state (copied from surf_snapshot_t safely) */
    char current_url[512];
    char current_title[256];
    bool is_https;
    bool loading;
    bool can_go_back;
    bool can_go_forward;
    bool starred;
    bool connected;

    /* Cached tab list */
    int tab_count;
    struct {
        int32_t id;
        char title[128];
        char url[256];
        bool active;
    } tabs[32];

    bool dirty;
    bool needs_full_refresh;
} chrome_ui_state_t;

void chrome_ui_init(chrome_ui_state_t *ui, int screen_w, int screen_h,
                    const surf_kindle_config_t *cfg);

/* Copy snapshot state from surf_core_t into UI state. */
void chrome_ui_sync_snapshot(chrome_ui_state_t *ui, const surf_snapshot_t *snap);

/* Compute the current web viewport rectangle (excludes Chrome bar & keyboard if open). */
void chrome_ui_viewport_rect(const chrome_ui_state_t *ui,
                             int *x, int *y, int *w, int *h);

/* Render Chrome bar, overlays, pairing card, and keyboard onto display canvas. */
void chrome_ui_render(const chrome_ui_state_t *ui, surf_display_t *disp,
                      const surf_kindle_config_t *cfg);

/*
 * Handle a touch event.
 * Returns true if the Chrome UI consumed the event (do NOT forward to Surf web page).
 * If an action was triggered, fills *out_action.
 */
bool chrome_ui_handle_touch(chrome_ui_state_t *ui,
                            const surf_touch_event_t *ev,
                            chrome_action_t *out_action);

#endif
