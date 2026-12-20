#pragma once

/**
 * @file fpr_security.h
 * @brief FPR v2 Security — ephemeral ECDH key exchange + AEAD session
 *
 * Protocol v2 handshake (replaces the v1 plaintext-key transport):
 *
 * 1. Host generates a fresh ephemeral P-256 keypair for every handshake,
 *    per peer — never reused across sessions, so a replayed client
 *    handshake cannot re-derive a past session's keys.
 * 2. Host sends its compressed public key to the client (msg1: pub).
 * 3. Client generates its own ephemeral keypair, computes the ECDH
 *    shared secret, derives the session keys, and replies with its
 *    public key plus a key-confirmation hash (msg2: pub+confirm).
 * 4. Host computes the same secret, verifies the client's confirmation,
 *    and replies with its own confirmation (msg3: confirm).
 * 5. Client verifies the host confirmation; both sides mark the session
 *    ESTABLISHED and protect every unicast data frame with AES-256-GCM.
 *
 * Key schedule (all SHA-256):
 *   master        = H("fpr-v2-master" | secret | host_pub | client_pub |
 *                     host_mac | client_mac)
 *   key_host2cli  = H(master | "h2c")
 *   key_cli2host  = H(master | "c2h")
 *   confirm_host  = H(master | "confirm-host")
 *   confirm_cli   = H(master | "confirm-cli")
 *
 * Security properties:
 * - No secret/session key material ever crosses the wire: only public
 *   keys and confirmation hashes are transmitted.
 * - Passive sniffing cannot recover the secret key or protected unicast
 *   payloads (control frames remain plaintext); injecting/forging data
 *   frames is rejected by the AEAD tag; replays are rejected by the nonce window.
 * - Data-frame confidentiality and integrity are end-to-end per peer.
 *
 * Documented limitation: the exchange is NOT authenticated — an active
 * man-in-the-middle present during pairing could interpose (much harder
 * for ESP-NOW than passive sniffing, and detectable by pairing in a
 * quiet RF environment). No PSK/PIN verification exists yet.
 *
 * @version 2.0.0
 * @date December 2025
 */

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Wire-size constants — part of the protocol, change only with a
 * protocol major bump. */
#define FPR_PUBKEY_SIZE 33    /* compressed P-256 point */
#define FPR_PRIVKEY_SIZE 32   /* P-256 scalar */
#define FPR_SESSION_KEY_SIZE 32
#define FPR_CONFIRM_SIZE 32
#define FPR_AEAD_NONCE_SIZE 12
#define FPR_AEAD_TAG_SIZE 16
#define FPR_AEAD_OVERHEAD (FPR_AEAD_NONCE_SIZE + FPR_AEAD_TAG_SIZE)

/* Replay window: counters more than this far below the watermark are
 * unconditionally replayed/stale. */
#define FPR_REPLAY_WINDOW 64

/**
 * @brief Per-peer session security state.
 *
 * Zeroed by fpr_security_init_keys / fpr_security_clear_keys — zeroing
 * is the erasure mechanism for all key material.
 */
typedef struct {
    uint8_t tx_key[FPR_SESSION_KEY_SIZE];  // encrypts frames we send
    uint8_t rx_key[FPR_SESSION_KEY_SIZE];  // decrypts frames we receive
    uint8_t local_priv[FPR_PRIVKEY_SIZE];  // our ephemeral private scalar
    uint8_t local_pub[FPR_PUBKEY_SIZE];    // our ephemeral compressed point
    bool local_keypair_valid;              // local keypair generated, priv not yet wiped
    uint8_t peer_pub[FPR_PUBKEY_SIZE];     // peer ephemeral compressed point
    uint8_t our_confirm[FPR_CONFIRM_SIZE];   // confirmation we send the peer
    uint8_t peer_confirm[FPR_CONFIRM_SIZE];  // confirmation the peer must send
    uint64_t tx_counter;                   // next AEAD nonce counter (send)
    uint64_t rx_max_counter;               // highest accepted rx counter
    uint64_t rx_window;                    /* bitmap of the 64 counters at/below
                                            * rx_max_counter already seen */
    bool keys_active;                      // session keys derived; AEAD mandatory
} fpr_security_keys_t;

/**
 * @brief Security context for connection state
 */
typedef enum {
    FPR_SEC_STATE_NONE = 0,        // No security established
    FPR_SEC_STATE_PUB_SENT,        // Host sent its ephemeral public key
    FPR_SEC_STATE_PUB_RECEIVED,    // Client received host public key
    FPR_SEC_STATE_CONFIRM_SENT,    // Client sent pub + key confirmation
    FPR_SEC_STATE_CONFIRM_RECEIVED,// Host received + verified client confirmation
    FPR_SEC_STATE_ESTABLISHED      // Full handshake complete, AEAD active
} fpr_security_state_t;

/* Legacy PWK/LWK state names removed in v2: the old states tracked
 * plaintext key transport, which no longer exists. */

/**
 * @brief Derive the session keys and both key-confirmation values from
 * an ECDH shared secret.
 *
 * @param secret       32-byte raw ECDH x-coordinate.
 * @param host_pub     Host compressed public key (as exchanged).
 * @param client_pub   Client compressed public key (as exchanged).
 * @param host_mac     Host MAC.
 * @param client_mac   Client MAC.
 * @param we_are_host  true on the host side (key directions flip).
 * @param keys         Output session keys — tx_key/rx_key filled,
 *                     keys_active NOT set here (set when the handshake
 *                     completes on each side).
 * @param our_confirm  Output: the confirmation value we send the peer.
 * @param peer_confirm Output: the confirmation value the peer must send.
 */
esp_err_t fpr_security_derive_session(const uint8_t secret[32],
                                      const uint8_t host_pub[FPR_PUBKEY_SIZE],
                                      const uint8_t client_pub[FPR_PUBKEY_SIZE],
                                      const uint8_t host_mac[6],
                                      const uint8_t client_mac[6],
                                      bool we_are_host,
                                      fpr_security_keys_t *keys,
                                      uint8_t our_confirm[FPR_CONFIRM_SIZE],
                                      uint8_t peer_confirm[FPR_CONFIRM_SIZE]);

/**
 * @brief Initialize security keys structure to empty state
 */
void fpr_security_init_keys(fpr_security_keys_t *keys);

/**
 * @brief Clear all security keys from memory (secure wipe)
 */
void fpr_security_clear_keys(fpr_security_keys_t *keys);

/**
 * @brief Generate an ephemeral ECDH keypair into a keys structure
 * (local_priv/local_pub).
 */
esp_err_t fpr_security_generate_keypair(fpr_security_keys_t *keys);

/**
 * @brief Constant-time comparison of a received confirmation value.
 */
bool fpr_security_verify_confirm(const uint8_t *received, const uint8_t *expected);

#ifdef __cplusplus
}
#endif
