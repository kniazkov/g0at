/** @file import_call_plan.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Collect distinct direct import calls without changing native admission.
 */
#include "import_call_plan.h"

#include "analysis/interpreter.h"
#include "analysis/receiver_independence.h"
#include "graph/member_access.h"
#include "graph/module_import.h"
#include "graph/replacement.h"
#include "graph/variable.h"

static const node_t *original(const node_t *n) {
    n = replacement_original(n);
    while (n && n->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        n = replacement_original(get_node_child(n, 0));
    return n;
}

static size_t formal_index(const node_t *n, const node_t *formals) {
    n = original(n);
    if (!n || n->vtbl->type != NODE_VARIABLE)
        return SIZE_MAX;
    const variable_t *v = (const variable_t *)n;
    if (!v->declarator || v->dynamic_lookup)
        return SIZE_MAX;
    for (size_t i = 0; i < get_node_child_count(formals); ++i)
        if (get_node_child(formals, i) == &v->declarator->base)
            return i;
    return SIZE_MAX;
}

static bool collect_site(arena_t *arena,
                         import_call_plan_t *plan,
                         const node_t *formals,
                         const node_t *node,
                         bool returns) {
    node = original(node);
    if (!node || node->vtbl->type != NODE_FUNCTION_CALL || plan->count == IMPORT_PLAN_MAX_SITES)
        return false;
    const node_t *access = original(get_node_child(node, 0));
    if (!access || access->vtbl->type != NODE_MEMBER_ACCESS)
        return false;
    const module_interface_t *interface =
        get_module_import_interface(original(get_node_child(access, 0)));
    if (!interface)
        return false;
    string_view_t member = ((const member_access_t *)access)->name;
    if (!member.length || member.length > 255)
        return false;
    const lattice_element_t *value =
        module_interface_member_at(make_module_scope_element(arena, interface),
                                   member,
                                   arena,
                                   node);
    if (value->type != LATTICE_KNOWN_FUNCTION)
        return false;
    const imported_function_t *target = ((const known_function_element_t *)value)->imported;
    /* Reexports and captured receivers need separate proof, not an advisory identity. */
    if (!target || target->owner_metadata != interface->metadata)
        return false;
    size_t count = get_node_child_count(node) - 1;
    if (count > IMPORT_PLAN_MAX_ARGUMENTS)
        return false;
    import_call_site_t *slot = plan->sites + plan->count;
    *slot = (import_call_site_t){.site = node, .target = target, .member = member, .count = count};
    for (size_t i = 0; i < count; ++i) {
        size_t index = formal_index(get_node_child(node, i + 1), formals);
        if (index >= plan->caller->parameter_count)
            return false;
        slot->indexes[i] = index;
        slot->types[i] = plan->caller->parameter_types[index];
    }
    abstract_state_t *state = create_abstract_state(arena);
    slot->effects = FUNCTION_EFFECT_UNKNOWN;
    slot->result = function_summary_type(
        interpret_imported_call(target, slot->types, count, state, &slot->effects));
    destroy_abstract_state(state);
    lattice_type_t kind = receiver_scalar_kind(slot->result);
    const lattice_type_t summary_kind = receiver_scalar_kind(plan->caller->return_type);
    if ((slot->effects & ~(uint32_t)FUNCTION_EFFECT_OUTPUT) || kind == LATTICE_TOP
        || (returns && summary_kind != LATTICE_TOP && kind != summary_kind)
        || (returns && plan->result && kind != receiver_scalar_kind(plan->result))
        || !imported_native_signature(target,
                                      slot->types,
                                      count,
                                      slot->result,
                                      &slot->specialization))
        return false;
    if (returns && !plan->result)
        plan->result = slot->result;
    ++plan->count; /* Repeated identity/signature at a different source site is a different slot. */
    return true;
}

static bool collect_body(arena_t *arena,
                         import_call_plan_t *plan,
                         const node_t *formals,
                         const node_t *node,
                         size_t depth,
                         bool *falls_through) {
    node = original(node);
    if (!node || depth == 32)
        return false;
    *falls_through = true;
    switch (node->vtbl->type) {
        case NODE_FUNCTION_BODY:
        case NODE_STATEMENT_LIST:
            for (size_t i = 0; i < get_node_child_count(node); ++i)
                if (!*falls_through
                    || !collect_body(arena,
                                     plan,
                                     formals,
                                     get_node_child(node, i),
                                     depth + 1,
                                     falls_through))
                    return false;
            return true;
        case NODE_IF_ELSE: {
            size_t index = formal_index(get_node_child(node, 0), formals);
            if (index >= plan->caller->parameter_count
                || receiver_scalar_kind(plan->caller->parameter_types[index]) != LATTICE_BOOLEAN)
                return false;
            bool then_falls, else_falls = true;
            if (!collect_body(arena, plan, formals, get_node_child(node, 1), depth + 1, &then_falls)
                || (get_node_child_count(node) == 3
                    && !collect_body(arena,
                                     plan,
                                     formals,
                                     get_node_child(node, 2),
                                     depth + 1,
                                     &else_falls)))
                return false;
            *falls_through = then_falls || else_falls;
            return true;
        }
        case NODE_RETURN:
            *falls_through = false;
            return get_node_child_count(node) == 1
                   && collect_site(arena, plan, formals, get_node_child(node, 0), true);
        case NODE_STATEMENT_EXPRESSION: {
            const node_t *child = original(get_node_child(node, 0));
            /* The parser wraps a braced statement in an expression. This proof
               permits no declarations or escapes that could observe that scope. */
            if (child && child->vtbl->type == NODE_STATEMENT_LIST)
                return collect_body(arena, plan, formals, child, depth + 1, falls_through);
            return collect_site(arena, plan, formals, child, false);
        }
        default:
            return false;
    }
}

const import_call_plan_t *plan_direct_import_calls(arena_t *arena,
                                                   const function_summary_t *caller) {
    const node_t *function = caller ? caller->function : NULL;
    if (!arena || !function || function->vtbl->type != NODE_FUNCTION_OBJECT)
        return NULL;
    const node_t *decl = function->parent;
    const node_t *statement = decl ? decl->parent : NULL;
    const node_t *unit = statement ? statement->parent : NULL;
    if (!decl || decl->vtbl->type != NODE_CONSTANT_DECLARATOR || !unit || unit->parent)
        return NULL;
    const node_t *formals = get_node_child(function, 0);
    if (get_node_child_count(formals) != caller->parameter_count
        || (caller->parameter_count && !caller->parameter_types)
        || caller->parameter_count > IMPORT_PLAN_MAX_ARGUMENTS)
        return NULL;
    for (size_t i = 0; i < caller->parameter_count; ++i)
        if (receiver_scalar_kind(caller->parameter_types[i]) == LATTICE_TOP)
            return NULL;
    import_call_plan_t *plan = alloc_zeroed_from_arena(arena, sizeof(*plan));
    plan->caller = caller;
    bool falls_through;
    /* Do not publish partial plans when another branch rejected evidence. */
    if (!collect_body(arena, plan, formals, get_node_child(function, 1), 0, &falls_through)
        || falls_through || !plan->count || !plan->result)
        return NULL;
    return plan;
}
