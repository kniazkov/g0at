/** @file c_adapter.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Checked numeric adapters and library-owned immutable metadata.
 */
#include "c_adapter.h"

#include "c_lowering.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

static const gchar_t *type_tag(c_value_type_t type) {
    return type == C_VALUE_INT64              ? U"GOAT_NATIVE_I64"
           : type == C_VALUE_BOOL             ? U"GOAT_NATIVE_BOOL"
           : type == C_VALUE_CHAR             ? U"GOAT_NATIVE_CHAR"
           : type == C_VALUE_NULL             ? U"GOAT_NATIVE_NULL"
           : type == C_VALUE_NUMERIC          ? U"GOAT_NATIVE_NUMERIC_RESULT"
           : type == C_VALUE_STRING           ? U"GOAT_NATIVE_STRING"
           : type == C_VALUE_NULLABLE_INT64   ? U"GOAT_NATIVE_NULLABLE_I64"
           : type == C_VALUE_NULLABLE_DOUBLE  ? U"GOAT_NATIVE_NULLABLE_F64"
           : type == C_VALUE_NULLABLE_NUMERIC ? U"GOAT_NATIVE_NULLABLE_NUMERIC"
           : type == C_VALUE_NULLABLE_BOOL    ? U"GOAT_NATIVE_NULLABLE_BOOL"
           : type == C_VALUE_NULLABLE_CHAR    ? U"GOAT_NATIVE_NULLABLE_CHAR"
           : type == C_VALUE_NULLABLE_STRING  ? U"GOAT_NATIVE_NULLABLE_STRING"
                                              : U"GOAT_NATIVE_F64";
}

static const gchar_t *value_field(c_value_type_t type) {
    return type == C_VALUE_BOOL     ? U"boolean"
           : type == C_VALUE_CHAR   ? U"character"
           : type == C_VALUE_INT64  ? U"integer"
           : type == C_VALUE_STRING ? U"string"
                                    : U"real";
}

