/** @file c_contract.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Numeric interface checks, independent of future C body proofs.
 */
#include "c_contract.h"

#include "access.h"
#include "builtins/registry.h"
#include "function_call_graph.h"
#include "graph/expression.h"
#include "graph/variable.h"
#include "lib/strings/string_ext.h"
#include "native_builtin.h"

c_value_type_t classify_c_value_type(lattice_type_t type) {
    if (is_integer_lattice_type(type))
        return C_VALUE_INT64;
    if (is_real_lattice_type(type))
        return C_VALUE_DOUBLE;
    if (type == LATTICE_BOOLEAN || type == LATTICE_TRUE || type == LATTICE_FALSE)
        return C_VALUE_BOOL;
    if (type == LATTICE_CHAR || type == LATTICE_CHAR_CONSTANT)
        return C_VALUE_CHAR;
    if (type == LATTICE_STRING || type == LATTICE_STRING_CONSTANT)
        return C_VALUE_STRING;
    if (type == LATTICE_NUMERIC)
        return C_VALUE_NUMERIC;
    if (type == LATTICE_TOP || type == LATTICE_NOT_NULL || type == LATTICE_BOTTOM
        || type == LATTICE_NULLABLE)
        return C_VALUE_UNKNOWN;
    return C_VALUE_UNSUPPORTED;
}

c_value_type_t c_nullable_payload(c_value_type_t type) {
    switch (type) {
        case C_VALUE_NULLABLE_INT64:
            return C_VALUE_INT64;
        case C_VALUE_NULLABLE_DOUBLE:
            return C_VALUE_DOUBLE;
        case C_VALUE_NULLABLE_NUMERIC:
            return C_VALUE_NUMERIC;
        case C_VALUE_NULLABLE_BOOL:
            return C_VALUE_BOOL;
        case C_VALUE_NULLABLE_CHAR:
            return C_VALUE_CHAR;
        case C_VALUE_NULLABLE_STRING:
            return C_VALUE_STRING;
        default:
            return C_VALUE_UNKNOWN;
    }
}

c_value_type_t classify_c_result(const lattice_element_t *value) {
    if (!value)
        return C_VALUE_UNKNOWN;
    if (value->type != LATTICE_NULLABLE)
        return classify_c_result_type(value->type);
    const nullable_element_t *nullable = (const nullable_element_t *)value;
    switch (classify_c_value_type(nullable->non_null->type)) {
        case C_VALUE_INT64:
            return C_VALUE_NULLABLE_INT64;
        case C_VALUE_DOUBLE:
            return C_VALUE_NULLABLE_DOUBLE;
        case C_VALUE_NUMERIC:
            return C_VALUE_NULLABLE_NUMERIC;
        case C_VALUE_BOOL:
            return C_VALUE_NULLABLE_BOOL;
        case C_VALUE_CHAR:
            return C_VALUE_NULLABLE_CHAR;
        case C_VALUE_STRING:
            return C_VALUE_NULLABLE_STRING;
        default:
            return C_VALUE_UNKNOWN;
    }
}

c_value_type_t classify_c_parameter(const lattice_element_t *value) {
    c_value_type_t type = classify_c_result(value);
    return type == C_VALUE_NULL ? C_VALUE_UNSUPPORTED : type;
}

bool c_result_accepts(c_value_type_t result, c_value_type_t expression) {
    if (!c_result_supported(result))
        return false;
    if (result == expression)
        return true;
    if (result == C_VALUE_NUMERIC)
        return expression == C_VALUE_INT64 || expression == C_VALUE_DOUBLE;
    c_value_type_t payload = c_nullable_payload(result);
    /* A nullable-to-nullable conversion requires exact representation for now. */
    return payload != C_VALUE_UNKNOWN
           && (expression == C_VALUE_NULL || expression == payload
               || (payload == C_VALUE_NUMERIC
                   && (expression == C_VALUE_INT64 || expression == C_VALUE_DOUBLE)));
}

bool c_argument_accepts(c_value_type_t formal, c_value_type_t actual) {
    if (!c_parameter_supported(formal))
        return false;
    return c_result_accepts(formal, actual)
           || (formal == C_VALUE_NULLABLE_NUMERIC
               && (actual == C_VALUE_NULLABLE_INT64 || actual == C_VALUE_NULLABLE_DOUBLE));
}

