# FPR data-size test guide

The data-size firmware test validates payload fragmentation, reassembly, queues, and byte accuracy on real ESP32 boards. It uses two boards: one data-size host (receiver/echo) and one data-size client (sender).

## Payloads

The client sends these 18 sizes in order:

```text
50, 100, 150, 200, 250, 300, 350, 400, 450, 500,
600, 700, 750, 800, 850, 900, 950, 1000 bytes
```

Each payload starts with a four-byte header:

- bytes 0–1: test id, 1 through 18
- bytes 2–3: payload size

The remaining bytes use a deterministic pattern derived from the test id, so the receiver can regenerate and compare the exact expected payload.

## Current verification behavior

- The host regenerates the expected payload and compares **every byte** for each received test payload.
- When echo mode is enabled, the host sends the received buffer back and the client also compares **every echoed byte** against the bytes it sent.
- Disabling echo mode removes the client's round-trip check, but does not disable the host-side byte comparison.

`CONFIG_FPR_DATA_SIZE_TEST_VERIFY_PAYLOAD` still exists in Kconfig and gates an internal helper function, but that helper is not currently called by the test loop. Do not rely on it to change pass/fail behavior until the implementation is corrected.

## Configure and build

```sh
cd examples/default
idf.py menuconfig
```

Go to **Component config → fpr**:

1. Enable **Enable FPR Test Mode**.
2. Select **Data Size Test** as the role.
3. In **Data Size Test Configuration**, choose:
   - **Host (Receiver/Echo)** on one board
   - **Client (Sender)** on the other board
4. Configure auto connection, echo mode, test interval, and receive timeout as needed.
5. Leave **Enable FPR Test Auto Start** enabled, or start the helper manually from `app_main()`.

Build and flash each board with its own role configuration:

```sh
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

## Runtime configuration

Direct callers can pass:

```c
fpr_data_size_test_config_t config = {
    .auto_mode = true,
    .test_interval_ms = 2000,
    .echo_mode = true,
};
```

Start functions:

```c
esp_err_t fpr_data_size_test_host_start(const fpr_data_size_test_config_t *config);
esp_err_t fpr_data_size_test_client_start(const fpr_data_size_test_config_t *config);
```

Passing NULL uses Kconfig-backed defaults where available:

- auto connection: enabled
- echo mode: enabled
- test interval: 2000 ms
- receive timeout: 5000 ms

`test_interval_ms` controls the delay between client test payloads. `test_rx_timeout_ms` controls both client echo waits and host receive polling.

## Pass criteria

A full client run attempts all 18 sizes. In echo mode a test passes only when:

1. the send call succeeds,
2. the echo returns before the timeout, and
3. every echoed byte matches the generated input byte-for-byte.

Independently, the host reports pass/fail for each payload it receives by strict comparison. Because both sides keep counters, use both logs when diagnosing whether corruption happened client→host, host→client, or in reassembly/receive queuing.

## Statistics

```c
uint32_t passed, failed, bytes_sent, bytes_received;
fpr_data_size_test_get_stats(&passed, &failed,
                             &bytes_sent, &bytes_received);
```

The periodic statistics task also prints the test counters plus the underlying `fpr_stats_t` packet counters.

## Failure interpretation

- **No connection:** check channel, board revision, host/client role selection, and protocol compatibility. Protocol v2 rejects v0/v1 peers.
- **Small payloads pass, larger payloads fail:** suspect fragmentation/reassembly, queue capacity, or polling intervals too short to collect all fragments.
- **Host passes but client echo fails:** forward traffic is intact; investigate the host→client direction, echo send failure, or client receive timeout.
- **Host byte mismatch:** forward-path payload corruption or reassembly ordering problem.
- **Timeout rather than mismatch:** data is incomplete or absent, not merely corrupted.
- **Counters stop early:** the client may have failed allocation or disconnected; inspect serial logs around the last test id.

## Restart limitation

`fpr_data_size_test_stop()` currently deletes the helper tasks and calls `fpr_stop(&s_node)`, but unlike the host/client helper stop functions it does **not** call `fpr_deinit(&s_node)`. Treat the data-size helper as single-use per boot unless that lifecycle gap is fixed; a reboot is the reliable way to rerun it.
