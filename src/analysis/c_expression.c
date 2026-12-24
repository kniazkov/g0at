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

/** @brief A directly forwarded read or assignment has the physical wrapper type.
 * Keep its pointwise scalar/null value fact separate, never extract it here. */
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

void record_c_expression(c_expression_context_t *context,
                         const node_t *node,
                         const lattice_element_t *value) {
    if (!context)
        return;
    c_value_type_t type = C_VALUE_UNKNOWN;
    if (!node_may_dispatch_operator(node, context) && node->vtbl->can_generate_c_code
        && node->vtbl->can_generate_c_code(node, value, context)) {
        /* Physical nullable storage may be passed, returned or assigned whole.
           Truth, arithmetic and narrowing remain outside this proof. */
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
        if (c_is_nullable(physical))
            type = forwarding ? physical : C_VALUE_UNKNOWN;
        else
            type = forwarding && simple ? classify_c_result(value)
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
