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
#include "lib/process/child_process.h"
#include "lib/process/process_registry.h"
#include "lib/threads/os_thread.h"
#include "model/array.h"
#include "model/extension_admission.h"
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
#include "vm/gc_protocol.h"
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

typedef struct {
    process_t *process;
    module_file_t *file;
    os_mutex_t *mutex;
    os_condition_t *changed;
    size_t setups, opens, image_waiters, closes, successes, stopped, failures, gate_refusals;
    bool setup_release, open_release, reject, reject_setup;
    int result;
} controlled_admission_fixture;

#define ADMISSION_CHECK(x)                                                                         \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "controlled admission assertion at %d: %s\n", __LINE__, #x);           \
            abort();                                                                               \
        }                                                                                          \
    } while (0)

static void admission_lock(controlled_admission_fixture *f) {
    ADMISSION_CHECK(lock_os_mutex(f->mutex) == OS_THREAD_OK);
}

static void admission_unlock(controlled_admission_fixture *f) {
    ADMISSION_CHECK(unlock_os_mutex(f->mutex) == OS_THREAD_OK);
}

static void admission_signal(controlled_admission_fixture *f) {
    ADMISSION_CHECK(broadcast_os_condition(f->changed) == OS_THREAD_OK);
}

static void admission_wait_count(controlled_admission_fixture *f, const size_t *count, size_t n) {
    uint64_t deadline = child_monotonic_ms() + 10000;
    while (*count < n)
        ADMISSION_CHECK(wait_os_condition_until(f->changed, f->mutex, deadline) == OS_THREAD_OK);
}

static void admission_wait_flag(controlled_admission_fixture *f, const bool *flag) {
    uint64_t deadline = child_monotonic_ms() + 10000;
    while (!*flag)
        ADMISSION_CHECK(wait_os_condition_until(f->changed, f->mutex, deadline) == OS_THREAD_OK);
}

static char *admission_message(const char *message) {
    char *out = ALLOC(strlen(message) + 1);
    strcpy(out, message);
    return out;
}

static goat_extension_open_result admission_open(void *opaque, const goat_extension_lease *lease) {
    controlled_admission_fixture *f = opaque;
    ADMISSION_CHECK(!os_mutex_depth(f->process->execution_mutex));
    void *bytes = NULL;
    size_t size = 0;
    const char *primary = goat_extension_lease_primary(lease);
    ADMISSION_CHECK(primary && read_fs_regular_file(primary, 1024, &bytes, &size, NULL));
    ADMISSION_CHECK(size == strlen("never native code")
                    && !memcmp(bytes, "never native code", size));
    FREE(bytes);
    admission_lock(f);
    ++f->opens;
    admission_signal(f);
    admission_wait_flag(f, &f->open_release);
    bool reject = f->reject;
    admission_unlock(f);
    return (goat_extension_open_result){reject ? NULL : f,
                                        !reject,
                                        reject ? admission_message("controlled open failure")
                                               : NULL};
}

static bool admission_close(void *opaque, void *handle, char **diagnostic) {
    controlled_admission_fixture *f = opaque;
    ADMISSION_CHECK(handle == f); // The VM may already be destroyed by snapshot teardown.
    *diagnostic = NULL;
    ++f->closes;
    return true;
}

static void admission_image_wait(void *opaque) {
    controlled_admission_fixture *f = opaque;
    admission_lock(f);
    ++f->image_waiters;
    admission_signal(f);
    admission_unlock(f);
}

static bool admission_create(void *opaque,
                             const goat_module_container *container,
                             const goat_extension_api_v1 *api,
                             void **owner,
                             goat_extension_image_receiver *receiver,
                             char **diagnostic) {
    controlled_admission_fixture *f = opaque;
    ADMISSION_CHECK(container && api->argc && api->state && !*owner
                    && !os_mutex_depth(f->process->execution_mutex));
    admission_lock(f);
    ++f->setups;
    admission_signal(f);
    admission_wait_flag(f, &f->setup_release);
    bool reject = f->reject_setup;
    admission_unlock(f);
    if (reject) {
        *diagnostic = admission_message("controlled setup failure");
        return false;
    }
    *owner = f;
    *diagnostic = NULL;
    *receiver = (goat_extension_image_receiver){admission_open,
                                                admission_close,
                                                admission_image_wait,
                                                f,
                                                NULL};
    return true;
}

static bool admission_destroy(void *opaque, void **owner, char **diagnostic) {
    ADMISSION_CHECK(*owner == opaque);
    *owner = NULL;
    *diagnostic = NULL;
    return true;
}

