#ifndef SURF_KINDLE_SVKBD_BRIDGE_H
#define SURF_KINDLE_SVKBD_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>

#define SVKBD_BIN_PATH "/mnt/us/extensions/surf/bin/svkbd-mobile-intl"
#define SVKBD_MAX_TEXT 128

typedef enum svkbd_event_kind {
    SVKBD_EV_NONE = 0,
    SVKBD_EV_TEXT,     /* UTF-8 printable text (includes ',', '.', '/', ' ', symbols, Unicode) */
    SVKBD_EV_KEY,      /* Special key name: BackSpace, Return, Tab, Escape, Left, Right, Up, Down */
    SVKBD_EV_CLOSED    /* Child exited / pipe closed unexpectedly */
} svkbd_event_kind_t;

typedef struct svkbd_event {
    svkbd_event_kind_t kind;
    char value[SVKBD_MAX_TEXT];
} svkbd_event_t;

typedef struct svkbd_bridge svkbd_bridge_t;

svkbd_bridge_t *svkbd_bridge_create(void);
void svkbd_bridge_destroy(svkbd_bridge_t *kb);

bool svkbd_bridge_is_visible(const svkbd_bridge_t *kb);

/* Launch svkbd-mobile-intl docked at bottom (y = screen_h - kb_h). Idempotent if already visible. */
bool svkbd_bridge_show(svkbd_bridge_t *kb, int screen_w, int screen_h, int kb_h);

/* Terminate svkbd-mobile-intl cleanly and close its pipe. Idempotent if already hidden. */
void svkbd_bridge_hide(svkbd_bridge_t *kb);

/* Non-blocking read of pending lines from svkbd stdout. Returns count written (0..max_events). */
int svkbd_bridge_poll(svkbd_bridge_t *kb, svkbd_event_t *out_events, int max_events);

#endif
