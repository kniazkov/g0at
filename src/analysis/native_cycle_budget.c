/** @file native_cycle_budget.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Conservative per-outer-activation symbolic retention bound.
 */
#include "native_cycle_budget.h"

#include "c_contract.h"
#include "graph/expression.h"
#include "graph/loop.h"
#include "graph/variable.h"

#include <stddef.h>
#include <stdint.h>

/** @brief No reference is transferred between independently counted activations. */
static bool primitive(c_value_type_t type) {
    return c_result_supported(type) && type != C_VALUE_STRING && type != C_VALUE_NULLABLE_STRING;
}

static bool primitive_interface(const function_summary_t *summary) {
    if (summary->status != FUNCTION_ANALYZED || !primitive(classify_c_result(summary->return_type)))
        return false;
    for (size_t i = 0; i < summary->parameter_count; ++i)
        if (!primitive(classify_c_parameter(summary->parameter_types[i])))
            return false;
    return true;
}

static const node_t *owner(const node_t *node) {
    while (node && node->vtbl->type != NODE_FUNCTION_OBJECT)
        node = node->parent;
    return node;
}

/** @brief Resolve only lexical immutable aliases, excluding dynamic and lazy reads. */
static const node_t *immutable_callee(const node_t *node) {
    for (size_t i = 0; node && i < 64; ++i) {
        if (node->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
            node = get_node_child(node, 0);
        else if (node->vtbl->type == NODE_VARIABLE) {
            const variable_t *variable = (const variable_t *)node;
            const declarator_t *decl = variable->declarator;
            if (variable->dynamic_lookup || !decl || decl == get_builtin_declarator() || decl->lazy
                || decl->base.vtbl->type != NODE_CONSTANT_DECLARATOR)
                return NULL;
            node = get_node_child(&decl->base, 0);
        } else
            return node->vtbl->type == NODE_FUNCTION_OBJECT ? node : NULL;
    }
    return NULL;
}

static bool is_variable(const node_t *node, const declarator_t *decl) {
    return node && node->vtbl->type == NODE_VARIABLE && !((const variable_t *)node)->dynamic_lookup
           && ((const variable_t *)node)->declarator == decl;
}

/** @brief The simple counted loop may not expose or mutate its private counter in its body. */
static bool counter_private(const node_t *node, const declarator_t *decl) {
    if (!node || node->vtbl->type == NODE_FUNCTION_OBJECT)
        return false;
    if (node->vtbl->type == NODE_VARIABLE) {
        const variable_t *var = (const variable_t *)node;
        if (var->declarator == decl || var->dynamic_lookup || !var->declarator)
            return false;
    }
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        if (!counter_private(get_node_child(node, i), decl))
            return false;
    return true;
}

/** @brief A narrow, checked literal loop proof; no abstract interpreter iteration count is used. */
static bool literal_count(const node_t *loop, size_t *count) {
    if (loop->vtbl->type != NODE_FOR)
        return false;
    const node_t *initial = get_node_child(loop, 0);
    const node_t *condition = get_node_child(loop, 1);
    const node_t *step = get_node_child(loop, 2);
    if (initial->vtbl->type != NODE_VARIABLE_DECLARATION || get_node_child_count(initial) != 1
        || condition->vtbl->type != NODE_LESS || step->vtbl->type != NODE_STATEMENT_EXPRESSION)
        return false;
    const node_t *declaration = get_node_child(initial, 0);
    const node_t *start = get_node_child(declaration, 0);
    const node_t *limit = get_node_child(condition, 1);
    const node_t *update = get_node_child(step, 0);
    if (!start || start->vtbl->type != NODE_INTEGER || limit->vtbl->type != NODE_INTEGER
        || (update->vtbl->type != NODE_PREFIX_INCREMENT
            && update->vtbl->type != NODE_POSTFIX_INCREMENT))
        return false;
    const declarator_t *counter = (const declarator_t *)declaration;
    if (!is_variable(get_node_child(condition, 0), counter)
        || !is_variable(get_node_child(update, 0), counter)
        || !counter_private(get_node_child(loop, 3), counter))
        return false;
    int64_t a = integer_literal_value(start), b = integer_literal_value(limit);
    if (a >= b) {
        *count = 0;
        return true;
    }
    /* Unsigned subtraction spans the complete signed range without overflow.
       The last increment reaches b, never exceeds INT64_MAX. */
    uint64_t iterations = (uint64_t)b - (uint64_t)a;
    if (iterations > SIZE_MAX)
        return false;
    *count = (size_t)iterations;
    return true;
}

typedef struct {
    bool known;
    size_t count;
} budget_t;

static budget_t known(size_t count) {
    return (budget_t){true, count};
}

static budget_t unknown(void) {
    return (budget_t){0};
}

static budget_t add(budget_t a, budget_t b) {
    if (!a.known || !b.known || a.count > SIZE_MAX - b.count)
        return unknown();
    return known(a.count + b.count);
}

static budget_t multiply(budget_t value, size_t times) {
    if (!times)
        return known(0);
    if (!value.known || value.count > SIZE_MAX / times)
        return unknown();
    return known(value.count * times);
}

/** @brief Count every candidate constructor syntax site, including unvisited ones.
 * The accepted body fragment has no other dynamic allocation expression.
 * Local constructors under a loop remain unknown rather than being inferred from
 * a fixed-point snapshot. Separate counted callee activations are handled below.
 */
static budget_t syntax_sites(const node_t *node, bool in_loop, size_t depth) {
    if (!node || depth > 256 || node->vtbl->type == NODE_FUNCTION_OBJECT)
        return unknown();
    node_type_t type = node->vtbl->type;
    bool constructor = type == NODE_ARRAY || type == NODE_BYTE_ARRAY
                       || (type == NODE_STATEMENT_LIST && node->parent
                           && node->parent->vtbl->type != NODE_STATEMENT_EXPRESSION);
    if (constructor && in_loop)
        return unknown();
    budget_t result = known(constructor ? 1 : 0);
    in_loop |= is_loop_node(node);
    for (size_t i = 0; i < get_node_child_count(node) && result.known; ++i)
        result = add(result, syntax_sites(get_node_child(node, i), in_loop, depth + 1));
    return result;
}

typedef struct {
    function_call_graph_t *graph;
    budget_t *memo;
    unsigned char *state; /**< 0 unseen, 1 visiting, 2 final. */
} solver_t;

static budget_t solve(solver_t *solver, const function_call_graph_node_t *node, size_t depth);

/** @brief Only the existing physically scalar C subset can prove zero cyclic allocations
 * through a recursive SCC without any cycle analysis. Imports and unknown targets fail closed.
 */
static bool scalar_closure(const function_call_graph_node_t *node,
                           const function_call_graph_node_t **visited,
                           size_t *count) {
    for (size_t i = 0; i < *count; ++i)
        if (visited[i] == node)
            return true;
    if (*count == 128 || !node->complete || node->summary->c_support != FUNCTION_C_SUPPORTED
        || !primitive_interface(node->summary))
        return false;
    visited[(*count)++] = node;
    for (const function_call_edge_t *edge = node->edges; edge; edge = edge->next)
        if (edge->kind != CALL_TARGET_USER || !edge->target
            || !scalar_closure(edge->target, visited, count))
            return false;
    return true;
}

static const function_call_graph_node_t *direct_target(const function_call_graph_node_t *caller,
                                                       const node_t *site) {
    const node_t *function = immutable_callee(get_node_child(site, 0));
    if (!function)
        return NULL;
    const function_call_graph_node_t *target = NULL;
    for (const function_call_edge_t *edge = caller->edges; edge; edge = edge->next) {
        if (edge->site != site)
            continue;
        if (edge->kind != CALL_TARGET_USER || !edge->target
            || edge->target->summary->function != function || (target && target != edge->target))
            return NULL;
        target = edge->target;
    }
    return target;
}

/** @brief Walk actual source sites once. Nonlocal aliases, implicit calls, and unproved
 * syntax cannot silently contribute zero. Local owned graph operations are usable only
 * when the supplemental ownership pass retained a complete proof.
 */
static budget_t body_budget(solver_t *solver,
                            const function_call_graph_node_t *caller,
                            const node_t *node,
                            size_t depth) {
    if (!node || depth > 256)
        return unknown();
    const function_summary_t *summary = caller->summary;
    if (is_loop_node(node)) {
        size_t iterations;
        if (!literal_count(node, &iterations))
            return unknown();
        /* The strict header has no allocations or calls. */
        return multiply(body_budget(solver, caller, get_node_child(node, 3), depth + 1),
                        iterations);
    }
    budget_t total = known(0);
    size_t first = 0;
    switch (node->vtbl->type) {
        case NODE_FUNCTION_CALL: {
            const function_call_graph_node_t *target = direct_target(caller, node);
            if (!target || !primitive_interface(target->summary)
                || get_node_child_count(node) != target->summary->parameter_count + 1)
                return unknown();
            /* A separate activation is countable only if it cannot receive a
               caller's retained graph or return a reference into that graph. */
            total = solve(solver, target, depth + 1);
            first = 1; /* Immutable callee read itself is not an allocation. */
            break;
        }
        case NODE_VARIABLE: {
            const variable_t *var = (const variable_t *)node;
            return var->declarator && !var->dynamic_lookup
                           && var->declarator != get_builtin_declarator()
                           && owner(&var->declarator->base) == summary->function
                       ? total
                       : unknown();
        }
        case NODE_STATEMENT_LIST:
            if (!node->parent || node->parent->vtbl->type != NODE_STATEMENT_EXPRESSION) {
                if (!summary->c_local_cycles.observed)
                    return unknown();
                /* Objects can have executable constructors in Goat. This proof
                   covers the declaration-only graph form, not arbitrary code. */
                for (size_t i = 0; i < get_node_child_count(node); ++i) {
                    node_type_t type = get_node_child(node, i)->vtbl->type;
                    if (type != NODE_VARIABLE_DECLARATION && type != NODE_CONSTANT_DECLARATION)
                        return unknown();
                }
            }
            break;
        case NODE_ARRAY:
        case NODE_BYTE_ARRAY:
        case NODE_MEMBER_ACCESS:
        case NODE_INDEX_ACCESS:
        case NODE_SIMPLE_ASSIGNMENT:
            if (!summary->c_local_cycles.observed || summary->c_local_cycles.unknown
                || summary->c_ownership_inconclusive)
                return unknown();
            break;
        case NODE_FUNCTION_BODY:
        case NODE_STATEMENT_EXPRESSION:
        case NODE_VARIABLE_DECLARATION:
        case NODE_CONSTANT_DECLARATION:
        case NODE_VARIABLE_DECLARATOR:
        case NODE_CONSTANT_DECLARATOR:
        case NODE_RETURN:
        case NODE_EXPRESSION_PARENTHESIZED:
        case NODE_BREAK:
        case NODE_CONTINUE:
        case NODE_NULL:
        case NODE_TRUE:
        case NODE_FALSE:
        case NODE_INTEGER:
        case NODE_REAL:
        case NODE_CHARACTER:
        case NODE_STATIC_STRING:
            break;
        default:
            return unknown();
    }
    for (size_t i = first; i < get_node_child_count(node) && total.known; ++i)
        total = add(total, body_budget(solver, caller, get_node_child(node, i), depth + 1));
    return total;
}

static bool local_graph_complete(const function_summary_t *summary) {
    if (!summary->c_local_cycles.observed)
        return true;
    if (summary->c_local_cycles.unknown || summary->c_ownership_inconclusive)
        return false;
    for (const native_ownership_event_t *event = summary->c_ownership; event; event = event->next)
        if (event->fact.kind == NATIVE_OWNERSHIP_UNKNOWN)
            return false;
    return true;
}

static budget_t solve(solver_t *solver, const function_call_graph_node_t *node, size_t depth) {
    if (!node || !node->id || node->id > solver->graph->count || depth > 256)
        return unknown();
    if (solver->state[node->id] == 2)
        return solver->memo[node->id];
    if (solver->state[node->id] == 1)
        return unknown();
    solver->state[node->id] = 1;
    const function_summary_t *summary = node->summary;
    budget_t result = unknown();
    const function_call_graph_node_t *visited[128];
    size_t visited_count = 0;
    if (!solver->graph->truncated && scalar_closure(node, visited, &visited_count))
        result = known(0);
    else if (!solver->graph->truncated && node->complete && !node->recursive
             && primitive_interface(summary) && !summary->c_local_repeated_allocation
             && local_graph_complete(summary)) {
        /* Count every constructor site of the admitted proof fragment, not just
           the sites visited by abstract interpretation. Any unexplained observed
           allocation invalidates the estimate rather than disappearing from it. */
        const node_t *body = get_node_child(summary->function, 1);
        budget_t local = syntax_sites(body, false, 0);
        if (local.known && summary->c_local_allocation_sites <= local.count)
            result = add(local, body_budget(solver, node, body, depth + 1));
    }
    solver->memo[node->id] = result;
    solver->state[node->id] = 2;
    return result;
}

void analyze_native_cycle_budgets(function_call_graph_t *graph) {
    solver_t solver = {
        .graph = graph,
        .memo = alloc_zeroed_from_arena(graph->arena, (graph->count + 1) * sizeof(budget_t)),
        .state = alloc_zeroed_from_arena(graph->arena, graph->count + 1)};
    for (function_call_graph_node_t *node = graph->head; node; node = node->next) {
        budget_t result = solve(&solver, node, 0);
        function_summary_t *summary = node->summary;
        summary->c_cycle_budget_report =
            summary->c_local_cycles.observed
            || (summary->has_calls && summary->c_support != FUNCTION_C_SUPPORTED);
        summary->c_cycle_budget_known = result.known;
        summary->c_cycle_budget = result.count;
    }
}
