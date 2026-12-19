/**
 * @file fpr_legacy.c
 * @brief Legacy protocol migration hooks (currently unwired)
 * 
 * Contains the legacy-packet migration hooks for older firmware versions.
 * They do not currently provide mixed-network compatibility.
 *
 * NOTE: currently unwired — rx.c's version gate rejects v0/v1 packets at
 * the compatibility check before any legacy dispatch, so nothing calls
 * these handlers. Retained (documented) as a migration hook should a
 * future compatibility handler ever be designed.
 * 
 * @version 2.0.0
 * @date December 2025
 */
#include "fpr/internal/fpr_legacy.h"
#include "fpr/fpr_lts.h"
#include "esp_log.h"
#include "esp_mac.h"
#include <string.h>

static const char *TAG = "fpr_legacy";

// Expected minimum packet size for v0 packets
// This should match the size of the packet structure from that era
#define FPR_V0_MIN_PACKET_SIZE 180  // Approximate, adjust based on actual v0 structure

bool fpr_legacy_is_v0_packet(const uint8_t *data, int len)
{
    /* v0 packets predate the version field entirely; the best we can do
     * is a minimum-size sniff. Callers must still check the version. */
    return (data != NULL && len >= FPR_V0_MIN_PACKET_SIZE);
}

bool fpr_legacy_handle_protocol_v0(const fpr_rx_frame_t *frame, const uint8_t *data, int len)
{
    if (frame == NULL || data == NULL) {
        ESP_LOGE(TAG, "Invalid arguments to legacy handler");
        return false;
    }
    
    ESP_LOGW(TAG, "Processing legacy (v0) packet from " MACSTR " - len: %d",
             MAC2STR(frame->src_mac), len);
    
    // Basic size check - v0 packets should still meet minimum size
    if (len < FPR_V0_MIN_PACKET_SIZE) {
        ESP_LOGW(TAG, "Legacy packet too small: %d < %d", len, FPR_V0_MIN_PACKET_SIZE);
        return false;
    }
    
    // ========== V0 -> V1 MIGRATION ==========
    // For v0 -> v1: Protocol structure is identical, just version wasn't set.
    // Return true to indicate packet can be processed with current handler.
    // This branch is presently unreachable because the receive gate rejects
    // legacy versions before dispatch.
    //
    // FUTURE: If a real legacy migration path is ever designed, add explicit
    // conversion here instead of optimistic passthrough:
    //
    // typedef struct {
    //     // Old v0/v1 packet structure fields
    // } fpr_package_v0_t;
    //
    // fpr_package_v0_t *old_pkg = (fpr_package_v0_t *)data;
    // 
    // // Convert to current format:
    // fpr_package_t new_pkg = {0};
    // new_pkg.field1 = old_pkg->old_field1;
    // new_pkg.field2 = convert_old_to_new(old_pkg->old_field2);
    // // ... etc
    //
    // // Process the converted packet
    // return process_converted_packet(&new_pkg);
    
    return true;
}

bool fpr_legacy_handle_protocol_version(code_version_t version, const fpr_rx_frame_t *frame, const uint8_t *data, int len) 
{
    /* Stub: no version-specific legacy processing exists yet (v0/v1 share
     * the packet layout). Kept so the dispatch table has a stable shape
     * when a real legacy handler is needed. */
    (void)version; (void)frame; (void)data; (void)len;
    return false;
}