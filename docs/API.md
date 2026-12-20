# FPR API Reference

Current wire protocol: **2.0.0** (`FPR_PROTOCOL_VERSION`). Protocol 2.x peers are compatible with one another; 0.x/1.x peers are rejected because protocol 1.x transported keys insecurely. Extender mode remains experimental.

The public node API is declared in `include/fpr/fpr_node.h`. Process-wide version helpers are in `include/fpr/fpr.h`; version predicates are in `include/fpr/fpr_lts.h`; custom radio backends implement `include/fpr/fpr_transport.h`.

## Model and threading

Every operation takes an explicit `fpr_node_t *`. A node owns its peer table, routes, security state, callbacks, statistics, and periodic-work state. Multiple nodes can coexist only when each uses an independent transport; the real ESP-NOW transport is single-radio and supports one open node.

The transport invokes RX/TX callbacks on its own context (the Wi-Fi task for ESP-NOW). User callbacks can therefore run outside the application task. Keep callback code short and do not destroy the node from inside a callback. Nodes never allocate task stacks: either drive `fpr_poll()` yourself or pass caller-owned static storage to the task-start APIs.

Unless noted otherwise, public functions return `ESP_OK` on success and `ESP_ERR_INVALID_ARG` for NULL or invalid arguments. Getters write through out-parameters rather than returning values directly.

## Lifecycle

```c
esp_err_t fpr_create(const fpr_node_config_t *cfg, fpr_node_t **out);
esp_err_t fpr_init_at(fpr_node_t *node, const char *name,
                      const fpr_init_config_t *config);
esp_err_t fpr_deinit(fpr_node_t *node);
void fpr_destroy(fpr_node_t *node);
```

- `fpr_create()` allocates and initializes a node. It opens the configured transport but starts no periodic work and does not mark the node started.
- `fpr_init_at()` initializes caller-provided storage. The caller needs the full private node definition; pair it with `fpr_deinit()`, not `fpr_destroy()`.
- `fpr_deinit()` stops the node, closes the transport, drains already-dispatched callbacks, and releases protocol resources while leaving caller-provided storage reusable.
- `fpr_destroy()` is for nodes made by `fpr_create()`. It is NULL-tolerant and also frees the node storage. For correct ordering, stop the node and node tasks first.

```c
esp_err_t fpr_set_callbacks(fpr_node_t *node,
                            const fpr_node_callbacks_t *callbacks);
```

Replaces the ctx-carrying callback table; NULL clears it. Node callbacks take precedence over the older ctx-less callback fields in host/client config structs.

```c
esp_err_t fpr_start(fpr_node_t *node);
esp_err_t fpr_stop(fpr_node_t *node);
esp_err_t fpr_pause(fpr_node_t *node);
esp_err_t fpr_resume(fpr_node_t *node);
esp_err_t fpr_get_state(fpr_node_t *node, fpr_state_t *out);
```

- `fpr_start()` requires the transport to report ready. A node still in `FPR_MODE_DEFAULT` is implicitly configured as CLIENT; an explicit mode selected before start is honored.
- `fpr_stop()` stops protocol activity and disarms loop/reconnect work. The transport remains owned by the node until deinit/destroy.
- `fpr_pause()` blocks sends and drops incoming traffic while preserving peers and connection state; `fpr_resume()` re-enables activity.
- States are `UNINITIALIZED`, `INITIALIZED`, `STARTED`, `PAUSED`, and `STOPPED`.

## Mode and node configuration

```c
esp_err_t fpr_set_mode(fpr_node_t *node, fpr_mode_type_t mode);
esp_err_t fpr_get_mode(fpr_node_t *node, fpr_mode_type_t *out);
```

Modes:

| Mode | Behavior |
|---|---|
| `FPR_MODE_HOST` | Advertises, accepts or rejects clients, completes security handshakes, and tracks keepalives |
| `FPR_MODE_CLIENT` | Discovers hosts, connects, sends keepalives, and reconnects |
| `FPR_MODE_EXTENDER` | Experimental forwarding/multi-hop mode |
| `FPR_MODE_BROADCAST` | Compatibility mode with no independent RX handler; broadcast sending remains available and any previously installed RX handler stays active |
| `FPR_MODE_DEFAULT` | Initial modeless state; `fpr_start()` converts it to CLIENT when left unset |

