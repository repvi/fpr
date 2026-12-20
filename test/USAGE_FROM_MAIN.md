# Calling FPR test helpers from `app_main`

The firmware test helpers can be started directly from an application when `CONFIG_FPR_TEST_MODE` is enabled. Include `fpr/fpr.h` for the library API and the relevant test header for the helper.

The helpers run their own test tasks. Your `app_main()` may return after a successful start, or continue with unrelated application work.

## Host helper

```c
#include "fpr/fpr.h"
#include "test_fpr_host.h"

void app_main(void)
{
    fpr_host_test_config_t config = {
        .auto_mode = true,
        .max_peers = 5,
        .echo_enabled = true,
        .use_latest_only_mode = false,
    };

    esp_err_t err = fpr_host_test_start(&config);
    if (err != ESP_OK) {
        ESP_LOGE("app", "host test failed: %s", esp_err_to_name(err));
    }
}
```

Query statistics from another task if needed:

```c
uint32_t discovered, connected, messages, bytes;
fpr_host_test_get_stats(&discovered, &connected, &messages, &bytes);
```

Stop and fully deinitialize the static test node with:

```c
fpr_host_test_stop();
```

## Client helper

```c
#include "fpr/fpr.h"
#include "test_fpr_client.h"

void app_main(void)
{
    fpr_client_test_config_t config = {
        .auto_mode = true,
        .scan_duration_ms = 5000,
        .message_interval_ms = 5000,
        .use_latest_only_mode = false,
    };

    esp_err_t err = fpr_client_test_start(&config);
    if (err != ESP_OK) {
        ESP_LOGE("app", "client test failed: %s", esp_err_to_name(err));
    }
}
```

Connection helpers:

```c
if (fpr_client_test_is_connected()) {
    // connected to a host
}

bool connected;
uint32_t hosts_found, messages_sent, messages_received;
fpr_client_test_get_stats(&connected, &hosts_found,
                          &messages_sent, &messages_received);
```

Stop with:

```c
fpr_client_test_stop();
```

## Extender helper

Extender mode is experimental:

```c
#include "fpr/fpr.h"
#include "test_fpr_extender.h"

void app_main(void)
{
    esp_err_t err = fpr_extender_test_start();
    if (err != ESP_OK) {
        ESP_LOGE("app", "extender test failed: %s", esp_err_to_name(err));
    }
}
```

Stop with:

```c
fpr_extender_test_stop();
```

## Data-size helper

Run the host half on one board and the client half on another:

```c
#include "fpr/fpr.h"
#include "test_fpr_data_sizes.h"

void app_main(void)
{
    fpr_data_size_test_config_t config = {
        .auto_mode = true,
        .test_interval_ms = 2000,
        .echo_mode = true,
    };

    /* Choose one: */
    fpr_data_size_test_host_start(&config);
    /* fpr_data_size_test_client_start(&config); */
}
```

Statistics and stop:

```c
uint32_t passed, failed, bytes_sent, bytes_received;
fpr_data_size_test_get_stats(&passed, &failed, &bytes_sent, &bytes_received);
fpr_data_size_test_stop();
```

## Restart rule

Always call the matching stop function before starting a helper again. The host and client stop functions stop helper tasks and call `fpr_deinit(&s_node)`, so their static node storage can be reinitialized without stale peers, security state, queues, or transport callbacks. The data-size helper's stop currently stops the node but does not deinitialize it; treat that helper as single-use per boot unless its lifecycle is fixed first.
