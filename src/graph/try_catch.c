/** @file try_catch.c
 * @copyright 2026 Ivan Kniazkov
 * @brief A try statement and its named catch block.
 */
#include "analysis/abstract_state.h"
#include "analysis/function_call_graph.h"
#include "analysis/reachability.h"
#include "analysis/simplification.h"
#include "codegen/code_builder.h"
#include "codegen/data_builder.h"
#include "codegen/source_builder.h"
#include "common_methods.h"
#include "declarations.h"
#include "expression.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "statement.h"
#include "statement_list.h"
#include "variable.h"

#include <assert.h>

/** @brief Catch names belong to the graph arena; both children are borrowed AST nodes. */
typedef struct {
    statement_t base;
    statement_t *body;
    string_view_t exception_name;
    statement_list_t *handler;
    declarator_t *exception_declarator;
} try_catch_t;

/** @brief Implements @ref node_vtbl_t::get_data. */
static node_display_value_t get_data(const node_t *node) {
    const try_catch_t *stmt = (const try_catch_t *)node;
    return (node_display_value_t){VIEW_TO_VALUE(stmt->exception_name), NODE_DISPLAY_VALUE_PLAIN};
}

/** @brief Implements @ref node_vtbl_t::get_child_count. */
static size_t get_child_count(const node_t *node) {
    return 2;
}

/** @brief Implements @ref node_vtbl_t::get_child. */
static node_t *get_child(const node_t *node, size_t index) {
    const try_catch_t *stmt = (const try_catch_t *)node;
    return index == 0 ? &stmt->body->base : index == 1 ? &stmt->handler->base.base : NULL;
}

/** @brief Implements @ref node_vtbl_t::get_child_tag. */
static const gchar_t *get_child_tag(const node_t *node, size_t index) {
    return index == 0 ? U"try" : index == 1 ? U"catch" : NULL;
}

/** @brief Preserve potential non-local transfers even while exception paths are opaque. */
static void collect_loop_transfers(const node_t *node, abstract_state_t *state) {
    if (!state->loop || node->vtbl->type == NODE_FUNCTION_OBJECT)
        return;
    node_type_t type = node->vtbl->type;
    if (type == NODE_BREAK || type == NODE_CONTINUE) {
        collect_abstract_loop_jump(state, type == NODE_CONTINUE);
        return;
    }
    size_t count = get_node_child_count(node);
    if (type == NODE_FOR_IN || type == NODE_FOR || type == NODE_WHILE || type == NODE_DO_WHILE)
        count = 3;
    for (size_t i = 0; i < count; i++)
        collect_loop_transfers(get_node_child(node, i), state);
}

/* The isolated type pass does not interpret exceptional call exits. In the
 * ordinary pass a direct call checks its actual target after evaluating arguments. */
bool supports_exception_flow(const node_t *node, bool allow_calls) {
    switch (node->vtbl->type) {
        case NODE_VARIABLE: {
            const variable_t *var = (const variable_t *)node;
            return var->declarator && var->declarator != get_builtin_declarator()
                   && !var->dynamic_lookup;
        }
        case NODE_SIMPLE_ASSIGNMENT: {
            const node_t *target = get_node_child(node, 0);
            if (target->vtbl->type != NODE_VARIABLE
                || !supports_exception_flow(target, allow_calls))
                return false;
            const declarator_t *decl = ((const variable_t *)target)->declarator;
            return decl->base.vtbl->type != NODE_CONSTANT_DECLARATOR
                   && supports_exception_flow(get_node_child(node, 1), allow_calls);
        }
        case NODE_FUNCTION_CALL:
            if (!allow_calls || get_node_child(node, 0)->vtbl->type != NODE_VARIABLE)
                return false;
            break;
        case NODE_FUNCTION_BODY:
        case NODE_STATEMENT_EXPRESSION:
        case NODE_STATEMENT_LIST:
        case NODE_EXPRESSION_PARENTHESIZED:
        case NODE_IF_ELSE:
        case NODE_TRY_CATCH:
        case NODE_BREAK:
        case NODE_CONTINUE:
        case NODE_RETURN:
        case NODE_THROW:
        case NODE_VARIABLE_DECLARATION:
        case NODE_CONSTANT_DECLARATION:
        case NODE_VARIABLE_DECLARATOR:
        case NODE_CONSTANT_DECLARATOR:
            break;
        default:
            return is_scalar_literal(node);
    }
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        if (!supports_exception_flow(get_node_child(node, i), allow_calls))
            return false;
    return true;
}

/* A skipped protected body may return an arbitrary value or jump to the
 * enclosing loop. Keep the ordinary continuation possible as well. */
static void opaque_body(const node_t *body, abstract_state_t *state) {
    forget_abstract_values(state);
    collect_loop_transfers(body, state);
    if (state->return_value)
        *state->return_value = make_top_element();
    if (state->type_analysis_incomplete)
        *state->type_analysis_incomplete = true;
    if (state->call_graph_node)
        state->call_graph_node->complete = false;
}

