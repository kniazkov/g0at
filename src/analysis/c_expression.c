/** @file c_expression.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Storage and virtual dispatch for isolated C expression proofs.
 */
#include "c_expression.h"

#include "c_storage.h"
#include "graph/node.h"
#include "graph/variable.h"
#include "lib/memory/arena.h"
#include "operator.h"

#include <math.h>

c_value_type_t c_expression_type(const c_expression_context_t *context, const node_t *node) {
    for (const c_expression_proof_t *proof = context ? context->head : NULL; proof;
         proof = proof->next) {
        if (proof->node == node)
            return proof->type;
    }
    return C_VALUE_UNKNOWN;
}

const lattice_element_t *c_expression_constant(const c_expression_context_t *context,
                                               const node_t *node) {
    for (const c_expression_proof_t *proof = context ? context->head : NULL; proof;
         proof = proof->next) {
        if (proof->node == node)
            return proof->type != C_VALUE_UNKNOWN && proof->discardable ? proof->constant : NULL;
    }
    return NULL;
}

bool c_constants_equal(const lattice_element_t *left, const lattice_element_t *right) {
    if (!left || !right || left->type != right->type)
        return false;
    if (left->type == LATTICE_INTEGER_CONSTANT)
        return ((const integer_constant_element_t *)left)->value
               == ((const integer_constant_element_t *)right)->value;
    if (left->type == LATTICE_CHAR_CONSTANT)
        return ((const char_constant_element_t *)left)->value
               == ((const char_constant_element_t *)right)->value;
    if (left->type == LATTICE_REAL_CONSTANT) {
        double a = ((const real_constant_element_t *)left)->value;
        double b = ((const real_constant_element_t *)right)->value;
        return a == b && !!signbit(a) == !!signbit(b);
    }
    return left->type == LATTICE_TRUE || left->type == LATTICE_FALSE;
}

/** @brief Only total operations in the numeric C subset may lose their evaluation. */
static bool discardable(const node_t *node, const c_expression_context_t *context) {
    if (node->vtbl->type == NODE_ADDITION
        && (c_expression_type(context, get_node_child(node, 0)) == C_VALUE_STRING
            || c_expression_type(context, get_node_child(node, 0)) == C_VALUE_CHAR))
        return false;
    switch (node->vtbl->type) {
        case NODE_INTEGER:
        case NODE_REAL:
        case NODE_CHARACTER:
        case NODE_TRUE:
        case NODE_FALSE:
        case NODE_NULL:
        case NODE_VARIABLE:
        case NODE_EXPRESSION_PARENTHESIZED:
        case NODE_UNARY_PLUS:
        case NODE_UNARY_MINUS:
        case NODE_ADDITION:
        case NODE_SUBTRACTION:
        case NODE_MULTIPLICATION:
        case NODE_LESS:
        case NODE_LESS_OR_EQUAL:
        case NODE_GREATER:
        case NODE_GREATER_OR_EQUAL:
        case NODE_EQUAL:
        case NODE_NOT_EQUAL:
            break;
        default:
            return false;
    }
    for (size_t i = 0; i < get_node_child_count(node); i++) {
        const node_t *child = get_node_child(node, i);
        const c_expression_proof_t *proof = context->head;
        while (proof && proof->node != child)
            proof = proof->next;
        if (!proof || proof->type == C_VALUE_UNKNOWN || !proof->discardable)
            return false;
    }
    return true;
}

