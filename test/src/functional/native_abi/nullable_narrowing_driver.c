/** @file nullable_narrowing_driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Verify real generated nullable guards and poisoned absent payloads.
 */
#include "goat/native_runtime.h"

#include <assert.h>
#include <string.h>

#define DIRECT(id, suffix, input, output)                                                          \
    uint32_t g_f##id##_##suffix##_(const goat_native_context_v2_t *,                               \
                                   uint32_t,                                                       \
                                   const goat_native_value_v2_t *,                                 \
                                   input,                                                          \
                                   output *);
DIRECT(2, ni, native_nullable_integer_t, int64_t)
DIRECT(3, nr, native_nullable_real_t, double)
DIRECT(4, nb, native_nullable_bool_t, bool)
DIRECT(5, nc, native_nullable_char_t, uint32_t)
DIRECT(6, ns, native_nullable_string_t, native_string_t)
DIRECT(7, nn, native_nullable_numeric_t, native_numeric_t)
DIRECT(11, ni, native_nullable_integer_t, int64_t)
DIRECT(12, ni, native_nullable_integer_t, int64_t)
DIRECT(18, b, bool, native_numeric_t)
DIRECT(19, ni, native_nullable_integer_t, int64_t)
#undef DIRECT
uint32_t g_f13_ni_b_(const goat_native_context_v2_t *,
                     uint32_t,
                     const goat_native_value_v2_t *,
                     native_nullable_integer_t,
                     bool,
                     int64_t *);
uint32_t g_f14_ni_i_(const goat_native_context_v2_t *,
                     uint32_t,
                     const goat_native_value_v2_t *,
                     native_nullable_integer_t,
                     int64_t,
                     native_numeric_t *);
uint32_t g_f15_b_i_i_(const goat_native_context_v2_t *,
                      uint32_t,
                      const goat_native_value_v2_t *,
                      bool,
                      int64_t,
                      int64_t,
                      native_numeric_t *);
uint32_t g_f17_i_i_(const goat_native_context_v2_t *,
                    uint32_t,
                    const goat_native_value_v2_t *,
                    int64_t,
                    int64_t,
                    native_numeric_t *);

static unsigned effects, frames, polls;

static uint32_t GOAT_NATIVE_CALL output(void *state, int64_t value) {
    (void)state;
    assert(value == 77);
    ++effects;
    return GOAT_NATIVE_OK;
}

static void GOAT_NATIVE_CALL frame(void *state, uint32_t id) {
    (void)state;
    assert(id == 14);
    ++frames;
}

static uint32_t GOAT_NATIVE_CALL poll(void *state) {
    (void)state;
    ++polls;
    return GOAT_NATIVE_OK;
}

