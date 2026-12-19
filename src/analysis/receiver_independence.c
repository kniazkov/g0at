/** @file receiver_independence.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Check closed scalar returns using resolved formal identities.
 */
#include "receiver_independence.h"

#include "graph/expression.h"
#include "graph/replacement.h"
#include "graph/variable.h"
#include "lib/strings/string_ext.h"

static lattice_type_t scalar_kind(const lattice_element_t *type) {
    if (!type)
        return LATTICE_TOP;
    switch (type->type) {
        case LATTICE_INTEGER_CONSTANT:
            return LATTICE_INTEGER;
        case LATTICE_REAL_CONSTANT:
            return LATTICE_REAL;
        case LATTICE_CHAR_CONSTANT:
            return LATTICE_CHAR;
        case LATTICE_INTEGER:
        case LATTICE_REAL:
        case LATTICE_CHAR:
            return type->type;
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_BOOLEAN:
            return LATTICE_BOOLEAN;
        default:
            return LATTICE_TOP;
    }
}

static lattice_type_t expression_kind(const node_t *node,
                                      const node_t *formals,
                                      const lattice_element_t *const *types,
                                      size_t depth) {
    node = replacement_original(node);
    if (!node || depth == 64)
        return LATTICE_TOP;
    switch (node->vtbl->type) {
        case NODE_INTEGER:
            return LATTICE_INTEGER;
        case NODE_REAL:
            return LATTICE_REAL;
        case NODE_CHARACTER:
            return LATTICE_CHAR;
        case NODE_TRUE:
        case NODE_FALSE:
            return LATTICE_BOOLEAN;
        case NODE_VARIABLE: {
            const variable_t *read = (const variable_t *)node;
            if (read->dynamic_lookup || !read->declarator
                || (read->name.length == 4 && !MEMCMP(read->name.data, U"this", 4))
                || (read->name.length == 9 && !MEMCMP(read->name.data, U"arguments", 9)))
                return LATTICE_TOP;
            /* A receiver can have a same-spelled field. Only a read resolved
               to this function's actual formal is independent of that field. */
            for (size_t i = 0; i < get_node_child_count(formals); ++i)
                if (get_node_child(formals, i) == &read->declarator->base)
                    return scalar_kind(types[i]);
            return LATTICE_TOP;
        }
        case NODE_EXPRESSION_PARENTHESIZED:
            return expression_kind(get_node_child(node, 0), formals, types, depth + 1);
        case NODE_UNARY_PLUS:
        case NODE_UNARY_MINUS:
            return expression_kind(get_node_child(node, 0), formals, types, depth + 1)
                           == LATTICE_INTEGER
                       ? LATTICE_INTEGER
                       : LATTICE_TOP;
        case NODE_ADDITION:
        case NODE_SUBTRACTION:
        case NODE_MULTIPLICATION:
            /* Only exact integer operands take the built-in arithmetic path. */
            return expression_kind(get_node_child(node, 0), formals, types, depth + 1)
                               == LATTICE_INTEGER
                           && expression_kind(get_node_child(node, 1), formals, types, depth + 1)
                                  == LATTICE_INTEGER
                       ? LATTICE_INTEGER
                       : LATTICE_TOP;
        default:
            return LATTICE_TOP;
    }
}

bool source_receiver_independent(const node_t *function,
                                 const lattice_element_t *const *types,
                                 size_t count) {
    if (!function || function->vtbl->type != NODE_FUNCTION_OBJECT || (count && !types))
        return false;
    const node_t *formals = get_node_child(function, 0);
    const node_t *body = get_node_child(function, 1);
    if (get_node_child_count(formals) != count || get_node_child_count(body) != 1)
        return false;
    for (size_t i = 0; i < count; ++i) {
        const node_t *formal = get_node_child(formals, i);
        if (!formal || formal->vtbl->type != NODE_ARGUMENT || scalar_kind(types[i]) == LATTICE_TOP)
            return false;
    }
    /* Optimized-away writes, branches and lookups do not widen this proof. */
    const node_t *ret = replacement_original(get_node_child(body, 0));
    return ret && ret->vtbl->type == NODE_RETURN && get_node_child_count(ret) == 1
           && expression_kind(get_node_child(ret, 0), formals, types, 0) != LATTICE_TOP;
}
