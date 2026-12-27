/** @file driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Execute compiler-emitted lifetime helpers against real context allocation callbacks.
 */
#include "goat/module_abi.h"
#include "goat/native_runtime.h"
#include "layouts.h"
#include "lib/memory/allocate.h"
#include "model/native_services.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

/* Generated helpers require the explicit layouts above. */
#include "generated_destroy.h"

typedef struct {
    native_memory_t memory;
    goat_native_context_v2_t real;
    void *live[16];
    size_t sizes[16];
    size_t released_ids[16];
    size_t allocated, released;
    size_t adapter_entries, body_entries;
    bool refuse_allocation;
} audit_t;

static void *GOAT_NATIVE_CALL allocate(void *opaque, size_t size) {
    audit_t *audit = opaque;
    if (audit->refuse_allocation)
        return NULL;
    assert(audit->allocated < sizeof(audit->live) / sizeof(*audit->live));
    void *pointer = goat_native_allocate(&audit->real, size);
    audit->sizes[audit->allocated] = size;
    audit->live[audit->allocated++] = pointer;
    return pointer;
}

static void GOAT_NATIVE_CALL deallocate(void *opaque, void *pointer) {
    audit_t *audit = opaque;
    size_t id = 0;
    while (id < audit->allocated && audit->live[id] != pointer)
        ++id;
    assert(pointer && id < audit->allocated); /* An interior pointer or double free fails. */
    audit->live[id] = NULL;
    audit->released_ids[audit->released++] = id;
    goat_native_deallocate(&audit->real, pointer);
}

static void GOAT_NATIVE_CALL deallocate_all(void *opaque) {
    (void)opaque;
    /* The generated helpers must not escape their local ownership boundary. */
    assert(!"Unexpected bulk cleanup");
}

static void retain(native_shared_t *owner) {
    assert(goat_native_shared_retain(owner) == GOAT_NATIVE_OK);
}

/** @brief One actual pair allocation with a shared descendant and exclusive child. */
static void cycle_pair(const goat_native_context_v2_t *context) {
    native_shared_t *left = NULL, *right = NULL, *child = NULL;
    g_cycle *a = NULL, *b = NULL;
    g_leaf *shared_leaf = NULL, *extra = NULL;
    assert(g_cycle_shared_allocate(context, &left, &a) == GOAT_NATIVE_OK);
    assert(g_cycle_shared_allocate(context, &right, &b) == GOAT_NATIVE_OK);
    assert(g_leaf_shared_allocate(context, &child, &shared_leaf) == GOAT_NATIVE_OK);
    assert(g_leaf_exclusive_allocate(context, &extra) == GOAT_NATIVE_OK);
    assert((uintptr_t)a % _Alignof(g_cycle) == 0);
    assert((uintptr_t)shared_leaf % _Alignof(g_leaf) == 0);
    a->g_next = right;
    retain(right);
    b->g_next = left;
    retain(left);
    a->g_leaf = child;
    b->g_leaf = child;
    retain(child);
    a->g_extra = extra;
    assert(left->references == 2 && right->references == 2 && child->references == 2);

    /* This fixture checks placement accounting. Explicitly break the pair so
       normal releases clean it up; outer bulk cleanup of unbroken cycles is separate. */
    a->g_next = NULL;
    b->g_next = NULL;
    assert(g_cycle_shared_release(context, right) == GOAT_NATIVE_OK);
    assert(g_cycle_shared_release(context, left) == GOAT_NATIVE_OK);
    assert(g_cycle_shared_release(context, left) == GOAT_NATIVE_OK);
    assert(g_cycle_shared_release(context, right) == GOAT_NATIVE_OK);
}

static void cycle_body(const goat_native_context_v2_t *context, audit_t *audit) {
    ++audit->body_entries;
    for (size_t i = 0; i < 3; ++i)
        cycle_pair(context);
}

