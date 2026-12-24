/** @file process_entry.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Recognize a proven builtin receiver and its statically known entry.
 */
#include "process_entry.h"

#include "analysis.h"
#include "graph/declarations.h"
#include "graph/member_access.h"
#include "graph/variable.h"
#include "lib/strings/string_ext.h"
#include "resources/messages.h"

/* Only immutable, eagerly initialized lexical aliases preserve an identity.
 * Bound the traversal: a long or self-referential chain must stay dynamic. */
static const node_t *resolve_alias(const node_t *node) {
    for (size_t depth = 0; node && depth < 64; ++depth) {
        if (node->vtbl->type == NODE_EXPRESSION_PARENTHESIZED) {
            node = get_node_child(node, 0);
            continue;
        }
        if (node->vtbl->type != NODE_VARIABLE)
            return node;
        const variable_t *variable = (const variable_t *)node;
        if (variable->dynamic_lookup || !variable->declarator)
            return NULL;
        const declarator_t *declaration = variable->declarator;
        if (declaration == get_builtin_declarator())
            return node;
        if (declaration->base.vtbl->type != NODE_CONSTANT_DECLARATOR || declaration->lazy)
            return NULL;
        node = get_node_child(&declaration->base, 0);
    }
    return NULL;
}

static bool is_builtin_create(const node_t *call) {
    const node_t *callee = get_node_child(call, 0);
    if (callee->vtbl->type != NODE_MEMBER_ACCESS)
        return false;
    const member_access_t *member = (const member_access_t *)callee;
    if (!string_view_equals(member->name, VALUE_TO_VIEW(STATIC_STRING(U"create"))))
        return false;
    const node_t *receiver = resolve_alias(get_node_child(callee, 0));
    if (!receiver || receiver->vtbl->type != NODE_VARIABLE)
        return false;
    const variable_t *variable = (const variable_t *)receiver;
    return variable->declarator == get_builtin_declarator()
           && string_view_equals(variable->name, VALUE_TO_VIEW(STATIC_STRING(U"Process")));
}

void validate_process_create_entries(const node_t *node,
                                     arena_t *errors_arena,
                                     compilation_error_t **errors) {
    if (node->vtbl->type == NODE_FUNCTION_CALL && get_node_child_count(node) >= 2
        && is_builtin_create(node)) {
        const node_t *entry = resolve_alias(get_node_child(node, 1));
        if (entry && entry->vtbl->type == NODE_FUNCTION_OBJECT
            && !function_has_parent_independence(entry)) {
            compilation_error_t *error =
                create_error_from_node(errors_arena,
                                       node,
                                       ERROR,
                                       get_messages()->process_entry_requires_independence);
            error->next = *errors;
            *errors = error;
        }
    }
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        validate_process_create_entries(get_node_child(node, i), errors_arena, errors);
}
