/** @file c_body.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Bounded body proofs and static numeric call dependencies.
 */
#include "c_body.h"

#include "abstract_state.h"
#include "builtins/registry.h"
#include "c_storage.h"
#include "codegen/c_string_methods.h"
#include "codegen/c_switch.h"
#include "function_return.h"
#include "graph/expression.h"
#include "graph/loop.h"
#include "graph/replacement.h"
#include "graph/variable.h"
#include "native_builtin.h"

/** @brief One local storage decision, shared by all paths of a signature. */
typedef struct c_binding_t {
    struct c_binding_t *next;
    const declarator_t *declaration;
    c_value_type_t type;
} c_binding_t;

bool c_body_node_supported(const node_t *node, const c_expression_context_t *context) {
    if (!context || !context->graph || !node)
        return false;
    if (is_expression(node->vtbl->type))
        return c_expression_type(context, node) != C_VALUE_UNKNOWN;
    return node->vtbl->can_generate_c_code && node->vtbl->can_generate_c_code(node, NULL, context);
}

bool c_body_falls_through(const node_t *node, const c_expression_context_t *context) {
    if (!node)
        return true;
    node = replacement_result(node);
    node_type_t type = node->vtbl->type;
    if (type == NODE_BREAK || type == NODE_CONTINUE || type == NODE_RETURN || type == NODE_THROW)
        return false;
    if (type == NODE_SWITCH)
        return c_switch_falls_through(node, context);
    if (type == NODE_STATEMENT_EXPRESSION)
        return c_body_falls_through(get_node_child(node, 0), context);
    if (is_statement_list(type)) {
        for (size_t i = 0; i < get_node_child_count(node); i++)
            if (!c_body_falls_through(get_node_child(node, i), context))
                return false;
    }
    if (type == NODE_IF_ELSE) {
        const lattice_element_t *value = c_expression_constant(context, get_node_child(node, 0));
        abstract_truth_t truth = value ? lattice_truth(value) : ABSTRACT_EITHER;
        if (truth == ABSTRACT_TRUE || truth == ABSTRACT_FALSE)
            return c_body_falls_through(get_node_child(node, truth == ABSTRACT_TRUE ? 1 : 2),
                                        context);
        return c_body_falls_through(get_node_child(node, 1), context)
               || c_body_falls_through(get_node_child(node, 2), context);
    }
    return true;
}

bool c_body_children(const node_t *node,
                     const lattice_element_t *value,
                     const c_expression_context_t *context) {
    if (!context || !context->graph)
        return false;
    if (is_loop_node(node)) {
        const node_t *body = get_node_child(node, 3);
        bool tail = c_body_falls_through(body, context) || loop_has_jump(node, true);
        return c_body_node_supported(get_node_child(node, 0), context)
               && c_body_node_supported(body, context)
               && (!tail || c_body_node_supported(get_node_child(node, 2), context))
               && ((node->vtbl->type == NODE_DO_WHILE && !tail)
                   || c_body_node_supported(get_node_child(node, 1), context));
    }
    for (size_t i = 0; i < get_node_child_count(node); i++) {
        const node_t *child = get_node_child(node, i);
        if (!c_body_node_supported(child, context))
            return false;
        if (is_statement_list(node->vtbl->type) && !c_body_falls_through(child, context))
            break;
    }
    return true;
}

bool c_local_binding(const c_expression_context_t *context,
                     const declarator_t *declaration,
                     c_value_type_t type) {
    if (!context || !context->graph || !declaration || declaration == get_builtin_declarator())
        return false;
    const c_storage_binding_t *storage = c_storage_find(context->storage, declaration);
    if (storage && storage->saw_null)
        return !storage->invalid && c_argument_accepts(storage->type, type);
    if (type != C_VALUE_INT64 && type != C_VALUE_DOUBLE && type != C_VALUE_BOOL
        && type != C_VALUE_STRING && type != C_VALUE_CHAR && type != C_VALUE_NUMERIC)
        return false;
    const node_t *owner = declaration->base.parent;
    while (owner && owner->vtbl->type != NODE_FUNCTION_OBJECT)
        owner = owner->parent;
    if (owner != context->summary->function)
        return false;
    for (const c_binding_t *binding = *context->bindings; binding; binding = binding->next) {
        if (binding->declaration == declaration)
            return binding->type == type;
    }
    c_binding_t *binding = alloc_from_arena(context->arena, sizeof(*binding));
    *binding = (c_binding_t){.next = *context->bindings, .declaration = declaration, .type = type};
    *context->bindings = binding;
    return true;
}