static uint32_t GOAT_NATIVE_CALL guarded_legacy(const goat_native_context_v2_t *context,
                                                uint32_t version,
                                                uint32_t count,
                                                const goat_native_value_v2_t *args,
                                                goat_native_value_v2_t *result) {
    audit_t *audit = context->state;
    ++audit->adapter_entries;
    if (version != GOAT_NATIVE_ABI_VERSION || count != 2 || !args || !result
        || args[0].type != GOAT_NATIVE_I64 || args[1].type != GOAT_NATIVE_I64
        || args[0].value.integer < 0 || (uint64_t)args[0].value.integer > SIZE_MAX)
        return GOAT_NATIVE_BAD_REQUEST;
    size_t limit = (size_t)args[0].value.integer, bytes;
    uint32_t status =
        args[1].value.integer ? g_overflow_check(limit, &bytes) : g_budget_check(limit, &bytes);
    if (status != GOAT_NATIVE_OK)
        return status; /* Terminal, even for a legacy PURE descriptor. */
    cycle_body(context, audit);
    *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = (int64_t)bytes};
    return GOAT_NATIVE_OK;
}

static void *GOAT_MODULE_CALL module_allocate(void *state, uint64_t size) {
    assert(size <= SIZE_MAX);
    return allocate(state, (size_t)size);
}

static uint32_t GOAT_MODULE_CALL module_space(uint32_t value) {
    return (uint32_t)ISSPACE((gchar_t)value);
}

static uint32_t GOAT_MODULE_CALL module_upper(uint32_t value) {
    return (uint32_t)TOUPPER((gchar_t)value);
}

static uint32_t GOAT_MODULE_CALL module_lower(uint32_t value) {
    return (uint32_t)TOLOWER((gchar_t)value);
}

static const goat_module_services_v1 module_services = {
    .struct_size = sizeof(goat_module_services_v1),
    .allocate = module_allocate,
    .deallocate = deallocate,
    .deallocate_all = deallocate_all,
    .is_space = module_space,
    .to_upper = module_upper,
    .to_lower = module_lower,
};

static void *GOAT_NATIVE_CALL bridge_allocate(void *state, size_t size) {
    const goat_module_context_v1 *context = state;
    return context->services->allocate(context->state, (uint64_t)size);
}

static void GOAT_NATIVE_CALL bridge_deallocate(void *state, void *pointer) {
    const goat_module_context_v1 *context = state;
    context->services->deallocate(context->state, pointer);
}

static void GOAT_NATIVE_CALL bridge_deallocate_all(void *state) {
    const goat_module_context_v1 *context = state;
    context->services->deallocate_all(context->state);
}

static const goat_native_services_v2_t bridge_services = {
    .struct_size = GOAT_NATIVE_MEMORY_SERVICES_SIZE,
    .allocate = bridge_allocate,
    .deallocate = bridge_deallocate,
    .deallocate_all = bridge_deallocate_all,
};

static uint32_t GOAT_MODULE_CALL guarded_module(const goat_module_context_v1 *context,
                                                uint32_t version,
                                                uint32_t count,
                                                const goat_module_value_v1 *args,
                                                goat_module_value_v1 *result) {
    audit_t *audit = context->state;
    ++audit->adapter_entries;
    if (version != GOAT_MODULE_ABI_VERSION || !goat_module_has_required_services(context->services)
        || count != 2 || !args || !result || args[0].tag != GOAT_MODULE_INTEGER
        || args[1].tag != GOAT_MODULE_INTEGER || args[0].payload > INT64_MAX
        || args[0].payload > SIZE_MAX)
        return GOAT_MODULE_BAD_REQUEST;
    size_t limit = (size_t)args[0].payload, bytes;
    uint32_t status =
        args[1].payload ? g_overflow_check(limit, &bytes) : g_budget_check(limit, &bytes);
    if (status != GOAT_NATIVE_OK)
        return GOAT_MODULE_BAD_REQUEST; /* Never PURE_RETRY. */
    goat_native_context_v2_t lowered = {&bridge_services, (void *)context};
    cycle_body(&lowered, audit);
    *result = (goat_module_value_v1){GOAT_MODULE_INTEGER, 0, (uint64_t)bytes};
    return GOAT_MODULE_SUCCESS;
}

