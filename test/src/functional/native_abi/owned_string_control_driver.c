/** @file owned_string_control_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Observe live ownership after controlling expressions and across ordered switch labels.
 */
#include "goat/native_runtime.h"
#include "lib/memory/allocate.h"
#include "model/native_services.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

uint32_t g_f1_s_i_(const goat_native_context_v2_t *,
                   uint32_t,
                   const goat_native_value_v2_t *,
                   native_string_t,
                   int64_t,
                   int64_t *);
uint32_t g_f3_s_i_(const goat_native_context_v2_t *,
                   uint32_t,
                   const goat_native_value_v2_t *,
                   native_string_t,
                   int64_t,
                   native_string_t *);
uint32_t g_f4_s_i_(const goat_native_context_v2_t *,
                   uint32_t,
                   const goat_native_value_v2_t *,
                   native_string_t,
                   int64_t,
                   int64_t *);
uint32_t g_f5_s_i_(const goat_native_context_v2_t *,
                   uint32_t,
                   const goat_native_value_v2_t *,
                   native_string_t,
                   int64_t,
                   int64_t *);

typedef struct {
    uintptr_t address;
    size_t bytes;
} live_owner_t;

typedef struct {
    live_owner_t active[32];
    size_t allocations, frees, live, peak, bytes, peak_bytes, begins, ends;
    uintptr_t first[16];
    bool bulk;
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
    uintptr_t address = (uintptr_t)pointer;
    if (event == NATIVE_MEMORY_ALLOCATE) {
        assert(address && size && audit->live < 32 && !audit->bulk);
        for (size_t i = 0; i < audit->live; ++i)
            assert(audit->active[i].address != address);
        if (audit->allocations < 16)
            audit->first[audit->allocations] = address;
        audit->active[audit->live++] = (live_owner_t){address, size};
        ++audit->allocations;
        audit->bytes += size;
        if (audit->live > audit->peak)
            audit->peak = audit->live;
        if (audit->bytes > audit->peak_bytes)
            audit->peak_bytes = audit->bytes;
    } else if (event == NATIVE_MEMORY_FREE) {
        size_t i = 0;
        while (i < audit->live && audit->active[i].address != address)
            ++i;
        assert(i < audit->live);
        audit->bytes -= audit->active[i].bytes;
        audit->active[i] = audit->active[--audit->live];
        ++audit->frees;
    } else if (event == NATIVE_MEMORY_BULK_BEGIN) {
        assert(!audit->bulk);
        audit->bulk = true;
        ++audit->begins;
    } else {
        assert(event == NATIVE_MEMORY_BULK_END && audit->bulk && !audit->live && !audit->bytes
               && audit->allocations == audit->frees);
        audit->bulk = false;
        ++audit->ends;
    }
}

static audit_t *current;
static size_t callbacks, polls, stop_at, fail_at;
static int64_t iteration_count;

typedef struct {
    int64_t value;
    size_t allocations, frees, refs, pin;
} checkpoint_t;

static const checkpoint_t *values;
static size_t value_count;
static bool looping;

static size_t references(void) {
    size_t total = 0;
    for (size_t i = 0; i < current->live; ++i) {
        const native_shared_t *owner = (const native_shared_t *)current->active[i].address;
        assert(owner->references && owner->references < 32);
        total += owner->references;
    }
    return total;
}

