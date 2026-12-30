/** @file c_lowering.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Numeric literals, parameter signatures and explicit returns.
 */
#include "c_lowering.h"

#include "c_arithmetic.h"
#include "c_call.h"
#include "c_control.h"
#include "c_locals.h"
#include "graph/replacement.h"
#include "graph/variable.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

const gchar_t *c_type_name(c_value_type_t type) {
    return type == C_VALUE_INT64              ? U"int64_t"
           : type == C_VALUE_DOUBLE           ? U"double"
           : type == C_VALUE_BOOL             ? U"bool"
           : type == C_VALUE_CHAR             ? U"uint32_t"
           : type == C_VALUE_STRING           ? U"native_string_t"
           : type == C_VALUE_NUMERIC          ? U"native_numeric_t"
           : type == C_VALUE_NULLABLE_INT64   ? U"native_nullable_integer_t"
           : type == C_VALUE_NULLABLE_DOUBLE  ? U"native_nullable_real_t"
           : type == C_VALUE_NULLABLE_NUMERIC ? U"native_nullable_numeric_t"
           : type == C_VALUE_NULLABLE_BOOL    ? U"native_nullable_bool_t"
           : type == C_VALUE_NULLABLE_CHAR    ? U"native_nullable_char_t"
           : type == C_VALUE_NULLABLE_STRING  ? U"native_nullable_string_t"
                                              : NULL;
}

string_value_t c_wrap_numeric(c_value_type_t type, const gchar_t *expression) {
    if (type == C_VALUE_INT64)
        return format_string(U"g_numeric_integer(%s)", expression);
    if (type == C_VALUE_DOUBLE)
        return format_string(U"g_numeric_real(%s)", expression);
    return type == C_VALUE_NUMERIC ? format_string(U"%s", expression) : (string_value_t){0};
}

/** @brief Construct a wrapper once; absent values never evaluate a payload. */
string_value_t
c_wrap_nullable(c_value_type_t result, c_value_type_t actual, const gchar_t *expression) {
    if (!c_is_nullable(result) || !c_argument_accepts(result, actual))
        return (string_value_t){0};
    if (actual == result)
        return format_string(U"%s", expression);
    if (actual == C_VALUE_NULL)
        return format_string(U"(%s){.has_value = false}", c_type_name(result));
    if (actual == C_VALUE_NULLABLE_INT64)
        return format_string(U"g_nullable_numeric_from_integer(%s)", expression);
    if (actual == C_VALUE_NULLABLE_DOUBLE)
        return format_string(U"g_nullable_numeric_from_real(%s)", expression);
    if (result == C_VALUE_NULLABLE_STRING)
        return format_string(U"g_nullable_owned_string(%s)", expression);
    string_value_t value = c_nullable_payload(result) == C_VALUE_NUMERIC
                               ? c_wrap_numeric(actual, expression)
                               : format_string(U"%s", expression);
    string_value_t wrapper =
        format_string(U"(%s){.has_value = true, .value = %s}", c_type_name(result), value.data);
    FREE_STRING(value);
    return wrapper;
}

const gchar_t *c_nullable_suffix(c_value_type_t type) {
    switch (type) {
        case C_VALUE_NULLABLE_INT64:
            return U"integer";
        case C_VALUE_NULLABLE_DOUBLE:
            return U"real";
        case C_VALUE_NULLABLE_NUMERIC:
            return U"numeric";
        case C_VALUE_NULLABLE_BOOL:
            return U"bool";
        case C_VALUE_NULLABLE_CHAR:
            return U"char";
        case C_VALUE_NULLABLE_STRING:
            return U"string";
        default:
            return NULL;
    }
}

