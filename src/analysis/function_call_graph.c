/** @file function_call_graph.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Call discovery and Tarjan components, independent of result propagation.
 */
#include "function_call_graph.h"

#include "abstract_state.h"
#include "function_return.h"
#include "function_targets.h"
#include "graph/expression.h"
#include "graph/member_access.h"
#include "graph/module_import.h"
#include "graph/variable.h"
#include "module_interface.h"

#include <goat/module_abi.h>
#include <string.h>

node_t *resolve_immutable_function(const node_t *expression) {
    /* Cyclic aliases and excessively long chains remain unknown. */
    for (size_t depth = 0; expression && depth < 64; depth++) {
        if (expression->vtbl->type == NODE_FUNCTION_OBJECT)
            return (node_t *)expression;
        if (expression->vtbl->type == NODE_EXPRESSION_PARENTHESIZED) {
            expression = get_node_child(expression, 0);
        } else if (expression->vtbl->type == NODE_VARIABLE) {
            const declarator_t *binding = ((const variable_t *)expression)->declarator;
            if (!binding || binding == get_builtin_declarator() || binding->lazy)
                return NULL;
            const node_t *decl = &binding->base;
            if (decl->vtbl->type != NODE_CONSTANT_DECLARATOR)
                return NULL;
            expression = get_node_child(decl, 0);
        } else {
            return NULL;
        }
    }
    return NULL;
}

static function_call_graph_node_t *add_node(function_call_graph_t *graph,
                                            function_summary_t *summary) {
    for (function_call_graph_node_t *node = graph->head; node; node = node->next) {
        if (node->summary == summary)
            return node;
    }
    if (graph->count == graph->limit) {
        graph->truncated = true;
        return NULL;
    }
    function_call_graph_node_t *node = alloc_zeroed_from_arena(graph->arena, sizeof(*node));
    node->graph = graph;
    node->summary = summary;
    node->id = ++graph->count;
    node->complete = true;
    if (graph->tail)
        graph->tail->next = node;
    else
        graph->head = node;
    graph->tail = node;
    return node;
}

/** Recover just the identity on the normal read of immutable aliases.
 * A generic function body does not retain the root's module-scope lattice element. This lookup
 * does not prove initialization, replace the normal evaluation path, or refine effects.
 */
static const node_t *immutable_initializer(const node_t *node) {
    for (size_t depth = 0; node && depth < 64; ++depth) {
        if (node->vtbl->type == NODE_EXPRESSION_PARENTHESIZED) {
            node = get_node_child(node, 0);
        } else if (node->vtbl->type == NODE_VARIABLE) {
            const declarator_t *binding = ((const variable_t *)node)->declarator;
            if (!binding || binding == get_builtin_declarator()
                || binding->base.vtbl->type != NODE_CONSTANT_DECLARATOR)
                return NULL;
            node = get_node_child(&binding->base, 0);
        } else {
            return node;
        }
    }
    return NULL;
}

static const imported_function_t *immutable_import(const node_t *site, arena_t *arena) {
    const node_t *member = immutable_initializer(get_node_child(site, 0));
    if (!member || member->vtbl->type != NODE_MEMBER_ACCESS)
        return NULL;
    const node_t *object = immutable_initializer(get_node_child(member, 0));
    const module_interface_t *interface = get_module_import_interface(object);
    if (!interface)
        return NULL;
    const lattice_element_t *scope = make_module_scope_element(arena, interface);
    const lattice_element_t *value =
        module_interface_member_at(scope, ((const member_access_t *)member)->name, arena, member);
    return value->type == LATTICE_KNOWN_FUNCTION
               ? ((const known_function_element_t *)value)->imported
               : NULL;
}

