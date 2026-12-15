#pragma once

/**
 * @file fpr_security_handshake.h
 * @brief FPR v2 Security Handshake — ephemeral ECDH + key confirmation
 *
 * Three flights:
 * 1. Host sends its ephemeral compressed public key (msg1: pub).
 * 2. Client generates its own keypair, derives session keys, replies
 *    with its public key + key confirmation (msg2: pub+confirm).
 * 3. Host verifies the client confirmation and replies with its own
 *    (msg3: confirm). Both sides activate AES-GCM session protection.
 *
 * No key material crosses the wire in any flight.
 */

#include "fpr/internal/private_defs.h"
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Host: send ephemeral public key to client (flight 1)
 */
esp_err_t fpr_sec_host_send_pub(fpr_node_t *node, const uint8_t *peer_mac, FPR_PEER_TYPE *peer);

/**
 * @brief Host: process client pub+confirm, verify confirmation, send
 * host confirmation (flight 3). Marks the peer connected and activates
 * AEAD keys on success.
 */
esp_err_t fpr_sec_host_verify_and_ack(fpr_node_t *node, const uint8_t *peer_mac, FPR_PEER_TYPE *peer, const fpr_hello_t *info);

/**
 * @brief Client: handle host public key (flight 1) — generate keypair,
 * derive session keys, reply pub+confirm (flight 2).
 */
esp_err_t fpr_sec_client_handle_pub(fpr_node_t *node, const uint8_t *peer_mac, FPR_PEER_TYPE *peer, const fpr_hello_t *info);

/**
 * @brief Client: verify host confirmation (flight 3) — marks connected
 * and activates AEAD keys.
 */
esp_err_t fpr_sec_client_verify_ack(fpr_node_t *node, FPR_PEER_TYPE *peer, const fpr_hello_t *info);

#ifdef __cplusplus
}
#endif
