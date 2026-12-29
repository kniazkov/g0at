/** @file test_function_proof.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Compiler proof transport through legacy and packaged executable bodies.
 */
#include "test_function_proof.h"

#include "analysis/analysis.h"
#include "analysis_test_support.h"
#include "cli/options.h"
#include "codegen/linker.h"
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_compilation.h"
#include "module/module_hash.h"
#include "vm/module_writer.h"
#undef GOAT_NATIVE_OK
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "lib/process/child_process.h"
#include "lib/process/process_completion.h"
#include "lib/process/process_registry.h"
#include "lib/threads/os_thread.h"
#include "model/array.h"
#include "model/builtin_function.h"
#include "model/byte_array.h"
#include "model/byte_array_stream.h"
#include "model/context.h"
#include "model/encoded_stream.h"
#include "model/file_stream.h"
#include "model/function_code.h"
#include "model/module_files.h"
#include "model/process.h"
#include "model/process_entry.h"
#include "model/process_object.h"
#include "model/process_observer.h"
#include "model/process_observer_endpoint.h"
#include "model/resource_release.h"
#include "model/standard_stream.h"
#include "model/string_builder.h"
#include "model/thread.h"
#include "model/transfer.h"
#include "test_macro.h"
#include "vm/cold_child.h"
#include "vm/gc.h"
#include "vm/standalone_images.h"
#include "vm/vm.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void deferred(node_t *node, code_builder_t *code, data_builder_t *data) {
    if (node->vtbl->type == NODE_FUNCTION_OBJECT)
        generate_deferred_bytecode_from_node(node, code, data);
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        deferred(get_node_child(node, i), code, data);
}

/** Drop all AST storage before reading or executing the image. */
static bytecode_t *compile_source(const gchar_t *source) {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root =
        parse_analysis_test_program(&memory, (string_value_t){source, STRLEN(source), false});
    options_t *options = create_options();
    options->optimization_level = OPTIMIZATION_NONE;
    bytecode_t *image = NULL;
    if (root && !analyze(root, &memory, options, NULL)) {
        code_builder_t *code = create_code_builder();
        data_builder_t *data = create_data_builder();
        generate_bytecode_from_node(root, code, data);
        deferred(root, code, data);
        image = link_code_and_data(code, data);
        destroy_code_builder(code);
        destroy_data_builder(data);
    }
    destroy_options(options);
    destroy_arena(arena);
    return image;
}

static object_t *property(process_t *process, object_t *scope, const gchar_t *name) {
    object_t *key = create_string_object(process, (string_value_t){name, STRLEN(name), false});
    object_t *result = get_object_property(scope, key);
    DECREF(key);
    return result;
}

/* The future caller uses the operation exception in its parent thread. Admission
 * itself must not execute the selected function or allocate another process. */
static bool accepts_entry(process_t *parent, object_t *value, process_entry_kind_t expected) {
    process_entry_kind_t kind = PROCESS_ENTRY_FILE;
    operation_result_t result = validate_process_entry(parent, value, &kind);
    ASSERT(kind == expected);
    ASSERT(result.is_exception == (expected == PROCESS_ENTRY_INVALID));
    ASSERT(result.value
           == (result.is_exception ? get_exception_invalid_argument() : get_null_object()));
    DECREF(result.value);
    return true;
}

/** Every value is borrowed from the live VM. No proof is inferred from a
 * callable name, native descriptor, enclosing function or a previous object. */
static bool check_values(process_t *process, object_t *scope, bool proved) {
    object_t *safe = property(process, scope, U"safe");
    object_t *make = property(process, scope, U"make");
    object_t *values = property(process, scope, U"values");
    ASSERT(safe && make && values);
    ASSERT(object_function_has_parent_independence(safe) == proved);
    ASSERT(object_function_has_parent_independence(make) == proved);
    object_array_t items = get_array_elements(values);
    ASSERT(items.size == 2 && items.items[0] == safe);
    ASSERT(object_function_has_parent_independence(items.items[0]) == proved);
    ASSERT(!object_function_has_parent_independence(items.items[1]));
    ASSERT(object_function_has_parent_independence(property(process, scope, U"method")) == proved);
    ASSERT(object_function_has_parent_independence(property(process, scope, U"copied")) == proved);
    object_t *answer = property(process, scope, U"answer");
    ASSERT(answer && is_integer_object(answer) && get_object_integer_value(answer).value == 5);
    ASSERT(!object_function_has_parent_independence(answer));
    ASSERT(!object_function_has_parent_independence(NULL));
    ASSERT(accepts_entry(process,
                         items.items[0],
                         proved ? PROCESS_ENTRY_FUNCTION : PROCESS_ENTRY_INVALID));
    ASSERT(accepts_entry(process, items.items[1], PROCESS_ENTRY_INVALID));
    ASSERT(accepts_entry(process, answer, PROCESS_ENTRY_INVALID));
    ASSERT(accepts_entry(process, NULL, PROCESS_ENTRY_INVALID));
    object_t *filename = create_string_object(process, STATIC_STRING(U"child.goat"));
    ASSERT(accepts_entry(process, filename, PROCESS_ENTRY_FILE));
    DECREF(filename);
    ASSERT(accepts_entry(process,
                         property(process, &process->builtins, U"println"),
                         PROCESS_ENTRY_INVALID));
    process_t *foreign = create_process();
    ASSERT(accepts_entry(foreign, safe, PROCESS_ENTRY_INVALID));
    destroy_process(foreign);

    // This existing same-VM transfer constructor clones code identity; it is
    // not the future child copier and does not grant access to a parent VM.
    object_t *safe_copy = create_transferred_function(process, safe);
    object_t *captured_copy = create_transferred_function(process, items.items[1]);
    ASSERT(safe_copy && captured_copy);
    ASSERT(object_function_has_parent_independence(safe_copy) == proved);
    ASSERT(!object_function_has_parent_independence(captured_copy));
    DECREF(safe_copy);
    DECREF(captured_copy);
    return true;
}

static unsigned char *old_image(const bytecode_t *code) {
    unsigned char *copy = ALLOC(code->buffer_size);
    memcpy(copy, code->buffer, code->buffer_size);
    size_t offset = (const unsigned char *)code->instructions - (const unsigned char *)code->buffer;
    for (size_t i = 0; i < code->instructions_count; ++i)
        if (code->instructions[i].opcode == FUNC)
            copy[offset + i * sizeof(instruction_t) + 1] = 0;
    return copy;
}

bool test_function_proof_images() {
    bytecode_t *source =
        compile_source(U"var make=func(x){return func(){return x;};};"
                       U"var safe=func(x){return x;};var values=[safe,make(5)];"
                       U"var holder={public method=safe;};var method=holder.method;"
                       U"var copied=safe.clone();var answer=values[1]();");
    ASSERT(source && source->function_count == 3);
    size_t positive = 0;
    for (size_t i = 0; i < source->function_count; ++i)
        positive += source->instructions[source->functions[i].instruction].flags
                    == FUNC_FLAG_PARENT_INDEPENDENT;
    ASSERT(positive == 2);
    string_value_t dump = bytecode_to_text(source);
    ASSERT(STRSTR(dump.data, U"00000001") && STRSTR(dump.data, U"00000000"));
    FREE_STRING(dump);
    // Run compiler output, a serialized/reloaded copy and an old zero-flag image.
    bytecode_t *reloaded = decode_bytecode_image(source->buffer, source->buffer_size);
    unsigned char *legacy = old_image(source);
    bytecode_t *old = decode_bytecode_image(legacy, source->buffer_size);
    FREE(legacy);
    ASSERT(reloaded && old);
    bytecode_t *images[] = {source, reloaded, old};
    for (size_t i = 0; i < sizeof(images) / sizeof(*images); ++i) {
        process_t *process = create_process();
        ASSERT(!run(process, images[i]));
        ASSERT(check_values(process, process->main_thread->context->data, i != 2));
        destroy_process(process);
        free_bytecode(images[i]);
    }
    return true;
}

/* Strip the optional metadata and its corresponding flags together to construct
 * the exact legacy representation, not a deliberately inconsistent module. */
static yyjson_doc *legacy_metadata(const yyjson_doc *source, const void *image, size_t size) {
    yyjson_mut_doc *doc = yyjson_doc_mut_copy((yyjson_doc *)source, NULL);
    yyjson_mut_val *root = yyjson_mut_doc_get_root(doc);
    yyjson_mut_val *function;
    size_t i, count;
    yyjson_mut_arr_foreach(yyjson_mut_obj_get(root, "functions"), i, count, function)
        yyjson_mut_obj_remove_key(function, "parentIndependent");
    yyjson_doc *metadata = yyjson_mut_doc_imut_copy(doc, NULL);
    char hash[GOAT_MODULE_HASH_HEX_SIZE];
    bool success = metadata && !goat_module_main_hash(metadata, image, size, hash);
    yyjson_doc_free(metadata);
    if (success)
        success =
            yyjson_mut_obj_put(root, yyjson_mut_str(doc, "mainHash"), yyjson_mut_strcpy(doc, hash));
    yyjson_doc *result = success ? yyjson_mut_doc_imut_copy(doc, NULL) : NULL;
    yyjson_mut_doc_free(doc);
    return result;
}

bool test_function_proof_modules() {
    char text[] = "external make=func(x){return func(){return x;};};"
                  "external safe=func(x){return x;};external values=[safe,make(5)];"
                  "external holder={public method=safe;};external method=holder.method;"
                  "external copied=safe.clone();external answer=values[1]();";
    module_source_t file = {.path = "proof.goat",
                            .name = "proof.goat",
                            .source = text,
                            .length = strlen(text)};
    module_sources_t sources = {.files = &file, .count = 1};
    module_compilation_t *module = NULL;
    module_compilation_error_t error = {0};
    ASSERT(compile_module_sources(&sources, &module, &error));
    const yyjson_val *root = yyjson_doc_get_root(module->metadata);
    yyjson_val *functions = yyjson_obj_get(root, "functions"), *function;
    size_t i, count, positive = 0;
    yyjson_arr_foreach(functions, i, count, function) positive +=
        yyjson_is_true(yyjson_obj_get(function, "parentIndependent"));
    ASSERT(count == 3 && positive == 2);

    unsigned char *old = old_image(module->code);
    yyjson_doc *older = legacy_metadata(module->metadata, old, module->code->buffer_size);
    ASSERT(older);
    for (size_t variant = 0; variant < 2; ++variant) {
        module_writer_input_t input = {
            .metadata = variant ? older : module->metadata,
            .bytecode = {variant ? old : module->code->buffer, module->code->buffer_size}};
        module_writer_error_t write_error = {0};
        void *archive = NULL;
        size_t size = 0;
        ASSERT(!module_write_memory(&input, NULL, &archive, &size, &write_error));
        clear_module_writer_error(&write_error);
        // Reload an actual GBIN through the production validator independently
        // of the compiler's in-memory image or native specialization state.
        validated_module_t *validated = NULL;
        module_validation_result_t status =
            validate_module(archive, size, "proof.gbin", NULL, &validated);
        free_module_writer_bytes(archive);
        ASSERT(!status.status && validated);
        const bytecode_t *image = validated_module_bytecode(validated);
        const yyjson_doc *manifest =
            goat_module_container_metadata(validated_module_container(validated));
        // Two fresh VMs make the same decision from the immutable artifact.
        for (size_t attempt = 0; attempt < 2; ++attempt) {
            process_t *process = create_process();
            module_files_t *files = NULL;
            ASSERT(create_module_files_from_snapshot(process, manifest, image, &files));
            module_file_t *entry = module_files_main(files);
            ASSERT(!run_module_file(process, entry));
            ASSERT(check_values(process, module_file_scope(entry), !variant));
            destroy_process(process);
        }
        free_validated_module(validated);
    }
    yyjson_doc_free(older);
    FREE(old);
    free_module_compilation(module);
    clear_module_compilation_error(&error);
    return true;
}

static bool stop_at(cold_child_stage_t stage, void *context) {
    return stage != *(const cold_child_stage_t *)context;
}

static bool verify_cold(cold_child_t *child, bool module) {
    process_t *process = cold_child_process(child);
    object_t *entry = cold_child_entry(child);
    bytecode_t *code = cold_child_code(child);
    ASSERT(process && entry && code && entry->process == process);
    ASSERT(!process->execution && !process->active_threads && !process->host_registration
           && !process->initializing_file && !process->initialization_count
           && !process->main_thread->worker && process->main_thread->next == process->main_thread
           && !process->main_thread->data_stack->size && !process->main_thread->exception.value);
    ASSERT(!process->native_failed && process->gc_roots_size == 1);
    const bytecode_function_t *body = resolve_parent_independent_function(entry, code);
    ASSERT(body && body->parameter_count == 1);
    object_array_t names = get_function_parameter_names(entry);
    ASSERT(names.size == 1 && names.items[0]->process == process);
    string_value_t value = convert_object_to_string(names.items[0]);
    ASSERT(value.length == 1 && value.data[0] == U'x');
    FREE_STRING(value);
    function_access_t *access = get_function_access(entry);
    ASSERT(access && access->process == process && (!access->captures || !access->captures->size));
    ASSERT(access->lexical_scopes && access->lexical_scopes->size == 1);
    object_t *closure = access->lexical_scopes->data[0];
    ASSERT(closure->process == process && !property(process, closure, U"marker"));
    module_snapshot_t *snapshot = cold_child_snapshot(child);
    ASSERT(!!snapshot == module);
    if (snapshot) {
        ASSERT(!module_snapshot_native_state(snapshot));
        for (size_t i = 0; i < module_snapshot_count(snapshot); ++i) {
            module_files_t *files = module_snapshot_files(snapshot, i);
            ASSERT(!module_files_bytecode(files)->native_functions);
            for (size_t j = 0; j < module_files_count(files); ++j) {
                module_file_t *file = module_files_get(files, j);
                ASSERT(module_file_state(file) == MODULE_FILE_UNINITIALIZED);
                ASSERT(module_file_scope(file)->process == process);
            }
        }
    }
    collect_garbage(process);
    ASSERT(cold_child_entry(child) == entry && resolve_parent_independent_function(entry, code));
    for (object_t *object = process->objects.head; object; object = object->next)
        ASSERT(object->process == process);
    return true;
}

static bool rollback_cases(process_t *parent,
                           object_t *entry,
                           const bytecode_t *code,
                           module_snapshot_t *snapshot,
                           const char *path) {
    size_t before = get_allocated_memory_size();
    for (cold_child_stage_t stage = COLD_CHILD_LEASE_READY; stage <= COLD_CHILD_ROOT_READY;
         ++stage) {
        cold_child_t *child = (void *)(uintptr_t)1;
        ASSERT(prepare_cold_child(parent, entry, code, snapshot, path, stop_at, &stage, &child)
               == COLD_CHILD_CANCELLED);
        ASSERT(!child && get_allocated_memory_size() == before);
    }
    cold_child_t *child = (void *)(uintptr_t)1;
    ASSERT(prepare_cold_child(parent, entry, code, snapshot, "invalid-path", NULL, NULL, &child)
           == COLD_CHILD_PREPARATION_FAILED);
    ASSERT(!child && get_allocated_memory_size() == before);
    return true;
}

bool test_cold_child_standalone() {
    const gchar_t *source =
        U"var marker=1;var worker=func(x){println(\"COLD-ENTRY-MUST-NOT-RUN\");throw x;};var "
        U"alias=worker.clone();"
        U"var captured=func(){return marker;};";
    bytecode_t *code = compile_source(source);
    bytecode_t *other =
        compile_source(source); /* Same numeric IDs and exact wire bytes, new identity. */
    ASSERT(code && other && code->buffer_size == other->buffer_size
           && !memcmp(code->buffer, other->buffer, code->buffer_size));
    ASSERT(bytecode_image_identity(code) != bytecode_image_identity(other));
    process_t *parent = create_process();
    process_registration_t registration = {0};
    process_registry_t *registry = create_process_registry(&registration);
    ASSERT(parent && registry && process_extensions_allowed(parent));
    restrict_process_extensions(parent);
    process_execution_enter(parent);
    ASSERT(configure_process_host_registration(parent, &registration));
    process_execution_leave(parent);
    ASSERT(!run(parent, code));
    object_t *entry = property(parent, parent->main_thread->context->data, U"worker");
    cold_child_t *unlocked = (void *)(uintptr_t)1;
    ASSERT(prepare_cold_child(parent, entry, code, NULL, "/test/worker.goat", NULL, NULL, &unlocked)
               == COLD_CHILD_INVALID_SOURCE
           && !unlocked);
    process_execution_enter(parent);
    object_t *alias = property(parent, parent->main_thread->context->data, U"alias");
    object_t *captured = property(parent, parent->main_thread->context->data, U"captured");
    ASSERT(resolve_parent_independent_function(entry, code));
    ASSERT(resolve_parent_independent_function(alias, code));
    ASSERT(!resolve_parent_independent_function(entry, other));
    cold_child_t *child = (void *)(uintptr_t)1;
    ASSERT(prepare_cold_child(parent, entry, other, NULL, "/test/worker.goat", NULL, NULL, &child)
               == COLD_CHILD_INVALID_SOURCE
           && !child);
    ASSERT(prepare_cold_child(parent, captured, code, NULL, "/test/worker.goat", NULL, NULL, &child)
               == COLD_CHILD_INVALID_ENTRY
           && !child);
    ASSERT(rollback_cases(parent, entry, code, NULL, "/test/worker.goat"));
    cold_child_t *children[2];
    ASSERT(
        !prepare_cold_child(parent, entry, code, NULL, "/test/worker.goat", NULL, NULL, children));
    ASSERT(!prepare_cold_child(parent,
                               alias,
                               code,
                               NULL,
                               "/test/worker.goat",
                               NULL,
                               NULL,
                               children + 1));
    ASSERT(cold_child_process(children[0]) != cold_child_process(children[1]));
    ASSERT(!process_extensions_allowed(cold_child_process(children[0]))
           && !process_extensions_allowed(cold_child_process(children[1])));
    process_t *first_vm = cold_child_process(children[0]);
    process_execution_enter(first_vm);
    cold_child_t *grandchild = NULL;
    ASSERT(!prepare_cold_child(first_vm,
                               cold_child_entry(children[0]),
                               cold_child_code(children[0]),
                               NULL,
                               "/test/worker.goat",
                               NULL,
                               NULL,
                               &grandchild));
    ASSERT(!process_extensions_allowed(cold_child_process(grandchild)));
    process_execution_leave(first_vm);
    destroy_cold_child(grandchild);
    ASSERT(cold_child_code(children[0]) != cold_child_code(children[1]));
    ASSERT(cold_child_code(children[0])->buffer == code->buffer);
    ASSERT(get_function_parameter_names(entry).items[0]
           != get_function_parameter_names(cold_child_entry(children[0])).items[0]);
    process_execution_leave(parent);
    collect_garbage(parent);
    ASSERT(verify_cold(children[0], false));
    destroy_process(parent);
    ASSERT(retire_process_registration(&registration, 3));
    uint8_t status = 0;
    /* Neither cold child has reserved or joined the host's live registry. */
    ASSERT(read_process_registry_code(registry, &status) && status == 3);
    destroy_process_registry(registry);
    free_bytecode(code);
    free_bytecode(other);
    ASSERT(verify_cold(children[1], false));
    ASSERT(!process_extensions_allowed(cold_child_process(children[1])));
    destroy_cold_child(children[0]);
    ASSERT(verify_cold(children[1], false));
    destroy_cold_child(children[1]);
    return true;
}

static void count_native_destruction(void *context) {
    ++*(size_t *)context;
}

bool test_cold_child_module() {
    char text[] =
        "external marker=1;external worker=func(x){println(\"COLD-ENTRY-MUST-NOT-RUN\");throw x;};";
    module_source_t file = {.path = "cold.goat",
                            .name = "cold.goat",
                            .source = text,
                            .length = strlen(text)};
    module_sources_t sources = {.files = &file, .count = 1};
    module_compilation_t *module = NULL;
    module_compilation_error_t error = {0};
    ASSERT(compile_module_sources(&sources, &module, &error));
    module_writer_input_t input = {.metadata = module->metadata,
                                   .bytecode = {module->code->buffer, module->code->buffer_size}};
    void *archive = NULL;
    size_t size = 0;
    module_writer_error_t write_error = {0};
    ASSERT(!module_write_memory(&input, NULL, &archive, &size, &write_error));
    clear_module_writer_error(&write_error);
    char *tmp = temporary_fs_directory(NULL);
    ASSERT(tmp);
    char *prefix = join_fs_path(tmp, "goat-cold", NULL);
    ASSERT(prefix);
    char *dir = create_fs_temporary(prefix, true, NULL, NULL);
    ASSERT(dir);
    char *path = join_fs_path(dir, "cold.gbin", NULL);
    ASSERT(path);
    FILE *stream = FOPEN(path, "wb");
    ASSERT(stream && write_fs_file(stream, archive, size, path, NULL)
           && close_fs_file(stream, path, NULL));
    free_module_writer_bytes(archive);
    free_module_compilation(module);
    clear_module_compilation_error(&error);
    module_search_t *search = NULL;
    ASSERT(!prepare_module_search(path, NULL, NULL, &search, NULL));
    module_snapshot_t *snapshot = NULL;
    ASSERT(!load_module_snapshot(path, search, NULL, &snapshot, NULL));
    const char *canonical = module_search_root(search);
    process_t *parent = module_snapshot_process(snapshot);
    ASSERT(process_extensions_allowed(parent));
    restrict_process_extensions(parent);
    module_file_t *file_scope = module_files_main(module_snapshot_files(snapshot, 0));
    ASSERT(!run_module_file(parent, file_scope));
    object_t *entry = property(parent, module_file_scope(file_scope), U"worker");
    ASSERT(entry && object_function_has_parent_independence(entry));
    size_t native_destructions = 0;
    ASSERT(
        set_module_snapshot_native_state(snapshot, &native_destructions, count_native_destruction));
    process_execution_enter(parent);
    ASSERT(rollback_cases(parent, entry, NULL, snapshot, canonical));
    /* Losing the graph registration cannot be repaired using a standalone
       REPL fallback, even with the original positive function proof. */
    ASSERT(parent->primary_module_snapshot == snapshot);
    parent->primary_module_snapshot = NULL;
    parent->interactive_function_origins = true;
    cold_child_t *missing = (void *)(uintptr_t)1;
    ASSERT(!interactive_function_origin(entry));
    ASSERT(prepare_cold_child_from_entry(parent, entry, &missing) == COLD_CHILD_INVALID_SOURCE
           && !missing);
    process_t *receiver = create_process();
    ASSERT(receiver
           && capture_process_launch_arguments(parent,
                                               receiver,
                                               NULL,
                                               NULL,
                                               (object_array_t){&entry, 1},
                                               NULL,
                                               NULL)
                  == PROCESS_ARGUMENTS_UNSUPPORTED);
    ASSERT(!receiver->standalone_images && !receiver->attached_module_graphs);
    destroy_process(receiver);
    parent->interactive_function_origins = false;
    parent->primary_module_snapshot = snapshot;
    ASSERT(!native_destructions);
    ASSERT(remove_fs_entry(path, NULL)); /* All later preparation is memory-only. */
    cold_child_t *children[2];
    ASSERT(!prepare_cold_child(parent, entry, NULL, snapshot, canonical, NULL, NULL, children));
    ASSERT(!prepare_cold_child(parent, entry, NULL, snapshot, canonical, NULL, NULL, children + 1));
    ASSERT(module_snapshot_graph(cold_child_snapshot(children[0]))
           == module_snapshot_graph(snapshot));
    ASSERT(module_snapshot_extension_delivery(cold_child_snapshot(children[0]))
               == module_snapshot_extension_delivery(snapshot)
           && module_snapshot_extension_delivery(cold_child_snapshot(children[1]))
                  == module_snapshot_extension_delivery(snapshot));
    ASSERT(!process_extensions_allowed(cold_child_process(children[0]))
           && !process_extensions_allowed(cold_child_process(children[1])));
    ASSERT(module_files_identity(module_snapshot_files(cold_child_snapshot(children[0]), 0))
           != module_files_identity(module_snapshot_files(snapshot, 0)));
    ASSERT(get_function_parameter_names(entry).items[0]
           != get_function_parameter_names(cold_child_entry(children[1])).items[0]);
    process_execution_leave(parent);
    collect_garbage(parent);
    ASSERT(verify_cold(children[1], true));
    free_module_snapshot(snapshot);
    ASSERT(native_destructions == 1);
    free_module_search(search);
    ASSERT(verify_cold(children[0], true));
    destroy_cold_child(children[1]);
    ASSERT(verify_cold(children[0], true));
    destroy_cold_child(children[0]);
    ASSERT(remove_fs_entry(dir, NULL));
    FREE(path);
    FREE(dir);
    FREE(prefix);
    FREE(tmp);
    return true;
}

