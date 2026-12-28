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
#include "model/extension_runtime.h"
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
#include <stdlib.h>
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
    goat_extension_delivery *delivery = module_snapshot_extension_delivery(snapshot);
    goat_extension_image_statistics readiness;
    ASSERT(delivery && goat_extension_delivery_graph(delivery) == module_snapshot_graph(snapshot));
    size_t node = SIZE_MAX;
    ASSERT(find_process_extension_delivery(process, get_object_module(bound), &node) == delivery
           && node == 0);
    ASSERT(find_process_extension_delivery(process,
                                           get_object_module(property(process, scope, U"alias")),
                                           &node)
               == delivery
           && node == 0);
    ASSERT(!find_process_extension_delivery(process, process->module, &node) && node == SIZE_MAX);

    ASSERT(goat_extension_delivery_query(delivery,
                                         0,
                                         binding->container,
                                         binding->group,
                                         &readiness,
                                         NULL)
           && readiness.phase == GOAT_IMAGE_COLD && !readiness.open_attempts);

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
    ASSERT(module_snapshot_extension_delivery(cold_child_snapshot(cold)) == delivery);
    ASSERT(find_process_extension_delivery(cold_child_process(cold),
                                           get_object_module(cold_child_entry(cold)),
                                           &node)
               == delivery
           && node == 0);
    ASSERT(
        !find_process_extension_delivery(cold_child_process(cold), get_object_module(bound), &node)
        && node == SIZE_MAX);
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

/** A host fake can never be installed by Goat code. It observes the exact
 * module/file/key/profile and actual argument order while forcing collection
 * of the transient call roots. It does not call any extension or OS loader.
 */
typedef struct {
    module_files_t *expected;
    size_t calls;
} fake_receiver_t;

static operation_result_t fake_receiver(const extension_function_binding_t *binding,
                                        const goat_extension_selection *selection,
                                        object_t *const *args,
                                        uint16_t count,
                                        thread_t *thread,
                                        void *opaque) {
    fake_receiver_t *fake = opaque;
    if (binding->files != fake->expected || binding->module != module_files_identity(fake->expected)
        || strcmp(binding->key, "ok") || strcmp(binding->group, "ok")
        || strcmp(binding->symbol, "entry") || count != 2
        || strcmp(selection->profile, "linux-x86_64-gnu"))
        return operation_exception(get_exception_invalid_argument());
    ++fake->calls;
    collect_garbage(thread->process);
    int_value_t first = get_object_integer_value(args[0]);
    int_value_t second = get_object_integer_value(args[1]);
    if (!first.has_value || !second.has_value || first.value != 2000 || second.value != 2200)
        return operation_exception(get_exception_invalid_argument());
    return operation_success(create_integer_object(thread->process, first.value + second.value));
}

/** Add explicit requirements only to selected synthetic test targets. Variant
 * target facts are outside mainHash; do not pretend the real packer knows
 * these minima. Revalidate metadata through the ordinary strict reader.
 */
