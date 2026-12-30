/** @file module_extension_host_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Real CLI host owner, capability, cancellable root and checked cleanup.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_build.h"
#undef GOAT_NATIVE_OK
#include "cli/execution.h"
#include "lib/memory/allocate.h"
#include "lib/process/child_process.h"
#include "lib/threads/os_thread.h"
#include "model/extension_admission.h"
#include "model/extension_call.h"
#include "model/extension_runtime.h"
#include "model/operator.h"
#include "model/process.h"
#include "model/thread.h"
#include "vm/module_snapshot.h"
#include "vm/vm.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    os_mutex_t *mutex;
    os_condition_t *changed;
    bool entered, resume;
} gate_t;

static void lock(gate_t *g) {
    assert(lock_os_mutex(g->mutex) == OS_THREAD_OK);
}

static void unlock(gate_t *g) {
    assert(unlock_os_mutex(g->mutex) == OS_THREAD_OK);
}

static void notify_gate(gate_t *g) {
    assert(broadcast_os_condition(g->changed) == OS_THREAD_OK);
}

static void wait_flag(gate_t *g, const bool *flag) {
    uint64_t deadline = child_monotonic_ms() + 10000;
    while (!*flag)
        assert(wait_os_condition_until(g->changed, g->mutex, deadline) == OS_THREAD_OK);
}

static void creation_observed(void *opaque) {
    gate_t *g = opaque;
    lock(g);
    g->entered = true;
    notify_gate(g);
    wait_flag(g, &g->resume);
    unlock(g);
}

typedef struct {
    extension_host_ticket_t *ticket;
    const char *path;
    goat_extension_image_error error;
    goat_extension_image_status status;
} root_work_t;

static void *prepare(void *opaque) {
    root_work_t *work = opaque;
    work->status = prepare_extension_host_root(work->ticket, true, &work->path, &work->error);
    return NULL;
}

static void join(os_thread_t *thread) {
    assert(join_os_thread(thread, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(thread) == OS_THREAD_OK);
}

static void clear_work(root_work_t *work) {
    destroy_extension_host_ticket(&work->ticket);
    goat_extension_image_clear_error(&work->error);
}

static void assert_cold(extension_host_t *host, size_t users) {
    extension_host_statistics_t s;
    assert(read_extension_host(host, &s) && s.phase == EXT_HOST_COLD && s.users == users
           && !s.attempts && !s.tickets && !s.waiters);
}

static char *copy(const char *text) {
    char *result = ALLOC(strlen(text) + 1);
    strcpy(result, text);
    return result;
}

static void write_text(const char *path, const char *text) {
    FILE *file = FOPEN(path, "wb");
    assert(file && write_fs_file(file, text, strlen(text), path, NULL)
           && close_fs_file(file, path, NULL));
}

static const char *prepare_once(extension_host_t *host,
                                bool allowed,
                                goat_extension_image_status expected,
                                goat_extension_image_error *error) {
    extension_host_ticket_t *ticket = NULL;
    assert(create_extension_host_ticket(host, &ticket));
    const char *path = NULL;
    assert(prepare_extension_host_root(ticket, allowed, &path, error) == expected);
    assert((path != NULL) == (expected == GOAT_IMAGE_OK));
    destroy_extension_host_ticket(&ticket);
    return path;
}

static void check_roots(void) {
    extension_host_t *host = NULL, *other = NULL;
    assert(create_extension_host(&host) && create_extension_host(&other));
    const goat_native_environment *facts = extension_host_environment(host);
    assert_cold(host, 0);
    assert_cold(other, 0);
    assert(facts);
    goat_native_environment impossible = *facts;
    impossible.runtime = GOAT_RUNTIME_MUSL;
    assert(!goat_extension_delivery_platform_available(&impossible));
    if (!extension_host_api(host)) {
        assert(!goat_extension_delivery_platform_available(facts) || !get_extension_call_api());
        extension_host_ticket_t *ticket = NULL;
        assert(!create_extension_host_ticket(host, &ticket) && !ticket);
        assert(!extension_host_cleanup_owner(host));
        assert(destroy_extension_host(&host, NULL) == GOAT_IMAGE_OK && !host);
        assert(destroy_extension_host(&other, NULL) == GOAT_IMAGE_OK && !other);
        puts("Extension host: unsupported actual platform has no loader or root");
        return;
    }
    assert(goat_extension_delivery_platform_available(facts));
    assert(extension_host_api(host) == get_extension_call_api());
    assert(extension_host_cleanup_owner(host) != extension_host_cleanup_owner(other));
    goat_extension_image_error error = {0};
    assert(!prepare_once(host, false, GOAT_IMAGE_DENIED, &error));
    assert_cold(host, 0);
    gate_t gate = {0};
    assert(create_os_mutex(&gate.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&gate.changed) == OS_THREAD_OK);
    assert(observe_extension_host_creation(host, creation_observed, &gate));
    root_work_t work[3] = {0};
    os_thread_t *threads[3];
    for (size_t i = 0; i < 3; ++i)
        assert(create_extension_host_ticket(host, &work[i].ticket));
    assert(create_os_thread(&threads[0], prepare, work, 0) == OS_THREAD_OK);
    lock(&gate);
    wait_flag(&gate, &gate.entered);
    unlock(&gate);
    for (size_t i = 1; i < 3; ++i) {
        assert(create_os_thread(&threads[i], prepare, work + i, 0) == OS_THREAD_OK);
        assert(wait_extension_host_ticket_observed(work[i].ticket, child_monotonic_ms() + 10000));
    }
    extension_host_statistics_t state;
    assert(read_extension_host(host, &state) && state.phase == EXT_HOST_CREATING
           && state.attempts == 1 && state.waiters == 2);
    assert(destroy_extension_host(&host, &error) == GOAT_IMAGE_BUSY && host);
    cancel_extension_host_ticket(work[1].ticket);
    join(threads[1]);
    assert(work[1].status == GOAT_IMAGE_STOPPED && !work[1].path);
    cancel_extension_host_ticket(work[0].ticket);
    lock(&gate);
    gate.resume = true;
    notify_gate(&gate);
    unlock(&gate);
    join(threads[0]);
    join(threads[2]);
    assert(work[0].status == GOAT_IMAGE_STOPPED && !work[0].path);
    assert(work[2].status == GOAT_IMAGE_OK && work[2].path);
    char *root = copy(work[2].path);
    for (size_t i = 0; i < 3; ++i)
        clear_work(work + i);
    assert(read_extension_host(host, &state) && state.phase == EXT_HOST_READY && state.attempts == 1
           && !state.tickets && !state.waiters);
    assert(!strcmp(prepare_once(host, true, GOAT_IMAGE_OK, &error), root));
    assert(!prepare_once(host, false, GOAT_IMAGE_DENIED, &error));
    assert(destroy_os_condition(gate.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate.mutex) == OS_THREAD_OK);
    char *root2 = copy(prepare_once(other, true, GOAT_IMAGE_OK, &error));
    assert(strcmp(root, root2));
    fs_info_t identity, other_identity;
    assert(inspect_fs_path(root, false, &identity, NULL) && identity.kind == FS_DIRECTORY);
    assert(inspect_fs_path(root2, false, &other_identity, NULL)
           && other_identity.kind == FS_DIRECTORY);
    fs_entries_t entries = {0};
    assert(list_fs_directory(root, &entries, NULL) && !entries.count);
    clear_fs_entries(&entries);
    assert(retain_extension_host_vm(host));
    assert(destroy_extension_host(&host, &error) == GOAT_IMAGE_BUSY && host);
    release_extension_host_vm(host);
    // A delivery/config obligation prevents removal, even after VM runtime
    // users have gone away. Exercise it without loading any code.
    goat_extension_cleanup_owner *owner = extension_host_cleanup_owner(host);
    assert(goat_extension_cleanup_owner_hold_config(owner));
    char *saved = ALLOC(strlen(root) + 8);
    sprintf(saved, "%s.moved", root);
    assert(rename_fs_path(root, saved, NULL));
    assert(create_fs_directory(root, NULL));
    fs_info_t replacement;
    assert(inspect_fs_path(root, false, &replacement, NULL));
    char *sentinel = join_fs_path(root, "unrelated-test-owned", NULL);
    write_text(sentinel, "must survive");
    assert(!prepare_once(host, true, GOAT_IMAGE_BUNDLE_FAILED, &error));
    assert(error.bundle.filesystem.status == FS_CHANGED);
    goat_extension_image_error cached = {0};
    assert(query_extension_host_root(host, &state, &cached) && state.phase == EXT_HOST_FAILED
           && cached.status == GOAT_IMAGE_BUNDLE_FAILED
           && cached.bundle.filesystem.status == FS_CHANGED && cached.bundle.filesystem.path
           && !strcmp(cached.bundle.filesystem.path, root));
    goat_extension_image_clear_error(&cached);
    assert(destroy_extension_host(&host, &error) == GOAT_IMAGE_BUSY && host);
    goat_extension_cleanup_owner_release_config(owner);
    assert(destroy_extension_host(&host, &error) == GOAT_IMAGE_CLEANUP_FAILED && host);
    assert(error.bundle.filesystem.status == FS_CHANGED
           && error.bundle.cleanup.status == FS_CHANGED);
    fs_info_t preserved;
    assert(inspect_fs_path(sentinel, false, &preserved, NULL) && preserved.kind == FS_FILE);
    // The fixture owns this replacement and explicitly removes it, not the host.
    assert(remove_fs_owned_tree(root, &replacement, NULL));
    assert(rename_fs_path(saved, root, NULL));
    assert(destroy_extension_host(&host, &error) == GOAT_IMAGE_OK && !host);
    assert(!inspect_fs_path(root, false, &preserved, NULL));
    assert(inspect_fs_path(root2, false, &preserved, NULL)
           && preserved.identity == other_identity.identity);
    assert(destroy_extension_host(&other, &error) == GOAT_IMAGE_OK && !other);
    assert(!inspect_fs_path(root2, false, &preserved, NULL));
    goat_extension_image_clear_error(&error);
    FREE(sentinel);
    FREE(saved);
    FREE(root2);
    FREE(root);
}

static const char *profile(const goat_native_environment *h) {
    if (h->os == GOAT_OS_WINDOWS) {
        if (h->architecture == GOAT_ARCH_X86)
            return "windows-x86-mingw32";
        return h->runtime == GOAT_RUNTIME_UCRT ? "windows-x86_64-ucrt64" : "windows-x86_64-mingw64";
    }
    if (h->architecture == GOAT_ARCH_AARCH64)
        return h->runtime == GOAT_RUNTIME_MUSL ? "linux-aarch64-musl" : "linux-aarch64-gnu";
    if (h->architecture == GOAT_ARCH_X86_64)
        return h->runtime == GOAT_RUNTIME_MUSL ? "linux-x86_64-musl" : "linux-x86_64-gnu";
    return NULL;
}

static void add_version(yyjson_mut_doc *doc,
                        yyjson_mut_val *object,
                        const char *key,
                        goat_native_version version) {
    if (!version.known || yyjson_mut_obj_get(object, key))
        return;
    yyjson_mut_val *arr = yyjson_mut_obj_add_arr(doc, object, key);
    assert(arr);
    size_t count = 4;
    while (count > 1 && !version.components[count - 1])
        --count;
    for (size_t i = 0; i < count; ++i)
        assert(yyjson_mut_arr_add_uint(doc, arr, version.components[i]));
}

/* Synthetic, verified metadata for the current test profile. No executable
 * payload is needed: the internal root gate must never reach group setup. */
