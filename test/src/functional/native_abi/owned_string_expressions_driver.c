/** @file owned_string_expressions_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Observe exact temporary release boundaries while an emitted frame is still running.
 */
#include "goat/native_runtime.h"
#include "lib/memory/allocate.h"
#include "model/native_services.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

uint32_t g_f1_s_(const goat_native_context_v2_t *,
                 uint32_t,
                 const goat_native_value_v2_t *,
                 native_string_t,
                 native_string_t *);
uint32_t g_f2_s_s_(const goat_native_context_v2_t *,
                   uint32_t,
                   const goat_native_value_v2_t *,
                   native_string_t,
                   native_string_t,
                   native_string_t *);
uint32_t g_f3_s_s_(const goat_native_context_v2_t *,
                   uint32_t,
                   const goat_native_value_v2_t *,
                   native_string_t,
                   native_string_t,
                   native_string_t *);
uint32_t g_f4_s_(const goat_native_context_v2_t *,
                 uint32_t,
                 const goat_native_value_v2_t *,
                 native_string_t,
                 native_string_t *);
uint32_t g_f5_s_(const goat_native_context_v2_t *,
                 uint32_t,
                 const goat_native_value_v2_t *,
                 native_string_t,
                 native_string_t *);
uint32_t g_f6_s_s_b_(const goat_native_context_v2_t *,
                     uint32_t,
                     const goat_native_value_v2_t *,
                     native_string_t,
                     native_string_t,
                     bool,
                     native_string_t *);
uint32_t g_f7_s_i_(const goat_native_context_v2_t *,
                   uint32_t,
                   const goat_native_value_v2_t *,
                   native_string_t,
                   int64_t,
                   native_numeric_t *);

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
    if (event == NATIVE_MEMORY_ALLOCATE) {
        assert(pointer && size && audit->allocations < 16 && !audit->bulk);
        for (size_t i = 0; i < audit->allocations; ++i)
            assert(audit->freed[i] || audit->addresses[i] != (uintptr_t)pointer);
        audit->addresses[audit->allocations++] = (uintptr_t)pointer;
    } else if (event == NATIVE_MEMORY_FREE) {
        size_t i = 0;
        while (i < audit->allocations
               && (audit->freed[i] || audit->addresses[i] != (uintptr_t)pointer))
            ++i;
        assert(i < audit->allocations);
        audit->freed[i] = true;
        ++audit->releases;
    } else if (event == NATIVE_MEMORY_BULK_BEGIN) {
        assert(!audit->bulk);
        audit->bulk = true;
        ++audit->begins;
    } else {
        assert(event == NATIVE_MEMORY_BULK_END && audit->bulk
               && audit->allocations == audit->releases);
        audit->bulk = false;
        ++audit->ends;
    }
}

typedef struct {
    int64_t value;
    size_t allocations, releases, references;
} checkpoint_t;

static audit_t *current_audit;
static const checkpoint_t *expected;
static size_t expected_count, observed, fail_at;

static uint32_t GOAT_NATIVE_CALL output(void *state, int64_t value) {
    (void)state;
    assert(current_audit && observed < expected_count && !current_audit->bulk
           && !current_audit->begins);
    checkpoint_t point = expected[observed++];
    assert(point.value == value && point.allocations == current_audit->allocations
           && point.releases == current_audit->releases);
    /* All live allocations are shared owners here, before adapter publication. */
    size_t references = 0;
    for (size_t i = 0; i < current_audit->allocations; ++i)
        if (!current_audit->freed[i]) {
            const native_shared_t *owner = (const native_shared_t *)current_audit->addresses[i];
            assert(owner->references && owner->references < 16);
            references += owner->references;
        }
    printf("callback %lld: alloc=%zu released=%zu refs=%zu (expected %zu)\n",
           (long long)value,
           current_audit->allocations,
           current_audit->releases,
           references,
           point.references);
    assert(references == point.references);
    return observed == fail_at ? GOAT_NATIVE_HOST_EXCEPTION : GOAT_NATIVE_OK;
}

