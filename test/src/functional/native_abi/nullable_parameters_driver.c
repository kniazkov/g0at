/** @file nullable_parameters_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Independent boundary and dispatch checks for generated nullable parameter adapters.
 */
#include "goat/native_runtime.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void *GOAT_NATIVE_CALL allocate(void *state, size_t n) {
    void **p = state;
    assert(!*p);
    return *p = malloc(n);
}

static void GOAT_NATIVE_CALL clear(void *state) {
    void **p = state;
    free(*p);
    *p = NULL;
}

static void GOAT_NATIVE_CALL release(void *state, void *p) {
    assert(*(void **)state == p);
    clear(state);
}

static const goat_native_entry_v2_t *find(const goat_native_module_v2_t *module,
                                          uint32_t function,
                                          uint32_t count,
                                          uint32_t a,
                                          uint32_t b) {
    const goat_native_entry_v2_t *found = NULL;
    for (uint32_t i = 0; i < module->entry_count; ++i) {
        const goat_native_entry_v2_t *entry = &module->entries[i];
        if (entry->function_id == function && entry->parameter_count == count
            && entry->parameter_types[0] == a && (count == 1 || entry->parameter_types[1] == b)) {
            assert(!found);
            found = entry;
        }
    }
    assert(found);
    return found;
}

static void equal(goat_native_value_v2_t a, goat_native_value_v2_t b) {
    assert(a.type == b.type && !b.reserved);
    switch (a.type) {
        case GOAT_NATIVE_NULL:
            assert(b.value.integer == 0);
            break;
        case GOAT_NATIVE_I64:
            assert(a.value.integer == b.value.integer);
            break;
        case GOAT_NATIVE_F64:
            assert(a.value.real == b.value.real
                   && !!signbit(a.value.real) == !!signbit(b.value.real));
            break;
        case GOAT_NATIVE_BOOL:
            assert(a.value.boolean == b.value.boolean);
            break;
        case GOAT_NATIVE_CHAR:
            assert(a.value.character == b.value.character);
            break;
        case GOAT_NATIVE_STRING:
            assert(a.value.string->length == b.value.string->length);
            if (a.value.string->length)
                assert(!memcmp(a.value.string->data,
                               b.value.string->data,
                               a.value.string->length * sizeof(gchar_t)));
            break;
        default:
            assert(0);
    }
}

static unsigned effects, frames;

static uint32_t GOAT_NATIVE_CALL output(void *state, int64_t v) {
    (void)state;
    assert(v == 77);
    ++effects;
    return GOAT_NATIVE_OK;
}

static void GOAT_NATIVE_CALL frame(void *state, uint32_t id) {
    (void)state;
    assert(id == 17);
    ++frames;
}

