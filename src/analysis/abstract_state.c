/**
 * @file abstract_state.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementation of the abstract interpreter state.
 */

#include "abstract_state.h"

#include "access.h"
#include "c_storage.h"
#include "closure.h"
#include "function_call.h"
#include "function_effects.h"
#include "graph/declarations.h"
#include "graph/expression.h"
#include "graph/index_access.h"
#include "graph/member_access.h"
#include "graph/variable.h"
#include "lattice.h"
#include "lib/memory/allocate.h"

#include <assert.h>

/**
 * @brief Compares declarator pointers.
 *
 * Declarators are identity objects at this stage: after semantic binding, the pointer itself is the
 * resolved declaration.
 */
static int declarator_comparator(const void *left, const void *right) {
    if (left < right) {
        return -1;
    }
    if (left > right) {
        return +1;
    }
    return 0;
}

/**
 * @brief Reference-counted pair of abstract values for one declarator.
 *
 * Pair objects may be shared between cloned abstract states.
 */
typedef struct {
    /** @brief Number of AVL entries currently referencing this pair. */
    int refs;

    /** @brief Abstract value at the current program point. */
    const lattice_element_t *current;

    /** @brief Accumulated abstract value observed for the declaration. */
    const lattice_element_t *summary;
    const allocation_identity_t *identity;
} lattice_pair_t;

/**
 * @brief Copies an AVL value containing a lattice pair.
 * @return The same value after incrementing the pair reference count.
 */
static value_t copy_value(value_t value) {
    lattice_pair_t *pair = (lattice_pair_t *)value.ptr;
    pair->refs++;
    return value;
}

/** @brief Destroys an AVL value containing a lattice pair. */
static void destroy_value(value_t value) {
    lattice_pair_t *pair = (lattice_pair_t *)value.ptr;
    if (!(--pair->refs)) {
        FREE(pair);
    }
}

abstract_state_t *create_abstract_state(arena_t *arena) {
    abstract_state_t *state = (abstract_state_t *)ALLOC(sizeof(abstract_state_t));
    state->cells = (closure_cells_t){0};
    state->handler = NULL;
    state->arena = arena;
    state->collector = NULL;
    state->borrowed_read = NULL;
    state->values = create_avl_tree(declarator_comparator);
    state->values->copy_value = copy_value;
    state->values->destroy_value = destroy_value;
    state->control_flow = FLOW_NORMAL;
    state->loop = NULL;
    state->return_value = NULL;
    state->call_frame = NULL;
    state->signatures_frozen = false;
    state->builtin_bindings_unknown = false;
    state->module_constants = false;
    state->concurrent_bindings = false;
    state->type_analysis_incomplete = NULL;
    state->call_graph_node = NULL;
    state->recursive_group = NULL;
    state->c_expressions = NULL;
    state->ownership = NULL;
    state->ownership_builder = NULL;
    state->ownership_overlay = NULL;
    state->ownership_receiver = NULL;
    state->ownership_explicit_write = false;
    state->ownership_last_node = NULL;
    state->ownership_last = (native_ownership_fact_t){0};
    state->call_budget = alloc_from_arena(arena, sizeof(size_t));
    *state->call_budget = 1024;
    return state;
}

abstract_state_t *clone_abstract_state(const abstract_state_t *state) {
    if (!state) {
        return NULL;
    }
    abstract_state_t *copy = (abstract_state_t *)ALLOC(sizeof(abstract_state_t));
    copy->cells = state->cells;
    copy->handler = state->handler;
    copy->arena = state->arena;
    copy->collector = state->collector;
    copy->borrowed_read = state->borrowed_read;
    copy->values = clone_avl_tree(state->values);
    copy->control_flow = state->control_flow;
    copy->loop = state->loop;
    copy->return_value = state->return_value;
    copy->call_frame = state->call_frame;
    copy->builtin_bindings_unknown = state->builtin_bindings_unknown;
    copy->module_constants = state->module_constants;
    copy->concurrent_bindings = state->concurrent_bindings;
    copy->call_budget = state->call_budget;
    copy->signatures_frozen = state->signatures_frozen;
    copy->type_analysis_incomplete = state->type_analysis_incomplete;
    copy->call_graph_node = state->call_graph_node;
    copy->recursive_group = state->recursive_group;
    copy->c_expressions = state->c_expressions;
    copy->ownership = state->ownership;
    copy->ownership_builder = state->ownership_builder;
    copy->ownership_overlay = state->ownership_overlay;
    copy->ownership_receiver = state->ownership_receiver;
    copy->ownership_explicit_write = false;
    copy->ownership_last_node = state->ownership_last_node;
    copy->ownership_last = state->ownership_last;
    return copy;
}