static uint32_t GOAT_MODULE_CALL admission_no_argc(goat_extension_call_v1 *call) {
    (void)call;
    abort();
}

static void *GOAT_MODULE_CALL admission_no_state(goat_extension_call_v1 *call) {
    (void)call;
    abort();
}

static operation_result_t admission_test_receiver(const extension_function_binding_t *binding,
                                                  const goat_extension_selection *selection,
                                                  object_t *const *args,
                                                  uint16_t count,
                                                  thread_t *thread,
                                                  void *opaque) {
    (void)selection;
    controlled_admission_fixture *f = opaque;
    size_t depth = os_mutex_depth(thread->process->execution_mutex),
           roots = thread->process->gc_roots_size;
    ADMISSION_CHECK(depth && roots && count == 2 && !strcmp(binding->group, "ok"));
    bool gate = os_mutex_depth(thread->process->initialization_mutex) != 0;
    goat_extension_code_use *pin = NULL;
    goat_extension_image_error error = {0};
    goat_extension_image_status status = admit_process_extension(thread, binding, &pin, &error);
    ADMISSION_CHECK(os_mutex_depth(thread->process->execution_mutex) == depth
                    && thread->process->gc_roots_size >= 4);
    if (!gate) {
        gc_participant_t *participant = thread->gc_call_participant;
        ADMISSION_CHECK(participant && participant->blocked == 1 && !participant->published);
        ADMISSION_CHECK(get_object_integer_value(args[0]).value == 2000
                        && get_object_integer_value(args[1]).value == 2200);
    }
    // End the pin before taking the fixture mutex (wait observer takes image
    // mutex then fixture mutex, never invert that order).
    if (status == GOAT_IMAGE_OK) {
        bool accepted = false;
        ADMISSION_CHECK(pin && goat_extension_code_use_handle(pin) == f
                        && end_process_extension_admission(thread, &pin, &accepted) == GOAT_IMAGE_OK
                        && accepted && !pin);
    }
    admission_lock(f);
    if (gate) {
        ADMISSION_CHECK(status == GOAT_IMAGE_UNAVAILABLE && !pin && !f->setups);
        ++f->gate_refusals;
    } else if (status == GOAT_IMAGE_OK) {
        ++f->successes;
    } else if (status == GOAT_IMAGE_STOPPED) {
        ADMISSION_CHECK(!pin);
        ++f->stopped;
    } else {
        ADMISSION_CHECK(
            !pin && error.open_diagnostic
            && (f->reject_setup
                    ? status == GOAT_IMAGE_UNAVAILABLE
                          && !strcmp(error.open_diagnostic, "controlled setup failure")
                    : status == GOAT_IMAGE_OPEN_FAILED
                          && !strcmp(error.open_diagnostic, "controlled open failure")));
        ++f->failures;
    }
    admission_signal(f);
    admission_unlock(f);
    goat_extension_image_clear_error(&error);
    return status == GOAT_IMAGE_OK ? operation_success(create_integer_object(thread->process, 4200))
                                   : operation_exception(get_exception_invalid_operation());
}

static void *run_admission_fixture(void *opaque) {
    controlled_admission_fixture *f = opaque;
    f->result = run_module_file(f->process, f->file);
    return NULL;
}

