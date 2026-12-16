/** @file native_builtin.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Conservative identity proofs for native built-in calls.
 */
#pragma once
#include "function_summary.h"
#include "model/builtin_function.h"

/** @brief Proves binding identity independently of C code generation support. */
const builtin_function_t *resolve_stable_builtin(const node_t *expression);
/** @brief Checks a read-only capture without granting native admission. */
const builtin_function_t *capture_stable_builtin(const function_summary_t *summary,
                                                 const function_capture_t *capture);

/** @brief Resolves a natively-lowered built-in through immutable aliases, or returns NULL. */
const builtin_function_t *resolve_native_builtin(const node_t *expression);
/** @brief Tests a read-only capture against the same whole-program binding proof. */
const builtin_function_t *capture_native_builtin(const function_summary_t *summary,
                                                 const function_capture_t *capture);

/** @brief One native ABI slot. Only language services have a built-in identity.
 * Metadata never grants admission without a separate stable binding proof. */
typedef struct {
    const builtin_function_t *builtin;
    const char *field;
    const char *result;
    const char *parameters;
    const gchar_t *bridge;
    builtin_effect_t effects;
    bool may_throw;
    bool required;
} native_service_info_t;

/** @brief Immutable ABI order shared with C generation. */
const native_service_info_t *native_service_registry(size_t *count);
