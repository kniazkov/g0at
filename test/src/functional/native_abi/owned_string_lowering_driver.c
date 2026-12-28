/** @file owned_string_lowering_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Actual emitted typed string calls preserve owners while the outer context owns storage.
 */
#include "goat/native_runtime.h"
#include "lib/memory/allocate.h"
#include "model/native_services.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

uint32_t g_f2_s_s_(const goat_native_context_v2_t *,
                   uint32_t,
                   const goat_native_value_v2_t *,
                   native_string_t,
                   native_string_t,
                   native_string_t *);
uint32_t g_f3_ns_(const goat_native_context_v2_t *,
                  uint32_t,
                  const goat_native_value_v2_t *,
                  native_nullable_string_t,
                  native_string_t *);
uint32_t g_f4_s_b_(const goat_native_context_v2_t *,
                   uint32_t,
                   const goat_native_value_v2_t *,
                   native_string_t,
                   bool,
                   native_string_t *);
uint32_t g_f5_b_(const goat_native_context_v2_t *,
                 uint32_t,
                 const goat_native_value_v2_t *,
                 bool,
                 native_string_t *);

typedef struct {
    uintptr_t addresses[16];
    bool freed[16], bulk;
    size_t allocations, releases, begins, ends;
} audit_t;

static void observe(void *state,
                    bool module,
                    native_memory_event_t event,
                    const void *context,
                    const void *pointer,
                    size_t size) {
    (void)context;
    audit_t *audit = state;
    assert(!module);
    switch (event) {
        case NATIVE_MEMORY_ALLOCATE:
            assert(pointer && size && audit->allocations < 16 && !audit->bulk);
            audit->addresses[audit->allocations++] = (uintptr_t)pointer;
            break;
        case NATIVE_MEMORY_FREE: {
            assert(audit->bulk); /* No early release in this migration stage. */
            size_t i = 0;
            while (i < audit->allocations && audit->addresses[i] != (uintptr_t)pointer)
                ++i;
            assert(i < audit->allocations && !audit->freed[i]);
            audit->freed[i] = true;
            ++audit->releases;
            break;
        }
        case NATIVE_MEMORY_BULK_BEGIN:
            assert(!audit->bulk && !audit->begins++);
            audit->bulk = true;
            break;
        case NATIVE_MEMORY_BULK_END:
            assert(audit->bulk && !audit->ends++ && audit->allocations == audit->releases);
            audit->bulk = false;
            break;
    }
}

