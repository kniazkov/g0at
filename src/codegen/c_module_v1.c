/** @file c_module_v1.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Checked fixed-width module ABI adapters, sharing existing C bodies and guards.
 */
#include "c_module_v1.h"

#include "analysis/abstract_state.h"
#include "analysis/function_call_graph.h"
#include "analysis/import_call_plan.h"
#include "analysis/module_interface.h"
#include "analysis/native_builtin.h"
#include "analysis/receiver_independence.h"
#include "builtins/registry.h"
#include "c_lowering.h"
#include "graph/member_access.h"
#include "graph/module_import.h"
#include "graph/replacement.h"
#include "graph/variable.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "lib/wire/wire.h"

#include <goat/module_abi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *kind(c_value_type_t type) {
    return type == C_VALUE_INT64              ? "integer"
           : type == C_VALUE_BOOL             ? "boolean"
           : type == C_VALUE_CHAR             ? "character"
           : type == C_VALUE_NULL             ? "null"
           : type == C_VALUE_NUMERIC          ? "numeric"
           : type == C_VALUE_STRING           ? "string"
           : type == C_VALUE_NULLABLE_INT64   ? "nullableInteger"
           : type == C_VALUE_NULLABLE_DOUBLE  ? "nullableReal"
           : type == C_VALUE_NULLABLE_NUMERIC ? "nullableNumeric"
           : type == C_VALUE_NULLABLE_BOOL    ? "nullableBoolean"
           : type == C_VALUE_NULLABLE_CHAR    ? "nullableCharacter"
           : type == C_VALUE_NULLABLE_STRING  ? "nullableString"
                                              : "real";
}

static bool emitted(const c_module_output_t *output, const c_module_function_t *entry) {
    for (const c_module_failure_t *failure = output->failures; failure; failure = failure->next)
        if (failure->entry == entry)
            return false;
    return true;
}

static bool scalar(uint32_t value) {
    return value <= 0x10ffff && !(value >= 0xd800 && value <= 0xdfff);
}

/** The legacy language permits full uint32 characters. Module ABI 2 permits
 * Unicode scalars only; reject unproven construction rather than fail after entry.
 * Character/string inputs are checked by the host before entering this code.
 */
static bool scalar_constructions(const function_summary_t *summary, const node_t *node) {
    node = replacement_original(node);
    if (node != summary->function && node->vtbl->type == NODE_FUNCTION_OBJECT)
        return true;
    if (node->vtbl->type == NODE_FUNCTION_CALL
        && resolve_native_builtin(replacement_original(get_node_child(node, 0))) == &builtin_chr) {
        bool proven = false;
        for (const c_expression_proof_t *proof = summary->c_expressions; proof; proof = proof->next)
            if (proof->node == node && proof->constant
                && proof->constant->type == LATTICE_CHAR_CONSTANT)
                proven = scalar(((const char_constant_element_t *)proof->constant)->value);
        /* chr has no constant result proof in every analysis path. A proven
           integer argument still determines its full uint32 result exactly. */
        if (get_node_child_count(node) == 2) {
            const node_t *argument = replacement_original(get_node_child(node, 1));
            for (const c_expression_proof_t *proof = summary->c_expressions; proof;
                 proof = proof->next)
                if (proof->node == argument && proof->constant
                    && proof->constant->type == LATTICE_INTEGER_CONSTANT)
                    proven = scalar(
                        (uint32_t)((const integer_constant_element_t *)proof->constant)->value);
        }
        if (!proven)
            return false;
    }
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        if (!scalar_constructions(summary, get_node_child(node, i)))
            return false;
    return true;
}

static bool scalar_constants(const function_summary_t *summary) {
    for (const c_expression_proof_t *proof = summary->c_expressions; proof; proof = proof->next) {
        if (!proof->constant)
            continue;
        if (proof->constant->type == LATTICE_CHAR_CONSTANT
            && !scalar(((const char_constant_element_t *)proof->constant)->value))
            return false;
        if (proof->constant->type == LATTICE_STRING_CONSTANT) {
            string_view_t text = ((const string_constant_element_t *)proof->constant)->value;
            for (size_t i = 0; i < text.length; ++i)
                if (!scalar((uint32_t)text.data[i]))
                    return false;
        }
    }
    return true;
}