static uint32_t GOAT_NATIVE_CALL output(void *state, int64_t value) {
    (void)state;
    assert(current && !current->bulk && !current->begins);
    if (looping) {
        assert(callbacks < (size_t)iteration_count * 3);
        int64_t expected = callbacks < (size_t)iteration_count       ? 60
                           : callbacks < (size_t)iteration_count * 2 ? 70
                                                                     : 80;
        assert(value == expected && current->live == 0 && current->allocations == current->frees);
    } else {
        assert(callbacks < value_count);
        checkpoint_t point = values[callbacks];
        size_t refs = references();
        printf("callback %lld alloc=%zu free=%zu live=%zu refs=%zu\n",
               (long long)value,
               current->allocations,
               current->frees,
               current->live,
               refs);
        assert(point.value == value && point.allocations == current->allocations
               && point.frees == current->frees && point.refs == refs);
        if (point.pin) {
            /* Preserve the original selector across label mutation, then only
               the reassigned local survives at the branch callback. */
            assert(point.pin <= current->allocations);
            uintptr_t owner = current->first[point.pin - 1];
            bool found = false;
            for (size_t i = 0; i < current->live; ++i)
                found |= current->active[i].address == owner;
            assert(found);
        }
    }
    ++callbacks;
    return callbacks == fail_at ? GOAT_NATIVE_HOST_EXCEPTION : GOAT_NATIVE_OK;
}

static uint32_t GOAT_NATIVE_CALL poll(void *state) {
    (void)state;
    assert(current && !current->live && current->allocations == current->frees);
    ++polls;
    return polls == stop_at ? GOAT_NATIVE_STOPPED : GOAT_NATIVE_OK;
}

static void empty(audit_t *audit) {
    assert(!audit->live && !audit->bytes && audit->allocations == audit->frees && !audit->bulk
           && !audit->begins && !audit->ends);
}

static void begin(audit_t *audit, const checkpoint_t *expected, size_t count) {
    empty(audit);
    *audit = (audit_t){0};
    current = audit;
    callbacks = polls = stop_at = fail_at = 0;
    looping = false;
    values = expected;
    value_count = count;
}

static audit_t run_loop(const goat_native_context_v2_t *context,
                        audit_t *audit,
                        native_string_t input,
                        int64_t count) {
    begin(audit, NULL, 0);
    iteration_count = count;
    looping = true;
    int64_t result = -71;
    assert(g_f4_s_i_(context, 0, NULL, input, count, &result) == GOAT_NATIVE_OK);
    assert(result == 0 && callbacks == (size_t)count * 3 && polls == (size_t)count * 3 - 2);
    assert(audit->allocations == (size_t)count * 4);
    empty(audit);
    return *audit;
}

