#include "net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define SURF_NET_MAX_HTTP_BODY (256 * 1024)
#define SURF_WS_MAX_PAYLOAD    (2 * 1024 * 1024)

struct surf_ws {
    int sock;
    SSL_CTX *ctx;
    SSL *ssl;
    pthread_mutex_t write_mu;
    volatile int closed;
};

void surf_net_global_init(void) {
    SSL_library_init();
    SSL_load_error_strings();
    OpenSSL_add_all_algorithms();
}

static void set_err(char *buf, size_t cap, const char *msg) {
    if (buf && cap > 0) {
        snprintf(buf, cap, "%s", msg ? msg : "unknown error");
    }
}

static int tcp_connect_timeout(const char *host, uint16_t port, int timeout_sec) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET; /* Prefer IPv4 LAN on Kindle PW5 to avoid slow IPv6 timeouts */
    hints.ai_socktype = SOCK_STREAM;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
        hints.ai_family = AF_UNSPEC;
        if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
            return -1;
        }
    }

    int fd = -1;
    for (struct addrinfo *p = res; p; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;

        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        int rc = connect(fd, p->ai_addr, p->ai_addrlen);
        if (rc < 0 && errno == EINPROGRESS) {
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, timeout_sec * 1000);
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            if (pr > 0 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                rc = 0;
            } else {
                rc = -1;
            }
        }

        if (rc == 0) {
            if (flags >= 0) fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
            struct timeval tv;
            tv.tv_sec = timeout_sec;
            tv.tv_usec = 0;
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

typedef struct tls_conn {
    int sock;
    SSL_CTX *ctx;
    SSL *ssl;
    char peer_fp[65];
} tls_conn_t;

static bool tls_open(tls_conn_t *c, const char *host, uint16_t port,
                     const char *expected_fp, int timeout_sec,
                     char *err_buf, size_t err_cap) {
    memset(c, 0, sizeof(*c));
    c->sock = tcp_connect_timeout(host, port, timeout_sec);
    if (c->sock < 0) {
        set_err(err_buf, err_cap, "Cannot connect to Surf host (check IP/port & Wi-Fi)");
        return false;
    }

    c->ctx = SSL_CTX_new(TLS_client_method());
    if (!c->ctx) {
        close(c->sock);
        set_err(err_buf, err_cap, "SSL_CTX_new failed");
        return false;
    }

    /* Per Surf security spec: disable TLS session resumption so cert is always pinned. */
    SSL_CTX_set_session_cache_mode(c->ctx, SSL_SESS_CACHE_OFF);
    SSL_CTX_set_options(c->ctx, SSL_OP_NO_TICKET);
    SSL_CTX_set_min_proto_version(c->ctx, TLS1_2_VERSION);
    SSL_CTX_set_verify(c->ctx, SSL_VERIFY_NONE, NULL); /* We pin the leaf SHA-256 directly */

    c->ssl = SSL_new(c->ctx);
    if (!c->ssl) {
        SSL_CTX_free(c->ctx);
        close(c->sock);
        set_err(err_buf, err_cap, "SSL_new failed");
        return false;
    }

    SSL_set_tlsext_host_name(c->ssl, host);
    SSL_set_fd(c->ssl, c->sock);

    if (SSL_connect(c->ssl) != 1) {
        SSL_free(c->ssl);
        SSL_CTX_free(c->ctx);
        close(c->sock);
        set_err(err_buf, err_cap, "TLS handshake failed");
        return false;
    }

    X509 *cert = SSL_get_peer_certificate(c->ssl);
    if (!cert) {
        SSL_free(c->ssl);
        SSL_CTX_free(c->ctx);
        close(c->sock);
        set_err(err_buf, err_cap, "Host presented no TLS certificate");
        return false;
    }

    uint8_t fp_raw[SHA256_DIGEST_LENGTH];
    unsigned int fp_len = 0;
    X509_digest(cert, EVP_sha256(), fp_raw, &fp_len);
    X509_free(cert);
    surf_hex_lower(fp_raw, SHA256_DIGEST_LENGTH, c->peer_fp);

    if (expected_fp && expected_fp[0] != '\0') {
        if (strcasecmp(c->peer_fp, expected_fp) != 0) {
            SSL_free(c->ssl);
            SSL_CTX_free(c->ctx);
            close(c->sock);
            set_err(err_buf, err_cap, "Server identity changed (TLS fingerprint mismatch)");
            return false;
        }
    }

    return true;
}

static void tls_close(tls_conn_t *c) {
    if (c->ssl) {
        SSL_shutdown(c->ssl);
        SSL_free(c->ssl);
        c->ssl = NULL;
    }
    if (c->ctx) {
        SSL_CTX_free(c->ctx);
        c->ctx = NULL;
    }
    if (c->sock >= 0) {
        close(c->sock);
        c->sock = -1;
    }
}

static bool ssl_write_all(SSL *ssl, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    size_t sent = 0;
    while (sent < len) {
        int n = SSL_write(ssl, p + sent, (int)(len - sent));
        if (n <= 0) return false;
        sent += (size_t)n;
    }
    return true;
}

static bool ssl_read_exact(SSL *ssl, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        int n = SSL_read(ssl, buf + got, (int)(len - got));
        if (n <= 0) return false;
        got += (size_t)n;
    }
    return true;
}

