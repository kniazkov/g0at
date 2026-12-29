/** @file c_conditional.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Conditional native results preserve lazy branch evaluation.
 */
#include "c_control.h"
#include "c_lowering.h"
#include "graph/node.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

c_generated_expression_t c_conditional(const node_t *node, c_generation_context_t *context) {
    abstract_truth_t truth = c_generation_condition_truth(context, get_node_child(node, 0));
    /* This proof only accepts total, discardable conditions. */
    if (truth == ABSTRACT_TRUE || truth == ABSTRACT_FALSE)
        return generate_c_code_from_node(get_node_child(node, truth == ABSTRACT_TRUE ? 1 : 2),
                                         context);
    c_generated_expression_t parts[3] = {0};
    c_value_type_t type = c_generation_expression_type(context, node);
    if (!c_type_name(type)) {
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    for (size_t i = 0; i < 3; i++) {
        parts[i] = generate_c_code_from_node(get_node_child(node, i), context);
        if (!parts[i].success) {
            for (size_t j = 0; j <= i; j++)
                destroy_c_expression(&parts[j]);
            return (c_generated_expression_t){0};
        }
    }
    source_builder_t *prelude = create_source_builder();
    if (type == C_VALUE_NUMERIC) {
        for (size_t i = 1; i < 3; i++) {
            string_value_t tagged = c_wrap_numeric(parts[i].type, parts[i].value.data);
            if (!tagged.data) {
                for (size_t j = 0; j < 3; j++)
                    destroy_c_expression(&parts[j]);
                destroy_source_builder(prelude);
                fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
                return (c_generated_expression_t){0};
            }
            FREE_STRING(parts[i].value);
            parts[i].value = tagged;
        }
    }
    c_emit_prelude(parts[0].prelude, prelude, 0);
    string_value_t value = format_string(U"g_t%zu", context->temporary_count++);
    if (context->managed_frame && c_is_owned_string(type))
        c_emit_owned_slot(context, prelude, 0, type, value.data);
    else
        add_source(prelude, 0, U"%s %s;", c_type_name(type), value.data);
    add_source(prelude,
               0,
               parts[0].type == C_VALUE_STRING    ? U"if ((%s).length != 0) {"
               : parts[0].type == C_VALUE_NUMERIC ? U"if (g_numeric_truth(%s)) {"
                                                  : U"if ((%s) != 0) {",
               parts[0].value.data);
    bool owning =
        context->module_definition && (type == C_VALUE_STRING || type == C_VALUE_NULLABLE_STRING);
    bool valid = true;
    string_value_t target = owning ? format_string(U"&%s", value.data) : (string_value_t){0};
    for (size_t i = 1; i < 3; ++i) {
        if (i == 2)
            add_static_source(prelude, 0, U"} else {");
        c_emit_prelude(parts[i].prelude, prelude, 1);
        if (owning) {
            /* This migration keeps the previously representable conditional shapes. */
            valid &= parts[i].type == type
                     && c_emit_string_transfer(prelude,
                                               context,
                                               1,
                                               type,
                                               &parts[i],
                                               target.data,
                                               context->managed_frame && context->in_loop);
        } else
            add_source(prelude, 1, U"%s = %s;", value.data, parts[i].value.data);
    }
    FREE_STRING(target);
    add_static_source(prelude, 0, U"}");
    for (size_t i = 0; i < 3; i++)
        destroy_c_expression(&parts[i]);
    if (!valid) {
        FREE_STRING(value);
        destroy_source_builder(prelude);
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    return (c_generated_expression_t){.success = true,
                                      .type = type,
                                      .owns_string_reference = owning,
                                      .value = value,
                                      .prelude = prelude};
}
