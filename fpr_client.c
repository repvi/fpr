/**
 * @file fpr_client.c
 * @brief FPR Client Mode Implementation
 * 
 * Implements client mode functionality including host discovery,
 * connection management, and the client side of the security handshake.
 * 
 * @version 1.0.0 (Stable)
 * @date December 2025
 */

#include "fpr/fpr.h"
#include "fpr/internal/rx.h"
#include "fpr/fpr_security.h"
#include "fpr/internal/fpr_security_handshake.h"
#include "fpr/internal/fsm.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_check.h"

typedef struct {
    uint8_t mac[MAC_ADDRESS_LENGTH];
    char name[FPR_CONNECT_NAME_SIZE];
    size_t name_size; // caller buffer size (may be 0)
    bool found;
    bool found_connected;
} host_search_ctx_t;

static const char *TAG = "fpr_client";

/* Send a (re)connection request to `mac` with a consistent log line.
 * Call under _peers_lock(node) — the send path re-takes it recursively. */
static void _client_send_request(fpr_node_t *node, const uint8_t *mac, const char *what)
{
    esp_err_t err = fpr_send_device_info(node, mac);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Sent %s to host " MACSTR, what, MAC2STR(mac));
    } else {
        ESP_LOGE(TAG, "Failed to send %s: %s", what, esp_err_to_name(err));
    }
}

static void _peer_connected_cb(void *key, void *value, void *user_data)
{
    (void)key;
    FPR_PEER_TYPE *peer = (FPR_PEER_TYPE *)value;
    bool *is_connected = (bool *)user_data;
    if (peer && peer->state == FPR_PEER_STATE_CONNECTED) {
        *is_connected = true;
    }
}

esp_err_t fpr_client_connected(fpr_node_t *node, bool *out)
{
    FPR_REQUIRE_NODE(node);
    ESP_RETURN_ON_FALSE(out != NULL, ESP_ERR_INVALID_ARG, TAG, "Output is NULL");
    *out = false;
    _peers_lock(node);
    size_t count = hashmap_size(&node->peers_map);
    if (count > 0) {
        hashmap_foreach(&node->peers_map, _peer_connected_cb, out);
    }
    _peers_unlock(node);
    return ESP_OK;
}

static void _client_discover_host(fpr_node_t *node, const fpr_rx_frame_t *frame, const fpr_hello_t *info)
{
    const int8_t rssi = _rx_rssi(frame);

    // Invoke discovery callback if registered
    _cb_peer_discovered(node, frame->src_mac, info->name, rssi);

    // Check if we're already connected to a DIFFERENT host
    // Allow reconnection to the SAME host (e.g., after restart)
    FPR_PEER_TYPE *existing = _peer_from_map(node, frame->src_mac);
    bool already_connected = false;
    (void)fpr_client_connected(node, &already_connected);
    if (!existing && already_connected) {
        #if (FPR_DEBUG == 1)
        ESP_LOGW(TAG, "Already connected to a different host - ignoring %s", info->name);
        #endif
        return;
    }

    // In manual mode, consult selection callback if provided. If selection_cb is NULL,
    // treat it as an explicit "decline" and do not auto-connect.
    if (node->client_config.connection_mode == FPR_CONNECTION_MANUAL) {
        if (_cb_has_host_select(node)) {
            bool should_connect = _cb_host_select(node, frame->src_mac, info->name, rssi);
            if (!should_connect) {
                #if (FPR_DEBUG == 1)
                ESP_LOGI(TAG, "Application declined connection to host: %s", info->name);
                #endif
                // Still add as discovered but don't initiate connection
                if (!existing) {
                    _peer_add(node, frame->src_mac, info->name, false);
                }
                return;
            }
            ESP_LOGI(TAG, "Application approved connection to host: %s", info->name);
        } else {
            #if (FPR_DEBUG == 1)
            ESP_LOGI(TAG, "Manual mode and no selection callback provided - not auto-connecting to host: %s", info->name);
            #endif
            // Add as discovered but do not initiate handshake
            if (!existing) {
                _peer_add(node, frame->src_mac, info->name, false);
            }
            return;
        }
    }

    // Add as discovered FIRST (this registers the peer with ESP-NOW) - skip if already exists
    esp_err_t err = ESP_OK;
    if (!existing) {
        err = _peer_add(node, frame->src_mac, info->name, false);
    }

    if (err == ESP_OK) {
        // Send initial discovery request without keys
        _client_send_request(node, frame->src_mac, "initial discovery");

        if (node->client_config.connection_mode == FPR_CONNECTION_AUTO) {
            ESP_LOGI(TAG, "Host discovered: %s (waiting for host public key)", info->name);
        } else {
            ESP_LOGI(TAG, "Host discovered: %s (manual connection approved)", info->name);
        }
    } else {
        ESP_LOGE(TAG, "Failed to add discovered host: %s", esp_err_to_name(err));
    }
}