int main(int argc, char **argv) {
    bool typed_only = argc == 2 && !strcmp(argv[1], "--typed-only");
    assert(argc == 1 || typed_only);
    size_t baseline = get_allocated_memory_size();
    native_memory_t memory = {0};
    goat_native_context_v2_t context = init_native_context(&memory);
    goat_native_services_v2_t services = *context.services;
    services.println_int = output;
    services.poll_stop = poll;
    context.services = &services;
    audit_t audit = {0};
    native_memory_audit_t observer = {.state = &audit, .observe = observe};
    const native_memory_audit_t *previous = set_native_memory_test_audit(&observer);
    native_string_t input = g_string_borrow((goat_native_string_view_v2_t){U"a", 1});

    static const checkpoint_t yes[] = {{10, 1, 1, 0, 0}}, no[] = {{11, 1, 1, 0, 0}};
    begin(&audit, yes, 1);
    int64_t number = -71;
    assert(g_f1_s_i_(&context, 0, NULL, input, 0, &number) == GOAT_NATIVE_OK);
    assert(number == 0 && callbacks == 1 && audit.allocations == 1);
    empty(&audit);
    begin(&audit, no, 1);
    assert(g_f1_s_i_(&context, 0, NULL, input, 9, &number) == GOAT_NATIVE_OK);
    assert(number == 9 && callbacks == 1 && audit.allocations == 1);
    empty(&audit);

    static const checkpoint_t matched[] = {{20, 3, 0, 4, 2},
                                           {30, 5, 1, 4, 2},
                                           {31, 6, 5, 1, 3},
                                           {40, 8, 5, 4, 7},
                                           {51, 10, 7, 4, 7},
                                           {52, 11, 10, 1, 3}};
    static const checkpoint_t unmatched[] = {{20, 3, 0, 4, 2},
                                             {30, 5, 1, 4, 2},
                                             {32, 6, 5, 1, 3},
                                             {40, 8, 5, 4, 7},
                                             {50, 10, 7, 4, 7},
                                             {52, 11, 10, 1, 3}};
    for (int i = 1; i >= 0; --i) {
        begin(&audit, i ? matched : unmatched, 6);
        native_string_t result = {0};
        assert(g_f3_s_i_(&context, 0, NULL, input, i, &result) == GOAT_NATIVE_OK);
        assert(callbacks == 6 && result.owner && result.owner->references == 1 && result.length == 2
               && result.data[0] == U'a' && result.data[1] == U'?'
               && (uintptr_t)result.owner == audit.first[2] && audit.live == 1);
        assert(goat_native_string_drop(&context, &result) == GOAT_NATIVE_OK);
        empty(&audit);
    }

    audit_t small = run_loop(&context, &audit, input, 4);
    audit_t large = run_loop(&context, &audit, input, 400);
    assert(small.peak == 1 && large.peak == small.peak && large.peak_bytes == small.peak_bytes);
    printf("control loops: alloc %zu -> %zu, peak %zu/%zu bytes\n",
           small.allocations,
           large.allocations,
           large.peak,
           large.peak_bytes);

    /* Pre-test loops with zero iterations still consume their condition. */
    static const checkpoint_t zero[] = {{80, 2, 2, 0, 0}};
    begin(&audit, zero, 1);
    assert(g_f4_s_i_(&context, 0, NULL, input, 0, &number) == GOAT_NATIVE_OK);
    assert(number == -1 && callbacks == 1 && !polls && audit.allocations == 3);
    empty(&audit);

    begin(&audit, NULL, 0);
    looping = true;
    iteration_count = 400;
    stop_at = 5;
    number = -71;
    assert(g_f4_s_i_(&context, 0, NULL, input, 400, &number) == GOAT_NATIVE_STOPPED);
    assert(number == -71 && polls == 5 && callbacks == 5 && audit.allocations == 5);
    empty(&audit);

    static const checkpoint_t fail[] = {{90, 0, 0, 0, 0}};
    begin(&audit, fail, 1);
    number = -71;
    assert(g_f5_s_i_(&context, 0, NULL, input, 99, &number) == GOAT_NATIVE_RESOURCE_LIMIT);
    assert(number == -71 && callbacks == 1 && audit.allocations == 1);
    empty(&audit);

    /* An output failure while a label has its caller's selector pinned is
       terminal, including the nested call and private result. */
    begin(&audit, matched, 2);
    fail_at = 2;
    native_string_t result = input;
    assert(g_f3_s_i_(&context, 0, NULL, input, 1, &result) == GOAT_NATIVE_HOST_EXCEPTION);
    assert(callbacks == 2 && result.data == input.data && !result.owner);
    empty(&audit);

    if (!typed_only) {
        const goat_native_module_v2_t *module = goat_native_query_v2(GOAT_NATIVE_ABI_VERSION);
        assert(module && module->entry_count == 5);
        goat_native_string_view_v2_t view = g_string_view(input);
        goat_native_value_v2_t args[] = {{.type = GOAT_NATIVE_STRING, .value.string = &view},
                                         {.type = GOAT_NATIVE_I64, .value.integer = 1}};
        goat_native_value_v2_t external = {.type = GOAT_NATIVE_I64, .value.integer = -71};
        begin(&audit, matched, 2);
        fail_at = 2;
        assert(module->entries[2].invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &external)
               == GOAT_NATIVE_HOST_EXCEPTION);
        assert(callbacks == 2 && external.type == GOAT_NATIVE_I64 && external.value.integer == -71);
        empty(&audit);
    }
    goat_native_deallocate_all(&context);
    set_native_memory_test_audit(previous);
    assert(audit.begins == 1 && audit.ends == 1 && !memory.first
           && get_allocated_memory_size() == baseline);
    puts("Control-expression owners retired before branch and poll, ordered selector preserved");
    return 0;
}