void c_emit_adapter(source_builder_t *builder, const c_module_function_t *entry) {
    c_generation_context_t context = {.summary = entry->summary};
    size_t count = entry->summary->parameter_count;
    add_static_source(builder, 0, U"");
    if (count) {
        add_source(builder, 0, U"static const uint32_t g_params_%zu[] = {", entry->id);
        for (size_t i = 0; i < count; i++)
            add_source(builder, 1, U"%s,", type_tag(c_generation_parameter_type(&context, i)));
        add_static_source(builder, 0, U"};");
    }
    add_static_source(builder, 0, U"");
    add_source(builder, 0, U"/* Native ABI adapter for %s. */", entry->name.data);
    add_source(builder,
               0,
               U"static uint32_t GOAT_NATIVE_CALL g_adapter_%zu(const "
               U"goat_native_context_v2_t *g_context, uint32_t version, uint32_t count,",
               entry->id);
    add_static_source(builder,
                      1,
                      U"const goat_native_value_v2_t *args, goat_native_value_v2_t *result) {");
    add_static_source(builder,
                      1,
                      U"if (version != GOAT_NATIVE_ABI_VERSION) return GOAT_NATIVE_ABI_MISMATCH;");
    add_static_source(builder,
                      1,
                      U"if (!result || (count && !args)) return GOAT_NATIVE_BAD_REQUEST;");
    add_static_source(
        builder,
        1,
        U"if (!goat_native_has_memory_services(g_context)) return GOAT_NATIVE_BAD_REQUEST;");
    if (entry->summary->effects & FUNCTION_EFFECT_OUTPUT)
        add_static_source(
            builder,
            1,
            U"if (!goat_native_has_println_int(g_context)) return GOAT_NATIVE_ABI_MISMATCH;");
    if (count) {
        add_source(builder, 1, U"if (count < %zu) return GOAT_NATIVE_TYPE_MISMATCH;", count);
        for (size_t i = 0; i < count; i++) {
            add_source(builder, 1, U"if (args[%zu].reserved) return GOAT_NATIVE_BAD_REQUEST;", i);
            c_value_type_t formal = c_generation_parameter_type(&context, i);
            if (c_is_nullable(formal)) {
                add_source(builder,
                           1,
                           U"if (!goat_native_contract_accepts(%s, args[%zu].type)) return "
                           U"GOAT_NATIVE_TYPE_MISMATCH;",
                           type_tag(formal),
                           i);
                add_source(
                    builder,
                    1,
                    U"if (!goat_native_value_valid(&args[%zu])) return GOAT_NATIVE_BAD_REQUEST;",
                    i);
                if (formal == C_VALUE_NULLABLE_STRING)
                    add_source(builder,
                               1,
                               U"if (args[%zu].type == GOAT_NATIVE_STRING && "
                               U"args[%zu].value.string->length > GOAT_NATIVE_STRING_MAX) return "
                               U"GOAT_NATIVE_BAD_REQUEST;",
                               i,
                               i);
                continue;
            }
            add_source(builder,
                       1,
                       U"if (args[%zu].type != %s) return GOAT_NATIVE_TYPE_MISMATCH;",
                       i,
                       type_tag(c_generation_parameter_type(&context, i)));
            if (c_generation_parameter_type(&context, i) == C_VALUE_BOOL)
                add_source(builder,
                           1,
                           U"if (args[%zu].value.boolean > 1) return GOAT_NATIVE_BAD_REQUEST;",
                           i);
            if (c_generation_parameter_type(&context, i) == C_VALUE_STRING) {
                add_source(builder,
                           1,
                           U"if (!args[%zu].value.string || "
                           U"(!args[%zu].value.string->data && args[%zu].value.string->length) || "
                           U"args[%zu].value.string->length > GOAT_NATIVE_STRING_MAX) "
                           U"return GOAT_NATIVE_BAD_REQUEST;",
                           i,
                           i,
                           i,
                           i);
            }
        }
    }
    add_source(builder, 1, U"for (uint32_t i = %zu; i < count; i++) {", count);
    add_static_source(builder, 2, U"if (args[i].reserved) return GOAT_NATIVE_BAD_REQUEST;");
    add_static_source(builder, 2, U"switch (args[i].type) {");
    add_static_source(builder,
                      2,
                      U"case GOAT_NATIVE_I64: case GOAT_NATIVE_F64: case GOAT_NATIVE_CHAR: break;");
    add_static_source(builder,
                      2,
                      U"case GOAT_NATIVE_BOOL: if (args[i].value.boolean > 1) return "
                      U"GOAT_NATIVE_BAD_REQUEST; break;");
    add_static_source(builder,
                      2,
                      U"case GOAT_NATIVE_NULL: if (args[i].value.integer) return "
                      U"GOAT_NATIVE_BAD_REQUEST; break;");
    add_static_source(builder, 2, U"case GOAT_NATIVE_STRING:");
    add_static_source(builder,
                      3,
                      U"if (!args[i].value.string || (!args[i].value.string->data && "
                      U"args[i].value.string->length) || args[i].value.string->length > "
                      U"GOAT_NATIVE_STRING_MAX) return GOAT_NATIVE_BAD_REQUEST;");
    add_static_source(builder, 3, U"break;");
    add_static_source(builder, 2, U"default: return GOAT_NATIVE_BAD_REQUEST;");
    add_static_source(builder, 2, U"}");
    add_static_source(builder, 1, U"}");
    add_static_source(builder, 1, U"g_native_guard_t guard = {.depth = 0};");
    add_static_source(builder, 1, U"guard.origin = (uintptr_t)&guard;");
    add_static_source(builder, 1, U"g_native_guard_t *previous = g_guard;");
    add_static_source(builder, 1, U"g_guard = &guard;");
    add_static_source(builder, 1, U"goat_native_value_v2_t value = {0};");
    add_source(builder, 1, U"value.type = %s;", type_tag(c_generation_return_type(&context)));
    string_builder_t call;
    init_string_builder(&call, 64);
    append_substring(&call, entry->name.data, entry->name.length);
    append_string(&call, U"(g_context, count, args");
    for (size_t i = 0; i < count; i++) {
        append_string(&call, U", ");
        c_value_type_t param = c_generation_parameter_type(&context, i);
        string_value_t argument =
            c_is_nullable(param)
                ? format_string(U"g_nullable_%s_unbox(args[%zu])", c_nullable_suffix(param), i)
            : param == C_VALUE_STRING
                ? format_string(U"g_string_borrow(*args[%zu].value.string)", i)
                : format_string(U"args[%zu].value.%s", i, value_field(param));
        append_string_value(&call, argument);
        FREE_STRING(argument);
    }
    c_value_type_t result_type = c_generation_return_type(&context);
    if (result_type != C_VALUE_NULL) {
        add_source(builder, 1, U"%s output;", c_type_name(result_type));
        append_string(&call, U", &output");
    }
    string_value_t expression = append_char(&call, U')');
    add_source(builder, 1, U"uint32_t status = %s;", expression.data);
    FREE_STRING(expression);
    add_static_source(builder, 1, U"g_guard = previous;");
    add_static_source(builder, 1, U"if (status != GOAT_NATIVE_OK) return status;");
    if (c_is_nullable(result_type)) {
        /* Status has been checked above before reading even the discriminant. */
        if (result_type == C_VALUE_NULLABLE_STRING) {
            add_static_source(
                builder,
                1,
                U"/* An owned result stays live in the outer context until host consumption. */");
            add_static_source(builder,
                              1,
                              U"goat_native_string_view_v2_t *string_result = "
                              U"output.has_value ? goat_native_allocate(g_context, "
                              U"sizeof(*string_result)) : NULL;");
            add_static_source(builder, 1, U"value = g_nullable_string_box(output, string_result);");
        } else {
            add_source(builder,
                       1,
                       U"value = g_nullable_%s_box(output);",
                       c_nullable_suffix(result_type));
        }
    } else if (result_type == C_VALUE_STRING) {
        add_static_source(
            builder,
            1,
            U"/* An owned result stays live in the outer context until host consumption. */");
        add_static_source(builder,
                          1,
                          U"goat_native_string_view_v2_t *string_result = "
                          U"goat_native_allocate(g_context, sizeof(*string_result));");
        add_static_source(builder, 1, U"*string_result = g_string_view(output);");
        add_static_source(builder, 1, U"value.value.string = string_result;");
    } else if (result_type == C_VALUE_NUMERIC) {
        add_static_source(builder, 1, U"value = g_numeric_box(output);");
    } else if (result_type != C_VALUE_NULL) {
        add_source(builder, 1, U"value.value.%s = output;", value_field(result_type));
    }
    add_static_source(builder, 1, U"*result = value;");
    add_static_source(builder, 1, U"return GOAT_NATIVE_OK;");
    add_static_source(builder, 0, U"}");
}