static yyjson_doc *known_requirements(const yyjson_doc *metadata,
                                      const goat_native_environment *h) {
    yyjson_mut_doc *doc = yyjson_doc_mut_copy(metadata, NULL);
    assert(doc);
    yyjson_mut_val *groups = yyjson_mut_obj_get(yyjson_mut_doc_get_root(doc), "extensions");
    yyjson_mut_val *key, *group;
    size_t i, n;
    yyjson_mut_obj_foreach(groups, i, n, key, group) {
        if (yyjson_mut_equals_str(key, "unknown"))
            continue;
        yyjson_mut_val *variants = yyjson_mut_obj_get(group, "variants"), *profile, *variant;
        size_t j, m;
        yyjson_mut_obj_foreach(variants, j, m, profile, variant) {
            yyjson_mut_val *target = yyjson_mut_obj_get(variant, "target");
            add_version(doc, target, "minimumOs", h->os_version);
            add_version(doc,
                        yyjson_mut_obj_get(target, "runtime"),
                        "minimumVersion",
                        h->runtime_version);
        }
    }
    size_t length = 0;
    char *text = yyjson_mut_write(doc, 0, &length);
    yyjson_doc *out = NULL;
    assert(text && !goat_module_json_read(text, length, GOAT_MODULE_METADATA, &out));
    free(text);
    yyjson_mut_doc_free(doc);
    return out;
}

