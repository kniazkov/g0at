/** @file native_types.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Common by-value representations for the host and generated native C.
 */
#pragma once
#include "unicode.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Selects the active arm of a native number. */
typedef enum native_numeric_kind_t {
    NATIVE_NUMERIC_INTEGER,
    NATIVE_NUMERIC_REAL,
} native_numeric_kind_t;

/** @brief A number carries its language type even for an exactly integral real. */
typedef struct native_numeric_t {
    native_numeric_kind_t kind;

    union {
        int64_t integer;
        double real;
    } value;
} native_numeric_t;

struct goat_native_context_v2_t;

/** @brief Destroys the resources owned by a payload, not the containing block. */
typedef void (*native_shared_destroy_t)(const struct goat_native_context_v2_t *, void *);

/** @brief Original allocation header; confined to one native context and thread.
 * The old forward-declared struct tag is retained for source compatibility.
 */
typedef struct native_shared_block_t {
    size_t references;               /**< Live owning references, non-atomic. */
    size_t size;                     /**< Original payload bytes, excluding all header padding. */
    native_shared_destroy_t destroy; /**< Optional nested-resource destructor. */
} native_shared_t;

/** @brief Copyable string descriptor; copying it does not retain the backing block.
 * An absent owner denotes borrowed storage. A present empty string may have NULL data.
 */
typedef struct native_string_t {
    const gchar_t *data;
    size_t length;
    native_shared_t *owner;
} native_string_t;

/** @brief When has_value is false, value is inactive and must not be read. */
typedef struct native_nullable_integer_t {
    bool has_value;
    int64_t value;
} native_nullable_integer_t;

typedef struct native_nullable_real_t {
    bool has_value;
    double value;
} native_nullable_real_t;

typedef struct native_nullable_numeric_t {
    bool has_value;
    native_numeric_t value;
} native_nullable_numeric_t;

typedef struct native_nullable_bool_t {
    bool has_value;
    bool value;
} native_nullable_bool_t;

typedef struct native_nullable_char_t {
    bool has_value;
    gchar_t value;
} native_nullable_char_t;

typedef struct native_nullable_string_t {
    bool has_value;
    native_string_t value;
} native_nullable_string_t;
