#include "chrome_ui.h"
#include "config.h"
#include "crypto.h"
#include "decoder.h"
#include "display.h"
#include "input.h"
#include "net.h"
#include "svkbd_bridge.h"

#include "surf/core.h"
#include "surf/frame.h"
#include "surf/input.h"
#include "surf/protocol.h"
#include "surf/session.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_quit = 0;
static volatile int g_exit_code = 0;

static void on_signal(int sig) {
    (void)sig;
    g_quit = 1;
}

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000u);
}

static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

typedef struct app_ctx {
    surf_kindle_config_t cfg;
    surf_device_key_t *key;
    surf_display_t *disp;
    surf_input_t *inp;
    surf_decoder_t *dec;
    svkbd_bridge_t *svkbd;

    surf_core_t *core;
    void *proto_mem;
    surf_protocol_workspace_t *proto_ws;
    surf_input_state_t input_state;

    pthread_mutex_t state_mu;
    chrome_ui_state_t ui;
    surf_ws_t *ws;
    surf_auth_session_t session;
    surf_pair_pending_t pending_pair;
    uint64_t conn_gen;
    uint32_t video_gen;
    bool net_connected;
    bool reconnect_requested;

    pthread_t net_thread;
    bool net_thread_started;
    bool pair_in_flight;
} app_ctx_t;