static void verify_budget(const audit_t *audit, size_t expected, size_t pair, size_t leaf) {
    assert(audit->adapter_entries == 3 && audit->body_entries == 1);
    assert(audit->allocated == 12 && audit->released == 12 && !audit->memory.first);
    const size_t layout_sizes[] = {pair, pair, leaf, sizeof(g_leaf)};
    size_t actual = 0;
    for (size_t i = 0; i < audit->allocated; ++i) {
        assert(!audit->live[i] && audit->sizes[i] == layout_sizes[i % 4]);
        actual += audit->sizes[i];
    }
    assert(actual == expected);
}

static void test_byte_budget(void) {
    size_t pair, leaf;
    assert(goat_native_shared_allocation_size(sizeof(g_cycle), &pair) == GOAT_NATIVE_OK);
    assert(goat_native_shared_allocation_size(sizeof(g_leaf), &leaf) == GOAT_NATIVE_OK);
    assert(pair >= sizeof(native_shared_t) + sizeof(g_cycle)
           && leaf >= sizeof(native_shared_t) + sizeof(g_leaf));
    size_t expected = 3 * (2 * pair + leaf + sizeof(g_leaf));
    size_t bound = 123;
    assert(g_budget_check(expected, &bound) == GOAT_NATIVE_OK && bound == expected);
    assert(g_zero_check(0, &bound) == GOAT_NATIVE_OK && bound == 0);
    bound = 123;
    assert(g_budget_check(expected - 1, &bound) == GOAT_NATIVE_BAD_REQUEST && bound == 123);
    assert(g_overflow_check(SIZE_MAX, &bound) == GOAT_NATIVE_BAD_REQUEST && bound == 123);
    assert(goat_native_shared_allocation_size(SIZE_MAX, &bound) == GOAT_NATIVE_BAD_REQUEST
           && bound == 123);
    assert(goat_native_retention_add(1, 3, GOAT_NATIVE_RETENTION_EXCLUSIVE, 1, SIZE_MAX, &bound)
               == GOAT_NATIVE_BAD_REQUEST
           && bound == 123);
    assert(goat_native_retention_add(2,
                                     1,
                                     GOAT_NATIVE_RETENTION_EXCLUSIVE,
                                     UINT64_MAX,
                                     SIZE_MAX,
                                     &bound)
               == GOAT_NATIVE_RESOURCE_LIMIT
           && bound == 123);
    assert(
        goat_native_retention_add(SIZE_MAX, 1, GOAT_NATIVE_RETENTION_EXCLUSIVE, 1, SIZE_MAX, &bound)
            == GOAT_NATIVE_RESOURCE_LIMIT
        && bound == 123);

    audit_t legacy = {0};
    legacy.real = init_native_context(&legacy.memory);
    goat_native_services_v2_t services = *legacy.real.services;
    services.allocate = allocate;
    services.deallocate = deallocate;
    services.deallocate_all = deallocate_all;
    goat_native_context_v2_t context = {&services, &legacy};
    const uint32_t types[] = {GOAT_NATIVE_I64, GOAT_NATIVE_I64};
    const goat_native_entry_v2_t entry = {.specialization_id = 1,
                                          .function_id = 1,
                                          .parameter_count = 2,
                                          .return_type = GOAT_NATIVE_I64,
                                          .parameter_types = types,
                                          .invoke = guarded_legacy,
                                          .binding_name = "guarded",
                                          .flags = GOAT_NATIVE_PURE};
    goat_native_value_v2_t args[] = {
        {.type = GOAT_NATIVE_I64, .value.integer = (int64_t)(expected - 1)},
        {.type = GOAT_NATIVE_I64, .value.integer = 0}};
    goat_native_value_v2_t result = {.type = GOAT_NATIVE_I64, .value.integer = -1};
    assert(entry.invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &result)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(result.value.integer == -1 && !legacy.body_entries && !legacy.allocated);
    args[0].value.integer = (int64_t)expected;
    args[1].value.integer = 1;
    assert(entry.invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &result)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(result.value.integer == -1 && !legacy.body_entries && !legacy.allocated);
    args[1].value.integer = 0;
    assert(entry.invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &result) == GOAT_NATIVE_OK);
    assert(result.value.integer == (int64_t)expected);
    verify_budget(&legacy, expected, pair, leaf);

    audit_t module = {0};
    module.real = init_native_context(&module.memory);
    goat_module_context_v1 module_context = {&module_services, &module};
    goat_module_adapter_v2 adapter = guarded_module;
    goat_module_value_v1 module_args[] = {{GOAT_MODULE_INTEGER, 0, (uint64_t)(expected - 1)},
                                          {GOAT_MODULE_INTEGER, 0, 0}};
    goat_module_value_v1 module_result = {GOAT_MODULE_INTEGER, 0, UINT64_MAX};
    assert(adapter(&module_context, GOAT_MODULE_ABI_VERSION, 2, module_args, &module_result)
           == GOAT_MODULE_BAD_REQUEST);
    assert(module_result.payload == UINT64_MAX && !module.body_entries && !module.allocated);
    module_args[0].payload = (uint64_t)expected;
    module_args[1].payload = 1;
    assert(adapter(&module_context, GOAT_MODULE_ABI_VERSION, 2, module_args, &module_result)
           == GOAT_MODULE_BAD_REQUEST);
    assert(module_result.payload == UINT64_MAX && !module.body_entries && !module.allocated);
    module_args[1].payload = 0;
    assert(adapter(&module_context, GOAT_MODULE_ABI_VERSION, 2, module_args, &module_result)
           == GOAT_MODULE_SUCCESS);
    assert(module_result.payload == (uint64_t)expected);
    verify_budget(&module, expected, pair, leaf);
    printf("Retention byte bound=%zu; each ABI entries=3, body=1, allocations=12, releases=12\n",
           expected);
}

