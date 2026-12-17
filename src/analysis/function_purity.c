/** @file function_purity.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Monotone effect propagation over known call dependencies.
 */
#include "codegen/c_native.h"
#include "codegen/c_string_methods.h"
#include "function_call_graph.h"
#include "function_effects.h"
#include "graph/declarations.h"
#include "native_builtin.h"

/** @brief Immutable binding reads are stable; the direct capture log retains them. */
static uint32_t own_effects(const function_summary_t *summary) {
    uint32_t effects = summary->direct_effects;
    bool read = false, mutable_read = false;
    for (const function_capture_t *capture = summary->captures; capture; capture = capture->next) {
        if (!(capture->access & FUNCTION_CAPTURE_READ))
            continue;
        read = true;
        const builtin_function_t *builtin = capture_stable_builtin(summary, capture);
        if (builtin
            && (builtin->effects == BUILTIN_EFFECT_OUTPUT || c_native_builtin_supported(builtin)))
            continue;
        mutable_read |= !capture->declarator || capture->declarator == get_builtin_declarator()
                        || capture->declarator->base.vtbl->type != NODE_CONSTANT_DECLARATOR;
    }
    if (read && !mutable_read)
        effects &= ~FUNCTION_EFFECT_EXTERNAL_READ;
    return effects;
}

/** Only a total, constant condition in the generic signature can exclude an arm.
 * Missing graph edges or a single observed argument are not reachability proofs. */
static bool excluded_arm(const function_summary_t *summary, const node_t *site) {
    if (!summary->operator_proofs_complete)
        return false;
    c_expression_context_t proof = {.head = summary->c_expressions};
    for (const node_t *child = site; child && child->parent != summary->function;
         child = child->parent) {
        const node_t *parent = child->parent;
        if (!parent
            || (parent->vtbl->type != NODE_IF_ELSE && parent->vtbl->type != NODE_CONDITIONAL))
            continue;
        const lattice_element_t *value = c_expression_constant(&proof, get_node_child(parent, 0));
        abstract_truth_t truth = value ? lattice_truth(value) : ABSTRACT_EITHER;
        if ((truth == ABSTRACT_TRUE && child == get_node_child(parent, 2))
            || (truth == ABSTRACT_FALSE && child == get_node_child(parent, 1)))
            return true;
    }
    return false;
}

/** @brief Every potentially reachable call needs coverage; a missing edge is not evidence of
 * purity. */
static uint32_t called_effects(const function_call_graph_node_t *node) {
    uint32_t effects = FUNCTION_EFFECT_NONE;
    const function_summary_t *summary = node->summary;
    if (summary->has_calls && !summary->effect_calls)
        effects |= FUNCTION_EFFECT_UNKNOWN;
    for (const function_effect_call_t *call = summary->effect_calls; call; call = call->next) {
        c_expression_context_t proof = {.head = summary->c_expressions};
        if (excluded_arm(summary, call->site))
            continue;
        const builtin_function_t *builtin = resolve_stable_builtin(get_node_child(call->site, 0));
        if (builtin && builtin->effects == BUILTIN_EFFECT_OUTPUT) {
            effects |= FUNCTION_EFFECT_OUTPUT;
            continue;
        }
        if (c_native_builtin_supported(builtin)
            || resolve_native_string_method(call->site, &proof) != NULL)
            continue;
        bool precise = false, discovered = false;
        for (const function_call_edge_t *edge = node->edges; edge; edge = edge->next)
            discovered |= edge->site == call->site;
        if (discovered && summary->operator_proofs_complete) {
            for (const c_call_t *target = summary->effect_targets; target; target = target->next) {
                if (target->site != call->site)
                    continue;
                precise = true;
                effects |= target->target ? target->target->effects : FUNCTION_EFFECT_UNKNOWN;
            }
        }
        /* Discovery can contain provisional broad profiles from before return solving.
           Replace them only with complete per-signature call-site coverage. */
        if (precise)
            continue;
        bool found = false;
        for (const function_call_edge_t *edge = node->edges; edge; edge = edge->next) {
            if (edge->site != call->site)
                continue;
            found = true;
            effects |= edge->kind == CALL_TARGET_USER && edge->target
                           ? edge->target->summary->effects
                       : edge->kind == CALL_TARGET_IMPORTED ? edge->imported_effects
                                                            : FUNCTION_EFFECT_UNKNOWN;
        }
        if (!found)
            effects |= FUNCTION_EFFECT_UNKNOWN;
    }
    return effects;
}

void propagate_function_effects(function_call_graph_t *graph, size_t max_iterations) {
    for (function_call_graph_node_t *node = graph->head; node; node = node->next)
        node->summary->effects = own_effects(node->summary);
    if (!graph->truncated) {
        for (size_t iteration = 0; iteration < max_iterations; iteration++) {
            bool changed = false;
            for (function_call_graph_node_t *node = graph->head; node; node = node->next) {
                uint32_t effects = node->summary->effects | called_effects(node);
                changed |= effects != node->summary->effects;
                node->summary->effects = effects;
            }
            if (!changed)
                return;
        }
    }
    /* Never expose a partial propagation as a proof. */
    for (function_call_graph_node_t *node = graph->head; node; node = node->next)
        node->summary->effects |= FUNCTION_EFFECT_UNKNOWN;
}