/* Minimal JSON string field extractor for simple flat API responses. */
static bool json_extract_string(const char *json, const char *key, char *out, size_t out_cap) {
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p != '"') return false;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < out_cap) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'n') out[i++] = '\n';
            else if (*p == 'r') out[i++] = '\r';
            else if (*p == 't') out[i++] = '\t';
            else out[i++] = *p;
            p++;
        } else {
            out[i++] = *p++;
        }
    }
    out[i] = '\0';
    return true;
}

static bool json_extract_bool(const char *json, const char *key, bool *out) {
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (strncmp(p, "true", 4) == 0) { *out = true; return true; }
    if (strncmp(p, "false", 5) == 0) { *out = false; return true; }
    return false;
}

static bool json_extract_int(const char *json, const char *key, int *out) {
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return false;
    *out = (int)v;
    return true;
}

static void json_escape(const char *in, char *out, size_t out_cap) {
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 2 < out_cap; i++) {
        char c = in[i];
        if (c == '"' || c == '\\') {
            out[j++] = '\\';
            out[j++] = c;
        } else if (c == '\n') {
            out[j++] = '\\';
            out[j++] = 'n';
        } else if (c == '\r') {
            out[j++] = '\\';
            out[j++] = 'r';
        } else {
            out[j++] = c;
        }
    }
    out[j] = '\0';
}

typedef struct http_resp {
    int status;
    char set_cookie[512];
    char *body;
    size_t body_len;
    char peer_fp[65];
} http_resp_t;

static bool https_request(const char *host, uint16_t port,
                          const char *expected_fp,
                          const char *method, const char *path,
                          const char *cookie, const char *json_body,
                          http_resp_t *out, char *err_buf, size_t err_cap) {
    memset(out, 0, sizeof(*out));
    tls_conn_t c;
    if (!tls_open(&c, host, port, expected_fp, 4, err_buf, err_cap)) {
        return false;
    }
    snprintf(out->peer_fp, sizeof(out->peer_fp), "%s", c.peer_fp);

    size_t body_len = json_body ? strlen(json_body) : 0;
    char req_hdr[2048];
    int hdr_len = snprintf(req_hdr, sizeof(req_hdr),
        "%s %s HTTP/1.1\r\n"
        "Host: %s:%u\r\n"
        "User-Agent: SurfKindlePW5/%s\r\n"
        "Connection: close\r\n"
        "%s%s%s"
        "%s"
        "Content-Length: %zu\r\n"
        "\r\n",
        method, path, host, (unsigned)port, SURF_KINDLE_VERSION,
        (cookie && cookie[0]) ? "Cookie: " : "",
        (cookie && cookie[0]) ? cookie : "",
        (cookie && cookie[0]) ? "\r\n" : "",
        json_body ? "Content-Type: application/json\r\n" : "",
        body_len);

    bool ok = ssl_write_all(c.ssl, req_hdr, (size_t)hdr_len);
    if (ok && body_len > 0) {
        ok = ssl_write_all(c.ssl, json_body, body_len);
    }
    if (!ok) {
        tls_close(&c);
        set_err(err_buf, err_cap, "HTTPS write failed");
        return false;
    }

    size_t cap = 4096, len = 0;
    char *raw = malloc(cap);
    if (!raw) {
        tls_close(&c);
        set_err(err_buf, err_cap, "Out of memory");
        return false;
    }

    for (;;) {
        if (len + 2048 >= cap) {
            if (cap >= SURF_NET_MAX_HTTP_BODY) break;
            cap *= 2;
            char *nb = realloc(raw, cap);
            if (!nb) break;
            raw = nb;
        }
        int n = SSL_read(c.ssl, raw + len, (int)(cap - len - 1));
        if (n <= 0) break;
        len += (size_t)n;
    }
    raw[len] = '\0';
    tls_close(&c);

    char *hdr_end = strstr(raw, "\r\n\r\n");
    if (!hdr_end) {
        free(raw);
        set_err(err_buf, err_cap, "Malformed HTTP response");
        return false;
    }
    *hdr_end = '\0';
    char *body_start = hdr_end + 4;

    if (sscanf(raw, "HTTP/%*d.%*d %d", &out->status) != 1) {
        free(raw);
        set_err(err_buf, err_cap, "Invalid HTTP status line");
        return false;
    }

    /* Extract Set-Cookie: surf_device=... */
    const char *sc = strstr(raw, "Set-Cookie:");
    if (!sc) sc = strstr(raw, "set-cookie:");
    if (sc) {
        sc += 11;
        while (*sc == ' ') sc++;
        const char *semi = strchr(sc, ';');
        const char *eol = strstr(sc, "\r\n");
        const char *end = (semi && (!eol || semi < eol)) ? semi : eol;
        size_t clen = end ? (size_t)(end - sc) : strlen(sc);
        if (clen >= sizeof(out->set_cookie)) clen = sizeof(out->set_cookie) - 1;
        memcpy(out->set_cookie, sc, clen);
        out->set_cookie[clen] = '\0';
    }

    out->body_len = len - (size_t)(body_start - raw);
    out->body = malloc(out->body_len + 1);
    if (out->body) {
        memcpy(out->body, body_start, out->body_len);
        out->body[out->body_len] = '\0';
    }
    free(raw);
    return true;
}

