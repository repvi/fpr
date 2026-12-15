#pragma once

/**
 * @file private_defs.h
 * @brief FPR Private Type Definitions and Structures
 * 
 * Internal data structures used by the FPR implementation.
 * These definitions are not part of the public API and may
 * change between versions.
 * 
 * @warning Internal API - subject to change without notice.
 * 
 * @version 1.0.0
 * @date December 2024
 */

#include "fpr/internal/fpr_handle.h"
#include "fpr/fpr_def.h"
#include "fpr/fpr_config.h"
#include "fpr/fpr_security.h"
#include "fpr/fpr_version.h"
#include "lib/hashmap.h"
#include "lib/hashmap_presets.h"
#include "lib/base_macros.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_mac.h"
#include "fpr/fpr_transport.h"
#include "fpr/fpr_node.h"
#include <string.h>

#define FPR_CONNECT_NAME_SIZE 32

/* Local conversion so fpr does not depend on the host app's time header. */
#define FPR_US_TO_MS(us) ((us) / 1000LL)

#define FPR_DEFAULT_MAX_HOPS 10

/* Sanity bound on declared payload sizes — 64 KiB is larger than any
 * real fpr_package_t and rejects garbage length fields early. */
#define FPR_DATA_SIZE_MAX 65535

/* Byte-exact stand-in for esp_now_peer_info_t: fpr_hello_t goes on
 * the wire as a raw struct inside fpr_package_t, so this layout is
 * part of the protocol — do not reorder, resize, or "improve" it.
 * Fields mirror ESP-NOW's (6B MAC, 16B LMK, u8 channel, int ifidx,
 * bool encrypt, void* priv) so the layout matches on every target.
 * The codec test pins every offset. */
typedef struct {
    uint8_t peer_addr[6];
    uint8_t lmk[16];
    uint8_t channel;
    int ifidx;
    bool encrypt;
    void *priv;
} fpr_wire_peer_info_t;

/* v2 handshake payload: ephemeral public keys + key-confirmation
 * hashes. No key material ever appears here — the v1 PWK/LWK plaintext
 * transport is gone. The struct must fit inside the fpr_package_t
 * payload union (asserted in fpr_security.c). */
typedef struct {
    char name[FPR_CONNECT_NAME_SIZE];
    fpr_wire_peer_info_t peer_info;
    fpr_visibility_t visibility;
    uint8_t pub[FPR_PUBKEY_SIZE];      // sender ephemeral ECDH public key
    uint8_t confirm[FPR_CONFIRM_SIZE]; // key-confirmation hash
    bool has_pub;                      // pub is included
    bool has_confirm;                  // confirm is included
} fpr_hello_t;

typedef enum {
    FPR_PACKAGE_TYPE_SINGLE = 0,
    FPR_PACKAGE_TYPE_START,
    FPR_PACKAGE_TYPE_CONTINUED,
    FPR_PACKAGE_TYPE_END
} fpr_package_type_t;

typedef struct {
    uint8_t mac[MAC_ADDRESS_LENGTH];   // Peer MAC (hashmap key)
    char name[PEER_NAME_MAX_LENGTH];
    QueueHandle_t rx_queue;
    fpr_security_keys_t security;  // Security keys for this peer
    fpr_security_state_t sec_state; // Security handshake state
    fpr_peer_state_t state;     // Connection state
    uint8_t hop_count;          // Distance from origin (0 = direct connection)
    int64_t last_seen;          // Last time we heard from this peer (microseconds, esp_timer)
    int8_t rssi;                // Signal strength
    uint32_t packets_received;  // Packets received from this peer
    uint32_t last_seq_num;      // Last received sequence number (for replay protection)
    uint32_t queued_packets;    // Number of complete packets currently in queue
    fpr_queue_mode_t queue_mode; // Queue mode for this peer (defaults to global setting)
    bool receiving_fragmented;   // True if currently receiving a multi-fragment message
    uint32_t fragment_seq_num;   // Sequence number of the fragmented message being received
    unsigned refcount;           // Blocking readers (e.g. get_data_from_peer) hold
                                 // the store alive across _peers_unlock()
    bool dead;                   // Removed from map while refcounted; freed at
                                 // last release
} fpr_peer_t;

#define FPR_PEER_TYPE fpr_peer_t

#define FPR_BROADCAST_ADDRESS {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}
#define FPR_QUEUE_LENGTH 20 // for enough data for incoming packets

/* Extender routing: a route is keyed by FINAL destination MAC (the
 * packet's origin/dest fields), not by the immediate sender — the peer
 * table answers "who did I hear", the route table answers "who do I
 * send to in order to reach X". */
typedef struct {
    uint8_t dest_mac[MAC_ADDRESS_LENGTH];      // route key (owned copy)
    uint8_t next_hop_mac[MAC_ADDRESS_LENGTH];  // direct neighbor to send to
    uint8_t hop_count;                         // distance to destination
    int64_t last_seen;                         // last route refresh (us)
} fpr_route_entry_t;

#define FPR_PROTOCOL_DATA_INT_SIZE 45

