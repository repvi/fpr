# FPR hardware-test quick start

These tests run on real ESP32 boards. Host-mode tests are separate host-unit tests; the files in this directory are firmware test applications.

There are no `build_test.sh`/`build_test.ps1` scripts in the current tree. Use the `examples/default` project and Kconfig.

## Configure with Kconfig

```sh
cd examples/default
idf.py menuconfig
```

Go to **Component config → fpr** and:

1. Enable **Enable FPR Test Mode**.
2. Choose exactly one role under **Select FPR Test Role**: Host, Client, Extender, or Data Size Test.
3. Leave **Enable FPR Test Auto Start** enabled for a boot-time test.
4. Build and flash each board:

```sh
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

Use the same role configuration only where appropriate: one host and one client for the normal two-board test; one data-size host and one data-size client for the fragmentation test.

## Compile definitions

The example's `main.c` maps the Kconfig `CONFIG_FPR_TEST_*` choices to its
internal `FPR_TEST_*` macros. Defining those internal macros by hand is only
useful when embedding a helper in another application; it is not a substitute
for enabling `CONFIG_FPR_TEST_MODE`, because the fpr component uses that
Kconfig symbol to decide whether to compile the test sources.

## Normal two-board test

1. Flash one board with **Host** selected.
2. Flash a second board with **Client** selected.
3. Start the host first, then the client.
4. Watch the serial logs for discovery, connection approval/handshake, and periodic messages. Established unicast application traffic uses the protocol-v2 encrypted session.

## Extender smoke test

Extender mode is experimental. For a three-board smoke test, flash one host, one extender, and one client, then place the extender between the other boards. Use the extender log only as a diagnostic aid; it is not a stable product feature yet.

## Configuration structs

When calling the test helpers directly instead of auto-start, configure them with:

```c
fpr_host_test_config_t host_cfg = {
    .auto_mode = true,
    .max_peers = 5,
    .echo_enabled = true,
    .use_latest_only_mode = false,
};

fpr_client_test_config_t client_cfg = {
    .auto_mode = true,
    .scan_duration_ms = 5000,
    .message_interval_ms = 5000,
    .use_latest_only_mode = false,
};
```

See [USAGE_FROM_MAIN.md](USAGE_FROM_MAIN.md) for direct-call examples.

## Returning to a normal build

Disable **Enable FPR Test Mode** in menuconfig, or remove the test compile definitions, then rebuild:

```sh
idf.py fullclean
idf.py build flash monitor
```

## Troubleshooting

- **No discovery:** confirm both boards use the same Wi-Fi channel (`FPR_WIFI_CHANNEL`, or 0 for the current channel) and are close enough for ESP-NOW.
- **No connection:** protocol v2 is a hard break. Both boards must run the same current fpr revision; v1 peers are rejected.
- **Manual mode never connects:** manual client mode needs a selection callback or an explicit `fpr_client_connect()`; manual host mode needs approval through the request callback/`fpr_host_approve()`.
- **Nothing starts:** check that auto-start is enabled or that your `app_main()` calls the relevant `fpr_*_test_start()` function.
- **Build errors after changing roles:** run `idf.py fullclean` so stale generated `sdkconfig` state and objects are removed.
