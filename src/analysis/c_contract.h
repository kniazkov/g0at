/** @file c_contract.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Classifies native value representations and records what blocks C code generation.
 */
#pragma once

#include "function_summary.h"

/** @brief Unboxed representation; NULL denotes a status-only result. */
typedef enum {
    C_VALUE_UNKNOWN,
    C_VALUE_UNSUPPORTED,
    C_VALUE_INT64,
    C_VALUE_DOUBLE,
    C_VALUE_BOOL,
    C_VALUE_CHAR,
    C_VALUE_STRING,
    C_VALUE_NULL,
    C_VALUE_NUMERIC, /**< Tagged integer/real inside generated C. */
    C_VALUE_NULLABLE_INT64,
    C_VALUE_NULLABLE_DOUBLE,
    C_VALUE_NULLABLE_NUMERIC,
    C_VALUE_NULLABLE_BOOL,
    C_VALUE_NULLABLE_CHAR,
    C_VALUE_NULLABLE_STRING
} c_value_type_t;

/** @brief Failed or pending checks; BODY remains until an entire body is proven. */
typedef enum {
    C_BLOCKER_ANALYSIS = 1,   /**< Analysis has not established a usable signature. */
    C_BLOCKER_PARAMETERS = 2, /**< A parameter lacks a supported native representation. */
    C_BLOCKER_RETURN = 4,     /**< The return value lacks a supported native representation. */
    C_BLOCKER_EFFECTS = 8,    /**< The function has unsupported effects. */
    C_BLOCKER_CAPTURES = 16,  /**< A captured binding cannot be supplied to native code. */
    C_BLOCKER_BODY = 32,      /**< The whole function body still needs a lowering proof. */
    C_BLOCKER_ACCESS = 64     /**< Requires VM access/receiver/capture semantics. */
} c_blocker_t;

/** @brief Classifies the representation of an interface value, not an expression's semantics. */
c_value_type_t classify_c_value_type(lattice_type_t type);

/** @brief A proven null return needs no storage. Parameters still require a value type. */
static inline c_value_type_t classify_c_result_type(lattice_type_t type) {
    return type == LATTICE_NULL ? C_VALUE_NULL : classify_c_value_type(type);
}

/** @brief Parameter classifier uses the complete scalar domain, excluding pure null. */
c_value_type_t classify_c_parameter(const lattice_element_t *value);

/** @brief Classifies a result using the complete abstract value, including nullable payload. */
c_value_type_t classify_c_result(const lattice_element_t *value);

/** @brief The selected and recorded result domains must agree, including nullable payload. */
static inline bool c_same_result(const lattice_element_t *a, const lattice_element_t *b) {
    return a->type == b->type && classify_c_result(a) == classify_c_result(b);
}

/** @brief Scalar or tagged-numeric type stored inside a nullable wrapper. */
c_value_type_t c_nullable_payload(c_value_type_t type);

/** @brief True only for the six nullable scalar representations. */
static inline bool c_is_nullable(c_value_type_t type) {
    return c_nullable_payload(type) != C_VALUE_UNKNOWN;
}

/** @brief The result can accept this proved expression without discarding its language type. */
bool c_result_accepts(c_value_type_t result, c_value_type_t expression);

/** @brief Typed argument conversions preserve null and the integer/real tag. */
bool c_argument_accepts(c_value_type_t formal, c_value_type_t actual);

/** @brief Only concrete scalar types carry data in typed native calls. */
static inline bool c_has_payload(c_value_type_t type) {
    return type == C_VALUE_BOOL || type == C_VALUE_CHAR || type == C_VALUE_INT64
           || type == C_VALUE_DOUBLE || type == C_VALUE_STRING;
}

/** @brief A parameter has typed storage, including a nullable scalar wrapper. */
static inline bool c_parameter_supported(c_value_type_t type) {
    return c_has_payload(type) || type == C_VALUE_NUMERIC || c_is_nullable(type);
}

/** @brief Null without a wrapper is still supported only as a result. */
static inline bool c_result_supported(c_value_type_t type) {
    return type == C_VALUE_NULL || type == C_VALUE_NUMERIC || c_has_payload(type)
           || c_is_nullable(type);
}

/** @brief Checks one signature's preconditions; never claims body support. */
void check_function_c_contract(function_summary_t *summary);

/** @brief Checks all registered signatures without altering AST flags or value facts. */
void analyze_function_c_contracts(node_t *root);

/** @brief Formats cached failed/pending checks; release with FREE_STRING(). */
string_value_t c_blockers_to_string(uint32_t blockers);
