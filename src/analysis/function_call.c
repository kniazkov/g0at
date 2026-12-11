/** @file function_call.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Bounded, context-sensitive interpretation of function calls.
 */
#include "function_call.h"

#include "access.h"
#include "builtins/registry.h"
#include "closure.h"
#include "function_summary.h"
#include "function_targets.h"
#include "graph/declarations.h"
#include "graph/expression.h"
#include "graph/member_access.h"
#include "graph/node.h"
#include "graph/statement.h"
#include "model/builtin_function.h"
#include "module_interface.h"

/** @brief Arena-owned identity; exit states live only while the invocation is active. */
typedef struct abstract_call_frame_t {
    struct abstract_call_frame_t *parent;
    node_t *function;
    abstract_state_t *exits;
    const closure_environment_t *captures;
    const node_t *returned_body;
    const closure_environment_t *returned_environment;
} abstract_call_frame_t;

const lattice_element_t *captured_scalar(const abstract_state_t *state, const declarator_t *decl) {
    return state->call_frame ? find_capture(state->call_frame->captures, decl) : NULL;
}

/** Consume both owned states, starting a new accumulator on the first path. */
static abstract_state_t *merge_exits(abstract_state_t *exits, abstract_state_t *branch) {
    if (!exits)
        return branch;
    abstract_state_t *merged = join_abstract_states(exits, branch);
    destroy_abstract_state(exits);
    destroy_abstract_state(branch);
    return merged;
}

void collect_abstract_return(abstract_state_t *state) {
    abstract_call_frame_t *frame = state->call_frame;
    if (!frame)
        return;
    abstract_state_t *exit = clone_abstract_state(state);
    /* A return can outlive a stack-local handler or loop in the callee. */
    exit->handler = NULL;
    exit->loop = NULL;
    exit->control_flow = FLOW_NORMAL;
    frame->exits = merge_exits(frame->exits, exit);
}

/** A call without an outer handler still needs a proof for each local try. */
static bool has_unmodeled_flow(const node_t *node) {
    if (node->vtbl->type == NODE_TRY_FINALLY)
        return true;
    if (node->vtbl->type == NODE_TRY_CATCH)
        return !supports_exception_flow(get_node_child(node, 0), true)
               || has_unmodeled_flow(get_node_child(node, 1));
    if (node->vtbl->type == NODE_FUNCTION_OBJECT)
        return false;
    for (size_t i = 0; i < get_node_child_count(node); i++) {
        if (has_unmodeled_flow(get_node_child(node, i)))
            return true;
    }
    return false;
}

/** An unproven target may return or throw after arbitrary effects. */
static const lattice_element_t *opaque_call(abstract_state_t *caller) {
    forget_abstract_values(caller);
    if (caller->handler) {
        abstract_state_t *exception = clone_abstract_state(caller);
        collect_abstract_throw(exception, make_top_element());
        destroy_abstract_state(exception);
    }
    return make_top_element();
}

/** Project exceptional writes onto the caller before importing any normal exits.
 * Never leak the callee's locals, return accumulator or loop into the catch. */
static void propagate_exception(abstract_state_t *caller,
                                abstract_handler_t *thrown,
                                const node_t *function,
                                const closure_environment_t *captures) {
    if (!thrown->state)
        return;
    abstract_state_t *exception = clone_abstract_state(caller);
    leave_closure(captures, thrown->state, caller);
    apply_abstract_call_state(exception, thrown->state, function, false);
    collect_abstract_throw(exception, thrown->value);
    destroy_abstract_state(exception);
    destroy_abstract_state(thrown->state);
}

/** Arguments have already run. Branches share the call budget, but each starts with
 * the same bindings. Terminated paths contribute only declaration history. */