static object_t *property(process_t *process, object_t *scope, const gchar_t *name) {
    object_t *key = create_string_object(process, (string_value_t){name, STRLEN(name), false});
    object_t *value = get_object_property(scope, key);
    DECREF(key);
    return value;
}

typedef struct {
    process_t *vm;
    object_t *function;
    goat_extension_image_status status;
    goat_extension_image_error error;
    goat_extension_code_use *pin;
} vm_work_t;

static void *admit_vm(void *opaque) {
    vm_work_t *work = opaque;
    process_execution_enter(work->vm);
    work->status = admit_process_extension(work->vm->main_thread,
                                           get_extension_function_binding(work->function),
                                           &work->pin,
                                           &work->error);
    assert(os_mutex_depth(work->vm->execution_mutex) == 1);
    process_execution_leave(work->vm);
    return NULL;
}

static object_t *cold_bound(module_snapshot_t *snapshot, const char *key) {
    module_files_t *files = module_snapshot_files(snapshot, 0);
    object_t *fn = create_extension_function_object(module_snapshot_process(snapshot),
                                                    module_files_identity(files),
                                                    module_file_id(module_files_main(files)),
                                                    key,
                                                    strlen(key));
    assert(fn && get_extension_function_binding(fn));
    return fn;
}

/* Actual host integration with malformed, explicitly non-executable payloads.
 * The existing checked receiver rejects before mapping. The root creator and
 * one waiter stop; a live VM shares the successful host-root publication. */