/** @brief Borrow at entry, acquire the slice before the containing scope exits. */
static uint32_t first(const goat_native_context_v2_t *context,
                      const native_string_t *borrowed,
                      native_string_t *out) {
    native_shared_t *scope_owner = NULL;
    g_record *scope = NULL;
    assert(borrowed->owner->references == 1);
    assert(g_shared_allocate(context, &scope_owner, &scope) == GOAT_NATIVE_OK);
    native_string_t slice = {borrowed->data + 1, 3, borrowed->owner};
    assert(goat_native_string_acquire(context, &slice, false, &scope->g_view) == GOAT_NATIVE_OK);
    assert(borrowed->owner->references == 2);
    assert(goat_native_string_move(&scope->g_view, false, out) == GOAT_NATIVE_OK);
    assert(!scope->g_view.owner);
    /* This destructor comes from the compiler, not a handwritten cleanup. */
    assert(g_shared_release(context, scope_owner) == GOAT_NATIVE_OK);
    return GOAT_NATIVE_OK;
}

static uint32_t
calculate(const goat_native_context_v2_t *context, bool fail, native_string_t *out) {
    gchar_t stack[] = {U'H', U'e', 0, U'l', U'o'};
    native_string_t borrowed = {stack, 5, NULL}, local = {0}, result = {0};
    assert(goat_native_string_acquire(context, &borrowed, false, &local) == GOAT_NATIVE_OK);
    assert(local.data != stack && local.owner->references == 1);
    assert(first(context, &local, &result) == GOAT_NATIVE_OK);
    assert(result.owner == local.owner && result.owner->references == 2);
    assert(goat_native_string_drop(context, &local) == GOAT_NATIVE_OK);
    assert(result.owner->references == 1 && result.data[0] == U'e' && result.data[1] == 0
           && result.data[2] == U'l');
    if (fail) {
        assert(goat_native_string_drop(context, &result) == GOAT_NATIVE_OK);
        return GOAT_NATIVE_DIVISION_BY_ZERO;
    }
    return goat_native_string_move(&result, false, out);
}

static uint32_t string_body(const goat_native_context_v2_t *context, bool fail) {
    native_string_t output; /* Never read on the exceptional path. */
    uint32_t status = calculate(context, fail, &output);
    if (status != GOAT_NATIVE_OK)
        return status;
    assert(output.length == 3 && output.owner->references == 1 && output.data[0] == U'e'
           && output.data[1] == 0 && output.data[2] == U'l');
    return goat_native_string_drop(context, &output);
}