static void bridge(source_builder_t *builder) {
    add_static_source(builder, 0, U"#include \"module_abi.h\"");
    add_static_source(builder, 0, U"#include <string.h>");
    add_static_source(builder,
                      0,
                      U"/* The legacy types are internal lowering details, never exported. */");
    add_static_source(builder,
                      0,
                      U"static _Thread_local const goat_module_context_v1 *g_v1_context;");
    add_static_source(builder,
                      0,
                      U"static void *GOAT_NATIVE_CALL g_v1_allocate(void *state, size_t size) {");
    add_static_source(builder, 1, U"const goat_module_context_v1 *context = state;");
    add_static_source(builder,
                      1,
                      U"return context->services->allocate(context->state, (uint64_t)size);");
    add_static_source(builder, 0, U"}");
    add_static_source(
        builder,
        0,
        U"static void GOAT_NATIVE_CALL g_v1_deallocate(void *state, void *pointer) {");
    add_static_source(builder, 1, U"const goat_module_context_v1 *context = state;");
    add_static_source(builder, 1, U"context->services->deallocate(context->state, pointer);");
    add_static_source(builder, 0, U"}");
    add_static_source(builder,
                      0,
                      U"static void GOAT_NATIVE_CALL g_v1_deallocate_all(void *state) {");
    add_static_source(builder, 1, U"const goat_module_context_v1 *context = state;");
    add_static_source(builder, 1, U"context->services->deallocate_all(context->state);");
    add_static_source(builder, 0, U"}");
    add_static_source(builder, 0, U"static int GOAT_NATIVE_CALL g_v1_space(gchar_t value) {");
    add_static_source(builder,
                      1,
                      U"return g_v1_context->services->is_space((uint32_t)value) != 0;");
    add_static_source(builder, 0, U"}");
    add_static_source(builder, 0, U"static gchar_t GOAT_NATIVE_CALL g_v1_upper(gchar_t value) {");
    add_static_source(builder,
                      1,
                      U"return (gchar_t)g_v1_context->services->to_upper((uint32_t)value);");
    add_static_source(builder, 0, U"}");
    add_static_source(builder, 0, U"static gchar_t GOAT_NATIVE_CALL g_v1_lower(gchar_t value) {");
    add_static_source(builder,
                      1,
                      U"return (gchar_t)g_v1_context->services->to_lower((uint32_t)value);");
    add_static_source(builder, 0, U"}");
    add_static_source(builder,
                      0,
                      U"static uint32_t GOAT_NATIVE_CALL g_v1_exit(void *state, uint32_t count, "
                      U"uint32_t type, int64_t code) {");
    add_static_source(builder, 1, U"return goat_module_request_exit(state, count, type, code);");
    add_static_source(builder, 0, U"}");
    add_static_source(builder,
                      0,
                      U"static void GOAT_NATIVE_CALL g_v1_frame(void *state, uint32_t id) {");
    add_static_source(builder, 1, U"goat_module_report_frame(state, id);");
    add_static_source(builder, 0, U"}");
    add_static_source(builder,
                      0,
                      U"static uint32_t GOAT_NATIVE_CALL g_v1_begin_effect(void *state) {");
    add_static_source(builder, 1, U"return goat_module_begin_effect(state);");
    add_static_source(builder, 0, U"}");
    add_static_source(
        builder,
        0,
        U"static uint32_t GOAT_NATIVE_CALL g_v1_println_int(void *state, int64_t value) {");
    add_static_source(builder, 1, U"return goat_module_println_int(state, value);");
    add_static_source(builder, 0, U"}");
    add_static_source(builder,
                      0,
                      U"static uint32_t GOAT_NATIVE_CALL g_v1_poll_stop(void *state) {");
    add_static_source(builder, 1, U"return goat_module_poll_stop(state);");
    add_static_source(builder, 0, U"}");
    add_static_source(builder, 0, U"static const goat_native_services_v2_t g_v1_services = {");
    add_static_source(builder, 1, U"sizeof(goat_native_services_v2_t),");
    size_t service_count;
    const native_service_info_t *registry = native_service_registry(&service_count);
    for (size_t i = 0; i < service_count; ++i)
        add_source(builder, 1, U"%s,", registry[i].bridge);
    add_static_source(builder, 1, U"g_v1_poll_stop,");
    add_static_source(builder, 0, U"};");
    add_static_source(
        builder,
        0,
        U"static uint32_t g_v1_invoke(goat_native_adapter_v2_t adapter, uint32_t version,");
    add_static_source(builder, 1, U"const goat_module_context_v1 *context, uint32_t count,");
    add_static_source(builder,
                      1,
                      U"const goat_module_value_v1 *args, goat_module_value_v1 *result) {");
    add_static_source(builder,
                      1,
                      U"if (version != GOAT_MODULE_ABI_VERSION) return GOAT_MODULE_ABI_MISMATCH;");
    add_static_source(builder,
                      1,
                      U"if (!result || !context || !context->services || (count && !args)) return "
                      U"GOAT_MODULE_BAD_REQUEST;");
    add_static_source(builder, 1, U"const goat_module_services_v1 *services = context->services;");
    add_static_source(
        builder,
        1,
        U"if (!goat_module_has_required_services(services)) return GOAT_MODULE_BAD_REQUEST;");
    add_static_source(builder,
                      1,
                      U"if ((uint64_t)count * sizeof(goat_native_value_v2_t) > SIZE_MAX ||");
    add_static_source(builder,
                      2,
                      U"(uint64_t)count * sizeof(goat_native_string_view_v2_t) > SIZE_MAX) return "
                      U"GOAT_MODULE_BAD_REQUEST;");
    add_static_source(
        builder,
        1,
        U"goat_native_value_v2_t *values = count ? services->allocate(context->state, "
        U"(uint64_t)count * sizeof(*values)) : 0;");
    add_static_source(
        builder,
        1,
        U"goat_native_string_view_v2_t *strings = count ? services->allocate(context->state, "
        U"(uint64_t)count * sizeof(*strings)) : 0;");
    add_static_source(builder, 1, U"for (uint32_t i = 0; i < count; ++i) {");
    add_static_source(builder,
                      2,
                      U"values[i] = (goat_native_value_v2_t){0}; values[i].type = args[i].tag;");
    add_static_source(builder, 2, U"if (args[i].reserved) return GOAT_MODULE_BAD_REQUEST;");
    add_static_source(builder, 2, U"switch (args[i].tag) {");
    add_static_source(
        builder,
        3,
        U"case GOAT_MODULE_NULL: if (args[i].payload) return GOAT_MODULE_BAD_REQUEST; "
        U"values[i].type = GOAT_NATIVE_NULL; break;");
    add_static_source(
        builder,
        3,
        U"case GOAT_MODULE_INTEGER: memcpy(&values[i].value.integer, &args[i].payload, 8); break;");
    add_static_source(
        builder,
        3,
        U"case GOAT_MODULE_REAL: memcpy(&values[i].value.real, &args[i].payload, 8); break;");
    add_static_source(
        builder,
        3,
        U"case GOAT_MODULE_BOOLEAN: if (args[i].payload > 1) return GOAT_MODULE_BAD_REQUEST; "
        U"values[i].value.boolean = (uint32_t)args[i].payload; break;");
    add_static_source(
        builder,
        3,
        U"case GOAT_MODULE_CHARACTER: if (args[i].payload > 0x10ffff || "
        U"(args[i].payload >= 0xd800 && args[i].payload <= 0xdfff)) return "
        U"GOAT_MODULE_BAD_REQUEST; values[i].value.character = (uint32_t)args[i].payload; break;");
    add_static_source(builder, 3, U"case GOAT_MODULE_STRING: {");
    add_static_source(builder,
                      4,
                      U"if (!args[i].payload || args[i].payload > UINTPTR_MAX || args[i].payload % "
                      U"8) return GOAT_MODULE_BAD_REQUEST;");
    add_static_source(
        builder,
        4,
        U"const goat_module_string_v1 *view = (const void *)(uintptr_t)args[i].payload;");
    add_static_source(builder,
                      4,
                      U"if ((!view->data && view->length) || view->length > "
                      U"GOAT_NATIVE_STRING_MAX) return GOAT_MODULE_BAD_REQUEST;");
    add_static_source(builder, 0, U"#if UINTPTR_MAX == UINT32_MAX");
    add_static_source(builder, 4, U"if (view->reserved) return GOAT_MODULE_BAD_REQUEST;");
    add_static_source(builder, 0, U"#endif");
    add_static_source(builder,
                      4,
                      U"if (view->length && (uintptr_t)view->data % _Alignof(uint32_t)) return "
                      U"GOAT_MODULE_BAD_REQUEST;");
    add_static_source(
        builder,
        4,
        U"for (size_t j = 0; j < view->length; ++j) if (view->data[j] > 0x10ffff || (view->data[j] "
        U">= 0xd800 && view->data[j] <= 0xdfff)) return GOAT_MODULE_BAD_REQUEST;");
    add_static_source(builder,
                      4,
                      U"strings[i] = (goat_native_string_view_v2_t){(const gchar_t *)view->data, "
                      U"(size_t)view->length};");
    add_static_source(builder, 4, U"values[i].value.string = strings + i; break;");
    add_static_source(builder, 3, U"}");
    add_static_source(builder, 3, U"default: return GOAT_MODULE_BAD_REQUEST;");
    add_static_source(builder, 2, U"}");
    add_static_source(builder, 1, U"}");
    add_static_source(builder,
                      1,
                      U"goat_native_context_v2_t lowered = {&g_v1_services, (void *)context};");
    add_static_source(
        builder,
        1,
        U"const goat_module_context_v1 *previous = g_v1_context; g_v1_context = context;");
    add_static_source(builder, 1, U"goat_native_value_v2_t value = {0};");
    add_static_source(
        builder,
        1,
        U"uint32_t status = adapter(&lowered, GOAT_NATIVE_ABI_VERSION, count, values, &value);");
    add_static_source(builder, 1, U"g_v1_context = previous;");
    add_static_source(builder,
                      1,
                      U"services->deallocate(context->state, values); "
                      U"services->deallocate(context->state, strings);");
    add_static_source(builder, 1, U"if (status) return status;");
    add_static_source(builder, 1, U"goat_module_value_v1 output = {value.type, 0, 0};");
    add_static_source(builder, 1, U"switch (value.type) {");
    add_static_source(builder, 2, U"case GOAT_NATIVE_NULL: output.tag = GOAT_MODULE_NULL; break;");
    add_static_source(
        builder,
        2,
        U"case GOAT_NATIVE_I64: memcpy(&output.payload, &value.value.integer, 8); break;");
    add_static_source(
        builder,
        2,
        U"case GOAT_NATIVE_F64: memcpy(&output.payload, &value.value.real, 8); break;");
    add_static_source(builder,
                      2,
                      U"case GOAT_NATIVE_BOOL: output.payload = value.value.boolean; break;");
    add_static_source(builder,
                      2,
                      U"case GOAT_NATIVE_CHAR: output.payload = value.value.character; break;");
    add_static_source(builder, 2, U"case GOAT_NATIVE_STRING: {");
    add_static_source(
        builder,
        3,
        U"goat_module_string_v1 *view = services->allocate(context->state, sizeof(*view));");
    add_static_source(builder,
                      3,
                      U"*view = (goat_module_string_v1){0}; view->data = (const uint32_t "
                      U"*)value.value.string->data;");
    add_static_source(
        builder,
        3,
        U"view->length = value.value.string->length; output.payload = (uintptr_t)view; break;");
    add_static_source(builder, 2, U"}");
    add_static_source(builder, 2, U"default: return GOAT_MODULE_EXTERNAL_ERROR;");
    add_static_source(builder, 1, U"}");
    add_static_source(builder, 1, U"*result = output;");
    add_static_source(builder, 1, U"return GOAT_MODULE_SUCCESS;");
    add_static_source(builder, 0, U"}");
}