static bool same_import(const imported_call_dependency_t *previous,
                        const imported_function_t *function,
                        const lattice_element_t *const *args,
                        size_t count,
                        const lattice_element_t *result,
                        bool unique_binding) {
    if (!previous || !function)
        return !previous && !function;
    if (previous->function_id != function->function_id || strcmp(previous->module, function->module)
        || strcmp(previous->version, function->version) || previous->argument_count != count
        || previous->result_type != result || previous->unique_binding != unique_binding)
        return false;
    for (size_t i = 0; i < count; ++i) {
        if (previous->argument_types[i] != function_summary_type(args[i]))
            return false;
    }
    return true;
}

static void observe_call(function_call_graph_node_t *caller,
                         const node_t *site,
                         const lattice_element_t *callee,
                         const lattice_element_t *const *args,
                         size_t count,
                         bool unique_binding) {
    if (!caller)
        return;
    for (size_t i = 0; i < count; i++) {
        if (args[i]->type == LATTICE_BOTTOM)
            return;
    }
    callee = lattice_widen_nullable(callee);
    if (callee->type == LATTICE_FUNCTION_SET) {
        const function_targets_t *targets = (const function_targets_t *)callee;
        for (size_t i = 0; i < targets->count; ++i)
            observe_call(caller, site, &targets->items[i]->base, args, count, false);
        return;
    }
    node_t *function = NULL;
    if (callee->type == LATTICE_KNOWN_FUNCTION) {
        const known_function_element_t *known = (const known_function_element_t *)callee;
        function = known->node;
    } else if (callee->type == LATTICE_TOP || callee->type == LATTICE_FUNCTION
               || callee->type == LATTICE_NOT_NULL) {
        function = resolve_immutable_function(get_node_child(site, 0));
    }
    function_call_graph_node_t *target = NULL;
    call_target_kind_t kind = CALL_TARGET_UNKNOWN;
    if (function) {
        function_summary_t *summary =
            register_function_specialization(get_function_summaries(function), args, count);
        target = add_node(caller->graph, summary);
        kind = target ? CALL_TARGET_USER : CALL_TARGET_LIMIT;
    }
    uint32_t imported_effects = FUNCTION_EFFECT_UNKNOWN;
    const imported_function_t *imported = callee->type == LATTICE_KNOWN_FUNCTION
                                              ? ((const known_function_element_t *)callee)->imported
                                              : NULL;
    const bool evaluated_import = imported != NULL;
    if (!imported && !target && unique_binding && callee->type == LATTICE_TOP)
        imported = immutable_import(site, caller->graph->arena);
    uint32_t reported_effects = FUNCTION_EFFECT_UNKNOWN;
    const lattice_element_t *result = NULL;
    if (imported) {
        abstract_state_t *state = create_abstract_state(caller->graph->arena);
        result = function_summary_type(
            interpret_imported_call(imported, args, count, state, &reported_effects));
        destroy_abstract_state(state);
        if (evaluated_import) {
            kind = CALL_TARGET_IMPORTED;
            imported_effects = reported_effects;
        }
    }
    if (!target && kind != CALL_TARGET_IMPORTED)
        caller->complete = false;
    for (function_call_edge_t *edge = caller->edges; edge; edge = edge->next) {
        if (edge->site == site && edge->target == target && edge->kind == kind
            && edge->imported_effects == imported_effects
            && same_import(edge->imported, imported, args, count, result, unique_binding))
            return;
    }
    function_call_edge_t *edge = alloc_zeroed_from_arena(caller->graph->arena, sizeof(*edge));
    edge->site = site;
    edge->target = target;
    edge->kind = kind;
    edge->imported_effects = imported_effects;
    if (imported) {
        arena_t *arena = caller->graph->arena;
        imported_call_dependency_t *dependency = alloc_from_arena(arena, sizeof(*dependency));
        const lattice_element_t **types =
            count ? alloc_from_arena(arena, count * sizeof(*types)) : NULL;
        for (size_t i = 0; i < count; ++i)
            types[i] = function_summary_type(args[i]);
        *dependency = (imported_call_dependency_t){imported->module,
                                                   imported->version,
                                                   imported->function_id,
                                                   count,
                                                   types,
                                                   result,
                                                   reported_effects,
                                                   unique_binding,
                                                   false,
                                                   0,
                                                   0};
        if (unique_binding && !(reported_effects & FUNCTION_EFFECT_UNKNOWN)
            && imported_native_signature(imported,
                                         args,
                                         count,
                                         result,
                                         &dependency->specialization_id)) {
            dependency->has_native_signature = true;
            dependency->service_abi = GOAT_MODULE_ABI_VERSION;
        }
        edge->imported = dependency;
    }
    if (caller->tail)
        caller->tail->next = edge;
    else
        caller->edges = edge;
    caller->tail = edge;
}