static c_generated_expression_t literal(const node_t *node,
                                        c_generation_context_t *context,
                                        c_value_type_t type,
                                        string_value_t value,
                                        bool truth) {
    if (c_generation_expression_type(context, node) != type) {
        FREE_STRING(value);
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    return (c_generated_expression_t){.success = true,
                                      .type = type,
                                      .literal_truth = truth ? ABSTRACT_TRUE : ABSTRACT_FALSE,
                                      .value = value};
}

c_generated_expression_t
c_integer_literal(const node_t *node, c_generation_context_t *context, int64_t value) {
    string_value_t text = value == INT64_MIN ? STATIC_STRING(U"(-INT64_C(9223372036854775807)-1)")
                          : value < 0        ? format_string(U"(-INT64_C(%ld))", -value)
                                             : format_string(U"INT64_C(%ld)", value);
    return literal(node, context, C_VALUE_INT64, text, value != 0);
}

c_generated_expression_t
c_char_literal(const node_t *node, c_generation_context_t *context, uint32_t value) {
    string_value_t text = format_string(U"UINT32_C(%u)", (unsigned)value);
    return literal(node, context, C_VALUE_CHAR, text, value != 0);
}

c_generated_expression_t
c_real_literal(const node_t *node, c_generation_context_t *context, double value) {
    if (sizeof(double) != sizeof(uint64_t) || FLT_RADIX != 2 || DBL_MANT_DIG != 53
        || DBL_MAX_EXP != 1024) {
        fail_c_generation(context, node, C_GENERATION_UNSUPPORTED);
        return (c_generated_expression_t){0};
    }
    if (isnan(value))
        return literal(node, context, C_VALUE_DOUBLE, STATIC_STRING(U"((double)NAN)"), true);
    if (isinf(value))
        return literal(node,
                       context,
                       C_VALUE_DOUBLE,
                       signbit(value) ? STATIC_STRING(U"(-(double)INFINITY)")
                                      : STATIC_STRING(U"((double)INFINITY)"),
                       true);
    uint64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    unsigned exponent = (unsigned)((bits >> 52) & 2047);
    char text[80];
    snprintf(text,
             sizeof(text),
             "%s0x%u.%013llxp%d",
             bits >> 63 ? "-" : "",
             exponent ? 1 : 0,
             (unsigned long long)(bits & UINT64_C(0xfffffffffffff)),
             exponent ? (int)exponent - 1023 : -1022);
    return literal(node, context, C_VALUE_DOUBLE, format_string(U"(%a)", text), value != 0.0);
}

void c_emit_status_check_at(source_builder_t *builder,
                            const c_generation_context_t *context,
                            size_t indent,
                            size_t callee_id) {
    add_static_source(builder, indent, U"if (g_status != GOAT_NATIVE_OK) {");
    if (callee_id)
        add_source(builder,
                   indent + 1,
                   U"goat_native_report_frame(g_context, UINT32_C(%zu));",
                   callee_id);
    if (context->managed_frame)
        add_static_source(builder, indent + 1, U"goto g_cleanup;");
    else {
        add_static_source(builder, indent + 1, U"g_guard_leave();");
        add_static_source(builder, indent + 1, U"return g_status;");
    }
    add_static_source(builder, indent, U"}");
}

void c_emit_status_check(source_builder_t *prelude,
                         const c_generation_context_t *context,
                         size_t callee_id) {
    c_emit_status_check_at(prelude, context, 0, callee_id);
}

bool c_is_owned_string(c_value_type_t type) {
    return type == C_VALUE_STRING || type == C_VALUE_NULLABLE_STRING;
}

void c_emit_owned_slot(c_generation_context_t *context,
                       source_builder_t *builder,
                       size_t indent,
                       c_value_type_t type,
                       const gchar_t *name) {
    if (!context->managed_frame || !c_is_owned_string(type)) {
        add_source(builder, indent, U"%s %s = {0};", c_type_name(type), name);
        return;
    }
    /* Every branch can jump to the epilogue, including before a site executes. */
    add_source(context->frame_declarations, 0, U"%s %s = {0};", c_type_name(type), name);
    add_source(context->frame_cleanup,
               0,
               U"g_status = g_cleanup_status(g_status, goat_native_%sstring_drop(g_context, &%s));",
               type == C_VALUE_NULLABLE_STRING ? U"nullable_" : U"",
               name);
}

void c_emit_temp_slot(c_generation_context_t *context,
                      source_builder_t *builder,
                      size_t indent,
                      c_value_type_t type,
                      const gchar_t *name) {
    c_emit_owned_slot(context, builder, indent, type, name);
    if (!context->managed_frame || !c_is_owned_string(type))
        return;
    c_owned_temporary_t *temporary = ALLOC(sizeof(*temporary));
    *temporary = (c_owned_temporary_t){.type = type, .name = format_string(U"%s", name)};
    append_to_vector(context->owned_temporaries, temporary);
}

size_t c_temp_mark(const c_generation_context_t *context) {
    return context->owned_temporaries ? context->owned_temporaries->size : 0;
}

void c_emit_temp_cleanup(source_builder_t *builder,
                         const c_generation_context_t *context,
                         size_t indent,
                         size_t mark) {
    c_emit_temp_cleanup_range(builder, context, indent, mark, c_temp_mark(context));
}

void c_emit_temp_cleanup_range(source_builder_t *builder,
                               const c_generation_context_t *context,
                               size_t indent,
                               size_t mark,
                               size_t end) {
    if (end == mark)
        return;
    /* Result consumers run before the drops. Unselected branches and moved
       sources are zero slots; the epilogue also safely sees those zeros. */
    for (size_t i = end; i > mark; --i) {
        const c_owned_temporary_t *temporary = context->owned_temporaries->data[i - 1];
        add_source(
            builder,
            indent,
            U"g_status = g_cleanup_status(g_status, goat_native_%sstring_drop(g_context, &%s));",
            temporary->type == C_VALUE_NULLABLE_STRING ? U"nullable_" : U"",
            temporary->name.data);
    }
    c_emit_status_check_at(builder, context, indent, 0);
}

void c_emit_output_slot(c_generation_context_t *context,
                        source_builder_t *builder,
                        size_t indent,
                        c_value_type_t type,
                        const gchar_t *name) {
    c_emit_temp_slot(context, builder, indent, type, name);
    if (context->managed_frame && context->in_loop && c_is_owned_string(type)) {
        /* All actuals/receivers are pinned before an old producer result is
           retired. A failed producer still leaves the hoisted slot empty. */
        add_source(builder,
                   indent,
                   U"g_status = g_cleanup_status(GOAT_NATIVE_OK, "
                   U"goat_native_%sstring_drop(g_context, &%s));",
                   type == C_VALUE_NULLABLE_STRING ? U"nullable_" : U"",
                   name);
        c_emit_status_check_at(builder, context, indent, 0);
    }
}

bool c_emit_string_transfer(source_builder_t *builder,
                            const c_generation_context_t *context,
                            size_t indent,
                            c_value_type_t result,
                            const c_generated_expression_t *expression,
                            const gchar_t *target,
                            bool reuse) {
    c_value_type_t actual = expression->type;
    if (result == C_VALUE_NULLABLE_STRING && actual == C_VALUE_NULL) {
        if (reuse) {
            add_source(builder,
                       indent,
                       U"g_status = g_cleanup_status(GOAT_NATIVE_OK, "
                       U"goat_native_nullable_string_drop(g_context, %s));",
                       target);
            c_emit_status_check_at(builder, context, indent, 0);
        } else
            add_source(builder,
                       indent,
                       U"*(%s) = (native_nullable_string_t){.has_value = false};",
                       target);
        return true;
    }
    const gchar_t *prefix = result == C_VALUE_STRING && actual == C_VALUE_STRING ? U"g_string_"
                            : result == C_VALUE_NULLABLE_STRING && actual == C_VALUE_STRING
                                ? U"g_nullable_string_"
                            : result == C_VALUE_NULLABLE_STRING && actual == C_VALUE_NULLABLE_STRING
                                ? U"g_nullable_string_"
                                : NULL;
    if (!prefix || !expression->value.data)
        return false;
    const gchar_t *suffix =
        result == C_VALUE_NULLABLE_STRING && actual == C_VALUE_STRING ? U"_from_outer" : U"_outer";
    if (expression->owns_string_reference) {
        add_source(builder,
                   indent,
                   U"g_status = %smove%s%s(%s&%s, %s);",
                   prefix,
                   reuse ? U"_replace" : U"",
                   suffix,
                   reuse ? U"g_context, " : U"",
                   expression->value.data,
                   target);
    } else if (actual == C_VALUE_NULLABLE_STRING) {
        /* A nullable alias may be a wrapper expression, not an addressable slot.
           Capture it once and pass a pointer without inspecting its inactive arm. */
        add_source(
            builder,
            indent,
            U"g_status = %sacquire%s%s(g_context, &(native_nullable_string_t[]){%s}[0], %s);",
            prefix,
            reuse ? U"_replace" : U"",
            suffix,
            expression->value.data,
            target);
    } else {
        add_source(builder,
                   indent,
                   U"g_status = %sacquire%s%s(g_context, %s, %s);",
                   prefix,
                   reuse ? U"_replace" : U"",
                   suffix,
                   expression->value.data,
                   target);
    }
    /* An ownership invariant or retain overflow is not a recoverable execution
       refusal: never turn a failed transfer into a pure VM replay. */
    add_static_source(
        builder,
        indent,
        U"if (g_status == GOAT_NATIVE_RESOURCE_LIMIT) g_status = GOAT_NATIVE_BAD_REQUEST;");
    c_emit_status_check_at(builder, context, indent, 0);
    return true;
}

static void
emit_null_return(c_generation_context_t *context, source_builder_t *builder, size_t indent) {
    c_value_type_t result = c_generation_return_type(context);
    bool wrapper = c_is_nullable(result);
    if (context->managed_frame) {
        if (wrapper)
            add_source(builder,
                       indent,
                       U"g_result = (%s){.has_value = false};",
                       c_type_name(result));
        add_static_source(builder, indent, U"g_status = GOAT_NATIVE_OK;");
        add_static_source(builder, indent, U"goto g_cleanup;");
    } else if (context->module_definition) {
        if (wrapper)
            add_source(builder, indent, U"*g_out = (%s){.has_value = false};", c_type_name(result));
        add_static_source(builder, indent, U"g_guard_leave();");
        add_static_source(builder, indent, U"return GOAT_NATIVE_OK;");
    } else if (wrapper) {
        add_source(builder, indent, U"return (%s){.has_value = false};", c_type_name(result));
    } else {
        add_static_source(builder, indent, U"return;");
    }
    context->terminates = true;
}

bool c_emit_return(const node_t *node,
                   c_generation_context_t *context,
                   source_builder_t *builder,
                   size_t indent) {
    const node_t *value = get_node_child(node, 0);
    if (!value || replacement_original(value)->vtbl->type == NODE_NULL) {
        if (!c_result_accepts(c_generation_return_type(context), C_VALUE_NULL))
            return fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        emit_null_return(context, builder, indent);
        return true;
    }
    size_t mark = c_temp_mark(context);
    c_generated_expression_t expression = generate_c_code_from_node(value, context);
    if (!expression.success)
        return false;
    c_value_type_t result_type = c_generation_return_type(context);
    if (context->module_definition
        && (result_type == C_VALUE_STRING || result_type == C_VALUE_NULLABLE_STRING)) {
        c_emit_prelude(expression.prelude, builder, indent);
        bool valid = c_emit_string_transfer(builder,
                                            context,
                                            indent,
                                            result_type,
                                            &expression,
                                            context->managed_frame ? U"&g_result" : U"g_out",
                                            false);
        if (valid && context->managed_frame) {
            add_static_source(builder, indent, U"g_status = GOAT_NATIVE_OK;");
            c_emit_temp_cleanup(builder, context, indent, mark);
            add_static_source(builder, indent, U"goto g_cleanup;");
        } else if (valid) {
            add_static_source(builder, indent, U"g_guard_leave();");
            add_static_source(builder, indent, U"return GOAT_NATIVE_OK;");
        }
        context->terminates = valid;
        destroy_c_expression(&expression);
        return valid || fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
    }
    if (result_type == C_VALUE_NUMERIC && expression.type != result_type) {
        string_value_t tagged = c_wrap_numeric(expression.type, expression.value.data);
        if (tagged.data) {
            FREE_STRING(expression.value);
            expression.value = tagged;
            expression.type = result_type;
        }
    }
    if (c_is_nullable(result_type) && expression.type != result_type) {
        string_value_t wrapper =
            c_wrap_nullable(result_type, expression.type, expression.value.data);
        if (wrapper.data) {
            FREE_STRING(expression.value);
            expression.value = wrapper;
            expression.type = result_type;
        }
    }
    bool valid = expression.type == result_type;
    if (valid) {
        c_emit_prelude(expression.prelude, builder, indent);
        if (expression.type == C_VALUE_NULL) {
            c_emit_temp_cleanup(builder, context, indent, mark);
            emit_null_return(context, builder, indent);
        } else if (context->managed_frame) {
            add_source(builder, indent, U"g_result = %s;", expression.value.data);
            add_static_source(builder, indent, U"g_status = GOAT_NATIVE_OK;");
            c_emit_temp_cleanup(builder, context, indent, mark);
            add_static_source(builder, indent, U"goto g_cleanup;");
        } else if (context->module_definition) {
            add_source(builder, indent, U"*g_out = %s;", expression.value.data);
            add_static_source(builder, indent, U"g_guard_leave();");
            add_static_source(builder, indent, U"return GOAT_NATIVE_OK;");
        } else {
            add_source(builder, indent, U"return %s;", expression.value.data);
        }
    }
    context->terminates = valid;
    destroy_c_expression(&expression);
    return valid || fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
}

bool c_emit_body(const node_t *node,
                 c_generation_context_t *context,
                 source_builder_t *builder,
                 size_t indent) {
    const c_generation_binding_t *saved = context->bindings;
    context->terminates = false;
    bool success = c_prepare_locals(node, context, builder, indent);
    for (size_t i = 0; success && i < get_node_child_count(node) && !context->terminates; i++)
        success =
            generate_indented_c_code_from_node(get_node_child(node, i), context, builder, indent);
    c_release_locals(context, saved);
    return success;
}

/** @brief Identifies the original declaration without using its name as a C identifier. */
static void function_comment(const node_t *node, source_builder_t *builder, size_t indent) {
    const node_t *parent = node->parent;
    while (parent && parent->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        parent = parent->parent;
    string_view_t name = {U"<anonymous>", 11};
    if (parent
        && (parent->vtbl->type == NODE_CONSTANT_DECLARATOR
            || parent->vtbl->type == NODE_VARIABLE_DECLARATOR))
        name = ((const declarator_t *)parent)->name;
    else if (parent && parent->vtbl->type == NODE_SIMPLE_ASSIGNMENT) {
        const node_t *target = get_node_child(parent, 0);
        if (target->vtbl->type == NODE_VARIABLE)
            name = ((const variable_t *)target)->name;
    }
    string_builder_t comment;
    init_string_builder(&comment, 64);
    append_string(&comment, U"/* Goat function: ");
    append_string_view(&comment, name);
    append_char(&comment, U'(');
    const node_t *parameters = get_node_child(node, 0);
    for (size_t i = 0; i < get_node_child_count(parameters); i++) {
        if (i)
            append_string(&comment, U", ");
        append_string_view(&comment, ((const declarator_t *)get_node_child(parameters, i))->name);
    }
    append_string(&comment, U")");
    if (node->position && node->position->begin) {
        string_value_t location = format_string(U" at %zu:%zu",
                                                node->position->begin->row,
                                                node->position->begin->column);
        append_string_value(&comment, location);
        FREE_STRING(location);
    }
    add_formatted_source(builder, indent, append_string(&comment, U". */"));
}

bool c_emit_function(const node_t *node,
                     c_generation_context_t *context,
                     source_builder_t *builder,
                     size_t indent) {
    if (node != context->summary->function)
        return fail_c_generation(context, node, C_GENERATION_UNSUPPORTED);
    size_t count = context->summary->parameter_count;
    const node_t *parameters = get_node_child(node, 0);
    if (get_node_child_count(parameters) != count)
        return fail_c_generation(context, node, C_GENERATION_INVALID_REQUEST);
    c_generation_binding_t *bindings = count ? CALLOC(count * sizeof(*bindings)) : NULL;
    const c_generation_binding_t *saved = context->bindings;
    string_builder_t signature;
    init_string_builder(&signature, 64);
    if (context->module_definition)
        append_string(&signature, U"__attribute__((noinline)) uint32_t");
    else if (c_generation_return_type(context) == C_VALUE_NULL)
        append_string(&signature, U"void");
    else
        append_string(&signature, c_type_name(c_generation_return_type(context)));
    append_char(&signature, U' ');
    append_substring(&signature, context->function_name.data, context->function_name.length);
    append_char(&signature, U'(');
    if (context->module_definition)
        append_string(&signature,
                      U"const goat_native_context_v2_t *g_context, uint32_t g_argument_count, "
                      U"const goat_native_value_v2_t *g_arguments");
    else if (!count)
        append_string(&signature, U"void");
    for (size_t i = 0; i < count; i++) {
        string_value_t name = format_string(U"g_p%zu", i);
        bindings[i] = (c_generation_binding_t){.next = i ? &bindings[i - 1] : saved,
                                               .declaration = get_node_child(parameters, i),
                                               .name = {name.data, name.length},
                                               .type = c_generation_parameter_type(context, i)};
        if (i || context->module_definition)
            append_string(&signature, U", ");
        append_string(&signature, c_type_name(bindings[i].type));
        append_char(&signature, U' ');
        append_string_value(&signature, name);
    }
    if (context->module_definition && c_generation_return_type(context) != C_VALUE_NULL) {
        append_string(&signature, U", ");
        append_string(&signature, c_type_name(c_generation_return_type(context)));
        append_string(&signature, U" *g_out");
    }
    if (count)
        context->bindings = &bindings[count - 1];
    bool prototypes =
        c_emit_callee_prototypes(context, context->module_definition ? NULL : builder);
    add_static_source(builder, 0, U"");
    function_comment(node, builder, indent);
    add_formatted_source(builder, indent, append_string(&signature, U") {"));
    if (context->module_definition) {
        add_static_source(builder,
                          indent + 1,
                          U"(void)g_context; (void)g_argument_count; (void)g_arguments;");
        add_static_source(builder, indent + 1, U"uint32_t g_status = g_guard_enter();");
        add_static_source(builder, indent + 1, U"if (g_status != GOAT_NATIVE_OK) return g_status;");
    }
    for (size_t i = 0; i < count; i++)
        add_source(builder, indent + 1, U"(void)%s;", bindings[i].name.data);
    source_builder_t *body = context->managed_frame ? create_source_builder() : builder;
    if (context->managed_frame) {
        context->frame_declarations = create_source_builder();
        context->frame_cleanup = create_source_builder();
        context->owned_temporaries = create_vector();
        for (size_t i = 0; i < count; ++i) {
            if (c_is_owned_string(bindings[i].type)) {
                string_value_t owned = format_string(U"g_o%zu", i);
                bindings[i].owned_formal = (string_view_t){owned.data, owned.length};
                ++context->temporary_count;
                c_emit_owned_slot(context, body, 0, bindings[i].type, owned.data);
            }
        }
        if (c_generation_return_type(context) != C_VALUE_NULL) {
            ++context->temporary_count;
            add_source(context->frame_declarations,
                       0,
                       U"%s g_result = {0};",
                       c_type_name(c_generation_return_type(context)));
        }
    }
    bool success =
        prototypes
        && generate_indented_c_code_from_node(get_node_child(node, 1), context, body, indent + 1);
    if (success && !context->terminates
        && c_result_accepts(c_generation_return_type(context), C_VALUE_NULL))
        emit_null_return(context, body, indent + 1);
    if (success && !context->terminates)
        success = fail_c_generation(context, node, C_GENERATION_UNSUPPORTED);
    if (context->managed_frame) {
        if (success) {
            c_emit_prelude(context->frame_declarations, builder, indent + 1);
            c_emit_prelude(body, builder, 0);
            add_static_source(builder, indent + 1, U"g_cleanup:;");
            c_emit_prelude(context->frame_cleanup, builder, indent + 1);
            c_value_type_t result = c_generation_return_type(context);
            if (result != C_VALUE_NULL) {
                add_static_source(builder,
                                  indent + 1,
                                  U"if (g_status == GOAT_NATIVE_OK) *g_out = g_result;");
                if (c_is_owned_string(result))
                    add_source(builder,
                               indent + 1,
                               U"else (void)goat_native_%sstring_drop(g_context, &g_result);",
                               result == C_VALUE_NULLABLE_STRING ? U"nullable_" : U"");
            }
            add_static_source(builder, indent + 1, U"g_guard_leave();");
            add_static_source(builder, indent + 1, U"return g_status;");
        }
        destroy_source_builder(body);
        destroy_source_builder(context->frame_declarations);
        destroy_source_builder(context->frame_cleanup);
        for (size_t i = 0; i < context->owned_temporaries->size; ++i) {
            c_owned_temporary_t *temporary = context->owned_temporaries->data[i];
            FREE_STRING(temporary->name);
            FREE(temporary);
        }
        destroy_vector(context->owned_temporaries);
        context->owned_temporaries = NULL;
    }
    if (success)
        add_static_source(builder, indent, U"}");
    context->bindings = saved;
    for (size_t i = 0; i < count; i++) {
        FREE((void *)bindings[i].name.data);
        FREE((void *)bindings[i].owned_formal.data);
    }
    FREE(bindings);
    return success;
}

void c_emit_headers(source_builder_t *builder, unsigned helpers) {
    (void)helpers;
    add_static_source(builder, 0, U"#include \"native_runtime.h\"");
}