/** @brief Captured mutable cells are shared; ordinary uncaptured locals remain precise. */
static const node_t *declaration_owner(const node_t *node) {
    while (node && node->vtbl->type != NODE_FUNCTION_OBJECT)
        node = node->parent;
    return node;
}

static bool
captures_declaration(const node_t *node, const declarator_t *decl, const node_t *owner) {
    if (node->vtbl->type == NODE_VARIABLE && ((const variable_t *)node)->declarator == decl
        && declaration_owner(node) != owner)
        return true;
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        if (captures_declaration(get_node_child(node, i), decl, owner))
            return true;
    return false;
}

static bool concurrent_mutable(const abstract_state_t *state, const declarator_t *decl) {
    if (!state->concurrent_bindings || !decl || decl == get_builtin_declarator() || !decl->base.vtbl
        || decl->base.vtbl->type == NODE_CONSTANT_DECLARATOR)
        return false;
    const node_t *owner = declaration_owner(&decl->base);
    return !owner || captures_declaration(owner, decl, owner);
}

static bool may_start_thread(const node_t *node) {
    node_type_t type = node->vtbl->type;
    if (type == NODE_MODULE_IMPORT || type == NODE_MODULE_INCLUDE
        || (type == NODE_INDEX_ACCESS && !indexes_fresh_array(node) && !indexed_byte_literal(node)
            && !indexes_static_string(node)))
        return true;
    string_view_t name = {0};
    if (type == NODE_VARIABLE)
        name = ((const variable_t *)node)->name;
    else if (type == NODE_MEMBER_ACCESS)
        name = ((const member_access_t *)node)->name;
    if (name.length == 5 && !MEMCMP(name.data, U"spawn", 5))
        return true;
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        if (may_start_thread(get_node_child(node, i)))
            return true;
    return false;
}

/* A top-level declaration run can establish that an index never dispatches to Goat
 * code. Store only the operand kind here. The interpreter proves the actual byte. */
typedef enum {
    OPERAND_UNKNOWN,
    OPERAND_INTEGER,
    OPERAND_BUFFER
} index_operand_t;

static index_operand_t index_operand(const node_t *expr, const avl_tree_t *bindings) {
    if (!expr)
        return OPERAND_UNKNOWN;
    switch (expr->vtbl->type) {
        case NODE_BYTE_ARRAY:
            return OPERAND_BUFFER;
        case NODE_INTEGER:
            return OPERAND_INTEGER;
        case NODE_EXPRESSION_PARENTHESIZED:
            return index_operand(get_node_child(expr, 0), bindings);
        case NODE_VARIABLE: {
            const variable_t *var = (const variable_t *)expr;
            if (var->dynamic_lookup || !var->declarator)
                return OPERAND_UNKNOWN;
            return (index_operand_t)get_from_avl_tree(bindings, var->declarator).uint32_val;
        }
        case NODE_INDEX_ACCESS:
            if (get_node_child_count(expr) == 2
                && index_operand(get_node_child(expr, 0), bindings) == OPERAND_BUFFER
                && index_operand(get_node_child(expr, 1), bindings) == OPERAND_INTEGER)
                return OPERAND_INTEGER;
            return OPERAND_UNKNOWN;
        default:
            return OPERAND_UNKNOWN;
    }
}

static bool record_index_operands(const node_t *statement, avl_tree_t *bindings) {
    if (statement->vtbl->type != NODE_VARIABLE_DECLARATION
        && statement->vtbl->type != NODE_CONSTANT_DECLARATION)
        return false;
    for (size_t i = 0; i < get_node_child_count(statement); ++i) {
        node_t *decl = get_node_child(statement, i);
        index_operand_t kind = index_operand(get_node_child(decl, 0), bindings);
        if (kind == OPERAND_UNKNOWN)
            return false;
        set_in_avl_tree(bindings, decl, (value_t){.uint32_val = kind});
    }
    return true;
}