static void check_admission(extension_host_t *host,
                            gate_t *gate,
                            module_snapshot_t *snapshot,
                            module_snapshot_t *clone,
                            module_snapshot_t *live,
                            module_snapshot_t *independent) {
    module_snapshot_t *snapshots[] = {snapshot, clone, live};
    vm_work_t work[3] = {0};
    os_thread_t *threads[3] = {0};
    for (size_t i = 0; i < 3; ++i) {
        work[i].vm = module_snapshot_process(snapshots[i]);
        work[i].function = cold_bound(snapshots[i], "a");
        assert(process_has_extension_admission(work[i].vm));
    }
    process_extension_readiness ready;
    goat_extension_image_error error = {0};
    const extension_function_binding_t *binding = get_extension_function_binding(work[0].function);
    process_execution_enter(work[0].vm);
    assert(query_process_extension_readiness(work[0].vm, binding, &ready, &error) == GOAT_IMAGE_OK
           && ready.host.phase == EXT_HOST_COLD && ready.image.phase == GOAT_IMAGE_COLD);
    // Refused model boundaries never prepare the host root or bind delivery.
    assert(lock_os_mutex(work[0].vm->initialization_mutex) == OS_THREAD_OK);
    assert(admit_process_extension(work[0].vm->main_thread, binding, &work[0].pin, &error)
               == GOAT_IMAGE_UNAVAILABLE
           && !work[0].pin);
    assert(unlock_os_mutex(work[0].vm->initialization_mutex) == OS_THREAD_OK);
    process_execution_enter(work[0].vm);
    assert(admit_process_extension(work[0].vm->main_thread, binding, &work[0].pin, &error)
               == GOAT_IMAGE_UNAVAILABLE
           && !work[0].pin);
    process_execution_leave(work[0].vm);
    assert_cold(host, 4);
    process_execution_leave(work[0].vm);
    assert(create_os_thread(&threads[0], admit_vm, work, 0) == OS_THREAD_OK);
    lock(gate);
    wait_flag(gate, &gate->entered);
    unlock(gate);
    for (size_t i = 1; i < 3; ++i)
        assert(create_os_thread(&threads[i], admit_vm, work + i, 0) == OS_THREAD_OK);
    assert(wait_extension_host_waiters(host, 2, child_monotonic_ms() + 10000));
    process_execution_enter(work[2].vm);
    const extension_function_binding_t *active = get_extension_function_binding(work[2].function);
    assert(query_process_extension_readiness(work[2].vm, active, &ready, &error) == GOAT_IMAGE_OK
           && ready.host.phase == EXT_HOST_CREATING && ready.host.waiters == 2
           && ready.image.phase == GOAT_IMAGE_COLD && !ready.image.open_attempts);
    assert(!is_callable_object(get_function_access(work[2].function), work[2].function));
    process_execution_leave(work[2].vm);
    assert(request_process_stop(work[1].vm, 42));
    join(threads[1]);
    assert(work[1].status == GOAT_IMAGE_STOPPED && !work[1].pin);
    assert(request_process_stop(work[0].vm, 43));
    lock(gate);
    gate->resume = true;
    notify_gate(gate);
    unlock(gate);
    join(threads[0]);
    join(threads[2]);
    assert(work[0].status == GOAT_IMAGE_STOPPED && !work[0].pin);
    assert(work[2].status == GOAT_IMAGE_OPEN_FAILED && !work[2].pin
           && work[2].error.open_diagnostic);
    process_execution_enter(work[2].vm);
    assert(query_process_extension_readiness(work[2].vm, active, &ready, &error)
               == GOAT_IMAGE_OPEN_FAILED
           && ready.host.phase == EXT_HOST_READY && ready.host.attempts == 1
           && ready.image.phase == GOAT_IMAGE_FAILED && ready.image.open_attempts == 1
           && error.open_diagnostic
           && !strcmp(error.open_diagnostic, work[2].error.open_diagnostic));
    object_t *alias = cold_bound(live, "a");
    object_t *other = cold_bound(live, "b");
    object_t *unknown = cold_bound(live, "c");
    assert(admit_process_extension(work[2].vm->main_thread,
                                   get_extension_function_binding(alias),
                                   &work[2].pin,
                                   &error)
               == GOAT_IMAGE_OPEN_FAILED
           && !work[2].pin && !strcmp(error.open_diagnostic, work[2].error.open_diagnostic));
    assert(query_process_extension_readiness(work[2].vm,
                                             get_extension_function_binding(other),
                                             &ready,
                                             &error)
               == GOAT_IMAGE_OK
           && ready.image.phase == GOAT_IMAGE_COLD && !ready.image.open_attempts);
    assert(query_process_extension_readiness(work[2].vm,
                                             get_extension_function_binding(unknown),
                                             &ready,
                                             &error)
               == GOAT_IMAGE_UNAVAILABLE
           && !ready.image.open_attempts);
    DECREF(unknown);
    DECREF(other);
    DECREF(alias);
    process_execution_leave(work[2].vm);

    process_t *other_vm = module_snapshot_process(independent);
    process_execution_enter(other_vm);
    object_t *separate = cold_bound(independent, "a");
    assert(query_process_extension_readiness(other_vm,
                                             get_extension_function_binding(separate),
                                             &ready,
                                             &error)
               == GOAT_IMAGE_OK
           && ready.host.phase == EXT_HOST_READY && ready.image.phase == GOAT_IMAGE_COLD
           && !ready.image.open_attempts);
    assert(admit_process_extension(other_vm->main_thread,
                                   get_extension_function_binding(separate),
                                   &work[2].pin,
                                   &error)
               == GOAT_IMAGE_OPEN_FAILED
           && !work[2].pin);
    assert(query_process_extension_readiness(other_vm,
                                             get_extension_function_binding(separate),
                                             &ready,
                                             &error)
               == GOAT_IMAGE_OPEN_FAILED
           && ready.image.open_attempts == 1);
    DECREF(separate);
    process_execution_leave(other_vm);
    for (size_t i = 0; i < 3; ++i) {
        DECREF(work[i].function);
        goat_extension_image_clear_error(&work[i].error);
    }
    goat_extension_image_clear_error(&error);
}