`fpr_set_mode()` applies the mode even if broadcast-peer registration fails, and returns the first setup error. Treat a failure as a poisoned node rather than continuing silently. `FPR_MODE_DEFUALT` remains as a source-compatible misspelled alias for `FPR_MODE_DEFAULT`.

```c
esp_err_t fpr_set_power_mode(fpr_node_t *node, fpr_power_mode_t mode);
esp_err_t fpr_get_power_mode(fpr_node_t *node, fpr_power_mode_t *out);
esp_err_t fpr_get_channel(fpr_node_t *node, uint8_t *out);
esp_err_t fpr_set_queue_mode(fpr_node_t *node, fpr_queue_mode_t mode);
esp_err_t fpr_get_queue_mode(fpr_node_t *node, fpr_queue_mode_t *out);
esp_err_t fpr_set_peer_queue_mode(fpr_node_t *node, const uint8_t *peer_mac,
                                  fpr_queue_mode_t mode);
esp_err_t fpr_peer_queued_packets(fpr_node_t *node, const uint8_t *peer_mac,
                                  uint32_t *out);
esp_err_t fpr_set_visibility(fpr_node_t *node, fpr_visibility_t state);
esp_err_t fpr_get_visibility(fpr_node_t *node, fpr_visibility_t *out);
```

- `FPR_POWER_LOW` stretches periodic intervals to save power; `FPR_POWER_NORMAL` is the responsive default.
- The channel is selected in `fpr_init_config_t.channel` (1–14, or 0 for current/automatic). There is no runtime channel setter in the node API.
- `FPR_QUEUE_MODE_NORMAL` queues complete packets in order. `FPR_QUEUE_MODE_LATEST_ONLY` discards older complete packets for peers whose consumer only needs current state.
- Visibility is `FPR_VISIBILITY_PUBLIC` or `FPR_VISIBILITY_PRIVATE`. The value is advertised in device-info frames, but the current implementation does not enforce discovery or connection policy from it; enforce policy in the approval/selection callbacks.

## Periodic work

```c
esp_err_t fpr_poll(fpr_node_t *node, uint32_t now_ms,
                   uint32_t *next_due_ms_out);
esp_err_t fpr_start_loop(fpr_node_t *node, uint32_t duration_ms);
esp_err_t fpr_stop_loop(fpr_node_t *node);
esp_err_t fpr_start_reconnect(fpr_node_t *node);
esp_err_t fpr_stop_reconnect(fpr_node_t *node);
```

`fpr_start_loop()` arms periodic host advertisement; client discovery is receive-driven, so the loop is currently a no-op for clients. `duration_ms` is a bounded run duration; zero means unbounded. `fpr_start_reconnect()` arms keepalive, peer-timeout, and stalled-handshake maintenance. Both merely arm work.

Each `fpr_poll(now_ms, &next)` performs at most one due loop step and one due reconnect step, then writes the delay until the next step (`UINT32_MAX` when nothing is armed). Use a monotonic millisecond clock with normal unsigned wraparound semantics.

```c
esp_err_t fpr_start_loop_task(fpr_node_t *node, uint32_t duration_ms,
                              const fpr_task_slot_t *slot, bool force_restart);
esp_err_t fpr_stop_loop_task(fpr_node_t *node);
esp_err_t fpr_loop_task_running(fpr_node_t *node, bool *out);
esp_err_t fpr_start_reconnect_task(fpr_node_t *node,
                                   const fpr_task_slot_t *slot);
esp_err_t fpr_stop_reconnect_task(fpr_node_t *node);
esp_err_t fpr_reconnect_task_running(fpr_node_t *node, bool *out);
```

The task variants arm the same work and spawn static FreeRTOS tasks using caller-provided storage:

```c
static StackType_t loop_stack[4096 / sizeof(StackType_t)];
static StaticTask_t loop_tcb;
const fpr_task_slot_t slot = {
    .stack = loop_stack,
    .stack_bytes = sizeof(loop_stack),
    .tcb = &loop_tcb,
    .priority = 5,
    .core = tskNO_AFFINITY,
};
fpr_start_loop_task(node, 30000, &slot, false);
```

A running loop task is rejected unless `force_restart` is true. Stop is cooperative: the task polls its stop flag between iterations rather than being deleted while it may hold the recursive peer lock.

## Data transmission and reception

