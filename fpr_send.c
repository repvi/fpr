/**
 * @file fpr_send.c
 * @brief FPR Send Path: fragmentation, unicast/broadcast sends, device-info packets
 */
#include "fpr/fpr.h"
#include "fpr/internal/helpers.h"
#include "fpr/internal/codec.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_check.h"

static const char *TAG = "fpr_send";

/* Wire sanity bound: far past any sane fragmented message (200B chunks
 * on ESP-NOW); catches negatives widened through size_t. */
esp_err_t fpr_send_opts(fpr_node_t *node, const uint8_t *peer_address, const void *data, size_t size, const fpr_send_options_t *options)
{
    FPR_REQUIRE_NODE(node);
    ESP_RETURN_ON_FALSE(data != NULL && size > 0 && size <= FPR_DATA_SIZE_MAX,
                        ESP_ERR_INVALID_ARG, TAG, "Invalid data or size");
    ESP_RETURN_ON_FALSE(options != NULL, ESP_ERR_INVALID_ARG, TAG, "Options cannot be NULL");
    
    // Check if network is paused
    if (node->state == FPR_STATE_PAUSED) {
        ESP_LOGW(TAG, "Network is paused - send operation blocked");
        return ESP_ERR_INVALID_STATE;
    }
    
    const size_t PROTOCOL_SIZE = sizeof(((fpr_package_t *)0)->payload);
    size_t data_remaining = size;
    bool is_first_packet = true;
    const uint8_t *data_ptr = data;
    esp_err_t last_result = ESP_OK;

    /* AEAD sealing applies to unicast application data for a peer whose
     * handshake completed. Control packets (handshake/discovery) are
     * pre-key by nature and stay plaintext; broadcast has no per-peer
     * key and stays plaintext (documented). Sealed frames carry
     * nonce+tag inside the payload union, so fragments shrink by the
     * AEAD overhead. */
    const bool sealable = options->package_id != FPR_PACKET_ID_CONTROL &&
                          peer_address != NULL &&
                          !is_broadcast_address(peer_address);
    bool seal = false;
    _peers_lock(node);
    if (sealable) {
        FPR_PEER_TYPE *peer = _peer_from_map(node, peer_address);
        seal = (peer != NULL && peer->security.keys_active);
    }
    const size_t chunk_cap = seal ? PROTOCOL_SIZE - FPR_AEAD_OVERHEAD : PROTOCOL_SIZE;
    bool single_packet = ((size_t)size <= chunk_cap);

    /* Sequence numbers are shared across senders — the app task, the
     * rx path's handshake replies, and reconnect tasks all bump this.
     * Take the (recursive) lock so cross-context sends can't mint
     * duplicates that a receiver's replay check would drop. */
    uint32_t seq_num = ++node->tx_sequence_num;
    _peers_unlock(node);

    while (data_remaining > 0) {
        fpr_package_t package = {0};
        size_t chunk_size = (data_remaining <= chunk_cap) ? data_remaining : chunk_cap;
        bool is_last_packet = (data_remaining <= chunk_cap);
        
        // Determine packet type
        if (single_packet) {
            package.package_type = FPR_PACKAGE_TYPE_SINGLE;
        } else if (is_first_packet) {
            package.package_type = FPR_PACKAGE_TYPE_START;
        } else if (is_last_packet) {
            package.package_type = FPR_PACKAGE_TYPE_END;
        } else {
            package.package_type = FPR_PACKAGE_TYPE_CONTINUED;
        }
        
        package.id = options->package_id;
        package.payload_size = (uint16_t)chunk_size;  // Track actual bytes in this packet
        package.sequence_num = seq_num;               // Sequence number for replay protection
        memcpy(&package.payload, data_ptr, chunk_size);
        
        // Initialize routing fields
        memcpy(package.origin_mac, node->mac, 6);
        if (peer_address) {
            memcpy(package.dest_mac, peer_address, 6);
        } else {
            memset(package.dest_mac, 0xFF, 6);
        }
        package.hop_count = 0;
        package.max_hops = options->max_hops > 0 ? options->max_hops : FPR_DEFAULT_MAX_HOPS;
        package.version = FPR_PROTOCOL_VERSION;  // Set protocol version

        if (seal) {
            /* Encrypt+authenticate the payload in place. The peer store
             * is re-looked-up per fragment under the lock: removal
             * mid-send fails the send rather than using a stale key. */
            _peers_lock(node);
            FPR_PEER_TYPE *peer = _peer_from_map(node, peer_address);
            esp_err_t seal_err = (peer != NULL && peer->security.keys_active)
                ? fpr_security_seal_frame(&peer->security, &package)
                : ESP_ERR_INVALID_STATE;
            _peers_unlock(node);
            if (seal_err != ESP_OK) {
                ESP_LOGW(TAG, "frame sealing failed: %s", esp_err_to_name(seal_err));
                return seal_err;
            }
        }

        uint8_t send_buf[sizeof(package)];
        size_t send_len = fpr_codec_encode(&package, send_buf, sizeof(send_buf));
        const fpr_transport_t *t = _transport(node);
        last_result = send_len == 0 ? ESP_ERR_INVALID_SIZE
                        : t == NULL ? ESP_ERR_INVALID_STATE
                        : t->send(t->ctx, peer_address, send_buf, send_len);
        _stats_count_send(node, last_result);
        if (last_result != ESP_OK) {
            // Log specific error for debugging
            if (last_result == ESP_ERR_NO_MEM) {
                ESP_LOGW(TAG, "Transport buffer full (NO_MEM), try reducing send rate or increasing receive processing");
            }
            #if (FPR_DEBUG == 1)
            ESP_LOGW(TAG, "transport send failed: %s (0x%x)", esp_err_to_name(last_result), last_result);
            #endif
            return last_result; // Fail early on send error
        }

        data_ptr += chunk_size;
        data_remaining -= chunk_size;
        is_first_packet = false;
        
        // Small delay between fragments to prevent overwhelming the receiver.
        // Only needed for multi-packet transfers. Use one full tick: at
        // CONFIG_FREERTOS_HZ=100 pdMS_TO_TICKS(2) rounds to zero and
        // degenerates into a busy yield instead of pacing the fragments.
        if (!single_packet && data_remaining > 0) {
            vTaskDelay(1);
        }
    }
    return last_result;
}

