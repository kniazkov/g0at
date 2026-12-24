/**
 * @file variable.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementation of the variable expression node.
 */

#include "variable.h"

#include "analysis/abstract_state.h"
#include "analysis/binding_identity.h"
#include "analysis/c_body.h"
#include "analysis/function_effects.h"
#include "analysis/lattice.h"
#include "analysis/reachability.h"
#include "analysis/simplification.h"
#include "builtins/registry.h"
#include "codegen/code_builder.h"
#include "codegen/data_builder.h"
#include "codegen/source_builder.h"
#include "common_methods.h"
#include "declarations.h"
#include "lib/memory/allocate.h"
#include "lib/memory/arena.h"
#include "lib/strings/string_ext.h"
#include "statement.h"

#include <assert.h>

/** @brief Implements @ref node_vtbl_t::get_data. */
static node_display_value_t get_data(const node_t *node) {
    const variable_t *expr = (const variable_t *)node;
    node_display_value_kind_t kind = NODE_DISPLAY_VALUE_PLAIN;
    if (expr->declarator && expr->declarator->name.length > 0
        && expr->declarator->name.data[0] == U'*') {
        kind = NODE_DISPLAY_VALUE_PREDEFINED;
    }
    return (node_display_value_t){.text = VIEW_TO_VALUE(expr->name), .kind = kind};
}

/** @brief Implements @ref node_vtbl_t::get_related_count. */
static size_t get_related_count(const node_t *node) {
    const variable_t *expr = (const variable_t *)node;
    return expr->declarator ? 1 : 0;
}

/** @brief Implements @ref node_vtbl_t::get_related. */
static const node_t *get_related(const node_t *node, size_t index) {
    const variable_t *expr = (const variable_t *)node;
    if (index == 0) {
        return &expr->declarator->base;
    }
    return NULL;
}

/** @brief Implements @ref node_vtbl_t::get_relation_type. */
static relation_type_t get_relation_type(const node_t *node, size_t index) {
    const variable_t *expr = (const variable_t *)node;
    if (index == 0 && expr->declarator) {
        return RELATION_DECLARATION;
    }
    return RELATION_NONE;
}

/** @brief Implements @ref node_vtbl_t::calculate. */
static const lattice_element_t *calculate(node_t *node, abstract_state_t *state, arena_t *arena) {
    const variable_t *expr = (const variable_t *)node;
    observe_reference_read(state, node);
    /* The container is always an array, but formal-parameter summaries do not
     * describe its actual arity or element values (including extra arguments). */
    if (is_arguments_name(expr->name))
        return make_array_element();
    if (is_launch_constant_name(expr->name))
        return expr->name.length == 8 ? make_boolean_element() : make_string_element();
    if (expr->dynamic_lookup)
        return make_top_element();
    /* CALLM may bind an array (e.g. items[0]()), not only a user object. */
    if (expr->name.length == 4 && !MEMCMP(expr->name.data, U"this", 4))
        return make_top_element();
    if (expr->declarator == get_builtin_declarator()) {
        const builtin_function_t *builtin = find_builtin_function(expr->name);
        return builtin && !state->builtin_bindings_unknown
                   ? make_builtin_function_element(arena, builtin)
                   : make_top_element();
    }
    if (!expr->declarator)
        return state->builtin_bindings_unknown ? make_top_element() : make_null_element();
    const lattice_element_t *value = get_from_abstract_state(state, expr->declarator);
    if (!value) {
        value = make_null_element();
        set_in_abstract_state_at(state, expr->declarator, value, node);
    }
    return value;
}

/** @brief Implements @ref node_vtbl_t::generate_goat_code. */
static string_value_t generate_goat_code(const node_t *node) {
    const variable_t *expr = (const variable_t *)node;
    return VIEW_TO_VALUE(expr->name);
}