```c
esp_err_t fpr_send(fpr_node_t *node, const uint8_t *peer_mac,
                   const void *data, size_t size,
                   fpr_package_id_t package_id);
esp_err_t fpr_send_opts(fpr_node_t *node, const uint8_t *peer_mac,
                        const void *data, size_t size,
                        const fpr_send_options_t *options);
esp_err_t fpr_broadcast(fpr_node_t *node, const void *data, size_t size,
                        fpr_package_id_t package_id);
```

- `fpr_send()` is unicast; `fpr_broadcast()` sends to the broadcast MAC.
- `fpr_send_opts()` additionally accepts `fpr_send_options_t.package_id` and `max_hops` (zero selects the default TTL).
- Payloads larger than one protocol window are fragmented automatically. `size` must be nonzero and no larger than the internal 64 KiB wire sanity bound.
- `FPR_PACKET_ID_CONTROL` is reserved for discovery, connection, security, and reconnection control traffic. Use zero or positive application package IDs.
- Once a peer completes the v2 handshake, unicast application frames to that peer are AES-256-GCM sealed. Broadcast and control frames remain plaintext.

```c
esp_err_t fpr_send_device_info(fpr_node_t *node, const uint8_t *peer_mac);
esp_err_t fpr_broadcast_device_info(fpr_node_t *node);
```

Send the device-info/control advertisement unicast or broadcast. These are primarily internal protocol helpers used by discovery, keepalive, and manual connect.

```c
esp_err_t fpr_recv_from(fpr_node_t *node, const uint8_t *peer_mac,
                        void *data, size_t data_size, uint32_t timeout_ms);
```

Blocking receive from one peer. `timeout_ms` is plain milliseconds and `UINT32_MAX` waits forever. Returns `ESP_OK` when data arrives, `ESP_ERR_TIMEOUT` when nothing arrives, `ESP_ERR_NOT_FOUND` if the peer is gone, or `ESP_ERR_INVALID_ARG` for bad arguments. Prefer `fpr_node_callbacks_t.on_data` for non-blocking reception.

## Peer table

```c
esp_err_t fpr_add_peer(fpr_node_t *node, const uint8_t *peer_mac);
esp_err_t fpr_remove_peer(fpr_node_t *node, const uint8_t *peer_mac);
esp_err_t fpr_clear_peers(fpr_node_t *node);
esp_err_t fpr_peer_count(fpr_node_t *node, size_t *out);
esp_err_t fpr_foreach_peer(fpr_node_t *node, fpr_peer_cb_t callback,
                           void *user, size_t *visited_out);
esp_err_t fpr_list_peers(fpr_node_t *node, fpr_peer_info_t *peer_array,
                         size_t max_peers, size_t *count_out);
esp_err_t fpr_peer_lookup(fpr_node_t *node, const uint8_t *peer_mac,
                          fpr_peer_info_t *info);
esp_err_t fpr_peer_find(fpr_node_t *node, const char *peer_name,
                        uint8_t *mac_out);
```

- Manual add/remove is normally unnecessary because discovery maintains the table.
- `fpr_clear_peers()` removes every peer and its radio/queue/security state.
- `fpr_foreach_peer()` exposes only an opaque internal peer pointer; use `fpr_peer_lookup()` for stable public details.
- `fpr_list_peers()` writes up to `max_peers` entries and stores the number written in `count_out`.
- `fpr_peer_find()` resolves an advertised name to a MAC or returns `ESP_ERR_NOT_FOUND`.

```c
esp_err_t fpr_peer_ping(fpr_node_t *node, const uint8_t *peer_mac,
                        uint32_t timeout_ms);
```

Actively probes reachability. If the peer was seen within the timeout the check can succeed without traffic; otherwise a device-info ping is sent and `last_seen` is watched until the deadline. The target does not send a dedicated ping reply, so use a timeout at least as long as the peer's advertisement/keepalive interval. Returns `ESP_OK` when seen, `ESP_ERR_TIMEOUT` when silent, or a propagated send error.

`fpr_peer_info_t` contains the advertised bounded name, MAC, derived `is_connected`, explicit peer `state`, hop count, RSSI, last-seen timestamp, and packets received.

## Host mode

```c
esp_err_t fpr_host_set_config(fpr_node_t *node,
                              const fpr_host_config_t *config);
esp_err_t fpr_host_get_config(fpr_node_t *node, fpr_host_config_t *config);
esp_err_t fpr_host_connected_count(fpr_node_t *node, size_t *out);
```

