/** @file extension_call.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Minimal trusted host frame for the mandatory extension v1 services.
 */
#pragma once
#include "goat/extension.h"

#include <stdbool.h>

/** Internal host-owned storage, zero-initialized before first use. While
 * active it must remain at a stable address and be used only by the owning OS
 * thread. The opaque SDK handle is an identity, not this record's address. */
typedef struct extension_call_frame_t {
    struct extension_call_frame_t *previous; /**< Enclosing host frame, if any. */
    goat_extension_call_v1 *token;           /**< Unique borrowed opaque identity. */
    uint32_t argc;                           /**< Number of supplied arguments. */
    void *state;                             /**< Borrowed state, not an owned allocation. */
} extension_call_frame_t;

/** The actual mandatory v1 service prefix, immutable for the host lifetime.
 * Returns NULL on targets outside the qualified opaque-pointer representation.
 * Supplying this table does not install a loader, activate code or publish a VM. */
const goat_extension_api_v1 *get_extension_call_api(void);

/** Enter a host-owned frame on the current OS thread. The caller owns every
 * underlying lifetime and must exit the frame before releasing its state.
 * Nested entry suspends the outer descriptor. On failure (nonempty frame,
 * unrepresentable count, unsupported target or exhausted identity), return
 * NULL and leave the current frame unchanged. No extension code or allocation here. */
goat_extension_call_v1 *
begin_extension_call(extension_call_frame_t *frame, size_t argc, void *state);

/** Leave only the exact current frame/token on its owning OS thread. Wrong
 * thread, stale or out-of-order end fails without touching the frame. On
 * success clear all borrowed data and restore the enclosing frame. */
bool end_extension_call(extension_call_frame_t *frame, goat_extension_call_v1 *call);