static uint32_t GOAT_NATIVE_CALL string_legacy(const goat_native_context_v2_t *context,
                                               uint32_t version,
                                               uint32_t count,
                                               const goat_native_value_v2_t *args,
                                               goat_native_value_v2_t *result) {
    if (version != GOAT_NATIVE_ABI_VERSION || count != 1 || !args || !result
        || args[0].type != GOAT_NATIVE_I64)
        return GOAT_NATIVE_BAD_REQUEST;
    uint32_t status = string_body(context, args[0].value.integer != 0);
    if (status == GOAT_NATIVE_OK)
        *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = 3};
    return status;
}

static uint32_t GOAT_MODULE_CALL string_module(const goat_module_context_v1 *context,
                                               uint32_t version,
                                               uint32_t count,
                                               const goat_module_value_v1 *args,
                                               goat_module_value_v1 *result) {
    if (version != GOAT_MODULE_ABI_VERSION || !goat_module_has_required_services(context->services)
        || count != 1 || !args || !result || args[0].tag != GOAT_MODULE_INTEGER)
        return GOAT_MODULE_BAD_REQUEST;
    goat_native_context_v2_t lowered = {&bridge_services, (void *)context};
    uint32_t status = string_body(&lowered, args[0].payload != 0);
    if (status == GOAT_NATIVE_OK) {
        *result = (goat_module_value_v1){GOAT_MODULE_INTEGER, 0, 3};
        return GOAT_MODULE_SUCCESS;
    }
    return status == GOAT_NATIVE_DIVISION_BY_ZERO ? GOAT_MODULE_DIVISION_BY_ZERO
                                                  : GOAT_MODULE_BAD_REQUEST;
}

