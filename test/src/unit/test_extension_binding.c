/** @file test_extension_binding.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exercise exact verified graph bindings, GC and cold transfer refusal.
 */
#include "test_extension_binding.h"

#include "analysis/lattice.h"
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_build.h"
#undef GOAT_NATIVE_OK
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "model/array.h"
#include "model/extension_function.h"
#include "model/function_code.h"
#include "model/operator.h"
#include "model/process.h"
#include "model/process_entry.h"
#include "model/thread.h"
#include "test_macro.h"
#include "vm/cold_child.h"
#include "vm/gc.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>

static bool write_text(const char *path, const char *text) {
    FILE *file = FOPEN(path, "wb");
    return file && write_fs_file(file, text, strlen(text), path, NULL)
           && close_fs_file(file, path, NULL);
}

static object_t *property(process_t *process, object_t *scope, const gchar_t *name) {
    object_t *key = create_string_object(process, (string_value_t){name, STRLEN(name), false});
    object_t *value = get_object_property(scope, key);
    DECREF(key);
    return value;
}

static size_t count_bindings(process_t *process) {
    size_t count = 0;
    for (object_t *object = process->objects.head; object; object = object->next)
        if (get_extension_function_binding(object))
            count++;
    return count;
}

static bool count_transfer_checkpoint(void *opaque) {
    ++*(size_t *)opaque;
    return true;
}

