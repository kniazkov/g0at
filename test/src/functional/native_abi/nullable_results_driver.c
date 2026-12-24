/** @file nullable_results_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Calls emitted result adapters using independently constructed concrete slots.
 */
#include "test_allocator.h"

#include <assert.h>
#include <math.h>
#include <string.h>

static void *GOAT_NATIVE_CALL allocate(void *state, size_t size) {
    void **slot = state;
    assert(!*slot);
    return *slot = malloc(size);
}

static void GOAT_NATIVE_CALL release(void *state, void *pointer) {
    void **slot = state;
    assert(*slot == pointer);
    free(pointer);
    *slot = NULL;
}

static void GOAT_NATIVE_CALL clear(void *state) {
    void **slot = state;
    free(*slot);
    *slot = NULL;
}

static unsigned effects, frames;

static uint32_t GOAT_NATIVE_CALL output(void *state, int64_t value) {
    (void)state;
    assert(value == 77);
    ++effects;
    return GOAT_NATIVE_OK;
}

static void GOAT_NATIVE_CALL frame(void *state, uint32_t id) {
    (void)state;
    assert(id == 6);
    ++frames;
}

static const goat_native_entry_v2_t *
find(const goat_native_module_v2_t *module, uint32_t id, uint32_t a, uint32_t b) {
    for (uint32_t i = 0; i < module->entry_count; ++i) {
        const goat_native_entry_v2_t *entry = &module->entries[i];
        if (entry->function_id == id && entry->parameter_count == 2
            && entry->parameter_types[0] == a && entry->parameter_types[1] == b)
            return entry;
    }
    assert(0);
    return NULL;
}

static goat_native_value_v2_t integer(int64_t n) {
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = n};
}

static goat_native_value_v2_t real(double n) {
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_F64, .value.real = n};
}

static void equal(goat_native_value_v2_t expected, goat_native_value_v2_t actual) {
    assert(expected.type == actual.type && !actual.reserved);
    switch (actual.type) {
        case GOAT_NATIVE_NULL:
            assert(!actual.value.integer);
            break;
        case GOAT_NATIVE_I64:
            assert(expected.value.integer == actual.value.integer);
            break;
        case GOAT_NATIVE_F64:
            assert(expected.value.real == actual.value.real
                   && !!signbit(expected.value.real) == !!signbit(actual.value.real));
            break;
        case GOAT_NATIVE_CHAR:
            assert(expected.value.character == actual.value.character);
            break;
        case GOAT_NATIVE_BOOL:
            assert(expected.value.boolean == actual.value.boolean);
            break;
        case GOAT_NATIVE_STRING:
            assert(expected.value.string->length == actual.value.string->length);
            if (actual.value.string->length)
                assert(!memcmp(expected.value.string->data,
                               actual.value.string->data,
                               actual.value.string->length * sizeof(gchar_t)));
            break;
        default:
            assert(0);
    }
}

int main(void) {
    static const goat_native_services_v2_t services = {
        .struct_size = sizeof(goat_native_services_v2_t),
        .allocate = allocate,
        .deallocate = release,
        .deallocate_all = clear,
        .println_int = output,
        .report_frame = frame,
    };
    void *owned = NULL;
    goat_native_context_v2_t context = {&services, &owned};
    const goat_native_module_v2_t *module = goat_native_query_v2(GOAT_NATIVE_ABI_VERSION);
    assert(module);
    static const goat_native_string_view_v2_t empty = {NULL, 0}, text = {U"word", 4};
    goat_native_value_v2_t values[] = {
        integer(INT64_MIN),
        real(-0.0),
        {.type = GOAT_NATIVE_BOOL, .value.boolean = false},
        {.type = GOAT_NATIVE_CHAR, .value.character = U'A'},
        {.type = GOAT_NATIVE_STRING, .value.string = &empty},
        {.type = GOAT_NATIVE_STRING, .value.string = &text},
    };
    const uint32_t contracts[] = {
        GOAT_NATIVE_NULLABLE_I64,
        GOAT_NATIVE_NULLABLE_F64,
        GOAT_NATIVE_NULLABLE_BOOL,
        GOAT_NATIVE_NULLABLE_CHAR,
        GOAT_NATIVE_NULLABLE_STRING,
        GOAT_NATIVE_NULLABLE_STRING,
    };
    const goat_native_value_v2_t absent = {.type = GOAT_NATIVE_NULL};
    /* All forwarders and the implicit return have exact concrete parameter guards. */
    for (uint32_t id = 1; id <= 4; ++id) {
        for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
            const goat_native_entry_v2_t *entry =
                find(module, id, GOAT_NATIVE_BOOL, values[i].type);
            assert(entry->return_type == contracts[i]);
            for (uint32_t present = 0; present <= 1; ++present) {
                goat_native_value_v2_t args[] = {
                    {.type = GOAT_NATIVE_BOOL, .value.boolean = present},
                    values[i]};
                goat_native_value_v2_t result;
                memset(&result, 0xa5, sizeof(result));
                assert(entry->invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &result)
                       == GOAT_NATIVE_OK);
                equal(present ? values[i] : absent, result);
                assert((owned != NULL) == (present && values[i].type == GOAT_NATIVE_STRING));
                clear(&owned);
            }
        }
    }

    const struct {
        goat_native_value_v2_t a, b, result;
        uint32_t contract;
    } cases[] = {
        {integer(4), integer(2), integer(2), GOAT_NATIVE_NULLABLE_NUMERIC},
        {integer(5), integer(2), real(2.5), GOAT_NATIVE_NULLABLE_NUMERIC},
        {integer(1), integer(0), absent, GOAT_NATIVE_NULLABLE_NUMERIC},
        {integer(INT64_MIN), integer(-1), integer(INT64_MAX), GOAT_NATIVE_NULLABLE_NUMERIC},
        {integer(1), real(-0.0), absent, GOAT_NATIVE_NULLABLE_F64},
        {integer(1), real(+0.0), absent, GOAT_NATIVE_NULLABLE_F64},
        {real(-0.0), integer(1), real(-0.0), GOAT_NATIVE_NULLABLE_F64},
    };

    const uint32_t divide_ids[] = {5, 8, 9};
    for (size_t j = 0; j < sizeof(divide_ids) / sizeof(divide_ids[0]); ++j) {
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            const goat_native_entry_v2_t *entry =
                find(module, divide_ids[j], cases[i].a.type, cases[i].b.type);
            assert(entry->return_type == cases[i].contract);
            goat_native_value_v2_t args[] = {cases[i].a, cases[i].b}, result;
            assert(entry->invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &result)
                   == GOAT_NATIVE_OK);
            equal(cases[i].result, result);
        }
    }
    /* The forwarded failing result remains untouched even after the observable call. */
    const goat_native_entry_v2_t *outer = find(module, 7, GOAT_NATIVE_BOOL, GOAT_NATIVE_I64);
    assert(outer->return_type == GOAT_NATIVE_NULLABLE_NUMERIC);
    goat_native_value_v2_t args[] = {{.type = GOAT_NATIVE_BOOL, .value.boolean = true}, integer(0)};
    goat_native_value_v2_t result;
    memset(&result, 0xa5, sizeof(result));
    unsigned char before[sizeof(result)];
    memcpy(before, &result, sizeof(result));
    assert(outer->invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &result)
           == GOAT_NATIVE_DIVISION_BY_ZERO);
    assert(!memcmp(before, &result, sizeof(result)));
    assert(effects == 1 && frames == 1 && !owned);
    return 0;
}