static const char *dependency_kind(const lattice_element_t *type) {
    switch (function_summary_type(type)->type) {
        case LATTICE_NULL:
            return "null";
        case LATTICE_BOOLEAN:
            return "boolean";
        case LATTICE_INTEGER:
            return "integer";
        case LATTICE_REAL:
            return "real";
        case LATTICE_CHAR:
            return "character";
        case LATTICE_STRING:
            return "string";
        default:
            return NULL;
    }
}

static yyjson_mut_val *
dependency_arguments(yyjson_mut_doc *doc, const lattice_element_t *const *types, size_t count) {
    yyjson_mut_val *args = yyjson_mut_arr(doc);
    for (size_t i = 0; i < count; ++i) {
        const char *type = dependency_kind(types[i]);
        if (!type)
            return NULL;
        yyjson_mut_arr_add_str(doc, args, type);
    }
    return args;
}

/* A forwarding adapter has no local side effects. Its proof comes from
 * resolved syntax plus runtime guards, never from promoting the optimizer's
 * observations of an import into purity facts. */
enum {
    MAX_FORWARD_ARGUMENTS = 32
};

typedef struct {
    const imported_function_t *target;
    const yyjson_val *facade;
    const lattice_element_t *result;
    const lattice_element_t *types[MAX_FORWARD_ARGUMENTS];
    size_t indexes[MAX_FORWARD_ARGUMENTS], count;
    string_view_t member, caller_receiver;
    uint32_t specialization;
} module_forward_t;

static const node_t *strip_parentheses(const node_t *node) {
    node = replacement_original(node);
    while (node && node->vtbl->type == NODE_EXPRESSION_PARENTHESIZED)
        node = replacement_original(get_node_child(node, 0));
    return node;
}

/* Consume only the preceding straight-line local declarations, in reverse
 * evaluation order. Resolved identity excludes shadows; exhausting the prefix
 * excludes unrelated effects and reads of bindings before their initialization. */
static const node_t *
forward_local_initializer(const node_t *node, const node_t *body, size_t *prefix) {
    node = strip_parentheses(node);
    while (*prefix && node && node->vtbl->type == NODE_VARIABLE) {
        const variable_t *use = (const variable_t *)node;
        if (use->dynamic_lookup || !use->declarator || use->declarator->lazy)
            break;
        const node_t *statement = replacement_original(get_node_child(body, *prefix - 1));
        if (!statement || statement->vtbl->type != NODE_CONSTANT_DECLARATION
            || get_node_child_count(statement) != 1
            || get_node_child(statement, 0) != &use->declarator->base)
            break;
        --*prefix;
        node = strip_parentheses(get_node_child(&use->declarator->base, 0));
    }
    return node;
}

/* File aliases may be reserved but uninitialized when a hoisted caller
 * runs. Recover identity only; the loader must verify the live cell. */
static const node_t *
forward_file_initializer(const node_t *node, const node_t *unit, string_view_t *receiver) {
    if (!node || node->vtbl->type != NODE_VARIABLE)
        return NULL;
    const variable_t *use = (const variable_t *)node;
    const declarator_t *binding = use->declarator;
    if (use->dynamic_lookup || !binding || binding == get_builtin_declarator() || binding->lazy
        || binding->base.vtbl->type != NODE_CONSTANT_DECLARATOR || !binding->base.parent
        || binding->base.parent->parent != unit || !binding->name.length
        || binding->name.length > 255)
        return NULL;
    const node_t *initializer = strip_parentheses(get_node_child(&binding->base, 0));
    if (!get_module_import_interface(initializer))
        return NULL;
    *receiver = binding->name;
    return initializer;
}

/* A matching summary permits generation of a guarded candidate only.
 * The loaded provider body and all live facade cells are checked at entry. */
static bool facade_candidate(const module_forward_t *forward) {
    const char *result = dependency_kind(forward->result);
    if (!result)
        return false;
    size_t i, max;
    yyjson_val *summary;
    yyjson_arr_foreach(
        yyjson_obj_get(yyjson_obj_get(forward->target->record, "analysis"), "summaries"),
        i,
        max,
        summary) {
        if (!yyjson_is_true(yyjson_obj_get(summary, "receiverIndependent"))
            || !yyjson_equals_str(yyjson_obj_get(yyjson_obj_get(summary, "result"), "type"),
                                  result))
            continue;
        const yyjson_val *arguments = yyjson_obj_get(yyjson_obj_get(summary, "when"), "arguments");
        if (yyjson_arr_size(arguments) != forward->count)
            continue;
        size_t j = 0;
        while (j < forward->count
               && yyjson_equals_str(yyjson_obj_get(yyjson_arr_get(arguments, j), "type"),
                                    dependency_kind(forward->types[j])))
            ++j;
        if (j == forward->count)
            return true;
    }
    return false;
}

