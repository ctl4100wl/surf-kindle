#ifndef SURF_KINDLE_NET_H
#define SURF_KINDLE_NET_H

#include "config.h"
#include "crypto.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct surf_server_info {
    char name[128];
    char server_id[128];       /* SHA-256 hex leaf cert fingerprint */
    char version[64];
    int compat_version;
    bool pairing_open;
} surf_server_info_t;

typedef struct surf_pair_pending {
    char id[128];
    char phrase[256];
    char server_id[128];
    char server_name[128];
} surf_pair_pending_t;

typedef struct surf_auth_session {
    char cookie[512];
    char ws_ticket[128];
    bool cap_hidpi;
    bool cap_natural_orientation;
    bool cap_video_pause;
    bool cap_browser_setup;
    bool cap_pointer_input;
} surf_auth_session_t;

typedef struct surf_ws surf_ws_t;

typedef enum surf_ws_opcode {
    SURF_WS_TEXT   = 0x1,
    SURF_WS_BINARY = 0x2,
    SURF_WS_CLOSE  = 0x8,
    SURF_WS_PING   = 0x9,
    SURF_WS_PONG   = 0xA
} surf_ws_opcode_t;

/* Initialize OpenSSL global state (call once at startup). */
void surf_net_global_init(void);

/* Step 1 of pairing: fetch /api/v1/server and verify TLS leaf cert matches reported serverID. */
bool surf_net_probe_server(const char *host, uint16_t port,
                           surf_server_info_t *out_info,
                           char *err_buf, size_t err_cap);

/* Step 2 of pairing: POST /api/v1/pairing/request with 6-digit code & RSA-2048 SPKI PEM. */
bool surf_net_pair_request(const char *host, uint16_t port,
                           const char *expected_server_id,
                           const char *device_name,
                           const surf_device_key_t *key,
                           const char *code,
                           surf_pair_pending_t *out_pending,
                           char *err_buf, size_t err_cap);

/* Step 3 of pairing: POST /api/v1/pairing/confirm/{id} + ack/{id}. */
bool surf_net_pair_confirm(const char *host, uint16_t port,
                           const char *expected_server_id,
                           const char *pair_id,
                           char *err_buf, size_t err_cap);

void surf_net_pair_cancel(const char *host, uint16_t port,
                          const char *expected_server_id,
                          const char *pair_id);

/* Authenticated session: challenge -> RSA sign -> cookie -> /api/v1/config -> WS ticket. */
bool surf_net_authenticate(const surf_kindle_config_t *cfg,
                           const surf_device_key_t *key,
                           surf_auth_session_t *out_session,
                           char *err_buf, size_t err_cap);

/* Open pinned-TLS WebSocket to /api/v1/ws?ticket=...&cv=1. */
surf_ws_t *surf_ws_connect(const surf_kindle_config_t *cfg,
                           const surf_auth_session_t *session,
                           char *err_buf, size_t err_cap);

/* Thread-safe send of a masked client text frame. */
bool surf_ws_send_text(surf_ws_t *ws, const char *text, size_t len);

/* Blocking read of next complete text or binary message (handles ping/pong automatically).
 * Returns true on message received; false on close/error/shutdown. */
bool surf_ws_recv(surf_ws_t *ws, surf_ws_opcode_t *out_opcode,
                  uint8_t *buf, size_t buf_cap, size_t *out_len);

/* Unblocks any pending surf_ws_recv() and closes the TLS connection. */
void surf_ws_shutdown(surf_ws_t *ws);
void surf_ws_close(surf_ws_t *ws);

#endif
