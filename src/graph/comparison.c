/** @file comparison.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Comparison nodes, evaluation and code generation.
 */
#include "comparison.h"

#include "analysis/comparison.h"
#include "analysis/reachability.h"
#include "analysis/simplification.h"
#include "codegen/c_control.h"
#include "codegen/code_builder.h"
#include "codegen/source_builder.h"
#include "common_methods.h"
#include "lib/memory/allocate.h"
#include "lib/memory/arena.h"
#include "lib/numbers/integer_math.h"
#include "lib/strings/string_ext.h"
#include "variable.h"

#include <assert.h>

comparison_kind_t node_comparison_kind(node_type_t type) {
    switch (type) {
        case NODE_LESS:
            return COMPARE_LESS;
        case NODE_LESS_OR_EQUAL:
            return COMPARE_LEQ;
        case NODE_GREATER:
            return COMPARE_GREATER;
        case NODE_GREATER_OR_EQUAL:
            return COMPARE_GREQ;
        case NODE_EQUAL:
            return COMPARE_EQUAL;
        case NODE_NOT_EQUAL:
            return COMPARE_NOT_EQUAL;
        default:
            assert(false);
            return COMPARE_EQUAL;
    }
}

static node_t *ungroup(node_t *node) {
    while (node->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        node = get_node_child(node, 0);
    return node;
}

/** Null itself uses built-in comparison; only the non-null receiver can dispatch. */
static bool comparison_may_dispatch(const lattice_element_t *receiver) {
    if (receiver->type == LATTICE_NULLABLE)
        receiver = ((const nullable_element_t *)receiver)->non_null;
    return lattice_may_dispatch_operator(receiver);
}

bool comparison_integer_literal(node_t *literal, int64_t *value) {
    literal = ungroup(literal);
    bool negative = literal->vtbl->type == NODE_UNARY_MINUS;
    if (negative || literal->vtbl->type == NODE_UNARY_PLUS)
        literal = ungroup(get_node_child(literal, 0));
    if (literal->vtbl->type != NODE_INTEGER)
        return false;
    int64_t n = integer_literal_value(literal);
    *value = negative ? subtract_int64_saturating(0, n) : n;
    return true;
}

static void refine_integer(const declarator_t *decl,
                           const lattice_element_t *current,
                           node_t *literal,
                           comparison_kind_t kind,
                           bool reversed,
                           abstract_state_t *yes,
                           abstract_state_t *no) {
    int64_t n;
    if (!is_integer_lattice_element(current) || !comparison_integer_literal(literal, &n))
        return;
    arena_t *arena = yes->arena;
    const lattice_element_t *parts[] = {
        n == INT64_MIN ? make_bottom_element()
                       : make_integer_range_element(arena, INT64_MIN, n - 1),
        make_integer_constant_element(arena, n),
        n == INT64_MAX ? make_bottom_element()
                       : make_integer_range_element(arena, n + 1, INT64_MAX)};
    const comparison_order_t orders[] = {ORDER_LESS, ORDER_EQUAL, ORDER_GREATER};
    const lattice_element_t *paths[] = {make_bottom_element(), make_bottom_element()};
    for (size_t i = 0; i < 3; ++i) {
        bool taken = comparison_matches(orders[reversed ? 2 - i : i], kind);
        paths[taken] = lattice_join(arena, paths[taken], lattice_meet(arena, current, parts[i]));
    }
    refine_abstract_binding(yes, decl, paths[true]);
    refine_abstract_binding(no, decl, paths[false]);
}

static bool lexical_read(const variable_t *variable) {
    return !variable->dynamic_lookup && variable->declarator
           && variable->declarator != get_builtin_declarator() && !is_arguments_name(variable->name)
           && !is_launch_constant_name(variable->name)
           && !(variable->name.length == 4 && !MEMCMP(variable->name.data, U"this", 4));
}

bool comparison_refines_nullable_scalar(node_t *condition, abstract_state_t *state) {
    condition = ungroup(condition);
    if (condition->vtbl->type != NODE_EQUAL && condition->vtbl->type != NODE_NOT_EQUAL)
        return false;
    node_t *left = ungroup(get_node_child(condition, 0));
    node_t *right = ungroup(get_node_child(condition, 1));
    if (left->vtbl->type == NODE_NULL) {
        node_t *swap = left;
        left = right;
        right = swap;
    }
    if (left->vtbl->type != NODE_VARIABLE || right->vtbl->type != NODE_NULL)
        return false;
    const variable_t *variable = (const variable_t *)left;
    if (!lexical_read(variable))
        return false;
    const lattice_element_t *value = get_from_abstract_state(state, variable->declarator);
    return value && c_is_nullable(classify_c_result(value));
}

/** Refine only a direct lexical read compared with a literal. */
void refine_comparison_branches(node_t *condition, abstract_state_t *yes, abstract_state_t *no) {
    condition = ungroup(condition);
    node_type_t type = condition->vtbl->type;
    if (type < NODE_LESS || type > NODE_NOT_EQUAL)
        return;
    node_t *left = ungroup(get_node_child(condition, 0));
    node_t *right = ungroup(get_node_child(condition, 1));
    bool reversed = right->vtbl->type == NODE_VARIABLE;
    node_t *binding = reversed ? right : left;
    node_t *literal = reversed ? left : right;
    if (binding->vtbl->type != NODE_VARIABLE)
        return;
    const variable_t *variable = (const variable_t *)binding;
    if (!lexical_read(variable))
        return;
    const lattice_element_t *current = get_from_abstract_state(yes, variable->declarator);
    if (!current)
        return;
    if (literal->vtbl->type == NODE_NULL && current->type == LATTICE_NULLABLE) {
        if ((type != NODE_EQUAL && type != NODE_NOT_EQUAL)
            || (!reversed && comparison_may_dispatch(current)))
            return;
        const lattice_element_t *payload = ((const nullable_element_t *)current)->non_null;
        bool equal = type == NODE_EQUAL;
        refine_abstract_binding(equal ? yes : no, variable->declarator, make_null_element());
        refine_abstract_binding(equal ? no : yes, variable->declarator, payload);
        return;
    }
    refine_integer(variable->declarator,
                   current,
                   literal,
                   node_comparison_kind(type),
                   reversed,
                   yes,
                   no);
}

static const gchar_t *const symbols[] = {
    [COMPARE_LESS] = U"<",
    [COMPARE_LEQ] = U"<=",
    [COMPARE_GREATER] = U">",
    [COMPARE_GREQ] = U">=",
    [COMPARE_EQUAL] = U"==",
    [COMPARE_NOT_EQUAL] = U"!=",
};
static const opcode_t opcodes[] = {
    [COMPARE_LESS] = LESS,
    [COMPARE_LEQ] = LEQ,
    [COMPARE_GREATER] = GREATER,
    [COMPARE_GREQ] = GREQ,
    [COMPARE_EQUAL] = EQUAL,
    [COMPARE_NOT_EQUAL] = DIFF,
};

/** @brief Numeric operations use the wrap, rounding and comparison rules of the C contract. */
static bool can_generate_c_code(const node_t *node,
                                const lattice_element_t *value,
                                const c_expression_context_t *context) {
    c_value_type_t left = c_expression_type(context, get_node_child(node, 0));
    c_value_type_t right = c_expression_type(context, get_node_child(node, 1));
    if (c_expression_is_null_comparison_operand(get_node_child(node, 0))
        && ((left == C_VALUE_NULL && c_result_supported(right))
            || (right == C_VALUE_NULL && c_result_supported(left))))
        return true;
    if (left == right && (left == C_VALUE_BOOL || left == C_VALUE_CHAR))
        return true;
    if ((node->vtbl->type == NODE_EQUAL || node->vtbl->type == NODE_NOT_EQUAL)
        && (left == C_VALUE_BOOL || left == C_VALUE_CHAR)
        && (right == C_VALUE_BOOL || right == C_VALUE_CHAR || right == C_VALUE_INT64
            || right == C_VALUE_DOUBLE || right == C_VALUE_STRING))
        return true;
    if ((node->vtbl->type == NODE_EQUAL || node->vtbl->type == NODE_NOT_EQUAL)
        && (right == C_VALUE_BOOL || right == C_VALUE_CHAR)
        && (left == C_VALUE_INT64 || left == C_VALUE_DOUBLE || left == C_VALUE_STRING))
        return true;
    return c_numeric_operands(node, context);
}

/** @brief Implements node_vtbl_t::calculate. */
static const lattice_element_t *calculate(node_t *node, abstract_state_t *state, arena_t *arena) {
    binary_operation_t *expr = (binary_operation_t *)node;
    const lattice_element_t *left = calculate_expression(expr->left_operand, state, arena);
    const lattice_element_t *right = calculate_expression(expr->right_operand, state, arena);
    if (state->control_flow == FLOW_NORMAL && comparison_may_dispatch(left))
        forget_abstract_values(state);
    return lattice_compare(left, right, node_comparison_kind(node->vtbl->type));
}

/** @brief Implements node_vtbl_t::generate_goat_code. */
static string_value_t generate_goat_code(const node_t *node) {
    const binary_operation_t *expr = (const binary_operation_t *)node;
    string_value_t left = generate_goat_code_from_expression(expr->left_operand);
    string_value_t right = generate_goat_code_from_expression(expr->right_operand);
    string_value_t result = format_string(U"%s %s %s",
                                          left.data,
                                          symbols[node_comparison_kind(node->vtbl->type)],
                                          right.data);
    FREE_STRING(left);
    FREE_STRING(right);
    return result;
}

/** @brief Implements node_vtbl_t::generate_indented_goat_code. */
static void
generate_indented_goat_code(const node_t *node, source_builder_t *builder, size_t indent) {
    append_formatted_source(builder, generate_goat_code(node));
}

/** @brief Implements node_vtbl_t::analyze_reachability. */
static const lattice_element_t *
analyze_reachability(node_t *node, abstract_state_t **state, analysis_collector_t *collector) {
    const lattice_element_t *left = visit_reachable_node(get_node_child(node, 0), state, collector);
    const lattice_element_t *right =
        visit_reachable_node(get_node_child(node, 1), state, collector);
    if ((*state)->control_flow == FLOW_NORMAL && comparison_may_dispatch(left))
        forget_abstract_values(*state);
    const lattice_element_t *result =
        lattice_compare(left, right, node_comparison_kind(node->vtbl->type));
    if (result->type == LATTICE_BOTTOM)
        (*state)->control_flow = FLOW_UNREACHABLE;
    return result;
}

/** @brief Implements node_vtbl_t::generate_bytecode. */
static instr_index_t generate_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    binary_operation_t *expr = (binary_operation_t *)node;
    instr_index_t first = generate_bytecode_from_expression(expr->left_operand, code, data);
    generate_bytecode_from_expression(expr->right_operand, code, data);
    add_instruction(code,
                    (instruction_t){.opcode = opcodes[node_comparison_kind(node->vtbl->type)]});
    return first;
}