int main(void) {
    const goat_native_services_v2_t services = {
        .struct_size = sizeof(services),
        .println_int = output,
        .report_frame = frame,
        .poll_stop = poll,
    };
    goat_native_context_v2_t context = {&services, NULL};
    int64_t integer;
    double real;
    bool boolean;
    uint32_t character;
    native_string_t string;
    native_numeric_t numeric;

    /* Deliberately poison every inactive payload by leaving it uninitialized.
       Only the presence bit may be inspected by the actual generated bodies. */
    native_nullable_integer_t ni;
    native_nullable_real_t nr;
    native_nullable_bool_t nb;
    native_nullable_char_t nc;
    native_nullable_string_t ns;
    native_nullable_numeric_t nn;
    ni.has_value = nr.has_value = nb.has_value = nc.has_value = ns.has_value = nn.has_value = false;
    assert(g_f2_ni_(&context, 0, NULL, ni, &integer) == GOAT_NATIVE_OK && integer == 0);
    assert(g_f3_nr_(&context, 0, NULL, nr, &real) == GOAT_NATIVE_OK && real == 0.0);
    assert(g_f4_nb_(&context, 0, NULL, nb, &boolean) == GOAT_NATIVE_OK && boolean);
    assert(g_f5_nc_(&context, 0, NULL, nc, &character) == GOAT_NATIVE_OK && character == U'!');
    assert(g_f6_ns_(&context, 0, NULL, ns, &string) == GOAT_NATIVE_OK && string.length == 7
           && !memcmp(string.data, U"missing", 7 * sizeof(gchar_t)));
    assert(g_f7_nn_(&context, 0, NULL, nn, &numeric) == GOAT_NATIVE_OK
           && numeric.kind == NATIVE_NUMERIC_INTEGER && numeric.value.integer == 0);
    assert(g_f11_ni_(&context, 0, NULL, ni, &integer) == GOAT_NATIVE_OK && integer == 0);
    assert(g_f12_ni_(&context, 0, NULL, ni, &integer) == GOAT_NATIVE_OK && integer == 0 && !polls);
    assert(g_f13_ni_b_(&context, 0, NULL, ni, false, &integer) == GOAT_NATIVE_OK && integer == 0);
    assert(g_f19_ni_(&context, 0, NULL, ni, &integer) == GOAT_NATIVE_OK && integer == 0);

    /* Present values keep the real language type, even false, zero and empty. */
    ni = (native_nullable_integer_t){true, 7};
    nr = (native_nullable_real_t){true, 2.5};
    nb = (native_nullable_bool_t){true, false};
    nc = (native_nullable_char_t){true, U'A'};
    ns = (native_nullable_string_t){true, {NULL, 0, NULL}};
    nn = (native_nullable_numeric_t){true, {.kind = NATIVE_NUMERIC_INTEGER, .value.integer = 2}};
    assert(g_f2_ni_(&context, 0, NULL, ni, &integer) == GOAT_NATIVE_OK && integer == 8);
    assert(g_f3_nr_(&context, 0, NULL, nr, &real) == GOAT_NATIVE_OK && real == 3.5);
    assert(g_f4_nb_(&context, 0, NULL, nb, &boolean) == GOAT_NATIVE_OK && !boolean);
    assert(g_f5_nc_(&context, 0, NULL, nc, &character) == GOAT_NATIVE_OK && character == U'A');
    assert(g_f6_ns_(&context, 0, NULL, ns, &string) == GOAT_NATIVE_OK && !string.length);
    ns.value = (native_string_t){U"word", 4, NULL};
    assert(g_f6_ns_(&context, 0, NULL, ns, &string) == GOAT_NATIVE_OK && string.length == 4
           && string.data == ns.value.data && string.owner == ns.value.owner);
    assert(g_f7_nn_(&context, 0, NULL, nn, &numeric) == GOAT_NATIVE_OK
           && numeric.kind == NATIVE_NUMERIC_INTEGER && numeric.value.integer == 3);
    nn.value = (native_numeric_t){.kind = NATIVE_NUMERIC_REAL, .value.real = 2.5};
    assert(g_f7_nn_(&context, 0, NULL, nn, &numeric) == GOAT_NATIVE_OK
           && numeric.kind == NATIVE_NUMERIC_REAL && numeric.value.real == 3.5);

    assert(g_f11_ni_(&context, 0, NULL, ni, &integer) == GOAT_NATIVE_OK && integer == 9);
    assert(g_f12_ni_(&context, 0, NULL, ni, &integer) == GOAT_NATIVE_OK && integer == 8
           && polls == 1);
    assert(g_f13_ni_b_(&context, 0, NULL, ni, true, &integer) == GOAT_NATIVE_OK && integer == -1);
    assert(g_f13_ni_b_(&context, 0, NULL, ni, false, &integer) == GOAT_NATIVE_OK && integer == 8);
    assert(g_f17_i_i_(&context, 0, NULL, 4, 2, &numeric) == GOAT_NATIVE_OK
           && numeric.kind == NATIVE_NUMERIC_INTEGER && numeric.value.integer == 3);
    assert(g_f17_i_i_(&context, 0, NULL, 5, 2, &numeric) == GOAT_NATIVE_OK
           && numeric.kind == NATIVE_NUMERIC_REAL && numeric.value.real == 3.5);
    assert(g_f17_i_i_(&context, 0, NULL, 1, 0, &numeric) == GOAT_NATIVE_OK
           && numeric.kind == NATIVE_NUMERIC_INTEGER && numeric.value.integer == 0);

    assert(g_f18_b_(&context, 0, NULL, true, &numeric) == GOAT_NATIVE_OK
           && numeric.kind == NATIVE_NUMERIC_INTEGER && numeric.value.integer == 3);
    assert(g_f18_b_(&context, 0, NULL, false, &numeric) == GOAT_NATIVE_OK
           && numeric.kind == NATIVE_NUMERIC_REAL && numeric.value.real == 3.5);
    assert(g_f19_ni_(&context, 0, NULL, ni, &integer) == GOAT_NATIVE_OK && integer == 8);

    /* Failed division leaves the output slot untouched and reports a nested
       frame once, with neither duplicate output nor a restarted computation. */
    memset(&numeric, 0xa5, sizeof(numeric));
    unsigned char before[sizeof(numeric)];
    memcpy(before, &numeric, sizeof(numeric));
    assert(g_f14_ni_i_(&context, 0, NULL, ni, 0, &numeric) == GOAT_NATIVE_DIVISION_BY_ZERO);
    assert(!memcmp(before, &numeric, sizeof(numeric)) && effects == 1 && !frames);
    assert(g_f15_b_i_i_(&context, 0, NULL, true, 4, 0, &numeric) == GOAT_NATIVE_DIVISION_BY_ZERO);
    assert(!memcmp(before, &numeric, sizeof(numeric)) && effects == 2 && frames == 1);
    return 0;
}