static const lattice_element_t *interpret_targets(const function_targets_t *targets,
                                                  const lattice_element_t *const *args,
                                                  size_t count,
                                                  abstract_state_t *caller) {
    const lattice_element_t *result = make_bottom_element();
    abstract_state_t *joined = NULL;
    for (size_t i = 0; i < targets->count; ++i) {
        abstract_state_t *branch = clone_abstract_state(caller);
        const lattice_element_t *value =
            interpret_function_call(&targets->items[i]->base, args, count, branch);
        if (branch->control_flow == FLOW_NORMAL)
            result = lattice_join(caller->arena, result, value);
        joined = merge_exits(joined, branch);
    }
    abstract_state_t previous = *caller;
    *caller = *joined;
    *joined = previous;
    destroy_abstract_state(joined);
    return result;
}

const lattice_element_t *
interpret_call_with_arguments(const node_t *site,
                              const lattice_element_t *function,
                              const lattice_element_t *const *args,
                              size_t count,
                              abstract_state_t *caller,
                              const allocation_identity_t *const *identities) {
    if (caller->control_flow != FLOW_NORMAL)
        return make_bottom_element();
    for (size_t i = 0; i < count; i++) {
        if (args[i]->type == LATTICE_BOTTOM) {
            caller->control_flow = FLOW_UNREACHABLE;
            return make_bottom_element();
        }
    }
    if (caller->handler && function->type != LATTICE_FUNCTION_SET
        && (function->type != LATTICE_KNOWN_FUNCTION
            || !((const known_function_element_t *)function)->node))
        return opaque_call(caller);
    if (function->type == LATTICE_KNOWN_FUNCTION
        && ((const known_function_element_t *)function)->imported)
        return interpret_imported_call(((const known_function_element_t *)function)->imported,
                                       args,
                                       count,
                                       caller,
                                       NULL);
    /* Call dependencies are not solved by the initial return-type pass. */
    if (caller->type_analysis_incomplete) {
        *caller->type_analysis_incomplete = true;
        forget_unknown_call_values(caller, site);
        return make_top_element();
    }
    if (function->type == LATTICE_FUNCTION_SET) {
        const lattice_element_t *result =
            interpret_targets((const function_targets_t *)function, args, count, caller);
        if (site && caller->control_flow == FLOW_NORMAL)
            collect_joined_abstract_state(caller, site);
        return result;
    }
    if (function->type != LATTICE_KNOWN_FUNCTION) {
        if (lattice_may_dispatch_operator(function) || function->type == LATTICE_FUNCTION)
            forget_unknown_call_values(caller, site);
        return make_top_element();
    }
    const known_function_element_t *known = (const known_function_element_t *)function;
    if (known->builtin) {
        const builtin_function_t *builtin = known->builtin;
        if (count < builtin->min_args) {
            caller->control_flow = FLOW_UNREACHABLE;
            return make_bottom_element();
        }
        if (builtin == &builtin_spawn) {
            /* A callback starts later, not as an inline call in the creator's state.
               Register its type signature, but never import synchronous effects. */
            caller->concurrent_bindings = true;
            if (!caller->signatures_frozen && count && args[0]->type == LATTICE_KNOWN_FUNCTION) {
                const known_function_element_t *callback =
                    (const known_function_element_t *)args[0];
                if (callback->node)
                    register_function_specialization(get_function_summaries(callback->node),
                                                     args + 1,
                                                     count - 1);
            }
        }
        if (builtin->effects & BUILTIN_EFFECT_BINDINGS)
            forget_abstract_values(caller);
        const lattice_element_t *value = builtin->interpret(caller, args, count);
        if (value->type == LATTICE_BOTTOM)
            caller->control_flow = FLOW_UNREACHABLE;
        return value;
    }
    if (!caller->signatures_frozen)
        register_function_specialization(get_function_summaries(known->node), args, count);
    bool owner_active = known->owner == NULL;
    bool recursive = false;
    size_t depth = 0;
    for (abstract_call_frame_t *p = caller->call_frame; p; p = p->parent) {
        owner_active |= p == known->owner;
        recursive |= p->function == known->node;
        depth++;
    }
    node_t *body = get_node_child(known->node, 1);
    const closure_environment_t *captures = NULL;
    if (!owner_active && !caller->concurrent_bindings && known->owner->returned_body == known->node)
        captures = known->owner->returned_environment;
    if ((!owner_active && !captures) || recursive || depth >= 32 || !*caller->call_budget
        || (caller->handler ? !supports_exception_flow(body, true) : has_unmodeled_flow(body)))
        return opaque_call(caller);
    --*caller->call_budget;
    abstract_call_frame_t *frame = alloc_zeroed_from_arena(caller->arena, sizeof(*frame));
    frame->parent = caller->call_frame;
    frame->function = known->node;
    frame->captures = captures;
    abstract_state_t *state = clone_abstract_state(caller);
    if (!enter_closure(captures, state)) {
        destroy_abstract_state(state);
        return opaque_call(caller);
    }
    abstract_handler_t thrown = {0};
    state->handler = caller->handler ? &thrown : NULL;
    state->loop = NULL;
    reset_abstract_call_locals(state, known->node);
    state->call_frame = frame;
    const lattice_element_t *result = make_bottom_element();
    state->return_value = &result;
    node_t *parameters = get_node_child(known->node, 0);
    for (size_t i = 0; i < get_node_child_count(parameters); i++) {
        const declarator_t *parameter = (const declarator_t *)get_node_child(parameters, i);
        set_in_abstract_state(state, parameter, i < count ? args[i] : make_null_element());
        if (identities && i < count && identities[i])
            record_binding_identity(state, parameter, identities[i]);
    }
    for (size_t i = 0; i < get_node_child_count(body) && state->control_flow == FLOW_NORMAL; i++)
        state = execute_node(get_node_child(body, i), state, caller->arena);
    if (state->control_flow == FLOW_NORMAL) {
        result = lattice_join(caller->arena, result, make_null_element());
        collect_abstract_return(state);
    }
    propagate_exception(caller, &thrown, known->node, captures);
    if (frame->exits) {
        if (result->type == LATTICE_KNOWN_FUNCTION) {
            const known_function_element_t *returned = (const known_function_element_t *)result;
            if (returned->owner == frame) {
                frame->returned_body = returned->node;
                frame->returned_environment =
                    capture_environment(known->node, returned->node, frame->exits);
            }
        }
        /* Keep observations from terminated paths without importing their current facts. */
        state->control_flow = FLOW_UNREACHABLE;
        abstract_state_t *merged = join_abstract_states(state, frame->exits);
        leave_closure(captures, merged, caller);
        apply_abstract_call_state(caller, merged, known->node, identities != NULL);
        destroy_abstract_state(merged);
        destroy_abstract_state(frame->exits);
        frame->exits = NULL;
    } else {
        /* No normal exit: retain observed summaries, but stop the caller's path. */
        apply_abstract_call_state(caller, state, known->node, false);
        caller->control_flow = FLOW_UNREACHABLE;
    }
    destroy_abstract_state(state);
    return result;
}