void _rx_client(fpr_node_t *node, const fpr_rx_frame_t *frame, const uint8_t *data, int len)
{
    #if (FPR_DEBUG_LOG_CLIENT_DATA_RECEIVE == 1)
    ESP_LOGI(TAG, "Client received packet - len: %d, from: " MACSTR ", to: " MACSTR,
             len, MAC2STR(frame->src_mac), MAC2STR(frame->dst_mac));
    #endif
    
    /* paused/size/version gates, control sanitize, peers_lock + quiesce
     * re-check — shared preamble, returns with the lock held. */
    fpr_rx_ctx_t ctx;
    if (!_rx_begin(node, frame, data, len, false, &ctx)) {
        return;
    }
    const fpr_package_t *package = ctx.package;
    const fpr_hello_t *info = &ctx.control;
    bool is_control_packet = ctx.is_control;
    bool is_broadcast = ctx.is_broadcast;

    // Handle broadcast discovery messages from host (always control packets)
    if (is_broadcast && is_control_packet) {
        // Check if we already know this host
        FPR_PEER_TYPE *known_host = _peer_from_map(node, frame->src_mac);
        if (known_host == NULL) {
            #if (FPR_DEBUG == 1)
            ESP_LOGI(TAG, "Found new host: %s (" MACSTR ")", info->name, MAC2STR(frame->src_mac));
            #endif
            _client_discover_host(node, frame, info);
        } else {
            // Known host - check if we need to reconnect (e.g., after host restart)
            // If host restarted, it lost our connection info and is broadcasting again
            // We should reinitiate connection if not fully connected
            // BUT: Don't interrupt an in-progress handshake (sec_state > NONE)
            if (known_host->state != FPR_PEER_STATE_CONNECTED || known_host->sec_state != FPR_SEC_STATE_ESTABLISHED) {
                // Only reset if we're not already in the middle of a handshake
                if (known_host->sec_state == FPR_SEC_STATE_NONE) {
                    ESP_LOGI(TAG, "Host %s broadcast received - reinitiating connection (current state=%d, connected=%d)",
                             info->name, known_host->sec_state, known_host->state == FPR_PEER_STATE_CONNECTED);
                    // Reset connection/session state and reconnect
                    _reset_peer_connection(known_host, FPR_PEER_STATE_DISCOVERED);
                    _peer_touch(known_host, frame);

                    // Decide whether to initiate handshake automatically based on mode
                    if (node->client_config.connection_mode == FPR_CONNECTION_AUTO) {
                        _client_send_request(node, frame->src_mac, "reconnection request");
                    } else {
                        // Manual mode: consult selection_cb if present; if NULL, do not auto-reconnect
                        if (_cb_has_host_select(node)) {
                            bool should_connect = _cb_host_select(node, frame->src_mac, info->name,
                                                                  _rx_rssi(frame));
                            if (should_connect) {
                                _client_send_request(node, frame->src_mac, "reconnection request");
                            } else {
                                #if (FPR_DEBUG == 1)
                                ESP_LOGI(TAG, "Manual mode: application declined reconnect to host: %s", info->name);
                                #endif
                            }
                        } else {
                            #if (FPR_DEBUG == 1)
                            ESP_LOGI(TAG, "Manual mode and no selection callback provided - not auto-reconnecting to host: %s", info->name);
                            #endif
                        }
                    }
                }
                #if (FPR_DEBUG == 1)
                else {
                    ESP_LOGD(TAG, "Ignoring broadcast - handshake in progress (state=%d)", known_host->sec_state);
                }
                #endif
            }
        }
    } else if (!is_broadcast) {
        // Handle unicast response from host (security handshake or data)
        FPR_PEER_TYPE *existing = _peer_from_map(node, frame->src_mac);
        if (existing) {
            // Update timestamp first for any unicast from known peer
            _peer_touch(existing, frame);
            
            // Handle security handshake (WiFi-style) - only for control packets (id == -1)
            // In manual mode, host initiates handshake after approval
            if (is_control_packet) {
                if (info->has_pub && !info->has_confirm) {
                    // Step 2: Received host public key
                    
                    // CRITICAL: If we receive a public key while in ESTABLISHED or later state,
                    // it means the host has restarted and lost our connection.
                    // We must reset our state and restart the handshake.
                    if (fpr_sec_at_least(existing, FPR_SEC_STATE_CONFIRM_SENT)) {
                        if (memcmp(info->pub, existing->security.peer_pub, FPR_PUBKEY_SIZE) == 0) {
                            /* SAME public key: this is a resend of the
                             * handshake we already answered — the host
                             * resends msg1 while our periodic hellos
                             * keep arriving ahead of its ack, and our
                             * msg2 may have been lost on the air.
                             * Retransmit the cached response. Resetting
                             * here instead would regenerate our keypair
                             * and split the session: the host's
                             * in-flight ack was derived from the keys
                             * this handshake already produced, so the
                             * host would report us connected while our
                             * confirm verification rejects the ack. */
                            ESP_LOGI(TAG, "Duplicate host public key from %s - retransmitting cached confirmation",
                                     existing->name);
                            fpr_hello_t cached = _connect_info(node, existing->security.local_pub,
                                                               existing->security.our_confirm);
                            (void)fpr_send(node, frame->src_mac, &cached, sizeof(cached),
                                           FPR_PACKET_ID_CONTROL);
                            _peers_unlock(node);
                            return;
                        }
                        ESP_LOGI(TAG, "Host %s appears to have restarted (received public key while in state %d) - resetting connection",
                                 existing->name, existing->sec_state);
                        _reset_peer_connection(existing, FPR_PEER_STATE_DISCOVERED);
                    }
                    
                    // Only process if we haven't already received and processed a public key
                    if (existing->sec_state < FPR_SEC_STATE_PUB_RECEIVED) {
                        // Generate keypair and send pub+confirm back
                        fpr_sec_client_handle_pub(node, frame->src_mac, existing, info);
                    }
                    #if (FPR_DEBUG == 1)
                    else {
                        ESP_LOGW(TAG, "Ignoring duplicate public key - already in handshake (current_state=%d, expected<%d)", 
                                 existing->sec_state, FPR_SEC_STATE_PUB_RECEIVED);
                    }
                    #endif
                } else if (!info->has_pub && info->has_confirm) {
                    // Step 4: Received acknowledgment from host with key confirmation
                    
                    // CRITICAL: If we're already ESTABLISHED and receive an ACK,
                    // it's likely a retransmitted packet - safe to re-verify or ignore.
                    // If we're in NONE/DISCOVERED, this is unexpected but could mean
                    // we missed the public key - let's process it anyway.
                    if (existing->sec_state == FPR_SEC_STATE_ESTABLISHED) {
                        #if (FPR_DEBUG == 1)
                        ESP_LOGD(TAG, "Received ACK while already established - likely retransmit, ignoring");
                        #endif
                        _peers_unlock(node);
                        return; // Already connected, ignore duplicate ACK
                    }
                    
                    // Process ACK if we're in the correct state (CONFIRM_SENT) or earlier
                    if (existing->sec_state == FPR_SEC_STATE_CONFIRM_SENT) {
                        // Verify and mark connected
                        fpr_sec_client_verify_ack(node, existing, info);
                    }
                    #if (FPR_DEBUG == 1)
                    else {
                        ESP_LOGW(TAG, "Ignoring ACK - wrong state (current=%d, expected=%d, has_pub=%d, has_confirm=%d)", 
                                 existing->sec_state, FPR_SEC_STATE_CONFIRM_SENT, info->has_pub, info->has_confirm);
                    }
                    #endif
                }
            }
            
            // If already connected, store application data (non-control packets)
            if (existing->state == FPR_PEER_STATE_CONNECTED && !is_control_packet) {
                // Store data from connected peers (unicast only)
                #if (FPR_DEBUG == 1)
                ESP_LOGI(TAG, "Received data from connected host: %s (id: %d)", existing->name, package->id);
                #endif
                _peer_store_data(node, frame, package);
            }
        }
    }
    _peers_unlock(node);
}