int main(int argc, char **argv) {
    bool typed_only = argc == 2 && !strcmp(argv[1], "--typed-only");
    assert(argc == 1 || typed_only);
    size_t baseline = get_allocated_memory_size();
    native_memory_t memory = {0};
    goat_native_context_v2_t context = init_native_context(&memory);
    audit_t audit = {0};
    native_memory_audit_t observer = {.state = &audit, .observe = observe};
    const native_memory_audit_t *previous = set_native_memory_test_audit(&observer);
    const gchar_t a[] = {U'a', U'b'}, b[] = {U'c', U'd'};
    goat_native_string_view_v2_t av = {a, 2}, bv = {b, 2};
    native_string_t left = g_string_borrow(av), right = g_string_borrow(bv), result;
    goat_native_value_v2_t arguments[] = {{.type = GOAT_NATIVE_STRING, .value.string = &av},
                                          {.type = GOAT_NATIVE_STRING, .value.string = &bv}};
    assert(g_f2_s_s_(&context, 2, arguments, left, right, &result) == GOAT_NATIVE_OK);
    assert(result.owner && result.owner->references == 2 && result.length == 2);
    assert(result.data == (gchar_t *)goat_native_shared_payload(result.owner) + 1);
    assert(result.data[0] == U'b' && result.data[1] == U'c' && result.data[2] == U'd');
    assert(audit.allocations == 1 && audit.addresses[0] == (uintptr_t)result.owner);
    native_string_t alias;
    /* Wrapping, joining, calling and narrowing do not discard or manufacture an owner.
       At this stage the returned descriptor is an alias in the outer context. */
    assert(g_f4_s_b_(&context, 0, NULL, result, true, &alias) == GOAT_NATIVE_OK);
    assert(alias.owner == result.owner && alias.data == result.data && alias.length == 2
           && result.owner->references == 2 && audit.allocations == 1);
    native_nullable_string_t absent;
    absent.has_value = false;
    absent.value.owner = (native_shared_t *)(uintptr_t)1;
    absent.value.data = (const gchar_t *)(uintptr_t)1;
    absent.value.length = SIZE_MAX;
    assert(g_f3_ns_(&context, 0, NULL, absent, &alias) == GOAT_NATIVE_OK);
    assert(!alias.owner && alias.length == 7 && alias.data[0] == U'm');
    assert(g_f4_s_b_(&context, 0, NULL, result, false, &alias) == GOAT_NATIVE_OK);
    assert(!alias.owner && alias.length == 7);
    assert(g_f5_b_(&context, 0, NULL, true, &alias) == GOAT_NATIVE_OK);
    assert(!alias.owner && alias.length == 2 && alias.data[0] == U'b' && alias.data[1] == U'c');
    assert(audit.allocations == 1); /* Direct static literal slice needs no allocation. */

    /* ASan's fake stack separates adapter and callee frames by megabytes, so
       the existing physical stack-distance guard can reject even a first call.
       This explicitly tagged sub-harness checks generated typed bodies without
       installing that guard. The default fixture still exercises all adapters. */
    if (typed_only) {
        goat_native_deallocate_all(&context);
        set_native_memory_test_audit(previous);
        assert(audit.allocations == 1 && audit.releases == 1 && audit.begins == 1
               && audit.ends == 1);
        assert(!memory.first && get_allocated_memory_size() == baseline);
        puts("Generated owner-aware typed bodies: one allocation, one outer free");
        return 0;
    }

    const goat_native_module_v2_t *module = goat_native_query_v2(GOAT_NATIVE_ABI_VERSION);
    assert(module && module->entry_count == 5);
    goat_native_value_v2_t external = {.type = GOAT_NATIVE_I64, .value.integer = -1};
    /* External descriptor is still exactly a frozen ABI string view. */
    assert(module->entries[1].invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, arguments, &external)
           == GOAT_NATIVE_OK);
    assert(external.type == GOAT_NATIVE_STRING && external.value.string->length == 2);
    assert(external.value.string->data[0] == U'b' && external.value.string->data[1] == U'c');
    assert(audit.allocations == 3);
    const gchar_t external_data[] = {U'x', U'y', 0, U'z'};
    goat_native_string_view_v2_t external_view = {external_data, 4};
    goat_native_value_v2_t input = {.type = GOAT_NATIVE_STRING, .value.string = &external_view};
    assert(module->entries[2].invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &input, &external)
           == GOAT_NATIVE_OK);
    assert(external.value.string->data == external_data && external.value.string->length == 4);
    assert(audit.allocations == 4); /* Ownerless identity is a borrow, not a copy. */
    assert(module->entries[0].invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &input, &external)
           == GOAT_NATIVE_OK);
    assert(external.value.string->data != external_data + 1 && external.value.string->length == 2);
    assert(external.value.string->data[0] == U'y' && external.value.string->data[1] == 0);
    assert(audit.allocations == 6); /* Ownerless nonstatic slice is conservatively copied. */
    external_view.length = 1;
    external = (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = -1};
    assert(module->entries[0].invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &input, &external)
           == GOAT_NATIVE_RESOURCE_LIMIT);
    assert(external.type == GOAT_NATIVE_I64 && external.value.integer == -1);
    assert(audit.allocations == 6 && !audit.releases && !audit.begins);
    assert(result.data[0] == U'b' && result.owner->references == 2);
    goat_native_deallocate_all(&context);
    set_native_memory_test_audit(previous);
    assert(audit.allocations == audit.releases && audit.begins == 1 && audit.ends == 1);
    assert(!memory.first && get_allocated_memory_size() == baseline);
    puts("Generated owner-aware strings: six allocations, six outer frees, no early release");
    return 0;
}