static bool
prove_forward(arena_t *arena, const function_summary_t *summary, module_forward_t *out) {
    const node_t *declarator = summary->function->parent;
    const node_t *statement = declarator ? declarator->parent : NULL;
    const node_t *unit = statement ? statement->parent : NULL;
    /* A direct file-level declaration starts without object/private grants.
       Do not generalize this proof to functions created inside other scopes. */
    if (!declarator || declarator->vtbl->type != NODE_CONSTANT_DECLARATOR
        || ((const declarator_t *)declarator)->lazy || !unit || unit->parent)
        return false;
    const node_t *body = get_node_child(summary->function, 1);
    if (!summary->function->bytecode_function_id || summary->parameter_count > MAX_FORWARD_ARGUMENTS
        || !get_node_child_count(body))
        return false;
    size_t prefix = get_node_child_count(body) - 1;
    const node_t *ret = replacement_original(get_node_child(body, prefix));
    if (ret->vtbl->type != NODE_RETURN || get_node_child_count(ret) != 1)
        return false;
    const node_t *site = strip_parentheses(get_node_child(ret, 0));
    if (!site || site->vtbl->type != NODE_FUNCTION_CALL)
        return false;
    size_t count = get_node_child_count(site) - 1;
    const node_t *member = strip_parentheses(get_node_child(site, 0));
    if (!member || member->vtbl->type != NODE_MEMBER_ACCESS || count > MAX_FORWARD_ARGUMENTS)
        return false;
    const node_t *receiver = forward_local_initializer(get_node_child(member, 0), body, &prefix);
    string_view_t caller_receiver = {0};
    if (!prefix && receiver && receiver->vtbl->type == NODE_VARIABLE)
        receiver = forward_file_initializer(receiver, unit, &caller_receiver);
    const module_interface_t *interface = get_module_import_interface(receiver);
    if (!interface || prefix)
        return false; /* Unproved captures and unrelated statements stay in the VM. */
    string_view_t name = ((const member_access_t *)member)->name;
    if (!name.length || name.length > 255)
        return false;
    const lattice_element_t *scope = make_module_scope_element(arena, interface);
    const lattice_element_t *value = module_interface_member_at(scope, name, arena, site);
    if (value->type != LATTICE_KNOWN_FUNCTION)
        return false;
    const imported_function_t *target = ((const known_function_element_t *)value)->imported;
    if (!target)
        return false;
    const yyjson_val *facade = NULL;
    if (target->owner_metadata != interface->metadata) {
        size_t length;
        char *utf8 = encode_utf8_view(name, &length);
        const yyjson_val *export =
            yyjson_obj_getn(yyjson_obj_get(interface->metadata, "externals"), utf8, length);
        FREE(utf8);
        if (!yyjson_obj_get(export, "reexportHop"))
            return false;
        facade = interface->metadata;
    }
    *out = (module_forward_t){.target = target,
                              .facade = facade,
                              .count = count,
                              .member = name,
                              .caller_receiver = caller_receiver};
    const node_t *parameters = get_node_child(summary->function, 0);
    for (size_t j = 0; j < summary->parameter_count; ++j) {
        const char *type = dependency_kind(summary->parameter_types[j]);
        if (!type || !strcmp(type, "null"))
            return false; /* Current adapters require all projected scalar arguments. */
    }
    for (size_t i = 0; i < count; ++i) {
        const node_t *arg = strip_parentheses(get_node_child(site, i + 1));
        if (!arg || arg->vtbl->type != NODE_VARIABLE || ((const variable_t *)arg)->dynamic_lookup)
            return false;
        const declarator_t *variable = ((const variable_t *)arg)->declarator;
        if (!variable)
            return false;
        size_t j = 0;
        while (j < summary->parameter_count && get_node_child(parameters, j) != &variable->base)
            ++j;
        if (j == summary->parameter_count)
            return false;
        out->indexes[i] = j;
        out->types[i] = summary->parameter_types[j];
    }
    abstract_state_t *state = create_abstract_state(arena);
    uint32_t effects = FUNCTION_EFFECT_UNKNOWN;
    out->result =
        function_summary_type(interpret_imported_call(target, out->types, count, state, &effects));
    destroy_abstract_state(state);
    return !(effects & ~(uint32_t)FUNCTION_EFFECT_OUTPUT) && dependency_kind(out->result)
           && (!out->facade || facade_candidate(out))
           && imported_native_signature(target,
                                        out->types,
                                        count,
                                        out->result,
                                        &out->specialization);
}

static void emit_forward(source_builder_t *builder,
                         size_t id,
                         const function_summary_t *summary,
                         const module_forward_t *forward) {
    add_source(builder, 0, U"GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL goat_fn_%zu_v2(", id);
    add_static_source(builder, 1, U"const goat_module_context_v1 *context, uint32_t version,");
    add_static_source(builder, 1, U"uint32_t count, const goat_module_value_v1 *arguments,");
    add_static_source(builder, 1, U"goat_module_value_v1 *result) {");
    add_static_source(builder,
                      1,
                      U"const goat_module_import_table *links = goat_module_imports(context);");
    add_static_source(builder,
                      1,
                      U"if (version != GOAT_MODULE_ABI_VERSION || !result || !links ||");
    add_static_source(builder, 2, U"links->count != 1 || !links->slots || !links->slots[0] ||");
    add_static_source(
        builder,
        2,
        U"!links->slots[0]->adapter || !goat_module_has_required_services(context->services))");
    add_static_source(builder, 2, U"return GOAT_MODULE_ABI_MISMATCH;");
    if (summary->parameter_count)
        add_source(builder,
                   1,
                   U"if (!arguments || count < %zu) return GOAT_MODULE_BAD_REQUEST;",
                   summary->parameter_count);
    else
        add_static_source(builder, 1, U"(void)count; (void)arguments;");
    if (forward->count) {
        add_static_source(builder, 1, U"/* Values are projected in Goat argument order. */");
        add_static_source(builder, 1, U"const goat_module_value_v1 projected[] = {");
        for (size_t i = 0; i < forward->count; ++i)
            add_source(builder, 2, U"arguments[%zu],", forward->indexes[i]);
        add_static_source(builder, 1, U"};");
    }
    add_static_source(builder, 1, U"goat_module_services_v1 services = *context->services;");
    add_static_source(builder, 1, U"services.imports = links->slots[0];");
    add_static_source(
        builder,
        1,
        U"/* A provider's module-local frame IDs cannot be decoded in this caller. */");
    add_static_source(builder, 1, U"services.report_frame = NULL;");
    add_static_source(builder, 1, U"goat_module_context_v1 callee = {&services, context->state};");
    add_source(builder,
               1,
               U"uint32_t status = services.imports->adapter(&callee, version, %zu, %s, result);",
               forward->count,
               forward->count ? U"projected" : U"NULL");
    add_static_source(
        builder,
        1,
        U"/* Callee retry permission is not permission to replay the outer invocation. */");
    add_static_source(
        builder,
        1,
        U"return status == GOAT_MODULE_PURE_RETRY ? GOAT_MODULE_RESOURCE_LIMIT : status;");
    add_static_source(builder, 0, U"}");
}

static yyjson_mut_val *
scalar_signature(yyjson_mut_doc *doc, yyjson_mut_val *args, const lattice_element_t *result) {
    yyjson_mut_val *signature = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_str(doc, signature, "id", "goat.adapter.v2");
    yyjson_mut_obj_add_val(doc, signature, "arguments", args);
    yyjson_mut_obj_add_str(doc, signature, "result", dependency_kind(result));
    return signature;
}

static const gchar_t *abi_tag(const lattice_element_t *value) {
    switch (receiver_scalar_kind(value)) {
        case LATTICE_INTEGER:
            return U"GOAT_MODULE_INTEGER";
        case LATTICE_REAL:
            return U"GOAT_MODULE_REAL";
        case LATTICE_BOOLEAN:
            return U"GOAT_MODULE_BOOLEAN";
        case LATTICE_CHAR:
            return U"GOAT_MODULE_CHARACTER";
        default:
            abort(); /* The planner rejects unsupported kinds. */
    }
}