static void analyze_try(node_t *node,
                        abstract_state_t **state,
                        bool reachability,
                        analysis_collector_t *collector) {
    if ((*state)->control_flow != FLOW_NORMAL)
        return;
    if (node->vtbl->type == NODE_TRY_FINALLY) {
        opaque_body(node, *state);
        return;
    }
    try_catch_t *stmt = (try_catch_t *)node;
    node_t *body = &stmt->body->base;
    node_t *handler = &stmt->handler->base.base;
    abstract_handler_t caught = {0};
    abstract_handler_t *outer = (*state)->handler;
    if (supports_exception_flow(body, !(*state)->type_analysis_incomplete)) {
        (*state)->handler = &caught;
        if (reachability)
            visit_reachable_node(body, state, collector);
        else
            *state = execute_statement(stmt->body, *state, (*state)->arena);
        (*state)->handler = outer;
    } else {
        /* Either completion is possible, including a throw after arbitrary writes. */
        opaque_body(body, *state);
        caught.state = clone_abstract_state(*state);
        caught.value = make_top_element();
    }
    if (!caught.state) {
        if (reachability)
            mark_unreachable_subtree(handler, collector);
        return;
    }
    caught.state->handler = outer;
    set_in_abstract_state(caught.state, stmt->exception_declarator, caught.value);
    if (reachability)
        visit_reachable_node(handler, &caught.state, collector);
    else
        calculate_expression(&stmt->handler->base, caught.state, caught.state->arena);
    abstract_state_t *merged = join_abstract_states(*state, caught.state);
    destroy_abstract_state(caught.state);
    /* The enclosing block can retain the address of its current state. */
    abstract_state_t previous = **state;
    **state = *merged;
    *merged = previous;
    destroy_abstract_state(merged);
    if ((*state)->control_flow == FLOW_NORMAL)
        collect_joined_abstract_state(*state, node);
}

static abstract_state_t *execute(node_t *node, abstract_state_t *state, arena_t *arena) {
    analyze_try(node, &state, false, NULL);
    return state;
}

static const lattice_element_t *
analyze_reachability(node_t *node, abstract_state_t **state, analysis_collector_t *collector) {
    analyze_try(node, state, true, collector);
    return make_top_element();
}

/** @brief Implements @ref node_vtbl_t::generate_goat_code. */
static string_value_t generate_goat_code(const node_t *node) {
    const try_catch_t *stmt = (const try_catch_t *)node;
    string_value_t body = generate_goat_code_from_statement(stmt->body);
    string_value_t handler = generate_goat_code_from_expression(&stmt->handler->base);
    string_value_t result =
        format_string(U"try %s catch (%s) %s", body.data, stmt->exception_name.data, handler.data);
    FREE_STRING(body);
    FREE_STRING(handler);
    return result;
}

/** @brief Implements @ref node_vtbl_t::generate_indented_goat_code. */
static void
generate_indented_goat_code(const node_t *node, source_builder_t *builder, size_t indent) {
    const try_catch_t *stmt = (const try_catch_t *)node;
    add_static_source(builder, indent, U"try");
    const node_t *body = &stmt->body->base;
    if (body->vtbl->type == NODE_STATEMENT_EXPRESSION
        && get_node_child(body, 0)->vtbl->type == NODE_STATEMENT_LIST) {
        append_static_source(builder, U" ");
        generate_indented_goat_code_from_node(get_node_child(body, 0), builder, indent);
    } else {
        generate_indented_goat_code_from_statement(stmt->body, builder, indent + 1);
    }
    add_source(builder, indent, U"catch (%s) ", stmt->exception_name.data);
    generate_indented_goat_code_from_expression(&stmt->handler->base, builder, indent);
}

/** @brief Emits separate try/catch contexts, binding the thrown stack value in catch. */
static instr_index_t generate_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    const try_catch_t *stmt = (const try_catch_t *)node;
    instr_index_t first = add_instruction(code, (instruction_t){.opcode = TRY});
    generate_bytecode_from_statement(stmt->body, code, data);
    add_instruction(code, (instruction_t){.opcode = RESTORE});
    instr_index_t skip = add_instruction(code, (instruction_t){.opcode = JUMP});
    get_instruction(code, first)->arg1 = get_next_instruction_index(code);
    add_instruction(code, (instruction_t){.opcode = ENTER});
    add_instruction(
        code,
        (instruction_t){.opcode = VAR,
                        .arg1 = add_string_to_data_segment(data, stmt->exception_name.data)});
    /* The catch block shares the context that contains the exception binding. */
    for (size_t i = 0; i < get_node_child_count(&stmt->handler->base.base); i++)
        generate_bytecode_from_node(get_node_child(&stmt->handler->base.base, i), code, data);
    add_instruction(code, (instruction_t){.opcode = RESTORE});
    get_instruction(code, skip)->arg1 = get_next_instruction_index(code);
    return first;
}

/** @brief Implements node_vtbl_t::replace_child for the try statement. */
static bool replace_child(node_t *node, node_t *old_child, node_t *new_child) {
    try_catch_t *stmt = (try_catch_t *)node;
    if ((node_t *)stmt->body != old_child
        || (!is_statement(new_child->vtbl->type) && !is_branch_or_loop(new_child->vtbl->type)))
        return false;
    stmt->body = (statement_t *)new_child;
    return true;
}