/** @brief A static function identity needs no captured data slot. */
static bool static_function_capture(const function_capture_t *capture) {
    if (capture->access != FUNCTION_CAPTURE_READ || !capture->declarator
        || capture->declarator == get_builtin_declarator() || capture->declarator->lazy
        || capture->declarator->base.vtbl->type != NODE_CONSTANT_DECLARATOR)
        return false;
    return resolve_immutable_function(get_node_child(&capture->declarator->base, 0)) != NULL;
}

/** An output effect alone proves neither the callee identity nor its argument type.
 * The body pass checks the representation of every reachable call separately. */
static bool output_service(const function_summary_t *summary) {
    if (summary->effects != FUNCTION_EFFECT_OUTPUT)
        return false;
    bool found = false;
    for (const function_effect_call_t *call = summary->effect_calls; call; call = call->next) {
        const builtin_function_t *builtin = resolve_stable_builtin(get_node_child(call->site, 0));
        if (builtin && builtin->effects == BUILTIN_EFFECT_OUTPUT) {
            if (builtin != &builtin_println)
                return false;
            found = true;
        }
    }
    /* A caller can inherit output without capturing println itself. The body
       pass still requires the exact target at every reachable call site. */
    for (const c_call_t *call = summary->effect_targets; call; call = call->next)
        if (call->target && call->target->effects == FUNCTION_EFFECT_OUTPUT)
            return true;
    return found;
}

void check_function_c_contract(function_summary_t *summary) {
    uint32_t blockers = C_BLOCKER_BODY;
    bool unsupported = false;
    if (function_signature_needs_access_checks(summary)) {
        blockers |= C_BLOCKER_ACCESS;
        unsupported = true;
    }
    for (size_t i = 0; i < summary->parameter_count; i++) {
        c_value_type_t type = classify_c_parameter(summary->parameter_types[i]);
        if (type == C_VALUE_UNKNOWN || type == C_VALUE_UNSUPPORTED)
            blockers |= C_BLOCKER_PARAMETERS;
        unsupported |= type == C_VALUE_UNSUPPORTED;
    }
    c_value_type_t result = classify_c_result(summary->return_type);
    if (result == C_VALUE_UNKNOWN || result == C_VALUE_UNSUPPORTED)
        blockers |= C_BLOCKER_RETURN;
    unsupported |= result == C_VALUE_UNSUPPORTED;
    if (!function_summary_is_pure(summary) && !output_service(summary))
        blockers |= C_BLOCKER_EFFECTS;
    for (const function_capture_t *capture = summary->captures; capture; capture = capture->next) {
        if (!static_function_capture(capture) && !capture_native_builtin(summary, capture)) {
            blockers |= C_BLOCKER_CAPTURES;
            unsupported = true;
        }
    }
    /* Default direct facts do not prove absence of captures. */
    if (summary->direct_effects & FUNCTION_EFFECT_UNKNOWN)
        blockers |= C_BLOCKER_ANALYSIS;
    summary->c_blockers = blockers;
    summary->c_support = unsupported ? FUNCTION_C_UNSUPPORTED : FUNCTION_C_UNKNOWN;
}

void analyze_function_c_contracts(node_t *root) {
    if (root->vtbl->type == NODE_FUNCTION_OBJECT) {
        for (function_summary_t *summary = get_function_summaries(root)->head; summary;
             summary = summary->next)
            check_function_c_contract(summary);
    }
    for (size_t i = 0; i < get_node_child_count(root); i++)
        analyze_function_c_contracts(get_node_child(root, i));
}

string_value_t c_blockers_to_string(uint32_t blockers) {
    if (!blockers)
        return STATIC_STRING(U"none");

    static const struct {
        const gchar_t *name;
        uint32_t flag;
    } entries[] = {
        {U"analysis", C_BLOCKER_ANALYSIS},
        {U"parameters", C_BLOCKER_PARAMETERS},
        {U"return", C_BLOCKER_RETURN},
        {U"effects", C_BLOCKER_EFFECTS},
        {U"captures", C_BLOCKER_CAPTURES},
        {U"body", C_BLOCKER_BODY},
        {U"access", C_BLOCKER_ACCESS},
    };

    string_builder_t builder;
    init_string_builder(&builder, 0);
    bool separator = false;
    string_value_t result = EMPTY_STRING_VALUE;
    for (size_t i = 0; i < sizeof(entries) / sizeof(*entries); i++) {
        if (blockers & entries[i].flag) {
            if (separator)
                append_char(&builder, U'|');
            result = append_string(&builder, entries[i].name);
            separator = true;
        }
    }
    return result;
}
