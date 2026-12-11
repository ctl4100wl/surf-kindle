#ifndef SURF_KINDLE_CRYPTO_H
#define SURF_KINDLE_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct surf_device_key surf_device_key_t;

/* Loads an existing RSA-2048 private key PEM (0600) or generates & saves a new one. */
surf_device_key_t *surf_crypto_load_or_create_key(const char *pem_path);
void surf_crypto_free_key(surf_device_key_t *key);

/* Returns lowercase hex SHA-256 of SPKI DER (the Surf deviceID). out_hex >= 65 bytes. */
bool surf_crypto_device_id(const surf_device_key_t *key, char *out_hex, size_t out_len);

/* Exports SPKI public key as unpadded Base64URL of DER bytes for /api/v1/pairing/request. */
bool surf_crypto_public_key_b64url(const surf_device_key_t *key, char *out_b64url, size_t out_len);

/*
 * Signs Surf auth challenge:
 *   digest = SHA256("SURF-AUTH-V1\0" + server_id + "\0" + device_id + "\0" + challenge_id + "\0" + nonce)
 *   sig    = RSASSA-PKCS1-v1_5-SHA256(private_key, digest)
 * Encodes signature as unpadded base64url into out_b64url (needs >= 360 bytes).
 */
bool surf_crypto_sign_challenge(const surf_device_key_t *key,
                                const char *server_id,
                                const char *device_id,
                                const char *challenge_id,
                                const char *nonce,
                                char *out_b64url,
                                size_t out_len);

/* Utility: standard base64 & raw base64url encoders + SHA-256 hex. */
size_t surf_base64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap);
size_t surf_base64url_encode_raw(const uint8_t *in, size_t in_len, char *out, size_t out_cap);
void surf_hex_lower(const uint8_t *in, size_t in_len, char *out);

#endif