bool requires_concurrency_safe_optimization(const node_t *node) {
    if (node->vtbl->type != NODE_ROOT)
        return may_start_thread(node);
    avl_tree_t *bindings = create_avl_tree(declarator_comparator);
    bool dynamic = false;
    for (size_t i = 0; i < get_node_child_count(node); ++i) {
        const node_t *statement = get_node_child(node, i);
        if (record_index_operands(statement, bindings))
            continue;
        if (may_start_thread(statement)) {
            dynamic = true;
            break;
        }
        if (bindings->root) {
            destroy_avl_tree(bindings);
            bindings = create_avl_tree(declarator_comparator);
        }
    }
    destroy_avl_tree(bindings);
    return dynamic;
}

static lattice_pair_t *
writable_pair(abstract_state_t *state, const declarator_t *declarator, lattice_pair_t *pair) {
    if (pair->refs > 1) {
        lattice_pair_t *private_pair = ALLOC(sizeof(*private_pair));
        *private_pair = *pair;
        private_pair->refs = 0; // set_in_avl_tree takes the new reference
        set_in_avl_tree(state->values, (void *)declarator, (value_t){.ptr = private_pair});
        pair = private_pair;
    }
    return pair;
}

const allocation_identity_t *create_allocation_identity(arena_t *arena, const node_t *site) {
    allocation_identity_t *identity = alloc_from_arena(arena, sizeof(*identity));
    identity->site = site;
    return identity;
}

const allocation_identity_t *get_binding_identity(const abstract_state_t *state,
                                                  const declarator_t *decl) {
    if (state->concurrent_bindings)
        return NULL;
    const lattice_pair_t *pair = get_from_avl_tree(state->values, (void *)decl).ptr;
    return pair ? pair->identity : NULL;
}

void record_binding_identity(abstract_state_t *state,
                             const declarator_t *decl,
                             const allocation_identity_t *identity) {
    lattice_pair_t *pair = get_from_avl_tree(state->values, (void *)decl).ptr;
    if (pair && is_user_defined_object_lattice_element(pair->current)
        && !state->concurrent_bindings)
        writable_pair(state, decl, pair)->identity = identity;
}

typedef struct {
    abstract_state_t *state;
    const allocation_identity_t *id;
} escaped_allocation_t;

static void forget_alias(void *context, void *key, value_t value) {
    escaped_allocation_t *escape = context;
    lattice_pair_t *pair = value.ptr;
    if (pair->identity == escape->id)
        writable_pair(escape->state, key, pair)->identity = NULL;
}

void forget_allocation_identity(abstract_state_t *state, const allocation_identity_t *id) {
    escaped_allocation_t escape = {state, id};
    avl_tree_for_each(state->values, forget_alias, &escape);
}

void refine_abstract_binding(abstract_state_t *state,
                             const declarator_t *declarator,
                             const lattice_element_t *value) {
    if (value->type == LATTICE_BOTTOM) {
        state->control_flow = FLOW_UNREACHABLE;
        return;
    }
    lattice_pair_t *pair = get_from_avl_tree(state->values, (void *)declarator).ptr;
    assert(pair);
    if (!lattice_equal(pair->current, value))
        writable_pair(state, declarator, pair)->current = value;
}

const lattice_element_t *set_in_abstract_state(abstract_state_t *state,
                                               const declarator_t *declarator,
                                               const lattice_element_t *value) {
    return set_in_abstract_state_at(state, declarator, value, &declarator->base);
}

