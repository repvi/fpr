#pragma once

/**
 * @file fpr_handle.h
 * @brief FPR Protocol Version Handler
 * 
 * This module handles protocol version compatibility checking for
 * incoming packets. It accepts the current 2.x wire family directly,
 * rejects v0/v1 as insecure legacy versions, and sends newer majors only
 * to the explicit future-version rejection scaffold.
 * 
 * @version 2.0.0
 * @date December 2025
 */

#include "fpr/fpr_lts.h"
#include "fpr/fpr_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Handle protocol version routing for received packets
 * 
 * Examines the version field in received packets and determines
 * whether the packet may be processed:
 * - v0/v1 (legacy): rejected before payload processing
 * - v2.x (current major): processed directly
 * - v3+ (future): routed to the explicit rejection scaffold
 * 
 * @param frame Transport receive frame (source/dest MAC, RSSI)
 * @param data Raw packet data
 * @param len Packet length
 * @param version Protocol version from packet header
 * @return true if packet should be processed, false if rejected
 */
bool fpr_version_dispatch(const fpr_rx_frame_t *frame, const uint8_t *data, int len, code_version_t version);

#ifdef __cplusplus
}
#endif