bool surf_net_probe_server(const char *host, uint16_t port,
                           surf_server_info_t *out_info,
                           char *err_buf, size_t err_cap) {
    memset(out_info, 0, sizeof(*out_info));
    http_resp_t resp;
    if (!https_request(host, port, NULL, "GET", "/api/v1/server",
                       NULL, NULL, &resp, err_buf, err_cap)) {
        return false;
    }
    if (resp.status != 200 || !resp.body) {
        snprintf(err_buf, err_cap, "Server probe HTTP %d", resp.status);
        free(resp.body);
        return false;
    }

    json_extract_string(resp.body, "name", out_info->name, sizeof(out_info->name));
    json_extract_string(resp.body, "serverID", out_info->server_id, sizeof(out_info->server_id));
    json_extract_string(resp.body, "version", out_info->version, sizeof(out_info->version));
    json_extract_int(resp.body, "compatibilityVersion", &out_info->compat_version);
    json_extract_bool(resp.body, "pairing", &out_info->pairing_open);
    free(resp.body);

    if (strcasecmp(out_info->server_id, resp.peer_fp) != 0) {
        set_err(err_buf, err_cap, "Server ID does not match TLS certificate fingerprint");
        return false;
    }
    return true;
}

bool surf_net_pair_request(const char *host, uint16_t port,
                           const char *expected_server_id,
                           const char *device_name,
                           const surf_device_key_t *key,
                           const char *code,
                           surf_pair_pending_t *out_pending,
                           char *err_buf, size_t err_cap) {
    memset(out_pending, 0, sizeof(*out_pending));
    char pub_b64[2048], name_esc[256], body[4096];
    if (!surf_crypto_public_key_b64url(key, pub_b64, sizeof(pub_b64))) {
        set_err(err_buf, err_cap, "Failed to export RSA-2048 public key");
        return false;
    }
    json_escape(device_name, name_esc, sizeof(name_esc));
    snprintf(body, sizeof(body),
             "{\"deviceName\":\"%s\",\"publicKey\":\"%s\",\"code\":\"%s\"}",
             name_esc, pub_b64, code);

    http_resp_t resp;
    if (!https_request(host, port, expected_server_id, "POST", "/api/v1/pairing/request",
                       NULL, body, &resp, err_buf, err_cap)) {
        return false;
    }
    if (resp.status != 201 && resp.status != 200) {
        snprintf(err_buf, err_cap, "Pair failed (%d): %.120s",
                 resp.status, resp.body ? resp.body : "");
        free(resp.body);
        return false;
    }

    json_extract_string(resp.body, "id", out_pending->id, sizeof(out_pending->id));
    json_extract_string(resp.body, "phrase", out_pending->phrase, sizeof(out_pending->phrase));
    snprintf(out_pending->server_id, sizeof(out_pending->server_id), "%s", expected_server_id);
    free(resp.body);
    return out_pending->id[0] != '\0';
}

