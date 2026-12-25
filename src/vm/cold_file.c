/** @file cold_file.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Compile and execute a deferred source in the original child VM.
 */
#include "cold_file.h"

#include "common/module_build.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "model/resource_release.h"
#include "model/standard_stream.h"
#include "model/thread.h"
#include "module_graph_diagnostics.h"
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct cold_file_t {
    char *path;
    vector_t *warnings;
    os_mutex_t *warning_mutex;
};

cold_file_t *prepare_cold_file(const object_t *entry, bool *invalid) {
    *invalid = true;
    if (!entry || entry->vtbl->type != TYPE_STRING)
        return NULL;
    string_value_t name = convert_object_to_string(entry);
    char *path = name.length ? encode_utf8_path(VALUE_TO_VIEW(name)) : NULL;
    FREE_STRING(name);
    if (!path)
        return NULL;
    *invalid = false;
    cold_file_t *file = CALLOC(sizeof(*file));
    file->path = path;
    file->warnings = create_vector();
    if (create_os_mutex(&file->warning_mutex) != OS_THREAD_OK) {
        destroy_cold_file(file);
        return NULL;
    }
    return file;
}

void destroy_cold_file(cold_file_t *file) {
    if (!file)
        return;
    if (file->warning_mutex && destroy_os_mutex(file->warning_mutex) != OS_THREAD_OK)
        abort();
    for (size_t i = 0; i < file->warnings->size; ++i)
        FREE(file->warnings->data[i]);
    destroy_vector(file->warnings);
    FREE(file->path);
    FREE(file);
}

/* The language VM has not entered a call frame at startup. The standard error
 * writer works with the child's own output lease under its model lock even
 * before the first instruction. Never retry a partially delivered diagnostic. */
static void diagnostic(process_t *child, string_view_t text, bool newline) {
    if (process_stop_requested(child))
        return;
    process_execution_enter(child);
    operation_result_t result = print_standard_error(child->main_thread, text, newline);
    DECREF(result.value);
    process_execution_leave(child);
}

static void diagnostic_utf8(process_t *child, const char *message) {
    if (!message)
        return;
    string_value_t text = decode_utf8(message);
    if (text.data)
        diagnostic(child, VALUE_TO_VIEW(text), !text.length || text.data[text.length - 1] != U'\n');
    FREE_STRING(text);
}

/* The lazy native loader may emit warnings while holding internal locks.
 * Its callback retains only unmanaged bytes, never enters or suspends the VM.
 * Flush them outside those locks at the appropriate admission/run boundary. */
static void queue_warning(void *state, size_t node, const char *message) {
    (void)node;
    cold_file_t *file = state;
    size_t size = strlen(message) + sizeof("warning: ");
    char *copy = ALLOC(size);
    snprintf(copy, size, "warning: %s", message);
    if (lock_os_mutex(file->warning_mutex) != OS_THREAD_OK)
        abort();
    append_to_vector(file->warnings, copy);
    if (unlock_os_mutex(file->warning_mutex) != OS_THREAD_OK)
        abort();
}

static void flush_warnings(cold_file_t *file, process_t *child) {
    /* The caller is outside all native execution; no warning callback is active. */
    for (size_t i = 0; i < file->warnings->size; ++i) {
        diagnostic_utf8(child, file->warnings->data[i]);
        FREE(file->warnings->data[i]);
    }
    clear_vector(file->warnings);
}

static void graph_failure(process_t *child, const module_graph_t *graph) {
    char *text = format_module_graph_diagnostics(graph);
    diagnostic_utf8(child, text && *text ? text : "Child module graph validation failed.");
    FREE(text);
}

