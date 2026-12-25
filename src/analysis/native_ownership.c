/** @file native_ownership.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Conservative lexical ownership of strings and flat composites.
 */
#include "native_ownership.h"

#include "abstract_state.h"
#include "access.h"
#include "builtins/registry.h"
#include "c_expression.h"
#include "c_storage.h"
#include "codegen/c_string_methods.h"
#include "graph/loop.h"
#include "graph/member_access.h"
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

/** @brief Only declaration-only plain constructors can retain known named slots. */
static bool plain_object(const node_t *node) {
    if (!node || node->vtbl->type != NODE_STATEMENT_LIST || block_statement(node)
        || (node->parent && node->parent->vtbl->type == NODE_INHERITANCE))
        return false;
    for (size_t i = 0; i < get_node_child_count(node); ++i) {
        const node_t *statement = get_node_child(node, i);
        if (statement->vtbl->type != NODE_VARIABLE_DECLARATION
            && statement->vtbl->type != NODE_CONSTANT_DECLARATION)
            return false;
    }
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

/** @brief Count each retained slot once, no matter how many aliases reach its container. */
typedef struct {
    const abstract_state_t *state;
    const native_ownership_identity_t *target;
    const native_ownership_identity_t *visited[128];
    size_t count, owners;
    bool overflow;
} ownership_walk_t;

static void visit_identity(ownership_walk_t *walk, const native_ownership_identity_t *identity);

static void visit_edges(ownership_walk_t *walk, const native_ownership_edge_t *edges) {
    for (; edges && walk->owners < 2 && !walk->overflow; edges = edges->next) {
        const native_ownership_identity_t *identity = edges->fact.identity;
        if (!identity)
            continue;
        if (identity == walk->target)
            ++walk->owners;
        visit_identity(walk, identity);
    }
}

static void visit_identity(ownership_walk_t *walk, const native_ownership_identity_t *identity) {
    if (!identity || walk->owners >= 2 || walk->overflow)
        return;
    for (size_t i = 0; i < walk->count; ++i)
        if (walk->visited[i] == identity)
            return;
    if (walk->count == sizeof(walk->visited) / sizeof(walk->visited[0])) {
        walk->overflow = true;
        return;
    }
    walk->visited[walk->count++] = identity;
    visit_edges(walk, native_ownership_edges(walk->state, identity));
}

native_ownership_fact_t native_ownership_effective(const abstract_state_t *state,
                                                   native_ownership_fact_t fact) {
    if (!fact.identity || !(fact.kind & NATIVE_OWNERSHIP_EXCLUSIVE))
        return fact;
    ownership_walk_t walk = {.state = state, .target = fact.identity};
    for (const native_ownership_binding_t *entry = state->ownership;
         entry && walk.owners < 2 && !walk.overflow;
         entry = entry->next) {
        const native_ownership_identity_t *identity = entry->fact.identity;
        if (identity == fact.identity)
            ++walk.owners;
        visit_identity(&walk, identity);
    }
    /* A captured element already retains its value while later elements evaluate. */
    for (const native_ownership_builder_t *builder = state->ownership_builder;
         builder && walk.owners < 2 && !walk.overflow;
         builder = builder->outer)
        if (builder->valid)
            visit_edges(&walk, builder->edges);
    /* Pending receivers retain their object even if the source binding is overwritten. */
    for (const native_ownership_receiver_t *receiver = state->ownership_receiver;
         receiver && walk.owners < 2 && !walk.overflow;
         receiver = receiver->outer) {
        if (!receiver->valid)
            continue;
        if (receiver->identity == fact.identity)
            ++walk.owners;
        visit_identity(&walk, receiver->identity);
    }
    if (walk.owners >= 2)
        fact.kind = (fact.kind & ~NATIVE_OWNERSHIP_EXCLUSIVE) | NATIVE_OWNERSHIP_SHARED;
    else if (walk.overflow)
        return unknown();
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

static bool same_slot(native_ownership_slot_t a, native_ownership_slot_t b) {
    if (a.kind != b.kind)
        return false;
    if (a.kind == NATIVE_OWNERSHIP_SLOT_ELEMENT)
        return a.index == b.index;
    if (a.kind == NATIVE_OWNERSHIP_SLOT_FIELD)
        return a.field == b.field;
    return true;
}

static void record_event(abstract_state_t *state,
                         const node_t *node,
                         const declarator_t *decl,
                         bool write,
                         native_ownership_slot_t slot,
                         bool slot_access,
                         const node_t *receiver_site,
                         native_ownership_fact_t fact) {
    if (!native_ownership_active(state))
        return;
    c_expression_context_t *context = state->c_expressions;
    fact = native_ownership_effective(state, fact);
    const node_t *site = slot.kind && fact.identity ? fact.identity->site : NULL;
    /* Reports contain classifications and source positions, never allocation addresses. */
    fact.identity = NULL;
    for (native_ownership_event_t *item = context->ownership_head; item; item = item->next)
        if (item->node == node && item->declaration == decl && item->write == write
            && item->slot_access == slot_access && same_slot(item->retained, slot)) {
            item->fact = join_fact(item->fact, fact);
            if (item->allocation_site != site)
                item->allocation_site = NULL;
            if (item->receiver_site != receiver_site)
                item->receiver_site = NULL;
            return;
        }
    if (context->ownership_event_count == 1024) {
        context->ownership_limited = true;
        return;
    }
    ++context->ownership_event_count;
    native_ownership_event_t *item = alloc_zeroed_from_arena(state->arena, sizeof(*item));
    *item = (native_ownership_event_t){.node = node,
                                       .declaration = decl,
                                       .write = write,
                                       .slot_access = slot_access,
                                       .fact = fact,
                                       .retained = slot,
                                       .allocation_site = site,
                                       .receiver_site = receiver_site};
    if (context->ownership_tail)
        context->ownership_tail->next = item;
    else
        context->ownership_head = item;
    context->ownership_tail = item;
}

static void event(abstract_state_t *state,
                  const node_t *node,
                  const declarator_t *decl,
                  bool write,
                  native_ownership_fact_t fact) {
    record_event(state, node, decl, write, (native_ownership_slot_t){0}, false, NULL, fact);
}

static bool scalar_domain(const lattice_element_t *value) {
    return value->type == LATTICE_NULL || is_numeric_lattice_element(value)
           || is_boolean_lattice_element(value) || is_character_lattice_element(value);
}

static bool duplicate_field(native_ownership_slot_t a, native_ownership_slot_t b) {
    return a.kind == NATIVE_OWNERSHIP_SLOT_FIELD && b.kind == NATIVE_OWNERSHIP_SLOT_FIELD
           && a.field->name.length == b.field->name.length
           && !MEMCMP(a.field->name.data, b.field->name.data, a.field->name.length);
}

static native_ownership_fact_t evaluated_fact(const abstract_state_t *state,
                                              const node_t *expression,
                                              const lattice_element_t *value) {
    if (scalar_domain(value))
        return no_storage();
    if (expression && state->ownership_last_node == expression && state->ownership_last.kind
        && (reference_domain(value) || value->type == LATTICE_TOP
            || value->type == LATTICE_NOT_NULL))
        return state->ownership_last;
    return unknown();
}

/** @brief Capture immediately after evaluation. Never look up the source cell again. */
static void capture_slot(abstract_state_t *state,
                         native_ownership_slot_t slot,
                         const node_t *expression,
                         const node_t *position,
                         const lattice_element_t *value) {
    const native_ownership_builder_t *builder = state->ownership_builder;
    if (!native_ownership_active(state) || !builder || !builder->valid
        || state->control_flow != FLOW_NORMAL)
        return;
    native_ownership_fact_t fact = evaluated_fact(state, expression, value);
    if (fact.kind == NATIVE_OWNERSHIP_UNKNOWN) {
        native_ownership_invalidate(state);
        return;
    }
    size_t count = 0;
    for (const native_ownership_edge_t *edge = builder->edges; edge; edge = edge->next) {
        if (same_slot(edge->slot, slot) || duplicate_field(edge->slot, slot)) {
            /* A repeated named declaration is not a proved in-place slot write. */
            native_ownership_invalidate(state);
            return;
        }
        if (++count == 128) {
            state->c_expressions->ownership_limited = true;
            return;
        }
    }
    native_ownership_edge_t *edge = alloc_from_arena(state->arena, sizeof(*edge));
    *edge = (native_ownership_edge_t){.next = builder->edges, .slot = slot, .fact = fact};
    native_ownership_builder_t *next = alloc_from_arena(state->arena, sizeof(*next));
    *next = *builder;
    next->edges = edge;
    state->ownership_builder = next;
    if (fact.kind != NATIVE_OWNERSHIP_NONE)
        record_event(state, position, NULL, false, slot, false, NULL, fact);
}

void native_ownership_reset_binding(abstract_state_t *state,
                                    const declarator_t *decl,
                                    const lattice_element_t *value) {
    if (!native_ownership_active(state) || state->ownership_explicit_write)
        return;
    if (!lexical(state, decl)) {
        if (decl && state->ownership_builder && state->ownership_builder->site == scope(&decl->base)
            && value->type == LATTICE_NULL)
            capture_slot(
                state,
                (native_ownership_slot_t){.kind = NATIVE_OWNERSHIP_SLOT_FIELD, .field = decl},
                NULL,
                &decl->base,
                value);
        return;
    }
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
    const lattice_element_t *domain =
        value->type == LATTICE_NULLABLE ? ((const nullable_element_t *)value)->non_null : value;
    if (is_array_lattice_element(domain) || is_user_defined_object_lattice_element(domain)) {
        /* The caller's reference graph is outside this local observation. */
        state->c_expressions->local_cycles.observed = true;
        state->c_expressions->local_cycles.unknown = true;
    }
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
        if (decl && state->ownership_builder
            && state->ownership_builder->site == scope(&decl->base)) {
            capture_slot(
                state,
                (native_ownership_slot_t){.kind = NATIVE_OWNERSHIP_SLOT_FIELD, .field = decl},
                expression,
                expression ? expression : write,
                value);
            return;
        }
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
    native_ownership_fact_t fact = evaluated_fact(state, expression, value);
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

static const native_ownership_builder_t *
invalidate_builders(arena_t *arena, const native_ownership_builder_t *builder) {
    if (!builder)
        return NULL;
    const native_ownership_builder_t *outer = invalidate_builders(arena, builder->outer);
    if (!builder->valid && builder->outer == outer)
        return builder;
    native_ownership_builder_t *copy = alloc_from_arena(arena, sizeof(*copy));
    *copy = *builder;
    copy->outer = outer;
    copy->valid = false;
    copy->edges = NULL;
    return copy;
}

static const native_ownership_receiver_t *
invalidate_receivers(arena_t *arena, const native_ownership_receiver_t *receiver) {
    if (!receiver)
        return NULL;
    const native_ownership_receiver_t *outer = invalidate_receivers(arena, receiver->outer);
    if (!receiver->valid && receiver->outer == outer)
        return receiver;
    native_ownership_receiver_t *copy = alloc_from_arena(arena, sizeof(*copy));
    *copy = *receiver;
    copy->outer = outer;
    copy->valid = false;
    return copy;
}

void native_ownership_invalidate(abstract_state_t *state) {
    if (!native_ownership_active(state))
        return;
    state->c_expressions->local_cycles.unknown = true;
    /* Iterate the old immutable list while building a new conservative snapshot. */
    for (const native_ownership_binding_t *entry = state->ownership; entry; entry = entry->next)
        set(state, entry->declaration, unknown());
    state->ownership_builder = invalidate_builders(state->arena, state->ownership_builder);
    state->ownership_receiver = invalidate_receivers(state->arena, state->ownership_receiver);
    state->ownership_overlay = NULL;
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

static void record_cycle_allocation(abstract_state_t *state, const node_t *site) {
    c_expression_context_t *context = state->c_expressions;
    /* Count a syntax site once, never the number of abstract interpreter visits. */
    for (const native_cycle_allocation_site_t *item = context->cycle_allocations; item;
         item = item->next)
        if (item->site == site)
            return;
    if (context->cycle_allocation_count == 1024) {
        context->local_cycles.unknown = true;
        return;
    }
    native_cycle_allocation_site_t *item = alloc_from_arena(state->arena, sizeof(*item));
    *item = (native_cycle_allocation_site_t){.next = context->cycle_allocations, .site = site};
    context->cycle_allocations = item;
    ++context->cycle_allocation_count;
    for (const node_t *parent = site->parent; parent && parent != context->summary->function;
         parent = parent->parent)
        if (is_loop_node(parent))
            context->cycle_repeated_allocation = true;
}

static native_ownership_fact_t fresh(abstract_state_t *state,
                                     const node_t *node,
                                     const lattice_element_t *value,
                                     bool nonempty,
                                     const native_ownership_edge_t *retained) {
    if (value->type == LATTICE_STRING_CONSTANT) {
        if (!((const string_constant_element_t *)value)->value.length)
            return no_storage();
        nonempty = true;
    }
    record_cycle_allocation(state, node);
    native_ownership_identity_t *identity =
        alloc_zeroed_from_arena(state->arena, sizeof(*identity));
    identity->site = node;
    identity->edges = retained;
    return (native_ownership_fact_t){.kind = NATIVE_OWNERSHIP_EXCLUSIVE
                                             | (nonempty ? 0 : NATIVE_OWNERSHIP_NONE),
                                     .origin = NATIVE_OWNERSHIP_ORIGIN_ALLOCATION,
                                     .identity = identity};
}

void native_ownership_begin_container(abstract_state_t *state, const node_t *node) {
    if (!native_ownership_active(state) || block_statement(node)
        || (node->parent && node->parent->vtbl->type == NODE_INHERITANCE))
        return;
    state->c_expressions->local_cycles.observed = true;
    size_t depth = 0;
    for (const native_ownership_builder_t *item = state->ownership_builder; item;
         item = item->outer)
        if (++depth == 32) {
            state->c_expressions->ownership_limited = true;
            return;
        }
    bool valid = node->vtbl->type == NODE_ARRAY || plain_object(node);
    if (!valid)
        native_ownership_invalidate(state);
    native_ownership_builder_t *builder = alloc_zeroed_from_arena(state->arena, sizeof(*builder));
    *builder = (native_ownership_builder_t){.outer = state->ownership_builder,
                                            .site = node,
                                            .valid = valid};
    state->ownership_builder = builder;
}

void native_ownership_capture_element(abstract_state_t *state,
                                      const node_t *array,
                                      size_t index,
                                      const node_t *expression,
                                      const lattice_element_t *value) {
    if (!native_ownership_active(state) || !state->ownership_builder
        || state->ownership_builder->site != array)
        return;
    capture_slot(state,
                 (native_ownership_slot_t){.kind = NATIVE_OWNERSHIP_SLOT_ELEMENT, .index = index},
                 expression,
                 expression,
                 value);
}

/** @brief These contexts consume the new owner immediately or discard it. */
static bool tracked_consumer(const abstract_state_t *state, const node_t *node) {
    while (node->parent && node->parent->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        node = node->parent;
    const node_t *parent = node->parent;
    if (!parent)
        return false;
    switch (parent->vtbl->type) {
        case NODE_VARIABLE_DECLARATOR:
        case NODE_CONSTANT_DECLARATOR:
        case NODE_RETURN:
        case NODE_STATEMENT_EXPRESSION:
            return true;
        case NODE_SIMPLE_ASSIGNMENT: {
            if (get_node_child(parent, 1) != node)
                return false;
            const node_t *target = get_node_child(parent, 0);
            if (target->vtbl->type == NODE_VARIABLE) {
                const variable_t *variable = (const variable_t *)target;
                return !variable->dynamic_lookup && lexical(state, variable->declarator);
            }
            return state->ownership_receiver && state->ownership_receiver->valid
                   && state->ownership_receiver->access == target;
        }
        case NODE_MEMBER_ACCESS:
        case NODE_INDEX_ACCESS:
            return get_node_child(parent, 0) == node;
        case NODE_ARRAY:
            return state->ownership_builder && state->ownership_builder->site == parent
                   && state->ownership_builder->valid;
        default:
            return false;
    }
}

const native_ownership_edge_t *native_ownership_edges(const abstract_state_t *state,
                                                      const native_ownership_identity_t *identity) {
    for (const native_ownership_overlay_t *entry = state->ownership_overlay; entry;
         entry = entry->next)
        if (entry->identity == identity)
            return entry->edges;
    return identity->edges;
}

const native_ownership_receiver_t *native_ownership_begin_access(abstract_state_t *state,
                                                                 const node_t *access) {
    if (!native_ownership_active(state) || state->control_flow != FLOW_NORMAL
        || state->ownership_last_node != get_node_child(access, 0))
        return NULL;
    const native_ownership_identity_t *identity = state->ownership_last.identity;
    if (!identity || !identity->site
        || (identity->site->vtbl->type != NODE_ARRAY
            && identity->site->vtbl->type != NODE_STATEMENT_LIST))
        return NULL;
    size_t depth = 0;
    for (const native_ownership_receiver_t *entry = state->ownership_receiver; entry;
         entry = entry->outer)
        if (++depth == 32) {
            state->c_expressions->ownership_limited = true;
            return NULL;
        }
    native_ownership_receiver_t *receiver = alloc_from_arena(state->arena, sizeof(*receiver));
    *receiver = (native_ownership_receiver_t){.outer = state->ownership_receiver,
                                              .access = access,
                                              .identity = identity,
                                              .valid = true};
    state->ownership_receiver = receiver;
    return receiver;
}

static const native_ownership_edge_t *find_slot(const abstract_state_t *state,
                                                const native_ownership_identity_t *identity,
                                                native_ownership_slot_t slot) {
    for (const native_ownership_edge_t *edge = native_ownership_edges(state, identity); edge;
         edge = edge->next)
        if (same_slot(edge->slot, slot))
            return edge;
    return NULL;
}

static bool live_receiver(const abstract_state_t *state,
                          const native_ownership_receiver_t *receiver) {
    return receiver && native_ownership_active(state) && state->control_flow == FLOW_NORMAL
           && state->ownership_receiver == receiver && receiver->valid;
}

native_ownership_slot_t native_ownership_access_slot(const abstract_state_t *state,
                                                     const native_ownership_receiver_t *receiver,
                                                     const lattice_element_t *key,
                                                     bool write) {
    native_ownership_slot_t slot = {0};
    if (!live_receiver(state, receiver))
        return slot;
    const node_t *access = receiver->access;
    const node_t *site = receiver->identity->site;
    if (access->vtbl->type == NODE_MEMBER_ACCESS && site->vtbl->type == NODE_STATEMENT_LIST) {
        const declarator_t *decl =
            readable_own_field(site, access, ((const member_access_t *)access)->name);
        if (decl && (!write || decl->base.vtbl->type == NODE_VARIABLE_DECLARATOR))
            slot = (native_ownership_slot_t){.kind = NATIVE_OWNERSHIP_SLOT_FIELD, .field = decl};
    } else if (access->vtbl->type == NODE_INDEX_ACCESS && site->vtbl->type == NODE_ARRAY
               && get_node_child_count(access) == 2 && key
               && key->type == LATTICE_INTEGER_CONSTANT) {
        int64_t index = ((const integer_constant_element_t *)key)->value;
        if (index >= 0 && (uint64_t)index <= SIZE_MAX)
            slot = (native_ownership_slot_t){.kind = NATIVE_OWNERSHIP_SLOT_ELEMENT,
                                             .index = (size_t)index};
    }
    return slot.kind && find_slot(state, receiver->identity, slot) ? slot
                                                                   : (native_ownership_slot_t){0};
}

static void end_access(abstract_state_t *state, const native_ownership_receiver_t *receiver) {
    if (receiver && state->ownership_receiver
        && state->ownership_receiver->access == receiver->access)
        state->ownership_receiver = state->ownership_receiver->outer;
}

bool native_ownership_read_slot(abstract_state_t *state,
                                const native_ownership_receiver_t *receiver,
                                native_ownership_slot_t slot) {
    const native_ownership_edge_t *edge = slot.kind && live_receiver(state, receiver)
                                              ? find_slot(state, receiver->identity, slot)
                                              : NULL;
    end_access(state, receiver);
    if (!edge)
        return false;
    record_event(state,
                 receiver->access,
                 NULL,
                 false,
                 slot,
                 true,
                 receiver->identity->site,
                 edge->fact);
    native_ownership_fact_t fact = edge->fact;
    if (fact.identity && !tracked_consumer(state, receiver->access)) {
        /* Untracked operand-stack consumers can retain a read across sibling effects. */
        native_ownership_invalidate(state);
        fact = unknown();
    }
    state->ownership_last_node = receiver->access;
    state->ownership_last = fact;
    return true;
}

static const native_ownership_edge_t *replace_slot(arena_t *arena,
                                                   const native_ownership_edge_t *edges,
                                                   native_ownership_slot_t slot,
                                                   native_ownership_fact_t fact) {
    native_ownership_edge_t *copy = alloc_from_arena(arena, sizeof(*copy));
    *copy = *edges;
    if (same_slot(edges->slot, slot))
        copy->fact = fact;
    else
        copy->next = replace_slot(arena, edges->next, slot, fact);
    return copy;
}

static const native_ownership_overlay_t *update_overlay(arena_t *arena,
                                                        const native_ownership_overlay_t *list,
                                                        const native_ownership_identity_t *identity,
                                                        const native_ownership_edge_t *edges) {
    native_ownership_overlay_t *copy = alloc_from_arena(arena, sizeof(*copy));
    if (!list || list->identity == identity) {
        *copy = (native_ownership_overlay_t){.next = list ? list->next : NULL,
                                             .identity = identity,
                                             .edges = edges};
    } else {
        *copy = *list;
        copy->next = update_overlay(arena, list->next, identity, edges);
    }
    return copy;
}

/** @brief Bounded graph closure over known allocation tokens, not source sites. */
#define LOCAL_CYCLE_LIMIT 128
#define LOCAL_CYCLE_WORDS (LOCAL_CYCLE_LIMIT / 64)

typedef struct {
    const native_ownership_identity_t *vertices[LOCAL_CYCLE_LIMIT];
    uint64_t reachable[LOCAL_CYCLE_LIMIT][LOCAL_CYCLE_WORDS];
    size_t count;
    bool unknown;
} local_cycle_graph_t;

static size_t cycle_vertex(local_cycle_graph_t *graph,
                           const native_ownership_identity_t *identity) {
    for (size_t i = 0; i < graph->count; ++i)
        if (graph->vertices[i] == identity)
            return i;
    if (graph->count == LOCAL_CYCLE_LIMIT) {
        graph->unknown = true;
        return LOCAL_CYCLE_LIMIT;
    }
    graph->vertices[graph->count] = identity;
    return graph->count++;
}

static bool cycle_reaches(const local_cycle_graph_t *graph, size_t from, size_t to) {
    return (graph->reachable[from][to / 64] & (UINT64_C(1) << (to % 64))) != 0;
}

native_cycle_evidence_t native_ownership_cycle_snapshot(const abstract_state_t *state) {
    local_cycle_graph_t graph = {0};
    native_cycle_evidence_t result = {.observed = state->ownership_overlay != NULL};
    /* Constructors point only at already evaluated values. A cycle can first
       appear only through a slot replacement. Start with every overlay, not
       just currently rooted objects: an unrooted cycle can still retain data. */
    for (const native_ownership_overlay_t *entry = state->ownership_overlay; entry;
         entry = entry->next)
        cycle_vertex(&graph, entry->identity);
    for (size_t i = 0; i < graph.count; ++i) {
        for (const native_ownership_edge_t *edge = native_ownership_edges(state, graph.vertices[i]);
             edge;
             edge = edge->next) {
            if (!edge->fact.identity) {
                /* Borrowed parameter data of an unknown shape is not a proof
                   of a graph without additional strong edges. */
                if (edge->fact.kind != NATIVE_OWNERSHIP_NONE
                    && edge->fact.origin != NATIVE_OWNERSHIP_ORIGIN_LITERAL)
                    graph.unknown = true;
                continue;
            }
            size_t j = cycle_vertex(&graph, edge->fact.identity);
            if (j < LOCAL_CYCLE_LIMIT)
                graph.reachable[i][j / 64] |= UINT64_C(1) << (j % 64);
        }
    }
    /* Do not seed the diagonal: a nonempty path to self is exactly the witness
       of a cycle. Reachability also includes every downstream retained identity. */
    for (size_t k = 0; k < graph.count; ++k)
        for (size_t i = 0; i < graph.count; ++i)
            if (cycle_reaches(&graph, i, k))
                for (size_t word = 0; word < LOCAL_CYCLE_WORDS; ++word)
                    graph.reachable[i][word] |= graph.reachable[k][word];
    bool retained[LOCAL_CYCLE_LIMIT] = {0};
    for (size_t i = 0; i < graph.count; ++i)
        if (cycle_reaches(&graph, i, i)) {
            ++result.cyclic;
            for (size_t j = 0; j < graph.count; ++j)
                retained[j] |= cycle_reaches(&graph, i, j);
        }
    for (size_t i = 0; i < graph.count; ++i)
        result.retained += retained[i];
    result.unknown = graph.unknown;
    return result;
}

static void observe_local_cycles(abstract_state_t *state) {
    native_cycle_evidence_t snapshot = native_ownership_cycle_snapshot(state);
    native_cycle_evidence_t *evidence = &state->c_expressions->local_cycles;
    evidence->observed |= snapshot.observed;
    evidence->unknown |= snapshot.unknown;
    if (evidence->cyclic < snapshot.cyclic)
        evidence->cyclic = snapshot.cyclic;
    if (evidence->retained < snapshot.retained)
        evidence->retained = snapshot.retained;
}

bool native_ownership_write_slot(abstract_state_t *state,
                                 const native_ownership_receiver_t *receiver,
                                 native_ownership_slot_t slot,
                                 const node_t *assignment,
                                 const node_t *rhs,
                                 const lattice_element_t *value) {
    const native_ownership_edge_t *old = slot.kind && live_receiver(state, receiver)
                                             ? find_slot(state, receiver->identity, slot)
                                             : NULL;
    native_ownership_fact_t fact = evaluated_fact(state, rhs, value);
    if (!old || fact.kind == NATIVE_OWNERSHIP_UNKNOWN) {
        end_access(state, receiver);
        return false;
    }
    size_t count = 0;
    for (const native_ownership_overlay_t *entry = state->ownership_overlay; entry;
         entry = entry->next)
        if (++count == 128) {
            state->c_expressions->ownership_limited = true;
            end_access(state, receiver);
            return false;
        }
    /* The retained token, not a second receiver lookup, selects the same object.
       An invalidating RHS or incompatible path join has already killed that token. */
    const native_ownership_edge_t *edges =
        replace_slot(state->arena, native_ownership_edges(state, receiver->identity), slot, fact);
    state->ownership_overlay =
        update_overlay(state->arena, state->ownership_overlay, receiver->identity, edges);
    observe_local_cycles(state);
    end_access(state, receiver);
    record_event(state, assignment, NULL, true, slot, true, receiver->identity->site, fact);
    if (fact.identity && !tracked_consumer(state, assignment)) {
        native_ownership_invalidate(state);
        fact = unknown();
    }
    state->ownership_last_node = assignment;
    state->ownership_last = fact;
    return true;
}

void native_ownership_finish_container(abstract_state_t *state,
                                       const node_t *node,
                                       const lattice_element_t *value) {
    if (!native_ownership_active(state) || !state->ownership_builder
        || state->ownership_builder->site != node)
        return;
    const native_ownership_builder_t *builder = state->ownership_builder;
    state->ownership_builder = builder->outer;
    native_ownership_fact_t fact = unknown();
    if (builder->valid && state->control_flow == FLOW_NORMAL) {
        bool retained_owner = false;
        for (const native_ownership_edge_t *edge = builder->edges; edge; edge = edge->next)
            retained_owner |= edge->fact.identity != NULL;
        if (!retained_owner || tracked_consumer(state, node)) {
            /* Finalize once, before any path or lexical owner can expose this token. */
            fact = fresh(state, node, value, true, builder->edges);
        } else {
            /* An untracked temporary may retain children during later sibling
               evaluation; do not claim their exclusive ownership. */
            native_ownership_invalidate(state);
        }
    } else {
        native_ownership_invalidate(state);
    }
    state->ownership_last_node = node;
    state->ownership_last = fact;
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
    if (previous_node == node && previous.kind
        && (type == NODE_MEMBER_ACCESS || type == NODE_INDEX_ACCESS
            || (type == NODE_SIMPLE_ASSIGNMENT
                && get_node_child(node, 0)->vtbl->type != NODE_VARIABLE)))
        return; /* The slot hook already recorded the actual evaluated backing fact. */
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
                fact = fresh(state, node, value, true, NULL);
        } else if (method && c_string_method_supported(node, method, context)) {
            /* Every string-returning method currently copies a buffer, not a slice. */
            if (c_expression_type(context, node) == C_VALUE_STRING)
                fact = fresh(state, node, value, false, NULL);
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
    } else if (type == NODE_BYTE_ARRAY) {
        fact = fresh(state, node, value, true, NULL);
    } else if (type == NODE_ARRAY || type == NODE_STATEMENT_LIST) {
        /* Constructor hooks have already captured every slot in evaluation order. */
        if (previous_node == node)
            fact = previous;
        else
            native_ownership_invalidate(state);
    } else if (type == NODE_INHERITANCE) {
        context->local_cycles.observed = true;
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
                             || nonempty_literal(get_node_child(node, 1)),
                         NULL);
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
    } else if (value->type == LATTICE_TOP || value->type == LATTICE_NOT_NULL) {
        if (type == NODE_VARIABLE) {
            const variable_t *variable = (const variable_t *)node;
            if (!variable->dynamic_lookup && lexical(state, variable->declarator)) {
                fact = lookup(state->ownership, variable->declarator);
                if (fact.kind)
                    event(state, node, variable->declarator, false, fact);
            }
        } else if (type == NODE_EXPRESSION_PARENTHESIZED
                   && previous_node == get_node_child(node, 0))
            fact = previous;
        else if (type == NODE_SIMPLE_ASSIGNMENT
                 && get_node_child(node, 0)->vtbl->type == NODE_VARIABLE) {
            const variable_t *variable = (const variable_t *)get_node_child(node, 0);
            if (!variable->dynamic_lookup && lexical(state, variable->declarator))
                fact = lookup(state->ownership, variable->declarator);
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
        result->ownership_builder = right->ownership_builder;
        result->ownership_overlay = right->ownership_overlay;
        result->ownership_receiver = right->ownership_receiver;
        return;
    }
    if (right->control_flow != FLOW_NORMAL) {
        result->ownership = left->ownership;
        result->ownership_builder = left->ownership_builder;
        result->ownership_overlay = left->ownership_overlay;
        result->ownership_receiver = left->ownership_receiver;
        return;
    }
    result->ownership_builder =
        left->ownership_builder ? left->ownership_builder : right->ownership_builder;
    result->ownership_overlay = left->ownership_overlay;
    result->ownership_receiver =
        left->ownership_receiver ? left->ownership_receiver : right->ownership_receiver;
    for (const native_ownership_binding_t *entry = left->ownership; entry; entry = entry->next) {
        native_ownership_fact_t a = native_ownership_effective(left, entry->fact);
        native_ownership_fact_t b =
            native_ownership_effective(right, lookup(right->ownership, entry->declaration));
        set(result, entry->declaration, join_fact(a, b));
    }
    for (const native_ownership_binding_t *entry = right->ownership; entry; entry = entry->next)
        if (!lookup(left->ownership, entry->declaration).kind)
            set(result, entry->declaration, unknown());
    if (left->ownership_builder != right->ownership_builder
        || left->ownership_overlay != right->ownership_overlay
        || left->ownership_receiver != right->ownership_receiver)
        native_ownership_invalidate(result);
}

bool native_ownership_equal(const abstract_state_t *a, const abstract_state_t *b) {
    if (!native_ownership_active(a))
        return true;
    if (a->ownership_overlay != b->ownership_overlay
        || a->ownership_receiver != b->ownership_receiver)
        return false;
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