/** Controlled host launch: a cold preparation never creates this executor. */
typedef struct {
    cold_child_t *child;
    object_t *argument;
    process_registration_t registration;
    os_mutex_t *mutex;
    os_condition_t *condition;
    bool waiting, admitted;
    int status;
} first_call_task_t;

static void *first_call_executor(void *opaque) {
    first_call_task_t *task = opaque;
    if (lock_os_mutex(task->mutex) != OS_THREAD_OK)
        abort();
    task->waiting = true;
    if (broadcast_os_condition(task->condition) != OS_THREAD_OK)
        abort();
    while (!task->admitted)
        if (wait_os_condition(task->condition, task->mutex) != OS_THREAD_OK)
            abort();
    if (unlock_os_mutex(task->mutex) != OS_THREAD_OK)
        abort();
    module_loading_options_t options = {.mode = NATIVE_OFF};
    task->status = run_cold_child(task->child, &options, &task->argument, 1);
    return NULL;
}

static bool prepare_task(first_call_task_t *task,
                         process_t *parent,
                         bytecode_t *code,
                         const gchar_t *name,
                         int64_t argument) {
    object_t *entry = property(parent, parent->main_thread->context->data, name);
    ASSERT(entry
           && !prepare_cold_child(parent,
                                  entry,
                                  code,
                                  NULL,
                                  "/test/worker.goat",
                                  NULL,
                                  NULL,
                                  &task->child));
    process_t *child = cold_child_process(task->child);
    task->argument = create_integer_object(child, argument);
    child->gc_force_boundaries = true;
    child->resource_cleanup_enabled = true;
    ASSERT(create_os_mutex(&task->mutex) == OS_THREAD_OK);
    ASSERT(create_os_condition(&task->condition) == OS_THREAD_OK);
    return true;
}

bool test_cold_child_first_call() {
    bytecode_t *code =
        compile_source(U"var worker=func(x){return x+1;};var quitter=func(x){exit(x);};"
                       U"var faulty=func(x){throw x;};");
    ASSERT(code);
    process_t *parent = create_process();
    ASSERT(parent && !run(parent, code));
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    ASSERT(registry);
    process_execution_enter(parent);
    first_call_task_t tasks[2] = {{0}, {0}};
    ASSERT(prepare_task(tasks, parent, code, U"worker", 41));
    ASSERT(prepare_task(tasks + 1, parent, code, U"quitter", 7));
    cold_child_t *faulty = NULL, *cancelled = NULL, *required = NULL;
    object_t *worker = property(parent, parent->main_thread->context->data, U"worker");
    object_t *bad = property(parent, parent->main_thread->context->data, U"faulty");
    ASSERT(!prepare_cold_child(parent, bad, code, NULL, "/test/worker.goat", NULL, NULL, &faulty));
    ASSERT(!prepare_cold_child(parent,
                               worker,
                               code,
                               NULL,
                               "/test/worker.goat",
                               NULL,
                               NULL,
                               &cancelled));
    ASSERT(!prepare_cold_child(parent,
                               worker,
                               code,
                               NULL,
                               "/test/worker.goat",
                               NULL,
                               NULL,
                               &required));
    object_t *foreign = create_string_object(parent, STATIC_STRING(U"foreign"));
    module_loading_options_t off = {.mode = NATIVE_OFF};
    ASSERT(run_cold_child(tasks[0].child, &off, &foreign, 1) == 1);
    DECREF(foreign);
    /* Admission remains possible after a foreign-argument refusal. The test
       host registers only on start; neither preparation reserved a registry. */
    os_thread_t *executors[2];
    for (size_t i = 0; i < 2; ++i) {
        ASSERT(reserve_process_registration(&initial, &tasks[i].registration));
        ASSERT(commit_process_registration(&tasks[i].registration));
        process_t *child = cold_child_process(tasks[i].child);
        process_execution_enter(child);
        ASSERT(configure_process_host_registration(child, &tasks[i].registration));
        process_execution_leave(child);
        ASSERT(create_os_thread(&executors[i], first_call_executor, tasks + i, 0) == OS_THREAD_OK);
        ASSERT(lock_os_mutex(tasks[i].mutex) == OS_THREAD_OK);
        while (!tasks[i].waiting)
            ASSERT(wait_os_condition(tasks[i].condition, tasks[i].mutex) == OS_THREAD_OK);
        ASSERT(!child->execution && !child->active_threads);
        ASSERT(unlock_os_mutex(tasks[i].mutex) == OS_THREAD_OK);
    }
    process_execution_leave(parent);
    destroy_process(parent);
    free_bytecode(code);
    ASSERT(retire_process_registration(&initial, 3));
    uint8_t host_code = 0;
    ASSERT(!read_process_registry_code(registry, &host_code));
    for (size_t i = 2; i-- > 0;) {
        first_call_task_t *task = tasks + i;
        ASSERT(lock_os_mutex(task->mutex) == OS_THREAD_OK);
        task->admitted = true;
        ASSERT(broadcast_os_condition(task->condition) == OS_THREAD_OK);
        ASSERT(unlock_os_mutex(task->mutex) == OS_THREAD_OK);
        ASSERT(join_os_thread(executors[i], NULL) == OS_THREAD_OK);
        ASSERT(destroy_os_thread(executors[i]) == OS_THREAD_OK);
        process_t *child = cold_child_process(task->child);
        ASSERT(task->status == (i ? 7 : 0) && !child->execution && !child->active_threads);
        ASSERT(!child->gc_session && !child->finished_workers);
        if (!i) {
            object_t *result = peek_object_from_stack(child->main_thread->data_stack, 0);
            ASSERT(result && get_object_integer_value(result).value == 42);
        } else {
            ASSERT(child->explicit_vm_exit && process_stop_code(child) == 7);
        }
        ASSERT(run_cold_child(task->child, &off, &task->argument, 1) == 1);
        DECREF(task->argument);
        destroy_cold_child(task->child);
        ASSERT(retire_process_registration(&task->registration, (uint8_t)task->status));
        ASSERT(destroy_os_condition(task->condition) == OS_THREAD_OK);
        ASSERT(destroy_os_mutex(task->mutex) == OS_THREAD_OK);
        if (i)
            ASSERT(!read_process_registry_code(registry, &host_code));
    }
    ASSERT(read_process_registry_code(registry, &host_code) && host_code == 3);
    destroy_process_registry(registry);

    object_t *arg = create_integer_object(cold_child_process(faulty), 11);
    ASSERT(run_cold_child(faulty, &off, &arg, 1) == 1);
    ASSERT(get_object_integer_value(cold_child_process(faulty)->main_thread->exception.value).value
           == 11);
    DECREF(arg);
    destroy_cold_child(faulty);
    ASSERT(request_process_stop(cold_child_process(cancelled), 9));
    ASSERT(run_cold_child(cancelled, &off, NULL, 0) == 9);
    destroy_cold_child(cancelled);
    module_loading_options_t native_required = {.mode = NATIVE_REQUIRED};
    ASSERT(run_cold_child(required, &native_required, NULL, 0) == 1);
    ASSERT(!cold_child_process(required)->main_thread->finished);
    ASSERT(run_cold_child(required, &off, NULL, 0) == 1);
    destroy_cold_child(required);
    return true;
}

bool test_cold_child_argument_graph() {
    bytecode_t *code =
        compile_source(U"var worker=func(x,y){var before=x[0];x[0]=42;return [before,y[1][0]];};");
    ASSERT(code);
    process_t *parent = create_process();
    ASSERT(parent && !run(parent, code));
    process_execution_enter(parent);
    object_t *worker = property(parent, parent->main_thread->context->data, U"worker");
    cold_child_t *child = NULL;
    ASSERT(
        !prepare_cold_child(parent, worker, code, NULL, "/test/worker.goat", NULL, NULL, &child));
    object_t *one = get_static_integer_object(1);
    object_t *array = create_array_object(parent, (object_array_t){&one, 1});
    operation_result_t pushed = insert_array_elements(array, 1, &array, 1);
    ASSERT(!pushed.is_exception);
    DECREF(pushed.value);
    object_t *args[] = {array, array};
    ASSERT(capture_cold_child_arguments(child, parent, code, (object_array_t){args, 2}, NULL, NULL)
           == PROCESS_ARGUMENTS_OK);
    ASSERT(capture_cold_child_arguments(child, parent, code, (object_array_t){args, 2}, NULL, NULL)
           == PROCESS_ARGUMENTS_INVALID);
    object_t *zero = get_static_integer_object(0), *two = get_static_integer_object(2);
    operation_result_t changed =
        array->vtbl->set_index(parent, array, (object_array_t){&zero, 1}, two);
    ASSERT(!changed.is_exception);
    DECREF(changed.value);
    process_execution_leave(parent);
    process_t *target = cold_child_process(child);
    target->gc_force_boundaries = true;
    target->resource_cleanup_enabled = true;
    module_loading_options_t off = {.mode = NATIVE_OFF};
    object_t *extra = get_static_integer_object(99);
    ASSERT(run_cold_child(child, &off, &extra, 1) == 1);
    ASSERT(!run_cold_child(child, &off, NULL, 0));
    object_t *returned = peek_object_from_stack(target->main_thread->data_stack, 0);
    ASSERT(returned && returned->vtbl->type == TYPE_ARRAY);
    object_array_t values = get_array_elements(returned);
    ASSERT(values.size == 2 && get_object_integer_value(values.items[0]).value == 1
           && get_object_integer_value(values.items[1]).value == 42);
    ASSERT(get_object_integer_value(get_array_elements(array).items[0]).value == 2);
    DECREF(array);
    destroy_process(parent);
    free_bytecode(code);
    destroy_cold_child(child);
    return true;
}

bool test_process_launch_argument_identity() {
    bytecode_t *code = compile_source(
        U"const worker=func(a,b,c,d,e){"
        U"var global=Process.current().arguments;"
        U"if(global.length!=5 || arguments.length!=5 || a!=b || global[0]!=a || "
        U"global[1]!=b || arguments[0]!=a || arguments[1]!=b || c!=3.5 || d!=\"word\" || e!=null)"
        U"throw \"wrong arguments\";"
        U"if(Process.arguments.length!=0 || Process.arguments==global)throw \"prototype\";"
        U"var "
        U"caught=0;try{global[0]=null;}catch(err){if(err==Exceptions.IMMUTABLE_OBJECT)caught+=1;}"
        U"try{Process.current().arguments=[];}catch(err){if(err==Exceptions.IMMUTABLE_OBJECT)"
        U"caught+=1;}"
        U"try{arguments.push(0);}catch(err){if(err==Exceptions.IMMUTABLE_OBJECT)caught+=1;}"
        U"if(caught!=3)throw \"mutability\";"
        U"a[0]=42;"
        U"var observed=join(spawn(func(x){var all=Process.current().arguments;"
        U"if(all.length!=5 || all[0]!=x || all[0][0]!=42)throw \"worker arguments\";"
        U"x[0]=43;return all;},a));"
        U"if(observed!=global || a[0]!=43 || arguments[0][0]!=43 || global[0][0]!=43)"
        U"throw \"lost alias\";"
        U"spawn(func(){Process.current().arguments[0][0]=46;});"
        U"return [global,arguments,a,b,c,d,e];};"
        U"const empty=func(){return [arguments,Process.current().arguments,Process.arguments];};");
    bytecode_t *file = compile_source(
        U"const global=Process.current().arguments;"
        U"if(Process.arguments.length!=0 || Process.arguments==global)throw \"prototype\";"
        U"var observed=global;"
        U"if(global.length!=0){"
        U"if(global.length!=5 || global[0]!=global[1] || global[2]!=3.5 || "
        U"global[3]!=\"word\" || global[4]!=null)throw \"file arguments\";"
        U"var "
        U"caught=0;try{global.push(0);}catch(err){if(err==Exceptions.IMMUTABLE_OBJECT)caught+=1;}"
        U"try{Process.current().arguments=[];}catch(err){if(err==Exceptions.IMMUTABLE_OBJECT)"
        U"caught+=1;}"
        U"if(caught!=2)throw \"file mutability\";"
        U"global[0][0]=44;"
        U"observed=join(spawn(func(x){var all=Process.current().arguments;"
        U"if(all[0]!=x || all[0][0]!=44)throw \"file worker\";x[0]=45;return all;},global[1]));"
        U"if(observed!=global || global[0][0]!=45)throw \"file alias\";"
        U"spawn(func(){Process.current().arguments[1][0]=47;});};");
    ASSERT(code && file);
    process_t *parent = create_process();
    ASSERT(parent && !run(parent, code));
    process_execution_enter(parent);
    /* The parent executed without ever requesting Process.current().arguments.
       A lazily empty slot does not make it a new launch target. */
    ASSERT(!parent->current_process.arguments
           && !publish_owned_launch_arguments(parent, (object_array_t){0}));
    object_t *scope = parent->main_thread->context->data;
    object_t *worker = property(parent, scope, U"worker"),
             *empty = property(parent, scope, U"empty");
    ASSERT(worker && empty && object_function_has_parent_independence(worker));
    object_t *one = get_static_integer_object(1);
    object_t *data = create_array_object(parent, (object_array_t){&one, 1});
    operation_result_t self = insert_array_elements(data, 1, &data, 1);
    ASSERT(!self.is_exception);
    DECREF(self.value);
    object_t *real = create_real_number_object(parent, 3.5);
    object_t *word = create_string_object(parent, STATIC_STRING(U"word"));
    object_t *values[] = {data, data, real, word, get_null_object()};
    cold_child_t *function[2] = {0};
    ASSERT(!prepare_cold_child(parent,
                               worker,
                               code,
                               NULL,
                               "/launch/function.goat",
                               NULL,
                               NULL,
                               function));
    ASSERT(!prepare_cold_child(parent,
                               empty,
                               code,
                               NULL,
                               "/launch/empty.goat",
                               NULL,
                               NULL,
                               function + 1));
    process_t *files[2] = {create_process(), create_process()};
    for (size_t i = 0; i < 2; ++i) {
        process_t *f = cold_child_process(function[i]);
        ASSERT(files[i]
               && prepare_process_launch(files[i], files[i]->module, 0, "/launch/file.goat"));
        object_array_t args = i ? (object_array_t){0} : (object_array_t){values, 5};
        size_t roots = f->gc_roots_size, file_roots = files[i]->gc_roots_size;
        object_t *forbidden = &parent->current_process.base;
        ASSERT(capture_cold_child_arguments(function[i],
                                            parent,
                                            code,
                                            (object_array_t){&forbidden, 1},
                                            NULL,
                                            NULL)
               == PROCESS_ARGUMENTS_UNSUPPORTED);
        ASSERT(capture_process_launch_arguments(parent,
                                                files[i],
                                                code,
                                                file,
                                                (object_array_t){&forbidden, 1},
                                                NULL,
                                                NULL)
               == PROCESS_ARGUMENTS_UNSUPPORTED);
        ASSERT(!f->current_process.arguments && !files[i]->current_process.arguments
               && f->gc_roots_size == roots && files[i]->gc_roots_size == file_roots);
        ASSERT(capture_cold_child_arguments(function[i], parent, code, args, NULL, NULL)
               == PROCESS_ARGUMENTS_OK);
        ASSERT(capture_process_launch_arguments(parent, files[i], code, file, args, NULL, NULL)
               == PROCESS_ARGUMENTS_OK);
        ASSERT(f->gc_roots_size == roots && files[i]->gc_roots_size == file_roots);
        ASSERT(capture_cold_child_arguments(function[i], parent, code, args, NULL, NULL)
               == PROCESS_ARGUMENTS_INVALID);
        ASSERT(capture_process_launch_arguments(parent, files[i], code, file, args, NULL, NULL)
               == PROCESS_ARGUMENTS_INVALID);
        ASSERT(f->current_process.arguments && files[i]->current_process.arguments);
        ASSERT(is_read_only_array(f->current_process.arguments)
               && is_read_only_array(files[i]->current_process.arguments));
        ASSERT(get_array_elements(f->current_process.arguments).size == args.size
               && get_array_elements(files[i]->current_process.arguments).size == args.size);
        collect_garbage(f);
        collect_garbage(files[i]);
    }
    DECREF(real);
    DECREF(word);
    process_execution_leave(parent);
    module_loading_options_t off = {.mode = NATIVE_OFF};
    for (size_t i = 0; i < 2; ++i) {
        process_t *f = cold_child_process(function[i]);
        object_t *published = f->current_process.arguments;
        object_array_t original = get_array_elements(published);
        f->gc_force_boundaries = true;
        ASSERT(!run_cold_child(function[i], &off, NULL, 0));
        ASSERT(!f->active_threads && !f->execution && !f->finished_workers
               && published == f->current_process.arguments);
        object_array_t result =
            get_array_elements(peek_object_from_stack(f->main_thread->data_stack, 0));
        if (!i) {
            ASSERT(result.size == 7 && result.items[0] == published
                   && result.items[2] == original.items[0] && result.items[3] == original.items[1]);
            object_array_t local = get_array_elements(result.items[1]);
            ASSERT(local.size == 5);
            for (size_t j = 0; j < local.size; ++j)
                ASSERT(local.items[j] == original.items[j]
                       && result.items[j + 2] == original.items[j]);
            ASSERT(original.items[0]->process == f && original.items[0] != data
                   && get_array_elements(original.items[0]).items[1] == original.items[0]
                   && get_object_integer_value(get_array_elements(original.items[0]).items[0]).value
                          == 46);
        } else {
            ASSERT(result.size == 3 && result.items[1] == published
                   && !get_array_elements(result.items[0]).size
                   && !get_array_elements(result.items[2]).size && result.items[2] != published);
        }
        ASSERT(get_object_integer_value(get_array_elements(data).items[0]).value == 1);
        process_t *script = files[i];
        object_t *file_args = script->current_process.arguments;
        script->gc_force_boundaries = true;
        process_execution_enter(script);
        ASSERT(configure_native_vm_exit(script));
        process_execution_leave(script);
        ASSERT(!run(script, file) && !script->active_threads && !script->finished_workers);
        ASSERT(script->current_process.arguments == file_args
               && property(script, script->main_thread->context->data, U"observed") == file_args);
        object_array_t file_values = get_array_elements(file_args);
        if (!i) {
            ASSERT(
                file_values.items[0] == file_values.items[1]
                && file_values.items[0]->process == script
                && file_values.items[0] != original.items[0]
                && get_object_integer_value(get_array_elements(file_values.items[0]).items[0]).value
                       == 47);
        } else {
            ASSERT(!file_values.size);
        }
        ASSERT(get_object_integer_value(get_array_elements(data).items[0]).value == 1);
        destroy_cold_child(function[i]);
        destroy_process(script);
    }
    DECREF(data);
    destroy_process(parent);
    free_bytecode(file);
    free_bytecode(code);
    return true;
}

typedef struct {
    byte_buffer_t buffer;
    size_t writes, closes, disposals;
} cold_file_output_t;

static int cold_output_write(void *payload, const uint8_t *data, size_t count, size_t *used) {
    cold_file_output_t *output = payload;
    byte_buffer_t source = {.data = (uint8_t *)data, .length = count, .capacity = count};
    if (!byte_buffer_append(&output->buffer, &source, 0, count))
        return 1;
    output->writes++;
    *used = count;
    return 0;
}

static int cold_output_flush(void *payload) {
    return 0;
}

static int cold_output_close(void *payload) {
    ((cold_file_output_t *)payload)->closes++;
    return 0;
}

static void cold_output_dispose(void *payload) {
    ((cold_file_output_t *)payload)->disposals++;
}

static bool
cold_output_attach(process_t *child, standard_channel_t channel, cold_file_output_t *payload) {
    static const byte_stream_backend_t backend = {.write = cold_output_write,
                                                  .flush = cold_output_flush};
    resource_control_t *control =
        create_resource_control(payload, cold_output_close, cold_output_dispose);
    ASSERT(control && !child->standard_streams[channel]);
    child->standard_streams[channel] =
        create_native_byte_stream(child, control, &backend, STREAM_WRITABLE, NULL);
    ASSERT(child->standard_streams[channel]);
    return true;
}

/* The production exit path waits for outcomes, not disposal. Track only this
 * fixture's native lanes so its stack-owned sinks outlive every callback. */
typedef struct cold_file_exit_lanes_t cold_file_exit_lanes_t;

typedef struct {
    cold_file_exit_lanes_t *owner;
    os_thread_function_t run;
    void *argument;
    os_thread_t *thread;
} cold_file_exit_lane_t;

struct cold_file_exit_lanes_t {
    cold_file_exit_lane_t lanes[2];
    os_mutex_t *mutex;
    os_condition_t *changed;
    size_t count, finished;
};

static _Thread_local cold_file_exit_lanes_t *arming_cold_file_exit;

static void *run_cold_file_exit_lane(void *argument) {
    cold_file_exit_lane_t *lane = argument;
    cold_file_exit_lanes_t *owner = lane->owner;
    void *result = lane->run(lane->argument);
    if (lock_os_mutex(owner->mutex) != OS_THREAD_OK)
        abort();
    ++owner->finished;
    if (broadcast_os_condition(owner->changed) != OS_THREAD_OK
        || unlock_os_mutex(owner->mutex) != OS_THREAD_OK)
        abort();
    return result;
}

static os_thread_status_t track_cold_file_exit_lane(os_thread_function_t run, void *argument) {
    cold_file_exit_lanes_t *owner = arming_cold_file_exit;
    if (!owner || owner->count >= 2)
        abort();
    cold_file_exit_lane_t *lane = owner->lanes + owner->count;
    *lane = (cold_file_exit_lane_t){.owner = owner, .run = run, .argument = argument};
    os_thread_status_t status = create_os_thread(&lane->thread, run_cold_file_exit_lane, lane, 0);
    if (status == OS_THREAD_OK)
        ++owner->count;
    return status;
}

static bool arm_cold_file_exit_lanes(process_t *process, cold_file_exit_lanes_t *owner) {
    if (arming_cold_file_exit || create_os_mutex(&owner->mutex) != OS_THREAD_OK
        || create_os_condition(&owner->changed) != OS_THREAD_OK)
        abort();
    exit_flush_platform_t platform = {.launch = track_cold_file_exit_lane};
    process_execution_enter(process);
    arming_cold_file_exit = owner;
    bool configured = configure_native_vm_exit_platform(process, &platform);
    arming_cold_file_exit = NULL;
    process_execution_leave(process);
    return configured;
}

static void join_cold_file_exit_lanes(cold_file_exit_lanes_t *owner) {
    if (lock_os_mutex(owner->mutex) != OS_THREAD_OK)
        abort();
    uint64_t deadline = child_deadline_after(10000);
    while (owner->finished != owner->count) {
        if (wait_os_condition_until(owner->changed, owner->mutex, deadline) != OS_THREAD_OK) {
            // Fail the test process instead of returning with a live stack sink.
            fprintf(stderr, "Cold file exit lanes did not finish before the test deadline\n");
            abort();
        }
    }
    if (unlock_os_mutex(owner->mutex) != OS_THREAD_OK)
        abort();
    for (size_t i = 0; i < owner->count; ++i)
        if (join_os_thread(owner->lanes[i].thread, NULL) != OS_THREAD_OK
            || destroy_os_thread(owner->lanes[i].thread) != OS_THREAD_OK)
            abort();
    if (destroy_os_condition(owner->changed) != OS_THREAD_OK
        || destroy_os_mutex(owner->mutex) != OS_THREAD_OK)
        abort();
}

static bool cold_file_write(const char *path, const char *text) {
    FILE *file = FOPEN(path, "wb");
    ASSERT(file && FWRITE(text, 1, strlen(text), file) == strlen(text) && !FCLOSE(file));
    return true;
}

typedef struct {
    cold_child_t *child;
    process_completion_t *completion;
    process_registration_t *registration;
    os_mutex_t *mutex;
    os_condition_t *condition;
    size_t *ready;
    bool *go;
    int status;
    bool published, before_first_instruction;
} cold_file_task_t;

static void *cold_file_executor(void *context) {
    cold_file_task_t *task = context;
    if (lock_os_mutex(task->mutex) != OS_THREAD_OK)
        abort();
    ++*task->ready;
    if (broadcast_os_condition(task->condition) != OS_THREAD_OK)
        abort();
    while (!*task->go)
        if (wait_os_condition(task->condition, task->mutex) != OS_THREAD_OK)
            abort();
    if (unlock_os_mutex(task->mutex) != OS_THREAD_OK)
        abort();
    module_loading_options_t off = {.mode = NATIVE_OFF};
    task->status = run_cold_child(task->child, &off, NULL, 0);
    if (task->completion) {
        /* This host uses the ordinary completion record. It may finish before
           the start coordinator resumes; publish only after child teardown. */
        process_t *process = cold_child_process(task->child);
        task->before_first_instruction = !process->launch_module && !process->main_thread->finished
                                         && !process->execution && !process->active_threads;
        destroy_cold_child(task->child);
        task->child = NULL;
        if (!retire_process_registration(task->registration, (uint8_t)task->status))
            abort();
        process_finisher_t finisher = {0};
        process_outcome_t outcome = {PROCESS_RETURNED, (uint8_t)task->status};
        task->published = claim_process_completion(task->completion, outcome, &finisher)
                          && publish_process_completion(&finisher)
                          && !claim_process_completion(task->completion, outcome, &finisher);
    }
    return NULL;
}

