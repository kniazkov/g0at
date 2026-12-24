/**
 * @file simple_assignment.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementation of the simple assignment expression node.
 */

#include "analysis/abstract_state.h"
#include "analysis/binding_identity.h"
#include "analysis/c_body.h"
#include "analysis/function_effects.h"
#include "analysis/lattice.h"
#include "analysis/reachability.h"
#include "assignment.h"
#include "codegen/c_locals.h"
#include "codegen/code_builder.h"
#include "codegen/data_builder.h"
#include "codegen/source_builder.h"
#include "common_methods.h"
#include "declarations.h"
#include "index_access.h"
#include "lib/memory/allocate.h"
#include "lib/memory/arena.h"
#include "lib/strings/string_ext.h"
#include "member_access.h"
#include "statement.h"
#include "variable.h"

#include <assert.h>

/** @brief Implements node_vtbl_t::can_generate_c_code for a complete numeric body. */
static bool can_generate_c_code(const node_t *node,
                                const lattice_element_t *value,
                                const c_expression_context_t *context) {
    const node_t *left = get_node_child(node, 0);
    if (!context || !context->graph || left->vtbl->type != NODE_VARIABLE)
        return false;
    const declarator_t *decl = ((const variable_t *)left)->declarator;
    return decl && decl->base.vtbl->type != NODE_CONSTANT_DECLARATOR
           && c_local_binding(context, decl, c_expression_type(context, get_node_child(node, 1)));
}

/** @brief A simple assignment operation expression node. */

typedef struct {
    /** @brief Base binary operation structure from which addition_t inherits. */
    assignment_t base;
} simple_assignment_t;

/** The VM retains the receiver before evaluating the RHS. The cell must still
 * be proven after RHS effects, including reassignment or escape of the receiver. */
static void store_property(abstract_state_t *state,
                           const node_t *assignment,
                           const declarator_t *retained,
                           const lattice_element_t *value,
                           bool ownership_known) {
    const node_t *target = get_node_child(assignment, 0);
    if (retained && retained->base.vtbl->type == NODE_VARIABLE_DECLARATOR
        && tracked_own_field(target, state) == retained) {
        state->ownership_explicit_write = ownership_known;
        set_in_abstract_state_at(state, retained, value, assignment);
        state->ownership_explicit_write = false;
    } else if (ownership_known)
        forget_abstract_values_after_ownership_slot(state);
    else
        forget_abstract_values(state);
}

/** @brief Implements @ref node_vtbl_t::calculate. */
static const lattice_element_t *calculate(node_t *node, abstract_state_t *state, arena_t *arena) {
    const assignment_t *expr = (const assignment_t *)node;
    node_t *target = &expr->left_operand->base.base;
    const native_ownership_receiver_t *receiver = NULL;
    const lattice_element_t *key = NULL;
    if (target->vtbl->type != NODE_VARIABLE) {
        for (size_t i = 0; i < get_node_child_count(target); i++) {
            key = calculate_expression((expression_t *)get_node_child(target, i), state, arena);
            if (state->control_flow != FLOW_NORMAL) {
                native_ownership_read_slot(state, receiver, (native_ownership_slot_t){0});
                return make_bottom_element();
            }
            if (i == 0)
                receiver = native_ownership_begin_access(state, target);
        }
    }
    const native_ownership_slot_t slot = native_ownership_access_slot(state, receiver, key, true);
    const declarator_t *retained = tracked_own_field(target, state);
    const lattice_element_t *value = calculate_expression(expr->right_operand, state, arena);
    if (state->control_flow == FLOW_NORMAL
        && expr->left_operand->base.base.vtbl->type == NODE_VARIABLE) {
        variable_t *var = (variable_t *)(expr->left_operand);
        if (var->declarator && var->declarator != get_builtin_declarator()
            && var->declarator->base.vtbl->type == NODE_CONSTANT_DECLARATOR) {
            state->control_flow = FLOW_UNREACHABLE;
            return make_bottom_element();
        }
        if (var->declarator)
            write_expression_binding(state,
                                     var->declarator,
                                     value,
                                     var->dynamic_lookup ? NULL : &expr->right_operand->base,
                                     node);
    }
    if (target->vtbl->type != NODE_VARIABLE) {
        bool known = native_ownership_write_slot(state,
                                                 receiver,
                                                 slot,
                                                 node,
                                                 &expr->right_operand->base,
                                                 value);
        if (state->control_flow == FLOW_NORMAL)
            store_property(state, node, retained, value, known);
    }
    return value;
}

/** @brief Implements @ref node_vtbl_t::generate_goat_code. */
static string_value_t generate_goat_code(const node_t *node) {
    const simple_assignment_t *expr = (const simple_assignment_t *)node;
    string_value_t left = generate_goat_code_from_node(&expr->base.left_operand->base.base);
    string_value_t right = generate_goat_code_from_expression(expr->base.right_operand);
    string_value_t result = format_string(U"%s = %s", left.data, right.data);
    FREE_STRING(left);
    FREE_STRING(right);
    return result;
}

/** @brief Implements @ref node_vtbl_t::generate_indented_goat_code. */
static void
generate_indented_goat_code(const node_t *node, source_builder_t *builder, size_t indent) {
    const simple_assignment_t *expr = (const simple_assignment_t *)node;
    generate_indented_goat_code_from_node(&expr->base.left_operand->base.base, builder, indent);
    append_static_source(builder, U" = ");
    generate_indented_goat_code_from_expression(expr->base.right_operand, builder, indent);
}