static void _host_find_cb(void *key, void *value, void *user_data)
{
    (void)key;
    FPR_PEER_TYPE *peer = (FPR_PEER_TYPE *)value;
    host_search_ctx_t *ctx = (host_search_ctx_t *)user_data;
    // Hosts we can use are DISCOVERED/PENDING/CONNECTED — REJECTED and
    // BLOCKED are deliberately excluded. Prefer a CONNECTED host over a
    // merely-known one when several peers exist.
    const bool usable = peer && peer->state <= FPR_PEER_STATE_CONNECTED;
    const bool upgrade = ctx->found && !ctx->found_connected &&
                         peer && peer->state == FPR_PEER_STATE_CONNECTED;
    if (usable && (!ctx->found || upgrade)) {
        memcpy(ctx->mac, peer->mac, MAC_ADDRESS_LENGTH);
        if (ctx->name_size > 0) {
            // copy up to caller-provided size (reserve space for NUL)
            size_t copy_len = ctx->name_size - 1;
            if (copy_len > 0) {
                strncpy(ctx->name, peer->name, copy_len);
                ctx->name[copy_len] = '\0';
            } else {
                ctx->name[0] = '\0';
            }
        } else {
            // ensure internal name buffer is NUL-terminated
            ctx->name[0] = '\0';
        }
        ctx->found = true;
        ctx->found_connected = (peer->state == FPR_PEER_STATE_CONNECTED);
    }
}