int main(void) {
    const goat_native_module_v2_t *module = goat_native_query_v2(GOAT_NATIVE_ABI_VERSION);
    assert(module);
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
    const goat_native_value_v2_t null = {.type = GOAT_NATIVE_NULL};
    const goat_native_string_view_v2_t empty = {NULL, 0}, text = {U"word", 4};

    const struct {
        uint32_t function, contract;
        goat_native_value_v2_t actual;
    } cases[] = {
        {6, GOAT_NATIVE_NULLABLE_I64, {.type = GOAT_NATIVE_I64, .value.integer = INT64_MIN}},
        {7, GOAT_NATIVE_NULLABLE_F64, {.type = GOAT_NATIVE_F64, .value.real = -0.0}},
        {8, GOAT_NATIVE_NULLABLE_BOOL, {.type = GOAT_NATIVE_BOOL, .value.boolean = 0}},
        {9, GOAT_NATIVE_NULLABLE_CHAR, {.type = GOAT_NATIVE_CHAR, .value.character = U'X'}},
        {10, GOAT_NATIVE_NULLABLE_STRING, {.type = GOAT_NATIVE_STRING, .value.string = &empty}},
        {10, GOAT_NATIVE_NULLABLE_STRING, {.type = GOAT_NATIVE_STRING, .value.string = &text}},
        {11,
         GOAT_NATIVE_NULLABLE_NUMERIC,
         {.type = GOAT_NATIVE_I64, .value.integer = INT64_C(9007199254740993)}},
        {11, GOAT_NATIVE_NULLABLE_NUMERIC, {.type = GOAT_NATIVE_F64, .value.real = -0.0}},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const goat_native_entry_v2_t *entry =
            find(module, cases[i].function, 1, cases[i].contract, 0);
        assert(entry->return_type == cases[i].contract);
        for (unsigned present = 0; present <= 1; ++present) {
            goat_native_value_v2_t arg = present ? cases[i].actual : null, result;
            assert(entry->invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &arg, &result)
                   == GOAT_NATIVE_OK);
            equal(arg, result);
            assert((owned != NULL) == (present && arg.type == GOAT_NATIVE_STRING));
            clear(&owned);
        }
        /* A contract tag is never an actual slot. Noncanonical null cannot enter. */
        goat_native_value_v2_t result;
        memset(&result, 0xa5, sizeof(result));
        unsigned char before[sizeof(result)];
        memcpy(before, &result, sizeof(result));
        goat_native_value_v2_t invalid = {.type = cases[i].contract};
        assert(entry->invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &invalid, &result)
               == GOAT_NATIVE_TYPE_MISMATCH);
        invalid = (goat_native_value_v2_t){.type = GOAT_NATIVE_NULL, .value.integer = 1};
        assert(entry->invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &invalid, &result)
               == GOAT_NATIVE_BAD_REQUEST);
        assert(!memcmp(before, &result, sizeof(result)) && !owned);
    }
    size_t id_count = 0, mix_count = 0, disjoint_count = 0;
    for (uint32_t i = 0; i < module->entry_count; ++i) {
        const goat_native_entry_v2_t *entry = &module->entries[i];
        if (entry->function_id == 3 || entry->function_id == 12) {
            assert(entry->parameter_count == 1
                   && !goat_native_contract_nullable(entry->parameter_types[0]));
            if (entry->function_id == 3)
                ++id_count;
            else
                ++mix_count;
        }
        if (entry->function_id == 19)
            ++disjoint_count;
    }
    assert(id_count == 2 && mix_count == 1 && disjoint_count == 2);
    find(module, 3, 1, GOAT_NATIVE_I64, 0);
    find(module, 3, 1, GOAT_NATIVE_F64, 0);
    find(module, 12, 1, GOAT_NATIVE_I64, 0);
    find(module, 19, 2, GOAT_NATIVE_BOOL, GOAT_NATIVE_NULLABLE_I64);
    find(module, 19, 2, GOAT_NATIVE_I64, GOAT_NATIVE_NULLABLE_STRING);

    /* A literal null call uses the uniquely covering nullable parameter body. */
    const goat_native_entry_v2_t *null_pass = find(module, 15, 1, GOAT_NATIVE_I64, 0);
    goat_native_value_v2_t ignored = {.type = GOAT_NATIVE_I64, .value.integer = 0}, answer;
    assert(null_pass->return_type == GOAT_NATIVE_I64);
    assert(null_pass->invoke(&context, GOAT_NATIVE_ABI_VERSION, 1, &ignored, &answer)
           == GOAT_NATIVE_OK);
    equal((goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = 42}, answer);

    /* Poison inactive wrapper fields intentionally. MSan must not observe a read. */
    native_nullable_integer_t absent_i;
    absent_i.has_value = false;
    native_nullable_real_t absent_r;
    absent_r.has_value = false;
    native_nullable_string_t absent_s;
    absent_s.has_value = false;
    equal(null, g_nullable_integer_box(absent_i));
    equal(null, g_nullable_real_box(absent_r));
    equal(null, g_nullable_numeric_box(g_nullable_numeric_from_integer(absent_i)));
    equal(null, g_nullable_numeric_box(g_nullable_numeric_from_real(absent_r)));
    equal(null, g_nullable_string_box(absent_s, NULL));
    assert(!g_nullable_string_unbox(null).has_value);
    native_nullable_string_t borrowed = g_nullable_string_unbox(cases[5].actual);
    assert(borrowed.has_value && borrowed.value.owner == NULL && borrowed.value.data == text.data);

    /* Failing nested argument evaluation cannot enter id or publish an output. */
    const goat_native_entry_v2_t *failure = find(module, 18, 2, GOAT_NATIVE_BOOL, GOAT_NATIVE_I64);
    goat_native_value_v2_t args[] = {{.type = GOAT_NATIVE_BOOL, .value.boolean = 1},
                                     {.type = GOAT_NATIVE_I64, .value.integer = 0}};
    goat_native_value_v2_t result;
    memset(&result, 0xa5, sizeof(result));
    unsigned char before[sizeof(result)];
    memcpy(before, &result, sizeof(result));
    assert(failure->invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &result)
           == GOAT_NATIVE_DIVISION_BY_ZERO);
    assert(!memcmp(before, &result, sizeof(result)) && effects == 1 && frames == 1 && !owned);
    return 0;
}
