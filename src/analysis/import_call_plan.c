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
    /* Implicit builtin declarations can report an initializer position with no AST node. */
    while (n && n->vtbl) {
        n = replacement_original(n);
        if (n->vtbl->type != NODE_EXPRESSION_PARENTHESIZED)
            return n;
        n = get_node_child(n, 0);
    }
    return NULL;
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

typedef struct {
    const node_t *formals;
    const size_t *indexes;
    size_t activation;
    size_t helper_depth;
    const lattice_element_t *result;
} plan_function_t;

static const node_t *declaring_unit(const node_t *function) {
    const node_t *decl = function->parent;
    const node_t *statement = decl ? decl->parent : NULL;
    const node_t *unit = statement ? statement->parent : NULL;
    /* Lazy declarations keep normal VM first-read semantics, even if the
       initializer is syntactically a function literal. */
    if (!decl || decl->vtbl->type != NODE_CONSTANT_DECLARATOR || ((const declarator_t *)decl)->lazy
        || !unit || unit->parent)
        return NULL;
    return unit;
}

static bool adopt_result(plan_function_t *frame,
                         const import_call_plan_t *plan,
                         const lattice_element_t *result) {
    lattice_type_t kind = receiver_scalar_kind(result);
    lattice_type_t expected = frame->result ? receiver_scalar_kind(frame->result) : LATTICE_TOP;
    if (frame->activation == SIZE_MAX && !frame->result)
        expected = receiver_scalar_kind(plan->caller->return_type);
    if (kind == LATTICE_TOP || (expected != LATTICE_TOP && kind != expected))
        return false;
    if (!frame->result)
        frame->result = result;
    return true;
}

static bool collect_site(arena_t *arena,
                         import_call_plan_t *plan,
                         plan_function_t *frame,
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
        size_t index = formal_index(get_node_child(node, i + 1), frame->formals);
        if (index >= get_node_child_count(frame->formals))
            return false;
        index = frame->indexes[index];
        slot->indexes[i] = index;
        slot->types[i] = plan->caller->parameter_types[index];
    }
    abstract_state_t *state = create_abstract_state(arena);
    slot->effects = FUNCTION_EFFECT_UNKNOWN;
    slot->result = function_summary_type(
        interpret_imported_call(target, slot->types, count, state, &slot->effects));
    destroy_abstract_state(state);
    if ((slot->effects & ~(uint32_t)FUNCTION_EFFECT_OUTPUT)
        || receiver_scalar_kind(slot->result) == LATTICE_TOP
        || (returns && !adopt_result(frame, plan, slot->result))
        || !imported_native_signature(target,
                                      slot->types,
                                      count,
                                      slot->result,
                                      &slot->specialization))
        return false;
    ++plan->count; /* Repeated identity/signature at a different source site is a different slot. */
    return true;
}

static bool collect_body(arena_t *arena,
                         import_call_plan_t *plan,
                         plan_function_t *frame,
                         const node_t *node,
                         size_t depth,
                         bool *falls_through);

