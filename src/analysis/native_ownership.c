/** @file native_ownership.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Conservative lexical ownership of strings and flat composites.
 */
#include "native_ownership.h"

#include "abstract_state.h"
#include "builtins/registry.h"
#include "c_expression.h"
#include "c_storage.h"
#include "codegen/c_string_methods.h"
#include "graph/variable.h"
#include "native_builtin.h"

static native_ownership_fact_t unknown(void) {
    return (native_ownership_fact_t){.kind = NATIVE_OWNERSHIP_UNKNOWN};
}

static native_ownership_fact_t no_storage(void) {
    return (native_ownership_fact_t){.kind = NATIVE_OWNERSHIP_NONE,
                                     .origin = NATIVE_OWNERSHIP_ORIGIN_ABSENT};
}

bool native_ownership_active(const abstract_state_t *state) {
    return state && state->c_expressions && state->c_expressions->collect_ownership
           && !state->c_expressions->ownership_limited;
}

static bool reference_domain(const lattice_element_t *value) {
    if (!value)
        return false;
    if (value->type == LATTICE_NULLABLE)
        value = ((const nullable_element_t *)value)->non_null;
    return is_string_lattice_element(value) || is_array_lattice_element(value)
           || is_user_defined_object_lattice_element(value);
}

bool native_ownership_relevant(const c_expression_context_t *context) {
    if (reference_domain(context->summary->return_type))
        return true;
    for (size_t i = 0; i < context->summary->parameter_count; ++i)
        if (reference_domain(context->summary->parameter_types[i]))
            return true;
    for (const c_expression_proof_t *proof = context->head; proof; proof = proof->next) {
        node_type_t type = proof->node->vtbl->type;
        if (proof->value_type == C_VALUE_STRING || proof->value_type == C_VALUE_NULLABLE_STRING
            || type == NODE_ARRAY || type == NODE_BYTE_ARRAY || type == NODE_INHERITANCE
            || (type == NODE_STATEMENT_LIST && proof->node->parent
                && proof->node->parent->vtbl->type != NODE_STATEMENT_EXPRESSION))
            return true;
    }
    return false;
}

static const node_t *owner(const node_t *node) {
    while (node && node->vtbl->type != NODE_FUNCTION_OBJECT)
        node = node->parent;
    return node;
}

static bool block_statement(const node_t *node) {
    return node->vtbl->type == NODE_STATEMENT_LIST && node->parent
           && node->parent->vtbl->type == NODE_STATEMENT_EXPRESSION;
}