static void emit_import_site(source_builder_t *builder,
                             size_t indent,
                             const import_call_site_t *site,
                             size_t index,
                             bool returns) {
    add_static_source(builder, indent, U"{");
    ++indent;
    if (site->count) {
        add_static_source(builder, indent, U"const goat_module_value_v1 projected[] = {");
        for (size_t i = 0; i < site->count; ++i)
            add_source(builder, indent + 1, U"arguments[%zu],", site->indexes[i]);
        add_static_source(builder, indent, U"};");
    }
    add_static_source(builder, indent, U"goat_module_services_v1 services = *context->services;");
    add_source(builder, indent, U"services.imports = links->slots[%zu];", index);
    add_static_source(builder,
                      indent,
                      U"/* The provider's local frame numbers do not belong to this caller. */");
    add_static_source(builder, indent, U"services.report_frame = NULL;");
    add_static_source(builder,
                      indent,
                      U"goat_module_context_v1 callee = {&services, context->state};");
    add_static_source(builder, indent, U"goat_module_value_v1 value = {0};");
    add_source(builder,
               indent,
               U"uint32_t status = services.imports->adapter(&callee, version, %zu, %s, &value);",
               site->count,
               site->count ? U"projected" : U"NULL");
    add_static_source(builder,
                      indent,
                      U"/* A nested retry never grants permission to replay the caller. */");
    add_static_source(builder,
                      indent,
                      U"if (status == GOAT_MODULE_PURE_RETRY) return GOAT_MODULE_RESOURCE_LIMIT;");
    add_static_source(builder, indent, U"if (status != GOAT_MODULE_SUCCESS) return status;");
    add_source(builder,
               indent,
               U"if (value.tag != %s || value.reserved) return GOAT_MODULE_ABI_MISMATCH;",
               abi_tag(site->result));
    if (receiver_scalar_kind(site->result) == LATTICE_BOOLEAN)
        add_static_source(builder,
                          indent,
                          U"if (value.payload > 1) return GOAT_MODULE_ABI_MISMATCH;");
    if (receiver_scalar_kind(site->result) == LATTICE_CHAR)
        add_static_source(builder,
                          indent,
                          U"if (value.payload > 0x10ffff || (value.payload >= 0xd800 && "
                          U"value.payload <= 0xdfff)) return GOAT_MODULE_ABI_MISMATCH;");
    if (returns) {
        add_static_source(builder, indent, U"*result = value;");
        add_static_source(builder, indent, U"return GOAT_MODULE_SUCCESS;");
    }
    add_static_source(builder, indent - 1, U"}");
}

static void emit_local_helper_site(source_builder_t *builder,
                                   size_t indent,
                                   size_t id,
                                   size_t activation,
                                   uint32_t function_id,
                                   bool returns) {
    add_static_source(builder, indent++, U"{");
    add_static_source(builder, indent, U"goat_module_value_v1 local = {0};");
    add_source(
        builder,
        indent,
        U"uint32_t status = goat_fn_%zu_local_%zu(context, version, arguments, links, &local);",
        id,
        activation);
    add_static_source(builder, indent, U"if (status != GOAT_MODULE_SUCCESS) {");
    add_source(builder,
               indent + 1,
               U"goat_module_report_frame(context, UINT32_C(%u));",
               function_id);
    add_static_source(builder, indent + 1, U"return status;");
    add_static_source(builder, indent, U"}");
    if (returns) {
        add_static_source(builder, indent, U"*result = local;");
        add_static_source(builder, indent, U"return GOAT_MODULE_SUCCESS;");
    }
    add_static_source(builder, indent - 1, U"}");
}

static void emit_planned_body(source_builder_t *builder,
                              size_t indent,
                              const node_t *node,
                              const import_call_plan_t *plan,
                              size_t id,
                              size_t activation,
                              size_t *cursor) {
    node = replacement_original(node);
    switch (node->vtbl->type) {
        case NODE_FUNCTION_BODY:
        case NODE_STATEMENT_LIST:
            for (size_t i = 0; i < get_node_child_count(node); ++i)
                emit_planned_body(builder,
                                  indent,
                                  get_node_child(node, i),
                                  plan,
                                  id,
                                  activation,
                                  cursor);
            return;
        case NODE_IF_ELSE: {
            const import_helper_call_t *helper =
                activation == SIZE_MAX ? NULL : plan->helpers + activation;
            const node_t *parameters =
                get_node_child(helper ? helper->function : plan->caller->function, 0);
            const node_t *cond = strip_parentheses(get_node_child(node, 0));
            const declarator_t *binding = ((const variable_t *)cond)->declarator;
            size_t index = 0;
            while (get_node_child(parameters, index) != &binding->base)
                ++index; /* Exact formal identity was established by the planner. */
            add_source(builder,
                       indent,
                       U"if (arguments[%zu].payload) {",
                       helper ? helper->indexes[index] : index);
            emit_planned_body(builder,
                              indent + 1,
                              get_node_child(node, 1),
                              plan,
                              id,
                              activation,
                              cursor);
            if (get_node_child_count(node) == 3) {
                add_static_source(builder, indent, U"} else {");
                emit_planned_body(builder,
                                  indent + 1,
                                  get_node_child(node, 2),
                                  plan,
                                  id,
                                  activation,
                                  cursor);
            }
            add_static_source(builder, indent, U"}");
            return;
        }
        case NODE_RETURN:
        case NODE_STATEMENT_EXPRESSION: {
            const node_t *child = strip_parentheses(get_node_child(node, 0));
            if (child->vtbl->type == NODE_STATEMENT_LIST) {
                emit_planned_body(builder, indent, child, plan, id, activation, cursor);
                return;
            }
            for (size_t i = 0; i < plan->helper_count; ++i) {
                const import_helper_call_t *helper = plan->helpers + i;
                if (helper->parent != activation || helper->site != child)
                    continue;
                if (helper->first_import != *cursor)
                    abort(); /* The helper owns exactly the slots collected for its body. */
                emit_local_helper_site(builder,
                                       indent,
                                       id,
                                       i,
                                       helper->function->bytecode_function_id,
                                       node->vtbl->type == NODE_RETURN);
                *cursor += helper->import_count;
                return;
            }
            if (*cursor >= plan->count || plan->sites[*cursor].site != child)
                abort(); /* Emitter traversal must agree with the proof's slot order. */
            emit_import_site(builder,
                             indent,
                             plan->sites + *cursor,
                             *cursor,
                             node->vtbl->type == NODE_RETURN);
            ++*cursor;
            return;
        }
        default:
            abort();
    }
}

static void emit_local_helper_definitions(source_builder_t *builder,
                                          size_t id,
                                          const import_call_plan_t *plan) {
    /* Parent activations precede their children in the plan. Emit in reverse
       order so all calls remain static C calls rather than new ABI exports. */
    for (size_t n = plan->helper_count; n; --n) {
        size_t activation = n - 1;
        const import_helper_call_t *helper = plan->helpers + activation;
        add_source(builder, 0, U"static uint32_t goat_fn_%zu_local_%zu(", id, activation);
        add_static_source(builder, 1, U"const goat_module_context_v1 *context, uint32_t version,");
        add_static_source(builder, 1, U"const goat_module_value_v1 *arguments,");
        add_static_source(builder, 1, U"const goat_module_import_table *links,");
        add_static_source(builder, 1, U"goat_module_value_v1 *result) {");
        add_static_source(builder, 1, U"(void)arguments;");
        size_t cursor = helper->first_import;
        emit_planned_body(builder,
                          1,
                          get_node_child(helper->function, 1),
                          plan,
                          id,
                          activation,
                          &cursor);
        if (cursor != helper->first_import + helper->import_count)
            abort();
        add_static_source(builder, 0, U"}");
    }
}

