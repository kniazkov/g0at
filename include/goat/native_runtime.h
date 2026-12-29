/** @file native_runtime.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Header-only support library for generated Goat numeric modules.
 * Distributed under the MIT license; see LICENSE.txt.
 */
#pragma once
#ifndef GOAT_NATIVE_RUNTIME_V1_H
#    define GOAT_NATIVE_RUNTIME_V1_H
#    include "native_abi.h"
#    include "native_shared.h"
#    include "native_strings.h"
#    include "unicode.h"

#    include <float.h>
#    include <math.h>
#    include <stdbool.h>
_Static_assert(sizeof(double) == 8 && FLT_RADIX == 2 && DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024,
               "binary64 required");
#    ifdef __FAST_MATH__
#        error Goat C arithmetic requires strict floating-point semantics
#    endif

#    ifndef GOAT_C_NUMERIC_HELPERS
#        define GOAT_C_NUMERIC_HELPERS
/** @brief Selects overflow intrinsics when supported; tests may force the portable path. */
#        if !defined(GOAT_FORCE_PORTABLE_INTEGER_MATH)
#            if defined(__has_builtin)
#                if __has_builtin(__builtin_add_overflow) && __has_builtin(__builtin_sub_overflow) \
                    && __has_builtin(__builtin_mul_overflow)
#                    define GOAT_INTEGER_OVERFLOW_BUILTINS 1
#                endif
#            elif defined(__GNUC__) && __GNUC__ >= 5
#                define GOAT_INTEGER_OVERFLOW_BUILTINS 1
#            endif
#        endif

#    endif

#    ifndef GOAT_C_I64_ADD
#        define GOAT_C_I64_ADD

static inline int64_t g_i64_add(int64_t a, int64_t b) {
#        ifdef GOAT_INTEGER_OVERFLOW_BUILTINS
    int64_t result;
    if (__builtin_add_overflow(a, b, &result))
        return a >= 0 ? INT64_MAX : INT64_MIN;
    return result;
#        else
    if (b > 0 && a > INT64_MAX - b)
        return INT64_MAX;
    if (b < 0 && a < INT64_MIN - b)
        return INT64_MIN;
    return a + b;
#        endif
}
#    endif

#    ifndef GOAT_C_I64_SUB
#        define GOAT_C_I64_SUB

static inline int64_t g_i64_sub(int64_t a, int64_t b) {
#        ifdef GOAT_INTEGER_OVERFLOW_BUILTINS
    int64_t result;
    if (__builtin_sub_overflow(a, b, &result))
        return a >= 0 ? INT64_MAX : INT64_MIN;
    return result;
#        else
    if (b < 0 && a > INT64_MAX + b)
        return INT64_MAX;
    if (b > 0 && a < INT64_MIN + b)
        return INT64_MIN;
    return a - b;
#        endif
}
#    endif

#    ifndef GOAT_C_I64_MUL
#        define GOAT_C_I64_MUL

static inline int64_t g_i64_mul(int64_t a, int64_t b) {
#        ifdef GOAT_INTEGER_OVERFLOW_BUILTINS
    int64_t result;
    if (__builtin_mul_overflow(a, b, &result))
        return (a < 0) == (b < 0) ? INT64_MAX : INT64_MIN;
    return result;
#        else
    uint64_t x = a < 0 ? UINT64_C(0) - (uint64_t)a : (uint64_t)a;
    uint64_t y = b < 0 ? UINT64_C(0) - (uint64_t)b : (uint64_t)b;
    int negative = (a < 0) != (b < 0);
    uint64_t limit = negative ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
    if (y != 0 && x > limit / y)
        return negative ? INT64_MIN : INT64_MAX;
    uint64_t product = x * y;
    if (negative && product == (uint64_t)INT64_MAX + 1)
        return INT64_MIN;
    return negative ? -(int64_t)product : (int64_t)product;
#        endif
}
#    endif

#    ifndef GOAT_C_I64_NEG
#        define GOAT_C_I64_NEG

static inline int64_t g_i64_neg(int64_t value) {
    return value == INT64_MIN ? INT64_MAX : -value;
}
#    endif

