/** @file c_arithmetic.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Saturating integers and sequenced binary64 expression evaluation.
 */
#include "c_arithmetic.h"

#include "c_lowering.h"
#include "c_strings.h"
#include "graph/node.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

static bool numeric(c_value_type_t type) {
    return type == C_VALUE_INT64 || type == C_VALUE_DOUBLE || type == C_VALUE_NUMERIC;
}

/** @brief Copies prelude statements before evaluating and rounding the operand once. */
string_value_t c_capture_operand(source_builder_t *prelude,
                                 c_generation_context_t *context,
                                 const c_generated_expression_t *operand,
                                 c_value_type_t type) {
    for (size_t i = 0; operand->prelude && i < operand->prelude->count; i++) {
        const line_of_code_t *line = &operand->prelude->lines[i];
        add_source(prelude, line->indent, U"%s", line->text.data);
    }
    string_value_t name = format_string(U"g_t%zu", context->temporary_count++);
    if (context->managed_frame && c_is_owned_string(type)) {
        c_emit_owned_slot(context, prelude, 0, type, name.data);
        string_value_t target = format_string(U"&%s", name.data);
        bool valid = c_emit_string_transfer(prelude,
                                            context,
                                            0,
                                            type,
                                            operand,
                                            target.data,
                                            context->in_loop);
        FREE_STRING(target);
        if (!valid)
            fail_c_generation(context, NULL, C_GENERATION_NOT_PROVEN);
        return name;
    }
    if (c_is_nullable(type)) {
        string_value_t wrapped = c_wrap_nullable(type, operand->type, operand->value.data);
        add_source(prelude, 0, U"%s %s = %s;", c_type_name(type), name.data, wrapped.data);
        FREE_STRING(wrapped);
        return name;
    }
    if (type == C_VALUE_NUMERIC) {
        string_value_t tagged = c_wrap_numeric(operand->type, operand->value.data);
        add_source(prelude, 0, U"native_numeric_t %s = %s;", name.data, tagged.data);
        FREE_STRING(tagged);
        return name;
    }
    if (type == C_VALUE_DOUBLE && operand->type == C_VALUE_NUMERIC) {
        add_source(prelude,
                   0,
                   U"volatile double %s = g_numeric_as_real(%s);",
                   name.data,
                   operand->value.data);
        return name;
    }
    if (type == C_VALUE_STRING) {
        add_source(prelude, 0, U"%s %s = %s;", c_type_name(type), name.data, operand->value.data);
        return name;
    }
    add_source(prelude,
               0,
               U"%s%s %s = (%s)(%s);",
               type == C_VALUE_DOUBLE ? U"volatile " : U"",
               c_type_name(type),
               name.data,
               c_type_name(type),
               operand->value.data);
    return name;
}

