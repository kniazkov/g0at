/**
 * @file static_publication.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Publish immutable data shared by independently executing VMs.
 */

#pragma once

#include <stdatomic.h>
#include <stdbool.h>

typedef atomic_int static_publication_t;

enum {
    STATIC_UNCLAIMED,
    STATIC_INITIALIZING,
    STATIC_PUBLISHED
};

/** A zero-initialized guard grants initialization to exactly one caller.
 * Other callers acquire the complete value. Only use for bounded, non-failing
 * initialization that cannot recurse on the same guard or run user code.
 */
static inline bool claim_static_publication(static_publication_t *guard) {
    if (atomic_load_explicit(guard, memory_order_acquire) == STATIC_PUBLISHED)
        return false;
    int state = STATIC_UNCLAIMED;
    if (atomic_compare_exchange_strong_explicit(guard,
                                                &state,
                                                STATIC_INITIALIZING,
                                                memory_order_relaxed,
                                                memory_order_relaxed))
        return true;
    while (atomic_load_explicit(guard, memory_order_acquire) != STATIC_PUBLISHED) {
        /* Only the first construction can contend, not subsequent reads. */
    }
    return false;
}

/** Release all object and table fields together, not just the first slot. */
static inline void finish_static_publication(static_publication_t *guard) {
    atomic_store_explicit(guard, STATIC_PUBLISHED, memory_order_release);
}
