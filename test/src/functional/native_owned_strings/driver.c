/** @file driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Compare raw and owner-aware producers with exact original-allocation accounting.
 */
#include "goat/native_shared.h"
#include "goat/native_strings.h"
#include "lib/memory/allocate.h"
#include "model/native_services.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

typedef struct {
    native_memory_t memory;
    goat_native_context_v2_t real;
    void *live[128];
    size_t sizes[128], allocated, released;
    bool refuse;
} audit_t;

static void *GOAT_NATIVE_CALL allocate(void *state, size_t size) {
    audit_t *audit = state;
    if (audit->refuse)
        return NULL;
    assert(audit->allocated < sizeof(audit->live) / sizeof(*audit->live));
    void *pointer = goat_native_allocate(&audit->real, size);
    audit->sizes[audit->allocated] = size;
    audit->live[audit->allocated++] = pointer;
    return pointer;
}

static void GOAT_NATIVE_CALL deallocate(void *state, void *pointer) {
    audit_t *audit = state;
    if (!pointer)
        return; /* Raw API permits releasing the canonical empty buffer. */
    size_t index = 0;
    while (index < audit->allocated && audit->live[index] != pointer)
        ++index;
    assert(pointer && index < audit->allocated);
    audit->live[index] = NULL;
    ++audit->released;
    goat_native_deallocate(&audit->real, pointer);
}

static void GOAT_NATIVE_CALL deallocate_all(void *state) {
    (void)state;
    assert(!"Ownership test must release each original allocation explicitly");
}

#define V(s) ((goat_native_string_view_v2_t){s, sizeof(s) / sizeof(gchar_t) - 1})

static void check_pair(audit_t *audit,
                       const goat_native_context_v2_t *context,
                       size_t before,
                       goat_native_string_buffer_v2_t *raw,
                       native_string_t *owned) {
    assert(raw->length == owned->length && raw->capacity == raw->length);
    if (raw->length) {
        assert(audit->allocated == before + 2);
        assert(audit->live[before] == raw->data && audit->live[before + 1] == owned->owner);
        assert(owned->owner->references == 1);
        assert(owned->data == goat_native_shared_payload(owned->owner));
        size_t bytes = (owned->length + 1) * sizeof(gchar_t), total;
        assert(goat_native_shared_allocation_size(bytes, &total) == GOAT_NATIVE_OK);
        assert(audit->sizes[before] == bytes && audit->sizes[before + 1] == total);
        assert(owned->owner->size == bytes && !MEMCMP(raw->data, owned->data, owned->length));
        assert(!raw->data[raw->length] && !owned->data[owned->length]);
    } else {
        assert(audit->allocated == before && !owned->owner && !raw->data && !owned->data);
    }
    goat_native_string_release(context, raw);
    assert(goat_native_string_drop(context, owned) == GOAT_NATIVE_OK);
    assert(audit->allocated == audit->released && !audit->memory.first);
}

#define PAIR(old_call, new_call)                                                                   \
    do {                                                                                           \
        size_t before = audit.allocated;                                                           \
        goat_native_string_buffer_v2_t raw = {0};                                                  \
        native_string_t owned = {0};                                                               \
        assert((old_call) == GOAT_NATIVE_OK);                                                      \
        assert((new_call) == GOAT_NATIVE_OK);                                                      \
        check_pair(&audit, &context, before, &raw, &owned);                                        \
    } while (0)

