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
#include "lib/process/process_registry.h"
#include "model/context.h"
#include "model/function_code.h"
#include "model/module_files.h"
#include "model/process.h"
#include "model/process_entry.h"
#include "model/thread.h"
#include "model/transfer.h"
#include "test_macro.h"
#include "vm/cold_child.h"
#include "vm/gc.h"
#include "vm/vm.h"

#include <stdio.h>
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
    ASSERT(parent && registry);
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
    module_file_t *file_scope = module_files_main(module_snapshot_files(snapshot, 0));
    ASSERT(!run_module_file(parent, file_scope));
    object_t *entry = property(parent, module_file_scope(file_scope), U"worker");
    ASSERT(entry && object_function_has_parent_independence(entry));
    size_t native_destructions = 0;
    ASSERT(
        set_module_snapshot_native_state(snapshot, &native_destructions, count_native_destruction));
    process_execution_enter(parent);
    ASSERT(rollback_cases(parent, entry, NULL, snapshot, canonical));
    ASSERT(!native_destructions);
    ASSERT(remove_fs_entry(path, NULL)); /* All later preparation is memory-only. */
    cold_child_t *children[2];
    ASSERT(!prepare_cold_child(parent, entry, NULL, snapshot, canonical, NULL, NULL, children));
    ASSERT(!prepare_cold_child(parent, entry, NULL, snapshot, canonical, NULL, NULL, children + 1));
    ASSERT(module_snapshot_graph(cold_child_snapshot(children[0]))
           == module_snapshot_graph(snapshot));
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