#    ifndef GOAT_C_COMPARISON_HELPERS
#        define GOAT_C_COMPARISON_HELPERS

static inline unsigned g_compare_i64_double(int64_t integer, double real) {
    if (isnan(real))
        return 8;
    if (real >= 0x1p63)
        return 1;
    if (real < -0x1p63)
        return 4;
    int64_t truncated = (int64_t)real;
    if (integer < truncated)
        return 1;
    if (integer > truncated)
        return 4;
    double whole;
    double fraction = modf(real, &whole);
    return fraction > 0 ? 1 : fraction < 0 ? 4 : 2;
}
#    endif

#    if !defined(__GNUC__) && !defined(__clang__)
#        error Bounded Goat functions require GCC or Clang noinline support
#    endif
typedef struct {
    unsigned depth;
    uintptr_t origin;
} g_native_guard_t;

static _Thread_local g_native_guard_t *g_guard;

static inline uint32_t g_guard_enter(void) {
    if (!g_guard)
        return GOAT_NATIVE_OK;
    char position;
    uintptr_t here = (uintptr_t)&position;
    uintptr_t distance = here > g_guard->origin ? here - g_guard->origin : g_guard->origin - here;
    if (g_guard->depth >= 32 || distance >= 65536)
        return GOAT_NATIVE_RESOURCE_LIMIT;
    g_guard->depth++;
    return GOAT_NATIVE_OK;
}

static inline void g_guard_leave(void) {
    if (g_guard)
        g_guard->depth--;
}

/** @brief Wrap a concrete integer without widening it through binary64. */
static inline native_numeric_t g_numeric_integer(int64_t value) {
    return (native_numeric_t){NATIVE_NUMERIC_INTEGER, {.integer = value}};
}

/** @brief Round real results at the same precision boundary as the scalar C emitter. */
static inline native_numeric_t g_numeric_real(double value) {
    volatile double rounded = value;
    return (native_numeric_t){NATIVE_NUMERIC_REAL, {.real = rounded}};
}

/** @brief Convert only the active member for an operation that requires a real. */
static inline double g_numeric_as_real(native_numeric_t value) {
    if (value.kind == NATIVE_NUMERIC_REAL)
        return value.value.real;
    /* Force the integer conversion to binary64 before mixed arithmetic on x87. */
    volatile double converted = (double)value.value.integer;
    return converted;
}

static inline native_numeric_t g_numeric_add(native_numeric_t a, native_numeric_t b) {
    if (a.kind == NATIVE_NUMERIC_INTEGER && b.kind == NATIVE_NUMERIC_INTEGER)
        return g_numeric_integer(g_i64_add(a.value.integer, b.value.integer));
    return g_numeric_real(g_numeric_as_real(a) + g_numeric_as_real(b));
}

static inline native_numeric_t g_numeric_sub(native_numeric_t a, native_numeric_t b) {
    if (a.kind == NATIVE_NUMERIC_INTEGER && b.kind == NATIVE_NUMERIC_INTEGER)
        return g_numeric_integer(g_i64_sub(a.value.integer, b.value.integer));
    return g_numeric_real(g_numeric_as_real(a) - g_numeric_as_real(b));
}

static inline native_numeric_t g_numeric_mul(native_numeric_t a, native_numeric_t b) {
    if (a.kind == NATIVE_NUMERIC_INTEGER && b.kind == NATIVE_NUMERIC_INTEGER)
        return g_numeric_integer(g_i64_mul(a.value.integer, b.value.integer));
    return g_numeric_real(g_numeric_as_real(a) * g_numeric_as_real(b));
}