esp_err_t fpr_client_host(fpr_node_t *node, uint8_t *mac_out, char *name_out, size_t name_size)
{
    FPR_REQUIRE_NODE(node);
    ESP_RETURN_ON_FALSE(mac_out != NULL, ESP_ERR_INVALID_ARG, TAG, "MAC output buffer is NULL");

    host_search_ctx_t ctx = {
        .name_size = (name_size > 0 && name_size < FPR_CONNECT_NAME_SIZE) ? name_size : FPR_CONNECT_NAME_SIZE,
        .found = false
    };

    _peers_lock(node);
    hashmap_foreach(&node->peers_map, _host_find_cb, &ctx);
    _peers_unlock(node);

    if (!ctx.found) {
        return ESP_ERR_NOT_FOUND;
    }

    // copy results back to caller buffers
    memcpy(mac_out, ctx.mac, MAC_ADDRESS_LENGTH);
    if (name_out && name_size > 0) {
        // copy up to caller buffer, ensure NUL
        size_t cpy = name_size - 1;
        strncpy(name_out, ctx.name, cpy);
        name_out[cpy] = '\0';
    }

    return ESP_OK;
}

esp_err_t fpr_client_set_config(fpr_node_t *node, const fpr_client_config_t *config)
{
    FPR_REQUIRE_NODE(node);
    ESP_RETURN_ON_FALSE(config != NULL, ESP_ERR_INVALID_ARG, TAG, "Config is NULL");

    /* Whole-struct copy under the lock — rx callbacks read these fields
     * (connection_mode, callbacks) while holding it. */
    _peers_lock(node);
    node->client_config = *config;
    _peers_unlock(node);
    ESP_LOGI(TAG, "Client config updated: mode=%s",
             config->connection_mode == FPR_CONNECTION_AUTO ? "AUTO" : "MANUAL");
    return ESP_OK;
}

esp_err_t fpr_client_get_config(fpr_node_t *node, fpr_client_config_t *config)
{
    FPR_REQUIRE_NODE(node);
    ESP_RETURN_ON_FALSE(config != NULL, ESP_ERR_INVALID_ARG, TAG, "Config is NULL");

    /* Whole-struct copy under the lock — the setter writes under it,
     * and rx callbacks read the same fields while holding it. */
    _peers_lock(node);
    *config = node->client_config;
    _peers_unlock(node);
    return ESP_OK;
}