/** @brief Generates bytecode for simple assignment operation. */
static instr_index_t generate_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    const simple_assignment_t *expr = (const simple_assignment_t *)node;
    node_t *target = &expr->base.left_operand->base.base;
    instr_index_t first;
    uint32_t retained = 0, property = 0;
    if (target->vtbl->type == NODE_MEMBER_ACCESS) {
        const member_access_t *member = (const member_access_t *)target;
        first = generate_bytecode_from_expression(member->object, code, data);
        retained = 1;
        property = add_string_to_data_segment_ex(data, member->name);
        add_instruction(code, (instruction_t){.opcode = CHECKPROP, .arg1 = property});
    } else if (target->vtbl->type == NODE_INDEX_ACCESS) {
        const index_access_t *index = (const index_access_t *)target;
        first = generate_bytecode_from_expression(index->object, code, data);
        for (size_t i = 0; i < index->count; i++)
            generate_bytecode_from_expression(index->indices[i], code, data);
        retained = (uint32_t)index->count + 1;
        add_instruction(code, (instruction_t){.opcode = CHECKINDEX, .arg1 = index->count});
    } else {
        assert(target->vtbl->type == NODE_VARIABLE);
        first = generate_variable_write_check(target, code, data);
    }
    generate_bytecode_from_expression(expr->base.right_operand, code, data);
    if (retained) {
        add_instruction(code, (instruction_t){.opcode = ROTATE, .arg1 = retained});
        add_instruction(code,
                        target->vtbl->type == NODE_MEMBER_ACCESS
                            ? (instruction_t){.opcode = SETPROP, .arg1 = property}
                            : (instruction_t){.opcode = SETINDEX, .arg1 = retained - 1});
    } else {
        generate_bytecode_assign_from_node(target, code, data);
    }
    return first;
}

/** @brief Implements node_vtbl_t::analyze_reachability. */
static const lattice_element_t *
analyze_reachability(node_t *node, abstract_state_t **state, analysis_collector_t *collector) {
    node_t *target = get_node_child(node, 0);
    if (target->vtbl->type != NODE_VARIABLE)
        visit_reachable_children(target, state, collector);
    const declarator_t *retained = tracked_own_field(target, *state);
    const lattice_element_t *value =
        visit_reachable_node(get_node_child(node, 1), state, collector);
    if ((*state)->control_flow == FLOW_NORMAL) {
        if (target->vtbl->type == NODE_VARIABLE) {
            const declarator_t *decl = ((variable_t *)target)->declarator;
            if (decl)
                write_expression_binding(
                    *state,
                    decl,
                    value,
                    ((variable_t *)target)->dynamic_lookup ? NULL : get_node_child(node, 1),
                    &decl->base);
        } else {
            store_property(*state, node, retained, value, false);
        }
    }
    return value;
}

/** @brief Implements node_vtbl_t::collect_direct_effects. */
static void
collect_direct_effects(const node_t *node, function_summary_t *summary, arena_t *arena) {
    node_t *target = get_node_child(node, 0);
    if (target->vtbl->type != NODE_VARIABLE)
        collect_node_direct_effects(target, summary, arena);
    collect_node_direct_effects(get_node_child(node, 1), summary, arena);
    record_function_access(summary, target, FUNCTION_CAPTURE_WRITE, arena);
}

/** @brief Implements node_vtbl_t::replace_child for the expression slot. */
static bool replace_child(node_t *node, node_t *old_child, node_t *new_child) {
    assignment_t *owner = (assignment_t *)node;
    if (!owner->right_operand || (node_t *)owner->right_operand != old_child
        || !is_expression(new_child->vtbl->type))
        return false;
    owner->right_operand = (expression_t *)new_child;
    return true;
}

/** @brief Virtual table for simple assignment operations. */
static node_vtbl_t simple_assignment_vtbl = {
    .type = NODE_SIMPLE_ASSIGNMENT,
    .analyze_reachability = analyze_reachability,
    .is_pure = not_pure,
    .simplify = no_simplification,
    .collect_direct_effects = collect_direct_effects,
    .type_name = U"assignment",
    .get_data = no_data,
    .get_property_count = no_properties,
    .get_property = no_property,
    .get_child_count = assignment_get_child_count,
    .get_child = assignment_get_child,
    .get_child_tag = assignment_get_tag,
    .insert_child_before = no_child_insertion,
    .replace_child = replace_child,
    .get_related_count = no_related_nodes,
    .get_related = no_related_node,
    .get_relation_type = no_relation_type,
    .calculate = calculate,
    .execute = execute_nothing,
    .generate_goat_code = generate_goat_code,
    .generate_indented_goat_code = generate_indented_goat_code,
    .generate_bytecode = generate_bytecode,
    .can_generate_c_code = can_generate_c_code,
    .generate_c_code = c_assignment,
    .generate_indented_c_code = no_indented_c_code,
    .generate_bytecode_assign = no_bytecode_assignment,
    .generate_bytecode_deferred = no_deferred_bytecode,
};

expression_t *create_simple_assignment_node(arena_t *arena,
                                            assignable_expression_t *left_operand,
                                            expression_t *right_operand) {
    simple_assignment_t *expr =
        (simple_assignment_t *)alloc_zeroed_from_arena(arena, sizeof(simple_assignment_t));
    expr->base.base.base.vtbl = &simple_assignment_vtbl;
    expr->base.left_operand = left_operand;
    expr->base.right_operand = right_operand;
    return &expr->base.base;
}

declarator_spec_t *create_declarator_from_simple_assignment(const node_t *expr) {
    assert(expr->vtbl->type == NODE_SIMPLE_ASSIGNMENT);
    const simple_assignment_t *assign = (simple_assignment_t *)expr;
    if (assign->base.left_operand->base.base.vtbl->type != NODE_VARIABLE) {
        return NULL;
    }
    declarator_spec_t *decl =
        create_declarator_from_variable(&assign->base.left_operand->base.base);
    decl->initial = assign->base.right_operand;
    return decl;
}