/** @brief Divide with the Goat result kind and publish nothing upon a zero-divisor exception. */
static inline uint32_t
g_numeric_div(native_numeric_t a, native_numeric_t b, native_numeric_t *result) {
    if (b.kind == NATIVE_NUMERIC_INTEGER ? b.value.integer == 0 : b.value.real == 0.0)
        return GOAT_NATIVE_DIVISION_BY_ZERO;
    if (a.kind == NATIVE_NUMERIC_INTEGER && b.kind == NATIVE_NUMERIC_INTEGER) {
        int64_t dividend = a.value.integer;
        int64_t divisor = b.value.integer;
        /* In C both remainder and quotient would overflow for this exact pair. */
        if (dividend == INT64_MIN && divisor == -1) {
            *result = g_numeric_integer(INT64_MAX);
            return GOAT_NATIVE_OK;
        }
        if (dividend % divisor == 0) {
            *result = g_numeric_integer(dividend / divisor);
            return GOAT_NATIVE_OK;
        }
    }
    /* Force binary64 operand conversions before division, even on x87. */
    volatile double left = g_numeric_as_real(a);
    volatile double right = g_numeric_as_real(b);
    *result = g_numeric_real(left / right);
    return GOAT_NATIVE_OK;
}

static inline native_numeric_t g_numeric_neg(native_numeric_t value) {
    return value.kind == NATIVE_NUMERIC_INTEGER ? g_numeric_integer(g_i64_neg(value.value.integer))
                                                : g_numeric_real(-value.value.real);
}

/** @brief Test native numeric truth without converting the integer payload. */
static inline bool g_numeric_truth(native_numeric_t value) {
    return value.kind == NATIVE_NUMERIC_INTEGER ? value.value.integer != 0
                                                : value.value.real != 0.0;
}

/** @brief External ABI views borrow data for the outer invocation, never fabricate an owner. */
static inline native_string_t g_string_borrow(goat_native_string_view_v2_t view) {
    return (native_string_t){.data = view.data, .length = view.length, .owner = NULL};
}

/** @brief Borrow code units without altering the internal descriptor or its owner. */
static inline goat_native_string_view_v2_t g_string_view(native_string_t value) {
    return (goat_native_string_view_v2_t){.data = value.data, .length = value.length};
}

/** @brief Preserve the existing owner when entering a present nullable slot. */
static inline native_nullable_string_t g_nullable_owned_string(native_string_t value) {
    return (native_nullable_string_t){.has_value = true, .value = value};
}

/** @brief A nullable string is a borrowed view, including the present empty string. */
static inline native_nullable_string_t g_nullable_string(goat_native_string_view_v2_t view) {
    return g_nullable_owned_string(g_string_borrow(view));
}

/**
 * @brief Acquire a generated string for return beyond the callee's borrowed scope.
 *
 * All ownerless nonempty generated values are either static literals or views of
 * the outer host arguments, which remain live until the host consumes the result.
 * This is an outer-invocation lifetime proof, not a claim of static storage.
 * Arbitrary foreign ownerless storage still needs goat_native_string_acquire.
 */
static inline uint32_t g_string_acquire_outer(const goat_native_context_v2_t *context,
                                              native_string_t value,
                                              native_string_t *out) {
    if (!out || value.length > GOAT_NATIVE_STRING_MAX || (value.length && !value.data))
        return GOAT_NATIVE_BAD_REQUEST;
    if (value.owner)
        return goat_native_string_acquire(context, &value, false, out);
    *out = value;
    return GOAT_NATIVE_OK;
}

/** @brief Move one owning generated temporary, or its proved outer-lifetime borrow. */
static inline uint32_t g_string_move_outer(native_string_t *source, native_string_t *out) {
    if (!source || !out || source == out || source->length > GOAT_NATIVE_STRING_MAX
        || (source->length && !source->data))
        return GOAT_NATIVE_BAD_REQUEST;
    if (source->owner)
        return goat_native_string_move(source, false, out);
    *out = *source;
    *source = (native_string_t){0};
    return GOAT_NATIVE_OK;
}

/** @brief Acquire a concrete string into a present nullable destination. */
static inline uint32_t g_nullable_string_acquire_from_outer(const goat_native_context_v2_t *context,
                                                            native_string_t value,
                                                            native_nullable_string_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    native_nullable_string_t result = {.has_value = true};
    uint32_t status = g_string_acquire_outer(context, value, &result.value);
    if (status == GOAT_NATIVE_OK)
        *out = result;
    return status;
}