static void
emit_ordinary_import_adapter(source_builder_t *builder, size_t id, const import_call_plan_t *plan) {
    emit_local_helper_definitions(builder, id, plan);
    add_source(builder, 0, U"GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL goat_fn_%zu_v2(", id);
    add_static_source(builder, 1, U"const goat_module_context_v1 *context, uint32_t version,");
    add_static_source(builder, 1, U"uint32_t count, const goat_module_value_v1 *arguments,");
    add_static_source(builder, 1, U"goat_module_value_v1 *result) {");
    add_static_source(builder,
                      1,
                      U"const goat_module_import_table *links = goat_module_imports(context);");
    add_source(
        builder,
        1,
        U"if (version != GOAT_MODULE_ABI_VERSION || !result || !links || links->count != %zu ||",
        plan->count);
    add_static_source(builder,
                      2,
                      U"!links->slots || !goat_module_has_required_services(context->services))");
    add_static_source(builder, 2, U"return GOAT_MODULE_ABI_MISMATCH;");
    /* Validate every planned slot before effects even when its branch is not taken. */
    add_source(builder, 1, U"for (size_t i = 0; i < %zu; ++i)", plan->count);
    add_static_source(
        builder,
        2,
        U"if (!links->slots[i] || !links->slots[i]->adapter) return GOAT_MODULE_ABI_MISMATCH;");
    if (!plan->caller->parameter_count)
        add_static_source(builder, 1, U"(void)count; (void)arguments;");
    else
        add_source(builder,
                   1,
                   U"if (!arguments || count < %zu) return GOAT_MODULE_BAD_REQUEST;",
                   plan->caller->parameter_count);
    for (size_t i = 0; i < plan->caller->parameter_count; ++i)
        add_source(builder,
                   1,
                   U"if (arguments[%zu].tag != %s) return GOAT_MODULE_BAD_REQUEST;",
                   i,
                   abi_tag(plan->caller->parameter_types[i]));
    size_t cursor = 0;
    emit_planned_body(builder,
                      1,
                      get_node_child(plan->caller->function, 1),
                      plan,
                      id,
                      SIZE_MAX,
                      &cursor);
    if (cursor != plan->count)
        abort();
    add_static_source(builder, 0, U"}");
}

static void append_plan_slot(yyjson_mut_doc *doc,
                             yyjson_mut_val *slots,
                             const imported_function_t *target,
                             uint32_t specialization,
                             const lattice_element_t *const *types,
                             size_t count,
                             const lattice_element_t *result,
                             string_view_t member) {
    yyjson_mut_val *slot = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_uint(doc, slot, "slot", yyjson_mut_arr_size(slots));
    yyjson_mut_obj_add_strcpy(doc, slot, "module", target->module);
    yyjson_mut_obj_add_strcpy(doc, slot, "version", target->version);
    yyjson_mut_obj_add_uint(doc, slot, "functionId", target->function_id);
    yyjson_mut_obj_add_uint(doc, slot, "specializationId", specialization);
    yyjson_mut_obj_add_uint(doc, slot, "serviceAbi", GOAT_MODULE_ABI_VERSION);
    yyjson_mut_obj_add_val(doc,
                           slot,
                           "signature",
                           scalar_signature(doc, dependency_arguments(doc, types, count), result));
    size_t length;
    char *utf8 = encode_utf8_view(member, &length);
    yyjson_mut_obj_add_strncpy(doc, slot, "member", utf8, length);
    FREE(utf8);
    yyjson_mut_arr_append(slots, slot);
}

static bool has_resolved_import(const node_t *node) {
    if (!node || !node->vtbl)
        return false;
    node = replacement_original(node);
    if (get_module_import_interface(node))
        return true;
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        if (has_resolved_import(get_node_child(node, i)))
            return true;
    return false;
}

/** @brief Retain the established import-forward contract and admission rule. */
static bool find_forward_plan(arena_t *arena,
                              const function_summary_t *s,
                              bool allow_helpers,
                              module_forward_t *forward,
                              const import_call_plan_t **ordinary) {
    *ordinary = NULL;
    if (prove_forward(arena, s, forward))
        return true;
    if (!s->function->bytecode_function_id)
        return false;
    *ordinary = plan_direct_import_calls(arena, s);
    if (!*ordinary && allow_helpers)
        *ordinary = plan_import_helper_graph(arena, s);
    if (!*ordinary)
        return false;
    for (size_t i = 0; i < (*ordinary)->helper_count; ++i)
        if (!(*ordinary)->helpers[i].function->bytecode_function_id)
            return false;
    return true;
}

static void add_forward_plans(arena_t *arena,
                              const node_t *node,
                              source_builder_t *builder,
                              yyjson_mut_doc *spec_doc,
                              yyjson_mut_val *specs,
                              yyjson_mut_doc *plan_doc,
                              yyjson_mut_val *plans,
                              size_t *next_id,
                              bool allow_helpers) {
    node = replacement_original(node);
    if (node->vtbl->type == NODE_FUNCTION_OBJECT) {
        const function_summary_set_t *set = get_function_summaries(node);
        for (const function_summary_t *s = set ? set->head : NULL; s; s = s->next) {
            module_forward_t forward;
            const import_call_plan_t *ordinary = NULL;
            if (!find_forward_plan(arena, s, allow_helpers, &forward, &ordinary))
                continue;
            yyjson_mut_val *types =
                dependency_arguments(spec_doc, s->parameter_types, s->parameter_count);
            if (!types)
                continue; /* The existing import-plan wire grammar remains scalar-only. */
            bool already_exported = false;
            for (size_t i = 0; i < yyjson_mut_arr_size(specs); ++i) {
                yyjson_mut_val *old = yyjson_mut_arr_get(specs, i);
                yyjson_mut_val *when = yyjson_mut_obj_get(old, "when");
                already_exported |=
                    yyjson_mut_get_uint(yyjson_mut_obj_get(old, "functionId"))
                        == node->bytecode_function_id
                    && yyjson_mut_equals(yyjson_mut_obj_get(when, "argumentTypes"), types);
            }
            if (already_exported)
                continue;
            const size_t id = ++*next_id;
            char symbol[64];
            snprintf(symbol, sizeof(symbol), "goat_fn_%zu_v2", id);
            yyjson_mut_val *spec = yyjson_mut_obj(spec_doc), *when = yyjson_mut_obj(spec_doc);
            yyjson_mut_obj_add_uint(spec_doc, spec, "specializationId", id);
            yyjson_mut_obj_add_uint(spec_doc, spec, "functionId", node->bytecode_function_id);
            yyjson_mut_obj_add_strcpy(spec_doc, spec, "symbol", symbol);
            yyjson_mut_obj_add_val(
                spec_doc,
                spec,
                "signature",
                scalar_signature(spec_doc, types, ordinary ? ordinary->result : forward.result));
            yyjson_mut_obj_add_val(spec_doc,
                                   when,
                                   "argumentTypes",
                                   yyjson_mut_val_mut_copy(spec_doc, types));
            yyjson_mut_obj_add_val(spec_doc, spec, "when", when);
            yyjson_mut_arr_append(specs, spec);
            yyjson_mut_val *plan = yyjson_mut_obj(plan_doc), *slots = yyjson_mut_arr(plan_doc),
                           *slot = yyjson_mut_obj(plan_doc);
            yyjson_mut_obj_add_uint(plan_doc, plan, "functionId", node->bytecode_function_id);
            yyjson_mut_obj_add_val(
                plan_doc,
                plan,
                "argumentTypes",
                dependency_arguments(plan_doc, s->parameter_types, s->parameter_count));
            yyjson_mut_obj_add_val(plan_doc, plan, "slots", slots);
            if (ordinary) {
                if (ordinary->helper_count)
                    yyjson_mut_obj_add_bool(plan_doc, plan, "requiresLocalHelpers", true);
                for (size_t i = 0; i < ordinary->count; ++i) {
                    const import_call_site_t *site = ordinary->sites + i;
                    append_plan_slot(plan_doc,
                                     slots,
                                     site->target,
                                     site->specialization,
                                     site->types,
                                     site->count,
                                     site->result,
                                     site->member);
                }
                yyjson_mut_arr_append(plans, plan);
                emit_ordinary_import_adapter(builder, id, ordinary);
                continue;
            }
            yyjson_mut_obj_add_uint(plan_doc, slot, "slot", 0);
            yyjson_mut_obj_add_strcpy(plan_doc, slot, "module", forward.target->module);
            yyjson_mut_obj_add_strcpy(plan_doc, slot, "version", forward.target->version);
            yyjson_mut_obj_add_uint(plan_doc, slot, "functionId", forward.target->function_id);
            yyjson_mut_obj_add_uint(plan_doc, slot, "specializationId", forward.specialization);
            yyjson_mut_obj_add_uint(plan_doc, slot, "serviceAbi", GOAT_MODULE_ABI_VERSION);
            yyjson_mut_obj_add_val(
                plan_doc,
                slot,
                "signature",
                scalar_signature(plan_doc,
                                 dependency_arguments(plan_doc, forward.types, forward.count),
                                 forward.result));
            size_t length;
            char *member = encode_utf8_view(forward.member, &length);
            yyjson_mut_obj_add_strncpy(plan_doc, slot, "member", member, length);
            if (forward.facade) {
                yyjson_mut_val *facade = yyjson_mut_obj(plan_doc);
                yyjson_mut_obj_add_strcpy(plan_doc,
                                          facade,
                                          "module",
                                          yyjson_get_str(yyjson_obj_get(forward.facade, "name")));
                yyjson_mut_obj_add_strcpy(
                    plan_doc,
                    facade,
                    "version",
                    yyjson_get_str(yyjson_obj_get(forward.facade, "version")));
                yyjson_mut_obj_add_strncpy(plan_doc, facade, "member", member, length);
                yyjson_mut_obj_add_val(plan_doc, slot, "facade", facade);
            }
            FREE(member);
            if (forward.caller_receiver.length) {
                char *receiver = encode_utf8_view(forward.caller_receiver, &length);
                yyjson_mut_obj_add_strncpy(plan_doc, slot, "callerReceiver", receiver, length);
                FREE(receiver);
            }
            yyjson_mut_arr_append(slots, slot);
            yyjson_mut_arr_append(plans, plan);
            emit_forward(builder, id, s, &forward);
        }
    }
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        add_forward_plans(arena,
                          get_node_child(node, i),
                          builder,
                          spec_doc,
                          specs,
                          plan_doc,
                          plans,
                          next_id,
                          allow_helpers);
}

