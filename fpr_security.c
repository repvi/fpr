/**
 * @file fpr_security.c
 * @brief FPR v2 Security — session key derivation, AEAD frame protection
 *
 * All cipher operations dispatch to fpr_crypto (mbedTLS/OpenSSL); this
 * module owns the protocol-level key schedule and wire transforms.
 */

#include "fpr/fpr_security.h"
#include "fpr/internal/fpr_crypto.h"
#include "fpr/internal/private_defs.h"
#include "esp_random.h"
#include "esp_check.h"
#include "esp_log.h"
#include <string.h>
#include <stddef.h>

static const char *TAG = "fpr_security";

/* One-shot SHA-256 over parts assembled in a stack buffer. The largest
 * input is the master derivation (~150 bytes). */
static esp_err_t _kdf(const void *parts[][2], size_t n_parts, const char *label,
                      uint8_t out[32])
{
    uint8_t buf[192];
    size_t pos = 0;
    if (label != NULL) {
        size_t llen = strlen(label);
        memcpy(buf, label, llen);
        pos = llen;
    }
    for (size_t i = 0; i < n_parts; i++) {
        const uint8_t *p = (const uint8_t *)parts[i][0];
        size_t len = (size_t)(uintptr_t)parts[i][1];
        if (pos + len > sizeof(buf)) {
            return ESP_ERR_INVALID_SIZE;
        }
        memcpy(buf + pos, p, len);
        pos += len;
    }
    esp_err_t err = fpr_crypto_sha256(buf, pos, out);
    memset(buf, 0, sizeof(buf));
    return err;
}

#define PART(p, l) { (void *)(p), (void *)(uintptr_t)(l) }

esp_err_t fpr_security_derive_session(const uint8_t secret[32],
                                      const uint8_t host_pub[FPR_PUBKEY_SIZE],
                                      const uint8_t client_pub[FPR_PUBKEY_SIZE],
                                      const uint8_t host_mac[6],
                                      const uint8_t client_mac[6],
                                      bool we_are_host,
                                      fpr_security_keys_t *keys,
                                      uint8_t our_confirm[FPR_CONFIRM_SIZE],
                                      uint8_t peer_confirm[FPR_CONFIRM_SIZE])
{
    ESP_RETURN_ON_FALSE(secret && host_pub && client_pub && host_mac &&
                        client_mac && keys && our_confirm && peer_confirm,
                        ESP_ERR_INVALID_ARG, TAG, "NULL argument");

    uint8_t master[32];
    const void *mparts[][2] = {
        PART(secret, 32),
        PART(host_pub, FPR_PUBKEY_SIZE),
        PART(client_pub, FPR_PUBKEY_SIZE),
        PART(host_mac, 6),
        PART(client_mac, 6),
    };
    esp_err_t err = _kdf(mparts, 5, "fpr-v2-master", master);
    if (err != ESP_OK) {
        return err;
    }

    uint8_t h2c[32], c2h[32], conf_h[32], conf_c[32];
    const void *kp[][2] = { PART(master, 32) };
    err = _kdf(kp, 1, "h2c", h2c);
    if (err == ESP_OK) err = _kdf(kp, 1, "c2h", c2h);
    if (err == ESP_OK) err = _kdf(kp, 1, "confirm-host", conf_h);
    if (err == ESP_OK) err = _kdf(kp, 1, "confirm-client", conf_c);

    if (err == ESP_OK) {
        /* The host sends with the host→client key and receives with the
         * reverse; the client is the mirror image. */
        memcpy(keys->tx_key, we_are_host ? h2c : c2h, FPR_SESSION_KEY_SIZE);
        memcpy(keys->rx_key, we_are_host ? c2h : h2c, FPR_SESSION_KEY_SIZE);
        memcpy(our_confirm, we_are_host ? conf_h : conf_c, FPR_CONFIRM_SIZE);
        memcpy(peer_confirm, we_are_host ? conf_c : conf_h, FPR_CONFIRM_SIZE);
    }
    memset(master, 0, sizeof(master));
    memset(h2c, 0, sizeof(h2c));
    memset(c2h, 0, sizeof(c2h));
    memset(conf_h, 0, sizeof(conf_h));
    memset(conf_c, 0, sizeof(conf_c));
    return err;
}