const lattice_element_t *set_in_abstract_state_at(abstract_state_t *state,
                                                  const declarator_t *declarator,
                                                  const lattice_element_t *value,
                                                  const node_t *node) {
    if (declarator == get_builtin_declarator())
        state->builtin_bindings_unknown = true;
    add_analysis_event(state->collector, ANALYSIS_VALUE_WRITE, node, declarator, value);
    if (concurrent_mutable(state, declarator))
        value = make_top_element();
    if (state->c_expressions)
        c_storage_record_write(state->c_expressions, declarator, value, node);
    native_ownership_reset_binding(state, declarator, value);
    lattice_pair_t *pair =
        (lattice_pair_t *)get_from_avl_tree(state->values, (void *)declarator).ptr;
    if (pair) {
        const lattice_element_t *old_value = pair->current;
        pair = writable_pair(state, declarator, pair);
        pair->identity = NULL;
        pair->current = value;
        pair->summary = lattice_join(state->arena, pair->summary, value);
        return old_value;
    } else {
        pair = (lattice_pair_t *)ALLOC(sizeof(lattice_pair_t));
        pair->refs = 0; // will be increased by AVL tree
        pair->identity = NULL;
        pair->current = value;
        pair->summary = value;
        set_in_avl_tree(state->values, (void *)declarator, (value_t){.ptr = (void *)pair});
        return NULL;
    }
}

/** @brief A shared array can be mutated through another reference. */
static const lattice_element_t *forget_array_elements(const lattice_element_t *value) {
    if (value->type == LATTICE_TYPED_ARRAY)
        return make_array_element();
    if (value->type == LATTICE_NULLABLE
        && ((const nullable_element_t *)value)->non_null->type == LATTICE_TYPED_ARRAY)
        return make_top_element();
    return value;
}

const lattice_element_t *get_from_abstract_state(const abstract_state_t *state,
                                                 const declarator_t *declarator) {
    const lattice_element_t *captured = captured_scalar(state, declarator);
    if (captured)
        return captured;
    lattice_pair_t *pair =
        (lattice_pair_t *)get_from_avl_tree(state->values, (void *)declarator).ptr;
    if (concurrent_mutable(state, declarator))
        return make_top_element();
    if (state->concurrent_bindings && pair)
        return forget_array_elements(pair->current);
    return pair ? pair->current : NULL;
}

bool abstract_state_contains(const abstract_state_t *state, const declarator_t *declarator) {
    return avl_tree_contains(state->values, (void *)declarator);
}

/** @brief Joins facts while only continuing paths contribute current values. */
typedef struct {
    const abstract_state_t *left;
    const abstract_state_t *right;
    abstract_state_t *result;
} join_context_t;

static void join_abstract_state_entry(void *user_data, void *key, value_t ignored) {
    join_context_t *context = user_data;
    if (abstract_state_contains(context->result, key))
        return;
    const lattice_pair_t *left = get_from_avl_tree(context->left->values, key).ptr;
    const lattice_pair_t *right = get_from_avl_tree(context->right->values, key).ptr;
    const lattice_element_t *a = context->left->control_flow == FLOW_NORMAL
                                     ? (left ? left->current : make_null_element())
                                     : make_bottom_element();
    const lattice_element_t *b = context->right->control_flow == FLOW_NORMAL
                                     ? (right ? right->current : make_null_element())
                                     : make_bottom_element();
    lattice_pair_t *pair = ALLOC(sizeof(*pair));
    pair->refs = 0;
    const allocation_identity_t *left_id = left ? left->identity : NULL;
    const allocation_identity_t *right_id = right ? right->identity : NULL;
    pair->identity = NULL;
    if (!context->result->concurrent_bindings && context->result->control_flow == FLOW_NORMAL) {
        if (context->left->control_flow != FLOW_NORMAL)
            pair->identity = right_id;
        else if (context->right->control_flow != FLOW_NORMAL || left_id == right_id)
            pair->identity = left_id;
    }
    pair->current = lattice_join(context->result->arena, a, b);
    pair->summary = lattice_join(context->result->arena,
                                 left ? left->summary : make_bottom_element(),
                                 right ? right->summary : make_bottom_element());
    set_in_avl_tree(context->result->values, key, (value_t){.ptr = pair});
}

void collect_abstract_loop_jump(const abstract_state_t *state, bool next) {
    abstract_loop_t *loop = state->loop;
    assert(loop);
    abstract_state_t **target = next ? &loop->continues : &loop->breaks;
    abstract_state_t *old = *target;
    *target = old ? join_abstract_states(old, state) : clone_abstract_state(state);
    (*target)->handler = loop->handler;
    destroy_abstract_state(old);
}

