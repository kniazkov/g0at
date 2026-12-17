/** @file test_native_links.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Cross-module adapter calls, incompatible signatures and dependency cycles.
 */
#include "test_native_links.h"

#include "test_macro.h"
#include "vm/native_links.h"

#include <stdio.h>

static unsigned calls;

static uint32_t GOAT_MODULE_CALL increment_integer(const goat_module_context_v1 *context,
                                                   uint32_t version,
                                                   uint32_t count,
                                                   const goat_module_value_v1 *args,
                                                   goat_module_value_v1 *result) {
    ++calls;
    if (!context || version != GOAT_MODULE_ABI_VERSION || count != 1
        || (args[0].tag != GOAT_MODULE_INTEGER && args[0].tag != GOAT_MODULE_REAL))
        return GOAT_MODULE_BAD_REQUEST;
    *result = args[0];
    if (result->tag == GOAT_MODULE_INTEGER)
        ++result->payload;
    return GOAT_MODULE_SUCCESS;
}

/* The fixture carries its import table in test-owned state. */
static uint32_t GOAT_MODULE_CALL forward_call(const goat_module_context_v1 *context,
                                              uint32_t version,
                                              uint32_t count,
                                              const goat_module_value_v1 *args,
                                              goat_module_value_v1 *result) {
    ++calls;
    const native_link_table_t *self = *(const native_link_table_t *const *)context->state;
    const native_link_table_t *callee = self->slots[0];
    goat_module_context_v1 nested = {.services = context->services, .state = &callee};
    return callee->adapter(&nested, version, count, args, result);
}

bool test_native_links(void) {
    arena_t *arena = create_arena(4);
    const uint32_t integer = GOAT_MODULE_INTEGER, real = GOAT_MODULE_REAL;
    native_link_signature_t a = {1, 0, 7, integer, 1, &integer};
    native_link_signature_t b = {2, 0, 7, integer, 1, &integer};
    native_link_signature_t other = {2, 1, 7, real, 1, &real};
    native_link_signature_t root = {3, 0, 9, integer, 1, &integer};
    native_link_signature_t imports[] = {b, other};
    native_link_definition_t defs[] = {
        {root, forward_call, 0, 1, &a},
        {b, increment_integer, 4, 0, NULL},
        {a, forward_call, 0, 2, imports},
        {other, increment_integer, 0, 0, NULL},
        {b, increment_integer, 0, 0, NULL},
    };
    calls = 0;
    const native_link_table_t *tables = link_native_modules(arena, defs, 4, 5);
    ASSERT(tables && tables[0].adapter && tables[0].slots[0] == tables + 2);
    ASSERT(tables[2].count == 2 && tables[2].slots[0] == tables + 1
           && tables[2].slots[1] == tables + 3);
    ASSERT(calls == 0);
    goat_module_services_v1 services = {.struct_size = offsetof(goat_module_services_v1, imports)};
    goat_module_context_v1 context = {.state = &tables, .services = &services};
    ASSERT(!goat_module_imports(NULL) && !goat_module_imports(&context));
    services.imports = tables;
    ASSERT(!goat_module_imports(&context)); /* A legacy host has no readable tail. */
    services.struct_size = sizeof(services);
    ASSERT(goat_module_imports(&context) == tables);
    services.imports = NULL;
    ASSERT(!goat_module_imports(&context));
    goat_module_value_v1 input = {.tag = integer, .payload = 41}, output = {0};
    ASSERT(tables[0].adapter(&context, GOAT_MODULE_ABI_VERSION, 1, &input, &output)
           == GOAT_MODULE_SUCCESS);
    ASSERT(output.tag == integer && output.payload == 42 && calls == 3);

    native_link_signature_t bad[] = {
        {2, 0, 7, integer, 1, &real},
        {2, 0, 7, real, 1, &integer},
        {2, 0, 7, integer, 0, NULL},
        {2, 0, 8, integer, 1, &integer},
        {2, 9, 7, integer, 1, &integer},
        {9, 0, 7, integer, 1, &integer},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        imports[0] = bad[i];
        tables = link_native_modules(arena, defs, 4, 4);
        ASSERT(tables && !tables[0].adapter && !tables[2].adapter && !tables[2].slots);
        ASSERT(tables[1].adapter && tables[3].adapter);
    }
    imports[0] = b;
    tables = link_native_modules(arena, defs, 5, 4);
    ASSERT(tables && !tables[0].adapter && !tables[1].adapter && !tables[2].adapter
           && tables[3].adapter && !tables[4].adapter);

    defs[1].imports = &a;
    defs[1].import_count = 1;
    tables = link_native_modules(arena, defs, 4, 4);
    ASSERT(tables && tables[0].adapter && tables[1].slots[0] == tables + 2
           && tables[2].slots[0] == tables + 1);
    tables = link_native_modules(arena, defs, 4, 1);
    ASSERT(tables && tables[3].adapter);
    for (size_t i = 0; i < 3; ++i) {
        ASSERT(!tables[i].adapter && !tables[i].slots && !tables[i].count);
    }
    defs[1].adapter = NULL;
    tables = link_native_modules(arena, defs, 4, 4);
    ASSERT(tables && !tables[0].adapter && !tables[2].adapter && tables[3].adapter);
    imports[0].parameters = NULL;
    ASSERT(!link_native_modules(arena, defs, 4, 4));
    ASSERT(calls == 3);
    destroy_arena(arena);
    return true;
}