// Thin wrapper: fpr_send_opts(node, ) fragments payloads larger than
// the per-packet protocol window automatically.
static esp_err_t _fpr_send_helper(fpr_node_t *node, const uint8_t *peer_address, const void *data, size_t size, fpr_package_id_t package_id)
{
    fpr_send_options_t options = {
        .package_id = package_id,
        .max_hops = FPR_DEFAULT_MAX_HOPS
    };
    return fpr_send_opts(node, peer_address, data, size, &options);
}

esp_err_t fpr_send(fpr_node_t *node, const uint8_t *peer_address, const void *data, size_t size, fpr_package_id_t package_id)
{
    FPR_REQUIRE_NODE(node);
    ESP_RETURN_ON_FALSE(peer_address != NULL, ESP_ERR_INVALID_ARG, TAG, "Peer address is NULL");

    // Validate peer exists and is connected (unless it's a control packet for handshake)
    if (package_id != FPR_PACKET_ID_CONTROL) {
        _peers_lock(node);
        FPR_PEER_TYPE *peer = _peer_from_map(node, peer_address);
        if (peer == NULL) {
            _peers_unlock(node);
            #if (FPR_DEBUG == 1)
            ESP_LOGW(TAG, "Attempting to send to unknown peer " MACSTR, MAC2STR(peer_address));
            #endif
            return ESP_ERR_NOT_FOUND;
        }
        if (peer->state != FPR_PEER_STATE_CONNECTED) {
            _peers_unlock(node);
            #if (FPR_DEBUG == 1)
            ESP_LOGW(TAG, "Attempting to send to disconnected peer %s (" MACSTR ")", peer->name, MAC2STR(peer_address));
            #endif
            return ESP_ERR_INVALID_STATE;
        }
        _peers_unlock(node);
    }

    return _fpr_send_helper(node, peer_address, data, size, package_id);
}

esp_err_t fpr_broadcast(fpr_node_t *node, const void *data, size_t size, fpr_package_id_t package_id)
{
    FPR_REQUIRE_NODE(node);
    uint8_t broadcast_mac[6] = FPR_BROADCAST_ADDRESS;
    return _fpr_send_helper(node, broadcast_mac, data, size, package_id);
}

/* Create connection info with optional handshake material (v2).
 * `pub` is the sender's ephemeral ECDH public key, `confirm` the
 * key-confirmation hash — presence is the pointer, NULL omits. Neither
 * is key material: both are safe on the wire by design. */
fpr_hello_t _connect_info(fpr_node_t *node, const uint8_t *pub, const uint8_t *confirm)
{
    fpr_hello_t info = {0}; // Zero-initialize
    _safe_string_copy(info.name, node->name, sizeof(info.name));
    memcpy(info.peer_info.peer_addr, node->mac, 6);
    fpr_set_peer_info(&info.peer_info); // Initialize peer_info properly
    info.visibility = node->visibility;

    info.has_pub = (pub != NULL);
    if (pub) {
        memcpy(info.pub, pub, FPR_PUBKEY_SIZE);
    }
    info.has_confirm = (confirm != NULL);
    if (confirm) {
        memcpy(info.confirm, confirm, FPR_CONFIRM_SIZE);
    }

    return info;
}

static fpr_hello_t make_fpr_info(fpr_node_t *node)
{
    // No keys by default
    return _connect_info(node, NULL, NULL);
}

esp_err_t fpr_send_device_info(fpr_node_t *node, const uint8_t *peer_address)
{
    FPR_REQUIRE_NODE(node);
    fpr_hello_t info = make_fpr_info(node);
    return fpr_send(node, peer_address, (void *)&info, sizeof(info), FPR_PACKET_ID_CONTROL);
}

esp_err_t fpr_broadcast_device_info(fpr_node_t *node)
{
    FPR_REQUIRE_NODE(node);
    fpr_hello_t info = make_fpr_info(node);
    return fpr_broadcast(node, (void *)&info, sizeof(info), FPR_PACKET_ID_CONTROL);
}
