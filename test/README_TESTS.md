# FPR firmware test helpers

This directory contains board-test helpers for the FPR library. They run on real ESP32 hardware through ESP-NOW; they are distinct from the host-unit-test harness in Raminox's `firmware/test/host/fpr/`.

Build them through `examples/default` as described in [QUICK_START.md](QUICK_START.md). Enable `CONFIG_FPR_TEST_MODE` and select exactly one role.

## Helper roles

### `test_fpr_host.c` / `test_fpr_host.h`

Runs a host node.

Features:

- automatic or manual connection approval
- peer discovery and peer-table logging
- optional echo of received application data
- periodic statistics
- optional `FPR_QUEUE_MODE_LATEST_ONLY` queue-mode checks

Direct-start configuration:

```c
fpr_host_test_config_t config = {
    .auto_mode = true,
    .max_peers = 5,
    .echo_enabled = true,
    .use_latest_only_mode = false,
};
esp_err_t err = fpr_host_test_start(&config);
```

`max_peers = 0` means unlimited. Passing NULL uses the built-in defaults.

### `test_fpr_client.c` / `test_fpr_client.h`

Runs a client node.

Features:

- automatic or manual host selection
- host discovery and connection status logging
- periodic test messages after connection
- reconnect monitoring after the bounded discovery loop
- optional `FPR_QUEUE_MODE_LATEST_ONLY` queue-mode checks

Direct-start configuration:

```c
fpr_client_test_config_t config = {
    .auto_mode = true,
    .scan_duration_ms = 5000,
    .message_interval_ms = 5000,
    .use_latest_only_mode = false,
};
esp_err_t err = fpr_client_test_start(&config);
```

### `test_fpr_extender.c` / `test_fpr_extender.h`

Runs the experimental extender role and logs forwarding/statistics. Use it only for mesh experiments; extender mode is not a stable production feature.

```c
esp_err_t err = fpr_extender_test_start();
```

### `test_fpr_data_sizes.c` / `test_fpr_data_sizes.h`

Runs the fragmentation/reassembly data-size test as either a receiver/echo host or a sender client. It exercises payloads of 50, 100, 150, 200, 250, 300, 350, 400, 450, 500, 600, 700, 750, 800, 850, 900, 950, and 1000 bytes with deterministic byte-pattern verification.

```c
fpr_data_size_test_config_t config = {
    .auto_mode = true,
    .test_interval_ms = 2000,
    .echo_mode = true,
};
esp_err_t err = fpr_data_size_test_host_start(&config);    // one board
esp_err_t err2 = fpr_data_size_test_client_start(&config); // other board
```

Kconfig's data-size menu can select host/client mode, echo, interval, receive timeout, and strict payload verification. See [DATA_SIZE_TEST_GUIDE.md](DATA_SIZE_TEST_GUIDE.md).

## Common runtime behavior

The helpers use static `fpr_node_t` storage through `fpr_init_at()`. They open the transport during initialization, start the node, install the role mode, run a bounded discovery loop on caller-owned static task storage, and then start the persistent reconnect/keepalive task where applicable.

The exact log text evolves with the implementation. Treat logs as diagnostics rather than a golden-output contract; the important sequence is:

1. Wi-Fi/NVS initialization succeeds.
2. The FPR node initializes and starts.
3. Host and client discover each other.
4. Approval/manual selection completes when configured.
5. The protocol-v2 security handshake reaches ESTABLISHED.
6. Application messages and optional echo traffic flow.

## Test scenarios

### Two-board host/client test

- Flash one board as Host and one as Client.
- Start the host first, then the client.
- Verify discovery, connection, periodic client messages, and host echo if enabled.

### Reconnection test

- Establish the two-board connection.
- Power-cycle or move one board out of range.
- Restore it and verify that timeout detection, rediscovery, handshake, and message flow recover.
- See [RECONNECT_TEST_GUIDE.md](RECONNECT_TEST_GUIDE.md).

### Restart/reinitialization test

- Call the appropriate `fpr_*_test_stop()`, then start the same helper again.
- Verify the static node is deinitialized and can be reinitialized without stale peers or sessions.
- See [REINITIALIZATION_FIX.md](REINITIALIZATION_FIX.md).

### Fragmentation test

- Flash one board as data-size host and one as data-size client.
- Verify each payload size, including multi-fragment sizes, passes strict byte verification or echo verification.
- See [DATA_SIZE_TEST_GUIDE.md](DATA_SIZE_TEST_GUIDE.md).

### Extender experiment

- Flash one host, one extender, and one client.
- Place the extender between the two endpoints.
- Watch forwarding counters/log output. This is a diagnostic experiment, not a guaranteed mesh feature.

## Troubleshooting

- **Compile cannot find test headers:** enable `CONFIG_FPR_TEST_MODE`; the test sources/include directory are conditional.
- **Boards never discover each other:** use the same channel and current protocol revision. Protocol v2 rejects v0/v1 peers.
- **Manual mode appears idle:** manual mode intentionally waits for host selection/approval. Use automatic mode for smoke tests.
- **Connection drops immediately:** check serial logs for AEAD/replay rejects; mixed old/new firmware is not compatible.
- **Restart fails:** confirm the test's stop function ran to completion before calling start again.