static void test_string_boundary(void) {
    audit_t legacy = {0}, module = {0};
    legacy.real = init_native_context(&legacy.memory);
    module.real = init_native_context(&module.memory);
    goat_native_services_v2_t services = *legacy.real.services;
    services.allocate = allocate;
    services.deallocate = deallocate;
    services.deallocate_all = deallocate_all;
    goat_native_context_v2_t context = {&services, &legacy};
    goat_module_context_v1 module_context = {&module_services, &module};
    const uint32_t types[] = {GOAT_NATIVE_I64};
    const goat_native_entry_v2_t entry = {.specialization_id = 1,
                                          .function_id = 1,
                                          .parameter_count = 1,
                                          .return_type = GOAT_NATIVE_I64,
                                          .parameter_types = types,
                                          .invoke = string_legacy};
    goat_module_adapter_v2 adapter = string_module;
    for (size_t fail = 0; fail < 2; ++fail) {
        goat_native_value_v2_t args = {.type = GOAT_NATIVE_I64, .value.integer = (int64_t)fail};
        goat_native_value_v2_t result = {.type = GOAT_NATIVE_I64, .value.integer = -1};
        assert(entry.invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &args, &result)
               == (fail ? GOAT_NATIVE_DIVISION_BY_ZERO : GOAT_NATIVE_OK));
        assert(result.value.integer == (fail ? -1 : 3));
        goat_module_value_v1 ma = {GOAT_MODULE_INTEGER, 0, fail};
        goat_module_value_v1 mr = {GOAT_MODULE_INTEGER, 0, UINT64_MAX};
        assert(adapter(&module_context, GOAT_MODULE_ABI_VERSION, 1, &ma, &mr)
               == (fail ? GOAT_MODULE_DIVISION_BY_ZERO : GOAT_MODULE_SUCCESS));
        assert(mr.payload == (fail ? UINT64_MAX : 3));
    }
    assert(legacy.allocated == 4 && legacy.released == 4 && !legacy.memory.first);
    assert(module.allocated == 4 && module.released == 4 && !module.memory.first);
    for (size_t i = 0; i < 4; ++i) {
        assert(!legacy.live[i] && !module.live[i]);
        assert(legacy.released_ids[i] == (i ^ 1) && module.released_ids[i] == (i ^ 1));
    }

    static const gchar_t literal[] = {U'x', 0, U'y'};
    native_string_t view = {literal, 3, NULL}, marker = {literal, 1, NULL}, result = marker;
    assert(goat_native_string_move(&view, false, &result) == GOAT_NATIVE_BAD_REQUEST);
    assert(result.length == 1 && view.length == 3);
    assert(goat_native_string_acquire(NULL, &view, true, &result) == GOAT_NATIVE_OK);
    assert(result.data == literal && !result.owner);
    assert(goat_native_string_drop(NULL, &result) == GOAT_NATIVE_OK && !result.data);
    assert(goat_native_string_move(&view, true, &result) == GOAT_NATIVE_OK);
    assert(!view.data && result.data == literal);
    assert(goat_native_string_drop(NULL, &result) == GOAT_NATIVE_OK);
    view = (native_string_t){literal, 3, NULL};
    result = marker;
    legacy.refuse_allocation = true;
    assert(goat_native_string_acquire(&context, &view, false, &result)
           == GOAT_NATIVE_RESOURCE_LIMIT);
    legacy.refuse_allocation = false;
    assert(result.length == 1 && view.length == 3 && legacy.allocated == 4);
    assert(goat_native_string_acquire(NULL, &view, false, &result) == GOAT_NATIVE_ABI_MISMATCH);
    native_string_t excessive = {literal, SIZE_MAX, NULL};
    assert(goat_native_string_acquire(&context, &excessive, false, &result)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(result.length == 1);
    assert(goat_native_string_acquire(&context, &view, false, &view) == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_string_acquire(&context, &view, false, &result) == GOAT_NATIVE_OK);
    assert(result.data != literal && result.data[2] == U'y' && result.data[3] == 0);
    native_string_t unchanged = marker;
    result.owner->references = SIZE_MAX;
    assert(goat_native_string_acquire(&context, &result, false, &unchanged)
           == GOAT_NATIVE_RESOURCE_LIMIT);
    assert(unchanged.length == 1 && result.owner->references == SIZE_MAX);
    native_nullable_string_t borrowed_optional = {.has_value = true, .value = result};
    native_nullable_string_t sentinel = {.has_value = true, .value = marker};
    assert(goat_native_nullable_string_acquire(&context, &borrowed_optional, false, &sentinel)
           == GOAT_NATIVE_RESOURCE_LIMIT);
    assert(sentinel.has_value && sentinel.value.data == marker.data && sentinel.value.length == 1);
    result.owner->references = 0;
    assert(goat_native_string_move(&result, false, &unchanged) == GOAT_NATIVE_BAD_REQUEST);
    assert(unchanged.length == 1 && result.owner->references == 0);
    result.owner->references = 1;
    assert(goat_native_string_drop(NULL, &result) == GOAT_NATIVE_ABI_MISMATCH);
    assert(result.owner->references == 1);
    assert(goat_native_string_drop(&context, &result) == GOAT_NATIVE_OK);
    assert(goat_native_string_drop(&context, &result) == GOAT_NATIVE_OK);

    native_nullable_string_t absent = {.has_value = false};
    absent.value.owner = (native_shared_t *)(uintptr_t)1; /* Inactive payload must not be read. */
    native_nullable_string_t maybe;
    assert(goat_native_nullable_string_acquire(NULL, &absent, false, &maybe) == GOAT_NATIVE_OK);
    assert(!maybe.has_value);
    assert(goat_native_nullable_string_move(&absent, false, &maybe) == GOAT_NATIVE_OK);
    assert(!absent.has_value && !maybe.has_value);
    absent.value.owner = (native_shared_t *)(uintptr_t)1;
    assert(goat_native_nullable_string_drop(NULL, &absent) == GOAT_NATIVE_OK);
    native_nullable_string_t present = {.has_value = true, .value = {literal, 3, NULL}};
    assert(goat_native_nullable_string_acquire(&context, &present, false, &maybe)
           == GOAT_NATIVE_OK);
    assert(maybe.has_value && maybe.value.owner->references == 1);
    native_nullable_string_t moved;
    assert(goat_native_nullable_string_move(&maybe, false, &moved) == GOAT_NATIVE_OK);
    assert(!maybe.has_value && moved.has_value && moved.value.owner->references == 1);
    assert(goat_native_nullable_string_drop(&context, &moved) == GOAT_NATIVE_OK);
    assert(!moved.has_value);
    native_nullable_string_t empty = {.has_value = true};
    assert(goat_native_nullable_string_acquire(NULL, &empty, false, &maybe) == GOAT_NATIVE_OK);
    assert(maybe.has_value && !maybe.value.owner && !maybe.value.length);
    assert(goat_native_nullable_string_drop(NULL, &maybe) == GOAT_NATIVE_OK);
    /* Returning an unchanged borrowed argument still acquires its own owner.
       A later caller replacement of the original variable cannot free the saved value. */
    gchar_t mutable_data[] = {U'a', U'b'};
    native_string_t external = {mutable_data, 2, NULL}, local = {0}, returned = {0};
    assert(goat_native_string_acquire(&context, &external, false, &local) == GOAT_NATIVE_OK);
    mutable_data[0] = U'z';
    assert(local.data[0] == U'a');
    native_string_t borrowed_argument = local; /* No reference acquired at entry. */
    assert(local.owner->references == 1);
    assert(goat_native_string_acquire(&context, &borrowed_argument, false, &returned)
           == GOAT_NATIVE_OK);
    assert(local.owner->references == 2 && returned.data == local.data);
    assert(goat_native_string_drop(&context, &local) == GOAT_NATIVE_OK);
    assert(returned.owner->references == 1 && returned.data[0] == U'a');
    assert(goat_native_string_drop(&context, &returned) == GOAT_NATIVE_OK);
    assert(legacy.allocated == 7 && legacy.released == 7 && !legacy.memory.first);
    puts("String ownership: both ABI nested normal/exception, exact original allocations released");
}