static void trim_ws(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static void *pair_worker_main(void *arg) {
    app_ctx_t *app = (app_ctx_t *)arg;
    char host[256], port_str[16], code[16], dev_name[128];

    pthread_mutex_lock(&app->state_mu);
    snprintf(host, sizeof(host), "%s", app->ui.pair_host_buf);
    snprintf(port_str, sizeof(port_str), "%s", app->ui.pair_port_buf);
    snprintf(code, sizeof(code), "%s", app->ui.pair_code_buf);
    snprintf(dev_name, sizeof(dev_name), "%s", app->cfg.device_name);
    pthread_mutex_unlock(&app->state_mu);

    trim_ws(host);
    trim_ws(port_str);
    trim_ws(code);

    uint16_t port = (uint16_t)strtol(port_str, NULL, 10);
    if (port == 0) port = 18080;

    char err[256] = {0};
    surf_server_info_t info;
    if (!surf_net_probe_server(host, port, &info, err, sizeof(err))) {
        pthread_mutex_lock(&app->state_mu);
        snprintf(app->ui.status_banner, sizeof(app->ui.status_banner), "%s", err);
        app->ui.dirty = true;
        app->ui.needs_full_refresh = true;
        app->pair_in_flight = false;
        pthread_mutex_unlock(&app->state_mu);
        return NULL;
    }

    surf_pair_pending_t pending;
    if (!surf_net_pair_request(host, port, info.server_id, dev_name, app->key,
                               code, &pending, err, sizeof(err))) {
        pthread_mutex_lock(&app->state_mu);
        snprintf(app->ui.status_banner, sizeof(app->ui.status_banner), "%s", err);
        app->ui.dirty = true;
        app->ui.needs_full_refresh = true;
        app->pair_in_flight = false;
        pthread_mutex_unlock(&app->state_mu);
        return NULL;
    }

    snprintf(pending.server_name, sizeof(pending.server_name), "%s", info.name);

    pthread_mutex_lock(&app->state_mu);
    snprintf(app->ui.pair_host_buf, sizeof(app->ui.pair_host_buf), "%s", host);
    snprintf(app->ui.pair_port_buf, sizeof(app->ui.pair_port_buf), "%u", (unsigned)port);
    app->pending_pair = pending;
    snprintf(app->ui.pair_phrase, sizeof(app->ui.pair_phrase), "%s", pending.phrase);
    app->ui.pairing_confirm_step = true;
    app->ui.status_banner[0] = '\0';
    app->ui.dirty = true;
    app->ui.needs_full_refresh = true;
    app->pair_in_flight = false;
    pthread_mutex_unlock(&app->state_mu);
    return NULL;
}

static bool send_command(app_ctx_t *app, const surf_protocol_command_t *cmd) {
    char buf[4096];
    size_t len = 0;
    if (surf_protocol_encode_command(cmd, buf, sizeof(buf), &len) != SURF_PROTOCOL_OK) {
        return false;
    }
    pthread_mutex_lock(&app->state_mu);
    surf_ws_t *ws = app->ws;
    pthread_mutex_unlock(&app->state_mu);
    if (!ws) return false;
    return surf_ws_send_text(ws, buf, len);
}

static void send_simple_cmd(app_ctx_t *app, surf_protocol_command_kind_t kind) {
    surf_protocol_command_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = kind;
    send_command(app, &cmd);
}

static void send_toggle_cmd(app_ctx_t *app, surf_protocol_command_kind_t kind, bool on) {
    surf_protocol_command_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = kind;
    cmd.data.toggle.on = on ? 1 : 0;
    send_command(app, &cmd);
}

static void send_size_cmd(app_ctx_t *app) {
    int vx, vy, vw, vh;
    pthread_mutex_lock(&app->state_mu);
    chrome_ui_viewport_rect(&app->ui, &vx, &vy, &vw, &vh);
    surf_display_mode_t mode = app->cfg.display_mode;
    bool cap_hidpi = app->session.cap_hidpi;
    bool cap_ori = app->session.cap_natural_orientation;
    pthread_mutex_unlock(&app->state_mu);

    surf_protocol_command_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = SURF_PROTOCOL_COMMAND_SIZE;

    if (mode == SURF_DISPLAY_FAST || mode == SURF_DISPLAY_YOUTUBE) {
        /* Half-res 618x760 -> 2x integer upscale on PW5 for ultra-low CPU & max video FPS */
        cmd.data.size.width = (vw / 2) & ~1;
        cmd.data.size.height = (vh / 2) & ~1;
        cmd.data.size.scale = cap_hidpi ? 1.0 : 0.0;
    } else {
        /* Crisp 300 PPI native 1236x1520 with 2x HiDPI scale */
        cmd.data.size.width = vw & ~1;
        cmd.data.size.height = vh & ~1;
        cmd.data.size.scale = cap_hidpi ? 2.0 : 0.0;
    }
    if (cap_ori) {
        cmd.data.size.natural_orientation = surf_string_from_cstr("portrait");
    }
    send_command(app, &cmd);
}

static void on_decoder_req_keyframe(void *user_data) {
    app_ctx_t *app = (app_ctx_t *)user_data;
    send_simple_cmd(app, SURF_PROTOCOL_COMMAND_REQUEST_KEYFRAME);
}

static void *net_thread_main(void *arg) {
    app_ctx_t *app = (app_ctx_t *)arg;
    surf_reconnect_policy_t rpol;
    surf_reconnect_policy_init(&rpol);

    const size_t rx_cap = 2 * 1024 * 1024;
    uint8_t *rx_buf = malloc(rx_cap);
    if (!rx_buf) return NULL;

    while (!g_quit) {
        pthread_mutex_lock(&app->state_mu);
        bool paired = app->cfg.paired;
        surf_kindle_config_t cfg_copy = app->cfg;
        app->reconnect_requested = false;
        pthread_mutex_unlock(&app->state_mu);

        if (!paired) {
            usleep(200000);
            continue;
        }

        char err[256] = {0};
        surf_auth_session_t sess;
        if (!surf_net_authenticate(&cfg_copy, app->key, &sess, err, sizeof(err))) {
            pthread_mutex_lock(&app->state_mu);
            if (!app->ui.pairing_open) {
                snprintf(app->ui.status_banner, sizeof(app->ui.status_banner), "%s", err);
                app->ui.dirty = true;
            }
            app->ui.connected = false;
            pthread_mutex_unlock(&app->state_mu);

            uint8_t att = 0;
            uint32_t delay_ms = 2000;
            surf_reconnect_policy_failure(&rpol, 1, 0, &att, &delay_ms);
            for (uint32_t t = 0; t < delay_ms && !g_quit; t += 100) usleep(100000);
            continue;
        }

        surf_ws_t *ws = surf_ws_connect(&cfg_copy, &sess, err, sizeof(err));
        if (!ws) {
            pthread_mutex_lock(&app->state_mu);
            if (!app->ui.pairing_open) {
                snprintf(app->ui.status_banner, sizeof(app->ui.status_banner), "%s", err);
                app->ui.dirty = true;
            }
            app->ui.connected = false;
            pthread_mutex_unlock(&app->state_mu);
            usleep(1500000);
            continue;
        }

        uint64_t conn_start_ms = mono_ms();
        surf_reconnect_policy_reset(&rpol);
        surf_decoder_reset(app->dec);

        pthread_mutex_lock(&app->state_mu);
        app->ws = ws;
        app->session = sess;
        app->conn_gen++;
        uint64_t my_gen = app->conn_gen;
        surf_core_begin_connection(app->core, my_gen);
        app->net_connected = true;
        app->ui.connected = true;
        app->ui.status_banner[0] = '\0';
        app->ui.dirty = true;
        pthread_mutex_unlock(&app->state_mu);

        /* Initial handshake commands per Surf protocol */
        if (sess.cap_browser_setup) {
            send_simple_cmd(app, SURF_PROTOCOL_COMMAND_BROWSER_WATCH);
        }
        send_toggle_cmd(app, SURF_PROTOCOL_COMMAND_AUDIO, false); /* No speaker on PW5 */
        send_toggle_cmd(app, SURF_PROTOCOL_COMMAND_MOBILE, cfg_copy.mobile_sites);
        send_toggle_cmd(app, SURF_PROTOCOL_COMMAND_DARK, cfg_copy.dark_mode);
        send_size_cmd(app);

        surf_ws_opcode_t op;
        size_t msg_len = 0;
        while (!g_quit && surf_ws_recv(ws, &op, rx_buf, rx_cap, &msg_len)) {
            if (op == SURF_WS_TEXT) {
                pthread_mutex_lock(&app->state_mu);
                surf_protocol_event_t ev;
                if (surf_protocol_decode_event(app->proto_ws, (const char *)rx_buf,
                                               msg_len, &ev) == SURF_PROTOCOL_OK) {
                    if (ev.kind == SURF_PROTOCOL_EVENT_VIDEO_CONFIG && ev.data.video.generation > 0) {
                        app->video_gen = ev.data.video.generation;
                        surf_input_set_surface(&app->input_state, app->video_gen);
                    }
                    surf_core_dispatch_protocol(app->core, my_gen, &ev);

                    surf_effect_t eff;
                    while (surf_core_next_effect(app->core, &eff)) {
                        if (eff.kind == SURF_EFFECT_SHOW_KEYBOARD &&
                            !app->ui.pairing_open && !app->ui.tabs_open) {
                            app->ui.kb_target = KB_TARGET_PAGE;
                            app->ui.dirty = true;
                            app->ui.needs_full_refresh = true;
                        } else if (eff.kind == SURF_EFFECT_HIDE_KEYBOARD &&
                                   app->ui.kb_target == KB_TARGET_PAGE) {
                            app->ui.kb_target = KB_TARGET_NONE;
                            app->ui.dirty = true;
                            app->ui.needs_full_refresh = true;
                        }
                    }

                    surf_snapshot_t snap;
                    if (surf_core_snapshot(app->core, &snap) == SURF_CORE_OK) {
                        chrome_ui_sync_snapshot(&app->ui, &snap);
                    }
                }
                pthread_mutex_unlock(&app->state_mu);
            } else if (op == SURF_WS_BINARY) {
                surf_frame_view_t fv;
                if (surf_frame_parse(rx_buf, msg_len, &fv) == SURF_FRAME_OK &&
                    fv.type == SURF_FRAME_TYPE_VIDEO) {
                    if (fv.encoder_generation != 0 && fv.encoder_generation != app->video_gen) {
                        pthread_mutex_lock(&app->state_mu);
                        app->video_gen = fv.encoder_generation;
                        surf_input_set_surface(&app->input_state, app->video_gen);
                        pthread_mutex_unlock(&app->state_mu);
                    }
                    surf_decoder_push_au(app->dec,
                                         fv.encoder_generation,
                                         fv.sequence,
                                         fv.source_sequence,
                                         (fv.flags & SURF_FRAME_FLAG_IDR) != 0,
                                         fv.payload,
                                         fv.payload_length);
                }
            }
        }

        pthread_mutex_lock(&app->state_mu);
        app->ws = NULL;
        app->net_connected = false;
        app->ui.connected = false;
        app->ui.dirty = true;
        pthread_mutex_unlock(&app->state_mu);
        surf_ws_close(ws);

        if (!g_quit) {
            uint8_t att = 0;
            uint32_t delay_ms = 500;
            surf_reconnect_policy_failure(&rpol, 1, mono_ms() - conn_start_ms, &att, &delay_ms);
            for (uint32_t t = 0; t < delay_ms && !g_quit; t += 100) usleep(100000);
        }
    }

    free(rx_buf);
    return NULL;
}

static void handle_chrome_action(app_ctx_t *app, const chrome_action_t *act) {
    switch (act->kind) {
        case CHROME_ACT_NAVIGATE: {
            surf_protocol_command_t cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = SURF_PROTOCOL_COMMAND_NAVIGATE;
            cmd.data.url.url = surf_string_from_cstr(act->text);
            send_command(app, &cmd);
            break;
        }
        case CHROME_ACT_BACK: send_simple_cmd(app, SURF_PROTOCOL_COMMAND_BACK); break;
        case CHROME_ACT_FORWARD: send_simple_cmd(app, SURF_PROTOCOL_COMMAND_FORWARD); break;
        case CHROME_ACT_RELOAD: send_simple_cmd(app, SURF_PROTOCOL_COMMAND_RELOAD); break;
        case CHROME_ACT_STOP: send_simple_cmd(app, SURF_PROTOCOL_COMMAND_STOP); break;
        case CHROME_ACT_TOGGLE_STAR: send_simple_cmd(app, SURF_PROTOCOL_COMMAND_BOOKMARK); break;
        case CHROME_ACT_READER_MODE: send_simple_cmd(app, SURF_PROTOCOL_COMMAND_READER); break;
        case CHROME_ACT_HOME_NEW_TAB:
        case CHROME_ACT_TAB_NEW: {
            surf_protocol_command_t cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = SURF_PROTOCOL_COMMAND_TAB;
            cmd.data.tab.action = surf_string_from_cstr("new");
            send_command(app, &cmd);
            break;
        }
        case CHROME_ACT_TAB_SELECT: {
            surf_protocol_command_t cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = SURF_PROTOCOL_COMMAND_TAB;
            cmd.data.tab.action = surf_string_from_cstr("select");
            cmd.data.tab.id = act->tab_id;
            send_command(app, &cmd);
            break;
        }
        case CHROME_ACT_TAB_CLOSE: {
            surf_protocol_command_t cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = SURF_PROTOCOL_COMMAND_TAB;
            cmd.data.tab.action = surf_string_from_cstr("close");
            cmd.data.tab.id = act->tab_id;
            send_command(app, &cmd);
            break;
        }
        case CHROME_ACT_TOGGLE_MOBILE:
            app->cfg.mobile_sites = !app->cfg.mobile_sites;
            surf_config_save(&app->cfg);
            send_toggle_cmd(app, SURF_PROTOCOL_COMMAND_MOBILE, app->cfg.mobile_sites);
            break;
        case CHROME_ACT_TOGGLE_DARK:
            app->cfg.dark_mode = !app->cfg.dark_mode;
            surf_config_save(&app->cfg);
            send_toggle_cmd(app, SURF_PROTOCOL_COMMAND_DARK, app->cfg.dark_mode);
            break;
        case CHROME_ACT_SET_DISPLAY_MODE: {
            surf_display_mode_t prev = app->cfg.display_mode;
            surf_display_mode_t next = SURF_DISPLAY_FAST;
            if (act->tab_id == 1) next = SURF_DISPLAY_CRISP;
            else if (act->tab_id == 2) next = SURF_DISPLAY_YOUTUBE;
            app->cfg.display_mode = next;
            surf_config_save(&app->cfg);
            surf_decoder_set_fast_mode(app->dec, next != SURF_DISPLAY_CRISP);
            bool prev_half = (prev != SURF_DISPLAY_CRISP);
            bool next_half = (next != SURF_DISPLAY_CRISP);
            if (prev_half != next_half) {
                send_size_cmd(app);
            }
            break;
        }
        case CHROME_ACT_TOGGLE_DITHER:
            app->cfg.dither_enabled = !app->cfg.dither_enabled;
            surf_config_save(&app->cfg);
            break;
        case CHROME_ACT_CYCLE_YT_FLASH: {
            int cur = app->cfg.yt_flash_sec;
            int next = 10;
            if (cur == 5) next = 10;
            else if (cur == 10) next = 15;
            else if (cur == 15) next = 30;
            else if (cur == 30) next = 0;
            else next = 5;
            app->cfg.yt_flash_sec = next;
            surf_config_save(&app->cfg);
            break;
        }
        case CHROME_ACT_TOGGLE_PAUSE:
            app->cfg.stream_paused = !app->cfg.stream_paused;
            if (app->session.cap_video_pause) {
                send_toggle_cmd(app, SURF_PROTOCOL_COMMAND_VIDEO, !app->cfg.stream_paused);
            }
            break;
        case CHROME_ACT_FULL_REFRESH:
            surf_disp_full_refresh(app->disp);
            break;
        case CHROME_ACT_PAGE_KEY_TEXT: {
            surf_protocol_command_t cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = SURF_PROTOCOL_COMMAND_PASTE;
            cmd.data.text.text = surf_string_from_cstr(act->text);
            send_command(app, &cmd);
            break;
        }
        case CHROME_ACT_PAGE_KEY_BACKSPACE: {
            surf_protocol_command_t cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = SURF_PROTOCOL_COMMAND_KEY;
            cmd.data.key.down = 1;
            cmd.data.key.key = surf_string_from_cstr("Backspace");
            cmd.data.key.code = surf_string_from_cstr("Backspace");
            cmd.data.key.key_code = 8;
            send_command(app, &cmd);
            cmd.data.key.down = 0;
            send_command(app, &cmd);
            break;
        }
        case CHROME_ACT_PAGE_KEY_ENTER: {
            surf_protocol_command_t cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = SURF_PROTOCOL_COMMAND_KEY;
            cmd.data.key.down = 1;
            cmd.data.key.key = surf_string_from_cstr("Enter");
            cmd.data.key.code = surf_string_from_cstr("Enter");
            cmd.data.key.key_code = 13;
            send_command(app, &cmd);
            cmd.data.key.down = 0;
            send_command(app, &cmd);
            break;
        }
        case CHROME_ACT_PAIR_START: {
            pthread_mutex_lock(&app->state_mu);
            if (!app->pair_in_flight) {
                app->pair_in_flight = true;
                snprintf(app->ui.status_banner, sizeof(app->ui.status_banner),
                         "Connecting to %s...", app->ui.pair_host_buf);
                app->ui.dirty = true;
                pthread_t pt;
                if (pthread_create(&pt, NULL, pair_worker_main, app) == 0) {
                    pthread_detach(pt);
                } else {
                    app->pair_in_flight = false;
                    snprintf(app->ui.status_banner, sizeof(app->ui.status_banner),
                             "Failed to start pairing thread");
                }
            }
            pthread_mutex_unlock(&app->state_mu);
            break;
        }
        case CHROME_ACT_PAIR_CONFIRM: {
            char err[256] = {0};
            uint16_t port = (uint16_t)strtol(app->ui.pair_port_buf, NULL, 10);
            if (port == 0) port = 18080;
            if (surf_net_pair_confirm(app->ui.pair_host_buf, port,
                                      app->pending_pair.server_id,
                                      app->pending_pair.id, err, sizeof(err))) {
                pthread_mutex_lock(&app->state_mu);
                snprintf(app->cfg.host, sizeof(app->cfg.host), "%s", app->ui.pair_host_buf);
                app->cfg.port = port;
                snprintf(app->cfg.server_id, sizeof(app->cfg.server_id), "%s",
                         app->pending_pair.server_id);
                snprintf(app->cfg.server_name, sizeof(app->cfg.server_name), "%s",
                         app->pending_pair.server_name);
                surf_crypto_device_id(app->key, app->cfg.device_id, sizeof(app->cfg.device_id));
                app->cfg.paired = true;
                surf_config_save(&app->cfg);
                app->ui.pairing_confirm_step = false;
                app->ui.pairing_open = false;
                app->ui.dirty = true;
                if (app->ws) surf_ws_shutdown(app->ws);
                pthread_mutex_unlock(&app->state_mu);
            } else {
                snprintf(app->ui.status_banner, sizeof(app->ui.status_banner), "%s", err);
                app->ui.pairing_confirm_step = false;
                app->ui.dirty = true;
            }
            break;
        }
        case CHROME_ACT_PAIR_CANCEL: {
            uint16_t port = (uint16_t)strtol(app->ui.pair_port_buf, NULL, 10);
            if (port == 0) port = 18080;
            surf_net_pair_cancel(app->ui.pair_host_buf, port,
                                 app->pending_pair.server_id, app->pending_pair.id);
            app->ui.pairing_confirm_step = false;
            app->ui.dirty = true;
            break;
        }
        case CHROME_ACT_PAIR_RESET: {
            pthread_mutex_lock(&app->state_mu);
            if (app->ws) surf_ws_shutdown(app->ws);
            surf_config_reset_pairing(&app->cfg);
            char kp[SURF_MAX_PATH_LEN + 32];
            surf_config_key_path(&app->cfg, kp, sizeof(kp));
            surf_crypto_free_key(app->key);
            app->key = surf_crypto_load_or_create_key(kp);
            app->ui.pairing_open = true;
            app->ui.pairing_confirm_step = false;
            snprintf(app->ui.status_banner, sizeof(app->ui.status_banner),
                     "Host unpaired. Enter new 6-digit code.");
            app->ui.dirty = true;
            pthread_mutex_unlock(&app->state_mu);
            break;
        }
        case CHROME_ACT_UPDATE_FROM_PC:
            /* Exit with code 42 so start.sh runs update.sh and auto-relaunches Surf */
            g_exit_code = 42;
            g_quit = 1;
            break;
        case CHROME_ACT_EXIT:
            g_exit_code = 0;
            g_quit = 1;
            break;
        default:
            break;
    }
}

static void forward_viewport_touch(app_ctx_t *app, const surf_touch_event_t *ev) {
    int vx, vy, vw, vh;
    pthread_mutex_lock(&app->state_mu);
    chrome_ui_viewport_rect(&app->ui, &vx, &vy, &vw, &vh);
    if (app->input_state.surface_generation == 0) {
        pthread_mutex_unlock(&app->state_mu);
        return;
    }
    surf_input_sample_t sample;
    surf_input_result_t r = surf_input_pointer_sample(
        &app->input_state,
        (double)(ev->x - vx), (double)(ev->y - vy),
        (double)vw, (double)vh, ev->timestamp_ns, &sample);
    pthread_mutex_unlock(&app->state_mu);
    if (r != SURF_INPUT_OK) return;

    const char *phase = "move";
    if (ev->phase == SURF_TOUCH_DOWN) phase = "start";
    else if (ev->phase == SURF_TOUCH_UP) phase = "end";
    else if (ev->phase == SURF_TOUCH_CANCEL) phase = "cancel";

    surf_protocol_touch_point_t pt;
    memset(&pt, 0, sizeof(pt));
    pt.id = ev->id;
    pt.x = sample.x;
    pt.y = sample.y;
    pt.radius_x = 0.015;
    pt.radius_y = 0.015;
    pt.force = (ev->phase == SURF_TOUCH_UP) ? 0.0 : 1.0;

    surf_protocol_command_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = SURF_PROTOCOL_COMMAND_TOUCH;
    cmd.causal.interaction_id = sample.interaction_id;
    cmd.causal.client_ns = sample.client_ns;
    cmd.data.touch.phase = surf_string_from_cstr(phase);
    cmd.data.touch.sequence = sample.sequence;
    cmd.data.touch.timestamp_ns = sample.event_ns;
    cmd.data.touch.surface = sample.surface_generation;
    cmd.data.touch.points = &pt;
    cmd.data.touch.point_count = 1;

    send_command(app, &cmd);
}

static void utf8_append(char *buf, size_t cap, const char *s) {
    size_t len = strlen(buf);
    size_t slen = strlen(s);
    if (len + slen + 1 < cap) {
        memcpy(buf + len, s, slen + 1);
    }
}

static void utf8_pop_char(char *buf) {
    size_t len = strlen(buf);
    if (len == 0) return;
    /* Step back over UTF-8 continuation bytes (10xxxxxx) */
    while (len > 0 && (((unsigned char)buf[len - 1]) & 0xC0) == 0x80) {
        len--;
    }
    if (len > 0) len--;
    buf[len] = '\0';
}

static void send_named_key(app_ctx_t *app, const char *name) {
    const char *key = name;
    const char *code = name;
    int32_t key_code = 0;

    if (strcmp(name, "BackSpace") == 0)   { key = "Backspace";  code = "Backspace";  key_code = 8;  }
    else if (strcmp(name, "Return") == 0) { key = "Enter";      code = "Enter";      key_code = 13; }
    else if (strcmp(name, "Tab") == 0)    { key = "Tab";        code = "Tab";        key_code = 9;  }
    else if (strcmp(name, "Escape") == 0) { key = "Escape";     code = "Escape";     key_code = 27; }
    else if (strcmp(name, "Left") == 0)   { key = "ArrowLeft";  code = "ArrowLeft";  key_code = 37; }
    else if (strcmp(name, "Up") == 0)     { key = "ArrowUp";    code = "ArrowUp";    key_code = 38; }
    else if (strcmp(name, "Right") == 0)  { key = "ArrowRight"; code = "ArrowRight"; key_code = 39; }
    else if (strcmp(name, "Down") == 0)   { key = "ArrowDown";  code = "ArrowDown";  key_code = 40; }
    else return;

    surf_protocol_command_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = SURF_PROTOCOL_COMMAND_KEY;
    cmd.data.key.down = 1;
    cmd.data.key.key = surf_string_from_cstr(key);
    cmd.data.key.code = surf_string_from_cstr(code);
    cmd.data.key.key_code = key_code;
    send_command(app, &cmd);
    cmd.data.key.down = 0;
    send_command(app, &cmd);
}

static void handle_svkbd_event(app_ctx_t *app, const svkbd_event_t *ev) {
    if (ev->kind == SVKBD_EV_CLOSED) {
        pthread_mutex_lock(&app->state_mu);
        if (app->ui.kb_target != KB_TARGET_NONE) {
            app->ui.kb_target = KB_TARGET_NONE;
            app->ui.dirty = true;
            app->ui.needs_full_refresh = true;
        }
        pthread_mutex_unlock(&app->state_mu);
        return;
    }

    pthread_mutex_lock(&app->state_mu);
    chrome_kb_target_t tgt = app->ui.kb_target;
    if (tgt == KB_TARGET_PAGE) {
        pthread_mutex_unlock(&app->state_mu);
        if (ev->kind == SVKBD_EV_TEXT) {
            surf_protocol_command_t cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = SURF_PROTOCOL_COMMAND_PASTE;
            cmd.data.text.text = surf_string_from_cstr(ev->value);
            send_command(app, &cmd);
        } else if (ev->kind == SVKBD_EV_KEY) {
            send_named_key(app, ev->value);
        }
        return;
    }

    char *dst = NULL;
    size_t dst_cap = 0;
    if (tgt == KB_TARGET_OMNIBOX)        { dst = app->ui.omnibox_buf;   dst_cap = sizeof(app->ui.omnibox_buf); }
    else if (tgt == KB_TARGET_PAIR_HOST) { dst = app->ui.pair_host_buf; dst_cap = sizeof(app->ui.pair_host_buf); }
    else if (tgt == KB_TARGET_PAIR_PORT) { dst = app->ui.pair_port_buf; dst_cap = sizeof(app->ui.pair_port_buf); }
    else if (tgt == KB_TARGET_PAIR_CODE) { dst = app->ui.pair_code_buf; dst_cap = sizeof(app->ui.pair_code_buf); }

    if (dst) {
        if (ev->kind == SVKBD_EV_TEXT) {
            utf8_append(dst, dst_cap, ev->value);
            app->ui.dirty = true;
        } else if (ev->kind == SVKBD_EV_KEY) {
            if (strcmp(ev->value, "BackSpace") == 0) {
                utf8_pop_char(dst);
                app->ui.dirty = true;
            } else if (strcmp(ev->value, "Return") == 0) {
                if (tgt == KB_TARGET_OMNIBOX) {
                    char url[512];
                    snprintf(url, sizeof(url), "%s", app->ui.omnibox_buf);
                    app->ui.kb_target = KB_TARGET_NONE;
                    app->ui.dirty = true;
                    app->ui.needs_full_refresh = true;
                    pthread_mutex_unlock(&app->state_mu);
                    surf_protocol_command_t cmd;
                    memset(&cmd, 0, sizeof(cmd));
                    cmd.kind = SURF_PROTOCOL_COMMAND_NAVIGATE;
                    cmd.data.url.url = surf_string_from_cstr(url);
                    send_command(app, &cmd);
                    return;
                } else {
                    app->ui.kb_target = KB_TARGET_NONE;
                    app->ui.dirty = true;
                    app->ui.needs_full_refresh = true;
                }
            } else if (strcmp(ev->value, "Escape") == 0) {
                app->ui.kb_target = KB_TARGET_NONE;
                app->ui.dirty = true;
                app->ui.needs_full_refresh = true;
            }
        }
    }
    pthread_mutex_unlock(&app->state_mu);
}

static void sync_svkbd_state(app_ctx_t *app, int sw, int sh, bool want_kb) {
    bool is_vis = svkbd_bridge_is_visible(app->svkbd);
    if (want_kb && !is_vis) {
        surf_input_set_grab(app->inp, false);
        svkbd_bridge_show(app->svkbd, sw, sh, CHROME_KB_HEIGHT);
    } else if (!want_kb && is_vis) {
        svkbd_bridge_hide(app->svkbd);
        surf_input_set_grab(app->inp, true);
        surf_disp_invalidate_rect(app->disp, 0, sh - CHROME_KB_HEIGHT - CHROME_KB_STRIP_H,
                                  sw, CHROME_KB_HEIGHT + CHROME_KB_STRIP_H);
        surf_disp_commit(app->disp, SURF_REFRESH_FULL);
    }
}

int main(int argc, char **argv) {
    const char *data_dir = (argc > 1 && argv[1][0]) ? argv[1] : SURF_DEFAULT_DATA_DIR;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    surf_net_global_init();

    app_ctx_t app;
    memset(&app, 0, sizeof(app));
    pthread_mutex_init(&app.state_mu, NULL);
    surf_input_state_init(&app.input_state);

    surf_config_init_defaults(&app.cfg, data_dir);
    surf_config_load(&app.cfg);

    char key_path[SURF_MAX_PATH_LEN + 32];
    surf_config_key_path(&app.cfg, key_path, sizeof(key_path));
    app.key = surf_crypto_load_or_create_key(key_path);
    if (!app.key) {
        fprintf(stderr, "surf-kindle: failed to initialize RSA-2048 device key\n");
        return 1;
    }
    if (app.cfg.device_id[0] == '\0') {
        surf_crypto_device_id(app.key, app.cfg.device_id, sizeof(app.cfg.device_id));
    }

    /* Initialize Surf C99 core + bounded protocol workspace (low RAM footprint for 512MB PW5) */
    surf_core_config_t core_cfg;
    surf_core_config_init(&core_cfg);
    core_cfg.max_tabs = 32;
    if (surf_core_create(&core_cfg, &app.core) != SURF_CORE_OK) {
        fprintf(stderr, "surf-kindle: surf_core_create failed\n");
        return 1;
    }

    surf_protocol_workspace_config_t ws_cfg;
    ws_cfg.token_capacity = 8192;
    ws_cfg.item_capacity = 1024;
    ws_cfg.string_capacity = 256 * 1024;
    size_t ws_mem_sz = surf_protocol_workspace_size(&ws_cfg);
    app.proto_mem = malloc(ws_mem_sz);
    if (!app.proto_mem ||
        surf_protocol_workspace_init(&app.proto_ws, app.proto_mem, ws_mem_sz, &ws_cfg) != SURF_PROTOCOL_OK) {
        fprintf(stderr, "surf-kindle: protocol workspace init failed\n");
        return 1;
    }

    app.disp = surf_disp_open();
    if (!app.disp) {
        fprintf(stderr, "surf-kindle: FBInk display open failed\n");
        return 1;
    }
    int sw = surf_disp_width(app.disp);
    int sh = surf_disp_height(app.disp);

    app.inp = surf_input_open(sw, sh, true);
    app.svkbd = svkbd_bridge_create();
    chrome_ui_init(&app.ui, sw, sh, &app.cfg);

    app.dec = surf_decoder_create(app.cfg.display_mode != SURF_DISPLAY_CRISP,
                                  on_decoder_req_keyframe, &app);
    if (!app.dec) {
        fprintf(stderr, "surf-kindle: H.264 decoder init failed\n");
        return 1;
    }

    /* Start background network / WebSocket thread */
    if (pthread_create(&app.net_thread, NULL, net_thread_main, &app) == 0) {
        app.net_thread_started = true;
    }

    /* Initial splash / UI render with full clean GC16 refresh */
    surf_disp_clear(app.disp, 0xFF);
    chrome_ui_render(&app.ui, app.disp, &app.cfg);
    surf_disp_full_refresh(app.disp);
    sync_svkbd_state(&app, sw, sh, app.ui.kb_target != KB_TARGET_NONE);

    /* Allocate single reusable frame copy buffer (max 1236 * 1648 = 2MB) */
    size_t frame_cap = (size_t)sw * (size_t)sh;
    uint8_t *frame_buf = malloc(frame_cap);
    uint64_t last_frame_id = 0;
    bool have_last_frame = false;
    int last_frame_w = 0, last_frame_h = 0;

    /* Smart E-Ink Refresh Pacing State */
    uint64_t last_commit_ms = mono_ms();
    uint64_t last_motion_ms = 0;
    uint64_t last_video_change_ms = 0;
    uint64_t last_yt_flash_ms = mono_ms();
    uint64_t last_stats_ms = mono_ms();
    bool need_settle_gc16 = false;
    int quality_commits = 0;

    while (!g_quit) {
        /* Bypass input poll latency in YouTube mode for maximum video responsiveness */
        int poll_ms = (app.cfg.display_mode == SURF_DISPLAY_YOUTUBE) ? 4 : 16;
        surf_touch_event_t evs[16];
        int nev = surf_input_poll(app.inp, poll_ms, evs, 16);

        bool ui_tapped = false;
        for (int i = 0; i < nev; i++) {
            chrome_action_t act;
            pthread_mutex_lock(&app.state_mu);
            bool consumed = chrome_ui_handle_touch(&app.ui, &evs[i], &act);
            pthread_mutex_unlock(&app.state_mu);

            if (consumed) {
                ui_tapped = true;
                if (act.kind != CHROME_ACT_NONE) {
                    handle_chrome_action(&app, &act);
                }
            } else {
                last_motion_ms = mono_ms();
                forward_viewport_touch(&app, &evs[i]);
            }
        }

        /* Poll svkbd-mobile-intl stdout pipe for real keyboard input */
        if (svkbd_bridge_is_visible(app.svkbd)) {
            svkbd_event_t kbevs[16];
            int nk = svkbd_bridge_poll(app.svkbd, kbevs, 16);
            for (int i = 0; i < nk; i++) {
                handle_svkbd_event(&app, &kbevs[i]);
            }
        }

        uint64_t now = mono_ms();
        bool have_new_video = false;
        surf_decoded_frame_t meta;

        if (!app.cfg.stream_paused && frame_buf &&
            surf_decoder_acquire_latest(app.dec, last_frame_id, frame_buf, frame_cap, &meta)) {
            last_frame_id = meta.frame_id;
            last_frame_w = meta.width;
            last_frame_h = meta.height;
            have_last_frame = true;
            have_new_video = true;
        }

        pthread_mutex_lock(&app.state_mu);
        bool ui_dirty = app.ui.dirty;
        bool ui_full_req = app.ui.needs_full_refresh;
        app.ui.dirty = false;
        app.ui.needs_full_refresh = false;
        chrome_ui_state_t ui_snap = app.ui;
        surf_kindle_config_t cfg_snap = app.cfg;
        uint64_t cur_conn_gen = app.conn_gen;
        pthread_mutex_unlock(&app.state_mu);

        bool kb_open = (ui_snap.kb_target != KB_TARGET_NONE);
        bool kb_was_open = svkbd_bridge_is_visible(app.svkbd);
        if (kb_open != kb_was_open) {
            if (!kb_open) {
                /* Hide svkbd first so the full-screen refresh reclaims bottom 460px */
                sync_svkbd_state(&app, sw, sh, false);
            }
        }
        int fb_max_y = kb_open ? (sh - CHROME_KB_HEIGHT) : sh;

        int vx, vy, vw, vh;
        chrome_ui_viewport_rect(&ui_snap, &vx, &vy, &vw, &vh);

        /* Always composite opaque background (cached web frame or solid white)
         * before drawing Chrome UI so menus never appear transparent
         * or leave ghosted pixels behind when closed. */
        if (ui_dirty || have_new_video) {
            if (!ui_snap.pairing_open && !ui_snap.tabs_open) {
                if (have_last_frame) {
                    surf_disp_blit_y8(app.disp, frame_buf, last_frame_w, last_frame_h,
                                      vx, vy, vw, vh);
                } else {
                    surf_disp_fill_rect(app.disp, vx, vy, vw, vh, 0xFF);
                }
            }
            chrome_ui_render(&ui_snap, app.disp, &cfg_snap);
        }

        /* Strict E-Ink Refresh Policy (clipped above svkbd when open):
         * - App Menu, Refresh Popup, Tabs, Pairing transitions -> FULL GC16 refresh
         * - Keystrokes & toolbar updates -> Lab126 Regal (REAGL, zero flash)
         * - Crisp Mode   -> Lab126 Regal (REAGL), periodic GC16 flash every N updates
         * - Fast 2x Mode -> A2 (+ optional Bayer dither) on motion, REAGL settle when still
         * - YouTube Mode -> zero-throttle A2 (+ Bayer dither), periodic flash every N sec,
         *                   and automatic REAGL static settle once video/page is still */
        bool actively_moving = (now - last_motion_ms) < 320;
        uint64_t since_commit = now - last_commit_ms;
        bool overlay_open = ui_snap.menu_open || ui_snap.refresh_menu_open ||
                            ui_snap.tabs_open || ui_snap.pairing_open;

        if (ui_full_req) {
            if (kb_open) {
                surf_disp_invalidate_rect(app.disp, 0, 0, sw, fb_max_y);
                surf_disp_commit_clipped(app.disp, SURF_REFRESH_FULL, fb_max_y);
            } else {
                surf_disp_full_refresh(app.disp);
            }
            last_commit_ms = now;
            last_yt_flash_ms = now;
            need_settle_gc16 = false;
        } else if (ui_tapped || ui_dirty) {
            /* Keystrokes & toolbar updates use Lab126 REAGL (crisp, zero black flash);
             * major overlay transitions already set ui_full_req above. */
            if (surf_disp_commit_clipped(app.disp, SURF_REFRESH_REAGL, fb_max_y)) {
                last_commit_ms = now;
                need_settle_gc16 = false;
            }
        } else if (have_new_video && !overlay_open) {
            surf_display_mode_t dmode = cfg_snap.display_mode;
            surf_refresh_kind_t fast_rk = cfg_snap.dither_enabled
                ? SURF_REFRESH_FAST_DITHER : SURF_REFRESH_FAST;

            if (dmode == SURF_DISPLAY_YOUTUBE) {
                /* Bypass every slowdown: push every changed frame immediately! */
                bool due_yt_flash = (cfg_snap.yt_flash_sec > 0) &&
                    need_settle_gc16 &&
                    (now - last_yt_flash_ms >= (uint64_t)cfg_snap.yt_flash_sec * 1000u);

                if (due_yt_flash) {
                    surf_disp_invalidate_rect(app.disp, vx, vy, vw, vh);
                    surf_disp_commit_clipped(app.disp, SURF_REFRESH_FULL, fb_max_y);
                    last_commit_ms = now;
                    last_yt_flash_ms = now;
                    last_video_change_ms = now;
                    need_settle_gc16 = false;
                } else if (surf_disp_commit_clipped(app.disp, fast_rk, fb_max_y)) {
                    last_commit_ms = now;
                    last_video_change_ms = now;
                    need_settle_gc16 = true;
                    pthread_mutex_lock(&app.state_mu);
                    surf_core_present_frame(app.core, cur_conn_gen,
                                            meta.encoder_generation, meta.source_sequence);
                    pthread_mutex_unlock(&app.state_mu);
                }
            } else if (dmode == SURF_DISPLAY_CRISP) {
                /* Crisp 300 PPI: use Lab126 Regal (WFM_REAGL) for zero-flash crispness,
                 * and only do a full flashing GC16 sweep every N updates to clear deep ghosting. */
                if (since_commit >= 180u) {
                    surf_refresh_kind_t rk = SURF_REFRESH_REAGL;
                    quality_commits++;
                    if (quality_commits >= cfg_snap.full_refresh_every) {
                        rk = SURF_REFRESH_FULL;
                        quality_commits = 0;
                    }
                    if (surf_disp_commit_clipped(app.disp, rk, fb_max_y)) {
                        last_commit_ms = now;
                        last_video_change_ms = now;
                        need_settle_gc16 = false;
                        pthread_mutex_lock(&app.state_mu);
                        surf_core_present_frame(app.core, cur_conn_gen,
                                                meta.encoder_generation, meta.source_sequence);
                        pthread_mutex_unlock(&app.state_mu);
                    }
                }
            } else {
                /* Fast 2x Browse Mode */
                uint64_t min_interval = actively_moving ? 80u : 160u;
                if (since_commit >= min_interval) {
                    surf_refresh_kind_t rk = actively_moving ? fast_rk : SURF_REFRESH_REAGL;
                    if (rk == SURF_REFRESH_REAGL) {
                        quality_commits++;
                        if (quality_commits >= cfg_snap.full_refresh_every) {
                            rk = SURF_REFRESH_FULL;
                            quality_commits = 0;
                        }
                    }
                    if (surf_disp_commit_clipped(app.disp, rk, fb_max_y)) {
                        last_commit_ms = now;
                        last_video_change_ms = now;
                        need_settle_gc16 = (rk == fast_rk);
                        pthread_mutex_lock(&app.state_mu);
                        surf_core_present_frame(app.core, cur_conn_gen,
                                                meta.encoder_generation, meta.source_sequence);
                        pthread_mutex_unlock(&app.state_mu);
                    }
                }
            }
        } else if (need_settle_gc16 && !overlay_open && !actively_moving &&
                   (now - last_video_change_ms) >= 500u) {
            /* Everything is still: upgrade dithered A2 viewport using Lab126 Regal (no black flash!) */
            need_settle_gc16 = false;
            surf_disp_invalidate_rect(app.disp, vx, vy, vw, vh);
            surf_disp_commit_clipped(app.disp, SURF_REFRESH_REAGL, fb_max_y);
            last_commit_ms = now;
            last_yt_flash_ms = now;
        }

        if (kb_open && !kb_was_open) {
            /* Spawn svkbd AFTER FBInk finishes drawing the upper canvas so it sits cleanly on top */
            sync_svkbd_state(&app, sw, sh, true);
        }

        /* Periodic media-stats heartbeat (~2s) for Surf adaptive encoder */
        if (now - last_stats_ms >= 2000u && app.net_connected) {
            last_stats_ms = now;
            surf_decoder_stats_t st;
            surf_decoder_get_stats(app.dec, &st);
            surf_protocol_command_t mcmd;
            memset(&mcmd, 0, sizeof(mcmd));
            mcmd.kind = SURF_PROTOCOL_COMMAND_MEDIA_STATS;
            mcmd.causal.client_ns = mono_ns();
            mcmd.data.media_stats.renderer = surf_string_from_cstr("fbink-pw5");
            mcmd.data.media_stats.renderer_ms = st.avg_decode_ms;
            mcmd.data.media_stats.queue_depth = st.queue_depth;
            mcmd.data.media_stats.decode_errors = (int32_t)st.decode_errors;
            send_command(&app, &mcmd);
        }
    }

    /* Clean shutdown */
    svkbd_bridge_destroy(app.svkbd);
    pthread_mutex_lock(&app.state_mu);
    if (app.ws) surf_ws_shutdown(app.ws);
    pthread_mutex_unlock(&app.state_mu);

    if (app.net_thread_started) pthread_join(app.net_thread, NULL);
    free(frame_buf);
    surf_decoder_destroy(app.dec);
    surf_input_close(app.inp);
    surf_disp_close(app.disp);
    surf_core_destroy(app.core);
    free(app.proto_mem);
    surf_crypto_free_key(app.key);
    pthread_mutex_destroy(&app.state_mu);
    return g_exit_code;
}
