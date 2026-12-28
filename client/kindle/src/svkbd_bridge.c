#include "svkbd_bridge.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

struct svkbd_bridge {
    pid_t pid;
    int read_fd;
    bool visible;
    char line_buf[512];
    size_t line_len;
};

svkbd_bridge_t *svkbd_bridge_create(void) {
    svkbd_bridge_t *kb = calloc(1, sizeof(*kb));
    if (!kb) return NULL;
    kb->pid = -1;
    kb->read_fd = -1;
    return kb;
}

void svkbd_bridge_destroy(svkbd_bridge_t *kb) {
    if (!kb) return;
    svkbd_bridge_hide(kb);
    free(kb);
}

bool svkbd_bridge_is_visible(const svkbd_bridge_t *kb) {
    return kb && kb->visible && kb->pid > 0;
}

bool svkbd_bridge_show(svkbd_bridge_t *kb, int screen_w, int screen_h, int kb_h) {
    if (!kb) return false;
    if (kb->visible && kb->pid > 0) return true;

    int fds[2];
    if (pipe(fds) != 0) {
        return false;
    }

    char geom[64];
    int y = screen_h - kb_h;
    if (y < 0) y = 0;
    snprintf(geom, sizeof(geom), "%dx%d+0+%d", screen_w, kb_h, y);

    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return false;
    }

    if (pid == 0) {
        /* Child process: run svkbd-mobile-intl with -n (no XTest) -o (stdout lines) */
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[1]);

        if (!getenv("DISPLAY") || getenv("DISPLAY")[0] == '\0') {
            setenv("DISPLAY", ":0", 1);
        }

        execl(SVKBD_BIN_PATH,
              "svkbd-mobile-intl",
              "-n",
              "-o",
              "-g", geom,
              (char *)NULL);
        _exit(127);
    }

    /* Parent */
    close(fds[1]);
    int flags = fcntl(fds[0], F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fds[0], F_SETFL, flags | O_NONBLOCK);
    }

    kb->pid = pid;
    kb->read_fd = fds[0];
    kb->line_len = 0;
    kb->visible = true;
    return true;
}

void svkbd_bridge_hide(svkbd_bridge_t *kb) {
    if (!kb) return;
    if (kb->pid > 0) {
        kill(kb->pid, SIGTERM);
        int status = 0;
        for (int i = 0; i < 20; i++) {
            pid_t r = waitpid(kb->pid, &status, WNOHANG);
            if (r == kb->pid || r < 0) break;
            usleep(10000);
        }
        if (waitpid(kb->pid, &status, WNOHANG) == 0) {
            kill(kb->pid, SIGKILL);
            waitpid(kb->pid, &status, 0);
        }
        kb->pid = -1;
    }
    if (kb->read_fd >= 0) {
        close(kb->read_fd);
        kb->read_fd = -1;
    }
    kb->line_len = 0;
    kb->visible = false;
}

static bool parse_line(const char *line, svkbd_event_t *ev) {
    if (strncmp(line, "TEXT:", 5) == 0) {
        ev->kind = SVKBD_EV_TEXT;
        snprintf(ev->value, sizeof(ev->value), "%s", line + 5);
        return ev->value[0] != '\0';
    }
    if (strncmp(line, "KEY:", 4) == 0) {
        ev->kind = SVKBD_EV_KEY;
        snprintf(ev->value, sizeof(ev->value), "%s", line + 4);
        return ev->value[0] != '\0';
    }
    return false;
}

int svkbd_bridge_poll(svkbd_bridge_t *kb, svkbd_event_t *out_events, int max_events) {
    if (!kb || !kb->visible || kb->read_fd < 0 || !out_events || max_events <= 0) {
        return 0;
    }

    int count = 0;
    char tmp[256];

    for (;;) {
        ssize_t n = read(kb->read_fd, tmp, sizeof(tmp));
        if (n > 0) {
            for (ssize_t i = 0; i < n; i++) {
                char c = tmp[i];
                if (c == '\r') continue;
                if (c == '\n') {
                    kb->line_buf[kb->line_len] = '\0';
                    if (count < max_events && parse_line(kb->line_buf, &out_events[count])) {
                        count++;
                    }
                    kb->line_len = 0;
                } else if (kb->line_len + 1 < sizeof(kb->line_buf)) {
                    kb->line_buf[kb->line_len++] = c;
                }
            }
            if (count >= max_events) break;
        } else if (n == 0) {
            /* EOF: child exited */
            svkbd_bridge_hide(kb);
            if (count < max_events) {
                out_events[count].kind = SVKBD_EV_CLOSED;
                out_events[count].value[0] = '\0';
                count++;
            }
            break;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            svkbd_bridge_hide(kb);
            if (count < max_events) {
                out_events[count].kind = SVKBD_EV_CLOSED;
                out_events[count].value[0] = '\0';
                count++;
            }
            break;
        }
    }

    return count;
}