static void
collect_import_requirements(yyjson_mut_doc *doc, yyjson_mut_val *plans, const node_t *node) {
    node = replacement_original(node);
    if (node->vtbl->type == NODE_FUNCTION_OBJECT && node->bytecode_function_id) {
        const function_summary_set_t *set = get_function_summaries(node);
        for (const function_summary_t *summary = set ? set->head : NULL; summary;
             summary = summary->next) {
            if (!summary->dependency_edges)
                continue;
            yyjson_mut_val *arguments =
                dependency_arguments(doc, summary->parameter_types, summary->parameter_count);
            if (!arguments)
                continue;
            bool exists = false;
            for (size_t i = 0; i < yyjson_mut_arr_size(plans); ++i) {
                yyjson_mut_val *plan = yyjson_mut_arr_get(plans, i);
                exists |=
                    yyjson_mut_get_uint(yyjson_mut_obj_get(plan, "functionId"))
                        == node->bytecode_function_id
                    && yyjson_mut_equals(yyjson_mut_obj_get(plan, "argumentTypes"), arguments);
            }
            if (exists)
                continue; /* Adapter plans take precedence over report-only observations. */
            yyjson_mut_val *slots = yyjson_mut_arr(doc);
            for (const function_call_edge_t *edge = summary->dependency_edges; edge;
                 edge = edge->next) {
                const imported_call_dependency_t *dep = edge->imported;
                if (!dep || !dep->has_native_signature)
                    continue;
                yyjson_mut_val *types =
                    dependency_arguments(doc, dep->argument_types, dep->argument_count);
                const char *result = dependency_kind(dep->result_type);
                if (!types || !result)
                    continue;
                yyjson_mut_val *slot = yyjson_mut_obj(doc), *signature = yyjson_mut_obj(doc);
                yyjson_mut_obj_add_uint(doc, slot, "slot", yyjson_mut_arr_size(slots));
                yyjson_mut_obj_add_strcpy(doc, slot, "module", dep->module);
                yyjson_mut_obj_add_strcpy(doc, slot, "version", dep->version);
                yyjson_mut_obj_add_uint(doc, slot, "functionId", dep->function_id);
                yyjson_mut_obj_add_uint(doc, slot, "specializationId", dep->specialization_id);
                yyjson_mut_obj_add_str(doc, signature, "id", "goat.adapter.v2");
                yyjson_mut_obj_add_val(doc, signature, "arguments", types);
                yyjson_mut_obj_add_str(doc, signature, "result", result);
                yyjson_mut_obj_add_val(doc, slot, "signature", signature);
                /* Broad IO effects do not identify individual optional services. */
                yyjson_mut_obj_add_uint(doc, slot, "serviceAbi", dep->service_abi);
                yyjson_mut_arr_append(slots, slot);
            }
            if (yyjson_mut_arr_size(slots)) {
                yyjson_mut_val *plan = yyjson_mut_obj(doc);
                yyjson_mut_obj_add_uint(doc, plan, "functionId", node->bytecode_function_id);
                yyjson_mut_obj_add_val(doc, plan, "argumentTypes", arguments);
                yyjson_mut_obj_add_val(doc, plan, "slots", slots);
                yyjson_mut_arr_append(plans, plan);
            }
        }
    }
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        collect_import_requirements(doc, plans, get_node_child(node, i));
}