`fpr_host_config_t` fields:

- `max_peers`: maximum admitted peers; zero means unlimited.
- `connection_mode`: `FPR_CONNECTION_AUTO` or `FPR_CONNECTION_MANUAL`.
- `request_cb`: legacy ctx-less approval callback. Prefer `fpr_node_callbacks_t.on_connection_request`, which wins when both are present.

`connected_count` counts peers in `FPR_PEER_STATE_CONNECTED`, not merely discovered or pending peers.

```c
esp_err_t fpr_host_approve(fpr_node_t *node, const uint8_t *peer_mac);
esp_err_t fpr_host_reject(fpr_node_t *node, const uint8_t *peer_mac);
esp_err_t fpr_host_block(fpr_node_t *node, const uint8_t *peer_mac);
esp_err_t fpr_host_unblock(fpr_node_t *node, const uint8_t *peer_mac);
esp_err_t fpr_host_disconnect(fpr_node_t *node, const uint8_t *peer_mac);
```

- `approve` admits a pending manual-mode join and starts the security handshake.
- `reject` marks a pending join rejected.
- `block` wins over other states until `unblock`.
- `disconnect` tears down an established peer and wipes its session state.

The approval callback's `peer_key` argument is a legacy placeholder currently passed as zero, not cryptographic authentication.

## Client mode

```c
esp_err_t fpr_client_set_config(fpr_node_t *node,
                                const fpr_client_config_t *config);
esp_err_t fpr_client_get_config(fpr_node_t *node,
                                fpr_client_config_t *config);
```

`fpr_client_config_t` fields:

- `connection_mode`: automatic or manual connection policy.
- `discovery_cb`: legacy ctx-less peer-discovery callback. Prefer `on_peer_discovered`.
- `selection_cb`: legacy ctx-less manual host-selection callback. Prefer `on_host_selection`.

In manual mode with no selection callback, hosts are recorded as discovered but not contacted.

```c
esp_err_t fpr_client_scan(fpr_node_t *node, uint32_t duration_ms,
                          size_t *discovered_out);
esp_err_t fpr_client_list_hosts(fpr_node_t *node,
                                fpr_peer_info_t *peer_array,
                                size_t max_peers, size_t *count_out);
esp_err_t fpr_client_connect(fpr_node_t *node, const uint8_t *peer_mac,
                             uint32_t timeout_ms);
esp_err_t fpr_client_disconnect(fpr_node_t *node);
esp_err_t fpr_client_connected(fpr_node_t *node, bool *out);
esp_err_t fpr_client_host(fpr_node_t *node, uint8_t *mac_out,
                          char *name_out, size_t name_size);
```

- `scan` blocks for `duration_ms`, periodically broadcasting device-info requests, and reports how many new peer entries appeared.
- `list_hosts` copies discovered host entries for user selection.
- `connect` repeatedly sends a direct request until the peer reaches CONNECTED or the timeout expires. It attempts at least once even when `timeout_ms` is zero.
- `disconnect` resets a connected host to DISCOVERED. If the selected host is known but not connected it is currently a successful no-op; `ESP_ERR_NOT_FOUND` means no usable host entry exists.
- `client_host` prefers a CONNECTED host when one exists. Otherwise it may return any usable DISCOVERED/PENDING peer in hash iteration order; it is not a most-recent-host query. `name_out` may be NULL when only the MAC is needed.

## Diagnostics and maintenance

```c
esp_err_t fpr_get_stats(fpr_node_t *node, fpr_stats_t *stats);
esp_err_t fpr_reset_stats(fpr_node_t *node);
esp_err_t fpr_prune_stale(fpr_node_t *node, uint32_t timeout_ms,
                          size_t *removed_out);
esp_err_t fpr_print_peers(fpr_node_t *node);
```

`fpr_stats_t` counts packets sent/received/forwarded/dropped, send failures, replay-protected drops (`replay_attacks_blocked`), and current peer count. `fpr_prune_stale()` removes peers and extender routes not seen for `timeout_ms`. `fpr_print_peers()` logs the peer table through ESP-IDF logging.

## Version helpers