esp_err_t fpr_security_generate_keypair(fpr_security_keys_t *keys)
{
    ESP_RETURN_ON_FALSE(keys != NULL, ESP_ERR_INVALID_ARG, TAG, "keys is NULL");
    esp_err_t err = fpr_crypto_keypair(keys->local_priv, keys->local_pub);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ECDH keypair generation failed");
    }
    return err;
}

/* Constant-time-ish equality for confirmation values: the comparison
 * input is not secret-bearing (both values are already public-ish
 * hashes), but timing hygiene is cheap here. */
bool fpr_security_verify_confirm(const uint8_t *received, const uint8_t *expected)
{
    if (!received || !expected) {
        return false;
    }
    uint8_t diff = 0;
    for (size_t i = 0; i < FPR_CONFIRM_SIZE; i++) {
        diff |= (uint8_t)(received[i] ^ expected[i]);
    }
    bool match = (diff == 0);
    if (!match) {
        ESP_LOGW(TAG, "key confirmation mismatch");
    }
    return match;
}

void fpr_security_init_keys(fpr_security_keys_t *keys)
{
    if (keys) {
        memset(keys, 0, sizeof(fpr_security_keys_t));
    }
}

void fpr_security_clear_keys(fpr_security_keys_t *keys)
{
    if (keys) {
        /* Zeroing is the erasure mechanism — volatile so the compiler
         * cannot elide the wipe of a dead store. */
        volatile uint8_t *p = (volatile uint8_t *)keys;
        for (size_t i = 0; i < sizeof(fpr_security_keys_t); i++) {
            p[i] = 0;
        }
    }
}

/* ========== AEAD frame protection ========== */

/* AAD covers the frame header region that must not be tampered with:
 * everything after the payload union up to and including sequence_num
 * (fragment type, package id, routing MACs, hops, version, payload_size,
 * sequence number). Padding inside that region is part of the raw wire
 * image on both sides, so the images match byte-for-byte. */
static void _frame_aad(const fpr_package_t *pkg, const uint8_t **aad, size_t *aad_len)
{
    *aad = (const uint8_t *)pkg + offsetof(fpr_package_t, package_type);
    *aad_len = offsetof(fpr_package_t, sequence_num) + sizeof(pkg->sequence_num) -
               offsetof(fpr_package_t, package_type);
}

esp_err_t fpr_security_seal_frame(fpr_security_keys_t *keys, fpr_package_t *pkg)
{
    ESP_RETURN_ON_FALSE(keys != NULL && pkg != NULL && keys->keys_active,
                        ESP_ERR_INVALID_STATE, TAG, "seal without active keys");
    const size_t pt_len = pkg->payload_size;
    ESP_RETURN_ON_FALSE(pt_len + FPR_AEAD_OVERHEAD <= sizeof(pkg->payload),
                        ESP_ERR_INVALID_SIZE, TAG, "plaintext too large for AEAD overhead");

    /* Nonce: 4 zero bytes || big-endian counter. Counters are per-key
     * monotonic, keys are directional — nonce reuse cannot occur. */
    uint8_t nonce[FPR_AEAD_NONCE_SIZE] = {0};
    const uint64_t counter = keys->tx_counter;
    for (int i = 0; i < 8; i++) {
        nonce[4 + i] = (uint8_t)(counter >> (56 - 8 * i));
    }

    uint8_t tmp[sizeof(pkg->payload)];
    memcpy(tmp, pkg->payload.general_data, pt_len);

    pkg->payload_size = (uint16_t)(pt_len + FPR_AEAD_OVERHEAD);

    const uint8_t *aad;
    size_t aad_len;
    _frame_aad(pkg, &aad, &aad_len);

    uint8_t *out = pkg->payload.general_data;
    memcpy(out, nonce, FPR_AEAD_NONCE_SIZE);
    esp_err_t err = fpr_crypto_gcm_encrypt(keys->tx_key, nonce, aad, aad_len,
                                           tmp, out + FPR_AEAD_OVERHEAD, pt_len,
                                           out + FPR_AEAD_NONCE_SIZE);
    memset(tmp, 0, sizeof(tmp));
    if (err != ESP_OK) {
        return err;
    }
    /* The counter only advances once the frame is actually sealed —
     * a failed send leaves no nonce hole (harmless anyway). */
    keys->tx_counter++;
    return ESP_OK;
}

