/** @file closure.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Bounded proof of private lexical captures for returned functions.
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
    const declarator_t *mutable_decl;
    size_t count;
    capture_t items[];
};

typedef struct {
    const node_t *factory;
    const node_t *closure;
    const abstract_state_t *exits;
    const declarator_t *mutable_decl;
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

/* Check the whole factory, including sibling closures. An external write, scope exposure,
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
        case NODE_STATEMENT_EXPRESSION:
            if (scope != scan->closure)
                return false;
            break;
        case NODE_SIMPLE_ASSIGNMENT:
        case NODE_PREFIX_INCREMENT:
        case NODE_PREFIX_DECREMENT:
        case NODE_POSTFIX_INCREMENT:
        case NODE_POSTFIX_DECREMENT: {
            const node_t *target = get_node_child(node, 0);
            if (scope != scan->closure || target->vtbl->type != NODE_VARIABLE)
                return false;
            const declarator_t *decl = ((const variable_t *)target)->declarator;
            if (!decl || (scan->mutable_decl && scan->mutable_decl != decl)
                || (decl->base.vtbl->type != NODE_ARGUMENT
                    && decl->base.vtbl->type != NODE_VARIABLE_DECLARATOR))
                return false;
            scan->mutable_decl = decl;
            break;
        }
        case NODE_SWITCH:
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
capture_environment(const node_t *factory, const node_t *closure, abstract_state_t *exits) {
    if (exits->concurrent_bindings)
        return NULL;
    capture_scan_t scan = {.factory = factory,
                           .closure = closure,
                           .exits = exits,
                           .remaining = CAPTURE_SCAN_LIMIT};
    if (!scan_body(&scan, get_node_child(factory, 1), factory) || !scan.count)
        return NULL;
    if (scan.mutable_decl
        && (scan.count != 1 || scan.items[0].decl != scan.mutable_decl
            || exits->cells.count == CLOSURE_CELL_LIMIT))
        return NULL;
    size_t bytes = scan.count * sizeof(capture_t);
    closure_environment_t *env = alloc_from_arena(exits->arena, sizeof(*env) + bytes);
    env->mutable_decl = scan.mutable_decl;
    if (scan.mutable_decl)
        exits->cells.items[exits->cells.count++] = (closure_cell_t){env, scan.items[0].value};
    env->count = scan.count;
    memcpy(env->items, scan.items, bytes);
    return env;
}

const lattice_element_t *find_capture(const closure_environment_t *environment,
                                      const declarator_t *decl) {
    if (environment && !environment->mutable_decl)
        for (size_t i = 0; i < environment->count; ++i)
            if (environment->items[i].decl == decl)
                return environment->items[i].value;
    return NULL;
}

static size_t cell_index(const closure_cells_t *cells, const closure_environment_t *env) {
    for (size_t i = 0; i < cells->count; ++i)
        if (cells->items[i].environment == env)
            return i;
    return cells->count;
}

bool enter_closure(const closure_environment_t *env, abstract_state_t *state) {
    if (!env || !env->mutable_decl)
        return true;
    size_t i = cell_index(&state->cells, env);
    if (i == state->cells.count || !abstract_state_contains(state, env->mutable_decl))
        return false;
    refine_abstract_binding(state, env->mutable_decl, state->cells.items[i].value);
    return true;
}

void leave_closure(const closure_environment_t *env,
                   abstract_state_t *state,
                   const abstract_state_t *caller) {
    if (!env || !env->mutable_decl)
        return;
    size_t i = cell_index(&state->cells, env);
    if (i != state->cells.count) {
        const lattice_element_t *value = get_from_abstract_state(state, env->mutable_decl);
        if (value->type == LATTICE_NULL || is_numeric_lattice_type(value->type)
            || is_boolean_lattice_type(value->type) || is_string_lattice_type(value->type)
            || is_character_lattice_type(value->type))
            state->cells.items[i].value = value;
        else
            state->cells.items[i] = state->cells.items[--state->cells.count];
    }
    refine_abstract_binding(state,
                            env->mutable_decl,
                            get_from_abstract_state(caller, env->mutable_decl));
}

void join_closure_cells(abstract_state_t *result,
                        const abstract_state_t *left,
                        const abstract_state_t *right) {
    if (result->concurrent_bindings || result->control_flow != FLOW_NORMAL)
        return;
    if (left->control_flow != FLOW_NORMAL || right->control_flow != FLOW_NORMAL) {
        result->cells = left->control_flow == FLOW_NORMAL ? left->cells : right->cells;
        return;
    }
    /* Absence on either path may mean an unknown call invalidated the cell. */
    for (size_t i = 0; i < left->cells.count; ++i) {
        closure_cell_t cell = left->cells.items[i];
        size_t j = cell_index(&right->cells, cell.environment);
        if (j != right->cells.count) {
            cell.value = lattice_join(result->arena, cell.value, right->cells.items[j].value);
            result->cells.items[result->cells.count++] = cell;
        }
    }
}