/** @brief Flat scalar values cannot contain another dynamically owned reference. */
static bool flat_scalar(const node_t *node, const c_expression_context_t *context) {
    while (node->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        node = get_node_child(node, 0);
    switch (node->vtbl->type) {
        case NODE_NULL:
        case NODE_TRUE:
        case NODE_FALSE:
        case NODE_INTEGER:
        case NODE_REAL:
        case NODE_CHARACTER:
        case NODE_STATIC_STRING:
            return true;
        case NODE_VARIABLE: {
            const variable_t *variable = (const variable_t *)node;
            if (variable->dynamic_lookup)
                return false;
            c_value_type_t type = c_expression_type(context, node);
            return type == C_VALUE_INT64 || type == C_VALUE_DOUBLE || type == C_VALUE_NUMERIC
                   || type == C_VALUE_BOOL || type == C_VALUE_CHAR || type == C_VALUE_NULL;
        }
        default:
            return false;
    }
}

/** @brief Only constructor declarations with flat, nonescaping initializers are admitted. */
static bool flat_object(const node_t *node, const c_expression_context_t *context) {
    if (!node || node->vtbl->type != NODE_STATEMENT_LIST || block_statement(node)
        || (node->parent && node->parent->vtbl->type == NODE_INHERITANCE))
        return false;
    for (size_t i = 0; i < get_node_child_count(node); ++i) {
        const node_t *statement = get_node_child(node, i);
        if (statement->vtbl->type != NODE_VARIABLE_DECLARATION
            && statement->vtbl->type != NODE_CONSTANT_DECLARATION)
            return false;
        for (size_t j = 0; j < get_node_child_count(statement); ++j) {
            const node_t *field = get_node_child(statement, j);
            const node_t *initial = get_node_child(field, 0);
            if (initial && !flat_scalar(initial, context))
                return false;
        }
    }
    return true;
}

static bool flat_array(const node_t *node, const c_expression_context_t *context) {
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        if (!flat_scalar(get_node_child(node, i), context))
            return false;
    return true;
}

static const node_t *scope(const node_t *node) {
    for (; node && node->vtbl->type != NODE_FUNCTION_OBJECT; node = node->parent)
        if (node->vtbl->type == NODE_STATEMENT_LIST)
            return node;
    return NULL;
}

static bool lexical(const abstract_state_t *state, const declarator_t *decl) {
    if (!decl || decl == get_builtin_declarator()
        || owner(&decl->base) != state->c_expressions->summary->function)
        return false;
    /* An object constructor's declarations are fields, not ordinary local cells. */
    for (const node_t *node = &decl->base; node && node->vtbl->type != NODE_FUNCTION_OBJECT;
         node = node->parent)
        if (node->vtbl->type == NODE_STATEMENT_LIST && !block_statement(node))
            return false;
    return true;
}

/** A captured cell may outlive its local lexical aliases; no unique fact for it. */
static bool captured(const node_t *node, const declarator_t *decl, const node_t *function) {
    if (node->vtbl->type == NODE_VARIABLE && ((const variable_t *)node)->declarator == decl
        && owner(node) != function)
        return true;
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        if (captured(get_node_child(node, i), decl, function))
            return true;
    return false;
}

static native_ownership_fact_t lookup(const native_ownership_binding_t *bindings,
                                      const declarator_t *declaration) {
    for (; bindings; bindings = bindings->next)
        if (bindings->declaration == declaration)
            return bindings->fact;
    return (native_ownership_fact_t){0};
}

static bool same_fact(native_ownership_fact_t a, native_ownership_fact_t b) {
    return a.kind == b.kind && a.origin == b.origin && a.identity == b.identity;
}

/** @brief Persistent update preserves other path snapshots and removes neutral entries. */
static const native_ownership_binding_t *update(arena_t *arena,
                                                const native_ownership_binding_t *bindings,
                                                const declarator_t *decl,
                                                native_ownership_fact_t fact) {
    if (!bindings || bindings->declaration == decl) {
        if (bindings && same_fact(bindings->fact, fact))
            return bindings;
        if (!fact.kind)
            return bindings ? bindings->next : NULL;
        native_ownership_binding_t *entry = alloc_from_arena(arena, sizeof(*entry));
        *entry = (native_ownership_binding_t){.next = bindings ? bindings->next : NULL,
                                              .declaration = decl,
                                              .fact = fact};
        return entry;
    }
    const native_ownership_binding_t *next = update(arena, bindings->next, decl, fact);
    if (next == bindings->next)
        return bindings;
    native_ownership_binding_t *entry = alloc_from_arena(arena, sizeof(*entry));
    *entry = *bindings;
    entry->next = next;
    return entry;
}

static void set(abstract_state_t *state, const declarator_t *decl, native_ownership_fact_t fact) {
    if (!native_ownership_active(state))
        return;
    if (fact.kind && !lookup(state->ownership, decl).kind) {
        size_t count = 0;
        for (const native_ownership_binding_t *entry = state->ownership; entry; entry = entry->next)
            if (++count == 128) {
                /* Diagnostic budgets never affect ordinary C admission or publish partial facts. */
                state->c_expressions->ownership_limited = true;
                return;
            }
    }
    state->ownership = update(state->arena, state->ownership, decl, fact);
}

/** The two descriptors are aliases even when neither can mutate string contents. */
static native_ownership_fact_t effective(const abstract_state_t *state,
                                         native_ownership_fact_t fact) {
    if (!fact.identity || !(fact.kind & NATIVE_OWNERSHIP_EXCLUSIVE))
        return fact;
    size_t count = 0;
    for (const native_ownership_binding_t *entry = state->ownership; entry; entry = entry->next)
        if (entry->fact.identity == fact.identity && ++count > 1) {
            fact.kind = (fact.kind & ~NATIVE_OWNERSHIP_EXCLUSIVE) | NATIVE_OWNERSHIP_SHARED;
            break;
        }
    return fact;
}

static native_ownership_fact_t join_fact(native_ownership_fact_t a, native_ownership_fact_t b) {
    if (!a.kind || !b.kind || a.kind == NATIVE_OWNERSHIP_UNKNOWN
        || b.kind == NATIVE_OWNERSHIP_UNKNOWN)
        return unknown();
    /* An unknown identity cannot prove that two paths refer to the same allocation. */
    if (a.identity != b.identity && (a.identity || b.identity))
        return unknown();
    return (native_ownership_fact_t){
        .kind = a.kind | b.kind,
        .origin = a.origin == b.origin ? a.origin : NATIVE_OWNERSHIP_ORIGIN_UNKNOWN,
        .identity = a.identity};
}

static void event(abstract_state_t *state,
                  const node_t *node,
                  const declarator_t *decl,
                  bool write,
                  native_ownership_fact_t fact) {
    if (!native_ownership_active(state))
        return;
    c_expression_context_t *context = state->c_expressions;
    fact = effective(state, fact);
    /* Reports contain classifications and source positions, never allocation addresses. */
    fact.identity = NULL;
    for (native_ownership_event_t *item = context->ownership_head; item; item = item->next)
        if (item->node == node && item->declaration == decl && item->write == write) {
            item->fact = join_fact(item->fact, fact);
            return;
        }
    if (context->ownership_event_count == 1024) {
        context->ownership_limited = true;
        return;
    }
    ++context->ownership_event_count;
    native_ownership_event_t *item = alloc_zeroed_from_arena(state->arena, sizeof(*item));
    *item =
        (native_ownership_event_t){.node = node, .declaration = decl, .write = write, .fact = fact};
    if (context->ownership_tail)
        context->ownership_tail->next = item;
    else
        context->ownership_head = item;
    context->ownership_tail = item;
}

void native_ownership_reset_binding(abstract_state_t *state,
                                    const declarator_t *decl,
                                    const lattice_element_t *value) {
    if (!native_ownership_active(state) || state->ownership_explicit_write || !lexical(state, decl))
        return;
    native_ownership_fact_t old = lookup(state->ownership, decl);
    if (reference_domain(value) || value->type == LATTICE_TOP || value->type == LATTICE_NOT_NULL) {
        /* A generic write has no proved RHS identity. It may publish another alias. */
        native_ownership_invalidate(state);
        set(state, decl, unknown());
    } else if (old.kind
               || (value->type == LATTICE_NULL
                   && c_storage_type(state->c_expressions->storage, decl)
                          == C_VALUE_NULLABLE_STRING))
        set(state, decl, value->type == LATTICE_NULL ? no_storage() : (native_ownership_fact_t){0});
}

void native_ownership_seed_parameter(abstract_state_t *state,
                                     const declarator_t *decl,
                                     const lattice_element_t *value) {
    if (!native_ownership_active(state) || !reference_domain(value))
        return;
    native_ownership_fact_t fact = {.kind = NATIVE_OWNERSHIP_BORROWED,
                                    .origin = NATIVE_OWNERSHIP_ORIGIN_PARAMETER};
    if (value->type == LATTICE_NULLABLE)
        fact.kind |= NATIVE_OWNERSHIP_NONE;
    set(state, decl, fact);
    event(state, &decl->base, decl, true, fact);
}

void native_ownership_assign(abstract_state_t *state,
                             const declarator_t *decl,
                             const lattice_element_t *value,
                             const node_t *expression,
                             const node_t *write) {
    if (!native_ownership_active(state))
        return;
    if (!lexical(state, decl)) {
        /* A flat constructor's scalar fields cannot publish an existing owner.
           The object is still classified separately, never as a lexical cell. */
        if (decl && flat_object(scope(&decl->base), state->c_expressions)
            && (!expression || flat_scalar(expression, state->c_expressions)))
            return;
        native_ownership_invalidate(state);
        return;
    }
    native_ownership_fact_t prior = lookup(state->ownership, decl);
    bool absent =
        value->type == LATTICE_NULL
        && (prior.kind
            || c_storage_type(state->c_expressions->storage, decl) == C_VALUE_NULLABLE_STRING);
    bool uncertain = value->type == LATTICE_TOP || value->type == LATTICE_NOT_NULL;
    if (!reference_domain(value) && !absent && !uncertain) {
        if (prior.kind)
            set(state, decl, (native_ownership_fact_t){0});
        return;
    }
    native_ownership_fact_t fact = value->type == LATTICE_NULL ? no_storage() : unknown();
    if (reference_domain(value) && expression && state->ownership_last_node == expression
        && state->ownership_last.kind)
        fact = state->ownership_last;
    if (captured(state->c_expressions->summary->function,
                 decl,
                 state->c_expressions->summary->function))
        fact = unknown();
    /* An unknown stored value may alias any still-live owned descriptor. */
    if (fact.kind == NATIVE_OWNERSHIP_UNKNOWN)
        native_ownership_invalidate(state);
    set(state, decl, fact);
    if (expression && expression->parent
        && expression->parent->vtbl->type == NODE_SIMPLE_ASSIGNMENT)
        write = expression->parent;
    event(state, write, decl, true, fact);
}

void native_ownership_invalidate(abstract_state_t *state) {
    if (!native_ownership_active(state))
        return;
    /* Iterate the old immutable list while building a new conservative snapshot. */
    for (const native_ownership_binding_t *entry = state->ownership; entry; entry = entry->next)
        set(state, entry->declaration, unknown());
    state->ownership_last_node = NULL;
    state->ownership_last = unknown();
}

static bool nonempty_literal(const node_t *node) {
    while (node->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        node = get_node_child(node, 0);
    if (node->vtbl->type == NODE_CHARACTER)
        return true;
    if (node->vtbl->type != NODE_STATIC_STRING)
        return false;
    /* The evaluated literal's length is available through the string node API. */
    return get_node_data(node).text.length != 0;
}

static native_ownership_fact_t
fresh(abstract_state_t *state, const node_t *node, const lattice_element_t *value, bool nonempty) {
    if (value->type == LATTICE_STRING_CONSTANT) {
        if (!((const string_constant_element_t *)value)->value.length)
            return no_storage();
        nonempty = true;
    }
    native_ownership_identity_t *identity = alloc_from_arena(state->arena, sizeof(*identity));
    identity->site = node;
    return (native_ownership_fact_t){.kind = NATIVE_OWNERSHIP_EXCLUSIVE
                                             | (nonempty ? 0 : NATIVE_OWNERSHIP_NONE),
                                     .origin = NATIVE_OWNERSHIP_ORIGIN_ALLOCATION,
                                     .identity = identity};
}

void native_ownership_observe(abstract_state_t *state,
                              const node_t *node,
                              const lattice_element_t *value) {
    if (!native_ownership_active(state))
        return;
    c_expression_context_t *context = state->c_expressions;
    native_ownership_fact_t previous = state->ownership_last;
    const node_t *previous_node = state->ownership_last_node;
    native_ownership_fact_t fact = {0};
    bool forwarded_view = false;
    const declarator_t *decl = NULL;
    node_type_t type = node->vtbl->type;
    if (owner(node) != context->summary->function) {
        /* A deferred closure or another interpreted activation is not our lexical cell. */
        native_ownership_invalidate(state);
        return;
    }
    if (state->control_flow != FLOW_NORMAL) {
        state->ownership_last_node = NULL;
        state->ownership_last = unknown();
        return;
    }
    if (type == NODE_FUNCTION_CALL) {
        const builtin_function_t *builtin = resolve_native_builtin(get_node_child(node, 0));
        const builtin_function_t *method = resolve_native_string_method(node, context);
        if (builtin == &builtin_str && get_node_child_count(node) == 2
            && c_expression_type(context, node) == C_VALUE_STRING) {
            const node_t *arg = get_node_child(node, 1);
            if (c_expression_type(context, arg) == C_VALUE_STRING) {
                fact = previous_node == arg ? previous : unknown();
                forwarded_view = true;
            } else
                fact = fresh(state, node, value, true);
        } else if (method && c_string_method_supported(node, method, context)) {
            /* Every string-returning method currently copies a buffer, not a slice. */
            if (c_expression_type(context, node) == C_VALUE_STRING)
                fact = fresh(state, node, value, false);
        } else {
            /* No interprocedural ownership transfer is promised in this leaf. */
            native_ownership_invalidate(state);
        }
    } else if (block_statement(node)) {
        /* A statement-only lexical block cannot publish its discarded context. */
        for (const native_ownership_binding_t *entry = state->ownership; entry; entry = entry->next)
            if (scope(&entry->declaration->base) == node)
                set(state, entry->declaration, (native_ownership_fact_t){0});
        /* Its context is discarded, not a published composite expression. */
        state->ownership_last_node = node;
        state->ownership_last = (native_ownership_fact_t){0};
        return;
    } else if (type == NODE_BYTE_ARRAY || (type == NODE_ARRAY && flat_array(node, context))
               || (type == NODE_STATEMENT_LIST && flat_object(node, context))) {
        /* Even an empty array/object owns a container; empty string buffer rules do not apply. */
        fact = fresh(state, node, value, true);
    } else if (type == NODE_ARRAY || type == NODE_STATEMENT_LIST || type == NODE_INHERITANCE) {
        /* Nested references and prototype graphs require a separate edge proof. */
        native_ownership_invalidate(state);
    } else if ((type == NODE_MEMBER_ACCESS || type == NODE_INDEX_ACCESS)
               && c_expression_type(context, get_node_child(node, 0)) != C_VALUE_STRING) {
        /* No proof for an arbitrary field/element read, accessor or prototype yet. */
        native_ownership_invalidate(state);
    } else if (type == NODE_CONDITIONAL
               && (reference_domain(value) || value->type == LATTICE_TOP
                   || value->type == LATTICE_NOT_NULL)) {
        /* Selected values can alias the receiver on just one predecessor. */
        native_ownership_invalidate(state);
    } else if (type == NODE_COMPOUND_ASSIGNMENT
               || (type == NODE_SIMPLE_ASSIGNMENT
                   && get_node_child(node, 0)->vtbl->type != NODE_VARIABLE)) {
        native_ownership_invalidate(state);
    }
    if (reference_domain(value)) {
        if (type == NODE_STATIC_STRING)
            fact = (native_ownership_fact_t){.kind = NATIVE_OWNERSHIP_BORROWED,
                                             .origin = NATIVE_OWNERSHIP_ORIGIN_LITERAL};
        else if (type == NODE_VARIABLE) {
            const variable_t *variable = (const variable_t *)node;
            if (!variable->dynamic_lookup && lexical(state, variable->declarator)) {
                decl = variable->declarator;
                fact = lookup(state->ownership, decl);
            }
        } else if (type == NODE_EXPRESSION_PARENTHESIZED
                   && previous_node == get_node_child(node, 0))
            fact = previous;
        else if (type == NODE_SIMPLE_ASSIGNMENT
                 && get_node_child(node, 0)->vtbl->type == NODE_VARIABLE) {
            const variable_t *variable = (const variable_t *)get_node_child(node, 0);
            if (!variable->dynamic_lookup && lexical(state, variable->declarator))
                fact = lookup(state->ownership, variable->declarator);
        } else if (type == NODE_ADDITION && c_expression_type(context, node) == C_VALUE_STRING)
            fact = fresh(state,
                         node,
                         value,
                         nonempty_literal(get_node_child(node, 0))
                             || nonempty_literal(get_node_child(node, 1)));
        if (!fact.kind)
            fact = unknown();
        if (value->type != LATTICE_NULLABLE && fact.origin == NATIVE_OWNERSHIP_ORIGIN_PARAMETER)
            fact.kind &= ~NATIVE_OWNERSHIP_NONE;
        native_ownership_fact_t reported = fact;
        if (forwarded_view && fact.kind != NATIVE_OWNERSHIP_UNKNOWN
            && fact.kind != NATIVE_OWNERSHIP_NONE) {
            /* str(string) is a temporary view, not a new owner. Retain its
               underlying identity for the subsequent lexical assignment. */
            reported.kind = NATIVE_OWNERSHIP_BORROWED | (fact.kind & NATIVE_OWNERSHIP_NONE);
            reported.identity = NULL;
        }
        event(state, node, decl, false, reported);
    } else if (type == NODE_VARIABLE
               && (value->type == LATTICE_TOP || value->type == LATTICE_NOT_NULL)) {
        const variable_t *variable = (const variable_t *)node;
        if (!variable->dynamic_lookup && lexical(state, variable->declarator)
            && lookup(state->ownership, variable->declarator).kind) {
            fact = unknown();
            event(state, node, variable->declarator, false, fact);
        }
    } else if (value->type == LATTICE_NULL) {
        fact = no_storage();
        if (type == NODE_VARIABLE) {
            const variable_t *variable = (const variable_t *)node;
            if (!variable->dynamic_lookup && lexical(state, variable->declarator)
                && lookup(state->ownership, variable->declarator).kind)
                event(state, node, variable->declarator, false, fact);
        }
    }
    state->ownership_last_node = node;
    state->ownership_last = fact;
}

void native_ownership_join(abstract_state_t *result,
                           const abstract_state_t *left,
                           const abstract_state_t *right) {
    if (!native_ownership_active(result))
        return;
    if (left->control_flow != FLOW_NORMAL) {
        result->ownership = right->ownership;
        return;
    }
    if (right->control_flow != FLOW_NORMAL) {
        result->ownership = left->ownership;
        return;
    }
    for (const native_ownership_binding_t *entry = left->ownership; entry; entry = entry->next) {
        native_ownership_fact_t a = effective(left, entry->fact);
        native_ownership_fact_t b = effective(right, lookup(right->ownership, entry->declaration));
        set(result, entry->declaration, join_fact(a, b));
    }
    for (const native_ownership_binding_t *entry = right->ownership; entry; entry = entry->next)
        if (!lookup(left->ownership, entry->declaration).kind)
            set(result, entry->declaration, unknown());
}

bool native_ownership_equal(const abstract_state_t *a, const abstract_state_t *b) {
    if (!native_ownership_active(a))
        return true;
    for (const native_ownership_binding_t *entry = a->ownership; entry; entry = entry->next)
        if (!same_fact(entry->fact, lookup(b->ownership, entry->declaration)))
            return false;
    for (const native_ownership_binding_t *entry = b->ownership; entry; entry = entry->next)
        if (!lookup(a->ownership, entry->declaration).kind)
            return false;
    return true;
}

const gchar_t *native_ownership_kind_name(native_ownership_kind_t kind) {
    switch ((unsigned)kind) {
        case NATIVE_OWNERSHIP_NONE:
            return U"no-storage";
        case NATIVE_OWNERSHIP_BORROWED:
            return U"borrowed";
        case NATIVE_OWNERSHIP_EXCLUSIVE:
            return U"exclusive";
        case NATIVE_OWNERSHIP_SHARED:
            return U"shared";
        case NATIVE_OWNERSHIP_NONE | NATIVE_OWNERSHIP_BORROWED:
            return U"borrowed-or-absent";
        case NATIVE_OWNERSHIP_NONE | NATIVE_OWNERSHIP_EXCLUSIVE:
            return U"exclusive-or-empty";
        case NATIVE_OWNERSHIP_NONE | NATIVE_OWNERSHIP_SHARED:
            return U"shared-or-empty";
        case NATIVE_OWNERSHIP_EXCLUSIVE | NATIVE_OWNERSHIP_SHARED:
            return U"may-share";
        case NATIVE_OWNERSHIP_NONE | NATIVE_OWNERSHIP_EXCLUSIVE | NATIVE_OWNERSHIP_SHARED:
            return U"may-share-or-empty";
        default:
            return U"unknown";
    }
}

const gchar_t *native_ownership_origin_name(native_ownership_origin_t origin) {
    switch (origin) {
        case NATIVE_OWNERSHIP_ORIGIN_LITERAL:
            return U"literal";
        case NATIVE_OWNERSHIP_ORIGIN_PARAMETER:
            return U"parameter";
        case NATIVE_OWNERSHIP_ORIGIN_ALLOCATION:
            return U"allocation";
        case NATIVE_OWNERSHIP_ORIGIN_ABSENT:
            return U"absent";
        default:
            return U"unknown";
    }
}