/* Replay-window check + advance for a verified counter. Counter 0 on a
 * fresh session falls out naturally: diff 0, bit 0 not yet set. */
static bool _counter_accept(fpr_security_keys_t *keys, uint64_t counter)
{
    if (counter > keys->rx_max_counter) {
        const uint64_t shift = counter - keys->rx_max_counter;
        keys->rx_window = (shift >= FPR_REPLAY_WINDOW)
            ? 1u
            : (keys->rx_window << shift) | 1u;
        keys->rx_max_counter = counter;
        return true;
    }
    const uint64_t diff = keys->rx_max_counter - counter;
    if (diff >= FPR_REPLAY_WINDOW) {
        return false;  /* too stale */
    }
    const uint64_t bit = 1ull << diff;
    if (keys->rx_window & bit) {
        return false;  /* exact replay */
    }
    keys->rx_window |= bit;
    return true;
}

esp_err_t fpr_security_open_frame(fpr_security_keys_t *keys, fpr_package_t *pkg)
{
    ESP_RETURN_ON_FALSE(keys != NULL && pkg != NULL && keys->keys_active,
                        ESP_ERR_INVALID_STATE, TAG, "open without active keys");
    const size_t sealed_len = pkg->payload_size;
    ESP_RETURN_ON_FALSE(sealed_len >= FPR_AEAD_OVERHEAD &&
                        sealed_len <= sizeof(pkg->payload),
                        ESP_ERR_INVALID_SIZE, TAG, "sealed payload length invalid");
    const size_t ct_len = sealed_len - FPR_AEAD_OVERHEAD;

    const uint8_t *in = pkg->payload.general_data;
    uint8_t nonce[FPR_AEAD_NONCE_SIZE];
    memcpy(nonce, in, FPR_AEAD_NONCE_SIZE);
    uint64_t counter = 0;
    for (int i = 0; i < 8; i++) {
        counter = (counter << 8) | nonce[4 + i];
    }
    /* The leading 4 nonce bytes are always zero in this protocol. */
    ESP_RETURN_ON_FALSE(nonce[0] == 0 && nonce[1] == 0 && nonce[2] == 0 && nonce[3] == 0,
                        ESP_ERR_INVALID_RESPONSE, TAG, "nonce prefix invalid");

    uint8_t tag[FPR_AEAD_TAG_SIZE];
    memcpy(tag, in + FPR_AEAD_NONCE_SIZE, FPR_AEAD_TAG_SIZE);

    const uint8_t *aad;
    size_t aad_len;
    _frame_aad(pkg, &aad, &aad_len);

    uint8_t tmp[sizeof(pkg->payload)];
    esp_err_t err = fpr_crypto_gcm_decrypt(keys->rx_key, nonce, aad, aad_len,
                                           in + FPR_AEAD_OVERHEAD, tmp, ct_len, tag);
    if (err != ESP_OK) {
        memset(tmp, 0, sizeof(tmp));
        /* Tag mismatch covers forgery AND replayed-but-shifted frames
         * equally; do not leak which one it was. */
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* AEAD verified — now the replay window. A replayed frame passes the
     * tag check (it is a genuine frame), so ordering must reject it. */
    if (!_counter_accept(keys, counter)) {
        memset(tmp, 0, sizeof(tmp));
        return ESP_ERR_INVALID_RESPONSE;
    }

    memcpy(pkg->payload.general_data, tmp, ct_len);
    pkg->payload_size = (uint16_t)ct_len;
    memset(tmp, 0, sizeof(tmp));
    return ESP_OK;
}
