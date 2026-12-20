# FPR reconnect and keepalive test guide

FPR has persistent reconnect/keepalive maintenance separate from the bounded discovery loop. It is driven either by `fpr_poll()` or by the reconnect task APIs.

## Current behavior

- Clients send periodic keepalive/device-info frames while connected.
- Clients detect a silent host and return that peer to a reconnectable state.
- Clients can rediscover and rehandshake when the host advertises again.
- Hosts track peer freshness and drop/reset stale client state.
- A completed protocol-v2 handshake is required again before protected unicast application traffic resumes.

The timing is configurable in Kconfig:

- `CONFIG_FPR_KEEPALIVE_INTERVAL_MS` — default 5000 ms
- `CONFIG_FPR_RECONNECT_TIMEOUT_MS` — default 15000 ms

Do not rely on the older hard-coded 3 s/5 s values; they are not the current defaults.

## API shape

The reconnect task APIs are node- and slot-based:

```c
esp_err_t fpr_start_reconnect_task(fpr_node_t *node,
                                   const fpr_task_slot_t *slot);
esp_err_t fpr_stop_reconnect_task(fpr_node_t *node);
esp_err_t fpr_reconnect_task_running(fpr_node_t *node, bool *out);
```

The non-task forms arm the same work for a caller scheduler:

```c
fpr_start_reconnect(node);
fpr_poll(node, now_ms, &next_due_ms);
fpr_stop_reconnect(node);
```

The board-test helpers use static task slots. Their discovery loop is bounded (20 s in the host/client helpers); after it exits, they start the reconnect task so connection maintenance continues indefinitely.

## Scenario 1: normal connection

1. Flash one board as Host and one as Client.
2. Start the host first, then the client.
3. Confirm discovery, approval if manual mode is enabled, security handshake, and application messages.
4. Let the bounded discovery loop finish.
5. Confirm the reconnect task starts and messages/keepalives continue.

Useful evidence in logs:

- host/client discovery lines
- connection established / handshake completion
- `[RECONNECT]` task-start lines from the test helper
- continuing periodic message or statistics output

Exact log strings are diagnostic output, not a golden contract.

## Scenario 2: host power-cycle

1. Establish a host/client connection.
2. Power-cycle the host or move it out of range.
3. After the configured timeout, the client should mark the host session stale/disconnected.
4. Restore the host.
5. The client should rediscover it, repeat approval/selection policy, complete a fresh protocol-v2 handshake, and resume application messages.

Confirm that the session is fresh rather than silently reused: reconnects must not reinstall the old ephemeral keys or reset replay protection incorrectly.

## Scenario 3: client power-cycle

1. Establish a connection.
2. Power-cycle the client.
3. The host should eventually age out/reset the stale client state.
4. When the client returns and reconnects, the host should admit it according to the configured policy and complete a fresh handshake.
5. Verify messages resume once, without duplicate connected peers or alternating split sessions.

## Scenario 4: RF loss without power-cycle

Instead of power-cycling, separate the boards or shield one radio. Restore proximity. This exercises timeout/rediscovery without losing application task state and is useful for distinguishing transport loss from reboot behavior.

## Common failures

- **No reconnect task start:** the bounded loop may still be running, or the helper was built without auto-start/background tasks.
- **Timeout never fires:** periodic work is not being driven. Check that the reconnect task exists or that your scheduler calls `fpr_poll()`.
- **Reconnect loops forever:** mixed protocol versions, mismatched channels, or a manual-mode policy with no approval/selection path can all prevent a new session.
- **Messages resume before handshake completion:** treat this as a bug. Protocol v2 requires a fresh established session before protected unicast application data is accepted.
