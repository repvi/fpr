/**
 * @file fpr_security_handshake.c
 * @brief FPR v2 Security Handshake — ephemeral ECDH + key confirmation
 *
 * Replaces the v1 plaintext PWK/LWK transport. The message sequence is
 * unchanged (three flights), but the payloads are now public keys and
 * key-confirmation hashes — no secret/session key material ever crosses
 * the wire, and the derived session keys actually drive AES-GCM on data
 * frames.
 *
 * Flow:
 *   msg1  host → client : pub_host
 *   msg2  client → host : pub_client | confirm_client
 *   msg3  host → client : confirm_host
 */

#include "fpr/fpr.h"
#include "fpr/internal/fpr_security_handshake.h"
#include "fpr/internal/helpers.h"
#include "fpr/internal/fsm.h"
#include "fpr/internal/fpr_crypto.h"
#include "fpr/fpr_security.h"
#include "esp_log.h"
#include "esp_check.h"
#include <string.h>

static const char *TAG = "fpr_sec_handshake";

esp_err_t fpr_sec_host_send_pub(fpr_node_t *node, const uint8_t *peer_mac, FPR_PEER_TYPE *peer)
{
    ESP_RETURN_ON_FALSE(peer != NULL && peer_mac != NULL,
                        ESP_ERR_INVALID_ARG, TAG, "peer/peer_mac NULL");
    /* Fresh ephemeral keypair for every handshake SESSION, stored per
     * peer: reusing one host keypair across sessions would let an
     * observer replay a captured client msg2 after a reconnect and
     * re-derive the exact same session keys — resetting the replay
     * window and resurrecting every captured frame of the old session.
     *
     * Within one session, though, a resend must reuse the SAME keypair.
     * Unkeyed re-hellos (a client that never received msg1) re-enter
     * this function, and P-256 key generation is tens of milliseconds
     * of ECC on the Wi-Fi RX task: regenerating per hello would hand
     * any unpaired radio a CPU-amplification knob against legitimate
     * traffic. Session boundaries are enforced by
     * _reset_peer_connection(), which zeroes the whole security struct
     * — including local_keypair_valid — so the first msg1 of a new
     * session always generates afresh while resends within the session
     * cost nothing. */
    esp_err_t err;
    if (!peer->security.local_keypair_valid) {
        err = fpr_crypto_keypair(peer->security.local_priv, peer->security.local_pub);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "host ephemeral keypair generation failed");
            return err;
        }
        peer->security.local_keypair_valid = true;
    }
    ESP_LOGI(TAG, "Sending ephemeral public key to client: %s", peer->name);
    fpr_hello_t response = _connect_info(node, peer->security.local_pub, NULL);
    /* Pre-arm the state BEFORE the send: on a synchronous transport the
     * client's reply is processed inside fpr_send() and is gated on
     * sec_state==PUB_SENT — a post-send assignment would clobber the
     * ESTABLISHED state that nested reply set. */
    (void)fpr_sec_transition(peer, FPR_SEC_EV_SEND_PUB);
    err = fpr_send(node, peer_mac, &response, sizeof(response), FPR_PACKET_ID_CONTROL);

    if (err != ESP_OK) {
        (void)fpr_sec_transition(peer, FPR_SEC_EV_FAIL);
    }

    return err;
}

esp_err_t fpr_sec_host_verify_and_ack(fpr_node_t *node, const uint8_t *peer_mac, FPR_PEER_TYPE *peer, const fpr_hello_t *info)
{
    ESP_RETURN_ON_FALSE(peer != NULL && info != NULL && info->has_pub && info->has_confirm,
                        ESP_ERR_INVALID_ARG, TAG, "msg2 must carry pub+confirm");
    ESP_RETURN_ON_FALSE(peer->security.local_keypair_valid,
                        ESP_ERR_INVALID_STATE, TAG,
                        "no ephemeral keypair for this peer — msg1 never sent");

    /* Compute the shared secret from the client's ephemeral public key
     * and derive the session keys. A malformed/off-curve point fails
     * inside the ECDH primitive. */
    memcpy(peer->security.peer_pub, info->pub, FPR_PUBKEY_SIZE);
    uint8_t secret[FPR_PRIVKEY_SIZE];
    esp_err_t err = fpr_crypto_shared_secret(peer->security.local_priv, info->pub, secret);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ECDH failed for client %s — rejecting handshake", peer->name);
        memset(secret, 0, sizeof(secret));
        return ESP_ERR_INVALID_ARG;
    }

    err = fpr_security_derive_session(secret,
                                      peer->security.local_pub, info->pub,
                                      node->mac, peer_mac,
                                      true, &peer->security,
                                      peer->security.our_confirm,
                                      peer->security.peer_confirm);
    memset(secret, 0, sizeof(secret));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "session derivation failed");
        return err;
    }

    /* The client proves it computed the same secret: without this a
     * peer replaying canned bytes could occupy a slot — and a key
     * mismatch would surface as undecryptable garbage instead of a
     * clean handshake failure. */
    if (!fpr_security_verify_confirm(info->confirm, peer->security.peer_confirm)) {
        ESP_LOGW(TAG, "client key confirmation failed from %s", peer->name);
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* The ephemeral private key has done its job — wipe it so a later
     * memory readback cannot recover past sessions (forward secrecy).
     * Only on success: wiping on a failed confirm would let a forger
     * kill an in-progress legitimate handshake with one bad frame. */
    memset(peer->security.local_priv, 0, FPR_PRIVKEY_SIZE);
    peer->security.local_keypair_valid = false;

    ESP_LOGI(TAG, "Client key confirmed: %s — session keys active", peer->name);

    /* Mark as connected on host side BEFORE sending the ack: on a
     * synchronous transport the client processes the ack inside
     * fpr_send() and may immediately send data — the peer must already
     * read CONNECTED. Revert everything if the ack send fails. */
    const fpr_peer_state_t prev_state = peer->state;
    (void)fpr_peer_transition(peer, FPR_PEER_EV_ESTABLISH);
    (void)fpr_sec_transition(peer, FPR_SEC_EV_ESTABLISH);
    peer->security.keys_active = true;

    /* Fresh session: reset sequence tracking and drain stale packets. */
    _peer_clear_session(peer);

    /* Acknowledgment: our key confirmation only — no public key needed
     * again, and definitely no key material. */
    fpr_hello_t response = _connect_info(node, NULL, peer->security.our_confirm);
    err = fpr_send(node, peer_mac, &response, sizeof(response), FPR_PACKET_ID_CONTROL);

    if (err != ESP_OK) {
        peer->state = prev_state;
        peer->security.keys_active = false;
        (void)fpr_sec_transition(peer, FPR_SEC_EV_REVERT);
        return err;
    }

    ESP_LOGI(TAG, "Host: peer connected with encrypted session: %s", peer->name);
    return err;
}

