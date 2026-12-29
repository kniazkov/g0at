/** @file c_strings.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native str calls and static wide-string storage.
 */
#include "c_strings.h"

#include "c_arithmetic.h"
#include "c_control.h"
#include "c_lowering.h"
#include "graph/node.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

void c_emit_string_status_check(source_builder_t *prelude, const c_generation_context_t *context) {
    /* Pure string operations report invalid ranges as BAD_REQUEST. Keep the existing
       VM retry for language diagnostics without masking ABI or host failures. */
    add_static_source(
        prelude,
        0,
        U"if (g_status == GOAT_NATIVE_BAD_REQUEST) g_status = GOAT_NATIVE_RESOURCE_LIMIT;");
    c_emit_status_check(prelude, context, 0);
}

string_value_t c_string_from_value(source_builder_t *prelude,
                                   c_generation_context_t *context,
                                   c_value_type_t type,
                                   const gchar_t *value) {
    if (type == C_VALUE_STRING)
        return format_string(U"%s", value);
    const gchar_t *suffix = type == C_VALUE_INT64    ? U"i64"
                            : type == C_VALUE_DOUBLE ? U"f64"
                            : type == C_VALUE_BOOL   ? U"bool"
                            : type == C_VALUE_CHAR   ? U"char"
                                                     : NULL;
    if (!suffix || !context->module_definition)
        return (string_value_t){0};
    string_value_t buffer = format_string(U"g_t%zu", context->temporary_count++);
    c_emit_output_slot(context, prelude, 0, C_VALUE_STRING, buffer.data);
    add_source(prelude,
               0,
               U"g_status = goat_native_owned_str_%s(g_context, %s, &%s);",
               suffix,
               value,
               buffer.data);
    c_emit_string_status_check(prelude, context);
    string_value_t result = format_string(U"%s", buffer.data);
    FREE_STRING(buffer);
    return result;
}

c_generated_expression_t c_string_call(const node_t *node, c_generation_context_t *context) {
    if (get_node_child_count(node) < 2 || !context->module_definition
        || c_generation_expression_type(context, node) != C_VALUE_STRING) {
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    source_builder_t *prelude = create_source_builder();
    string_value_t first = {0};
    c_value_type_t type = C_VALUE_UNKNOWN;
    bool first_owns = false;
    for (size_t i = 1; i < get_node_child_count(node); i++) {
        c_generated_expression_t arg = generate_c_code_from_node(get_node_child(node, i), context);
        if (!arg.success || !c_type_name(arg.type) || c_is_nullable(arg.type)) {
            destroy_c_expression(&arg);
            FREE_STRING(first);
            destroy_source_builder(prelude);
            fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
            return (c_generated_expression_t){0};
        }
        string_value_t captured;
        if (i == 1 && arg.type == C_VALUE_STRING && arg.owns_string_reference) {
            /* str(string) is identity; the captured temporary takes the
               existing reference rather than creating a borrowed alias. */
            c_emit_prelude(arg.prelude, prelude, 0);
            captured = format_string(U"g_t%zu", context->temporary_count++);
            if (context->managed_frame)
                c_emit_owned_slot(context, prelude, 0, C_VALUE_STRING, captured.data);
            else
                add_source(prelude, 0, U"native_string_t %s;", captured.data);
            string_value_t target = format_string(U"&%s", captured.data);
            bool valid = c_emit_string_transfer(prelude,
                                                context,
                                                0,
                                                C_VALUE_STRING,
                                                &arg,
                                                target.data,
                                                context->managed_frame && context->in_loop);
            FREE_STRING(target);
            if (!valid) {
                FREE_STRING(captured);
                destroy_c_expression(&arg);
                destroy_source_builder(prelude);
                fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
                return (c_generated_expression_t){0};
            }
            first_owns = true;
        } else {
            captured = c_capture_operand(prelude, context, &arg, arg.type);
            if (i == 1 && context->managed_frame && arg.type == C_VALUE_STRING)
                first_owns = true;
        }
        if (i == 1) {
            first = captured;
            type = arg.type;
        } else {
            add_source(prelude, 0, U"(void)%s;", captured.data);
            FREE_STRING(captured);
        }
        destroy_c_expression(&arg);
    }
    string_value_t value = c_string_from_value(prelude, context, type, first.data);
    FREE_STRING(first);
    if (!value.data) {
        destroy_source_builder(prelude);
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    return (c_generated_expression_t){.success = true,
                                      .type = C_VALUE_STRING,
                                      .owns_string_reference = first_owns || type != C_VALUE_STRING,
                                      .value = value,
                                      .prelude = prelude};
}

c_generated_expression_t
c_string_literal(const node_t *node, c_generation_context_t *context, string_view_t value) {
    if (c_generation_expression_type(context, node) != C_VALUE_STRING) {
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    source_builder_t *prelude = create_source_builder();
    string_value_t name = format_string(U"g_t%zu", context->temporary_count++);
    string_builder_t units;
    init_string_builder(&units, 64);
    for (size_t i = 0; i < value.length; i++) {
        string_value_t unit = format_string(U"(gchar_t)%u,", (unsigned)(uint32_t)value.data[i]);
        append_string_value(&units, unit);
        FREE_STRING(unit);
    }
    string_value_t contents = append_string(&units, U"0");
    add_source(prelude, 0, U"static const gchar_t %s[] = {%s};", name.data, contents.data);
    string_value_t result =
        format_string(U"((native_string_t){.data = %s, .length = %zu, .owner = NULL})",
                      name.data,
                      value.length);
    FREE_STRING(contents);
    FREE_STRING(name);
    return (c_generated_expression_t){.success = true,
                                      .type = C_VALUE_STRING,
                                      .value = result,
                                      .prelude = prelude};
}
