/**
 * @file analysis.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementation of static code analysis functions.
 */

#include "analysis.h"

#include "access.h"
#include "c_body.h"
#include "c_contract.h"
#include "cli/options.h"
#include "common/compilation_error.h"
#include "function_call_graph.h"
#include "function_effects.h"
#include "function_return.h"
#include "function_summary.h"
#include "goat/unicode.h"
#include "graph/compound_assignment.h"
#include "graph/declarations.h"
#include "graph/expression.h"
#include "graph/loop.h"
#include "graph/node.h"
#include "graph/statement.h"
#include "graph/variable.h"
#include "interpreter.h"
#include "iteration.h"
#include "lib/collections/queue.h"
#include "lib/collections/vector.h"
#include "lib/memory/allocate.h"
#include "lib/memory/arena.h"
#include "model/context.h"
#include "model/object.h"
#include "native_cycle_budget.h"
#include "process_entry.h"
#include "properties.h"
#include "reachability.h"
#include "resources/messages.h"
#include "simplification.h"
#include "switch_warnings.h"
#include "unused_bindings.h"

#include <assert.h>

/** @brief Adds built-ins to the root scope using a shared synthetic declarator. */
static scope_t *create_scope_from_root_context(arena_t *arena) {
    scope_t *scope = create_scope(arena, NULL);
    object_array_t keys = get_root_binding_keys();
    const declarator_t *declarator = get_builtin_declarator();
    for (size_t index = 0; index < keys.size; index++) {
        const object_t *key = keys.items[index];
        string_value_t key_str = convert_object_to_string(key);
        add_symbol_to_scope(scope, key_str.data, declarator);
    }
    return scope;
}

/**
 * @brief Binds names declared on earlier interactive lines as synthetic mutable declarators.
 *
 * The session data object keeps every top-level variable and constant declared so far. Each of
 * its keys becomes a synthetic variable declarator in the root scope, so a later line can read
 * or update such a name without creating a new implicit constant.
 */
static void add_session_symbols_to_scope(arena_t *arena, scope_t *scope, object_t *session) {
    object_array_t keys = get_object_keys(session);
    for (size_t index = 0; index < keys.size; index++) {
        string_value_t key_str = convert_object_to_string(keys.items[index]);
        string_view_t name = copy_string_to_arena(arena, key_str.data, key_str.length);
        variable_declaration_pair_t pair = create_synthetic_variable_declaration_node(arena, name);
        add_symbol_to_scope(scope, name.data, pair.declarator);
        FREE_STRING(key_str);
    }
}

/**
 * @brief Assigns parents, scopes, and node IDs; queues functions for later binding.
 * Functions restart numbering; ordinary blocks inherit the sequence. Outer scopes
 * must be bound before inner functions so closures can resolve later declarations.
 */
