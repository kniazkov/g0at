/** @file owned_string_loops_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Real emitted loop bodies release old slots on repeated execution and all exits.
 */
#include "goat/native_runtime.h"
#include "lib/memory/allocate.h"
#include "model/native_services.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t (*churn_t)(const goat_native_context_v2_t *,
                            uint32_t,
                            const goat_native_value_v2_t *,
                            native_string_t,
                            int64_t,
                            native_string_t *);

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
                   native_string_t *);
uint32_t g_f5_s_i_b_(const goat_native_context_v2_t *,
                     uint32_t,
                     const goat_native_value_v2_t *,
                     native_string_t,
                     int64_t,
                     bool,
                     native_nullable_string_t *);
uint32_t g_f6_s_i_i_(const goat_native_context_v2_t *,
                     uint32_t,
                     const goat_native_value_v2_t *,
                     native_string_t,
                     int64_t,
                     int64_t,
                     native_string_t *);
uint32_t g_f7_s_i_i_(const goat_native_context_v2_t *,
                     uint32_t,
                     const goat_native_value_v2_t *,
                     native_string_t,
                     int64_t,
                     int64_t,
                     native_numeric_t *);

typedef struct {
    uintptr_t address;
    size_t bytes;
} allocation_t;

typedef struct {
    allocation_t active[64];
    size_t allocations, frees, live, peak, bytes, peak_bytes, bulk_begins, bulk_ends;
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
        assert(address && size && !audit->bulk && audit->live < 64);
        for (size_t i = 0; i < audit->live; ++i)
            assert(audit->active[i].address != address);
        audit->active[audit->live++] = (allocation_t){address, size};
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
        ++audit->bulk_begins;
    } else {
        assert(event == NATIVE_MEMORY_BULK_END && audit->bulk && !audit->live && !audit->bytes
               && audit->allocations == audit->frees);
        audit->bulk = false;
        ++audit->bulk_ends;
    }
}

static void assert_ax(native_string_t value) {
    assert(value.owner && value.owner->references == 1 && value.length == 2 && value.data[0] == U'a'
           && value.data[1] == U'x');
}

static void assert_empty(const audit_t *audit) {
    assert(!audit->live && !audit->bytes && audit->allocations == audit->frees && !audit->bulk
           && !audit->bulk_begins && !audit->bulk_ends);
}

static audit_t run_churn(const goat_native_context_v2_t *context,
                         audit_t *audit,
                         churn_t fn,
                         native_string_t input,
                         int64_t iterations) {
    assert_empty(audit);
    *audit = (audit_t){0};
    native_string_t result;
    assert(fn(context, 0, NULL, input, iterations, &result) == GOAT_NATIVE_OK);
    assert_ax(result);
    assert(audit->live == 1 && audit->allocations == audit->frees + 1);
    assert(goat_native_string_drop(context, &result) == GOAT_NATIVE_OK);
    assert_empty(audit);
    return *audit;
}

static audit_t run_do(const goat_native_context_v2_t *context,
                      audit_t *audit,
                      native_string_t input,
                      int64_t iterations,
                      bool present) {
    assert_empty(audit);
    *audit = (audit_t){0};
    native_nullable_string_t result;
    assert(g_f5_s_i_b_(context, 0, NULL, input, iterations, present, &result) == GOAT_NATIVE_OK);
    assert(result.has_value == present);
    if (present) {
        assert_ax(result.value);
        assert(audit->live == 1);
    } else
        assert(!audit->live);
    assert(goat_native_nullable_string_drop(context, &result) == GOAT_NATIVE_OK);
    assert_empty(audit);
    return *audit;
}

static void bounded(const char *name, audit_t small, audit_t large) {
    /* Four iterations visit every site. Four hundred must increase churn,
       not the number of simultaneously live fixed-size allocations. */
    assert(small.allocations && large.allocations > small.allocations * 50);
    assert(large.peak <= small.peak + 2 && large.peak < 32);
    assert(large.peak_bytes <= small.peak_bytes + 2 * 128);
    printf("%s: allocations %zu -> %zu, peak live %zu -> %zu, peak bytes %zu -> %zu\n",
           name,
           small.allocations,
           large.allocations,
           small.peak,
           large.peak,
           small.peak_bytes,
           large.peak_bytes);
}

