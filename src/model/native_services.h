/** @file native_services.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Interpreter-owned state behind the native service ABI.
 */
#pragma once
#include "goat/native_abi.h"
#include "native_invocation.h"

#include <stdbool.h>

typedef struct native_memory_block_t native_memory_block_t;

/** @brief Zero-initialize for each outer call; do not copy while blocks are live. */
typedef struct native_memory_t {
    native_memory_block_t *first;
    native_invocation_t *call; /**< Optional outer owner, valid until adapter return. */
    uint32_t(GOAT_NATIVE_CALL *exit_callback)(void *state,
                                              uint32_t count,
                                              uint32_t type,
                                              int64_t code); /**< Optional VM-owned binding. */
} native_memory_t;

/** @brief Binds empty state to interpreter callbacks, without allocating memory. */
goat_native_context_v2_t init_native_context(native_memory_t *memory);

/** @brief Internal scoped test observation of actual host context memory services.
 * Not part of either native ABI. A scope runs only on its installing OS thread;
 * ordinary execution has no observer. Callbacks must not allocate, reenter the
 * VM, modify context state, or retain pointers after the scope ends.
 */
typedef enum {
    NATIVE_MEMORY_ALLOCATE,
    NATIVE_MEMORY_FREE,
    NATIVE_MEMORY_BULK_BEGIN,
    NATIVE_MEMORY_BULK_END,
} native_memory_event_t;

typedef struct {
    void *state;
    void (*observe)(void *state,
                    bool module,
                    native_memory_event_t event,
                    const void *context,
                    const void *pointer,
                    size_t size);
} native_memory_audit_t;

/** @brief Install a borrowed test scope; returns the previous scope for restoration. */
const native_memory_audit_t *set_native_memory_test_audit(const native_memory_audit_t *audit);

/** @brief Record an observation of the real host callback, never a simulated free. */
void observe_native_memory(bool module,
                           native_memory_event_t event,
                           const void *context,
                           const void *pointer,
                           size_t size);