static yyjson_doc *known_fixture_requirements(const yyjson_doc *metadata) {
    yyjson_mut_doc *copy = yyjson_doc_mut_copy(metadata, NULL);
    if (!copy)
        return NULL;
    yyjson_mut_val *groups = yyjson_mut_obj_get(yyjson_mut_doc_get_root(copy), "extensions");
    yyjson_mut_val *name, *group;
    size_t i, n;
    yyjson_mut_obj_foreach(groups, i, n, name, group) {
        if (yyjson_mut_equals_str(name, "unknown"))
            continue;
        yyjson_mut_val *variants = yyjson_mut_obj_get(group, "variants"), *key, *variant;
        size_t j, m;
        yyjson_mut_obj_foreach(variants, j, m, key, variant) {
            yyjson_mut_val *target = yyjson_mut_obj_get(variant, "target");
            if (!yyjson_mut_obj_get(target, "minimumOs")) {
                yyjson_mut_val *os = yyjson_mut_obj_add_arr(copy, target, "minimumOs");
                yyjson_mut_arr_add_uint(copy, os, 4);
                yyjson_mut_arr_add_uint(copy, os, 4);
            }
            yyjson_mut_val *runtime = yyjson_mut_obj_get(target, "runtime");
            yyjson_mut_val *version = yyjson_mut_obj_add_arr(copy, runtime, "minimumVersion");
            if (yyjson_mut_equals_str(yyjson_mut_obj_get(target, "os"), "windows"))
                yyjson_mut_arr_add_uint(copy, version, 0);
            else {
                yyjson_mut_arr_add_uint(copy, version, 2);
                yyjson_mut_arr_add_uint(copy, version, 17);
            }
        }
    }
    size_t length = 0;
    char *text = yyjson_mut_write(copy, 0, &length);
    yyjson_doc *result = NULL;
    if (text)
        goat_module_json_read(text, length, GOAT_MODULE_METADATA, &result);
    free(text);
    yyjson_mut_doc_free(copy);
    return result;
}

static bool check_call_error(process_t *process, object_t *function, const gchar_t *expected) {
    thread_t *thread = process->main_thread;
    ASSERT(!call_object(function, 0, NULL, thread) && thread->exception.value);
    string_value_t reason = convert_object_to_string(thread->exception.value);
    ASSERT(!STRCMP(reason.data, expected));
    FREE_STRING(reason);
    clear_exception(&thread->exception);
    return true;
}

static bool check_fake_call(process_t *process, object_t *function, object_t *receiver) {
    thread_t *thread = process->main_thread;
    push_object_onto_stack(thread->data_stack, create_integer_object(process, 2000));
    push_object_onto_stack(thread->data_stack, create_integer_object(process, 2200));
    bool ok = receiver ? call_function_with_operator_receiver(function, 2, receiver, thread)
                       : call_object(function, 2, NULL, thread);
    ASSERT(ok && !thread->exception.value);
    object_t *result = pop_object_from_stack(thread->data_stack);
    ASSERT(get_object_integer_value(result).value == 4200);
    DECREF(result);
    return true;
}

