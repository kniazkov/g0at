/** @file binding_identity.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Transfer of allocation facts through direct lexical copies.
 */
#include "binding_identity.h"

#include "graph/loop.h"
#include "graph/variable.h"

/** Scalar literals and direct lexical stores of them cannot publish the receiver. */
static bool closed_initializer(const node_t *node) {
    node_type_t type = node->vtbl->type;
    switch (type) {
        case NODE_NULL:
        case NODE_TRUE:
        case NODE_FALSE:
        case NODE_STATIC_STRING:
        case NODE_INTEGER:
        case NODE_REAL:
        case NODE_CHARACTER:
            return true;
        case NODE_SIMPLE_ASSIGNMENT: {
            const node_t *target = get_node_child(node, 0);
            if (target->vtbl->type != NODE_VARIABLE)
                return false;
            const variable_t *var = (const variable_t *)target;
            return !var->dynamic_lookup && var->declarator
                   && var->declarator != get_builtin_declarator()
                   && closed_initializer(get_node_child(node, 1));
        }
        case NODE_EXPRESSION_PARENTHESIZED:
        case NODE_STATEMENT_LIST:
        case NODE_VARIABLE_DECLARATION:
        case NODE_CONSTANT_DECLARATION:
        case NODE_VARIABLE_DECLARATOR:
        case NODE_CONSTANT_DECLARATOR:
            for (size_t i = 0; i < get_node_child_count(node); ++i)
                if (!closed_initializer(get_node_child(node, i)))
                    return false;
            return true;
        default:
            return false;
    }
}

/** Allocation site of a direct byte literal or a receiver with a live identity. */
const node_t *receiver_allocation_site(const node_t *object, const abstract_state_t *state) {
    while (object->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        object = get_node_child(object, 0);
    if (object->vtbl->type == NODE_BYTE_ARRAY)
        return object;
    if (object->vtbl->type != NODE_VARIABLE)
        return NULL;
    const variable_t *var = (const variable_t *)object;
    if (!var->declarator || var->dynamic_lookup)
        return NULL;
    const allocation_identity_t *id = get_binding_identity(state, var->declarator);
    return id ? id->site : NULL;
}

static const allocation_identity_t *expression_identity(abstract_state_t *state,
                                                        const node_t *expr) {
    while (expr && expr->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        expr = get_node_child(expr, 0);
    if (!expr)
        return NULL;
    if (expr->vtbl->type == NODE_VARIABLE) {
        const variable_t *var = (const variable_t *)expr;
        return var->declarator && !var->dynamic_lookup
                   ? get_binding_identity(state, var->declarator)
                   : NULL;
    }
    if (expr->vtbl->type != NODE_BYTE_ARRAY
        && (expr->vtbl->type != NODE_STATEMENT_LIST || !closed_initializer(expr)))
        return NULL;
    for (const node_t *parent = expr->parent; parent; parent = parent->parent)
        if (is_loop_node(parent) || parent->vtbl->type == NODE_FUNCTION_OBJECT)
            return NULL;
    return create_allocation_identity(state->arena, expr);
}

/** Only a top-level lexical cell is tracked initially. A nested declaration can be a field. */
static bool tracked_cell(const declarator_t *decl) {
    const node_t *declaration = decl->base.parent;
    return declaration && declaration->parent && declaration->parent->vtbl->type == NODE_ROOT;
}

static bool discarded_assignment(const node_t *assignment) {
    while (assignment->parent && assignment->parent->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        assignment = assignment->parent;
    return assignment->parent && assignment->parent->vtbl->type == NODE_STATEMENT_EXPRESSION;
}

void write_expression_binding(abstract_state_t *state,
                              const declarator_t *decl,
                              const lattice_element_t *value,
                              const node_t *expression,
                              const node_t *write) {
    const allocation_identity_t *id = NULL;
    const node_t *parent = expression ? expression->parent : NULL;
    bool stored_only =
        parent && (parent->vtbl->type != NODE_SIMPLE_ASSIGNMENT || discarded_assignment(parent));
    if (stored_only && is_user_defined_object_lattice_element(value) && !state->concurrent_bindings
        && tracked_cell(decl))
        id = expression_identity(state, expression);
    state->ownership_explicit_write = native_ownership_active(state);
    set_in_abstract_state_at(state, decl, value, write);
    state->ownership_explicit_write = false;
    native_ownership_assign(state, decl, value, expression, write);
    if (id)
        record_binding_identity(state, decl, id);
}

void observe_reference_read(abstract_state_t *state, const node_t *read) {
    if (state->borrowed_read == read)
        return;
    const variable_t *var = (const variable_t *)read;
    if (!var->declarator || var->dynamic_lookup)
        return;
    const allocation_identity_t *id = get_binding_identity(state, var->declarator);
    if (!id)
        return;
    while (read->parent && read->parent->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        read = read->parent;
    const node_t *parent = read->parent;
    if (parent) {
        node_type_t type = parent->vtbl->type;
        if ((type == NODE_MEMBER_ACCESS
             || (type == NODE_INDEX_ACCESS && id->site->vtbl->type == NODE_BYTE_ARRAY))
            && get_node_child(parent, 0) == read)
            return;
        if ((type == NODE_VARIABLE_DECLARATOR || type == NODE_CONSTANT_DECLARATOR)
            && tracked_cell((const declarator_t *)parent))
            return;
        if (type == NODE_SIMPLE_ASSIGNMENT && get_node_child(parent, 1) == read
            && discarded_assignment(parent)) {
            node_t *target = get_node_child(parent, 0);
            if (target->vtbl->type == NODE_VARIABLE) {
                const variable_t *var = (const variable_t *)target;
                if (!var->dynamic_lookup && var->declarator && tracked_cell(var->declarator))
                    return;
            }
        }
    }
    forget_allocation_identity(state, id);
}