bool c_parameter_binding(const c_expression_context_t *context,
                         const declarator_t *declaration,
                         c_value_type_t type) {
    if (!c_is_nullable(type))
        return c_local_binding(context, declaration, type);
    if (!context || !context->graph || !declaration)
        return false;
    const node_t *parameters = get_node_child(context->summary->function, 0);
    bool formal = false;
    for (size_t i = 0; i < context->summary->parameter_count; ++i)
        if (get_node_child(parameters, i) == &declaration->base
            && classify_c_parameter(context->summary->parameter_types[i]) == type)
            formal = true;
    if (!formal)
        return false;
    for (const c_binding_t *binding = *context->bindings; binding; binding = binding->next)
        if (binding->declaration == declaration)
            return binding->type == type;
    c_binding_t *binding = alloc_from_arena(context->arena, sizeof(*binding));
    *binding = (c_binding_t){.next = *context->bindings, .declaration = declaration, .type = type};
    *context->bindings = binding;
    return true;
}

bool c_read_binding(const c_expression_context_t *context,
                    const declarator_t *declaration,
                    const lattice_element_t *value) {
    if (!context || !context->graph || !value)
        return false;
    const c_storage_binding_t *storage = c_storage_find(context->storage, declaration);
    if (storage && storage->saw_null)
        return !storage->invalid && c_is_nullable(storage->type)
               && function_summary_type_covers(storage->domain, function_summary_type(value));
    return c_parameter_binding(context, declaration, classify_c_parameter(value));
}

/** @brief Check a candidate without using its current (iteratively solved) body flag. */
static bool candidate_matches(const function_summary_t *s,
                              const node_t *function,
                              const lattice_element_t *const *args,
                              size_t count,
                              const c_expression_context_t *context,
                              bool *exact) {
    if (s->function != function || count < s->parameter_count || s->status != FUNCTION_ANALYZED
        || (s->effects & ~context->summary->effects) || (s->effects & ~FUNCTION_EFFECT_OUTPUT)
        || !c_result_supported(classify_c_result(s->return_type)))
        return false;
    *exact = true;
    for (size_t i = 0; i < s->parameter_count; ++i) {
        const lattice_element_t *formal = s->parameter_types[i];
        const lattice_element_t *actual = function_summary_type(args[i]);
        c_value_type_t type = classify_c_parameter(formal);
        if (!c_parameter_supported(type))
            return false;
        if (formal != actual) {
            *exact = false;
            /* Preserve the historical exact-only numeric proof. A nullable formal
               is the only new covered fallback; its wrapping is explicit. */
            if (!c_is_nullable(type) || !function_summary_type_covers(formal, actual)
                || !c_argument_accepts(type, classify_c_result(actual)))
                return false;
        }
    }
    return true;
}

static bool signature_covers(const function_summary_t *broader,
                             const function_summary_t *narrower) {
    for (size_t i = 0; i < broader->parameter_count; ++i)
        if (!function_summary_type_covers(broader->parameter_types[i],
                                          narrower->parameter_types[i]))
            return false;
    return true;
}

/** @brief Exact canonical signatures, otherwise a unique most-specific nullable fallback. */
static function_summary_t *call_target(const node_t *site,
                                       const lattice_element_t *const *args,
                                       size_t count,
                                       const c_expression_context_t *context) {
    const node_t *function = resolve_immutable_function(get_node_child(site, 0));
    if (!function)
        return NULL;
    function_summary_t *fallback = NULL;
    for (function_call_graph_node_t *node = context->graph->head; node; node = node->next) {
        function_summary_t *s = node->summary;
        bool exact;
        if (!candidate_matches(s, function, args, count, context, &exact))
            continue;
        if (exact)
            return s;
        if (!fallback || signature_covers(fallback, s))
            fallback = s;
    }
    if (fallback)
        for (function_call_graph_node_t *node = context->graph->head; node; node = node->next) {
            bool exact;
            function_summary_t *s = node->summary;
            if (s != fallback && candidate_matches(s, function, args, count, context, &exact)
                && !signature_covers(s, fallback))
                return NULL;
        }
    return fallback;
}