typedef struct {
    union {
        int data_int[FPR_PROTOCOL_DATA_INT_SIZE];
        uint8_t general_data[FPR_PROTOCOL_DATA_INT_SIZE * sizeof(int)];
        fpr_hello_t connect_info;
        // customized struct here
    } payload;
    
    fpr_package_type_t package_type;
    fpr_package_id_t id;
    
    // Routing fields for mesh forwarding
    uint8_t origin_mac[MAC_ADDRESS_LENGTH];      // Original sender
    uint8_t dest_mac[MAC_ADDRESS_LENGTH];        // Final destination (broadcast if all 0xFF)
    uint8_t hop_count;          // Current hop number
    uint8_t max_hops;           // Maximum allowed hops (TTL)
    code_version_t version;   // Protocol version
    
    uint16_t payload_size;      // Actual bytes used in protocol union for this packet
    uint32_t sequence_num;      // Sequence number for replay protection

    uint8_t reserved[10]; // Padding for alignment (reduced to account for sequence_num)
} fpr_package_t;

/* MTU check lives in fpr_transport_espnow.c (the only file that knows
 * the transport's max frame). */

/* The node struct — `struct fpr_node` is the tag the public opaque
 * fpr_node_t resolves to. Re-typedef'd here (same type, legal in C11)
 * so callers with the full definition can declare their own storage. */
typedef struct fpr_node {
    HashMap peers_map;
    /* Recursive mutex serializing peers_map and the peer stores it owns.
     * Recursive because RX-path callbacks (on_data, request_cb)
     * legitimately re-enter peer APIs (remove/approve) on the same task
     * while the map lock is held. */
    SemaphoreHandle_t peers_lock;
    HashMap routes_map;            // Extender routes keyed by dest MAC
    char name[PEER_NAME_MAX_LENGTH];
    uint8_t mac[MAC_ADDRESS_LENGTH];
    fpr_visibility_t visibility;
    fpr_mode_type_t current_mode;
    
    // Connection control (host mode)
    fpr_host_config_t host_config;
    
    // Connection control (client mode)
    fpr_client_config_t client_config;
    
    // Network statistics
    struct {
        uint32_t packets_sent;
        uint32_t packets_received;
        uint32_t packets_forwarded;
        uint32_t packets_dropped;
        uint32_t send_failures;
        uint32_t replay_attacks_blocked;  // Replay attack counter
    } stats;

    /* Host-mode ephemeral ECDH keypair, generated once per host-mode
     * session and shared across client pairings; zeroed on mode exit /
     * deinit. Never transmitted — only host_pub crosses the wire. */
    uint8_t host_priv[FPR_PRIVKEY_SIZE];
    uint8_t host_pub[FPR_PUBKEY_SIZE];
    bool host_keypair_valid;
    TaskHandle_t loop_task;
    TaskHandle_t reconnect_task;
    /* Cooperative task shutdown: each task polls its flag once per poll
     * interval and self-deletes after clearing its own handle slot.
     * Stop paths set the flag and join on the handle going NULL instead
     * of vTaskDelete — a task killed while holding peers_lock strands
     * the recursive mutex for every later caller. */
    volatile bool loop_stop_requested;
    volatile bool reconnect_stop_requested;
    fpr_state_t state;                // Current network state
    
    // Channel and power management
    uint8_t channel;                  // WiFi channel (1-14, 0 = auto)
    fpr_power_mode_t power_mode;      // Power management mode
    uint32_t tx_sequence_num;         // Outgoing sequence number counter
    
    // Queue management
    fpr_queue_mode_t default_queue_mode;  // Default queue mode for new peers

    /* Radio port — every esp_now/esp_wifi call goes through here
     * (fpr_transport_espnow by default; a fake under tests). */
    const fpr_transport_t *transport;
    /* Mode protocol handler, installed by set_mode. The first arg is
     * always this node — the transport passes it back through its
     * ctx-less sink. */
    void (*rx_handler)(struct fpr_node *self,
                       const fpr_rx_frame_t *frame,
                       const uint8_t *data, int len);

    /* Application callbacks (ctx-carrying). Checked first at each
     * invocation site; the ctx-less config fields (request_cb,
     * discovery_cb, selection_cb in host_config/client_config) remain
     * the fallback so config-based callers behave identically. */
    fpr_node_callbacks_t callbacks;

    /* Periodic-work scheduling for fpr_poll(). The node tasks run the
     * same step bodies; these fields are the shared "armed/due" state
     * (ms, caller-supplied epoch for poll; xTaskGetTickCount-based for
     * tasks). */
    bool loop_armed;
    bool reconnect_armed;
    uint32_t loop_next_due_ms;
    uint32_t reconnect_next_due_ms;
    uint32_t loop_duration_ms;         /* configured bound; 0 = forever */
    uint32_t loop_deadline_ms;         /* anchored on first poll call */
    uint32_t recon_keep_ms;            /* last keepalive (poll epoch) */

    /* false for caller-provided storage (fpr_init_at): static nodes
     * keep peers_lock process-lifetime — ESP-NOW callback drain is not
     * guaranteed by IDF, so a straggler may still take the lock after
     * deinit. Heap nodes own their lock and free it on destroy
     * (transport close() drains first). */
    bool owns_storage;
} fpr_node_t;