bool test_extension_binding(void) {
    char *tmp = temporary_fs_directory(NULL);
    ASSERT(tmp);
    char *prefix = join_fs_path(tmp, "goat-native-binding", NULL);
    char *dir = create_fs_temporary(prefix, true, NULL, NULL);
    FREE(prefix);
    FREE(tmp);
    ASSERT(dir);
    char *source_path = join_fs_path(dir, "main.goat", NULL);
    char *descriptor = join_fs_path(dir, "module.gmod", NULL);
    char *payload = join_fs_path(dir, "stub.so.1", NULL);
    ASSERT(source_path && descriptor && payload);
    ASSERT(write_text(payload, "verified but not executable"));
    ASSERT(write_text(
        descriptor,
        "{\"formatVersion\":2,\"name\":\"bound\",\"version\":\"1\","
        "\"main\":\"main.goat\",\"extensions\":{\"journal\":{"
        "\"abi\":\"goat.extension.v1\",\"functions\":{"
        "\"path/name.ext\":{\"symbol\":\"goat_staged_v1\",\"arguments\":[],"
        "\"returns\":\"Integer\",\"effects\":[\"readState\"]}},\"variants\":{"
        "\"linux-aarch64-gnu\":{\"library\":\"stub.so.1\",\"bundledLibraries\":[]}}}}}"));
    ASSERT(write_text(source_path,
                      "external bound=native(\"path/name.ext\");"
                      "external ordinary=func(x){return x;};"
                      "external via=ordinary(bound);"
                      "external box={var f=bound;};"
                      "external cloned=box.clone();external flat=box.flat();"
                      "external alias=bound.clone();"));
    module_sources_t *sources = NULL;
    ASSERT(!module_sources_read(descriptor, true, NULL, &sources, NULL));
    module_build_t *build = NULL;
    module_build_options_t options = {.override_mode = true, .mode = NATIVE_OFF};
    module_compilation_error_t error = {0};
    ASSERT(build_module(sources, NULL, NULL, &options, &build, &error));
    module_writer_native_t native = {0};
    module_writer_input_t input = module_build_writer_input(build, &native);
    void *archive = NULL;
    size_t bytes = 0;
    ASSERT(!module_write_memory(&input, NULL, &archive, &bytes, NULL));
    free_module_build(build);
    clear_module_compilation_error(&error);
    free_module_sources(sources);
    module_search_t *search = NULL;
    ASSERT(!prepare_module_search(descriptor, NULL, NULL, &search, NULL));
    module_snapshot_t *snapshot = NULL;
    ASSERT(!load_module_snapshot_memory(archive, bytes, descriptor, search, NULL, &snapshot, NULL));
    free_module_writer_bytes(archive);
    ASSERT(remove_fs_entry(payload, NULL)); // Binding may only borrow the verified snapshot.
    process_t *process = module_snapshot_process(snapshot);
    restrict_process_extensions(process);
    module_files_t *files = module_snapshot_files(snapshot, 0);
    module_file_t *main = module_files_main(files);
    ASSERT(!run_module_file(process, main));
    object_t *scope = module_file_scope(main);
    object_t *bound = property(process, scope, U"bound");
    object_t *ordinary = property(process, scope, U"ordinary");
    const extension_function_binding_t *binding = get_extension_function_binding(bound);
    ASSERT(binding && is_function_object(bound) && binding->files == files
           && binding->file_id == module_file_id(main)
           && binding->container
                  == validated_module_container(
                      module_graph_node(module_snapshot_graph(snapshot), 0)->snapshot)
           && !strcmp(binding->group, "journal") && !strcmp(binding->key, "path/name.ext")
           && !strcmp(binding->symbol, "goat_staged_v1"));
    ASSERT(yyjson_obj_get(binding->declaration, "arguments"));
    ASSERT(get_object_module(bound) == module_files_identity(files)
           && get_object_file_id(bound) == module_file_id(main));
    ASSERT(property(process, scope, U"via") == bound
           && property(process, scope, U"alias") == bound);
    ASSERT(property(process, property(process, scope, U"cloned"), U"f") == bound
           && property(process, property(process, scope, U"flat"), U"f") == bound);
    ASSERT(!is_callable_object(get_function_access(bound), bound)
           && is_callable_object(get_function_access(ordinary), ordinary));
    ASSERT(!get_extension_function_binding(ordinary)
           && object_function_has_parent_independence(ordinary));
    ASSERT(!object_function_has_parent_independence(bound) && !function_code_closure(bound));
    const bytecode_function_t *body =
        resolve_parent_independent_function(ordinary, module_files_bytecode(files));
    ASSERT(body);
    set_function_code_identity(bound,
                               bytecode_image_identity(module_files_bytecode(files)),
                               body->id,
                               true);
    ASSERT(!object_function_has_parent_independence(bound)
           && !resolve_parent_independent_function(bound, module_files_bytecode(files))
           && !set_function_code_closure(bound, scope)
           && !matches_native_module_method(bound, files, scope, body->id));
    process_entry_kind_t kind;
    operation_result_t admission = validate_process_entry(process, bound, &kind);
    ASSERT(admission.is_exception && kind == PROCESS_ENTRY_INVALID);
    DECREF(admission.value);

    process_execution_enter(process);
    cold_child_t *cold = NULL;
    ASSERT(!prepare_cold_child(process,
                               ordinary,
                               NULL,
                               snapshot,
                               module_search_root(search),
                               NULL,
                               NULL,
                               &cold));
    object_t *array = create_array_object(process, (object_array_t){&bound, 1});
    size_t checkpoints = 0, roots = cold_child_process(cold)->gc_roots_size;
    ASSERT(capture_cold_child_arguments(cold,
                                        process,
                                        NULL,
                                        (object_array_t){&array, 1},
                                        count_transfer_checkpoint,
                                        &checkpoints)
           == PROCESS_ARGUMENTS_UNSUPPORTED);
    ASSERT(!checkpoints && cold_child_process(cold)->gc_roots_size == roots);
    ASSERT(!cold_child_arguments(cold).size
           && !cold_child_process(cold)->current_process.arguments);
    DECREF(array);
    destroy_cold_child(cold);

    // No key fallback to unrelated standalone or another module's frame.
    const char *exact = "path/name.ext";
    ASSERT(!create_extension_function_object(process, process->module, 0, exact, strlen(exact)));
    ASSERT(!create_extension_function_object(process,
                                             module_files_identity(files),
                                             UINT32_MAX,
                                             exact,
                                             strlen(exact)));
    ASSERT(!create_extension_function_object(process,
                                             module_files_identity(files),
                                             0,
                                             "goat_staged_v1",
                                             strlen("goat_staged_v1")));
    collect_garbage(process);
    size_t before = count_bindings(process);
    ASSERT(before == 1);
    const char nul_key[] = {'p', 0, 'x'};
    ASSERT(!create_extension_function_object(process,
                                             module_files_identity(files),
                                             module_file_id(main),
                                             nul_key,
                                             sizeof(nul_key)));
    object_t *last = create_extension_function_object(process,
                                                      module_files_identity(files),
                                                      module_file_id(main),
                                                      exact,
                                                      strlen(exact));
    ASSERT(last && count_bindings(process) == before + 1);
    DECREF(last);
    ASSERT(count_bindings(process) == before);
    object_t *ephemeral = create_extension_function_object(process,
                                                           module_files_identity(files),
                                                           module_file_id(main),
                                                           exact,
                                                           strlen(exact));
    ASSERT(ephemeral && ephemeral != bound && count_bindings(process) == before + 1);
    object_t *cycle = create_array_object(process, (object_array_t){&ephemeral, 1});
    operation_result_t inserted = insert_array_elements(cycle, 1, &cycle, 1);
    ASSERT(!inserted.is_exception);
    DECREF(inserted.value);
    DECREF(ephemeral);
    DECREF(cycle);
    collect_garbage(process);
    ASSERT(count_bindings(process) == before && get_extension_function_binding(bound) == binding);
    process_execution_leave(process);
    free_module_snapshot(snapshot);
    free_module_search(search);
    ASSERT(remove_fs_entry(source_path, NULL) && remove_fs_entry(descriptor, NULL)
           && remove_fs_entry(dir, NULL));
    FREE(source_path);
    FREE(descriptor);
    FREE(payload);
    FREE(dir);
    return true;
}