const lattice_element_t *interpret_function_call(const lattice_element_t *function,
                                                 const lattice_element_t *const *args,
                                                 size_t count,
                                                 abstract_state_t *caller) {
    return interpret_call_with_arguments(NULL, function, args, count, caller, NULL);
}

const lattice_element_t *apply_setter_writes(const lattice_element_t *callee,
                                             const allocation_identity_t *const *identities,
                                             size_t count,
                                             abstract_state_t *state) {
    const function_summary_set_t *set =
        get_function_summaries(((const known_function_element_t *)callee)->node);
    for (size_t i = 0; i < set->field_write_count; ++i) {
        const parameter_field_write_t *write = &set->field_writes[i];
        const allocation_identity_t *id =
            write->parameter_index < count ? identities[write->parameter_index] : NULL;
        const node_t *target = (const node_t *)write->member;
        const declarator_t *field =
            id ? readable_own_field(id->site, target, write->member->name) : NULL;
        if (!field || field->base.vtbl->type != NODE_VARIABLE_DECLARATOR) {
            forget_abstract_values(state);
            return make_top_element();
        }
        set_in_abstract_state_at(state,
                                 field,
                                 calculate_node((node_t *)write->literal, state, state->arena),
                                 target->parent);
    }
    return make_null_element();
}