const lattice_element_t *interpret_c_call(const node_t *site,
                                          const lattice_element_t *const *args,
                                          size_t count,
                                          abstract_state_t *state) {
    c_expression_context_t *context = state->c_expressions;
    if (count) {
        const builtin_function_t *builtin = resolve_native_builtin(get_node_child(site, 0));
        if (builtin && count >= builtin->min_args)
            return builtin->interpret(state, args, count);
    }
    function_summary_t *target = call_target(site, args, count, context);
    c_call_t *call = alloc_from_arena(context->arena, sizeof(*call));
    *call = (c_call_t){.next = context->calls, .site = site, .target = target};
    context->calls = call;
    if (!target) {
        *state->type_analysis_incomplete = true;
        forget_unknown_call_values(state, site);
        return make_top_element();
    }
    /* Admitted calls cannot mutate caller bindings; return domains carry no concrete-call facts. */
    return target->return_type;
}

bool c_call_supported(const node_t *site, const c_expression_context_t *context) {
    if (!context || !context->graph)
        return false;
    const builtin_function_t *method = resolve_native_string_method(site, context);
    if (!method)
        method = resolve_native_builtin(get_node_child(site, 0));
    if (is_native_string_method(method))
        return c_string_method_supported(site, method, context);
    bool found = false;
    if (get_node_child_count(site) >= 2) {
        const builtin_function_t *builtin = resolve_native_builtin(get_node_child(site, 0));
        if (builtin) {
            c_value_type_t type = c_expression_type(context, get_node_child(site, 1));
            if (builtin == &builtin_println)
                found = type == C_VALUE_INT64;
            else
                found =
                    type == C_VALUE_INT64 || type == C_VALUE_DOUBLE || type == C_VALUE_CHAR
                    || (builtin == &builtin_str && (type == C_VALUE_STRING || type == C_VALUE_BOOL))
                    || (builtin == &builtin_int && type == C_VALUE_BOOL);
        }
    }
    for (const c_call_t *call = context->calls; call; call = call->next) {
        if (call->site != site)
            continue;
        found = true;
        if (!call->target || call->target->c_support != FUNCTION_C_SUPPORTED)
            return false;
    }
    for (size_t i = 1; i < get_node_child_count(site); i++) {
        c_value_type_t actual = c_expression_type(context, get_node_child(site, i));
        if (actual == C_VALUE_UNKNOWN)
            return false;
        for (const c_call_t *call = context->calls; call; call = call->next) {
            if (call->site != site || !call->target)
                continue;
            if (i <= call->target->parameter_count) {
                if (!c_argument_accepts(classify_c_parameter(call->target->parameter_types[i - 1]),
                                        actual))
                    return false;
            } else if (c_is_nullable(actual) || actual == C_VALUE_NULL) {
                /* The hidden argument vector must not invent an untyped slot. */
                return false;
            }
        }
        if (resolve_native_builtin(get_node_child(site, 0))
            && (c_is_nullable(actual) || actual == C_VALUE_NULL))
            return false;
    }
    return found;
}

/** @brief Owns fresh facts for one evaluation; parameter storage has a fixed representation. */
static c_expression_context_t
make_context(function_call_graph_t *graph, function_summary_t *summary, c_binding_t **bindings) {
    c_expression_context_t context = {.arena = graph->arena,
                                      .graph = graph,
                                      .summary = summary,
                                      .bindings = bindings};
    const node_t *parameters = get_node_child(summary->function, 0);
    for (size_t i = 0; i < summary->parameter_count; i++)
        c_parameter_binding(&context,
                            (const declarator_t *)get_node_child(parameters, i),
                            classify_c_parameter(summary->parameter_types[i]));
    return context;
}

/** @brief Only improves previously unknown returns using already proven call signatures. */
static bool refine_returns(function_call_graph_t *graph, size_t max_iterations) {
    for (size_t iteration = 0; iteration < max_iterations; iteration++) {
        bool changed = false;
        for (function_call_graph_node_t *node = graph->head; node; node = node->next) {
            function_summary_t *s = node->summary;
            if (s->return_type->type != LATTICE_TOP || (s->effects & ~FUNCTION_EFFECT_OUTPUT))
                continue;
            c_binding_t *bindings = NULL;
            c_expression_context_t context = make_context(graph, s, &bindings);
            bool incomplete = false;
            const lattice_element_t *value =
                evaluate_function_c_signature(s, &context, &incomplete);
            if (!incomplete && c_result_supported(classify_c_result(value))) {
                s->return_type = value;
                s->status = FUNCTION_ANALYZED;
                changed = true;
            }
        }
        if (!changed)
            return true;
    }
    return false;
}