/** @brief A retirement error must not lose the incoming staged reference. */
static void replacement_failures(const goat_native_context_v2_t *context,
                                 native_string_t input,
                                 audit_t *audit) {
    native_string_t source = {0}, target = {0};
    assert(goat_native_owned_string_copy(context, g_string_view(input), &source) == GOAT_NATIVE_OK);
    assert(goat_native_owned_string_copy(context, g_string_view(input), &target) == GOAT_NATIVE_OK);
    native_shared_t *incoming = source.owner, *outgoing = target.owner;
    outgoing->references = 0; /* Deliberately malformed target; do not free it until restored. */
    assert(g_string_move_replace_outer(context, &source, &target) == GOAT_NATIVE_BAD_REQUEST);
    assert(source.owner == incoming && incoming->references == 1 && target.owner == outgoing);
    native_nullable_string_t optional = g_nullable_owned_string(target);
    assert(g_nullable_string_move_replace_from_outer(context, &source, &optional)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(source.owner == incoming && incoming->references == 1
           && optional.value.owner == outgoing);
    native_nullable_string_t absent = {.has_value = false};
    absent.value.owner = (native_shared_t *)(uintptr_t)1;
    absent.value.data = (const gchar_t *)(uintptr_t)1;
    absent.value.length = SIZE_MAX;
    assert(g_nullable_string_move_replace_outer(context, &absent, &optional)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(!absent.has_value && optional.value.owner == outgoing);
    outgoing->references = 1;
    incoming->references = SIZE_MAX;
    assert(g_string_acquire_replace_outer(context, source, &target) == GOAT_NATIVE_RESOURCE_LIMIT);
    assert(source.owner == incoming && incoming->references == SIZE_MAX
           && target.owner == outgoing);
    incoming->references = 1;
    assert(goat_native_string_drop(context, &source) == GOAT_NATIVE_OK);
    assert(goat_native_string_drop(context, &target) == GOAT_NATIVE_OK);
    assert_empty(audit);
}

static size_t checkpoints, stop_at;

static uint32_t GOAT_NATIVE_CALL poll(void *state) {
    (void)state;
    ++checkpoints;
    return checkpoints == stop_at ? GOAT_NATIVE_STOPPED : GOAT_NATIVE_OK;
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
    native_string_t input = g_string_borrow((goat_native_string_view_v2_t){U"a", 1});

    replacement_failures(&context, input, &audit);

    audit_t small = run_churn(&context, &audit, g_f3_s_i_, input, 4);
    audit_t large = run_churn(&context, &audit, g_f3_s_i_, input, 400);
    bounded("while/conditional/receiver", small, large);
    small = run_churn(&context, &audit, g_f4_s_i_, input, 4);
    large = run_churn(&context, &audit, g_f4_s_i_, input, 400);
    bounded("for/nested/switch/formal", small, large);
    small = run_do(&context, &audit, input, 4, true);
    large = run_do(&context, &audit, input, 400, true);
    bounded("do/nullable present", small, large);
    small = run_do(&context, &audit, input, 4, false);
    large = run_do(&context, &audit, input, 400, false);
    bounded("do/nullable absent", small, large);

    /* A borrowed ownerful formal must survive assignments and all cleanup. */
    audit = (audit_t){0};
    native_string_t original, result;
    assert(goat_native_owned_string_copy(&context, g_string_view(input), &original)
           == GOAT_NATIVE_OK);
    assert(g_f4_s_i_(&context, 0, NULL, original, 0, &result) == GOAT_NATIVE_OK);
    assert(result.owner == original.owner && original.owner->references == 2);
    assert(goat_native_string_drop(&context, &result) == GOAT_NATIVE_OK);
    assert(g_f4_s_i_(&context, 0, NULL, original, 400, &result) == GOAT_NATIVE_OK);
    assert_ax(result);
    assert(original.owner->references == 1 && original.data[0] == U'a');
    assert(goat_native_string_drop(&context, &result) == GOAT_NATIVE_OK);
    assert(goat_native_string_drop(&context, &original) == GOAT_NATIVE_OK);
    assert_empty(&audit);

    /* Failure occurs after many successful, allocating back-edges. */
    audit = (audit_t){0};
    result = input;
    assert(g_f6_s_i_i_(&context, 0, NULL, input, 400, 20, &result) == GOAT_NATIVE_RESOURCE_LIMIT);
    assert(result.data == input.data && !result.owner && audit.allocations >= 400
           && audit.peak < 32);
    assert_empty(&audit);
    audit = (audit_t){0};
    native_numeric_t number = g_numeric_integer(-71);
    assert(g_f7_s_i_i_(&context, 0, NULL, input, 400, 0, &number) == GOAT_NATIVE_DIVISION_BY_ZERO);
    assert(number.kind == NATIVE_NUMERIC_INTEGER && number.value.integer == -71
           && audit.allocations >= 400 && audit.peak < 32);
    assert_empty(&audit);

    /* Stop at a deterministic backward checkpoint, not a timing-dependent sleep. */
    goat_native_services_v2_t services = *context.services;
    services.poll_stop = poll;
    context.services = &services;
    audit = (audit_t){0};
    checkpoints = 0;
    stop_at = 5;
    result = input;
    assert(g_f3_s_i_(&context, 0, NULL, input, 400, &result) == GOAT_NATIVE_STOPPED);
    assert(checkpoints == 5 && result.data == input.data && !result.owner
           && audit.allocations >= 5);
    assert_empty(&audit);

    /* Adapter/host view lifetime stays outer-owned; typed-only sanitizer uses
       no physical guard because ASan's fake stack changes stack distances. */
    audit = (audit_t){0};
    if (!typed_only) {
        const goat_native_module_v2_t *module = goat_native_query_v2(GOAT_NATIVE_ABI_VERSION);
        assert(module && module->entry_count == 7);
        goat_native_string_view_v2_t view = g_string_view(input);
        goat_native_value_v2_t args[] = {{.type = GOAT_NATIVE_STRING, .value.string = &view},
                                         {.type = GOAT_NATIVE_I64, .value.integer = 400}};
        goat_native_value_v2_t external = {.type = GOAT_NATIVE_I64, .value.integer = -71};
        checkpoints = 0;
        stop_at = 5;
        assert(module->entries[2].invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &external)
               == GOAT_NATIVE_STOPPED);
        assert(external.type == GOAT_NATIVE_I64 && external.value.integer == -71
               && checkpoints == 5);
        assert_empty(&audit);
        checkpoints = 0;
        stop_at = 0;
        assert(module->entries[2].invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &external)
               == GOAT_NATIVE_OK);
        assert(external.type == GOAT_NATIVE_STRING && external.value.string->length == 2
               && external.value.string->data[0] == U'a' && external.value.string->data[1] == U'x');
        assert(audit.live == 2 && audit.allocations == audit.frees + 2);
    }
    goat_native_deallocate_all(&context);
    set_native_memory_test_audit(previous);
    assert(audit.bulk_begins == 1 && audit.bulk_ends == 1 && !memory.first
           && get_allocated_memory_size() == baseline);
    puts("Loop frames: exact allocation identities, bounded live peak, stop/error cleanup");
    return 0;
}