static void assign_node_indexes_and_scopes(node_t *node,
                                           node_t *parent,
                                           queue_t *functions,
                                           arena_t *arena,
                                           scope_t *scope,
                                           unsigned int *next_id) {
    node->parent = parent;
    node->scope = scope;
    if (node->vtbl->type == NODE_FUNCTION_OBJECT) {
        reset_function_summary_set(get_function_summaries(node));
        set_function_parent_independence(node, false);
    }
    node->flags &= ~(NODE_FLAG_UNREACHABLE | NODE_FLAG_PURE | NODE_FLAG_C_COMPATIBLE);
    if (is_expression(node->vtbl->type))
        ((expression_t *)node)->immediate_value = NULL;
    if (node->vtbl->type == NODE_IF_ELSE)
        set_if_else_condition_truth(node, ABSTRACT_EITHER);
    if (is_declarator(node->vtbl->type))
        ((declarator_t *)node)->abstract_value = NULL;
    node->id = (*next_id)++;
    const size_t child_count = get_node_child_count(node);
    for (size_t child_id = 0; child_id < child_count; child_id++) {
        node_t *child = get_node_child(node, child_id);
        if (node->vtbl->type == NODE_TRY_CATCH && child_id == 0) {
            assign_node_indexes_and_scopes(child,
                                           node,
                                           functions,
                                           arena,
                                           create_scope(arena, scope),
                                           next_id);
            continue;
        }
        switch (child->vtbl->type) {
            case NODE_FUNCTION_OBJECT: {
                /* Queue inner functions until enclosing names have been bound. */
                enqueue(functions, child);
                scope_t *inner_scope = create_scope(arena, scope);
                unsigned int inner_counter = 1;
                assign_node_indexes_and_scopes(child,
                                               node,
                                               functions,
                                               arena,
                                               inner_scope,
                                               &inner_counter);
                break;
            }
            case NODE_WHILE:
            case NODE_DO_WHILE:
            case NODE_FOR:
            case NODE_STATEMENT_LIST: {
                /* Ordinary blocks keep the enclosing ID sequence. */
                scope_t *inner_scope = create_scope(arena, scope);
                assign_node_indexes_and_scopes(child, node, functions, arena, inner_scope, next_id);
                break;
            }
            default: {
                assign_node_indexes_and_scopes(child, node, functions, arena, scope, next_id);
                break;
            }
        }
    }
    if (node->vtbl->type == NODE_FOR_IN) {
        declarator_t *decl = get_for_in_declarator(node);
        decl->base.parent = node;
        decl->base.scope = get_node_child(get_node_child(node, 3), 0)->scope;
        decl->base.id = (*next_id)++;
        decl->base.position = node->position;
        decl->abstract_value = NULL;
    }
    if (node->vtbl->type == NODE_TRY_CATCH) {
        declarator_t *decl = get_catch_declarator(node);
        decl->base.parent = node;
        decl->base.scope = get_node_child(node, 1)->scope;
        decl->base.id = (*next_id)++;
        decl->base.position = node->position;
        decl->abstract_value = NULL;
    }
}

/**
 * @brief Attaches a synthetic subtree to an existing scope and repairs parent links.
 * Does not assign IDs or introduce scopes.
 */
static void assign_scope_to_subtree(node_t *node, node_t *parent, scope_t *scope) {
    node->parent = parent;
    node->scope = scope;
    if (node->vtbl->type == NODE_FUNCTION_OBJECT)
        return;
    const size_t child_count = get_node_child_count(node);
    for (size_t child_id = 0; child_id < child_count; child_id++) {
        node_t *child = get_node_child(node, child_id);
        assign_scope_to_subtree(child, node, scope);
    }
}

/** @brief Returns true when the node sits inside a function body (closure or method). */
static bool is_inside_function(const node_t *node) {
    for (const node_t *ancestor = node->parent; ancestor; ancestor = ancestor->parent) {
        if (ancestor->vtbl->type == NODE_FUNCTION_OBJECT)
            return true;
    }
    return false;
}

/** @brief Inherited bindings are only known at runtime, including in captured closures. */
static bool inheritance_binding_is_dynamic(const node_t *node, const declarator_t *binding) {
    for (const node_t *p = node; p->parent; p = p->parent) {
        if (p->vtbl->type != NODE_STATEMENT_LIST || p->parent->vtbl->type != NODE_INHERITANCE)
            continue;
        for (const scope_t *scope = node->scope; scope; scope = scope->parent) {
            if (binding && binding->base.scope == scope)
                return false;
            if (scope == p->scope)
                return true;
        }
    }
    return false;
}

/** @brief Finds the nearest statement that contains a variable usage. */
static node_t *find_parent_statement(variable_t *var) {
    node_t *node = var->base.base.base.parent;
    while (node) {
        if (node->parent && is_statement_list(node->parent->vtbl->type)
            && (is_statement(node->vtbl->type) || is_branch_or_loop(node->vtbl->type))) {
            return node;
        }
        node = node->parent;
    }
    assert(false);
}

/**
 * @brief Deferred AST insertion request.
 *
 * Stores a synthetic node that must be inserted into the tree after variable binding is complete.
 *
 * Insertions are deferred because adding nodes during the binding pass would change traversal
 * structure and node indexes while the analyzer is still walking the existing tree.
 */