static bool collect_call(arena_t *arena,
                         import_call_plan_t *plan,
                         plan_function_t *frame,
                         const node_t *node,
                         bool returns) {
    node = original(node);
    if (!node || node->vtbl->type != NODE_FUNCTION_CALL)
        return false;
    const node_t *callee = original(get_node_child(node, 0));
    if (!callee || callee->vtbl->type != NODE_VARIABLE)
        return collect_site(arena, plan, frame, node, returns);
    if (!plan->helpers || plan->helper_count == IMPORT_PLAN_MAX_HELPER_CALLS
        || frame->helper_depth == IMPORT_PLAN_MAX_HELPER_DEPTH)
        return false;
    const variable_t *variable = (const variable_t *)callee;
    if (!variable->declarator || variable->dynamic_lookup || variable->declarator->lazy)
        return false;
    const node_t *decl = &variable->declarator->base;
    if (!decl->vtbl || decl->vtbl->type != NODE_CONSTANT_DECLARATOR
        || get_node_child_count(decl) != 1)
        return false;
    const node_t *function = original(get_node_child(decl, 0));
    if (!function || function->vtbl->type != NODE_FUNCTION_OBJECT || function->parent != decl
        || declaring_unit(function) != declaring_unit(plan->caller->function))
        return false;
    /* A repeated sibling is valid, but revisiting an active declaration is recursion,
       even if a different projection would change its specialization. */
    if (function == plan->caller->function)
        return false;
    for (size_t i = frame->activation; i != SIZE_MAX; i = plan->helpers[i].parent)
        if (plan->helpers[i].function == function)
            return false;
    const node_t *formals = get_node_child(function, 0);
    size_t count = get_node_child_count(node) - 1;
    if (count != get_node_child_count(formals) || count > IMPORT_PLAN_MAX_ARGUMENTS)
        return false;
    size_t id = plan->helper_count++;
    import_helper_call_t *edge = plan->helpers + id;
    *edge = (import_helper_call_t){.site = node,
                                   .declaration = decl,
                                   .function = function,
                                   .parent = frame->activation,
                                   .count = count,
                                   .first_import = plan->count};
    for (size_t i = 0; i < count; ++i) {
        size_t index = formal_index(get_node_child(node, i + 1), frame->formals);
        if (index >= get_node_child_count(frame->formals))
            return false;
        edge->indexes[i] = frame->indexes[index];
    }
    plan_function_t child = {.formals = formals,
                             .indexes = edge->indexes,
                             .activation = id,
                             .helper_depth = frame->helper_depth + 1};
    bool falls_through;
    if (!collect_body(arena, plan, &child, get_node_child(function, 1), 0, &falls_through)
        || falls_through || !child.result || edge->first_import == plan->count)
        return false;
    edge->result = child.result;
    edge->import_count = plan->count - edge->first_import;
    return !returns || adopt_result(frame, plan, child.result);
}

static bool collect_body(arena_t *arena,
                         import_call_plan_t *plan,
                         plan_function_t *frame,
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
                                     frame,
                                     get_node_child(node, i),
                                     depth + 1,
                                     falls_through))
                    return false;
            return true;
        case NODE_IF_ELSE: {
            size_t index = formal_index(get_node_child(node, 0), frame->formals);
            if (index >= get_node_child_count(frame->formals)
                || receiver_scalar_kind(plan->caller->parameter_types[frame->indexes[index]])
                       != LATTICE_BOOLEAN)
                return false;
            bool then_falls, else_falls = true;
            if (!collect_body(arena, plan, frame, get_node_child(node, 1), depth + 1, &then_falls)
                || (get_node_child_count(node) == 3
                    && !collect_body(arena,
                                     plan,
                                     frame,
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
                   && collect_call(arena, plan, frame, get_node_child(node, 0), true);
        case NODE_STATEMENT_EXPRESSION: {
            const node_t *child = original(get_node_child(node, 0));
            /* The parser wraps a braced statement in an expression. This proof
               permits no declarations or escapes that could observe that scope. */
            if (child && child->vtbl->type == NODE_STATEMENT_LIST)
                return collect_body(arena, plan, frame, child, depth + 1, falls_through);
            return collect_call(arena, plan, frame, child, false);
        }
        default:
            return false;
    }
}

static const import_call_plan_t *
plan_calls(arena_t *arena, const function_summary_t *caller, bool allow_helpers) {
    const node_t *function = caller ? caller->function : NULL;
    if (!arena || !function || function->vtbl->type != NODE_FUNCTION_OBJECT)
        return NULL;
    if (!declaring_unit(function))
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
    if (allow_helpers)
        plan->helpers =
            alloc_zeroed_from_arena(arena, IMPORT_PLAN_MAX_HELPER_CALLS * sizeof(*plan->helpers));
    size_t indexes[IMPORT_PLAN_MAX_ARGUMENTS];
    for (size_t i = 0; i < caller->parameter_count; ++i)
        indexes[i] = i;
    plan_function_t frame = {.formals = formals, .indexes = indexes, .activation = SIZE_MAX};
    bool falls_through;
    /* Do not publish partial plans when another branch rejected evidence. */
    if (!collect_body(arena, plan, &frame, get_node_child(function, 1), 0, &falls_through)
        || falls_through || !plan->count || !frame.result || (allow_helpers && !plan->helper_count))
        return NULL;
    plan->result = frame.result;
    return plan;
}

const import_call_plan_t *plan_direct_import_calls(arena_t *arena,
                                                   const function_summary_t *caller) {
    return plan_calls(arena, caller, false);
}

const import_call_plan_t *plan_import_helper_graph(arena_t *arena,
                                                   const function_summary_t *caller) {
    return plan_calls(arena, caller, true);
}
