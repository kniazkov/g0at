/** @file c_call.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exact call-site proofs and explicitly sequenced native arguments.
 */
#include "c_call.h"

#include "analysis/function_call_graph.h"
#include "analysis/native_builtin.h"
#include "c_arithmetic.h"
#include "c_lowering.h"
#include "c_native.h"
#include "c_string_methods.h"
#include "goat/unicode.h"
#include "graph/replacement.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

static bool same_signature(const function_summary_t *a, const function_summary_t *b) {
    if (!a || !b || a->function != b->function || a->parameter_count != b->parameter_count)
        return false;
    for (size_t i = 0; i < a->parameter_count; i++) {
        if (!a->parameter_types || !b->parameter_types || !a->parameter_types[i]
            || !b->parameter_types[i]
            || !c_same_result(a->parameter_types[i], b->parameter_types[i]))
            return false;
    }
    return true;
}

static bool same_name(string_view_t a, string_view_t b) {
    return a.length == b.length && !MEMCMP(a.data, b.data, a.length);
}

static bool usable(const function_summary_t *summary, const c_generation_context_t *caller) {
    if (!summary || !summary->function || summary->function->vtbl->type != NODE_FUNCTION_OBJECT
        || summary->status != FUNCTION_ANALYZED || summary->c_support != FUNCTION_C_SUPPORTED
        || summary->c_blockers || (summary->effects & ~caller->summary->effects)
        || (!function_summary_is_pure(summary)
            && (!caller->module_definition || summary->effects != FUNCTION_EFFECT_OUTPUT))
        || get_node_child_count(get_node_child(summary->function, 0)) != summary->parameter_count)
        return false;
    c_generation_context_t context = {.summary = summary};
    return c_generation_signature_supported(&context);
}

bool c_emit_callee_prototypes(c_generation_context_t *context, source_builder_t *builder) {
    for (const c_generation_callee_t *callee = context->callees; callee; callee = callee->next) {
        if (!usable(callee->summary, context))
            return fail_c_generation(context, context->summary->function, C_GENERATION_NOT_PROVEN);
        if (!c_function_name_is_valid(callee->name))
            return fail_c_generation(context,
                                     context->summary->function,
                                     C_GENERATION_INVALID_REQUEST);
        bool self = same_signature(callee->summary, context->summary);
        if (self != same_name(callee->name, context->function_name)
            || (self
                && !c_same_result(callee->summary->return_type, context->summary->return_type)))
            return fail_c_generation(context,
                                     context->summary->function,
                                     C_GENERATION_INVALID_REQUEST);
        bool duplicate = false;
        for (const c_generation_callee_t *old = context->callees; old != callee; old = old->next) {
            bool same = same_signature(old->summary, callee->summary);
            if (same != same_name(old->name, callee->name)
                || (same
                    && !c_same_result(old->summary->return_type, callee->summary->return_type)))
                return fail_c_generation(context,
                                         context->summary->function,
                                         C_GENERATION_INVALID_REQUEST);
            duplicate |= same;
        }
        if (duplicate)
            continue;
        if (builder)
            c_emit_prototype(callee->summary, callee->name, builder, context->module_definition);
    }
    return true;
}

/** @brief Uses the selected caller's generic call records, never observed argument values. */
static const c_generation_callee_t *resolve(const node_t *node, c_generation_context_t *context) {
    const function_summary_t *target = NULL;
    for (const c_call_t *call = context->summary->c_calls; call; call = call->next) {
        if (call->site != node)
            continue;
        if (!usable(call->target, context)
            || (target
                && (!same_signature(target, call->target)
                    || !c_same_result(target->return_type, call->target->return_type)))) {
            fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
            return NULL;
        }
        target = call->target;
    }
    if (!target
        || resolve_immutable_function(replacement_original(get_node_child(node, 0)))
               != target->function) {
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return NULL;
    }
    for (const c_generation_callee_t *callee = context->callees; callee; callee = callee->next) {
        if (same_signature(callee->summary, target)) {
            if (!c_same_result(callee->summary->return_type, target->return_type)) {
                fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
                return NULL;
            }
            return callee;
        }
    }
    fail_c_generation(context, node, C_GENERATION_UNSUPPORTED);
    return NULL;
}

