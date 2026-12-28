#include "input.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define BITS_PER_LONG (sizeof(unsigned long) * 8)
#define NBITS(x) ((((x) - 1) / BITS_PER_LONG) + 1)
#define TEST_BIT(bit, array) ((array[(bit) / BITS_PER_LONG] >> ((bit) % BITS_PER_LONG)) & 1UL)

typedef struct mt_slot {
    int32_t tracking_id;
    int raw_x;
    int raw_y;
    bool active;
    bool dirty_down;
    bool dirty_move;
    bool dirty_up;
} mt_slot_t;

struct surf_input {
    int fd;
    bool grabbed;
    int screen_w;
    int screen_h;
    int abs_min_x, abs_max_x;
    int abs_min_y, abs_max_y;
    int cur_slot;
    mt_slot_t slots[SURF_MAX_TOUCH_SLOTS];
};

static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static bool is_touchscreen_dev(int fd) {
    unsigned long evbits[NBITS(EV_MAX)] = {0};
    unsigned long absbits[NBITS(ABS_MAX)] = {0};
    if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits) < 0) return false;
    if (!TEST_BIT(EV_ABS, evbits)) return false;
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits) < 0) return false;
    return TEST_BIT(ABS_MT_POSITION_X, absbits) && TEST_BIT(ABS_MT_POSITION_Y, absbits);
}

static int find_touch_device(void) {
    DIR *dir = opendir("/dev/input");
    if (!dir) return -1;

    int found_fd = -1;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strncmp(ent->d_name, "event", 5) != 0) continue;
        char path[256];
        snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        if (is_touchscreen_dev(fd)) {
            found_fd = fd;
            break;
        }
        close(fd);
    }
    closedir(dir);
    return found_fd;
}

static int scale_coord(int val, int min_v, int max_v, int dst_max) {
    if (max_v <= min_v) return 0;
    if (val < min_v) val = min_v;
    if (val > max_v) val = max_v;
    return (int)(((int64_t)(val - min_v) * (dst_max - 1)) / (max_v - min_v));
}

surf_input_t *surf_input_open(int screen_w, int screen_h, bool grab_exclusive) {
    surf_input_t *inp = calloc(1, sizeof(*inp));
    if (!inp) return NULL;
    inp->fd = -1;
    inp->screen_w = screen_w;
    inp->screen_h = screen_h;

    for (int i = 0; i < SURF_MAX_TOUCH_SLOTS; i++) {
        inp->slots[i].tracking_id = -1;
    }

#ifndef SURF_HEADLESS
    inp->fd = find_touch_device();
    if (inp->fd < 0) {
        free(inp);
        return NULL;
    }

    struct input_absinfo ax, ay;
    if (ioctl(inp->fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) == 0 &&
        ioctl(inp->fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) == 0) {
        inp->abs_min_x = ax.minimum;
        inp->abs_max_x = ax.maximum;
        inp->abs_min_y = ay.minimum;
        inp->abs_max_y = ay.maximum;
    } else {
        inp->abs_min_x = 0; inp->abs_max_x = screen_w - 1;
        inp->abs_min_y = 0; inp->abs_max_y = screen_h - 1;
    }

    if (grab_exclusive) {
        if (ioctl(inp->fd, EVIOCGRAB, (void *)1) == 0) {
            inp->grabbed = true;
        }
    }
#else
    (void)grab_exclusive;
#endif
    return inp;
}

void surf_input_set_grab(surf_input_t *inp, bool grab) {
    if (!inp || inp->fd < 0) return;
#ifndef SURF_HEADLESS
    if (grab && !inp->grabbed) {
        if (ioctl(inp->fd, EVIOCGRAB, (void *)1) == 0) {
            inp->grabbed = true;
        }
    } else if (!grab && inp->grabbed) {
        ioctl(inp->fd, EVIOCGRAB, (void *)0);
        inp->grabbed = false;
    }
#else
    (void)grab;
#endif
}

void surf_input_close(surf_input_t *inp) {
    if (!inp) return;
    if (inp->fd >= 0) {
        if (inp->grabbed) {
            ioctl(inp->fd, EVIOCGRAB, (void *)0);
        }
        close(inp->fd);
    }
    free(inp);
}

int surf_input_poll(surf_input_t *inp, int timeout_ms,
                    surf_touch_event_t *out_events, int max_events) {
    if (!inp || inp->fd < 0 || !out_events || max_events <= 0) {
        if (timeout_ms > 0) usleep((useconds_t)timeout_ms * 1000u);
        return 0;
    }

    struct pollfd pfd;
    pfd.fd = inp->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    int pr = poll(&pfd, 1, timeout_ms);
    if (pr <= 0 || !(pfd.revents & POLLIN)) {
        return 0;
    }

    int count = 0;
    struct input_event evs[64];
    ssize_t rd = read(inp->fd, evs, sizeof(evs));
    if (rd <= 0) return 0;

    int n = (int)(rd / (ssize_t)sizeof(struct input_event));
    for (int i = 0; i < n; i++) {
        const struct input_event *e = &evs[i];
        if (e->type == EV_ABS) {
            if (e->code == ABS_MT_SLOT) {
                if (e->value >= 0 && e->value < SURF_MAX_TOUCH_SLOTS) {
                    inp->cur_slot = e->value;
                }
            } else if (e->code == ABS_MT_TRACKING_ID) {
                mt_slot_t *s = &inp->slots[inp->cur_slot];
                if (e->value >= 0) {
                    s->tracking_id = e->value;
                    s->active = true;
                    s->dirty_down = true;
                } else {
                    if (s->active) {
                        s->dirty_up = true;
                        s->active = false;
                    }
                }
            } else if (e->code == ABS_MT_POSITION_X) {
                mt_slot_t *s = &inp->slots[inp->cur_slot];
                s->raw_x = e->value;
                if (s->active && !s->dirty_down) s->dirty_move = true;
            } else if (e->code == ABS_MT_POSITION_Y) {
                mt_slot_t *s = &inp->slots[inp->cur_slot];
                s->raw_y = e->value;
                if (s->active && !s->dirty_down) s->dirty_move = true;
            }
        } else if (e->type == EV_SYN && e->code == SYN_REPORT) {
            uint64_t ts = mono_ns();
            for (int si = 0; si < SURF_MAX_TOUCH_SLOTS && count < max_events; si++) {
                mt_slot_t *s = &inp->slots[si];
                surf_touch_phase_t ph = SURF_TOUCH_NONE;
                if (s->dirty_down) {
                    ph = SURF_TOUCH_DOWN;
                    s->dirty_down = false;
                    s->dirty_move = false;
                } else if (s->dirty_up) {
                    ph = SURF_TOUCH_UP;
                    s->dirty_up = false;
                    s->dirty_move = false;
                } else if (s->dirty_move && s->active) {
                    ph = SURF_TOUCH_MOVE;
                    s->dirty_move = false;
                }
                if (ph != SURF_TOUCH_NONE) {
                    out_events[count].phase = ph;
                    out_events[count].id = s->tracking_id >= 0 ? s->tracking_id : si;
                    out_events[count].x = scale_coord(s->raw_x, inp->abs_min_x, inp->abs_max_x, inp->screen_w);
                    out_events[count].y = scale_coord(s->raw_y, inp->abs_min_y, inp->abs_max_y, inp->screen_h);
                    out_events[count].timestamp_ns = ts;
                    count++;
                    if (ph == SURF_TOUCH_UP) {
                        s->tracking_id = -1;
                    }
                }
            }
        }
    }
    return count;
}
