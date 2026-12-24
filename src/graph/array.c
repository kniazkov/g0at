/** @file array.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Array literals with ordered element evaluation.
 */
#include "array.h"

#include "analysis/abstract_state.h"
#include "analysis/function_summary.h"
#include "analysis/reachability.h"
#include "codegen/code_builder.h"
#include "codegen/source_builder.h"
#include "common_methods.h"
#include "lib/memory/allocate.h"
#include "lib/memory/arena.h"
#include "lib/strings/string_ext.h"

/** @brief Counts array elements. */
static size_t get_child_count(const node_t *node) {
    return ((const array_literal_t *)node)->count;
}

/** @brief Returns an element expression. */
static node_t *get_child(const node_t *node, size_t index) {
    const array_literal_t *expr = (const array_literal_t *)node;
    return index < expr->count ? (node_t *)expr->elements[index] : NULL;
}

/** @brief Replaces an element expression. */
static bool replace_child(node_t *node, node_t *old, node_t *replacement) {
    array_literal_t *expr = (array_literal_t *)node;
    if (!is_expression(replacement->vtbl->type))
        return false;
    for (size_t i = 0; i < expr->count; i++) {
        if ((node_t *)expr->elements[i] == old) {
            expr->elements[i] = (expression_t *)replacement;
            return true;
        }
    }
    return false;
}

/** @brief Generates parseable source. */
static string_value_t generate_goat_code(const node_t *node) {
    const array_literal_t *expr = (const array_literal_t *)node;
    string_builder_t builder = {0};
    append_char(&builder, U'[');
    for (size_t i = 0; i < expr->count; i++) {
        if (i)
            append_static_string(&builder, U", ");
        string_value_t index = generate_goat_code_from_expression(expr->elements[i]);
        append_string_value(&builder, index);
        FREE_STRING(index);
    }
    return append_char(&builder, U']');
}

/** @brief Emits formatted source. */
static void
generate_indented_goat_code(const node_t *node, source_builder_t *builder, size_t indent) {
    append_formatted_source(builder, generate_goat_code(node));
}

/** @brief Evaluates elements from left to right and constructs a fresh array. */
static instr_index_t generate_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    const array_literal_t *expr = (const array_literal_t *)node;
    instr_index_t first = 0;
    for (size_t i = 0; i < expr->count; i++) {
        instr_index_t current = generate_bytecode_from_expression(expr->elements[i], code, data);
        if (!i)
            first = current;
    }
    instr_index_t instruction =
        add_instruction(code, (instruction_t){.opcode = ARRAY, .arg1 = expr->count});
    return expr->count ? first : instruction;
}

/** @brief Keep only element domains representable by TYPED_ARRAY's single type tag. */
static const lattice_element_t *element_domain(const lattice_element_t *value) {
    switch (value->type) {
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_BYTE_ARRAY:
            return value;
        default:
            return lattice_widen_nullable(function_summary_type(value));
    }
}

static const lattice_element_t *
literal_result(const node_t *node, abstract_state_t *state, const lattice_element_t *elements) {
    if (state->control_flow != FLOW_NORMAL)
        return make_bottom_element();
    if (node->vtbl->type == NODE_PROTOTYPE_LIST) {
        forget_abstract_values(state);
        return make_top_element();
    }
    return make_typed_array_element(state->arena, elements->type);
}

/** @brief Evaluate each element once, joining its type after its effects. */
const lattice_element_t *calculate_array_literal(node_t *node,
                                                 abstract_state_t *state,
                                                 arena_t *arena,
                                                 const lattice_element_t **items) {
    const array_literal_t *expr = (const array_literal_t *)node;
    const lattice_element_t *elements = make_bottom_element();
    if (node->vtbl->type == NODE_ARRAY)
        native_ownership_begin_container(state, node);
    for (size_t i = 0; i < expr->count && state->control_flow == FLOW_NORMAL; i++) {
        const lattice_element_t *value = calculate_expression(expr->elements[i], state, arena);
        if (items)
            items[i] = value;
        if (node->vtbl->type == NODE_ARRAY)
            native_ownership_capture_element(state, node, i, &expr->elements[i]->base, value);
        elements = lattice_join_coarse(arena, elements, element_domain(value));
    }
    const lattice_element_t *result = literal_result(node, state, elements);
    if (node->vtbl->type == NODE_ARRAY)
        native_ownership_finish_container(state, node, result);
    if (node->vtbl->type == NODE_ARRAY && state->control_flow == FLOW_NORMAL)
        add_analysis_event(state->collector, ANALYSIS_LITERAL_VALUE, node, NULL, result);
    return result;
}

static const lattice_element_t *calculate(node_t *node, abstract_state_t *state, arena_t *arena) {
    return calculate_array_literal(node, state, arena, NULL);
}

/** @brief Visit even dead children so reachability marks the skipped suffix. */
static const lattice_element_t *
analyze_reachability(node_t *node, abstract_state_t **state, analysis_collector_t *collector) {
    const array_literal_t *expr = (const array_literal_t *)node;
    const lattice_element_t *elements = make_bottom_element();
    for (size_t i = 0; i < expr->count; i++) {
        const lattice_element_t *value =
            visit_reachable_node(&expr->elements[i]->base, state, collector);
        elements = lattice_join_coarse((*state)->arena, elements, element_domain(value));
    }
    return literal_result(node, *state, elements);
}

/** @brief Virtual table for array literals. */
static node_vtbl_t vtbl = {.type = NODE_ARRAY,
                           .type_name = U"array",
                           .is_assignable_expression = false,
                           .analyze_reachability = analyze_reachability,
                           .is_pure = not_pure,
                           .simplify = no_simplification,
                           .collect_direct_effects = unknown_direct_effects,
                           .get_data = no_data,
                           .get_property_count = no_properties,
                           .get_property = no_property,
                           .get_child_count = get_child_count,
                           .get_child = get_child,
                           .get_child_tag = no_tags,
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
                           .generate_bytecode_assign = no_bytecode_assignment,
                           .can_generate_c_code = cannot_generate_c_code,
                           .generate_c_code = no_c_code,
                           .generate_indented_c_code = no_indented_c_code,
                           .generate_bytecode_deferred = no_deferred_bytecode};

node_t *create_array_node(arena_t *arena) {
    array_literal_t *expr = alloc_zeroed_from_arena(arena, sizeof(*expr));
    expr->base.base.vtbl = &vtbl;
    return &expr->base.base;
}

/** @brief A prototype list leaves its operands on the stack, without constructing an array. */
static instr_index_t
generate_prototype_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    const array_literal_t *list = (const array_literal_t *)node;
    instr_index_t first = get_next_instruction_index(code);
    for (size_t i = 0; i < list->count; i++)
        generate_bytecode_from_expression(list->elements[i], code, data);
    return first;
}

node_t *create_prototype_list_node(arena_t *arena) {
    static node_vtbl_t prototype_vtbl;
    prototype_vtbl = vtbl;
    prototype_vtbl.type = NODE_PROTOTYPE_LIST;
    prototype_vtbl.type_name = U"prototype list";
    prototype_vtbl.generate_bytecode = generate_prototype_bytecode;
    node_t *node = create_array_node(arena);
    node->vtbl = &prototype_vtbl;
    return node;
}

void set_array_elements(node_t *node, arena_t *arena, expression_t **elements, size_t count) {
    array_literal_t *expr = (array_literal_t *)node;
    expr->count = count;
    if (count) {
        expr->elements = alloc_from_arena(arena, count * sizeof(*elements));
        memcpy(expr->elements, elements, count * sizeof(*elements));
    }
}