/** @brief Lowers proven built-in calls through the descriptor registry, otherwise exact callees. */
c_generated_expression_t c_call(const node_t *node, c_generation_context_t *context) {
    const builtin_function_t *builtin =
        resolve_native_builtin(replacement_original(get_node_child(node, 0)));
    c_expression_context_t proof = {.head = context->summary->c_expressions};
    if (!builtin)
        builtin = resolve_native_string_method(node, &proof);
    if (builtin)
        return c_native_call(node, context, builtin);
    const c_generation_callee_t *callee = resolve(node, context);
    if (!callee)
        return (c_generated_expression_t){0};
    c_generation_context_t target = {.summary = callee->summary};
    c_value_type_t type = c_generation_return_type(&target);
    size_t count = get_node_child_count(node) - 1;
    size_t parameters = callee->summary->parameter_count;
    if (count < parameters || c_generation_expression_type(context, node) != type) {
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    string_value_t *arguments = count ? CALLOC(count * sizeof(*arguments)) : NULL;
    c_value_type_t *actuals = count ? CALLOC(count * sizeof(*actuals)) : NULL;
    source_builder_t *prelude = create_source_builder();
    bool success = true;
    for (size_t i = 0; i < count && success; i++) {
        c_generated_expression_t argument =
            generate_c_code_from_node(get_node_child(node, i + 1), context);
        c_value_type_t formal =
            i < parameters ? c_generation_parameter_type(&target, i) : argument.type;
        success = argument.success;
        if (success
            && (!c_argument_accepts(formal, argument.type)
                || (i >= parameters
                    && (c_is_nullable(argument.type) || argument.type == C_VALUE_NULL)))) {
            success = fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        }
        if (success) {
            actuals[i] = formal;
            arguments[i] = c_capture_operand(prelude, context, &argument, formal);
            if (i >= parameters && !context->module_definition)
                add_source(prelude, 0, U"(void)%s;", arguments[i].data);
        }
        destroy_c_expression(&argument);
    }
    string_value_t value = {0};
    if (success) {
        string_builder_t call;
        init_string_builder(&call, 64);
        append_substring(&call, callee->name.data, callee->name.length);
        append_char(&call, U'(');
        if (context->module_definition) {
            string_value_t vector = format_string(U"g_args%zu", context->temporary_count++);
            if (count) {
                bool tagged = false;
                for (size_t i = 0; i < count; i++)
                    tagged |= actuals[i] == C_VALUE_NUMERIC || c_is_nullable(actuals[i])
                              || actuals[i] == C_VALUE_STRING;
                if (tagged)
                    add_source(prelude,
                               0,
                               U"goat_native_value_v2_t %s[%zu] = {0};",
                               vector.data,
                               count);
                else
                    add_source(prelude, 0, U"const goat_native_value_v2_t %s[] = {", vector.data);
                for (size_t i = 0; i < count; i++) {
                    c_value_type_t argument_type = actuals[i];
                    if (c_is_nullable(argument_type)) {
                        if (argument_type == C_VALUE_NULLABLE_STRING) {
                            string_value_t view =
                                format_string(U"g_view%zu", context->temporary_count++);
                            add_source(prelude, 0, U"goat_native_string_view_v2_t %s;", view.data);
                            add_source(prelude,
                                       0,
                                       U"%s[%zu] = g_nullable_string_box(%s, &%s);",
                                       vector.data,
                                       i,
                                       arguments[i].data,
                                       view.data);
                            FREE_STRING(view);
                        } else {
                            add_source(prelude,
                                       0,
                                       U"%s[%zu] = g_nullable_%s_box(%s);",
                                       vector.data,
                                       i,
                                       c_nullable_suffix(argument_type),
                                       arguments[i].data);
                        }
                        continue;
                    }
                    if (argument_type == C_VALUE_STRING) {
                        /* Hidden ABI slots borrow a separate view; the typed argument
                           below still carries the original internal owner. */
                        string_value_t view =
                            format_string(U"g_view%zu", context->temporary_count++);
                        add_source(prelude,
                                   0,
                                   U"goat_native_string_view_v2_t %s = g_string_view(%s);",
                                   view.data,
                                   arguments[i].data);
                        add_source(prelude,
                                   0,
                                   U"%s[%zu] = (goat_native_value_v2_t){.type = "
                                   U"GOAT_NATIVE_STRING, .value.string = &%s};",
                                   vector.data,
                                   i,
                                   view.data);
                        FREE_STRING(view);
                        continue;
                    }
                    if (argument_type == C_VALUE_NUMERIC) {
                        add_source(prelude,
                                   0,
                                   U"%s[%zu] = g_numeric_box(%s);",
                                   vector.data,
                                   i,
                                   arguments[i].data);
                        continue;
                    }
                    const gchar_t *tag = argument_type == C_VALUE_INT64    ? U"GOAT_NATIVE_I64"
                                         : argument_type == C_VALUE_DOUBLE ? U"GOAT_NATIVE_F64"
                                         : argument_type == C_VALUE_BOOL   ? U"GOAT_NATIVE_BOOL"
                                                                           : U"GOAT_NATIVE_CHAR";
                    const gchar_t *field = argument_type == C_VALUE_INT64    ? U"integer"
                                           : argument_type == C_VALUE_DOUBLE ? U"real"
                                           : argument_type == C_VALUE_BOOL   ? U"boolean"
                                                                             : U"character";
                    if (tagged)
                        add_source(
                            prelude,
                            0,
                            U"%s[%zu] = (goat_native_value_v2_t){.type = %s, .value.%s = %s};",
                            vector.data,
                            i,
                            tag,
                            field,
                            arguments[i].data);
                    else
                        add_source(prelude,
                                   1,
                                   U"{.type = %s, .value.%s = %s},",
                                   tag,
                                   field,
                                   arguments[i].data);
                }
                if (!tagged)
                    add_static_source(prelude, 0, U"};");
            }
            string_value_t hidden =
                format_string(U"g_context, %zu, %s", count, count ? vector.data : U"0");
            append_string_value(&call, hidden);
            FREE_STRING(hidden);
            FREE_STRING(vector);
        }
        for (size_t i = 0; i < parameters; i++) {
            if (i || context->module_definition)
                append_string(&call, U", ");
            append_string_value(&call, arguments[i]);
        }
        if (type != C_VALUE_NULL)
            value = format_string(U"g_t%zu", context->temporary_count++);
        if (context->module_definition && type != C_VALUE_NULL) {
            append_string(&call, U", &");
            append_string_value(&call, value);
        }
        string_value_t expression = append_char(&call, U')');
        if (context->module_definition) {
            if (type != C_VALUE_NULL) {
                if (context->managed_frame && c_is_owned_string(type))
                    c_emit_output_slot(context, prelude, 0, type, value.data);
                else
                    add_source(prelude, 0, U"%s %s;", c_type_name(type), value.data);
            }
            add_source(prelude, 0, U"g_status = %s;", expression.data);
            c_emit_status_check(prelude, context, callee->function_id);
        } else if (type == C_VALUE_NULL) {
            add_source(prelude, 0, U"%s;", expression.data);
        } else {
            add_source(prelude,
                       0,
                       U"%s%s %s = %s;",
                       type == C_VALUE_DOUBLE ? U"volatile " : U"",
                       c_type_name(type),
                       value.data,
                       expression.data);
        }
        FREE_STRING(expression);
    }
    for (size_t i = 0; i < count; i++)
        FREE_STRING(arguments[i]);
    FREE(arguments);
    FREE(actuals);
    if (!success) {
        destroy_source_builder(prelude);
        return (c_generated_expression_t){0};
    }
    return (c_generated_expression_t){
        .success = true,
        .type = type,
        .owns_string_reference = context->module_definition
                                 && (type == C_VALUE_STRING || type == C_VALUE_NULLABLE_STRING),
        .value = value,
        .prelude = prelude};
}

void c_emit_prototype(const function_summary_t *summary,
                      string_view_t name,
                      source_builder_t *builder,
                      bool with_allocator) {
    c_generation_context_t target = {.summary = summary};
    string_builder_t declaration;
    init_string_builder(&declaration, 64);
    const gchar_t *result = c_type_name(c_generation_return_type(&target));
    append_string(&declaration, with_allocator ? U"uint32_t" : result ? result : U"void");
    append_char(&declaration, U' ');
    append_substring(&declaration, name.data, name.length);
    append_char(&declaration, U'(');
    if (with_allocator)
        append_string(
            &declaration,
            U"const goat_native_context_v2_t *, uint32_t, const goat_native_value_v2_t *");
    else if (!summary->parameter_count)
        append_string(&declaration, U"void");
    for (size_t i = 0; i < summary->parameter_count; i++) {
        if (i || with_allocator)
            append_string(&declaration, U", ");
        append_string(&declaration, c_type_name(c_generation_parameter_type(&target, i)));
    }
    if (with_allocator && result) {
        append_string(&declaration, U", ");
        append_string(&declaration, result);
        append_string(&declaration, U" *");
    }
    add_formatted_source(builder, 0, append_string(&declaration, U");"));
}
