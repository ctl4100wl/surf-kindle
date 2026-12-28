#ifndef SURF_KINDLE_INPUT_H
#define SURF_KINDLE_INPUT_H

#include <stdbool.h>
#include <stdint.h>

#define SURF_MAX_TOUCH_SLOTS 5

typedef enum surf_touch_phase {
    SURF_TOUCH_NONE = 0,
    SURF_TOUCH_DOWN,
    SURF_TOUCH_MOVE,
    SURF_TOUCH_UP,
    SURF_TOUCH_CANCEL
} surf_touch_phase_t;

typedef struct surf_touch_event {
    surf_touch_phase_t phase;
    int32_t id;          /* Stable contact tracking ID */
    int x;               /* Screen pixel X (0..screen_w-1) */
    int y;               /* Screen pixel Y (0..screen_h-1) */
    uint64_t timestamp_ns;
} surf_touch_event_t;

typedef struct surf_input surf_input_t;

/* Auto-discovers Kindle PW5 multitouch evdev device & grabs it exclusively (EVIOCGRAB). */
surf_input_t *surf_input_open(int screen_w, int screen_h, bool grab_exclusive);
void surf_input_set_grab(surf_input_t *inp, bool grab);
void surf_input_close(surf_input_t *inp);

/* Non-blocking / timed poll (timeout_ms). Returns number of events written (0..max_events). */
int surf_input_poll(surf_input_t *inp, int timeout_ms,
                    surf_touch_event_t *out_events, int max_events);

#endif
