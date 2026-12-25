/** @file shared.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Thread-confined owning reference operations for native shared payloads.
 */
#include "goat/native_shared.h"

/** @brief Match the host's fundamental alignment, including the GCC i386 extension. */
typedef union {
    max_align_t standard;
#if defined(__i386__) && defined(__SIZEOF_FLOAT128__)
    __float128 extended;
#endif
} shared_alignment_t;

/** Header layout stays fixed; padding for the payload is not part of its stored size. */
static size_t payload_offset(void) {
    size_t alignment = _Alignof(shared_alignment_t);
    size_t remainder = sizeof(native_shared_t) % alignment;
    return sizeof(native_shared_t) + (remainder ? alignment - remainder : 0);
}

uint32_t goat_native_shared_allocate(const goat_native_context_v2_t *context,
                                     size_t size,
                                     native_shared_destroy_t destroy,
                                     native_shared_t **out) {
    size_t offset = payload_offset();
    if (!out || size > SIZE_MAX - offset)
        return GOAT_NATIVE_BAD_REQUEST;
    if (!goat_native_has_memory_services(context))
        return GOAT_NATIVE_ABI_MISMATCH;
    native_shared_t *owner = goat_native_allocate(context, offset + size);
    /* A conforming host terminates on OOM; do not publish a malformed custom result. */
    if (!owner)
        return GOAT_NATIVE_RESOURCE_LIMIT;
    *owner = (native_shared_t){.references = 1, .size = size, .destroy = destroy};
    *out = owner;
    return GOAT_NATIVE_OK;
}

void *goat_native_shared_payload(native_shared_t *owner) {
    return owner ? (unsigned char *)owner + payload_offset() : NULL;
}

uint32_t goat_native_shared_retain(native_shared_t *owner) {
    if (!owner)
        return GOAT_NATIVE_OK;
    if (!owner->references)
        return GOAT_NATIVE_BAD_REQUEST;
    if (owner->references == SIZE_MAX)
        return GOAT_NATIVE_RESOURCE_LIMIT;
    ++owner->references;
    return GOAT_NATIVE_OK;
}

uint32_t goat_native_shared_release(const goat_native_context_v2_t *context,
                                    native_shared_t *owner) {
    if (!owner)
        return GOAT_NATIVE_OK;
    if (!owner->references)
        return GOAT_NATIVE_BAD_REQUEST;
    if (!goat_native_has_memory_services(context))
        return GOAT_NATIVE_ABI_MISMATCH;
    if (--owner->references)
        return GOAT_NATIVE_OK;
    /* Keep the block allocated while its nested owned resources are destroyed.
       A reentrant release/retain of the zero-count owner is rejected. */
    if (owner->destroy)
        owner->destroy(context, goat_native_shared_payload(owner));
    goat_native_deallocate(context, owner);
    return GOAT_NATIVE_OK;
}