bool surf_net_pair_confirm(const char *host, uint16_t port,
                           const char *expected_server_id,
                           const char *pair_id,
                           char *err_buf, size_t err_cap) {
    char path[256];
    snprintf(path, sizeof(path), "/api/v1/pairing/confirm/%s", pair_id);
    http_resp_t resp;
    if (!https_request(host, port, expected_server_id, "POST", path,
                       NULL, "{}", &resp, err_buf, err_cap)) {
        return false;
    }
    bool paired = false;
    if (resp.status == 200 && resp.body) {
        json_extract_bool(resp.body, "paired", &paired);
    }
    free(resp.body);
    if (!paired) {
        set_err(err_buf, err_cap, "Host did not finalize pairing");
        return false;
    }

    snprintf(path, sizeof(path), "/api/v1/pairing/ack/%s", pair_id);
    if (https_request(host, port, expected_server_id, "POST", path,
                      NULL, "{}", &resp, NULL, 0)) {
        free(resp.body);
    }
    return true;
}

void surf_net_pair_cancel(const char *host, uint16_t port,
                          const char *expected_server_id,
                          const char *pair_id) {
    char path[256];
    snprintf(path, sizeof(path), "/api/v1/pairing/cancel/%s", pair_id);
    http_resp_t resp;
    if (https_request(host, port, expected_server_id, "POST", path,
                      NULL, "{}", &resp, NULL, 0)) {
        free(resp.body);
    }
}

bool surf_net_authenticate(const surf_kindle_config_t *cfg,
                           const surf_device_key_t *key,
                           surf_auth_session_t *out_session,
                           char *err_buf, size_t err_cap) {
    memset(out_session, 0, sizeof(*out_session));

    /* 1. Request challenge */
    char body[512];
    snprintf(body, sizeof(body), "{\"deviceID\":\"%s\"}", cfg->device_id);
    http_resp_t resp;
    if (!https_request(cfg->host, cfg->port, cfg->server_id,
                       "POST", "/api/v1/auth/challenge",
                       NULL, body, &resp, err_buf, err_cap)) {
        return false;
    }
    if (resp.status != 200 || !resp.body) {
        snprintf(err_buf, err_cap, "Auth challenge rejected (%d) - re-pair device", resp.status);
        free(resp.body);
        return false;
    }
    char ch_id[128] = {0}, nonce[256] = {0};
    json_extract_string(resp.body, "id", ch_id, sizeof(ch_id));
    json_extract_string(resp.body, "nonce", nonce, sizeof(nonce));
    free(resp.body);

    /* 2. Sign challenge with RSA-2048 private key */
    char sig_b64url[512] = {0};
    if (!surf_crypto_sign_challenge(key, cfg->server_id, cfg->device_id,
                                    ch_id, nonce, sig_b64url, sizeof(sig_b64url))) {
        set_err(err_buf, err_cap, "RSA challenge signing failed");
        return false;
    }

    /* 3. Complete challenge -> obtain surf_device cookie */
    char comp_body[1024];
    snprintf(comp_body, sizeof(comp_body),
             "{\"challengeID\":\"%s\",\"signature\":\"%s\"}", ch_id, sig_b64url);
    if (!https_request(cfg->host, cfg->port, cfg->server_id,
                       "POST", "/api/v1/auth/complete",
                       NULL, comp_body, &resp, err_buf, err_cap)) {
        return false;
    }
    if ((resp.status != 204 && resp.status != 200) || resp.set_cookie[0] == '\0') {
        snprintf(err_buf, err_cap, "Auth complete failed (%d)", resp.status);
        free(resp.body);
        return false;
    }
    snprintf(out_session->cookie, sizeof(out_session->cookie), "%s", resp.set_cookie);
    free(resp.body);

    /* 4. Fetch /api/v1/config?cv=1&av=... -> single-use WS ticket & caps */
    char cfg_path[256];
    snprintf(cfg_path, sizeof(cfg_path), "/api/v1/config?cv=%d&av=%s",
             SURF_KINDLE_COMPAT_VER, SURF_KINDLE_VERSION);
    if (!https_request(cfg->host, cfg->port, cfg->server_id,
                       "GET", cfg_path, out_session->cookie, NULL, &resp, err_buf, err_cap)) {
        return false;
    }
    if (resp.status != 200 || !resp.body) {
        snprintf(err_buf, err_cap, "Config fetch failed (%d)", resp.status);
        free(resp.body);
        return false;
    }

    json_extract_string(resp.body, "ticket", out_session->ws_ticket, sizeof(out_session->ws_ticket));
    out_session->cap_hidpi = (strstr(resp.body, "\"hidpi\"") != NULL);
    out_session->cap_natural_orientation = (strstr(resp.body, "\"natural-orientation\"") != NULL);
    out_session->cap_video_pause = (strstr(resp.body, "\"video-pause\"") != NULL);
    out_session->cap_browser_setup = (strstr(resp.body, "\"browser-setup\"") != NULL);
    out_session->cap_pointer_input = (strstr(resp.body, "\"pointer-input\"") != NULL);
    free(resp.body);

    if (out_session->ws_ticket[0] == '\0') {
        set_err(err_buf, err_cap, "No WebSocket ticket in config response");
        return false;
    }
    return true;
}