/** @brief Move a concrete owning string into a present nullable destination. */
static inline uint32_t g_nullable_string_move_from_outer(native_string_t *source,
                                                         native_nullable_string_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    native_nullable_string_t result = {.has_value = true};
    uint32_t status = g_string_move_outer(source, &result.value);
    if (status == GOAT_NATIVE_OK)
        *out = result;
    return status;
}

/** @brief Acquire only the active arm; the inactive payload is never read. */
static inline uint32_t g_nullable_string_acquire_outer(const goat_native_context_v2_t *context,
                                                       const native_nullable_string_t *value,
                                                       native_nullable_string_t *out) {
    if (!value || !out || value == out)
        return GOAT_NATIVE_BAD_REQUEST;
    if (!value->has_value) {
        *out = (native_nullable_string_t){0};
        return GOAT_NATIVE_OK;
    }
    return g_nullable_string_acquire_from_outer(context, value->value, out);
}

/** @brief Move an owning nullable result and reset its original slot to null. */
static inline uint32_t g_nullable_string_move_outer(native_nullable_string_t *source,
                                                    native_nullable_string_t *out) {
    if (!source || !out || source == out)
        return GOAT_NATIVE_BAD_REQUEST;
    if (!source->has_value) {
        *out = (native_nullable_string_t){0};
        *source = (native_nullable_string_t){0};
        return GOAT_NATIVE_OK;
    }
    uint32_t status = g_nullable_string_move_from_outer(&source->value, out);
    if (status == GOAT_NATIVE_OK)
        *source = (native_nullable_string_t){0};
    return status;
}

/** @brief Cleanup failure is terminal; preserve an existing terminal language error. */
static inline uint32_t g_cleanup_status(uint32_t status, uint32_t cleanup) {
    if (cleanup == GOAT_NATIVE_OK)
        return status;
    return status == GOAT_NATIVE_OK || status == GOAT_NATIVE_RESOURCE_LIMIT
               ? GOAT_NATIVE_BAD_REQUEST
               : status;
}

/** @brief Commit a staged reference, retiring exactly the previous owned cell. */
static inline uint32_t g_string_commit_replacement(const goat_native_context_v2_t *context,
                                                   native_string_t replacement,
                                                   native_string_t *target) {
    uint32_t status = goat_native_string_drop(context, target);
    if (status == GOAT_NATIVE_OK)
        *target = replacement;
    else
        (void)goat_native_string_drop(context, &replacement);
    return status;
}

/** @brief Commit the active nullable arm without inspecting an absent payload. */
static inline uint32_t g_nullable_string_commit_replacement(const goat_native_context_v2_t *context,
                                                            native_nullable_string_t replacement,
                                                            native_nullable_string_t *target) {
    uint32_t status = goat_native_nullable_string_drop(context, target);
    if (status == GOAT_NATIVE_OK)
        *target = replacement;
    else
        (void)goat_native_nullable_string_drop(context, &replacement);
    return status;
}

/** @brief Retain/copy first, so replacing an alias never drops its last reference. */
static inline uint32_t g_string_replace_outer(const goat_native_context_v2_t *context,
                                              native_string_t source,
                                              native_string_t *target) {
    native_string_t replacement = {0};
    uint32_t status = g_string_acquire_outer(context, source, &replacement);
    if (status != GOAT_NATIVE_OK)
        return status;
    return g_string_commit_replacement(context, replacement, target);
}

/** @brief The absent arm is never inspected when assigning or replacing a nullable. */
static inline uint32_t g_nullable_string_replace_outer(const goat_native_context_v2_t *context,
                                                       native_nullable_string_t source,
                                                       native_nullable_string_t *target) {
    native_nullable_string_t replacement = {0};
    uint32_t status = g_nullable_string_acquire_outer(context, &source, &replacement);
    if (status != GOAT_NATIVE_OK)
        return status;
    return g_nullable_string_commit_replacement(context, replacement, target);
}

