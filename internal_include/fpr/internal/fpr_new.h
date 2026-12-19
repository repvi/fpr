#pragma once

/**
 * @file fpr_new.h
 * @brief Future protocol-version rejection scaffold
 *
 * Packets with a newer major version are routed here after the generic
 * version predicates run. No future wire format is currently implemented,
 * so the handler logs and rejects them rather than guessing at compatible
 * fields. Replace that rejection only with an explicit, tested migration
 * or compatibility parser.
 *
 * @version 2.0.0
 * @date December 2025
 */

#include "fpr/fpr_config.h"
#include "fpr/fpr_lts.h"
#include "fpr/fpr_transport.h"
#include "esp_log.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Handle a packet from a future protocol major version
 *
 * Current behavior is deliberately conservative: log the version and drop
 * the packet. Do not return true unless the wire format has been decoded
 * and validated explicitly.
 *
 * @param version Protocol version of the received packet
 * @param frame Transport receive frame (source MAC, RSSI, etc.)
 * @param data Raw packet data
 * @param len Packet length
 * @return true only when a real future-version handler accepts the packet
 * @return false when the packet must be dropped
 */
bool fpr_new_handle_protocol_version(code_version_t version, const fpr_rx_frame_t *frame, const uint8_t *data, int len);

#ifdef __cplusplus
}
#endif
