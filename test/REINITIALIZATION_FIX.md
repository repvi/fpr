# FPR reinitialization regression note

This note records the reinitialization bug that the firmware test helpers now guard against. The examples below use the current explicit-node API.

## Original failure mode

Stopping and restarting a test used to leave stale peer/session state behind. A restarted client could believe it was still connected, a host could keep stale peer entries, security state could resume in the wrong stage, and the ESP-NOW peer table could disagree with the protocol peer table.

The underlying causes were incomplete teardown and reinitializing a node that had never returned to `FPR_STATE_UNINITIALIZED`.

## Current lifecycle

The board-test helpers keep static node storage:

```c
static fpr_node_t s_node;
```

Start initializes that storage and opens the transport:

```c
fpr_init_at(&s_node, "FPR-Host-Test", &FPR_INIT_CFG);
/* configure role */
fpr_start(&s_node);
fpr_set_mode(&s_node, FPR_MODE_HOST);   /* or CLIENT/EXTENDER */
```

Stop tears down helper tasks, node tasks, protocol activity, callbacks, peers, queues, security state, and the transport:

```c
fpr_host_test_stop();   /* host half */
fpr_client_test_stop(); /* client half */
```

Those stop functions end in:

```c
fpr_deinit(&s_node);
```

`fpr_init_at()` rejects reuse while the node state is not `UNINITIALIZED`, so a missed stop/deinit fails loudly instead of layering a new session over stale state.

## What teardown must cover

A correct restart clears or quiesces all of these:

- helper-created test tasks
- fpr loop/reconnect tasks using the node
- armed periodic work
- peer entries and their queues
- fragment-reassembly state
- protocol-v2 keys, handshake state, counters, and replay windows
- transport RX/TX callbacks and ESP-NOW peer registrations
- hashmap contents before the node storage is reused

## Manual regression procedure

1. Flash one board as Host and one as Client.
2. Verify discovery, protocol-v2 handshake, and data flow.
3. Stop the client helper with `fpr_client_test_stop()`.
4. Start it again with `fpr_client_test_start()`.
5. Verify a fresh handshake and resumed data flow.
6. Repeat the same stop/start cycle on the host with `fpr_host_test_stop()` / `fpr_host_test_start()`.
7. Confirm neither side logs "already initialized", keeps duplicate connected peers, or accepts application data before a fresh handshake.

## Embedding the rule

When using the library directly, pair lifecycle calls correctly:

```c
fpr_init_at(&node, "Device", &init_cfg);
/* configure, start, run */
fpr_stop_loop_task(&node);
fpr_stop_reconnect_task(&node);
fpr_stop(&node);
fpr_deinit(&node);
```

For heap nodes created with `fpr_create()`, use `fpr_destroy()` after the node and its tasks have been stopped. Do not call `fpr_destroy()` on static storage initialized with `fpr_init_at()`.