esp_err_t fpr_client_list_hosts(fpr_node_t *node, fpr_peer_info_t *peer_array, size_t max_peers,
                                size_t *count_out)
{
    FPR_REQUIRE_NODE(node);
    ESP_RETURN_ON_FALSE(count_out != NULL, ESP_ERR_INVALID_ARG, TAG, "Output is NULL");
    *count_out = 0;
    if (!peer_array || max_peers == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    fpr_peer_collect_ctx_t ctx = {
        .array = peer_array,
        .max_peers = max_peers,
        .count = 0,
        .connected_only = false  // List all discovered hosts
    };

    _peers_lock(node);
    hashmap_foreach(&node->peers_map, _peer_collect_cb, &ctx);
    _peers_unlock(node);
    *count_out = ctx.count;
    return ESP_OK;
}

esp_err_t fpr_client_connect(fpr_node_t *node, const uint8_t *peer_mac, uint32_t timeout_ms)
{
    FPR_REQUIRE_NODE(node);
    const TickType_t timeout = pdMS_TO_TICKS(timeout_ms);
    ESP_RETURN_ON_FALSE(peer_mac != NULL, ESP_ERR_INVALID_ARG, TAG, "Peer MAC is NULL");

    FPR_PEER_TYPE *peer = _peer_lookup_locked(node, peer_mac);
    if (peer == NULL) {
        _peers_unlock(node);
        ESP_LOGE(TAG, "Host not found - scan first");
        return ESP_ERR_NOT_FOUND;
    }

    if (peer->state == FPR_PEER_STATE_CONNECTED) {
        ESP_LOGI(TAG, "Already connected to %s", peer->name);
        _peers_unlock(node);
        return ESP_OK;
    }
    ESP_LOGI(TAG, "Connecting to host: %s (" MACSTR ")", peer->name, MAC2STR(peer_mac));
    _peers_unlock(node);

    // Send direct connection request to this specific host
    TickType_t start = xTaskGetTickCount();
    const TickType_t retry_interval = pdMS_TO_TICKS(FPR_MANUAL_CONNECT_RETRY_INTERVAL_MS);

    /* Always attempt at least once: timeout_ms == 0 must not return
     * ESP_ERR_TIMEOUT having never sent the request. The inter-attempt
     * delay is clamped to the remaining budget so a small timeout never
     * sleeps a whole retry interval before noticing the deadline. */
    for (;;) {
        esp_err_t err = fpr_send_device_info(node, peer_mac);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to send connection request: %s", esp_err_to_name(err));
        }

        // Check if connected — re-lookup under the lock each iteration;
        // the store can be freed by a concurrent remove between rounds.
        _peers_lock(node);
        peer = _peer_from_map(node, peer_mac);
        bool connected = (peer && peer->state == FPR_PEER_STATE_CONNECTED);
        _peers_unlock(node);
        if (connected) {
            ESP_LOGI(TAG, "Successfully connected to host " MACSTR, MAC2STR(peer_mac));
            return ESP_OK;
        }

        const TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= timeout) {
            break;
        }
        const TickType_t remaining = timeout - elapsed;
        vTaskDelay(remaining < retry_interval ? remaining : retry_interval);
    }

    ESP_LOGW(TAG, "Connection timeout");
    return ESP_ERR_TIMEOUT;
}

esp_err_t fpr_client_disconnect(fpr_node_t *node)
{
    FPR_REQUIRE_NODE(node);
    // Find and disconnect from connected host
    uint8_t host_mac[6];
    esp_err_t err = fpr_client_host(node, host_mac, NULL, 0);
    if (err == ESP_OK) {
        FPR_PEER_TYPE *peer = _peer_lookup_locked(node, host_mac);
        if (peer && peer->state == FPR_PEER_STATE_CONNECTED) {
            _reset_peer_connection(peer, FPR_PEER_STATE_DISCOVERED);
            ESP_LOGI(TAG, "Disconnected from host: %s", peer->name);
            _peers_unlock(node);
            return ESP_OK;
        }
        if (peer) {
            _peers_unlock(node);
            return ESP_OK;
        }
        _peers_unlock(node);
    }

    return ESP_ERR_NOT_FOUND;
}

