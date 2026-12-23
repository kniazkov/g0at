/**
 * @file return.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementation of the return statement node.
 */

#include "analysis/abstract_state.h"
#include "analysis/c_body.h"
#include "analysis/function_call.h"
#include "analysis/lattice.h"
#include "analysis/reachability.h"
#include "codegen/c_lowering.h"
#include "codegen/code_builder.h"
#include "codegen/data_builder.h"
#include "codegen/source_builder.h"
#include "common_methods.h"
#include "expression.h"
#include "lib/memory/allocate.h"
#include "lib/memory/arena.h"
#include "lib/strings/string_ext.h"
#include "replacement.h"
#include "statement.h"

/** @brief Implements node_vtbl_t::can_generate_c_code for a complete numeric body. */
static bool can_generate_c_code(const node_t *node,
                                const lattice_element_t *value,
                                const c_expression_context_t *context) {
    if (!context || !context->graph)
        return false;
    const node_t *child = get_node_child(node, 0);
    c_value_type_t type = classify_c_result_type(context->summary->return_type->type);
    if (!child || replacement_original(child)->vtbl->type == NODE_NULL)
        return type == C_VALUE_NULL;
    c_value_type_t actual = c_expression_type(context, child);
    return actual == type
           || (type == C_VALUE_NUMERIC && (actual == C_VALUE_INT64 || actual == C_VALUE_DOUBLE));
}

/** @brief AST node representing a return statement. */
typedef struct {
    /** @brief Base statement structure. */
    statement_t base;

    /**
     * @brief The expression representing the return value (optional).
     *
     * This can be `NULL` for `return;` without a value, or point to an expression that produces the
     * return value (e.g., `return x + 1;`).
     */
    expression_t *value;
} return_t;

/** @brief Implements @ref node_vtbl_t::get_child_count. */
static size_t get_child_count(const node_t *node) {
    const return_t *stmt = (const return_t *)node;
    return stmt->value != NULL ? 1 : 0;
}

/** @brief Implements @ref node_vtbl_t::get_child. */
static node_t *get_child(const node_t *node, size_t index) {
    const return_t *stmt = (const return_t *)node;
    if (index == 0 && stmt->value) {
        return &stmt->value->base;
    }
    return NULL;
}

/** @brief Implements @ref node_vtbl_t::get_child_tag. */
static const gchar_t *get_child_tag(const node_t *node, size_t index) {
    const return_t *stmt = (const return_t *)node;
    if (index == 0 && stmt->value) {
        return U"expression";
    }
    return NULL;
}

/** RET evaluates its operand first. Without a function target the VM raises
 * the string exception RETURN_OUTSIDE_FUNCTION in the current context. */
static void finish_return(abstract_state_t *state, const lattice_element_t *value) {
    if (state->control_flow != FLOW_NORMAL)
        return;
    if (value->type == LATTICE_BOTTOM) {
        state->control_flow = FLOW_UNREACHABLE;
        return;
    }
    if (!state->return_value) {
        collect_abstract_throw(state, make_string_element());
        return;
    }
    const lattice_element_t *previous = *state->return_value;
    *state->return_value =
        lattice_join(state->arena, previous ? previous : make_bottom_element(), value);
    collect_abstract_return(state);
    state->control_flow = FLOW_RETURN;
}

/** @brief Implements @ref node_vtbl_t::execute. */
static abstract_state_t *execute(node_t *node, abstract_state_t *state, arena_t *arena) {
    const return_t *stmt = (const return_t *)node;
    const lattice_element_t *value =
        stmt->value ? calculate_expression(stmt->value, state, arena) : make_null_element();
    finish_return(state, value);
    return state;
}

/** @brief Implements @ref node_vtbl_t::generate_goat_code. */
static string_value_t generate_goat_code(const node_t *node) {
    const return_t *stmt = (const return_t *)node;
    if (stmt->value) {
        string_builder_t builder;
        string_value_t value_as_string = generate_goat_code_from_expression(stmt->value);
        init_string_builder(&builder, value_as_string.length + 8);
        append_static_string(&builder, U"return ");
        append_string_value(&builder, value_as_string);
        FREE_STRING(value_as_string);
        return append_char(&builder, U';');
    } else {
        return STATIC_STRING(U"return;");
    }
}

/** @brief Implements @ref node_vtbl_t::generate_indented_goat_code. */
static void
generate_indented_goat_code(const node_t *node, source_builder_t *builder, size_t indent) {
    const return_t *stmt = (const return_t *)node;
    if (stmt->value) {
        add_static_source(builder, indent, U"return ");
        generate_indented_goat_code_from_expression(stmt->value, builder, indent);
        append_static_source(builder, U";");
    } else {
        add_static_source(builder, indent, U"return;");
    }
}

/** @brief Implements @ref node_vtbl_t::generate_bytecode. */
static instr_index_t generate_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    const return_t *stmt = (const return_t *)node;
    instr_index_t first;
    if (stmt->value) {
        first = generate_bytecode_from_expression(stmt->value, code, data);
    } else {
        first = add_instruction(code, (instruction_t){.opcode = NIL});
    }
    add_instruction(code, (instruction_t){.opcode = RET});
    return first;
}

/** @brief Implements node_vtbl_t::analyze_reachability. */
static const lattice_element_t *
analyze_reachability(node_t *node, abstract_state_t **state, analysis_collector_t *collector) {
    const lattice_element_t *value =
        get_child_count(node) ? visit_reachable_child(node, state, collector) : make_null_element();
    finish_return(*state, value);
    return make_bottom_element();
}

/** @brief Implements node_vtbl_t::replace_child for the expression slot. */
static bool replace_child(node_t *node, node_t *old_child, node_t *new_child) {
    return_t *owner = (return_t *)node;
    if (!owner->value || (node_t *)owner->value != old_child
        || !is_expression(new_child->vtbl->type))
        return false;
    owner->value = (expression_t *)new_child;
    return true;
}

/** @brief Virtual table for return node. */
static node_vtbl_t return_vtbl = {
    .type = NODE_RETURN,
    .analyze_reachability = analyze_reachability,
    .is_pure = children_are_pure,
    .simplify = no_simplification,
    .collect_direct_effects = collect_child_effects,
    .type_name = U"return",
    .get_data = no_data,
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
    .can_generate_c_code = can_generate_c_code,
    .generate_c_code = no_c_code,
    .generate_indented_c_code = c_emit_return,
    .generate_bytecode_assign = no_bytecode_assignment,
    .generate_bytecode_deferred = no_deferred_bytecode,
};

node_t *create_return_node(arena_t *arena, expression_t *value) {
    return_t *stmt = (return_t *)alloc_zeroed_from_arena(arena, sizeof(return_t));
    stmt->base.base.vtbl = &return_vtbl;
    stmt->value = value;
    return &stmt->base.base;
}