bool test_extension_availability(void) {
    char *tmp = temporary_fs_directory(NULL);
    ASSERT(tmp);
    char *prefix = join_fs_path(tmp, "goat-fake-extension", NULL);
    char *dir = create_fs_temporary(prefix, true, NULL, NULL);
    FREE(prefix);
    FREE(tmp);
    ASSERT(dir);
    char *source = join_fs_path(dir, "main.goat", NULL);
    char *descriptor = join_fs_path(dir, "module.gmod", NULL);
    char *so = join_fs_path(dir, "stub.so", NULL);
    char *dll = join_fs_path(dir, "stub.dll", NULL);
    ASSERT(source && descriptor && so && dll);
    ASSERT(write_text(so, "never native code") && write_text(dll, "never native code"));
    ASSERT(
        write_text(source,
                   "external ok=native(\"ok\");external newer=native(\"newer\");"
                   "external ambiguous=native(\"ambiguous\");external foreign=native(\"foreign\");"
                   "external unknown=native(\"unknown\");"
                   "external holder={};holder[\"()\"]=ok;"
                   "external var observed=0;"
                   "if(callable(holder)){observed=holder(2000,2200)+ok(2000,2200);}"));
    // The repeated declaration shape is intentional: only variant facts differ.
    const char *descriptor_text = "{\n"
                                  "  \"formatVersion\": 2,\n"
                                  "  \"name\": \"availability\",\n"
                                  "  \"version\": \"1\",\n"
                                  "  \"main\": \"main.goat\",\n"
                                  "  \"extensions\": {\n"
                                  "    \"ok\": {\n"
                                  "      \"abi\": \"goat.extension.v1\",\n"
                                  "      \"functions\": {\n"
                                  "        \"ok\": \"entry\"\n"
                                  "      },\n"
                                  "      \"variants\": {\n"
                                  "        \"linux-x86_64-gnu\": {\n"
                                  "          \"library\": \"stub.so\",\n"
                                  "          \"bundledLibraries\": [],\n"
                                  "          \"minApiRevision\": 1\n"
                                  "        }\n"
                                  "      }\n"
                                  "    },\n"
                                  "    \"newer\": {\n"
                                  "      \"abi\": \"goat.extension.v1\",\n"
                                  "      \"functions\": {\n"
                                  "        \"newer\": \"entry\"\n"
                                  "      },\n"
                                  "      \"variants\": {\n"
                                  "        \"linux-x86_64-gnu\": {\n"
                                  "          \"library\": \"stub.so\",\n"
                                  "          \"bundledLibraries\": [],\n"
                                  "          \"minApiRevision\": 2\n"
                                  "        }\n"
                                  "      }\n"
                                  "    },\n"
                                  "    \"ambiguous\": {\n"
                                  "      \"abi\": \"goat.extension.v1\",\n"
                                  "      \"functions\": {\n"
                                  "        \"ambiguous\": \"entry\"\n"
                                  "      },\n"
                                  "      \"variants\": {\n"
                                  "        \"linux-x86_64-gnu\": {\n"
                                  "          \"library\": \"stub.so\",\n"
                                  "          \"bundledLibraries\": [],\n"
                                  "          \"minApiRevision\": 1\n"
                                  "        },\n"
                                  "        \"linux-x86_64-gnu+avx2\": {\n"
                                  "          \"library\": \"stub.so\",\n"
                                  "          \"bundledLibraries\": [],\n"
                                  "          \"minApiRevision\": 1\n"
                                  "        }\n"
                                  "      }\n"
                                  "    },\n"
                                  "    \"foreign\": {\n"
                                  "      \"abi\": \"goat.extension.v1\",\n"
                                  "      \"functions\": {\n"
                                  "        \"foreign\": \"entry\"\n"
                                  "      },\n"
                                  "      \"variants\": {\n"
                                  "        \"windows-x86_64-mingw64\": {\n"
                                  "          \"library\": \"stub.dll\",\n"
                                  "          \"bundledLibraries\": [],\n"
                                  "          \"minApiRevision\": 1\n"
                                  "        }\n"
                                  "      }\n"
                                  "    },\n"
                                  "    \"unknown\": {\n"
                                  "      \"abi\": \"goat.extension.v1\",\n"
                                  "      \"functions\": {\n"
                                  "        \"unknown\": \"entry\"\n"
                                  "      },\n"
                                  "      \"variants\": {\n"
                                  "        \"linux-x86_64-gnu\": {\n"
                                  "          \"library\": \"stub.so\",\n"
                                  "          \"bundledLibraries\": [],\n"
                                  "          \"minApiRevision\": 1\n"
                                  "        }\n"
                                  "      }\n"
                                  "    }\n"
                                  "  }\n"
                                  "}\n";
    ASSERT(write_text(descriptor, descriptor_text));
    module_sources_t *sources = NULL;
    ASSERT(!module_sources_read(descriptor, true, NULL, &sources, NULL));
    module_build_t *build = NULL;
    module_build_options_t options = {.override_mode = true, .mode = NATIVE_OFF};
    ASSERT(build_module(sources, NULL, NULL, &options, &build, NULL));
    module_writer_native_t native = {0};
    module_writer_input_t input = module_build_writer_input(build, &native);
    yyjson_doc *metadata = known_fixture_requirements(input.metadata);
    ASSERT(metadata);
    input.metadata = metadata;
    void *archive = NULL;
    size_t bytes = 0;
    ASSERT(!module_write_memory(&input, NULL, &archive, &bytes, NULL));
    yyjson_doc_free(metadata);
    free_module_build(build);
    free_module_sources(sources);
    module_search_t *search = NULL;
    ASSERT(!prepare_module_search(descriptor, NULL, NULL, &search, NULL));
    goat_native_environment host = {.os = GOAT_OS_LINUX,
                                    .architecture = GOAT_ARCH_X86_64,
                                    .bits = 64,
                                    .little_endian = true,
                                    .os_version = {{6, 1}, true},
                                    .runtime = GOAT_RUNTIME_GLIBC,
                                    .runtime_version = {{2, 38}, true},
                                    .cpu_features = GOAT_CPU_SSE2 | GOAT_CPU_SSE3 | GOAT_CPU_SSSE3
                                                    | GOAT_CPU_SSE4_1 | GOAT_CPU_SSE4_2
                                                    | GOAT_CPU_AVX | GOAT_CPU_AVX2 | GOAT_CPU_FMA
                                                    | GOAT_CPU_BMI1 | GOAT_CPU_BMI2};
    for (size_t mode = 0; mode < 4; ++mode) {
        module_snapshot_t *snapshot = NULL;
        ASSERT(!load_module_snapshot_memory(archive,
                                            bytes,
                                            descriptor,
                                            search,
                                            NULL,
                                            &snapshot,
                                            NULL));
        process_t *process = module_snapshot_process(snapshot);
        module_files_t *files = module_snapshot_files(snapshot, 0);
        module_file_t *main = module_files_main(files);
        fake_receiver_t fake = {.expected = files};
        goat_extension_abi_support support = {1, mode == 3 ? 2 : 1};
        goat_native_environment facts = host;
        if (mode == 1)
            restrict_process_extensions(process);
        ASSERT(configure_process_extension_runtime(process,
                                                   &facts,
                                                   &support,
                                                   1,
                                                   mode == 2 ? NULL : fake_receiver,
                                                   &fake));
        // Both records were copied, never borrowed or read on subsequent calls.
        support.api_revision = 0;
        facts.architecture = GOAT_ARCH_UNKNOWN;
        ASSERT(!configure_process_extension_runtime(process,
                                                    &facts,
                                                    &support,
                                                    1,
                                                    fake_receiver,
                                                    &fake));
        ASSERT(!fake.calls);
        ASSERT(!run_module_file(process, main));
        object_t *scope = module_file_scope(main);
        object_t *ok = property(process, scope, U"ok");
        object_t *newer = property(process, scope, U"newer");
        object_t *ambiguous = property(process, scope, U"ambiguous");
        object_t *foreign = property(process, scope, U"foreign");
        object_t *unknown = property(process, scope, U"unknown");
        object_t *holder = property(process, scope, U"holder");
        const extension_function_binding_t *bound = get_extension_function_binding(ok);
        ASSERT(bound && bound->files == files);
        extension_availability_t availability = query_extension_availability(process, bound);
        extension_availability_status_t expected = mode == 1   ? EXTENSION_DENIED
                                                   : mode == 2 ? EXTENSION_NO_RECEIVER
                                                               : EXTENSION_AVAILABLE;
        ASSERT(availability.status == expected);
        ASSERT(is_callable_object(get_function_access(ok), ok)
               == (expected == EXTENSION_AVAILABLE));
        ASSERT(is_callable_object(get_function_access(ok), holder)
               == (expected == EXTENSION_AVAILABLE));
        // The actual Goat CALL path executes each available receiver exactly
        // once; callable and denied/pending cases never invoke it.
        int_value_t observed = get_object_integer_value(property(process, scope, U"observed"));
        ASSERT(observed.has_value
               && observed.value == (expected == EXTENSION_AVAILABLE ? 8400 : 0));
        ASSERT(fake.calls == (expected == EXTENSION_AVAILABLE ? 2 : 0));
        process_execution_enter(process);
        if (expected == EXTENSION_AVAILABLE) {
            ASSERT(check_fake_call(process, ok, NULL));
            ASSERT(check_fake_call(process, ok, holder));
            ASSERT(fake.calls == 4);
            extension_availability_t api =
                query_extension_availability(process, get_extension_function_binding(newer));
            ASSERT(api.status == (mode == 3 ? EXTENSION_AVAILABLE : EXTENSION_API_MISMATCH)
                   && api.required_revision == 2 && api.available_revision == (mode == 3 ? 2 : 1));
            ASSERT(is_callable_object(get_function_access(newer), newer) == (mode == 3));
            if (mode == 0)
                ASSERT(check_call_error(
                    process,
                    newer,
                    U"Extension availability@1 newer/newer: requires API revision 2, available 1"));
            ASSERT(!is_callable_object(get_function_access(ambiguous), ambiguous));
            extension_availability_t many =
                query_extension_availability(process, get_extension_function_binding(ambiguous));
            extension_availability_t missing =
                query_extension_availability(process, get_extension_function_binding(unknown));
            ASSERT(many.status == EXTENSION_AMBIGUOUS && many.selection.match_count == 2);
            ASSERT(missing.status == EXTENSION_NO_PLATFORM
                   && (missing.platform_reasons & GOAT_NATIVE_REASON_UNKNOWN_REQUIRED_OS_VERSION)
                   && (missing.platform_reasons
                       & GOAT_NATIVE_REASON_UNKNOWN_REQUIRED_RUNTIME_VERSION));
            ASSERT(check_call_error(process,
                                    ambiguous,
                                    U"Extension availability@1 ambiguous/ambiguous: ambiguous "
                                    U"compatible extension variants"));
            ASSERT(check_call_error(
                process,
                foreign,
                U"Extension availability@1 foreign/foreign: no compatible extension platform"));
            ASSERT(check_call_error(
                process,
                unknown,
                U"Extension availability@1 unknown/unknown: no compatible extension platform"));
            extension_function_binding_t forged = *bound;
            forged.group = get_extension_function_binding(newer)->group;
            ASSERT(query_extension_availability(process, &forged).status
                   == EXTENSION_INVALID_BINDING);
            ASSERT(fake.calls == 4);

            // A cold clone has only facts; it cannot inherit this test receiver or
            // table, and cannot use the parent's managed binding.
            module_snapshot_t *child = NULL;
            ASSERT(!clone_module_snapshot_cold(snapshot, module_search_root(search), &child));
            ASSERT(module_snapshot_extension_delivery(child)
                   == module_snapshot_extension_delivery(snapshot));
            process_t *child_vm = module_snapshot_process(child);
            ASSERT(query_extension_availability(child_vm, bound).status
                   == EXTENSION_INVALID_BINDING);
            ASSERT(!run_module_file(child_vm, module_files_main(module_snapshot_files(child, 0))));
            object_t *child_ok =
                property(child_vm,
                         module_file_scope(module_files_main(module_snapshot_files(child, 0))),
                         U"ok");
            ASSERT(query_extension_availability(child_vm, get_extension_function_binding(child_ok))
                           .status
                       == EXTENSION_NO_RECEIVER
                   && fake.calls == 4);
            free_module_snapshot(child);
            ASSERT(fake.calls == 4);
        } else {
            ASSERT(check_call_error(
                process,
                ok,
                mode == 1 ? U"Extension availability@1 ok/ok: --extensions off"
                          : U"Extension availability@1 ok/ok: extension receiver not installed"));
            ASSERT(!fake.calls);
        }
        process_execution_leave(process);
        free_module_snapshot(snapshot);
    }
    free_module_writer_bytes(archive);
    free_module_search(search);
    ASSERT(remove_fs_entry(source, NULL) && remove_fs_entry(descriptor, NULL)
           && remove_fs_entry(so, NULL) && remove_fs_entry(dll, NULL)
           && remove_fs_entry(dir, NULL));
    FREE(source);
    FREE(descriptor);
    FREE(so);
    FREE(dll);
    FREE(dir);
    return true;
}