static node_vtbl_t vtbl = {
    .type = NODE_TRY_CATCH,
    .analyze_reachability = analyze_reachability,
    .is_pure = not_pure,
    .simplify = no_simplification,
    .collect_direct_effects = collect_child_effects,
    .type_name = U"try-catch",
    .get_data = get_data,
    .get_property_count = no_properties,
    .get_property = no_property,
    .get_child_count = get_child_count,
    .get_child = get_child,
    .get_child_tag = get_child_tag,
    .insert_child_before = no_child_insertion,
    .replace_child = replace_child,
    .get_related_count = no_related_nodes,
    .get_related = no_related_node,
    .get_relation_type = no_relation_type,
    .calculate = no_abstract_value,
    .execute = execute,
    .generate_goat_code = generate_goat_code,
    .generate_indented_goat_code = generate_indented_goat_code,
    .generate_bytecode = generate_bytecode,
    .can_generate_c_code = cannot_generate_c_code,
    .generate_c_code = no_c_code,
    .generate_indented_c_code = no_indented_c_code,
    .generate_bytecode_assign = no_bytecode_assignment,
    .generate_bytecode_deferred = no_deferred_bytecode,
};

node_t *create_try_catch_node(arena_t *arena,
                              statement_t *body,
                              string_view_t exception_name,
                              statement_list_t *handler) {
    assert(body
           && (is_statement(body->base.vtbl->type) || is_branch_or_loop(body->base.vtbl->type)));
    assert(exception_name.data && exception_name.length);
    assert(handler && handler->base.base.vtbl->type == NODE_STATEMENT_LIST);
    try_catch_t *stmt = alloc_zeroed_from_arena(arena, sizeof(try_catch_t));
    stmt->base.base.vtbl = &vtbl;
    stmt->body = body;
    stmt->exception_name = copy_string_to_arena(arena, exception_name.data, exception_name.length);
    stmt->handler = handler;
    stmt->exception_declarator =
        create_synthetic_variable_declaration_node(arena, stmt->exception_name).declarator;
    return &stmt->base.base;
}

declarator_t *get_catch_declarator(node_t *node) {
    assert(node->vtbl->type == NODE_TRY_CATCH);
    return ((try_catch_t *)node)->exception_declarator;
}

/** @brief Cleanup uses the same two scoped children but has no catch binding. */
static const gchar_t *finally_tag(const node_t *node, size_t index) {
    return index == 0 ? U"try" : index == 1 ? U"finally" : NULL;
}

static string_value_t finally_source(const node_t *node) {
    const try_catch_t *stmt = (const try_catch_t *)node;
    string_value_t body = generate_goat_code_from_statement(stmt->body);
    string_value_t cleanup = generate_goat_code_from_expression(&stmt->handler->base);
    string_value_t result = format_string(
        stmt->body->base.vtbl->type == NODE_TRY_CATCH ? U"%s finally %s" : U"try %s finally %s",
        body.data,
        cleanup.data);
    FREE_STRING(body);
    FREE_STRING(cleanup);
    return result;
}

static void finally_indented(const node_t *node, source_builder_t *builder, size_t indent) {
    add_formatted_source(builder, indent, finally_source(node));
}

static instr_index_t finally_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    const try_catch_t *stmt = (const try_catch_t *)node;
    instr_index_t first = add_instruction(code, (instruction_t){.opcode = FINALLY_ENTER});
    generate_bytecode_from_statement(stmt->body, code, data);
    instr_index_t normal = add_instruction(code, (instruction_t){.opcode = FINALLY_LEAVE});
    get_instruction(code, first)->arg1 = get_next_instruction_index(code);
    generate_bytecode_from_node(&stmt->handler->base.base, code, data);
    /* Block expressions leave their data object on the operand stack. */
    add_instruction(code, (instruction_t){.opcode = POP});
    add_instruction(code, (instruction_t){.opcode = FINALLY_END});
    get_instruction(code, normal)->arg1 = get_next_instruction_index(code);
    return first;
}

node_t *create_try_finally_node(arena_t *arena, statement_t *body, statement_list_t *cleanup) {
    static node_vtbl_t finally_vtbl;
    finally_vtbl = vtbl;
    finally_vtbl.type = NODE_TRY_FINALLY;
    finally_vtbl.type_name = U"try finally";
    finally_vtbl.get_data = no_data;
    finally_vtbl.get_child_tag = finally_tag;
    finally_vtbl.generate_goat_code = finally_source;
    finally_vtbl.generate_indented_goat_code = finally_indented;
    finally_vtbl.generate_bytecode = finally_bytecode;
    try_catch_t *stmt = alloc_zeroed_from_arena(arena, sizeof(*stmt));
    stmt->base.base.vtbl = &finally_vtbl;
    stmt->body = body;
    stmt->handler = cleanup;
    return &stmt->base.base;
}