/** @brief Acquire before retiring a reused concrete slot. */
static inline uint32_t g_string_acquire_replace_outer(const goat_native_context_v2_t *context,
                                                      native_string_t value,
                                                      native_string_t *target) {
    return g_string_replace_outer(context, value, target);
}

/** @brief Stage the moved reference before dropping the previous slot. */
static inline uint32_t g_string_move_replace_outer(const goat_native_context_v2_t *context,
                                                   native_string_t *source,
                                                   native_string_t *target) {
    if (!target || source == target)
        return GOAT_NATIVE_BAD_REQUEST;
    native_string_t replacement = {0};
    uint32_t status = g_string_move_outer(source, &replacement);
    if (status != GOAT_NATIVE_OK)
        return status;
    status = goat_native_string_drop(context, target);
    if (status == GOAT_NATIVE_OK)
        *target = replacement;
    else
        *source = replacement; /* Restore the original owner on a failed retirement. */
    return status;
}

/** @brief Stage a concrete borrowed value for a reused nullable slot. */
static inline uint32_t
g_nullable_string_acquire_replace_from_outer(const goat_native_context_v2_t *context,
                                             native_string_t value,
                                             native_nullable_string_t *target) {
    native_nullable_string_t replacement = {0};
    uint32_t status = g_nullable_string_acquire_from_outer(context, value, &replacement);
    return status == GOAT_NATIVE_OK
               ? g_nullable_string_commit_replacement(context, replacement, target)
               : status;
}

/** @brief Move a concrete owner into a reused nullable slot. */
static inline uint32_t
g_nullable_string_move_replace_from_outer(const goat_native_context_v2_t *context,
                                          native_string_t *source,
                                          native_nullable_string_t *target) {
    if (!target || source == &target->value)
        return GOAT_NATIVE_BAD_REQUEST;
    native_nullable_string_t replacement = {0};
    uint32_t status = g_nullable_string_move_from_outer(source, &replacement);
    if (status != GOAT_NATIVE_OK)
        return status;
    status = goat_native_nullable_string_drop(context, target);
    if (status == GOAT_NATIVE_OK)
        *target = replacement;
    else
        *source = replacement.value;
    return status;
}

/** @brief Acquire only the active arm before retiring a reused nullable. */
static inline uint32_t
g_nullable_string_acquire_replace_outer(const goat_native_context_v2_t *context,
                                        const native_nullable_string_t *source,
                                        native_nullable_string_t *target) {
    native_nullable_string_t replacement = {0};
    uint32_t status = g_nullable_string_acquire_outer(context, source, &replacement);
    return status == GOAT_NATIVE_OK
               ? g_nullable_string_commit_replacement(context, replacement, target)
               : status;
}

/** @brief Move the active arm and reset its previous owner before committing. */
static inline uint32_t g_nullable_string_move_replace_outer(const goat_native_context_v2_t *context,
                                                            native_nullable_string_t *source,
                                                            native_nullable_string_t *target) {
    if (!target || source == target)
        return GOAT_NATIVE_BAD_REQUEST;
    native_nullable_string_t replacement = {0};
    uint32_t status = g_nullable_string_move_outer(source, &replacement);
    if (status != GOAT_NATIVE_OK)
        return status;
    status = goat_native_nullable_string_drop(context, target);
    if (status == GOAT_NATIVE_OK)
        *target = replacement;
    else
        *source = replacement;
    return status;
}

/** @brief Carry the concrete kind in the existing ABI value slot. */
static inline goat_native_value_v2_t g_numeric_box(native_numeric_t value) {
    if (value.kind == NATIVE_NUMERIC_INTEGER)
        return (goat_native_value_v2_t){.type = GOAT_NATIVE_I64,
                                        .value.integer = value.value.integer};
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_F64, .value.real = value.value.real};
}

/** @brief Box/unbox a validated concrete slot without reading the absent payload. */
static inline native_nullable_integer_t g_nullable_integer_unbox(goat_native_value_v2_t slot) {
    if (slot.type == GOAT_NATIVE_NULL)
        return (native_nullable_integer_t){.has_value = false};
    return (native_nullable_integer_t){.has_value = true, .value = slot.value.integer};
}