static node_vtbl_t vtables[] = {
    [COMPARE_LESS] =
        {
            .type = NODE_LESS,
            .analyze_reachability = analyze_reachability,
            .is_pure = children_are_pure,
            .simplify = simplify_constant_expression,
            .collect_direct_effects = collect_child_effects,
            .type_name = U"less",
            .get_data = no_data,
            .get_property_count = no_properties,
            .get_property = no_property,
            .get_child_count = binop_get_child_count,
            .get_child = binop_get_child,
            .get_child_tag = binop_get_tag,
            .insert_child_before = no_child_insertion,
            .replace_child = binop_replace_child,
            .get_related_count = no_related_nodes,
            .get_related = no_related_node,
            .get_relation_type = no_relation_type,
            .calculate = calculate,
            .execute = execute_nothing,
            .generate_goat_code = generate_goat_code,
            .generate_indented_goat_code = generate_indented_goat_code,
            .generate_bytecode = generate_bytecode,
            .can_generate_c_code = can_generate_c_code,
            .generate_c_code = c_comparison,
            .generate_indented_c_code = no_indented_c_code,
            .generate_bytecode_assign = no_bytecode_assignment,
            .generate_bytecode_deferred = no_deferred_bytecode,
        },
    [COMPARE_LEQ] =
        {
            .type = NODE_LESS_OR_EQUAL,
            .analyze_reachability = analyze_reachability,
            .is_pure = children_are_pure,
            .simplify = simplify_constant_expression,
            .collect_direct_effects = collect_child_effects,
            .type_name = U"less or equal",
            .get_data = no_data,
            .get_property_count = no_properties,
            .get_property = no_property,
            .get_child_count = binop_get_child_count,
            .get_child = binop_get_child,
            .get_child_tag = binop_get_tag,
            .insert_child_before = no_child_insertion,
            .replace_child = binop_replace_child,
            .get_related_count = no_related_nodes,
            .get_related = no_related_node,
            .get_relation_type = no_relation_type,
            .calculate = calculate,
            .execute = execute_nothing,
            .generate_goat_code = generate_goat_code,
            .generate_indented_goat_code = generate_indented_goat_code,
            .generate_bytecode = generate_bytecode,
            .can_generate_c_code = can_generate_c_code,
            .generate_c_code = c_comparison,
            .generate_indented_c_code = no_indented_c_code,
            .generate_bytecode_assign = no_bytecode_assignment,
            .generate_bytecode_deferred = no_deferred_bytecode,
        },
    [COMPARE_GREATER] =
        {
            .type = NODE_GREATER,
            .analyze_reachability = analyze_reachability,
            .is_pure = children_are_pure,
            .simplify = simplify_constant_expression,
            .collect_direct_effects = collect_child_effects,
            .type_name = U"greater",
            .get_data = no_data,
            .get_property_count = no_properties,
            .get_property = no_property,
            .get_child_count = binop_get_child_count,
            .get_child = binop_get_child,
            .get_child_tag = binop_get_tag,
            .insert_child_before = no_child_insertion,
            .replace_child = binop_replace_child,
            .get_related_count = no_related_nodes,
            .get_related = no_related_node,
            .get_relation_type = no_relation_type,
            .calculate = calculate,
            .execute = execute_nothing,
            .generate_goat_code = generate_goat_code,
            .generate_indented_goat_code = generate_indented_goat_code,
            .generate_bytecode = generate_bytecode,
            .can_generate_c_code = can_generate_c_code,
            .generate_c_code = c_comparison,
            .generate_indented_c_code = no_indented_c_code,
            .generate_bytecode_assign = no_bytecode_assignment,
            .generate_bytecode_deferred = no_deferred_bytecode,
        },
    [COMPARE_GREQ] =
        {
            .type = NODE_GREATER_OR_EQUAL,
            .analyze_reachability = analyze_reachability,
            .is_pure = children_are_pure,
            .simplify = simplify_constant_expression,
            .collect_direct_effects = collect_child_effects,
            .type_name = U"greater or equal",
            .get_data = no_data,
            .get_property_count = no_properties,
            .get_property = no_property,
            .get_child_count = binop_get_child_count,
            .get_child = binop_get_child,
            .get_child_tag = binop_get_tag,
            .insert_child_before = no_child_insertion,
            .replace_child = binop_replace_child,
            .get_related_count = no_related_nodes,
            .get_related = no_related_node,
            .get_relation_type = no_relation_type,
            .calculate = calculate,
            .execute = execute_nothing,
            .generate_goat_code = generate_goat_code,
            .generate_indented_goat_code = generate_indented_goat_code,
            .generate_bytecode = generate_bytecode,
            .can_generate_c_code = can_generate_c_code,
            .generate_c_code = c_comparison,
            .generate_indented_c_code = no_indented_c_code,
            .generate_bytecode_assign = no_bytecode_assignment,
            .generate_bytecode_deferred = no_deferred_bytecode,
        },
    [COMPARE_EQUAL] =
        {
            .type = NODE_EQUAL,
            .analyze_reachability = analyze_reachability,
            .is_pure = children_are_pure,
            .simplify = simplify_constant_expression,
            .collect_direct_effects = collect_child_effects,
            .type_name = U"equal",
            .get_data = no_data,
            .get_property_count = no_properties,
            .get_property = no_property,
            .get_child_count = binop_get_child_count,
            .get_child = binop_get_child,
            .get_child_tag = binop_get_tag,
            .insert_child_before = no_child_insertion,
            .replace_child = binop_replace_child,
            .get_related_count = no_related_nodes,
            .get_related = no_related_node,
            .get_relation_type = no_relation_type,
            .calculate = calculate,
            .execute = execute_nothing,
            .generate_goat_code = generate_goat_code,
            .generate_indented_goat_code = generate_indented_goat_code,
            .generate_bytecode = generate_bytecode,
            .can_generate_c_code = can_generate_c_code,
            .generate_c_code = c_comparison,
            .generate_indented_c_code = no_indented_c_code,
            .generate_bytecode_assign = no_bytecode_assignment,
            .generate_bytecode_deferred = no_deferred_bytecode,
        },
    [COMPARE_NOT_EQUAL] =
        {
            .type = NODE_NOT_EQUAL,
            .analyze_reachability = analyze_reachability,
            .is_pure = children_are_pure,
            .simplify = simplify_constant_expression,
            .collect_direct_effects = collect_child_effects,
            .type_name = U"not equal",
            .get_data = no_data,
            .get_property_count = no_properties,
            .get_property = no_property,
            .get_child_count = binop_get_child_count,
            .get_child = binop_get_child,
            .get_child_tag = binop_get_tag,
            .insert_child_before = no_child_insertion,
            .replace_child = binop_replace_child,
            .get_related_count = no_related_nodes,
            .get_related = no_related_node,
            .get_relation_type = no_relation_type,
            .calculate = calculate,
            .execute = execute_nothing,
            .generate_goat_code = generate_goat_code,
            .generate_indented_goat_code = generate_indented_goat_code,
            .generate_bytecode = generate_bytecode,
            .can_generate_c_code = can_generate_c_code,
            .generate_c_code = c_comparison,
            .generate_indented_c_code = no_indented_c_code,
            .generate_bytecode_assign = no_bytecode_assignment,
            .generate_bytecode_deferred = no_deferred_bytecode,
        },
};

expression_t *create_comparison_node(arena_t *arena,
                                     comparison_kind_t kind,
                                     expression_t *left,
                                     expression_t *right) {
    binary_operation_t *expr = alloc_zeroed_from_arena(arena, sizeof(*expr));
    expr->base.base.vtbl = &vtables[kind];
    expr->left_operand = left;
    expr->right_operand = right;
    return &expr->base;
}

expression_t *create_less_or_equal_node(arena_t *arena, expression_t *left, expression_t *right) {
    return create_comparison_node(arena, COMPARE_LEQ, left, right);
}

expression_t *
create_greater_or_equal_node(arena_t *arena, expression_t *left, expression_t *right) {
    return create_comparison_node(arena, COMPARE_GREQ, left, right);
}

expression_t *create_equal_node(arena_t *arena, expression_t *left, expression_t *right) {
    return create_comparison_node(arena, COMPARE_EQUAL, left, right);
}

expression_t *create_not_equal_node(arena_t *arena, expression_t *left, expression_t *right) {
    return create_comparison_node(arena, COMPARE_NOT_EQUAL, left, right);
}