void collect_abstract_throw(abstract_state_t *state, const lattice_element_t *value) {
    if (state->control_flow != FLOW_NORMAL)
        return;
    abstract_handler_t *handler = state->handler;
    if (handler) {
        abstract_state_t *old = handler->state;
        handler->state = old ? join_abstract_states(old, state) : clone_abstract_state(state);
        handler->value = old ? lattice_join(state->arena, handler->value, value) : value;
        destroy_abstract_state(old);
    }
    state->control_flow = FLOW_UNREACHABLE;
}

abstract_state_t *join_abstract_states(const abstract_state_t *left,
                                       const abstract_state_t *right) {
    if (!left || !right)
        return NULL;
    assert(left->arena == right->arena);
    assert(left->collector == right->collector);
    abstract_state_t *result = create_abstract_state(left->arena);
    result->collector = left->collector;
    result->handler = left->handler;
    result->loop = left->loop;
    result->control_flow = left->control_flow == FLOW_NORMAL || right->control_flow == FLOW_NORMAL
                               ? FLOW_NORMAL
                           : left->control_flow == FLOW_RETURN || right->control_flow == FLOW_RETURN
                               ? FLOW_RETURN
                               : FLOW_UNREACHABLE;
    result->return_value = left->return_value == right->return_value ? left->return_value : NULL;
    result->call_frame = left->call_frame;
    result->module_constants = left->module_constants && right->module_constants;
    result->concurrent_bindings = left->concurrent_bindings || right->concurrent_bindings;
    result->builtin_bindings_unknown =
        left->builtin_bindings_unknown || right->builtin_bindings_unknown;
    result->call_budget = left->call_budget;
    result->signatures_frozen = left->signatures_frozen || right->signatures_frozen;
    result->type_analysis_incomplete = left->type_analysis_incomplete;
    result->call_graph_node = left->call_graph_node;
    result->recursive_group = left->recursive_group;
    result->c_expressions = left->c_expressions;
    join_closure_cells(result, left, right);
    join_context_t context = {left, right, result};
    avl_tree_for_each(left->values, join_abstract_state_entry, &context);
    avl_tree_for_each(right->values, join_abstract_state_entry, &context);
    native_ownership_join(result, left, right);
    return result;
}

/** @brief Flushes one abstract-state entry into its declarator. */
static void flush_abstract_state_entry(void *user_data, void *key, value_t value) {
    declarator_t *declarator = (declarator_t *)key;
    lattice_pair_t *pair = (lattice_pair_t *)value.ptr;
    declarator->abstract_value = pair->summary;
    const abstract_state_t *state = user_data;
    add_analysis_event(state->collector,
                       ANALYSIS_DECLARATION_SUMMARY,
                       &declarator->base,
                       declarator,
                       pair->summary);
}

void flush_abstract_state(const abstract_state_t *state) {
    avl_tree_for_each(state->values, flush_abstract_state_entry, (void *)state);
}

void destroy_abstract_state(abstract_state_t *state) {
    if (state) {
        destroy_avl_tree(state->values);
        FREE(state);
    }
}

typedef struct {
    analysis_collector_t *collector;
    const node_t *node;
} collection_context_t;

static void collect_joined_entry(void *user_data, void *key, value_t value) {
    collection_context_t *context = user_data;
    lattice_pair_t *pair = (lattice_pair_t *)value.ptr;
    add_analysis_event(context->collector, ANALYSIS_STATE_JOIN, context->node, key, pair->current);
}

void collect_joined_abstract_state(const abstract_state_t *state, const node_t *node) {
    if (state->collector) {
        collection_context_t context = {state->collector, node};
        avl_tree_for_each(state->values, collect_joined_entry, &context);
    }
}

/** @brief Finds the function that owns a declaration, excluding nested functions. */
static const node_t *local_owner(const node_t *node) {
    while (node && node->vtbl->type != NODE_FUNCTION_OBJECT)
        node = node->parent;
    return node;
}