static bool check_controlled_admissions(const void *archive,
                                        size_t bytes,
                                        const char *descriptor,
                                        module_search_t *search,
                                        const char *dir,
                                        const goat_native_environment *host) {
    for (size_t mode = 0; mode < 5; ++mode) {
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
        controlled_admission_fixture f = {.process = process,
                                          .file = module_files_main(files),
                                          .reject = mode == 3,
                                          .reject_setup = mode == 4};
        ASSERT(create_os_mutex(&f.mutex) == OS_THREAD_OK
               && create_os_condition(&f.changed) == OS_THREAD_OK);
        goat_extension_cleanup_owner *owner = NULL;
        ASSERT(goat_extension_cleanup_owner_create(&owner));
        goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1, 1};
        goat_extension_api_v1 api = {sizeof(api), 1, admission_no_argc, admission_no_state};
        goat_extension_delivery_factory factory = {admission_create, admission_destroy, &f};
        ASSERT(configure_process_extension_runtime(process,
                                                   host,
                                                   &support,
                                                   1,
                                                   admission_test_receiver,
                                                   &f));
        ASSERT(configure_process_extension_admission(process,
                                                     owner,
                                                     host,
                                                     &support,
                                                     1,
                                                     dir,
                                                     &api,
                                                     &factory));
        ASSERT(goat_extension_cleanup_owner_destroy(&owner) == GOAT_IMAGE_BUSY);
        if (mode == 0) {
            module_snapshot_t *clone = NULL;
            ASSERT(!clone_module_snapshot_cold(snapshot, module_search_root(search), &clone));
            ASSERT(module_snapshot_extension_delivery(clone)
                       == module_snapshot_extension_delivery(snapshot)
                   && !process_has_extension_admission(module_snapshot_process(clone)));
            free_module_snapshot(clone);
        }
        process_registration_t registration = {0};
        process_registry_t *registry = create_process_registry(&registration);
        ASSERT(registry);
        process_execution_enter(process);
        ASSERT(configure_process_host_registration(process, &registration));
        ASSERT(configure_gc_boundaries(process, true, true));
        // Direct entry initializers do not necessarily own the initializer gate.
        // Explicitly exercise a genuinely held gate before running the scheduler.
        object_t *cold_fn = create_extension_function_object(process,
                                                             module_files_identity(files),
                                                             module_file_id(f.file),
                                                             "ok",
                                                             2);
        ASSERT(cold_fn && lock_os_mutex(process->initialization_mutex) == OS_THREAD_OK);
        goat_extension_code_use *refused = NULL;
        ASSERT(admit_process_extension(process->main_thread,
                                       get_extension_function_binding(cold_fn),
                                       &refused,
                                       NULL)
                   == GOAT_IMAGE_UNAVAILABLE
               && !refused && !f.setups);
        ASSERT(unlock_os_mutex(process->initialization_mutex) == OS_THREAD_OK);
        // An unreviewed extra host frame is not permission to suspend. The
        // provisional slot rolls back and the legitimate scheduler can retry.
        process_execution_enter(process);
        ASSERT(os_mutex_depth(process->execution_mutex) == 2);
        ASSERT(admit_process_extension(process->main_thread,
                                       get_extension_function_binding(cold_fn),
                                       &refused,
                                       NULL)
                   == GOAT_IMAGE_UNAVAILABLE
               && !refused && !f.setups);
        process_extension_admission_statistics rollback;
        ASSERT(read_process_extension_admission(process,
                                                get_extension_function_binding(cold_fn),
                                                &rollback)
               && !rollback.instance && !rollback.preparing && !rollback.ready
               && os_mutex_depth(process->execution_mutex) == 2);
        process_execution_leave(process);
        DECREF(cold_fn);
        object_t *flag = get_integer_zero();
        process->current_process.arguments =
            create_read_only_array_object(process, (object_array_t){&flag, 1});
        process_execution_leave(process);
        os_thread_t *runner = NULL;
        ASSERT(create_os_thread(&runner, run_admission_fixture, &f, 0) == OS_THREAD_OK);
        admission_lock(&f);
        admission_wait_count(&f, &f.setups, 1);
        admission_unlock(&f);
        process_execution_enter(process);
        object_t *scope = module_file_scope(f.file);
        const extension_function_binding_t *binding =
            get_extension_function_binding(property(process, scope, U"ok"));
        ASSERT(binding && binding->file_id != module_file_id(f.file));
        process_extension_admission_statistics info;
        uint64_t deadline = child_monotonic_ms() + 10000;
        do {
            ASSERT(read_process_extension_admission(process, binding, &info));
            if (info.waiters == 1 && process->active_threads == 2 && !process->initialization_count)
                break;
            os_thread_status_t waited = wait_os_condition_until(process->threads_changed,
                                                                process->execution_mutex,
                                                                deadline);
            if (waited != OS_THREAD_OK)
                fprintf(stderr,
                        "admission watchdog: mode=%zu waiters=%zu active=%zu init=%zu foreign=%zu "
                        "ready=%d preparing=%d gate=%zu success=%zu failures=%zu stopped=%zu\n",
                        mode,
                        info.waiters,
                        process->active_threads,
                        process->initialization_count,
                        process->foreign_activations,
                        info.ready,
                        info.preparing,
                        f.gate_refusals,
                        f.successes,
                        f.failures,
                        f.stopped);
            ASSERT(waited == OS_THREAD_OK);
        } while (true);
        ASSERT(info.preparing && !info.instance && process->foreign_activations == 1
               && process->gc_roots_size);
        gc_session_t *gc = process->gc_session;
        ASSERT(gc && gc_session_request(gc) && gc_session_poll(gc) == GC_COLLECTED);
        process_execution_leave(process);
        if (mode == 1) {
            ASSERT(request_process_stop(process, 42));
            admission_lock(&f);
            admission_wait_count(&f, &f.stopped, 1);
            admission_unlock(&f);
        }
        admission_lock(&f);
        f.setup_release = true;
        admission_signal(&f);
        admission_unlock(&f);
        if (mode != 1 && mode != 4) {
            admission_lock(&f);
            admission_wait_count(&f, &f.opens, 1);
            admission_wait_count(&f, &f.image_waiters, 1);
            admission_unlock(&f);
            if (mode == 2) {
                ASSERT(request_process_stop(process, 42));
                admission_lock(&f);
                admission_wait_count(&f, &f.stopped, 1);
                admission_unlock(&f);
            }
            admission_lock(&f);
            f.open_release = true;
            admission_signal(&f);
            admission_unlock(&f);
        }
        ASSERT(join_os_thread(runner, NULL) == OS_THREAD_OK
               && destroy_os_thread(runner) == OS_THREAD_OK);
        ASSERT(f.setups == 1 && !f.gate_refusals && !process->foreign_activations
               && !process->stop_waits);
        ASSERT(f.opens == (mode == 1 || mode == 4 ? 0 : 1));
        ASSERT(f.successes == (mode == 0 ? 2 : 0) && f.stopped == ((mode == 1 || mode == 2) ? 2 : 0)
               && f.failures == ((mode == 3 || mode == 4) ? 2 : 0));
        ASSERT(f.result == ((mode == 1 || mode == 2) ? 42 : 0));
        process_execution_enter(process);
        ASSERT(!process->gc_roots_size && !process->gc_session);
        ASSERT(get_object_integer_value(property(process, scope, U"firstDone")).value
                   == (mode == 0 ? 4200 : 0)
               && get_object_integer_value(property(process, scope, U"secondDone")).value
                      == (mode == 0 ? 4200 : 0));
        process_execution_leave(process);
        free_module_snapshot(snapshot);
        ASSERT(f.closes == (mode == 0 || mode == 2 ? 1 : 0));
        ASSERT(goat_extension_cleanup_owner_destroy(&owner) == GOAT_IMAGE_OK);
        ASSERT(retire_process_registration(&registration, (uint8_t)f.result));
        ASSERT(wait_process_registry(registry) == (uint8_t)f.result);
        destroy_process_registry(registry);
        ASSERT(destroy_os_condition(f.changed) == OS_THREAD_OK
               && destroy_os_mutex(f.mutex) == OS_THREAD_OK);
    }
    return true;
}