/** @brief Implements @ref node_vtbl_t::generate_indented_goat_code. */
static void
generate_indented_goat_code(const node_t *node, source_builder_t *builder, size_t indent) {
    const variable_t *expr = (const variable_t *)node;
    append_formatted_source(builder, VIEW_TO_VALUE(expr->name));
}

/** @brief Implements @ref node_vtbl_t::generate_bytecode. */
static instr_index_t generate_bytecode(node_t *node, code_builder_t *code, data_builder_t *data) {
    const variable_t *expr = (const variable_t *)node;
    uint32_t index = add_string_to_data_segment_ex(data, expr->name);
    if (!is_arguments_name(expr->name) && expr->declarator
        && expr->declarator->modifier != ACCESS_FILE && !expr->dynamic_lookup)
        return add_instruction(
            code,
            (instruction_t){.opcode = BLOAD,
                            .arg1 = add_declaration_to_data_segment(data, expr->declarator)});
    return add_instruction(code, (instruction_t){.opcode = VLOAD, .arg1 = index});
}

/**
 * @brief Generates bytecode for storing a value into a variable.
 * `node`: A pointer to the variable node (must be of variable type)
 */
static instr_index_t
generate_bytecode_assign(const node_t *node, code_builder_t *code, data_builder_t *data) {
    const variable_t *expr = (const variable_t *)node;
    uint32_t index = add_string_to_data_segment_ex(data, expr->name);
    if (expr->declarator && expr->declarator->modifier != ACCESS_FILE && !expr->dynamic_lookup)
        return add_instruction(
            code,
            (instruction_t){.opcode = BSTORE,
                            .arg1 = add_declaration_to_data_segment(data, expr->declarator)});
    return add_instruction(code, (instruction_t){.opcode = STORE, .arg1 = index});
}

instr_index_t
generate_variable_write_check(const node_t *node, code_builder_t *code, data_builder_t *data) {
    const variable_t *expr = (const variable_t *)node;
    if (expr->declarator && expr->declarator->modifier != ACCESS_FILE && !expr->dynamic_lookup)
        return add_instruction(
            code,
            (instruction_t){.opcode = CHECKBOUND,
                            .arg1 = add_declaration_to_data_segment(data, expr->declarator)});
    return add_instruction(
        code,
        (instruction_t){.opcode = CHECKVAR,
                        .arg1 = add_string_to_data_segment_ex(data, expr->name)});
}

/** @brief Implements node_vtbl_t::analyze_reachability. */
static const lattice_element_t *
analyze_reachability(node_t *node, abstract_state_t **state, analysis_collector_t *collector) {
    const variable_t *var = (const variable_t *)node;
    observe_reference_read(*state, node);
    if (is_arguments_name(var->name) || var->dynamic_lookup)
        return make_top_element();
    if (var->name.length == 4 && !MEMCMP(var->name.data, U"this", 4))
        return make_top_element();
    const declarator_t *decl = var->declarator;
    if (decl == get_builtin_declarator())
        return calculate_node(node, *state, (*state)->arena);
    if (!decl)
        return (*state)->builtin_bindings_unknown ? make_top_element() : make_null_element();
    const lattice_element_t *value = get_from_abstract_state(*state, decl);
    return value ? value : make_top_element();
}

/** @brief Numeric representation must be proven at this particular read. */
static bool can_generate_c_code(const node_t *node,
                                const lattice_element_t *value,
                                const c_expression_context_t *context) {
    const variable_t *variable = (const variable_t *)node;
    /* The typed native ABI cannot yet preserve actual arity or extra arguments. */
    if (is_arguments_name(variable->name) || variable->dynamic_lookup)
        return false;
    if (context && context->graph && value) {
        return c_read_binding(context, ((const variable_t *)node)->declarator, value);
    }
    return is_integer_lattice_element(value) || is_real_lattice_element(value);
}

/** @brief Implements node_vtbl_t::collect_direct_effects. */
static void
collect_direct_effects(const node_t *node, function_summary_t *summary, arena_t *arena) {
    record_function_access(summary, node, FUNCTION_CAPTURE_READ, arena);
}

