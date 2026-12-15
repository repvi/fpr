/**
 * @file fpr_crypto.c
 * @brief FPR cryptographic port — mbedTLS (ESP32) / OpenSSL (host)
 *
 * Only dispatch lives here: every primitive is a constant-time,
 * reviewed library implementation. Both backends agree on wire-facing
 * encodings: compressed P-256 points (33B), raw big-endian scalars
 * (32B), and the x-coordinate ECDH shared secret (32B).
 */

#include "fpr/internal/fpr_crypto.h"
#include <string.h>

#ifdef ESP_PLATFORM

#include "mbedtls/ecdh.h"
#include "mbedtls/ecp.h"
#include "mbedtls/gcm.h"
#include "mbedtls/sha256.h"
#include "esp_random.h"

/* mbedtls wants an f_rng callback; the ESP RNG is already the right one. */
static int _rng(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    esp_fill_random(buf, len);
    return 0;
}

esp_err_t fpr_crypto_keypair(uint8_t priv_out[FPR_CRYPTO_PRIV_SIZE],
                             uint8_t pub_out[FPR_CRYPTO_PUB_SIZE])
{
    mbedtls_ecp_group grp;
    mbedtls_mpi d;
    mbedtls_ecp_point q;
    if (priv_out == NULL || pub_out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&q);
    esp_err_t ret = ESP_FAIL;

    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_ecp_gen_keypair(&grp, &d, &q, _rng, NULL) == 0 &&
        mbedtls_mpi_write_binary(&d, priv_out, FPR_CRYPTO_PRIV_SIZE) == 0) {
        size_t olen = 0;
        if (mbedtls_ecp_point_write_binary(&grp, &q, MBEDTLS_ECP_PF_COMPRESSED,
                                           &olen, pub_out, FPR_CRYPTO_PUB_SIZE) == 0 &&
            olen == FPR_CRYPTO_PUB_SIZE) {
            ret = ESP_OK;
        }
    }
    mbedtls_ecp_point_free(&q);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return ret;
}

esp_err_t fpr_crypto_shared_secret(const uint8_t priv[FPR_CRYPTO_PRIV_SIZE],
                                   const uint8_t peer_pub[FPR_CRYPTO_PUB_SIZE],
                                   uint8_t secret_out[FPR_CRYPTO_SECRET_SIZE])
{
    if (priv == NULL || peer_pub == NULL || secret_out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    mbedtls_ecp_group grp;
    mbedtls_mpi d;
    mbedtls_mpi z;
    mbedtls_ecp_point q_peer;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&z);
    mbedtls_ecp_point_init(&q_peer);
    esp_err_t ret = ESP_FAIL;

    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        /* read_binary rejects malformed/off-curve encodings. */
        mbedtls_ecp_point_read_binary(&grp, &q_peer, peer_pub, FPR_CRYPTO_PUB_SIZE) == 0 &&
        mbedtls_mpi_read_binary(&d, priv, FPR_CRYPTO_PRIV_SIZE) == 0 &&
        mbedtls_ecdh_compute_shared(&grp, &z, &q_peer, &d, _rng, NULL) == 0 &&
        mbedtls_mpi_write_binary(&z, secret_out, FPR_CRYPTO_SECRET_SIZE) == 0) {
        ret = ESP_OK;
    }
    mbedtls_ecp_point_free(&q_peer);
    mbedtls_mpi_free(&z);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return ret;
}

