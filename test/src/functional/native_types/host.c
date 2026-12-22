/** @file host.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Call the generated-side translation unit using installed host declarations.
 */
#include "goat/native_abi.h"

#include <assert.h>

native_numeric_t
    number(native_nullable_integer_t, native_nullable_real_t, native_nullable_numeric_t);
int character(native_nullable_bool_t, native_nullable_char_t);
native_nullable_string_t string_identity(native_nullable_string_t);

int main(void) {
    native_nullable_integer_t integer = {true, INT64_MIN};
    native_nullable_real_t real = {true, 3.0};
    native_nullable_numeric_t fallback = {true, {NATIVE_NUMERIC_INTEGER, {.integer = 7}}};
    native_numeric_t value = number(integer, real, fallback);
    assert(value.kind == NATIVE_NUMERIC_INTEGER && value.value.integer == INT64_MIN);
    integer.has_value = false;
    value = number(integer, real, fallback);
    assert(value.kind == NATIVE_NUMERIC_REAL && value.value.real == 3.0);
    real.has_value = false;
    value = number(integer, real, fallback);
    assert(value.kind == NATIVE_NUMERIC_INTEGER && value.value.integer == 7);
    assert(
        character((native_nullable_bool_t){true, true}, (native_nullable_char_t){true, U'\u03bb'})
        == 0x3bb);
    assert(
        character((native_nullable_bool_t){false, true}, (native_nullable_char_t){true, U'\u03bb'})
        == -1);
    native_nullable_string_t empty = string_identity((native_nullable_string_t){true, {0}});
    native_nullable_string_t absent = string_identity((native_nullable_string_t){0});
    assert(empty.has_value && empty.value.length == 0 && !empty.value.data);
    assert(!absent.has_value);
    return 0;
}
