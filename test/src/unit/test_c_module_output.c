/** @file test_c_module_output.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Stable source, omitted dependency closure and output filenames.
 */
#include "test_c_module_output.h"

#include "analysis/analysis.h"
#include "analysis_test_support.h"
#include "cli/c_output.h"
#include "codegen/c_module_output.h"
#include "codegen/c_module_v1.h"
#include "goat/unicode.h"
#include "graph/replacement.h"
#include "lib/memory/allocate.h"
#include "test_macro.h"

#include <stdio.h>
#include <string.h>

static node_t *analyzed(arena_t *arena, const gchar_t *source) {
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root =
        parse_analysis_test_program(&memory, (string_value_t){source, STRLEN(source), false});
    options_t *options = create_options();
    bool success = root && !analyze(root, &memory, options, NULL);
    destroy_options(options);
    return success ? root : NULL;
}

static bool reject_definition(const node_t *node,
                              c_generation_context_t *context,
                              source_builder_t *builder,
                              size_t indent) {
    add_static_source(builder, 0, U"/* partial definition must be discarded */");
    return fail_c_generation(context, node, C_GENERATION_UNSUPPORTED);
}

static bool module_v1_output(arena_t *arena) {
    node_t *roots[] = {analyzed(arena, U"const f=func(n){return n+1;};f(2);f(2.5);"),
                       analyzed(arena, U"const f=func(n){return n*2;};f(3);")};
    ASSERT(roots[0] && roots[1]);
    c_module_t *first = create_c_module(arena, roots[0]);
    c_module_t *second = create_c_module(arena, roots[1]);
    ASSERT(first->count == 2 && second->count == 1);
    ((node_t *)first->head->summary->function)->bytecode_function_id = 7;
    ((node_t *)second->head->summary->function)->bytecode_function_id = 91;
    c_module_v1_output_t output = generate_c_module_v1(arena, (const node_t *const *)roots, 2);
    ASSERT(output.generated_count == 3 && output.specializations && !output.import_requirements);
    ASSERT(!STRSTR(output.source.data, U"goat_native_query_v2"));
    yyjson_val *specs = yyjson_doc_get_root(output.specializations);
    ASSERT(yyjson_arr_size(specs) == 3);
    ASSERT(yyjson_get_uint(yyjson_obj_get(yyjson_arr_get(specs, 0), "functionId")) == 7);
    ASSERT(yyjson_get_uint(yyjson_obj_get(yyjson_arr_get(specs, 1), "functionId")) == 7);
    ASSERT(yyjson_get_uint(yyjson_obj_get(yyjson_arr_get(specs, 2), "functionId")) == 91);
    ASSERT(STRSTR(output.source.data, U"g_f7_i_") && STRSTR(output.source.data, U"g_f91_i_"));
    ASSERT(!STRSTR(output.source.data, U"goat_fn_1_v1"));
    ASSERT(STRSTR(output.source.data,
                  U"const goat_module_context_v1 *context, uint32_t version, uint32_t count,"));
    ASSERT(STRSTR(output.source.data, U"goat_fn_1_v2")
           && STRSTR(output.source.data, U"goat_fn_3_v2"));
    c_module_v1_output_t repeat = generate_c_module_v1(arena, (const node_t *const *)roots, 2);
    ASSERT(!STRCMP(output.source.data, repeat.source.data));
    const char metadata[] = "{\"name\":\"demo\",\"version\":\"1\",\"mainHash\":"
                            "\"1111111111111111111111111111111111111111111111111111111111111111\"}";
    const char target[] = "{\"architecture\":\"x86_64\",\"bits\":64,\"cpuFeatures\":[\"sse2\"],"
                          "\"endian\":\"little\",\"minimumOs\":[0],\"os\":\"linux\",\"runtime\":{"
                          "\"family\":\"glibc\",\"minimumVersion\":[2,17]}}";
    yyjson_doc *main = yyjson_read(metadata, sizeof(metadata) - 1, 0);
    yyjson_doc *platform = yyjson_read(target, sizeof(target) - 1, 0);
    ASSERT(main && platform);
    string_value_t source = append_c_module_v1_descriptor(VALUE_TO_VIEW(output.source),
                                                          main,
                                                          yyjson_doc_get_root(platform),
                                                          output.specializations,
                                                          output.import_requirements);
    ASSERT(source.data && STRSTR(source.data, U"goat_module_descriptor_v1[]"));
    ASSERT(STRSTR(source.data, U"goat_fn_3_v2"));
    FREE_STRING(source);
    source = append_c_module_v1_descriptor(VALUE_TO_VIEW(output.source),
                                           NULL,
                                           yyjson_doc_get_root(platform),
                                           output.specializations,
                                           output.import_requirements);
    ASSERT(!source.data);
    yyjson_doc_free(main);
    yyjson_doc_free(platform);
    destroy_c_module_v1_output(&repeat);
    destroy_c_module_v1_output(&output);
    return true;
}

