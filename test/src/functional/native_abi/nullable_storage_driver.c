/** @file nullable_storage_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Independent generated ABI checks for nullable lexical storage.
 */
#include "goat/native_runtime.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* Direct internal bodies copy an inactive wrapper through real lexical storage.
   They are generated separately, not handwritten substitutes for the emitter. */
#define DECLARE_COPY(suffix, type)                                                                 \
    uint32_t g_f2_##suffix##_(const goat_native_context_v2_t *,                                    \
                              uint32_t,                                                            \
                              const goat_native_value_v2_t *,                                      \
                              type,                                                                \
                              type *);
DECLARE_COPY(ni, native_nullable_integer_t)
DECLARE_COPY(nr, native_nullable_real_t)
DECLARE_COPY(nn, native_nullable_numeric_t)
DECLARE_COPY(nb, native_nullable_bool_t)
DECLARE_COPY(nc, native_nullable_char_t)
DECLARE_COPY(ns, native_nullable_string_t)
#undef DECLARE_COPY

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

static unsigned effects, frames;

static uint32_t GOAT_NATIVE_CALL output(void *state, int64_t v) {
    (void)state;
    assert(v == 77);
    ++effects;
    return GOAT_NATIVE_OK;
}

static void GOAT_NATIVE_CALL frame(void *state, uint32_t id) {
    (void)state;
    assert(id == 12);
    ++frames;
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

static goat_native_value_v2_t integer(int64_t value) {
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = value};
}

static goat_native_value_v2_t real(double value) {
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_F64, .value.real = value};
}

static goat_native_value_v2_t boolean(bool value) {
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_BOOL, .value.boolean = value};
}