surf_ws_t *surf_ws_connect(const surf_kindle_config_t *cfg,
                           const surf_auth_session_t *session,
                           char *err_buf, size_t err_cap) {
    tls_conn_t c;
    if (!tls_open(&c, cfg->host, cfg->port, cfg->server_id, 10, err_buf, err_cap)) {
        return NULL;
    }

    uint8_t nonce[16];
    RAND_bytes(nonce, sizeof(nonce));
    char ws_key[64];
    surf_base64_encode(nonce, sizeof(nonce), ws_key, sizeof(ws_key));

    char req[1024];
    int n = snprintf(req, sizeof(req),
        "GET /api/v1/ws?ticket=%s&cv=%d HTTP/1.1\r\n"
        "Host: %s:%u\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "Cookie: %s\r\n"
        "\r\n",
        session->ws_ticket, SURF_KINDLE_COMPAT_VER,
        cfg->host, (unsigned)cfg->port, ws_key, session->cookie);

    if (!ssl_write_all(c.ssl, req, (size_t)n)) {
        tls_close(&c);
        set_err(err_buf, err_cap, "WebSocket upgrade write failed");
        return NULL;
    }

    /* Read upgrade headers byte-by-byte until \r\n\r\n so we don't consume WS frame bytes */
    char hdr[2048];
    size_t hlen = 0;
    while (hlen + 1 < sizeof(hdr)) {
        int r = SSL_read(c.ssl, hdr + hlen, 1);
        if (r <= 0) {
            tls_close(&c);
            set_err(err_buf, err_cap, "WebSocket upgrade read failed");
            return NULL;
        }
        hlen++;
        if (hlen >= 4 &&
            hdr[hlen - 4] == '\r' && hdr[hlen - 3] == '\n' &&
            hdr[hlen - 2] == '\r' && hdr[hlen - 1] == '\n') {
            break;
        }
    }
    hdr[hlen] = '\0';
    if (strstr(hdr, " 101 ") == NULL) {
        tls_close(&c);
        set_err(err_buf, err_cap, "WebSocket upgrade rejected (expected 101)");
        return NULL;
    }

    /* Clear receive timeout for long-lived streaming WS (use 15s for liveness) */
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    setsockopt(c.sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    surf_ws_t *ws = calloc(1, sizeof(*ws));
    if (!ws) {
        tls_close(&c);
        return NULL;
    }
    ws->sock = c.sock;
    ws->ctx = c.ctx;
    ws->ssl = c.ssl;
    pthread_mutex_init(&ws->write_mu, NULL);
    return ws;
}

static bool ws_send_frame(surf_ws_t *ws, uint8_t opcode, const uint8_t *payload, size_t len) {
    if (!ws || ws->closed) return false;
    uint8_t mask[4];
    RAND_bytes(mask, 4);

    uint8_t hdr[14];
    size_t hlen = 0;
    hdr[hlen++] = (uint8_t)(0x80 | (opcode & 0x0F));
    if (len < 126) {
        hdr[hlen++] = (uint8_t)(0x80 | len);
    } else if (len <= 65535) {
        hdr[hlen++] = 0x80 | 126;
        hdr[hlen++] = (uint8_t)((len >> 8) & 0xFF);
        hdr[hlen++] = (uint8_t)(len & 0xFF);
    } else {
        hdr[hlen++] = 0x80 | 127;
        for (int i = 7; i >= 0; i--) {
            hdr[hlen++] = (uint8_t)((len >> (i * 8)) & 0xFF);
        }
    }
    memcpy(hdr + hlen, mask, 4);
    hlen += 4;

    uint8_t *masked = NULL;
    if (len > 0) {
        masked = malloc(len);
        if (!masked) return false;
        for (size_t i = 0; i < len; i++) {
            masked[i] = payload[i] ^ mask[i & 3];
        }
    }

    pthread_mutex_lock(&ws->write_mu);
    bool ok = !ws->closed && ssl_write_all(ws->ssl, hdr, hlen);
    if (ok && len > 0) {
        ok = ssl_write_all(ws->ssl, masked, len);
    }
    pthread_mutex_unlock(&ws->write_mu);

    free(masked);
    return ok;
}

bool surf_ws_send_text(surf_ws_t *ws, const char *text, size_t len) {
    return ws_send_frame(ws, SURF_WS_TEXT, (const uint8_t *)text, len);
}

bool surf_ws_recv(surf_ws_t *ws, surf_ws_opcode_t *out_opcode,
                  uint8_t *buf, size_t buf_cap, size_t *out_len) {
    size_t total = 0;
    uint8_t msg_opcode = 0;

    while (!ws->closed) {
        uint8_t hdr[2];
        if (!ssl_read_exact(ws->ssl, hdr, 2)) return false;

        int fin = (hdr[0] & 0x80) != 0;
        uint8_t opcode = hdr[0] & 0x0F;
        int masked = (hdr[1] & 0x80) != 0;
        uint64_t plen = hdr[1] & 0x7F;

        if (plen == 126) {
            uint8_t ext[2];
            if (!ssl_read_exact(ws->ssl, ext, 2)) return false;
            plen = ((uint64_t)ext[0] << 8) | ext[1];
        } else if (plen == 127) {
            uint8_t ext[8];
            if (!ssl_read_exact(ws->ssl, ext, 8)) return false;
            plen = 0;
            for (int i = 0; i < 8; i++) plen = (plen << 8) | ext[i];
        }

        uint8_t mask[4] = {0};
        if (masked && !ssl_read_exact(ws->ssl, mask, 4)) return false;

        /* Control frames (Ping, Pong, Close) can interleave fragmented data frames */
        if (opcode >= 0x8) {
            uint8_t ctrl[128];
            if (plen > sizeof(ctrl)) return false;
            if (plen > 0 && !ssl_read_exact(ws->ssl, ctrl, (size_t)plen)) return false;
            if (masked) {
                for (size_t i = 0; i < (size_t)plen; i++) ctrl[i] ^= mask[i & 3];
            }
            if (opcode == SURF_WS_PING) {
                ws_send_frame(ws, SURF_WS_PONG, ctrl, (size_t)plen);
                continue;
            }
            if (opcode == SURF_WS_PONG) {
                continue;
            }
            if (opcode == SURF_WS_CLOSE) {
                ws_send_frame(ws, SURF_WS_CLOSE, NULL, 0);
                return false;
            }
            continue;
        }

        if (opcode != 0) {
            msg_opcode = opcode;
            total = 0;
        }
        if (plen > SURF_WS_MAX_PAYLOAD || total + plen > buf_cap) {
            return false;
        }
        if (plen > 0 && !ssl_read_exact(ws->ssl, buf + total, (size_t)plen)) {
            return false;
        }
        if (masked) {
            for (size_t i = 0; i < (size_t)plen; i++) {
                buf[total + i] ^= mask[i & 3];
            }
        }
        total += (size_t)plen;

        if (fin) {
            *out_opcode = (surf_ws_opcode_t)msg_opcode;
            *out_len = total;
            return true;
        }
    }
    return false;
}

void surf_ws_shutdown(surf_ws_t *ws) {
    if (!ws) return;
    ws->closed = 1;
    if (ws->sock >= 0) {
        shutdown(ws->sock, SHUT_RDWR);
    }
}

void surf_ws_close(surf_ws_t *ws) {
    if (!ws) return;
    surf_ws_shutdown(ws);
    if (ws->ssl) SSL_free(ws->ssl);
    if (ws->ctx) SSL_CTX_free(ws->ctx);
    if (ws->sock >= 0) close(ws->sock);
    pthread_mutex_destroy(&ws->write_mu);
    free(ws);
}