#undef ADMISSION_CHECK

bool test_extension_availability(void) {
    char *tmp = temporary_fs_directory(NULL);
    ASSERT(tmp);
    char *prefix = join_fs_path(tmp, "goat-fake-extension", NULL);
    char *dir = create_fs_temporary(prefix, true, NULL, NULL);
    FREE(prefix);
    FREE(tmp);
    ASSERT(dir);
    char *source = join_fs_path(dir, "main.goat", NULL);
    char *origin = join_fs_path(dir, "extension-owner.goat", NULL);
    char *descriptor = join_fs_path(dir, "module.gmod", NULL);
    char *so = join_fs_path(dir, "stub.so", NULL);
    char *dll = join_fs_path(dir, "stub.dll", NULL);
    ASSERT(source && origin && descriptor && so && dll);
    ASSERT(write_text(origin, "external ok=native(\"ok\");"));
    ASSERT(write_text(so, "never native code") && write_text(dll, "never native code"));
    ASSERT(
        write_text(source,
                   "const owner=include \"extension-owner.goat\";external ok=owner.ok;external "
                   "newer=native(\"newer\");"
                   "external ambiguous=native(\"ambiguous\");external foreign=native(\"foreign\");"
                   "external unknown=native(\"unknown\");"
                   "external holder={};holder[\"()\"]=ok;"
                   "external var observed=0;external var firstDone=0;external var secondDone=0;"
                   "if(Process.current().arguments.length){"
                   "spawn(func(){try{firstDone=ok(2000,2200);}catch(e){}});"
                   "spawn(func(){try{secondDone=holder(2000,2200);}catch(e){}});"
                   "}else if(callable(holder)){observed=holder(2000,2200)+ok(2000,2200);}"));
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
        ASSERT(is_callable_object(get_function_access(newer), holder)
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
    ASSERT(check_controlled_admissions(archive, bytes, descriptor, search, dir, &host));
    free_module_writer_bytes(archive);
    free_module_search(search);
    ASSERT(remove_fs_entry(source, NULL) && remove_fs_entry(origin, NULL)
           && remove_fs_entry(descriptor, NULL) && remove_fs_entry(so, NULL)
           && remove_fs_entry(dll, NULL) && remove_fs_entry(dir, NULL));
    FREE(source);
    FREE(origin);
    FREE(descriptor);
    FREE(so);
    FREE(dll);
    FREE(dir);
    return true;
}