esp_err_t fpr_sec_client_handle_pub(fpr_node_t *node, const uint8_t *peer_mac, FPR_PEER_TYPE *peer, const fpr_hello_t *info)
{
    ESP_RETURN_ON_FALSE(peer != NULL && peer_mac != NULL && info != NULL && info->has_pub,
                        ESP_ERR_INVALID_ARG, TAG, "peer/peer_mac/info or !has_pub");
    ESP_LOGI(TAG, "Received host ephemeral public key from: %s", peer->name);
    memcpy(peer->security.peer_pub, info->pub, FPR_PUBKEY_SIZE);
    (void)fpr_sec_transition(peer, FPR_SEC_EV_RECV_PUB);

    /* Fresh ephemeral keypair per connection attempt — a restarted
     * handshake never reuses the old scalar. */
    if (fpr_security_generate_keypair(&peer->security) != ESP_OK) {
        ESP_LOGE(TAG, "failed to generate client keypair");
        return ESP_FAIL;
    }

    uint8_t secret[FPR_PRIVKEY_SIZE];
    esp_err_t err = fpr_crypto_shared_secret(peer->security.local_priv,
                                             peer->security.peer_pub, secret);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ECDH failed — host public key invalid");
        memset(secret, 0, sizeof(secret));
        return ESP_ERR_INVALID_ARG;
    }

    err = fpr_security_derive_session(secret,
                                      peer->security.peer_pub, peer->security.local_pub,
                                      peer_mac, node->mac,
                                      false, &peer->security,
                                      peer->security.our_confirm,
                                      peer->security.peer_confirm);
    memset(secret, 0, sizeof(secret));
    /* The private scalar's only job was the ECDH computation — erase it
     * immediately so a later memory disclosure cannot unwind sessions. */
    memset(peer->security.local_priv, 0, FPR_PRIVKEY_SIZE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "session derivation failed");
        return err;
    }

    /* Send pub + key confirmation. Pre-arm CONFIRM_SENT before the send:
     * a synchronous transport runs the host's ack inside fpr_send() and
     * the ack gate requires sec_state==CONFIRM_SENT. */
    (void)fpr_sec_transition(peer, FPR_SEC_EV_SEND_CONFIRM);
    fpr_hello_t response = _connect_info(node, peer->security.local_pub,
                                         peer->security.our_confirm);
    err = fpr_send(node, peer_mac, &response, sizeof(response), FPR_PACKET_ID_CONTROL);

    if (err != ESP_OK) {
        (void)fpr_sec_transition(peer, FPR_SEC_EV_FAIL);
        return err;
    }

    ESP_LOGI(TAG, "Sent public key + confirmation to host");
    return err;
}

esp_err_t fpr_sec_client_verify_ack(fpr_node_t *node, FPR_PEER_TYPE *peer, const fpr_hello_t *info)
{
    ESP_RETURN_ON_FALSE(peer != NULL && info != NULL && !info->has_pub && info->has_confirm,
                        ESP_ERR_INVALID_ARG, TAG, "ack must carry only confirm");
    (void)node;

    /* Verify the host proves knowledge of the same session secret. */
    if (!fpr_security_verify_confirm(info->confirm, peer->security.peer_confirm)) {
        ESP_LOGW(TAG, "host key confirmation failed in ack");
        return ESP_ERR_INVALID_RESPONSE;
    }

    ESP_LOGI(TAG, "Host key confirmed: %s — session keys active", peer->name);

    /* Mark as connected and arm the AEAD session. */
    (void)fpr_peer_transition(peer, FPR_PEER_EV_ESTABLISH);
    (void)fpr_sec_transition(peer, FPR_SEC_EV_ESTABLISH);
    peer->security.keys_active = true;

    /* Fresh session: reset sequence tracking and drain stale packets. */
    _peer_clear_session(peer);

    ESP_LOGI(TAG, "Client: connection established with %s (encrypted session)", peer->name);

    return ESP_OK;
}
