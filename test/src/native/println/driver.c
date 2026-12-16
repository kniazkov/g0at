/** @file driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exercise a generated output adapter against old, incomplete and failing hosts.
 */
#include "functional/native_abi/test_allocator.h"

#include <assert.h>

static unsigned writes;

static uint32_t GOAT_NATIVE_CALL output(void *state, int64_t value) {
    assert(value == 16);
    ++writes;
    return *(uint32_t *)state;
}

int main(void) {
    const goat_native_module_v2_t *module = goat_native_query_v2(GOAT_NATIVE_ABI_VERSION);
    assert(module && module->entry_count == 1);
    const goat_native_entry_v2_t *entry = module->entries;
    assert(!(entry->flags & GOAT_NATIVE_PURE));
    goat_native_services_v2_t services = *test_context().services;
    uint32_t status = GOAT_NATIVE_HOST_EXCEPTION;
    goat_native_context_v2_t context = {&services, &status};
    goat_native_value_v2_t arg = {.type = GOAT_NATIVE_I64, .value.integer = 3};
    goat_native_value_v2_t result = {.type = GOAT_NATIVE_I64, .value.integer = -1};
    services.println_int = output;
    services.struct_size = GOAT_NATIVE_PRINTLN_INT_SERVICES_SIZE - 1;
    assert(entry->invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &arg, &result)
           == GOAT_NATIVE_ABI_MISMATCH);
    services.struct_size++;
    services.println_int = NULL;
    assert(entry->invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &arg, &result)
           == GOAT_NATIVE_ABI_MISMATCH);
    assert(!writes && result.value.integer == -1);
    services.println_int = output;
    assert(entry->invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &arg, &result)
           == GOAT_NATIVE_HOST_EXCEPTION);
    assert(writes == 1 && result.value.integer == -1);
    status = GOAT_NATIVE_OK;
    assert(entry->invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &arg, &result) == GOAT_NATIVE_OK);
    assert(writes == 2 && result.type == GOAT_NATIVE_I64 && result.value.integer == 48);
    return 0;
}
