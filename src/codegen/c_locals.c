/** @file c_locals.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Scoped storage identities, sequenced initializers and stable assignment results.
 */
#include "c_locals.h"

#include "analysis/c_storage.h"
#include "c_arithmetic.h"
#include "c_control.h"
#include "c_lowering.h"
#include "graph/replacement.h"
#include "graph/update_expression.h"
#include "graph/variable.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

static const c_generation_binding_t *find_binding(const c_generation_context_t *context,
                                                  const node_t *declaration) {
    for (const c_generation_binding_t *binding = context->bindings; binding;
         binding = binding->next) {
        if (binding->declaration == declaration)
            return binding;
    }
    return NULL;
}

/** @brief Descends through branches, but leaves nested lexical scopes to their own emitter. */
static bool prepare(const node_t *node,
                    c_generation_context_t *context,
                    source_builder_t *builder,
                    size_t indent) {
    const node_t *selected = c_generation_replacement(context, node);
    if (selected != node)
        return prepare(selected, context, builder, indent);
    if (is_deletion(node))
        return true;
    if (node->vtbl->type == NODE_IF_ELSE) {
        abstract_truth_t truth = c_generation_condition_truth(context, get_node_child(node, 0));
        if (truth == ABSTRACT_TRUE || truth == ABSTRACT_FALSE) {
            const node_t *chosen = get_node_child(node, truth == ABSTRACT_TRUE ? 1 : 2);
            return !chosen || prepare(chosen, context, builder, indent);
        }
    }
    if (node->vtbl->type == NODE_FUNCTION_OBJECT || node->vtbl->type == NODE_STATEMENT_LIST
        || node->vtbl->type == NODE_FOR || node->vtbl->type == NODE_WHILE
        || node->vtbl->type == NODE_DO_WHILE)
        return true;
    if (node->vtbl->type == NODE_VARIABLE_DECLARATOR
        || node->vtbl->type == NODE_CONSTANT_DECLARATOR) {
        const node_t *initial = get_node_child(node, 0);
        c_value_type_t type =
            c_storage_type(context->summary->c_storage, (const declarator_t *)node);
        if (!c_is_nullable(type)) {
            type = c_generation_expression_type(context, initial);
            if (c_is_nullable(type))
                return fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        }
        if (!initial || !c_type_name(type) || find_binding(context, node))
            return fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        string_value_t name = format_string(U"g_l%zu", context->local_count++);
        c_generation_binding_t *binding = ALLOC(sizeof(*binding));
        *binding = (c_generation_binding_t){.next = context->bindings,
                                            .declaration = node,
                                            .name = {name.data, name.length},
                                            .type = type};
        context->bindings = binding;
        if (context->managed_frame && c_is_owned_string(type))
            c_emit_owned_slot(context, builder, indent, type, name.data);
        else
            add_source(builder,
                       indent,
                       U"%s%s %s;",
                       type == C_VALUE_DOUBLE ? U"volatile " : U"",
                       c_type_name(type),
                       name.data);
        /* Suppress unused-storage warnings without reading an uninitialized value. */
        add_source(builder, indent, U"(void)&%s;", name.data);
        return true;
    }
    for (size_t i = 0; i < get_node_child_count(node); i++) {
        if (!prepare(get_node_child(node, i), context, builder, indent))
            return false;
    }
    return true;
}

bool c_prepare_locals(const node_t *scope,
                      c_generation_context_t *context,
                      source_builder_t *builder,
                      size_t indent) {
    for (size_t i = 0; i < get_node_child_count(scope); i++) {
        if (!prepare(get_node_child(scope, i), context, builder, indent))
            return false;
    }
    return true;
}

void c_release_locals(c_generation_context_t *context, const c_generation_binding_t *saved) {
    while (context->bindings != saved) {
        const c_generation_binding_t *binding = context->bindings;
        context->bindings = binding->next;
        FREE((void *)binding->name.data);
        FREE((void *)binding);
    }
}

bool c_emit_declarations(const node_t *node,
                         c_generation_context_t *context,
                         source_builder_t *builder,
                         size_t indent) {
    context->terminates = false;
    for (size_t i = 0; i < get_node_child_count(node); i++) {
        if (!generate_indented_c_code_from_node(get_node_child(node, i), context, builder, indent))
            return false;
    }
    return true;
}

bool c_emit_declarator(const node_t *node,
                       c_generation_context_t *context,
                       source_builder_t *builder,
                       size_t indent) {
    const c_generation_binding_t *binding = find_binding(context, node);
    const node_t *initial = get_node_child(node, 0);
    if (!binding || !initial)
        return fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
    size_t mark = c_temp_mark(context);
    c_generated_expression_t value = generate_c_code_from_node(initial, context);
    if (!value.success)
        return false;
    bool valid = binding->type == value.type;
    if (c_is_nullable(binding->type))
        valid = c_argument_accepts(binding->type, value.type);
    if (valid) {
        c_emit_prelude(value.prelude, builder, indent);
        if (context->managed_frame && c_is_owned_string(binding->type)) {
            string_value_t target = format_string(U"&%s", binding->name.data);
            valid = c_emit_string_transfer(builder,
                                           context,
                                           indent,
                                           binding->type,
                                           &value,
                                           target.data,
                                           context->in_loop);
            FREE_STRING(target);
        } else if (c_is_nullable(binding->type)) {
            string_value_t wrapped = c_wrap_nullable(binding->type, value.type, value.value.data);
            add_source(builder, indent, U"%s = %s;", binding->name.data, wrapped.data);
            FREE_STRING(wrapped);
        } else {
            add_source(builder, indent, U"%s = %s;", binding->name.data, value.value.data);
        }
        if (valid)
            c_emit_temp_cleanup(builder, context, indent, mark);
    }
    destroy_c_expression(&value);
    context->terminates = false;
    return valid || fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
}