static bool cold_file_run_pair(cold_file_task_t *tasks) {
    os_mutex_t *mutex;
    os_condition_t *condition;
    size_t ready = 0;
    bool go = false;
    ASSERT(create_os_mutex(&mutex) == OS_THREAD_OK
           && create_os_condition(&condition) == OS_THREAD_OK);
    os_thread_t *threads[2];
    for (size_t i = 0; i < 2; ++i) {
        tasks[i].mutex = mutex;
        tasks[i].condition = condition;
        tasks[i].ready = &ready;
        tasks[i].go = &go;
        ASSERT(create_os_thread(threads + i, cold_file_executor, tasks + i, 0) == OS_THREAD_OK);
    }
    ASSERT(lock_os_mutex(mutex) == OS_THREAD_OK);
    while (ready != 2) {
        ASSERT(wait_os_condition(condition, mutex) == OS_THREAD_OK);
    }
    go = true;
    ASSERT(broadcast_os_condition(condition) == OS_THREAD_OK
           && unlock_os_mutex(mutex) == OS_THREAD_OK);
    for (size_t i = 0; i < 2; ++i) {
        if (tasks[i].completion) {
            process_waiter_t waiter = register_process_waiter(tasks[i].completion);
            process_outcome_t outcome = wait_process_completion(&waiter);
            ASSERT(outcome.code == 1);
        }
        ASSERT(join_os_thread(threads[i], NULL) == OS_THREAD_OK
               && destroy_os_thread(threads[i]) == OS_THREAD_OK);
    }
    ASSERT(destroy_os_condition(condition) == OS_THREAD_OK
           && destroy_os_mutex(mutex) == OS_THREAD_OK);
    return true;
}

bool test_deferred_cold_file_entry() {
    char *tmp = temporary_fs_directory(NULL);
    ASSERT(tmp);
    char *prefix = join_fs_path(tmp, "goat-cold-file", NULL);
    char *dir = create_fs_temporary(prefix, true, NULL, NULL);
    FREE(prefix);
    FREE(tmp);
    ASSERT(dir);
    char *canonical = canonical_fs_path(dir, NULL);
    char *paths[] = {join_fs_path(dir, "worker.goat", NULL),
                     join_fs_path(dir, "empty.goat", NULL),
                     join_fs_path(dir, "missing.goat", NULL),
                     join_fs_path(dir, "syntax.goat", NULL),
                     join_fs_path(dir, "exit.goat", NULL)};
    char *include = join_fs_path(dir, "helper.goat", NULL);
    char *modules = join_fs_path(dir, "modules", NULL);
    char *dep_dir = join_fs_path(modules, "cold-file-dep", NULL);
    char *dep_source = join_fs_path(dir, "dependency.goat", NULL);
    char *descriptor = join_fs_path(dir, "dependency.gmod", NULL);
    char *archive = join_fs_path(dep_dir, "1.gbin", NULL);
    ASSERT(canonical && create_fs_directory(modules, NULL) && create_fs_directory(dep_dir, NULL));
    ASSERT(cold_file_write(dep_source,
                           "external main=__main__;external dir=__dir__;external value=7;"
                           "external worker=func(x){return x+1;};"));
    ASSERT(cold_file_write(descriptor,
                           "{\"formatVersion\":1,\"name\":\"cold-file-dep\",\"version\":\"1\","
                           "\"main\":\"dependency.goat\"}"));
    module_sources_t *sources = NULL;
    ASSERT(!module_sources_read(descriptor, true, NULL, &sources, NULL));
    module_compilation_t *compilation = NULL;
    ASSERT(compile_module_sources(sources, &compilation, NULL));
    module_writer_input_t input = {
        .metadata = compilation->metadata,
        .bytecode = {compilation->code->buffer, compilation->code->buffer_size}};
    ASSERT(!module_write_file(archive, &input, NULL, NULL));
    free_module_compilation(compilation);
    free_module_sources(sources);
    ASSERT(cold_file_write(paths[0], "throw \"stale source must never execute\";"));
    ASSERT(cold_file_write(paths[3], "const broken = ;"));
    process_t *parent = create_process();
    ASSERT(parent && process_extensions_allowed(parent));
    restrict_process_extensions(parent);
    process_execution_enter(parent);
    object_t *one = get_static_integer_object(1);
    object_t *data = create_array_object(parent, (object_array_t){&one, 1});
    operation_result_t cycle = insert_array_elements(data, 1, &data, 1);
    ASSERT(!cycle.is_exception);
    DECREF(cycle.value);
    object_t *text = create_string_object(parent, STATIC_STRING(U"word"));
    object_t *args[] = {get_static_integer_object(42), data, data, text, get_null_object()};
    cold_child_t *children[5] = {0};
    cold_file_output_t output[5] = {0}, errors[5] = {0};
    object_t *empty = create_string_object(parent, EMPTY_STRING_VALUE);
    ASSERT(prepare_cold_file_child(parent, empty, NULL, NULL, children) == COLD_CHILD_INVALID_ENTRY
           && !children[0]);
    DECREF(empty);
    const gchar_t embedded[] = {U'a', 0, U'b'};
    object_t *bad = create_string_object(parent, (string_value_t){embedded, 3, false});
    ASSERT(prepare_cold_file_child(parent, bad, NULL, NULL, children) == COLD_CHILD_INVALID_ENTRY
           && !children[0]);
    DECREF(bad);
    object_t *absent = create_string_object(parent, decode_utf8(paths[2]));
    for (cold_child_stage_t stage = COLD_CHILD_LEASE_READY; stage <= COLD_CHILD_ROOT_READY;
         ++stage) {
        ASSERT(prepare_cold_file_child(parent, absent, stop_at, &stage, children)
                   == COLD_CHILD_CANCELLED
               && !children[0]);
    }
    DECREF(absent);
    for (size_t i = 0; i < 5; ++i) {
        object_t *name = create_string_object(parent, decode_utf8(paths[i]));
        ASSERT(!prepare_cold_file_child(parent, name, NULL, NULL, children + i));
        DECREF(name); /* Native name copy survives parent heap destruction. */
        process_t *child = cold_child_process(children[i]);
        ASSERT(!process_extensions_allowed(child));
        ASSERT(!cold_child_code(children[i]) && !child->launch_module && !child->module_files
               && !child->execution && !child->active_threads);
        ASSERT(
            capture_cold_child_arguments(children[i],
                                         parent,
                                         NULL,
                                         i == 0 ? (object_array_t){args, 5} : (object_array_t){0},
                                         NULL,
                                         NULL)
            == PROCESS_ARGUMENTS_OK);
        ASSERT(cold_output_attach(child, STANDARD_OUTPUT, output + i));
        ASSERT(cold_output_attach(child, STANDARD_ERROR, errors + i));
        child->gc_force_boundaries = true;
        collect_garbage(child);
    }
    DECREF(text);
    cold_child_t *same_file = NULL;
    cold_file_output_t same_output = {0}, same_error = {0};
    object_t *same_name = create_string_object(parent, decode_utf8(paths[1]));
    ASSERT(!prepare_cold_file_child(parent, same_name, NULL, NULL, &same_file));
    DECREF(same_name);
    process_t *same_vm = cold_child_process(same_file);
    ASSERT(cold_output_attach(same_vm, STANDARD_OUTPUT, &same_output)
           && cold_output_attach(same_vm, STANDARD_ERROR, &same_error));
    cold_child_t *managed_error = NULL;
    object_t *missing = create_string_object(parent, decode_utf8(paths[2]));
    ASSERT(!prepare_cold_file_child(parent, missing, NULL, NULL, &managed_error));
    DECREF(missing);
    process_t *managed_vm = cold_child_process(managed_error);
    operation_result_t bytes = create_byte_array_literal(managed_vm->main_thread, NULL, 0);
    ASSERT(!bytes.is_exception);
    operation_result_t stream =
        open_byte_array_stream(bytes.value, NULL, 0, managed_vm->main_thread);
    ASSERT(!stream.is_exception);
    managed_vm->standard_streams[STANDARD_ERROR] = stream.value;
    DECREF(bytes.value); /* The stream itself traces its child-owned ByteArray. */
    collect_garbage(managed_vm);
    process_execution_leave(parent);
    /* Both the replacement of an existing source and creation of an absent
       one happen after cold preparation: no read/compile is allowed earlier. */
    ASSERT(cold_file_write(
        include,
        "public main=__main__;public dir=__dir__;public var blocked=false;"
        "try{exit(55);}catch(e){blocked=e==Exceptions.EXIT_DURING_INITIALIZATION;};"));
    ASSERT(cold_file_write(
        paths[0],
        "const h=include \"helper.goat\";const lib=import \"cold-file-dep@1\";"
        "if(!__main__ || h.main || lib.main || h.dir!=__dir__ || lib.dir!=__dir__ || !h.blocked)"
        "throw \"entry context\";"
        "const args=Process.current().arguments;"
        "if(args.length!=5 || args[0]!=42 || args[1]!=args[2] || args[3]!=\"word\" || "
        "args[4]!=null)"
        "throw \"wrong copied arguments\";"
        "public retainedChild=Process.create(lib.worker,41);"
        "if(!retainedChild.instanceOf(Process))throw \"attached child\";"
        "args[1][0]=lib.value;println(args[0]);println(args[2][0]);"));
    ASSERT(cold_file_write(
        paths[1],
        "if(!__main__ || Process.current().arguments.length!=0)throw 9;println(99);"));
    ASSERT(cold_file_write(paths[4], "exit(7);println(99);"));
    cold_file_task_t running[] = {{.child = children[0]}, {.child = children[1]}};
    ASSERT(cold_file_run_pair(running));
    ASSERT(!running[0].status && !running[1].status);
    module_loading_options_t same_loading = {.mode = NATIVE_OFF};
    ASSERT(!run_cold_child(same_file, &same_loading, NULL, 0));
    module_snapshot_t *first_file = cold_child_process(children[1])->attached_module_graphs;
    module_snapshot_t *duplicate_file = same_vm->attached_module_graphs;
    ASSERT(first_file && duplicate_file
           && module_snapshot_graph(first_file) != module_snapshot_graph(duplicate_file)
           && !strcmp(module_graph_node(module_snapshot_graph(first_file), 0)->hash,
                      module_graph_node(module_snapshot_graph(duplicate_file), 0)->hash)
           && module_snapshot_extension_delivery(first_file)
                  != module_snapshot_extension_delivery(duplicate_file));
    destroy_cold_child(same_file);
    ASSERT(same_output.closes == 1 && same_output.disposals == 1 && same_error.closes == 1
           && same_error.disposals == 1 && !same_error.buffer.length);
    byte_buffer_destroy(&same_output.buffer);
    byte_buffer_destroy(&same_error.buffer);

#ifdef _WIN32
    const char expected[] = "42\r\n7\r\n", expected_empty[] = "99\r\n";
#else
    const char expected[] = "42\n7\n", expected_empty[] = "99\n";
#endif
    ASSERT(output[0].buffer.length == sizeof(expected) - 1
           && output[1].buffer.length == sizeof(expected_empty) - 1
           && !memcmp(output[0].buffer.data, expected, sizeof(expected) - 1)
           && !memcmp(output[1].buffer.data, expected_empty, sizeof(expected_empty) - 1));
    ASSERT(!errors[0].buffer.length && !errors[1].buffer.length);
    process_t *child = cold_child_process(children[0]);
    module_snapshot_t *graph = child->attached_module_graphs;
    object_t *root_scope = module_file_scope(module_files_main(module_snapshot_files(graph, 0)));
    object_t *nested_handle = property(child, root_scope, U"retainedChild");
    cold_child_t *nested = created_process_child(nested_handle);
    ASSERT(nested && cold_child_snapshot(nested)
           && module_snapshot_graph(cold_child_snapshot(nested)) == module_snapshot_graph(graph));
    ASSERT(module_snapshot_extension_delivery(cold_child_snapshot(nested))
           == module_snapshot_extension_delivery(graph));
    process_t *nested_vm = cold_child_process(nested);
    ASSERT(nested_vm != child && !nested_vm->active_threads && !nested_vm->host_registration);
    ASSERT(cold_child_arguments(nested).size == 1
           && get_object_integer_value(cold_child_arguments(nested).items[0]).value == 41);
    object_array_t copied = get_array_elements(child->current_process.arguments);
    ASSERT(copied.items[1]->process == child && copied.items[1] == copied.items[2]
           && get_array_elements(copied.items[1]).items[1] == copied.items[1]
           && get_object_integer_value(get_array_elements(copied.items[1]).items[0]).value == 7
           && get_object_integer_value(get_array_elements(data).items[0]).value == 1);
    string_value_t actual = convert_object_to_string(child->launch_directory);
    char *startup = encode_utf8_view(VALUE_TO_VIEW(actual), NULL);
    FREE_STRING(actual);
    ASSERT(startup && !strcmp(startup, canonical));
    FREE(startup);
    destroy_cold_child(children[0]);
    destroy_cold_child(children[1]);
    DECREF(data);
    destroy_process(parent); /* Remaining cold paths and output ownership are independent. */
    /* Fast failure before the host resumes: use ordinary completion records to
       collect exactly one result even with no executed Goat instruction. */
    cold_file_task_t failed[] = {{.child = children[2]}, {.child = children[3]}};
    process_registration_t initial = {0}, registrations[2] = {{0}, {0}};
    process_registry_t *registry = create_process_registry(&initial);
    ASSERT(registry);
    for (size_t i = 0; i < 2; ++i) {
        ASSERT(reserve_process_registration(&initial, registrations + i)
               && commit_process_registration(registrations + i));
        failed[i].registration = registrations + i;
        process_t *process = cold_child_process(failed[i].child);
        process_execution_enter(process);
        ASSERT(configure_process_host_registration(process, registrations + i));
        process_execution_leave(process);
        failed[i].completion = create_process_completion();
        ASSERT(failed[i].completion);
        uint64_t reservation = reserve_process_start(failed[i].completion);
        ASSERT(reservation && resolve_process_start(failed[i].completion, reservation, true));
    }
    ASSERT(retire_process_registration(&initial, 0));
    uint8_t selected = 0;
    ASSERT(!read_process_registry_code(registry, &selected));
    ASSERT(cold_file_run_pair(failed));
    ASSERT(read_process_registry_code(registry, &selected) && !selected);
    destroy_process_registry(registry);
    for (size_t i = 0; i < 2; ++i) {
        ASSERT(failed[i].status == 1 && failed[i].published && !failed[i].child
               && failed[i].before_first_instruction && !output[i + 2].buffer.length
               && errors[i + 2].buffer.length && errors[i + 2].writes == 1);
        const char *basename = i ? "syntax.goat" : "missing.goat";
        byte_buffer_t *bytes = &errors[i + 2].buffer;
        bool contains = false;
        for (size_t offset = 0; offset + strlen(basename) <= bytes->length; ++offset)
            if (!memcmp(bytes->data + offset, basename, strlen(basename)))
                contains = true;
        ASSERT(contains);
        ASSERT(!reserve_process_start(failed[i].completion));
        release_process_completion(failed[i].completion);
    }
    module_loading_options_t off = {.mode = NATIVE_OFF};
    ASSERT(run_cold_child(managed_error, &off, NULL, 0) == 1);
    object_t *captured_error = byte_array_stream_transfer_source(
        (stream_object_t *)managed_vm->standard_streams[STANDARD_ERROR]);
    ASSERT(captured_error && get_byte_array_storage(captured_error)->length);
    size_t captured_length = get_byte_array_storage(captured_error)->length;
    ASSERT(run_cold_child(managed_error, &off, NULL, 0) == 1
           && get_byte_array_storage(captured_error)->length == captured_length);
    destroy_cold_child(managed_error);
    cold_file_exit_lanes_t exit_lanes = {0};
    bool configured = arm_cold_file_exit_lanes(cold_child_process(children[4]), &exit_lanes);
    int first_exit = run_cold_child(children[4], &off, NULL, 0);
    bool explicit_exit = cold_child_process(children[4])->explicit_vm_exit;
    bool silent_exit = !output[4].buffer.length && !errors[4].buffer.length;
    int repeated_exit = run_cold_child(children[4], &off, NULL, 0);
    destroy_cold_child(children[4]);
    // Preserve the nonblocking VM teardown contract: only the test owns and
    // joins these lanes, before any assertion can return with live sinks.
    join_cold_file_exit_lanes(&exit_lanes);
    ASSERT(configured && exit_lanes.count == 2 && first_exit == 7 && explicit_exit);
    ASSERT(silent_exit);
    ASSERT(repeated_exit == 1);
    for (size_t i = 0; i < 5; ++i) {
        ASSERT(output[i].closes == 1 && output[i].disposals == 1 && errors[i].closes == 1
               && errors[i].disposals == 1);
        byte_buffer_destroy(&output[i].buffer);
        byte_buffer_destroy(&errors[i].buffer);
        FREE(paths[i]);
    }
    ASSERT(remove_fs_tree(dir, NULL));
    FREE(canonical);
    FREE(dir);
    FREE(include);
    FREE(modules);
    FREE(dep_dir);
    FREE(dep_source);
    FREE(descriptor);
    FREE(archive);
    return true;
}

/* Captures source-time native compiler policy in the real native_call
 * integration lane, which already requires a working host C toolchain. */
bool test_cold_file_native_modes(const char *path) {
    process_t *parent = create_process();
    ASSERT(parent);
    process_execution_enter(parent);
    object_t *name = create_string_object(parent, decode_utf8(path));
    object_t *value = get_static_integer_object(41);
    cold_child_t *children[2] = {0};
    cold_file_output_t output[2] = {0}, errors[2] = {0};
    for (size_t i = 0; i < 2; ++i) {
        ASSERT(!prepare_cold_file_child(parent, name, NULL, NULL, children + i));
        ASSERT(capture_cold_child_arguments(children[i],
                                            parent,
                                            NULL,
                                            (object_array_t){&value, 1},
                                            NULL,
                                            NULL)
               == PROCESS_ARGUMENTS_OK);
        process_t *child = cold_child_process(children[i]);
        ASSERT(cold_output_attach(child, STANDARD_OUTPUT, output + i));
        ASSERT(cold_output_attach(child, STANDARD_ERROR, errors + i));
    }
    DECREF(name);
    process_execution_leave(parent);
    destroy_process(parent);
    for (size_t i = 0; i < 2; ++i) {
        module_loading_options_t loading = {.mode = i ? NATIVE_REQUIRED : NATIVE_AUTO};
        ASSERT(!run_cold_child(children[i], &loading, NULL, 0));
        process_t *child = cold_child_process(children[i]);
        module_loading_statistics_t stats = {0};
        ASSERT(module_snapshot_native_statistics(child->attached_module_graphs, 0, &stats)
               && stats.bound_functions && stats.loader_attempts == 1
               && child->main_thread->native_attempts);
#ifdef _WIN32
        const char expected[] = "42\r\n";
#else
        const char expected[] = "42\n";
#endif
        ASSERT(output[i].buffer.length == sizeof(expected) - 1
               && !memcmp(output[i].buffer.data, expected, sizeof(expected) - 1)
               && !errors[i].buffer.length);
        destroy_cold_child(children[i]);
        ASSERT(output[i].closes == 1 && output[i].disposals == 1 && errors[i].closes == 1
               && errors[i].disposals == 1);
        byte_buffer_destroy(&output[i].buffer);
        byte_buffer_destroy(&errors[i].buffer);
    }
    return true;
}

static bool text_is(object_t *object, const gchar_t *expected);

static size_t created_handles(process_t *parent) {
    size_t count = 0;
    for (object_t *object = parent->objects.head; object; object = object->next)
        count += created_process_child(object) != NULL;
    return count;
}

bool test_public_process_creation() {
    ASSERT(
        !compile_source(U"const n=5;const captured=func(){return n;};Process.create(captured);"));
    bytecode_t *code = compile_source(
        U"const worker=func(x){println(\"MUST NOT RUN\");return x;};"
        U"var data=[7];data.push(data);"
        U"var a=Process.create(worker,data,data,3.5,\"word\");"
        U"var b=Process.create(\"missing-file.goat\",data,42);"
        U"const zero=Process.create(worker);const zeroFile=Process.create(\"missing.goat\");"
        U"const release=func(){Process.create(worker,1);};release();"
        U"const cycles=func(){var x=[];x.push(x);x.push(Process.create(worker,2));};cycles();"
        U"data[0]=99;");
    ASSERT(code);
    process_t *parent = create_process();
    ASSERT(parent && !run(parent, code));
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *a = property(parent, scope, U"a"), *b = property(parent, scope, U"b");
    object_t *data = property(parent, scope, U"data");
    ASSERT(a && b && data);
    cold_child_t *first = created_process_child(a), *second = created_process_child(b);
    ASSERT(first && second && first != second);
    ASSERT(get_object_prototypes(a).size == 1
           && get_object_prototypes(a).items[0] == &parent->process_proto.base);
    ASSERT(a != &parent->current_process.base && b != &parent->current_process.base);
    process_t *f = cold_child_process(first), *g = cold_child_process(second);
    ASSERT(f && g && f != g && f != parent && g != parent);
    ASSERT(process_extensions_allowed(parent) && process_extensions_allowed(f)
           && process_extensions_allowed(g));
    object_array_t x = cold_child_arguments(first), y = cold_child_arguments(second);
    ASSERT(x.size == 4 && y.size == 2 && x.items[0] == x.items[1] && x.items[0] != data
           && x.items[0]->process == f && y.items[0]->process == g && y.items[0] != x.items[0]);
    ASSERT(get_object_integer_value(get_array_elements(x.items[0]).items[0]).value == 7
           && get_object_integer_value(get_array_elements(y.items[0]).items[0]).value == 7
           && get_object_integer_value(get_array_elements(data).items[0]).value == 99);
    ASSERT(get_array_elements(x.items[0]).items[1] == x.items[0]
           && get_array_elements(y.items[0]).items[1] == y.items[0]);
    ASSERT(get_object_real_value(x.items[2]).value == 3.5 && text_is(x.items[3], U"word"));
    ASSERT(get_object_integer_value(y.items[1]).value == 42 && !g->launch_module
           && !g->module_files);
    ASSERT(!f->active_threads && !f->execution && !f->host_registration && !g->active_threads
           && !g->execution && !g->host_registration);
    ASSERT(cold_child_code(first) && !cold_child_code(second));
    ASSERT(bytecode_image_identity(cold_child_code(first)) == bytecode_image_identity(code));
    ASSERT(!cold_child_arguments(created_process_child(property(parent, scope, U"zero"))).size);
    ASSERT(!cold_child_arguments(created_process_child(property(parent, scope, U"zeroFile"))).size);
    process_completion_t *record = retain_process_completion(created_process_completion(a));
    ASSERT(record && get_process_completion_state(record) == PROCESS_CREATED
           && !read_process_completion(record, NULL));
    /* The parent scope is rooted by the thread; its reachable handles own the
       cold VM but not foreign managed edges. The unused cyclic handle drops. */
    collect_garbage(parent);
    ASSERT(created_handles(parent) == 4);
    collect_garbage(f);
    collect_garbage(g);
    ASSERT(get_object_integer_value(get_array_elements(x.items[0]).items[0]).value == 7);
    object_t *key = create_string_object(parent, STATIC_STRING(U"a"));
    ASSERT(set_object_property(scope, key, get_null_object()) == MSTAT_OK);
    DECREF(key);
    ASSERT(created_handles(parent) == 3);
    ASSERT(get_process_completion_state(record) == PROCESS_CREATED
           && !read_process_completion(record, NULL));
    release_process_completion(record);
    record = retain_process_completion(created_process_completion(b));
    process_execution_leave(parent);
    destroy_process(parent);
    /* Parent teardown discarded the remaining cold children, not launching or
       publishing a fictitious exit event. Whole test checks tracked memory. */
    ASSERT(get_process_completion_state(record) == PROCESS_CREATED
           && !read_process_completion(record, NULL));
    release_process_completion(record);
    free_bytecode(code);
    return true;
}

/* Mirror append-only REPL compilation without retaining the host wrappers.
 * Ordinary calls still use the complete current session image. */
static bytecode_t *append_interactive_test_line(process_t *process,
                                                code_builder_t *code,
                                                data_builder_t *data,
                                                const gchar_t *source) {
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *root =
        parse_analysis_test_program(&memory, (string_value_t){source, STRLEN(source), false});
    options_t *options = create_options();
    options->optimization_level = OPTIMIZATION_NONE;
    if (process->main_thread->context != get_root_context())
        options->session_object = process->main_thread->context->data;
    bytecode_t *result = NULL;
    if (root && !analyze(root, &memory, options, NULL)) {
        process->main_thread->instr_id = get_next_instruction_index(code);
        process->main_thread->args_count = 0;
        generate_bytecode_from_node(root, code, data);
        deferred(root, code, data);
        result = link_code_and_data(code, data);
    }
    destroy_options(options);
    destroy_arena(arena);
    return result;
}