esp_err_t fpr_crypto_sha256(const uint8_t *data, size_t len,
                            uint8_t out[FPR_CRYPTO_HASH_SIZE])
{
    return mbedtls_sha256(data, len, out, 0) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t fpr_crypto_gcm_encrypt(const uint8_t key[FPR_CRYPTO_KEY_SIZE],
                                 const uint8_t nonce[FPR_CRYPTO_NONCE_SIZE],
                                 const uint8_t *aad, size_t aad_len,
                                 const uint8_t *pt, uint8_t *ct, size_t len,
                                 uint8_t tag[FPR_CRYPTO_TAG_SIZE])
{
    if (key == NULL || nonce == NULL || pt == NULL || ct == NULL || tag == NULL ||
        (aad == NULL && aad_len > 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    esp_err_t ret = ESP_FAIL;
    if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
        mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, len,
                                  nonce, FPR_CRYPTO_NONCE_SIZE,
                                  aad, aad_len, pt, ct,
                                  FPR_CRYPTO_TAG_SIZE, tag) == 0) {
        ret = ESP_OK;
    }
    mbedtls_gcm_free(&gcm);
    return ret;
}

esp_err_t fpr_crypto_gcm_decrypt(const uint8_t key[FPR_CRYPTO_KEY_SIZE],
                                 const uint8_t nonce[FPR_CRYPTO_NONCE_SIZE],
                                 const uint8_t *aad, size_t aad_len,
                                 const uint8_t *ct, uint8_t *pt, size_t len,
                                 const uint8_t tag[FPR_CRYPTO_TAG_SIZE])
{
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    esp_err_t ret = ESP_FAIL;
    if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0) {
        int rc = mbedtls_gcm_auth_decrypt(&gcm, len,
                                          nonce, FPR_CRYPTO_NONCE_SIZE,
                                          aad, aad_len,
                                          tag, FPR_CRYPTO_TAG_SIZE, ct, pt);
        ret = (rc == 0) ? ESP_OK
            : (rc == MBEDTLS_ERR_GCM_AUTH_FAILED) ? ESP_ERR_INVALID_RESPONSE
            : ESP_FAIL;
    }
    mbedtls_gcm_free(&gcm);
    return ret;
}

#else /* host build — OpenSSL */

/* The host backend uses the low-level EC API: OpenSSL 3.0 marks it
 * deprecated in favor of EVP_PKEY_fromdata key import, but the EVP
 * private-scalar import does not round-trip on 3.0.x (verified in the
 * host harness), so the classic API is the correct host-test backend.
 * Firmware never builds this half — it uses mbedTLS. */
#define OPENSSL_SUPPRESS_DEPRECATED 1
#include <openssl/ec.h>
#include <openssl/ecdh.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/bn.h>