typedef struct {
    /** @brief Parent node that receives the inserted child. */
    node_t *target;

    /** @brief Synthetic node to insert. */
    node_t *item;

    /** @brief Existing child before which `item` should be inserted. */
    node_t *before;

    /** @brief Whether `item` replaces `before` instead of being inserted before it. */
    bool replace;
} insertion_t;

/** @brief Detects a write inside a pending implicit constant's own initializer.
 * Function bodies execute later; declaration identity distinguishes shadowed names.
 */
static bool writes_pending_constant(const node_t *node,
                                    const declarator_t *binding,
                                    const vector_t *insertions) {
    const node_t *parent = node->parent;
    if (!parent)
        return false;
    node_type_t type = parent->vtbl->type;
    bool write = is_compound_assignment_target(node)
                 || (type == NODE_SIMPLE_ASSIGNMENT && get_node_child(parent, 0) == node)
                 || (type >= NODE_PREFIX_INCREMENT && type <= NODE_POSTFIX_DECREMENT);
    if (!write)
        return false;
    for (size_t i = 0; i < insertions->size; i++) {
        const insertion_t *insertion = insertions->data[i];
        if (!insertion->replace || get_node_child(insertion->item, 0) != &binding->base)
            continue;
        for (const node_t *ancestor = parent; ancestor; ancestor = ancestor->parent) {
            if (ancestor->vtbl->type == NODE_FUNCTION_OBJECT)
                break;
            if (ancestor == insertion->before)
                return true;
        }
    }
    return false;
}

/** @brief Reserved built-in names cannot be shadowed, including hidden binders. */
static void check_reserved_declaration(const declarator_t *decl,
                                       parser_memory_t *memory,
                                       compilation_error_t **errors) {
    if (!is_launch_constant_name(decl->name) && !is_arguments_name(decl->name))
        return;
    const node_t *positioned = &decl->base;
    while (positioned->parent && !positioned->position)
        positioned = positioned->parent;
    compilation_error_t *error = create_error_from_node(
        memory->errors,
        positioned,
        ERROR,
        is_arguments_name(decl->name) ? get_messages()->reserved_arguments_name
                                      : get_messages()->reserved_launch_constant,
        decl->name.data);
    error->next = *errors;
    *errors = error;
}

/**
 * @brief Binds names within a subtree, skipping nested functions.
 * Implicit declarations are queued for insertion after traversal to avoid invalidating
 * child indexes. Nested functions are bound separately after their enclosing scopes.
 */
