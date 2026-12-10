/** @file closure.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Bounded proof of immutable lexical captures for returned functions.
 */
#include "closure.h"

#include "graph/variable.h"
#include "lattice.h"
#include "operator.h"
#include "simplification.h"

#include <string.h>

enum {
    CAPTURE_LIMIT = 8,
    CAPTURE_SCAN_LIMIT = 256
};

typedef struct {
    const declarator_t *decl;
    const lattice_element_t *value;
} capture_t;

struct closure_environment_t {
    size_t count;
    capture_t items[];
};

typedef struct {
    const node_t *factory;
    const node_t *closure;
    const abstract_state_t *exits;
    size_t remaining;
    size_t count;
    capture_t items[CAPTURE_LIMIT];
} capture_scan_t;

static bool record_read(capture_scan_t *scan, const variable_t *var, const node_t *scope) {
    const declarator_t *decl = var->declarator;
    if (!decl || var->dynamic_lookup || decl == get_builtin_declarator()
        || is_arguments_name(var->name) || is_launch_constant_name(var->name))
        return false;
    if (scope != scan->closure)
        return true;
    const node_t *owner = decl->base.parent;
    while (owner && owner->vtbl->type != NODE_FUNCTION_OBJECT)
        owner = owner->parent;
    if (owner == scope)
        return true;
    if (owner != scan->factory)
        return false;
    for (size_t i = 0; i < scan->count; ++i)
        if (scan->items[i].decl == decl)
            return true;
    const lattice_element_t *value = get_from_abstract_state(scan->exits, decl);
    if (scan->count == CAPTURE_LIMIT || !is_scalar_constant(value))
        return false;
    scan->items[scan->count++] = (capture_t){decl, value};
    return true;
}

/* Check the whole factory, including sibling closures. A write, scope exposure,
 * dynamic call or repeated block activation invalidates the proof. */
static bool scan_body(capture_scan_t *scan, const node_t *node, const node_t *scope) {
    if (!scan->remaining)
        return false;
    --scan->remaining;
    switch (node->vtbl->type) {
        case NODE_FUNCTION_OBJECT:
            return scope == scan->factory && scan_body(scan, get_node_child(node, 1), node);
        case NODE_VARIABLE:
            return record_read(scan, (const variable_t *)node, scope);
        case NODE_FUNCTION_BODY:
        case NODE_VARIABLE_DECLARATION:
        case NODE_CONSTANT_DECLARATION:
        case NODE_VARIABLE_DECLARATOR:
        case NODE_CONSTANT_DECLARATOR:
        case NODE_RETURN:
        case NODE_EXPRESSION_PARENTHESIZED:
        case NODE_CONDITIONAL:
        case NODE_BOOLEAN_CONVERSION:
            break;
        case NODE_SWITCH:
        case NODE_PREFIX_INCREMENT:
        case NODE_PREFIX_DECREMENT:
        case NODE_POSTFIX_INCREMENT:
        case NODE_POSTFIX_DECREMENT:
            return false;
        default:
            if (!node_has_operator_receiver(node))
                return is_scalar_literal(node);
    }
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        if (!scan_body(scan, get_node_child(node, i), scope))
            return false;
    return true;
}

const closure_environment_t *
capture_environment(const node_t *factory, const node_t *closure, const abstract_state_t *exits) {
    if (exits->concurrent_bindings)
        return NULL;
    capture_scan_t scan = {.factory = factory,
                           .closure = closure,
                           .exits = exits,
                           .remaining = CAPTURE_SCAN_LIMIT};
    if (!scan_body(&scan, get_node_child(factory, 1), factory) || !scan.count)
        return NULL;
    size_t bytes = scan.count * sizeof(capture_t);
    closure_environment_t *env = alloc_from_arena(exits->arena, sizeof(*env) + bytes);
    env->count = scan.count;
    memcpy(env->items, scan.items, bytes);
    return env;
}

const lattice_element_t *find_capture(const closure_environment_t *environment,
                                      const declarator_t *decl) {
    if (environment)
        for (size_t i = 0; i < environment->count; ++i)
            if (environment->items[i].decl == decl)
                return environment->items[i].value;
    return NULL;
}