void c_emit_native_module(source_builder_t *builder,
                          const c_module_t *module,
                          const bool *exported,
                          size_t count) {
    add_static_source(builder, 0, U"");
    if (count) {
        add_static_source(builder,
                          0,
                          U"static const goat_native_entry_v2_t g_native_entries[] = {");
        for (const c_module_function_t *entry = module->head; entry; entry = entry->next) {
            if (!exported[entry->id])
                continue;
            c_generation_context_t context = {.summary = entry->summary};
            string_value_t parameters = entry->summary->parameter_count
                                            ? format_string(U"g_params_%zu", entry->id)
                                            : STATIC_STRING(U"0");
            add_source(builder,
                       1,
                       U"{%zu, %zu, %zu, %s, %s, g_adapter_%zu, 0, %s},",
                       entry->id,
                       entry->function_id,
                       entry->summary->parameter_count,
                       type_tag(c_generation_return_type(&context)),
                       parameters.data,
                       entry->id,
                       /* Only c_generate_definition products reach this descriptor. */
                       function_summary_is_pure(entry->summary)
                           ? U"GOAT_NATIVE_PURE | GOAT_NATIVE_POLL_STOP"
                           : U"GOAT_NATIVE_POLL_STOP");
            FREE_STRING(parameters);
        }
        add_static_source(builder, 0, U"};");
    }
    add_static_source(builder, 0, U"");
    add_static_source(builder, 0, U"static const goat_native_module_v2_t g_native_module = {");
    add_static_source(builder, 1, U"GOAT_NATIVE_ABI_VERSION, sizeof(goat_native_module_v2_t),");
    add_static_source(builder,
                      1,
                      U"sizeof(goat_native_value_v2_t), _Alignof(goat_native_value_v2_t),");
    add_static_source(builder, 1, U"sizeof(goat_native_entry_v2_t), sizeof(void *),");
    add_source(builder, 1, U"%zu, %s", count, count ? U"g_native_entries" : U"0");
    add_static_source(builder, 0, U"};");
    add_static_source(builder, 0, U"");
    add_static_source(builder,
                      0,
                      U"GOAT_NATIVE_API const goat_native_module_v2_t *GOAT_NATIVE_CALL "
                      U"goat_native_query_v2(uint32_t version) {");
    add_static_source(builder,
                      1,
                      U"return version == GOAT_NATIVE_ABI_VERSION ? &g_native_module : 0;");
    add_static_source(builder, 0, U"}");
}
