/** @file extension_call_token.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Non-repeating process-local extension call identities.
 */
#pragma once
#include <stdatomic.h>
#include <stdint.h>

/** Reserve a strictly increasing nonzero identity. Exhaustion is permanent;
 * never wrap and thereby make a retired opaque call valid again. The same
 * helper can be exercised with an independent near-exhaustion test counter. */
static inline uintptr_t next_extension_call_token(atomic_uintptr_t *sequence) {
    uintptr_t previous = atomic_load_explicit(sequence, memory_order_relaxed);
    while (previous != UINTPTR_MAX) {
        uintptr_t next = previous + 1;
        if (atomic_compare_exchange_weak_explicit(sequence,
                                                  &previous,
                                                  next,
                                                  memory_order_relaxed,
                                                  memory_order_relaxed))
            return next;
    }
    return 0;
}