/** @brief Implements node_vtbl_t::generate_c_code using declaration identity. */
static c_generated_expression_t generate_c_code(const node_t *node,
                                                c_generation_context_t *context) {
    const variable_t *variable = (const variable_t *)node;
    for (const c_generation_binding_t *binding = context->bindings; binding;
         binding = binding->next) {
        if (variable->declarator && binding->declaration == &variable->declarator->base) {
            c_value_type_t current = c_generation_expression_type(context, node);
            if (binding->type != current) {
                /* The frozen physical slot never changes. The per-visit read proof
                   is the only authority for accessing an active union member. */
                if (!c_is_nullable(binding->type) || !c_argument_accepts(binding->type, current))
                    break;
                if (current == C_VALUE_NULL)
                    return (c_generated_expression_t){.success = true, .type = C_VALUE_NULL};
                string_value_t value;
                if (current == C_VALUE_STRING)
                    value = format_string(
                        U"((goat_native_string_view_v2_t){%s.value.data, %s.value.length})",
                        binding->name.data,
                        binding->name.data);
                else if (binding->type == C_VALUE_NULLABLE_NUMERIC && current == C_VALUE_INT64)
                    value = format_string(U"%s.value.value.integer", binding->name.data);
                else if (binding->type == C_VALUE_NULLABLE_NUMERIC && current == C_VALUE_DOUBLE)
                    value = format_string(U"%s.value.value.real", binding->name.data);
                else if (current == c_nullable_payload(binding->type))
                    value = format_string(U"%s.value", binding->name.data);
                else
                    break;
                return (c_generated_expression_t){.success = true, .type = current, .value = value};
            }
            string_builder_t text;
            init_string_builder(&text, binding->name.length);
            return (c_generated_expression_t){
                .success = true,
                .type = binding->type,
                .value = append_substring(&text, binding->name.data, binding->name.length)};
        }
    }
    fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
    return (c_generated_expression_t){0};
}

/** @brief Virtual table for variable expressions. */
static node_vtbl_t variable_vtbl = {
    .type = NODE_VARIABLE,
    .analyze_reachability = analyze_reachability,
    .is_pure = children_are_pure,
    .simplify = simplify_constant_expression,
    .collect_direct_effects = collect_direct_effects,
    .type_name = U"variable",
    .is_assignable_expression = true,
    .get_data = get_data,
    .get_property_count = no_properties,
    .get_property = no_property,
    .get_child_count = no_children,
    .get_child = no_child,
    .get_child_tag = no_tags,
    .insert_child_before = no_child_insertion,
    .replace_child = no_child_replacement,
    .get_related_count = get_related_count,
    .get_related = get_related,
    .get_relation_type = get_relation_type,
    .calculate = calculate,
    .execute = execute_nothing,
    .generate_goat_code = generate_goat_code,
    .generate_indented_goat_code = generate_indented_goat_code,
    .generate_bytecode = generate_bytecode,
    .generate_bytecode_assign = generate_bytecode_assign,
    .can_generate_c_code = can_generate_c_code,
    .generate_c_code = generate_c_code,
    .generate_indented_c_code = no_indented_c_code,
    .generate_bytecode_deferred = no_deferred_bytecode,
};

expression_t *create_variable_node(arena_t *arena, string_view_t name) {
    variable_t *expr = (variable_t *)alloc_zeroed_from_arena(arena, sizeof(variable_t));
    expr->base.base.base.vtbl = &variable_vtbl;
    expr->name = copy_string_to_arena(arena, name.data, name.length);
    return &expr->base.base;
}

declarator_spec_t *create_declarator_from_variable(const node_t *expr) {
    assert(expr->vtbl->type == NODE_VARIABLE);
    const variable_t *var = (variable_t *)expr;
    declarator_spec_t *decl = (declarator_spec_t *)ALLOC(sizeof(declarator_spec_t));
    decl->name = var->name;
    decl->initial = NULL;
    return decl;
}
