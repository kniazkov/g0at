/** @file callee.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Separate generated-side translation unit using only exported headers.
 */
#include "native_runtime.h"

native_numeric_t number(native_nullable_integer_t integer,
                        native_nullable_real_t real,
                        native_nullable_numeric_t fallback) {
    if (integer.has_value)
        return (native_numeric_t){NATIVE_NUMERIC_INTEGER, {.integer = integer.value}};
    if (real.has_value)
        return (native_numeric_t){NATIVE_NUMERIC_REAL, {.real = real.value}};
    if (fallback.has_value)
        return fallback.value;
    return (native_numeric_t){NATIVE_NUMERIC_INTEGER, {.integer = 0}};
}

int character(native_nullable_bool_t enabled, native_nullable_char_t value) {
    return enabled.has_value && enabled.value && value.has_value ? (int)value.value : -1;
}

native_nullable_string_t string_identity(native_nullable_string_t value) {
    /* Do not inspect or copy the inactive descriptor. */
    return value.has_value ? value : (native_nullable_string_t){0};
}