static void forget_entry(void *context, void *key, value_t value) {
    const declarator_t *decl = key;
    /* Original file-scope constant cells cannot be replaced by an unknown call.
       Do not extend this to lexical function declarations: flat closures can
       redirect them to mutable copied cells. Universal body analysis still seeds
       captures with TOP, so this does not specialize a contract to one closure. */
    if (((abstract_state_t *)context)->module_constants && decl != get_builtin_declarator()
        && decl->base.vtbl && decl->base.vtbl->type == NODE_CONSTANT_DECLARATOR
        && !local_owner(&decl->base)) {
        const lattice_pair_t *pair = value.ptr;
        const lattice_element_t *shared = forget_array_elements(pair->current);
        if (shared != pair->current || pair->identity)
            set_in_abstract_state(context, key, shared);
        return;
    }
    set_in_abstract_state(context, key, make_top_element());
}

typedef struct {
    abstract_state_t *state;
    const node_t *body;
} unknown_call_t;

static void forget_reachable_binding(void *context, void *key, value_t value) {
    const unknown_call_t *call = context;
    const declarator_t *decl = key;
    const node_t *parent = decl->base.parent;
    if (decl->base.vtbl && decl->base.vtbl->type == NODE_VARIABLE_DECLARATOR && parent
        && parent->parent == call->body) {
        const lattice_element_t *v = ((const lattice_pair_t *)value.ptr)->current;
        if (v->type == LATTICE_NULL || is_numeric_lattice_element(v) || is_string_lattice_element(v)
            || is_character_lattice_element(v) || is_boolean_lattice_element(v))
            return;
    }
    forget_entry(call->state, key, value);
}

void forget_unknown_call_values(abstract_state_t *state, const node_t *site) {
    native_ownership_invalidate(state);
    const node_t *function = declaration_owner(site);
    if (!function || state->concurrent_bindings
        || !function_keeps_scope_private(get_function_summaries(function))) {
        forget_abstract_values(state);
        return;
    }
    state->cells.count = 0;
    state->builtin_bindings_unknown = true;
    unknown_call_t call = {state, get_node_child(function, 1)};
    avl_tree_for_each(state->values, forget_reachable_binding, &call);
}

static void forget_vm_values(abstract_state_t *state) {
    state->cells.count = 0;
    state->builtin_bindings_unknown = true;
    avl_tree_for_each(state->values, forget_entry, state);
}

void forget_abstract_values_after_ownership_slot(abstract_state_t *state) {
    /* VM forget uses the ordinary setter, so suppress its ownership-reset hook
       only here, after the separate graph transfer has already been proved. */
    bool explicit_write = state->ownership_explicit_write;
    state->ownership_explicit_write = true;
    forget_vm_values(state);
    state->ownership_explicit_write = explicit_write;
}

void forget_abstract_values(abstract_state_t *state) {
    native_ownership_invalidate(state);
    forget_vm_values(state);
}

typedef struct {
    abstract_state_t *caller;
    const node_t *function;
    bool keep_identities;
} call_copy_t;

/** @brief Copies effects without exposing callee locals as live caller bindings. */
static void copy_call_entry(void *context, void *key, value_t value) {
    call_copy_t *copy = context;
    lattice_pair_t *source = value.ptr;
    lattice_pair_t *old = get_from_avl_tree(copy->caller->values, key).ptr;
    lattice_pair_t *pair = ALLOC(sizeof(*pair));
    pair->refs = 0;
    bool local = local_owner(key) == copy->function;
    pair->identity = copy->keep_identities && !local ? source->identity : NULL;
    pair->current = local ? (old ? old->current : make_null_element()) : source->current;
    pair->summary = lattice_join(copy->caller->arena,
                                 old ? old->summary : make_bottom_element(),
                                 source->summary);
    set_in_avl_tree(copy->caller->values, key, (value_t){.ptr = pair});
}

void apply_abstract_call_state(abstract_state_t *caller,
                               const abstract_state_t *result,
                               const node_t *function,
                               bool keep_identities) {
    caller->cells = result->cells;
    caller->builtin_bindings_unknown |= result->builtin_bindings_unknown;
    caller->concurrent_bindings |= result->concurrent_bindings;
    call_copy_t copy = {caller, function, keep_identities};
    avl_tree_for_each(result->values, copy_call_entry, &copy);
    /* A caller's ownership cannot be recovered from copied VM values. */
    native_ownership_invalidate(caller);
}