int run_cold_file(cold_file_t *file, process_t *child, const module_loading_options_t *options) {
    int result = 1;
    module_sources_t *sources = NULL;
    module_sources_error_t source_error = {0};
    module_imports_t *imports = NULL;
    module_imports_error_t import_error = {0};
    module_search_t *search = NULL;
    module_search_error_t search_error = {0};
    module_dependencies_t *dependencies = NULL;
    module_dependencies_error_t dependency_error = {0};
    module_graph_t *source_graph = NULL, *graph = NULL;
    module_build_t *build = NULL;
    module_compilation_error_t compile_error = {0};
    module_snapshot_t *snapshot = NULL;
    char *compiler = NULL;
    module_loading_options_t loading = *options;
    loading.report = queue_warning;
    loading.report_state = file;

    /* Graphs retained by the copied arguments may not be the entry source.
       Their native bindings are independent of the still-unread file. */
    module_loading_result_t retained = prepare_attached_graph_native(child, &loading);
    if (retained.status) {
        diagnostic_utf8(child,
                        retained.diagnostic ? retained.diagnostic
                                            : "Child argument code preparation failed.");
        clear_module_loading_result(&retained);
        goto done;
    }
    clear_module_loading_result(&retained);
    if (module_sources_read(file->path, false, NULL, &sources, &source_error)) {
        const char *path = source_error.path ? source_error.path : file->path;
        const char *message = source_error.message ? source_error.message : "Invalid source file";
        size_t size = strlen(path) + strlen(message) + 96;
        char *text = ALLOC(size);
        snprintf(text,
                 size,
                 "%s:%zu:%zu: %s",
                 path,
                 source_error.row,
                 source_error.column,
                 message);
        diagnostic_utf8(child, text);
        FREE(text);
        goto done;
    }
    if (module_imports_collect(sources, 0, &imports, &import_error)) {
        const char *path = import_error.site.file < sources->count
                               ? sources->files[import_error.site.file].path
                               : file->path;
        const char *message = import_error.message ? import_error.message : "Invalid child imports";
        size_t size = strlen(path) + strlen(message) + 96;
        char *text = ALLOC(size);
        snprintf(text,
                 size,
                 "%s:%zu:%zu: %s",
                 path,
                 import_error.site.row,
                 import_error.site.column,
                 message);
        diagnostic_utf8(child, text);
        FREE(text);
        goto done;
    }
    if (prepare_module_search_from_environment(sources->files[0].path,
                                               NULL,
                                               &search,
                                               &search_error)) {
        char *message = format_module_search_error(&search_error, NULL, NULL, file->path);
        diagnostic_utf8(child, message ? message : "Child module search failed");
        FREE(message);
        goto done;
    }
    if (validate_source_graph(imports, search, NULL, &source_graph)) {
        graph_failure(child, source_graph);
        goto done;
    }
    if (bind_source_dependencies(imports, search, NULL, &dependencies, &dependency_error)) {
        const module_import_dependency_t *dependency =
            dependency_error.index < imports->count ? imports->dependencies + dependency_error.index
                                                    : NULL;
        char *message = format_module_search_error(&dependency_error.search,
                                                   dependency ? dependency->name : NULL,
                                                   dependency ? dependency->version : NULL,
                                                   file->path);
        diagnostic_utf8(child, message ? message : "Child dependency binding failed");
        FREE(message);
        goto done;
    }
    compiler = fs_environment("CC", NULL);
    module_build_options_t build_options = {.override_mode = true,
                                            .mode = options->mode,
                                            .compiler = compiler && *compiler ? compiler : NULL};
    if (!build_module(sources,
                      dependencies,
                      source_graph,
                      &build_options,
                      &build,
                      &compile_error)) {
        if (compile_error.diagnostics.data)
            diagnostic(child, VALUE_TO_VIEW(compile_error.diagnostics), false);
        else
            diagnostic_utf8(child,
                            compile_error.message ? compile_error.message
                                                  : "Child compilation failed");
        goto done;
    }
    if (build->warning)
        queue_warning(file, 0, build->warning);
    module_writer_native_t native = {0};
    module_writer_input_t input = module_build_writer_input(build, &native);
    goat_container_native part = {native.name, native.name_length, native.bytes};
    validated_module_t *root = NULL;
    module_validation_result_t validation = validate_module_parts(input.metadata,
                                                                  input.bytecode,
                                                                  input.native_count ? &part : NULL,
                                                                  input.native_count,
                                                                  file->path,
                                                                  &root);
    if (validation.status) {
        diagnostic_utf8(child, "Child compiled module validation failed.");
        goto done;
    }
    if (validate_module_graph_parts(root, search, &graph)) {
        graph_failure(child, graph);
        goto done;
    }
    /* Attach rather than create a new process. This preserves the original cold
       arguments, process registration, stream roots, heap and transferred images. */
    if (process_stop_requested(child))
        goto done;
    if (attach_module_graph_cold(child, graph, &snapshot)) {
        diagnostic_utf8(child, "Child source graph attachment failed.");
        goto done;
    }
    module_files_t *files = module_snapshot_files(snapshot, 0);
    if (!prepare_process_launch(child,
                                module_files_identity(files),
                                module_file_id(module_files_main(files)),
                                module_search_root(search))) {
        diagnostic_utf8(child, "Child launch context preparation failed.");
        goto done;
    }
    module_loading_result_t preparation = prepare_module_snapshot_native(snapshot, &loading);
    if (preparation.status) {
        diagnostic_utf8(child,
                        preparation.diagnostic ? preparation.diagnostic
                                               : "Child native preparation failed.");
        clear_module_loading_result(&preparation);
        goto done;
    }
    clear_module_loading_result(&preparation);
    flush_warnings(file, child);
    if (process_stop_requested(child)) {
        result = process_stop_code(child);
        goto done;
    }
    result = run_module_file(child, module_files_main(files));
done:
    /* User-code exception/trace reporting is handled by the later runtime
       diagnostics stage. The startup path owns and routes every loader error. */
    if (!child->explicit_vm_exit && !process_stop_requested(child))
        flush_warnings(file, child);
    FREE(compiler);
    free_module_build(build);
    clear_module_compilation_error(&compile_error);
    free_module_graph(graph);
    free_module_graph(source_graph);
    free_module_dependencies(dependencies);
    clear_module_dependencies_error(&dependency_error);
    free_module_search(search);
    clear_module_search_error(&search_error);
    free_module_imports(imports);
    free_module_sources(sources);
    clear_module_sources_error(&source_error);
    return process_stop_requested(child) ? process_stop_code(child) : result;
}