bool test_interactive_process_origin() {
    const gchar_t *line1 = U"var f=func(x,g,h){return x+g(2)+h(3);};var alias=f.clone();"
                           U"var h=func(x){return x+30;};var capturedValue=8;"
                           U"var captured=func(){return capturedValue;};"
                           U"var indirect=func(){return func(){return capturedValue;};};";
    process_t *parent = create_process();
    ASSERT(parent);
    parent->interactive_function_origins = true;
    code_builder_t *builder = create_code_builder();
    data_builder_t *data = create_data_builder();
    bytecode_t *one = append_interactive_test_line(parent, builder, data, line1);
    bytecode_t *unrelated = compile_source(line1);
    ASSERT(one && unrelated && !run(parent, one));
    uint64_t old_identity = bytecode_image_identity(one);
    object_t *scope = parent->main_thread->context->data;
    object_t *f = property(parent, scope, U"f"), *alias = property(parent, scope, U"alias"),
             *h = property(parent, scope, U"h"), *captured = property(parent, scope, U"captured"),
             *indirect = property(parent, scope, U"indirect");
    ASSERT(f && alias && h && captured && indirect);
    ASSERT(interactive_function_origin(f) && interactive_function_origin(alias)
           && interactive_function_origin(h));
    ASSERT(!interactive_function_origin(captured) && !interactive_function_origin(indirect));
    ASSERT(bytecode_image_identity(interactive_function_origin(f)) == old_identity);
    ASSERT(!resolve_parent_independent_function(f, unrelated));
    free_bytecode(unrelated);
    free_bytecode(one); // host no longer retains this immutable snapshot
    ASSERT(bytecode_image_identity(interactive_function_origin(alias)) == old_identity);
    process_execution_enter(parent);
    object_t *transferred = create_transferred_function(parent, alias);
    ASSERT(transferred
           && bytecode_image_identity(interactive_function_origin(transferred)) == old_identity);
    DECREF(transferred);
    process_execution_leave(parent);
    bytecode_t *two = append_interactive_test_line(
        parent,
        builder,
        data,
        U"var g=func(x){return x+20;};var child=Process.create(alias,5,g,h);");
    ASSERT(two && !run(parent, two));
    uint64_t current_identity = bytecode_image_identity(two);
    ASSERT(current_identity != old_identity);
    scope = parent->main_thread->context->data;
    object_t *g = property(parent, scope, U"g"), *handle = property(parent, scope, U"child");
    cold_child_t *created = created_process_child(handle);
    ASSERT(g && created && bytecode_image_identity(cold_child_code(created)) == old_identity);
    process_t *target = cold_child_process(created);
    object_array_t args = cold_child_arguments(created);
    ASSERT(!target->execution && !target->active_threads && !target->host_registration);
    ASSERT(args.size == 3 && get_object_integer_value(args.items[0]).value == 5);
    ASSERT(get_object_module(args.items[2]) == get_object_module(cold_child_entry(created)));
    ASSERT(get_object_module(args.items[1]) != get_object_module(args.items[2]));
    ASSERT(resolve_parent_independent_function(args.items[2], cold_child_code(created)));
    standalone_image_t *new_image = find_standalone_image(target, current_identity);
    ASSERT(new_image
           && resolve_parent_independent_function(args.items[1], standalone_image_code(new_image)));
    ASSERT(!resolve_parent_independent_function(alias, two));
    process_execution_enter(parent);
    cold_child_t *prepared = NULL, *refused = (void *)(uintptr_t)1;
    ASSERT(prepare_cold_child(parent, alias, two, NULL, "/test/wrong.goat", NULL, NULL, &refused)
               == COLD_CHILD_INVALID_SOURCE
           && !refused);
    ASSERT(prepare_cold_child_from_entry(parent, captured, &refused) == COLD_CHILD_INVALID_ENTRY
           && !refused);
    ASSERT(prepare_cold_child_from_entry(parent, indirect, &refused) == COLD_CHILD_INVALID_ENTRY
           && !refused);
    ASSERT(prepare_cold_child_from_entry(parent, alias, &prepared) == COLD_CHILD_OK && prepared);
    object_t *positions[] = {get_static_integer_object(5), g, h};
    ASSERT(capture_cold_child_arguments(prepared,
                                        parent,
                                        two,
                                        (object_array_t){positions, 3},
                                        NULL,
                                        NULL)
           == PROCESS_ARGUMENTS_OK);
    process_execution_leave(parent);
    free_bytecode(two);
    // A new definition may reuse the lexical name, not the old image or proof.
    bytecode_t *three =
        append_interactive_test_line(parent,
                                     builder,
                                     data,
                                     U"f=func(x,g,h){return 99;};var answer=alias(5,g,h);");
    ASSERT(three && !run(parent, three));
    scope = parent->main_thread->context->data;
    ASSERT(get_object_integer_value(property(parent, scope, U"answer")).value == 60);
    ASSERT(bytecode_image_identity(interactive_function_origin(property(parent, scope, U"f")))
           == bytecode_image_identity(three));
    ASSERT(bytecode_image_identity(interactive_function_origin(alias)) == old_identity);
    const bytecode_function_t *old =
        resolve_parent_independent_function(alias, interactive_function_origin(alias));
    ASSERT(old);
    uint32_t old_id = old->id;
    process_execution_enter(parent);
    set_function_code_identity(alias, old_identity, old_id, false);
    ASSERT(!interactive_function_origin(alias));
    ASSERT(prepare_cold_child_from_entry(parent, alias, &refused) == COLD_CHILD_INVALID_ENTRY
           && !refused);
    // Merely restoring numeric proof metadata cannot manufacture an image
    // lease. Another live function h still retains that same exact image.
    set_function_code_identity(alias, old_identity, old_id, true);
    ASSERT(interactive_function_origin(h) && !interactive_function_origin(alias));
    ASSERT(prepare_cold_child_from_entry(parent, alias, &refused) == COLD_CHILD_INVALID_SOURCE
           && !refused);
    process_execution_leave(parent);
    free_bytecode(three);
    collect_garbage(parent);
    destroy_process(parent);
    destroy_code_builder(builder);
    destroy_data_builder(data);
    // The independent child retains exactly its selected code and arguments
    // even after REPL wrappers, lexical environment and GC owners are gone.
    module_loading_options_t off = {.mode = NATIVE_OFF};
    cold_child_process(prepared)->gc_force_boundaries = true;
    ASSERT(!run_cold_child(prepared, &off, NULL, 0));
    ASSERT(get_object_integer_value(
               peek_object_from_stack(cold_child_process(prepared)->main_thread->data_stack, 0))
               .value
           == 60);
    destroy_cold_child(prepared);

    // An old snapshot is owned by live function objects, not session history.
    // Dropping its last function while the REPL remains alive releases the
    // immutable backing allocation, including in ordinary RC/GC cleanup.
    process_t *collector = create_process();
    collector->interactive_function_origins = true;
    bytecode_t *single = compile_source(U"var fn=func(x){return x+1;};");
    ASSERT(single && !run(collector, single));
    object_t *root = collector->main_thread->context->data;
    ASSERT(interactive_function_origin(property(collector, root, U"fn")));
    size_t archive_bytes = single->buffer_size;
    free_bytecode(single);
    process_execution_enter(collector);
    object_t *key = create_string_object(collector, STATIC_STRING(U"fn"));
    size_t before = get_allocated_memory_size();
    ASSERT(set_object_property(root, key, get_null_object()) == MSTAT_OK);
    DECREF(key);
    collect_garbage(collector);
    ASSERT(get_allocated_memory_size() <= before - archive_bytes);
    process_execution_leave(collector);
    destroy_process(collector);
    return true;
}

typedef struct {
    os_mutex_t *gate;
    os_thread_function_t callback;
    void *argument;
} delayed_process_launch_t;

/* Only this single controlled fixture installs the launcher. The worker never
 * relies on timing: it waits for the controller to release the gate. */
static delayed_process_launch_t delayed_process_launch;

static void *delayed_process_executor(void *context) {
    delayed_process_launch_t *launch = context;
    if (lock_os_mutex(launch->gate) != OS_THREAD_OK
        || unlock_os_mutex(launch->gate) != OS_THREAD_OK)
        abort();
    return launch->callback(launch->argument);
}

static os_thread_status_t launch_delayed_process(os_thread_function_t callback, void *argument) {
    delayed_process_launch.callback = callback;
    delayed_process_launch.argument = argument;
    return start_detached_os_thread(delayed_process_executor, &delayed_process_launch);
}

static os_thread_status_t fail_process_launch(os_thread_function_t callback, void *argument) {
    (void)callback;
    (void)argument;
    return OS_THREAD_ERROR;
}

static void wait_admitted_process(process_completion_t *record, void *context) {
    process_waiter_t waiter = register_process_waiter(record);
    *(process_outcome_t *)context = wait_process_completion(&waiter);
}

typedef struct {
    object_t *handle;
    thread_t *thread;
    os_mutex_t *race;
    const process_start_platform_t *platform;
    bool started;
} start_racer_t;

static void *race_process_start(void *context) {
    start_racer_t *racer = context;
    if (lock_os_mutex(racer->race) != OS_THREAD_OK || unlock_os_mutex(racer->race) != OS_THREAD_OK)
        abort();
    process_execution_enter(racer->thread->process);
    racer->started = start_created_process(racer->handle, racer->thread, racer->platform);
    process_execution_leave(racer->thread->process);
    return NULL;
}