c_generated_expression_t
c_binary_arithmetic(const node_t *node, c_generation_context_t *context, gchar_t operation) {
    if (operation != U'+' && operation != U'-' && operation != U'*') {
        fail_c_generation(context, node, C_GENERATION_UNSUPPORTED);
        return (c_generated_expression_t){0};
    }
    c_generated_expression_t left = generate_c_code_from_node(get_node_child(node, 0), context);
    if (!left.success)
        return left;
    c_generated_expression_t right = generate_c_code_from_node(get_node_child(node, 1), context);
    if (!right.success) {
        destroy_c_expression(&left);
        return right;
    }
    if (operation == U'+' && (left.type == C_VALUE_STRING || left.type == C_VALUE_CHAR)
        && (right.type == C_VALUE_STRING || numeric(right.type) || right.type == C_VALUE_BOOL
            || right.type == C_VALUE_CHAR)
        && context->module_definition
        && c_generation_expression_type(context, node) == C_VALUE_STRING) {
        source_builder_t *prelude = create_source_builder();
        string_value_t first = c_capture_operand(prelude, context, &left, left.type);
        string_value_t a = c_string_from_value(prelude, context, left.type, first.data);
        FREE_STRING(first);
        string_value_t captured = c_capture_operand(prelude, context, &right, right.type);
        string_value_t b = c_string_from_value(prelude, context, right.type, captured.data);
        FREE_STRING(captured);
        string_value_t buffer = format_string(U"g_t%zu", context->temporary_count++);
        c_emit_output_slot(context, prelude, 0, C_VALUE_STRING, buffer.data);
        add_source(prelude,
                   0,
                   U"g_status = goat_native_owned_string_concat(g_context, g_string_view(%s), "
                   U"g_string_view(%s), &%s);",
                   a.data,
                   b.data,
                   buffer.data);
        c_emit_string_status_check(prelude, context);
        string_value_t value = format_string(U"%s", buffer.data);
        FREE_STRING(a);
        FREE_STRING(b);
        FREE_STRING(buffer);
        destroy_c_expression(&left);
        destroy_c_expression(&right);
        return (c_generated_expression_t){.success = true,
                                          .type = C_VALUE_STRING,
                                          .owns_string_reference = true,
                                          .value = value,
                                          .prelude = prelude};
    }
    c_value_type_t type =
        left.type == C_VALUE_DOUBLE || right.type == C_VALUE_DOUBLE     ? C_VALUE_DOUBLE
        : left.type == C_VALUE_NUMERIC || right.type == C_VALUE_NUMERIC ? C_VALUE_NUMERIC
                                                                        : C_VALUE_INT64;
    if (!numeric(left.type) || !numeric(right.type)
        || c_generation_expression_type(context, node) != type) {
        destroy_c_expression(&left);
        destroy_c_expression(&right);
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    source_builder_t *prelude = create_source_builder();
    string_value_t a = c_capture_operand(prelude, context, &left, type);
    string_value_t b = c_capture_operand(prelude, context, &right, type);
    string_value_t value = format_string(U"g_t%zu", context->temporary_count++);
    if (type == C_VALUE_INT64) {
        context->helper_flags |= operation == U'+'   ? C_HELPER_I64_ADD
                                 : operation == U'-' ? C_HELPER_I64_SUB
                                                     : C_HELPER_I64_MUL;
        add_source(prelude,
                   0,
                   U"int64_t %s = g_i64_%s(%s, %s);",
                   value.data,
                   operation == U'+'   ? U"add"
                   : operation == U'-' ? U"sub"
                                       : U"mul",
                   a.data,
                   b.data);
    } else if (type == C_VALUE_NUMERIC) {
        add_source(prelude,
                   0,
                   U"native_numeric_t %s = g_numeric_%s(%s, %s);",
                   value.data,
                   operation == U'+'   ? U"add"
                   : operation == U'-' ? U"sub"
                                       : U"mul",
                   a.data,
                   b.data);
    } else
        add_source(prelude,
                   0,
                   U"volatile double %s = %s %c %s;",
                   value.data,
                   a.data,
                   operation,
                   b.data);
    FREE_STRING(a);
    FREE_STRING(b);
    destroy_c_expression(&left);
    destroy_c_expression(&right);
    return (c_generated_expression_t){.success = true,
                                      .type = type,
                                      .value = value,
                                      .prelude = prelude};
}

c_generated_expression_t c_binary_division(const node_t *node, c_generation_context_t *context) {
    /* Raw, status-less C definitions cannot represent a Goat language exception. */
    c_value_type_t type = c_generation_expression_type(context, node);
    if (!context->module_definition || !numeric(type)) {
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    c_generated_expression_t left = generate_c_code_from_node(get_node_child(node, 0), context);
    if (!left.success)
        return left;
    c_generated_expression_t right = generate_c_code_from_node(get_node_child(node, 1), context);
    if (!right.success) {
        destroy_c_expression(&left);
        return right;
    }
    if (!numeric(left.type) || !numeric(right.type)) {
        destroy_c_expression(&left);
        destroy_c_expression(&right);
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    source_builder_t *prelude = create_source_builder();
    /* Capture both operands in Goat order before inspecting either tag or divisor. */
    string_value_t a = c_capture_operand(prelude, context, &left, C_VALUE_NUMERIC);
    string_value_t b = c_capture_operand(prelude, context, &right, C_VALUE_NUMERIC);
    string_value_t result = format_string(U"g_t%zu", context->temporary_count++);
    add_source(prelude, 0, U"native_numeric_t %s = {0};", result.data);
    add_source(prelude, 0, U"g_status = g_numeric_div(%s, %s, &%s);", a.data, b.data, result.data);
    c_emit_status_check(prelude, context, 0);
    /* The result proof can be narrower than the helper's tagged normal-result domain. */
    string_value_t value = type == C_VALUE_INT64 ? format_string(U"%s.value.integer", result.data)
                           : type == C_VALUE_DOUBLE ? format_string(U"%s.value.real", result.data)
                                                    : format_string(U"%s", result.data);
    FREE_STRING(result);
    FREE_STRING(a);
    FREE_STRING(b);
    destroy_c_expression(&left);
    destroy_c_expression(&right);
    return (c_generated_expression_t){.success = true,
                                      .type = type,
                                      .value = value,
                                      .prelude = prelude};
}

c_generated_expression_t
c_unary_arithmetic(const node_t *node, c_generation_context_t *context, bool negative) {
    c_generated_expression_t operand = generate_c_code_from_node(get_node_child(node, 0), context);
    if (!operand.success)
        return operand;
    if (!numeric(operand.type) || c_generation_expression_type(context, node) != operand.type) {
        destroy_c_expression(&operand);
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    if (!negative)
        return operand;
    source_builder_t *prelude = create_source_builder();
    string_value_t argument = c_capture_operand(prelude, context, &operand, operand.type);
    string_value_t value = format_string(U"g_t%zu", context->temporary_count++);
    if (operand.type == C_VALUE_INT64) {
        context->helper_flags |= C_HELPER_I64_NEG;
        add_source(prelude, 0, U"int64_t %s = g_i64_neg(%s);", value.data, argument.data);
    } else if (operand.type == C_VALUE_NUMERIC)
        add_source(prelude,
                   0,
                   U"native_numeric_t %s = g_numeric_neg(%s);",
                   value.data,
                   argument.data);
    else
        add_source(prelude, 0, U"volatile double %s = -%s;", value.data, argument.data);
    c_value_type_t type = operand.type;
    abstract_truth_t truth = operand.literal_truth;
    FREE_STRING(argument);
    destroy_c_expression(&operand);
    return (c_generated_expression_t){.success = true,
                                      .type = type,
                                      .literal_truth = truth,
                                      .value = value,
                                      .prelude = prelude};
}

c_generated_expression_t c_parenthesized(const node_t *node, c_generation_context_t *context) {
    c_generated_expression_t operand = generate_c_code_from_node(get_node_child(node, 0), context);
    if (operand.success && c_generation_expression_type(context, node) != operand.type) {
        destroy_c_expression(&operand);
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
    }
    return operand;
}