static void reset_local(void *context, void *key, value_t value) {
    call_copy_t *copy = context;
    if (local_owner(key) == copy->function) {
        lattice_pair_t *old = value.ptr;
        lattice_pair_t *pair = ALLOC(sizeof(*pair));
        *pair = (lattice_pair_t){.current = make_null_element(), .summary = old->summary};
        set_in_avl_tree(copy->caller->values, key, (value_t){.ptr = pair});
    }
}

void reset_abstract_call_locals(abstract_state_t *state, const node_t *function) {
    call_copy_t copy = {.caller = state, .function = function};
    avl_tree_for_each(state->values, reset_local, &copy);
}

/** @brief Shared bindings belong to an enclosing activation, not the current one. */
static void forget_capture(void *context, void *key, value_t ignored) {
    call_copy_t *copy = context;
    if (local_owner(key) != copy->function)
        set_in_abstract_state(copy->caller, key, make_top_element());
}

void forget_captured_abstract_values(abstract_state_t *state, const node_t *function) {
    state->cells.count = 0;
    state->builtin_bindings_unknown = true;
    call_copy_t context = {.caller = state, .function = function};
    avl_tree_for_each(state->values, forget_capture, &context);
}

/** @brief Mutable context for one loop-head widening pass. */
typedef struct {
    const abstract_state_t *head;
    abstract_state_t *joined;
    bool stable;
    loop_counter_t counter;
} loop_widening_t;

static const lattice_element_t *widen_loop_value(const lattice_element_t *value) {
    if (is_integer_lattice_element(value))
        return make_integer_element();
    if (is_real_lattice_element(value))
        return make_real_element();
    if (is_string_lattice_element(value))
        return make_string_element();
    if (is_boolean_lattice_element(value))
        return make_boolean_element();
    if (value->type == LATTICE_KNOWN_FUNCTION || value->type == LATTICE_FUNCTION_SET)
        return make_function_element();
    if (value->type == LATTICE_TYPED_ARRAY)
        return make_array_element();
    return value;
}

/** @brief Payload changes lose precision once, bounding numeric ascending chains. */
static void widen_loop_entry(void *user_data, void *key, value_t value) {
    loop_widening_t *context = user_data;
    const lattice_element_t *old = get_from_abstract_state(context->head, key);
    if (!old)
        old = make_null_element();
    lattice_pair_t *pair = value.ptr;
    const lattice_element_t *next = pair->current;
    if (!lattice_equal(next, old)) {
        if (key == context->counter.binding
            && lattice_equal(lattice_meet(context->joined->arena, next, context->counter.range),
                             next))
            next = context->counter.range;
        else if (next->type != LATTICE_NULLABLE)
            next = widen_loop_value(next);
        else if (old->type == LATTICE_NULLABLE) {
            /* Adding null alone needs no widening. A changing payload does. */
            const lattice_element_t *part = ((const nullable_element_t *)next)->non_null;
            next = make_nullable_element(context->joined->arena, widen_loop_value(part));
        }
    }
    pair->current = next;
    pair->summary = lattice_join(context->joined->arena, pair->summary, next);
    context->stable &=
        lattice_equal(next, old) && pair->identity == get_binding_identity(context->head, key);
}

abstract_state_t *widen_loop_state(const abstract_state_t *head,
                                   const abstract_state_t *back_edge,
                                   loop_counter_t counter,
                                   bool *stable) {
    abstract_state_t *joined = join_abstract_states(head, back_edge);
    loop_widening_t context = {head,
                               joined,
                               head->builtin_bindings_unknown == joined->builtin_bindings_unknown,
                               counter};
    avl_tree_for_each(joined->values, widen_loop_entry, &context);
    /* Re-evaluate the loop without assuming a single activation across iterations. */
    joined->cells.count = 0;
    *stable = context.stable && !head->cells.count && native_ownership_equal(head, joined);
    return joined;
}