```c
code_version_t fpr_get_protocol_version(void);
esp_err_t fpr_get_protocol_version_string(char *buf, size_t buf_size);
code_version_t fpr_lts_get_min_supported_version(void);
esp_err_t fpr_lts_version_to_string(code_version_t version, char *buf,
                                    size_t buf_size);
void fpr_lts_log_compatibility(code_version_t remote_version);
bool fpr_lts_supports_feature(code_version_t version, const char *feature);
```

- Current and minimum supported protocol versions are both `CODE_VERSION(2, 0, 0)`.
- `fpr_version_is_compatible(v)` checks only the minimum-version floor; callers must still use `fpr_version_needs_newer_handler(v)`/`fpr_version_is_current(v)` to distinguish same-major 2.x peers from newer majors. In practice the receive gate rejects incompatible packets before role handlers run.
- `fpr_lts_supports_feature()` recognizes `"fragmentation"`, `"mesh_routing"`, and `"versioning"`. These are wire-version predicates; mesh routing/extender mode is still experimental.

## Security contract

Protocol v2 uses ephemeral P-256 ECDH plus SHA-256 key confirmation. Session keys are bound to both ephemeral public keys and both MACs; host-to-client and client-to-host directions use independent AES-256-GCM keys. Every established unicast data frame carries a counter nonce and authentication tag, and a 64-bit replay window rejects re-injected frames.

Private halves are erased after use, and teardown zeroes key material. Broadcast and control frames are plaintext. The pairing exchange is not authenticated: it prevents passive inspection, forgery, and replay of established unicast traffic, but does not prove persistent peer identity against an active man-in-the-middle present during pairing.

## Core public types

```c
typedef struct {
    const char *name;
    fpr_init_config_t init;
    fpr_node_callbacks_t callbacks;
} fpr_node_config_t;

typedef struct {
    uint8_t channel;                 /* 1-14, or 0 = current/auto */
    fpr_power_mode_t power_mode;
    fpr_queue_mode_t queue_mode;
    const fpr_transport_t *transport; /* NULL = ESP-NOW backend */
} fpr_init_config_t;

#define FPR_INIT_CONFIG_DEFAULT() { \
    .channel = 0, \
    .power_mode = FPR_POWER_NORMAL, \
    .queue_mode = FPR_QUEUE_MODE_NORMAL, \
    .transport = NULL \
}
```

```c
typedef struct {
    void *user;
    fpr_data_cb_t on_data;
    bool (*on_connection_request)(void *user, const uint8_t *peer_mac,
                                  const char *peer_name, uint32_t peer_key);
    void (*on_peer_discovered)(void *user, const uint8_t *peer_mac,
                               const char *peer_name, int8_t rssi);
    bool (*on_host_selection)(void *user, const uint8_t *peer_mac,
                              const char *peer_name, int8_t rssi);
} fpr_node_callbacks_t;
```

```c
typedef struct {
    fpr_package_id_t package_id;
    uint8_t max_hops;
} fpr_send_options_t;
```

Peer states are `DISCOVERED`, `PENDING`, `CONNECTED`, `REJECTED`, and `BLOCKED`. The detailed state-machine tables, including security-handshake transitions, are in [STATE_MACHINE.md](STATE_MACHINE.md).

## Transport port

`fpr_transport_t` is the radio backend interface:

```c
typedef struct fpr_transport {
    void *ctx;
    size_t mtu;
    esp_err_t (*open)(void *ctx, fpr_transport_rx_fn rx,
                      fpr_transport_tx_done_fn tx_done, void *sink);
    esp_err_t (*close)(void *ctx);
    esp_err_t (*add_peer)(void *ctx, const uint8_t mac[6],
                          uint8_t channel, bool encrypt);
    esp_err_t (*del_peer)(void *ctx, const uint8_t mac[6]);
    esp_err_t (*send)(void *ctx, const uint8_t mac[6],
                      const uint8_t *data, size_t len);
    esp_err_t (*set_channel)(void *ctx, uint8_t channel);
    esp_err_t (*get_mac)(void *ctx, uint8_t mac[6]);
    bool (*ready)(void *ctx);
} fpr_transport_t;
```

`open` must install RX/TX sinks; `close` must quiesce callbacks before returning. `fpr_transport_espnow()` returns the default ESP-NOW backend. The ESP-NOW adapter is the only fpr source file allowed to include ESP-NOW/Wi-Fi driver headers.