c_module_v1_output_t
generate_c_module_v1(arena_t *arena, const node_t *const *roots, size_t count) {
    c_module_t *module = create_c_module_roots(arena, roots, count);
    for (c_module_function_t *entry = module->head; entry; entry = entry->next)
        if (!scalar_constructions(entry->summary, entry->summary->function)
            || !scalar_constants(entry->summary))
            entry->available = false;
    /* A module-only concrete import-forward plan also has priority over a
       nullable guard. Prove it before emitting the shared adapter selection. */
    bool allow_helpers = false;
    for (size_t i = 0; i < count; ++i)
        allow_helpers |= roots[i] && has_resolved_import(roots[i]);
    if (allow_helpers)
        for (c_module_function_t *entry = module->head; entry; entry = entry->next) {
            c_generation_context_t context = {.summary = entry->summary};
            if (c_has_only_concrete_parameters(&context) || !c_has_exportable_parameters(&context))
                continue;
            const function_summary_set_t *set = get_function_summaries(entry->summary->function);
            for (const function_summary_t *s = set ? set->head : NULL; s; s = s->next) {
                c_generation_context_t other = {.summary = s};
                if (!c_has_only_concrete_parameters(&other)
                    || !c_module_signatures_overlap(entry->summary, s))
                    continue;
                module_forward_t forward;
                const import_call_plan_t *ordinary;
                if (find_forward_plan(arena, s, allow_helpers, &forward, &ordinary)) {
                    entry->export_forbidden = true;
                    break;
                }
            }
        }
    c_module_output_t lowered = generate_c_module_implementation(arena, module);
    c_module_v1_output_t output = {.generated_count = lowered.generated_count,
                                   .omitted_count = lowered.omitted_count};
    source_builder_t *builder = create_source_builder();
    add_formatted_source(builder, 0, lowered.source);
    bridge(builder);
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *specs = yyjson_mut_arr(doc);
    yyjson_mut_doc_set_root(doc, specs);
    for (const c_module_function_t *entry = module->head; entry; entry = entry->next) {
        if (!emitted(&lowered, entry))
            continue;
        c_generation_context_t context = {.summary = entry->summary};
        if (!lowered.exported[entry->id]) {
            output.generated_count--;
            continue;
        }
        size_t id = entry->id + 1;
        char symbol[64];
        snprintf(symbol, sizeof(symbol), "goat_fn_%zu_v2", id);
        yyjson_mut_val *spec = yyjson_mut_obj(doc), *signature = yyjson_mut_obj(doc),
                       *when = yyjson_mut_obj(doc), *types = yyjson_mut_arr(doc);
        yyjson_mut_obj_add_uint(doc, spec, "specializationId", id);
        yyjson_mut_obj_add_uint(doc, spec, "functionId", entry->function_id);
        yyjson_mut_obj_add_strcpy(doc, spec, "symbol", symbol);
        yyjson_mut_obj_add_str(doc, signature, "id", "goat.adapter.v2");
        for (size_t i = 0; i < entry->summary->parameter_count; ++i)
            yyjson_mut_arr_add_str(doc, types, kind(c_generation_parameter_type(&context, i)));
        yyjson_mut_obj_add_val(doc, signature, "arguments", types);
        yyjson_mut_obj_add_str(doc, signature, "result", kind(c_generation_return_type(&context)));
        yyjson_mut_obj_add_val(doc, when, "argumentTypes", yyjson_mut_val_mut_copy(doc, types));
        yyjson_mut_obj_add_val(doc, spec, "signature", signature);
        yyjson_mut_obj_add_val(doc, spec, "when", when);
        yyjson_mut_arr_append(specs, spec);
        add_source(builder, 0, U"GOAT_MODULE_EXPORT uint32_t GOAT_MODULE_CALL goat_fn_%zu_v2(", id);
        add_static_source(
            builder,
            1,
            U"const goat_module_context_v1 *context, uint32_t version, uint32_t count,");
        add_static_source(
            builder,
            1,
            U"const goat_module_value_v1 *arguments, goat_module_value_v1 *result) {");
        if (entry->summary->effects & FUNCTION_EFFECT_OUTPUT)
            add_static_source(
                builder,
                1,
                U"if (version != GOAT_MODULE_ABI_VERSION || !goat_module_has_println_int(context)) "
                U"return GOAT_MODULE_ABI_MISMATCH;");
        add_source(builder,
                   1,
                   U"uint32_t status = g_v1_invoke(g_adapter_%zu, version, context, count, "
                   U"arguments, result);",
                   entry->id);
        if (!entry->summary->effects)
            add_static_source(
                builder,
                1,
                U"if (status == GOAT_MODULE_RESOURCE_LIMIT) return GOAT_MODULE_PURE_RETRY;");
        add_static_source(builder, 1, U"return status;");
        add_static_source(builder, 0, U"}");
    }
    yyjson_mut_doc *plan_doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *plans = yyjson_mut_arr(plan_doc);
    yyjson_mut_doc_set_root(plan_doc, plans);
    size_t next_id = module->count;
    for (size_t i = 0; i < count; ++i)
        if (roots[i])
            add_forward_plans(arena,
                              roots[i],
                              builder,
                              doc,
                              specs,
                              plan_doc,
                              plans,
                              &next_id,
                              has_resolved_import(roots[i]));
    output.generated_count += next_id - module->count;
    for (size_t i = 0; i < count; ++i)
        if (roots[i])
            collect_import_requirements(plan_doc, plans, roots[i]);
    output.specializations = yyjson_mut_doc_imut_copy(doc, NULL);
    output.import_requirements =
        yyjson_mut_arr_size(plans) ? yyjson_mut_doc_imut_copy(plan_doc, NULL) : NULL;
    yyjson_mut_doc_free(plan_doc);
    yyjson_mut_doc_free(doc);
    output.source = build_source(builder);
    destroy_source_builder(builder);
    return output;
}

void destroy_c_module_v1_output(c_module_v1_output_t *output) {
    if (!output)
        return;
    FREE_STRING(output->source);
    yyjson_doc_free(output->specializations);
    yyjson_doc_free(output->import_requirements);
    *output = (c_module_v1_output_t){0};
}

string_value_t append_c_module_v1_descriptor(string_view_t source,
                                             const yyjson_doc *metadata,
                                             const yyjson_val *target,
                                             const yyjson_doc *specializations,
                                             const yyjson_doc *import_requirements) {
    if (!metadata || !target || !specializations)
        return (string_value_t){0};
    yyjson_val *main = yyjson_doc_get_root((yyjson_doc *)metadata);
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_uint(doc, root, "formatVersion", 1);
    yyjson_mut_obj_add_uint(doc, root, "goatAbiVersion", GOAT_MODULE_ABI_VERSION);
    yyjson_mut_obj_add_val(doc,
                           root,
                           "module",
                           yyjson_val_mut_copy(doc, yyjson_obj_get(main, "name")));
    yyjson_mut_obj_add_val(doc,
                           root,
                           "version",
                           yyjson_val_mut_copy(doc, yyjson_obj_get(main, "version")));
    yyjson_mut_obj_add_val(doc,
                           root,
                           "mainHash",
                           yyjson_val_mut_copy(doc, yyjson_obj_get(main, "mainHash")));
    yyjson_mut_obj_add_val(doc, root, "target", yyjson_val_mut_copy(doc, target));
    yyjson_mut_obj_add_val(
        doc,
        root,
        "specializations",
        yyjson_val_mut_copy(doc, yyjson_doc_get_root((yyjson_doc *)specializations)));
    if (import_requirements)
        yyjson_mut_obj_add_val(doc,
                               root,
                               "importRequirements",
                               yyjson_val_mut_copy(doc, yyjson_doc_get_root(import_requirements)));
    yyjson_doc *input = yyjson_mut_doc_imut_copy(doc, NULL);
    char *json = NULL;
    size_t length = 0;
    goat_module_json_error error =
        goat_module_json_write(input, GOAT_MODULE_NATIVE, false, &json, &length);
    yyjson_doc_free(input);
    yyjson_mut_doc_free(doc);
    if (error)
        return (string_value_t){0};
    source_builder_t *builder = create_source_builder();
    add_source(builder, 0, U"%v", source);
    add_static_source(builder,
                      0,
                      U"GOAT_MODULE_EXPORT const unsigned char goat_module_descriptor_v1[] = {");
    const unsigned char magic[] = "GOATND01";
    unsigned char size[8];
    write_le32(size, (uint32_t)length);
    write_le32(size + 4, (uint32_t)((uint64_t)length >> 32));
    for (size_t i = 0; i < 8; ++i)
        add_source(builder, 1, U"%u,", (unsigned)magic[i]);
    for (size_t i = 0; i < 8; ++i)
        add_source(builder, 1, U"%u,", (unsigned)size[i]);
    for (size_t i = 0; i < length; ++i)
        add_source(builder, 1, U"%u,", (unsigned char)json[i]);
    add_static_source(builder, 1, U"0");
    add_static_source(builder, 0, U"};");
    /* The immutable marker belongs to the same image as its validated entries. */
    add_static_source(builder,
                      0,
                      U"GOAT_MODULE_EXPORT const unsigned char goat_module_stop_poll_v1[] "
                      U"= {71, 79, 65, 84, 80, 79, 76, 49};");
    string_value_t out = build_source(builder);
    destroy_source_builder(builder);
    goat_module_json_free(json);
    return out;
}