int main(void) {
    size_t baseline = get_allocated_memory_size();
    audit_t audit = {0};
    audit.real = init_native_context(&audit.memory);
    goat_native_services_v2_t services = *audit.real.services;
    services.allocate = allocate;
    services.deallocate = deallocate;
    services.deallocate_all = deallocate_all;
    goat_native_context_v2_t context = {&services, &audit};
    PAIR(goat_native_string_copy(&context, V(U"Я\0😀"), &raw),
         goat_native_owned_string_copy(&context, V(U"Я\0😀"), &owned));
    PAIR(goat_native_string_concat(&context, V(U"α\0"), V(U"😀"), &raw),
         goat_native_owned_string_concat(&context, V(U"α\0"), V(U"😀"), &owned));
    PAIR(goat_native_string_concat(&context, V(U""), V(U""), &raw),
         goat_native_owned_string_concat(&context, V(U""), V(U""), &owned));
    PAIR(goat_native_string_to_upper_case(&context, V(U"straße\0σ"), &raw),
         goat_native_owned_string_to_upper_case(&context, V(U"straße\0σ"), &owned));
    PAIR(goat_native_string_to_lower_case(&context, V(U"İΣ\0Ω"), &raw),
         goat_native_owned_string_to_lower_case(&context, V(U"İΣ\0Ω"), &owned));
    PAIR(goat_native_string_repeat(&context, V(U"😀\0"), 3, &raw),
         goat_native_owned_string_repeat(&context, V(U"😀\0"), 3, &owned));
    PAIR(goat_native_string_repeat(&context, V(U"😀"), 0, &raw),
         goat_native_owned_string_repeat(&context, V(U"😀"), 0, &owned));
    PAIR(goat_native_string_replace(&context, V(U"aa\0aa"), V(U"aa"), V(U"🌙"), &raw),
         goat_native_owned_string_replace(&context, V(U"aa\0aa"), V(U"aa"), V(U"🌙"), &owned));
    PAIR(goat_native_string_replace(&context, V(U"xx"), V(U"x"), V(U""), &raw),
         goat_native_owned_string_replace(&context, V(U"xx"), V(U"x"), V(U""), &owned));
    PAIR(goat_native_string_replace(&context, V(U"a\0b"), V(U""), V(U"x"), &raw),
         goat_native_owned_string_replace(&context, V(U"a\0b"), V(U""), V(U"x"), &owned));
    goat_native_string_view_v2_t args[] = {V(U"🍀\0"), V(U"Я")};
    PAIR(goat_native_string_format(&context, V(U"%1/%0/%9"), args, 2, &raw),
         goat_native_owned_string_format(&context, V(U"%1/%0/%9"), args, 2, &owned));
    PAIR(goat_native_string_format(&context, V(U"%0%1"), args, 0, &raw),
         goat_native_owned_string_format(&context, V(U"%0%1"), args, 0, &owned));
    PAIR(goat_native_str_i64(&context, INT64_MIN, &raw),
         goat_native_owned_str_i64(&context, INT64_MIN, &owned));
    double reals[] = {0.0, -0.0, 1.23456789, 1e300, INFINITY, NAN};
    for (size_t i = 0; i < sizeof(reals) / sizeof(*reals); ++i)
        PAIR(goat_native_str_f64(&context, reals[i], &raw),
             goat_native_owned_str_f64(&context, reals[i], &owned));
    PAIR(goat_native_str_bool(&context, true, &raw),
         goat_native_owned_str_bool(&context, true, &owned));
    PAIR(goat_native_str_bool(&context, false, &raw),
         goat_native_owned_str_bool(&context, false, &owned));
    PAIR(goat_native_str_char(&context, 0x1f600, &raw),
         goat_native_owned_str_char(&context, 0x1f600, &owned));
    PAIR(goat_native_str_char(&context, 0, &raw), goat_native_owned_str_char(&context, 0, &owned));

    /* A slice shares the original payload and needs no terminator at its end. */
    static const gchar_t text[] = {U' ', U'a', 0, U'😀', U' ', U' '};
    native_string_t borrowed = {text, 6, NULL}, original = {0}, part = {0}, trimmed = {0};
    PAIR(goat_native_string_substring(&context,
                                      ((goat_native_string_view_v2_t){text, 6}),
                                      1,
                                      4,
                                      &raw),
         goat_native_owned_string_substring(&context, borrowed, 1, 4, false, &owned));
    PAIR(goat_native_string_trim(&context, ((goat_native_string_view_v2_t){text, 6}), &raw),
         goat_native_owned_string_trim(&context, borrowed, false, &owned));
    size_t before = audit.allocated;
    assert(
        goat_native_owned_string_copy(&context, (goat_native_string_view_v2_t){text, 6}, &original)
        == GOAT_NATIVE_OK);
    assert(goat_native_owned_string_substring(&context, original, 1, 3, false, &part)
           == GOAT_NATIVE_OK);
    assert(part.owner == original.owner && part.data == original.data + 1 && part.length == 2);
    assert(part.data[part.length] == U'😀'); /* Not a terminated C string. */
    assert(goat_native_owned_string_trim(&context, original, false, &trimmed) == GOAT_NATIVE_OK);
    assert(trimmed.owner == original.owner && trimmed.data == original.data + 1
           && trimmed.length == 3 && trimmed.data[2] == U'😀');
    assert(original.owner->references == 3 && audit.allocated == before + 1);
    assert(goat_native_string_drop(&context, &original) == GOAT_NATIVE_OK);
    assert(goat_native_string_drop(&context, &part) == GOAT_NATIVE_OK);
    assert(trimmed.owner->references == 1 && trimmed.data[1] == 0);
    assert(goat_native_string_drop(&context, &trimmed) == GOAT_NATIVE_OK);
    assert(audit.allocated == audit.released && !audit.memory.first);

    before = audit.allocated;
    assert(goat_native_owned_string_substring(NULL, borrowed, 1, 3, true, &part) == GOAT_NATIVE_OK);
    assert(part.data == text + 1 && !part.owner && part.length == 2);
    assert(goat_native_owned_string_trim(&context, borrowed, true, &trimmed) == GOAT_NATIVE_OK);
    assert(trimmed.data == text + 1 && !trimmed.owner && trimmed.length == 3);
    assert(goat_native_string_drop(NULL, &part) == GOAT_NATIVE_OK);
    assert(goat_native_string_drop(NULL, &trimmed) == GOAT_NATIVE_OK);
    assert(goat_native_owned_string_substring(NULL, borrowed, 2, 2, false, &part)
           == GOAT_NATIVE_OK);
    assert(!part.data && !part.owner && !part.length && audit.allocated == before);

    /* Failure must never publish or consume an input reference. */
    native_string_t sentinel = {text, 1, NULL};
    part = sentinel;
    assert(goat_native_owned_string_substring(&context, borrowed, -1, 2, false, &part)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_owned_string_substring(&context, borrowed, 3, 2, false, &part)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_owned_string_substring(&context, borrowed, 1, INT64_MAX, false, &part)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_owned_string_substring(NULL, borrowed, 1, 3, false, &part)
           == GOAT_NATIVE_ABI_MISMATCH);
    assert(goat_native_owned_string_repeat(&context, V(U"x"), -1, &part)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_owned_string_repeat(&context, V(U"xx"), INT64_MAX, &part)
           == GOAT_NATIVE_BAD_REQUEST);
    goat_native_string_view_v2_t huge = {text, GOAT_NATIVE_STRING_MAX};
    assert(goat_native_owned_string_concat(&context, huge, V(U"x"), &part)
           == GOAT_NATIVE_BAD_REQUEST);
    /* The shared header makes this otherwise representable raw length
       impossible. Reject before attempting to read the synthetic huge view. */
    assert(goat_native_owned_string_copy(&context, huge, &part) == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_owned_string_replace(&context, V(U"xx"), V(U"x"), huge, &part)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_owned_string_format(&context, V(U"%0%0"), &huge, 1, &part)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_owned_string_format(&context, V(U"%0"), NULL, 1, &part)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_owned_string_concat(NULL, V(U"a"), V(U"b"), &part)
           == GOAT_NATIVE_ABI_MISMATCH);
    goat_native_services_v2_t old_services = services;
    old_services.struct_size = GOAT_NATIVE_MEMORY_SERVICES_SIZE;
    goat_native_context_v2_t old_context = {&old_services, &audit};
    assert(goat_native_owned_string_trim(&old_context, borrowed, false, &part)
           == GOAT_NATIVE_ABI_MISMATCH);
    assert(goat_native_owned_string_to_upper_case(&old_context, V(U"x"), &part)
           == GOAT_NATIVE_ABI_MISMATCH);
    audit.refuse = true;
    assert(goat_native_owned_string_concat(&context, V(U"a"), V(U"b"), &part)
           == GOAT_NATIVE_RESOURCE_LIMIT);
    assert(goat_native_owned_string_substring(&context, borrowed, 1, 3, false, &part)
           == GOAT_NATIVE_RESOURCE_LIMIT);
    assert(goat_native_owned_str_i64(&context, 42, &part) == GOAT_NATIVE_RESOURCE_LIMIT);
    goat_native_string_buffer_v2_t raw_sentinel = {.data = (gchar_t *)text,
                                                   .length = 1,
                                                   .capacity = 1};
    assert(goat_native_string_concat(&context, V(U"a"), V(U"b"), &raw_sentinel)
           == GOAT_NATIVE_RESOURCE_LIMIT);
    assert(raw_sentinel.data == text && raw_sentinel.length == 1 && raw_sentinel.capacity == 1);
    audit.refuse = false;
    assert(part.data == sentinel.data && part.length == sentinel.length && !part.owner
           && audit.allocated == before);
    assert(goat_native_owned_string_copy(&context, V(U"abc"), &original) == GOAT_NATIVE_OK);
    original.owner->references = SIZE_MAX;
    assert(goat_native_owned_string_substring(&context, original, 0, 1, false, &part)
           == GOAT_NATIVE_RESOURCE_LIMIT);
    assert(part.data == sentinel.data && part.length == sentinel.length && !part.owner
           && original.owner->references == SIZE_MAX);
    native_string_t empty_part;
    assert(goat_native_owned_string_substring(&context, original, 0, 0, false, &empty_part)
           == GOAT_NATIVE_OK);
    assert(!empty_part.owner && !empty_part.data && !empty_part.length
           && original.owner->references == SIZE_MAX);
    original.owner->references = 1;
    assert(goat_native_string_drop(&context, &original) == GOAT_NATIVE_OK);

    /* No producer has a nullable input; callers must branch before reading it. */
    native_nullable_string_t absent = {.has_value = false}, same;
    absent.value.owner = (native_shared_t *)(uintptr_t)1;
    assert(goat_native_nullable_string_acquire(NULL, &absent, false, &same) == GOAT_NATIVE_OK);
    assert(!same.has_value);
    assert(goat_native_nullable_string_drop(NULL, &same) == GOAT_NATIVE_OK);
    assert(audit.allocated == audit.released && !audit.memory.first);
    assert(get_allocated_memory_size() == baseline);
    printf("Owned/raw producer parity and exact original allocation count: %zu/%zu\n",
           audit.allocated,
           audit.released);
    return 0;
}