esp_err_t fpr_client_scan(fpr_node_t *node, uint32_t duration_ms, size_t *discovered_out)
{
    FPR_REQUIRE_NODE(node);
    ESP_RETURN_ON_FALSE(discovered_out != NULL, ESP_ERR_INVALID_ARG, TAG, "Output is NULL");
    *discovered_out = 0;
    const TickType_t duration = pdMS_TO_TICKS(duration_ms);
    ESP_LOGI(TAG, "Scanning for hosts for %lu ms", (unsigned long)duration_ms);

    _peers_lock(node);
    size_t initial_count = hashmap_size(&node->peers_map);
    _peers_unlock(node);
    TickType_t start = xTaskGetTickCount();
    const TickType_t broadcast_interval = pdMS_TO_TICKS(FPR_HOST_SCAN_BROADCAST_INTERVAL_MS);
    TickType_t last_broadcast = 0;
    
    while (xTaskGetTickCount() - start < duration) {
        TickType_t now = xTaskGetTickCount();
        if (now - last_broadcast >= broadcast_interval) {
            fpr_broadcast_device_info(node);
            last_broadcast = now;
        }
        vTaskDelay(pdMS_TO_TICKS(FPR_HOST_SCAN_POLL_INTERVAL_MS));
    }
    
    _peers_lock(node);
    size_t final_count = hashmap_size(&node->peers_map);
    _peers_unlock(node);
    size_t discovered = final_count > initial_count ? final_count - initial_count : 0;
    
    ESP_LOGI(TAG, "Scan complete - discovered %u new hosts", discovered);
    *discovered_out = discovered;
    return ESP_OK;
}

/* One reconnect iteration: keepalive (when due on the caller's clock)
 * plus host-timeout / stalled-handshake checks. now_ms is the poll or
 * task epoch — whichever drives it. */
void _client_reconnect_step(fpr_node_t *node, uint32_t now_ms)
{
        const uint32_t keep_interval_ms = _power_interval(node, FPR_KEEPALIVE_INTERVAL_MS);
        // If connected, send periodic keepalive and check for host timeout
        uint8_t host_mac[MAC_ADDRESS_LENGTH];
        if (fpr_client_host(node, host_mac, NULL, 0) == ESP_OK) {
            _peers_lock(node);
            FPR_PEER_TYPE *host_peer = _peer_from_map(node, host_mac);
            if (host_peer && host_peer->state == FPR_PEER_STATE_CONNECTED) {
                // keepalive send periodically
                if ((int32_t)(now_ms - node->recon_keep_ms) >= (int32_t)keep_interval_ms) {
                    esp_err_t err = fpr_send_device_info(node, host_mac);
                    if (err != ESP_OK) {
                        ESP_LOGD(TAG, "Keepalive to host failed: %s", esp_err_to_name(err));
                    }
                    node->recon_keep_ms = now_ms;
                }

                // check last seen timestamp (in microseconds)
                int64_t age_us = esp_timer_get_time() - host_peer->last_seen;
                uint32_t timeout_ms = _power_interval(node, FPR_RECONNECT_TIMEOUT_MS);
                if ((uint64_t)FPR_US_TO_MS(age_us) > timeout_ms) {
                    ESP_LOGW(TAG, "Host timed out (age %lu ms) - marking disconnected for reconnect", (unsigned long)FPR_US_TO_MS(age_us));
                                    _reset_peer_connection(host_peer, FPR_PEER_STATE_DISCOVERED);
                }
            } else if (host_peer && host_peer->state != FPR_PEER_STATE_CONNECTED &&
                       host_peer->sec_state > FPR_SEC_STATE_NONE &&
                       host_peer->sec_state < FPR_SEC_STATE_ESTABLISHED) {
                // Handshake stalled (e.g. the host's ACK was lost). Nothing
                // else times these states out; clear them so the next host
                // broadcast can restart the handshake instead of us sitting
                // in CONFIRM_SENT forever.
                int64_t age_us = esp_timer_get_time() - host_peer->last_seen;
                uint32_t timeout_ms = _power_interval(node, FPR_RECONNECT_TIMEOUT_MS);
                if ((uint64_t)FPR_US_TO_MS(age_us) > timeout_ms) {
                    ESP_LOGW(TAG, "Handshake with host stalled in state %d - resetting",
                             host_peer->sec_state);
                                    _reset_peer_connection(host_peer, FPR_PEER_STATE_DISCOVERED);
                }
            }
            _peers_unlock(node);
        }
}