static const node_t *outer_parentheses(const node_t *node) {
    while (node->parent && node->parent->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        node = node->parent;
    return node;
}

static const node_t *ungroup(const node_t *node) {
    while (node->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        node = get_node_child(node, 0);
    return node;
}

bool c_expression_is_null_comparison_operand(const node_t *node) {
    node = outer_parentheses(node);
    const node_t *parent = node->parent;
    if (!parent || (parent->vtbl->type != NODE_EQUAL && parent->vtbl->type != NODE_NOT_EQUAL))
        return false;
    const node_t *left = ungroup(get_node_child(parent, 0));
    const node_t *right = ungroup(get_node_child(parent, 1));
    return (left->vtbl->type == NODE_VARIABLE && right->vtbl->type == NODE_NULL)
           || (right->vtbl->type == NODE_VARIABLE && left->vtbl->type == NODE_NULL);
}

bool c_expression_is_argument(const node_t *node) {
    node = outer_parentheses(node);
    return node->parent && node->parent->vtbl->type == NODE_FUNCTION_CALL
           && get_node_child(node->parent, 0) != node;
}

bool c_expression_is_storage_value(const node_t *node) {
    node = outer_parentheses(node);
    const node_t *parent = node->parent;
    if (!parent)
        return false;
    switch (parent->vtbl->type) {
        case NODE_VARIABLE_DECLARATOR:
        case NODE_CONSTANT_DECLARATOR:
            return get_node_child(parent, 0) == node;
        case NODE_SIMPLE_ASSIGNMENT:
            return get_node_child(parent, 1) == node;
        default:
            return false;
    }
}

/** @brief Physical representation is independent of any current narrowing. */
static c_value_type_t storage_expression_type(const c_expression_context_t *context,
                                              const node_t *node) {
    if (node->vtbl->type == NODE_EXPRESSION_PARENTHESIZED) {
        c_value_type_t child = c_expression_type(context, get_node_child(node, 0));
        return c_is_nullable(child) ? child : C_VALUE_UNKNOWN;
    }
    if (node->vtbl->type == NODE_SIMPLE_ASSIGNMENT)
        node = get_node_child(node, 0);
    if (node->vtbl->type == NODE_VARIABLE)
        return c_storage_type(context->storage, ((const variable_t *)node)->declarator);
    return C_VALUE_UNKNOWN;
}

/** @brief Keep whole wrappers when a destination itself has nullable storage.
 * A scalar consumer instead requires its own pointwise proof on every visit. */
static bool forwards_nullable(const c_expression_context_t *context,
                              const node_t *node,
                              c_value_type_t physical) {
    node = outer_parentheses(node);
    const node_t *parent = node->parent;
    if (!parent)
        return false;
    if (parent->vtbl->type == NODE_RETURN)
        return c_is_nullable(classify_c_result(context->summary->return_type));
    if (parent->vtbl->type == NODE_STATEMENT_EXPRESSION)
        return true;
    const declarator_t *destination = NULL;
    if (parent->vtbl->type == NODE_VARIABLE_DECLARATOR
        || parent->vtbl->type == NODE_CONSTANT_DECLARATOR)
        destination = (const declarator_t *)parent;
    else if (parent->vtbl->type == NODE_SIMPLE_ASSIGNMENT) {
        const node_t *target = get_node_child(parent, 0);
        if (target == node)
            return true;
        if (target->vtbl->type == NODE_VARIABLE)
            destination = ((const variable_t *)target)->declarator;
    }
    return destination
           && c_argument_accepts(c_storage_type(context->storage, destination), physical);
}

void record_c_expression(c_expression_context_t *context,
                         const node_t *node,
                         const lattice_element_t *value) {
    if (!context)
        return;
    c_value_type_t type = C_VALUE_UNKNOWN;
    if (!node_may_dispatch_operator(node, context) && node->vtbl->can_generate_c_code
        && node->vtbl->can_generate_c_code(node, value, context)) {
        /* Only a proven current scalar can be extracted from a lexical wrapper.
           Comparison reads the discriminant, and nullable destinations copy the whole wrapper. */
        const node_t *parent = outer_parentheses(node)->parent;
        bool forwarding = c_expression_is_argument(node) || c_expression_is_storage_value(node)
                          || (parent
                              && (parent->vtbl->type == NODE_RETURN
                                  || parent->vtbl->type == NODE_STATEMENT_EXPRESSION));
        bool simple = node->vtbl->type == NODE_FUNCTION_CALL || node->vtbl->type == NODE_VARIABLE
                      || node->vtbl->type == NODE_EXPRESSION_PARENTHESIZED
                      || node->vtbl->type == NODE_NULL
                      || node->vtbl->type == NODE_SIMPLE_ASSIGNMENT;
        c_value_type_t physical = storage_expression_type(context, node);
        if (node->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
            type = c_expression_type(context, get_node_child(node, 0));
        else if (c_is_nullable(physical)) {
            c_value_type_t current = classify_c_result(value);
            if (node->vtbl->type == NODE_SIMPLE_ASSIGNMENT)
                type = forwarding ? physical : C_VALUE_UNKNOWN;
            else if (c_expression_is_null_comparison_operand(node)
                     || forwards_nullable(context, node, physical))
                type = physical;
            else if (current == C_VALUE_NULL || c_has_payload(current)
                     || current == C_VALUE_NUMERIC)
                type = c_argument_accepts(physical, current) ? current : C_VALUE_UNKNOWN;
            else
                type = forwarding ? physical : C_VALUE_UNKNOWN;
        } else
            type = (forwarding && simple)
                           || (node->vtbl->type == NODE_NULL
                               && c_expression_is_null_comparison_operand(node))
                       ? classify_c_result(value)
                       : classify_c_value_type(value->type);
        if (type == C_VALUE_UNSUPPORTED)
            type = C_VALUE_UNKNOWN;
    }
    /* The generic value fact is independent of its physical storage representation. */
    c_value_type_t value_type = classify_c_result(value);
    bool total = type != C_VALUE_UNKNOWN && discardable(node, context);
    const lattice_element_t *constant =
        total && !c_is_nullable(type) && c_constants_equal(value, value) ? value : NULL;
    for (c_expression_proof_t *proof = context->head; proof; proof = proof->next) {
        if (proof->node == node) {
            if (proof->type != type)
                proof->type = C_VALUE_UNKNOWN;
            if (proof->value_type != value_type)
                proof->value_type = C_VALUE_UNKNOWN;
            proof->scalar_or_null &= c_result_supported(value_type);
            proof->may_dispatch_operator |= lattice_may_dispatch_operator(value);
            proof->discardable &= total;
            if (!c_constants_equal(proof->constant, constant))
                proof->constant = NULL;
            return;
        }
    }
    c_expression_proof_t *proof = alloc_zeroed_from_arena(context->arena, sizeof(*proof));
    proof->node = node;
    proof->type = type;
    proof->value_type = value_type;
    proof->scalar_or_null = c_result_supported(value_type);
    proof->may_dispatch_operator = lattice_may_dispatch_operator(value);
    proof->discardable = total;
    proof->constant = constant;
    if (context->tail)
        context->tail->next = proof;
    else
        context->head = proof;
    context->tail = proof;
}

bool c_numeric_operands(const node_t *node, const c_expression_context_t *context) {
    if (!context)
        return false;
    for (size_t i = 0; i < get_node_child_count(node); i++) {
        c_value_type_t type = c_expression_type(context, get_node_child(node, i));
        if (type != C_VALUE_INT64 && type != C_VALUE_DOUBLE && type != C_VALUE_NUMERIC)
            return false;
    }
    return get_node_child_count(node) != 0;
}

const gchar_t *c_expression_type_name(c_value_type_t type) {
    return type == C_VALUE_INT64              ? U"int64"
           : type == C_VALUE_DOUBLE           ? U"double"
           : type == C_VALUE_NUMERIC          ? U"numeric"
           : type == C_VALUE_BOOL             ? U"bool"
           : type == C_VALUE_CHAR             ? U"char"
           : type == C_VALUE_NULL             ? U"null"
           : type == C_VALUE_STRING           ? U"string"
           : type == C_VALUE_NULLABLE_INT64   ? U"nullable:int64"
           : type == C_VALUE_NULLABLE_DOUBLE  ? U"nullable:double"
           : type == C_VALUE_NULLABLE_NUMERIC ? U"nullable:numeric"
           : type == C_VALUE_NULLABLE_BOOL    ? U"nullable:bool"
           : type == C_VALUE_NULLABLE_CHAR    ? U"nullable:char"
           : type == C_VALUE_NULLABLE_STRING  ? U"nullable:string"
                                              : U"unknown";
}
