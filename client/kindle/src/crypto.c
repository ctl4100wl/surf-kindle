#include "crypto.h"

#include <fcntl.h>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/sha.h>
#include <openssl/x509.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct surf_device_key {
    EVP_PKEY *pkey;
};

void surf_hex_lower(const uint8_t *in, size_t in_len, char *out) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < in_len; i++) {
        out[i * 2]     = hex[(in[i] >> 4) & 0x0F];
        out[i * 2 + 1] = hex[in[i] & 0x0F];
    }
    out[in_len * 2] = '\0';
}

static size_t b64_encode_table(const uint8_t *in, size_t in_len, char *out,
                               size_t out_cap, const char *tbl, bool pad) {
    size_t pos = 0;
    for (size_t i = 0; i < in_len; i += 3) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1 < in_len) v |= ((uint32_t)in[i + 1]) << 8;
        if (i + 2 < in_len) v |= (uint32_t)in[i + 2];

        if (pos + 4 >= out_cap) return 0;
        out[pos++] = tbl[(v >> 18) & 0x3F];
        out[pos++] = tbl[(v >> 12) & 0x3F];
        if (i + 1 < in_len) {
            out[pos++] = tbl[(v >> 6) & 0x3F];
        } else if (pad) {
            out[pos++] = '=';
        }
        if (i + 2 < in_len) {
            out[pos++] = tbl[v & 0x3F];
        } else if (pad) {
            out[pos++] = '=';
        }
    }
    if (pos < out_cap) out[pos] = '\0';
    return pos;
}

size_t surf_base64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap) {
    static const char std_tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    return b64_encode_table(in, in_len, out, out_cap, std_tbl, true);
}

size_t surf_base64url_encode_raw(const uint8_t *in, size_t in_len, char *out, size_t out_cap) {
    static const char url_tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    return b64_encode_table(in, in_len, out, out_cap, url_tbl, false);
}

surf_device_key_t *surf_crypto_load_or_create_key(const char *pem_path) {
    FILE *f = fopen(pem_path, "r");
    EVP_PKEY *pkey = NULL;

    if (f) {
        pkey = PEM_read_PrivateKey(f, NULL, NULL, NULL);
        fclose(f);
    }

    if (!pkey) {
        EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, NULL);
        if (!ctx) return NULL;
        if (EVP_PKEY_keygen_init(ctx) <= 0 ||
            EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048) <= 0 ||
            EVP_PKEY_keygen(ctx, &pkey) <= 0) {
            EVP_PKEY_CTX_free(ctx);
            return NULL;
        }
        EVP_PKEY_CTX_free(ctx);

        /* Save atomically with 0600 permissions */
        char tmp_path[600];
        snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", pem_path);
        int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) {
            FILE *wf = fdopen(fd, "w");
            if (wf) {
                PEM_write_PrivateKey(wf, pkey, NULL, NULL, 0, NULL, NULL);
                fflush(wf);
                fsync(fileno(wf));
                fclose(wf);
                rename(tmp_path, pem_path);
            } else {
                close(fd);
            }
        }
    }

    surf_device_key_t *k = calloc(1, sizeof(*k));
    if (!k) {
        EVP_PKEY_free(pkey);
        return NULL;
    }
    k->pkey = pkey;
    return k;
}

void surf_crypto_free_key(surf_device_key_t *key) {
    if (!key) return;
    if (key->pkey) EVP_PKEY_free(key->pkey);
    free(key);
}

bool surf_crypto_device_id(const surf_device_key_t *key, char *out_hex, size_t out_len) {
    if (!key || !key->pkey || out_len < 65) return false;
    uint8_t *der = NULL;
    int der_len = i2d_PUBKEY(key->pkey, &der);
    if (der_len <= 0 || !der) return false;

    uint8_t digest[SHA256_DIGEST_LENGTH];
    SHA256(der, (size_t)der_len, digest);
    OPENSSL_free(der);

    surf_hex_lower(digest, SHA256_DIGEST_LENGTH, out_hex);
    return true;
}

bool surf_crypto_public_key_b64url(const surf_device_key_t *key, char *out_b64url, size_t out_len) {
    if (!key || !key->pkey || !out_b64url || out_len < 128) return false;
    uint8_t *der = NULL;
    int der_len = i2d_PUBKEY(key->pkey, &der);
    if (der_len <= 0 || !der) return false;

    size_t n = surf_base64url_encode_raw(der, (size_t)der_len, out_b64url, out_len);
    OPENSSL_free(der);
    return n > 0;
}

bool surf_crypto_sign_challenge(const surf_device_key_t *key,
                                const char *server_id,
                                const char *device_id,
                                const char *challenge_id,
                                const char *nonce,
                                char *out_b64url,
                                size_t out_len) {
    if (!key || !key->pkey || !server_id || !device_id || !challenge_id || !nonce) {
        return false;
    }

    /* Exact Surf v1 challenge preimage:
     * "SURF-AUTH-V1\0" + serverID + "\0" + deviceID + "\0" + challengeID + "\0" + nonce */
    EVP_MD_CTX *mdctx = EVP_MD_CTX_new();
    if (!mdctx) return false;

    const uint8_t nul = 0;
    bool ok = false;
    size_t sig_len = 0;
    uint8_t sig[512];

    if (EVP_DigestSignInit(mdctx, NULL, EVP_sha256(), NULL, key->pkey) == 1 &&
        EVP_DigestSignUpdate(mdctx, "SURF-AUTH-V1", 12) == 1 &&
        EVP_DigestSignUpdate(mdctx, &nul, 1) == 1 &&
        EVP_DigestSignUpdate(mdctx, server_id, strlen(server_id)) == 1 &&
        EVP_DigestSignUpdate(mdctx, &nul, 1) == 1 &&
        EVP_DigestSignUpdate(mdctx, device_id, strlen(device_id)) == 1 &&
        EVP_DigestSignUpdate(mdctx, &nul, 1) == 1 &&
        EVP_DigestSignUpdate(mdctx, challenge_id, strlen(challenge_id)) == 1 &&
        EVP_DigestSignUpdate(mdctx, &nul, 1) == 1 &&
        EVP_DigestSignUpdate(mdctx, nonce, strlen(nonce)) == 1 &&
        EVP_DigestSignFinal(mdctx, NULL, &sig_len) == 1 &&
        sig_len <= sizeof(sig) &&
        EVP_DigestSignFinal(mdctx, sig, &sig_len) == 1) {
        ok = (surf_base64url_encode_raw(sig, sig_len, out_b64url, out_len) > 0);
    }

    EVP_MD_CTX_free(mdctx);
    return ok;
}
