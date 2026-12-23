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

#define I(n) {.type = GOAT_NATIVE_I64, .value.integer = (n)}
#define R(n) {.type = GOAT_NATIVE_F64, .value.real = (n)}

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
        {I(4), I(2), I(2), GOAT_NATIVE_OK},
        {I(5), I(2), R(2.5), GOAT_NATIVE_OK},
        {I(-5), I(2), R(-2.5), GOAT_NATIVE_OK},
        {I(5), I(-2), R(-2.5), GOAT_NATIVE_OK},
        {I(-4), I(-2), I(2), GOAT_NATIVE_OK},
        {I(0), I(-1), I(0), GOAT_NATIVE_OK},
        {I(INT64_MIN), I(-1), I(INT64_MAX), GOAT_NATIVE_OK},
        {I(INT64_MIN), I(1), I(INT64_MIN), GOAT_NATIVE_OK},
        {I(INT64_MIN), I(INT64_MIN), I(1), GOAT_NATIVE_OK},
        {I(INT64_MAX), I(1), I(INT64_MAX), GOAT_NATIVE_OK},
        {I(INT64_MAX), I(2), R(0x1p62), GOAT_NATIVE_OK},
        {I(INT64_C(9007199254740993)), I(1), I(INT64_C(9007199254740993)), GOAT_NATIVE_OK},
        {I(INT64_C(9007199254740993)), I(2), R(0x1p52), GOAT_NATIVE_OK},
        {I(4), R(2.0), R(2.0), GOAT_NATIVE_OK},
        {R(4.0), I(2), R(2.0), GOAT_NATIVE_OK},
        {R(-4.0), R(-2.0), R(2.0), GOAT_NATIVE_OK},
        {I(INT64_MAX), R(2.0), R(0x1p62), GOAT_NATIVE_OK},
        {R(0x1p53), I(INT64_C(9007199254740993)), R(1.0), GOAT_NATIVE_OK},
        {I(0), R(-1.0), R(-0.0), GOAT_NATIVE_OK},
        {R(-0.0), I(1), R(-0.0), GOAT_NATIVE_OK},
        {R(-0.0), R(-1.0), R(0.0), GOAT_NATIVE_OK},
        {R(DBL_MAX), R(0.5), R(INFINITY), GOAT_NATIVE_OK},
        {R(1.0), R(INFINITY), R(0.0), GOAT_NATIVE_OK},
        {R(INFINITY), R(INFINITY), R(NAN), GOAT_NATIVE_OK},
        {R(NAN), I(1), R(NAN), GOAT_NATIVE_OK},
        {R(1.0), R(NAN), R(NAN), GOAT_NATIVE_OK},
        {R(0x0.0000000000001p-1022), R(2.0), R(0.0), GOAT_NATIVE_OK},
        {I(1), I(0), I(0), GOAT_NATIVE_DIVISION_BY_ZERO},
        {I(1), R(0.0), I(0), GOAT_NATIVE_DIVISION_BY_ZERO},
        {I(1), R(-0.0), I(0), GOAT_NATIVE_DIVISION_BY_ZERO},
        {R(1.0), I(0), I(0), GOAT_NATIVE_DIVISION_BY_ZERO},
        {R(1.0), R(0.0), I(0), GOAT_NATIVE_DIVISION_BY_ZERO},
        {R(NAN), R(-0.0), I(0), GOAT_NATIVE_DIVISION_BY_ZERO},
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
