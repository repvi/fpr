#pragma once

/**
 * @file fpr_crypto.h
 * @brief Cryptographic port for the FPR v2 security protocol
 *
 * All cipher operations the protocol needs, nothing more:
 * - ephemeral ECDH on NIST P-256 (compressed-point wire format)
 * - SHA-256 (used as the session KDF and key-confirmation hash)
 * - AES-256-GCM seal/open for data frames
 *
 * Backends: mbedTLS on ESP_PLATFORM, OpenSSL on host builds. Both are
 * constant-time, reviewed implementations — no crypto is implemented
 * here, only dispatched.
 *
 * Wire-facing constants are part of the protocol and must not change
 * without a protocol major bump.
 */

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Compressed P-256 point: 0x02/0x03 prefix || x-coordinate. */
#define FPR_CRYPTO_PUB_SIZE 33
#define FPR_CRYPTO_PRIV_SIZE 32
#define FPR_CRYPTO_SECRET_SIZE 32  /* raw ECDH x-coordinate output */
#define FPR_CRYPTO_KEY_SIZE 32     /* AES-256 session key */
#define FPR_CRYPTO_NONCE_SIZE 12
#define FPR_CRYPTO_TAG_SIZE 16
#define FPR_CRYPTO_HASH_SIZE 32

/**
 * @brief Generate an ephemeral P-256 keypair.
 * @param priv_out 32-byte private scalar (big-endian).
 * @param pub_out 33-byte compressed public point.
 */
esp_err_t fpr_crypto_keypair(uint8_t priv_out[FPR_CRYPTO_PRIV_SIZE],
                             uint8_t pub_out[FPR_CRYPTO_PUB_SIZE]);

/**
 * @brief Validate a peer compressed public point and compute the raw
 * ECDH shared secret (x-coordinate of d*Q, 32 bytes big-endian).
 * Fails on malformed or off-curve points.
 */
esp_err_t fpr_crypto_shared_secret(const uint8_t priv[FPR_CRYPTO_PRIV_SIZE],
                                   const uint8_t peer_pub[FPR_CRYPTO_PUB_SIZE],
                                   uint8_t secret_out[FPR_CRYPTO_SECRET_SIZE]);

/**
 * @brief One-shot SHA-256.
 */
esp_err_t fpr_crypto_sha256(const uint8_t *data, size_t len,
                            uint8_t out[FPR_CRYPTO_HASH_SIZE]);

/**
 * @brief AES-256-GCM seal: encrypt len bytes and append-compute tag.
 * aad may be NULL when aad_len is 0. pt and ct may alias.
 */
esp_err_t fpr_crypto_gcm_encrypt(const uint8_t key[FPR_CRYPTO_KEY_SIZE],
                                 const uint8_t nonce[FPR_CRYPTO_NONCE_SIZE],
                                 const uint8_t *aad, size_t aad_len,
                                 const uint8_t *pt, uint8_t *ct, size_t len,
                                 uint8_t tag[FPR_CRYPTO_TAG_SIZE]);

/**
 * @brief AES-256-GCM open: verify tag, then decrypt.
 * @return ESP_OK on success; ESP_ERR_INVALID_RESPONSE on tag mismatch —
 *         the plaintext output must be discarded in that case.
 */
esp_err_t fpr_crypto_gcm_decrypt(const uint8_t key[FPR_CRYPTO_KEY_SIZE],
                                 const uint8_t nonce[FPR_CRYPTO_NONCE_SIZE],
                                 const uint8_t *aad, size_t aad_len,
                                 const uint8_t *ct, uint8_t *pt, size_t len,
                                 const uint8_t tag[FPR_CRYPTO_TAG_SIZE]);

#ifdef __cplusplus
}
#endif