static void check_vm(bool admission) {
    extension_host_t *host = NULL;
    assert(create_extension_host(&host));
    process_registration_t registration = {0};
    process_registry_t *registry = create_process_registry(&registration);
    process_t *plain = create_process();
    assert(registry && plain
           && configure_cli_execution(plain, NULL, &registration, NATIVE_OFF, host));
    assert(get_process_extension_host(plain) == host
           && process_has_extension_admission(plain) == (extension_host_api(host) != NULL)
           && !process_has_controlled_extension_admission(plain));
    if (extension_host_api(host)) {
        goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1,
                                              GOAT_EXTENSION_API_REVISION_V1};
        goat_extension_delivery_factory factory = goat_extension_delivery_platform_factory();
        assert(!configure_process_extension_admission(plain,
                                                      extension_host_cleanup_owner(host),
                                                      extension_host_environment(host),
                                                      &support,
                                                      1,
                                                      "not-used",
                                                      extension_host_api(host),
                                                      &factory));
    }
    assert_cold(host, 1);
    process_t *child = create_process();
    assert(child && inherit_process_extension_runtime(child, plain));
    assert(get_process_extension_host(child) == host);
    assert_cold(host, 2);
    process_t *denied = create_process();
    restrict_process_extensions(denied);
    assert(inherit_process_extension_runtime(denied, plain) && !get_process_extension_host(denied));
    destroy_process(denied);
    destroy_process(plain);
    assert(retire_process_registration(&registration, 0));
    assert_cold(host, 1);
    destroy_process(child);
    assert(finish_process_registry_host(registry) == 0);
    destroy_process_registry(registry);
    assert_cold(host, 0);
    gate_t gate = {0};
    if (admission) {
        assert(create_os_mutex(&gate.mutex) == OS_THREAD_OK
               && create_os_condition(&gate.changed) == OS_THREAD_OK);
        assert(observe_extension_host_creation(host, creation_observed, &gate));
    }

    const goat_native_environment *facts = extension_host_environment(host);
    const char *target = profile(facts);
    if (!target) {
        assert(destroy_extension_host(&host, NULL) == GOAT_IMAGE_OK);
        if (admission) {
            assert(destroy_os_condition(gate.changed) == OS_THREAD_OK);
            assert(destroy_os_mutex(gate.mutex) == OS_THREAD_OK);
        }
        return;
    }
    char *temp = temporary_fs_directory(NULL),
         *prefix = join_fs_path(temp, "goat-host-fixture", NULL);
    char *dir = create_fs_temporary(prefix, true, NULL, NULL);
    FREE(prefix);
    FREE(temp);
    assert(dir);
    fs_info_t fixture_identity;
    assert(inspect_fs_path(dir, false, &fixture_identity, NULL));
    char *source = join_fs_path(dir, "main.goat", NULL);
    char *descriptor = join_fs_path(dir, "host.gmod", NULL);
    const char *base = facts->os == GOAT_OS_WINDOWS ? "stub.dll" : "stub.so";
    char *payload = join_fs_path(dir, base, NULL);
    char json[2048];
    snprintf(json,
             sizeof(json),
             "{\"formatVersion\":2,\"name\":\"host\",\"version\":\"1\",\"main\":\"main.goat\","
             "\"extensions\":{\"known\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"a\":"
             "\"entry_a\"},"
             "\"variants\":{\"%s\":{\"library\":\"%s\",\"bundledLibraries\":[]}}},"
             "\"second\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"b\":\"entry_b\"},"
             "\"variants\":{\"%s\":{\"library\":\"%s\",\"bundledLibraries\":[]}}},"
             "\"unknown\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"c\":\"entry_c\"},"
             "\"variants\":{\"%s\":{\"library\":\"%s\",\"bundledLibraries\":[]}}}}}",
             target,
             base,
             target,
             base,
             target,
             base);
    write_text(source,
               "external a=native(\"a\"); external b=native(\"b\"); external c=native(\"c\");");
    write_text(descriptor, json);
    write_text(payload, "verified synthetic bytes, must not open");
    module_sources_t *sources = NULL;
    assert(!module_sources_read(descriptor, true, NULL, &sources, NULL));
    module_build_t *build = NULL;
    module_build_options_t options = {.override_mode = true, .mode = NATIVE_OFF};
    assert(build_module(sources, NULL, NULL, &options, &build, NULL));
    module_writer_native_t native = {0};
    module_writer_input_t input = module_build_writer_input(build, &native);
    yyjson_doc *metadata = known_requirements(input.metadata, facts);
    input.metadata = metadata;
    void *archive = NULL;
    size_t size = 0;
    assert(!module_write_memory(&input, NULL, &archive, &size, NULL));
    yyjson_doc_free(metadata);
    free_module_build(build);
    free_module_sources(sources);
    module_search_t *search = NULL;
    assert(!prepare_module_search(descriptor, NULL, NULL, &search, NULL));
    module_snapshot_t *snapshot = NULL, *independent = NULL, *clone = NULL;
    assert(!load_module_snapshot_memory(archive, size, descriptor, search, NULL, &snapshot, NULL));
    assert(
        !load_module_snapshot_memory(archive, size, descriptor, search, NULL, &independent, NULL));
    free_module_writer_bytes(archive);
    process_t *vm = module_snapshot_process(snapshot);
    assert(prepare_process_extension_host(vm, host));
    assert(prepare_process_extension_host(module_snapshot_process(independent), host));
    assert(!clone_module_snapshot_cold(snapshot, descriptor, &clone));
    assert(get_process_extension_host(module_snapshot_process(clone)) == host);
    assert(module_snapshot_extension_delivery(snapshot)
           == module_snapshot_extension_delivery(clone));
    assert(module_snapshot_extension_delivery(snapshot)
           != module_snapshot_extension_delivery(independent));
    assert_cold(host, 3);
    module_file_t *main = module_files_main(module_snapshot_files(snapshot, 0));
    assert(!run_module_file(vm, main));
    object_t *scope = module_file_scope(main);
    object_t *a = property(vm, scope, U"a"), *b = property(vm, scope, U"b"),
             *c = property(vm, scope, U"c");
    const extension_function_binding_t *binding = get_extension_function_binding(a),
                                       *second = get_extension_function_binding(b),
                                       *unknown = get_extension_function_binding(c);
    assert(binding && second && unknown);
    assert(!is_callable_object(get_function_access(a), a));
    extension_availability_t selected = query_extension_host_availability(vm, binding);
    // On the qualified actual test host both known minima are deliberately
    // set to its own facts. Do not silently skip the positive root path.
    if (extension_host_api(host) && facts->os_version.known && facts->runtime_version.known)
        assert(selected.status == EXTENSION_AVAILABLE);
    assert(query_extension_host_availability(vm, unknown).status != EXTENSION_AVAILABLE);
    assert_cold(host, 3);
    module_snapshot_t *live = NULL;
    if (admission && selected.status == EXTENSION_AVAILABLE) {
        assert(!clone_module_snapshot_cold(snapshot, descriptor, &live));
        check_admission(host, &gate, snapshot, clone, live, independent);
        goto cleanup;
    }
    goat_extension_image_error error = {0};
    const char *root = NULL;
    process_execution_enter(vm);
    assert(prepare_process_extension_host_root(vm->main_thread, unknown, &root, &error)
               == GOAT_IMAGE_UNAVAILABLE
           && !root);
    assert_cold(host, 3);
    if (selected.status == EXTENSION_AVAILABLE) {
        assert(extension_host_api(host) && facts->os_version.known && facts->runtime_version.known);
        assert(query_extension_host_availability(vm, second).status == EXTENSION_AVAILABLE);
        assert(prepare_process_extension_host_root(vm->main_thread, binding, &root, &error)
                   == GOAT_IMAGE_OK
               && root);
        const char *same = NULL;
        assert(prepare_process_extension_host_root(vm->main_thread, second, &same, &error)
                   == GOAT_IMAGE_OK
               && !strcmp(root, same));
    } else {
        assert(prepare_process_extension_host_root(vm->main_thread, binding, &root, &error)
                   == GOAT_IMAGE_UNAVAILABLE
               && !root);
        assert_cold(host, 3);
    }
    process_execution_leave(vm);
    goat_extension_image_statistics image;
    goat_extension_delivery *delivery = module_snapshot_extension_delivery(snapshot);
    assert(
        goat_extension_delivery_query(delivery, 0, binding->container, binding->group, &image, NULL)
        && image.phase == GOAT_IMAGE_COLD && !image.open_attempts);
    assert(!is_callable_object(get_function_access(a), a)
           && process_has_extension_admission(vm) == (extension_host_api(host) != NULL));
    assert(destroy_extension_host(&host, &error) == GOAT_IMAGE_BUSY && host);
    goat_extension_image_clear_error(&error);
cleanup:
    free_module_snapshot(live);
    free_module_snapshot(snapshot);
    free_module_snapshot(independent);
    free_module_snapshot(clone);
    free_module_search(search);
    assert(destroy_extension_host(&host, NULL) == GOAT_IMAGE_OK && !host);
    if (admission) {
        assert(destroy_os_condition(gate.changed) == OS_THREAD_OK);
        assert(destroy_os_mutex(gate.mutex) == OS_THREAD_OK);
    }
    assert(remove_fs_owned_tree(dir, &fixture_identity, NULL));
    FREE(payload);
    FREE(descriptor);
    FREE(source);
    FREE(dir);
}

int main(int argc, char **argv) {
    size_t before = get_allocated_memory_size();
    bool admission = argc == 2 && !strcmp(argv[1], "admission");
    assert(argc == 1 || admission);
    if (!admission)
        check_roots();
    check_vm(admission);
    assert(get_allocated_memory_size() == before);
    puts("Extension host: real capability, shared CLI/cold lifetime, cancellable lazy root and "
         "checked cleanup");
    return 0;
}