/** @brief Checks reachable syntax against generic signature proofs. */
static bool
check_body(function_call_graph_t *graph, function_summary_t *summary, bool collect_ownership) {
    c_binding_t *bindings = NULL;
    c_expression_context_t context = make_context(graph, summary, &bindings);
    bool incomplete = false;
    context.collect_storage = true;
    const lattice_element_t *result = evaluate_function_c_signature(summary, &context, &incomplete);
    bool nullable = c_storage_freeze(&context);
    const c_storage_binding_t *storage = context.storage;
    if (nullable) {
        /* Re-evaluate pointwise read proofs with the final write domain, never
           a physical type chosen from whichever path happened to be visited first. */
        bindings = NULL;
        context = make_context(graph, summary, &bindings);
        context.storage = storage;
        incomplete = false;
        result = evaluate_function_c_signature(summary, &context, &incomplete);
    }
    summary->c_storage = storage;
    summary->c_expressions = context.head;
    summary->c_calls = context.calls;
    if (collect_ownership) {
        summary->c_local_cycles = (native_cycle_evidence_t){0};
        summary->c_local_allocation_sites = 0;
        summary->c_local_repeated_allocation = false;
    }
    if (collect_ownership && native_ownership_relevant(&context)) {
        summary->c_ownership = NULL;
        summary->c_ownership_inconclusive = true;
        if (!incomplete && summary->status == FUNCTION_ANALYZED) {
            /* The supplemental pass may need additional ownership loop convergence.
               Its expression/type facts never replace the ordinary lowering proof. */
            c_binding_t *ownership_bindings = NULL;
            c_expression_context_t ownership = make_context(graph, summary, &ownership_bindings);
            ownership.storage = storage;
            ownership.collect_ownership = true;
            bool ownership_incomplete = false;
            evaluate_function_c_signature(summary, &ownership, &ownership_incomplete);
            summary->c_ownership_inconclusive =
                ownership.ownership_limited || ownership_incomplete || !ownership.ownership_head;
            summary->c_ownership =
                summary->c_ownership_inconclusive ? NULL : ownership.ownership_head;
            summary->c_local_cycles = ownership.local_cycles;
            summary->c_local_allocation_sites = ownership.cycle_allocation_count;
            summary->c_local_repeated_allocation = ownership.cycle_repeated_allocation;
            summary->c_local_cycles.unknown |= ownership.ownership_limited || ownership_incomplete;
        }
    } else if (collect_ownership) {
        summary->c_ownership = NULL;
        summary->c_ownership_inconclusive = false;
    }
    return !incomplete && result->type == summary->return_type->type
           && classify_c_result(result) == classify_c_result(summary->return_type)
           && c_body_node_supported(get_node_child(summary->function, 1), &context);
}

void analyze_function_c_bodies(function_call_graph_t *graph, size_t max_iterations) {
    bool ready = !graph->truncated && refine_returns(graph, max_iterations);
    for (function_call_graph_node_t *node = graph->head; node; node = node->next) {
        check_function_c_contract(node->summary);
        node->summary->c_calls = NULL;
        if (!ready) {
            node->summary->c_expressions = NULL;
            node->summary->c_storage = NULL;
            node->summary->c_local_cycles = (native_cycle_evidence_t){0};
            node->summary->c_local_allocation_sites = 0;
            node->summary->c_local_repeated_allocation = false;
            node->summary->c_ownership = NULL;
            c_expression_context_t unavailable = {.summary = node->summary};
            node->summary->c_ownership_inconclusive = native_ownership_relevant(&unavailable);
        }
        if (ready && node->summary->c_blockers == C_BLOCKER_BODY)
            node->summary->c_support = FUNCTION_C_SUPPORTED;
    }
    bool stable = false;
    if (ready) {
        for (size_t iteration = 0; iteration < max_iterations; iteration++) {
            bool changed = false;
            for (function_call_graph_node_t *node = graph->head; node; node = node->next) {
                function_summary_t *s = node->summary;
                if (s->c_support == FUNCTION_C_SUPPORTED && !check_body(graph, s, false)) {
                    s->c_support = FUNCTION_C_UNKNOWN;
                    changed = true;
                }
            }
            if (!changed) {
                stable = true;
                break;
            }
        }
    }
    for (function_call_graph_node_t *node = graph->head; node; node = node->next) {
        function_summary_t *s = node->summary;
        if (!stable && s->c_support == FUNCTION_C_SUPPORTED)
            s->c_support = FUNCTION_C_UNKNOWN;
        if (s->c_support == FUNCTION_C_SUPPORTED)
            s->c_blockers &= ~C_BLOCKER_BODY;
    }
    /* Publish expressions only after tentative recursive assumptions are settled. */
    if (ready) {
        for (function_call_graph_node_t *node = graph->head; node; node = node->next)
            check_body(graph, node->summary, true);
    }
}
