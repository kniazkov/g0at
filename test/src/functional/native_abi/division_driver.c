/** @file division_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exercises the generated numeric division adapters with independent boundary assertions.
 */
#include "goat/native_abi.h"
#include "test_allocator.h"

#include <assert.h>
#include <float.h>
#include <math.h>
#include <string.h>

static goat_native_value_v2_t integer(int64_t value) {
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = value};
}

static goat_native_value_v2_t real(double value) {
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_F64, .value.real = value};
}

typedef struct {
    goat_native_value_v2_t a, b, expected;
    uint32_t status;
} division_case_t;

static const goat_native_entry_v2_t *
find(const goat_native_module_v2_t *module, uint32_t a, uint32_t b) {
    for (uint32_t i = 0; i < module->entry_count; ++i) {
        const goat_native_entry_v2_t *entry = &module->entries[i];
        if (entry->function_id == 1 && entry->parameter_count == 2 && entry->parameter_types[0] == a
            && entry->parameter_types[1] == b)
            return entry;
    }
    assert(0);
    return NULL;
}

int main(void) {
    const goat_native_module_v2_t *module = goat_native_query_v2(GOAT_NATIVE_ABI_VERSION);
    assert(module);
    const division_case_t cases[] = {
        {integer(4), integer(2), integer(2), GOAT_NATIVE_OK},
        {integer(5), integer(2), real(2.5), GOAT_NATIVE_OK},
        {integer(-5), integer(2), real(-2.5), GOAT_NATIVE_OK},
        {integer(5), integer(-2), real(-2.5), GOAT_NATIVE_OK},
        {integer(-4), integer(-2), integer(2), GOAT_NATIVE_OK},
        {integer(0), integer(-1), integer(0), GOAT_NATIVE_OK},
        {integer(INT64_MIN), integer(-1), integer(INT64_MAX), GOAT_NATIVE_OK},
        {integer(INT64_MIN), integer(1), integer(INT64_MIN), GOAT_NATIVE_OK},
        {integer(INT64_MIN), integer(INT64_MIN), integer(1), GOAT_NATIVE_OK},
        {integer(INT64_MAX), integer(1), integer(INT64_MAX), GOAT_NATIVE_OK},
        {integer(INT64_MAX), integer(2), real(0x1p62), GOAT_NATIVE_OK},
        {integer(INT64_C(9007199254740993)),
         integer(1),
         integer(INT64_C(9007199254740993)),
         GOAT_NATIVE_OK},
        {integer(INT64_C(9007199254740993)), integer(2), real(0x1p52), GOAT_NATIVE_OK},
        {integer(4), real(2.0), real(2.0), GOAT_NATIVE_OK},
        {real(4.0), integer(2), real(2.0), GOAT_NATIVE_OK},
        {real(-4.0), real(-2.0), real(2.0), GOAT_NATIVE_OK},
        {integer(INT64_MAX), real(2.0), real(0x1p62), GOAT_NATIVE_OK},
        {real(0x1p53), integer(INT64_C(9007199254740993)), real(1.0), GOAT_NATIVE_OK},
        {integer(0), real(-1.0), real(-0.0), GOAT_NATIVE_OK},
        {real(-0.0), integer(1), real(-0.0), GOAT_NATIVE_OK},
        {real(-0.0), real(-1.0), real(0.0), GOAT_NATIVE_OK},
        {real(DBL_MAX), real(0.5), real(INFINITY), GOAT_NATIVE_OK},
        {real(1.0), real(INFINITY), real(0.0), GOAT_NATIVE_OK},
        {real(INFINITY), real(INFINITY), real(NAN), GOAT_NATIVE_OK},
        {real(NAN), integer(1), real(NAN), GOAT_NATIVE_OK},
        {real(1.0), real(NAN), real(NAN), GOAT_NATIVE_OK},
        {real(0x0.0000000000001p-1022), real(2.0), real(0.0), GOAT_NATIVE_OK},
        {integer(1), integer(0), integer(0), GOAT_NATIVE_DIVISION_BY_ZERO},
        {integer(1), real(0.0), integer(0), GOAT_NATIVE_DIVISION_BY_ZERO},
        {integer(1), real(-0.0), integer(0), GOAT_NATIVE_DIVISION_BY_ZERO},
        {real(1.0), integer(0), integer(0), GOAT_NATIVE_DIVISION_BY_ZERO},
        {real(1.0), real(0.0), integer(0), GOAT_NATIVE_DIVISION_BY_ZERO},
        {real(NAN), real(-0.0), integer(0), GOAT_NATIVE_DIVISION_BY_ZERO},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const division_case_t *test = &cases[i];
        const goat_native_entry_v2_t *entry = find(module, test->a.type, test->b.type);
        goat_native_value_v2_t args[] = {test->a, test->b};
        goat_native_value_v2_t result;
        memset(&result, 0xa5, sizeof(result));
        unsigned char before[sizeof(result)];
        memcpy(before, &result, sizeof(result));
        uint32_t status = test_invoke(entry->invoke, GOAT_NATIVE_ABI_VERSION, 2, args, &result);
        assert(status == test->status);
        if (status != GOAT_NATIVE_OK) {
            /* Failure must not publish a partial or stale value. */
            assert(!memcmp(before, &result, sizeof(result)));
            continue;
        }
        assert(result.type == test->expected.type && !result.reserved);
        if (result.type == GOAT_NATIVE_I64)
            assert(result.value.integer == test->expected.value.integer);
        else if (isnan(test->expected.value.real))
            assert(isnan(result.value.real));
        else
            assert(result.value.real == test->expected.value.real
                   && !!signbit(result.value.real) == !!signbit(test->expected.value.real));
    }
    return 0;
}