static inline goat_native_value_v2_t g_nullable_integer_box(native_nullable_integer_t value) {
    if (!value.has_value)
        return (goat_native_value_v2_t){.type = GOAT_NATIVE_NULL};
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_I64, .value.integer = value.value};
}

static inline native_nullable_real_t g_nullable_real_unbox(goat_native_value_v2_t slot) {
    if (slot.type == GOAT_NATIVE_NULL)
        return (native_nullable_real_t){.has_value = false};
    return (native_nullable_real_t){.has_value = true, .value = slot.value.real};
}

static inline goat_native_value_v2_t g_nullable_real_box(native_nullable_real_t value) {
    if (!value.has_value)
        return (goat_native_value_v2_t){.type = GOAT_NATIVE_NULL};
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_F64, .value.real = value.value};
}

static inline native_nullable_bool_t g_nullable_bool_unbox(goat_native_value_v2_t slot) {
    if (slot.type == GOAT_NATIVE_NULL)
        return (native_nullable_bool_t){.has_value = false};
    return (native_nullable_bool_t){.has_value = true, .value = slot.value.boolean};
}

static inline goat_native_value_v2_t g_nullable_bool_box(native_nullable_bool_t value) {
    if (!value.has_value)
        return (goat_native_value_v2_t){.type = GOAT_NATIVE_NULL};
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_BOOL, .value.boolean = value.value};
}

static inline native_nullable_char_t g_nullable_char_unbox(goat_native_value_v2_t slot) {
    if (slot.type == GOAT_NATIVE_NULL)
        return (native_nullable_char_t){.has_value = false};
    return (native_nullable_char_t){.has_value = true, .value = slot.value.character};
}

static inline goat_native_value_v2_t g_nullable_char_box(native_nullable_char_t value) {
    if (!value.has_value)
        return (goat_native_value_v2_t){.type = GOAT_NATIVE_NULL};
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_CHAR, .value.character = value.value};
}

static inline native_nullable_numeric_t g_nullable_numeric_unbox(goat_native_value_v2_t slot) {
    if (slot.type == GOAT_NATIVE_NULL)
        return (native_nullable_numeric_t){.has_value = false};
    return (native_nullable_numeric_t){.has_value = true,
                                       .value = slot.type == GOAT_NATIVE_I64
                                                    ? g_numeric_integer(slot.value.integer)
                                                    : g_numeric_real(slot.value.real)};
}

static inline goat_native_value_v2_t g_nullable_numeric_box(native_nullable_numeric_t value) {
    if (!value.has_value)
        return (goat_native_value_v2_t){.type = GOAT_NATIVE_NULL};
    return g_numeric_box(value.value);
}

static inline native_nullable_numeric_t
g_nullable_numeric_from_integer(native_nullable_integer_t value) {
    if (!value.has_value)
        return (native_nullable_numeric_t){.has_value = false};
    return (native_nullable_numeric_t){.has_value = true, .value = g_numeric_integer(value.value)};
}

static inline native_nullable_numeric_t g_nullable_numeric_from_real(native_nullable_real_t value) {
    if (!value.has_value)
        return (native_nullable_numeric_t){.has_value = false};
    return (native_nullable_numeric_t){.has_value = true, .value = g_numeric_real(value.value)};
}

static inline native_nullable_string_t g_nullable_string_unbox(goat_native_value_v2_t slot) {
    if (slot.type == GOAT_NATIVE_NULL)
        return (native_nullable_string_t){.has_value = false};
    return g_nullable_string(*slot.value.string);
}

/** @brief The caller supplies storage for a present view; no pointer is required for null. */
static inline goat_native_value_v2_t g_nullable_string_box(native_nullable_string_t value,
                                                           goat_native_string_view_v2_t *view) {
    if (!value.has_value)
        return (goat_native_value_v2_t){.type = GOAT_NATIVE_NULL};
    *view = (goat_native_string_view_v2_t){.data = value.value.data, .length = value.value.length};
    return (goat_native_value_v2_t){.type = GOAT_NATIVE_STRING, .value.string = view};
}
#endif
