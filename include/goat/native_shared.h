/** @file native_shared.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Context-local sharing operations from libgoat_native, not host ABI services.
 */
#pragma once
#include "native_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Exact requested context bytes for one shared allocation on this target,
 * including its header and alignment padding, excluding host allocator bookkeeping.
 * Output is unchanged on invalid input or overflow.
 */
uint32_t goat_native_shared_allocation_size(size_t payload_size, size_t *out);

enum {
    GOAT_NATIVE_RETENTION_EXCLUSIVE = 1,
    GOAT_NATIVE_RETENTION_SHARED = 2
};

/** @brief Accumulate one independently bounded placement site's requested bytes.
 * The concrete target layout supplies size and alignment; multiplicity is finite.
 * Invalid layout or kind returns BAD_REQUEST; overflow or exceeding limit returns
 * RESOURCE_LIMIT. The accumulator is unchanged on failure. No context or body
 * is entered. The compiler must count each distinct allocation site once.
 */
uint32_t goat_native_retention_add(size_t payload_size,
                                   size_t alignment,
                                   uint32_t kind,
                                   uint64_t multiplicity,
                                   size_t limit,
                                   size_t *total);

/** @brief Allocates one shared header and aligned payload, initially one owner.
 * size counts payload bytes only. A zero-length payload has a live owner, but
 * no readable bytes. The output is published only on success; caller supplies
 * an unowned output cell. Impossible size is BAD_REQUEST, missing memory services
 * is ABI_MISMATCH. Host allocation retains the existing fatal OOM policy.
 */
uint32_t goat_native_shared_allocate(const goat_native_context_v2_t *context,
                                     size_t size,
                                     native_shared_destroy_t destroy,
                                     native_shared_t **out);

/** @brief Returns the start of the original payload, never a deallocation pointer.
 * NULL denotes a borrowed descriptor without a shared owner. Otherwise the block
 * must still be live, including during its final destructor.
 */
void *goat_native_shared_payload(native_shared_t *owner);

/** @brief Adds one owning reference; NULL is a no-op.
 * Zero is BAD_REQUEST, SIZE_MAX is RESOURCE_LIMIT. Neither error changes the count.
 * Calls require a live block in the current thread; stale pointers are invalid.
 */
uint32_t goat_native_shared_retain(native_shared_t *owner);

/** @brief Drops one owning reference; NULL is a no-op.
 * On the last release, sets the count to zero, invokes destroy(context, payload)
 * if non-NULL, then deallocates the original header exactly once. A live block
 * must be released using its original context. A destructor may release child
 * owners, but must not retain/free its containing block, invoke VM bytecode, or
 * perform bulk cleanup. The pointer becomes invalid after final release.
 */
uint32_t goat_native_shared_release(const goat_native_context_v2_t *context,
                                    native_shared_t *owner);

#ifdef __cplusplus
}
#endif
