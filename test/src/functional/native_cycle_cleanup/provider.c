/** @file provider.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Real ABI entries using compiler-generated explicit cyclic payload lifetimes.
 */
#include "../native_destroy/layouts.h"
#include "generated_destroy.h"
#include "goat/module_abi.h"

/** @brief Create independently retained cycles in the same outer context.
 * No individual deallocation and no nested bulk cleanup: the actual VM host owns
 * every original block, including the shared child's transitive exclusive data.
 */
static uint32_t pair(const goat_native_context_v2_t *context) {
    native_shared_t *left = NULL, *right = NULL, *child = NULL;
    g_cycle *a = NULL, *b = NULL;
    g_cycle *shared_child = NULL;
    g_leaf *extra = NULL;
    uint32_t status = g_cycle_shared_allocate(context, &left, &a);
    if (status != GOAT_NATIVE_OK)
        return status;
    status = g_cycle_shared_allocate(context, &right, &b);
    if (status != GOAT_NATIVE_OK)
        return status;
    status = g_cycle_shared_allocate(context, &child, &shared_child);
    if (status != GOAT_NATIVE_OK)
        return status;
    status = g_leaf_exclusive_allocate(context, &extra);
    if (status != GOAT_NATIVE_OK)
        return status;
    a->g_next = right;
    b->g_next = left;
    a->g_leaf = child;
    b->g_leaf = child;
    shared_child->g_extra = extra; /* Grandchild retained only through the shared child. */
    if (goat_native_shared_retain(right) != GOAT_NATIVE_OK
        || goat_native_shared_retain(left) != GOAT_NATIVE_OK
        || goat_native_shared_retain(child) != GOAT_NATIVE_OK)
        return GOAT_NATIVE_BAD_REQUEST;
    extra->g_data[0] = U'b';
    /* Drop each original pair owner, leaving precisely the cycle itself as
       owner; the two retained references own the child, which owns extra. */
    if (goat_native_shared_release(context, left) != GOAT_NATIVE_OK
        || goat_native_shared_release(context, right) != GOAT_NATIVE_OK)
        return GOAT_NATIVE_BAD_REQUEST;
    return GOAT_NATIVE_OK;
}

static uint32_t body(const goat_native_context_v2_t *context, int64_t mode) {
    size_t bound;
    uint32_t status =
        mode == 2 ? g_overflow_check(SIZE_MAX, &bound) : g_cleanup_budget_check(SIZE_MAX, &bound);
    if (status != GOAT_NATIVE_OK)
        return GOAT_NATIVE_BAD_REQUEST;
    for (size_t i = 0; i < 3; ++i) {
        status = pair(context);
        if (status != GOAT_NATIVE_OK)
            return status;
    }
    return mode == 1 || mode == 4 ? GOAT_NATIVE_DIVISION_BY_ZERO : GOAT_NATIVE_OK;
}

static uint32_t GOAT_NATIVE_CALL legacy(const goat_native_context_v2_t *context,
                                        uint32_t version,
                                        uint32_t count,
                                        const goat_native_value_v2_t *arguments,
                                        goat_native_value_v2_t *result) {
    if (version != GOAT_NATIVE_ABI_VERSION || !goat_native_has_memory_services(context)
        || count != 1 || !arguments || !result || arguments[0].type != GOAT_NATIVE_I64)
        return GOAT_NATIVE_BAD_REQUEST;
    uint32_t status = body(context, arguments[0].value.integer);
    if (status == GOAT_NATIVE_OK)
        *result = (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = 42};
    return status;
}

static const uint32_t types[] = {GOAT_NATIVE_I64};
static const goat_native_entry_v2_t entries[] = {
    {1, 1, 1, GOAT_NATIVE_I64, types, legacy, NULL, GOAT_NATIVE_PURE},
};
static const goat_native_module_v2_t module = {
    GOAT_NATIVE_ABI_VERSION,
    sizeof(goat_native_module_v2_t),
    sizeof(goat_native_value_v2_t),
    _Alignof(goat_native_value_v2_t),
    sizeof(goat_native_entry_v2_t),
    sizeof(void *),
    1,
    entries,
};

GOAT_NATIVE_API const goat_native_module_v2_t *GOAT_NATIVE_CALL
goat_native_query_v2(uint32_t version) {
    return version == GOAT_NATIVE_ABI_VERSION ? &module : NULL;
}

/* The lowered memory prefix uses the actual module host's service table,
   not legacy memory callbacks or an independent allocator. */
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

static const goat_native_services_v2_t bridge = {
    .struct_size = GOAT_NATIVE_MEMORY_SERVICES_SIZE,
    .allocate = bridge_allocate,
    .deallocate = bridge_deallocate,
    .deallocate_all = bridge_deallocate_all,
};

GOAT_NATIVE_API uint32_t GOAT_MODULE_CALL goat_fn_1_v2(const goat_module_context_v1 *context,
                                                       uint32_t version,
                                                       uint32_t count,
                                                       const goat_module_value_v1 *arguments,
                                                       goat_module_value_v1 *result) {
    if (version != GOAT_MODULE_ABI_VERSION || !context
        || !goat_module_has_required_services(context->services) || count != 1 || !arguments
        || !result || arguments[0].tag != GOAT_MODULE_INTEGER || arguments[0].payload > INT64_MAX)
        return GOAT_MODULE_BAD_REQUEST;
    goat_native_context_v2_t lowered = {&bridge, (void *)context};
    uint32_t status = body(&lowered, (int64_t)arguments[0].payload);
    if (status == GOAT_NATIVE_OK) {
        *result = (goat_module_value_v1){GOAT_MODULE_INTEGER, 0, 42};
        return GOAT_MODULE_SUCCESS;
    }
    if (status == GOAT_NATIVE_DIVISION_BY_ZERO)
        return GOAT_MODULE_DIVISION_BY_ZERO;
    return GOAT_MODULE_BAD_REQUEST;
}
