/**
 * @file fpr_new.c
 * @brief Future Protocol Version rejection scaffold
 * 
 * Handles packets from newer protocol versions. This is currently a
 * deliberate rejection scaffold: no future packet format is implemented,
 * so unknown major versions are logged and dropped rather than parsed
 * optimistically.
 *
 * @version 2.0.0
 * @date December 2025
 */

#include "fpr/internal/fpr_new.h"
#include "esp_log.h"
#include "esp_mac.h"
#include <inttypes.h>

static const char *TAG = "fpr_new";

bool fpr_new_handle_protocol_version(code_version_t version, const fpr_rx_frame_t *frame, const uint8_t *data, int len)
{
    (void)data;
    (void)len;
    
    // Log the newer version info
    ESP_LOGW(TAG, "Received packet from future version %"PRId32".%"PRId32".%"PRId32" from " MACSTR,
             CODE_VERSION_MAJOR(version),
             CODE_VERSION_MINOR(version),
             CODE_VERSION_PATCH(version),
             MAC2STR(frame->src_mac));
    
    // For now, reject future versions as we don't know how to handle them
    // When future protocol versions are defined, add handlers here
    
    ESP_LOGI(TAG, "No handler available for future protocol version - dropping packet");
    return false;
}