bool test_public_process_start() {
    bytecode_t *code =
        compile_source(U"const quick=Process.create(func(){return 7;});"
                       U"var delayed=Process.create(func(x){if(x[0]!=42)exit(9);},[42]);");
    ASSERT(code);
    process_t *parent = create_process();
    ASSERT(parent);
    restrict_process_extensions(parent);
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    ASSERT(registry);
    process_execution_enter(parent);
    ASSERT(configure_process_host_registration(parent, &initial));
    process_execution_leave(parent);
    ASSERT(!run(parent, code));
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *quick = property(parent, scope, U"quick");
    object_t *delayed = property(parent, scope, U"delayed");
    ASSERT(quick && delayed);
    cold_child_t *saved = created_process_child(quick);
    process_completion_t *quick_record = created_process_completion(quick);
    ASSERT(saved && quick_record && register_process_observer(quick_record, 91));
    ASSERT(!process_extensions_allowed(cold_child_process(saved)));
    process_start_platform_t failing = {.launch = fail_process_launch};
    parent->main_thread->initialization_depth = 1;
    ASSERT(!start_created_process(quick, parent->main_thread, NULL));
    parent->main_thread->initialization_depth = 0;
    ASSERT(!start_created_process(quick, parent->main_thread, &failing));
    ASSERT(created_process_child(quick) == saved
           && get_process_completion_state(quick_record) == PROCESS_CREATED
           && !read_process_completion(quick_record, NULL) && !take_process_observer(quick_record)
           && !cold_child_process(saved)->host_registration);
    process_outcome_t immediate = {0};
    process_start_platform_t first = {.admitted = wait_admitted_process, .context = &immediate};
    /* Completion can win before the start helper returns. It must already be
       committed, and repeated start must not touch its freed executor. */
    ASSERT(start_created_process(quick, parent->main_thread, &first));
    ASSERT(!created_process_child(quick)
           && get_process_completion_state(quick_record) == PROCESS_FINISHED
           && immediate.kind == PROCESS_RETURNED && immediate.code == 0
           && take_process_observer(quick_record) == 91 && !take_process_observer(quick_record)
           && !start_created_process(quick, parent->main_thread, NULL));
    process_completion_t *record = retain_process_completion(created_process_completion(delayed));
    ASSERT(record && get_process_completion_state(record) == PROCESS_CREATED);
    process_execution_leave(parent);

    os_mutex_t *race = NULL;
    ASSERT(create_os_mutex(&race) == OS_THREAD_OK && lock_os_mutex(race) == OS_THREAD_OK);
    ASSERT(create_os_mutex(&delayed_process_launch.gate) == OS_THREAD_OK
           && lock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    process_start_platform_t platform = {.launch = launch_delayed_process};
    start_racer_t racers[] = {{delayed, parent->main_thread, race, &platform, false},
                              {delayed, parent->main_thread, race, &platform, false}};
    os_thread_t *workers[2] = {0};
    ASSERT(create_os_thread(&workers[0], race_process_start, &racers[0], 0) == OS_THREAD_OK);
    ASSERT(create_os_thread(&workers[1], race_process_start, &racers[1], 0) == OS_THREAD_OK);
    ASSERT(unlock_os_mutex(race) == OS_THREAD_OK);
    for (size_t i = 0; i < 2; ++i) {
        ASSERT(join_os_thread(workers[i], NULL) == OS_THREAD_OK);
        ASSERT(destroy_os_thread(workers[i]) == OS_THREAD_OK);
    }
    ASSERT(destroy_os_mutex(race) == OS_THREAD_OK);
    ASSERT(racers[0].started != racers[1].started
           && get_process_completion_state(record) == PROCESS_RUNNING
           && !read_process_completion(record, NULL));
    process_execution_enter(parent);
    ASSERT(!created_process_child(delayed)
           && !start_created_process(delayed, parent->main_thread, NULL));
    object_t *key = create_string_object(parent, STATIC_STRING(U"delayed"));
    ASSERT(set_object_property(scope, key, get_null_object()) == MSTAT_OK);
    DECREF(key);
    collect_garbage(parent);
    process_execution_leave(parent);
    destroy_process(parent);
    free_bytecode(code);
    ASSERT(retire_process_registration(&initial, 0));
    ASSERT(!read_process_registry_code(registry, NULL));
    /* The handle, parent heap and original code wrapper have disappeared
       before the delayed worker executes a single Goat instruction. */
    ASSERT(unlock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    process_waiter_t waiter = register_process_waiter(record);
    process_outcome_t result = wait_process_completion(&waiter);
    ASSERT(result.kind == PROCESS_RETURNED && result.code == 0);
    release_process_completion(record);
    ASSERT(wait_process_registry(registry) == 0);
    destroy_process_registry(registry);
    ASSERT(destroy_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    delayed_process_launch = (delayed_process_launch_t){0};
    return true;
}

typedef struct {
    object_t *handle;
    thread_t *thread;
    const builtin_function_t *method;
    os_condition_t *entered;
    size_t *ready;
    operation_result_t result;
} public_waiter_t;

static void *wait_public_child(void *opaque) {
    public_waiter_t *waiter = opaque;
    process_execution_enter(waiter->thread->process);
    ++*waiter->ready;
    if (broadcast_os_condition(waiter->entered) != OS_THREAD_OK)
        abort();
    waiter->result = waiter->method->execute_method(waiter->handle, NULL, 0, waiter->thread);
    process_execution_leave(waiter->thread->process);
    return NULL;
}

static bool check_public_process_wait(bool cancel) {
    bytecode_t *code = compile_source(U"const child=Process.create(func(){return 5;});");
    ASSERT(code);
    process_t *parent = create_process();
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    ASSERT(parent && registry);
    process_execution_enter(parent);
    ASSERT(configure_process_host_registration(parent, &initial));
    /* Exercise the actual explicit-exit arbiter without introducing unrelated
       output worker timing. These controlled native launch refusals merely
       mean no output lane is available in this fixture. */
    exit_flush_platform_t no_lanes = {.launch = fail_process_launch};
    ASSERT(configure_native_vm_exit_platform(parent, &no_lanes));
    process_execution_leave(parent);
    ASSERT(!run(parent, code));
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *child = property(parent, scope, U"child");
    object_static_string_t name = {0};
    object_t *key = get_static_string_object(&name, U"exitCode");
    ASSERT(child && get_object_property(child, key) == get_null_object());
    ASSERT(set_object_property(child, key, get_integer_zero()) == MSTAT_PROPERTY_IS_CONSTANT);
    object_t *method_object = property(parent, &parent->process_proto.base, U"wait");
    ASSERT(method_object);
    const builtin_function_t *method = ((builtin_function_object_t *)method_object)->descriptor;
    ASSERT(method && method->reviewed_wait && method->execute_method);
    ASSERT(method->execute_method(child, NULL, 0, parent->main_thread).value
           == get_exception_invalid_operation());
    ASSERT(create_os_mutex(&delayed_process_launch.gate) == OS_THREAD_OK
           && lock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    process_start_platform_t platform = {.launch = launch_delayed_process};
    ASSERT(start_created_process(child, parent->main_thread, &platform));
    process_completion_t *record = retain_process_completion(created_process_completion(child));
    ASSERT(get_object_property(child, key) == get_null_object());
    object_t *extra = get_integer_zero();
    ASSERT(method->execute_method(child, &extra, 1, parent->main_thread).value
           == get_exception_invalid_argument());
    parent->main_thread->initialization_depth = 1;
    ASSERT(method->execute_method(child, NULL, 0, parent->main_thread).value
           == get_exception_invalid_operation());
    parent->main_thread->initialization_depth = 0;

    os_condition_t *entered = NULL;
    ASSERT(create_os_condition(&entered) == OS_THREAD_OK);
    size_t ready = 0;
    public_waiter_t fixtures[] = {{child, parent->main_thread, method, entered, &ready, {0}},
                                  {child, parent->main_thread, method, entered, &ready, {0}}};
    os_thread_t *waiters[2] = {0};
    for (size_t i = 0; i < 2; ++i)
        ASSERT(create_os_thread(&waiters[i], wait_public_child, &fixtures[i], 0) == OS_THREAD_OK);
    /* Each waiter signals while holding the model lock, then publishes its
       native wait and releases that lock. Observing both signals with the lock
       reacquired therefore proves both have entered the reviewed boundary. */
    while (ready != 2)
        ASSERT(wait_os_condition(entered, parent->execution_mutex) == OS_THREAD_OK);
    ASSERT(parent->stop_waits && !read_process_completion(record, NULL));
    ASSERT(get_object_property(child, key) == get_null_object());
    collect_garbage(parent);
    if (cancel) {
        operation_result_t exit = request_program_exit(parent->main_thread, 25);
        ASSERT(!exit.is_exception && parent->explicit_vm_exit && process_stop_code(parent) == 25);
        ASSERT(!read_process_completion(record, NULL));
    } else {
        ASSERT(unlock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    }
    process_execution_leave(parent);
    for (size_t i = 0; i < 2; ++i) {
        ASSERT(join_os_thread(waiters[i], NULL) == OS_THREAD_OK);
        ASSERT(destroy_os_thread(waiters[i]) == OS_THREAD_OK);
        ASSERT(fixtures[i].result.is_exception == cancel);
        ASSERT(fixtures[i].result.value
               == (cancel ? get_exception_invalid_operation() : get_exit_code_object(0)));
    }
    ASSERT(!parent->stop_waits && destroy_os_condition(entered) == OS_THREAD_OK);
    if (!cancel) {
        process_execution_enter(parent);
        ASSERT(get_object_property(child, key) == get_exit_code_object(0));
        ASSERT(method->execute_method(child, NULL, 0, parent->main_thread).value
               == get_exit_code_object(0));
        ASSERT(set_object_property(child, key, get_integer_zero()) == MSTAT_PROPERTY_IS_CONSTANT);
        process_execution_leave(parent);
    }
    destroy_process(parent);
    free_bytecode(code);
    ASSERT(retire_process_registration(&initial, cancel ? 25 : 0));
    if (cancel) {
        ASSERT(!read_process_registry_code(registry, NULL));
        ASSERT(unlock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    }
    process_waiter_t result_waiter = register_process_waiter(record);
    process_outcome_t result = wait_process_completion(&result_waiter);
    ASSERT(result.kind == PROCESS_RETURNED && result.code == 0);
    release_process_completion(record);
    ASSERT(wait_process_registry(registry) == (cancel ? 25 : 0));
    destroy_process_registry(registry);
    ASSERT(destroy_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    delayed_process_launch = (delayed_process_launch_t){0};
    return true;
}

bool test_public_process_wait() {
    ASSERT(check_public_process_wait(false) && check_public_process_wait(true));
    process_t *process = create_process();
    for (unsigned i = 0; i <= UINT8_MAX; ++i) {
        object_t *first = get_exit_code_object(i);
        object_t *second = create_integer_object(process, i);
        ASSERT(first == get_exit_code_object(i) && !first->process
               && get_object_integer_value(first).value == i
               && !compare_objects_using_vtbl(first, second));
        DECREF(second);
    }
    destroy_process(process);
    return true;
}

typedef struct {
    object_t *child, *argument;
    thread_t *thread;
    const builtin_function_t *method;
    uint16_t count;
    os_mutex_t *mutex;
    os_condition_t *changed;
    bool returned;
    operation_result_t result;
} public_stopper_t;

static void *stop_public_child(void *opaque) {
    public_stopper_t *stopper = opaque;
    process_execution_enter(stopper->thread->process);
    stopper->result = stopper->method->execute_method(stopper->child,
                                                      &stopper->argument,
                                                      stopper->count,
                                                      stopper->thread);
    process_execution_leave(stopper->thread->process);
    if (lock_os_mutex(stopper->mutex) != OS_THREAD_OK)
        abort();
    stopper->returned = true;
    if (signal_os_condition(stopper->changed) != OS_THREAD_OK
        || unlock_os_mutex(stopper->mutex) != OS_THREAD_OK)
        abort();
    return NULL;
}

static bool check_public_process_stop(uint8_t code, bool default_code, bool drop_parent) {
    bytecode_t *program = compile_source(U"const child=Process.create(func(){exit(7);});");
    process_t *parent = create_process();
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    ASSERT(program && parent && registry);
    process_execution_enter(parent);
    ASSERT(configure_process_host_registration(parent, &initial));
    process_execution_leave(parent);
    ASSERT(!run(parent, program));

    process_execution_enter(parent);
    object_t *child = property(parent, parent->main_thread->context->data, U"child");
    object_t *stop_object = property(parent, &parent->process_proto.base, U"stop");
    object_t *wait_object = property(parent, &parent->process_proto.base, U"wait");
    ASSERT(child && stop_object && wait_object);
    const builtin_function_t *stop = ((builtin_function_object_t *)stop_object)->descriptor;
    const builtin_function_t *wait = ((builtin_function_object_t *)wait_object)->descriptor;
    thread_t *thread = parent->main_thread;
    ASSERT(stop && !stop->reviewed_wait && stop->execute_method && wait);
    object_static_string_t name = {0};
    object_t *key = get_static_string_object(&name, U"exitCode");
    ASSERT(stop->execute_method(child, NULL, 0, thread).value == get_exception_invalid_operation());
    object_t *wrong[] = {NULL,
                         &parent->process_proto.base,
                         &parent->current_process.base,
                         get_integer_zero()};
    for (size_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); ++i)
        ASSERT(stop->execute_method(wrong[i], NULL, 0, thread).value
               == get_exception_invalid_operation());
    ASSERT(stop->execute(NULL, 0, thread).value == get_exception_invalid_operation());
    process_t *target = cold_child_process(created_process_child(child));
    ASSERT(target && create_os_mutex(&delayed_process_launch.gate) == OS_THREAD_OK
           && lock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    process_start_platform_t platform = {.launch = launch_delayed_process};
    ASSERT(start_created_process(child, thread, &platform));
    process_completion_t *record = retain_process_completion(created_process_completion(child));
    ASSERT(record);
    object_t *invalid[] = {create_integer_object(parent, -1),
                           create_integer_object(parent, 256),
                           create_real_number_object(parent, 2.0),
                           create_string_object(parent, decode_utf8("42")),
                           get_null_object()};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        ASSERT(stop->execute_method(child, &invalid[i], 1, thread).value
               == get_exception_invalid_argument());
        DECREF(invalid[i]);
    }
    object_t *extra[] = {get_integer_zero(), get_integer_zero()};
    ASSERT(stop->execute_method(child, extra, 2, thread).value == get_exception_invalid_argument());
    thread->initialization_depth = 1;
    ASSERT(stop->execute_method(child, NULL, 0, thread).value == get_exception_invalid_operation());
    thread->initialization_depth = 0;
    ASSERT(get_process_completion_state(record) == PROCESS_RUNNING
           && !process_stop_requested(target)
           && get_object_property(child, key) == get_null_object()
           && register_process_observer(record, 89));

    os_condition_t *entered = NULL;
    size_t ready = 0;
    public_waiter_t fixtures[2] = {{child, thread, wait, NULL, &ready, {0}},
                                   {child, thread, wait, NULL, &ready, {0}}};
    os_thread_t *waiters[2] = {0};
    if (!drop_parent) {
        ASSERT(create_os_condition(&entered) == OS_THREAD_OK);
        for (size_t i = 0; i < 2; ++i) {
            fixtures[i].entered = entered;
            ASSERT(create_os_thread(&waiters[i], wait_public_child, &fixtures[i], 0)
                   == OS_THREAD_OK);
        }
        while (ready != 2)
            ASSERT(wait_os_condition(entered, parent->execution_mutex) == OS_THREAD_OK);
        ASSERT(parent->stop_waits);
    }

    public_stopper_t stopper = {.child = child,
                                .argument = get_exit_code_object(code),
                                .thread = thread,
                                .method = stop,
                                .count = default_code ? 0 : 1};
    ASSERT(create_os_mutex(&stopper.mutex) == OS_THREAD_OK
           && create_os_condition(&stopper.changed) == OS_THREAD_OK
           && lock_os_mutex(stopper.mutex) == OS_THREAD_OK);
    /* Another OS thread calls the real public method while this thread owns
       the child's actual model lock. Neither the target nor its executor can
       progress until the method has returned; no sleep determines ordering. */
    process_execution_enter(target);
    process_execution_leave(parent);
    os_thread_t *caller = NULL;
    ASSERT(create_os_thread(&caller, stop_public_child, &stopper, 0) == OS_THREAD_OK);
    while (!stopper.returned)
        ASSERT(wait_os_condition(stopper.changed, stopper.mutex) == OS_THREAD_OK);
    ASSERT(unlock_os_mutex(stopper.mutex) == OS_THREAD_OK
           && join_os_thread(caller, NULL) == OS_THREAD_OK
           && destroy_os_thread(caller) == OS_THREAD_OK
           && destroy_os_condition(stopper.changed) == OS_THREAD_OK
           && destroy_os_mutex(stopper.mutex) == OS_THREAD_OK);
    process_execution_enter(parent);
    ASSERT(!stopper.result.is_exception && stopper.result.value == child);
    DECREF(stopper.result.value);
    ASSERT(get_process_completion_state(record) == PROCESS_FINISHING
           && get_object_property(child, key) == get_null_object() && process_stop_requested(target)
           && process_stop_code(target) == code);
    operation_result_t repeat = stop->execute_method(child, NULL, 0, thread);
    ASSERT(!repeat.is_exception && repeat.value == child);
    DECREF(repeat.value);
    ASSERT(process_stop_code(target) == code && !read_process_completion(record, NULL));
    process_execution_leave(target);
    process_execution_leave(parent);

    if (drop_parent) {
        destroy_process(parent);
        parent = NULL;
        free_bytecode(program);
        program = NULL;
        ASSERT(retire_process_registration(&initial, 0)
               && !read_process_registry_code(registry, NULL));
    }
    ASSERT(unlock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    if (!drop_parent) {
        for (size_t i = 0; i < 2; ++i) {
            ASSERT(join_os_thread(waiters[i], NULL) == OS_THREAD_OK
                   && destroy_os_thread(waiters[i]) == OS_THREAD_OK);
            ASSERT(!fixtures[i].result.is_exception
                   && fixtures[i].result.value == get_exit_code_object(code));
        }
        ASSERT(destroy_os_condition(entered) == OS_THREAD_OK);
        process_execution_enter(parent);
        ASSERT(get_object_property(child, key) == get_exit_code_object(code));
        repeat = stop->execute_method(child, NULL, 0, thread);
        ASSERT(!repeat.is_exception && repeat.value == child);
        DECREF(repeat.value);
        ASSERT(get_object_property(child, key) == get_exit_code_object(code));
        process_execution_leave(parent);
        destroy_process(parent);
        free_bytecode(program);
        ASSERT(retire_process_registration(&initial, 0));
    }
    process_waiter_t waiter = register_process_waiter(record);
    process_outcome_t result = wait_process_completion(&waiter);
    ASSERT(result.kind == PROCESS_STOPPED && result.code == code
           && take_process_observer(record) == 89 && !take_process_observer(record));
    release_process_completion(record);
    ASSERT(wait_process_registry(registry) == 0);
    destroy_process_registry(registry);
    ASSERT(destroy_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    delayed_process_launch = (delayed_process_launch_t){0};
    return true;
}

bool test_public_process_stop() {
    ASSERT(check_public_process_stop(255, true, false));
    ASSERT(check_public_process_stop(0, false, false));
    ASSERT(check_public_process_stop(42, false, true));
    ASSERT(check_public_process_stop(255, false, false));
    return true;
}

static os_thread_status_t fail_notifier_launch(os_thread_t **out,
                                               os_thread_function_t callback,
                                               void *argument,
                                               size_t stack_size) {
    *out = NULL;
    return OS_THREAD_ERROR;
}

bool test_process_control_admission() {
    char *tmp = temporary_fs_directory(NULL);
    char *prefix = join_fs_path(tmp, "goat-control-admission", NULL);
    char *dir = create_fs_temporary(prefix, true, NULL, NULL);
    FREE(prefix);
    FREE(tmp);
    ASSERT(dir);
    char *worker = join_fs_path(dir, "worker.goat", NULL);
    char *marker = join_fs_path(dir, "must-not-exist", NULL);
    ASSERT(worker && marker
           && cold_file_write(worker,
                              "open(Process.current().arguments[0],\"wct\").close();exit(9);"));
    bytecode_t *code = compile_source(
        U"const args=Process.current().arguments; const child=Process.create(args[0],args[1]);");
    process_t *parent = create_process();
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    ASSERT(code && parent && registry);
    process_execution_enter(parent);
    ASSERT(configure_process_host_registration(parent, &initial));
    object_t *paths[] = {create_string_object(parent, decode_utf8(worker)),
                         create_string_object(parent, decode_utf8(marker))};
    parent->current_process.arguments =
        create_read_only_array_object(parent, (object_array_t){paths, 2});
    DECREF(paths[0]);
    DECREF(paths[1]);
    process_execution_leave(parent);
    ASSERT(!run(parent, code));
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *handle = property(parent, scope, U"child");
    cold_child_t *cold = created_process_child(handle);
    process_completion_t *record = retain_process_completion(created_process_completion(handle));
    ASSERT(cold && record && register_process_observer(record, 77));
    process_t *target = cold_child_process(cold);
    ASSERT(!created_process_control(handle) && !target->host_registration
           && !target->terminal_control);
    process_start_platform_t fail_lane = {.launch_notifier = fail_notifier_launch};
    process_start_platform_t fail_main = {.launch = fail_process_launch};
    const process_start_platform_t *failures[] = {&fail_lane, &fail_main};
    for (size_t i = 0; i < 2; ++i) {
        ASSERT(!start_created_process(handle, parent->main_thread, failures[i]));
        ASSERT(created_process_child(handle) == cold && !created_process_control(handle)
               && !target->host_registration && !target->terminal_control
               && get_process_completion_state(record) == PROCESS_CREATED
               && !read_process_completion(record, NULL) && !take_process_observer(record));
    }
    ASSERT(create_os_mutex(&delayed_process_launch.gate) == OS_THREAD_OK
           && lock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    process_start_platform_t platform = {.launch = launch_delayed_process};
    ASSERT(start_created_process(handle, parent->main_thread, &platform));
    process_control_t *control = retain_process_control(created_process_control(handle));
    ASSERT(control && !created_process_child(handle) && target->host_registration
           && target->terminal_control == control && !target->execution && !target->active_threads);
    /* The target is admitted but deliberately cannot execute any instruction,
       including the file-entry marker. Zero is a real terminal code. */
    ASSERT(request_controlled_process_stop(control, 0) == PROCESS_CONTROL_ACCEPTED
           && request_controlled_process_stop(control, 42) == PROCESS_CONTROL_TERMINAL
           && process_stop_requested(target) && process_stop_code(target) == 0
           && get_process_completion_state(record) == PROCESS_FINISHING
           && !read_process_completion(record, NULL));
    process_execution_leave(parent);
    destroy_process(parent);
    free_bytecode(code);
    ASSERT(retire_process_registration(&initial, 0) && !read_process_registry_code(registry, NULL));
    ASSERT(unlock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    process_waiter_t waiter = register_process_waiter(record);
    process_outcome_t outcome = wait_process_completion(&waiter);
    ASSERT(outcome.kind == PROCESS_STOPPED && outcome.code == 0
           && take_process_observer(record) == 77 && !take_process_observer(record));
    ASSERT(request_controlled_process_stop(control, 12) == PROCESS_CONTROL_TERMINAL);
    release_process_control(control);
    release_process_completion(record);
    ASSERT(wait_process_registry(registry) == 0);
    destroy_process_registry(registry);
    ASSERT(destroy_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    delayed_process_launch = (delayed_process_launch_t){0};
    fs_info_t info = {0};
    fs_error_t error = {0};
    ASSERT(!inspect_fs_path(marker, true, &info, &error) && error.status == FS_NOT_FOUND);
    clear_fs_error(&error);
    ASSERT(remove_fs_tree(dir, NULL));
    FREE(worker);
    FREE(marker);
    FREE(dir);
    return true;
}

typedef struct {
    object_t *child, *key, *callback;
    process_t *parent;
    os_mutex_t *race;
    model_status_t result;
} observer_setter_t;

static void *race_observer_setting(void *opaque) {
    observer_setter_t *setter = opaque;
    if (lock_os_mutex(setter->race) != OS_THREAD_OK
        || unlock_os_mutex(setter->race) != OS_THREAD_OK)
        abort();
    process_execution_enter(setter->parent);
    setter->result = set_object_property(setter->child, setter->key, setter->callback);
    process_execution_leave(setter->parent);
    return NULL;
}

static size_t all_created_handles(process_t *parent) {
    size_t count = 0;
    for (object_t *object = parent->objects.head; object; object = object->next)
        count += created_process_completion(object) != NULL;
    return count;
}

static bool check_process_observer_roots(bool drop_parent,
                                         bool race,
                                         bool drop_after_publication,
                                         bool normal) {
    /* The closure holds the actual child through a private activation,
       even after all ordinary parent bindings are cleared. Also build an
       unreachable cold cycle whose callback must be reclaimed by GC. */
    bytecode_t *program = compile_source(
        U"const make=func(c){return func(p){if(c!=p)throw \"wrong child\";};};"
        U"var dead=Process.create(func(){});dead.onExit=make(dead);dead=null;"
        U"var child=Process.create(func(x){if(x)exit(7);},Process.current().arguments[0]);"
        U"var first=make(child);var last=make(child);"
        U"child.onExit=first;child[\"onExit\"]=last;");
    process_t *parent = create_process();
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    ASSERT(program && parent && registry);
    process_execution_enter(parent);
    ASSERT(configure_process_host_registration(parent, &initial));
    object_t *mode = get_exit_code_object(normal ? 0 : 1);
    parent->current_process.arguments =
        create_read_only_array_object(parent, (object_array_t){&mode, 1});
    process_execution_leave(parent);
    ASSERT(!run(parent, program));

    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *child = property(parent, scope, U"child");
    object_t *first = property(parent, scope, U"first");
    object_t *last = property(parent, scope, U"last");
    ASSERT(child && first && last && first != last && created_process_callback(child) == last);
    object_static_string_t on_exit_name = {0};
    object_t *on_exit = get_static_string_object(&on_exit_name, U"onExit");
    ASSERT(get_object_property(child, on_exit) == last);
    ASSERT(set_object_property(child, on_exit, get_null_object()) == MSTAT_OK
           && !created_process_callback(child)
           && get_object_property(child, on_exit) == get_null_object());
    ASSERT(set_object_property(child, on_exit, get_integer_zero()) == MSTAT_INVALID_ARGUMENT
           && !created_process_callback(child));
    ASSERT(set_object_property(child, on_exit, first) == MSTAT_OK
           && set_object_property(child, on_exit, last) == MSTAT_OK);
    collect_garbage(parent);
    ASSERT(all_created_handles(parent) == 1);
    size_t roots = parent->gc_roots_size;
    process_completion_t *record = retain_process_completion(created_process_completion(child));
    ASSERT(record && !parent->process_observers);
    process_start_platform_t failures[] = {{.launch = fail_process_launch},
                                           {.launch_notifier = fail_notifier_launch}};
    for (size_t i = 0; i < 2; ++i) {
        ASSERT(!start_created_process(child, parent->main_thread, &failures[i])
               && created_process_callback(child) == last && !parent->process_observers
               && parent->gc_roots_size == roots
               && get_process_completion_state(record) == PROCESS_CREATED
               && !take_process_observer(record));
    }

    ASSERT(create_os_mutex(&delayed_process_launch.gate) == OS_THREAD_OK
           && lock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    process_start_platform_t platform = {.launch = launch_delayed_process};
    object_t *expected = last;
    if (race) {
        os_mutex_t *barrier = NULL;
        ASSERT(create_os_mutex(&barrier) == OS_THREAD_OK && lock_os_mutex(barrier) == OS_THREAD_OK);
        start_racer_t launcher = {child, parent->main_thread, barrier, &platform, false};
        observer_setter_t setter = {.child = child,
                                    .key = on_exit,
                                    .callback = first,
                                    .parent = parent,
                                    .race = barrier};
        os_thread_t *threads[2] = {0};
        process_execution_leave(parent);
        ASSERT(create_os_thread(&threads[0], race_process_start, &launcher, 0) == OS_THREAD_OK
               && create_os_thread(&threads[1], race_observer_setting, &setter, 0) == OS_THREAD_OK);
        ASSERT(unlock_os_mutex(barrier) == OS_THREAD_OK);
        for (size_t i = 0; i < 2; ++i)
            ASSERT(join_os_thread(threads[i], NULL) == OS_THREAD_OK
                   && destroy_os_thread(threads[i]) == OS_THREAD_OK);
        ASSERT(destroy_os_mutex(barrier) == OS_THREAD_OK && launcher.started);
        ASSERT(setter.result == MSTAT_OK || setter.result == MSTAT_PROPERTY_IS_CONSTANT);
        expected = setter.result == MSTAT_OK ? first : last;
        process_execution_enter(parent);
    } else {
        ASSERT(start_created_process(child, parent->main_thread, &platform));
    }
    ASSERT(created_process_callback(child) == expected && parent->process_observers
           && parent->gc_roots_size == roots + 1);
    ASSERT(set_object_property(child, on_exit, get_null_object()) == MSTAT_PROPERTY_IS_CONSTANT);
    object_t *delivered = NULL, *callback = NULL;
    ASSERT(!take_ready_process_observer(parent, &delivered, &callback) && !delivered && !callback);
    const string_value_t bindings[] = {STATIC_STRING(U"child"),
                                       STATIC_STRING(U"first"),
                                       STATIC_STRING(U"last")};
    for (size_t i = 0; i < 3; ++i) {
        object_t *key = create_string_object(parent, bindings[i]);
        ASSERT(set_object_property(scope, key, get_null_object()) == MSTAT_OK);
        DECREF(key);
    }
    collect_garbage(parent);
    ASSERT(all_created_handles(parent) == 1 && created_process_callback(child) == expected);
    if (race) {
        object_t *method = property(parent, &parent->process_proto.base, U"stop");
        const builtin_function_t *stop = ((builtin_function_object_t *)method)->descriptor;
        object_t *status = get_exit_code_object(42);
        operation_result_t stopped = stop->execute_method(child, &status, 1, parent->main_thread);
        ASSERT(!stopped.is_exception && stopped.value == child);
        DECREF(stopped.value);
    }
    process_execution_leave(parent);

    if (drop_parent && !drop_after_publication) {
        destroy_process(parent);
        parent = NULL;
        free_bytecode(program);
        program = NULL;
        ASSERT(retire_process_registration(&initial, 0)
               && !read_process_registry_code(registry, NULL));
    }
    ASSERT(unlock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    process_waiter_t waiter = register_process_waiter(record);
    process_outcome_t result = wait_process_completion(&waiter);
    ASSERT(result.kind
               == (race     ? PROCESS_STOPPED
                   : normal ? PROCESS_RETURNED
                            : PROCESS_EXPLICIT_EXIT)
           && result.code
                  == (race     ? 42
                      : normal ? 0
                               : 7));
    if (drop_parent) {
        if (drop_after_publication) {
            /* A genuine, already published delivery is discarded if the
               parent terminates before its eventual dispatcher claims it. */
            destroy_process(parent);
            free_bytecode(program);
            ASSERT(retire_process_registration(&initial, 0));
        }
        ASSERT(!take_process_observer(record));
    } else {
        process_execution_enter(parent);
        process_observer_registration_t *event =
            take_ready_process_observer(parent, &delivered, &callback);
        ASSERT(event && delivered == child && callback == expected
               && read_process_completion(record, NULL) && parent->gc_roots_size == roots + 1);
        ASSERT(!take_ready_process_observer(parent, &delivered, &callback));
        collect_garbage(parent);
        ASSERT(all_created_handles(parent) == 1);
        /* This is the internal consumer boundary only; never invoke user code
           before the separate dispatch task. Release after the event ends. */
        finish_process_observer(parent, event);
        collect_garbage(parent);
        ASSERT(!all_created_handles(parent) && !parent->process_observers
               && parent->gc_roots_size == roots && !take_process_observer(record));
        process_execution_leave(parent);
        destroy_process(parent);
        free_bytecode(program);
        ASSERT(retire_process_registration(&initial, 0));
    }
    release_process_completion(record);
    ASSERT(wait_process_registry(registry) == 0);
    destroy_process_registry(registry);
    ASSERT(destroy_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    delayed_process_launch = (delayed_process_launch_t){0};
    return true;
}

static bool check_no_process_observer() {
    bytecode_t *program = compile_source(U"var child=Process.create(func(){return 0;});");
    process_t *parent = create_process();
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    ASSERT(program && parent && registry);
    process_execution_enter(parent);
    ASSERT(configure_process_host_registration(parent, &initial));
    process_execution_leave(parent);
    ASSERT(!run(parent, program));
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *child = property(parent, scope, U"child");
    ASSERT(child && !created_process_callback(child));
    process_completion_t *record = retain_process_completion(created_process_completion(child));
    size_t roots = parent->gc_roots_size;
    ASSERT(create_os_mutex(&delayed_process_launch.gate) == OS_THREAD_OK
           && lock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    process_start_platform_t platform = {.launch = launch_delayed_process};
    ASSERT(start_created_process(child, parent->main_thread, &platform));
    ASSERT(!parent->process_observers && parent->gc_roots_size == roots);
    object_t *key = create_string_object(parent, STATIC_STRING(U"child"));
    ASSERT(set_object_property(scope, key, get_null_object()) == MSTAT_OK);
    DECREF(key);
    collect_garbage(parent);
    ASSERT(!all_created_handles(parent) && !parent->process_observers
           && parent->gc_roots_size == roots
           && get_process_completion_state(record) == PROCESS_RUNNING);
    process_execution_leave(parent);
    destroy_process(parent);
    free_bytecode(program);
    ASSERT(retire_process_registration(&initial, 0));
    ASSERT(unlock_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    process_waiter_t waiter = register_process_waiter(record);
    process_outcome_t result = wait_process_completion(&waiter);
    ASSERT(result.kind == PROCESS_RETURNED && result.code == 0 && !take_process_observer(record));
    release_process_completion(record);
    ASSERT(wait_process_registry(registry) == 0);
    destroy_process_registry(registry);
    ASSERT(destroy_os_mutex(delayed_process_launch.gate) == OS_THREAD_OK);
    delayed_process_launch = (delayed_process_launch_t){0};
    return true;
}

bool test_process_observer_roots() {
    ASSERT(check_no_process_observer());
    ASSERT(check_process_observer_roots(false, false, false, false)
           && check_process_observer_roots(false, false, false, true));
    ASSERT(check_process_observer_roots(true, false, false, false));
    ASSERT(check_process_observer_roots(true, false, true, false));
    ASSERT(check_process_observer_roots(false, true, false, false));
    return true;
}

typedef struct {
    process_t *parent;
    bytecode_t *program;
    bool returned;
    int status;
} endpoint_run_t;

static void *run_endpoint_parent(void *opaque) {
    endpoint_run_t *run_task = opaque;
    run_task->status = run(run_task->parent, run_task->program);
    process_execution_enter(run_task->parent);
    run_task->returned = true;
    if (broadcast_os_condition(run_task->parent->threads_changed) != OS_THREAD_OK)
        abort();
    process_execution_leave(run_task->parent);
    return NULL;
}

/** Returns with the live parent's model lock held at an actual wait boundary.
 * Its child is gated by a unique filesystem signal, not a timing delay. */
static bool wait_endpoint_parent(endpoint_run_t *task, os_thread_t **thread) {
    ASSERT(create_os_thread(thread, run_endpoint_parent, task, 0) == OS_THREAD_OK);
    process_execution_enter(task->parent);
    while (!task->parent->stop_waits && !task->returned)
        ASSERT(wait_os_condition(task->parent->threads_changed, task->parent->execution_mutex)
               == OS_THREAD_OK);
    ASSERT(!task->returned && task->parent->execution && task->parent->active_threads);
    return true;
}

typedef struct {
    const process_observer_endpoint_ref_t *ref;
    os_mutex_t *mutex;
    os_condition_t *changed;
    bool begun, go, admitted, live;
} endpoint_racer_t;

static void *race_endpoint_borrow(void *opaque) {
    endpoint_racer_t *racer = opaque;
    process_observer_borrow_t borrow = {0};
    racer->admitted = begin_process_observer_borrow(racer->ref, &borrow);
    if (lock_os_mutex(racer->mutex) != OS_THREAD_OK)
        abort();
    racer->begun = true;
    if (broadcast_os_condition(racer->changed) != OS_THREAD_OK)
        abort();
    while (!racer->go)
        if (wait_os_condition(racer->changed, racer->mutex) != OS_THREAD_OK)
            abort();
    if (unlock_os_mutex(racer->mutex) != OS_THREAD_OK)
        abort();
    if (racer->admitted) {
        racer->live = lock_process_observer_parent(&borrow) != NULL;
        release_process_observer_borrow(&borrow);
    }
    return NULL;
}

typedef struct {
    process_t *parent;
    atomic_bool finished;
} endpoint_destroy_t;

static void *destroy_endpoint_parent(void *opaque) {
    endpoint_destroy_t *destroyer = opaque;
    destroy_process(destroyer->parent);
    atomic_store(&destroyer->finished, true);
    return NULL;
}

static os_thread_status_t fail_endpoint_mutex(os_mutex_t **out) {
    *out = NULL;
    return OS_THREAD_ERROR;
}

static os_thread_status_t fail_endpoint_condition(os_condition_t **out) {
    *out = NULL;
    return OS_THREAD_ERROR;
}

static void
configure_endpoint_arguments(process_t *parent, const char *const *paths, size_t count) {
    object_t *args[7] = {0};
    if (count > sizeof(args) / sizeof(args[0]))
        abort();
    for (size_t i = 0; i < count; ++i)
        args[i] = create_string_object(parent, decode_utf8(paths[i]));
    parent->current_process.arguments =
        create_read_only_array_object(parent, (object_array_t){args, count});
    for (size_t i = 0; i < count; ++i)
        DECREF(args[i]);
}

static bool complete_endpoint_child(process_completion_t *record) {
    process_waiter_t waiter = register_process_waiter(record);
    process_outcome_t result = wait_process_completion(&waiter);
    ASSERT(result.kind == PROCESS_RETURNED && result.code == 0 && !take_process_observer(record));
    release_process_completion(record);
    return true;
}

bool test_process_observer_endpoint() {
    char *tmp = temporary_fs_directory(NULL);
    char *prefix = join_fs_path(tmp, "goat-observer-endpoint", NULL);
    char *dir = create_fs_temporary(prefix, true, NULL, NULL);
    FREE(prefix);
    FREE(tmp);
    ASSERT(dir);
    const char *names[] =
        {"worker.goat", "old-child", "old-blocker", "new-child", "new-blocker", "other-child"};
    char *paths[6] = {0};
    for (size_t i = 0; i < 6; ++i) {
        paths[i] = join_fs_path(dir, names[i], NULL);
        ASSERT(paths[i]);
    }
    ASSERT(cold_file_write(paths[0],
                           "const gate=Process.current().arguments[0];"
                           "while(true){try{open(gate).close();break;}catch(e){}}"));
    bytecode_t *old_program =
        compile_source(U"const args=Process.current().arguments;"
                       U"var old=Process.create(args[0],args[1]);old.onExit=func(p){};"
                       U"var blocker=Process.create(args[0],args[2]).start();blocker.wait();");
    bytecode_t *new_program = compile_source(
        U"const nextArgs=Process.current().arguments;"
        U"var newer=Process.create(nextArgs[0],nextArgs[3]);newer.onExit=func(p){};newer.start();"
        U"var nextBlocker=Process.create(nextArgs[0],nextArgs[4]).start();nextBlocker.wait();");
    bytecode_t *other_program = compile_source(U"const args=Process.current().arguments;"
                                               U"var "
                                               U"other=Process.create(args[0],args[5]);other."
                                               U"onExit=func(p){};other.start();other.wait();");
    process_t *parent = create_process(), *other_parent = create_process();
    process_registration_t initial = {0}, other_initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    process_registry_t *other_registry = create_process_registry(&other_initial);
    ASSERT(old_program && new_program && other_program && parent && other_parent && registry
           && other_registry);
    process_execution_enter(parent);
    ASSERT(configure_process_host_registration(parent, &initial));
    configure_endpoint_arguments(parent, (const char *const *)paths, 6);
    process_execution_leave(parent);
    process_execution_enter(other_parent);
    ASSERT(configure_process_host_registration(other_parent, &other_initial));
    configure_endpoint_arguments(other_parent, (const char *const *)paths, 6);
    process_execution_leave(other_parent);

    endpoint_run_t old_run = {.parent = parent, .program = old_program};
    os_thread_t *old_thread = NULL;
    ASSERT(wait_endpoint_parent(&old_run, &old_thread));
    ASSERT(!parent->observer_endpoint && !parent->process_observers);
    object_t *old_child = property(parent, parent->main_thread->context->data, U"old");
    ASSERT(old_child && created_process_child(old_child) && created_process_callback(old_child));
    process_completion_t *old_record =
        retain_process_completion(created_process_completion(old_child));
    size_t roots = parent->gc_roots_size;
    process_observer_endpoint_platform_t fail_mutex = {.create_mutex = fail_endpoint_mutex};
    process_observer_endpoint_platform_t fail_condition = {.create_condition =
                                                               fail_endpoint_condition};
    process_start_platform_t failures[] = {{.endpoint_platform = &fail_mutex},
                                           {.endpoint_platform = &fail_condition},
                                           {.launch_notifier = fail_notifier_launch},
                                           {.launch = fail_process_launch}};
    for (size_t i = 0; i < 4; ++i) {
        ASSERT(!start_created_process(old_child, parent->main_thread, &failures[i])
               && created_process_child(old_child) && created_process_callback(old_child)
               && !parent->observer_endpoint && !parent->process_observers
               && parent->gc_roots_size == roots
               && get_process_completion_state(old_record) == PROCESS_CREATED);
    }
    ASSERT(start_created_process(old_child, parent->main_thread, NULL));
    process_observer_endpoint_ref_t old_ref = {0};
    ASSERT(prepare_process_observer_endpoint(parent, &old_ref, NULL) && old_ref.endpoint
           && old_ref.epoch && parent->process_observers);
    process_execution_leave(parent);
    process_observer_borrow_t live = {0};
    ASSERT(begin_process_observer_borrow(&old_ref, &live)
           && lock_process_observer_parent(&live) == parent);
    release_process_observer_borrow(&live);

    endpoint_racer_t racer = {.ref = &old_ref};
    ASSERT(create_os_mutex(&racer.mutex) == OS_THREAD_OK
           && create_os_condition(&racer.changed) == OS_THREAD_OK);
    process_execution_enter(parent);
    ASSERT(lock_os_mutex(racer.mutex) == OS_THREAD_OK);
    os_thread_t *borrower = NULL;
    ASSERT(create_os_thread(&borrower, race_endpoint_borrow, &racer, 0) == OS_THREAD_OK);
    while (!racer.begun)
        ASSERT(wait_os_condition(racer.changed, racer.mutex) == OS_THREAD_OK);
    ASSERT(racer.admitted && unlock_os_mutex(racer.mutex) == OS_THREAD_OK);
    /* Native borrow admission did not wait for the model lock held here.
       Let the last real program thread finish before allowing model admission. */
    process_execution_leave(parent);
    ASSERT(cold_file_write(paths[2], "ready") && join_os_thread(old_thread, NULL) == OS_THREAD_OK
           && destroy_os_thread(old_thread) == OS_THREAD_OK && !old_run.status);
    ASSERT(lock_os_mutex(racer.mutex) == OS_THREAD_OK);
    racer.go = true;
    ASSERT(signal_os_condition(racer.changed) == OS_THREAD_OK
           && unlock_os_mutex(racer.mutex) == OS_THREAD_OK);
    ASSERT(join_os_thread(borrower, NULL) == OS_THREAD_OK
           && destroy_os_thread(borrower) == OS_THREAD_OK && !racer.live);
    ASSERT(destroy_os_condition(racer.changed) == OS_THREAD_OK
           && destroy_os_mutex(racer.mutex) == OS_THREAD_OK);
    ASSERT(!begin_process_observer_borrow(&old_ref, &live)
           && get_process_completion_state(old_record) == PROCESS_RUNNING);

    /* Reuse the same parent VM, as REPL execution does. A new epoch must
       admit new tokens, never the delayed child's old capability. */
    process_execution_enter(parent);
    /* A new REPL image starts at its new entry address. The fixture uses
       independent test images, so that entry is zero. */
    parent->main_thread->instr_id = 0;
    process_execution_leave(parent);
    endpoint_run_t new_run = {.parent = parent, .program = new_program};
    os_thread_t *new_thread = NULL;
    ASSERT(wait_endpoint_parent(&new_run, &new_thread));
    object_t *new_child = property(parent, parent->main_thread->context->data, U"newer");
    process_completion_t *new_record =
        retain_process_completion(created_process_completion(new_child));
    process_observer_endpoint_ref_t new_ref = {0};
    ASSERT(new_record && prepare_process_observer_endpoint(parent, &new_ref, NULL)
           && new_ref.endpoint == old_ref.endpoint && new_ref.epoch > old_ref.epoch
           && !begin_process_observer_borrow(&old_ref, &live));
    process_execution_leave(parent);
    ASSERT(begin_process_observer_borrow(&new_ref, &live)
           && lock_process_observer_parent(&live) == parent);
    release_process_observer_borrow(&live);

    endpoint_run_t other_run = {.parent = other_parent, .program = other_program};
    os_thread_t *other_thread = NULL;
    ASSERT(wait_endpoint_parent(&other_run, &other_thread));
    object_t *other_child =
        property(other_parent, other_parent->main_thread->context->data, U"other");
    process_completion_t *other_record =
        retain_process_completion(created_process_completion(other_child));
    process_observer_endpoint_ref_t other_ref = {0};
    ASSERT(other_record && prepare_process_observer_endpoint(other_parent, &other_ref, NULL)
           && other_ref.endpoint && other_ref.endpoint != new_ref.endpoint);
    process_observer_borrow_t stopped_pin = {0};
    ASSERT(begin_process_observer_borrow(&other_ref, &stopped_pin));
    ASSERT(request_process_stop(other_parent, 25)
           && !begin_process_observer_borrow(&other_ref, &live)
           && !other_parent->process_observers);
    process_execution_leave(other_parent);
    /* A pin obtained before stop is not permission to enter a stopped VM. */
    ASSERT(!lock_process_observer_parent(&stopped_pin));
    release_process_observer_borrow(&stopped_pin);
    ASSERT(join_os_thread(other_thread, NULL) == OS_THREAD_OK
           && destroy_os_thread(other_thread) == OS_THREAD_OK);
    ASSERT(process_stop_code(other_parent) == 25);
    destroy_process(other_parent);
    wait_process_observer_endpoint_closed(&other_ref);
    ASSERT(!begin_process_observer_borrow(&other_ref, &live));
    ASSERT(retire_process_registration(&other_initial, 25));
    ASSERT(cold_file_write(paths[5], "ready") && complete_endpoint_child(other_record)
           && wait_process_registry(other_registry) == 25);
    destroy_process_registry(other_registry);
    release_process_observer_endpoint(&other_ref);

    /* Keep a native borrow across natural finish and physical destruction.
       The destructor must close first and wait without owning the model. */
    ASSERT(begin_process_observer_borrow(&new_ref, &live));
    ASSERT(cold_file_write(paths[4], "ready") && join_os_thread(new_thread, NULL) == OS_THREAD_OK
           && destroy_os_thread(new_thread) == OS_THREAD_OK && !new_run.status);
    endpoint_destroy_t destroyer = {.parent = parent};
    atomic_init(&destroyer.finished, false);
    os_thread_t *destructor = NULL;
    ASSERT(create_os_thread(&destructor, destroy_endpoint_parent, &destroyer, 0) == OS_THREAD_OK);
    wait_process_observer_endpoint_closed(&new_ref);
    process_observer_borrow_t denied = {0};
    ASSERT(!atomic_load(&destroyer.finished) && !begin_process_observer_borrow(&new_ref, &denied)
           && !lock_process_observer_parent(&live));
    release_process_observer_borrow(&live);
    ASSERT(join_os_thread(destructor, NULL) == OS_THREAD_OK
           && destroy_os_thread(destructor) == OS_THREAD_OK && atomic_load(&destroyer.finished));
    ASSERT(!begin_process_observer_borrow(&old_ref, &denied));
    ASSERT(retire_process_registration(&initial, 0) && !read_process_registry_code(registry, NULL));
    /* Both delayed children still own native capabilities, but neither can
       delay teardown or publish into a freed parent. Their own results are real. */
    ASSERT(cold_file_write(paths[1], "ready") && cold_file_write(paths[3], "ready")
           && complete_endpoint_child(old_record) && complete_endpoint_child(new_record)
           && wait_process_registry(registry) == 0);
    destroy_process_registry(registry);
    release_process_observer_endpoint(&old_ref);
    release_process_observer_endpoint(&new_ref);
    free_bytecode(old_program);
    free_bytecode(new_program);
    free_bytecode(other_program);
    ASSERT(remove_fs_tree(dir, NULL));
    for (size_t i = 0; i < 6; ++i)
        FREE(paths[i]);
    FREE(dir);
    return true;
}

static atomic_uint observer_launch_attempts;

static os_thread_status_t fail_observer_worker(os_thread_t **out,
                                               os_thread_function_t callback,
                                               void *argument,
                                               size_t stack_size) {
    *out = NULL;
    atomic_fetch_add(&observer_launch_attempts, 1);
    return OS_THREAD_ERROR;
}

static bool check_observer_dispatch(const gchar_t *source,
                                    process_outcome_t expected,
                                    int parent_status,
                                    bool fail_launch) {
    bytecode_t *program = compile_source(source);
    process_t *parent = create_process();
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    ASSERT(program && parent && registry);
    process_execution_enter(parent);
    ASSERT(configure_process_host_registration(parent, &initial));
    exit_flush_platform_t no_lanes = {.launch = fail_process_launch};
    ASSERT(configure_native_vm_exit_platform(parent, &no_lanes));
    size_t roots = parent->gc_roots_size;
    if (fail_launch)
        parent->observer_worker_launch = fail_observer_worker;
    atomic_store(&observer_launch_attempts, 0);
    process_execution_leave(parent);
    ASSERT(run(parent, program) == parent_status);
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *child = property(parent, scope, U"child");
    object_t *calls = property(parent, scope, U"calls");
    ASSERT(child && calls && is_integer_object(calls)
           && get_object_integer_value(calls).value == (fail_launch ? 0 : 1));
    ASSERT(atomic_load(&observer_launch_attempts) == (fail_launch ? 1 : 0));
    process_outcome_t outcome = {0};
    process_completion_t *record = created_process_completion(child);
    ASSERT(record && read_process_completion(record, &outcome) && outcome.kind == expected.kind
           && outcome.code == expected.code && !take_process_observer(record)
           && !parent->process_observers && parent->gc_roots_size == roots
           && !parent->active_threads);
    /* This is a real ordinary worker, but its return value is not an
       unobservable extra join root. Failure never creates a fake worker. */
    size_t workers = 0;
    for (thread_t *thread = parent->main_thread->next; thread != parent->main_thread;
         thread = thread->next) {
        if (thread->program_worker) {
            ++workers;
            ASSERT(thread->finished && !thread->exit_observer && !thread->completion_value);
        }
    }
    ASSERT(workers == (fail_launch ? 0u : 1u));
    process_execution_leave(parent);
    destroy_process(parent);
    free_bytecode(program);
    ASSERT(retire_process_registration(&initial, (uint8_t)parent_status)
           && wait_process_registry(registry) == parent_status);
    destroy_process_registry(registry);
    return true;
}

static bool check_observer_stopped_worker() {
    char *tmp = temporary_fs_directory(NULL);
    char *prefix = join_fs_path(tmp, "goat-observer-worker-stop", NULL);
    char *dir = create_fs_temporary(prefix, true, NULL, NULL);
    FREE(prefix);
    FREE(tmp);
    ASSERT(dir);
    char *worker = join_fs_path(dir, "sibling.goat", NULL);
    char *gate = join_fs_path(dir, "gate", NULL);
    ASSERT(worker && gate
           && cold_file_write(worker,
                              "const "
                              "gate=Process.current().arguments[0];while(true){try{open(gate)."
                              "close();break;}catch(e){}}"));
    bytecode_t *program = compile_source(
        U"const args=Process.current().arguments;"
        U"const sibling=Process.create(args[0],args[1]).start();"
        U"const child=Process.create(func(){exit(7);});"
        U"child.onExit=func(p){if(p!=child || p.wait()!=7)throw \"bad delivery\";sibling.wait();};"
        U"child.start().wait();");
    process_t *parent = create_process();
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    ASSERT(program && parent && registry);
    process_execution_enter(parent);
    ASSERT(configure_process_host_registration(parent, &initial));
    const char *paths[] = {worker, gate};
    configure_endpoint_arguments(parent, paths, 2);
    process_execution_leave(parent);
    endpoint_run_t run_task = {.parent = parent, .program = program};
    os_thread_t *runner = NULL;
    ASSERT(create_os_thread(&runner, run_endpoint_parent, &run_task, 0) == OS_THREAD_OK);
    process_execution_enter(parent);
    while (
        !run_task.returned
        && (!parent->main_thread->finished || !parent->stop_waits || parent->active_threads != 1))
        ASSERT(wait_os_condition(parent->threads_changed, parent->execution_mutex) == OS_THREAD_OK);
    ASSERT(!run_task.returned && parent->main_thread->finished && parent->active_threads == 1
           && parent->process_observers && parent->stop_waits);
    thread_t *callback = parent->main_thread->next;
    ASSERT(callback != parent->main_thread && callback->exit_observer && callback->program_worker);
    object_t *scope = parent->main_thread->context->data;
    process_completion_t *child =
        retain_process_completion(created_process_completion(property(parent, scope, U"child")));
    process_completion_t *sibling =
        retain_process_completion(created_process_completion(property(parent, scope, U"sibling")));
    process_outcome_t result = {0};
    ASSERT(child && sibling && read_process_completion(child, &result) && result.code == 7);
    /* Registration won, the last ordinary user thread already returned,
       and callback is now blocked on an independent child. Parent stop
       cancels that ordinary worker, not the unfinished sibling VM. */
    ASSERT(request_process_stop(parent, 25));
    process_execution_leave(parent);
    ASSERT(join_os_thread(runner, NULL) == OS_THREAD_OK && destroy_os_thread(runner) == OS_THREAD_OK
           && run_task.status == 25);
    ASSERT(!parent->process_observers && !parent->active_threads && !take_process_observer(child)
           && !read_process_completion(sibling, NULL));
    destroy_process(parent);
    free_bytecode(program);
    ASSERT(retire_process_registration(&initial, 25));
    ASSERT(cold_file_write(gate, "ready") && complete_endpoint_child(sibling)
           && wait_process_registry(registry) == 25);
    release_process_completion(child);
    destroy_process_registry(registry);
    ASSERT(remove_fs_tree(dir, NULL));
    FREE(worker);
    FREE(gate);
    FREE(dir);
    return true;
}

/** A late result from an earlier REPL execution must never be delivered
 * into a later, genuinely active execution of the same parent VM. */
static bool check_old_epoch_dispatch() {
    char *tmp = temporary_fs_directory(NULL);
    char *prefix = join_fs_path(tmp, "goat-observer-old-epoch", NULL);
    char *dir = create_fs_temporary(prefix, true, NULL, NULL);
    FREE(prefix);
    FREE(tmp);
    ASSERT(dir);
    char *worker = join_fs_path(dir, "worker.goat", NULL);
    char *old_gate = join_fs_path(dir, "old", NULL);
    char *new_gate = join_fs_path(dir, "new", NULL);
    ASSERT(worker && old_gate && new_gate
           && cold_file_write(worker,
                              "const "
                              "gate=Process.current().arguments[0];while(true){try{open(gate)."
                              "close();break;}catch(e){}}"));
    bytecode_t *old_program =
        compile_source(U"const args=Process.current().arguments;var oldCalls=0;"
                       U"const "
                       U"oldChild=Process.create(args[0],args[1]);oldChild.onExit=func(p){oldCalls+"
                       U"+;};oldChild.start();");
    bytecode_t *new_program = compile_source(
        U"const args2=Process.current().arguments;var newCalls=0;"
        U"const newChild=Process.create(args2[0],args2[2]);"
        U"newChild.onExit=func(p){if(p!=newChild || p.wait()!=0)throw \"bad event\";newCalls++;};"
        U"newChild.start().wait();");
    process_t *parent = create_process();
    process_registration_t initial = {0};
    process_registry_t *registry = create_process_registry(&initial);
    ASSERT(old_program && new_program && parent && registry);
    process_execution_enter(parent);
    ASSERT(configure_process_host_registration(parent, &initial));
    const char *paths[] = {worker, old_gate, new_gate};
    configure_endpoint_arguments(parent, paths, 3);
    process_execution_leave(parent);
    ASSERT(!run(parent, old_program));
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    process_completion_t *old_record =
        retain_process_completion(created_process_completion(property(parent, scope, U"oldChild")));
    ASSERT(old_record && !read_process_completion(old_record, NULL) && !parent->process_observers
           && !parent->active_threads);
    parent->main_thread->instr_id = 0;
    process_execution_leave(parent);
    endpoint_run_t next = {.parent = parent, .program = new_program};
    os_thread_t *runner = NULL;
    ASSERT(wait_endpoint_parent(&next, &runner));
    ASSERT(parent->process_observers && parent->active_threads == 1);
    process_execution_leave(parent);
    ASSERT(cold_file_write(old_gate, "ready") && complete_endpoint_child(old_record));
    process_execution_enter(parent);
    ASSERT(parent->active_threads == 1 && !next.returned
           && get_object_integer_value(property(parent, scope, U"oldCalls")).value == 0);
    process_execution_leave(parent);
    ASSERT(cold_file_write(new_gate, "ready") && join_os_thread(runner, NULL) == OS_THREAD_OK
           && destroy_os_thread(runner) == OS_THREAD_OK && !next.status);
    ASSERT(!parent->process_observers
           && get_object_integer_value(property(parent, scope, U"oldCalls")).value == 0
           && get_object_integer_value(property(parent, scope, U"newCalls")).value == 1);
    destroy_process(parent);
    free_bytecode(old_program);
    free_bytecode(new_program);
    ASSERT(retire_process_registration(&initial, 0) && wait_process_registry(registry) == 0);
    destroy_process_registry(registry);
    ASSERT(remove_fs_tree(dir, NULL));
    FREE(worker);
    FREE(old_gate);
    FREE(new_gate);
    FREE(dir);
    return true;
}

bool test_process_observer_dispatch() {
    ASSERT(check_observer_dispatch(U"var calls=0;const child=Process.create(func(){return 0;});"
                                   U"child.onExit=func(p){if(p!=child || p.wait()!=0)throw \"bad "
                                   U"callback\";calls++;return p;};"
                                   U"child.start().wait();child.stop(42).wait();",
                                   (process_outcome_t){PROCESS_RETURNED, 0},
                                   0,
                                   false));
    ASSERT(check_observer_dispatch(U"var calls=0;const child=Process.create(func(){while(true){}});"
                                   U"child.onExit=func(p){if(p!=child || p.exitCode!=42 || "
                                   U"p.wait()!=42)throw \"bad callback\";calls++;};"
                                   U"child.start().stop(42).stop(0).wait();",
                                   (process_outcome_t){PROCESS_STOPPED, 42},
                                   0,
                                   false));
    ASSERT(check_observer_dispatch(
        U"var calls=0;const child=Process.create(func(){exit(7);});"
        U"child.onExit=func(p){calls++;throw \"handler failed\";};child.start().wait();",
        (process_outcome_t){PROCESS_EXPLICIT_EXIT, 7},
        1,
        false));
    ASSERT(check_observer_dispatch(U"var calls=0;const child=Process.create(func(){exit(7);});"
                                   U"child.onExit=func(p){calls++;exit(25);};child.start().wait();",
                                   (process_outcome_t){PROCESS_EXPLICIT_EXIT, 7},
                                   25,
                                   false));
    ASSERT(check_observer_dispatch(
        U"var calls=0;const child=Process.create(func(){exit(7);});"
        U"child.onExit=func(p){calls++;};child.start().wait();child.stop().wait();",
        (process_outcome_t){PROCESS_EXPLICIT_EXIT, 7},
        0,
        true));
    ASSERT(check_observer_stopped_worker());
    ASSERT(check_old_epoch_dispatch());
    return true;
}

bool test_public_process_retained_entry() {
    bytecode_t *origin = compile_source(U"const worker=func(x){return x;};");
    bytecode_t *caller = compile_source(
        U"const args=Process.current().arguments;const child=Process.create(args[0],args[0]);");
    ASSERT(origin && caller);
    process_t *parent = create_process(), *receiver = create_process();
    ASSERT(parent && receiver && !run(parent, origin));
    process_execution_enter(parent);
    object_t *entry = property(parent, parent->main_thread->context->data, U"worker");
    ASSERT(entry
           && capture_process_launch_arguments(parent,
                                               receiver,
                                               origin,
                                               caller,
                                               (object_array_t){&entry, 1},
                                               NULL,
                                               NULL)
                  == PROCESS_ARGUMENTS_OK);
    process_execution_leave(parent);
    destroy_process(parent);
    free_bytecode(origin);
    /* No default-image fallback is permitted across these two independent
       standalone images. The public creation takes the retained actual origin. */
    ASSERT(!run(receiver, caller));
    object_t *handle = property(receiver, receiver->main_thread->context->data, U"child");
    cold_child_t *child = created_process_child(handle);
    ASSERT(child);
    process_t *prepared = cold_child_process(child);
    object_t *selected = cold_child_entry(child);
    object_array_t values = cold_child_arguments(child);
    ASSERT(selected && values.size == 1 && values.items[0]->process == prepared);
    ASSERT(get_object_module(selected) == get_object_module(values.items[0]));
    ASSERT(get_object_module(selected) == prepared->launch_module
           && get_object_module(selected) != prepared->module);
    ASSERT(find_standalone_image(prepared, bytecode_image_identity(cold_child_code(child)))
           && !prepared->active_threads && !prepared->host_registration);
    destroy_process(receiver);
    free_bytecode(caller);
    return true;
}

typedef struct {
    process_t *child;
    bytecode_t *code;
    bool saw_linked;
} cancel_binding_t;

static bool cancel_after_binding(void *context) {
    cancel_binding_t *state = context;
    if (state->code->declaration_unit)
        abort(); /* Declaration identities must not be installed before commit. */
    for (object_t *obj = state->child->objects.head; obj; obj = obj->next)
        for (size_t i = 0; i < get_object_field_count(obj); ++i) {
            field_cell_t *cell = get_object_field_at(obj, i);
            if (cell->binding_unit && cell->declaration_id == 123) {
                state->saw_linked = true;
                collect_garbage(state->child);
                return false;
            }
        }
    return true;
}

bool test_copied_goat_objects() {
    bytecode_t *code = compile_source(U"var base={var n=7;};var item=base->{var data=[1];};");
    ASSERT(code);
    process_t *parent = create_process(), *child = create_process();
    ASSERT(parent && child && !run(parent, code));
    bytecode_t *child_code = retain_standalone_bytecode(code);
    ASSERT(child_code && !child_code->declaration_unit);
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *base = property(parent, scope, U"base"), *item = property(parent, scope, U"item");
    ASSERT(base && item);
    /* This non-optimized fixture need not emit bound declarations. Install a
       model descriptor to exercise the same field metadata transport explicitly. */
    object_t *parent_key = create_string_object(parent, STATIC_STRING(U"n"));
    field_cell_t *parent_field = get_own_field_cell(base, parent_key);
    ASSERT(parent_field && !parent_field->binding_unit);
    if (!code->declaration_unit)
        code->declaration_unit = create_module_identity();
    parent_field->binding_unit = retain_module_identity(code->declaration_unit);
    parent_field->declaration_id = 123;
    DECREF(parent_key);
    object_t *args[] = {item, base};
    process_arguments_t arguments = {0};
    size_t roots = child->gc_roots_size;
    cancel_binding_t cancel = {.child = child, .code = child_code};
    ASSERT(copy_process_arguments_with_code(parent,
                                            child,
                                            code,
                                            child_code,
                                            (object_array_t){args, 2},
                                            cancel_after_binding,
                                            &cancel,
                                            &arguments)
           == PROCESS_ARGUMENTS_CANCELLED);
    ASSERT(cancel.saw_linked && !arguments.root.serial && !child_code->declaration_unit
           && child->gc_roots_size == roots);
    ASSERT(copy_process_arguments_with_code(parent,
                                            child,
                                            code,
                                            child_code,
                                            (object_array_t){args, 2},
                                            NULL,
                                            NULL,
                                            &arguments)
           == PROCESS_ARGUMENTS_OK);
    object_array_t copies = process_argument_values(&arguments);
    ASSERT(copies.size == 2
           && get_inheritance_prototypes(copies.items[0]).items[0] == copies.items[1]);
    ASSERT(get_inheritance_prototypes(copies.items[0]).size == 1);
    ASSERT(child_code->declaration_unit && child_code->declaration_unit != code->declaration_unit);
    object_t *key = create_string_object(child, STATIC_STRING(U"n"));
    function_access_t access;
    init_function_access_in_file(&access, child->module, 0);
    property_lookup_t found = lookup_accessible_property(&access, copies.items[0], key, true);
    ASSERT(found.status == MSTAT_OK && found.storage == copies.items[1]
           && get_object_integer_value(found.value).value == 7);
    ASSERT(found.cell->binding_unit == child_code->declaration_unit
           && found.cell->declaration_id == 123);
    property_lookup_t bound =
        lookup_bound_property(&access, copies.items[1], child_code->declaration_unit, 123);
    ASSERT(bound.status == MSTAT_OK && bound.cell == found.cell);
    DECREF(key);
    key = create_string_object(child, STATIC_STRING(U"data"));
    found = lookup_accessible_property(&access, copies.items[0], key, true);
    ASSERT(found.status == MSTAT_OK && found.value->process == child);
    object_t *zero = get_static_integer_object(0), *nine = get_static_integer_object(9);
    operation_result_t set =
        found.value->vtbl->set_index(child, found.value, (object_array_t){&zero, 1}, nine);
    ASSERT(!set.is_exception);
    DECREF(set.value);
    ASSERT(
        get_object_integer_value(get_array_elements(property(parent, item, U"data")).items[0]).value
        == 1);
    DECREF(key);
    clear_function_access(&access, true);
    bytecode_t *different = compile_source(U"var base={var n=7;};var item=base->{var data=[1];};");
    ASSERT(different && bytecode_image_identity(different) != bytecode_image_identity(code));
    process_arguments_t unrelated = {0};
    ASSERT(copy_process_arguments_with_code(parent,
                                            child,
                                            code,
                                            different,
                                            (object_array_t){args, 2},
                                            NULL,
                                            NULL,
                                            &unrelated)
           == PROCESS_ARGUMENTS_OK);
    ASSERT(!different->declaration_unit);
    key = create_string_object(child, STATIC_STRING(U"n"));
    field_cell_t *other = get_own_field_cell(process_argument_values(&unrelated).items[1], key);
    ASSERT(other && other->binding_unit && other->binding_unit != code->declaration_unit
           && other->binding_unit != child_code->declaration_unit);
    DECREF(key);
    release_process_arguments(&unrelated);
    free_bytecode(different);
    process_execution_leave(parent);
    destroy_process(parent);
    free_bytecode(code);
    ASSERT(get_object_integer_value(property(child, copies.items[1], U"n")).value == 7);
    release_process_arguments(&arguments);
    destroy_process(child);
    free_bytecode(child_code);
    return true;
}

static bool cancel_after_three_object_nodes(void *context) {
    size_t *count = context;
    return ++*count < 3;
}

bool test_object_copy_never_dispatches() {
    bytecode_t *code = compile_source(
        U"var calls=[0,0];var proto={const init=func(){calls[0]=calls[0]+1;};"
        U"const method=func(){calls[1]=calls[1]+1;};};var item=proto->{var n=7;};item.method();");
    ASSERT(code);
    process_t *parent = create_process(), *child = create_process();
    ASSERT(parent && child && !run(parent, code));
    object_t *scope = parent->main_thread->context->data;
    object_t *item = property(parent, scope, U"item");
    ASSERT(item);
    object_t *calls = property(parent, scope, U"calls");
    ASSERT(calls && get_array_elements(calls).size == 2);
    ASSERT(get_object_integer_value(get_array_elements(calls).items[0]).value == 1
           && get_object_integer_value(get_array_elements(calls).items[1]).value == 1);
    process_execution_enter(parent);
    process_arguments_t arguments = {0};
    size_t roots = child->gc_roots_size, checks = 0;
    ASSERT(copy_process_arguments(parent,
                                  child,
                                  (object_array_t){&item, 1},
                                  cancel_after_three_object_nodes,
                                  &checks,
                                  &arguments)
           == PROCESS_ARGUMENTS_CANCELLED);
    ASSERT(checks == 3 && !arguments.root.serial && child->gc_roots_size == roots);
    ASSERT(get_object_integer_value(get_array_elements(calls).items[0]).value == 1
           && get_object_integer_value(get_array_elements(calls).items[1]).value == 1);
    ASSERT(copy_process_arguments(parent, child, (object_array_t){&item, 1}, NULL, NULL, &arguments)
           == PROCESS_ARGUMENTS_UNSUPPORTED); /* Explicitly deferred function transfer (#1028). */
    ASSERT(!arguments.root.serial && child->gc_roots_size == roots);
    ASSERT(get_object_integer_value(get_array_elements(calls).items[0]).value == 1
           && get_object_integer_value(get_array_elements(calls).items[1]).value == 1);
    process_execution_leave(parent);
    destroy_process(parent);
    destroy_process(child);
    free_bytecode(code);
    return true;
}

/* Test-only construction using the proven, immutable body; graph-level method
 * reconstruction is intentionally implemented in the later #1274 task. */
static object_t *retained_callable(process_t *child,
                                   standalone_image_t *image,
                                   const bytecode_function_t *body,
                                   object_t *closure) {
    bytecode_t *code = standalone_image_code(image);
    if (!body || body->parameter_count)
        return NULL;
    object_t *function =
        create_function_object(child,
                               NULL,
                               0,
                               body->body,
                               closure,
                               get_bytecode_native_function(code, body->instruction),
                               false);
    if (function)
        set_function_code_identity(function, bytecode_image_identity(code), body->id, true);
    return function;
}

static bool text_is(object_t *object, const gchar_t *expected) {
    if (!object || object->vtbl->type != TYPE_STRING)
        return false;
    string_value_t value = convert_object_to_string(object);
    bool equal = value.length == STRLEN(expected)
                 && !memcmp(value.data, expected, value.length * sizeof(gchar_t));
    FREE_STRING(value);
    return equal;
}

static bool literal_collision(const bytecode_t *a, const bytecode_t *b) {
    size_t count = a->data_descriptor_count < b->data_descriptor_count ? a->data_descriptor_count
                                                                       : b->data_descriptor_count;
    for (size_t i = 0; i < count; ++i) {
        data_descriptor_t x = a->data_descriptors[i], y = b->data_descriptors[i];
        if (x.kind == DATA_STRING && y.kind == DATA_STRING && x.count == 1 && y.count == 1
            && *(const gchar_t *)(a->data + x.offset) == U'A'
            && *(const gchar_t *)(b->data + y.offset) == U'B')
            return true;
    }
    return false;
}

bool test_retained_standalone_dispatch() {
    bytecode_t *a = compile_source(U"var f=func(){return \"A\";};var caller=func(b,a){return "
                                   U"[b(),a(),join(spawn(a)),b(),a()];};"
                                   U"var fail=func(g){g();};var bad=func(){throw \"from A\";};");
    bytecode_t *b = compile_source(U"var f=func(){return \"B\";};var caller=func(b,a){return "
                                   U"[b(),a(),join(spawn(a)),b(),a()];};"
                                   U"var fail=func(g){g();};var bad=func(){throw \"from B\";};");
    ASSERT(a && b && bytecode_image_identity(a) != bytecode_image_identity(b)
           && literal_collision(a, b));
    process_t *parent = create_process(), *child = create_process();
    ASSERT(parent && child && !run(parent, a));
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    const bytecode_function_t *f =
        resolve_parent_independent_function(property(parent, scope, U"f"), a);
    const bytecode_function_t *bad =
        resolve_parent_independent_function(property(parent, scope, U"bad"), a);
    ASSERT(f && bad);
    standalone_image_t *image = prepare_standalone_image(a),
                       *duplicate = prepare_standalone_image(a);
    ASSERT(image && duplicate
           && standalone_image_module(image) != standalone_image_module(duplicate));
    ASSERT(attach_standalone_image(child, image));
    ASSERT(!attach_standalone_image(child, duplicate));
    discard_standalone_image(duplicate);
    ASSERT(find_standalone_image(child, bytecode_image_identity(a)) == image
           && standalone_image_code(image) != a && standalone_image_module(image) != parent->module
           && standalone_image_module(image) != child->module);
    object_t *builtin = &child->builtins;
    object_t *closure = create_user_defined_object_in_file(child,
                                                           (object_array_t){&builtin, 1},
                                                           standalone_image_module(image),
                                                           0);
    object_t *retained = retained_callable(child, image, f, closure),
             *faulty = retained_callable(child, image, bad, closure);
    ASSERT(retained && faulty);
    gc_root_handle_t retained_root = register_gc_root(child, retained),
                     faulty_root = register_gc_root(child, faulty);
    ASSERT(retained_root.serial && faulty_root.serial);
    DECREF(retained);
    DECREF(faulty);
    object_t *key = create_string_object(child, STATIC_STRING(U"secret"));
    field_cell_t *secret = create_object_field_in_file(closure,
                                                       key,
                                                       get_static_integer_object(7),
                                                       true,
                                                       ACCESS_PRIVATE,
                                                       standalone_image_module(image),
                                                       0,
                                                       get_object_access_domain(closure),
                                                       true);
    ASSERT(secret && can_access_field(get_function_access(retained), secret));
    function_access_t unrelated;
    init_function_access_in_file(&unrelated, child->module, 0);
    ASSERT(!can_access_field(&unrelated, secret));
    clear_function_access(&unrelated, true);
    DECREF(key);
    DECREF(closure);
    object_t *source_root = get_root_object();
    object_t *source_storage =
        create_user_defined_object(parent, (object_array_t){&source_root, 1});
    process_arguments_t transfer = {0};
    ASSERT(copy_process_arguments_with_code(parent,
                                            child,
                                            a,
                                            standalone_image_code(image),
                                            (object_array_t){&source_storage, 1},
                                            NULL,
                                            NULL,
                                            &transfer)
           == PROCESS_ARGUMENTS_OK);
    ASSERT(get_object_module(process_argument_values(&transfer).items[0])
           == standalone_image_module(image));
    release_process_arguments(&transfer);
    DECREF(source_storage);
    process_execution_leave(parent);
    destroy_process(parent);
    free_bytecode(a);
    collect_garbage(child);
    process_execution_enter(child);
    ASSERT(configure_native_vm_exit(child));
    process_execution_leave(child);
    child->gc_force_boundaries = true;
    child->resource_cleanup_enabled = true;
    ASSERT(!run(child, b));
    object_t *entry = property(child, child->main_thread->context->data, U"caller");
    object_t *local = property(child, child->main_thread->context->data, U"f");
    ASSERT(entry && local);
    object_t *args[] = {local, retained};
    int status = run_vm_function_entry(child, b, entry, args, 2, false);
    ASSERT(!status);
    object_t *returned = pop_object_from_stack(child->main_thread->data_stack);
    object_array_t result = get_array_elements(returned);
    ASSERT(result.size == 5 && text_is(result.items[0], U"B") && text_is(result.items[1], U"A")
           && text_is(result.items[2], U"A") && text_is(result.items[3], U"B")
           && text_is(result.items[4], U"A"));
    DECREF(returned);
    ASSERT(standalone_image_cache_bytes(child) > 0);
    collect_garbage(child);
    object_t *fail = property(child, child->main_thread->context->data, U"fail");
    ASSERT(fail && run_vm_function_entry(child, b, fail, &faulty, 1, false) == 1);
    ASSERT(text_is(child->main_thread->exception.value, U"from A"));
    const exception_trace_t *trace = child->main_thread->exception.trace;
    ASSERT(trace && exception_trace_size(trace) >= 2);
    const exception_trace_frame_t *origin = exception_trace_frame(trace, 0);
    ASSERT(origin && origin->module == standalone_image_module(image));
    string_value_t formatted = format_exception_trace(child, trace);
    char *diagnostic = encode_utf8(formatted.data);
    ASSERT(diagnostic && strstr(diagnostic, "retained standalone image #")
           && strstr(diagnostic, "bad"));
    FREE(diagnostic);
    FREE_STRING(formatted);
    ASSERT(unregister_gc_root(child, retained_root) && unregister_gc_root(child, faulty_root));
    destroy_process(child);
    free_bytecode(b);
    return true;
}

bool test_transferred_function_graph() {
    bytecode_t *a = compile_source(
        U"var worker=func(a){return [a[0](),a[1].method(),a[2]()];};"
        U"var f=func(){return \"A\";};var proto={private var hidden=7;external var number=1;"
        U"external const method=func(){return abs(this.number)+this.hidden;};};"
        U"var item=proto->{external var number=9;};var args=[f,item,f];");
    bytecode_t *b =
        compile_source(U"var invoke=func(a){return [\"B\",a[0](),a[1].method(),a[2]()];};");
    ASSERT(a && b);
    process_t *parent = create_process(), *file_child = create_process();
    ASSERT(parent && file_child && !run(parent, a));
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *worker = property(parent, scope, U"worker"),
             *values = property(parent, scope, U"args");
    ASSERT(worker && values);
    cold_child_t *function_child = NULL;
    ASSERT(!prepare_cold_child(parent,
                               worker,
                               a,
                               NULL,
                               "/source/worker.goat",
                               NULL,
                               NULL,
                               &function_child));
    object_t *arg = values;
    object_t *method = property(parent, property(parent, scope, U"proto"), U"method");
    ASSERT(object_function_has_parent_independence(method));
    ASSERT(capture_cold_child_arguments(function_child,
                                        parent,
                                        a,
                                        (object_array_t){&arg, 1},
                                        NULL,
                                        NULL)
           == PROCESS_ARGUMENTS_OK);
    object_array_t copied = get_array_elements(cold_child_arguments(function_child).items[0]);
    ASSERT(copied.size == 3 && copied.items[0] == copied.items[2]
           && copied.items[0] != get_array_elements(values).items[0]);
    process_arguments_t file_arguments = {0};
    size_t checked = 0, roots = file_child->gc_roots_size;
    ASSERT(copy_process_arguments_with_code(parent,
                                            file_child,
                                            a,
                                            b,
                                            (object_array_t){&arg, 1},
                                            cancel_after_three_object_nodes,
                                            &checked,
                                            &file_arguments)
           == PROCESS_ARGUMENTS_CANCELLED);
    ASSERT(checked == 3 && !file_child->standalone_images && file_child->gc_roots_size == roots
           && !file_arguments.root.serial);
    ASSERT(copy_process_arguments_with_code(parent,
                                            file_child,
                                            a,
                                            b,
                                            (object_array_t){&arg, 1},
                                            NULL,
                                            NULL,
                                            &file_arguments)
           == PROCESS_ARGUMENTS_OK);
    object_array_t independent =
        get_array_elements(process_argument_values(&file_arguments).items[0]);
    ASSERT(independent.items[0] == independent.items[2] && independent.items[0] != copied.items[0]);
    standalone_image_t *retained = find_standalone_image(file_child, bytecode_image_identity(a));
    ASSERT(retained
           && get_object_module(independent.items[0]) == standalone_image_module(retained));
    ASSERT(prepare_process_launch(file_child, file_child->module, 0, "/different/entry.goat"));
    process_execution_leave(parent);
    destroy_process(parent);
    free_bytecode(a);
    module_loading_options_t off = {.mode = NATIVE_OFF};
    process_t *function_process = cold_child_process(function_child);
    function_process->gc_force_boundaries = true;
    ASSERT(!run_cold_child(function_child, &off, NULL, 0));
    object_array_t result =
        get_array_elements(peek_object_from_stack(function_process->main_thread->data_stack, 0));
    ASSERT(result.size == 3 && text_is(result.items[0], U"A")
           && get_object_integer_value(result.items[1]).value == 16
           && text_is(result.items[2], U"A"));
    destroy_cold_child(function_child);
    process_execution_enter(file_child);
    ASSERT(configure_native_vm_exit(file_child));
    process_execution_leave(file_child);
    file_child->gc_force_boundaries = true;
    ASSERT(!run(file_child, b));
    object_t *entry = property(file_child, file_child->main_thread->context->data, U"invoke");
    object_t *file_arg = process_argument_values(&file_arguments).items[0];
    ASSERT(entry && !run_vm_function_entry(file_child, b, entry, &file_arg, 1, false));
    result = get_array_elements(peek_object_from_stack(file_child->main_thread->data_stack, 0));
    ASSERT(result.size == 4 && text_is(result.items[0], U"B") && text_is(result.items[1], U"A")
           && get_object_integer_value(result.items[2]).value == 16
           && text_is(result.items[3], U"A"));
    release_process_arguments(&file_arguments);
    destroy_process(file_child);
    free_bytecode(b);
    return true;
}

bool test_rejected_function_graph() {
    bytecode_t *code = compile_source(
        U"const secret=7;const good=func(){return 1;};"
        U"const proto={const f=func(){return secret;};};const arg=[good,[proto->{}]];arg.push(arg);"
        U"const abs=secret;const hidden=func(){return abs;};");
    bytecode_t *other = compile_source(U"println(0);");
    ASSERT(code && other);
    process_t *parent = create_process(), *child = create_process();
    ASSERT(parent && child && !run(parent, code));
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *arg = property(parent, scope, U"arg"), *hidden = property(parent, scope, U"hidden");
    ASSERT(arg && hidden && !object_function_has_parent_independence(hidden));
    size_t roots = child->gc_roots_size;
    process_arguments_t arguments = {0};
    ASSERT(copy_process_arguments_with_code(parent,
                                            child,
                                            code,
                                            other,
                                            (object_array_t){&arg, 1},
                                            NULL,
                                            NULL,
                                            &arguments)
           == PROCESS_ARGUMENTS_UNSUPPORTED);
    ASSERT(!arguments.root.serial && !child->standalone_images && !child->attached_module_graphs
           && child->gc_roots_size == roots);
    ASSERT(copy_process_arguments_with_code(parent,
                                            child,
                                            code,
                                            other,
                                            (object_array_t){&hidden, 1},
                                            NULL,
                                            NULL,
                                            &arguments)
           == PROCESS_ARGUMENTS_UNSUPPORTED);
    ASSERT(!arguments.root.serial && !child->standalone_images && child->gc_roots_size == roots);
    object_t *good = property(parent, scope, U"good");
    ASSERT(copy_process_arguments_with_code(parent,
                                            child,
                                            code,
                                            other,
                                            (object_array_t){&good, 1},
                                            NULL,
                                            NULL,
                                            &arguments)
           == PROCESS_ARGUMENTS_OK);
    ASSERT(object_function_has_parent_independence(process_argument_values(&arguments).items[0]));
    release_process_arguments(&arguments);
    process_execution_leave(parent);
    destroy_process(parent);
    destroy_process(child);
    free_bytecode(code);
    free_bytecode(other);
    /* Runtime inheritance may shadow a syntactically builtin name. Such a
       dynamic binding is still not positive parent-independence evidence. */
    code = compile_source(U"var proto={const abs=func(n){return 0;};};var item=proto->{const "
                          U"f=func(){return abs(-2);};};");
    parent = create_process();
    child = create_process();
    ASSERT(code && parent && child && !run(parent, code));
    scope = parent->main_thread->context->data;
    object_t *dynamic = property(parent, property(parent, scope, U"item"), U"f");
    ASSERT(dynamic && !object_function_has_parent_independence(dynamic));
    process_execution_enter(parent);
    ASSERT(copy_process_arguments_with_code(parent,
                                            child,
                                            code,
                                            NULL,
                                            (object_array_t){&dynamic, 1},
                                            NULL,
                                            NULL,
                                            &arguments)
           == PROCESS_ARGUMENTS_UNSUPPORTED);
    ASSERT(!child->standalone_images && !arguments.root.serial);
    process_execution_leave(parent);
    destroy_process(parent);
    destroy_process(child);
    free_bytecode(code);
    return true;
}

bool test_managed_argument_payloads() {
    bytecode_t *code = compile_source(
        U"const bytes=ByteArray->{var "
        U"view=null;};bytes.append(65).append(13).append(10).append(66);"
        U"const raw=bytes.stream();const view=raw.encodedAs(\"ascii\");bytes.view=view;"
        U"const first=view.readLine();view.lineEnding(\"\\r\");"
        U"const closed=bytes.stream();closed.close();"
        U"const builder=StringBuilder->{var peer=null;};builder << \"start\";builder.peer=builder;"
        U"const arg=[bytes,raw,view,builder,closed,Exceptions];"
        U"const worker=func(a){var text=a[2].readLine();a[2].writeLine(\"C\");a[3] << \"!\";"
        U"var result=[text,a[0][4],a[0][5],str(a[3]),a[4].closed,a[5].INVALID_ARGUMENT,"
        U"a[1].tell()];a[2].close();return result;};");
    ASSERT(code);
    process_t *parent = create_process();
    ASSERT(parent && !run(parent, code));
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *arg = property(parent, scope, U"arg");
    object_t *entry = property(parent, scope, U"worker");
    ASSERT(arg && entry && text_is(property(parent, scope, U"first"), U"A"));
    cold_child_t *cold = NULL;
    ASSERT(!prepare_cold_child(parent, entry, code, NULL, "/copy/worker.goat", NULL, NULL, &cold));
    process_t *child = cold_child_process(cold);
    ASSERT(capture_cold_child_arguments(cold, parent, code, (object_array_t){&arg, 1}, NULL, NULL)
           == PROCESS_ARGUMENTS_OK);
    object_array_t values = get_array_elements(cold_child_arguments(cold).items[0]);
    object_array_t original = get_array_elements(arg);
    ASSERT(values.size == 6 && original.size == values.size);
    ASSERT(encoded_stream_transfer_source((stream_object_t *)values.items[2]) == values.items[1]);
    ASSERT(byte_array_stream_transfer_source((stream_object_t *)values.items[1])
           == values.items[0]);
    ASSERT(property(child, values.items[0], U"view") == values.items[2]);
    ASSERT(property(child, values.items[3], U"peer") == values.items[3]);
    ASSERT(encoded_stream_gate((stream_object_t *)values.items[2])
           != encoded_stream_gate((stream_object_t *)original.items[2]));
    ASSERT(get_string_builder_storage(values.items[3])
           != get_string_builder_storage(original.items[3]));
    ASSERT(values.items[5] == get_exceptions_object());
    process_execution_leave(parent);
    module_loading_options_t off = {.mode = NATIVE_OFF};
    child->gc_force_boundaries = true;
    ASSERT(!run_cold_child(cold, &off, NULL, 0));
    object_array_t result =
        get_array_elements(peek_object_from_stack(child->main_thread->data_stack, 0));
    ASSERT(result.size == 7 && text_is(result.items[0], U"B"));
    ASSERT(get_object_integer_value(result.items[1]).value == 67
           && get_object_integer_value(result.items[2]).value == 13);
    ASSERT(text_is(result.items[3], U"start!") && get_object_boolean_value(result.items[4])
           && result.items[5] == get_exception_invalid_argument()
           && get_object_integer_value(result.items[6]).value == 6);
    ASSERT(!stream_is_open((stream_object_t *)values.items[1])
           && stream_is_open((stream_object_t *)original.items[1]));
    ASSERT(get_byte_array_storage(original.items[0])->length == 4);
    string_value_t snapshot = string_builder_snapshot(original.items[3]);
    ASSERT(snapshot.length == 5 && !MEMCMP(snapshot.data, U"start", 5));
    FREE_STRING(snapshot);
    destroy_cold_child(cold);
    destroy_process(parent);
    free_bytecode(code);
    return true;
}

static bool rejection_state(process_t *child,
                            size_t objects,
                            size_t roots,
                            standalone_image_t *images,
                            module_snapshot_t *graphs,
                            module_files_t *files) {
    return child->objects.size == objects && child->gc_roots_size == roots
           && child->standalone_images == images && child->attached_module_graphs == graphs
           && child->module_files == files && !child->host_registration && !child->execution
           && !child->active_threads;
}

bool test_external_argument_rejection() {
    char *tmp = temporary_fs_directory(NULL);
    ASSERT(tmp);
    char *prefix = join_fs_path(tmp, "goat-transfer", NULL);
    FILE *file = NULL;
    char *path = create_fs_temporary(prefix, false, &file, NULL);
    ASSERT(path && file);
    uint8_t bytes[] = {11, 22, 33};
    ASSERT(FWRITE(bytes, 1, sizeof(bytes), file) == sizeof(bytes) && !FCLOSE(file));
    FREE(prefix);
    FREE(tmp);
    bytecode_t *code = compile_source(
        U"const file=open(Process.current().arguments[0]);const before=file.readByte();"
        U"const nativeView=file.encodedAs(\"ascii\");const standard=stdout;"
        U"const good=func(x){return x;};const secret=9;"
        U"const bad={const hidden=func(){return secret;};};"
        U"const proto={const resource=file;};const inherited=proto->{};"
        U"const shared=[1];const cycle=[shared,shared];cycle.push(cycle);cycle.push([good,[file]]);"
        U"const later=[good,shared,shared];later.push(later);later.push([bad]);"
        U"const inspect=func(f){return [f.tell(),f.closed,f.canRead,f.readByte()];};"
        U"const close=func(f){f.close();return f.closed;};");
    bytecode_t *other = compile_source(U"const entry=func(x){return x;};");
    process_t *parent = create_process(), *standalone = create_process();
    ASSERT(code && other && parent && standalone);
    process_execution_enter(parent);
    object_t *name = create_string_object(parent, decode_utf8(path));
    parent->current_process.arguments =
        create_read_only_array_object(parent, (object_array_t){&name, 1});
    DECREF(name);
    /* This fixture checks argument rejection, not final-output flushing. A
       detached idle lane can retire its launcher record during the global
       allocation baseline; refuse those unrelated launches deterministically. */
    exit_flush_platform_t no_lanes = {.launch = fail_process_launch};
    ASSERT(configure_resource_cleanup(parent, true, true)
           && configure_native_vm_exit_platform(parent, &no_lanes));
    process_execution_leave(parent);
    ASSERT(!run(parent, code));
    process_execution_enter(parent);
    object_t *scope = parent->main_thread->context->data;
    object_t *resource = property(parent, scope, U"file");
    object_t *good = property(parent, scope, U"good");
    object_t *cycle = property(parent, scope, U"cycle");
    object_t *deep = create_array_object(parent, (object_array_t){&resource, 1});
    for (size_t i = 0; i < 32; ++i) {
        object_t *next = create_array_object(parent, (object_array_t){&deep, 1});
        DECREF(deep);
        deep = next;
    }
    gc_root_handle_t deep_root = register_gc_root(parent, deep);
    DECREF(deep);
    ASSERT(deep_root.serial && resource && good && cycle
           && stream_is_open((stream_object_t *)resource));
    ASSERT(get_object_integer_value(property(parent, scope, U"before")).value == 11);
    cold_child_t *cold = NULL;
    ASSERT(!prepare_cold_child(parent, good, code, NULL, "/copy/worker.goat", NULL, NULL, &cold));
    process_t *function = cold_child_process(cold);
    process_t *targets[] = {function, standalone};
    object_t *forbidden[] = {resource,
                             deep,
                             property(parent, scope, U"inherited"),
                             cycle,
                             property(parent, scope, U"nativeView"),
                             property(parent, scope, U"standard"),
                             &parent->current_process.base,
                             property(parent, scope, U"later")};
    for (size_t target = 0; target < 2; ++target) {
        process_t *child = targets[target];
        collect_garbage(child);
        size_t objects = child->objects.size, roots = child->gc_roots_size;
        standalone_image_t *images = child->standalone_images;
        module_snapshot_t *graphs = child->attached_module_graphs;
        module_files_t *files = child->module_files;
        process_arguments_t args = {0};
        size_t parent_objects = parent->objects.size, parent_roots = parent->gc_roots_size;
        /* Warm reusable root slots and object pools, then ensure the repeated
           failures do not grow tracked memory. Unit teardown additionally checks
           total allocation balance, including every retained image lease. */
        size_t retained = 0;
        for (size_t repeat = 0; repeat < 4; ++repeat) {
            for (size_t j = 0; j < sizeof(forbidden) / sizeof(*forbidden); ++j) {
                ASSERT(forbidden[j]);
                process_arguments_status_t status =
                    target ? copy_process_arguments_with_code(parent,
                                                              child,
                                                              code,
                                                              other,
                                                              (object_array_t){forbidden + j, 1},
                                                              NULL,
                                                              NULL,
                                                              &args)
                           : capture_cold_child_arguments(cold,
                                                          parent,
                                                          code,
                                                          (object_array_t){forbidden + j, 1},
                                                          NULL,
                                                          NULL);
                ASSERT(status == PROCESS_ARGUMENTS_UNSUPPORTED);
                ASSERT(!args.root.serial && (target || !cold_child_arguments(cold).size));
                ASSERT(rejection_state(child, objects, roots, images, graphs, files));
                ASSERT(stream_is_open((stream_object_t *)resource));
                ASSERT(parent->objects.size == parent_objects
                       && parent->gc_roots_size == parent_roots);
                object_array_t original = get_array_elements(cycle);
                ASSERT(original.size == 4 && original.items[0] == original.items[1]
                       && original.items[2] == cycle);
            }
            if (repeat < 2)
                retained = get_allocated_memory_size();
            else
                ASSERT(get_allocated_memory_size() == retained);
        }
        /* A previously rejected graph must not poison the next valid capture. */
        object_t *valid = property(parent, scope, U"shared");
        ASSERT(target ? copy_process_arguments_with_code(parent,
                                                         child,
                                                         code,
                                                         other,
                                                         (object_array_t){&valid, 1},
                                                         NULL,
                                                         NULL,
                                                         &args)
                            == PROCESS_ARGUMENTS_OK
                      : capture_cold_child_arguments(cold,
                                                     parent,
                                                     code,
                                                     (object_array_t){&valid, 1},
                                                     NULL,
                                                     NULL)
                            == PROCESS_ARGUMENTS_OK);
        if (target) {
            ASSERT(prepare_process_launch(child, child->module, 0, "/copy/file.goat"));
            process_execution_leave(parent);
            process_execution_enter(child);
            ASSERT(configure_native_vm_exit_platform(child, &no_lanes));
            process_execution_leave(child);
            ASSERT(!run(child, other));
            object_t *entry = property(child, child->main_thread->context->data, U"entry");
            object_t *value = process_argument_values(&args).items[0];
            ASSERT(!run_vm_function_entry(child, other, entry, &value, 1, false));
            ASSERT(peek_object_from_stack(child->main_thread->data_stack, 0) == value);
            release_process_arguments(&args);
            process_execution_enter(parent);
        }
    }
    /* The real OS handle is still readable at exactly the original cursor. */
    ASSERT(unregister_gc_root(parent, deep_root));
    process_execution_leave(parent);
    object_t *inspect = property(parent, scope, U"inspect");
    ASSERT(!run_vm_function_entry(parent, code, inspect, &resource, 1, false));
    object_t *result = pop_object_from_stack(parent->main_thread->data_stack);
    object_array_t state = get_array_elements(result);
    ASSERT(state.size == 4 && get_object_integer_value(state.items[0]).value == 1
           && !get_object_boolean_value(state.items[1]) && get_object_boolean_value(state.items[2])
           && get_object_integer_value(state.items[3]).value == 22);
    DECREF(result);
    object_t *close = property(parent, scope, U"close");
    ASSERT(!run_vm_function_entry(parent, code, close, &resource, 1, false));
    result = pop_object_from_stack(parent->main_thread->data_stack);
    ASSERT(get_object_boolean_value(result));
    DECREF(result);
    /* Closed native owners still cannot be captured; membership is not a
       predicate on whether a particular handle happens to be open right now. */
    process_t *closed_child = create_process();
    process_arguments_t denied = {0};
    process_execution_enter(parent);
    ASSERT(copy_process_arguments(parent,
                                  closed_child,
                                  (object_array_t){&resource, 1},
                                  NULL,
                                  NULL,
                                  &denied)
               == PROCESS_ARGUMENTS_UNSUPPORTED
           && !denied.root.serial);
    process_execution_leave(parent);
    destroy_process(closed_child);
    destroy_process(parent);
    ASSERT(remove_fs_entry(path, NULL));
    FREE(path);
    module_loading_options_t off = {.mode = NATIVE_OFF};
    ASSERT(!run_cold_child(cold, &off, NULL, 0));
    ASSERT(get_object_integer_value(
               get_array_elements(peek_object_from_stack(function->main_thread->data_stack, 0))
                   .items[0])
               .value
           == 1);
    destroy_cold_child(cold);
    destroy_process(standalone);
    free_bytecode(other);
    free_bytecode(code);
    return true;
}

typedef struct {
    process_t *process;
    module_snapshot_t *graphs[2];
    object_t *functions[2];
    gc_root_handle_t roots[2];
} attached_graph_task_t;

static bool prepare_attached_task(attached_graph_task_t *task,
                                  module_snapshot_t *first,
                                  module_snapshot_t *second,
                                  size_t node,
                                  uint32_t function_id) {
    task->process = create_process();
    ASSERT(task->process
           && prepare_process_launch(task->process,
                                     task->process->module,
                                     0,
                                     "/independent/entry.goat"));
    const module_graph_t *graphs[] = {module_snapshot_graph(first), module_snapshot_graph(second)};
    module_snapshot_t *origins[] = {first, second};
    ASSERT(module_snapshot_extension_delivery(first) != module_snapshot_extension_delivery(second));

    for (size_t i = 0; i < 2; ++i) {
        ASSERT(!attach_module_snapshot_cold(task->process, origins[i], task->graphs + i));
        ASSERT(module_snapshot_extension_delivery(task->graphs[i])
               == module_snapshot_extension_delivery(origins[i]));
        ASSERT(find_attached_module_graph(task->process, graphs[i]) == task->graphs[i]);
        module_snapshot_t *duplicate = NULL;
        ASSERT(attach_module_graph_cold(task->process, graphs[i], &duplicate)
                   == MODULE_GRAPH_ARGUMENT
               && !duplicate);
        ASSERT(!module_snapshot_native_state(task->graphs[i]));
        module_files_t *files = module_snapshot_files(task->graphs[i], node);
        bytecode_t *code = module_files_bytecode(files);
        const bytecode_function_t *body = NULL;
        for (size_t j = 0; j < code->function_count; ++j)
            if (code->functions[j].id == function_id)
                body = code->functions + j;
        ASSERT(body && body->parameter_count == 1
               && (code->instructions[body->instruction].flags & FUNC_FLAG_PARENT_INDEPENDENT));
        object_t **names = ALLOC(sizeof(*names));
        names[0] = create_string_object(task->process, STATIC_STRING(U"x"));
        object_t *closure = module_file_scope(module_files_get(files, body->file));
        task->functions[i] =
            create_function_object(task->process, names, 1, body->body, closure, NULL, false);
        ASSERT(task->functions[i]);
        DECREF(names[0]);
        set_function_code_identity(task->functions[i],
                                   bytecode_image_identity(code),
                                   body->id,
                                   true);
        task->roots[i] = register_gc_root(task->process, task->functions[i]);
        ASSERT(task->roots[i].serial);
        DECREF(task->functions[i]);
    }
    ASSERT(get_object_module(task->functions[0]) != get_object_module(task->functions[1]));
    ASSERT(task->process->launch_module == task->process->module
           && text_is(task->process->launch_directory, U"/independent"));
    /* Simulate the recoverable constructor failure boundary: staged module-file
       roots must disappear without disturbing existing attached graph identities. */
    module_files_t *before = task->process->module_files, *staged = NULL;
    const validated_module_t *source = module_snapshot_module(first, node);
    ASSERT(create_module_files_from_snapshot(
        task->process,
        goat_module_container_metadata(validated_module_container(source)),
        validated_module_bytecode(source),
        &staged));
    ASSERT(staged && task->process->module_files != before);
    rollback_module_files_prefix(task->process, before);
    ASSERT(task->process->module_files == before
           && find_module_files(task->process, get_object_module(task->functions[0]))
                  == module_snapshot_files(task->graphs[0], node));
    return true;
}

static bool run_attached_task(attached_graph_task_t *task,
                              bytecode_t *entry_code,
                              size_t node,
                              uint32_t function_id,
                              native_execution_mode_t mode) {
    process_t *process = task->process;
    module_loading_options_t options = {.mode = mode};
    for (size_t i = 0; i < 2; ++i) {
        module_loading_result_t loading =
            prepare_module_snapshot_native_for_entry(task->graphs[i], &options, node, function_id);
        ASSERT(loading.status == MODULE_LOADING_OK);
        clear_module_loading_result(&loading);
    }
    process_execution_enter(process);
    ASSERT(configure_native_vm_exit(process));
    process_execution_leave(process);
    process->gc_force_boundaries = true;
    process->resource_cleanup_enabled = true;
    ASSERT(!run(process, entry_code));
    module_snapshot_t *refused = NULL;
    ASSERT(attach_module_graph_cold(process, module_snapshot_graph(task->graphs[0]), &refused)
               == MODULE_GRAPH_ARGUMENT
           && !refused);
    object_t *entry = property(process, process->main_thread->context->data, U"invoke");
    ASSERT(entry
           && !run_vm_function_entry(process,
                                     entry_code,
                                     entry,
                                     task->functions,
                                     2,
                                     mode == NATIVE_OFF));
    object_t *returned = pop_object_from_stack(process->main_thread->data_stack);
    object_array_t values = get_array_elements(returned);
    ASSERT(values.size == 2 && get_object_integer_value(values.items[0]).value == 42
           && get_object_integer_value(values.items[1]).value == 41);
    DECREF(returned);
    ASSERT(process->main_thread->native_attempts == (mode == NATIVE_OFF ? 0 : 2));
    for (size_t i = 0; i < 2; ++i) {
        module_loading_statistics_t stats;
        ASSERT(module_snapshot_native_statistics(task->graphs[i], node, &stats));
        ASSERT(stats.loaded == (mode != NATIVE_OFF));
        ASSERT(stats.loader_attempts == (mode == NATIVE_OFF ? 0 : 1));
    }
    ASSERT(process->launch_module == process->module
           && text_is(process->launch_directory, U"/independent"));
    if (mode == NATIVE_OFF) {
        object_t *fail = property(process, process->main_thread->context->data, U"fail");
        ASSERT(fail
               && run_vm_function_entry(process, entry_code, fail, task->functions + 1, 1, true)
                      == 1);
        ASSERT(process->main_thread->exception.value == get_exception_invalid_operation());
        const exception_trace_t *trace = process->main_thread->exception.trace;
        ASSERT(trace && exception_trace_size(trace) >= 2
               && exception_trace_frame(trace, 0)->module == get_object_module(task->functions[1]));
        string_value_t formatted = format_exception_trace(process, trace);
        char *diagnostic = encode_utf8(formatted.data);
        ASSERT(diagnostic && strstr(diagnostic, "colddep@1") && strstr(diagnostic, "worker"));
        FREE(diagnostic);
        FREE_STRING(formatted);
    }
    for (size_t i = 0; i < 2; ++i)
        ASSERT(unregister_gc_root(process, task->roots[i]));
    destroy_process(process);
    task->process = NULL;
    return true;
}

static bool cancel_first_function_node(void *unused) {
    (void)unused;
    return false;
}

/** CLI-generated real dependency native artifact; the root deliberately has no
 * native variant, so required must select the actual worker's module. */
bool test_cold_module_first_call(const char *root_path, const char *repository) {
    module_search_t *search = NULL;
    ASSERT(!prepare_module_search(root_path, repository, NULL, &search, NULL));
    module_snapshot_t *parent_snapshot = NULL;
    ASSERT(!load_module_snapshot(root_path, search, NULL, &parent_snapshot, NULL));
    process_t *parent = module_snapshot_process(parent_snapshot);
    module_file_t *root = module_files_main(module_snapshot_files(parent_snapshot, 0));
    ASSERT(!run_module_file(parent, root));
    object_t *entry = property(parent, module_file_scope(root), U"worker");
    ASSERT(entry && object_function_has_parent_independence(entry));
    size_t node = SIZE_MAX;
    for (size_t i = 0; i < module_snapshot_count(parent_snapshot); ++i)
        if (module_files_identity(module_snapshot_files(parent_snapshot, i))
            == get_object_module(entry))
            node = i;
    ASSERT(node != SIZE_MAX && node != 0);
    char *dependency = join_fs_path(repository, "colddep/1.gbin", NULL);
    ASSERT(dependency);
    cold_child_t *children[2];
    process_execution_enter(parent);
    ASSERT(!prepare_cold_child(parent,
                               entry,
                               NULL,
                               parent_snapshot,
                               module_search_root(search),
                               NULL,
                               NULL,
                               children));
    ASSERT(!prepare_cold_child(parent,
                               entry,
                               NULL,
                               parent_snapshot,
                               module_search_root(search),
                               NULL,
                               NULL,
                               children + 1));
    cold_child_t *missing = NULL;
    object_t *local = property(parent, module_file_scope(root), U"local");
    ASSERT(local
           && !prepare_cold_child(parent,
                                  local,
                                  NULL,
                                  parent_snapshot,
                                  module_search_root(search),
                                  NULL,
                                  NULL,
                                  &missing));
    /* The object metadata from the actual loaded dependency must use the
       corresponding module identity in the independently cloned child graph. */
    module_files_t *parent_files = module_snapshot_files(parent_snapshot, node);
    module_files_t *child_files = module_snapshot_files(cold_child_snapshot(children[0]), node);
    module_t *declaring = module_files_identity(parent_files),
             *mapped = module_files_identity(child_files);
    ASSERT(declaring != mapped);
    object_t *root_proto = get_root_object();
    object_t *owned =
        create_user_defined_object_in_file(parent, (object_array_t){&root_proto, 1}, declaring, 0);
    object_t *metadata_key = create_string_object(parent, STATIC_STRING(U"declared"));
    field_cell_t *old = create_object_field_in_file(owned,
                                                    metadata_key,
                                                    get_static_integer_object(7),
                                                    true,
                                                    ACCESS_PUBLIC,
                                                    declaring,
                                                    0,
                                                    get_object_access_domain(owned),
                                                    true);
    ASSERT(old);
    bytecode_t *parent_image = module_files_bytecode(parent_files),
               *child_image = module_files_bytecode(child_files);
    if (!parent_image->declaration_unit)
        parent_image->declaration_unit = create_module_identity();
    old->binding_unit = retain_module_identity(parent_image->declaration_unit);
    old->declaration_id = 999;
    process_arguments_t transferred = {0};
    process_t *child_process = cold_child_process(children[0]);
    ASSERT(copy_process_arguments(parent,
                                  child_process,
                                  (object_array_t){&owned, 1},
                                  NULL,
                                  NULL,
                                  &transferred)
           == PROCESS_ARGUMENTS_OK);
    object_t *copy = process_argument_values(&transferred).items[0];
    object_t *child_key = create_string_object(child_process, STATIC_STRING(U"declared"));
    field_cell_t *new_cell = get_own_field_cell(copy, child_key);
    ASSERT(get_object_module(copy) == mapped && new_cell && new_cell->module == mapped
           && new_cell->domain != old->domain
           && new_cell->binding_unit == child_image->declaration_unit
           && new_cell->binding_unit != old->binding_unit && new_cell->declaration_id == 999);
    DECREF(child_key);
    release_process_arguments(&transferred);
    DECREF(metadata_key);
    DECREF(owned);
    object_t *captured = create_integer_object(parent, 41);
    for (size_t i = 0; i < 2; ++i)
        ASSERT(capture_cold_child_arguments(children[i],
                                            parent,
                                            NULL,
                                            (object_array_t){&captured, 1},
                                            NULL,
                                            NULL)
               == PROCESS_ARGUMENTS_OK);
    DECREF(captured);
    module_snapshot_t *second_snapshot = NULL;
    ASSERT(!load_module_snapshot(root_path, search, NULL, &second_snapshot, NULL));
    const bytecode_function_t *worker_body =
        resolve_parent_independent_function(entry, module_files_bytecode(parent_files));
    ASSERT(worker_body);
    uint32_t function_id = worker_body->id;
    attached_graph_task_t attached[4] = {{0}};
    for (size_t i = 0; i < 4; ++i)
        ASSERT(prepare_attached_task(attached + i,
                                     parent_snapshot,
                                     second_snapshot,
                                     node,
                                     function_id));
    destroy_process(attached[3].process); /* Cancel before launch. */
    free_module_snapshot(second_snapshot);
    bytecode_t *file_entry =
        compile_source(U"var invoke=func(f,g){return [f(41),g(40)];};var fail=func(f){f(null);};");
    ASSERT(file_entry);
    process_t *automatic = create_process();
    ASSERT(automatic
           && prepare_process_launch(automatic, automatic->module, 0, "/automatic/entry.goat"));
    object_t *source_functions[] = {entry, entry};
    process_arguments_t automatic_arguments = {0};
    size_t automatic_roots = automatic->gc_roots_size;
    ASSERT(copy_process_arguments_with_code(parent,
                                            automatic,
                                            NULL,
                                            file_entry,
                                            (object_array_t){source_functions, 2},
                                            cancel_first_function_node,
                                            NULL,
                                            &automatic_arguments)
           == PROCESS_ARGUMENTS_CANCELLED);
    ASSERT(!automatic->attached_module_graphs && !automatic->module_files
           && automatic->gc_roots_size == automatic_roots);
    ASSERT(copy_process_arguments_with_code(parent,
                                            automatic,
                                            NULL,
                                            file_entry,
                                            (object_array_t){source_functions, 2},
                                            NULL,
                                            NULL,
                                            &automatic_arguments)
           == PROCESS_ARGUMENTS_OK);
    object_array_t automatic_values = process_argument_values(&automatic_arguments);
    ASSERT(automatic_values.size == 2 && automatic_values.items[0] == automatic_values.items[1]);
    ASSERT(automatic->attached_module_graphs
           && !module_snapshot_native_state(automatic->attached_module_graphs));
    ASSERT(module_snapshot_extension_delivery(automatic->attached_module_graphs)
           == module_snapshot_extension_delivery(parent_snapshot));
    process_execution_leave(parent);
    ASSERT(remove_fs_entry(root_path, NULL) && remove_fs_entry(dependency, NULL));
    FREE(dependency);
    free_module_snapshot(parent_snapshot);
    free_module_search(search);
    native_execution_mode_t modes[] = {NATIVE_OFF, NATIVE_AUTO, NATIVE_REQUIRED};
    for (size_t i = 0; i < 3; ++i)
        ASSERT(run_attached_task(attached + i, file_entry, node, function_id, modes[i]));
    module_loading_options_t automatic_options = {.mode = NATIVE_REQUIRED};
    module_loading_result_t automatic_loading =
        prepare_attached_graph_native(automatic, &automatic_options);
    ASSERT(automatic_loading.status == MODULE_LOADING_OK);
    clear_module_loading_result(&automatic_loading);
    process_execution_enter(automatic);
    ASSERT(configure_native_vm_exit(automatic));
    process_execution_leave(automatic);
    automatic->gc_force_boundaries = true;
    ASSERT(!run(automatic, file_entry));
    object_t *invoke = property(automatic, automatic->main_thread->context->data, U"invoke");
    ASSERT(
        invoke
        && !run_vm_function_entry(automatic, file_entry, invoke, automatic_values.items, 2, false));
    object_array_t automatic_result =
        get_array_elements(peek_object_from_stack(automatic->main_thread->data_stack, 0));
    ASSERT(automatic_result.size == 2
           && get_object_integer_value(automatic_result.items[0]).value == 42
           && get_object_integer_value(automatic_result.items[1]).value == 41
           && automatic->main_thread->native_attempts == 2);
    release_process_arguments(&automatic_arguments);
    destroy_process(automatic);
    free_bytecode(file_entry);
    module_loading_options_t required = {.mode = NATIVE_REQUIRED};
    object_t *value = create_integer_object(cold_child_process(missing), 41);
    ASSERT(run_cold_child(missing, &required, &value, 1) == 1);
    ASSERT(!cold_child_process(missing)->main_thread->finished);
    DECREF(value);
    destroy_cold_child(missing);
    for (size_t i = 0; i < 2; ++i) {
        cold_child_t *child = children[i];
        process_t *process = cold_child_process(child);
        process->gc_force_boundaries = true;
        process->resource_cleanup_enabled = true;
        module_loading_options_t options = {.mode = i ? NATIVE_REQUIRED : NATIVE_OFF};
        int status = run_cold_child(child, &options, NULL, 0);
        if (status) {
            fprintf(stderr,
                    "cold module mode=%zu status=%d native_failed=%d attempts=%zu diagnostic=%s\n",
                    i,
                    status,
                    process->native_failed,
                    process->main_thread->native_attempts,
                    process->main_thread->native_diagnostic
                        ? process->main_thread->native_diagnostic
                        : "none");
            if (process->main_thread->exception.value) {
                string_value_t error =
                    convert_object_to_string(process->main_thread->exception.value);
                char *message = encode_utf8(error.data);
                fprintf(stderr, "cold module exception: %s\n", message);
                FREE(message);
                FREE_STRING(error);
            }
        }
        ASSERT(!status);
        object_t *result = peek_object_from_stack(process->main_thread->data_stack, 0);
        ASSERT(result && get_object_integer_value(result).value == 42);
        ASSERT(process->main_thread->native_attempts == i);
        module_loading_statistics_t stats;
        ASSERT(module_snapshot_native_statistics(cold_child_snapshot(child), node, &stats));
        ASSERT(stats.loaded == (i != 0));
        /* No initializer was needed to reconstruct or invoke this proven body. */
        for (size_t j = 0; j < module_snapshot_count(cold_child_snapshot(child)); ++j)
            ASSERT(module_file_state(
                       module_files_main(module_snapshot_files(cold_child_snapshot(child), j)))
                   == MODULE_FILE_UNINITIALIZED);
        destroy_cold_child(child);
    }
    return true;
}