esp_err_t fpr_crypto_keypair(uint8_t priv_out[FPR_CRYPTO_PRIV_SIZE],
                             uint8_t pub_out[FPR_CRYPTO_PUB_SIZE])
{
    if (priv_out == NULL || pub_out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = ESP_FAIL;
    EC_KEY *key = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    if (key == NULL) {
        return ESP_FAIL;
    }
    if (EC_KEY_generate_key(key) == 1) {
        const BIGNUM *priv = EC_KEY_get0_private_key(key);
        const EC_POINT *pub = EC_KEY_get0_public_key(key);
        const EC_GROUP *grp = EC_KEY_get0_group(key);
        if (priv != NULL && pub != NULL && grp != NULL &&
            BN_bn2binpad(priv, priv_out, FPR_CRYPTO_PRIV_SIZE) == FPR_CRYPTO_PRIV_SIZE &&
            EC_POINT_point2oct(grp, pub, POINT_CONVERSION_COMPRESSED,
                               pub_out, FPR_CRYPTO_PUB_SIZE, NULL) == FPR_CRYPTO_PUB_SIZE) {
            ret = ESP_OK;
        }
    }
    EC_KEY_free(key);
    return ret;
}

esp_err_t fpr_crypto_shared_secret(const uint8_t priv[FPR_CRYPTO_PRIV_SIZE],
                                   const uint8_t peer_pub[FPR_CRYPTO_PUB_SIZE],
                                   uint8_t secret_out[FPR_CRYPTO_SECRET_SIZE])
{
    esp_err_t ret = ESP_FAIL;
    EC_KEY *key = NULL;
    EC_POINT *point = NULL;
    BIGNUM *priv_bn = NULL;

    if (priv == NULL || peer_pub == NULL || secret_out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    key = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    if (key == NULL) {
        goto done;
    }
    priv_bn = BN_bin2bn(priv, FPR_CRYPTO_PRIV_SIZE, NULL);
    if (priv_bn == NULL || EC_KEY_set_private_key(key, priv_bn) != 1) {
        goto done;
    }
    point = EC_POINT_new(EC_KEY_get0_group(key));
    if (point == NULL) {
        goto done;
    }
    /* oct2point validates the compressed encoding; a malformed or
     * off-curve point fails here or in compute_key below. */
    if (EC_POINT_oct2point(EC_KEY_get0_group(key), point,
                           peer_pub, FPR_CRYPTO_PUB_SIZE, NULL) != 1) {
        goto done;
    }
    if (ECDH_compute_key(secret_out, FPR_CRYPTO_SECRET_SIZE, point, key, NULL) ==
        (int)FPR_CRYPTO_SECRET_SIZE) {
        ret = ESP_OK;
    }

done:
    EC_POINT_free(point);
    BN_clear_free(priv_bn);
    EC_KEY_free(key);
    return ret;
}

esp_err_t fpr_crypto_sha256(const uint8_t *data, size_t len,
                            uint8_t out[FPR_CRYPTO_HASH_SIZE])
{
    if (data == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    unsigned int olen = 0;
    return EVP_Digest(data, len, out, &olen, EVP_sha256(), NULL) == 1 &&
           olen == FPR_CRYPTO_HASH_SIZE ? ESP_OK : ESP_FAIL;
}

esp_err_t fpr_crypto_gcm_encrypt(const uint8_t key[FPR_CRYPTO_KEY_SIZE],
                                 const uint8_t nonce[FPR_CRYPTO_NONCE_SIZE],
                                 const uint8_t *aad, size_t aad_len,
                                 const uint8_t *pt, uint8_t *ct, size_t len,
                                 uint8_t tag[FPR_CRYPTO_TAG_SIZE])
{
    esp_err_t ret = ESP_FAIL;
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int outlen = 0;
    if (ctx == NULL) {
        return ESP_FAIL;
    }
    if (EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, FPR_CRYPTO_NONCE_SIZE, NULL) == 1 &&
        EVP_EncryptInit_ex(ctx, NULL, NULL, key, nonce) == 1 &&
        (aad_len == 0 ||
         EVP_EncryptUpdate(ctx, NULL, &outlen, aad, (int)aad_len) == 1) &&
        EVP_EncryptUpdate(ctx, ct, &outlen, pt, (int)len) == 1 &&
        EVP_EncryptFinal_ex(ctx, ct + outlen, &outlen) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, FPR_CRYPTO_TAG_SIZE, tag) == 1) {
        ret = ESP_OK;
    }
    EVP_CIPHER_CTX_free(ctx);
    return ret;
}

esp_err_t fpr_crypto_gcm_decrypt(const uint8_t key[FPR_CRYPTO_KEY_SIZE],
                                 const uint8_t nonce[FPR_CRYPTO_NONCE_SIZE],
                                 const uint8_t *aad, size_t aad_len,
                                 const uint8_t *ct, uint8_t *pt, size_t len,
                                 const uint8_t tag[FPR_CRYPTO_TAG_SIZE])
{
    esp_err_t ret = ESP_FAIL;
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int outlen = 0;
    if (ctx == NULL) {
        return ESP_FAIL;
    }
    if (EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, FPR_CRYPTO_NONCE_SIZE, NULL) == 1 &&
        EVP_DecryptInit_ex(ctx, NULL, NULL, key, nonce) == 1 &&
        (aad_len == 0 ||
         EVP_DecryptUpdate(ctx, NULL, &outlen, aad, (int)aad_len) == 1) &&
        EVP_DecryptUpdate(ctx, pt, &outlen, ct, (int)len) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, FPR_CRYPTO_TAG_SIZE,
                            (void *)tag) == 1) {
        /* Final is the tag verification step: <= 0 means the tag did
         * not match and the plaintext must be discarded. */
        int rc = EVP_DecryptFinal_ex(ctx, pt + outlen, &outlen);
        ret = (rc == 1) ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
    }
    EVP_CIPHER_CTX_free(ctx);
    return ret;
}

#endif /* ESP_PLATFORM */
