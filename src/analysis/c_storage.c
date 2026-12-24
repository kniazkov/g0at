/** @file c_storage.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Collect lexical writes before choosing immutable physical nullable storage.
 */
#include "c_storage.h"

#include "c_expression.h"
#include "graph/declarations.h"
#include "lib/memory/arena.h"

static bool owned(const node_t *function, const declarator_t *declaration) {
    if (!declaration || declaration == get_builtin_declarator())
        return false;
    const node_t *owner = declaration->base.parent;
    while (owner && owner->vtbl->type != NODE_FUNCTION_OBJECT)
        owner = owner->parent;
    return owner == function;
}

const c_storage_binding_t *c_storage_find(const c_storage_binding_t *storage,
                                          const declarator_t *declaration) {
    for (; storage; storage = storage->next)
        if (storage->declaration == declaration)
            return storage;
    return NULL;
}

c_value_type_t c_storage_type(const c_storage_binding_t *storage, const declarator_t *declaration) {
    const c_storage_binding_t *entry = c_storage_find(storage, declaration);
    return entry && !entry->invalid ? entry->type : C_VALUE_UNKNOWN;
}

void c_storage_record_write(c_expression_context_t *context,
                            const declarator_t *declaration,
                            const lattice_element_t *value,
                            const node_t *site) {
    if (!context || !context->collect_storage || !owned(context->summary->function, declaration)
        || !value || value->type == LATTICE_BOTTOM)
        return;
    c_storage_binding_t *entry = context->storage_collection;
    while (entry && entry->declaration != declaration)
        entry = entry->next;
    if (!entry) {
        entry = alloc_zeroed_from_arena(context->arena, sizeof(*entry));
        entry->declaration = declaration;
        entry->domain = make_bottom_element();
        entry->next = context->storage_collection;
        context->storage_collection = entry;
    }
    /* An implicit read before declaration is not a supported C initializer. */
    if (site && site->vtbl->type == NODE_VARIABLE)
        entry->invalid = true;
    entry->saw_null |= value->type == LATTICE_NULL || value->type == LATTICE_NULLABLE;
    entry->domain = function_summary_type(
        lattice_join(context->arena, entry->domain, function_summary_type(value)));
}

bool c_storage_freeze(c_expression_context_t *context) {
    c_storage_binding_t *selected = NULL;
    c_storage_binding_t **tail = &selected;
    const node_t *parameters = get_node_child(context->summary->function, 0);
    for (c_storage_binding_t *entry = context->storage_collection; entry;) {
        c_storage_binding_t *next = entry->next;
        if (!entry->saw_null) {
            entry = next;
            continue; /* Keep the established exact scalar storage rules unchanged. */
        }
        const lattice_element_t *formal = NULL;
        for (size_t i = 0; i < context->summary->parameter_count; ++i)
            if (get_node_child(parameters, i) == &entry->declaration->base)
                formal = context->summary->parameter_types[i];
        entry->parameter = formal != NULL;
        entry->type = classify_c_parameter(formal ? formal : entry->domain);
        /* The physical parameter type is fixed by its ABI; locals can choose
           a wrapper from all reachable writes. Do not silently widen a formal. */
        entry->invalid |= !c_is_nullable(entry->type)
                          || (formal && !function_summary_type_covers(formal, entry->domain));
        if (formal)
            entry->domain = formal;
        *tail = entry;
        tail = &entry->next;
        entry = next;
    }
    *tail = NULL;
    context->storage = selected;
    context->storage_collection = NULL;
    context->collect_storage = false;
    return selected != NULL;
}
