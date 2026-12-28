/** @file str.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native primitive-to-string conversions using host-owned storage.
 */
#include "goat/native_strings.h"
#include "lib/numbers/number_format.h"

#include <inttypes.h>
#include <stdio.h>

/** @brief Materialize the same code units into the selected ownership representation. */
static uint32_t copy(const goat_native_context_v2_t *context,
                     goat_native_string_view_v2_t view,
                     goat_native_string_buffer_v2_t *raw,
                     native_string_t *owned) {
    return owned ? goat_native_owned_string_copy(context, view, owned)
                 : goat_native_string_copy(context, view, raw);
}

/** @brief Copies bounded ASCII formatting into native wide storage. */
static uint32_t from_ascii(const goat_native_context_v2_t *context,
                           const char *text,
                           goat_native_string_buffer_v2_t *raw,
                           native_string_t *owned) {
    gchar_t wide[64];
    size_t length = 0;
    while (text[length]) {
        wide[length] = (unsigned char)text[length];
        length++;
    }
    return copy(context, (goat_native_string_view_v2_t){wide, length}, raw, owned);
}

static uint32_t str_i64(const goat_native_context_v2_t *context,
                        int64_t value,
                        goat_native_string_buffer_v2_t *raw,
                        native_string_t *owned) {
    char text[32];
    snprintf(text, sizeof(text), "%" PRId64, value);
    return from_ascii(context, text, raw, owned);
}

static uint32_t str_f64(const goat_native_context_v2_t *context,
                        double value,
                        goat_native_string_buffer_v2_t *raw,
                        native_string_t *owned) {
    char text[32];
    double_to_string(value, text, sizeof(text));
    return from_ascii(context, text, raw, owned);
}

uint32_t goat_native_str_i64(const goat_native_context_v2_t *context,
                             int64_t value,
                             goat_native_string_buffer_v2_t *out) {
    return str_i64(context, value, out, NULL);
}

uint32_t goat_native_owned_str_i64(const goat_native_context_v2_t *context,
                                   int64_t value,
                                   native_string_t *out) {
    return str_i64(context, value, NULL, out);
}

uint32_t goat_native_str_f64(const goat_native_context_v2_t *context,
                             double value,
                             goat_native_string_buffer_v2_t *out) {
    return str_f64(context, value, out, NULL);
}

uint32_t goat_native_owned_str_f64(const goat_native_context_v2_t *context,
                                   double value,
                                   native_string_t *out) {
    return str_f64(context, value, NULL, out);
}

uint32_t goat_native_str_bool(const goat_native_context_v2_t *context,
                              bool value,
                              goat_native_string_buffer_v2_t *out) {
    return from_ascii(context, value ? "true" : "false", out, NULL);
}

uint32_t goat_native_owned_str_bool(const goat_native_context_v2_t *context,
                                    bool value,
                                    native_string_t *out) {
    return from_ascii(context, value ? "true" : "false", NULL, out);
}

uint32_t goat_native_str_char(const goat_native_context_v2_t *context,
                              uint32_t value,
                              goat_native_string_buffer_v2_t *out) {
    gchar_t text = value;
    return copy(context, (goat_native_string_view_v2_t){&text, 1}, out, NULL);
}

uint32_t goat_native_owned_str_char(const goat_native_context_v2_t *context,
                                    uint32_t value,
                                    native_string_t *out) {
    gchar_t text = value;
    return copy(context, (goat_native_string_view_v2_t){&text, 1}, NULL, out);
}
