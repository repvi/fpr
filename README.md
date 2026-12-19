# FPR — Fast Peer Router

FPR is a lightweight peer-to-peer networking library for ESP32 devices. It uses ESP-NOW for device-to-device communication without a Wi-Fi access point, with host/client discovery, automatic or manual connection approval, fragmentation, keepalive/reconnect logic, and encrypted unicast sessions.

The wire protocol is currently **2.0.0**. This is a deliberate hard break from 1.x: protocol 1.x sent key material in plaintext and never used it in a cipher, so v1 peers are rejected rather than allowed to downgrade a session.

## Features

- Host and client roles with automatic or manual connection approval
- Explicit `fpr_node_t` protocol instances (the ESP-NOW backend still has one process-wide radio sink because ESP-NOW callbacks carry no user context)
- Ephemeral ECDH P-256 key exchange, AES-256-GCM unicast data frames, and replay protection
- Broadcast application messages
- Fragmentation/reassembly for messages larger than one ESP-NOW frame
- Peer lookup, statistics, visibility control, power/queue modes, and stale-peer pruning
- Optional caller-scheduled polling or caller-owned static FreeRTOS tasks
- Experimental extender mode for multi-hop forwarding

Broadcast and control frames are plaintext: broadcast has no per-peer session key, and control frames carry discovery/handshake material. Established unicast sessions are encrypted and authenticated. The ECDH exchange is ephemeral but **not authenticated**, so an active on-path attacker present during pairing can still interpose; do not treat pairing as proof of persistent device identity.

## Requirements

- ESP-IDF v5.x with ESP-NOW support (Raminox uses ESP-IDF v5.5.1)
- ESP32-family hardware with ESP-NOW support
- Wi-Fi initialized in a mode usable by ESP-NOW (normally STA or AP+STA) before creating a node

## Add to a project

Clone or submodule this repository under `components/` and include the public headers:

```c
#include "fpr/fpr_node.h"
```

The default radio backend is ESP-NOW. Tests may inject another `fpr_transport_t` implementation through `fpr_init_config_t.transport`.

## Host example

```c
static bool approve_join(void *user, const uint8_t *mac,
                         const char *name, uint32_t key)
{
    (void)user; (void)mac; (void)name; (void)key;
    return true;  // apply your own policy here
}

fpr_node_t *node = NULL;
fpr_create(&(fpr_node_config_t){
    .name = "Host",
    .init = FPR_INIT_CONFIG_DEFAULT(),
    .callbacks = {
        .user = NULL,
        .on_data = my_data_callback,
        .on_connection_request = approve_join,
    },
}, &node);

fpr_host_set_config(node, &(fpr_host_config_t){
    .max_peers = 4,
    .connection_mode = FPR_CONNECTION_MANUAL,
    .request_cb = NULL,  // prefer the ctx-carrying node callback above
});

ESP_ERROR_CHECK(fpr_set_mode(node, FPR_MODE_HOST));
ESP_ERROR_CHECK(fpr_start(node));
ESP_ERROR_CHECK(fpr_start_loop(node, 0));         // continuous host advertisement
ESP_ERROR_CHECK(fpr_start_reconnect(node));       // keepalive/timeout work
```

`fpr_start_loop()` and `fpr_start_reconnect()` only arm periodic work; a zero loop duration is unbounded. Either call `fpr_poll()` from your scheduler, or use `fpr_start_loop_task()` / `fpr_start_reconnect_task()` with caller-provided static task storage.

## Client example

```c
fpr_node_t *node = NULL;
fpr_create(&(fpr_node_config_t){
    .name = "Client",
    .init = FPR_INIT_CONFIG_DEFAULT(),
    .callbacks = {
        .user = NULL,
        .on_data = my_data_callback,
        .on_peer_discovered = my_discovery_callback,
    },
}, &node);

fpr_client_set_config(node, &(fpr_client_config_t){
    .connection_mode = FPR_CONNECTION_AUTO,
    .discovery_cb = NULL,
    .selection_cb = NULL,
});

ESP_ERROR_CHECK(fpr_set_mode(node, FPR_MODE_CLIENT));
ESP_ERROR_CHECK(fpr_start(node));
ESP_ERROR_CHECK(fpr_start_reconnect(node));
```

For manual selection, use `FPR_CONNECTION_MANUAL`, scan with `fpr_client_scan()`, inspect hosts with `fpr_client_list_hosts()`, and connect with `fpr_client_connect()`.

## Sending and receiving

```c
const char msg[] = "hello";
fpr_send(node, peer_mac, msg, sizeof(msg), 1);       // unicast
fpr_broadcast(node, msg, sizeof(msg), 1);            // broadcast

uint8_t buf[256];
esp_err_t err = fpr_recv_from(node, peer_mac, buf, sizeof(buf), 1000);
```

Use `FPR_PACKET_ID_CONTROL` only for FPR-internal control traffic; application package IDs should be zero or positive. Messages above the per-frame protocol window are fragmented automatically up to the 64 KiB wire sanity bound.

`fpr_recv_from()` is a blocking convenience API. Most applications should prefer the ctx-carrying `on_data` callback registered in `fpr_node_callbacks_t`.

## Documentation

- [API reference](docs/API.md)
- [State machines](docs/STATE_MACHINE.md)
- [Hardware-test helpers](test/README_TESTS.md)

## License

MIT — see [LICENSE](LICENSE).