static void equal(goat_native_value_v2_t a, goat_native_value_v2_t b) {
    assert(a.type == b.type && !b.reserved);
    switch (a.type) {
        case GOAT_NATIVE_NULL:
            assert(!b.value.integer);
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

static void invoke(const goat_native_context_v2_t *context,
                   const goat_native_entry_v2_t *entry,
                   uint32_t count,
                   goat_native_value_v2_t a,
                   goat_native_value_v2_t b,
                   goat_native_value_v2_t expected) {
    goat_native_value_v2_t args[] = {a, b}, result;
    memset(&result, 0xa5, sizeof(result));
    assert(entry->invoke(context, GOAT_NATIVE_ABI_VERSION, count, args, &result) == GOAT_NATIVE_OK);
    equal(expected, result);
    assert((*(void **)context->state != NULL) == (expected.type == GOAT_NATIVE_STRING));
    clear(context->state);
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
        uint32_t contract;
        goat_native_value_v2_t value;
    } cases[] = {
        {GOAT_NATIVE_NULLABLE_I64, integer(INT64_MIN)},
        {GOAT_NATIVE_NULLABLE_F64, real(-0.0)},
        {GOAT_NATIVE_NULLABLE_BOOL, boolean(false)},
        {GOAT_NATIVE_NULLABLE_CHAR, {.type = GOAT_NATIVE_CHAR, .value.character = U'X'}},
        {GOAT_NATIVE_NULLABLE_STRING, {.type = GOAT_NATIVE_STRING, .value.string = &empty}},
        {GOAT_NATIVE_NULLABLE_STRING, {.type = GOAT_NATIVE_STRING, .value.string = &text}},
    };

    /* Input-to-wrapper, null initializer, scalar initializer and wrapper assignment. */
    for (uint32_t id = 3; id <= 6; ++id)
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            const goat_native_entry_v2_t *entry =
                find(module, id, 2, GOAT_NATIVE_BOOL, cases[i].value.type);
            assert(entry->return_type == cases[i].contract);
            for (unsigned flag = 0; flag <= 1; ++flag) {
                bool present = id == 5 ? !flag : !!flag;
                invoke(&context,
                       entry,
                       2,
                       boolean(flag),
                       cases[i].value,
                       present ? cases[i].value : null);
            }
        }

    /* Lexically distinct shadowed cells, loop back edges and wrapper copies. */
    const size_t selected[] = {0, 4, 5};
    for (size_t i = 0; i < sizeof(selected) / sizeof(selected[0]); ++i) {
        goat_native_value_v2_t value = cases[selected[i]].value;
        const goat_native_entry_v2_t *shadow = find(module, 7, 2, GOAT_NATIVE_BOOL, value.type);
        const goat_native_entry_v2_t *loop = find(module, 8, 2, GOAT_NATIVE_I64, value.type);
        const goat_native_entry_v2_t *copy = find(module, 15, 2, GOAT_NATIVE_BOOL, value.type);
        const goat_native_entry_v2_t *assign = find(module, 16, 2, GOAT_NATIVE_BOOL, value.type);
        for (unsigned flag = 0; flag <= 1; ++flag) {
            invoke(&context, shadow, 2, boolean(flag), value, value);
            invoke(&context, loop, 2, integer(flag ? 2 : 0), value, flag ? value : null);
            invoke(&context, copy, 2, boolean(flag), value, flag ? value : null);
            invoke(&context, assign, 2, boolean(flag), value, flag ? value : null);
        }
    }

    const goat_native_entry_v2_t *numeric = find(module, 10, 2, GOAT_NATIVE_I64, GOAT_NATIVE_I64);
    assert(numeric->return_type == GOAT_NATIVE_NULLABLE_NUMERIC);
    invoke(&context, numeric, 2, integer(4), integer(2), integer(2));
    invoke(&context, numeric, 2, integer(5), integer(2), real(2.5));
    invoke(&context, numeric, 2, integer(1), integer(0), null);
    invoke(&context, numeric, 2, integer(INT64_MIN), integer(-1), integer(INT64_MAX));
    const goat_native_entry_v2_t *join = find(module, 11, 2, GOAT_NATIVE_BOOL, GOAT_NATIVE_BOOL);
    assert(join->return_type == GOAT_NATIVE_NULLABLE_NUMERIC);
    invoke(&context, join, 2, boolean(false), boolean(false), null);
    invoke(&context, join, 2, boolean(true), boolean(false), integer(1));
    invoke(&context, join, 2, boolean(false), boolean(true), real(2.5));
    invoke(&context, join, 2, boolean(true), boolean(true), real(2.5));

    /* Compatible writes to the already nullable formal preserve its ABI contract. */
    const goat_native_entry_v2_t *param = find(module, 14, 1, GOAT_NATIVE_NULLABLE_I64, 0);
    invoke(&context, param, 1, integer(42), null, integer(42));
    invoke(&context, param, 1, null, null, null);

    /* Deliberately do not initialize the inactive field. This goes through a
       generated local copy and only the returned discriminant may be read. */
#define CHECK_ABSENT(suffix, type)                                                                 \
    do {                                                                                           \
        type input, output_value;                                                                  \
        input.has_value = false;                                                                   \
        assert(g_f2_##suffix##_(&context, 0, NULL, input, &output_value) == GOAT_NATIVE_OK);       \
        assert(!output_value.has_value);                                                           \
    } while (0)
    CHECK_ABSENT(ni, native_nullable_integer_t);
    CHECK_ABSENT(nr, native_nullable_real_t);
    CHECK_ABSENT(nn, native_nullable_numeric_t);
    CHECK_ABSENT(nb, native_nullable_bool_t);
    CHECK_ABSENT(nc, native_nullable_char_t);
    CHECK_ABSENT(ns, native_nullable_string_t);
#undef CHECK_ABSENT

    /* Failure before assignment leaves caller output unchanged and does not replay output. */
    const goat_native_entry_v2_t *failure = find(module, 13, 2, GOAT_NATIVE_BOOL, GOAT_NATIVE_I64);
    goat_native_value_v2_t args[] = {boolean(true), integer(0)}, result;
    memset(&result, 0xa5, sizeof(result));
    unsigned char before[sizeof(result)];
    memcpy(before, &result, sizeof(result));
    assert(failure->invoke(&context, GOAT_NATIVE_ABI_VERSION, 2, args, &result)
           == GOAT_NATIVE_DIVISION_BY_ZERO);
    assert(!memcmp(before, &result, sizeof(result)) && effects == 1 && frames == 1 && !owned);
    return 0;
}
