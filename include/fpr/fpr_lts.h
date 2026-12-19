#pragma once

/**
 * @file fpr_lts.h
 * @brief FPR Long-Term Support (LTS) version definitions
 * 
 * This header defines version constants and compatibility boundaries
 * for the FPR protocol. Use these to determine which features are
 * available and which legacy handlers are needed.
 * 
 * @version 2.0.0
 * @date December 2025
 *
 * VERSION POLICY:
 * - Major version change: Breaking protocol changes (packet structure)
 * - Minor version change: New features, backward compatible within the major
 * - Patch version change: Bug fixes only
 *
 * COMPATIBILITY RULES:
 * - Same major version 2.x: compatible
 * - Version 0/1: rejected outright; v1 key transport was insecure
 * - Newer major versions: rejected by the future-version scaffold
 * - Extender mode remains experimental even though the version predicates
 *   describe the wire-format capability bits
 */

#include "fpr/fpr_version.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// ========== CURRENT VERSION ==========

/** Current FPR protocol version (2.0.0 - ECDH+AEAD security) */
#define FPR_PROTOCOL_VERSION        CODE_VERSION(2, 0, 0)

/** Minimum version we support receiving from. v2 is a deliberate hard
 * break: v1 peers transmit keys in plaintext and never encrypt —
 * silently interoperating with them would downgrade every session, so
 * they are rejected outright. */
#define FPR_MIN_SUPPORTED_VERSION   CODE_VERSION(2, 0, 0)

// ========== VERSION HISTORY ==========

/** Version 0 - Pre-versioning era (legacy devices) */
#define FPR_VERSION_LEGACY          CODE_VERSION(0, 0, 0)

/** Version 1.0.0 - First LTS release with host/client modes, security handshake, fragmentation.
 * INSECURE: plaintext key transport, keys never consumed by any cipher. */
#define FPR_VERSION_1_0_0           CODE_VERSION(1, 0, 0)

/** Version 2.0.0 - ECDH ephemeral key exchange + AES-256-GCM frame protection */
#define FPR_VERSION_2_0_0           CODE_VERSION(2, 0, 0)

// Future versions:
// #define FPR_VERSION_2_1_0        CODE_VERSION(2, 1,0)  // Extender mode completion

// ========== FEATURE FLAGS BY VERSION ==========

/** Check if version supports fragmented packets */
#define FPR_SUPPORTS_FRAGMENTATION(v)  CODE_VERSION_AT_LEAST(v, FPR_VERSION_1_0_0)

/** Check if version supports mesh routing */
#define FPR_SUPPORTS_MESH_ROUTING(v)   CODE_VERSION_AT_LEAST(v, FPR_VERSION_1_0_0)

/** Check if version has protocol versioning */
#define FPR_HAS_VERSIONING(v)          ((v) != FPR_VERSION_LEGACY)

// ========== COMPATIBILITY CHECKS ==========

/**
 * @brief Check the minimum supported-version floor
 * @param remote_version Version reported by remote device
 * @return true if the version is not legacy. This is not sufficient by
 * itself to prove communicability: callers must still route newer major
 * versions through the explicit newer-version rejection/handler path.
 */
static inline bool fpr_version_is_compatible(code_version_t remote_version)
{
    return CODE_VERSION_AT_LEAST(remote_version, FPR_MIN_SUPPORTED_VERSION);
}

/**
 * @brief Check if a remote version needs special handling (older or newer)
 * @param remote_version Version reported by remote device
 * @return true if current version (no special handling), false if needs legacy/new handler
 */
static inline bool fpr_version_is_current(code_version_t remote_version)
{
    // Same major version = compatible, no special handling needed
    return CODE_VERSION_SAME_MAJOR(remote_version, FPR_PROTOCOL_VERSION);
}

/**
 * @brief Check whether a remote version belongs to the legacy major range
 * @param remote_version Version reported by remote device
 * @return true for legacy versions. Current policy rejects them; this is
 * only a classification predicate for the dispatch/rejection path.
 */
static inline bool fpr_version_needs_legacy_handler(code_version_t remote_version)
{
    // Version 0 or older major version needs legacy handling
    return (remote_version == 0) || 
           CODE_VERSION_LESS_THAN(remote_version, CODE_VERSION(CODE_VERSION_MAJOR(FPR_PROTOCOL_VERSION), 0, 0));
}

/**
 * @brief Check whether a remote version is a newer major version
 * @param remote_version Version reported by remote device
 * @return true for a newer major. Current policy routes these only to
 * the explicit rejection scaffold, not a forward-compatibility parser.
 */
static inline bool fpr_version_needs_newer_handler(code_version_t remote_version)
{
    return CODE_VERSION_MAJOR(remote_version) > CODE_VERSION_MAJOR(FPR_PROTOCOL_VERSION);
}

/**
 * @brief Get the current protocol version
 * @return Current FPR protocol version
 */
static inline code_version_t fpr_get_current_version(void)
{
    return FPR_PROTOCOL_VERSION;
}

// ========== LTS UTILITY FUNCTIONS ==========

/**
 * @brief Convert version to human-readable string
 * @param version Version to convert
 * @param buf Buffer to store string (recommend at least 16 bytes)
 * @param buf_size Size of buffer
 */
esp_err_t fpr_lts_version_to_string(code_version_t version, char *buf, size_t buf_size);

/**
 * @brief Log compatibility information for debugging
 * @param remote_version Version received from remote device
 */
void fpr_lts_log_compatibility(code_version_t remote_version);

/**
 * @brief Get the minimum supported protocol version
 * @return Minimum supported version for communication
 */
code_version_t fpr_lts_get_min_supported_version(void);

/**
 * @brief Check if a specific feature is supported by a version
 * @param version Protocol version to check
 * @param feature Feature name: "fragmentation", "mesh_routing", "versioning"
 * @return true if the version supports the feature
 */
bool fpr_lts_supports_feature(code_version_t version, const char *feature);

#ifdef __cplusplus
}
#endif