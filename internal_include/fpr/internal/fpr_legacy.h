#pragma once

/**
 * @file fpr_legacy.h
 * @brief Legacy protocol migration hooks (currently unwired)
 *
 * These hooks are placeholders for an explicitly designed migration path.
 * They do not provide backward compatibility today: the receive-side
 * version gate rejects v0/v1 before these handlers run because the v1 key
 * transport was insecure.
 *
 * Version history:
 * - v0: pre-versioning era, no populated version field
 * - v1.0.0: initial versioned protocol, with insecure plaintext key material
 * - v2.0.0: current ECDH + AES-256-GCM protocol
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
 * @brief Legacy v0 packet hook
 *
 * Retained for a future migration design. It is not reached by the current
 * receive path and must not be treated as mixed-version support.
 */
bool fpr_legacy_handle_protocol_v0(const fpr_rx_frame_t *frame, const uint8_t *data, int len);

/**
 * @brief Minimum-size legacy packet sniff helper
 *
 * This is only a shape heuristic, not proof that a frame is a valid legacy
 * packet.
 */
bool fpr_legacy_is_v0_packet(const uint8_t *data, int len);

/** Versioned legacy migration hook; currently a stub that rejects. */
bool fpr_legacy_handle_protocol_version(code_version_t version, const fpr_rx_frame_t *frame, const uint8_t *data, int len);

#ifdef __cplusplus
}
#endif