int main(void) {
    size_t baseline = get_allocated_memory_size();
    audit_t audit = {0};
    audit.real = init_native_context(&audit.memory);
    goat_native_services_v2_t services = *audit.real.services;
    services.allocate = allocate;
    services.deallocate = deallocate;
    services.deallocate_all = deallocate_all;
    goat_native_context_v2_t context = {&services, &audit};

    native_shared_t *child = NULL;
    g_leaf *leaf = NULL;
    assert(g_leaf_shared_allocate(&context, NULL, &leaf) == GOAT_NATIVE_BAD_REQUEST);
    assert(!leaf && audit.allocated == 0);
    assert(g_leaf_shared_allocate(&context, &child, &leaf) == GOAT_NATIVE_OK);
    assert(audit.live[0] == child && child->size == sizeof(*leaf) && child->destroy == NULL);
    assert(!leaf->g_data[0] && !leaf->g_data[1] && !leaf->g_data[2]);
    leaf->g_data[0] = U'a';
    leaf->g_data[1] = 0;
    leaf->g_data[2] = U'z';
    retain(child);
    assert(g_leaf_shared_release(&context, child) == GOAT_NATIVE_OK);
    assert(child->references == 1 && !audit.released);

    g_leaf *plain = NULL;
    assert(g_leaf_exclusive_allocate(NULL, &plain) == GOAT_NATIVE_ABI_MISMATCH);
    assert(!plain && audit.allocated == 1);
    assert(g_leaf_exclusive_allocate(&context, &plain) == GOAT_NATIVE_OK);
    assert(audit.live[1] == plain && audit.sizes[1] == sizeof(*plain)); /* No header. */
    assert(g_leaf_exclusive_release(&context, plain) == GOAT_NATIVE_OK);
    assert(!audit.live[1] && audit.released == 1);

    native_shared_t *first = NULL, *second = NULL;
    g_record *a = NULL, *b = NULL, *exclusive = NULL;
    assert(g_shared_allocate(&context, &first, &a) == GOAT_NATIVE_OK);
    assert(g_shared_allocate(&context, &second, &b) == GOAT_NATIVE_OK);
    assert(first->destroy != NULL && first->destroy == second->destroy);
    assert(first->size == sizeof(*a) && second->size == sizeof(*b));
    assert(g_exclusive_allocate(&context, &exclusive) == GOAT_NATIVE_OK);
    assert(audit.live[4] == exclusive && audit.sizes[4] == sizeof(*exclusive));
    assert(!a->g_first && !a->g_optional.has_value && !a->g_buffer.data && !a->g_exclusive);

    /* Seven owning references, including offset view and inline/exclusive nesting.
       A borrowed field does not add an owner. */
    a->g_first = child; /* Transfer the original reference. */
    retain(child);
    b->g_first = child;
    retain(child);
    a->g_view = (native_string_t){leaf->g_data + 1, 2, child};
    retain(child);
    a->g_inline.g_child = child;
    a->g_exclusive = goat_native_allocate(&context, sizeof(*a->g_exclusive));
    retain(child);
    *a->g_exclusive = (g_inner){child};
    retain(child);
    b->g_optional = (native_nullable_string_t){true, {leaf->g_data, 3, child}};
    retain(child);
    exclusive->g_first = child;
    a->g_borrow = child;
    b->g_borrow = child;
    a->g_optional.has_value = false;
    a->g_optional.value.owner = (native_shared_t *)(uintptr_t)1; /* Must not be read. */
    a->g_raw = goat_native_allocate(&context, 17);
    a->g_buffer.data = goat_native_allocate(&context, sizeof(gchar_t));
    a->g_buffer.data[0] = 0;
    assert(child->references == 7);
    assert(audit.allocated == 8 && audit.released == 1);

    retain(first);
    assert(g_shared_release(&context, first) == GOAT_NATIVE_OK);
    assert(child->references == 7 && audit.released == 1);
    assert(g_shared_release(&context, first) == GOAT_NATIVE_OK);
    /* Nested exclusive payload, string buffer, raw buffer, containing block. */
    assert(child->references == 3 && audit.released == 5 && !audit.live[2]);
    assert(!audit.live[5] && !audit.live[6] && !audit.live[7]);
    assert(audit.live[0] == child && leaf->g_data[2] == U'z');

    assert(g_exclusive_release(NULL, exclusive) == GOAT_NATIVE_ABI_MISMATCH);
    assert(child->references == 3 && audit.released == 5);
    assert(g_exclusive_release(&context, exclusive) == GOAT_NATIVE_OK);
    assert(child->references == 2 && audit.released == 6 && !audit.live[4]);
    assert(b->g_optional.value.data[2] == U'z');
    assert(g_shared_release(&context, second) == GOAT_NATIVE_OK);
    assert(audit.released == audit.allocated && audit.released == 8);
    assert(audit.released_ids[6] == 0 && audit.released_ids[7] == 3); /* Child then parent. */
    assert(!audit.memory.first);

    /* A shared child may itself have a compiler-generated destructor. Its
       nested owner is released only when both containing parents are gone. */
    native_shared_t *terminal = NULL, *nested_owner = NULL, *left = NULL, *right = NULL;
    g_leaf *terminal_value = NULL;
    g_record *nested = NULL, *left_value = NULL, *right_value = NULL;
    assert(g_leaf_shared_allocate(&context, &terminal, &terminal_value) == GOAT_NATIVE_OK);
    assert(g_shared_allocate(&context, &nested_owner, &nested) == GOAT_NATIVE_OK);
    assert(g_shared_allocate(&context, &left, &left_value) == GOAT_NATIVE_OK);
    assert(g_shared_allocate(&context, &right, &right_value) == GOAT_NATIVE_OK);
    terminal_value->g_data[0] = U'q';
    nested->g_first = terminal;
    left_value->g_first = nested_owner;
    retain(nested_owner);
    right_value->g_first = nested_owner;
    assert(g_shared_release(&context, left) == GOAT_NATIVE_OK);
    assert(nested_owner->references == 1 && terminal->references == 1);
    assert(audit.released == 9 && terminal_value->g_data[0] == U'q');
    assert(g_shared_release(&context, right) == GOAT_NATIVE_OK);
    assert(audit.released == audit.allocated && audit.released == 12);
    assert(audit.released_ids[8] == 10 && audit.released_ids[9] == 8 && audit.released_ids[10] == 9
           && audit.released_ids[11] == 11);
    assert(!audit.memory.first);

    assert(g_leaf_exclusive_release(NULL, NULL) == GOAT_NATIVE_OK);
    assert(g_shared_release(NULL, NULL) == GOAT_NATIVE_OK);
    test_byte_budget();
    test_string_boundary();
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