static void bind_variables_from_node_and_children(node_t *node,
                                                  parser_memory_t *memory,
                                                  vector_t *insertions,
                                                  compilation_error_t **errors,
                                                  options_t *options) {
    if (node->vtbl->type == NODE_TRY_CATCH) {
        bind_variables_from_node_and_children(get_node_child(node, 0),
                                              memory,
                                              insertions,
                                              errors,
                                              options);
        declarator_t *decl = get_catch_declarator(node);
        check_reserved_declaration(decl, memory, errors);
        add_symbol_to_scope(decl->base.scope, decl->name.data, decl);
        bind_variables_from_node_and_children(get_node_child(node, 1),
                                              memory,
                                              insertions,
                                              errors,
                                              options);
        return;
    }
    if (node->vtbl->type == NODE_FOR_IN) {
        bind_variables_from_node_and_children(get_node_child(node, 0),
                                              memory,
                                              insertions,
                                              errors,
                                              options);
        declarator_t *decl = get_for_in_declarator(node);
        check_reserved_declaration(decl, memory, errors);
        add_symbol_to_scope(decl->base.scope, decl->name.data, decl);
        bind_variables_from_node_and_children(get_node_child(node, 3),
                                              memory,
                                              insertions,
                                              errors,
                                              options);
        return;
    }
    if (is_declarator(node->vtbl->type)) {
        declarator_t *declarator = (declarator_t *)node;
        check_reserved_declaration(declarator, memory, errors);
        add_symbol_to_scope(node->scope, declarator->name.data, declarator);
    } else if (node->vtbl->type == NODE_FUNCTION_OBJECT) {
        /* Bind nested functions later so closures can refer to later declarations. */
        return;
    } else if (node->vtbl->type == NODE_VARIABLE) {
        variable_t *var = (variable_t *)node;
        if (is_arguments_name(var->name)) {
            /* This builtin is call-local even inside receiver/inheritance scopes. */
            var->declarator = get_builtin_declarator();
            var->dynamic_lookup = false;
            const node_t *target = node;
            while (target->parent && target->parent->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
                target = target->parent;
            const node_t *parent = target->parent;
            node_type_t type = parent ? parent->vtbl->type : NODE_ROOT;
            bool write = is_compound_assignment_target(target)
                         || (type == NODE_SIMPLE_ASSIGNMENT && get_node_child(parent, 0) == target)
                         || (type >= NODE_PREFIX_INCREMENT && type <= NODE_POSTFIX_DECREMENT);
            if (write || !is_inside_function(node)) {
                compilation_error_t *error =
                    create_error_from_node(memory->errors,
                                           node,
                                           ERROR,
                                           write ? get_messages()->reserved_arguments_name
                                                 : get_messages()->arguments_outside_function);
                error->next = *errors;
                *errors = error;
            }
            return;
        }
        if (is_launch_constant_name(var->name)) {
            var->declarator = get_builtin_declarator();
            var->dynamic_lookup = false;
            const node_t *parent = node->parent;
            node_type_t type = parent ? parent->vtbl->type : NODE_ROOT;
            if (is_compound_assignment_target(node)
                || (type == NODE_SIMPLE_ASSIGNMENT && get_node_child(parent, 0) == node)
                || (type >= NODE_PREFIX_INCREMENT && type <= NODE_POSTFIX_DECREMENT)) {
                compilation_error_t *error =
                    create_error_from_node(memory->errors,
                                           node,
                                           ERROR,
                                           get_messages()->reserved_launch_constant,
                                           var->name.data);
                error->next = *errors;
                *errors = error;
            }
            return;
        }
        declarator_t *declarator = find_symbol_in_scope_and_parents(node->scope, var->name.data);
        if (inheritance_binding_is_dynamic(node, declarator)) {
            var->dynamic_lookup = true;
            /* Keep the lexical candidate alive even though a prototype may shadow it. */
            var->declarator = declarator;
            return;
        }
        if (declarator == NULL) {
            node_t *parent = var->base.base.base.parent;
            node_type_t parent_type = parent ? parent->vtbl->type : NODE_ROOT;
            bool is_left_operand =
                parent_type == NODE_SIMPLE_ASSIGNMENT && get_node_child(parent, 0) == (node_t *)var;
            if (is_left_operand) {
                if (var->name.length == 4 && var->name.data
                    && !MEMCMP(var->name.data, U"this", 4)) {
                    compilation_error_t *error =
                        create_error_from_node(memory->errors,
                                               node,
                                               ERROR,
                                               get_messages()->reserved_this_name);
                    error->next = *errors;
                    *errors = error;
                    return;
                }
                node_t *assign_parent = parent->parent;
                if (assign_parent && assign_parent->vtbl->type == NODE_STATEMENT_EXPRESSION
                    && assign_parent->parent
                    && is_statement_list(assign_parent->parent->vtbl->type)) {
                    /* A standalone assignment to an undeclared name declares a constant. Names
                       bound earlier in an interactive session are resolved before this branch. */
                    node_t *statement = find_parent_statement(var);
                    assert(is_statement_list(statement->parent->vtbl->type));
                    expression_t *initial = (expression_t *)get_node_child(parent, 1);
                    constant_declaration_pair_t pair =
                        create_synthetic_constant_declaration_node(memory->graph,
                                                                   var->name,
                                                                   initial);
                    insertion_t *insertion = ALLOC(sizeof(insertion_t));
                    insertion->target = statement->parent;
                    insertion->item = pair.declaration;
                    insertion->before = statement;
                    insertion->replace = true;
                    append_to_vector(insertions, insertion);
                    var->declarator = pair.declarator;
                    add_symbol_to_scope(statement->parent->scope, var->name.data, pair.declarator);
                } else {
                    /* The assignment is not a standalone statement: the case is ambiguous. */
                    compilation_error_t *error = create_error_from_node(
                        memory->errors,
                        node,
                        ERROR,
                        get_messages()->implicit_constant_declaration_invalid,
                        var->name.data);
                    error->next = *errors;
                    *errors = error;
                }
            } else if (is_compound_assignment_target(node)
                       || (parent_type >= NODE_PREFIX_INCREMENT
                           && parent_type <= NODE_POSTFIX_DECREMENT)) {
                /* An update of an undeclared name is ambiguous at the top level. Inside a
                   function body such an update resolves dynamically through the closure and
                   method-receiver chain, so it is allowed and treated like a read. */
                if (!is_inside_function(node)) {
                    compilation_error_t *error = create_error_from_node(
                        memory->errors,
                        node,
                        ERROR,
                        get_messages()->implicit_constant_declaration_invalid,
                        var->name.data);
                    error->next = *errors;
                    *errors = error;
                } else if (options->enable_warnings && !options->interactive) {
                    compilation_error_t *error =
                        create_error_from_node(memory->errors,
                                               node,
                                               WARNING,
                                               get_messages()->variable_used_before_declaration,
                                               var->name.data);
                    error->next = *errors;
                    *errors = error;
                    var->declarator = NULL;
                } else {
                    var->declarator = NULL;
                }
            } else {
                /* A read of an undeclared name yields null and declares nothing. */
                if (options->enable_warnings && !options->interactive
                    && !(var->name.length == 4 && !MEMCMP(var->name.data, U"this", 4))) {
                    compilation_error_t *error =
                        create_error_from_node(memory->errors,
                                               node,
                                               WARNING,
                                               get_messages()->variable_used_before_declaration,
                                               var->name.data);
                    error->next = *errors;
                    *errors = error;
                }
                var->declarator = NULL;
            }
        } else {
            var->declarator = declarator;
            if (writes_pending_constant(node, declarator, insertions)) {
                compilation_error_t *error =
                    create_error_from_node(memory->errors,
                                           node,
                                           ERROR,
                                           get_messages()->implicit_constant_declaration_invalid,
                                           var->name.data);
                error->next = *errors;
                *errors = error;
            }
        }
        return;
    }

    size_t count = get_node_child_count(node);
    for (size_t index = 0; index < count; index++) {
        bind_variables_from_node_and_children(get_node_child(node, index),
                                              memory,
                                              insertions,
                                              errors,
                                              options);
    }
}

/** @brief Binds queued roots in enclosing-before-nested order for closure resolution. */
static void bind_variables_in_functions(queue_t *functions,
                                        parser_memory_t *memory,
                                        vector_t *insertions,
                                        compilation_error_t **errors,
                                        options_t *options) {
    while (!is_queue_empty(functions)) {
        node_t *node = (node_t *)dequeue(functions);
        size_t count = get_node_child_count(node);
        for (size_t index = 0; index < count; index++) {
            bind_variables_from_node_and_children(get_node_child(node, index),
                                                  memory,
                                                  insertions,
                                                  errors,
                                                  options);
        }
    }
}

/* A reference crosses a function boundary when its declaration lives outside
 * that function. For a deeply nested closure, invalidate every crossed function,
 * not just the innermost one: creating the nested closure also needs the cell.
 * A declaration inside an outer function stops the invalidation at that boundary.
 * Unknown/dynamic names cannot provide positive evidence at any boundary. */
static void invalidate_parent_captures(const variable_t *variable) {
    const declarator_t *decl = variable->declarator;
    /* `this` cannot be declared or assigned by user code. Every ordinary
       invocation supplies a fresh receiver/context binding, so it is never an
       outer lexical capture, even when inheritance lookup is dynamic. */
    if (variable->name.length == 4 && !MEMCMP(variable->name.data, U"this", 4))
        return;
    if (!variable->dynamic_lookup && decl == get_builtin_declarator())
        return;
    const node_t *owner = NULL;
    if (decl && !variable->dynamic_lookup) {
        owner = decl->base.parent;
        while (owner && owner->vtbl->type != NODE_FUNCTION_OBJECT)
            owner = owner->parent;
    }
    const node_t *node = &variable->base.base.base;
    for (node_t *ancestor = node->parent; ancestor && ancestor != owner;
         ancestor = ancestor->parent) {
        if (ancestor->vtbl->type == NODE_FUNCTION_OBJECT)
            set_function_parent_independence(ancestor, false);
    }
}

/* This pass visits the bound, unoptimized syntax, including code unreachable
 * in this VM. It deliberately does not consult abstract values or call graphs:
 * constant folding and dead-code elimination must not erase a capture. */
static void prove_parent_independence(node_t *node) {
    if (node->vtbl->type == NODE_FUNCTION_OBJECT)
        set_function_parent_independence(node, true);
    else if (node->vtbl->type == NODE_VARIABLE)
        invalidate_parent_captures((const variable_t *)node);
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        prove_parent_independence(get_node_child(node, i));
}

compilation_error_t *analyze(node_t *root_node,
                             parser_memory_t *memory,
                             options_t *options,
                             analysis_collector_t *collector) {
    restore_graph(root_node);
    scope_t *root_scope = create_scope_from_root_context(memory->graph);
    if (options->session_object) {
        add_session_symbols_to_scope(memory->graph, root_scope, options->session_object);
    }

    /* Queue functions in enclosing-before-nested order. */
    unsigned int node_counter = 0;
    root_node->id = ++node_counter;
    queue_t *functions = create_queue();
    enqueue(functions, root_node);
    assign_node_indexes_and_scopes(root_node,
                                   NULL,
                                   functions,
                                   memory->graph,
                                   root_scope,
                                   &node_counter);

    compilation_error_t *errors = NULL;
    vector_t *insertions = create_vector();
    bind_variables_in_functions(functions, memory, insertions, &errors, options);
    destroy_queue(functions);

    /* Traversal is complete; synthetic declarations can now be inserted. */
    for (size_t index = 0; index < insertions->size; index++) {
        insertion_t *insertion = (insertion_t *)insertions->data[index];
        if (insertion->replace)
            replace_child_node(insertion->target, insertion->before, insertion->item);
        else
            insert_child_node_before(insertion->target, insertion->item, insertion->before);
        assign_scope_to_subtree(insertion->item, insertion->target, insertion->target->scope);
    }
    destroy_vector_ex(insertions, FREE);

    validate_iteration_sources(root_node, memory->graph, memory->errors, &errors);
    analyze_access(root_node, memory->errors, &errors);

    if (options->enable_warnings)
        warn_duplicate_cases(root_node, memory->graph, memory->errors, &errors);

    if (get_most_severe_compilation_error(errors) > WARNING)
        return errors;
    prove_parent_independence(root_node);
    validate_process_create_entries(root_node, memory->errors, &errors);
    if (get_most_severe_compilation_error(errors) > WARNING
        || options->optimization_level == OPTIMIZATION_NONE)
        return errors;

    if (options->module_source)
        interpret_module(root_node, memory, collector);
    else
        interpret(root_node, memory, collector);

    function_call_graph_t *calls = build_function_call_graph(root_node, memory->graph, 1024);
    analyze_function_return_types(root_node);
    solve_function_recursion(calls, 64);
    /* Generic receiver domains must be known before proving string-method purity. */
    analyze_function_operator_effects(root_node, calls, 64);
    analyze_function_c_contracts(root_node);
    analyze_function_c_bodies(calls, 64);
    analyze_native_cycle_budgets(calls);
    if (requires_access_safe_optimization(root_node)
        || requires_concurrency_safe_optimization(root_node)) {
        /* Scope identities and mutable flat captures are observable. Do not prune or fold
           bindings from abstract samples; only closed scalar expressions can be replaced. */
        classify_node_properties(root_node, collector);
        add_call_graph_events(collector, calls);
        simplify_access_safe_expressions(root_node, memory->graph);
        return errors;
    }
    mark_unreachable_code(root_node, memory->graph, collector);
    classify_node_properties(root_node, collector);
    add_call_graph_events(collector, calls);
    simplify_graph(root_node, memory->graph);
    if (options->module_source)
        eliminate_unused_module_bindings(root_node, memory->graph);
    else
        eliminate_unused_bindings(root_node, memory->graph);
    return errors;
}