bool test_c_module_output(void) {
    arena_t *arena = create_arena(32);
    node_t *root = analyzed(arena, U"const f=func(n){if(n<1)return n;return f(n-1);};f(0);f(0.5);");
    ASSERT(root);
    c_module_t *module = create_c_module(arena, root);
    ASSERT(module->count == 2 && module->available_count == 2);
    c_module_output_t first = generate_c_module(arena, module);
    ASSERT(first.generated_count == 2 && !first.omitted_count && !first.failures);
    ASSERT(STRSTR(first.source.data,
                  U"uint32_t g_f1_i_(const goat_native_context_v2_t *, uint32_t, const "
                  U"goat_native_value_v2_t *, int64_t, int64_t *);"));
    ASSERT(STRSTR(first.source.data,
                  U"uint32_t g_f1_r_(const goat_native_context_v2_t *, uint32_t, const "
                  U"goat_native_value_v2_t *, double, double *);"));
    ASSERT(STRSTR(first.source.data, U"/* Goat function: f(n)"));
    ASSERT(STRSTR(first.source.data, U"\n\n/* Goat function:"));
    ASSERT(STRSTR(first.source.data, U"\n\n/* Native ABI adapter for g_f1_i_. */"));
    ASSERT(STRSTR(first.source.data, U"goat_native_query_v2(uint32_t version)"));
    ASSERT(!STRSTR(first.source.data, U"goat_guard") && !STRSTR(first.source.data, U"goat_t0"));
    const gchar_t *header = STRSTR(first.source.data, U"#include \"native_runtime.h\"");
    ASSERT(header && !STRSTR(header + 1, U"#include \"native_runtime.h\""));
    ASSERT(!STRSTR(first.source.data, U"static inline"));
    ASSERT(!STRSTR(first.source.data, U"typedef struct"));
    function_summary_set_t *set = get_function_summaries(module->head->summary->function);
    function_summary_t *a = set->head, *b = a->next;
    ASSERT(b && !b->next);
    set->head = b;
    b->next = a;
    a->next = NULL;
    set->tail = a;
    ((node_t *)a->function)->id = 9999;
    c_module_output_t second = generate_c_module(arena, create_c_module(arena, root));
    ASSERT(!STRCMP(first.source.data, second.source.data));
    FREE_STRING(first.source);
    FREE_STRING(second.source);
    root = analyzed(arena,
                    U"const a=func(n){if(n<1)return 0;return b(n-1);};"
                    U"const b=func(n){if(n<1)return 0;return a(n-1);};"
                    U"const caller=func(n){return b(n);};const independent=func(n){return n+1;};"
                    U"a(0);b(0);caller(0);independent(1);");
    ASSERT(root);
    module = create_c_module(arena, root);
    ASSERT(module->count == 4 && module->available_count == 4);
    /* Simulate a node whose analysis is supported but whose emitter is not implemented. */
    node_t *function = (node_t *)module->head->summary->function;
    node_vtbl_t *original = function->vtbl;
    node_vtbl_t unsupported = *original;
    unsupported.generate_indented_c_code = reject_definition;
    function->vtbl = &unsupported;
    first = generate_c_module(arena, module);
    ASSERT(first.generated_count == 1 && first.omitted_count == 3);
    ASSERT(!STRSTR(first.source.data, U"partial definition"));
    ASSERT(!STRSTR(first.source.data, U"g_adapter_0(")
           && !STRSTR(first.source.data, U"g_adapter_1(")
           && !STRSTR(first.source.data, U"g_adapter_2(")
           && STRSTR(first.source.data, U"g_adapter_3("));
    ASSERT(!STRSTR(first.source.data, U"g_f1_") && !STRSTR(first.source.data, U"g_f2_")
           && !STRSTR(first.source.data, U"g_f3_") && STRSTR(first.source.data, U"g_f4_i_"));
    size_t failures = 0, propagated = 0;
    for (const c_module_failure_t *failure = first.failures; failure; failure = failure->next) {
        ASSERT(failure->status != C_GENERATION_OK && failure->failed_node);
        propagated += failure->dependency != NULL;
        failures++;
    }
    ASSERT(failures == 3 && propagated == 2 && module->available_count == 4);
    for (const c_module_function_t *entry = module->head; entry; entry = entry->next)
        ASSERT(entry->available && entry->summary->c_support == FUNCTION_C_SUPPORTED);
    second = generate_c_module(arena, module);
    ASSERT(!STRCMP(first.source.data, second.source.data));
    FREE_STRING(first.source);
    FREE_STRING(second.source);
    function->vtbl = original;
    first = generate_c_module(arena, NULL);
    ASSERT(!first.generated_count && !first.omitted_count && first.source.data);
    ASSERT(!STRSTR(first.source.data, U"static inline"));
    FREE_STRING(first.source);
    ASSERT(module_v1_output(arena));
    destroy_arena(arena);
    return true;
}

bool test_c_output_options(void) {
    char *args[] = {"goat", "--print-c", "--save-c", "dir/example.goat"};
    options_t *options = parse_options(4, args);
    ASSERT(options && options->print_c && options->save_c);
    path_t *path = c_output_path(options->input_file);
    ASSERT(path && !strcmp(path->file_name, "example.c"));
    free_path(path);
    destroy_options(options);
    const char *inputs[] = {"folder.with.dot/example", "folder/example.part.goat", ".hidden"};
    const char *outputs[] = {"example.c", "example.part.c", ".hidden.c"};
    for (size_t i = 0; i < 3; i++) {
        path_t *input = create_path(inputs[i]);
        path = c_output_path(input);
        ASSERT(path && !strcmp(path->file_name, outputs[i]));
        free_path(path);
        free_path(input);
    }
    path = c_output_path(NULL);
    ASSERT(!strcmp(path->file_name, "generated.c"));
    free_path(path);
    path_t *input = create_path("source.C");
    ASSERT(!c_output_path(input));
    free_path(input);
    return true;
}