static void begin(audit_t *audit, const checkpoint_t *points, size_t count, size_t fail) {
    assert(audit->allocations == audit->releases && !audit->bulk && !audit->begins);
    *audit = (audit_t){0};
    current_audit = audit;
    expected = points;
    expected_count = count;
    observed = 0;
    fail_at = fail;
}

static void end(void) {
    assert(observed == expected_count);
}

static void assert_value(native_string_t value, const gchar_t *text, size_t length) {
    assert(value.length == length && !memcmp(value.data, text, length * sizeof(gchar_t)));
}

static void assert_empty(const audit_t *audit) {
    assert(audit->allocations == audit->releases && !audit->begins && !audit->ends);
}

int main(int argc, char **argv) {
    bool typed_only = argc == 2 && !strcmp(argv[1], "--typed-only");
    assert(argc == 1 || typed_only);
    size_t baseline = get_allocated_memory_size();
    native_memory_t memory = {0};
    goat_native_context_v2_t context = init_native_context(&memory);
    goat_native_services_v2_t services = *context.services;
    services.println_int = output;
    context.services = &services;
    audit_t audit = {0};
    native_memory_audit_t observer = {.state = &audit, .observe = observe};
    const native_memory_audit_t *previous = set_native_memory_test_audit(&observer);
    native_string_t a = g_string_borrow((goat_native_string_view_v2_t){U"ab", 2});
    native_string_t b = g_string_borrow((goat_native_string_view_v2_t){U"cd", 2});
    native_string_t result, original;

    /* Direct substring returning an interior owner, independent of the caller's reference. */
    assert(goat_native_owned_string_copy(&context,
                                         (goat_native_string_view_v2_t){U"abcd", 4},
                                         &original)
           == GOAT_NATIVE_OK);
    assert(g_f1_s_(&context, 0, NULL, original, &result) == GOAT_NATIVE_OK);
    assert(result.owner == original.owner && result.data == original.data + 1
           && original.owner->references == 2);
    assert_value(result, U"bc", 2);
    assert(goat_native_string_drop(&context, &result) == GOAT_NATIVE_OK);
    assert(goat_native_string_drop(&context, &original) == GOAT_NATIVE_OK);
    assert_empty(&audit);

    static const checkpoint_t calculate[] = {{10, 1, 0, 2}, {20, 2, 1, 2}};
    begin(&audit, calculate, 2, 0);
    assert(g_f2_s_s_(&context, 0, NULL, a, b, &result) == GOAT_NATIVE_OK);
    end();
    assert_value(result, U"bc", 2);
    assert(result.owner == (native_shared_t *)audit.addresses[0]
           && result.data == (gchar_t *)goat_native_shared_payload(result.owner) + 1
           && result.owner->references == 1 && audit.allocations == 2 && audit.releases == 1);
    assert(result.data[2] == U'd');
    assert(goat_native_string_drop(&context, &result) == GOAT_NATIVE_OK);
    assert_empty(&audit);

    /* The length expression pins x during output, then drops its capture before
       the following callback. The independent y buffer never aliases x. */
    static const checkpoint_t independent[] = {{4, 2, 0, 3}, {30, 2, 0, 2}};
    begin(&audit, independent, 2, 0);
    assert(g_f3_s_s_(&context, 0, NULL, a, b, &result) == GOAT_NATIVE_OK);
    end();
    assert_value(result, U"abcd", 4);
    assert(result.owner == (native_shared_t *)audit.addresses[1] && result.owner->references == 1
           && audit.freed[0] && !audit.freed[1]);
    assert(goat_native_string_drop(&context, &result) == GOAT_NATIVE_OK);
    assert_empty(&audit);

    static const checkpoint_t borrowed[] = {{40, 2, 1, 1}};
    begin(&audit, borrowed, 1, 0);
    assert(goat_native_owned_string_copy(&context, g_string_view(a), &original) == GOAT_NATIVE_OK);
    assert(g_f4_s_(&context, 0, NULL, original, &result) == GOAT_NATIVE_OK);
    end();
    assert(result.owner == original.owner && result.data == original.data
           && original.owner->references == 2 && audit.freed[1]);
    assert(goat_native_string_drop(&context, &result) == GOAT_NATIVE_OK);
    assert(goat_native_string_drop(&context, &original) == GOAT_NATIVE_OK);
    assert_empty(&audit);

    /* Receiver was pinned before changing x; the ignored argument cannot free
       its backing storage. After assignment only the new lexical x remains. */
    static const checkpoint_t capture[] = {{50, 2, 1, 1}};
    begin(&audit, capture, 1, 0);
    assert(g_f5_s_(&context, 0, NULL, a, &result) == GOAT_NATIVE_OK);
    end();
    assert_value(result, U"ab", 2);
    assert(result.owner == (native_shared_t *)audit.addresses[1]
           && result.data == (gchar_t *)goat_native_shared_payload(result.owner) + 1
           && result.owner->references == 1);
    assert(goat_native_string_drop(&context, &result) == GOAT_NATIVE_OK);
    assert_empty(&audit);

    static const checkpoint_t taken[] = {{60, 1, 0, 1}, {70, 2, 1, 1}};
    static const checkpoint_t skipped[] = {{60, 1, 0, 1}, {71, 1, 0, 1}};
    for (unsigned flag = 0; flag <= 1; ++flag) {
        begin(&audit, flag ? taken : skipped, 2, 0);
        assert(g_f6_s_s_b_(&context, 0, NULL, a, b, flag != 0, &result) == GOAT_NATIVE_OK);
        end();
        assert_value(result, flag ? U"abcd" : U"cdab", 4);
        assert(result.owner->references == 1);
        assert(goat_native_string_drop(&context, &result) == GOAT_NATIVE_OK);
        assert_empty(&audit);
    }

    /* A backend output failure is terminal; neither the result nor any
       private owner escapes. It is not an opportunity to replay effects. */
    begin(&audit, calculate, 2, 2);
    result = a;
    assert(g_f2_s_s_(&context, 0, NULL, a, b, &result) == GOAT_NATIVE_HOST_EXCEPTION);
    end();
    assert(result.data == a.data && !result.owner && audit.allocations == 2);
    assert_empty(&audit);

    static const checkpoint_t failing[] = {{80, 1, 0, 1}};
    begin(&audit, failing, 1, 0);
    native_numeric_t numeric = g_numeric_integer(-71);
    assert(g_f7_s_i_(&context, 0, NULL, a, 0, &numeric) == GOAT_NATIVE_DIVISION_BY_ZERO);
    end();
    assert(numeric.kind == NATIVE_NUMERIC_INTEGER && numeric.value.integer == -71);
    assert_empty(&audit);

    begin(&audit, calculate, 2, 0);
    if (typed_only) {
        expected_count = 0;
        end();
    } else {
        const goat_native_module_v2_t *module = goat_native_query_v2(GOAT_NATIVE_ABI_VERSION);
        assert(module && module->entry_count == 7);
        goat_native_string_view_v2_t av = g_string_view(a), bv = g_string_view(b);
        goat_native_value_v2_t args[] = {{.type = GOAT_NATIVE_STRING, .value.string = &av},
                                         {.type = GOAT_NATIVE_STRING, .value.string = &bv}};
        goat_native_value_v2_t output_value = {.type = GOAT_NATIVE_I64, .value.integer = -71};
        assert(module->entries[1].invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &output_value)
               == GOAT_NATIVE_OK);
        end();
        assert(output_value.type == GOAT_NATIVE_STRING && output_value.value.string->length == 2);
        assert(output_value.value.string->data[0] == U'b'
               && output_value.value.string->data[1] == U'c' && audit.allocations == 3
               && audit.releases == 1);
    }
    goat_native_deallocate_all(&context);
    set_native_memory_test_audit(previous);
    assert(audit.begins == 1 && audit.ends == 1 && !memory.first
           && get_allocated_memory_size() == baseline);
    puts("Full-expression cleanup: early callbacks observe exact live ownership");
    return 0;
}