void observe_function_call(function_call_graph_node_t *caller,
                           const node_t *site,
                           const lattice_element_t *callee,
                           const lattice_element_t *const *args,
                           size_t count) {
    observe_call(caller, site, callee, args, count, true);
}

static void seed_nodes(node_t *root, function_call_graph_t *graph) {
    if (root->vtbl->type == NODE_FUNCTION_OBJECT) {
        for (function_summary_t *s = get_function_summaries(root)->head; s; s = s->next)
            add_node(graph, s);
    }
    for (size_t i = 0; i < get_node_child_count(root); i++)
        seed_nodes(get_node_child(root, i), graph);
}

/** @brief Extracts strongly connected components of the known-target subgraph. */
static void visit_component(function_call_graph_node_t *node,
                            size_t *index,
                            function_call_graph_node_t **stack) {
    node->index = node->lowlink = ++*index;
    node->stack_next = *stack;
    *stack = node;
    node->on_stack = true;
    bool self = false;
    for (function_call_edge_t *edge = node->edges; edge; edge = edge->next) {
        function_call_graph_node_t *target = edge->target;
        if (!target)
            continue;
        self |= target == node;
        if (!target->index) {
            visit_component(target, index, stack);
            if (target->lowlink < node->lowlink)
                node->lowlink = target->lowlink;
        } else if (target->on_stack && target->index < node->lowlink) {
            node->lowlink = target->index;
        }
    }
    if (node->index == node->lowlink) {
        size_t component = ++node->graph->component_count;
        size_t count = 0;
        function_call_graph_node_t *first = *stack;
        function_call_graph_node_t *item;
        do {
            item = *stack;
            *stack = item->stack_next;
            item->on_stack = false;
            item->component = component;
            count++;
        } while (item != node);
        for (item = first;; item = item->stack_next) {
            item->component_size = count;
            item->recursive = count > 1 || self;
            if (item == node)
                break;
        }
    }
}

/** Different observations of one call site are alternatives, never selectable native targets. */
static void reject_alternative_imports(function_call_graph_node_t *node) {
    for (function_call_edge_t *edge = node->edges; edge; edge = edge->next) {
        if (!edge->imported)
            continue;
        for (const function_call_edge_t *other = node->edges; other; other = other->next) {
            if (edge != other && edge->site == other->site) {
                edge->imported->unique_binding = false;
                edge->imported->has_native_signature = false;
                edge->imported->specialization_id = 0;
                edge->imported->service_abi = 0;
                break;
            }
        }
    }
}

function_call_graph_t *build_function_call_graph(node_t *root, arena_t *arena, size_t limit) {
    function_call_graph_t *graph = alloc_zeroed_from_arena(arena, sizeof(*graph));
    graph->arena = arena;
    graph->limit = limit;
    seed_nodes(root, graph);
    /* Appending discovered signatures makes this list a work queue. */
    for (function_call_graph_node_t *node = graph->head; node; node = node->next)
        inspect_function_calls(node);
    size_t index = 0;
    function_call_graph_node_t *stack = NULL;
    for (function_call_graph_node_t *node = graph->head; node; node = node->next) {
        reject_alternative_imports(node);
        /* Keep the same ordered evidence for report and module metadata. No
           second analysis of the optimized (possibly rewritten) tree. */
        node->summary->dependency_edges = graph->truncated ? NULL : node->edges;
        if (!node->index)
            visit_component(node, &index, &stack);
    }
    return graph;
}
