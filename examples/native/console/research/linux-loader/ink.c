/** @file ink.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Transitive dependency with a process-visible static counter.
 */
#include <stdatomic.h>
#include <stdint.h>

uint32_t ink_next(void) {
    static _Atomic uint32_t count;
    return 10u * MARKER + atomic_fetch_add_explicit(&count, 1, memory_order_relaxed) + 1;
}