c_generated_expression_t c_assignment(const node_t *node, c_generation_context_t *context) {
    return c_store_local(node,
                         get_node_child(node, 0),
                         generate_c_code_from_node(get_node_child(node, 1), context),
                         context);
}

c_generated_expression_t c_store_local(const node_t *node,
                                       const node_t *target,
                                       c_generated_expression_t right,
                                       c_generation_context_t *context) {
    const node_t *left = replacement_original(target);
    const declarator_t *declaration =
        left && left->vtbl->type == NODE_VARIABLE ? ((const variable_t *)left)->declarator : NULL;
    const c_generation_binding_t *binding =
        declaration ? find_binding(context, &declaration->base) : NULL;
    if (!binding || declaration->base.vtbl->type == NODE_CONSTANT_DECLARATOR) {
        destroy_c_expression(&right);
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    if (!right.success)
        return right;
    bool compatible = c_is_nullable(binding->type)
                          ? node->vtbl->type == NODE_SIMPLE_ASSIGNMENT
                                && c_argument_accepts(binding->type, right.type)
                          : right.type == binding->type;
    if (!compatible || c_generation_expression_type(context, node) != binding->type) {
        destroy_c_expression(&right);
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    source_builder_t *prelude = create_source_builder();
    string_value_t value = c_capture_operand(prelude, context, &right, binding->type);
    if (context->managed_frame && c_is_owned_string(binding->type)) {
        const gchar_t *owned =
            binding->owned_formal.data ? binding->owned_formal.data : binding->name.data;
        /* The capture survives replacing the target, even for a self-assignment. */
        add_source(prelude,
                   0,
                   U"g_status = g_%sstring_replace_outer(g_context, %s, &%s);",
                   binding->type == C_VALUE_NULLABLE_STRING ? U"nullable_" : U"",
                   value.data,
                   owned);
        add_static_source(
            prelude,
            0,
            U"if (g_status == GOAT_NATIVE_RESOURCE_LIMIT) g_status = GOAT_NATIVE_BAD_REQUEST;");
        c_emit_status_check(prelude, context, 0);
        if (binding->owned_formal.data)
            add_source(prelude, 0, U"%s = %s;", binding->name.data, owned);
    } else
        add_source(prelude, 0, U"%s = %s;", binding->name.data, value.data);
    destroy_c_expression(&right);
    return (c_generated_expression_t){.success = true,
                                      .type = binding->type,
                                      .owns_string_reference = context->managed_frame
                                                               && c_is_owned_string(binding->type),
                                      .value = value,
                                      .prelude = prelude};
}

c_generated_expression_t c_update(const node_t *node, c_generation_context_t *context) {
    const node_t *target = get_node_child(node, 0);
    const declarator_t *decl = target && target->vtbl->type == NODE_VARIABLE
                                   ? ((const variable_t *)target)->declarator
                                   : NULL;
    const c_generation_binding_t *binding = decl ? find_binding(context, &decl->base) : NULL;
    if (!binding || decl->base.vtbl->type == NODE_CONSTANT_DECLARATOR
        || (binding->type != C_VALUE_INT64 && binding->type != C_VALUE_DOUBLE)
        || c_generation_expression_type(context, node) != binding->type) {
        fail_c_generation(context, node, C_GENERATION_NOT_PROVEN);
        return (c_generated_expression_t){0};
    }
    c_generated_expression_t operand = generate_c_code_from_node(target, context);
    if (!operand.success)
        return operand;
    source_builder_t *prelude = create_source_builder();
    string_value_t old = c_capture_operand(prelude, context, &operand, binding->type);
    destroy_c_expression(&operand);
    string_value_t next = format_string(U"g_t%zu", context->temporary_count++);
    bool decrement = update_is_decrement(node->vtbl->type);
    if (binding->type == C_VALUE_INT64) {
        context->helper_flags |= decrement ? C_HELPER_I64_SUB : C_HELPER_I64_ADD;
        add_source(prelude,
                   0,
                   U"int64_t %s = g_i64_%s(%s, INT64_C(1));",
                   next.data,
                   decrement ? U"sub" : U"add",
                   old.data);
    } else {
        add_source(prelude,
                   0,
                   U"volatile double %s = %s %s 1.0;",
                   next.data,
                   old.data,
                   decrement ? U"-" : U"+");
    }
    add_source(prelude, 0, U"%s = %s;", binding->name.data, next.data);
    bool postfix = update_is_postfix(node->vtbl->type);
    string_value_t value = postfix ? old : next;
    if (postfix) {
        FREE_STRING(next);
    } else {
        FREE_STRING(old);
    }
    return (c_generated_expression_t){.success = true,
                                      .type = binding->type,
                                      .owns_string_reference = context->managed_frame
                                                               && c_is_owned_string(binding->type),
                                      .value = value,
                                      .prelude = prelude};
}
